// Photo mode's camera (docs/subsystems/photo-mode.md, "The camera: frames, stacks, export"): what turns a finished
// exposure (satphoto::ExposureFrame, noise-free electrons) into what a camera would have recorded.
//
//   frame thread   SatelliteSim::photoPoll (every frame, after harnessTick): finishes an exposure that nobody waited
//                  for, runs a sequence of sub-exposures, uploads the worker's display image. The frame-complete hook
//                  copies the electrons and the frame's facts into a job. Nothing else happens on this thread.
//   worker thread  per sub: photo::simulateFrame (shot / dark / read noise, full well, gain, ADC, Bayer), the 16-bit
//                  FITS sub, calibration (bias, dark, demosaic), registration onto the first sub's sky grid from the
//                  known pointing, the running stack (photo::LiveStack); at the end the batch combine (mean or
//                  kappa-sigma clip with its rejected-light map); on request the FITS stack, the truth sidecar,
//                  statistics, PNGs.
//
// The sky and every source are already in the frame's electrons: SensorParams::skyEPerS stays 0.
// Control: satphoto::camera() (SatelliteSimPhotoExport.h); the harness command is `sensor cam`.

#include "SatelliteSimPhotoExport.h"

#include "SatelliteSimPhoto.h"
#include "photo/FitsWriter.h"
#include "version.h"
#include "photo/SensorModel.h"
#include "photo/Stack.h"
#include "photo/Wcs.h"

#include "stb_image_write.h" // the implementation lives in UIRenderer.cpp

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

using namespace satphoto;

namespace
{
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
const double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kJ2000Unix = 946728000.0; // 2000-01-01 12:00:00 UTC (the sim's clock is UTC)
constexpr int kDisplayMaxSide = 2048;      // the camera's display image (a 4096^2 upload is 268 MB a sub)

int workerThreads() { return (int)std::clamp(std::thread::hardware_concurrency(), 2u, 16u) - 1; }

template <class F> void parallelRows(int rows, int threads, F &&fn)
{
    threads = std::clamp(threads, 1, std::max(rows, 1));
    if (threads == 1)
    {
        fn(0, rows);
        return;
    }
    std::vector<std::thread> th;
    for (int t = 0; t < threads; ++t)
        th.emplace_back([&fn, rows, threads, t] { fn((int)((int64_t)rows * t / threads), (int)((int64_t)rows * (t + 1) / threads)); });
    for (std::thread &x : th) x.join();
}

// Sim time (J2000 s, UTC) -> "2036-03-20T02:00:00.000" or, for a folder name, "20360320_020000Z".
std::string utcStamp(double tJ2000, bool forFile)
{
    const double unixS = tJ2000 + kJ2000Unix;
    int64_t ms = (int64_t)std::floor(unixS * 1000.0 + 0.5);
    if (forFile) ms = (int64_t)std::floor(unixS + 0.5) * 1000;
    int64_t day = ms >= 0 ? ms / 86400000 : (ms - 86399999) / 86400000;
    const int64_t inDay = ms - day * 86400000;
    // Howard Hinnant's civil date from days since 1970-01-01.
    int64_t z = day + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)((int64_t)yoe + era * 400);
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    const int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += (m <= 2);
    const int hh = (int)(inDay / 3600000), mm = (int)(inDay / 60000 % 60), ss = (int)(inDay / 1000 % 60), frac = (int)(inDay % 1000);
    char buf[48];
    if (forFile) std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02dZ", y, m, d, hh, mm, ss);
    else std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03d", y, m, d, hh, mm, ss, frac);
    return buf;
}

// "05 34 31.94" / "+22 00 52.2": the OBJCTRA / OBJCTDEC convention of amateur capture software.
std::string sexagesimal(double v, bool hours)
{
    char buf[32];
    if (hours)
    {
        double h = std::fmod(v / 15.0 + 24.0, 24.0);
        int64_t cs = (int64_t)std::floor(h * 360000.0 + 0.5) % (24 * 360000);
        std::snprintf(buf, sizeof(buf), "%02d %02d %02d.%02d", (int)(cs / 360000), (int)(cs / 6000 % 60), (int)(cs / 100 % 60), (int)(cs % 100));
    }
    else
    {
        const char sign = v < 0.0 ? '-' : '+';
        int64_t ds = (int64_t)std::floor(std::abs(v) * 36000.0 + 0.5);
        std::snprintf(buf, sizeof(buf), "%c%02d %02d %02d.%01d", sign, (int)(ds / 36000), (int)(ds / 600 % 60), (int)(ds / 10 % 60), (int)(ds % 10));
    }
    return buf;
}

const char *trackingName(int t)
{
    switch (t)
    {
    case 0: return "fixed";
    case 1: return "altaz";
    case 2: return "equatorial";
    case 4: return "sun";
    default: return "satellite";
    }
}
const char *viewName(int v)
{
    static const char *n[6] = {"electrons", "raw", "stack", "rejected", "live", "live_rejected"};
    return n[std::clamp(v, 0, 5)];
}

// ── What the worker needs to know about one sub ───────────────────────────────────────────────────────────────────
struct FrameMeta
{
    uint64_t serial = 0;
    int index = 0; // within its sequence: the noise stream (seed, index)
    int w = 0, h = 0, bands = 1;
    photo::Instrument inst;
    int bin = 1;
    double scale = 1.0, focalPx = 1.0, bx = 0.0, by = 0.0; // arcsec / px, px / rad, the boresight's pixel (raster)
    FramePointing start, mid, end;
    double rollDeg = 0.0;
    int tracking = 2, trackSat = -1;
    double exposureS = 0.0, t0 = 0.0;
    bool live = false;
    double seeing = 0.0, sigmaPx = 0.0, skyMag = 99.0;
    bool extinction = true;
    double latDeg = 0.0, lonDeg = 0.0, heightM = 0.0;
    std::vector<photo::TruthStreak> streaks;
    std::vector<photo::TruthStar> stars;
    double starLimit = 99.0;
    std::vector<satphoto::HeaderCard> lightCards; // ExposureFrame::lightCards
    photo::SensorParams sp;
    std::string file; // the sub's FITS name in the folder; empty = not written as it is made
};

struct Axes
{
    glm::dvec3 x, y, z; // image right, image up, boresight (ECI), as PhotoState::basisAt builds them
};
Axes axesOf(const FramePointing &p)
{
    Axes a;
    a.z = raDecDir(p.raDeg, p.decDeg);
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), a.z);
    east = glm::length(east) > 1e-12 ? glm::normalize(east) : glm::dvec3(0.0, 1.0, 0.0);
    const glm::dvec3 north = glm::cross(a.z, east);
    const double c = std::cos(p.paDeg * kRadP), s = std::sin(p.paDeg * kRadP);
    a.y = north * c + east * s;
    a.x = glm::cross(a.z, a.y);
    return a;
}

photo::Wcs wcsOf(const FrameMeta &m)
{
    photo::WcsParams p;
    p.raDeg = m.mid.raDeg;
    p.decDeg = m.mid.decDeg;
    p.rollDeg = m.mid.paDeg;
    p.arcsecPerPixel = m.scale;
    p.width = m.w;
    p.height = m.h;
    photo::Wcs w = photo::Wcs::fromBoresight(p);
    w.crpix[0] = m.bx + 0.5; // set here: WcsParams reads a negative CRPIX (a window far off-axis) as "the centre"
    w.crpix[1] = (double)m.h - m.by + 0.5;
    return w;
}

// The header an astronomer's tools expect. kind: 0 a raw sub (ADU), 1 a stack, 2 the rejected-light map.
photo::FitsHeader headerOf(const FrameMeta &m, int kind, const CameraSettings &s, int nCombined, double totalExposureS,
                           bool batch)
{
    photo::FitsHeader h;
    const photo::Instrument &I = m.inst;
    h.setString("ORIGIN", "Sat Light Sim");
    h.setString("SWCREATE", std::string("Sat Light Sim ") + APP_VERSION, "simulated data");
    h.setString("SIMVER", APP_VERSION, "simulator version");
    h.setBool("SIMULATE", true, "every photon in this file is simulated");
    h.setString("IMAGETYP", kind == 0 ? "Light Frame" : (kind == 1 ? "Master Light" : "Rejected Light"));
    h.setString("DATE-OBS", utcStamp(m.t0, false), "UTC START of the exposure (sim clock)");
    h.setString("DATE-AVG", utcStamp(m.t0 + 0.5 * m.exposureS, false), "UTC mid-exposure; the WCS is for this moment");
    h.setString("TIMESYS", "UTC");
    h.setReal("MJD-OBS", (m.t0 + kJ2000Unix) / 86400.0 + 40587.0, "[d] MJD of DATE-OBS");
    h.setReal("EXPTIME", kind == 0 ? m.exposureS : totalExposureS, kind == 0 ? "[s]" : "[s] summed over the subs");
    if (kind != 0)
    {
        h.setReal("SUBEXP", m.exposureS, "[s] one sub-exposure");
        h.setInt("NCOMBINE", nCombined, "subs combined");
        h.setString("COMBINE", !batch ? "live-sigma-clip" : (s.combine == CameraCombine::Mean ? "mean" : "sigma-clip"));
        h.setReal("KAPPA", s.kappa, "clip threshold (sigma)");
        h.setString("ALIGN", s.align == CameraAlign::Sky ? "sky" : "sensor", "sky = registered on the first sub's WCS");
        h.setString("BUNIT", "electron", kind == 1 ? "per sub, bias and dark removed" : "summed over the subs");
    }
    else
    {
        h.setString("BUNIT", "adu");
        h.setInt("FRAMEIDX", m.index, "index in its sequence: noise stream (SEED, FRAMEIDX)");
    }
    h.setString("INSTRUME", I.id, "instrument preset (data/instruments.json)");
    h.setString("TELESCOP", I.name);
    h.setReal("FOCALLEN", I.focalMm, "[mm]");
    h.setReal("APTDIA", I.apertureMm, "[mm]");
    h.setReal("APTAREA", I.effectiveAreaM2() * 1e6, "[mm^2] collecting area");
    h.setReal("XPIXSZ", I.pixelUm * m.bin, "[um] after binning");
    h.setReal("YPIXSZ", I.pixelUm * m.bin, "[um] after binning");
    h.setInt("XBINNING", m.bin);
    h.setInt("YBINNING", m.bin);
    h.setReal("PIXSCALE", m.scale, "[arcsec/px]");
    std::string filter = I.filter;
    if (filter.empty())
        for (const photo::InstrumentBand &b : I.bands) filter += b.name;
    if (I.solarNd > 0.0) filter += " + solar";
    h.setString("FILTER", filter);
    if (I.solarNd > 0.0) h.setReal("SOLARND", I.solarNd, "solar filter's density: 10^-ND of the light");
    h.setReal("SITELAT", m.latDeg, "[deg] geocentric latitude (spherical Earth)");
    h.setReal("SITELONG", m.lonDeg, "[deg] east positive");
    h.setReal("SITEELEV", m.heightM, "[m] above the 6371 km sphere");
    h.setString("OBJCTRA", sexagesimal(m.mid.raDeg, true), "boresight, J2000");
    h.setString("OBJCTDEC", sexagesimal(m.mid.decDeg, false), "boresight, J2000");
    h.setReal("RA", m.mid.raDeg, "[deg] boresight");
    h.setReal("DEC", m.mid.decDeg, "[deg] boresight");
    h.setReal("POSANGLE", m.mid.paDeg, "[deg] image-up, north through east");
    h.setString("TRACKING", trackingName(m.tracking), "fixed | altaz | equatorial | satellite | sun");
    if (m.tracking == 3) h.setInt("TRACKSAT", m.trackSat, "roster index of the tracked satellite");
    h.setReal("SEEING", m.seeing, "[arcsec] FWHM");
    h.setReal("SKYMAG", m.skyMag, "[mag/arcsec^2] sky at the centre");
    h.setBool("EXTINCT", m.extinction, "atmospheric extinction applied");
    h.setReal("GAIN", m.sp.gainEPerAdu, "[e-/adu]");
    h.setReal("EGAIN", m.sp.gainEPerAdu, "[e-/adu]");
    h.setReal("RDNOISE", m.sp.readNoiseE, "[e-]");
    h.setReal("DARKCUR", m.sp.darkEPerS, "[e-/px/s]");
    h.setReal("FULLWELL", m.sp.fullWellE, "[e-]");
    h.setReal("PEDESTAL", m.sp.biasAdu, "[adu] bias offset");
    h.setInt("BITDEPTH", m.sp.bitDepth);
    h.setInt("SEED", (long long)m.sp.seed, "noise seed of the sequence");
    if (kind == 0 && m.sp.bayerRggb)
    {
        h.setString("BAYERPAT", photo::bayerPatternBottomUp(m.h), "as stored: FITS row 1 (the bottom) first");
        h.setInt("XBAYROFF", 0);
        h.setInt("YBAYROFF", 0);
        h.setString("ROWORDER", "BOTTOM-UP");
    }
    for (const satphoto::HeaderCard &c : m.lightCards) // what light the frame holds, its background and limit
        c.kind == 0 ? h.setString(c.key, c.s, c.comment)
                    : c.kind == 1 ? h.setReal(c.key, c.v, c.comment) : c.kind == 2 ? h.setBool(c.key, c.v != 0.0, c.comment) : h.setInt(c.key, (long long)c.v, c.comment);
    wcsOf(m).writeCards(h);
    return h;
}

