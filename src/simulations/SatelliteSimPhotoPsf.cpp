// Photo mode, the pupil PSF on the sensor (docs/subsystems/photo-mode.md, "The pupil PSF on the sensor"): the
// PsfModel that builds kernels with photo::buildPsf off the frame thread, their textures and descriptor set, the
// tier of each splat instance (core / wide / far wings) with its cost budget, and the harness command `sensor psf`.
// The drawing itself is shaders/include/sensor_psf.glsl, shared by the blend path and sensor_accum.comp.

#include "SatelliteSimPhoto.h"
#include "../FrameProfile.h"
#include "photo/PsfFft.h"
#include "photo/PupilPsf.h"

#include <complex>
#include <future>
#include <atomic>
#include <sstream>

using namespace satphoto;

namespace
{
constexpr int kOs = 3;          // kernel samples per pixel per axis (PsfBuildParams::oversample)
constexpr int kMaxSpikes = 12;  // sensor_psf.glsl spikeDir[]
constexpr float kTierCore = -1.0f, kTierWide = -2.0f, kTierFarBase = -16.0f; // GpuSensorInst::flux.a (sensor_psf.glsl)
constexpr double kFarStampsMax = 48.0; // sensor_psf.glsl psfStamps
constexpr double kFarMaxPx = 4096.0;   // the wing table's reach (PsfBuildParams::wingMaxRadiusArcsec = 0)
constexpr int kWingQ = 4;              // target pixels per cell of the low-resolution wing image
constexpr int kWingM = 64;             // the wing kernel's half size in cells: it reaches kWingQ x kWingM = 256 px
constexpr double kWingReachPx = (double)(kWingQ * kWingM);

struct GpuPsfParams
{
    glm::vec4 core, wide, wing, spike, spikeDir[kMaxSpikes];
};
static_assert(sizeof(GpuPsfParams) == 256, "GpuPsfParams layout (sensor_psf.glsl PsfParams)");

// FWHM / centre of a band (Bessell 1979 as photo-mode.md "Units" tabulates; L is 400-700 nm).
double bandWidthFrac(const std::string &n)
{
    if (n == "B") return 0.22;
    if (n == "V" || n == "G") return 0.16;
    if (n == "R") return 0.23;
    if (n == "I") return 0.19;
    if (n == "g") return 0.29;
    if (n == "r") return 0.22;
    if (n == "L") return 0.545;
    return 0.2;
}

struct Settings
{
    double defocusWaves = 0.0, focusOffsetUm = 0.0;
    int mask = -1; // -1 the instrument's, 0 none, 1 Bahtinov
    double maskRotDeg = 0.0, maskPeriodMm = 0.0;
    int vanes = -1; // -1 the instrument's
    double vaneWidthMm = 0.0, vaneRotDeg = 0.0;
    int blades = -1; // -1 the instrument's
    double bladeRotDeg = 0.0;
    int grid = 1024;
    double rollDeg = 0.0;    // the sensor's roll: the tube's spider, struts, mask and aberrations turn under it
    bool farWings = true;    // draw the halo and spikes beyond the wide kernel
    bool wing = true;        // add the smooth wing of every source that is not drawn with its own (off: an A/B, light is lost)
    double floorSigma = 0.1; // wings are drawn down to this many sigma of the frame's pixel noise
    double budget = 6e8;     // pixel x tap evaluations the wide tier and the far wings may spend per exposure, each
};


// y at x on a table given over ln(x), linear in ln-ln (a power law is exact); clamped at both ends.
double lnInterp(const std::vector<float> &xs, const std::vector<float> &ys, double x)
{
    if (xs.empty()) return 0.0;
    if (x <= xs.front()) return ys.front();
    if (x >= xs.back()) return ys.back();
    // Compared in double and clamped: a (float)x that rounds up onto xs.back() while x < xs.back() put i at
    // xs.size(), one past the table (the far remainder's ring at 4096 px went NaN, depending on the plate scale's
    // last digits; photo-mode.md "The flush keeps the frame finite").
    const size_t i = std::clamp((size_t)(std::upper_bound(xs.begin(), xs.end(), x, [](double v, float e) { return v < (double)e; }) - xs.begin()),
                                (size_t)1, xs.size() - 1);
    const double a = std::max((double)ys[i - 1], 1e-30), b = std::max((double)ys[i], 1e-30);
    const double f = std::log(x / xs[i - 1]) / std::log((double)xs[i] / xs[i - 1]);
    return std::exp(std::log(a) + (std::log(b) - std::log(a)) * f);
}

// One band's kernels as the sensor draws them (photo-mode.md "The pupil PSF on the sensor", the split):
//   PSF = core residual (drawn per source at full resolution inside a small box)
//       + smooth wing  (every core-tier source's, added once per exposure through a kWingQ-px grid)
// so a faint source has the encircled-energy curve of a bright one and all of its electrons arrive.
struct BandKernels
{
    // The whole kernel in true fractions of the PSF: coreFraction x core + wingFraction x wide on one array of
    // whole-pixel integrals every 1 / kOs px, (2 hk + 3)^2 with the source at texel hk + 1 (the wide texture).
    int hk = 0, w = 0, boxHalf = 0; // boxHalf: its footprint's half in px
    std::vector<double> full;
    double plate = 1.0;
    const photo::PsfWings *wings = nullptr;
    double inBox = 0.0;       // the kernel's sum at the centred phase (coreFraction + wingFraction)
    double beyondScale = 0.0; // x the halo table beyond the box: the spikes' and the far field's energy folded in
    int cHalf = 0;            // the core residual's footprint half, px
    double cap = 0.0;         // the wing's plateau under the core box = the brightest pixel just outside it
    std::vector<double> k1, k2; // (2 kWingM + 1)^2 cells, per unit of flux: the smooth wing; the part beyond the box
    double sumK1 = 0.0, sumK2 = 0.0;
    std::vector<float> core;  // the residual, (2 cHalf kOs + 1)^2, every phase summing to 1 - sumK1
    double wingLinePx = 1.0;  // a streak of F / L per px peaks outside the core box at F / L x wingLinePx x cap
    std::vector<double> haloBeyond; // per wings.radiusArcsec: the halo's energy beyond that radius

    double tap(double dx, double dy) const // sensor_psf.glsl psfTap on `full`
    {
        const double tx = dx * kOs + hk + 1, ty = dy * kOs + hk + 1;
        if (tx < 0.0 || ty < 0.0 || tx >= w - 1 || ty >= w - 1) return 0.0;
        const int ix = (int)tx, iy = (int)ty;
        const double fx = tx - ix, fy = ty - iy;
        const double *r0 = &full[(size_t)iy * w + ix], *r1 = r0 + w;
        return (r0[0] * (1.0 - fx) + r0[1] * fx) * (1.0 - fy) + (r1[0] * (1.0 - fx) + r1[1] * fx) * fy;
    }
    bool beyondBox(double dx, double dy) const { return std::max(std::abs(dx), std::abs(dy)) >= boxHalf + 0.5 - 1e-9; }
    // The share of a star's light in the whole pixel centred (dx, dy) px from it, out to the wing's reach.
    double pixel(double dx, double dy) const
    {
        if (!beyondBox(dx, dy)) return tap(dx, dy);
        if (!wings || beyondScale <= 0.0 || std::max(std::abs(dx), std::abs(dy)) > kWingReachPx + 0.5 * kWingQ) return 0.0;
        return beyondScale * plate * plate * lnInterp(wings->radiusArcsec, wings->radial, std::hypot(dx, dy) * plate);
    }
    double smooth(double dx, double dy) const // the wing with its plateau
    {
        const double v = pixel(dx, dy);
        return std::max(std::abs(dx), std::abs(dy)) < cHalf + 0.5 ? std::min(v, cap) : v;
    }
    // The low-resolution wing of a source at a cell centre, per target pixel (dx, dy) from it: bilinear over the cells.
    double wingAt(double dx, double dy) const
    {
        const double ux = dx / kWingQ + kWingM, uy = dy / kWingQ + kWingM;
        const int n = 2 * kWingM + 1;
        if (ux < 0.0 || uy < 0.0 || ux >= n - 1 || uy >= n - 1) return 0.0;
        const int ix = (int)ux, iy = (int)uy;
        const double fx = ux - ix, fy = uy - iy;
        const double *r0 = &k1[(size_t)iy * n + ix], *r1 = r0 + n;
        return ((r0[0] * (1.0 - fx) + r0[1] * fx) * (1.0 - fy) + (r1[0] * (1.0 - fx) + r1[1] * fx) * fy) / (kWingQ * kWingQ);
    }
    // The fraction of a star's light in the pixels whose centre is within r px of it; (fx, fy) = where the star sits
    // in its pixel (0.5 = the centre). What an aperture of that radius reads on any tier.
    double encircled(double r, double fx, double fy) const
    {
        const int R = (int)std::ceil(r) + 1;
        double sum = 0.0;
        for (int j = -R; j <= R; ++j)
            for (int i = -R; i <= R; ++i)
            {
                const double dx = i + 0.5 - fx, dy = j + 0.5 - fy;
                if (dx * dx + dy * dy <= r * r) sum += pixel(dx, dy);
            }
        return sum;
    }
};

BandKernels assemble(const photo::PsfResult &r, double plate)
{
    BandKernels K;
    K.plate = plate;
    K.wings = &r.wings;
    const int n = r.core.size, m = r.wide.size;
    K.boxHalf = std::max(r.core.pixels, r.wide.pixels) / 2;
    K.hk = K.boxHalf * kOs;
    K.w = 2 * K.hk + 3;
    K.full.assign((size_t)K.w * K.w, 0.0);
    const int offC = K.hk - n / 2 + 1;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) K.full[(size_t)(y + offC) * K.w + (x + offC)] = r.coreFraction * r.core.data[(size_t)y * n + x];
    if (m > 0)
    {
        const int offM = K.hk - m / 2 + 1;
        for (int y = 0; y < m; ++y)
            for (int x = 0; x < m; ++x) K.full[(size_t)(y + offM) * K.w + (x + offM)] += r.wingFraction * r.wide.data[(size_t)y * m + x];
    }
    for (int j = -K.boxHalf; j <= K.boxHalf; ++j)
        for (int i = -K.boxHalf; i <= K.boxHalf; ++i) K.inBox += K.tap(i, j);
    // The core residual's box: 1.75 FWHM, where the wing beyond it is smooth enough for kWingQ-px cells (measured:
    // encircled energy within 0.2 % at any radius), never under the library's core, inside the wide kernel.
    const int libHalf = r.core.pixels / 2;
    K.cHalf = std::clamp((int)std::ceil(1.75 * r.fwhmArcsec / plate), libHalf, std::max(libHalf, std::min(15, K.boxHalf - 2)));
    const bool wing = m > 0 && K.boxHalf >= K.cHalf + 2;
    const int nk = 2 * kWingM + 1, nc = 2 * K.cHalf * kOs + 1;
    K.k1.assign((size_t)nk * nk, 0.0);
    K.k2.assign((size_t)nk * nk, 0.0);
    K.core.assign((size_t)nc * nc, 0.0f);
    if (wing)
    {
        // Beyond the box the library gives a halo and spikes; the smooth wing takes the halo's shape and all of the
        // energy (the spikes' and what lies beyond the reach folded in), so a source's light sums to 1.
        double halo = 0.0;
        K.beyondScale = 1.0;
        const int R = (int)kWingReachPx;
        for (int j = -R; j <= R; ++j)
            for (int i = -R; i <= R; ++i)
                if (K.beyondBox(i, j)) halo += K.pixel(i, j);
        K.beyondScale = halo > 0.0 ? std::max(1.0 - K.inBox, 0.0) / halo : 0.0;
        const int e = K.cHalf + 1;
        for (int k = -e; k <= e; ++k) K.cap = std::max({K.cap, K.tap(k, -e), K.tap(k, e), K.tap(-e, k), K.tap(e, k)});
        for (int j = -kWingM; j <= kWingM; ++j)
            for (int i = -kWingM; i <= kWingM; ++i)
            {
                double a = 0.0, b = 0.0;
                for (int v = 0; v < kWingQ; ++v)
                    for (int u = 0; u < kWingQ; ++u)
                    {
                        const double dx = kWingQ * i - 0.5 * kWingQ + 0.5 + u, dy = kWingQ * j - 0.5 * kWingQ + 0.5 + v;
                        a += K.smooth(dx, dy);
                        if (K.beyondBox(dx, dy)) b += K.pixel(dx, dy);
                    }
                K.k1[(size_t)(j + kWingM) * nk + (i + kWingM)] = a;
                K.k2[(size_t)(j + kWingM) * nk + (i + kWingM)] = b;
                K.sumK1 += a;
                K.sumK2 += b;
            }
        // The part beyond the box carries exactly what the box does not hold.
        if (K.sumK2 > 0.0)
        {
            const double f = std::max(1.0 - K.inBox, 0.0) / K.sumK2;
            for (double &v : K.k2) v *= f;
            K.sumK2 *= f;
        }
        // A streak's ridge outside the core box: the largest whole-pixel row sum there over the plateau.
        double best = 0.0;
        for (int j = -K.boxHalf; j <= K.boxHalf; ++j)
        {
            double row = 0.0;
            for (int i = -K.boxHalf; i <= K.boxHalf; ++i)
                if (std::max(std::abs(i), std::abs(j)) > K.cHalf) row += K.tap(i, j);
            best = std::max(best, row);
        }
        K.wingLinePx = K.cap > 0.0 ? std::max(1.0, best / K.cap) : 1.0;
    }
    // The residual: the true kernel less the low-resolution wing as a source at a cell centre gets it. Each phase is
    // scaled to sum 1 - sumK1 (the scale is 1 to ~1e-3: the residual is ~0 at the box's edge), so a core-tier
    // source's residual + wing is exactly its electrons wherever it sits in its pixel.
    const int c0 = K.hk + 1 - K.cHalf * kOs;
    std::vector<double> res((size_t)nc * nc), phase((size_t)kOs * kOs, 0.0);
    for (int y = 0; y < nc; ++y)
        for (int x = 0; x < nc; ++x)
        {
            const double dx = (double)(x - K.cHalf * kOs) / kOs, dy = (double)(y - K.cHalf * kOs) / kOs;
            const double v = K.full[(size_t)(y + c0) * K.w + (x + c0)] - (wing ? K.wingAt(dx, dy) : 0.0);
            res[(size_t)y * nc + x] = v;
            phase[(size_t)(y % kOs) * kOs + (x % kOs)] += v;
        }
    for (int y = 0; y < nc; ++y)
        for (int x = 0; x < nc; ++x)
        {
            const double s = phase[(size_t)(y % kOs) * kOs + (x % kOs)];
            K.core[(size_t)y * nc + x] = s > 0.0 ? (float)(res[(size_t)y * nc + x] * (1.0 - K.sumK1) / s) : 0.0f;
        }
    // The halo's energy beyond each table radius (a r^-3 tail past the last one): what a far-wing instance that
    // stops at a radius leaves undrawn.
    const std::vector<float> &rr = r.wings.radiusArcsec, &hh = r.wings.radial;
    K.haloBeyond.assign(rr.size(), 0.0);
    if (rr.size() >= 2)
    {
        double acc = 2.0 * kPiP * hh.back() * rr.back() * rr.back();
        K.haloBeyond.back() = acc;
        for (size_t i = rr.size() - 1; i-- > 0;)
        {
            acc += kPiP * (hh[i] * rr[i] + hh[i + 1] * rr[i + 1]) * (rr[i + 1] - rr[i]);
            K.haloBeyond[i] = acc;
        }
    }
    return K;
}

