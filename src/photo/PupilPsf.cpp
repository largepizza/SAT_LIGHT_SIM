#include "PupilPsf.h"

#include "PsfFft.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>

// How a build goes (buildPsf):
//   1. Diffraction grid ("fine"): N x N, scale dFine <= lambda_min / (2 D) (Nyquist of the intensity). The scale
//      is the same for every wavelength, so the pupil's size in samples differs per wavelength (D / dx with
//      dx = lambda / (N dFine)); each wavelength's |FFT|^2 is divided by the energy through the pupil and added
//      with its weight. The result is divided by sinc^2(r / N), the envelope the antialiased pupil put on it.
//   2. Seeing grid ("det"): N x N at dDet = plate scale / S = dFine * M, S and M odd, so a pixel is S x S
//      samples centred on the source and a det sample is M x M fine samples centred on it. When seeing is far
//      wider than the diffraction core (big telescopes) M > 1 and the det grid reaches further than the fine one:
//      the part outside the fine field is filled from the wing model (r^-3 halo; spikes by the sinc^2 envelope
//      of the vane that throws them, or u^-2).
//   3. Moffat convolution on the det grid (FFT, circular), then S x S sums give sensor pixels.

namespace photo
{

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kArcsecPerRad = 206264.806247096;
// The grids are trusted out to this fraction of their half-width: beyond it the folded-back (aliased) wings are
// no longer small (6% at 0.65, 2x at the edge). The power-law anchors average over [kAnchorLo, kMeasuredFrac].
constexpr double kMeasuredFrac = 0.65;
constexpr double kAnchorLo = 0.40;

inline double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

// Coverage of a sample of side px by the half-plane sd < 0 (sd: signed distance at the sample's centre).
inline double coverInside(double sd, double px) { return clamp01(0.5 - sd / px); }

inline double overlapLen(double a0, double a1, double b0, double b1)
{
    return std::max(0.0, std::min(a1, b1) - std::max(a0, b0));
}

// Integral from 0 to x of a square wave of period p that is 1 on the first half of each period.
inline double squareWaveIntegral(double x, double p)
{
    const double k = std::floor(x / p);
    const double f = x - k * p;
    return k * p * 0.5 + std::min(f, p * 0.5);
}

inline int oddCeil(double x)
{
    int k = static_cast<int>(std::ceil(x - 1e-9));
    if (k < 1)
        k = 1;
    if ((k & 1) == 0)
        ++k;
    return k;
}

double hexTransmission(const PsfMask &m, double x, double y, double px)
{
    const double pitch = m.hexFlatMm + m.hexGapMm; // centre-to-centre across a flat
    if (pitch <= 0.0)
        return 1.0;
    // Flat-top hexagons: neighbours across the flats at 90, 30 and 150 degrees. Lattice a1 = pitch (cos30, sin30),
    // a2 = pitch (0, 1).
    const double kC30 = 0.86602540378443864676;
    const double u = x / (pitch * kC30);
    const double v = y / pitch - 0.5 * u;
    const int u0 = static_cast<int>(std::floor(u));
    const int v0 = static_cast<int>(std::floor(v));
    double best = 1e300, bx = 0.0, by = 0.0;
    int bu = 0, bv = 0;
    for (int dv = 0; dv <= 1; ++dv)
    {
        for (int du = 0; du <= 1; ++du)
        {
            const int uu = u0 + du, vv = v0 + dv;
            const double cx = uu * pitch * kC30;
            const double cy = (vv + 0.5 * uu) * pitch;
            const double d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            if (d2 < best)
            {
                best = d2;
                bx = x - cx;
                by = y - cy;
                bu = uu;
                bv = vv;
            }
        }
    }
    const int ring = std::max({std::abs(bu), std::abs(bv), std::abs(bu + bv)});
    if (m.hexRings > 0 && ring > m.hexRings)
        return 0.0;
    if (m.hexOmitCentre && ring == 0)
        return 0.0;
    const double d = std::max({std::fabs(by), std::fabs(0.5 * by + kC30 * bx), std::fabs(0.5 * by - kC30 * bx)});
    return coverInside(d - 0.5 * m.hexFlatMm, px);
}

double bahtinovTransmission(const PsfMask &m, double x, double y, double px)
{
    const double p = m.bahtinovPeriodMm;
    if (p <= 0.0)
        return 1.0;
    const double a = m.bahtinovAngleDeg * kDeg;
    const double sa = std::sin(a), ca = std::cos(a);
    // Open fraction of the sample for a grating whose slits lie across the coordinate s; a slit is centred on
    // s = 0, so the two tilted quadrants mirror each other. `w` is the sample's extent across the slits.
    auto grating = [&](double s, double w) {
        s += 0.25 * p;
        return (squareWaveIntegral(s + 0.5 * w, p) - squareWaveIntegral(s - 0.5 * w, p)) / w;
    };
    const double wTilt = px * (ca + std::fabs(sa));
    // Three zones: x < 0 (slits along x), and the x >= 0 half split at y = 0 into +angle and -angle. A sample on
    // a zone boundary takes each zone by the share of the sample inside it.
    const double wLeft = clamp01(0.5 - x / px);
    const double wTop = clamp01(0.5 + y / px);
    double t = 0.0;
    if (wLeft > 0.0)
        t += wLeft * grating(y, px);
    if (wLeft < 1.0)
    {
        if (wTop > 0.0)
            t += (1.0 - wLeft) * wTop * grating(-x * sa + y * ca, wTilt);
        if (wTop < 1.0)
            t += (1.0 - wLeft) * (1.0 - wTop) * grating(x * sa + y * ca, wTilt);
    }
    return t;
}

double imageTransmission(const PsfTransmissionImage &img, double x, double y, double apertureMm)
{
    const double u = (x / apertureMm + 0.5) * img.width - 0.5;
    const double v = (y / apertureMm + 0.5) * img.height - 0.5;
    const double uc = std::clamp(u, 0.0, static_cast<double>(img.width - 1));
    const double vc = std::clamp(v, 0.0, static_cast<double>(img.height - 1));
    const int i0 = std::min(static_cast<int>(uc), std::max(0, img.width - 2));
    const int j0 = std::min(static_cast<int>(vc), std::max(0, img.height - 2));
    const int i1 = std::min(i0 + 1, img.width - 1);
    const int j1 = std::min(j0 + 1, img.height - 1);
    const double fu = uc - i0, fv = vc - j0;
    auto at = [&](int i, int j) {
        return static_cast<double>(img.data[static_cast<size_t>(j) * static_cast<size_t>(img.width) + static_cast<size_t>(i)]);
    };
    const double top = at(i0, j0) * (1.0 - fu) + at(i1, j0) * fu;
    const double bot = at(i0, j1) * (1.0 - fu) + at(i1, j1) * fu;
    return clamp01(top * (1.0 - fv) + bot * fv);
}

inline double bilinear(const std::vector<double> &g, int n, double x, double y)
{
    if (x < 0.0 || y < 0.0 || x > n - 1.0 || y > n - 1.0)
        return 0.0;
    const int i0 = std::min(static_cast<int>(x), n - 2);
    const int j0 = std::min(static_cast<int>(y), n - 2);
    const double fx = x - i0, fy = y - j0;
    const size_t o = static_cast<size_t>(j0) * n + i0;
    return (g[o] * (1.0 - fx) + g[o + 1] * fx) * (1.0 - fy) + (g[o + n] * (1.0 - fx) + g[o + n + 1] * fx) * fy;
}

// Mean energy per sample at radius k samples (each sample split linearly between the two nearest radii), k < n / 2.
// With spikes given, samples within `window` of a spike ray (and at least kMin out) are left out, so the result is
// the smooth halo between the spikes; a ring with under 30% of its samples left keeps the plain mean.
std::vector<double> radialMean(const std::vector<double> &g, int n, const std::vector<double> &spikeCos = {},
                               const std::vector<double> &spikeSin = {}, double window = 0.0, double kMin = 0.0)
{
    const int c = n / 2;
    const int nr = n / 2;
    const size_t nrs = static_cast<size_t>(nr);
    std::vector<double> sum(nrs, 0.0), cnt(nrs, 0.0), sumM(nrs, 0.0), cntM(nrs, 0.0);
    const bool masking = !spikeCos.empty();
    for (int j = 0; j < n; ++j)
    {
        const double dy = j - c;
        for (int i = 0; i < n; ++i)
        {
            const double dx = i - c;
            const double r = std::sqrt(dx * dx + dy * dy);
            const int k = static_cast<int>(r);
            if (k >= nr)
                continue;
            const double f = r - k;
            const double v = g[static_cast<size_t>(j) * n + i];
            bool open = true;
            if (masking && r >= kMin)
            {
                for (size_t s = 0; s < spikeCos.size() && open; ++s)
                    if (dx * spikeCos[s] + dy * spikeSin[s] > 0.0 && std::fabs(-dx * spikeSin[s] + dy * spikeCos[s]) <= window)
                        open = false;
            }
            sum[static_cast<size_t>(k)] += v * (1.0 - f);
            cnt[static_cast<size_t>(k)] += 1.0 - f;
            if (open)
            {
                sumM[static_cast<size_t>(k)] += v * (1.0 - f);
                cntM[static_cast<size_t>(k)] += 1.0 - f;
            }
            if (k + 1 < nr)
            {
                sum[static_cast<size_t>(k + 1)] += v * f;
                cnt[static_cast<size_t>(k + 1)] += f;
                if (open)
                {
                    sumM[static_cast<size_t>(k + 1)] += v * f;
                    cntM[static_cast<size_t>(k + 1)] += f;
                }
            }
        }
    }
    for (size_t k = 0; k < nrs; ++k)
    {
        if (masking && cntM[k] > 0.3 * cnt[k] && cntM[k] > 0.0)
            sum[k] = sumM[k] / cntM[k];
        else if (cnt[k] > 0.0)
            sum[k] /= cnt[k];
    }
    return sum;
}

inline double lerpAt(const std::vector<double> &v, double x)
{
    if (v.empty())
        return 0.0;
    if (x <= 0.0)
        return v.front();
    const double hi = static_cast<double>(v.size() - 1);
    if (x >= hi)
        return v.back();
    const size_t i = static_cast<size_t>(x);
    const double f = x - static_cast<double>(i);
    return v[i] * (1.0 - f) + v[i + 1] * f;
}

// Mean of v over [x0, x1] (in index units), by sampling.
inline double meanOver(const std::vector<double> &v, double x0, double x1)
{
    const int steps = std::clamp(static_cast<int>(std::ceil((x1 - x0) * 2.0)), 1, 256);
    double s = 0.0;
    for (int i = 0; i < steps; ++i)
        s += lerpAt(v, x0 + (x1 - x0) * (i + 0.5) / steps);
    return s / steps;
}

// Mean of v[k] * k^power over k in [lo, hi].
double anchorMean(const std::vector<double> &v, int lo, int hi, double power)
{
    lo = std::max(lo, 1);
    hi = std::min(hi, static_cast<int>(v.size()) - 1);
    double s = 0.0;
    int c = 0;
    for (int k = lo; k <= hi; ++k)
    {
        s += v[static_cast<size_t>(k)] * std::pow(static_cast<double>(k), power);
        ++c;
    }
    return c > 0 ? s / c : 0.0;
}

double axisFwhmSamples(const std::vector<double> &g, int n)
{
    const int c = n / 2;
    const double peak = g[static_cast<size_t>(c) * n + c];
    if (peak <= 0.0)
        return 0.0;
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    double sum = 0.0;
    for (const auto &d : dirs)
    {
        double prev = peak;
        double cross = n / 2 - 1.0;
        for (int k = 1; k < n / 2; ++k)
        {
            const double v = g[static_cast<size_t>(c + d[1] * k) * n + (c + d[0] * k)];
            if (v < 0.5 * peak)
            {
                // ln(v) is close to linear in r^2 across the half-maximum (exactly so for a Gaussian): a straight
                // line through the two samples reads ~1% wide at 8 samples per FWHM.
                const double r0s = static_cast<double>(k - 1) * (k - 1), r1s = static_cast<double>(k) * k;
                const double l0 = std::log(prev), l1 = std::log(std::max(v, 1e-300 * peak)), lh = std::log(0.5 * peak);
                cross = std::sqrt(r0s + (r1s - r0s) * (l0 - lh) / std::max(l0 - l1, 1e-300));
                break;
            }
            prev = v;
        }
        sum += cross;
    }
    return 2.0 * sum / 4.0;
}

// Band-mean of sinc^2(width * u / lambda), smoothed over u * [1/1.1, 1.1]: the envelope of the spike a straight
// obstruction of that width throws (flat inside lambda / width, 1 / (2 pi^2 x^2) on average beyond).
double slitEnvelope(double widthMm, double uArcsec, const std::vector<double> &lamNm)
{
    double sum = 0.0;
    int count = 0;
    for (double lam : lamNm)
    {
        const double xs = widthMm * (uArcsec / kArcsecPerRad) / (lam * 1e-6);
        for (int i = 0; i < 8; ++i)
        {
            const double x = xs * (1.0 / 1.1 + (1.1 - 1.0 / 1.1) * (i + 0.5) / 8.0);
            const double v = x < 1e-6 ? 1.0 : std::sin(kPi * x) / (kPi * x);
            sum += v * v;
            ++count;
        }
    }
    return count > 0 ? sum / count : 0.0;
}

// A spike beyond the measured radius. From a vane or strut of known width: amp * slitEnvelope. Otherwise (a mask's
// spike): b / u^2.
struct SpikeModel
{
    double widthMm = 0.0;
    double amp = 0.0;
    double b = 0.0;
    double eval(double uArcsec, const std::vector<double> &lamNm) const
    {
        return widthMm > 0.0 ? amp * slitEnvelope(widthMm, uArcsec, lamNm) : b / (uArcsec * uArcsec);
    }
    // Energy along the spike beyond rArcsec.
    double tail(double rArcsec, const std::vector<double> &lamNm) const
    {
        if (widthMm <= 0.0)
            return b / rArcsec;
        double lamMean = 0.0;
        for (double l : lamNm)
            lamMean += l / static_cast<double>(lamNm.size());
        const double knee = lamMean * 1e-6 / widthMm * kArcsecPerRad; // lambda / width
        if (rArcsec > 3.0 * knee)
            return eval(rArcsec, lamNm) * rArcsec; // the u^-2 regime
        // integral of sinc^2 over [0, inf) is knee / 2; take off the part inside r.
        double inside = 0.0;
        const int steps = 64;
        for (int i = 0; i < steps; ++i)
            inside += slitEnvelope(widthMm, rArcsec * (i + 0.5) / steps, lamNm) * rArcsec / steps;
        return amp * std::max(0.0, 0.5 * knee - inside);
    }
};

inline double angleDiffDeg(double a, double b)
{
    const double d = std::fabs(std::fmod(a - b, 360.0));
    return d > 180.0 ? 360.0 - d : d;
}

// The width of the vane or strut whose spike points along angleDeg; 0 if none does.
double spikeSourceWidth(const PsfOptics &o, double angleDeg)
{
    const double kTol = 1.5;
    if (o.vanes.count > 0 && o.vanes.widthMm > 0.0)
        for (int k = 0; k < o.vanes.count; ++k)
        {
            const double a = o.vanes.rotationDeg + 360.0 * k / o.vanes.count + 90.0;
            if (angleDiffDeg(a, angleDeg) < kTol || angleDiffDeg(a + 180.0, angleDeg) < kTol)
                return o.vanes.widthMm;
        }
    for (const PsfStrut &st : o.struts)
        if (st.widthMm > 0.0 && (angleDiffDeg(st.normalDeg, angleDeg) < kTol || angleDiffDeg(st.normalDeg + 180.0, angleDeg) < kTol))
            return st.widthMm;
    return 0.0;
}

PsfResult fail(const char *why)
{
    PsfResult r;
    r.ok = false;
    r.error = why;
    return r;
}

} // namespace

