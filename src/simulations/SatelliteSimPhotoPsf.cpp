// Photo mode, the pupil PSF on the sensor (docs/subsystems/photo-mode.md, "The pupil PSF on the sensor"): the
// PsfModel that builds kernels with photo::buildPsf off the frame thread, their textures and descriptor set, the
// tier of each splat instance (core / wide / far wings) with its cost budget, and the harness command `sensor psf`.
// The drawing itself is shaders/include/sensor_psf.glsl, shared by the blend path and sensor_accum.comp.

#include "SatelliteSimPhoto.h"
#include "photo/PupilPsf.h"

#include <future>
#include <sstream>

using namespace satphoto;

namespace
{
constexpr int kOs = 3;          // kernel samples per pixel per axis (PsfBuildParams::oversample)
constexpr int kMaxSpikes = 12;  // sensor_psf.glsl spikeDir[]
constexpr float kTierCore = -1.0f, kTierWide = -2.0f, kTierFarBase = -16.0f; // GpuSensorInst::flux.a (sensor_psf.glsl)
constexpr double kFarStampsMax = 48.0; // sensor_psf.glsl psfStamps
constexpr double kFarMaxPx = 4096.0;   // the wing table's reach (PsfBuildParams::wingMaxRadiusArcsec = 0)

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
    bool farWings = true;    // draw the halo and spikes beyond the wide kernel
    double floorSigma = 0.1; // wings are drawn down to this many sigma of the frame's pixel noise
    double budget = 6e8;     // pixel x tap evaluations the wide tier and the far wings may spend per exposure, each
};