// Bilinear demosaic of an RGGB mosaic (R at the raster's top-left pixel) into three planes of electrons.
void demosaicRggb(const uint16_t *adu, int w, int h, double bias, double gain, double darkE, float *out, int threads)
{
    const size_t n = (size_t)w * h;
    parallelRows(h, threads, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x)
            {
                double sum[3] = {0, 0, 0}, wsum[3] = {0, 0, 0};
                for (int dy = -1; dy <= 1; ++dy)
                {
                    const int yy = y + dy;
                    if (yy < 0 || yy >= h) continue;
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int xx = x + dx;
                        if (xx < 0 || xx >= w) continue;
                        const int c = (yy & 1) ? ((xx & 1) ? 2 : 1) : ((xx & 1) ? 1 : 0);
                        const double wt = (double)((2 - std::abs(dx)) * (2 - std::abs(dy)));
                        sum[c] += wt * (double)adu[(size_t)yy * w + xx];
                        wsum[c] += wt;
                    }
                }
                for (int c = 0; c < 3; ++c)
                    out[(size_t)c * n + (size_t)y * w + x] = (float)((sum[c] / std::max(wsum[c], 1.0) - bias) * gain - darkE);
            }
    });
}

// Sub k onto the reference sub's grid: out(p) = in(H p) x |dH|, bilinear. Both frames are gnomonic about their own
// boresight, so H is the homography of the rotation between their axes and |dH| = 1 / v.z^3 (det of a rotation = 1).
// A pixel whose source falls outside sub k is NaN. Returns false (and writes nothing) when H is the identity to 0.01 px.
bool registerOnto(const FrameMeta &ref, const FrameMeta &k, const float *in, float *out, int planes, int threads)
{
    const Axes R = axesOf(ref.mid), K = axesOf(k.mid);
    double M[3][3];
    const glm::dvec3 rc[3] = {R.x, R.y, R.z}, kc[3] = {K.x, K.y, K.z};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) M[i][j] = glm::dot(kc[i], rc[j]);
    const int w = ref.w, h = ref.h;
    const double f = ref.focalPx;
    auto map = [&](double px, double py, double &sx, double &sy, double &jac) {
        const double X = (px - ref.bx) / f, Y = -(py - ref.by) / f;
        const double vx = M[0][0] * X + M[0][1] * Y + M[0][2], vy = M[1][0] * X + M[1][1] * Y + M[1][2],
                     vz = M[2][0] * X + M[2][1] * Y + M[2][2];
        if (vz <= 1e-6) return false;
        sx = k.bx + k.focalPx * vx / vz;
        sy = k.by - k.focalPx * vy / vz;
        jac = (k.focalPx * k.focalPx) / (f * f) / (vz * vz * vz);
        return true;
    };
    double worst = 0.0;
    for (int c = 0; c < 4; ++c)
    {
        const double px = (c & 1) ? w : 0.0, py = (c & 2) ? h : 0.0;
        double sx, sy, j;
        if (!map(px, py, sx, sy, j)) worst = 1e9;
        else worst = std::max(worst, std::max(std::abs(sx - px), std::abs(sy - py)));
    }
    if (worst < 0.01) return false;
    const size_t n = (size_t)w * h;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    parallelRows(h, threads, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < w; ++x)
            {
                double sx, sy, jac;
                const size_t o = (size_t)y * w + x;
                bool ok = map(x + 0.5, y + 0.5, sx, sy, jac);
                sx -= 0.5;
                sy -= 0.5;
                const int ix = (int)std::floor(sx), iy = (int)std::floor(sy);
                if (!ok || ix < 0 || iy < 0 || ix + 1 >= k.w || iy + 1 >= k.h)
                {
                    for (int p = 0; p < planes; ++p) out[(size_t)p * n + o] = nan;
                    continue;
                }
                const double fx = sx - ix, fy = sy - iy;
                const double w00 = (1 - fx) * (1 - fy) * jac, w10 = fx * (1 - fy) * jac, w01 = (1 - fx) * fy * jac, w11 = fx * fy * jac;
                const size_t i0 = (size_t)iy * k.w + ix;
                for (int p = 0; p < planes; ++p)
                {
                    const float *s = in + (size_t)p * ((size_t)k.w * k.h) + i0;
                    out[(size_t)p * n + o] = (float)(w00 * s[0] + w10 * s[1] + w01 * s[k.w] + w11 * s[k.w + 1]);
                }
            }
    });
    return true;
}

// Auto levels of a camera image: black = the median (the darkest percent when the background varies by more than 10 x
// its shot noise), white = black + the larger of 4 x (99.9th percentile - black) and 20 robust sigma. The noise is the floor (not 200 sqrt(black) as for the noise-free target), so a raw sub shows its
// grain and a map that is zero almost everywhere (the rejected light) is not stretched into its rounding.
void levelsOf(const float *p, size_t n, float &black, float &white)
{
    const size_t step = std::max<size_t>(1, n / 500000);
    std::vector<float> s;
    s.reserve(n / step + 1);
    for (size_t i = 0; i < n; i += step)
        if (std::isfinite(p[i])) s.push_back(p[i]);
    if (s.empty())
    {
        black = 0.0f, white = 1.0f;
        return;
    }
    std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
    const double med = s[s.size() / 2];
    std::nth_element(s.begin(), s.begin() + s.size() / 100, s.end());
    const double p01 = s[s.size() / 100];
    const size_t hi = std::min(s.size() - 1, (size_t)(0.999 * (double)s.size()));
    std::nth_element(s.begin(), s.begin() + hi, s.end());
    const double p999 = s[hi];
    for (float &v : s) v = (float)std::abs((double)v - med);
    std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
    const double sigma = 1.4826 * s[s.size() / 2];
    // A frame whose background varies far beyond its noise (twilight's gradient, a lit horizon, the ground) is black at
    // its darkest percent, not its median: the median put the darker half of the sky, and every streak on it, below
    // black (issue_20261212_193019), and a frame mostly at the clip level had black = white.
    const double base = (med - p01) > 10.0 * std::sqrt(std::max(med, 1.0)) ? p01 : med;
    black = (float)base;
    white = (float)(base + std::max({4.0 * (p999 - base), 20.0 * sigma, 1e-6}));
}

nlohmann::json rectStats(const float *p, int W, int H, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) x = 0, y = 0, w = W, h = H;
    const int x0 = std::clamp(x, 0, W), x1 = std::clamp(x + w, 0, W), y0 = std::clamp(y, 0, H), y1 = std::clamp(y + h, 0, H);
    double sum = 0.0, sum2 = 0.0, mn = 1e300, mx = -1e300;
    size_t n = 0;
    for (int yy = y0; yy < y1; ++yy)
        for (int xx = x0; xx < x1; ++xx)
        {
            const double v = p[(size_t)yy * W + xx];
            if (!std::isfinite(v)) continue;
            sum += v, sum2 += v * v, mn = std::min(mn, v), mx = std::max(mx, v), ++n;
        }
    const double mean = n ? sum / (double)n : 0.0;
    const double var = n > 1 ? std::max(0.0, (sum2 - (double)n * mean * mean) / (double)(n - 1)) : 0.0;
    return {{"n", n}, {"mean", mean}, {"var", var}, {"min", n ? mn : 0.0}, {"max", n ? mx : 0.0}, {"sum", sum}};
}

// ── The display's arithmetic on the CPU (sensor_view.frag's, for a saved picture) ─────────────────────────────────
double srgbEnc(double l)
{
    l = std::clamp(l, 0.0, 1.0);
    return l < 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
}
double srgbDec(double e)
{
    e = std::clamp(e, 0.0, 1.0);
    return e < 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
}
// One pixel as the screen shows it, 8-bit sRGB: e = its electrons per band (bands 1: e[0]), wc = its clipped weight
// (clipWeight; 0 without a neutral clip level). The same steps as sensor_view.frag, then the screen's sRGB encode.
void displayPixel(const DisplayShown &d, const double e[3], double wc, uint8_t out[3])
{
    double v[3];
    double cL = 0.0;
    if (wc > 0.0)
        for (int b = 0; b < 3; ++b) cL = std::max(cL, (d.neutralClipE - d.blackE[b]) / std::max((double)d.whiteE[b] - d.blackE[b], 1e-12));
    for (int b = 0; b < 3; ++b)
    {
        const int s = d.bands == 3 ? b : 0;
        v[b] = (1.0 - wc) * (e[s] - d.blackE[s]) / std::max((double)d.whiteE[s] - d.blackE[s], 1e-12) + wc * cL;
        v[b] = std::max(v[b], 0.0);
    }
    double lin[3];
    if (d.levels.asShotCurve)
        for (int b = 0; b < 3; ++b) lin[b] = std::clamp(v[b], 0.0, 1.0);
    else
    {
        displayStretch(v, d.beta, d.linked);
        for (int b = 0; b < 3; ++b) lin[b] = std::pow(std::clamp(v[b], 0.0, 1.0), 2.2);
    }
    const double gi = 1.0 / std::max((double)d.levels.gamma, 1e-3);
    for (int b = 0; b < 3; ++b)
    {
        double enc = srgbEnc(lin[b]);
        if (std::abs(gi - 1.0) > 1e-4) enc = std::pow(enc, gi);
        out[b] = (uint8_t)std::lround(255.0 * std::clamp(enc, 0.0, 1.0));
    }
}
// The bands' daylight balance over the smallest (the levels' axis: x = e x wbN / clip). Mono: 1.
void balanceNorm(const double wb[3], int bands, double out[3])
{
    double m = 1e300;
    for (int b = 0; b < bands; ++b) m = std::min(m, wb[b] > 0.0 ? wb[b] : 1e300);
    for (int b = 0; b < 3; ++b) out[b] = (bands == 3 && m < 1e300 && wb[b] > 0.0) ? wb[b] / m : 1.0;
}
int histBin(double x)
{
    if (!(x > 0.0)) return 0;
    return std::clamp((int)(histAxis(x) * kHistBins), 0, kHistBins - 1);
}
// The histogram of planar electrons (w x h, every `step`-th pixel), on the levels' axis.
void histogramOf(const float *p, size_t n, size_t stride, int planes, size_t step, double clipE, const double wbN[3], int threads,
                 DisplayHistogram &H)
{
    H.bands = planes;
    H.clipE = clipE;
    for (int b = 0; b < 3; ++b) H.wb[b] = wbN[b];
    H.counts.assign((size_t)planes * kHistBins, 0u);
    H.maxBand.assign(kHistBins, 0u);
    H.clipped = 0;
    H.clippedSamples = 0;
    H.pixels = 0;
    const size_t m = (n + step - 1) / step;
    const double inv = clipE > 0.0 ? 1.0 / clipE : 0.0;
    const double clipAt = clipE * (1.0 - 1e-6);
    std::mutex hm;
    const int chunks = std::max(1, threads) * 8;
    parallelRows(chunks, threads, [&](int r0, int r1) {
        const size_t i0 = m * (size_t)r0 / (size_t)chunks, i1 = m * (size_t)r1 / (size_t)chunks;
        std::vector<uint32_t> c((size_t)planes * kHistBins, 0u), mx(kHistBins, 0u);
        uint64_t clipped = 0, px = 0, clippedS = 0;
        for (size_t k = i0; k < i1; ++k)
        {
            const size_t i = k * step;
            double xm = -1e300, em = -1e300;
            bool ok = true;
            for (int b = 0; b < planes; ++b) ok = ok && std::isfinite(p[(size_t)b * stride + i]);
            if (!ok) continue;
            for (int b = 0; b < planes; ++b)
            {
                const double e = p[(size_t)b * stride + i];
                const double x = e * wbN[b] * inv;
                ++c[(size_t)b * kHistBins + (size_t)histBin(x)];
                xm = std::max(xm, x), em = std::max(em, e);
                if (clipE > 0.0 && e >= clipAt) ++clippedS;
            }
            ++mx[(size_t)histBin(xm)];
            ++px;
            if (clipE > 0.0 && em >= clipAt) ++clipped;
        }
        std::lock_guard<std::mutex> lk(hm);
        for (size_t q = 0; q < c.size(); ++q) H.counts[q] += c[q];
        for (size_t q = 0; q < mx.size(); ++q) H.maxBand[q] += mx[q];
        H.clipped += clipped, H.pixels += px, H.clippedSamples += clippedS;
    });
    H.sampled = step > 1;
    H.valid = true;
}

struct Job
{
    enum Kind
    {
        Reset,
        Frame,
        Combine,
        Export,
        Display,
        Stats,
        Png,
        Bench,
        Picture
    } kind = Frame;
    uint64_t id = 0;
    std::vector<float> electrons;
    FrameMeta m;
    CameraSettings s;
    std::string folder, path;
    int subsWanted = 1;
    int what = 0, x = 0, y = 0, w = 0, h = 0;
    double black = kNaN, white = kNaN, beta = 50.0;
    bool linked = false;
    DisplayShown disp; // Picture: the rendering and levels as shown
    std::unique_ptr<float[]> rgba; // Picture of the Ideal view: its target's CPU copy, RGBA, w x h (not zero-filled first)
};

struct Cam
{
    Camera api;