struct Built
{
    std::string key, error;
    bool ok = false;
    std::vector<photo::PsfResult> band; // one per instrument band
    std::vector<BandKernels> kern;      // ... as the sensor draws them (their `wings` point into `band`)
    std::vector<std::string> bandName;
    std::vector<std::array<double, 2>> bandNm; // the band's edges as built
    double seeingArcsec = 0.0;                 // seeing and lens blur in quadrature
    double plate = 1.0, wallMs = 0.0, stampSigmaPx = 1.0, defocusWaves = 0.0;
    int primary = 0;
};

std::shared_ptr<Built> buildAll(photo::Instrument inst, double seeing, int bin, Settings s, std::string key)
{
    auto out = std::make_shared<Built>();
    const auto t0 = std::chrono::steady_clock::now();
    out->key = std::move(key);
    out->plate = inst.plateScaleArcsec(bin);
    out->primary = inst.bands.size() == 3 ? 1 : 0;
    if (s.blades >= 0)
    {
        inst.irisBlades = s.blades;
        inst.irisRotationDeg = s.bladeRotDeg;
    }
    photo::PsfBuildParams p;
    p.optics = inst.psfOptics();
    const double D = inst.apertureMm;
    if (s.vanes >= 0)
    {
        p.optics.vanes.count = s.vanes;
        p.optics.vanes.widthMm = s.vanes > 0 ? (s.vaneWidthMm > 0.0 ? s.vaneWidthMm : (inst.vaneWidthMm > 0.0 ? inst.vaneWidthMm : D / 100.0)) : 0.0;
        p.optics.vanes.rotationDeg = s.vaneRotDeg;
    }
    if (s.mask == 0) p.optics.mask.kind = photo::PsfMaskKind::None;
    if (s.mask == 1)
    {
        // A Bahtinov mask: slit + bar = focal length / 150 (the usual "Bahtinov factor"), kept between D / 40 and D / 8.
        p.optics.mask = photo::PsfMask{};
        p.optics.mask.kind = photo::PsfMaskKind::Bahtinov;
        p.optics.mask.bahtinovPeriodMm = s.maskPeriodMm > 0.0 ? s.maskPeriodMm : std::clamp(inst.focalMm / 150.0, D / 40.0, D / 8.0);
        p.optics.mask.bahtinovAngleDeg = 20.0;
        p.optics.mask.rotationDeg = s.maskRotDeg;
    }
    // The spider, the struts, a mask and the wavefront belong to the tube; the sensor's roll turns the sensor under
    // them, so on the sensor they turn by +roll (kernel angles run from image +x towards +y, clockwise on screen, the
    // way the sky turns when roll grows). A lens's iris turns with the camera body: it stays.
    if (s.rollDeg != 0.0)
    {
        p.optics.vanes.rotationDeg += s.rollDeg;
        for (photo::PsfStrut &st : p.optics.struts) st.normalDeg += s.rollDeg;
        p.optics.mask.rotationDeg += s.rollDeg;
        auto turn = [&](double &cosTerm, double &sinTerm, int mAz) {
            const double a = mAz * s.rollDeg * kRadP, c = std::cos(a), sn = std::sin(a);
            const double ct = cosTerm * c - sinTerm * sn, stn = cosTerm * sn + sinTerm * c;
            cosTerm = ct;
            sinTerm = stn;
        };
        turn(p.optics.zernike.astigVertical, p.optics.zernike.astigOblique, 2);
        turn(p.optics.zernike.comaX, p.optics.zernike.comaY, 1);
        turn(p.optics.zernike.trefoilX, p.optics.zernike.trefoilY, 3);
    }
    // A focuser offset d at focal ratio N is d / (8 N^2) of wavefront peak to valley = that / (2 sqrt 3) RMS (Z4).
    const double N = inst.focalRatio();
    out->defocusWaves = p.optics.zernike.defocus + s.defocusWaves + s.focusOffsetUm / (16.0 * std::sqrt(3.0) * N * N * 0.55);
    p.optics.zernike.defocus = out->defocusWaves;
    p.optics.zernike.referenceNm = 550.0;
    const double blur = inst.blurFwhmArcsec();
    p.seeing.fwhmArcsec = std::sqrt(seeing * seeing + blur * blur);
    out->seeingArcsec = p.seeing.fwhmArcsec;
    p.plateScaleArcsec = out->plate;
    p.oversample = kOs;
    p.wideSize = 129;
    p.gridSize = std::clamp(s.grid, 256, 4096);
    out->stampSigmaPx = 1e9;
    for (size_t b = 0; b < inst.bands.size(); ++b)
    {
        const double lam = inst.bands[b].lambdaNm, w = bandWidthFrac(inst.bands[b].name);
        p.band = photo::PsfBand::flat(lam * (1.0 - 0.5 * w), lam * (1.0 + 0.5 * w), 5);
        photo::PsfResult r = photo::buildPsf(p);
        if (!r.ok && p.gridSize < 2048)
        {
            photo::PsfBuildParams q = p;
            q.gridSize = 2048;
            r = photo::buildPsf(q);
        }
        if (!r.ok)
        {
            out->error = inst.bands[b].name + ": " + r.error;
            return out;
        }
        out->band.push_back(std::move(r));
        out->bandName.push_back(inst.bands[b].name);
        out->bandNm.push_back({lam * (1.0 - 0.5 * w), lam * (1.0 + 0.5 * w)});
        out->stampSigmaPx = std::min(out->stampSigmaPx, inst.psfSigmaPx(seeing, (int)b, bin));
    }
    out->band.shrink_to_fit(); // the kernels keep pointers into it
    for (const photo::PsfResult &r : out->band) out->kern.push_back(assemble(r, out->plate));
    out->ok = true;
    out->wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

// The pupil PSF as a PsfModel. configure() starts a build on another thread when anything it depends on changed;
// until the build is in (poll), sigmaPx / reachPx answer with the Gaussian estimate and kernels() is null.
struct PupilPsfModel final : PsfModel
{
    Settings set;
    double fallbackSigma = 1.0, wideThresholdE = std::numeric_limits<double>::infinity();
    std::shared_ptr<const Built> cur;
    std::future<std::shared_ptr<Built>> job;
    std::string wantKey;
    photo::Instrument wantInst;
    double wantSeeing = 2.0;
    int wantBin = 1;
    uint64_t builds = 0;

    const char *name() const override { return "pupil"; }
    void configure(const photo::Instrument &inst, double seeingFwhmArcsec, int band, int bin) override
    {
        fallbackSigma = inst.psfSigmaPx(seeingFwhmArcsec, band, bin);
        wantInst = inst;
        wantSeeing = seeingFwhmArcsec;
        wantBin = bin;
        std::ostringstream k;
        k.precision(12);
        k << inst.id << '|' << inst.apertureMm << '|' << inst.obstruction << '|' << inst.focalMm << '|' << inst.pixelUm << '|' << bin << '|'
          << inst.blurFwhmUm << '|' << inst.spiderVanes << '|' << inst.vaneWidthMm << '|' << inst.vaneRotationDeg << '|' << inst.struts.size()
          << '|' << (int)inst.mask.kind << '|' << inst.aberrations.defocus << '|' << inst.irisBlades << '|' << inst.irisRotationDeg << '|'
          << seeingFwhmArcsec << '|' << set.defocusWaves << '|' << set.focusOffsetUm << '|' << set.mask << '|' << set.maskRotDeg << '|'
          << set.maskPeriodMm << '|' << set.vanes << '|' << set.vaneWidthMm << '|' << set.vaneRotDeg << '|' << set.blades << '|'
          << set.bladeRotDeg << '|' << set.grid << '|' << set.rollDeg;
        for (const auto &b : inst.bands) k << '|' << b.name;
        wantKey = k.str();
        launch();
    }
    void launch()
    {
        if (job.valid() || wantKey.empty() || (cur && cur->key == wantKey)) return;
        job = std::async(std::launch::async, buildAll, wantInst, wantSeeing, wantBin, set, wantKey);
    }
    // Takes a finished build (wait: blocks for it). True when `cur` changed. A build that was overtaken by another
    // configure() is dropped and the wanted one started.
    bool poll(bool wait)
    {
        bool changed = false;
        for (;;)
        {
            if (!job.valid()) launch();
            if (!job.valid()) break;
            if (!wait && job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) break;
            std::shared_ptr<Built> b = job.get();
            if (b->key == wantKey)
            {
                cur = b;
                changed = true;
                ++builds;
                if (!b->ok) Log::line("photo: pupil PSF build failed (" + b->error + "): drawing the Gaussian");
            }
        }
        return changed;
    }
    bool ready() const { return cur && cur->key == wantKey; }
    bool usable() const { return ready() && cur->ok; }
    double sigmaPx() const override
    {
        return usable() ? cur->band[(size_t)cur->primary].fwhmArcsec / cur->plate / 2.3548200450309493 : fallbackSigma;
    }
    double reachPx() const override { return usable() ? cur->kern[(size_t)cur->primary].cHalf + 2.5 : 4.0 * fallbackSigma + 2.0; }
    void setRoll(double deg) override { set.rollDeg = std::remainder(deg, 360.0); }
    double encircledEnergy(double radiusPx, int band, double fracX, double fracY) const override
    {
        if (!usable()) return PsfModel::encircledEnergy(radiusPx, band, fracX, fracY);
        const size_t b = band >= 0 && (size_t)band < cur->kern.size() ? (size_t)band : (size_t)cur->primary;
        return cur->kern[b].encircled(radiusPx, fracX, fracY);
    }
    const photo::PsfResult *kernels() const override { return usable() ? &cur->band[(size_t)cur->primary] : nullptr; }
    double wideFluxThreshold() const override { return wideThresholdE; }
};

std::shared_ptr<PupilPsfModel> &pupilModel()
{
    static std::shared_ptr<PupilPsfModel> m = std::make_shared<PupilPsfModel>();
    return m;
}
std::shared_ptr<GaussianPsf> &gaussianModel()
{
    static std::shared_ptr<GaussianPsf> m = std::make_shared<GaussianPsf>();
    return m;
}

} // namespace