struct Built
{
    std::string key, error;
    bool ok = false;
    std::vector<photo::PsfResult> band; // one per instrument band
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
          << set.bladeRotDeg << '|' << set.grid;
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
    double reachPx() const override { return usable() ? 0.5 * cur->band[(size_t)cur->primary].core.pixels + 2.0 : 4.0 * fallbackSigma + 2.0; }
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

// y at x on a table given over ln(x), linear in ln-ln (a power law is exact); clamped at both ends.
double lnInterp(const std::vector<float> &xs, const std::vector<float> &ys, double x)
{
    if (xs.empty()) return 0.0;
    if (x <= xs.front()) return ys.front();
    if (x >= xs.back()) return ys.back();
    const size_t i = (size_t)(std::upper_bound(xs.begin(), xs.end(), (float)x) - xs.begin());
    const double a = std::max((double)ys[i - 1], 1e-30), b = std::max((double)ys[i], 1e-30);
    const double f = std::log(x / xs[i - 1]) / std::log((double)xs[i] / xs[i - 1]);
    return std::exp(std::log(a) + (std::log(b) - std::log(a)) * f);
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
    double batchCap = 1e30, batchSpentWide = 0.0, batchSpentFar = 0.0, spentWide = 0.0, spentFar = 0.0;
    double hist[32] = {};
    uint64_t nCore = 0, nWide = 0, nFar = 0, nDemoted = 0, nFarSkipped = 0, nFarCandidates = 0;
    double maxFarReachPx = 0.0;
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
    G.hasWide = G.hasFar = false;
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
        // ── Core: every sub-pixel phase normalised to sum 1, so a core-tier source deposits exactly its electrons ──
        int hC = 1, hW = 1;
        for (const photo::PsfResult &r : b->band)
        {
            hC = std::max(hC, r.core.pixels / 2);
            hW = std::max(hW, std::max(r.core.pixels, r.wide.pixels) / 2);
        }
        const int hkC = hC * kOs, wC = 2 * hkC + 3;
        std::vector<float> core((size_t)wC * wC * 4, 0.0f);
        const int hkW = hW * kOs, wW = 2 * hkW + 3;
        std::vector<float> wide((size_t)wW * wW * 4, 0.0f);
        for (size_t ib = 0; ib < nb; ++ib)
        {
            const photo::PsfResult &r = b->band[ib];
            const int n = r.core.size, off = hkC - n / 2 + 1;
            std::vector<double> phase((size_t)kOs * kOs, 0.0);
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) phase[(size_t)(y % kOs) * kOs + (x % kOs)] += r.core.data[(size_t)y * n + x];
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x)
                {
                    const double s = phase[(size_t)(y % kOs) * kOs + (x % kOs)];
                    core[((size_t)(y + off) * wC + (x + off)) * 4 + ib] = s > 0.0 ? (float)(r.core.data[(size_t)y * n + x] / s) : 0.0f;
                }
            // ── Wide: the whole kernel in true fractions of the PSF (core box + wings), no normalisation ──
            const int offW = hkW - n / 2 + 1;
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x)
                    wide[((size_t)(y + offW) * wW + (x + offW)) * 4 + ib] = (float)(r.coreFraction * r.core.data[(size_t)y * n + x]);
            if (r.wide.size > 0)
            {
                const int m = r.wide.size, offM = hkW - m / 2 + 1;
                for (int y = 0; y < m; ++y)
                    for (int x = 0; x < m; ++x)
                        wide[((size_t)(y + offM) * wW + (x + offM)) * 4 + ib] += (float)(r.wingFraction * r.wide.data[(size_t)y * m + x]);
            }
            G.wingPeak[ib] = r.wingFraction * r.wingPeak;
        }
        makeTexture(ctx, G.tex[0], (uint32_t)wC, (uint32_t)wC, core);
        makeTexture(ctx, G.tex[1], (uint32_t)wW, (uint32_t)wW, wide);
        G.hasWide = pr.wide.size > 0 && pr.wingPeak > 0.0;
        G.coreHalfPx = hC + 1.0 / kOs + 0.01;
        G.wideHalfPx = hW + 1.0 / kOs + 0.01;
        G.coreStampPx = 1.25 * std::sqrt(b->stampSigmaPx * b->stampSigmaPx + 1.0 / 12.0);
        // A streak's wing ridge: the largest whole-pixel row sum of the wing kernel over its largest pixel.
        G.wingLinePx = 1.0;
        if (G.hasWide)
        {
            const int m = pr.wide.size;
            double best = 0.0;
            for (int y = 0; y < m; y += kOs)
            {
                double row = 0.0;
                for (int x = 0; x < m; x += kOs) row += pr.wide.data[(size_t)y * m + x];
                best = std::max(best, row);
            }
            G.wingLinePx = std::max(1.0, best / pr.wingPeak);
        }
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
        double lum = 0.0;
        if (!std::isnan(skyMagOverride)) lum = std::pow(10.0, -0.4 * skyMagOverride);
        else
        {
            double bearing = std::atan2(zEnu.x, zEnu.y);
            if (bearing < 0.0) bearing += 2.0 * kPiP;
            lum = (double)sim.starSkyLum((float)bearing, (float)std::max(zEnu.z, 0.0));
        }
        sky = I.skyElectronsPerPxSec(0.0, pb, bin) * lum;
    }
    G.noiseE = std::sqrt((sky + I.darkEPerS * bin * bin) * exposureS + I.readNoiseE * I.readNoiseE);
    G.floorE = std::max(pm.set.floorSigma * G.noiseE, 1e-6);
    pm.wideThresholdE = G.hasWide ? G.floorE / G.wingPeak[pb] : std::numeric_limits<double>::infinity();
    G.tierScale = 1.0;
    const double batches = std::max(1.0, std::ceil(std::ceil(exposureS / std::max(subStepS, 1e-4) - 1e-9) / (double)(kSensorSlots - 1)));
    G.batchCap = pm.set.budget / batches;
    G.batchSpentWide = G.batchSpentFar = G.spentWide = G.spentFar = 0.0;
    std::fill(std::begin(G.hist), std::end(G.hist), 0.0);
    G.nCore = G.nWide = G.nFar = G.nDemoted = G.nFarSkipped = G.nFarCandidates = 0;
    G.maxFarReachPx = 0.0;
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
            const double cost = (L + 2.0 * R) * 2.0 * R * (L > G.coreStampPx ? 2.0 * R / G.coreStampPx : 1.0);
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
    if (!wideTier)
    {
        if (inReach(G.coreHalfPx * 1.4143 + 1.0))
        {
            queue.push_back(g);
            ++G.nCore;
        }
        return true;
    }
    if (inReach(G.wideHalfPx * 1.4143 + 1.0))
    {
        g.flux.w = kTierWide;
        queue.push_back(g);
        ++G.nWide;
    }
    if (!G.hasFar || !pupilModel()->set.farWings) return true;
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
    if (reach <= G.wideHalfPx) return true;
    ++G.nFarCandidates;
    reach = std::min(reach / 0.8, kFarMaxPx); // sensor_psf.glsl fades the wings over the last fifth of the reach
    if (!inReach(reach)) return true;
    const double stamps = std::max(1.0, std::ceil(L / G.farStampPx));
    const double cost = (L + 2.0 * reach) * 2.0 * reach * std::min(stamps, 2.0 * reach / G.farStampPx) * (1.0 + 0.5 * G.nSpikes);
    if (G.batchSpentFar + cost > 2.0 * G.batchCap)
    {
        ++G.nFarSkipped;
        return true;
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
                     {"far", s.farWings}, {"floor_sigma", s.floorSigma}, {"budget", s.budget}};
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
            bands.push_back({{"name", b.bandName[i]}, {"band_nm", {b.bandNm[i][0], b.bandNm[i][1]}}, {"fwhm_arcsec", r.fwhmArcsec}, {"fwhm_px", r.fwhmArcsec / b.plate}, {"strehl", r.strehl},
                             {"core_px", r.core.pixels}, {"wide_px", r.wide.pixels}, {"core_fraction", r.coreFraction},
                             {"wing_fraction", r.wingFraction}, {"energy_beyond_wide", 1.0 - r.coreFraction - r.wingFraction},
                             {"energy_beyond_grid", r.wings.energyBeyondGrid}, {"wing_peak", r.wingFraction * r.wingPeak},
                             {"grid", r.gridSize}, {"build_ms", r.buildMs}, {"spikes_deg", sp}, {"spike_width_arcsec", r.wings.spikeWidthArcsec}});
        }
        j["bands"] = bands;
    }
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
    }
    return j;
}

// ── Harness: sensor psf [state] [model=pupil|gaussian] [defocus=<waves>] [focus_um=<um>] [mask=none|bahtinov|instrument]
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
    psfWait();
    a.result["psf"] = psfJson();
    return harness::Status::Done;
}