    // ── Frame thread ──
    bool enabled = false, hooked = false;
    uint64_t polledSerial = 0;
    struct Seq
    {
        bool request = false, active = false, stop = false, live = false;
        int n = 0, started = 0, delivered = 0;
        double gap = 0.0, sub = 0.0, t0 = 0.0;
        glm::dvec3 zEci{0.0, 0.0, 1.0}, zEnu{0.0, 0.0, 1.0};
    } seq;
    int sessW = 0, sessH = 0, sessBands = 0;
    bool sessOpen = false; // a session exists on the worker (the next single exposure starts a new one)
    std::string folder;
    std::atomic<int> viewSrc{0};
    double deliverMs = 0.0, deliverMaxMs = 0.0, uploadMs = 0.0, uploadMaxMs = 0.0, frameGapMaxMs = 0.0;
    Clock::time_point lastPoll;
    bool havePoll = false;
    // The display image: what recordPhotoView samples instead of the target.
    VkDevice device = VK_NULL_HANDLE;
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation imgMem = VK_NULL_HANDLE;
    VkImageView imgView = VK_NULL_HANDLE;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation stagingMem = VK_NULL_HANDLE;
    void *stagingMap = nullptr;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet descSet = VK_NULL_HANDLE;
    int gpuW = 0, gpuH = 0, gpuBands = 1, gpuSrc = 0;
    float gpuBlack[3] = {0, 0, 0}, gpuWhite[3] = {1, 1, 1};
    float gpuClipE = 0.0f; // > 0: the image's alpha is the clipped weight (buildDisplay)
    uint64_t uploadedSerial = 0;
    // The display (photo-mode.md "Display: as shot, auto, manual"): the rendering, the manual levels, what was shown
    // last frame, the uploaded image's clip level and histogram, the Ideal view's histogram (sampled on this thread).
    DisplayMode dispMode = DisplayMode::Auto;
    bool dispChosen = false;
    DisplayLevels manual;
    DisplayShown shownNow;
    double gpuClipLevel = 0.0;
    DisplayHistogram gpuHist, idealHist;
    double idealHistClip = -1.0;
    const float *idealPx = nullptr; // DisplayInputs::idealRgba of the last frame (its exposure: shownNow.serial)
    int idealW = 0, idealH = 0, idealBands = 1;
    std::atomic<int> picturesPending{0};

    // ── Shared (mu) ──
    mutable std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> q;
    bool quit = false;
    int busy = 0;
    uint64_t nextId = 1;
    std::map<uint64_t, nlohmann::json> results;
    CameraStatus st; // the worker's part
    std::vector<float> disp; // RGBA
    int dispW = 0, dispH = 0, dispBands = 1, dispSrc = 0;
    float dispBlack[3] = {0, 0, 0}, dispWhite[3] = {1, 1, 1};
    float dispClipE = 0.0f;
    double dispClipLevel = 0.0;
    DisplayHistogram dispHist;
    uint64_t dispSerial = 0;
    std::thread th;

    // ── Worker only ──
    struct Session
    {
        int w = 0, h = 0, planes = 1;
        size_t count = 0;
        CameraSettings s;
        std::string folder;
        FrameMeta ref;
        bool haveRef = false, keepSubs = true;
        std::vector<FrameMeta> metas;
        std::vector<float> rawE; // the last sub, calibrated, before registration
        photo::RawFrame lastRaw;
        photo::LiveStack live;
        std::vector<std::vector<float>> subs;
        std::vector<float> stack, rejected;
        bool batch = false;
        double totalExposureS = 0.0;
        std::vector<std::string> files;
    } S;

    ~Cam() { stopWorker(); }
    void stopWorker()
    {
        {
            std::lock_guard<std::mutex> lk(mu);
            quit = true;
        }
        cv.notify_all();
        if (th.joinable()) th.join();
    }
    uint64_t post(Job &&j, bool wantResult)
    {
        std::lock_guard<std::mutex> lk(mu);
        if (!th.joinable())
        {
            quit = false;
            th = std::thread([this] { workerMain(); });
        }
        if (wantResult) j.id = nextId++;
        const uint64_t id = j.id;
        q.push_back(std::move(j));
        cv.notify_all();
        return id;
    }
    void workerMain();
    void run(Job &j, nlohmann::json &res);
    void runFrame(Job &j);
    void runCombine(const Job &j);
    void runExport(nlohmann::json &res);
    void buildDisplay();
    bool source(int what, const float *&p, int &planes) const;
    double clipE(int what) const;
    double clipLevel() const;
    void runPicture(const Job &j, nlohmann::json &res);
    bool writeFile(const std::string &name, const photo::FitsImageView &v, const photo::FitsHeader &h);
    void fail(const std::string &m)
    {
        Log::line("photo camera: " + m);
        std::lock_guard<std::mutex> lk(mu);
        st.lastError = m;
    }
};
Cam &cam()
{
    static Cam c;
    return c;
}

void Cam::workerMain()
{
    for (;;)
    {
        Job j;
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [this] { return quit || !q.empty(); });
            if (quit) return;
            j = std::move(q.front());
            q.pop_front();
            ++busy;
        }
        nlohmann::json res = nlohmann::json::object();
        try
        {
            run(j, res);
        }
        catch (const std::exception &e)
        {
            res["error"] = e.what();
            fail(e.what());
        }
        {
            std::lock_guard<std::mutex> lk(mu);
            --busy;
            if (j.id) results[j.id] = std::move(res);
        }
    }
}

// raw | stack | rejected | live | live_rejected -> the image, planar electrons.
bool Cam::source(int what, const float *&p, int &planes) const
{
    planes = S.planes;
    switch (what)
    {
    case 1: p = S.rawE.data(); return !S.rawE.empty();
    case 2: p = S.batch ? S.stack.data() : S.live.mean().data(); return S.batch ? !S.stack.empty() : S.live.frames() > 0;
    case 3: p = S.batch ? S.rejected.data() : S.live.rejected().data(); return S.batch ? !S.rejected.empty() : S.live.frames() > 0;
    case 4: p = S.live.mean().data(); return S.live.frames() > 0;
    case 5: p = S.live.rejected().data(); return S.live.frames() > 0;
    default: return false;
    }
}

// The calibrated electrons a clipped raw sample reads in view `what`: (the ADU ceiling - pedestal) x gain - the mean
// dark, the ceiling being the full well's code or the ADC's last, whichever is lower (photo::simulateFrame). 0 = none
// (a mono image, the rejected-light maps). A colour pixel at it in any band is shown neutral (photo-mode.md
// "Highlights": a raw converter's clip, not the hue of the bands that did not clip).
double Cam::clipE(int what) const
{
    if (S.planes != 3 || what == 3 || what == 5) return 0.0;
    return clipLevel();
}
// The same for any sensor (mono included): the levels' axis and the as-shot white (photo-mode.md "Display").
double Cam::clipLevel() const
{
    if (S.metas.empty()) return 0.0;
    const FrameMeta &m = S.metas.back();
    const photo::SensorParams &sp = m.sp;
    const double ceil = std::min((double)((1u << sp.bitDepth) - 1u), std::floor(sp.biasAdu + sp.fullWellE / sp.gainEPerAdu + 0.5));
    return std::max(0.0, (ceil - sp.biasAdu) * sp.gainEPerAdu - sp.darkEPerS * m.exposureS);
}

bool Cam::writeFile(const std::string &name, const photo::FitsImageView &v, const photo::FitsHeader &h)
{
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(S.folder), ec);
    std::string err;
    if (!photo::fitsWrite(std::filesystem::path(S.folder) / name, v, h, &err))
    {
        fail("cannot write " + name + ": " + err);
        return false;
    }
    if (std::find(S.files.begin(), S.files.end(), name) == S.files.end()) S.files.push_back(name);
    std::lock_guard<std::mutex> lk(mu);
    st.files = S.files;
    return true;
}

void Cam::runFrame(Job &j)
{
    FrameMeta &m = j.m;
    const int threads = workerThreads();
    m.sp.threads = threads;
    const size_t n = (size_t)m.w * m.h;
    const int planes = m.bands; // a Bayer mosaic is demosaiced back to three
    if (S.w != m.w || S.h != m.h || S.planes != planes) return fail("a sub's size does not match its sequence");

    // 1. The raw frame.
    auto t = Clock::now();
    photo::RawFrame raw;
    if (!photo::simulateFrame(m.sp, j.electrons.data(), (uint64_t)m.index, raw)) return fail("simulateFrame refused the parameters");
    const double simMs = msSince(t);
    std::vector<float>().swap(j.electrons);

    // 2. The sub on disk.
    double writeMs = 0.0;
    if (!m.file.empty())
    {
        t = Clock::now();
        photo::FitsImageView v;
        v.data = raw.adu.data();
        v.type = photo::FitsPixelType::U16;
        v.width = raw.width, v.height = raw.height, v.planes = raw.planes;
        writeFile(m.file, v, headerOf(m, 0, S.s, 1, m.exposureS, false));
        writeMs = msSince(t);
    }

    // 3. Calibration: bias and the mean dark out, electrons; a mosaic demosaiced.
    t = Clock::now();
    std::vector<float> cal(n * (size_t)planes);
    const double bias = m.sp.biasAdu, gain = m.sp.gainEPerAdu, darkE = m.sp.darkEPerS * m.exposureS;
    if (m.sp.bayerRggb)
        demosaicRggb(raw.adu.data(), m.w, m.h, bias, gain, darkE, cal.data(), threads);
    else
        parallelRows(m.h * planes, threads, [&](int r0, int r1) {
            for (size_t i = (size_t)r0 * m.w; i < (size_t)r1 * m.w; ++i) cal[i] = (float)(((double)raw.adu[i] - bias) * gain - darkE);
        });
    const double calMs = msSince(t);

    // 4. Registration onto the first sub's sky grid.
    t = Clock::now();
    std::vector<float> reg;
    if (!S.haveRef)
    {
        S.ref = m;
        S.haveRef = true;
        photo::LiveStackParams lp;
        lp.kappaLow = lp.kappaHigh = S.s.kappa;
        lp.useNoiseModel = true;
        lp.electronsPerUnit = 1.0;
        lp.readNoiseE = m.sp.readNoiseE;
        S.live.reset(S.count, lp);
    }
    else if (S.s.align == CameraAlign::Sky)
    {
        reg.resize(cal.size());
        if (!registerOnto(S.ref, m, cal.data(), reg.data(), planes, threads))
            std::vector<float>().swap(reg);
        else
        {
            // Outside sub k's footprint there is no sample: the running mean stands in (it does not move the mean).
            const std::vector<float> &mean = S.live.mean();
            for (size_t i = 0; i < reg.size(); ++i)
                if (!std::isfinite(reg[i])) reg[i] = mean[i];
        }
    }
    const double regMs = msSince(t);

    // 5. The running stack, and the sub kept for the batch combine.
    t = Clock::now();
    const std::vector<float> &frame = reg.empty() ? cal : reg;
    S.live.add(frame.data());
    const double liveMs = msSince(t);
    if (S.keepSubs)
    {
        if (reg.empty()) S.subs.push_back(cal);
        else S.subs.push_back(std::move(reg));
    }
    S.batch = false;
    S.totalExposureS += m.exposureS;
    S.rawE = std::move(cal);
    S.lastRaw = std::move(raw);
    S.metas.push_back(m);
    {
        std::lock_guard<std::mutex> lk(mu);
        st.subsProcessed = (int)S.metas.size();
        st.simulateMs = simMs, st.writeSubMs = writeMs, st.calibrateMs = calMs, st.registerMs = regMs, st.liveStackMs = liveMs;
        st.stackFrames = S.live.frames();
        st.rejectedSamples = S.live.rejectedSamples();
        st.batchReady = false;
        st.width = m.w, st.height = m.h, st.planes = S.lastRaw.planes, st.bitDepth = m.sp.bitDepth, st.bayer = m.sp.bayerRggb;
        st.saturated = S.lastRaw.saturated;
        st.biasAdu = m.sp.biasAdu, st.gainEPerAdu = m.sp.gainEPerAdu, st.readNoiseE = m.sp.readNoiseE;
        st.darkEPerS = m.sp.darkEPerS, st.fullWellE = m.sp.fullWellE;
        st.streaksLast = (int)m.streaks.size(), st.starsLast = (int)m.stars.size();
        st.clipE = clipLevel();
    }
    buildDisplay();
}

void Cam::runCombine(const Job &j)
{
    if (S.subs.empty() || !S.keepSubs) return;
    if (j.what == 1) S.s.combine = j.s.combine, S.s.kappa = j.s.kappa;
    if (S.s.combine == CameraCombine::Live)
    {
        S.batch = false;
        std::lock_guard<std::mutex> lk(mu);
        st.batchReady = false;
        return;
    }
    auto t = Clock::now();
    std::vector<const float *> ptr;
    for (const std::vector<float> &f : S.subs) ptr.push_back(f.data());
    S.stack.assign(S.count, 0.0f);
    S.rejected.assign(S.count, 0.0f);
    if (S.s.combine == CameraCombine::Mean)
        photo::stackMean(ptr.data(), (int)ptr.size(), S.count, S.stack.data(), workerThreads());
    else
    {
        photo::SigmaClipParams p;
        p.kappaLow = p.kappaHigh = S.s.kappa;
        p.threads = workerThreads();
        photo::stackSigmaClip(ptr.data(), (int)ptr.size(), S.count, p, S.stack.data(), S.rejected.data(), nullptr);
    }
    S.batch = true;
    {
        std::lock_guard<std::mutex> lk(mu);
        st.combineMs = msSince(t);
        st.batchReady = true;
        st.stackFrames = (int)ptr.size();
    }
    buildDisplay();
}