PsfBand PsfBand::mono(double nm)
{
    PsfBand b;
    b.wavelengthNm = {nm};
    b.weight = {1.0};
    return b;
}

PsfBand PsfBand::flat(double loNm, double hiNm, int count)
{
    PsfBand b;
    count = std::max(count, 1);
    for (int i = 0; i < count; ++i)
    {
        b.wavelengthNm.push_back(loNm + (hiNm - loNm) * (i + 0.5) / count);
        b.weight.push_back(1.0 / count);
    }
    return b;
}

namespace
{
// The geometric part of the pupil: the fraction of the sample that is open.
double pupilCoverage(const PsfOptics &o, double x, double y, double px)
{
    const double R = 0.5 * o.apertureMm;
    const double r = std::sqrt(x * x + y * y);
    double T = coverInside(r - R, px);
    if (T <= 0.0)
        return 0.0;
    if (o.obstruction > 0.0)
        T *= 1.0 - coverInside(r - o.obstruction * R, px);
    if (o.vanes.count > 0 && o.vanes.widthMm > 0.0)
    {
        const double h = 0.5 * o.vanes.widthMm;
        for (int k = 0; k < o.vanes.count; ++k)
        {
            const double a = o.vanes.rotationDeg * kDeg + 2.0 * kPi * k / o.vanes.count;
            const double ca = std::cos(a), sa = std::sin(a);
            const double along = x * ca + y * sa;
            const double perp = -x * sa + y * ca;
            const double ov = overlapLen(perp - 0.5 * px, perp + 0.5 * px, -h, h) / px;
            T *= 1.0 - ov * clamp01(along / px + 0.5);
        }
    }
    for (const PsfStrut &s : o.struts)
    {
        if (s.widthMm <= 0.0)
            continue;
        const double a = s.normalDeg * kDeg;
        const double d = x * std::cos(a) + y * std::sin(a) - s.offsetMm;
        const double h = 0.5 * s.widthMm;
        T *= 1.0 - overlapLen(d - 0.5 * px, d + 0.5 * px, -h, h) / px;
    }
    if (o.mask.kind != PsfMaskKind::None)
    {
        const double a = o.mask.rotationDeg * kDeg;
        const double ca = std::cos(a), sa = std::sin(a);
        const double mx = x * ca + y * sa;
        const double my = -x * sa + y * ca;
        if (o.mask.kind == PsfMaskKind::Bahtinov)
            T *= bahtinovTransmission(o.mask, mx, my, px);
        else
            T *= hexTransmission(o.mask, mx, my, px);
    }
    return T;
}

// The grey part: the amplitude transmission of the custom image.
inline double pupilGrey(const PsfOptics &o, double x, double y)
{
    if (o.transmission.width > 0 && o.transmission.height > 0 &&
        o.transmission.data.size() >= static_cast<size_t>(o.transmission.width) * static_cast<size_t>(o.transmission.height))
        return imageTransmission(o.transmission, x, y, o.apertureMm);
    return 1.0;
}
} // namespace