std::shared_ptr<PsfModel> satphoto::defaultPsfModel() { return pupilModel(); }

// ── The GPU side: three textures, their parameters, one descriptor set (set 0 of the splat pipeline, set 1 of the
//    compute accumulation) ──
struct SatelliteSim::PhotoState::PsfGpu
{
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkBuffer ubo = VK_NULL_HANDLE;
    VmaAllocation uboMem = VK_NULL_HANDLE;
    void *uboMap = nullptr;
    struct Tex
    {
        VkImage img = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    } tex[3]; // core, wide, wings
    std::shared_ptr<const Built> built; // what the textures hold; null: none (every instance is a Gaussian)
    bool active = false;                // the pupil model draws
    // Per unit of flux, from `built` (the tier tests of pushPsfInst).
    bool hasWide = false, hasFar = false;
    double coreHalfPx = 1.0, wideHalfPx = 1.0, coreStampPx = 1.0, farStampPx = 1.0;
    double wingPeak[3] = {0, 0, 0};  // the brightest wing pixel's share of a star's light, per band
    double wingLinePx = 1.0;         // a streak of F / L per px peaks in the wings at F / L x wingLinePx x wingPeak
    int nSpikes = 0;
    std::vector<double> lutRpx;      // the wing table's radii, px
    std::vector<double> lutFar[3];   // per px at that radius: the halo + the brightest spike's ridge, per band
    // The exposure's bookkeeping.
    double floorE = 1.0, noiseE = 1.0, tierScale = 1.0;
    double batchS = 0.0; // the exposure time one batch covers (an instance covering more is charged its share per batch)
    double batchCap = 1e30, batchSpentWide = 0.0, batchSpentFar = 0.0, spentWide = 0.0, spentFar = 0.0;
    double hist[32] = {};
    uint64_t nCore = 0, nWide = 0, nFar = 0, nDemoted = 0, nFarSkipped = 0, nFarCandidates = 0;
    double maxFarReachPx = 0.0;
    // The smooth wing of the exposure: what the core tier's sources (grid 0, kernel k1) and the wide tier's without
    // far wings (grid 1, kernel k2: the light beyond the wide box) owe the frame, summed per kWingQ-px cell as they
    // are queued and convolved once when every source is in (wingFlush). The grid covers the target + the wing's
    // reach on every side; its cell (0, 0) starts at target pixel (-kWingReachPx, -kWingReachPx).
    bool hasWing = false, wingFlushed = false, wingAny[2] = {false, false};
    int wingW = 0, wingH = 0, wingFftN = 0; // wingFftN: the last flush's FFT size (0: stamped directly)
    std::vector<double> wingSrc[2][3];
    std::vector<std::complex<float>> wingSpec[2][3]; // the kernels' spectra at wingN, of `wingSpecOf`
    const Built *wingSpecOf = nullptr;
    int wingSpecN = 0;
    // What far-wing instances leave undrawn (the halo past their reach, below the floor): added with the smooth wing
    // through 16-px cells. One entry per place and reach; past kFarResMax the light is only reported (beyondReachE).
    struct FarRes
    {
        double x, y, reach, e[3];
    };
    static constexpr size_t kFarResMax = 512;
    std::vector<FarRes> farRes;
    std::unordered_map<uint64_t, size_t> farResAt;
    double farResE = 0.0;
    double wingDepositedE[2] = {0.0, 0.0}, wingLostE = 0.0, wingLayerE = 0.0, wingMs = 0.0, beyondReachE = 0.0, allE = 0.0;
    // Non-finite values the wing flush met and dropped (halo table entries, far-remainder entries and cells, grid
    // cells). Never expected: each is a bug upstream. The first of an exposure is logged with its inputs; the sky gate
    // wants 0 (psf.wing.nonfinite).
    uint64_t wingNonFinite = 0;
    void wingDeposit(int grid, double x0, double y0, double x1, double y1, const double e[3], int bands)
    {
        const double L = std::hypot(x1 - x0, y1 - y0);
        auto cell = [&](double x, double y, double &u, double &v) {
            u = (x + kWingReachPx) / kWingQ - 0.5;
            v = (y + kWingReachPx) / kWingQ - 0.5;
        };
        double u, v;
        if (L < 0.5 * kWingQ)
        {
            cell(0.5 * (x0 + x1), 0.5 * (y0 + y1), u, v);
            const int ix = (int)std::floor(u), iy = (int)std::floor(v);
            if (ix < 0 || iy < 0 || ix + 1 >= wingW || iy + 1 >= wingH)
            {
                wingLostE += e[0];
                return;
            }
            const double fx = u - ix, fy = v - iy;
            const size_t at = (size_t)iy * wingW + ix;
            for (int b = 0; b < bands; ++b)
            {
                double *g = &wingSrc[grid][b][at];
                g[0] += e[b] * (1.0 - fx) * (1.0 - fy);
                g[1] += e[b] * fx * (1.0 - fy);
                g[wingW] += e[b] * (1.0 - fx) * fy;
                g[wingW + 1] += e[b] * fx * fy;
            }
        }
        else
        {
            // A moving source: its light along the segment, a sample every half cell into the nearest cell.
            const int n = (int)std::ceil(L / (0.5 * kWingQ));
            for (int k = 0; k < n; ++k)
            {
                const double t = (k + 0.5) / n;
                cell(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, u, v);
                const int ix = (int)std::floor(u + 0.5), iy = (int)std::floor(v + 0.5);
                if (ix < 0 || iy < 0 || ix >= wingW || iy >= wingH)
                {
                    wingLostE += e[0] / n;
                    continue;
                }
                for (int b = 0; b < bands; ++b) wingSrc[grid][b][(size_t)iy * wingW + ix] += e[b] / n;
            }
        }
        wingAny[grid] = true;
        wingDepositedE[grid] += e[0];
    }
};

VkDescriptorSetLayout SatelliteSim::PhotoState::psfSetLayout() const { return psfGpu ? psfGpu->layout : VK_NULL_HANDLE; }
VkDescriptorSet SatelliteSim::PhotoState::psfSet() const { return psfGpu ? psfGpu->set : VK_NULL_HANDLE; }

void SatelliteSim::PhotoState::destroyPsfGpu(VkDevice device)
{
    if (!psfGpu) return;
    PsfGpu &G = *psfGpu;
    for (PsfGpu::Tex &t : G.tex)
    {
        if (t.view) vkDestroyImageView(device, t.view, nullptr);
        if (t.img) vkDestroyImage(device, t.img, nullptr);
        if (t.mem) vmaFreeMem(device, t.mem, nullptr);
    }
    if (G.ubo)
    {
        vmaUnmapMem(device, G.uboMem);
        vkDestroyBuffer(device, G.ubo, nullptr);
        vmaFreeMem(device, G.uboMem, nullptr);
    }
    if (G.pool) vkDestroyDescriptorPool(device, G.pool, nullptr);
    if (G.layout) vkDestroyDescriptorSetLayout(device, G.layout, nullptr);
    if (G.sampler) vkDestroySampler(device, G.sampler, nullptr);
    psfGpu.reset();
}