void Cam::runExport(nlohmann::json &res)
{
    if (S.metas.empty())
    {
        res["error"] = "nothing to export: no frame has been simulated";
        return;
    }
    auto t = Clock::now();
    const FrameMeta &last = S.metas.back();
    if (last.file.empty() && !S.lastRaw.adu.empty())
    {
        char name[32];
        std::snprintf(name, sizeof(name), "sub_%04d.fits", last.index);
        photo::FitsImageView v;
        v.data = S.lastRaw.adu.data();
        v.type = photo::FitsPixelType::U16;
        v.width = S.lastRaw.width, v.height = S.lastRaw.height, v.planes = S.lastRaw.planes;
        if (writeFile(name, v, headerOf(last, 0, S.s, 1, last.exposureS, false))) S.metas.back().file = name;
    }
    const float *p = nullptr;
    int planes = 1;
    const int nComb = S.batch ? (int)S.subs.size() : S.live.frames();
    std::string stackName, rejName;
    if (source(2, p, planes))
    {
        stackName = S.batch ? (S.s.combine == CameraCombine::Mean ? "stack_mean.fits" : "stack_sigclip.fits") : "stack_live.fits";
        photo::FitsImageView v;
        v.data = p, v.type = photo::FitsPixelType::F32, v.width = S.w, v.height = S.h, v.planes = planes;
        writeFile(stackName, v, headerOf(S.ref, 1, S.s, nComb, S.totalExposureS, S.batch));
    }
    if (!(S.batch && S.s.combine == CameraCombine::Mean) && source(3, p, planes)) // a plain mean rejects nothing: no map
    {
        rejName = "rejected.fits";
        photo::FitsImageView v;
        v.data = p, v.type = photo::FitsPixelType::F32, v.width = S.w, v.height = S.h, v.planes = planes;
        writeFile(rejName, v, headerOf(S.ref, 2, S.s, nComb, S.totalExposureS, S.batch));
    }
    // The truth sidecar: every sub of the sequence.
    photo::TruthSidecar truth;
    truth.instrument = S.ref.inst.id;
    for (const photo::InstrumentBand &b : S.ref.inst.bands) truth.band += b.name;
    truth.width = S.w, truth.height = S.h;
    truth.starMagLimit = S.ref.starLimit;
    for (const FrameMeta &m : S.metas)
    {
        photo::TruthFrame f;
        f.index = m.index;
        f.file = m.file;
        f.dateObs = utcStamp(m.t0, false);
        f.exposureS = m.exposureS;
        f.streaks = m.streaks;
        f.stars = m.stars;
        truth.frames.push_back(std::move(f));
    }
    std::string err;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(S.folder), ec);
    if (photo::truthWriteJson(std::filesystem::path(S.folder) / "truth.json", truth, &err))
    {
        if (std::find(S.files.begin(), S.files.end(), "truth.json") == S.files.end()) S.files.push_back("truth.json");
    }
    else
        fail("cannot write truth.json: " + err);
    {
        std::lock_guard<std::mutex> lk(mu);
        st.writeStackMs = msSince(t);
        st.files = S.files;
    }
    res["dir"] = S.folder;
    res["files"] = S.files;
    res["stack"] = stackName;
    res["rejected"] = rejName;
    res["truth"] = "truth.json";
    res["subs"] = S.metas.size();
    res["combined"] = nComb;
    res["batch"] = S.batch;
    res["ms"] = msSince(t);
}

// The selected view's image, box-averaged to at most kDisplayMaxSide and with its auto levels: handed to the frame
// thread, which uploads it.
void Cam::buildDisplay()
{
    const int what = viewSrc.load();
    const float *p = nullptr;
    int planes = 1;
    if (what == 0 || !source(what, p, planes)) return;
    const int k = std::max(1, (std::max(S.w, S.h) + kDisplayMaxSide - 1) / kDisplayMaxSide);
    const int dw = std::max(1, S.w / k), dh = std::max(1, S.h / k);
    std::vector<float> out((size_t)dw * dh * 4, 0.0f);
    const size_t n = (size_t)S.w * S.h;
    // With a clip level, a second image: each band x (1 - its clipped weight), the weight's mean in alpha (sensor_view.frag
    // puts the clipped share at the neutral clip level, under whatever levels it is given).
    const double cE = clipE(what);
    std::vector<float> clipOut(cE > 0.0 ? out.size() : 0, 0.0f);
    parallelRows(dh, workerThreads(), [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
            for (int x = 0; x < dw; ++x)
            {
                double sum[3] = {0, 0, 0}, kept[3] = {0, 0, 0}, wSum = 0.0;
                for (int j = 0; j < k; ++j)
                    for (int i = 0; i < k; ++i)
                    {
                        const size_t o = (size_t)(y * k + j) * S.w + (size_t)(x * k + i);
                        double mx = -1e300;
                        for (int b = 0; b < planes; ++b)
                        {
                            sum[b] += p[(size_t)b * n + o];
                            mx = std::max(mx, (double)p[(size_t)b * n + o]);
                        }
                        if (cE > 0.0)
                        {
                            const double wc = clipWeight(mx, cE);
                            wSum += wc;
                            for (int b = 0; b < planes; ++b) kept[b] += (1.0 - wc) * p[(size_t)b * n + o];
                        }
                    }
                const size_t d = ((size_t)y * dw + x) * 4;
                const double inv = 1.0 / (double)(k * k);
                for (int b = 0; b < planes; ++b) out[d + (size_t)b] = (float)(sum[b] * inv);
                if (cE > 0.0)
                {
                    for (int b = 0; b < planes; ++b) clipOut[d + (size_t)b] = (float)(kept[b] * inv);
                    clipOut[d + 3] = (float)(wSum * inv);
                }
            }
    });
    float bl[3] = {0, 0, 0}, wh[3] = {1, 1, 1};
    std::vector<float> plane((size_t)dw * dh);
    for (int b = 0; b < planes; ++b)
    {
        for (size_t i = 0; i < plane.size(); ++i) plane[i] = out[i * 4 + (size_t)b];
        levelsOf(plane.data(), plane.size(), bl[b], wh[b]);
    }
    if (planes == 3 && S.haveRef && what != (int)CameraView::Rejected)
    {
        // A colour image keeps its sky's colour (photo::colourLevels, photo-mode.md "The sky's colour"): one span in
        // daylight-balanced units, black a common fraction of each band's median.
        const float med[3] = {bl[0], bl[1], bl[2]};
        const float sp[3] = {wh[0] - bl[0], wh[1] - bl[1], wh[2] - bl[2]};
        double wb[3];
        photo::daylightBalance(S.ref.inst, wb);
        photo::colourLevels(med, sp, wb, bl, wh, neutralSkyLevels().load());
    }
    else
    {
        // One span for the three bands (each keeps its own black): per-band spans would tint the noise.
        const float span = std::max({wh[0] - bl[0], planes == 3 ? wh[1] - bl[1] : 0.0f, planes == 3 ? wh[2] - bl[2] : 0.0f});
        for (int b = 0; b < planes; ++b) wh[b] = bl[b] + span;
    }
    // The histogram of the whole image (full resolution) on the levels' axis (photo-mode.md "Display").
    DisplayHistogram H;
    {
        double wb[3] = {1.0, 1.0, 1.0}, wbN[3];
        if (planes == 3 && S.haveRef) photo::daylightBalance(S.ref.inst, wb);
        balanceNorm(wb, planes, wbN);
        histogramOf(p, n, n, planes, 1, clipLevel(), wbN, workerThreads(), H);
        H.view = what;
        H.serial = S.metas.empty() ? 0 : S.metas.back().serial;
    }
    std::lock_guard<std::mutex> lk(mu);
    disp = cE > 0.0 ? std::move(clipOut) : std::move(out); // (the levels are the plain image's)
    dispW = dw, dispH = dh, dispBands = planes, dispSrc = what;
    dispClipE = (float)cE;
    dispClipLevel = clipLevel();
    dispHist = std::move(H);
    for (int b = 0; b < 3; ++b) dispBlack[b] = bl[b], dispWhite[b] = wh[b];
    ++dispSerial;
}

void Cam::run(Job &j, nlohmann::json &res)
{
    switch (j.kind)
    {
    case Job::Reset: {
        S = Session();
        S.w = j.w, S.h = j.h, S.planes = j.what;
        S.count = (size_t)S.w * S.h * (size_t)S.planes;
        S.s = j.s;
        S.folder = j.folder;
        S.keepSubs = j.s.combine != CameraCombine::Live &&
                     (double)S.count * 4.0 * (double)std::max(j.subsWanted, 1) <= j.s.batchBudgetMB * 1048576.0;
        std::lock_guard<std::mutex> lk(mu);
        const CameraStatus old = st;
        st = CameraStatus();
        st.folder = S.folder;
        st.batchKept = S.keepSubs;
        st.lastError = old.lastError;
        st.picturePath = old.picturePath, st.pictureSerial = old.pictureSerial; // (a new session is not a new save state:
        st.fitsFolder = old.fitsFolder, st.fitsSerial = old.fitsSerial;         //  the exposure serial says whose they are)
        break;
    }
    case Job::Frame: runFrame(j); break;
    case Job::Combine: runCombine(j); break;
    case Job::Export:
        runExport(res);
        if (!res.contains("error"))
        {
            std::lock_guard<std::mutex> lk(mu);
            st.fitsFolder = S.folder, st.fitsSerial = j.m.serial;
        }
        break;
    case Job::Picture: runPicture(j, res); break;
    case Job::Display: buildDisplay(); break;
    case Job::Stats: {
        const float *p = nullptr;
        int planes = 1;
        if (!source(j.what, p, planes))
        {
            res["error"] = std::string("no ") + viewName(j.what) + " image yet";
            break;
        }
        const size_t n = (size_t)S.w * S.h;
        nlohmann::json bands = nlohmann::json::array();
        for (int b = 0; b < planes; ++b) bands.push_back(rectStats(p + (size_t)b * n, S.w, S.h, j.x, j.y, j.w, j.h));
        res["what"] = viewName(j.what);
        res["unit"] = "electron";
        res["width"] = S.w, res["height"] = S.h;
        res["bands"] = bands;
        res["subs"] = S.metas.size();
        res["batch"] = S.batch;
        if (j.what == 1 && !S.lastRaw.adu.empty())
        {
            // The mosaic / planes as the ADC wrote them.
            const photo::RawFrame &r = S.lastRaw;
            std::vector<float> f((size_t)r.width * r.height);
            nlohmann::json adu = nlohmann::json::array();
            for (int pl = 0; pl < r.planes; ++pl)
            {
                for (size_t i = 0; i < f.size(); ++i) f[i] = (float)r.adu[(size_t)pl * f.size() + i];
                adu.push_back(rectStats(f.data(), r.width, r.height, j.x, j.y, j.w, j.h));
            }
            res["adu"] = adu;
            res["saturated"] = r.saturated;
            const photo::SensorParams &sp = S.metas.back().sp;
            res["adu_ceiling"] = std::min((double)((1 << sp.bitDepth) - 1), std::floor(sp.biasAdu + sp.fullWellE / sp.gainEPerAdu + 0.5));
            res["bias_adu"] = sp.biasAdu, res["gain_e_per_adu"] = sp.gainEPerAdu, res["read_noise_e"] = sp.readNoiseE;
            res["dark_e_per_s"] = sp.darkEPerS, res["exposure_s"] = sp.exposureS, res["bayer"] = sp.bayerRggb;
        }
        break;
    }
    case Job::Png: {
        const float *p = nullptr;
        int planes = 1;
        if (!source(j.what, p, planes))
        {
            res["error"] = std::string("no ") + viewName(j.what) + " image yet";
            break;
        }
        const size_t n = (size_t)S.w * S.h;
        float bl[3], wh[3];
        for (int b = 0; b < planes; ++b) levelsOf(p + (size_t)b * n, n, bl[b], wh[b]);
        if (planes == 3 && S.haveRef && j.what != (int)CameraView::Rejected)
        {
            // Auto levels of a colour image keep its sky's colour (as the display, buildDisplay).
            const float med[3] = {bl[0], bl[1], bl[2]};
            const float sp[3] = {wh[0] - bl[0], wh[1] - bl[1], wh[2] - bl[2]};
            double wb[3];
            photo::daylightBalance(S.ref.inst, wb);
            photo::colourLevels(med, sp, wb, bl, wh, neutralSkyLevels().load());
        }
        for (int b = 0; b < planes; ++b)
        {
            if (std::isfinite(j.black)) bl[b] = (float)j.black;
            if (std::isfinite(j.white)) wh[b] = (float)j.white;
        }
        std::vector<uint8_t> out(n * 3);
        const double cE = clipE(j.what);
        double cL = 0.0; // the neutral level a clipped pixel takes: the brightest band's clip level, in display units
        for (int b = 0; b < planes && cE > 0.0; ++b) cL = std::max(cL, (cE - bl[b]) / std::max((double)wh[b] - bl[b], 1e-12));
        parallelRows(S.h, workerThreads(), [&](int y0, int y1) {
            for (size_t i = (size_t)y0 * S.w; i < (size_t)y1 * S.w; ++i)
            {
                double v[3], mx = -1e300;
                for (int ch = 0; ch < 3; ++ch)
                {
                    const int b = planes == 3 ? ch : 0;
                    v[ch] = ((double)p[(size_t)b * n + i] - bl[b]) / std::max((double)wh[b] - bl[b], 1e-12);
                    mx = std::max(mx, (double)p[(size_t)b * n + i]);
                }
                const double wc = clipWeight(mx, cE);
                for (int ch = 0; ch < 3; ++ch) v[ch] = (1.0 - wc) * v[ch] + wc * cL;
                displayStretch(v, j.beta, j.linked);
                for (int ch = 0; ch < 3; ++ch) out[i * 3 + (size_t)ch] = (uint8_t)std::lround(255.0 * v[ch]);
            }
        });
        stbi_write_png_compression_level = 4;
        if (!stbi_write_png(j.path.c_str(), S.w, S.h, 3, out.data(), S.w * 3)) res["error"] = "cannot write " + j.path;
        res["what"] = viewName(j.what);
        res["width"] = S.w, res["height"] = S.h;
        res["stretch"] = {{"black", {bl[0], planes == 3 ? bl[1] : bl[0], planes == 3 ? bl[2] : bl[0]}},
                          {"white", {wh[0], planes == 3 ? wh[1] : wh[0], planes == 3 ? wh[2] : wh[0]}}, {"beta", j.beta},
                          {"linked", j.linked}, {"clip_e", cE}};
        break;
    }
    case Job::Bench: {
        // A synthetic mono frame: a 20 e- sky with a ramp, the 8-inch SCT's sensor numbers.
        const int w = j.w, h = j.h;
        std::vector<float> e((size_t)w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) e[(size_t)y * w + x] = 20.0f + 0.01f * (float)x;
        photo::SensorParams sp;
        sp.width = w, sp.height = h, sp.bands = 1, sp.exposureS = 30.0, sp.darkEPerS = 0.0022, sp.readNoiseE = 1.5;
        sp.fullWellE = 50000.0, sp.gainEPerAdu = 0.76, sp.biasAdu = 512.0, sp.bitDepth = 16, sp.seed = j.s.seed;
        sp.threads = workerThreads();
        photo::RawFrame raw;
        auto t = Clock::now();
        const bool ok = photo::simulateFrame(sp, e.data(), 0, raw);
        res["simulate_ms"] = msSince(t);
        t = Clock::now();
        photo::FitsHeader hd;
        hd.setString("BUNIT", "adu");
        std::string err;
        const bool wrote = ok && photo::fitsWriteU16(std::filesystem::path(j.path), raw.adu.data(), w, h, 1, hd, &err);
        res["write_ms"] = msSince(t);
        res["width"] = w, res["height"] = h, res["threads"] = sp.threads, res["ok"] = wrote;
        res["file"] = j.path;
        if (!wrote) res["error"] = err.empty() ? "simulateFrame failed" : err;
        break;
    }
    }
}