double psfPupilTransmission(const PsfOptics &o, double x, double y, double px)
{
    const double cov = pupilCoverage(o, x, y, px);
    return cov > 0.0 ? cov * pupilGrey(o, x, y) : 0.0;
}

double psfWavefrontWaves(const PsfOptics &o, double x, double y)
{
    const PsfZernike &z = o.zernike;
    const double R = 0.5 * o.apertureMm;
    const double rho2 = (x * x + y * y) / (R * R);
    const double rho = std::sqrt(rho2);
    const double t = std::atan2(y, x);
    const double kS3 = 1.7320508075688772, kS5 = 2.2360679774997897, kS6 = 2.4494897427831781, kS8 = 2.8284271247461901;
    double w = 0.0;
    w += z.defocus * kS3 * (2.0 * rho2 - 1.0);
    w += z.astigOblique * kS6 * rho2 * std::sin(2.0 * t);
    w += z.astigVertical * kS6 * rho2 * std::cos(2.0 * t);
    const double comaR = kS8 * (3.0 * rho2 * rho - 2.0 * rho);
    w += z.comaY * comaR * std::sin(t);
    w += z.comaX * comaR * std::cos(t);
    w += z.trefoilY * kS8 * rho2 * rho * std::sin(3.0 * t);
    w += z.trefoilX * kS8 * rho2 * rho * std::cos(3.0 * t);
    w += z.spherical * kS5 * (6.0 * rho2 * rho2 - 6.0 * rho2 + 1.0);
    return w;
}

