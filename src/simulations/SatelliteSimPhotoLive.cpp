// SatelliteSimPhotoLive.cpp — Photo mode real-time GPU-resident Live Viewfinder & continuous Aperture/ISO metering.
//
// Runs inside the normal frame loop without camera hijack, without time pause, without resetting cloud history, and
// without CPU satellite readbacks:
//   1. recordPhotoLiveSatSnap (in recordCompute, right before sat_flare.comp): GPU-to-GPU copy of pre-flare
//      satVisibleBuf -> liveSatSnapBuf + 4-byte copy of satListBuf.count -> liveSatIndirectBuf.instanceCount.
//   2. recordPhotoLive (in recordPrePass, right after recordPhotoScene):
//        a) sat_sky_sensor.frag (reused SKY_SENSOR pipeline, flag 64 = liveEye) -> liveSceneImg (<=960 px long side,
//           RGBA32F, radiance in u, .a = surface distance or -cloudTransmittance).
//        b) liveRp into liveImg (<=960 px long side, RGBA32F, electrons/targetPx): the scene
//             - sensor_live_bg.frag (scene u * ePerU * cos^3 + darkE)
//             - sensor_sun_flare.vert + .frag (the Sun's flare for the instrument in use, additive: the disc's light
//               measured from liveSceneImg, the model of include/sensor_sun_flare.glsl; SatelliteSimPhotoSunFlare.cpp)
//        c) Blit liveImg -> 32x24 liveMeterImg -> copy to per-slot host-mapped liveMeterBuf (12 KB, zero stall).
//           The meter reads the scene BEFORE the points are drawn, as the exposure meter's render holds none
//           (photo-mode.md "The light meter", "Out"; issue_20261215_194909).
//        d) livePointRp into liveImg again (loaded, additive): the points
//             - sensor_live_star.vert + sensor_live_point.frag (~100k HYG stars, additive swept Gaussian)
//             - sensor_live_sat.vert  + sensor_live_point.frag (indirect visible satellites, additive swept Gaussian)
//   3. photoLivePoll (per frame, outside command recording): reads the finished slot's 32x24 floats, feeds
//      satphoto::meter() via meterFeedLive(), and when Auto Exposure (A) is ON runs a smooth Aperture/ISO/fast-shutter
//      live program line so night skies + satellites expose crisply at 30-60 fps and daylight stops down cleanly.
#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"
#include "SatelliteSimPhotoMeter.h"

#include <chrono>

using namespace satphoto;

namespace
{
constexpr uint32_t kLiveMaxSide = 960u;
constexpr uint32_t kLiveMeterW = 32u;
constexpr uint32_t kLiveMeterH = 24u;
constexpr uint32_t kLiveDynMax = 64u;             // dynamic point slots (planets + active comet heads) at tail of starBuf
constexpr double kLiveIsoCeiling = 25600.0;       // night live view ISO ceiling (e.g. modern mirrorless EVF)
constexpr double kLiveBaseShutterS = 1.0 / 30.0;  // nominal live viewfinder shutter (30 Hz)
constexpr double kLiveMaxShutterS = 0.25;         // slow-shutter boost ceiling at dark sites (short, crisp sat dashes)
constexpr double kLiveAutoIntervalMs = 240.0;     // damped live AE update cadence (~4 Hz, avoids exposure pumping/jitter)
constexpr double kLiveEvDeadband = 0.28;          // hysteresis band (EV) around target before stepping

struct LiveBgPC
{
    glm::vec4 ePerU; // rgb = e-/targetPx at 1 u over effective exposure time; a = darkE per targetPx
    glm::vec4 geom;  // x = tanHalfFovX, y = tanHalfFovY, z = liveW, w = liveH
};
static_assert(sizeof(LiveBgPC) == 32, "LiveBgPC layout (sensor_live_bg.frag)");

struct LivePassUBO
{
    glm::vec4 bx0;          // xyz = sensor right at t0 (ECI), w = focalPx (liveImg px)
    glm::vec4 by0;          // xyz = sensor up    at t0 (ECI), w = centreX (liveImg px)
    glm::vec4 bz0;          // xyz = sensor bore  at t0 (ECI), w = centreY (liveImg px)
    glm::vec4 bx1;          // xyz = sensor right at t1 (ECI), w = liveW
    glm::vec4 by1;          // xyz = sensor up    at t1 (ECI), w = liveH
    glm::vec4 bz1;          // xyz = sensor bore  at t1 (ECI), w = sigmaPx (liveImg px)
    glm::vec4 enuX;         // xyz = East  in ECI at t0,       w = deltaT (s)
    glm::vec4 enuY;         // xyz = North in ECI at t0,       w = liveShutterS (streak dt, s)
    glm::vec4 enuZ;         // xyz = Up    in ECI at t0,       w = areaScaleInv (liveW*liveH / (tw*th))
    glm::vec4 obsEci;       // xyz = obs ECI at t0 (m),        w = extinctionCoeff
    glm::vec4 satFluxScale; // rgb = e-/targetPx per unit physFlare, w = wantOcclude (0/1)
    glm::vec4 extra;        // x = earthOmega * liveShutterS,  y = cosField, z = minFlare, w = satOrbitCount
    glm::vec4 starScale;    // rgb = exposureS * areaScaleInv * (areaNow / starArea), w = bands
};
static_assert(sizeof(LivePassUBO) == 208, "LivePassUBO layout (sensor_live_star/sat.vert)");

struct LiveStarGpu
{
    glm::vec4 dirEci;
    glm::vec4 rateRgb;
};
static_assert(sizeof(LiveStarGpu) == 32, "LiveStarGpu layout (sensor_live_star.vert)");

double liveNowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double snapShutterStep(double t, double lo, double hi)
{
    const auto &steps = satphoto::shutterSpeeds();
    t = std::clamp(t, lo, hi);
    double best = t, bestD = 1e9;
    for (double s : steps)
    {
        if (s < lo * 0.9999 || s > hi * 1.0001) continue;
        const double d = std::abs(std::log(s / std::max(t, 1e-12)));
        if (d < bestD) bestD = d, best = s;
    }
    return best;
}

double snapIsoStep(double iso, double base, double hi)
{
    static const double kM[] = {1.0, 1.25, 1.6, 2.0, 2.5, 3.2, 4.0, 5.0, 6.4, 8.0, 10.0};
    iso = std::clamp(iso, base, hi);
    double best = base, bestD = 1e9;
    for (int k = 0; base * std::exp2(k / 3.0) <= hi * 1.0001; ++k)
    {
        double cand = base;
        if (k > 0)
        {
            const double x = base * std::exp2(k / 3.0);
            const double p = std::pow(10.0, std::floor(std::log10(x)));
            double bm = kM[0], bd = 1e9;
            for (double m : kM)
                if (std::abs(std::log(m * p / x)) < bd) bd = std::abs(std::log(m * p / x)), bm = m;
            cand = bm * p;
        }
        const double d = std::abs(std::log(cand / std::max(iso, 1.0)));
        if (d < bestD) bestD = d, best = cand;
    }
    return best;
}

double snapStopStep(double n, const std::vector<double> &stops, double lo, double hi)
{
    n = std::clamp(n, lo, hi);
    double best = lo, bestD = 1e9;
    for (double s : stops)
    {
        if (s < lo * 0.9999 || s > hi * 1.0001) continue;
        const double d = std::abs(std::log(s / std::max(n, 0.1)));
        if (d < bestD) bestD = d, best = s;
    }
    return best;
}

void barrierImg(VkCommandBuffer cmd, VkImage img, VkImageLayout oldL, VkImageLayout newL,
                VkAccessFlags srcA, VkAccessFlags dstA, VkPipelineStageFlags srcS, VkPipelineStageFlags dstS)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = oldL;
    b.newLayout = newL;
    b.srcAccessMask = srcA;
    b.dstAccessMask = dstA;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
}
} // namespace

struct SatelliteSim::PhotoState::Live
{
    static constexpr uint32_t kSlots = VulkanContext::kMaxFramesInFlight;

    bool init = false;
    bool ready = false; // true once at least one Live View frame has rendered into liveImg
    uint32_t w = 0, h = 0;
    uint32_t frameCount = 0;
    std::vector<float> gridRate; // the last metered frame's 32 x 24 cells, electrons / px / s per band (sensor live grid=1)
    int gridBands = 0;

    // Images & render passes
    VkRenderPass sceneRp = VK_NULL_HANDLE;
    VkRenderPass liveRp = VK_NULL_HANDLE;
    VkRenderPass livePointRp = VK_NULL_HANDLE; // the points over the metered scene: liveImg loaded (compatible with liveRp: liveFb, the pipelines)
    VkImage sceneImg = VK_NULL_HANDLE;
    VmaAllocation sceneMem = VK_NULL_HANDLE;
    VkImageView sceneView = VK_NULL_HANDLE;
    VkFramebuffer sceneFb = VK_NULL_HANDLE;

    VkImage liveImg = VK_NULL_HANDLE;
    VmaAllocation liveMem = VK_NULL_HANDLE;
    VkImageView liveView = VK_NULL_HANDLE;
    VkFramebuffer liveFb = VK_NULL_HANDLE;

    VkImage meterImg = VK_NULL_HANDLE;
    VmaAllocation meterMem = VK_NULL_HANDLE;
    VkImageView meterView = VK_NULL_HANDLE;