// A picture of the image shown, as shown (savePicture): full resolution, 8-bit sRGB, PNG or JPG.
void Cam::runPicture(const Job &j, nlohmann::json &res)
{
    struct Done
    {
        Cam &c;
        ~Done() { --c.picturesPending; }
    } done{*this};
    const auto t = Clock::now();
    const DisplayShown &d = j.disp;
    const float *p = nullptr;
    int planes = 1, W = 0, H = 0;
    double cE = 0.0;
    if (d.camImage)
    {
        if (!source(d.view, p, planes))
        {
            res["error"] = std::string("no ") + viewName(d.view) + " image yet";
            return;
        }
        W = S.w, H = S.h;
        cE = d.neutralClipE;
    }
    else
    {
        p = j.rgba.get();
        planes = j.what, W = j.w, H = j.h;
        if (!p || W <= 0 || H <= 0)
        {
            res["error"] = "no image to save";
            return;
        }
    }
    const size_t n = (size_t)W * H;
    std::vector<uint8_t> out(n * 3);
    // (Row 0 is the top of the screen for both images: sensor_view.frag samples texel row 0 at the rect's top.)
    parallelRows(H, workerThreads(), [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y)
        {
            for (int x = 0; x < W; ++x)
            {
                const size_t i = (size_t)y * W + x;
                double e[3] = {0, 0, 0}, mx = -1e300;
                // (a camera image is planar; the Ideal target's copy is RGBA)
                for (int b = 0; b < planes; ++b) e[b] = d.camImage ? p[(size_t)b * n + i] : p[i * 4 + (size_t)b], mx = std::max(mx, e[b]);
                displayPixel(d, e, clipWeight(mx, cE), &out[((size_t)y * W + x) * 3]);
            }
        }
    });
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(j.path).parent_path(), ec);
    const bool jpg = j.path.size() > 4 && (lowerP(j.path.substr(j.path.size() - 4)) == ".jpg" || lowerP(j.path.substr(j.path.size() - 5)) == ".jpeg");
    stbi_write_png_compression_level = 4;
    const bool ok = jpg ? stbi_write_jpg(j.path.c_str(), W, H, 3, out.data(), 92) != 0
                        : stbi_write_png(j.path.c_str(), W, H, 3, out.data(), W * 3) != 0;
    if (!ok)
    {
        res["error"] = "cannot write " + j.path;
        return;
    }
    res["path"] = j.path;
    res["width"] = W, res["height"] = H;
    res["format"] = jpg ? "jpg" : "png";
    res["ms"] = msSince(t);
    std::lock_guard<std::mutex> lk(mu);
    st.picturePath = j.path;
    st.pictureSerial = j.m.serial;
}

const char *displayName(DisplayMode m) { return m == DisplayMode::Camera ? "camera" : (m == DisplayMode::Manual ? "manual" : "auto"); }

nlohmann::json shownJson(const DisplayShown &d, bool chosen)
{
    return {{"mode", displayName(d.mode)},
            {"chosen", chosen},
            {"levels", {{"black", d.levels.black}, {"white", d.levels.white}, {"mid", d.levels.gamma},
                        {"off", {d.levels.off[0], d.levels.off[1], d.levels.off[2]}}, {"curve", d.levels.asShotCurve ? "srgb" : "asinh"}}},
            {"black_e", {d.blackE[0], d.blackE[1], d.blackE[2]}},
            {"white_e", {d.whiteE[0], d.whiteE[1], d.whiteE[2]}},
            {"clip_e", d.clipE},
            {"image", d.camImage ? viewName(d.view) : "electrons"},
            {"bands", d.bands},
            {"beta", d.levels.asShotCurve ? 0.0 : d.beta},
            {"serial", d.serial}};
}

nlohmann::json statusJson(const CameraStatus &s, const Cam &C)
{
    return {{"enabled", s.enabled},
            {"view", viewName(C.viewSrc.load())},
            {"sequence", {{"active", s.sequenceActive}, {"subs", s.subsWanted}, {"started", s.subsStarted}, {"delivered", s.subsDelivered},
                          {"processed", s.subsProcessed}, {"sub_exposure_s", s.subExposureS}, {"gap_s", s.gapS}, {"live", s.live}}},
            {"jobs_queued", s.jobsQueued},
            {"stack", {{"frames", s.stackFrames}, {"batch_ready", s.batchReady}, {"batch_kept", s.batchKept}, {"rejected_samples", s.rejectedSamples}}},
            {"settings", {{"seed", C.api.settings.seed}, {"bias", C.api.settings.biasAdu}, {"hot", C.api.settings.hotFraction},
                          {"hotrate", C.api.settings.hotEPerS}, {"shot", C.api.settings.shotNoise}, {"read", C.api.settings.readNoise},
                          {"combine", C.api.settings.combine == CameraCombine::Mean ? "mean" : (C.api.settings.combine == CameraCombine::Live ? "live" : "sigclip")}, {"kappa", C.api.settings.kappa},
                          {"align", C.api.settings.align == CameraAlign::Sky ? "sky" : "sensor"}, {"save", C.api.settings.saveSubs},
                          {"budget_mb", C.api.settings.batchBudgetMB}, {"gain_scale", C.api.settings.gainScale}}},
            {"folder", s.folder},
            {"files", s.files},
            {"error", s.lastError},
            {"worker_ms", {{"simulate", s.simulateMs}, {"write_sub", s.writeSubMs}, {"calibrate", s.calibrateMs}, {"register", s.registerMs},
                           {"live_stack", s.liveStackMs}, {"combine", s.combineMs}, {"export", s.writeStackMs}}},
            {"frame_thread_ms", {{"deliver", s.deliverMs}, {"deliver_max", s.deliverMaxMs}, {"upload", s.uploadMs},
                                 {"upload_max", s.uploadMaxMs}, {"frame_gap_max", C.frameGapMaxMs}}},
            {"raw", {{"width", s.width}, {"height", s.height}, {"planes", s.planes}, {"bit_depth", s.bitDepth}, {"bayer", s.bayer},
                     {"saturated", s.saturated}, {"bias_adu", s.biasAdu}, {"gain_e_per_adu", s.gainEPerAdu}, {"read_noise_e", s.readNoiseE},
                     {"dark_e_per_s", s.darkEPerS}, {"full_well_e", s.fullWellE}, {"streaks", s.streaksLast}, {"stars", s.starsLast},
                     {"clip_e", s.clipE}}},
            {"display", shownJson(C.shownNow, C.dispChosen)},
            {"saved", {{"picture", s.pictureSaved}, {"fits", s.fitsExported}, {"picture_path", s.picturePath},
                       {"fits_folder", s.fitsFolder}, {"busy", s.pictureBusy}}}};
}
} // namespace

// ── The control surface ───────────────────────────────────────────────────────────────────────────────────────────
Camera &satphoto::camera() { return cam().api; }
void Camera::setEnabled(bool on) { cam().enabled = on; }
bool Camera::enabled() const { return cam().enabled; }
bool Camera::startSequence(int subs, double gapS, bool live)
{
    Cam &C = cam();
    if (C.seq.active || C.seq.request) return false;
    C.enabled = true;
    C.seq = Cam::Seq();
    C.seq.request = true;
    C.seq.n = std::clamp(subs, 1, 10000);
    C.seq.gap = std::clamp(gapS, 0.0, 86400.0);
    C.seq.live = live;
    return true;
}
void Camera::stopSequence() { cam().seq.stop = true; }
void Camera::recombine()
{
    Job j;
    j.kind = Job::Combine;
    j.s = cam().api.settings;
    j.what = 1; // take the combine and kappa from j.s
    cam().post(std::move(j), false);
}
void Camera::setView(CameraView v)
{
    Cam &C = cam();
    C.viewSrc.store((int)v);
    if (v != CameraView::Electrons)
    {
        Job j;
        j.kind = Job::Display;
        C.post(std::move(j), false);
    }
}
CameraView Camera::view() const { return (CameraView)cam().viewSrc.load(); }
uint64_t Camera::exportAll()
{
    Job j;
    j.kind = Job::Export;
    j.m.serial = cam().shownNow.serial; // (the status says the frame shown was exported)
    return cam().post(std::move(j), true);
}
uint64_t Camera::requestStats(CameraView what, int x, int y, int w, int h)
{
    Job j;
    j.kind = Job::Stats;
    j.what = (int)what, j.x = x, j.y = y, j.w = w, j.h = h;
    return cam().post(std::move(j), true);
}
uint64_t Camera::requestPng(CameraView what, const std::string &path, double black, double white, double beta, bool linked)
{
    Job j;
    j.kind = Job::Png;
    j.what = (int)what, j.path = path, j.black = black, j.white = white, j.beta = beta, j.linked = linked;
    return cam().post(std::move(j), true);
}
uint64_t Camera::requestBench(int w, int h, const std::string &path)
{
    Cam &C = cam();
    C.frameGapMaxMs = 0.0;
    Job j;
    j.kind = Job::Bench;
    j.w = std::clamp(w, 16, 16384), j.h = std::clamp(h, 16, 16384), j.path = path, j.s = C.api.settings;
    return C.post(std::move(j), true);
}
bool Camera::jobDone(uint64_t id) const
{
    Cam &C = cam();
    std::lock_guard<std::mutex> lk(C.mu);
    return C.results.count(id) != 0;
}
nlohmann::json Camera::jobResult(uint64_t id)
{
    Cam &C = cam();
    std::lock_guard<std::mutex> lk(C.mu);
    auto it = C.results.find(id);
    if (it == C.results.end()) return nlohmann::json();
    nlohmann::json r = std::move(it->second);
    C.results.erase(it);
    return r;
}
bool Camera::idle() const
{
    Cam &C = cam();
    if (C.seq.active || C.seq.request) return false;
    std::lock_guard<std::mutex> lk(C.mu);
    return C.q.empty() && C.busy == 0;
}
CameraStatus Camera::status() const
{
    Cam &C = cam();
    CameraStatus s;
    {
        std::lock_guard<std::mutex> lk(C.mu);
        s = C.st;
        s.jobsQueued = (int)C.q.size() + C.busy;
    }
    s.enabled = C.enabled;
    s.sequenceActive = C.seq.active || C.seq.request;
    s.subsWanted = C.seq.n, s.subsStarted = C.seq.started, s.subsDelivered = C.seq.delivered;
    s.subExposureS = C.seq.sub, s.gapS = C.seq.gap, s.live = C.seq.live;
    s.deliverMs = C.deliverMs, s.deliverMaxMs = C.deliverMaxMs, s.uploadMs = C.uploadMs, s.uploadMaxMs = C.uploadMaxMs;
    if (s.folder.empty()) s.folder = C.folder;
    const uint64_t shownSerial = C.shownNow.serial;
    s.pictureSaved = !s.picturePath.empty() && shownSerial != 0 && s.pictureSerial == shownSerial;
    s.fitsExported = !s.fitsFolder.empty() && shownSerial != 0 && s.fitsSerial == shownSerial;
    s.pictureBusy = C.picturesPending.load() > 0;
    return s;
}

void satphoto::cameraViewOverride(SensorViewPC &pc, VkDescriptorSet &set, bool autoLevels)
{
    Cam &C = cam();
    const int v = C.viewSrc.load();
    if (v == 0 || C.descSet == VK_NULL_HANDLE || C.gpuSrc != v || C.gpuW <= 0) return;
    set = C.descSet;
    const float rw = std::max(pc.rect.z - pc.rect.x, 1.0f), rh = std::max(pc.rect.w - pc.rect.y, 1.0f);
    pc.tex = glm::vec4((float)C.gpuW, (float)C.gpuH, (float)C.gpuW / rw, (float)C.gpuH / rh);
    pc.black.a = (float)C.gpuBands;
    pc.clip.x = C.gpuClipE;
    pc.clip.y = C.gpuClipE > 0.0f ? 1.0f : 0.0f;
    if (autoLevels)
        for (int b = 0; b < 3; ++b)
        {
            pc.black[b] = C.gpuBlack[b];
            pc.scale[b] = 1.0f / std::max(C.gpuWhite[b] - C.gpuBlack[b], 1e-12f);
        }
}

void satphoto::cameraDestroy(VkDevice device)
{
    Cam &C = cam();
    C.stopWorker();
    if (C.imgView) vkDestroyImageView(device, C.imgView, nullptr);
    if (C.img)
    {
        vkDestroyImage(device, C.img, nullptr);
        vmaFreeMem(device, C.imgMem, nullptr);
    }
    if (C.staging)
    {
        vmaUnmapMem(device, C.stagingMem);
        vkDestroyBuffer(device, C.staging, nullptr);
        vmaFreeMem(device, C.stagingMem, nullptr);
    }
    if (C.descPool) vkDestroyDescriptorPool(device, C.descPool, nullptr);
    if (C.descLayout) vkDestroyDescriptorSetLayout(device, C.descLayout, nullptr);
    if (C.sampler) vkDestroySampler(device, C.sampler, nullptr);
    C.imgView = VK_NULL_HANDLE, C.img = VK_NULL_HANDLE, C.imgMem = VK_NULL_HANDLE, C.staging = VK_NULL_HANDLE;
    C.stagingMem = VK_NULL_HANDLE, C.stagingMap = nullptr, C.descPool = VK_NULL_HANDLE, C.descLayout = VK_NULL_HANDLE;
    C.descSet = VK_NULL_HANDLE, C.sampler = VK_NULL_HANDLE, C.gpuW = C.gpuH = 0;
}