PsfFineGrid psfDiffractionGrid(const PsfOptics &optics, const PsfBand &band, double scaleArcsec, int n)
{
    PsfFineGrid out;
    out.n = n;
    out.scaleArcsec = scaleArcsec;
    out.data.assign(static_cast<size_t>(n) * n, 0.0);
    if (!psfIsPow2(n) || band.wavelengthNm.empty() || scaleArcsec <= 0.0 || optics.apertureMm <= 0.0)
        return out;

    const PsfZernike &z = optics.zernike;
    const bool aberrated = z.defocus != 0.0 || z.astigOblique != 0.0 || z.astigVertical != 0.0 || z.comaY != 0.0 ||
                           z.comaX != 0.0 || z.trefoilY != 0.0 || z.trefoilX != 0.0 || z.spherical != 0.0;
    double wsum = 0.0;
    for (size_t w = 0; w < band.wavelengthNm.size(); ++w)
        wsum += (w < band.weight.size() ? band.weight[w] : 1.0);
    if (wsum <= 0.0)
        return out;

    const PsfFft2D fft(n);
    std::vector<std::complex<double>> buf(static_cast<size_t>(n) * n);
    const int c = n / 2;
    const double dTheta = scaleArcsec / kArcsecPerRad;
    double strehl = 0.0;
    double minNp = 1e300;
    for (size_t w = 0; w < band.wavelengthNm.size(); ++w)
    {
        const double lamNm = band.wavelengthNm[w];
        const double weight = (w < band.weight.size() ? band.weight[w] : 1.0) / wsum;
        if (weight <= 0.0 || lamNm <= 0.0)
            continue;
        const double dx = lamNm * 1e-6 / (n * dTheta); // mm per pupil sample
        const double np = optics.apertureMm / dx;
        minNp = std::min(minNp, np);
        const int hw = std::min(c - 1, static_cast<int>(std::ceil(0.5 * np)) + 2);
        const double phaseScale = 2.0 * kPi * z.referenceNm / lamNm;
        std::fill(buf.begin(), buf.end(), std::complex<double>(0.0, 0.0));
        const int rows = 2 * hw + 1;
        std::vector<double> rowT2(static_cast<size_t>(rows), 0.0), rowT(static_cast<size_t>(rows), 0.0);
        std::vector<double> rowRe(static_cast<size_t>(rows), 0.0), rowIm(static_cast<size_t>(rows), 0.0);
        psfParallelFor(rows, [&](int rr) {
            const int j = c - hw + rr;
            const double y = (j - c) * dx;
            double t2 = 0.0, t1 = 0.0, re = 0.0, im = 0.0;
            for (int i = c - hw; i <= c + hw; ++i)
            {
                const double x = (i - c) * dx;
                const double cov = pupilCoverage(optics, x, y, dx);
                if (cov <= 0.0)
                    continue;
                const double grey = pupilGrey(optics, x, y);
                const double T = cov * grey;
                if (T <= 0.0)
                    continue;
                double cr = T, ci = 0.0;
                if (aberrated)
                {
                    const double ph = phaseScale * psfWavefrontWaves(optics, x, y);
                    cr = T * std::cos(ph);
                    ci = T * std::sin(ph);
                }
                buf[static_cast<size_t>(j) * n + i] = {cr, ci};
                t2 += cov * grey * grey; // the energy through the sample: an edge sample is part open, not grey
                t1 += T;
                re += cr;
                im += ci;
            }
            rowT2[static_cast<size_t>(rr)] = t2;
            rowT[static_cast<size_t>(rr)] = t1;
            rowRe[static_cast<size_t>(rr)] = re;
            rowIm[static_cast<size_t>(rr)] = im;
        });
        double sT2 = 0.0, sT = 0.0, sRe = 0.0, sIm = 0.0;
        for (int rr = 0; rr < rows; ++rr)
        {
            sT2 += rowT2[static_cast<size_t>(rr)];
            sT += rowT[static_cast<size_t>(rr)];
            sRe += rowRe[static_cast<size_t>(rr)];
            sIm += rowIm[static_cast<size_t>(rr)];
        }
        if (sT2 <= 0.0)
            continue;
        strehl += weight * (sRe * sRe + sIm * sIm) / (sT * sT);
        fft.forward(buf.data());
        const double norm = weight / (static_cast<double>(n) * n * sT2);
        psfParallelFor(n, [&](int j) {
            const int sj = (j + c) & (n - 1);
            double *dst = out.data.data() + static_cast<size_t>(sj) * n;
            const std::complex<double> *src = buf.data() + static_cast<size_t>(j) * n;
            for (int i = 0; i < n; ++i)
            {
                const double re = src[i].real(), im = src[i].imag();
                dst[(i + c) & (n - 1)] += (re * re + im * im) * norm;
            }
        });
    }
    // The antialiased pupil is the true pupil box-filtered over one sample (across each edge), which multiplies the
    // image by sinc^2(r / n): undo it, or the wings come out up to 2.5x too faint towards the edge of the field.
    std::vector<double> gain(static_cast<size_t>(n), 1.0);
    for (int k = 1; k < n; ++k)
    {
        const double a = kPi * std::min(k, n / 2) / n;
        const double sc = std::sin(a) / a;
        gain[static_cast<size_t>(k)] = 1.0 / (sc * sc);
    }
    psfParallelFor(n, [&](int j) {
        const double dy = j - c;
        double *row = out.data.data() + static_cast<size_t>(j) * n;
        for (int i = 0; i < n; ++i)
        {
            const double dxs = i - c;
            row[i] *= lerpAt(gain, std::sqrt(dxs * dxs + dy * dy));
        }
    });
    out.strehl = strehl;
    out.minPupilSamples = minNp < 1e299 ? minNp : 0.0;
    return out;
}