    // Pipelines & layouts
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout bgDescLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout starDescLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout satDescLayout = VK_NULL_HANDLE;
    VkPipelineLayout bgLayout = VK_NULL_HANDLE;
    VkPipelineLayout starLayout = VK_NULL_HANDLE;
    VkPipelineLayout satLayout = VK_NULL_HANDLE;
    VkPipelineLayout flareLayout = VK_NULL_HANDLE; // bgDescLayout + SunFlarePC (the Sun's flare; null pipe = no flare)
    VkPipeline flarePipe = VK_NULL_HANDLE;
    VkPipeline bgPipe = VK_NULL_HANDLE;
    VkPipeline starPipe = VK_NULL_HANDLE;
    VkPipeline satPipe = VK_NULL_HANDLE;

    VkDescriptorSet bgDescSet = VK_NULL_HANDLE;
    VkDescriptorSet viewDescSet = VK_NULL_HANDLE; // samples liveImg using PhotoState::viewDescLayout + sampler
    VkDescriptorSet starDescSet[kSlots] = {};
    VkDescriptorSet satDescSet[kSlots] = {};

    // Per-slot UBO & 32x24 meter readback buffers
    VkBuffer uboBuf[kSlots] = {};
    VmaAllocation uboMem[kSlots] = {};
    void *uboMap[kSlots] = {};

    VkBuffer meterBuf[kSlots] = {};
    VmaAllocation meterMemBuf[kSlots] = {};
    void *meterMap[kSlots] = {};

    struct MeterSlotInfo
    {
        bool valid = false;
        double shutterS = 1.0 / 30.0;
        double fNumber = 1.8;
        int bands = 3;
        std::string instId;
        double capRate[3] = {0, 0, 0}; // e- per target pixel per second at kMeterSpecularCapU on the axis, per band (0: no guard)
        double tanX = 0.0, tanY = 0.0; // the field, for a cell's cos^3
        // The Sun on the tangent plane (x right, y down, in tan) and how much of the meter's Sun mask applies (0: no
        // Sun shining into this frame by the CPU's estimate, 1: its disc is over the specular cap). SatelliteSimPhotoMeter.h.
        double sunX = 0.0, sunY = 0.0, sunMask = 0.0;
    } meterSlot[kSlots];

    // Star catalog + trailing dynamic point slots (planets + comet heads, persistently mapped)
    VkBuffer starBuf = VK_NULL_HANDLE;
    VmaAllocation starMem = VK_NULL_HANDLE;
    LiveStarGpu *starMap = nullptr;
    uint32_t starCount = 0;
    uint32_t dynCount = 0;
    int starInst = -1;
    std::string starFilter;
    double starAreaM2 = 1.0;

    // Satellite snapshot + indirect draw args
    VkBuffer satSnapBuf = VK_NULL_HANDLE;
    VmaAllocation satSnapMem = VK_NULL_HANDLE;
    uint32_t satSnapCap = 0;
    bool satSnapValid = false;
    bool satSnapBound = false;
    VkBuffer satOrbitBound = VK_NULL_HANDLE;
    VkBuffer satIdxBound = VK_NULL_HANDLE;

    VkBuffer satIndirectBuf = VK_NULL_HANDLE;
    VmaAllocation satIndirectMem = VK_NULL_HANDLE;
    bool satIndirectInit = false;

    // Last orbit PC cached from recordPhotoLiveSatSnap (matching liveSatSnapBuf)
    SatOrbitPC lastOrbitPc{};
    bool haveOrbitPc = false;

    // Live metering & damped auto-exposure state
    double lastAeMs = -1e300;
    double lastRateBands[3] = {0.0, 0.0, 0.0};
    double lastRateHi = 0.0;
    double emaRateRef = -1.0;
    double emaRateHi = -1.0;
    bool haveMeter = false;
    double lastExposureS = kLiveBaseShutterS;

    void destroyTargets(VkDevice dev)
    {
        auto killFb = [&](VkFramebuffer &f) { if (f) vkDestroyFramebuffer(dev, f, nullptr); f = VK_NULL_HANDLE; };
        auto killIv = [&](VkImageView &v) { if (v) vkDestroyImageView(dev, v, nullptr); v = VK_NULL_HANDLE; };
        auto killIm = [&](VkImage &i, VmaAllocation &m) {
            if (i) vkDestroyImage(dev, i, nullptr);
            if (m) vmaFreeMem(dev, m);
            i = VK_NULL_HANDLE;
            m = VK_NULL_HANDLE;
        };
        killFb(sceneFb);
        killIv(sceneView);
        killIm(sceneImg, sceneMem);
        killFb(liveFb);
        killIv(liveView);
        killIm(liveImg, liveMem);
        killIv(meterView);
        killIm(meterImg, meterMem);
        w = h = 0;
        ready = false;
    }

    void destroySatSnap(VkDevice dev)
    {
        if (satSnapBuf) vkDestroyBuffer(dev, satSnapBuf, nullptr);
        if (satSnapMem) vmaFreeMem(dev, satSnapMem);
        satSnapBuf = VK_NULL_HANDLE;
        satSnapMem = VK_NULL_HANDLE;
        satSnapCap = 0;
        satSnapValid = false;
        satSnapBound = false;
    }

    void destroyStarBuf(VkDevice dev)
    {
        if (starMap && starMem) vmaUnmapMem(dev, starMem);
        starMap = nullptr;
        if (starBuf) vkDestroyBuffer(dev, starBuf, nullptr);
        if (starMem) vmaFreeMem(dev, starMem);
        starBuf = VK_NULL_HANDLE;
        starMem = VK_NULL_HANDLE;
        starCount = 0;
        dynCount = 0;
        starInst = -1;
        starFilter.clear();
    }

    void destroyAll(VkDevice dev)
    {
        destroyTargets(dev);
        destroySatSnap(dev);
        destroyStarBuf(dev);
        if (satIndirectBuf) vkDestroyBuffer(dev, satIndirectBuf, nullptr);
        if (satIndirectMem) vmaFreeMem(dev, satIndirectMem);
        satIndirectBuf = VK_NULL_HANDLE;
        satIndirectMem = VK_NULL_HANDLE;
        satIndirectInit = false;
        for (uint32_t s = 0; s < kSlots; ++s)
        {
            if (uboBuf[s])
            {
                vmaUnmapMem(dev, uboMem[s]);
                vkDestroyBuffer(dev, uboBuf[s], nullptr);
                vmaFreeMem(dev, uboMem[s]);
                uboBuf[s] = VK_NULL_HANDLE;
                uboMem[s] = VK_NULL_HANDLE;
                uboMap[s] = nullptr;
            }
            if (meterBuf[s])
            {
                vmaUnmapMem(dev, meterMemBuf[s]);
                vkDestroyBuffer(dev, meterBuf[s], nullptr);
                vmaFreeMem(dev, meterMemBuf[s]);
                meterBuf[s] = VK_NULL_HANDLE;
                meterMemBuf[s] = VK_NULL_HANDLE;
                meterMap[s] = nullptr;
            }
            meterSlot[s] = MeterSlotInfo{};
        }
        for (VkPipeline *p : {&bgPipe, &starPipe, &satPipe, &flarePipe})
        {
            if (*p) vkDestroyPipeline(dev, *p, nullptr);
            *p = VK_NULL_HANDLE;
        }
        for (VkPipelineLayout *l : {&bgLayout, &starLayout, &satLayout, &flareLayout})
        {
            if (*l) vkDestroyPipelineLayout(dev, *l, nullptr);
            *l = VK_NULL_HANDLE;
        }
        if (descPool) vkDestroyDescriptorPool(dev, descPool, nullptr);
        descPool = VK_NULL_HANDLE;
        bgDescSet = viewDescSet = VK_NULL_HANDLE;
        for (uint32_t s = 0; s < kSlots; ++s) starDescSet[s] = satDescSet[s] = VK_NULL_HANDLE;
        for (VkDescriptorSetLayout *dl : {&bgDescLayout, &starDescLayout, &satDescLayout})
        {
            if (*dl) vkDestroyDescriptorSetLayout(dev, *dl, nullptr);
            *dl = VK_NULL_HANDLE;
        }
        if (sceneRp) vkDestroyRenderPass(dev, sceneRp, nullptr);
        if (liveRp) vkDestroyRenderPass(dev, liveRp, nullptr);
        if (livePointRp) vkDestroyRenderPass(dev, livePointRp, nullptr);
        sceneRp = liveRp = livePointRp = VK_NULL_HANDLE;
        init = false;
        haveMeter = false;
        haveOrbitPc = false;
    }