void satphoto::cameraReleaseGpu(VkDevice device)
{
    Cam &C = cam();
    if (C.imgView) vkDestroyImageView(device, C.imgView, nullptr);
    if (C.img)
    {
        vkDestroyImage(device, C.img, nullptr);
        vmaFreeMem(device, C.imgMem, nullptr);
    }
    if (C.staging)
    {
        vmaUnmapMem(device, C.stagingMem);
        vkDestroyBuffer(device, C.staging, nullptr);
        vmaFreeMem(device, C.stagingMem, nullptr);
    }
    C.imgView = VK_NULL_HANDLE, C.img = VK_NULL_HANDLE, C.imgMem = VK_NULL_HANDLE, C.staging = VK_NULL_HANDLE;
    C.stagingMem = VK_NULL_HANDLE, C.stagingMap = nullptr, C.gpuW = C.gpuH = 0;
}

void satphoto::cameraRefreshDisplay()
{
    Cam &C = cam();
    const int v = C.viewSrc.load();
    if (v != 0) camera().setView((CameraView)v);
}

// ── The display: as shot, auto, manual (photo-mode.md "Display: as shot, auto, manual") ───────────────────────────
double satphoto::histAxis(double x) { return x <= 0.0 ? 0.0 : std::asinh(kHistK * x) / std::asinh(kHistK); }
double satphoto::histAxisInv(double h) { return h <= 0.0 ? 0.0 : std::sinh(h * std::asinh(kHistK)) / kHistK; }

void satphoto::displayResolve(SensorViewPC &pc, const DisplayInputs &in)
{
    Cam &C = cam();
    const int v = C.viewSrc.load();
    // The camera's image is shown when cameraViewOverride swapped it in (the same test), else the Ideal target.
    const bool camImg = v != 0 && C.descSet != VK_NULL_HANDLE && C.gpuSrc == v && C.gpuW > 0;
    const int bands = camImg ? C.gpuBands : in.bands;
    const double clip = camImg ? C.gpuClipLevel : in.idealClipE;
    const DisplayMode mode = C.dispChosen ? C.dispMode : (in.defaultCamera ? DisplayMode::Camera : DisplayMode::Auto);
    double wbN[3];
    balanceNorm(in.wb, bands, wbN);
    // The auto levels as recordPhotoView / cameraViewOverride wrote them.
    double bl[3], wh[3];
    for (int b = 0; b < 3; ++b) bl[b] = pc.black[b], wh[b] = pc.black[b] + 1.0 / std::max((double)pc.scale[b], 1e-30);
    double unit = clip;
    if (!(unit > 0.0))
    {
        unit = 0.0;
        for (int b = 0; b < bands; ++b) unit = std::max(unit, wh[b] * wbN[b]);
        if (!(unit > 0.0)) unit = 1.0;
    }
    DisplayShown d;
    d.mode = mode;
    d.camImage = camImg, d.view = v, d.bands = bands, d.clipE = clip, d.serial = in.serial;
    d.beta = in.beta, d.linked = in.linked;
    d.neutralClipE = pc.clip.y > 0.5f ? pc.clip.x : 0.0;
    if (mode == DisplayMode::Camera)
    {
        // As shot: 0 e- black, the clip level white (each band's white-balanced share of it), no asinh.
        for (int b = 0; b < 3; ++b) bl[b] = 0.0, wh[b] = unit / wbN[b];
        d.levels.asShotCurve = true;
    }
    else if (mode == DisplayMode::Auto)
    {
        // Auto: an auto white never lies above the clip level (one factor on every band's span keeps the colour): a
        // clipped highlight is white, not clip / white of the way up (issue_20261213_014255 shot 3).
        if (clip > 0.0)
        {
            double k = 1.0;
            for (int b = 0; b < bands; ++b) k = std::min(k, (clip - bl[b]) / std::max(wh[b] - bl[b], 1e-30));
            if (k < 1.0)
            {
                k = std::max(k, 1e-4);
                for (int b = 0; b < 3; ++b) wh[b] = bl[b] + k * (wh[b] - bl[b]);
            }
        }
        d.levels.asShotCurve = false;
    }
    else
    {
        const DisplayLevels &L = C.manual;
        for (int b = 0; b < 3; ++b)
        {
            const float o = L.off[bands == 3 ? b : 0];
            bl[b] = (L.black + o) * unit / wbN[b];
            wh[b] = (std::max(L.white, L.black + 1e-6f) + o) * unit / wbN[b];
        }
        d.levels.asShotCurve = L.asShotCurve;
        d.levels.gamma = L.gamma;
    }
    // The levels shown, on the axis: black = the bands' mean black, off = each band's from it, white = the mean white.
    {
        double sb = 0.0, sw = 0.0, bx[3];
        for (int b = 0; b < bands; ++b) bx[b] = bl[b] * wbN[b] / unit, sb += bx[b], sw += wh[b] * wbN[b] / unit;
        d.levels.black = (float)(sb / bands);
        d.levels.white = (float)(sw / bands);
        for (int b = 0; b < 3; ++b) d.levels.off[b] = b < bands ? (float)(bx[b] - sb / bands) : 0.0f;
        if (mode == DisplayMode::Manual) d.levels.black = C.manual.black, d.levels.white = C.manual.white;
    }
    for (int b = 0; b < 3; ++b)
    {
        d.blackE[b] = (float)bl[b], d.whiteE[b] = (float)wh[b];
        pc.black[b] = (float)bl[b];
        pc.scale[b] = (float)(1.0 / std::max(wh[b] - bl[b], 1e-12));
    }
    pc.scale.a = d.levels.asShotCurve ? 0.0f : (float)in.beta;
    pc.curve = glm::vec4(d.levels.asShotCurve ? 1.0f : 0.0f, 1.0f / std::max(d.levels.gamma, 1e-3f), 0.0f, 0.0f);
    C.shownNow = d;
    // The Ideal view's histogram: its target sampled (<= 250k pixels) once per exposure, on this thread.
    C.idealPx = in.idealRgba, C.idealW = in.idealW, C.idealH = in.idealH, C.idealBands = in.bands;
    if (!camImg && in.idealRgba && in.idealW > 0 && (C.idealHist.serial != in.serial || !C.idealHist.valid || C.idealHistClip != clip))
    {
        const size_t n = (size_t)in.idealW * in.idealH;
        const size_t step = std::max<size_t>(1, n / 250000);
        // RGBA interleaved: the planes are 1 apart, the pixels 4 (histogramOf's planar indexing with stride 1, n x 4).
        DisplayHistogram H;
        std::vector<float> planar(((n + step - 1) / step) * (size_t)in.bands);
        const size_t m = (n + step - 1) / step;
        for (size_t k = 0; k < m; ++k)
            for (int b = 0; b < in.bands; ++b) planar[(size_t)b * m + k] = in.idealRgba[k * step * 4 + (size_t)b];
        histogramOf(planar.data(), m, m, in.bands, 1, clip, wbN, 1, H);
        H.sampled = step > 1;
        H.view = 0;
        H.serial = in.serial;
        C.idealHist = std::move(H);
        C.idealHistClip = clip;
    }
}

void Camera::setDisplay(DisplayMode m)
{
    Cam &C = cam();
    const DisplayMode cur = display();
    if (m == DisplayMode::Manual && cur != DisplayMode::Manual)
    {
        // From what was shown: the screen does not change until a handle moves.
        C.manual = C.shownNow.levels;
        if (C.shownNow.mode != DisplayMode::Manual) C.manual.gamma = 1.0f;
    }
    C.dispMode = m;
    C.dispChosen = true;
}
DisplayMode Camera::display() const
{
    const Cam &C = cam();
    return C.dispChosen ? C.dispMode : C.shownNow.mode;
}
bool Camera::displayChosen() const { return cam().dispChosen; }
void Camera::displayDefault() { cam().dispChosen = false; }
void Camera::setLevels(double black, double white, double gamma)
{
    Cam &C = cam();
    if (display() != DisplayMode::Manual) setDisplay(DisplayMode::Manual);
    DisplayLevels &L = C.manual;
    if (std::isfinite(black)) L.black = (float)std::clamp(black, -0.01, 0.999);
    if (std::isfinite(white)) L.white = (float)std::clamp(white, -0.01, 1.0);
    if (std::isfinite(gamma)) L.gamma = (float)std::clamp(gamma, 0.1, 10.0);
    if (L.white < L.black + 1e-5f)
    {
        if (std::isfinite(white) && !std::isfinite(black)) L.black = L.white - 1e-5f;
        else L.white = std::min(1.0f, L.black + 1e-5f);
    }
}
DisplayLevels Camera::manualLevels() const { return cam().manual; }
void Camera::setManualLevels(const DisplayLevels &l) { cam().manual = l; }
DisplayShown Camera::shown() const { return cam().shownNow; }
DisplayHistogram Camera::histogram() const
{
    const Cam &C = cam();
    return C.shownNow.camImage ? C.gpuHist : C.idealHist;
}
double Camera::clipLevelFor(const photo::Instrument &I, int bin, double exposureS, double gainScale, double biasAdu)
{
    // The frame hook's sensor (photoPoll): a binned pixel's full well and gain x bin^2, the ISO's gain, the pedestal.
    const double b2 = (double)bin * bin;
    const double g = std::clamp(gainScale, 1.0 / 64.0, 1024.0);
    const double rnUp = 0.4 * I.readNoiseE, rnDown = std::sqrt(std::max(I.readNoiseE * I.readNoiseE - rnUp * rnUp, 0.0)) / g;
    const double rn = (g == 1.0 ? I.readNoiseE : std::sqrt(rnUp * rnUp + rnDown * rnDown)) * bin;
    const double full = I.fullWellE * b2, gain = I.gainEPerAdu * b2 / g;
    const int bits = std::clamp(I.bitDepth, 1, 16);
    if (!(gain > 0.0)) return 0.0;
    const double bias = biasAdu >= 0.0 ? biasAdu : std::max(std::ldexp(1.0, bits) / 128.0, std::ceil(10.0 * rn / gain));
    const double ceil = std::min((double)((1u << bits) - 1u), std::floor(bias + full / gain + 0.5));
    return std::max(0.0, (ceil - bias) * gain - I.darkEPerS * b2 * exposureS);
}
uint64_t Camera::savePicture(const std::string &fmt, const std::string &path, const std::string &exportsDir, double simT,
                             const std::string &instrumentId)
{
    Cam &C = cam();
    const DisplayShown d = C.shownNow;
    if (d.serial == 0) return 0;
    C.frameGapMaxMs = 0.0; // (state frame_thread_ms.frame_gap_max: the frames while it is copied and written)
    const std::string ext = lowerP(fmt) == "jpg" || lowerP(fmt) == "jpeg" ? "jpg" : "png";
    Job j;
    j.kind = Job::Picture;
    j.disp = d;
    j.m.serial = d.serial;
    if (!path.empty())
        j.path = path;
    else
    {
        // <exports>/photo/<sim UTC stamp>_<instrument>_<image>.<ext> (the FITS sequences' folders are beside it).
        const std::filesystem::path base = std::filesystem::path(exportsDir) / "photo";
        const std::string stem = utcStamp(simT, true) + "_" + instrumentId + "_" + (d.camImage ? viewName(d.view) : "ideal");
        std::filesystem::path f = base / (stem + "." + ext);
        std::error_code ec;
        for (int k = 2; std::filesystem::exists(f, ec) && k < 10000; ++k) f = base / (stem + "_" + std::to_string(k) + "." + ext);
        j.path = f.generic_string();
    }
    if (!d.camImage)
    {
        // The Ideal target's CPU copy (RGBA, as it is: it is freed with the view), copied here in row blocks on the
        // worker threads into memory that is not zero-filled first; the worker reads the bands out of it.
        if (!C.idealPx || C.idealW <= 0) return 0;
        const size_t n = (size_t)C.idealW * C.idealH;
        j.rgba.reset(new float[n * 4]);
        const float *src = C.idealPx;
        float *dst = j.rgba.get();
        parallelRows(C.idealH, workerThreads(), [&](int y0, int y1) {
            std::memcpy(dst + (size_t)y0 * C.idealW * 4, src + (size_t)y0 * C.idealW * 4, (size_t)(y1 - y0) * C.idealW * 4 * sizeof(float));
        });
        j.w = C.idealW, j.h = C.idealH, j.what = std::clamp(C.idealBands, 1, 3);
    }
    ++C.picturesPending;
    return C.post(std::move(j), true);
}