std::vector<double> psfFindSpikes(const PsfFineGrid &grid)
{
    std::vector<double> found;
    const int n = grid.n;
    if (n < 64 || grid.data.empty())
        return found;
    const int c = n / 2;
    const double rf = n / 2 - 1.0;
    const double r1 = std::max(12.0, 0.12 * rf), r2 = 0.8 * rf;
    const int nb = 1440; // 0.25 degree bins
    std::vector<double> sum(static_cast<size_t>(nb), 0.0), cnt(static_cast<size_t>(nb), 0.0);
    for (int j = 0; j < n; ++j)
    {
        const double dy = j - c;
        for (int i = 0; i < n; ++i)
        {
            const double dx = i - c;
            const double r2s = dx * dx + dy * dy;
            if (r2s < r1 * r1 || r2s > r2 * r2)
                continue;
            double a = std::atan2(dy, dx) / kDeg;
            if (a < 0.0)
                a += 360.0;
            const double fb = a * nb / 360.0 - 0.5;
            const double fl = std::floor(fb);
            const double f = fb - fl;
            const int b0 = ((static_cast<int>(fl) % nb) + nb) % nb;
            const int b1 = (b0 + 1) % nb;
            // r^2 weighting: a spike's surface brightness falls as r^-2 across its (constant) width.
            const double v = grid.data[static_cast<size_t>(j) * n + i] * r2s;
            sum[static_cast<size_t>(b0)] += v * (1.0 - f);
            cnt[static_cast<size_t>(b0)] += 1.0 - f;
            sum[static_cast<size_t>(b1)] += v * f;
            cnt[static_cast<size_t>(b1)] += f;
        }
    }
    std::vector<double> h(static_cast<size_t>(nb), 0.0);
    for (int b = 0; b < nb; ++b)
        h[static_cast<size_t>(b)] = cnt[static_cast<size_t>(b)] > 0.0 ? sum[static_cast<size_t>(b)] / cnt[static_cast<size_t>(b)] : 0.0;
    std::vector<double> s(static_cast<size_t>(nb), 0.0);
    for (int b = 0; b < nb; ++b)
    {
        double a = 0.0;
        for (int d = -1; d <= 1; ++d)
            a += h[static_cast<size_t>((b + d + nb) % nb)];
        s[static_cast<size_t>(b)] = a / 3.0;
    }
    std::vector<double> sorted = s;
    std::nth_element(sorted.begin(), sorted.begin() + nb / 2, sorted.end());
    const double med = sorted[static_cast<size_t>(nb / 2)];
    const double top = *std::max_element(s.begin(), s.end());
    if (top <= 0.0 || med < 0.0)
        return found;
    const double thresh = med + std::max(3.0 * med, 0.08 * (top - med));
    const int kWin = 8; // +-2 degrees
    for (int b = 0; b < nb; ++b)
    {
        const double v = s[static_cast<size_t>(b)];
        if (v < thresh)
            continue;
        bool isMax = true;
        for (int d = -kWin; d <= kWin && isMax; ++d)
        {
            if (d == 0)
                continue;
            const double o = s[static_cast<size_t>((b + d + nb) % nb)];
            if (o > v || (o == v && d < 0))
                isMax = false;
        }
        if (!isMax)
            continue;
        // A spike is narrow: 6 degrees to either side the excess has at least halved. A coma flare is a broad lobe.
        const double e6a = s[static_cast<size_t>((b + 24) % nb)] - med, e6b = s[static_cast<size_t>((b - 24 + nb) % nb)] - med;
        if (e6a > 0.5 * (v - med) || e6b > 0.5 * (v - med))
            continue;
        double m0 = 0.0, m1 = 0.0;
        for (int d = -6; d <= 6; ++d)
        {
            const double e = std::max(0.0, h[static_cast<size_t>((b + d + nb) % nb)] - med);
            m0 += e;
            m1 += e * d;
        }
        double ang = (b + 0.5 + (m0 > 0.0 ? m1 / m0 : 0.0)) * 360.0 / nb;
        ang = std::fmod(ang + 360.0, 360.0);
        found.push_back(ang);
        if (found.size() >= 24)
            break;
    }
    std::sort(found.begin(), found.end());
    return found;
}