    bool ensureInit(PhotoState &P, VulkanContext &ctx)
    {
        if (init) return true;
        if (!P.checkFormat(ctx) || !P.blendOk || !P.gpuInit) return false;
        const VkDevice dev = ctx.device;

        auto makeRp = [&](VkAttachmentLoadOp loadOp, VkImageLayout initialLayout, VkImageLayout finalLayout) -> VkRenderPass {
            VkAttachmentDescription att{};
            att.format = kSensorFormat;
            att.samples = VK_SAMPLE_COUNT_1_BIT;
            att.loadOp = loadOp;
            att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            att.initialLayout = initialLayout;
            att.finalLayout = finalLayout;
            VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sub.colorAttachmentCount = 1;
            sub.pColorAttachments = &ref;
            VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rpci.attachmentCount = 1;
            rpci.pAttachments = &att;
            rpci.subpassCount = 1;
            rpci.pSubpasses = &sub;
            VkRenderPass rp = VK_NULL_HANDLE;
            vkCreateRenderPass(dev, &rpci, nullptr, &rp);
            return rp;
        };
        // sceneRp stays in COLOR_ATTACHMENT_OPTIMAL at both ends: liveRecord moves liveSceneImg in and out with its own
        // barriers (the pass's implicit external dependencies order nothing against the shader reads of liveRp that
        // follow it, and only layouts may differ between render passes that share pipelines).
        sceneRp = makeRp(VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        liveRp = makeRp(VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        // livePointRp keeps what liveRp drew (the meter's blit sits between the two) and, like sceneRp, stays in the
        // attachment layout at both ends: liveRecord's own barriers move liveImg in and out.
        livePointRp = makeRp(VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        if (!sceneRp || !liveRp || !livePointRp)
        {
            destroyAll(dev);
            return false;
        }

        // Descriptor set layouts
        auto makeDsl = [&](const std::vector<VkDescriptorSetLayoutBinding> &bs) {
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = (uint32_t)bs.size();
            ci.pBindings = bs.data();
            VkDescriptorSetLayout dl = VK_NULL_HANDLE;
            vkCreateDescriptorSetLayout(dev, &ci, nullptr, &dl);
            return dl;
        };
        // (The vertex stage too: sensor_sun_flare.vert measures the Sun's disc in liveSceneImg.)
        bgDescLayout = makeDsl({{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
        starDescLayout = makeDsl({
            {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        });
        satDescLayout = makeDsl({
            {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        });

        // Pipeline layouts
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(LiveBgPC)};
            VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            lci.setLayoutCount = 1;
            lci.pSetLayouts = &bgDescLayout;
            lci.pushConstantRangeCount = 1;
            lci.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &lci, nullptr, &bgLayout);
        }
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SunFlarePC)};
            VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            lci.setLayoutCount = 1;
            lci.pSetLayouts = &bgDescLayout;
            lci.pushConstantRangeCount = 1;
            lci.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &lci, nullptr, &flareLayout);
        }
        {
            VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            lci.setLayoutCount = 1;
            lci.pSetLayouts = &starDescLayout;
            vkCreatePipelineLayout(dev, &lci, nullptr, &starLayout);
            lci.pSetLayouts = &satDescLayout;
            vkCreatePipelineLayout(dev, &lci, nullptr, &satLayout);
        }

        // Pipelines
        auto makePipe = [&](const char *vs, const char *fs, bool additive, VkPipelineLayout layout) -> VkPipeline {
            VkShaderModule vm = ctx.loadShader(vs), fm = ctx.loadShader(fs);
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", nullptr};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vps.viewportCount = 1;
            vps.scissorCount = 1;
            VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            ds.dynamicStateCount = 2;
            ds.pDynamicStates = dyn;
            VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rast.polygonMode = VK_POLYGON_MODE_FILL;
            rast.cullMode = VK_CULL_MODE_NONE;
            rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rast.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            VkPipelineColorBlendAttachmentState cba{};
            cba.blendEnable = additive ? VK_TRUE : VK_FALSE;
            cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &cba;
            VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vps;
            pci.pDynamicState = &ds;
            pci.pRasterizationState = &rast;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &dss;
            pci.pColorBlendState = &cb;
            pci.layout = layout;
            pci.renderPass = liveRp;
            pci.subpass = 0;
            VkPipeline pipe = VK_NULL_HANDLE;
            vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &pci, nullptr, &pipe);
            vkDestroyShaderModule(dev, vm, nullptr);
            vkDestroyShaderModule(dev, fm, nullptr);
            return pipe;
        };
        bgPipe = makePipe("shaders/sensor_view.vert.spv", "shaders/sensor_live_bg.frag.spv", false, bgLayout);
        starPipe = makePipe("shaders/sensor_live_star.vert.spv", "shaders/sensor_live_point.frag.spv", true, starLayout);
        satPipe = makePipe("shaders/sensor_live_sat.vert.spv", "shaders/sensor_live_point.frag.spv", true, satLayout);
        if (!bgPipe || !starPipe || !satPipe)
        {
            destroyAll(dev);
            return false;
        }
        // The Sun's flare (additive; its alpha is 0). Without it Live View still runs.
        if (flareLayout) flarePipe = makePipe("shaders/sensor_sun_flare.vert.spv", "shaders/sensor_sun_flare.frag.spv", true, flareLayout);
        if (!flarePipe) Log::line("photo live: the Sun flare pipeline was not made (sensor_sun_flare.*.spv): no flare in Live View");

        // Descriptor pool & sets
        VkDescriptorPoolSize sizes[3] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u + 2u * kSlots},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2u * kSlots},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u * kSlots},
        };
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpci.maxSets = 2u + 2u * kSlots;
        dpci.poolSizeCount = 3;
        dpci.pPoolSizes = sizes;
        vkCreateDescriptorPool(dev, &dpci, nullptr, &descPool);

        auto allocSet = [&](VkDescriptorSetLayout dl) -> VkDescriptorSet {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = descPool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &dl;
            VkDescriptorSet ds = VK_NULL_HANDLE;
            vkAllocateDescriptorSets(dev, &ai, &ds);
            return ds;
        };
        bgDescSet = allocSet(bgDescLayout);
        viewDescSet = allocSet(P.viewDescLayout);
        for (uint32_t s = 0; s < kSlots; ++s)
        {
            starDescSet[s] = allocSet(starDescLayout);
            satDescSet[s] = allocSet(satDescLayout);
            ctx.createBuffer(sizeof(LivePassUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, uboBuf[s], uboMem[s]);
            vmaMapMem(dev, uboMem[s], 0, sizeof(LivePassUBO), 0, &uboMap[s]);
            ctx.createBuffer((VkDeviceSize)kLiveMeterW * kLiveMeterH * 16u, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             VulkanContext::kHostReadProps, meterBuf[s], meterMemBuf[s]);
            vmaMapMem(dev, meterMemBuf[s], 0, (VkDeviceSize)kLiveMeterW * kLiveMeterH * 16u, 0, &meterMap[s]);

            VkDescriptorBufferInfo ubi{uboBuf[s], 0, sizeof(LivePassUBO)};
            VkWriteDescriptorSet ws[2] = {};
            ws[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, starDescSet[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubi, nullptr};
            ws[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet[s], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubi, nullptr};
            vkUpdateDescriptorSets(dev, 2, ws, 0, nullptr);
        }

        ctx.createBuffer(16, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satIndirectBuf, satIndirectMem);
        satIndirectInit = false;

        init = true;
        return true;
    }

    bool ensureTargets(PhotoState &P, VulkanContext &ctx)
    {
        if (!ensureInit(P, ctx)) return false;
        const uint32_t srcW = std::max(P.tw, 1u), srcH = std::max(P.th, 1u);
        uint32_t lw = srcW, lh = srcH;
        const uint32_t mx = std::max(srcW, srcH);
        if (mx > kLiveMaxSide)
        {
            const double s = (double)kLiveMaxSide / (double)mx;
            lw = std::max(16u, (uint32_t)std::lround(srcW * s));
            lh = std::max(16u, (uint32_t)std::lround(srcH * s));
        }
        if (liveImg && w == lw && h == lh) return true;

        ctx.drainFrames();
        destroyTargets(ctx.device);
        const VkDevice dev = ctx.device;
        w = lw;
        h = lh;

        auto makeImgAndView = [&](uint32_t iw, uint32_t ih, VkImageUsageFlags usage, VkImage &im, VmaAllocation &mem, VkImageView &iv) {
            ctx.createImage(iw, ih, kSensorFormat, usage, im, mem);
            ctx.setAllocationPriority(mem, kPhotoVramPriority);
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = im;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = kSensorFormat;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(dev, &vci, nullptr, &iv);
        };
        makeImgAndView(w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, sceneImg, sceneMem, sceneView);
        makeImgAndView(w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       liveImg, liveMem, liveView);
        makeImgAndView(kLiveMeterW, kLiveMeterH, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       meterImg, meterMem, meterView);

        auto makeFb = [&](VkRenderPass rp, VkImageView iv, uint32_t fw, uint32_t fh) {
            VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fci.renderPass = rp;
            fci.attachmentCount = 1;
            fci.pAttachments = &iv;
            fci.width = fw;
            fci.height = fh;
            fci.layers = 1;
            VkFramebuffer fb = VK_NULL_HANDLE;
            vkCreateFramebuffer(dev, &fci, nullptr, &fb);
            return fb;
        };
        sceneFb = makeFb(sceneRp, sceneView, w, h);
        liveFb = makeFb(liveRp, liveView, w, h);

        // Bind sceneView to bgDescSet + starDescSet + satDescSet; bind liveView to viewDescSet
        VkDescriptorImageInfo sii{P.sampler, sceneView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo lii{P.sampler, liveView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        std::vector<VkWriteDescriptorSet> ws;
        ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, bgDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sii, nullptr, nullptr});
        ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, viewDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &lii, nullptr, nullptr});
        for (uint32_t s = 0; s < kSlots; ++s)
        {
            ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, starDescSet[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sii, nullptr, nullptr});
            ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet[s], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sii, nullptr, nullptr});
        }
        vkUpdateDescriptorSets(dev, (uint32_t)ws.size(), ws.data(), 0, nullptr);
        return true;
    }

    void ensureStarBuffer(SatelliteSim &sim, PhotoState &P, VulkanContext &ctx)
    {
        const photo::Instrument &I = P.cur();
        const std::string filt = I.bands.empty() ? std::string() : I.bands[0].name;
        const size_t n = sim.starInfo_.size();
        if (starBuf && starInst == P.inst && starFilter == filt && starCount == (uint32_t)n) return;

        ctx.drainFrames();
        destroyStarBuf(ctx.device);

        const size_t totalSlots = n + kLiveDynMax;
        std::vector<LiveStarGpu> cpu(totalSlots);
        const int nb = P.bands();
        for (size_t i = 0; i < n; ++i)
        {
            const glm::dvec3 d = raDecDir((double)sim.starRaDec_[i].x, (double)sim.starRaDec_[i].y);
            cpu[i].dirEci = glm::vec4((float)d.x, (float)d.y, (float)d.z, 0.0f);
            float r[3] = {0.0f, 0.0f, 0.0f};
            for (int b = 0; b < nb; ++b)
                r[b] = (float)I.pointElectronsPerSec(
                    photo::bandMagFromV(I.bands[(size_t)b].name, sim.starInfo_[i].vmag, sim.starInfo_[i].bv), b);
            if (nb == 1) r[1] = r[2] = r[0];
            cpu[i].rateRgb = glm::vec4(r[0], r[1], r[2], 0.0f);
        }
        const VkDeviceSize bytes = (VkDeviceSize)totalSlots * sizeof(LiveStarGpu);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, starBuf, starMem);
        ctx.setAllocationPriority(starMem, kPhotoVramPriority);
        void *mp = nullptr;
        vmaMapMem(ctx.device, starMem, 0, bytes, 0, &mp);
        std::memcpy(mp, cpu.data(), (size_t)bytes);
        starMap = static_cast<LiveStarGpu *>(mp);

        starCount = (uint32_t)n;
        dynCount = 0;
        starInst = P.inst;
        starFilter = filt;
        starAreaM2 = std::max(I.lightAreaM2(), 1e-12);

        VkDescriptorBufferInfo bi{starBuf, 0, bytes};
        VkWriteDescriptorSet ws[kSlots] = {};
        for (uint32_t s = 0; s < kSlots; ++s)
            ws[s] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, starDescSet[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        vkUpdateDescriptorSets(ctx.device, kSlots, ws, 0, nullptr);
    }

    void updateDynamicPoints(const SatelliteSim &sim, const PhotoState &P, double tNow)
    {
        dynCount = 0;
        if (!starMap) return;
        const photo::Instrument &I = P.cur();
        const int nb = P.bands();
        // Cancel out the aperture areaRatio applied in sensor_live_star.vert so planets/comets stay exact across f-stops.
        const double invAreaRatio = starAreaM2 / std::max(I.lightAreaM2(), 1e-12);
        auto pushPt = [&](const glm::dvec3 &dirEci, double vmag, double bv) {
            if (dynCount >= kLiveDynMax) return;
            LiveStarGpu &dst = starMap[starCount + dynCount++];
            dst.dirEci = glm::vec4((float)dirEci.x, (float)dirEci.y, (float)dirEci.z, 0.0f);
            float r[3] = {0.0f, 0.0f, 0.0f};
            for (int b = 0; b < nb; ++b)
                r[b] = (float)(I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, vmag, bv), b) * invAreaRatio);
            if (nb == 1) r[1] = r[2] = r[0];
            dst.rateRgb = glm::vec4(r[0], r[1], r[2], 0.0f);
        };
        if (P.wantPlanets && sim.showPlanets)
        {
            for (int p = 0; p < kPlanetCount; ++p)
            {
                const PlanetState &ps = sim.planetStates[p];
                const double len = glm::length(ps.geoEci);
                const glm::dvec3 e = len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
                const double v = planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg,
                                                         sim.planetView[p].sinRingB);
                pushPt(e, v, 0.85);
            }
        }
        if (sim.cometsEnabled && (P.wantPlanets || P.wantSky))
        {
            const double eps = (23.439 - 0.0000004 * (tNow / 86400.0)) * kRadP;
            const double ce = std::cos(eps), se = std::sin(eps);
            for (const CometNow &cn : sim.cometNow_)
            {
                const glm::dvec3 e0 = glm::normalize(glm::dvec3(cn.g.toComet.x,
                                                                cn.g.toComet.y * ce - cn.g.toComet.z * se,
                                                                cn.g.toComet.y * se + cn.g.toComet.z * ce));
                const ObsFrame fr = obsFrameAt(glm::normalize(glm::dvec3(sim.obsDir)), sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), tNow);
                const glm::dvec3 up(cn.headEnuDrawn - cn.headEnu);   // the air's lift, as the coma and the Sun have it
                pushPt(glm::normalize(e0 + fr.ex * up.x + fr.ey * up.y + fr.ez * up.z), cn.magPoint, 0.72);
            }
        }
    }

    void ensureSatSnap(SatelliteSim &sim, VulkanContext &ctx)
    {
        const uint32_t cap = std::max(sim.activeSatCount, 1u);
        if (satSnapBuf && satSnapCap >= cap && satOrbitBound == sim.satOrbitBuf && satIdxBound == sim.satVisibleIdxBuf && satSnapBound)
            return;
        if (!sim.satOrbitBuf || !sim.satVisibleIdxBuf) return;

        ctx.drainFrames();
        destroySatSnap(ctx.device);
        const VkDeviceSize bytes = (VkDeviceSize)cap * sizeof(GpuSatVisible);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satSnapBuf, satSnapMem);
        ctx.setAllocationPriority(satSnapMem, kPhotoVramPriority);
        satSnapCap = cap;
        satSnapValid = false;

        VkDescriptorBufferInfo ob{sim.satOrbitBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo vb{satSnapBuf, 0, bytes};
        VkDescriptorBufferInfo ib{sim.satVisibleIdxBuf, 0, VK_WHOLE_SIZE};
        std::vector<VkWriteDescriptorSet> ws;
        for (uint32_t s = 0; s < kSlots; ++s)
        {
            ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet[s], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ob, nullptr});
            ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet[s], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vb, nullptr});
            ws.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet[s], 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ib, nullptr});
        }
        vkUpdateDescriptorSets(ctx.device, (uint32_t)ws.size(), ws.data(), 0, nullptr);
        satOrbitBound = sim.satOrbitBuf;
        satIdxBound = sim.satVisibleIdxBuf;
        satSnapBound = true;
    }
};