namespace
{
// An RGBA32F texture from host data (w x h x 4 floats), replacing `t`. The caller has drained the frames.
template <class Tex> void makeTexture(VulkanContext &ctx, Tex &t, uint32_t w, uint32_t h, const std::vector<float> &px)
{
    const VkDevice dev = ctx.device;
    if (t.view) vkDestroyImageView(dev, t.view, nullptr);
    if (t.img) vkDestroyImage(dev, t.img, nullptr);
    if (t.mem) vmaFreeMem(dev, t.mem, nullptr);
    t = Tex{};
    ctx.createImage(w, h, VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, t.img, t.mem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vci.image = t.img;
    vkCreateImageView(dev, &vci, nullptr, &t.view);
    const VkDeviceSize bytes = (VkDeviceSize)w * h * 16;
    VkBuffer stage = VK_NULL_HANDLE;
    VmaAllocation stageMem = VK_NULL_HANDLE;
    ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stage, stageMem);
    void *p = nullptr;
    if (vmaMapMem(dev, stageMem, 0, bytes, 0, &p) == VK_SUCCESS)
    {
        std::memcpy(p, px.data(), (size_t)bytes);
        vmaUnmapMem(dev, stageMem);
    }
    auto cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, t.img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(cmd, stage, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ctx.imageBarrier(cmd, t.img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(dev, stage, nullptr);
    vmaFreeMem(dev, stageMem, nullptr);
}
} // namespace

// The kernels of one build as textures + the parameters sensor_psf.glsl reads + the numbers the tier tests use.
// `b` null or failed: placeholders (nothing samples them: every instance is then a Gaussian).
void SatelliteSim::PhotoState::uploadPsf(VulkanContext &ctx)
{
    PsfGpu &G = *psfGpu;
    PupilPsfModel *pm = dynamic_cast<PupilPsfModel *>(satphoto::psfModel().get());
    std::shared_ptr<const Built> b = pm && pm->usable() ? pm->cur : nullptr;
    ctx.drainFrames();
    GpuPsfParams P{};
    G.hasWide = G.hasFar = G.hasWing = false;
    G.nSpikes = 0;
    G.lutRpx.clear();
    if (!b)
    {
        const std::vector<float> zero(4 * 4 * 4, 0.0f);
        for (PsfGpu::Tex &t : G.tex) makeTexture(ctx, t, 4, 4, zero);
        P.core = P.wide = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        P.wing = glm::vec4(1.0f, 0.0f, 1.0f, 2.0f);
    }
    else
    {
        const size_t nb = b->band.size();
        const photo::PsfResult &pr = b->band[(size_t)b->primary];
        // ── Core: the residual of the true kernel over the smooth wing (BandKernels::core), every sub-pixel phase
        //    summing to 1 - the wing, so a core-tier source's residual + wing is exactly its electrons ──
        int hC = 1, hW = 1;
        for (const BandKernels &k : b->kern)
        {
            hC = std::max(hC, k.cHalf);
            hW = std::max(hW, k.boxHalf);
        }
        const int hkC = hC * kOs, wC = 2 * hkC + 3;
        std::vector<float> core((size_t)wC * wC * 4, 0.0f);
        const int hkW = hW * kOs, wW = 2 * hkW + 3;
        std::vector<float> wide((size_t)wW * wW * 4, 0.0f);
        G.hasWing = true;
        for (size_t ib = 0; ib < nb; ++ib)
        {
            const BandKernels &k = b->kern[ib];
            const int n = 2 * k.cHalf * kOs + 1, off = hkC - n / 2 + 1;
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) core[((size_t)(y + off) * wC + (x + off)) * 4 + ib] = k.core[(size_t)y * n + x];
            // ── Wide: the whole kernel in true fractions of the PSF (core box + wings), no normalisation ──
            const int offW = hkW - k.hk;
            for (int y = 0; y < k.w; ++y)
                for (int x = 0; x < k.w; ++x) wide[((size_t)(y + offW) * wW + (x + offW)) * 4 + ib] = (float)k.full[(size_t)y * k.w + x];
            G.wingPeak[ib] = k.cap; // the brightest pixel a core-tier source does not draw at full resolution
            if (!(k.sumK1 > 0.0)) G.hasWing = false;
        }
        makeTexture(ctx, G.tex[0], (uint32_t)wC, (uint32_t)wC, core);
        makeTexture(ctx, G.tex[1], (uint32_t)wW, (uint32_t)wW, wide);
        const BandKernels &pk = b->kern[(size_t)b->primary];
        G.hasWide = pr.wide.size > 0 && pk.cap > 0.0;
        G.coreHalfPx = hC + 1.0 / kOs + 0.01;
        G.wideHalfPx = hW + 1.0 / kOs + 0.01;
        // The sweep's stamp spacing. An undersampled PSF (sigma under ~0.4 px) is held to 1.25 sigma, at least 0.25 px:
        // its kernel is the pupil PSF integrated over a pixel, sharper than the Gaussian of that sigma, and at the
        // Gaussian's spacing a long trail rippled by a few per cent (sensor_psf.glsl psfStamps).
        G.coreStampPx = std::min(1.25 * std::sqrt(b->stampSigmaPx * b->stampSigmaPx + 1.0 / 12.0), std::max(0.25, 1.25 * b->stampSigmaPx));
        G.wingLinePx = pk.wingLinePx; // a streak's ridge outside the core box over the plateau
        // ── Wings beyond the wide kernel: ln of the halo (per arcsec^2) and of each spike's line density (per arcsec)
        //    on the primary band's radii ──
        const photo::PsfWings &pw = pr.wings;
        const int nR = (int)pw.radiusArcsec.size();
        std::vector<int> keep; // the primary band's spikes, the brightest kMaxSpikes
        for (int s = 0; s < (int)pw.spikes.size(); ++s) keep.push_back(s);
        auto weight = [&](int s) {
            double a = 0.0;
            for (float v : pw.spikes[(size_t)s].lineDensity) a += v;
            return a;
        };
        std::sort(keep.begin(), keep.end(), [&](int x, int y) { return weight(x) > weight(y); });
        if ((int)keep.size() > kMaxSpikes) keep.resize(kMaxSpikes);
        G.nSpikes = (int)keep.size();
        const double sigT = std::max(pw.spikeWidthArcsec / b->plate / 2.3548200450309493, 0.3);
        const double ridge = std::erf(0.5 / (1.41421356 * sigT)); // a spike's share in the pixel it runs through
        if (nR >= 2 && G.hasWide)
        {
            const int rows = 1 + kMaxSpikes;
            std::vector<float> wing((size_t)nR * rows * 4, -69.0f);
            G.lutRpx.resize((size_t)nR);
            for (size_t ib = 0; ib < 3; ++ib) G.lutFar[ib].assign((size_t)nR, 0.0);
            for (int i = 0; i < nR; ++i)
            {
                const double rr = pw.radiusArcsec[(size_t)i];
                G.lutRpx[(size_t)i] = rr / b->plate;
                for (size_t ib = 0; ib < nb; ++ib)
                {
                    const photo::PsfWings &w = b->band[ib].wings;
                    const double halo = lnInterp(w.radiusArcsec, w.radial, rr);
                    wing[((size_t)i) * 4 + ib] = (float)std::log(std::max(halo, 1e-30));
                    double spikeMax = 0.0;
                    for (int k = 0; k < G.nSpikes; ++k)
                    {
                        const double ang = pw.spikes[(size_t)keep[(size_t)k]].angleDeg;
                        double ld = 0.0;
                        for (const photo::PsfSpike &sp : w.spikes)
                        {
                            const double d = std::abs(std::remainder(sp.angleDeg - ang, 360.0));
                            if (d < 3.0) ld = std::max(ld, lnInterp(w.radiusArcsec, sp.lineDensity, rr));
                        }
                        wing[((size_t)(1 + k) * nR + i) * 4 + ib] = (float)std::log(std::max(ld, 1e-30));
                        spikeMax = std::max(spikeMax, ld);
                    }
                    G.lutFar[ib][(size_t)i] = halo * b->plate * b->plate + spikeMax * b->plate * ridge;
                }
            }
            makeTexture(ctx, G.tex[2], (uint32_t)nR, (uint32_t)rows, wing);
            G.hasFar = true;
            P.wing = glm::vec4((float)b->plate, (float)std::log(pw.radiusArcsec.front()),
                               (float)((nR - 1) / std::log(pw.radiusArcsec.back() / pw.radiusArcsec.front())), (float)nR);
        }
        else
        {
            makeTexture(ctx, G.tex[2], 4, 4, std::vector<float>(64, -69.0f));
            P.wing = glm::vec4((float)b->plate, 0.0f, 1.0f, 2.0f);
        }
        G.farStampPx = G.nSpikes > 0 ? std::max(1.0, 0.6 * sigT * 2.3548) : 4.0;
        P.core = glm::vec4((float)kOs, (float)(hkC + 1), (float)G.coreHalfPx, (float)G.coreStampPx);
        P.wide = glm::vec4((float)kOs, (float)(hkW + 1), (float)G.wideHalfPx, (float)G.farStampPx);
        P.spike = glm::vec4((float)G.nSpikes, (float)(1.0 / (1.41421356 * sigT)), (float)hkW, 0.0f);
        for (int k = 0; k < G.nSpikes; ++k)
        {
            const double a = pw.spikes[(size_t)keep[(size_t)k]].angleDeg * kRadP;
            P.spikeDir[k] = glm::vec4((float)std::cos(a), (float)std::sin(a), (float)(1 + k), 0.0f);
        }
    }
    std::memcpy(G.uboMap, &P, sizeof(P));
    VkDescriptorBufferInfo bi{G.ubo, 0, sizeof(GpuPsfParams)};
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet w[4] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, G.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi, nullptr};
    for (uint32_t i = 0; i < 3; ++i)
    {
        ii[i] = {G.sampler, G.tex[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w[1 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, G.set, 1 + i, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii[i], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(ctx.device, 4, w, 0, nullptr);
    G.built = b;
    G.active = b != nullptr;
}

// The descriptor set layout, the set, the parameter buffer and the textures, on first use (ensureGpu calls this
// before it makes the pipelines that bind the set).
void SatelliteSim::PhotoState::ensurePsfGpu(VulkanContext &ctx)
{
    psfCtx = &ctx;
    if (psfGpu && psfGpu->layout) return;
    psfGpu = std::make_shared<PsfGpu>();
    PsfGpu &G = *psfGpu;
    const VkDevice dev = ctx.device;
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST; // sensor_psf.glsl reads texels and interpolates itself
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(dev, &sci, nullptr, &G.sampler);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding lb[4] = {};
    lb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stages, nullptr};
    for (uint32_t i = 1; i < 4; ++i) lb[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4;
    li.pBindings = lb;
    vkCreateDescriptorSetLayout(dev, &li, nullptr, &G.layout);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(dev, &pi, nullptr, &G.pool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = G.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &G.layout;
    vkAllocateDescriptorSets(dev, &ai, &G.set);
    ctx.createBuffer(sizeof(GpuPsfParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, G.ubo, G.uboMem);
    vmaMapMem(dev, G.uboMem, 0, sizeof(GpuPsfParams), 0, &G.uboMap);
    uploadPsf(ctx);
}

// A finished build into the textures (wait: block for the one in flight). Never during an exposure: the kernels an
// exposure started with are the ones it ends with.
void SatelliteSim::PhotoState::syncPsf(bool wait)
{
    PsfModel &m = *satphoto::psfModel();
    PupilPsfModel *pm = dynamic_cast<PupilPsfModel *>(&m);
    if (pm) pm->poll(wait);
    if (psfGpu && psfCtx && !exposing)
    {
        const std::shared_ptr<const Built> want = pm && pm->usable() ? pm->cur : nullptr;
        if (psfGpu->built != want) uploadPsf(*psfCtx);
    }
    sigmaPx = m.sigmaPx();
    psfReachPx = m.reachPx();
}

// An exposure starts: the kernels are in, the floor the wings are drawn down to is set from the frame's expected
// pixel noise (sky + dark over the exposure, read noise), and the tier counters start again.
void SatelliteSim::PhotoState::beginPsf(SatelliteSim &sim)
{
    syncPsf(true);
    if (!psfGpu) return;
    PsfGpu &G = *psfGpu;
    PupilPsfModel &pm = *pupilModel();
    const photo::Instrument &I = cur();
    const int pb = bands() == 3 ? 1 : 0;
    double sky = 0.0;
    if (wantSky)
    {
        double bearing = std::atan2(zEnu.x, zEnu.y);
        if (bearing < 0.0) bearing += 2.0 * kPiP;
        double lumB[3];
        skyLumBands(sim, bearing, std::max(zEnu.z, 0.0), lumB); // band pb's own colour of the sky
        sky = I.skyElectronsPerPxSec(0.0, pb, bin) * lumB[pb];
    }
    G.noiseE = std::sqrt((sky + I.darkEPerS * bin * bin) * exposureS + I.readNoiseE * I.readNoiseE);
    G.floorE = std::max(pm.set.floorSigma * G.noiseE, 1e-6);
    pm.wideThresholdE = G.hasWide ? G.floorE / G.wingPeak[pb] : std::numeric_limits<double>::infinity();
    G.tierScale = 1.0;
    const double batches = std::max(1.0, std::ceil(std::ceil(exposureS / std::max(subStepS, 1e-4) - 1e-9) / (double)(kSensorSlots - 1)));
    G.batchCap = pm.set.budget / batches;
    G.batchS = exposureS / batches;
    G.batchSpentWide = G.batchSpentFar = G.spentWide = G.spentFar = 0.0;
    std::fill(std::begin(G.hist), std::end(G.hist), 0.0);
    G.nCore = G.nWide = G.nFar = G.nDemoted = G.nFarSkipped = G.nFarCandidates = 0;
    G.maxFarReachPx = 0.0;
    psfSmooth = PsfSmoothStats{};
    // The smooth wing's source grids, empty.
    G.wingFlushed = false;
    G.wingAny[0] = G.wingAny[1] = false;
    G.wingDepositedE[0] = G.wingDepositedE[1] = G.wingLostE = G.wingLayerE = G.wingMs = G.beyondReachE = G.allE = G.farResE = 0.0;
    G.wingNonFinite = 0;
    G.farRes.clear();
    G.farResAt.clear();
    G.wingW = (int)std::ceil((tw + 2.0 * kWingReachPx) / kWingQ);
    G.wingH = (int)std::ceil((th + 2.0 * kWingReachPx) / kWingQ);
    const bool on = G.active && G.hasWing && pm.set.wing;
    for (int g = 0; g < 2; ++g)
        for (int b = 0; b < 3; ++b)
        {
            if (on && b < bands()) G.wingSrc[g][b].assign((size_t)G.wingW * G.wingH, 0.0);
            else std::vector<double>().swap(G.wingSrc[g][b]);
        }
}

// Every source of the exposure is queued: the smooth wing they owe the frame, as one image layer. Each band's source
// grids are convolved with their kernels (one FFT each, the spectra kept per build), brought to the target's
// resolution bilinearly and added like any smooth image. True: a layer was queued now (the exposure ends after it is
// drawn); false: nothing to add, or already done.
bool SatelliteSim::PhotoState::psfWingFlush()
{
    if (!psfGpu || psfGpu->wingFlushed) return false;
    PsfGpu &G = *psfGpu;
    G.wingFlushed = true;
    FPROF_SCOPE("photo.psfWing");
    if (!G.active || !G.built || G.wingSrc[0][0].empty() || (!G.wingAny[0] && !G.wingAny[1] && G.farRes.empty())) return false;
    const auto t0w = std::chrono::steady_clock::now();
    const Built &B = *G.built;
    const int nb = bands(), gw = G.wingW, gh = G.wingH, nk = 2 * kWingM + 1;
    // Few sources: their kernels are stamped directly (a field of five stars costs nothing); else one FFT per grid.
    std::vector<uint32_t> cells[2];
    bool sparse = true;
    for (int g = 0; g < 2 && sparse; ++g)
        if (G.wingAny[g])
            for (size_t i = 0; i < G.wingSrc[g][0].size() && sparse; ++i)
            {
                bool any = false;
                for (int b = 0; b < nb; ++b) any = any || G.wingSrc[g][b][i] != 0.0;
                if (any) cells[g].push_back((uint32_t)i);
                sparse = cells[0].size() + cells[1].size() <= 1024;
            }
    int n = 256;
    while (n < std::max(gw, gh)) n <<= 1;
    if (sparse) n = 2;
    const photo::PsfFft2D fft(n);
    if (!sparse && (G.wingSpecOf != &B || G.wingSpecN != n))
    {
        for (auto &g : G.wingSpec)
            for (auto &v : g) std::vector<std::complex<float>>().swap(v);
        G.wingSpecOf = &B;
        G.wingSpecN = n;
    }
    std::vector<std::complex<double>> A(sparse ? 0 : (size_t)n * n), T;
    std::vector<double> low((size_t)gw * gh);
    auto load = [&](std::vector<std::complex<double>> &dst, int g, int b) {
        std::fill(dst.begin(), dst.end(), std::complex<double>(0.0, 0.0));
        const std::vector<double> &src = G.wingSrc[g][b];
        for (int y = 0; y < gh; ++y)
            for (int x = 0; x < gw; ++x) dst[(size_t)y * n + x] = src[(size_t)y * gw + x];
        fft.forward(dst.data());
        std::vector<std::complex<float>> &spec = G.wingSpec[g][b];
        if (spec.empty())
        {
            std::vector<std::complex<double>> K((size_t)n * n, std::complex<double>(0.0, 0.0));
            const std::vector<double> &k = g == 0 ? B.kern[(size_t)b].k1 : B.kern[(size_t)b].k2;
            for (int j = -kWingM; j <= kWingM; ++j)
                for (int i = -kWingM; i <= kWingM; ++i)
                    K[(size_t)((j + n) % n) * n + (size_t)((i + n) % n)] = k[(size_t)(j + kWingM) * nk + (i + kWingM)];
            fft.forward(K.data());
            spec.resize((size_t)n * n);
            for (size_t i = 0; i < spec.size(); ++i) spec[i] = std::complex<float>((float)K[i].real(), (float)K[i].imag());
        }
        for (size_t i = 0; i < dst.size(); ++i) dst[i] *= std::complex<double>(spec[i].real(), spec[i].imag());
    };
    // The far wings' remainder: per entry the halo x (1 - the far tier's fade) beyond 0.8 x its reach, outside the
    // wide box, at the centres of 16-px cells (cell (0, 0) starts at target pixel (-16, -16)).
    constexpr int kFarQ = 16;
    const int fw = (int)tw / kFarQ + 3, fh = (int)th / kFarQ + 3;
    std::vector<double> farLow;
    const bool anyFar = !G.farRes.empty();
    std::vector<float> haloPx; // per band: the halo per pixel at r px from the source, r = 0 .. kFarMaxPx
    // The layers hold the cells themselves (per pixel) and the image-add pass blends them bilinearly at the target's
    // pixels (layerCreateScaled with the cells' phase): the same values the CPU upsample to a target-sized image gave,
    // without a 64 - 256 MB image built and uploaded per exposure.
    std::vector<float> wingNodes((size_t)gw * gh * (size_t)nb), farNodes(anyFar ? (size_t)fw * fh * (size_t)nb : 0);
    const double inv = 1.0 / (kWingQ * kWingQ);
    for (int b = 0; b < nb; ++b)
    {
        if (sparse)
        {
            std::fill(low.begin(), low.end(), 0.0);
            for (int g = 0; g < 2; ++g)
            {
                const std::vector<double> &k = g == 0 ? B.kern[(size_t)b].k1 : B.kern[(size_t)b].k2;
                for (uint32_t c : cells[g])
                {
                    const double f = G.wingSrc[g][b][c];
                    const int cx = (int)(c % (uint32_t)gw), cy = (int)(c / (uint32_t)gw);
                    const int j0 = std::max(-kWingM, -cy), j1 = std::min(kWingM, gh - 1 - cy), i0 = std::max(-kWingM, -cx), i1 = std::min(kWingM, gw - 1 - cx);
                    for (int j = j0; j <= j1; ++j)
                    {
                        const double *kr = &k[(size_t)(j + kWingM) * nk + kWingM];
                        double *lr = &low[(size_t)(cy + j) * gw + cx];
                        for (int i = i0; i <= i1; ++i) lr[i] += f * kr[i];
                    }
                }
            }
        }
        else
        {
            if (G.wingAny[0]) load(A, 0, b);
            else std::fill(A.begin(), A.end(), std::complex<double>(0.0, 0.0));
            if (G.wingAny[1])
            {
                T.resize(A.size());
                load(T, 1, b);
                for (size_t i = 0; i < A.size(); ++i) A[i] += T[i];
            }
            fft.inverse(A.data());
            const double s = 1.0 / ((double)n * n);
            for (int y = 0; y < gh; ++y)
                for (int x = 0; x < gw; ++x) low[(size_t)y * gw + x] = A[(size_t)y * n + x].real() * s;
        }
        for (size_t i = 0; i < low.size(); ++i) wingNodes[(size_t)b * gw * gh + i] = (float)(low[i] * inv);
        if (anyFar)
        {
            const BandKernels &k = B.kern[(size_t)b];
            const int nr = (int)kFarMaxPx + 2;
            haloPx.resize((size_t)nr);
            for (int r = 0; r < nr; ++r)
            {
                const double h = r < 1 ? 0.0 : k.plate * k.plate * lnInterp(k.wings->radiusArcsec, k.wings->radial, r * k.plate);
                if (!std::isfinite(h) && G.wingNonFinite++ == 0)
                {
                    const std::vector<float> &xs = k.wings->radiusArcsec, &ys = k.wings->radial;
                    const size_t i = std::min((size_t)(std::upper_bound(xs.begin(), xs.end(), (float)(r * k.plate)) - xs.begin()), xs.size() - 1);
                    std::ostringstream m;
                    m << "photo: PSF wing flush: non-finite halo at r " << r << " px (band " << b << ", plate " << k.plate << ", table " << xs.size()
                      << " entries; at " << i << ": x " << (i ? xs[i - 1] : 0.0f) << ".." << xs[i] << ", y " << (i ? ys[i - 1] : 0.0f) << ".." << ys[i] << ")";
                    Log::line(m.str());
                }
                haloPx[(size_t)r] = std::isfinite(h) ? (float)h : 0.0f;
            }
            farLow.assign((size_t)fw * fh, 0.0);
            const double box = k.boxHalf + 0.5;
            std::atomic<int> badCells{0};
            for (const PsfGpu::FarRes &f : G.farRes)
            {
                if (!(f.e[b] > 0.0)) continue;
                if (!std::isfinite(f.x) || !std::isfinite(f.y) || !std::isfinite(f.reach) || !std::isfinite(f.e[b]))
                {
                    if (G.wingNonFinite++ == 0)
                        Log::line("photo: PSF wing flush: non-finite far remainder (x " + std::to_string(f.x) + ", y " + std::to_string(f.y) +
                                  ", reach " + std::to_string(f.reach) + ", e " + std::to_string(f.e[b]) + ")");
                    continue;
                }
                const double rIn = 0.8 * f.reach, amp = f.e[b] * kFarQ * kFarQ;
                photo::psfParallelFor(fh, [&](int cy) {
                    const double dy = (cy - 0.5) * kFarQ - f.y;
                    for (int cx = 0; cx < fw; ++cx)
                    {
                        const double dx = (cx - 0.5) * kFarQ - f.x, r = std::hypot(dx, dy);
                        if (r <= rIn || r >= kFarMaxPx || std::max(std::abs(dx), std::abs(dy)) < box) continue;
                        const double t = std::min((r - rIn) / (f.reach - rIn), 1.0), w = t * t * (3.0 - 2.0 * t);
                        const int ir = (int)r;
                        const double c = amp * w * (haloPx[(size_t)ir] + (haloPx[(size_t)ir + 1] - haloPx[(size_t)ir]) * (r - ir));
                        if (std::isfinite(c)) farLow[(size_t)cy * fw + cx] += c;
                        else badCells.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            }
            if (const int nbad = badCells.load())
            {
                if (G.wingNonFinite == 0) Log::line("photo: PSF wing flush: " + std::to_string(nbad) + " non-finite far-remainder cells (band " + std::to_string(b) + ")");
                G.wingNonFinite += (uint64_t)nbad;
            }
            for (size_t i = 0; i < farLow.size(); ++i) farNodes[(size_t)b * fw * fh + i] = (float)(farLow[i] / (kFarQ * kFarQ));
        }
    }
    // Cell (i, j) of the wing's grid is centred on target coordinate ((i + 0.5) kWingQ - kWingReachPx, ...); the far
    // remainder's cell (i, j) on ((i - 0.5) kFarQ, ...).
    const double wph = 0.5 * kWingQ - kWingReachPx, fph = -0.5 * kFarQ;
    // A non-finite cell (a NaN in the grid, the transform or the far remainder) would spread over a 4-8 px (wing) or
    // 16-32 px (far remainder) block of the target: it is dropped (0), counted in psf.wing.nonfinite and logged.
    uint64_t badNodes = 0;
    for (float &v : wingNodes)
        if (!std::isfinite(v)) v = 0.0f, ++badNodes;
    for (float &v : farNodes)
        if (!std::isfinite(v)) v = 0.0f, ++badNodes;
    if (badNodes)
    {
        if (G.wingNonFinite == 0) Log::line("photo: PSF wing flush: " + std::to_string(badNodes) + " non-finite grid cells");
        G.wingNonFinite += badNodes;
    }
    double tot[3] = {0, 0, 0}, ftot[3] = {0, 0, 0};
    layerScaledSum(wingNodes.data(), gw, gh, 0, 0, (int)tw, (int)th, kWingQ, nb, tot, wph, wph);
    if (anyFar) layerScaledSum(farNodes.data(), fw, fh, 0, 0, (int)tw, (int)th, kFarQ, nb, ftot, fph, fph);
    G.wingLayerE = tot[0] + ftot[0];
    int id = -1;
    {
        id = layerCreateScaled(wingNodes.data(), gw, gh, 0, 0, (int)tw, (int)th, kWingQ, wph, wph);
        if (id >= 0)
        {
            layerAdd(id, 1.0); // the cells are electrons: x 1 s
            layerRelease(id);
        }
        if (anyFar)
        {
            const int fid = layerCreateScaled(farNodes.data(), fw, fh, 0, 0, (int)tw, (int)th, kFarQ, fph, fph);
            if (fid >= 0)
            {
                layerAdd(fid, 1.0);
                layerRelease(fid);
            }
        }
    }
    for (auto &g : G.wingSrc)
        for (auto &v : g) std::vector<double>().swap(v);
    G.wingFftN = sparse ? 0 : n;
    G.wingMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0w).count();
    return id >= 0;
}

// Once per frame (draw): the wide tier's threshold for the batches to come, from what this batch's candidates would
// have cost. The scale is the smallest power of two of the floor at which a batch fits its share of the budget.
void SatelliteSim::PhotoState::endPsfBatch()
{
    if (!psfGpu || !psfGpu->active) return;
    PsfGpu &G = *psfGpu;
    double total = 0.0;
    for (double h : G.hist) total += h;
    if (total > 0.0)
    {
        double acc = 0.0;
        int k = 32;
        while (k > 0 && acc + G.hist[k - 1] <= G.batchCap) acc += G.hist[--k];
        G.tierScale = std::max(G.tierScale, std::ldexp(1.0, k));
        std::fill(std::begin(G.hist), std::end(G.hist), 0.0);
    }
    G.batchSpentWide = G.batchSpentFar = 0.0;
}

// How far from its segment an instance puts light (sensor_psf.glsl psfReach): the compute path's tile binning.
float SatelliteSim::PhotoState::instReach(const GpuSensorInst &g) const
{
    const float a = g.flux.w;
    if (a > 0.0f || !psfGpu) return 4.0f * std::max(a, 0.05f) + 1.5f;
    if (a > -15.0f)
    {
        const glm::vec2 d(g.seg.z - g.seg.x, g.seg.w - g.seg.y);
        const float L = glm::length(d);
        const glm::vec2 u = L > 1e-6f ? d / L : glm::vec2(1.0f, 0.0f);
        return (float)(a > -1.5f ? psfGpu->coreHalfPx : psfGpu->wideHalfPx) * (std::abs(u.x) + std::abs(u.y));
    }
    return -a - 16.0f;
}

// One source segment into the queue with the pupil PSF: the core kernel, or for a source whose wings would show
// above the floor the whole kernel plus the far wings. False: the pupil model is not drawing (pushInst then queues a
// Gaussian). `dt` is the time the segment covers (0: one sub-step).
bool SatelliteSim::PhotoState::pushPsfInst(double x0, double y0, double x1, double y1, const double e[3], double dt)
{
    if (!psfGpu || !psfGpu->active) return false;
    PsfGpu &G = *psfGpu;
    const double L = std::hypot(x1 - x0, y1 - y0);
    auto inReach = [&](double R) {
        return !(std::max(x0, x1) < -R || std::min(x0, x1) > tw + R || std::max(y0, y1) < -R || std::min(y0, y1) > th + R);
    };
    if (dt <= 0.0) dt = std::min(subStepS, exposureS);
    // How many instances like this one the exposure piles onto one pixel: all of them for a source that stays put,
    // only those within the wing's width for one that moves.
    const double pile = std::max(1.0, exposureS / std::max(dt, 1e-9));
    // An instance that covers several batches (a static source drawn once for the whole exposure) is drawn once: it
    // is charged the part of its cost that falls to one batch, so the exposure's budget is what bounds such sources,
    // not the share of the one batch they arrive in.
    const double share = std::min(1.0, G.batchS / std::max(dt, 1e-9));
    GpuSensorInst g;
    g.seg = glm::vec4((float)x0, (float)y0, (float)x1, (float)y1);
    g.flux = glm::vec4((float)e[0], (float)e[1], (float)e[2], kTierCore);
    bool wideTier = false;
    if (G.hasWide)
    {
        const double peak = std::max({e[0] * G.wingPeak[0], e[1] * G.wingPeak[1], e[2] * G.wingPeak[2]});
        const double rho = peak * (L > 1e-3 ? std::min(pile, G.wingLinePx / L) : pile) / G.floorE;
        if (rho >= 1.0)
        {
            const double R = G.wideHalfPx;
            const double cost = share * (L + 2.0 * R) * 2.0 * R * (L > G.coreStampPx ? 2.0 * R / G.coreStampPx : 1.0);
            G.hist[std::min(31, (int)std::log2(rho))] += cost;
            if (rho >= G.tierScale && G.batchSpentWide + cost <= 2.0 * G.batchCap)
            {
                wideTier = true;
                G.batchSpentWide += cost;
                G.spentWide += cost;
            }
            else
                ++G.nDemoted;
        }
    }
    const bool wingOn = !G.wingSrc[0][0].empty() && !G.wingFlushed;
    const int nb = bands();
    G.allE += e[0];
    if (!wideTier)
    {
        if (inReach(G.coreHalfPx * 1.4143 + 1.0))
        {
            queue.push_back(g);
            ++G.nCore;
        }
        if (wingOn) G.wingDeposit(0, x0, y0, x1, y1, e, nb); // its smooth wing, with the exposure's others
        return true;
    }
    if (inReach(G.wideHalfPx * 1.4143 + 1.0))
    {
        g.flux.w = kTierWide;
        queue.push_back(g);
        ++G.nWide;
    }
    // Beyond the wide box: far wings at full resolution where they show, else the smooth wing's outer part.
    auto beyond = [&]() {
        if (wingOn) G.wingDeposit(1, x0, y0, x1, y1, e, nb);
    };
    if (!G.hasFar || !pupilModel()->set.farWings)
    {
        beyond();
        return true;
    }
    // The far wings: out to the last radius where the halo or a spike's ridge is above the floor. A moving source's
    // light at distance r comes from about 2 r of its path.
    const int nR = (int)G.lutRpx.size();
    double reach = 0.0;
    for (int i = nR - 1; i >= 0 && G.lutRpx[(size_t)i] > G.wideHalfPx; --i)
    {
        const double r = G.lutRpx[(size_t)i];
        const double v = std::max({e[0] * G.lutFar[0][(size_t)i], e[1] * G.lutFar[1][(size_t)i], e[2] * G.lutFar[2][(size_t)i]});
        if (v * (L > 1e-3 ? std::min(pile, 2.0 * r / L) : pile) >= G.floorE)
        {
            reach = r;
            break;
        }
    }
    if (reach <= G.wideHalfPx)
    {
        beyond();
        return true;
    }
    ++G.nFarCandidates;
    reach = std::min(reach / 0.8, kFarMaxPx); // sensor_psf.glsl fades the wings over the last fifth of the reach
    if (!inReach(reach)) return true;
    const double stamps = std::max(1.0, std::ceil(L / G.farStampPx));
    const double cost = share * (L + 2.0 * reach) * 2.0 * reach * std::min(stamps, 2.0 * reach / G.farStampPx) * (1.0 + 0.5 * G.nSpikes);
    if (G.batchSpentFar + cost > 2.0 * G.batchCap)
    {
        ++G.nFarSkipped;
        beyond();
        return true;
    }
    // What the far wings leave undrawn (the halo past their fade) goes in with the smooth wing; when that is off or
    // its list is full, the light is only reported (an estimate from the halo table).
    bool overflow = false;
    if (wingOn)
    {
        const double mx = 0.5 * (x0 + x1), my = 0.5 * (y0 + y1);
        const uint64_t key = ((uint64_t)(uint32_t)(int32_t)std::floor(mx / 4.0) << 40) ^ ((uint64_t)(uint32_t)(int32_t)std::floor(my / 4.0) << 16) ^
                             (uint64_t)(uint32_t)std::lround(reach);
        auto it = G.farResAt.find(key);
        if (it != G.farResAt.end())
            for (int b = 0; b < 3; ++b) G.farRes[it->second].e[b] += e[b];
        else if (G.farRes.size() < PsfGpu::kFarResMax)
        {
            G.farResAt[key] = G.farRes.size();
            G.farRes.push_back({mx, my, reach, {e[0], e[1], e[2]}});
        }
        else
            overflow = true;
    }
    if ((!wingOn || overflow) && G.built)
    {
        const BandKernels &k = G.built->kern[(size_t)G.built->primary];
        const double rr = 0.9 * reach * k.plate;
        const std::vector<float> &ra = k.wings->radiusArcsec;
        if (!k.haloBeyond.empty() && rr < ra.back())
        {
            const size_t i = std::min((size_t)(std::upper_bound(ra.begin(), ra.end(), (float)rr) - ra.begin()), ra.size() - 1);
            G.beyondReachE += e[G.built->primary] * k.haloBeyond[i];
        }
        else if (!k.haloBeyond.empty())
            G.beyondReachE += e[G.built->primary] * k.haloBeyond.back() * ra.back() / rr;
    }
    G.batchSpentFar += cost;
    G.spentFar += cost;
    G.maxFarReachPx = std::max(G.maxFarReachPx, reach);
    const int parts = (int)std::ceil(stamps / kFarStampsMax);
    for (int k = 0; k < parts; ++k)
    {
        const double u0 = (double)k / parts, u1 = (double)(k + 1) / parts;
        GpuSensorInst f;
        f.seg = glm::vec4((float)(x0 + (x1 - x0) * u0), (float)(y0 + (y1 - y0) * u0), (float)(x0 + (x1 - x0) * u1), (float)(y0 + (y1 - y0) * u1));
        f.flux = glm::vec4((float)(e[0] / parts), (float)(e[1] / parts), (float)(e[2] / parts), kTierFarBase - (float)reach);
        queue.push_back(f);
        ++G.nFar;
    }
    return true;
}

// ── Control (seam 4): what a UI window calls. Each one only records the setting; the kernels follow at the next
//    refreshPsf() (a build on another thread; psfReady() polls it, psfWait() and the start of an exposure block). ──
bool SatelliteSim::PhotoState::setPsfModel(const std::string &name)
{
    const std::string n = lowerP(name);
    if (n == "pupil") satphoto::psfModel() = pupilModel();
    else if (n == "gaussian" || n == "gauss") satphoto::psfModel() = gaussianModel();
    else return false;
    return true;
}
void SatelliteSim::PhotoState::setPsfFocus(double defocusWavesRms) { pupilModel()->set.defocusWaves = std::clamp(defocusWavesRms, -20.0, 20.0); }
void SatelliteSim::PhotoState::setPsfFocusOffset(double micrometres) { pupilModel()->set.focusOffsetUm = std::clamp(micrometres, -1e5, 1e5); }
void SatelliteSim::PhotoState::setPsfMask(int kind, double rotationDeg, double periodMm)
{
    Settings &s = pupilModel()->set;
    s.mask = std::clamp(kind, -1, 1);
    s.maskRotDeg = rotationDeg;
    s.maskPeriodMm = std::max(periodMm, 0.0);
}
void SatelliteSim::PhotoState::setPsfSpider(int vanes, double widthMm, double rotationDeg)
{
    Settings &s = pupilModel()->set;
    s.vanes = std::clamp(vanes, -1, 12);
    s.vaneWidthMm = std::max(widthMm, 0.0);
    s.vaneRotDeg = rotationDeg;
}
void SatelliteSim::PhotoState::setPsfIris(int blades, double rotationDeg)
{
    Settings &s = pupilModel()->set;
    s.blades = std::clamp(blades, -1, 24);
    s.bladeRotDeg = rotationDeg;
}
void SatelliteSim::PhotoState::setPsfFloor(double sigmas) { pupilModel()->set.floorSigma = std::clamp(sigmas, 1e-4, 100.0); }
void SatelliteSim::PhotoState::setPsfBudget(double pixelTaps) { pupilModel()->set.budget = std::clamp(pixelTaps, 0.0, 1e12); }
// The PSF on smooth light: a provider's raster (planar bands x h x w, row 0 at the top; SourceBatch::addImage's and
// layerCreate's layout) convolved in place, per band, with the PSF's core kernel: the whole-pixel kernel at the
// centred phase inside the core box (seeing + diffraction + the lens blur; 1.75 FWHM, ~95 % of the light), scaled to
// sum 1. The wide wings and the spikes are left out: on smooth light they move a few per cent of it by tens of
// pixels. (rx, ry, rw, rh) is the part of the raster to do (default all of it): its edges reflect and its sum is kept
// to float precision, so nothing leaks between boxes packed into one raster. A band whose kernel has over 90 % in
// its central pixel is left alone. Cost is bounded: the full 2-D kernel while pixels x taps <= 4e8, beyond that the
// kernel's two marginals one after the other (exact for a Gaussian; the error against the full kernel is reported
// in `psf.smooth`). False: nothing was done (no kernel, or every band skipped).
bool SatelliteSim::PhotoState::psfConvolveImage(float *planes, int w, int h, int rx, int ry, int rw, int rh)
{
    if (rw < 0) rw = w - rx;
    if (rh < 0) rh = h - ry;
    if (!planes || w <= 0 || h <= 0 || rx < 0 || ry < 0 || rw <= 0 || rh <= 0 || rx + rw > w || ry + rh > h) return false;
    const auto t0c = std::chrono::steady_clock::now();
    const PupilPsfModel *pm = dynamic_cast<const PupilPsfModel *>(satphoto::psfModel().get());
    const int nb = bands();
    bool did = false;
    std::vector<double> ker, kx, ky;
    std::vector<float> src((size_t)rw * rh), mid;
    for (int b = 0; b < nb; ++b)
    {
        int H = 0;
        if (pm && pm->usable())
        {
            const BandKernels &k = pm->cur->kern[std::min((size_t)b, pm->cur->kern.size() - 1)];
            H = k.cHalf;
            ker.assign((size_t)(2 * H + 1) * (2 * H + 1), 0.0);
            for (int j = -H; j <= H; ++j)
                for (int i = -H; i <= H; ++i) ker[(size_t)(j + H) * (2 * H + 1) + (i + H)] = k.tap(i, j);
        }
        else
        {
            const double s = std::max(satphoto::psfModel()->sigmaPx(), 0.05), q = 1.0 / (s * 1.4142135623730951);
            H = std::min((int)std::ceil(4.0 * s) + 1, 40);
            ker.assign((size_t)(2 * H + 1) * (2 * H + 1), 0.0);
            for (int j = -H; j <= H; ++j)
                for (int i = -H; i <= H; ++i)
                    ker[(size_t)(j + H) * (2 * H + 1) + (i + H)] =
                        0.25 * (std::erf((i + 0.5) * q) - std::erf((i - 0.5) * q)) * (std::erf((j + 0.5) * q) - std::erf((j - 0.5) * q));
        }
        const int n = 2 * H + 1;
        double sum = 0.0;
        for (double v : ker) sum += v;
        if (!(sum > 0.0)) continue;
        for (double &v : ker) v /= sum;
        psfSmooth.centre = ker[(size_t)H * n + H];
        if (psfSmooth.centre > 0.9) // the PSF is under a pixel: nothing to blur at this sampling
        {
            ++psfSmooth.skipped;
            continue;
        }
        kx.assign((size_t)n, 0.0);
        ky.assign((size_t)n, 0.0);
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) kx[(size_t)i] += ker[(size_t)j * n + i], ky[(size_t)j] += ker[(size_t)j * n + i];
        double sepErr = 0.0;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) sepErr = std::max(sepErr, std::abs(ker[(size_t)j * n + i] - kx[(size_t)i] * ky[(size_t)j]));
        psfSmooth.separableError = sepErr / psfSmooth.centre;
        const bool full = (double)rw * rh * n * n <= 4e8;
        float *plane = planes + (size_t)b * w * h;
        double before = 0.0;
        for (int y = 0; y < rh; ++y)
            for (int x = 0; x < rw; ++x) before += (src[(size_t)y * rw + x] = plane[(size_t)(ry + y) * w + rx + x]);
        auto refl = [](int i, int m) { return i < 0 ? std::min(-i - 1, m - 1) : (i >= m ? std::max(2 * m - i - 1, 0) : i); };
        std::vector<double> rowSum((size_t)rh, 0.0);
        if (full)
            photo::psfParallelFor(rh, [&](int y) {
                double acc = 0.0;
                for (int x = 0; x < rw; ++x)
                {
                    double v = 0.0;
                    const bool inner = x >= H && x < rw - H && y >= H && y < rh - H;
                    for (int j = -H; j <= H; ++j)
                    {
                        const double *kr = &ker[(size_t)(j + H) * n + H];
                        if (inner)
                        {
                            const float *sr = &src[(size_t)(y - j) * rw + x];
                            for (int i = -H; i <= H; ++i) v += kr[i] * sr[-i];
                        }
                        else
                        {
                            const float *sr = &src[(size_t)refl(y - j, rh) * rw];
                            for (int i = -H; i <= H; ++i) v += kr[i] * sr[refl(x - i, rw)];
                        }
                    }
                    plane[(size_t)(ry + y) * w + rx + x] = (float)v;
                    acc += v;
                }
                rowSum[(size_t)y] = acc;
            });
        else
        {
            mid.resize(src.size());
            photo::psfParallelFor(rh, [&](int y) {
                for (int x = 0; x < rw; ++x)
                {
                    double v = 0.0;
                    for (int i = -H; i <= H; ++i) v += kx[(size_t)(i + H)] * src[(size_t)y * rw + refl(x - i, rw)];
                    mid[(size_t)y * rw + x] = (float)v;
                }
            });
            photo::psfParallelFor(rh, [&](int y) {
                double acc = 0.0;
                for (int x = 0; x < rw; ++x)
                {
                    double v = 0.0;
                    for (int j = -H; j <= H; ++j) v += ky[(size_t)(j + H)] * mid[(size_t)refl(y - j, rh) * rw + x];
                    plane[(size_t)(ry + y) * w + rx + x] = (float)v;
                    acc += v;
                }
                rowSum[(size_t)y] = acc;
            });
        }
        double after = 0.0;
        for (double v : rowSum) after += v;
        if (after > 0.0 && before > 0.0)
        {
            const float f = (float)(before / after); // 1 to ~1e-6: the reflecting edge and float32
            if (f != 1.0f)
                for (int y = 0; y < rh; ++y)
                    for (int x = 0; x < rw; ++x) plane[(size_t)(ry + y) * w + rx + x] *= f;
        }
        psfSmooth.kernelPx = n;
        psfSmooth.separable = !full;
        ++psfSmooth.convolved;
        did = true;
    }
    psfSmooth.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0c).count();
    return did;
}

double SatelliteSim::PhotoState::psfEncircled(double radiusPx, int band, double fracX, double fracY) const
{
    return satphoto::psfModel()->encircledEnergy(radiusPx, band, fracX, fracY);
}
bool SatelliteSim::PhotoState::psfReady()
{
    refreshPsf();
    PupilPsfModel *pm = dynamic_cast<PupilPsfModel *>(satphoto::psfModel().get());
    return !pm || pm->ready();
}
void SatelliteSim::PhotoState::psfWait()
{
    refreshPsf();
    syncPsf(true);
}

nlohmann::json SatelliteSim::PhotoState::psfJson() const
{
    nlohmann::json j;
    const PsfModel &m = *satphoto::psfModel();
    const PupilPsfModel &pm = *pupilModel();
    const bool pupil = &m == &pm;
    j["model"] = m.name();
    j["sigma_px"] = m.sigmaPx();
    const Settings &s = pm.set;
    j["settings"] = {{"defocus_waves", s.defocusWaves}, {"focus_um", s.focusOffsetUm}, {"mask", s.mask == 1 ? "bahtinov" : (s.mask == 0 ? "none" : "instrument")},
                     {"mask_rotation_deg", s.maskRotDeg}, {"mask_period_mm", s.maskPeriodMm}, {"vanes", s.vanes}, {"vane_width_mm", s.vaneWidthMm},
                     {"vane_rotation_deg", s.vaneRotDeg}, {"blades", s.blades}, {"blade_rotation_deg", s.bladeRotDeg}, {"grid", s.grid},
                     {"far", s.farWings}, {"wing", s.wing}, {"floor_sigma", s.floorSigma}, {"budget", s.budget}, {"roll_deg", s.rollDeg}};
    if (!pupil) return j;
    j["ready"] = pm.ready();
    j["builds"] = pm.builds;
    if (pm.cur)
    {
        const Built &b = *pm.cur;
        j["ok"] = b.ok;
        if (!b.ok) j["error"] = b.error;
        j["build_ms"] = b.wallMs;
        j["defocus_waves_total"] = b.defocusWaves;
        j["oversample"] = kOs;
        j["plate_arcsec_px"] = b.plate;
        j["seeing_and_blur_arcsec"] = b.seeingArcsec;
        nlohmann::json bands = nlohmann::json::array();
        for (size_t i = 0; i < b.band.size(); ++i)
        {
            const photo::PsfResult &r = b.band[i];
            nlohmann::json sp = nlohmann::json::array();
            for (const photo::PsfSpike &k : r.wings.spikes) sp.push_back(k.angleDeg);
            // Encircled energy: the fraction of a source's electrons in the pixels whose centre is within r px of
            // it (the source at a pixel centre), the same for every tier.
            const BandKernels &k = b.kern[i];
            nlohmann::json eeR = nlohmann::json::array(), eeF = nlohmann::json::array();
            for (double rpx : {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0, 12.0, 16.0, 20.0, 24.0, 32.0, 48.0, 64.0, 96.0, 128.0, 192.0, 256.0})
            {
                eeR.push_back(rpx);
                eeF.push_back(k.encircled(rpx, 0.5, 0.5));
            }
            bands.push_back({{"ee", {{"r_px", eeR}, {"fraction", eeF}}}, {"core_box_px", 2 * k.cHalf + 1}, {"wing_plateau", k.cap},
                             {"wing_smooth_fraction", k.sumK1}, {"wing_beyond_wide_fraction", k.sumK2}, {"halo_scale_beyond_wide", k.beyondScale},
                             {"name", b.bandName[i]}, {"band_nm", {b.bandNm[i][0], b.bandNm[i][1]}}, {"fwhm_arcsec", r.fwhmArcsec}, {"fwhm_px", r.fwhmArcsec / b.plate}, {"strehl", r.strehl},
                             {"core_px", r.core.pixels}, {"wide_px", r.wide.pixels}, {"core_fraction", r.coreFraction},
                             {"wing_fraction", r.wingFraction}, {"energy_beyond_wide", 1.0 - r.coreFraction - r.wingFraction},
                             {"energy_beyond_grid", r.wings.energyBeyondGrid}, {"wing_peak", r.wingFraction * r.wingPeak},
                             {"grid", r.gridSize}, {"build_ms", r.buildMs}, {"spikes_deg", sp}, {"spike_width_arcsec", r.wings.spikeWidthArcsec}});
        }
        j["bands"] = bands;
    }
    j["smooth"] = {{"on", psfSmoothLight}, {"rasters_convolved", psfSmooth.convolved}, {"skipped_sub_pixel", psfSmooth.skipped}, {"kernel_px", psfSmooth.kernelPx},
                   {"centre_fraction", psfSmooth.centre}, {"separable", psfSmooth.separable}, {"separable_error_of_peak", psfSmooth.separableError},
                   {"ms", psfSmooth.ms}};
    if (psfGpu)
    {
        const PsfGpu &G = *psfGpu;
        j["drawing"] = G.active ? "pupil" : "gaussian";
        j["tiers"] = {{"noise_e", G.noiseE}, {"floor_e", G.floorE}, {"wide_threshold_e", pm.wideThresholdE == std::numeric_limits<double>::infinity() ? nlohmann::json(nullptr) : nlohmann::json(pm.wideThresholdE)},
                      {"threshold_scale", G.tierScale}, {"core", G.nCore}, {"wide", G.nWide}, {"far", G.nFar}, {"demoted", G.nDemoted},
                      {"far_candidates", G.nFarCandidates}, {"far_skipped", G.nFarSkipped}, {"max_far_reach_px", G.maxFarReachPx},
                      {"cost_wide", G.spentWide}, {"cost_far", G.spentFar}, {"core_half_px", G.coreHalfPx}, {"wide_half_px", G.wideHalfPx},
                      {"stamp_px", G.coreStampPx}, {"far_stamp_px", G.farStampPx}, {"wing_line_px", G.wingLinePx}, {"spikes_drawn", G.nSpikes},
                      {"has_wide", G.hasWide}, {"has_far", G.hasFar}};
        j["wing"] = {{"on", G.hasWing && s.wing}, {"cell_px", kWingQ}, {"reach_px", kWingReachPx}, {"grid", {G.wingW, G.wingH}},
                     {"core_tier_e", G.wingDepositedE[0]}, {"wide_tier_e", G.wingDepositedE[1]}, {"outside_grid_e", G.wingLostE},
                     {"layer_e", G.wingLayerE}, {"nonfinite", G.wingNonFinite}, {"fft_n", G.wingFftN}, {"far_remainder_sources", G.farRes.size()}, {"beyond_far_reach_e", G.beyondReachE}, {"sources_e", G.allE}, {"ms", G.wingMs}};
    }
    return j;
}

// ── Harness: sensor psf [ee=<r,..> [phase=<fx>,<fy>] [band=<i>]] [wing=0|1] [state] [model=pupil|gaussian] [defocus=<waves>] [focus_um=<um>] [mask=none|bahtinov|instrument]
//    [maskrot=<deg>] [period=<mm>] [vanes=<n>|instrument] [vanewidth=<mm>] [vanerot=<deg>] [blades=<n>|instrument]
//    [bladerot=<deg>] [floor=<sigma>] [budget=<px taps>] [far=0|1] [grid=<N>] [reset=1] ──
harness::Status SatelliteSim::PhotoState::harnessPsf(SatelliteSim &sim, harness::Active &a)
{
    (void)sim;
    const harness::Command &c = a.cmd;
    Settings &s = pupilModel()->set;
    auto orInst = [&](const char *key, int cur) {
        const std::string v = lowerP(c.str(key));
        return (v == "instrument" || v == "auto") ? -1 : (int)c.num(key, cur);
    };
    if (c.flag("reset", false)) s = Settings{};
    if (c.has("model") && !setPsfModel(c.str("model")))
    {
        a.error = "sensor psf: model=pupil|gaussian";
        return harness::Status::Error;
    }
    if (c.has("defocus")) setPsfFocus(c.num("defocus", 0.0));
    if (c.has("focus_um")) setPsfFocusOffset(c.num("focus_um", 0.0));
    if (c.has("mask") || c.has("maskrot") || c.has("period"))
    {
        int kind = s.mask;
        if (c.has("mask"))
        {
            const std::string v = lowerP(c.str("mask"));
            if (v != "none" && v != "bahtinov" && v != "instrument" && v != "off" && v != "on")
            {
                a.error = "sensor psf: mask=none|bahtinov|instrument";
                return harness::Status::Error;
            }
            kind = (v == "bahtinov" || v == "on") ? 1 : ((v == "none" || v == "off") ? 0 : -1);
        }
        setPsfMask(kind, c.num("maskrot", s.maskRotDeg), c.num("period", s.maskPeriodMm));
    }
    if (c.has("vanes") || c.has("vanewidth") || c.has("vanerot"))
        setPsfSpider(c.has("vanes") ? orInst("vanes", s.vanes) : s.vanes, c.num("vanewidth", s.vaneWidthMm), c.num("vanerot", s.vaneRotDeg));
    if (c.has("blades") || c.has("bladerot")) setPsfIris(c.has("blades") ? orInst("blades", s.blades) : s.blades, c.num("bladerot", s.bladeRotDeg));
    if (c.has("floor")) setPsfFloor(c.num("floor", 0.1));
    if (c.has("budget")) setPsfBudget(c.num("budget", 6e8));
    if (c.has("grid")) s.grid = (int)c.num("grid", 1024);
    if (c.has("far")) s.farWings = c.flag("far", true);
    if (c.has("wing")) s.wing = c.flag("wing", true);
    if (c.has("smooth")) psfSmoothLight = c.flag("smooth", true);
    psfWait();
    a.result["psf"] = psfJson();
    if (c.has("ee"))
    {
        // ee=<r,r,...> [phase=<fx>,<fy>] [band=<i>]: the model's encircled energy for a source at that place in its pixel.
        std::vector<double> rs, ph;
        auto list = [](const std::string &v, std::vector<double> &out) {
            std::stringstream ss(v);
            std::string t;
            while (std::getline(ss, t, ','))
                if (!t.empty()) out.push_back(std::atof(t.c_str()));
        };
        list(c.str("ee"), rs);
        list(c.str("phase"), ph);
        const double fx = ph.size() >= 2 ? ph[0] - std::floor(ph[0]) : 0.5, fy = ph.size() >= 2 ? ph[1] - std::floor(ph[1]) : 0.5;
        const int band = (int)c.num("band", -1);
        nlohmann::json fr = nlohmann::json::array();
        for (double r : rs) fr.push_back(psfEncircled(r, band, fx, fy));
        a.result["ee"] = {{"r_px", rs}, {"fraction", fr}, {"phase", {fx, fy}}, {"band", band}};
    }
    return harness::Status::Done;
}