PsfResult buildPsf(const PsfBuildParams &p)
{
    const auto t0 = std::chrono::steady_clock::now();
    const int n = p.gridSize;
    if (!psfIsPow2(n) || n < 64)
        return fail("gridSize must be a power of two >= 64");
    if (p.optics.apertureMm <= 0.0 || p.plateScaleArcsec <= 0.0)
        return fail("aperture and plate scale must be positive");
    if (p.band.wavelengthNm.empty())
        return fail("empty band");
    double lamMin = 1e300, lamMax = 0.0, lamMean = 0.0;
    for (double l : p.band.wavelengthNm)
    {
        if (l <= 0.0)
            return fail("wavelengths must be positive");
        lamMin = std::min(lamMin, l);
        lamMax = std::max(lamMax, l);
        lamMean += l / static_cast<double>(p.band.wavelengthNm.size());
    }
    const double D = p.optics.apertureMm;
    const double lamOverD = lamMax * 1e-6 / D * kArcsecPerRad; // arcsec, longest wavelength
    const double tDiff = 0.5 * lamMin * 1e-6 / D * kArcsecPerRad;
    const double seeing = std::max(0.0, p.seeing.fwhmArcsec);
    const double target = seeing > 0.0 ? std::max(tDiff, seeing / 6.0) : tDiff;
    // S is capped so the grid always spans at least +-8 pixels: past the cap (a core thousands of times under a
    // pixel) M takes up the rest, and all but the middle of the seeing grid comes from the wing model.
    // S is also a multiple of the kernel oversampling, so every sub-pixel phase lands on a whole sample.
    const int os = std::clamp(p.oversample | 1, 1, 15);
    const int S = os * std::max(1, std::min(oddCeil(p.plateScaleArcsec / (target * os)), ((n / 16) / os) | 1));
    const double dDet = p.plateScaleArcsec / S;
    const int M = oddCeil(dDet / tDiff);
    const double dFine = dDet / M;
    const int c = n / 2;

    PsfFineGrid fine = psfDiffractionGrid(p.optics, p.band, dFine, n);
    if (fine.minPupilSamples < 8.0)
        return fail("pupil under 8 grid samples across: raise gridSize (pixels far finer than lambda / D)");

    PsfResult res;
    res.gridSize = n;
    res.subSamples = S;
    res.fineFactor = M;
    res.fineScaleArcsec = dFine;
    res.minPupilSamples = fine.minPupilSamples;
    res.strehl = fine.strehl;

    // ---- Wing model from the diffraction grid ----
    const int rfi = n / 2 - 1;
    std::vector<double> fineRad = radialMean(fine.data, n);
    const int aLo = static_cast<int>(kAnchorLo * rfi), aHi = static_cast<int>(kMeasuredFrac * rfi);
    const double rSpikeMin = 8.0 * lamOverD; // arcsec: inside this a spike is not told from the rings
    std::vector<double> sCos, sSin;

    std::vector<double> spikeAngles;
    std::vector<std::vector<double>> spikeLine; // per spike, energy per arcsec at u = k fine samples
    std::vector<SpikeModel> spikeModel;         // the spike beyond the fine grid, u in arcsec
    const std::vector<double> &lams = p.band.wavelengthNm;
    if (p.describeWings || M > 1)
    {
        spikeAngles = psfFindSpikes(fine);
        // Half-width of the strip a spike is summed over: 5 lambda / D holds 97% of the spike of a vane D / 3 long.
        const int W = std::max(2, static_cast<int>(std::ceil(5.0 * lamOverD / dFine)));
        for (double a : spikeAngles)
        {
            sCos.push_back(std::cos(a * kDeg));
            sSin.push_back(std::sin(a * kDeg));
        }
        if (!spikeAngles.empty())
            fineRad = radialMean(fine.data, n, sCos, sSin, W, rSpikeMin / dFine); // the halo between the spikes
        for (double angDeg : spikeAngles)
        {
            const double ca = std::cos(angDeg * kDeg), sa = std::sin(angDeg * kDeg);
            std::vector<double> line(static_cast<size_t>(rfi + 1), 0.0);
            for (int k = 1; k <= rfi; ++k)
            {
                double acc = 0.0;
                for (int t = -W; t <= W; ++t)
                {
                    const double v = bilinear(fine.data, n, c + k * ca - t * sa, c + k * sa + t * ca);
                    acc += v - lerpAt(fineRad, std::sqrt(static_cast<double>(k) * k + static_cast<double>(t) * t));
                }
                line[static_cast<size_t>(k)] = std::max(0.0, acc) / dFine;
            }
            SpikeModel model;
            model.b = anchorMean(line, aLo, aHi, 2.0) * dFine * dFine;
            model.widthMm = spikeSourceWidth(p.optics, angDeg);
            if (model.widthMm > 0.0)
            {
                // Fitted over the whole measured spike, not the outer anchor ring alone: the ring can sit on a null
                // of the envelope, where what is left in the strip is not the vane's light.
                double num = 0.0, den = 0.0;
                const int kLo = std::min(std::max(1, static_cast<int>(2.0 * rSpikeMin / dFine)), aLo);
                for (int k = kLo; k <= std::min(aHi, rfi); ++k)
                {
                    num += line[static_cast<size_t>(k)];
                    den += slitEnvelope(model.widthMm, k * dFine, lams);
                }
                if (den > 0.0)
                    model.amp = num / den;
                else
                    model.widthMm = 0.0;
            }
            spikeModel.push_back(model);
            spikeLine.push_back(std::move(line));
        }
    }

    double pA = anchorMean(fineRad, aLo, aHi, 3.0) * dFine; // halo p(r) = pA / r^3 per arcsec^2, r in arcsec

    // ---- Seeing grid ----
    std::vector<double> det;
    if (M == 1)
    {
        det = std::move(fine.data);
    }
    else
    {
        det.assign(static_cast<size_t>(n) * n, 0.0);
        const int hm = (M - 1) / 2;
        const int J = (n / 2 - 1 - hm) / M;
        psfParallelFor(n, [&](int j) {
            const int dy = j - c;
            for (int i = 0; i < n; ++i)
            {
                const int dx = i - c;
                double v = 0.0;
                if (std::abs(dx) <= J && std::abs(dy) <= J)
                {
                    const int fy = c + dy * M, fx = c + dx * M;
                    for (int yy = fy - hm; yy <= fy + hm; ++yy)
                    {
                        const double *row = fine.data.data() + static_cast<size_t>(yy) * n;
                        for (int xx = fx - hm; xx <= fx + hm; ++xx)
                            v += row[xx];
                    }
                }
                else
                {
                    const double x = dx * dDet, y = dy * dDet;
                    const double r = std::sqrt(x * x + y * y);
                    v = pA / (r * r * r) * dDet * dDet;
                    for (size_t s = 0; s < sCos.size(); ++s)
                    {
                        const double u = x * sCos[s] + y * sSin[s];
                        if (u <= 0.0)
                            continue;
                        const double t = -x * sSin[s] + y * sCos[s];
                        const double wt = 1.0 - std::fabs(t) / dDet;
                        if (wt > 0.0)
                            v += spikeModel[s].eval(u, lams) * dDet * wt;
                    }
                }
                det[static_cast<size_t>(j) * n + i] = v;
            }
        });
        std::vector<double>().swap(fine.data);
    }

    // The energy outside the det grid, from the same model. Nothing is rescaled: the fine grid is normalised by
    // the energy through the pupil, so every number downstream is a fraction of the whole PSF.
    const double rDet = (n / 2 - 1) * dDet;
    double tail = 2.0 * kPi * pA / rDet;
    for (const SpikeModel &m : spikeModel)
        tail += m.tail(rDet, lams);
    res.wings.energyBeyondGrid = tail;

    // ---- Moffat seeing ----
    const double fwSamples = seeing / dDet;
    if (fwSamples > 0.05)
    {
        const double beta = std::max(1.05, p.seeing.moffatBeta);
        const double alpha = fwSamples / (2.0 * std::sqrt(std::pow(2.0, 1.0 / beta) - 1.0));
        const double invA2 = 1.0 / (alpha * alpha);
        int ns = 1;
        if (fwSamples < 6.0)
            ns = std::min(33, static_cast<int>(std::ceil(8.0 / fwSamples)) | 1);
        const double rSub = std::max(4.0, 4.0 * fwSamples);
        std::vector<std::complex<double>> mk(static_cast<size_t>(n) * n);
        psfParallelFor(n, [&](int j) {
            const int dy = j < c ? j : j - n;
            for (int i = 0; i < n; ++i)
            {
                const int dx = i < c ? i : i - n;
                const double r2 = static_cast<double>(dx) * dx + static_cast<double>(dy) * dy;
                double v = 0.0;
                if (ns > 1 && r2 <= rSub * rSub)
                {
                    for (int sy = 0; sy < ns; ++sy)
                    {
                        const double yy = dy + (sy + 0.5) / ns - 0.5;
                        for (int sx = 0; sx < ns; ++sx)
                        {
                            const double xx = dx + (sx + 0.5) / ns - 0.5;
                            v += std::pow(1.0 + (xx * xx + yy * yy) * invA2, -beta);
                        }
                    }
                    v /= static_cast<double>(ns) * ns;
                }
                else
                {
                    v = std::pow(1.0 + r2 * invA2, -beta);
                }
                mk[static_cast<size_t>(j) * n + i] = {v, 0.0};
            }
        });
        double msum = 0.0;
        for (const auto &v : mk)
            msum += v.real();
        std::vector<std::complex<double>> img(static_cast<size_t>(n) * n);
        for (size_t k = 0; k < det.size(); ++k)
            img[k] = {det[k], 0.0};
        const PsfFft2D fft(n);
        fft.forward(mk.data());
        fft.forward(img.data());
        const double scale = 1.0 / (msum * static_cast<double>(n) * n);
        for (size_t k = 0; k < img.size(); ++k)
            img[k] *= mk[k];
        fft.inverse(img.data());
        for (size_t k = 0; k < det.size(); ++k)
            det[k] = std::max(0.0, img[k].real() * scale);
    }
    res.fwhmArcsec = axisFwhmSamples(det, n) * dDet;

    // ---- Sensor pixels ----
    const int hs = (S - 1) / 2;
    const int hMax = (n / 2 - 1 - hs) / S;
    if (hMax < 1)
        return fail("grid too small for this plate scale: raise gridSize");
    // The wide kernel stops where the grid stops being trusted: past that the folded-back wings draw a faint
    // axis-aligned cross (1e-7 of the peak) that a bright star would show.
    const int hWideMax = std::max(0, (static_cast<int>(kMeasuredFrac * (n / 2)) - hs) / S);
    const int hWide = p.wideSize > 0 ? std::min({(p.wideSize - 1) / 2, hMax, hWideMax}) : 0;
    const int hCoreMax = std::max(1, std::min((std::max(p.maxCoreSize, 3) - 1) / 2, hMax));
    const int hForced = p.coreSize > 0 ? std::max(0, std::min((p.coreSize - 1) / 2, hMax)) : -1;
    // pix holds the pixel integral at every sub-pixel phase: sample (x, y) is a whole pixel centred (x - hQ) / os
    // pixels from the source. os = 1: one sample per pixel.
    const int hP = std::max({hWide, hCoreMax, hForced});
    const int hQ = hP * os;
    const int kP = 2 * hQ + 1;
    const int stepS = S / os;
    std::vector<double> pix(static_cast<size_t>(kP) * kP, 0.0);
    psfParallelFor(kP, [&](int ky) {
        const int cy = c + (ky - hQ) * stepS;
        for (int kx = 0; kx < kP; ++kx)
        {
            const int cx = c + (kx - hQ) * stepS;
            double v = 0.0;
            for (int yy = cy - hs; yy <= cy + hs; ++yy)
            {
                const double *row = det.data() + static_cast<size_t>(yy) * n;
                for (int xx = cx - hs; xx <= cx + hs; ++xx)
                    v += row[xx];
            }
            pix[static_cast<size_t>(ky) * kP + kx] = v;
        }
    });
    // Energy in the (2h + 1)^2 pixels around a source at a pixel centre (the phase-0 samples).
    auto boxEnergy = [&](int h) {
        double e = 0.0;
        for (int y = -h; y <= h; ++y)
            for (int x = -h; x <= h; ++x)
                e += pix[static_cast<size_t>(hQ + y * os) * kP + (hQ + x * os)];
        return e;
    };
    int hCore = hForced;
    if (hCore < 0)
    {
        hCore = hCoreMax;
        for (int h = 1; h <= hCoreMax; ++h)
        {
            if (boxEnergy(h) >= p.coreEnergy)
            {
                hCore = h;
                break;
            }
        }
    }
    const double eCore = boxEnergy(hCore);
    if (!(eCore > 0.0))
        return fail("empty PSF");
    auto fillKernel = [&](PsfKernel &k, int h, double energy, int hZero) {
        const int hk = h * os;
        k.size = 2 * hk + 1;
        k.pixels = 2 * h + 1;
        k.oversample = os;
        k.plateScaleArcsec = p.plateScaleArcsec;
        k.halfExtentArcsec = (h + 0.5) * p.plateScaleArcsec;
        k.energyFraction = energy;
        k.data.assign(static_cast<size_t>(k.size) * k.size, 0.0f);
        float peak = 0.0f;
        for (int y = 0; y < k.size; ++y)
        {
            for (int x = 0; x < k.size; ++x)
            {
                if (hZero >= 0 && std::abs(y - hk) <= hZero * os && std::abs(x - hk) <= hZero * os)
                    continue;
                const float v = static_cast<float>(pix[static_cast<size_t>(y + hQ - hk) * kP + (x + hQ - hk)] / energy);
                k.data[static_cast<size_t>(y) * k.size + x] = v;
                peak = std::max(peak, v);
            }
        }
        return peak;
    };
    fillKernel(res.core, hCore, eCore, -1);
    res.coreFraction = eCore;
    if (hWide > hCore)
    {
        const double eWing = boxEnergy(hWide) - eCore;
        if (eWing > 0.0)
        {
            res.wingPeak = fillKernel(res.wide, hWide, eWing, hCore);
            res.wingFraction = eWing;
        }
    }
    res.coreWeight = res.coreFraction / (res.coreFraction + res.wingFraction);
    res.wingWeight = res.wingFraction / (res.coreFraction + res.wingFraction);

    // ---- Wing description ----
    if (p.describeWings)
    {
        PsfWings &w = res.wings;
        w.spikeSourceWidthMm.resize(spikeAngles.size());
        for (size_t s = 0; s < spikeAngles.size(); ++s)
            w.spikeSourceWidthMm[s] = spikeModel[s].widthMm;
        // The published halo leaves the spikes out as well (they are drawn from their line densities); after
        // seeing a spike is wider by about the seeing FWHM.
        const double stripArcsec = 5.0 * lamOverD + 1.5 * seeing;
        const std::vector<double> detRad = radialMean(det, n, sCos, sSin, stripArcsec / dDet, (rSpikeMin + 1.5 * seeing) / dDet);
        const int dLo = static_cast<int>(kAnchorLo * rfi), dHi = static_cast<int>(kMeasuredFrac * rfi);
        const double pDet = anchorMean(detRad, dLo, dHi, 3.0) * dDet;
        const double rMeasured = kMeasuredFrac * rfi * dDet;
        const double rSpikeMeasured = kMeasuredFrac * rfi * dFine;
        const double rMax = std::max(p.wingMaxRadiusArcsec > 0.0 ? p.wingMaxRadiusArcsec : 4096.0 * p.plateScaleArcsec,
                                     2.0 * rMeasured);
        const double r0 = 0.5 * dDet;
        const int nR = 96;
        const double stepLog = std::log(rMax / r0) / (nR - 1);
        const double halfStep = std::exp(0.5 * stepLog);
        w.radiusArcsec.resize(static_cast<size_t>(nR));
        w.radial.resize(static_cast<size_t>(nR));
        w.measuredRadiusArcsec = rMeasured;
        w.spikeWidthArcsec = std::sqrt(std::pow(2.0 * lamMean * 1e-6 / D * kArcsecPerRad, 2.0) + seeing * seeing);
        w.spikes.resize(spikeAngles.size());
        for (size_t s = 0; s < spikeAngles.size(); ++s)
        {
            w.spikes[s].angleDeg = spikeAngles[s];
            w.spikes[s].lineDensity.assign(static_cast<size_t>(nR), 0.0f);
        }
        for (int i = 0; i < nR; ++i)
        {
            const double r = r0 * std::exp(stepLog * i);
            w.radiusArcsec[static_cast<size_t>(i)] = static_cast<float>(r);
            double v;
            if (r <= rMeasured)
                v = meanOver(detRad, r / halfStep / dDet, r * halfStep / dDet) / (dDet * dDet);
            else
                v = pDet / (r * r * r);
            w.radial[static_cast<size_t>(i)] = static_cast<float>(v);
            for (size_t s = 0; s < spikeAngles.size(); ++s)
            {
                double l = 0.0;
                if (r > rSpikeMeasured)
                    l = spikeModel[s].eval(r, lams);
                else if (r >= rSpikeMin)
                    l = meanOver(spikeLine[s], r / 1.1 / dFine, r * 1.1 / dFine);
                w.spikes[s].lineDensity[static_cast<size_t>(i)] = static_cast<float>(l);
            }
        }
    }

    res.ok = true;
    res.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

PsfFieldSet buildPsfFieldSet(const PsfBuildParams &params, const PsfFieldAberration &field, int gridN, double aspect)
{
    PsfFieldSet set;
    gridN = std::max(1, gridN);
    set.gridN = gridN;
    PsfBuildParams p = params;
    if (p.coreSize <= 0)
    {
        // One size for the whole set, from the worst (corner) position, so a renderer can blend kernels.
        PsfBuildParams corner = params;
        corner.wideSize = 0;
        corner.describeWings = false;
        corner.optics.zernike.comaX += field.comaWaves;
        corner.optics.zernike.astigVertical += field.astigWaves;
        corner.optics.zernike.defocus += field.defocusWaves;
        const PsfResult r = buildPsf(corner);
        p.coreSize = r.ok ? r.core.pixels : params.maxCoreSize;
    }
    const double norm = std::sqrt(aspect * aspect + 1.0);
    for (int iy = 0; iy < gridN; ++iy)
    {
        for (int ix = 0; ix < gridN; ++ix)
        {
            const double fx = gridN > 1 ? (2.0 * ix / (gridN - 1) - 1.0) * aspect / norm : 0.0;
            const double fy = gridN > 1 ? (2.0 * iy / (gridN - 1) - 1.0) / norm : 0.0;
            const double h = std::sqrt(fx * fx + fy * fy);
            const double phi = std::atan2(fy, fx);
            PsfBuildParams q = p;
            PsfZernike &z = q.optics.zernike;
            z.comaX += field.comaWaves * h * std::cos(phi);
            z.comaY += field.comaWaves * h * std::sin(phi);
            z.astigVertical += field.astigWaves * h * h * std::cos(2.0 * phi);
            z.astigOblique += field.astigWaves * h * h * std::sin(2.0 * phi);
            z.defocus += field.defocusWaves * h * h;
            set.fieldX.push_back(fx);
            set.fieldY.push_back(fy);
            set.psf.push_back(buildPsf(q));
        }
    }
    return set;
}

} // namespace photo