// ── PhotoState::live* methods ─────────────────────────────────────────────────────────────────────────────────────
bool SatelliteSim::PhotoState::liveActive(const SatelliteSim &sim) const
{
    if (!liveView || exposing || sim.photoSceneBusy() || sim.photoState != 0 || sim.cineActive()) return false;
    if (sim.debugDisableMask & (262144u | 524288u)) return false;
    if (sim.fullSkyDeferred || sim.skyBgPipeLayout == VK_NULL_HANDLE) return false;
    return true;
}

bool SatelliteSim::PhotoState::liveReady() const
{
    return liveGpu && liveGpu->ready;
}

bool SatelliteSim::PhotoState::liveNeedsSatSnap() const
{
    return liveView && (!liveGpu || !liveGpu->satSnapValid);
}

void SatelliteSim::PhotoState::liveSet(SatelliteSim &sim, VulkanContext &ctx, bool on)
{
    if (liveView == on) return;
    liveView = on;
    if (on)
    {
        if (!liveGpu) liveGpu = std::make_shared<Live>();
        ensureGpu(sim, ctx);
        liveGpu->satSnapValid = false; // trigger sat_orbit.comp refresh even if sim time is paused
        liveGpu->lastAeMs = -1e300;
        viewOn = true;
    }
    else if (liveGpu)
    {
        liveGpu->ready = false;
    }
}

void SatelliteSim::PhotoState::livePark(VkDevice device, VulkanContext *ctx)
{
    if (!liveGpu) return;
    if (ctx) ctx->drainFrames();
    liveGpu->destroyTargets(device);
    liveGpu->destroySatSnap(device);
    liveGpu->destroyStarBuf(device);
}

void SatelliteSim::PhotoState::liveDestroy(VkDevice device, VulkanContext *ctx)
{
    (void)ctx;
    if (!liveGpu) return;
    liveGpu->destroyAll(device);
    liveGpu.reset();
}

void SatelliteSim::PhotoState::liveRecordSatSnap(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx,
                                                 const SatOrbitPC &orbitPc, bool satOrbitReuse)
{
    if (!liveActive(sim)) return;
    if (!liveGpu) liveGpu = std::make_shared<Live>();
    Live &L = *liveGpu;
    if (!L.ensureInit(*this, ctx)) return;
    L.ensureSatSnap(sim, ctx);
    if (!L.satSnapBuf || !sim.satVisibleBuf || !sim.satListBuf || sim.activeSatCount == 0) return;

    if (!L.satIndirectInit)
    {
        const uint32_t initArgs[4] = {6u, 0u, 0u, 0u};
        vkCmdUpdateBuffer(cmd, L.satIndirectBuf, 0, sizeof(initArgs), initArgs);
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.buffer = L.satIndirectBuf;
        b.size = 16;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 0, nullptr, 1, &b, 0, nullptr);
        L.satIndirectInit = true;
    }

    if (satOrbitReuse && L.satSnapValid) return;

    // Barrier: sat_orbit + occlusion passes finished writing satVisibleBuf / satListBuf -> transfer read.
    VkBufferMemoryBarrier pre[2] = {};
    pre[0] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sim.satVisibleBuf, 0,
              (VkDeviceSize)sim.activeSatCount * sizeof(GpuSatVisible)};
    pre[1] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sim.satListBuf, 0, 4};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 2, pre, 0, nullptr);

    VkBufferCopy cVis{0, 0, (VkDeviceSize)sim.activeSatCount * sizeof(GpuSatVisible)};
    vkCmdCopyBuffer(cmd, sim.satVisibleBuf, L.satSnapBuf, 1, &cVis);
    VkBufferCopy cCnt{0, 4, 4}; // satListBuf.count -> liveSatIndirectBuf.instanceCount
    vkCmdCopyBuffer(cmd, sim.satListBuf, L.satIndirectBuf, 1, &cCnt);

    VkBufferMemoryBarrier post[2] = {};
    post[0] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, L.satSnapBuf, 0,
               (VkDeviceSize)sim.activeSatCount * sizeof(GpuSatVisible)};
    post[1] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, L.satIndirectBuf, 0, 16};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 0, nullptr, 2, post, 0, nullptr);

    L.lastOrbitPc = orbitPc;
    L.haveOrbitPc = true;
    L.satSnapValid = true;
}