namespace
{
// The worker's display image -> the GPU image the viewfinder samples. Waits for the frames in flight (once a sub).
void uploadDisplay(Cam &C, VulkanContext &ctx)
{
    if (C.viewSrc.load() == 0) return;
    std::vector<float> px;
    int w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lk(C.mu);
        if (C.dispSerial == C.uploadedSerial || C.disp.empty()) return;
        px.swap(C.disp);
        w = C.dispW, h = C.dispH;
        C.gpuBands = C.dispBands, C.gpuSrc = C.dispSrc, C.gpuClipE = C.dispClipE;
        C.gpuClipLevel = C.dispClipLevel, C.gpuHist = C.dispHist;
        for (int b = 0; b < 3; ++b) C.gpuBlack[b] = C.dispBlack[b], C.gpuWhite[b] = C.dispWhite[b];
        C.uploadedSerial = C.dispSerial;
    }
    const auto t = Clock::now();
    const VkDevice dev = ctx.device;
    C.device = dev;
    ctx.drainFrames();
    if (C.sampler == VK_NULL_HANDLE)
    {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &sci, nullptr, &C.sampler);
        // The same layout as PhotoState::viewDescLayout (one combined image sampler for the fragment stage), so the
        // set binds to the view pipeline; its own objects, so photo mode's GPU rebuilds do not touch it.
        VkDescriptorSetLayoutBinding vb{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo vli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        vli.bindingCount = 1;
        vli.pBindings = &vb;
        vkCreateDescriptorSetLayout(dev, &vli, nullptr, &C.descLayout);
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        pi.maxSets = 1;
        vkCreateDescriptorPool(dev, &pi, nullptr, &C.descPool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = C.descPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &C.descLayout;
        vkAllocateDescriptorSets(dev, &ai, &C.descSet);
    }
    const VkDeviceSize bytes = (VkDeviceSize)w * h * 16;
    const bool fresh = C.img == VK_NULL_HANDLE || C.gpuW != w || C.gpuH != h;
    if (fresh)
    {
        if (C.imgView) vkDestroyImageView(dev, C.imgView, nullptr);
        if (C.img)
        {
            vkDestroyImage(dev, C.img, nullptr);
            vmaFreeMem(dev, C.imgMem, nullptr);
        }
        if (C.staging)
        {
            vmaUnmapMem(dev, C.stagingMem);
            vkDestroyBuffer(dev, C.staging, nullptr);
            vmaFreeMem(dev, C.stagingMem, nullptr);
        }
        C.img = VK_NULL_HANDLE, C.imgView = VK_NULL_HANDLE, C.staging = VK_NULL_HANDLE, C.stagingMap = nullptr;
        ctx.createImage((uint32_t)w, (uint32_t)h, kSensorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, C.img, C.imgMem);
        ctx.setAllocationPriority(C.imgMem, kPhotoVramPriority);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = kSensorFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vci.image = C.img;
        vkCreateImageView(dev, &vci, nullptr, &C.imgView);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         C.staging, C.stagingMem);
        if (vmaMapMem(dev, C.stagingMem, 0, bytes, 0, &C.stagingMap) != VK_SUCCESS) C.stagingMap = nullptr;
        C.gpuW = w, C.gpuH = h;
        VkDescriptorImageInfo ii{C.sampler, C.imgView, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, C.descSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                &ii, nullptr, nullptr};
        vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr); // the frames are drained: nothing in flight holds the set
    }
    if (!C.stagingMap)
    {
        C.gpuW = 0;
        return;
    }
    std::memcpy(C.stagingMap, px.data(), (size_t)bytes);
    auto cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, C.img, fresh ? 0 : VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                     fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     fresh ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
    vkCmdCopyBufferToImage(cmd, C.staging, C.img, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    ctx.imageBarrier(cmd, C.img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
    C.uploadMs = msSince(t);
    C.uploadMaxMs = std::max(C.uploadMaxMs, C.uploadMs);
}
} // namespace

// ── Every frame (buildUI, after harnessTick; never inside command recording) ──────────────────────────────────────
void SatelliteSim::photoPoll(VulkanContext &ctx)
{
    if (photoVideoPoll(ctx) || !photo_) return; // (a video export has photo mode to itself)
    // The frame-complete hook: the electrons and the frame's facts into a worker job. Registered by the first enable.
    if (cam().enabled && !cam().hooked)
    {
        cam().hooked = true;
        satphoto::frameHooks().push_back([this](const ExposureFrame &F) {
            Cam &C = cam();
            if (!C.enabled || !photo_) return;
            PhotoState &P = *photo_;
            const CameraSettings &s = C.api.settings;
            const bool inSeq = C.seq.active && C.seq.started > C.seq.delivered;
            const photo::Instrument &I = F.instrument;
            const bool sizeChanged = C.sessW != F.width || C.sessH != F.height || C.sessBands != F.bands;
            if (!inSeq || C.seq.delivered == 0 || sizeChanged || !C.sessOpen)
            {
                // A new session: a sequence's first sub, or a single exposure (a sequence of one).
                C.sessW = F.width, C.sessH = F.height, C.sessBands = F.bands;
                C.sessOpen = true;
                const std::filesystem::path base = std::filesystem::path(userDataDir_) / "exports" / "photo";
                std::filesystem::path dir = base / utcStamp(F.t0J2000S, true);
                std::error_code ec;
                for (int k = 2; std::filesystem::exists(dir, ec) && k < 10000; ++k)
                    dir = base / (utcStamp(F.t0J2000S, true) + "_" + std::to_string(k));
                // Made now only when subs are written as they come (the name is then taken for the next session);
                // otherwise the first file written makes it (writeFile, runExport), so an exposure that is never
                // exported leaves no empty folder behind (the photo mode window's default: nothing until Export).
                if (s.saveSubs) std::filesystem::create_directories(dir, ec);
                C.folder = dir.generic_string();
                C.deliverMaxMs = C.uploadMaxMs = 0.0;
                Job r;
                r.kind = Job::Reset;
                r.w = F.width, r.h = F.height, r.what = F.bands;
                r.s = s;
                r.folder = C.folder;
                r.subsWanted = inSeq ? C.seq.n : 1;
                C.post(std::move(r), false);
            }
            Job j;
            j.kind = Job::Frame;
            FrameMeta &m = j.m;
            m.serial = F.serial;
            m.index = inSeq ? C.seq.delivered : 0;
            m.w = F.width, m.h = F.height, m.bands = F.bands;
            m.inst = I;
            m.bin = F.bin;
            m.scale = F.plateScaleArcsec, m.focalPx = F.focalPx, m.bx = F.boresightX, m.by = F.boresightY;
            m.start = F.start, m.mid = F.mid, m.end = F.end;
            m.rollDeg = F.rollDeg;
            m.tracking = F.tracking, m.trackSat = F.trackSat;
            m.exposureS = F.exposureS, m.t0 = F.t0J2000S;
            m.live = F.live;
            m.seeing = F.seeingArcsec, m.sigmaPx = F.sigmaPx, m.skyMag = F.skyMagCentre;
            m.extinction = F.extinction;
            const glm::dvec3 u = glm::normalize(F.observerDirEcef);
            m.latDeg = std::asin(std::clamp(u.z, -1.0, 1.0)) / kRadP;
            m.lonDeg = std::atan2(u.y, u.x) / kRadP;
            m.heightM = F.observerRadiusM - satphot::kEarthRadiusM;
            m.starLimit = F.starLimitMagV;
            m.lightCards = F.lightCards;
            // The sensor (photo::SensorParams). The sky and the sources are already in the electrons: skyEPerS = 0.
            // A binned pixel is bin x bin native ones summed off the chip: dark and full well x bin^2, read noise x bin,
            // and the gain x bin^2 so the sum keeps the ADC's range.
            photo::SensorParams &sp = m.sp;
            const double b2 = (double)F.bin * F.bin;
            sp.width = F.width, sp.height = F.height, sp.bands = F.bands;
            sp.exposureS = F.exposureS;
            sp.darkEPerS = I.darkEPerS * b2;
            // ISO (CameraSettings::gainScale): the gain over it; the read noise's upstream share (a representative
            // 0.4 of it at base ISO) stays in electrons, the downstream share falls with the gain. g = 1: as the table.
            const double g = std::clamp(s.gainScale, 1.0 / 64.0, 1024.0);
            const double rnUp = 0.4 * I.readNoiseE, rnDown = std::sqrt(std::max(I.readNoiseE * I.readNoiseE - rnUp * rnUp, 0.0)) / g;
            sp.readNoiseE = (g == 1.0 ? I.readNoiseE : std::sqrt(rnUp * rnUp + rnDown * rnDown)) * F.bin;
            sp.fullWellE = I.fullWellE * b2;
            sp.gainEPerAdu = I.gainEPerAdu * b2 / g;
            sp.bitDepth = std::clamp(I.bitDepth, 1, 16);
            sp.biasAdu = s.biasAdu >= 0.0 ? s.biasAdu
                                          : std::max(std::ldexp(1.0, sp.bitDepth) / 128.0, std::ceil(10.0 * sp.readNoiseE / sp.gainEPerAdu));
            sp.bayerRggb = I.bayer && F.bands == 3 && F.bin == 1;
            sp.hotPixelFraction = s.hotFraction, sp.hotPixelEPerS = s.hotEPerS;
            sp.hotPixelSeed = std::hash<std::string>{}(I.id) | 1u;
            sp.seed = s.seed;
            sp.shotNoise = s.shotNoise, sp.readNoise = s.readNoise;
            // The truth, in FITS pixels of the written file; a streak's RA / Dec through the axes at its own moments.
            const double f = F.focalPx;
            auto sky = [&](double t, double x, double y, double &ra, double &dec) {
                const Basis b = P.basisAt(F.t0J2000S + t);
                const glm::dvec3 e = glm::normalize(b.z + b.x * ((x - F.boresightX) / f) - b.y * ((y - F.boresightY) / f));
                ra = std::fmod(std::atan2(e.y, e.x) / kRadP + 360.0, 360.0);
                dec = std::asin(std::clamp(e.z, -1.0, 1.0)) / kRadP;
            };
            for (const satphoto::TruthStreak &t : F.streaks)
            {
                photo::TruthStreak o;
                o.id = std::to_string(t.satIdx);
                o.constellation = t.constellation;
                o.x0 = t.x0 + 0.5, o.y0 = (double)F.height - t.y0 + 0.5;
                o.x1 = t.x1 + 0.5, o.y1 = (double)F.height - t.y1 + 0.5;
                sky(t.tIn, t.x0, t.y0, o.ra0, o.dec0);
                sky(t.tOut, t.x1, t.y1, o.ra1, o.dec1);
                o.mag = t.magV;
                o.rateArcsecPerS = t.rateArcsecS;
                // What the sensor collects: the band (mono), each site's own band (mosaic: R + 2 G + B over 4), or all three.
                o.electrons = F.bands == 1 ? t.electrons[0]
                                           : (sp.bayerRggb ? 0.25 * (t.electrons[0] + 2.0 * t.electrons[1] + t.electrons[2])
                                                           : t.electrons[0] + t.electrons[1] + t.electrons[2]);
                m.streaks.push_back(std::move(o));
            }
            static const char *kKind[3] = {"star", "planet", "test"};
            for (const satphoto::TruthStar &t : F.stars)
            {
                photo::TruthStar o;
                o.id = std::string(t.kind >= 0 && t.kind < 3 ? kKind[t.kind] : "source") + ":" + std::to_string(t.index);
                o.x = 0.5 * (t.x0 + t.x1) + 0.5;
                o.y = (double)F.height - 0.5 * (t.y0 + t.y1) + 0.5;
                o.ra = t.raDeg, o.dec = t.decDeg, o.mag = t.magV;
                m.stars.push_back(std::move(o));
            }
            if (inSeq && s.saveSubs)
            {
                char name[32];
                std::snprintf(name, sizeof(name), "sub_%04d.fits", m.index);
                m.file = name;
            }
            j.electrons.assign(F.electrons, F.electrons + (size_t)F.width * F.height * (size_t)F.bands);
            C.post(std::move(j), false);
            if (inSeq) ++C.seq.delivered;
        });
    }

    PhotoState &P = *photo_;
    Cam &C = cam();
    const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
    {
        bool working = C.seq.active;
        if (!working)
        {
            std::lock_guard<std::mutex> lk(C.mu);
            working = !C.q.empty() || C.busy > 0;
        }
        const auto now = Clock::now();
        if (C.havePoll && working)
            C.frameGapMaxMs = std::max(C.frameGapMaxMs, std::chrono::duration<double, std::milli>(now - C.lastPoll).count());
        C.lastPoll = now;
        C.havePoll = true;
    }

    // 1. An exposure that finished and that nobody waited for: its frame to the hooks, then the auto levels. Once.
    //    (cpuSerial == drawSerial: a harness `sensor expose` read it back this frame already.)
    if (P.done && P.framePending && C.polledSerial != P.serial)
    {
        C.polledSerial = P.serial;
        if (!(P.cpuPx && P.cpuSerial == P.drawSerial && satphoto::frameHooks().empty()))
        {
            const auto t = Clock::now();
            P.finishExposure(*this, ctx);
            C.deliverMs = msSince(t);
            C.deliverMaxMs = std::max(C.deliverMaxMs, C.deliverMs);
        }
        if (C.seq.active && C.seq.started > C.seq.delivered)
        {
            C.seq.delivered = C.seq.started; // the frame was lost (no readback): the sequence goes on
            C.fail("a sub could not be read back");
        }
    }
    // 1b. A finished exposure's image layers (the scene render's tiles, the nebulae, the PSF wing: ~790 MB of RGBA32F for
    //     the 135 mm 4096^2 window) are added into the target by then and nothing reads them again: dropped now, not
    //     when the next exposure begins. Held, they kept the process at its video-memory budget after a sequence, and
    //     the eye's frame-size targets rebuilt then (photo mode's scene render rebuilds them twice a render) stayed in
    //     system memory: GPU 13 -> 50-60 ms, issue_20261212_204114 (SatelliteSim.h vramScaledPressured_).
    if (P.done && !P.exposing)
        P.layersReset();

    // 2. The sequence: sub k starts at t0 + k x (t + gap), with the pointing of the sequence's start.
    if (C.seq.request && !P.exposing)
    {
        C.seq.request = false;
        C.seq.active = true;
        C.seq.sub = P.exposureS;
        C.seq.t0 = simT;
        C.frameGapMaxMs = 0.0;
    }
    if (C.seq.active && !P.exposing && C.seq.started == C.seq.delivered)
    {
        const double tStart = C.seq.t0 + (double)C.seq.started * (C.seq.sub + C.seq.gap);
        if (C.seq.stop || C.seq.started >= C.seq.n)
        {
            C.seq.active = false;
            Job j;
            j.kind = Job::Combine;
            C.post(std::move(j), false);
        }
        else if (!C.seq.live || C.seq.started == 0 || simT >= tStart - 1e-6)
        {
            P.setExposure(C.seq.sub);
            P.sceneReuseNext = C.seq.started > 0; // later subs take the first sub's scene render while it is young and covers them
            if (!P.startExposure(*this, ctx, C.seq.live))
            {
                C.seq.active = false;
                C.fail("the sequence could not start an exposure (no float32 target)");
            }
            else
            {
                if (C.seq.started == 0)
                {
                    C.seq.zEci = P.zEci, C.seq.zEnu = P.zEnu;
                    C.seq.t0 = P.t0;
                }
                else
                    P.zEci = C.seq.zEci, P.zEnu = C.seq.zEnu; // the mount did not re-point between subs
                if (!C.seq.live)
                {
                    // Stepped: sim time stands still, the sub's own time does not.
                    P.t0 = C.seq.t0 + (double)C.seq.started * (C.seq.sub + C.seq.gap);
                    P.tEnd = P.t0 + P.exposureS;
                    P.tLast = P.t0;
                }
                ++C.seq.started;
            }
        }
    }

    // 3. The camera's image for the viewfinder.
    uploadDisplay(C, ctx);
}