void SatelliteSim::PhotoState::liveRecord(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!liveActive(sim)) return;
    if (!gpuInit) ensureGpu(sim, ctx);
    if (!liveGpu) liveGpu = std::make_shared<Live>();
    Live &L = *liveGpu;
    if (!L.ensureTargets(*this, ctx)) return;

    VkPipeline scenePipe = VK_NULL_HANDLE;
    if (!sim.photoSceneEnsurePipe(scenePipe)) return;

    if (wantStars || wantPlanets || sim.cometsEnabled) L.ensureStarBuffer(sim, *this, ctx);

    const photo::Instrument &I = cur();
    const int nb = bands();
    const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    L.updateDynamicPoints(sim, *this, tNow);
    const double obsR = sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM();
    const ObsFrame obs = obsFrameAt(glm::normalize(glm::dvec3(sim.obsDir)), obsR, tNow);
    const Basis B0 = basisNow(sim);

    // Effective live exposure time (photometry) and streak duration (capped <= 1.0 s for smooth live streaks).
    const double expS = std::clamp(exposureS, kMinExposureS, 86400.0);
    const double streakDt = std::clamp(expS, kMinExposureS, 1.0);
    constexpr double kEarthOmega = 7.2921150e-5;
    Basis B1 = B0;
    if (tracking == 0)
    {
        // Fixed tripod: rotates with Earth around ECI +Z over streakDt
        const double dAng = kEarthOmega * streakDt;
        const double c = std::cos(dAng), s = std::sin(dAng);
        auto rotZ = [&](const glm::dvec3 &v) { return glm::dvec3(c * v.x - s * v.y, s * v.x + c * v.y, v.z); };
        B1.x = rotZ(B0.x);
        B1.y = rotZ(B0.y);
        B1.z = rotZ(B0.z);
    }

    // Build SatDrawPC for the sensor's boresight/roll/FOV (ENU frame) -> sat_sky_sensor.frag (flag 64 = liveEye)
    SatDrawPC skyPc = sim.buildSkyDrawPC(ctx);
    auto toEnu = [&](const glm::dvec3 &d) {
        return glm::normalize(glm::vec3((float)glm::dot(d, obs.ex), (float)glm::dot(d, obs.ey), (float)glm::dot(d, obs.ez)));
    };
    const glm::vec3 camRight = toEnu(B0.x);
    const glm::vec3 camUp = toEnu(B0.y);
    const glm::vec3 camBack = -toEnu(B0.z);
    // skyView maps ENU -> camera space (rows = right, up, -forward -> column-major mat4 stores rows in [col][row])
    glm::mat4 sv(1.0f);
    sv[0][0] = camRight.x; sv[1][0] = camRight.y; sv[2][0] = camRight.z;
    sv[0][1] = camUp.x;    sv[1][1] = camUp.y;    sv[2][1] = camUp.z;
    sv[0][2] = camBack.x;  sv[1][2] = camBack.y;  sv[2][2] = camBack.z;
    skyPc.skyView = sv;

    const double fTarget = focalPx();
    const double tanY = 0.5 * (double)th / std::max(fTarget, 1.0);
    const double tanX = 0.5 * (double)tw / std::max(fTarget, 1.0);
    skyPc.fovYRad = (float)(2.0 * std::atan(tanY));
    skyPc.aspect = (float)(tanX / std::max(tanY, 1e-9));

    uint32_t sFlags = 64u; // liveEye (reproject into eye clouds, physical gains conversion, no skyAp/froxel)
    if (!wantSky) sFlags |= 2u | 4u | 8u;
    if (!sceneMilkyWay) sFlags |= 4u;
    if (!sceneZodiacal) sFlags |= 8u;
    skyPc.sunDirENU.w = (float)sFlags; // gK = 0 -> G = 1.0

    // ── Pass 1: SKY_SENSOR (flag 64) -> liveSceneImg (radiance in u, .a = surface dist or -cloudT) ──
    // (issue_20261215_203855) Into the attachment layout only once every earlier frame's liveRp has finished reading
    // the image (sensor_live_star.vert / sensor_live_sat.vert in the VERTEX stage, sensor_live_bg.frag): the clear
    // must not land under those reads. The old contents are discarded (cleared below).
    barrierImg(cmd, L.sceneImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    {
        // Alpha -1 = clear sky (sensor_live_star.vert / sensor_live_sat.vert read a >= 0 as opaque): a texel the pass
        // never wrote must not hide a star. (The fullscreen draw writes every texel; this is the safe default.)
        VkClearValue clear{};
        clear.color = {{0.0f, 0.0f, 0.0f, -1.0f}};
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = L.sceneRp;
        rbi.framebuffer = L.sceneFb;
        rbi.renderArea = {{0, 0}, {L.w, L.h}};
        rbi.clearValueCount = 1;
        rbi.pClearValues = &clear;
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0.0f, 0.0f, (float)L.w, (float)L.h, 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {L.w, L.h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, scenePipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sim.skyBgPipeLayout, 0, 1, &sim.skyDescSet, 0, nullptr);
        if (sim.tcSupported)
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sim.skyBgPipeLayout, 1, 1, &sim.tcSet, 0, nullptr);
        vkCmdPushConstants(cmd, sim.skyBgPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(skyPc), &skyPc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        // Physical comet comae & dust/ion tails (issue_20261213_231603): additive RGB in physical u (alpha untouched).
        if (wantSky && sim.cometsEnabled)
            sim.cometsRecordPhotoDraw(cmd, ctx, L.sceneRp, L.w, L.h, camRight, camUp, -camBack, (float)tanX, (float)tanY,
                                      true, extinction);
        vkCmdEndRenderPass(cmd);
    }
    // (issue_20261215_203855) Pass 1's writes made visible to liveRp's reads: the star and satellite VERTEX shaders
    // fetch .a (occlusion / cloud transmittance) at each source, the background FRAGMENT shader the radiance. Without
    // this the vertex fetches ran against the half-written / cleared image (alpha 0 = opaque) and culled every star,
    // planet and satellite of the Live View while the background looked right.
    barrierImg(cmd, L.sceneImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    // ── Fill per-slot LivePassUBO for stars + satellites ──
    const uint32_t slot = ctx.frameSlot;
    const double scaleX = (double)L.w / (double)std::max(tw, 1u);
    const double scaleY = (double)L.h / (double)std::max(th, 1u);
    const double liveFocal = fTarget * 0.5 * (scaleX + scaleY);
    const double liveCx = centreX() * scaleX;
    const double liveCy = centreY() * scaleY;
    const double areaScaleInv = ((double)L.w * (double)L.h) / std::max((double)tw * (double)th, 1.0);
    const double liveSig = std::max(sigmaPx * 0.5 * (scaleX + scaleY), 0.65);

    LivePassUBO ubo{};
    ubo.bx0 = glm::vec4((float)B0.x.x, (float)B0.x.y, (float)B0.x.z, (float)liveFocal);
    ubo.by0 = glm::vec4((float)B0.y.x, (float)B0.y.y, (float)B0.y.z, (float)liveCx);
    ubo.bz0 = glm::vec4((float)B0.z.x, (float)B0.z.y, (float)B0.z.z, (float)liveCy);
    ubo.bx1 = glm::vec4((float)B1.x.x, (float)B1.x.y, (float)B1.x.z, (float)L.w);
    ubo.by1 = glm::vec4((float)B1.y.x, (float)B1.y.y, (float)B1.y.z, (float)L.h);
    ubo.bz1 = glm::vec4((float)B1.z.x, (float)B1.z.y, (float)B1.z.z, (float)liveSig);

    const glm::vec3 ex = L.haveOrbitPc ? glm::vec3(L.lastOrbitPc.enuX) : glm::vec3(obs.ex);
    const glm::vec3 ey = L.haveOrbitPc ? glm::vec3(L.lastOrbitPc.enuY) : glm::vec3(obs.ey);
    const glm::vec3 ez = L.haveOrbitPc ? glm::vec3(L.lastOrbitPc.enuZ) : glm::vec3(obs.ez);
    const glm::vec3 oe = L.haveOrbitPc ? L.lastOrbitPc.obsECI : glm::vec3(obs.obsEci);
    const float dtOrb = L.haveOrbitPc ? L.lastOrbitPc.deltaT : 0.0f;
    ubo.enuX = glm::vec4(ex, dtOrb);
    ubo.enuY = glm::vec4(ey, (float)streakDt);
    ubo.enuZ = glm::vec4(ez, (float)areaScaleInv);
    ubo.obsEci = glm::vec4(oe, extinction ? sim.extinctionCoeff : 0.0f);

    double satScale[3] = {0.0, 0.0, 0.0};
    for (int b = 0; b < nb; ++b)
    {
        const double magOff = photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, photo::kSolarBV);
        // collectSats: e = pointElectronsPerSec(6 - 2.5*log10(flare/0.008) + magOff, b) * dt
        //                = (pointElectronsPerSec(6 + magOff, b) / 0.008) * flare * dt
        satScale[b] = (I.pointElectronsPerSec(6.0 + magOff, b) / 0.008) * expS * areaScaleInv;
    }
    if (nb == 1) satScale[1] = satScale[2] = satScale[0];
    ubo.satFluxScale = glm::vec4((float)satScale[0], (float)satScale[1], (float)satScale[2], sceneOcclude ? 1.0f : 0.0f);

    const double fieldDiag = std::atan(std::hypot(tanX, tanY)) + 0.02;
    const float cosField = (float)std::cos(std::min(fieldDiag, 0.99 * kPiP));
    const float minFlare = (float)(0.008 * std::pow(10.0, -0.4 * (satMagLimit - 6.0)));
    ubo.extra = glm::vec4((float)(kEarthOmega * streakDt), cosField, minFlare, (float)sim.activeSatCount);

    const double areaRatio = I.lightAreaM2() / std::max(L.starAreaM2, 1e-12);
    const float sK = (float)(expS * areaScaleInv * areaRatio);
    ubo.starScale = glm::vec4(sK, sK, sK, (float)nb);
    std::memcpy(L.uboMap[slot], &ubo, sizeof(ubo));

    double meterSunX = 0.0, meterSunY = 0.0, meterSunMask = 0.0; // for the meter's Sun mask (pass 2a' fills them)
    // ── Pass 2: liveImg, the scene (background u -> e-, + the Sun's flare). The points follow the meter's blit (pass 4). ──
    {
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = L.liveRp;
        rbi.framebuffer = L.liveFb;
        rbi.renderArea = {{0, 0}, {L.w, L.h}};
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0.0f, 0.0f, (float)L.w, (float)L.h, 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {L.w, L.h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);

        // 2a. Scene background (1 u = 1.075 mag/arcsec^2 in V * Solar band factor)
        LiveBgPC bgPc{};
        double eU[3] = {0.0, 0.0, 0.0};
        for (int b = 0; b < nb; ++b)
        {
            const double mU = 1.075 + photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, photo::kSolarBV);
            eU[b] = I.skyElectronsPerPxSec(mU, b, bin) * expS;
        }
        if (nb == 1) eU[1] = eU[2] = eU[0];
        const double darkE = I.darkEPerS * (double)bin * (double)bin * expS;
        bgPc.ePerU = glm::vec4((float)eU[0], (float)eU[1], (float)eU[2], (float)darkE);
        bgPc.geom = glm::vec4((float)tanX, (float)tanY, (float)L.w, (float)L.h);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.bgPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.bgLayout, 0, 1, &L.bgDescSet, 0, nullptr);
        vkCmdPushConstants(cmd, L.bgLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(bgPc), &bgPc);
        vkCmdDraw(cmd, 3, 1, 0, 0);

        // 2a'. The Sun's flare for the instrument in use (issue_20261215_203855): the disc's light is measured from the
        // scene pass (so terrain, the Moon and cloud over the disc take the flare with them), the pattern is the
        // model's. liveImg's axes are the sensor's own (rotRad 0); the spare floats carry ePerU for the three bands.
        if (L.flarePipe && wantSky)
        {
            const glm::dvec3 sunE = sunApparentEnu(sim);
            const glm::dvec3 sunCam(glm::dot(sunE, glm::dvec3(camRight)), glm::dot(sunE, glm::dvec3(camUp)), -glm::dot(sunE, glm::dvec3(camBack)));
            SunFlarePC fpc;
            if (sunFlareSetup(sim, sunCam, tanX, tanY, 2.0 * tanY / (double)L.h, 0.0, fpc))
            {
                fpc.v[3].w = (float)eU[0];
                fpc.v[4].w = (float)eU[1];
                fpc.v[5].w = (float)eU[2];
                // The meter's Sun mask (livePoll): where the Sun is, and whether its disc (the CPU's estimate of its
                // light, u sr, over its solid angle = its mean radiance in u) is a specular source at all.
                const double rSun = std::max((double)fpc.v[0].z, 1e-6);
                const double discU = (double)fpc.v[7].x / (kPiP * rSun * rSun);
                const double tm = std::clamp((discU / kMeterSpecularCapU - 1.0) / 3.0, 0.0, 1.0);
                meterSunX = fpc.v[0].x;
                meterSunY = fpc.v[0].y;
                meterSunMask = tm * tm * (3.0 - 2.0 * tm);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.flarePipe);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.flareLayout, 0, 1, &L.bgDescSet, 0, nullptr);
                vkCmdPushConstants(cmd, L.flareLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fpc), &fpc);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            }
        }
        vkCmdEndRenderPass(cmd);
    }

    // ── Pass 3: Blit liveImg -> 32x24 liveMeterImg -> per-slot host buffer (12 KB) ──
    // The scene only (issue_20261215_194909): stars, planets and satellites are not in the image yet. The meter is 768
    // sparse samples (each a 2 x 2-texel tap), so a point that happened to land on one moved the reading by stops: with
    // 84 reflector mirrors in the frame it read +3.3 EV over the exposure meter at one pointing, and 0 to +5.2 EV more
    // than with the satellites off over eight pointings 0.4 degrees apart. The exposure meter's render holds no points
    // either ("The light meter", "Out").
    barrierImg(cmd, L.liveImg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrierImg(cmd, L.meterImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {(int32_t)L.w, (int32_t)L.h, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {(int32_t)kLiveMeterW, (int32_t)kLiveMeterH, 1};
    vkCmdBlitImage(cmd, L.liveImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, L.meterImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, linearOk ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);

    barrierImg(cmd, L.meterImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy bic{};
    bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bic.imageExtent = {kLiveMeterW, kLiveMeterH, 1};
    vkCmdCopyImageToBuffer(cmd, L.meterImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, L.meterBuf[slot], 1, &bic);

    // ── Pass 4: liveImg again, the points over the metered scene (additive stars, planets, comet heads, GPU satellites) ──
    barrierImg(cmd, L.liveImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    {
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = L.livePointRp;
        rbi.framebuffer = L.liveFb;
        rbi.renderArea = {{0, 0}, {L.w, L.h}};
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0.0f, 0.0f, (float)L.w, (float)L.h, 0.0f, 1.0f};
        VkRect2D sc{{0, 0}, {L.w, L.h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);

        // 4a. Bright catalog stars + trailing dynamic planets & comet heads (GPU instanced swept Gaussian)
        if (L.starBuf && ((wantStars && L.starCount > 0) || L.dynCount > 0))
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.starPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.starLayout, 0, 1, &L.starDescSet[slot], 0, nullptr);
            if (wantStars && L.starCount > 0)
                vkCmdDraw(cmd, 6, L.starCount + L.dynCount, 0, 0);
            else if (L.dynCount > 0)
                vkCmdDraw(cmd, 6, L.dynCount, 0, L.starCount);
        }

        // 4b. Visible satellites (GPU indirect swept Gaussian streaks)
        if (wantSats && L.satSnapValid && L.satSnapBound && L.satIndirectInit && sim.activeSatCount > 0)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.satPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, L.satLayout, 0, 1, &L.satDescSet[slot], 0, nullptr);
            vkCmdDrawIndirect(cmd, L.satIndirectBuf, 0, 1, 16);
        }
        vkCmdEndRenderPass(cmd);
    }
    barrierImg(cmd, L.liveImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    L.meterSlot[slot] = {true, expS, I.focalRatio(), nb, I.id};
    for (int b = 0; b < 3; ++b)
    {
        // (The same u -> electrons as pass 2a's ePerU, per second.)
        const int bb = std::min(b, nb - 1);
        const double mU = 1.075 + photo::bandMagFromV(I.bands[(size_t)bb].name, 0.0, photo::kSolarBV);
        L.meterSlot[slot].capRate[b] = kMeterSpecularCapU * I.skyElectronsPerPxSec(mU, bb, bin);
    }
    L.meterSlot[slot].tanX = tanX;
    L.meterSlot[slot].tanY = tanY;
    L.meterSlot[slot].sunX = meterSunX;
    L.meterSlot[slot].sunY = meterSunY;
    L.meterSlot[slot].sunMask = meterSunMask;
    L.lastExposureS = expS;
    L.ready = true;
    ++L.frameCount;
}

void SatelliteSim::PhotoState::livePoll(SatelliteSim &sim, VulkanContext &ctx)
{
    if (!liveGpu || !liveActive(sim)) return;
    Live &L = *liveGpu;
    const uint32_t slot = ctx.frameSlot; // current slot's previous frame has finished its fence
    const auto &info = L.meterSlot[slot];
    if (!info.valid || !L.meterMap[slot]) return;

    vmaInvalidateMem(ctx.device, L.meterMemBuf[slot]);
    const float *px = static_cast<const float *>(L.meterMap[slot]);
    const double invT = 1.0 / std::max(info.shutterS, 1e-9);
    const int nb = std::clamp(info.bands, 1, 3);
    const size_t N = (size_t)kLiveMeterW * kLiveMeterH;

    std::vector<float> meanBand(N), maxBand(N);
    L.gridBands = nb;
    L.gridRate.resize(N * nb);
    for (size_t k = 0; k < N; ++k)
        for (int b = 0; b < nb; ++b) L.gridRate[k * nb + b] = (float)((double)px[k * 4 + b] * invT);
    // The specular guard (SatelliteSimPhotoMeter.h; issue_20261215_203855). These 768 cells are sparse samples (each a
    // 2 x 2-texel tap of liveImg), so a specular source is in the reading only when it happens to sit on one: a cell at
    // the cap moved shot 1's mean by +0.3 EV as the Sun's core crossed it. A cell therefore counts with a weight:
    //  - by value: 1 up to kMeterSpecularKnee x the cap, 0 from the cap (the Sun's disc, the core of its flare, its
    //    glitter: left out of the mean, not counted as the cap);
    //  - by place: 0 within kMeterSunMaskR0 cells of the Sun, 1 from kMeterSunMaskR1 (the flare's core falls from the
    //    cap to nothing between the samples, so the value alone still let it in or out by where the samples were);
    // both x the guard (all of it while the cells over the cap are under 2 % of the frame, none past 4 %: the Sun
    // filling a telescope is the subject). The reading is the weighted mean, so a cell left out stands at the mean of
    // the others, in the highlights and the clipped share too.
    std::vector<double> leftOut(N, 0.0);
    size_t nOver = 0;
    const bool capOn = info.capRate[0] > 0.0;
    const double cellTx = 2.0 * info.tanX / kLiveMeterW, cellTy = 2.0 * info.tanY / kLiveMeterH;
    auto smooth01 = [](double a, double b, double v) {
        const double t = std::clamp((v - a) / (b - a), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    };
    if (capOn)
        for (uint32_t y = 0; y < kLiveMeterH; ++y)
            for (uint32_t x = 0; x < kLiveMeterW; ++x)
            {
                const double tx = ((x + 0.5) / kLiveMeterW * 2.0 - 1.0) * info.tanX, ty = ((y + 0.5) / kLiveMeterH * 2.0 - 1.0) * info.tanY;
                const double q = 1.0 + tx * tx + ty * ty, cos3 = 1.0 / (q * std::sqrt(q));
                const size_t k = (size_t)y * kLiveMeterW + x;
                const float *p = px + k * 4;
                double overCap = 0.0; // the brightest band over its cap
                for (int b = 0; b < nb; ++b) overCap = std::max(overCap, (double)p[b] * invT / (info.capRate[b] * cos3));
                nOver += overCap > 1.0 ? 1 : 0;
                double out = smooth01(kMeterSpecularKnee, 1.0, overCap);
                if (info.sunMask > 0.0 && cellTx > 0.0 && cellTy > 0.0)
                {
                    const double d = std::hypot((tx - info.sunX) / cellTx, (ty - info.sunY) / cellTy);
                    out = std::max(out, info.sunMask * (1.0 - smooth01(kMeterSunMaskR0, kMeterSunMaskR1, d)));
                }
                leftOut[k] = out;
            }
    const double specularShare = (double)nOver / (double)N;
    const double guardNow = cur().solarNd > 0.0 ? 0.0 : meterSpecularGuard(specularShare); // (a solar filter: the Sun is the subject)
    bool anyOut = false;
    for (double &o : leftOut)
    {
        o *= guardNow;
        anyOut = anyOut || o > 0.0;
    }
    const double specularGuard = anyOut ? guardNow : 0.0;
    const int x0 = (int)kLiveMeterW / 4, x1 = (int)(3 * kLiveMeterW / 4);
    const int y0 = (int)kLiveMeterH / 4, y1 = (int)(3 * kLiveMeterH / 4);
    double sumW = 0.0, sumAll = 0.0, sumCentreW = 0.0, sumCentre = 0.0;
    double sumBand[3] = {0.0, 0.0, 0.0};

    for (uint32_t y = 0; y < kLiveMeterH; ++y)
    {
        for (uint32_t x = 0; x < kLiveMeterW; ++x)
        {
            const size_t k = (size_t)y * kLiveMeterW + x;
            const float *p = px + k * 4;
            const double w = 1.0 - leftOut[k];
            double m = 0.0, mx = 0.0;
            for (int b = 0; b < nb; ++b)
            {
                const double r = std::max(0.0, (double)p[b]) * invT;
                m += r;
                mx = std::max(mx, r);
                sumBand[b] += w * r;
            }
            m /= (double)nb;
            meanBand[k] = (float)m;
            maxBand[k] = (float)mx;
            sumW += w;
            sumAll += w * m;
            if ((int)x >= x0 && (int)x < x1 && (int)y >= y0 && (int)y < y1)
            {
                sumCentreW += w;
                sumCentre += w * m;
            }
        }
    }
    const double rateAvg = sumW > 0.0 ? sumAll / sumW : 0.0;
    const double rateCentre = 0.75 * (sumCentreW > 0.0 ? sumCentre / sumCentreW : rateAvg) + 0.25 * rateAvg;
    std::vector<double> hiSort;
    hiSort.reserve(N);
    for (size_t k = 0; k < N; ++k)
    {
        // A cell left out stands at the mean of the others.
        const double o = leftOut[k];
        if (o > 0.0)
        {
            meanBand[k] = (float)((double)meanBand[k] * (1.0 - o) + rateAvg * o);
            maxBand[k] = (float)((double)maxBand[k] * (1.0 - o) + rateAvg * o);
        }
        hiSort.push_back((double)maxBand[k]);
    }
    std::sort(hiSort.begin(), hiSort.end());
    const double rateHi = hiSort[std::min((size_t)(0.99 * (double)N), N - 1)];
    double rateBands[3] = {0.0, 0.0, 0.0};
    for (int b = 0; b < nb; ++b) rateBands[b] = sumW > 0.0 ? sumBand[b] / sumW : 0.0;
    if (nb == 1) rateBands[1] = rateBands[2] = rateBands[0];

    for (int b = 0; b < 3; ++b) L.lastRateBands[b] = rateBands[b];
    L.lastRateHi = rateHi;
    L.haveMeter = true;

    meterFeedLive(sim, meanBand, maxBand, (int)kLiveMeterW, (int)kLiveMeterH, rateAvg, rateCentre, rateHi, rateBands, specularShare,
                  specularGuard);

    // ── Live Auto-Exposure (Aperture + ISO priority, fast live shutter) ──
    satphoto::Meter &M = satphoto::meter();
    if (!M.autoExposure || exposing || satphoto::camera().status().sequenceActive) return;
    const double now = liveNowMs();
    if (now - L.lastAeMs < kLiveAutoIntervalMs) return;

    const photo::Instrument &I = cur();
    const auto &cs = satphoto::camera().settings;
    const double comp = std::exp2(M.evComp);
    const double nNow = I.focalRatio();
    const double rawRateRef = (M.mode == MeterMode::Highlight) ? rateHi
                              : (M.mode == MeterMode::Centre)  ? rateCentre
                                                               : rateAvg;
    // Exponential rate smoothing damps 1-frame 32x24 meter noise & cloud-edge jitter while still tracking real transitions.
    if (L.emaRateRef < 0.0 || rawRateRef > 4.0 * std::max(L.emaRateRef, 1e-9) ||
        rawRateRef < 0.25 * std::max(L.emaRateRef, 1e-9))
    {
        L.emaRateRef = rawRateRef;
        L.emaRateHi = rateHi;
    }
    else
    {
        L.emaRateRef = 0.65 * L.emaRateRef + 0.35 * rawRateRef;
        L.emaRateHi = 0.65 * L.emaRateHi + 0.35 * rateHi;
    }
    const double rateRef = L.emaRateRef;
    const double rateHiSmooth = L.emaRateHi;

    if (I.baseIso > 0)
    {
        // Camera body: keep fast live shutter (1/30 s nominal), open aperture & raise ISO at night (up to ISO 25600,
        // then slow shutter boost up to 1/4 s); stop down aperture (f/wide -> f/8 -> f/max) & shorten shutter in daylight.
        const double baseIso = (double)I.baseIso;
        const double nWide = I.fNumberWide() > 0.0 ? I.fNumberWide() : nNow;
        const double nMax = I.hasStop() ? I.fNumberMax : nWide;
        const double nSweet = std::min(satphoto::kMeterSweetStop, nMax);
        const auto stops = I.fStops();

        const double curClip = satphoto::Camera::clipLevelFor(I, bin, exposureS, cs.gainScale, cs.biasAdu);
        const double targetF = (M.mode == MeterMode::Highlight ? satphoto::kMeterHighlightTarget : satphoto::kMeterMidGrey) * comp;
        const double curLvl = curClip > 0.0 ? rateRef * exposureS / curClip : 0.0;
        const double evErr = (curLvl > 1e-12 && targetF > 0.0) ? std::log2(curLvl / targetF) : -10.0;

        // Also check highlight guard in Average mode
        const double hiLvl = curClip > 0.0 ? rateHiSmooth * exposureS / curClip : 0.0;
        const bool hiOver = (M.mode == MeterMode::Average && hiLvl > 1.05);
        if (std::abs(evErr) < kLiveEvDeadband && !hiOver) return;

        // Effective rate at wide-open aperture (fWide)
        const double kWide = (nNow / std::max(nWide, 0.1)) * (nNow / std::max(nWide, 0.1));
        const double Rwide = rateRef * kWide;
        const double RhiWide = rateHiSmooth * kWide;

        // Highlight guard ceiling in Average mode: keep 99th percentile <= 0.98 * clip
        double guardR = Rwide;
        if (M.mode == MeterMode::Average && RhiWide > 0.0)
        {
            const double equivR = RhiWide * (targetF / 0.98);
            if (equivR > guardR) guardR = equivR;
        }

        double recN = nWide;
        double recIso = baseIso;
        double recT = kLiveBaseShutterS;

        const double clipBase = satphoto::Camera::clipLevelFor(I, bin, kLiveBaseShutterS, 1.0, cs.biasAdu);
        if (guardR <= 1e-12 || clipBase <= 0.0)
        {
            recN = nWide;
            recIso = snapIsoStep(kLiveIsoCeiling, baseIso, kLiveIsoCeiling);
            recT = kLiveMaxShutterS;
        }
        else
        {
            // Required exposure time at wide-open aperture & base ISO
            const double tNeedBase = targetF * clipBase / guardR;
            if (tNeedBase < kLiveBaseShutterS)
            {
                // Brighter than wide-open @ base ISO @ 1/30 s:
                // 1) Stop down aperture toward f/8 while staying near 1/30 s..1/500 s
                recIso = baseIso;
                if (nMax > nWide * 1.0001)
                {
                    const double nForBase = nWide * std::sqrt(kLiveBaseShutterS / std::max(tNeedBase, 1e-12));
                    if (nForBase <= nSweet * 1.0001)
                    {
                        recN = snapStopStep(nForBase, stops, nWide, nSweet);
                    }
                    else
                    {
                        // At f/8, let shutter shorten up to 1/8000 s, then stop down to f/max
                        const double tSweet = tNeedBase * (nSweet / nWide) * (nSweet / nWide);
                        if (tSweet >= satphoto::kShutterMechanicalS)
                            recN = nSweet;
                        else
                        {
                            const double n2 = nSweet * std::sqrt(satphoto::kShutterMechanicalS / std::max(tSweet, 1e-12));
                            recN = snapStopStep(n2, stops, nSweet, nMax);
                        }
                    }
                }
                const double tAtN = tNeedBase * (recN / nWide) * (recN / nWide);
                recT = snapShutterStep(tAtN, kMinExposureS, kLiveMaxShutterS);
            }
            else
            {
                // Darker than wide-open @ base ISO @ 1/30 s:
                // 1) Keep lens wide open, raise ISO up to kLiveIsoCeiling (approx clipE ~ clipBase / gainScale)
                recN = nWide;
                const double isoNeed = baseIso * (tNeedBase / kLiveBaseShutterS);
                if (isoNeed <= kLiveIsoCeiling * 1.0001)
                {
                    recIso = snapIsoStep(isoNeed, baseIso, kLiveIsoCeiling);
                    recT = kLiveBaseShutterS;
                }
                else
                {
                    // At ISO ceiling: slow-shutter boost up to kLiveMaxShutterS (1/4 s) so dark skies & faint sats pop
                    recIso = snapIsoStep(kLiveIsoCeiling, baseIso, kLiveIsoCeiling);
                    const double clipHi = satphoto::Camera::clipLevelFor(I, bin, kLiveMaxShutterS, recIso / baseIso, cs.biasAdu);
                    const double tHi = targetF * clipHi / guardR;
                    recT = snapShutterStep(tHi, kLiveBaseShutterS, kLiveMaxShutterS);
                }
            }
        }

        const double recG = recIso / baseIso;
        setExposure(recT);
        if (I.hasStop() && recN > 0.0) setFNumber(recN);
        satphoto::camera().settings.gainScale = recG;
        if (sim.photoWin_ || sim.photoPrefs_.is_object())
            sim.photoPrefsLoad(nlohmann::json{{"iso", recIso}}, true);
        L.lastAeMs = now;
    }
    else
    {
        // Astronomy camera (no ISO): fast live shutter capped at 1.0 s targeting sky-limited or highlight-safe
        const double clip = satphoto::Camera::clipLevelFor(I, bin, 1.0, 1.0, cs.biasAdu);
        const double tHi = rateHi > 1e-12 ? satphoto::kMeterHighlightTarget * comp * clip / rateHi : 1.0;
        const double rn = I.readNoiseE * bin;
        const double tSky = (M.mode != MeterMode::Highlight && rateRef > 1e-12)
                                ? satphoto::kMeterSkyReadNoiseSq * rn * rn * comp / rateRef
                                : tHi;
        const double recT = snapShutterStep(std::min(tSky, tHi), kMinExposureS, 1.0);
        if (std::abs(std::log2(recT / std::max(exposureS, 1e-9))) > kLiveEvDeadband)
        {
            setExposure(recT);
            L.lastAeMs = now;
        }
    }
}

bool SatelliteSim::PhotoState::liveViewOverride(const SatelliteSim &sim, satphoto::SensorViewPC &pc, VkDescriptorSet &viewSet,
                                                float bx, float by, float W, float H, float &outClipE) const
{
    if (!liveActive(sim) || !liveGpu || !liveGpu->ready || !liveGpu->viewDescSet || liveGpu->w == 0 || liveGpu->h == 0) return false;
    const Live &L = *liveGpu;
    const float k = std::min(W / (float)L.w, H / (float)L.h);
    const float w = std::max(1.0f, std::floor(L.w * k)), h = std::max(1.0f, std::floor(L.h * k));
    const float x0 = bx + std::floor(0.5f * (W - w)), y0 = by + std::floor(0.5f * (H - h));

    const photo::Instrument &I = cur();
    const int nb = bands();
    const auto &cs = satphoto::camera().settings;
    const double clipE = satphoto::Camera::clipLevelFor(I, bin, L.lastExposureS, cs.gainScale, cs.biasAdu);
    outClipE = (float)clipE;

    pc.rect = glm::vec4(x0, y0, x0 + w, y0 + h);
    pc.tex = glm::vec4((float)L.w, (float)L.h, (float)L.w / w, (float)L.h / h);
    pc.clip = glm::vec4((float)clipE, 0.0f, stretchLinked ? 1.0f : 0.0f, 0.0f);

    double wb[3] = {1.0, 1.0, 1.0};
    if (nb == 3) photo::daylightBalance(I, wb);
    double wbMax = std::max({wb[0], wb[1], wb[2], 1e-12});
    double wbN[3] = {wb[0] / wbMax, wb[1] / wbMax, wb[2] / wbMax};

    if (I.baseIso > 0)
    {
        // Camera body: as-shot sRGB display transfer with daylight white balance
        const double unit = clipE > 0.0 ? clipE : 1000.0;
        pc.black = glm::vec4(0.0f, 0.0f, 0.0f, (float)nb);
        for (int b = 0; b < 3; ++b)
            pc.scale[b] = (float)(wbN[b] / std::max(unit, 1e-12));
        pc.scale.a = 0.0f;
        pc.curve.x = 1.0f; // as-shot sRGB
        pc.curve.y = 1.0f;
    }
    else
    {
        // Astronomy camera: responsive live asinh stretch from the 32x24 live meter rates
        const double rn = std::max(I.readNoiseE * bin, 0.5);
        pc.black = glm::vec4(0.0f, 0.0f, 0.0f, (float)nb);
        for (int b = 0; b < 3; ++b)
        {
            const double bg = L.haveMeter ? L.lastRateBands[b] * L.lastExposureS : 0.0;
            const double sig = std::sqrt(std::max(bg, 0.0) + rn * rn);
            const double bl = std::max(0.0, bg - 2.0 * sig);
            const double wh = std::min(clipE > 0.0 ? clipE : 1e9, std::max(bl + 60.0 * sig, L.lastRateHi * L.lastExposureS * 1.5));
            pc.black[b] = (float)bl;
            pc.scale[b] = (float)(1.0 / std::max(wh - bl, 1e-6));
        }
        pc.scale.a = beta > 0.0f ? beta : 40.0f;
        pc.curve.x = 0.0f; // asinh
        pc.curve.y = 1.0f;
    }

    // Live GPU shot + read noise scaled to the binned liveImg pixel footprint
    const double areaFactor = std::max(1.0, ((double)tw * (double)th) / std::max((double)L.w * (double)L.h, 1.0));
    const double g = std::clamp(cs.gainScale, 1.0 / 64.0, 1024.0);
    const double rnUp = 0.4 * I.readNoiseE;
    const double rnDown = std::sqrt(std::max(I.readNoiseE * I.readNoiseE - rnUp * rnUp, 0.0)) / g;
    const double rnEff = (g == 1.0 ? I.readNoiseE : std::sqrt(rnUp * rnUp + rnDown * rnDown)) * bin;
    pc.curve.z = (float)(rnEff / std::sqrt(areaFactor));
    pc.curve.w = (float)((L.frameCount & 1023u) + 1u);

    viewSet = L.viewDescSet;
    return true;
}

nlohmann::json SatelliteSim::PhotoState::liveJson(bool grid) const
{
    nlohmann::json j;
    j["enabled"] = liveView;
    j["ready"] = liveGpu && liveGpu->ready;
    j["size"] = {liveGpu ? liveGpu->w : 0u, liveGpu ? liveGpu->h : 0u};
    j["frames"] = liveGpu ? liveGpu->frameCount : 0u;
    j["sat_snap_valid"] = liveGpu && liveGpu->satSnapValid;
    j["star_count"] = liveGpu ? liveGpu->starCount : 0u;
    if (grid && liveGpu && !liveGpu->gridRate.empty())
    {
        // The last metered frame's cells (electrons / px / s per band, rows from the top): (x + 0.5) / 32, (y + 0.5) / 24 of the target.
        nlohmann::json g = nlohmann::json::array();
        for (float v : liveGpu->gridRate) g.push_back(v);
        j["grid"] = {{"w", kLiveMeterW}, {"h", kLiveMeterH}, {"bands", liveGpu->gridBands}, {"e_px_s", std::move(g)}};
    }
    return j;
}

// ── SatelliteSim forwarding hooks ─────────────────────────────────────────────────────────────────────────────────
bool SatelliteSim::photoLiveActive() const
{
    return photo_ && photo_->liveActive(*this);
}

bool SatelliteSim::photoLiveNeedsSatSnap() const
{
    return photo_ && photo_->liveNeedsSatSnap();
}

void SatelliteSim::recordPhotoLiveSatSnap(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &orbitPc, bool satOrbitReuse)
{
    if (photo_) photo_->liveRecordSatSnap(*this, cmd, ctx, orbitPc, satOrbitReuse);
}

void SatelliteSim::recordPhotoLive(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (photo_) photo_->liveRecord(*this, cmd, ctx);
}

void SatelliteSim::photoLivePoll(VulkanContext &ctx)
{
    if (photo_) photo_->livePoll(*this, ctx);
}