// ── Harness: sensor cam <state|on|off|set|seq|stop|wait|view|export|stats|png|bench> ──────────────────────────────
harness::Status SatelliteSim::harnessSensorCam(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    PhotoState &P = PhotoState::ensure(*this);
    if (!ctx_) return fail("sensor cam: no Vulkan context");
    Cam &C = cam();
    Camera &K = C.api;
    const std::string sub = c.pos.size() < 2 ? std::string("state") : lowerP(c.pos[1]);
    auto viewOf = [&](const std::string &s, int &v) {
        for (int i = 0; i < 6; ++i)
            if (s == viewName(i))
            {
                v = i;
                return true;
            }
        return false;
    };
    // A worker job: posted on the first frame, its result taken when it is there.
    auto job = [&](const std::function<uint64_t()> &post) {
        if (a.frame == 0) a.scratch["job"] = post();
        const uint64_t id = a.scratch.value("job", (uint64_t)0);
        if (!K.jobDone(id))
        {
            a.scratch["progress"] = "worker: " + std::to_string(K.status().jobsQueued) + " jobs";
            return Status::Pending;
        }
        r = K.jobResult(id);
        if (r.contains("error"))
        {
            a.error = "sensor cam " + sub + ": " + r["error"].get<std::string>();
            return Status::Error;
        }
        return Status::Done;
    };
    const std::string capDir = harnessRunner_ ? harnessRunner_->runDir() + "/captures/" : std::string();
    auto safe = [](std::string name) {
        for (char &ch : name)
            if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-')) ch = '_';
        return name;
    };

    if (sub == "state")
    {
        r["camera"] = statusJson(K.status(), C);
        return Status::Done;
    }
    if (sub == "on" || sub == "off")
    {
        K.setEnabled(sub == "on");
        r["enabled"] = K.enabled();
        return Status::Done;
    }
    if (sub == "set")
    {
        CameraSettings &s = K.settings;
        if (c.has("seed")) s.seed = (uint64_t)std::max(0.0, c.num("seed", 1.0));
        if (c.has("bias")) s.biasAdu = lowerP(c.str("bias")) == "auto" ? -1.0 : c.num("bias", -1.0);
        if (c.has("hot")) s.hotFraction = std::clamp(c.num("hot", 0.0), 0.0, 1.0);
        if (c.has("hotrate")) s.hotEPerS = std::max(0.0, c.num("hotrate", 0.0));
        if (c.has("shot")) s.shotNoise = c.flag("shot", true);
        if (c.has("read")) s.readNoise = c.flag("read", true);
        if (c.has("combine"))
        {
            const std::string m = lowerP(c.str("combine"));
            if (m == "mean") s.combine = CameraCombine::Mean;
            else if (m == "sigclip" || m == "sigma" || m == "sigma-clip") s.combine = CameraCombine::SigmaClip;
            else if (m == "live") s.combine = CameraCombine::Live;
            else return fail("sensor cam set: combine=mean|sigclip|live");
        }
        if (c.has("kappa")) s.kappa = std::clamp(c.num("kappa", 3.0), 0.5, 100.0);
        if (c.has("align"))
        {
            const std::string m = lowerP(c.str("align"));
            if (m == "sky") s.align = CameraAlign::Sky;
            else if (m == "sensor" || m == "none") s.align = CameraAlign::Sensor;
            else return fail("sensor cam set: align=sky|sensor");
        }
        if (c.has("save")) s.saveSubs = c.flag("save", true);
        if (c.has("budget")) s.batchBudgetMB = std::max(0.0, c.num("budget", 4096.0));
        if (c.has("starlimit")) P.truthStarLimitMagV = c.num("starlimit", 99.0);
        r["camera"] = statusJson(K.status(), C);
        return Status::Done;
    }
    if (sub == "seq")
    {
        if (a.frame == 0)
        {
            if (P.exposing) return fail("sensor cam seq: an exposure is running");
            if (c.has("t")) P.setExposure(c.num("t", 30.0));
            if (c.has("save")) K.settings.saveSubs = c.flag("save", true);
            if (!K.startSequence((int)c.num("n", 10.0), c.num("gap", 0.0), c.flag("live", false)))
                return fail("sensor cam seq: a sequence is running (sensor cam stop | wait)");
            if (!c.flag("wait", true))
            {
                r["started"] = true;
                return Status::Done;
            }
        }
        if (!K.idle())
        {
            const CameraStatus s = K.status();
            a.scratch["progress"] = "sub " + std::to_string(s.subsDelivered) + "/" + std::to_string(s.subsWanted) + ", " +
                                    std::to_string(s.subsProcessed) + " processed, " + std::to_string(s.jobsQueued) + " jobs";
            return Status::Pending;
        }
        r["camera"] = statusJson(K.status(), C);
        return Status::Done;
    }
    if (sub == "recombine")
    {
        if (a.frame == 0)
        {
            if (c.has("combine"))
            {
                const std::string m = lowerP(c.str("combine"));
                if (m != "mean" && m != "sigclip") return fail("sensor cam recombine: combine=mean|sigclip");
                K.settings.combine = m == "mean" ? CameraCombine::Mean : CameraCombine::SigmaClip;
            }
            if (c.has("kappa")) K.settings.kappa = std::clamp(c.num("kappa", 3.0), 0.5, 100.0);
            K.recombine();
            return Status::Pending;
        }
        if (!K.idle()) return Status::Pending;
        r["camera"] = statusJson(K.status(), C);
        return Status::Done;
    }
    if (sub == "stop")
    {
        K.stopSequence();
        return Status::Done;
    }
    if (sub == "wait")
    {
        if (!K.idle()) return Status::Pending;
        r["camera"] = statusJson(K.status(), C);
        return Status::Done;
    }
    if (sub == "view")
    {
        int v = 0;
        if (c.pos.size() < 3 || !viewOf(lowerP(c.pos[2]), v)) return fail("sensor cam view: electrons|raw|stack|rejected|live|live_rejected");
        K.setView((CameraView)v);
        if (!P.setView(*this, *ctx_, true)) return fail("sensor cam view: no float32 target");
        r["view"] = viewName(v);
        return Status::Done;
    }
    if (sub == "export") return job([&] { return K.exportAll(); });
    if (sub == "stats")
    {
        int v = 1;
        if (c.has("what") && !viewOf(lowerP(c.str("what")), v)) return fail("sensor cam stats: what=raw|stack|rejected|live|live_rejected");
        return job([&] { return K.requestStats((CameraView)v, (int)c.num("x", 0), (int)c.num("y", 0), (int)c.num("w", 0), (int)c.num("h", 0)); });
    }
    if (sub == "png")
    {
        int v = 1;
        if (c.has("what") && !viewOf(lowerP(c.str("what")), v)) return fail("sensor cam png: what=raw|stack|rejected|live|live_rejected");
        if (capDir.empty()) return fail("sensor cam png: no run folder");
        const std::string name = safe(c.str("file", std::string("camera_") + viewName(v)));
        std::error_code ec;
        std::filesystem::create_directories(capDir, ec);
        const Status st = job([&] { return K.requestPng((CameraView)v, capDir + name + ".png", c.num("black", kNaN), c.num("white", kNaN), c.num("beta", P.beta), c.has("linked") ? c.flag("linked", true) : P.stretchLinked); });
        if (st == Status::Done) r["file"] = "captures/" + name + ".png";
        return st;
    }
    // The display (photo-mode.md "Display: as shot, auto, manual"): the rendering, the levels, the histogram, a picture.
    if (sub == "display")
    {
        if (c.has("mode"))
        {
            const std::string m = lowerP(c.str("mode"));
            if (m == "camera" || m == "asshot" || m == "as_shot") K.setDisplay(DisplayMode::Camera);
            else if (m == "auto")
            {
                K.setDisplay(DisplayMode::Auto);
                if (!P.autoStretch) P.stretchAuto(*ctx_);
            }
            else if (m == "manual") K.setDisplay(DisplayMode::Manual);
            else if (m == "default") K.displayDefault();
            else return fail("sensor cam display: mode=camera|auto|manual|default");
        }
        if (c.has("black") || c.has("white") || c.has("mid"))
            K.setLevels(c.num("black", kNaN), c.num("white", kNaN), c.num("mid", kNaN));
        if (a.frame < 2) return Status::Pending; // (shown next frame, after recordPhotoView resolved it)
        r["display"] = shownJson(K.shown(), K.displayChosen());
        return Status::Done;
    }
    if (sub == "hist")
    {
        const DisplayHistogram H = K.histogram();
        const DisplayShown d = K.shown();
        if (!H.valid) return fail("sensor cam hist: no image shown yet");
        // At or below black: each pixel's brightest band at or under the shown black (bin resolution).
        const int bb = d.levels.black <= 0.0f ? 0 : std::clamp((int)(histAxis(d.levels.black) * kHistBins), 0, kHistBins - 1);
        uint64_t below = 0, sum = 0;
        for (int i = 0; i < kHistBins; ++i)
        {
            if (i <= bb) below += H.maxBand[(size_t)i];
        }
        nlohmann::json bandSums = nlohmann::json::array(), counts = nlohmann::json::array();
        for (int b = 0; b < H.bands; ++b)
        {
            uint64_t t = 0;
            nlohmann::json row = nlohmann::json::array();
            for (int i = 0; i < kHistBins; ++i) t += H.counts[(size_t)b * kHistBins + i], row.push_back(H.counts[(size_t)b * kHistBins + i]);
            bandSums.push_back(t);
            if (c.flag("bins", false)) counts.push_back(row);
            sum = t;
        }
        r["pixels"] = H.pixels, r["sampled"] = H.sampled, r["bands"] = H.bands, r["band_sums"] = bandSums;
        r["clip_e"] = H.clipE, r["clipped"] = H.clipped, r["clipped_samples"] = H.clippedSamples;
        r["clipped_frac"] = H.pixels ? (double)H.clipped / (double)H.pixels : 0.0;
        r["below_black_frac"] = H.pixels ? (double)below / (double)H.pixels : 0.0;
        r["image"] = H.view == 0 ? "electrons" : viewName(H.view);
        r["serial"] = H.serial, r["bins"] = kHistBins, r["axis"] = "asinh(1000 x)/asinh(1000), x = balanced e- / clip";
        if (c.flag("bins", false)) r["counts"] = counts;
        (void)sum;
        return Status::Done;
    }
    if (sub == "save")
    {
        const std::string fmt = lowerP(c.str("fmt", "png"));
        if (fmt != "png" && fmt != "jpg") return fail("sensor cam save: fmt=png|jpg");
        std::string path = c.str("path", std::string());
        if (!path.empty() && std::filesystem::path(path).is_relative() && !capDir.empty()) path = capDir + path;
        const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const std::string inst = P.cur().id;
        const Status st = job([&] {
            const uint64_t id = K.savePicture(fmt, path, userDataDir_ + "/exports", simT, inst);
            if (id == 0) a.error = "sensor cam save: no frame shown (or its pixels are gone)";
            return id;
        });
        if (a.frame == 0 && a.scratch.value("job", (uint64_t)0) == 0) return Status::Error;
        if (st == Status::Done) r["saved"] = {{"picture", K.status().pictureSaved}, {"path", K.status().picturePath}};
        return st;
    }
    if (sub == "bench")
    {
        if (capDir.empty()) return fail("sensor cam bench: no run folder");
        std::error_code ec;
        std::filesystem::create_directories(capDir, ec);
        const Status st = job([&] { return K.requestBench((int)c.num("w", 6248.0), (int)c.num("h", 4176.0), capDir + safe(c.str("file", "bench")) + ".fits"); });
        if (st == Status::Done) r["frame_gap_max_ms"] = C.frameGapMaxMs;
        return st;
    }
    return fail("sensor cam: state | on | off | set [seed= bias= hot= hotrate= shot= read= combine=mean|sigclip|live kappa= align=sky|sensor "
                "save= budget= starlimit=] | seq n= [t=] [gap=] [live=1] [wait=0] [save=] | stop | wait | recombine [combine=] [kappa=] | "
                "view electrons|raw|stack|rejected|live|live_rejected | export | stats [what=] [x= y= w= h=] | png [what=] [file=] "
                "[black= white= beta=] | bench [w= h=] | display [mode=camera|auto|manual|default] [black= mid= white=] | hist [bins=1] | "
                "save [fmt=png|jpg] [path=]");
}
