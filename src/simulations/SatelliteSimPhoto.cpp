// Photo mode: a telescope / camera sensor beside the eye view (docs/subsystems/photo-mode.md).
//
// A second, SCENE-REFERRED output: a float32 target in PHOTOELECTRONS per pixel per band, accumulated over the
// sub-steps of an exposure. Nothing here passes through pointPsf, the eye suppression terms, the exposure mix or the
// tonemap. Phase 1 (this file): the instrument (src/photo/Instrument), the target, stars / planets / satellites as
// flux-conserving swept Gaussian splats (sensor_splat.vert/.frag), the sky background from starSkyLum
// (sensor_bg), tracking (fixed, alt-az, equatorial, satellite-rate), the stepped and live drivers, the display
// stretch (sensor_view) and the harness command `sensor`.
//
// Satellites come from sat_orbit.comp compiled -DSAT_STATS -DSAT_SENSOR (sat_orbit_sensor.comp.spv): one dispatch
// per sub-step boundary appends every lit satellite near the field with its tangent-plane position and its physical
// flux; the CPU pairs two boundaries into a streak segment. Stars and planets are projected on the CPU in double.
//
// The target accumulates by additive blending where the device blends R32G32B32A32_SFLOAT, else by a compute gather
// over CPU-binned tiles (sensor_accum.comp, PhotoState::gpuCompute; forced with `sensor set accum=compute`).

#include "../Harness.h"
#include "../Log.h"
#include "../VulkanContext.h"
#include "SatPhotometry.h"
#include "SatelliteSim.h"
#include "photo/Instrument.h"

#include "stb_image_write.h" // the implementation lives in UIRenderer.cpp

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
constexpr double kPiP = 3.14159265358979323846;
constexpr double kRadP = kPiP / 180.0;
constexpr double kArcsecPerRadP = 206264.80624709636;
constexpr uint32_t kSensorSlots = 16u;    // sub-step boundaries per frame (sat_orbit.comp STATS_SLOTS under SAT_SENSOR)
constexpr uint32_t kSensorCap = 65536u;   // satellite records per boundary (SENSOR_CAP): 37k lit in a 57-deg cone seen
constexpr uint32_t kInstCap = 262144u;    // splat instances drawn per frame
constexpr uint32_t kMaxSide = 4096u;      // the target's long side
constexpr int kBgGx = 32, kBgGy = 20;     // the background grid's cells
constexpr VkFormat kSensorFormat = VK_FORMAT_R32G32B32A32_SFLOAT; // never a half-float: a dark sky is ~1e-2 e-/px/s

struct GpuSensorInst
{
    glm::vec4 seg;  // p0.xy, p1.xy (target pixels)
    glm::vec4 flux; // rgb = electrons per band over the segment, a = sigma (px)
};
static_assert(sizeof(GpuSensorInst) == 32, "GpuSensorInst layout");
struct GpuSensorParams
{
    glm::vec4 axX, axY, axZ, misc;
};
static_assert(sizeof(GpuSensorParams) == 64, "GpuSensorParams layout (sat_orbit.comp SensorParams)");
struct GpuSensorRec
{
    uint32_t satIdx;
    float xi, eta, flare, omega, rangeM;
    uint32_t constIdx;
    float sinEl;
};
static_assert(sizeof(GpuSensorRec) == 32, "GpuSensorRec layout (sat_orbit.comp SensorRec)");
constexpr VkDeviceSize kSensorOutHeader = kSensorSlots * sizeof(uint32_t);
constexpr VkDeviceSize kSensorOutBytes = kSensorOutHeader + (VkDeviceSize)kSensorSlots * kSensorCap * sizeof(GpuSensorRec);

struct SensorSplatPC
{
    glm::vec4 size;
};
static_assert(sizeof(SensorSplatPC) == 16, "SensorSplatPC layout (sensor_splat.vert)");
struct SensorViewPC
{
    glm::vec4 rect, black, scale, tex;
};
static_assert(sizeof(SensorViewPC) == 64, "SensorViewPC layout (sensor_view.frag)");
// The compute accumulation (sensor_accum.comp), for a device without float32 blending.
constexpr uint32_t kTilePx = 32u;         // the instance bins (sensor_accum.comp: p >> 5)
constexpr uint32_t kRefCap = 2u << 20;    // tile references per frame
constexpr uint32_t kTileMax = (kMaxSide / kTilePx) * (kMaxSide / kTilePx);
struct SensorAccumPC
{
    int32_t dims[4]; // target w, h, tiles across, refBase
    int32_t grid[4]; // background cells x, y, add the background, there are instances
};
static_assert(sizeof(SensorAccumPC) == 32, "SensorAccumPC layout (sensor_accum.comp)");

struct ObsFrame
{
    glm::dvec3 obsEci, ex, ey, ez; // the observer (m) and its east / north / up axes, ECI
};
ObsFrame obsFrameAt(const glm::dvec3 &obsDirEcef, double radiusM, double t)
{
    const double gmst = earthRotationAngle(t);
    const double c = std::cos(gmst), s = std::sin(gmst);
    auto rot = [&](const glm::dvec3 &v) { return glm::dvec3(c * v.x - s * v.y, s * v.x + c * v.y, v.z); };
    const glm::dvec3 upEcef = glm::normalize(obsDirEcef);
    glm::dvec3 eastEcef = glm::cross(glm::dvec3(0.0, 0.0, 1.0), upEcef);
    eastEcef = (glm::length(eastEcef) > 1e-9) ? glm::normalize(eastEcef) : glm::dvec3(0.0, 1.0, 0.0);
    const glm::dvec3 northEcef = glm::cross(upEcef, eastEcef);
    ObsFrame f;
    f.ex = rot(eastEcef);
    f.ey = rot(northEcef);
    f.ez = rot(upEcef);
    f.obsEci = f.ez * radiusM;
    return f;
}
glm::dvec3 raDecDir(double raDeg, double decDeg)
{
    const double a = raDeg * kRadP, d = decDeg * kRadP;
    return glm::dvec3(std::cos(d) * std::cos(a), std::cos(d) * std::sin(a), std::sin(d));
}
struct Basis
{
    glm::dvec3 x, y, z; // image right, image up, boresight (ECI)
};
std::string lowerP(std::string s)
{
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
double asinhStretch(double v, double beta)
{
    v = std::max(v, 0.0);
    if (beta > 0.0) v = std::asinh(beta * v) / std::asinh(beta);
    return std::clamp(v, 0.0, 1.0);
}
// The part [u0, u1] of the segment a -> b inside the rectangle [0, w] x [0, h] (Liang-Barsky). False = none.
bool clipSeg(double ax, double ay, double bx, double by, double w, double h, double &u0, double &u1)
{
    u0 = 0.0;
    u1 = 1.0;
    const double dx = bx - ax, dy = by - ay;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {ax, w - ax, ay, h - ay};
    for (int i = 0; i < 4; ++i)
    {
        if (std::abs(p[i]) < 1e-12)
        {
            if (q[i] < 0.0) return false;
            continue;
        }
        const double r = q[i] / p[i];
        if (p[i] < 0.0) u0 = std::max(u0, r);
        else u1 = std::min(u1, r);
    }
    return u0 <= u1;
}
} // namespace

struct SatelliteSim::PhotoState
{
    // ── The instrument table ──
    std::vector<photo::Instrument> instruments;
    int inst = 0;
    bool loaded = false;
    std::string loadNote;

    // ── Configuration (harness `sensor use / point / set`) ──
    int mode = 0;                  // 0 window (a crop at native scale), 1 binned (the whole sensor)
    int bin = 1;
    uint32_t tw = 0, th = 0;       // the target
    double winDx = 0.0, winDy = 0.0; // the window's centre from the sensor's, native pixels (+x right, +y up)
    bool pointRaDec = false;
    double az = 180.0, alt = 60.0, ra = 0.0, dec = 0.0, roll = 0.0;
    int tracking = 2;              // 0 fixed, 1 alt-az, 2 equatorial, 3 satellite-rate
    int trackSat = -1;
    double exposureS = 30.0, subStepS = 0.5, seeing = 2.0;
    bool extinction = true;
    double skyMagOverride = std::numeric_limits<double>::quiet_NaN();
    bool wantStars = true, wantPlanets = true, wantSats = true, wantSky = true;
    double satMagLimit = 20.0;
    struct TestSrc
    {
        double ra, dec, mag, bv;
    };
    std::vector<TestSrc> tests;

    // ── Derived per instrument ──
    std::vector<glm::dvec3> starEci;
    std::vector<std::array<float, 3>> starRate; // electrons / s per band above the atmosphere
    int starRateInst = -1;
    size_t starRateCount = 0;
    double sigmaPx = 1.0;

    // ── The exposure ──
    bool viewOn = false;
    bool exposing = false, live = false, done = false;
    uint64_t serial = 0;
    double t0 = 0.0, tEnd = 0.0, tLast = 0.0; // sim time, J2000 s
    int nSub = 0, nextSub = 0;
    double accS = 0.0;             // seconds accumulated
    glm::dvec3 obsU{0.0, 0.0, 1.0};
    double obsR = 6371000.0;
    glm::dvec3 zEnu{0.0, 0.0, 1.0}, zEci{0.0, 0.0, 1.0};
    SatOrbitElems trackElems{};
    int trackingRun = 2;
    bool clearPending = false;
    std::vector<GpuSensorInst> queue;
    size_t queueHead = 0;
    std::vector<float> bgPending; // (kBgGx + 1) x (kBgGy + 1) x 3, electrons per pixel to add this frame
    bool bgDirty = false;
    double bgCenter[3] = {0, 0, 0}; // electrons per pixel accumulated at the target's centre (analytic)
    double skyMagCenter = 99.0;
    int batchesInFlight = 0;
    uint64_t starInstances = 0, satSegments = 0, satRecords = 0, satOverflow = 0, framesUsed = 0;
    std::chrono::steady_clock::time_point wallStart;
    double wallMs = 0.0;
    struct SatTruth
    {
        uint32_t idx = 0, constIdx = 0;
        double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // where it enters and leaves the target (pixels)
        double tIn = 0, tOut = 0;              // ... and when (s from the exposure's start)
        double e[3] = {0, 0, 0};               // expected electrons inside the target per band
        double flareDt = 0, omegaDt = 0, rangeDt = 0, dtIn = 0;
        float sinEl = 0;
        int segs = 0;
    };
    std::unordered_map<uint32_t, SatTruth> truth;
    struct Batch
    {
        bool valid = false;
        uint64_t serial = 0;
        std::vector<double> tb;
        double f = 1.0, cx = 0.0, cy = 0.0;
    } dispatched[VulkanContext::kMaxFramesInFlight];

    // ── The view ──
    float black[3] = {0, 0, 0}, white[3] = {1, 1, 1};
    float beta = 50.0f;
    bool autoStretch = true;

    // ── GPU ──
    bool formatChecked = false, blendOk = false, linearOk = false, storageOk = false;
    // Additive blending when the device has it on the format, else the compute accumulation (sensor_accum.comp).
    // forceCompute (harness `sensor set accum=compute`) takes the second path on any device: it is how the path is
    // tested where blending exists. gpuCompute = what the GPU objects were built for.
    bool forceCompute = false, gpuInit = false, gpuCompute = false;
    bool useCompute() const { return forceCompute || !blendOk; }
    VkDescriptorSetLayout accDescLayout = VK_NULL_HANDLE;
    VkDescriptorSet accDescSet = VK_NULL_HANDLE;
    VkPipelineLayout accLayout = VK_NULL_HANDLE;
    VkPipeline accPipe = VK_NULL_HANDLE;
    VkBuffer instDev = VK_NULL_HANDLE, refDev = VK_NULL_HANDLE, bgDev = VK_NULL_HANDLE, refBuf = VK_NULL_HANDLE;
    VmaAllocation instDevMem = VK_NULL_HANDLE, refDevMem = VK_NULL_HANDLE, bgDevMem = VK_NULL_HANDLE, refMem = VK_NULL_HANDLE;
    void *refMap = nullptr;
    std::vector<uint32_t> tileCount;
    std::vector<std::pair<uint32_t, uint32_t>> refTmp; // (tile, instance)
    uint32_t refCount = 0;
    uint32_t binTiles(const GpuSensorInst *src, uint32_t maxN);
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation imgMem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass rp = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    uint32_t imgW = 0, imgH = 0;
    VkSampler sampler = VK_NULL_HANDLE;
    VkPipelineLayout splatLayout = VK_NULL_HANDLE, bgLayout = VK_NULL_HANDLE, viewLayout = VK_NULL_HANDLE, satLayout = VK_NULL_HANDLE;
    VkPipeline splatPipe = VK_NULL_HANDLE, bgPipe = VK_NULL_HANDLE, viewPipe = VK_NULL_HANDLE, satPipe = VK_NULL_HANDLE;
    VkRenderPass viewPipeRp = VK_NULL_HANDLE;
    VkDescriptorSetLayout viewDescLayout = VK_NULL_HANDLE, satDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet viewDescSet = VK_NULL_HANDLE, satDescSet = VK_NULL_HANDLE;
    VkBuffer instBuf = VK_NULL_HANDLE, bgBuf = VK_NULL_HANDLE;
    VmaAllocation instMem = VK_NULL_HANDLE, bgMem = VK_NULL_HANDLE;
    void *instMap = nullptr, *bgMap = nullptr;
    VkBuffer satParamsBuf = VK_NULL_HANDLE, satSensorBuf = VK_NULL_HANDLE, satOutBuf = VK_NULL_HANDLE;
    VmaAllocation satParamsMem = VK_NULL_HANDLE, satSensorMem = VK_NULL_HANDLE, satOutMem = VK_NULL_HANDLE;
    int rbSat = -1;
    void *rbSatMap = nullptr;
    // The CPU copy of the target (stats, dump, png): read on demand, dropped when the target changes.
    VkBuffer cpuBuf = VK_NULL_HANDLE;
    VmaAllocation cpuMem = VK_NULL_HANDLE;
    const float *cpuPx = nullptr;
    uint64_t drawSerial = 1, cpuSerial = 0;

    const photo::Instrument &cur() const { return instruments[(size_t)inst]; }
    int bands() const { return (int)cur().bands.size(); }
    double focalPx() const { return cur().focalPx(bin); }
    double centreX() const { return 0.5 * tw - winDx / bin; }
    double centreY() const { return 0.5 * th + winDy / bin; }

    void load(SatelliteSim &sim);
    void sizeTarget();
    bool checkFormat(VulkanContext &ctx);
    void ensureGpu(SatelliteSim &sim, VulkanContext &ctx);
    void destroyTarget(VulkanContext &ctx);
    void destroyAll(VkDevice device, VulkanContext *ctx);
    void freeCpu(VkDevice device);
    bool readTarget(VulkanContext &ctx);
    void starRates(SatelliteSim &sim);
    Basis basisAt(double t) const;
    bool pixelOf(const Basis &b, const glm::dvec3 &e, double &x, double &y) const;
    void begin(SatelliteSim &sim, bool liveRun);
    void addBatch(SatelliteSim &sim, const std::vector<double> &tb);
    void emit(const std::vector<Basis> &B, const std::vector<double> &tb, const glm::dvec3 &e, const double rate[3]);
    void pushInst(double x0, double y0, double x1, double y1, const double e[3]);
    void collectSats(SatelliteSim &sim, VulkanContext &ctx);
    void dispatchSats(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc,
                      const std::vector<double> &tb);
    void draw(VkCommandBuffer cmd, VulkanContext &ctx);
    void autoLevels();
    nlohmann::json stateJson(SatelliteSim &sim) const;
};

// ── The instrument table ──────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::PhotoState::load(SatelliteSim &sim)
{
    if (loaded) return;
    loaded = true;
    std::string err;
    const std::string path = (std::filesystem::path(sim.exeDir_) / "instruments.json").string();
    if (!photo::loadInstruments(path, instruments, err))
    {
        loadNote = "instruments.json: " + err + " (the built-in 8-inch SCT only)";
        Log::line("photo: " + loadNote);
        instruments.assign(1, photo::defaultInstrument());
    }
    inst = 0;
    for (size_t i = 0; i < instruments.size(); ++i)
        if (instruments[i].id == "sct8") inst = (int)i;
    sizeTarget();
}

// The target from the instrument: at most kMaxSide on the long side. Window = a crop at native scale; binned = the
// whole sensor at the smallest binning that fits (or the binning asked for).
void SatelliteSim::PhotoState::sizeTarget()
{
    const photo::Instrument &I = cur();
    if (mode == 1)
    {
        const int need = (int)std::ceil((double)std::max(I.widthPx, I.heightPx) / (double)kMaxSide);
        bin = std::max(bin, std::max(need, 1));
        tw = (uint32_t)std::max(1, I.widthPx / bin);
        th = (uint32_t)std::max(1, I.heightPx / bin);
        winDx = winDy = 0.0;
    }
    else
    {
        bin = 1;
        tw = (uint32_t)std::min(I.widthPx, (int)kMaxSide);
        th = (uint32_t)std::min(I.heightPx, (int)kMaxSide);
        const double mx = 0.5 * (I.widthPx - (double)tw), my = 0.5 * (I.heightPx - (double)th);
        winDx = std::clamp(winDx, -mx, mx);
        winDy = std::clamp(winDy, -my, my);
    }
    sigmaPx = I.psfSigmaPx(seeing, bands() == 3 ? 1 : 0, bin);
    starRateInst = -1;
}

bool SatelliteSim::PhotoState::checkFormat(VulkanContext &ctx)
{
    if (!formatChecked)
    {
        formatChecked = true;
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, kSensorFormat, &fp);
        blendOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0 &&
                  (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0;
        linearOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        storageOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        Log::line(std::string("photo: R32G32B32A32_SFLOAT additive blend ") + (blendOk ? "supported" : "NOT supported") +
                  ", linear filter " + (linearOk ? "supported" : "not supported") + ", storage image " +
                  (storageOk ? "supported" : "NOT supported") +
                  (blendOk ? "" : storageOk ? ": the exposure accumulates in compute (sensor_accum.comp)" : ": no photo mode"));
    }
    return useCompute() ? storageOk : blendOk;
}

void SatelliteSim::PhotoState::freeCpu(VkDevice device)
{
    if (cpuBuf)
    {
        vmaUnmapMem(device, cpuMem);
        vkDestroyBuffer(device, cpuBuf, nullptr);
        vmaFreeMem(device, cpuMem, nullptr);
    }
    cpuBuf = VK_NULL_HANDLE;
    cpuMem = VK_NULL_HANDLE;
    cpuPx = nullptr;
    cpuSerial = 0;
}

void SatelliteSim::PhotoState::destroyTarget(VulkanContext &ctx)
{
    freeCpu(ctx.device);
    if (fb) vkDestroyFramebuffer(ctx.device, fb, nullptr);
    if (view) vkDestroyImageView(ctx.device, view, nullptr);
    if (img) vkDestroyImage(ctx.device, img, nullptr);
    if (imgMem) vmaFreeMem(ctx.device, imgMem, nullptr);
    fb = VK_NULL_HANDLE;
    view = VK_NULL_HANDLE;
    img = VK_NULL_HANDLE;
    imgMem = VK_NULL_HANDLE;
    imgW = imgH = 0;
}

void SatelliteSim::PhotoState::destroyAll(VkDevice device, VulkanContext *ctx)
{
    if (ctx) destroyTarget(*ctx);
    for (VkPipeline *p : {&splatPipe, &bgPipe, &viewPipe, &satPipe, &accPipe})
    {
        if (*p) vkDestroyPipeline(device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    for (VkPipelineLayout *l : {&splatLayout, &bgLayout, &viewLayout, &satLayout, &accLayout})
    {
        if (*l) vkDestroyPipelineLayout(device, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }
    if (descPool) vkDestroyDescriptorPool(device, descPool, nullptr);
    if (viewDescLayout) vkDestroyDescriptorSetLayout(device, viewDescLayout, nullptr);
    if (satDescLayout) vkDestroyDescriptorSetLayout(device, satDescLayout, nullptr);
    if (accDescLayout) vkDestroyDescriptorSetLayout(device, accDescLayout, nullptr);
    if (rp) vkDestroyRenderPass(device, rp, nullptr);
    if (sampler) vkDestroySampler(device, sampler, nullptr);
    descPool = VK_NULL_HANDLE;
    viewDescLayout = satDescLayout = accDescLayout = VK_NULL_HANDLE;
    viewDescSet = satDescSet = accDescSet = VK_NULL_HANDLE;
    viewPipeRp = VK_NULL_HANDLE;
    rp = VK_NULL_HANDLE;
    sampler = VK_NULL_HANDLE;
    gpuInit = false;
    if (ctx && refBuf) ctx->slottedDestroy(&refBuf);
    refBuf = VK_NULL_HANDLE;
    refMap = nullptr;
    for (auto bm : {std::pair<VkBuffer *, VmaAllocation *>{&satParamsBuf, &satParamsMem}, {&satSensorBuf, &satSensorMem},
                    {&satOutBuf, &satOutMem}, {&instDev, &instDevMem}, {&refDev, &refDevMem}, {&bgDev, &bgDevMem}})
    {
        if (*bm.first) vkDestroyBuffer(device, *bm.first, nullptr);
        if (*bm.second) vmaFreeMem(device, *bm.second, nullptr);
        *bm.first = VK_NULL_HANDLE;
        *bm.second = VK_NULL_HANDLE;
    }
    if (ctx)
    {
        if (instBuf) ctx->slottedDestroy(&instBuf);
        if (bgBuf) ctx->slottedDestroy(&bgBuf);
        if (rbSat >= 0) ctx->readbackDestroy(rbSat);
    }
    instBuf = bgBuf = VK_NULL_HANDLE;
    rbSat = -1;
}

// Everything the GPU side needs, made on first use (photo mode costs nothing until then), and the target again
// whenever its size changes.
void SatelliteSim::PhotoState::ensureGpu(SatelliteSim &sim, VulkanContext &ctx)
{
    if (!checkFormat(ctx)) return;
    const VkDevice dev = ctx.device;
    auto blendAdd = [] {
        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        return cba;
    };
    // One graphics pipeline: dynamic viewport / scissor, no depth, a triangle list.
    auto makePipe = [&](const char *vs, const char *fs, const VkPipelineVertexInputStateCreateInfo &vi,
                        const VkPipelineColorBlendAttachmentState &cba, VkPipelineLayout layout, VkRenderPass pass) {
        VkShaderModule vert = ctx.loadShader(vs), frag = ctx.loadShader(fs);
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};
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
        dss.depthTestEnable = VK_FALSE;
        dss.depthWriteEnable = VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rast;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &dss;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &ds;
        ci.layout = layout;
        ci.renderPass = pass;
        ci.subpass = 0;
        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &p) != VK_SUCCESS)
            p = VK_NULL_HANDLE;
        vkDestroyShaderModule(dev, vert, nullptr);
        vkDestroyShaderModule(dev, frag, nullptr);
        return p;
    };

    if (!gpuInit)
    {
        gpuInit = true;
        gpuCompute = useCompute();
    }
    if (!gpuCompute && rp == VK_NULL_HANDLE)
    {
        // ── The render pass: LOAD (the exposure accumulates), GENERAL throughout (the view samples it there) ──
        VkAttachmentDescription color{};
        color.format = kSensorFormat;
        color.samples = VK_SAMPLE_COUNT_1_BIT;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &color;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        if (vkCreateRenderPass(dev, &rpci, nullptr, &rp) != VK_SUCCESS)
            throw std::runtime_error("photo: failed to create the sensor render pass");
    }
    if (sampler == VK_NULL_HANDLE)
    {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = linearOk ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &sci, nullptr, &sampler);

        // ── Buffers: the splat instances and the background grid (one copy per frame slot) ──
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        ctx.slotted(&instBuf, &instMem, &instMap, (VkDeviceSize)kInstCap * sizeof(GpuSensorInst),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorInst");
        ctx.slotted(&bgBuf, &bgMem, &bgMap, (VkDeviceSize)kBgGx * kBgGy * 6 * sizeof(GpuSensorInst),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorBg");
        const VkDeviceSize refBytes = ((VkDeviceSize)kTileMax + 1 + kRefCap) * sizeof(uint32_t);
        const VkDeviceSize bgGridBytes = (VkDeviceSize)(kBgGx + 1) * (kBgGy + 1) * sizeof(glm::vec4);
        if (gpuCompute)
        {
            // The compute accumulation reads device-local copies: this frame's commands copy the slot's staging in.
            const VkBufferUsageFlags dst = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            ctx.slotted(&refBuf, &refMem, &refMap, refBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorTiles");
            ctx.createBuffer((VkDeviceSize)kInstCap * sizeof(GpuSensorInst), dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, instDev, instDevMem);
            ctx.createBuffer(refBytes, dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, refDev, refDevMem);
            ctx.createBuffer(bgGridBytes, dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, bgDev, bgDevMem);
        }

        // ── The satellite pass: set 0 = the orbit set (read-only), set 1 = its own ──
        ctx.createBuffer(sizeof(GpuSatStatsParams) * kSensorSlots,
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satParamsBuf, satParamsMem);
        ctx.createBuffer(sizeof(GpuSensorParams) * kSensorSlots,
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satSensorBuf, satSensorMem);
        ctx.createBuffer(kSensorOutBytes,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satOutBuf, satOutMem);
        rbSat = ctx.readbackCreate(kSensorOutBytes, &rbSatMap, "sensorSats");

        VkDescriptorSetLayoutBinding sb[3] = {};
        sb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        sb[1] = {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        sb[2] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 3;
        sli.pBindings = sb;
        vkCreateDescriptorSetLayout(dev, &sli, nullptr, &satDescLayout);
        VkDescriptorSetLayoutBinding vb{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo vli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        vli.bindingCount = 1;
        vli.pBindings = &vb;
        vkCreateDescriptorSetLayout(dev, &vli, nullptr, &viewDescLayout);

        VkDescriptorSetLayoutBinding ab[4] = {};
        ab[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        for (uint32_t i = 1; i < 4; ++i) ab[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ali{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ali.bindingCount = 4;
        ali.pBindings = ab;
        vkCreateDescriptorSetLayout(dev, &ali, nullptr, &accDescLayout);

        VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
                                      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 4;
        pi.pPoolSizes = ps;
        pi.maxSets = 3;
        vkCreateDescriptorPool(dev, &pi, nullptr, &descPool);
        const VkDescriptorSetLayout all[3] = {satDescLayout, viewDescLayout, accDescLayout};
        VkDescriptorSet sets[3] = {};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPool;
        ai.descriptorSetCount = 3;
        ai.pSetLayouts = all;
        vkAllocateDescriptorSets(dev, &ai, sets);
        satDescSet = sets[0];
        viewDescSet = sets[1];
        accDescSet = sets[2];
        if (gpuCompute)
        {
            VkDescriptorBufferInfo a1{instDev, 0, VK_WHOLE_SIZE}, a2{refDev, 0, VK_WHOLE_SIZE}, a3{bgDev, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet aw[3] = {};
            aw[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a1, nullptr};
            aw[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a2, nullptr};
            aw[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a3, nullptr};
            vkUpdateDescriptorSets(dev, 3, aw, 0, nullptr);
            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SensorAccumPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 1;
            pli.pSetLayouts = &accDescLayout;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &accLayout);
            VkShaderModule mod = ctx.loadShader("shaders/sensor_accum.comp.spv");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
            ci.layout = accLayout;
            if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &accPipe) != VK_SUCCESS)
                accPipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, mod, nullptr);
        }
        VkDescriptorBufferInfo b0{satParamsBuf, 0, VK_WHOLE_SIZE}, b2{satSensorBuf, 0, VK_WHOLE_SIZE}, b3{satOutBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[3] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b0, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b2, nullptr};
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b3, nullptr};
        vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);

        {
            const VkDescriptorSetLayout sl[2] = {sim.orbitDescLayout, satDescLayout};
            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 2;
            pli.pSetLayouts = sl;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &satLayout);
            VkShaderModule mod = ctx.loadShader("shaders/sat_orbit_sensor.comp.spv");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
            ci.layout = satLayout;
            if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &satPipe) != VK_SUCCESS)
                satPipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, mod, nullptr);
        }

        // ── The splat and background pipelines (additive into the target) ──
        if (!gpuCompute)
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SensorSplatPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &splatLayout);
            VkPipelineLayoutCreateInfo bli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            vkCreatePipelineLayout(dev, &bli, nullptr, &bgLayout);
            VkVertexInputAttributeDescription attrs[2] = {
                {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuSensorInst, seg)},
                {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuSensorInst, flux)},
            };
            VkVertexInputBindingDescription bindI{0, sizeof(GpuSensorInst), VK_VERTEX_INPUT_RATE_INSTANCE};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bindI;
            vi.vertexAttributeDescriptionCount = 2;
            vi.pVertexAttributeDescriptions = attrs;
            splatPipe = makePipe("shaders/sensor_splat.vert.spv", "shaders/sensor_splat.frag.spv", vi, blendAdd(), splatLayout, rp);
            VkVertexInputBindingDescription bindV{0, sizeof(GpuSensorInst), VK_VERTEX_INPUT_RATE_VERTEX};
            vi.pVertexBindingDescriptions = &bindV;
            bgPipe = makePipe("shaders/sensor_bg.vert.spv", "shaders/sensor_bg.frag.spv", vi, blendAdd(), bgLayout, rp);
        }
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SensorViewPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 1;
            pli.pSetLayouts = &viewDescLayout;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &viewLayout);
        }
    }
    if (viewPipe == VK_NULL_HANDLE || viewPipeRp != ctx.renderPass)
    {
        if (viewPipe)
        {
            ctx.drainFrames();
            vkDestroyPipeline(dev, viewPipe, nullptr);
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_FALSE;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        viewPipe = makePipe("shaders/sensor_view.vert.spv", "shaders/sensor_view.frag.spv", vi, cba, viewLayout, ctx.renderPass);
        viewPipeRp = ctx.renderPass;
    }

    if (img == VK_NULL_HANDLE || imgW != tw || imgH != th)
    {
        ctx.drainFrames();
        destroyTarget(ctx);
        imgW = tw;
        imgH = th;
        ctx.createImage(imgW, imgH, kSensorFormat,
                        (gpuCompute ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        img, imgMem);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = kSensorFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vci.image = img;
        vkCreateImageView(dev, &vci, nullptr, &view);
        {
            auto cmd = ctx.beginOneTimeCommands();
            ctx.imageBarrier(cmd, img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue zero{};
            VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            ctx.imageBarrier(cmd, img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            ctx.endOneTimeCommands(cmd);
        }
        if (!gpuCompute)
        {
            VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fci.renderPass = rp;
            fci.attachmentCount = 1;
            fci.pAttachments = &view;
            fci.width = imgW;
            fci.height = imgH;
            fci.layers = 1;
            if (vkCreateFramebuffer(dev, &fci, nullptr, &fb) != VK_SUCCESS)
                throw std::runtime_error("photo: failed to create the sensor framebuffer");
        }
        else
        {
            VkDescriptorImageInfo si{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet sw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 0, 0, 1,
                                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &si, nullptr, nullptr};
            frameSafeUpdateDescriptorSets(dev, 1, &sw, 0, nullptr);
        }
        VkDescriptorImageInfo ii{sampler, view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, viewDescSet, 0, 0, 1,
                               VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        ++drawSerial;
        done = false;
        Log::line("photo: sensor target " + std::to_string(imgW) + " x " + std::to_string(imgH) + " RGBA32F (" +
                  std::to_string((size_t)imgW * imgH * 16 / (1024 * 1024)) + " MB)");
    }
}

// The target copied to host memory (stats, dump, png). Waits for the frames in flight: a harness-time operation.
bool SatelliteSim::PhotoState::readTarget(VulkanContext &ctx)
{
    if (!img) return false;
    if (cpuPx && cpuSerial == drawSerial) return true;
    ctx.drainFrames();
    const VkDeviceSize bytes = (VkDeviceSize)imgW * imgH * 16;
    if (!cpuBuf)
    {
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VulkanContext::kHostReadProps, cpuBuf, cpuMem);
        void *p = nullptr;
        if (vmaMapMem(ctx.device, cpuMem, 0, bytes, 0, &p) != VK_SUCCESS)
        {
            vkDestroyBuffer(ctx.device, cpuBuf, nullptr);
            vmaFreeMem(ctx.device, cpuMem, nullptr);
            cpuBuf = VK_NULL_HANDLE;
            cpuMem = VK_NULL_HANDLE;
            return false;
        }
        cpuPx = static_cast<const float *>(p);
    }
    auto cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, img, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {imgW, imgH, 1};
    vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_GENERAL, cpuBuf, 1, &region);
    ctx.endOneTimeCommands(cmd);
    vmaInvalidateMem(ctx.device, cpuMem);
    cpuSerial = drawSerial;
    return true;
}

// ── Sources ───────────────────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::PhotoState::starRates(SatelliteSim &sim)
{
    const size_t n = sim.starInfo_.size();
    if (starRateInst == inst && starRateCount == n) return;
    const photo::Instrument &I = cur();
    starEci.resize(n);
    starRate.resize(n);
    for (size_t i = 0; i < n; ++i)
    {
        starEci[i] = raDecDir((double)sim.starRaDec_[i].x, (double)sim.starRaDec_[i].y);
        for (int b = 0; b < 3; ++b)
            starRate[i][(size_t)b] = b < bands()
                                         ? (float)I.pointElectronsPerSec(
                                               photo::bandMagFromV(I.bands[(size_t)b].name, sim.starInfo_[i].vmag, sim.starInfo_[i].bv), b)
                                         : 0.0f;
    }
    starRateInst = inst;
    starRateCount = n;
}

// The sensor's axes at sim time t: the tracking mode as an orientation over time (photo-mode.md, "Tracking").
Basis SatelliteSim::PhotoState::basisAt(double t) const
{
    const ObsFrame f = obsFrameAt(obsU, obsR, t);
    glm::dvec3 z = zEci, upRef = f.ez;
    switch (trackingRun)
    {
    case 0: z = f.ex * zEnu.x + f.ey * zEnu.y + f.ez * zEnu.z; break; // fixed to the ground
    case 1: break;                                                    // alt-az: holds the target, zenith stays up
    case 2: upRef = glm::dvec3(0.0, 0.0, 1.0); break;                 // equatorial: north stays up, no rotation
    default: z = glm::normalize(satOrbitStateAt(trackElems, t).posEci - f.obsEci); break; // satellite-rate
    }
    glm::dvec3 x = glm::cross(z, upRef);
    if (glm::length(x) < 1e-9) x = glm::cross(z, f.ey);
    if (glm::length(x) < 1e-9) x = glm::dvec3(1.0, 0.0, 0.0);
    x = glm::normalize(x);
    const glm::dvec3 y = glm::cross(x, z);
    const double c = std::cos(roll * kRadP), s = std::sin(roll * kRadP);
    return Basis{x * c + y * s, y * c - x * s, z};
}

bool SatelliteSim::PhotoState::pixelOf(const Basis &b, const glm::dvec3 &e, double &x, double &y) const
{
    const double cz = glm::dot(e, b.z);
    if (cz < 0.05) return false;
    const double f = focalPx();
    x = centreX() + f * glm::dot(e, b.x) / cz;
    y = centreY() - f * glm::dot(e, b.y) / cz;
    return true;
}

void SatelliteSim::PhotoState::pushInst(double x0, double y0, double x1, double y1, const double e[3])
{
    const double R = 4.0 * sigmaPx + 2.0;
    if (std::max(x0, x1) < -R || std::min(x0, x1) > tw + R || std::max(y0, y1) < -R || std::min(y0, y1) > th + R) return;
    GpuSensorInst g;
    g.seg = glm::vec4((float)x0, (float)y0, (float)x1, (float)y1);
    g.flux = glm::vec4((float)e[0], (float)e[1], (float)e[2], (float)sigmaPx);
    queue.push_back(g);
}

// One source over a batch of sub-steps: a single splat when it does not move on the sensor, else one swept segment
// per sub-step, each carrying rate x that sub-step's time.
void SatelliteSim::PhotoState::emit(const std::vector<Basis> &B, const std::vector<double> &tb, const glm::dvec3 &e,
                                    const double rate[3])
{
    const size_t n = tb.size() - 1;
    double xa, ya, xb, yb;
    if (!pixelOf(B[0], e, xa, ya) || !pixelOf(B[n], e, xb, yb)) return;
    const double total = tb[n] - tb[0];
    if (std::abs(xb - xa) + std::abs(yb - ya) < 0.05 || n == 1)
    {
        const double el[3] = {rate[0] * total, rate[1] * total, rate[2] * total};
        const size_t before = queue.size();
        pushInst(xa, ya, xb, yb, el);
        starInstances += queue.size() - before;
        return;
    }
    double x0 = xa, y0 = ya;
    for (size_t j = 0; j < n; ++j)
    {
        double x1, y1;
        if (!pixelOf(B[j + 1], e, x1, y1)) return;
        const double dt = tb[j + 1] - tb[j];
        const double el[3] = {rate[0] * dt, rate[1] * dt, rate[2] * dt};
        const size_t before = queue.size();
        pushInst(x0, y0, x1, y1, el);
        starInstances += queue.size() - before;
        x0 = x1;
        y0 = y1;
    }
}

void SatelliteSim::PhotoState::begin(SatelliteSim &sim, bool liveRun)
{
    obsU = glm::normalize(glm::dvec3(sim.obsDir));
    obsR = sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM();
    t0 = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    tEnd = t0 + exposureS;
    tLast = t0;
    const ObsFrame f = obsFrameAt(obsU, obsR, t0);
    if (pointRaDec)
    {
        zEci = raDecDir(ra, dec);
        zEnu = glm::dvec3(glm::dot(zEci, f.ex), glm::dot(zEci, f.ey), glm::dot(zEci, f.ez));
    }
    else
    {
        const double a = az * kRadP, h = alt * kRadP;
        zEnu = glm::dvec3(std::sin(a) * std::cos(h), std::cos(a) * std::cos(h), std::sin(h));
        zEci = f.ex * zEnu.x + f.ey * zEnu.y + f.ez * zEnu.z;
    }
    trackingRun = tracking;
    if (trackingRun == 3)
    {
        if (trackSat >= 0 && (uint32_t)trackSat < sim.activeSatCount)
            trackElems = sim.orbitElemsOf(sim.satOrbits[(size_t)trackSat]);
        else
            trackingRun = 2;
    }
    sigmaPx = cur().psfSigmaPx(seeing, bands() == 3 ? 1 : 0, bin);
    starRates(sim);
    nSub = std::max(1, (int)std::ceil(exposureS / std::max(subStepS, 1e-4) - 1e-9));
    nextSub = 0;
    accS = 0.0;
    live = liveRun;
    exposing = true;
    done = false;
    viewOn = true;
    clearPending = true;
    queue.clear();
    queueHead = 0;
    bgPending.assign((size_t)(kBgGx + 1) * (kBgGy + 1) * 3, 0.0f);
    bgDirty = false;
    bgCenter[0] = bgCenter[1] = bgCenter[2] = 0.0;
    truth.clear();
    for (Batch &b : dispatched) b.valid = false;
    batchesInFlight = 0;
    starInstances = satSegments = satRecords = satOverflow = framesUsed = 0;
    ++serial;
    wallStart = std::chrono::steady_clock::now();
}

// One batch of sub-steps (boundaries tb[0..n]): stars, planets and test sources into the instance queue, the sky
// into the background grid. The satellites of the same boundaries are dispatched by the caller.
void SatelliteSim::PhotoState::addBatch(SatelliteSim &sim, const std::vector<double> &tb)
{
    const size_t n = tb.size() - 1;
    const photo::Instrument &I = cur();
    std::vector<Basis> B(n + 1);
    for (size_t j = 0; j <= n; ++j) B[j] = basisAt(tb[j]);
    const double tMid = 0.5 * (tb[0] + tb[n]), total = tb[n] - tb[0];
    const ObsFrame fm = obsFrameAt(obsU, obsR, tMid);
    const Basis Bm = basisAt(tMid);
    const double f = focalPx();
    const double halfDiag = std::hypot(0.5 * tw + std::abs(winDx) / bin, 0.5 * th + std::abs(winDy) / bin);
    const double cosCull = std::cos(std::min(std::atan(halfDiag / f) + 0.5 * kRadP, 87.0 * kRadP));
    const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(obsR, satphot::kEarthRadiusM), 2.0)));
    const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
    const int nb = bands();
    auto source = [&](const glm::dvec3 &e, const double rate0[3]) {
        if (glm::dot(e, B[0].z) < cosCull && glm::dot(e, B[n].z) < cosCull) return;
        if (glm::dot(e, fm.ez) < sinLimb) return; // under the horizon (no terrain in phase 1)
        const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, e, 0.0, kExt));
        const double rate[3] = {rate0[0] * tr, rate0[1] * tr, rate0[2] * tr};
        emit(B, tb, e, rate);
    };
    if (wantStars)
        for (size_t i = 0; i < starEci.size(); ++i)
        {
            const double r[3] = {starRate[i][0], starRate[i][1], starRate[i][2]};
            source(starEci[i], r);
        }
    if (wantPlanets && sim.showPlanets)
        for (int p = 0; p < kPlanetCount; ++p)
        {
            const PlanetState &ps = sim.planetStates[p];
            const double len = glm::length(ps.geoEci);
            const glm::dvec3 e = len > 0.0 ? ps.geoEci / len : glm::dvec3(ps.eciDir);
            const double v = planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg, sim.planetView[p].sinRingB);
            double r[3] = {0, 0, 0};
            for (int b = 0; b < nb; ++b)
                r[b] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, v, 0.85), b);
            source(e, r);
        }
    for (const TestSrc &ts : tests)
    {
        double r[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b)
            r[b] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, ts.mag, ts.bv), b);
        source(raDecDir(ts.ra, ts.dec), r);
    }

    // The sky: starSkyLum per grid direction (10^(-0.4 B), B in mag/arcsec^2) -> electrons per pixel. A pixel's solid
    // angle on a flat sensor falls as cos^3 of the field angle.
    if (wantSky)
    {
        double sky0[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b) sky0[b] = I.skyElectronsPerPxSec(0.0, b, bin);
        const bool over = !std::isnan(skyMagOverride);
        const double lumOver = over ? std::pow(10.0, -0.4 * skyMagOverride) : 0.0;
        for (int gy = 0; gy <= kBgGy; ++gy)
            for (int gx = 0; gx <= kBgGx; ++gx)
            {
                const double xi = ((double)gx / kBgGx * tw - centreX()) / f;
                const double eta = -((double)gy / kBgGy * th - centreY()) / f;
                const double cos3 = std::pow(1.0 + xi * xi + eta * eta, -1.5);
                double lum = lumOver;
                if (!over)
                {
                    const glm::dvec3 d = glm::normalize(Bm.z + Bm.x * xi + Bm.y * eta);
                    const glm::dvec3 enu(glm::dot(d, fm.ex), glm::dot(d, fm.ey), glm::dot(d, fm.ez));
                    double bearing = std::atan2(enu.x, enu.y);
                    if (bearing < 0.0) bearing += 2.0 * kPiP;
                    lum = (double)sim.starSkyLum((float)bearing, (float)std::max(enu.z, 0.0));
                }
                float *dst = &bgPending[((size_t)gy * (kBgGx + 1) + gx) * 3];
                for (int b = 0; b < nb; ++b) dst[b] += (float)(sky0[b] * lum * cos3 * total);
                if (gx == kBgGx / 2 && gy == kBgGy / 2)
                {
                    for (int b = 0; b < nb; ++b) bgCenter[b] += sky0[b] * lum * cos3 * total;
                    skyMagCenter = lum > 0.0 ? -2.5 * std::log10(lum) : 99.0;
                }
            }
        bgDirty = true;
    }
    accS += total;
}

// The satellites of a batch: one dispatch of the sensor pass per boundary, read back two frames later.
void SatelliteSim::PhotoState::dispatchSats(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx,
                                            const SatOrbitPC &livePc, const std::vector<double> &tb)
{
    const uint32_t nSlots = (uint32_t)tb.size();
    const uint32_t groups = (sim.poolIdx0() + sim.kPoolGpu + 63u) / 64u;
    if (!satPipe || groups == 0u || nSlots == 0u || nSlots > kSensorSlots) return;
    GpuSatStatsParams sp[kSensorSlots]{};
    GpuSensorParams gp[kSensorSlots]{};
    SatOrbitPC pcs[kSensorSlots]{};
    const double epochT0 = (double)sim.orbitEpochDay * 86400.0 + sim.orbitEpochSec;
    const double kEpoch = sim.kesslerEpoch();
    const double f = focalPx();
    const double halfDiag = std::hypot(0.5 * tw + std::abs(winDx) / bin, 0.5 * th + std::abs(winDy) / bin);
    // The cull cone: the field plus what the fastest satellite crosses in one sub-step (2 deg/s), so a streak that
    // enters during a sub-step has both of its ends.
    double maxDt = 0.0;
    for (size_t j = 0; j + 1 < tb.size(); ++j) maxDt = std::max(maxDt, tb[j + 1] - tb[j]);
    const double cosCull = std::cos(std::min(std::atan(halfDiag / f) + (0.5 + 2.0 * maxDt) * kRadP, 85.0 * kRadP));
    const float minFlare = (float)(0.008 * std::pow(10.0, -0.4 * (satMagLimit - 6.0)));
    for (uint32_t s = 0; s < nSlots; ++s)
    {
        const double t = tb[s];
        const ObsFrame fr = obsFrameAt(obsU, obsR, t);
        const Basis b = basisAt(t);
        const glm::dvec3 sunD = glm::normalize(sunDirEciAt(t));
        const glm::dvec3 moonP = moonGeoEciAt(t);
        const glm::dvec3 moonD = glm::length(moonP) > 1.0 ? glm::normalize(moonP) : glm::dvec3(1.0, 0.0, 0.0);
        const double dT = t - epochT0;
        const float dTHi = (float)dT;
        const float dTLo = (float)(dT - (double)dTHi);
        const double lockWin = (double)livePc.reflectorLockWindowS;
        const double winFrac = lockWin > 0.0 ? std::fmod(std::fmod(t / lockWin, 1.0) + 1.0, 1.0) : 0.0;
        SatOrbitPC &pc = pcs[s];
        pc = livePc;
        pc.enuX = glm::vec4(glm::vec3(fr.ex), 0.0f);
        pc.enuY = glm::vec4(glm::vec3(fr.ey), 0.0f);
        pc.enuZ = glm::vec4(glm::vec3(fr.ez), 0.0f);
        pc.sunDirECI = glm::vec3(sunD);
        pc.deltaT = dTHi;
        pc.obsECI = glm::vec3(fr.obsEci);
        pc.padMask0 = s;
        pc.gmstNow = (float)earthRotationAngle(t);
        pc.windowFrac = (float)winFrac;
        sp[s].moonDirECI_light = glm::vec4(glm::vec3(moonD), 0.0f);
        sp[s].skyTerms = glm::vec4(extinction ? sim.extinctionCoeff : 0.0f, 0.0f, 0.0f, dTLo);
        sp[s].meta = glm::ivec4((int32_t)std::clamp(std::floor(t - kEpoch), -2147483000.0, 2147483000.0), 0, 0, 0);
        gp[s].axX = glm::vec4(glm::vec3(b.x), 0.0f);
        gp[s].axY = glm::vec4(glm::vec3(b.y), 0.0f);
        gp[s].axZ = glm::vec4(glm::vec3(b.z), 0.0f);
        gp[s].misc = glm::vec4((float)cosCull, minFlare, 0.0f, 0.0f);
    }
    vkCmdUpdateBuffer(cmd, satParamsBuf, 0, sizeof(GpuSatStatsParams) * nSlots, sp);
    vkCmdUpdateBuffer(cmd, satSensorBuf, 0, sizeof(GpuSensorParams) * nSlots, gp);
    vkCmdFillBuffer(cmd, satOutBuf, 0, kSensorOutHeader, 0u);
    VkBufferMemoryBarrier bmb[3] = {};
    const VkBuffer bufs[3] = {satParamsBuf, satSensorBuf, satOutBuf};
    for (int i = 0; i < 3; ++i)
    {
        bmb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bmb[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        bmb[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        bmb[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].buffer = bufs[i];
        bmb[i].size = VK_WHOLE_SIZE;
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 3, bmb, 0, nullptr);
    const VkDescriptorSet sets[2] = {sim.orbitDescSet, satDescSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satLayout, 0, 2, sets, 0, nullptr);
    for (uint32_t s = 0; s < nSlots; ++s)
    {
        vkCmdPushConstants(cmd, satLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC), &pcs[s]);
        vkCmdDispatch(cmd, groups, 1, 1);
    }
    VkBufferMemoryBarrier ob = bmb[2];
    ob.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    ob.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &ob, 0, nullptr);
    VkBufferCopy region{0, 0, kSensorOutHeader + (VkDeviceSize)nSlots * kSensorCap * sizeof(GpuSensorRec)};
    vkCmdCopyBuffer(cmd, satOutBuf, ctx.readbackBuffer(rbSat), 1, &region);

    Batch &d = dispatched[ctx.frameSlot];
    d.valid = true;
    d.serial = serial;
    d.tb = tb;
    d.f = f;
    d.cx = centreX();
    d.cy = centreY();
    ++batchesInFlight;
}

// The satellite records of the frame this slot held last: pair each satellite at boundary j with itself at j + 1
// into one swept segment carrying the mean of the two physical fluxes x the sub-step's time.
void SatelliteSim::PhotoState::collectSats(SatelliteSim &sim, VulkanContext &ctx)
{
    (void)sim;
    Batch &d = dispatched[ctx.frameSlot];
    if (!d.valid) return;
    d.valid = false;
    if (d.serial != serial || !rbSatMap) return; // a batch of an exposure since restarted
    --batchesInFlight;
    const photo::Instrument &I = cur();
    const int nb = bands();
    const uint32_t *counts = static_cast<const uint32_t *>(rbSatMap);
    const GpuSensorRec *recs = reinterpret_cast<const GpuSensorRec *>(static_cast<const uint8_t *>(rbSatMap) + kSensorOutHeader);
    double magOff[3] = {0, 0, 0}; // a solar spectrum's band magnitude minus V
    for (int b = 0; b < nb; ++b) magOff[b] = photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, photo::kSolarBV);
    std::vector<GpuSensorRec> prev, curv;
    auto loadSlot = [&](uint32_t s, std::vector<GpuSensorRec> &out) {
        const uint32_t c = counts[s];
        if (c > kSensorCap) satOverflow += c - kSensorCap;
        const uint32_t k = std::min(c, kSensorCap);
        satRecords += k;
        out.assign(recs + (size_t)s * kSensorCap, recs + (size_t)s * kSensorCap + k);
        std::sort(out.begin(), out.end(), [](const GpuSensorRec &a, const GpuSensorRec &b) { return a.satIdx < b.satIdx; });
    };
    loadSlot(0, prev);
    for (size_t j = 0; j + 1 < d.tb.size(); ++j)
    {
        loadSlot((uint32_t)(j + 1), curv);
        const double dt = d.tb[j + 1] - d.tb[j];
        size_t a = 0;
        for (const GpuSensorRec &r1 : curv)
        {
            while (a < prev.size() && prev[a].satIdx < r1.satIdx) ++a;
            if (a >= prev.size()) break;
            if (prev[a].satIdx != r1.satIdx) continue;
            const GpuSensorRec &r0 = prev[a];
            const double x0 = d.cx + d.f * r0.xi, y0 = d.cy - d.f * r0.eta;
            const double x1 = d.cx + d.f * r1.xi, y1 = d.cy - d.f * r1.eta;
            const double flare = 0.5 * ((double)r0.flare + (double)r1.flare);
            const double vmag = 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008);
            double e[3] = {0, 0, 0};
            for (int b = 0; b < nb; ++b) e[b] = I.pointElectronsPerSec(vmag + magOff[b], b) * dt;
            const size_t before = queue.size();
            pushInst(x0, y0, x1, y1, e);
            satSegments += queue.size() - before;
            double u0, u1;
            if (clipSeg(x0, y0, x1, y1, (double)tw, (double)th, u0, u1) && u1 > u0)
            {
                SatTruth &t = truth[r1.satIdx];
                const double tin = (d.tb[j] - t0) + u0 * dt, tout = (d.tb[j] - t0) + u1 * dt;
                const double xin = x0 + (x1 - x0) * u0, yin = y0 + (y1 - y0) * u0;
                const double xout = x0 + (x1 - x0) * u1, yout = y0 + (y1 - y0) * u1;
                if (t.segs == 0 || tin < t.tIn)
                {
                    t.tIn = tin;
                    t.x0 = xin;
                    t.y0 = yin;
                }
                if (t.segs == 0 || tout > t.tOut)
                {
                    t.tOut = tout;
                    t.x1 = xout;
                    t.y1 = yout;
                }
                const double din = (u1 - u0) * dt;
                t.idx = r1.satIdx;
                t.constIdx = r1.constIdx;
                for (int b = 0; b < nb; ++b) t.e[b] += e[b] * (u1 - u0);
                t.flareDt += flare * din;
                t.omegaDt += 0.5 * ((double)r0.omega + (double)r1.omega) * din;
                t.rangeDt += 0.5 * ((double)r0.rangeM + (double)r1.rangeM) * din;
                t.dtIn += din;
                t.sinEl = r1.sinEl;
                ++t.segs;
            }
        }
        prev.swap(curv);
    }
}

// The compute path's bins: which of this frame's instances can touch each 32-px tile. Writes the slot's staging
// (starts per tile, then the references) and returns how many instances were taken (fewer than asked when the
// reference list is full: the rest wait a frame).
uint32_t SatelliteSim::PhotoState::binTiles(const GpuSensorInst *src, uint32_t maxN)
{
    const int tx = (int)((imgW + kTilePx - 1) / kTilePx), ty = (int)((imgH + kTilePx - 1) / kTilePx);
    const uint32_t nT = (uint32_t)(tx * ty);
    const float T = (float)kTilePx, half = 0.5f * T * 1.41421357f;
    tileCount.assign((size_t)nT + 1, 0u);
    refTmp.clear();
    uint32_t taken = 0;
    for (; taken < maxN; ++taken)
    {
        const GpuSensorInst &g = src[taken];
        const float sigma = std::max(g.flux.w, 0.05f), R = 4.0f * sigma + 1.5f;
        const glm::vec2 p0(g.seg.x, g.seg.y), p1(g.seg.z, g.seg.w);
        const float minx = std::min(p0.x, p1.x) - R, maxx = std::max(p0.x, p1.x) + R;
        const float miny = std::min(p0.y, p1.y) - R, maxy = std::max(p0.y, p1.y) + R;
        if (!(maxx >= 0.0f && maxy >= 0.0f && minx < (float)imgW && miny < (float)imgH)) continue; // off the target (or NaN)
        const auto tileOf = [T](float v, int n) { return (int)std::floor(std::clamp(v / T, 0.0f, (float)(n - 1))); };
        const int ax = tileOf(minx, tx), bx = tileOf(maxx, tx);
        const int ay = tileOf(miny, ty), by = tileOf(maxy, ty);
        const glm::vec2 d = p1 - p0;
        const float L2 = glm::dot(d, d);
        const bool sweep = L2 > 1e-6f && (bx > ax + 1 || by > ay + 1);
        const size_t before = refTmp.size();
        for (int y = ay; y <= by; ++y)
            for (int x = ax; x <= bx; ++x)
            {
                if (sweep)
                {
                    // The quad's farthest corner is R sqrt(2) from the segment: a tile farther than that plus its
                    // own half diagonal cannot hold a pixel of it.
                    const glm::vec2 c((x + 0.5f) * T, (y + 0.5f) * T);
                    const float t = std::clamp(glm::dot(c - p0, d) / L2, 0.0f, 1.0f);
                    if (glm::length(c - (p0 + d * t)) > R * 1.41421357f + half) continue;
                }
                refTmp.emplace_back((uint32_t)(y * tx + x), taken);
            }
        if (refTmp.size() > kRefCap)
        {
            refTmp.resize(before);
            break;
        }
    }
    for (const auto &tr : refTmp) ++tileCount[tr.first + 1];
    for (uint32_t i = 0; i < nT; ++i) tileCount[i + 1] += tileCount[i];
    uint32_t *out = static_cast<uint32_t *>(refMap);
    std::memcpy(out, tileCount.data(), ((size_t)nT + 1) * sizeof(uint32_t));
    uint32_t *refs = out + nT + 1;
    for (const auto &tr : refTmp) refs[tileCount[tr.first]++] = tr.second; // tileCount is spent as the cursors
    refCount = (uint32_t)refTmp.size();
    return taken;
}

void SatelliteSim::PhotoState::draw(VkCommandBuffer cmd, VulkanContext &ctx)
{
    const size_t pending = queue.size() - queueHead;
    if (!clearPending && !bgDirty && pending == 0) return;
    if (gpuCompute)
    {
        // ── Without float32 blending: one compute pass gathers this frame's instances and background per pixel ──
        if (!accPipe || !refMap || !instMap || !bgMap) return;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (clearPending)
        {
            ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue zero{};
            vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            clearPending = false;
        }
        uint32_t nInst = 0;
        if (pending > 0)
        {
            nInst = binTiles(queue.data() + queueHead, (uint32_t)std::min<size_t>(pending, kInstCap));
            std::memcpy(instMap, queue.data() + queueHead, (size_t)nInst * sizeof(GpuSensorInst));
            queueHead += nInst;
            if (queueHead == queue.size())
            {
                queue.clear();
                queueHead = 0;
            }
        }
        const bool bgNow = bgDirty;
        if (bgNow)
        {
            glm::vec4 *g = static_cast<glm::vec4 *>(bgMap);
            for (size_t i = 0; i < (size_t)(kBgGx + 1) * (kBgGy + 1); ++i)
                g[i] = glm::vec4(bgPending[i * 3], bgPending[i * 3 + 1], bgPending[i * 3 + 2], 0.0f);
            std::fill(bgPending.begin(), bgPending.end(), 0.0f);
            bgDirty = false;
        }
        if (nInst > 0 || bgNow)
        {
            const uint32_t tx = (imgW + kTilePx - 1) / kTilePx, ty = (imgH + kTilePx - 1) / kTilePx;
            if (nInst > 0)
            {
                VkBufferCopy ci{0, 0, (VkDeviceSize)nInst * sizeof(GpuSensorInst)};
                vkCmdCopyBuffer(cmd, instBuf, instDev, 1, &ci);
                VkBufferCopy cr{0, 0, ((VkDeviceSize)tx * ty + 1 + refCount) * sizeof(uint32_t)};
                vkCmdCopyBuffer(cmd, refBuf, refDev, 1, &cr);
            }
            if (bgNow)
            {
                VkBufferCopy cb{0, 0, (VkDeviceSize)(kBgGx + 1) * (kBgGy + 1) * sizeof(glm::vec4)};
                vkCmdCopyBuffer(cmd, bgBuf, bgDev, 1, &cb);
            }
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            SensorAccumPC pc{};
            pc.dims[0] = (int32_t)imgW;
            pc.dims[1] = (int32_t)imgH;
            pc.dims[2] = (int32_t)tx;
            pc.dims[3] = (int32_t)(tx * ty + 1);
            pc.grid[0] = kBgGx;
            pc.grid[1] = kBgGy;
            pc.grid[2] = bgNow ? 1 : 0;
            pc.grid[3] = nInst > 0 ? 1 : 0;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, accPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, accLayout, 0, 1, &accDescSet, 0, nullptr);
            vkCmdPushConstants(cmd, accLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (imgW + 7) / 8, (imgH + 7) / 8, 1);
        }
        // ... -> the view's sampled read in this frame's main pass.
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ++drawSerial;
        return;
    }
    if (clearPending)
    {
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue zero{};
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        clearPending = false;
        ctx.imageBarrier(cmd, img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
    else
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const uint32_t nInst = (uint32_t)std::min<size_t>(pending, kInstCap);
    if (nInst > 0 && instMap)
    {
        std::memcpy(instMap, queue.data() + queueHead, (size_t)nInst * sizeof(GpuSensorInst));
        queueHead += nInst;
        if (queueHead == queue.size())
        {
            queue.clear();
            queueHead = 0;
        }
    }
    uint32_t bgVerts = 0;
    if (bgDirty && bgMap)
    {
        GpuSensorInst *v = static_cast<GpuSensorInst *>(bgMap);
        auto vert = [&](int gx, int gy) {
            const float *e = &bgPending[((size_t)gy * (kBgGx + 1) + gx) * 3];
            GpuSensorInst g;
            g.seg = glm::vec4((float)gx / kBgGx * 2.0f - 1.0f, (float)gy / kBgGy * 2.0f - 1.0f, 0.0f, 1.0f);
            g.flux = glm::vec4(e[0], e[1], e[2], 0.0f);
            return g;
        };
        for (int gy = 0; gy < kBgGy; ++gy)
            for (int gx = 0; gx < kBgGx; ++gx)
            {
                v[bgVerts++] = vert(gx, gy);
                v[bgVerts++] = vert(gx + 1, gy);
                v[bgVerts++] = vert(gx + 1, gy + 1);
                v[bgVerts++] = vert(gx, gy);
                v[bgVerts++] = vert(gx + 1, gy + 1);
                v[bgVerts++] = vert(gx, gy + 1);
            }
        std::fill(bgPending.begin(), bgPending.end(), 0.0f);
        bgDirty = false;
    }

    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = rp;
    rbi.framebuffer = fb;
    rbi.renderArea = {{0, 0}, {imgW, imgH}};
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0, 0, (float)imgW, (float)imgH, 0, 1};
    VkRect2D sc{{0, 0}, {imgW, imgH}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    VkDeviceSize off = 0;
    if (bgVerts > 0 && bgPipe)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bgPipe);
        vkCmdBindVertexBuffers(cmd, 0, 1, &bgBuf, &off);
        vkCmdDraw(cmd, bgVerts, 1, 0, 0);
    }
    if (nInst > 0 && splatPipe)
    {
        SensorSplatPC pc{glm::vec4((float)imgW, (float)imgH, 0.0f, 0.0f)};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, splatPipe);
        vkCmdPushConstants(cmd, splatLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
        vkCmdBindVertexBuffers(cmd, 0, 1, &instBuf, &off);
        vkCmdDraw(cmd, 6, nInst, 0, 0);
    }
    vkCmdEndRenderPass(cmd);
    // ... -> the view's sampled read in this frame's main pass.
    ctx.imageBarrier(cmd, img, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ++drawSerial;
}

// ── Per frame (recordCompute, outside any render pass) ────────────────────────────────────────────────────────────
void SatelliteSim::recordPhoto(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc)
{
    if (!photo_ || !photo_->img) return;
    PhotoState &P = *photo_;
    P.collectSats(*this, ctx);
    if (P.exposing)
    {
        ++P.framesUsed;
        // Hold new sub-steps back while the instance queue is deep (it drains kInstCap per frame).
        const bool room = (P.queue.size() - P.queueHead) < kInstCap / 2;
        std::vector<double> tb;
        if (P.live)
        {
            const double tNow = std::min((double)simDayJ2000 * 86400.0 + simSecInDay, P.tEnd);
            if (room && tNow > P.tLast + 1e-6)
            {
                const int n = std::clamp((int)std::ceil((tNow - P.tLast) / std::max(P.subStepS, 1e-4)), 1, (int)kSensorSlots - 1);
                for (int j = 0; j <= n; ++j) tb.push_back(P.tLast + (tNow - P.tLast) * (double)j / n);
                P.tLast = tNow;
                if (tNow >= P.tEnd - 1e-9) P.nextSub = P.nSub;
            }
        }
        else if (room && P.nextSub < P.nSub)
        {
            const int n = std::min((int)kSensorSlots - 1, P.nSub - P.nextSub);
            for (int j = 0; j <= n; ++j) tb.push_back(std::min(P.t0 + (double)(P.nextSub + j) * P.subStepS, P.tEnd));
            P.nextSub += n;
        }
        if (tb.size() >= 2)
        {
            P.addBatch(*this, tb);
            if (P.wantSats && activeSatCount > 0) P.dispatchSats(*this, cmd, ctx, livePc, tb);
        }
        if (P.nextSub >= P.nSub && P.batchesInFlight == 0 && P.queue.size() == P.queueHead && !P.bgDirty && tb.empty())
        {
            P.exposing = false;
            P.done = true;
            P.wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - P.wallStart).count();
        }
    }
    P.draw(cmd, ctx);
}

// The viewfinder: the stretched target, letterboxed over the frame (recordDraw's last draw, under the UI).
void SatelliteSim::recordPhotoView(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!photo_ || !photo_->viewOn || !photo_->img || !photo_->viewPipe || ctx.photoActive ||
        photo_->viewPipeRp != ctx.renderPass)
        return;
    PhotoState &P = *photo_;
    const float W = (float)ctx.swapExtent.width, H = (float)ctx.swapExtent.height;
    const float k = std::min(W / (float)P.imgW, H / (float)P.imgH);
    const float w = std::floor(P.imgW * k), h = std::floor(P.imgH * k);
    const float x0 = std::floor(0.5f * (W - w)), y0 = std::floor(0.5f * (H - h));
    SensorViewPC pc{};
    pc.rect = glm::vec4(x0, y0, x0 + w, y0 + h);
    pc.black = glm::vec4(P.black[0], P.black[1], P.black[2], (float)P.bands());
    for (int b = 0; b < 3; ++b) pc.scale[b] = 1.0f / std::max(P.white[b] - P.black[b], 1e-12f);
    pc.scale.a = P.beta;
    pc.tex = glm::vec4((float)P.imgW, (float)P.imgH, (float)P.imgW / w, (float)P.imgH / h);
    VkViewport vp{0, 0, W, H, 0, 1};
    VkRect2D sc{{0, 0}, ctx.swapExtent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewLayout, 0, 1, &P.viewDescSet, 0, nullptr);
    vkCmdPushConstants(cmd, P.viewLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void SatelliteSim::destroyPhoto(VkDevice device)
{
    if (!photo_) return;
    photo_->destroyAll(device, ctx_);
    photo_.reset();
}

// ── Levels and state ──────────────────────────────────────────────────────────────────────────────────────────────
// Black = each band's median (the sky sits at black), white = black + 4 x (the 99.9th percentile - black), at least
// 200 x sqrt(black) (200 sigma of the sky's shot noise): one saturated glint does not set the range. From the CPU
// copy (readTarget first).
void SatelliteSim::PhotoState::autoLevels()
{
    if (!cpuPx) return;
    const size_t n = (size_t)imgW * imgH;
    const size_t step = std::max<size_t>(1, n / 400000);
    std::vector<float> s;
    for (int b = 0; b < bands(); ++b)
    {
        s.clear();
        for (size_t i = 0; i < n; i += step) s.push_back(cpuPx[i * 4 + (size_t)b]);
        if (s.empty()) continue;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        const float med = s[s.size() / 2];
        const size_t hi = std::min(s.size() - 1, (size_t)((double)s.size() * 0.999));
        std::nth_element(s.begin(), s.begin() + hi, s.end());
        const float p = s[hi];
        black[b] = med;
        white[b] = med + std::max({4.0f * (p - med), 200.0f * std::sqrt(std::max(med, 1.0f)), 1e-6f});
    }
    if (bands() == 1)
    {
        black[1] = black[2] = black[0];
        white[1] = white[2] = white[0];
    }
}

nlohmann::json SatelliteSim::PhotoState::stateJson(SatelliteSim &sim) const
{
    (void)sim;
    const photo::Instrument &I = cur();
    static const char *kTrack[4] = {"fixed", "altaz", "equatorial", "sat"};
    nlohmann::json j;
    nlohmann::json bn = nlohmann::json::array();
    for (int b = 0; b < bands(); ++b)
        bn.push_back({{"name", I.bands[(size_t)b].name}, {"qe", I.bands[(size_t)b].qe},
                      {"zero_photons_m2_s", I.bands[(size_t)b].zeroPhotons},
                      {"e_per_s_mag0", I.pointElectronsPerSec(0.0, b)},
                      {"sky_e_per_px_s_mag0", I.skyElectronsPerPxSec(0.0, b, bin)}});
    j["instrument"] = {{"id", I.id}, {"name", I.name}, {"aperture_mm", I.apertureMm}, {"obstruction", I.obstruction},
                       {"focal_mm", I.focalMm}, {"throughput", I.throughput}, {"area_m2", I.effectiveAreaM2()},
                       {"sensor_px", {I.widthPx, I.heightPx}}, {"pixel_um", I.pixelUm}, {"bands", bn},
                       {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}};
    j["target"] = {{"width", tw}, {"height", th}, {"mode", mode == 1 ? "binned" : "window"}, {"bin", bin},
                   {"window_dx", winDx}, {"window_dy", winDy}, {"scale_arcsec_px", I.plateScaleArcsec(bin)},
                   {"field_deg", {I.fieldDeg(tw, bin), I.fieldDeg(th, bin)}}, {"focal_px", focalPx()},
                   {"sigma_px", sigmaPx}, {"format", "R32G32B32A32_SFLOAT"}, {"blend_supported", blendOk}, {"storage_supported", storageOk},
                   {"accum", (forceCompute || (formatChecked && !blendOk)) ? "compute" : "blend"},
                   {"centre_px", {centreX(), centreY()}}};
    if (pointRaDec) j["pointing"] = {{"ra", ra}, {"dec", dec}, {"roll", roll}};
    else j["pointing"] = {{"az", az}, {"alt", alt}, {"roll", roll}};
    j["tracking"] = kTrack[std::clamp(tracking, 0, 3)];
    j["track_sat"] = trackSat;
    j["exposure_s"] = exposureS;
    j["substep_s"] = subStepS;
    j["seeing_arcsec"] = seeing;
    j["extinction"] = extinction;
    j["sky_override_mag"] = std::isnan(skyMagOverride) ? nlohmann::json(nullptr) : nlohmann::json(skyMagOverride);
    j["sources"] = {{"stars", wantStars}, {"planets", wantPlanets}, {"sats", wantSats}, {"sky", wantSky}, {"test", tests.size()}};
    j["view"] = viewOn;
    j["stretch"] = {{"black", {black[0], black[1], black[2]}}, {"white", {white[0], white[1], white[2]}}, {"beta", beta}, {"auto", autoStretch}};
    j["exposing"] = exposing;
    j["done"] = done;
    j["live"] = live;
    j["accumulated_s"] = accS;
    j["substeps"] = {nextSub, nSub};
    j["wall_ms"] = wallMs;
    j["frames"] = framesUsed;
    j["counts"] = {{"star_instances", starInstances}, {"sat_segments", satSegments}, {"sat_records", satRecords},
                   {"sat_overflow", satOverflow}, {"sats_in_frame", truth.size()}};
    j["background_expected_e"] = {bgCenter[0], bgCenter[1], bgCenter[2]};
    j["sky_mag_centre"] = skyMagCenter;
    if (!loadNote.empty()) j["note"] = loadNote;
    return j;
}

// ── Harness: sensor <state|list|use|point|set|star|expose|stats|sats|dump|png|stretch|view|clear|off> ─────────────
harness::Status SatelliteSim::harnessSensor(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    if (!photo_) photo_ = std::make_shared<PhotoState>();
    PhotoState &P = *photo_;
    P.load(*this);
    if (!ctx_) return fail("sensor: no Vulkan context");
    VulkanContext &ctx = *ctx_;
    const std::string sub = c.pos.empty() ? std::string("state") : lowerP(c.pos[0]);
    auto needTarget = [&]() -> bool {
        P.ensureGpu(*this, ctx);
        return P.img != VK_NULL_HANDLE;
    };
    const char *kNoBlend = "sensor: this device has neither additive blending nor storage-image support on R32G32B32A32_SFLOAT";

    if (sub == "state")
    {
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "list")
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const photo::Instrument &I : P.instruments)
            arr.push_back({{"id", I.id}, {"name", I.name}, {"scale_arcsec_px", I.plateScaleArcsec()},
                           {"field_deg", {I.fieldDeg(I.widthPx), I.fieldDeg(I.heightPx)}}, {"area_m2", I.effectiveAreaM2()},
                           {"f_ratio", I.focalRatio()}, {"sensor_px", {I.widthPx, I.heightPx}}, {"bands", I.bands.size()},
                           {"mount", photo::mountName(I.mount)}, {"sub_exposure_s", I.subExposureS}});
        r["instruments"] = arr;
        if (!P.loadNote.empty()) r["note"] = P.loadNote;
        return Status::Done;
    }
    if (P.exposing && a.frame == 0 && sub != "expose" && sub != "view" && sub != "stretch")
        return fail("sensor: an exposure is running (sensor expose wait=1 waits for it)");

    if (sub == "use")
    {
        if (c.pos.size() >= 2)
        {
            const std::string id = lowerP(c.pos[1]);
            int found = -1;
            for (size_t i = 0; i < P.instruments.size(); ++i)
                if (lowerP(P.instruments[i].id) == id) found = (int)i;
            if (found < 0) return fail("sensor use: no instrument \"" + id + "\" (sensor list)");
            if (found != P.inst)
            {
                P.inst = found;
                P.bin = 1;
                P.winDx = P.winDy = 0.0;
                P.exposureS = P.cur().subExposureS;
                P.tracking = P.cur().mount == photo::Mount::Fixed ? 0 : (P.cur().mount == photo::Mount::AltAz ? 1 : 2);
            }
        }
        if (c.has("mode"))
        {
            const std::string m = lowerP(c.str("mode"));
            if (m != "window" && m != "binned") return fail("sensor use: mode=window|binned");
            P.mode = m == "binned" ? 1 : 0;
            P.bin = 1;
        }
        if (c.has("bin")) P.bin = std::clamp((int)c.num("bin", 1), 1, 64), P.mode = 1;
        if (c.has("dx")) P.winDx = c.num("dx", 0.0);
        if (c.has("dy")) P.winDy = c.num("dy", 0.0);
        P.sizeTarget();
        if (!needTarget()) return fail(kNoBlend);
        P.clearPending = true;
        P.viewOn = true;
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "point")
    {
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        if (c.has("sat"))
        {
            // Where satellite <sat> will be `lead` seconds from now: a streak through the centre mid-exposure.
            int idx = -1;
            if (lowerP(c.str("sat")) == "best")
            {
                // The brightest roster satellite above 30 deg in the last exposure's truth list.
                double best = 0.0;
                for (const auto &kv : P.truth)
                {
                    const PhotoState::SatTruth &t = kv.second;
                    const double fl = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
                    if (t.idx < activeSatCount && t.sinEl > 0.5f && fl > best) best = fl, idx = (int)t.idx;
                }
                if (idx < 0) return fail("sensor point: sat=best found no satellite above 30 deg in the last exposure");
            }
            else
                idx = (int)c.num("sat", -1);
            if (idx < 0 || (uint32_t)idx >= activeSatCount) return fail("sensor point: sat out of range");
            r["sat"] = idx;
            const double t = tNow + c.num("lead", 0.0);
            const glm::dvec3 u = glm::normalize(glm::dvec3(obsDir));
            const ObsFrame f = obsFrameAt(u, followActive ? followRadiusM : (double)obsEyeRadiusM(), t);
            const glm::dvec3 d = glm::normalize(satOrbitStateAt(orbitElemsOf(satOrbits[(size_t)idx]), t).posEci - f.obsEci);
            P.pointRaDec = true;
            P.dec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            P.ra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
            r["alt"] = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
        }
        else if (c.has("ra") || c.has("dec"))
        {
            P.pointRaDec = true;
            P.ra = c.num("ra", P.ra);
            P.dec = std::clamp(c.num("dec", P.dec), -90.0, 90.0);
        }
        else if (c.has("az") || c.has("alt"))
        {
            P.pointRaDec = false;
            P.az = c.num("az", P.az);
            P.alt = std::clamp(c.num("alt", P.alt), -90.0, 90.0);
        }
        if (c.has("roll")) P.roll = c.num("roll", 0.0);
        // The pointing both ways, now.
        {
            const glm::dvec3 u = glm::normalize(glm::dvec3(obsDir));
            const ObsFrame f = obsFrameAt(u, followActive ? followRadiusM : (double)obsEyeRadiusM(), tNow);
            glm::dvec3 d;
            if (P.pointRaDec) d = raDecDir(P.ra, P.dec);
            else
            {
                const double az = P.az * kRadP, h = P.alt * kRadP;
                d = f.ex * (std::sin(az) * std::cos(h)) + f.ey * (std::cos(az) * std::cos(h)) + f.ez * std::sin(h);
            }
            r["ra"] = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
            r["dec"] = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            r["az"] = std::fmod(std::atan2(glm::dot(d, f.ex), glm::dot(d, f.ey)) / kRadP + 360.0, 360.0);
            if (!r.contains("alt") || !c.has("lead")) r["alt_now"] = std::asin(std::clamp(glm::dot(d, f.ez), -1.0, 1.0)) / kRadP;
        }
        r["roll"] = P.roll;
        return Status::Done;
    }
    if (sub == "set")
    {
        if (c.has("track"))
        {
            const std::string t = lowerP(c.str("track"));
            if (t == "fixed") P.tracking = 0;
            else if (t == "altaz" || t == "alt-az") P.tracking = 1;
            else if (t == "equatorial" || t == "eq" || t == "sidereal") P.tracking = 2;
            else if (t == "sat" || t == "satellite") P.tracking = 3;
            else return fail("sensor set: track=fixed|altaz|equatorial|sat");
        }
        if (c.has("sat")) P.trackSat = (int)c.num("sat", -1);
        if (P.tracking == 3 && (P.trackSat < 0 || (uint32_t)P.trackSat >= activeSatCount))
            return fail("sensor set: track=sat needs sat=<index> in the roster");
        if (c.has("t")) P.exposureS = std::clamp(c.num("t", 30.0), 1e-3, 86400.0);
        if (c.has("substep")) P.subStepS = std::clamp(c.num("substep", 0.5), 1e-3, 3600.0);
        if (c.has("seeing")) P.seeing = std::clamp(c.num("seeing", 2.0), 0.0, 60.0);
        if (c.has("accum"))
        {
            // auto = additive blending where the device has it, else compute; compute = the fallback path on any
            // device (its test). Everything on the GPU is rebuilt for the other path; the exposure is dropped.
            const std::string m = lowerP(c.str("accum"));
            if (m != "auto" && m != "compute") return fail("sensor set: accum=auto|compute");
            if (P.exposing) return fail("sensor set: accum cannot change during an exposure");
            const bool want = m == "compute";
            if (want != P.forceCompute)
            {
                P.forceCompute = want;
                if (P.gpuInit && P.gpuCompute != P.useCompute())
                {
                    ctx.drainFrames();
                    P.destroyAll(ctx.device, &ctx);
                    P.viewOn = false;
                    P.done = false;
                }
            }
        }
        if (c.has("extinction")) P.extinction = c.flag("extinction", true);
        if (c.has("sky"))
        {
            const std::string s = lowerP(c.str("sky"));
            P.skyMagOverride = (s == "model" || s == "auto") ? std::numeric_limits<double>::quiet_NaN() : c.num("sky", 21.8);
        }
        if (c.has("stars")) P.wantStars = c.flag("stars", true);
        if (c.has("planets")) P.wantPlanets = c.flag("planets", true);
        if (c.has("sats")) P.wantSats = c.flag("sats", true);
        if (c.has("bg")) P.wantSky = c.flag("bg", true);
        if (c.has("satlimit")) P.satMagLimit = c.num("satlimit", 20.0);
        P.sigmaPx = P.cur().psfSigmaPx(P.seeing, P.bands() == 3 ? 1 : 0, P.bin);
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "star")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "clear") P.tests.clear();
        else
        {
            const bool here = c.pos.size() >= 2 && lowerP(c.pos[1]) == "here";
            if (!c.has("mag") || (!here && (!c.has("ra") || !c.has("dec"))))
                return fail("sensor star: ra=<deg> dec=<deg> mag=<V> [bv=] | here mag=<V> [bv=] | clear");
            double sra = c.num("ra", 0.0), sdec = c.num("dec", 0.0);
            if (here)
            {
                // At the boresight, as it points now.
                glm::dvec3 d;
                if (P.pointRaDec) d = raDecDir(P.ra, P.dec);
                else
                {
                    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
                    const ObsFrame f = obsFrameAt(glm::normalize(glm::dvec3(obsDir)), followActive ? followRadiusM : (double)obsEyeRadiusM(), tNow);
                    const double az = P.az * kRadP, h = P.alt * kRadP;
                    d = f.ex * (std::sin(az) * std::cos(h)) + f.ey * (std::cos(az) * std::cos(h)) + f.ez * std::sin(h);
                }
                sra = std::fmod(std::atan2(d.y, d.x) / kRadP + 360.0, 360.0);
                sdec = std::asin(std::clamp(d.z, -1.0, 1.0)) / kRadP;
            }
            P.tests.push_back({sra, sdec, c.num("mag", 10.0), c.num("bv", 0.0)});
            r["ra"] = sra;
            r["dec"] = sdec;
        }
        r["test_sources"] = P.tests.size();
        return Status::Done;
    }
    if (sub == "expose")
    {
        if (a.frame == 0)
        {
            const bool waitOnly = P.exposing;
            if (!waitOnly)
            {
                if (c.has("t")) P.exposureS = std::clamp(c.num("t", 30.0), 1e-3, 86400.0);
                if (!needTarget()) return fail(kNoBlend);
                P.begin(*this, c.flag("live", false));
            }
            if (P.live && !c.flag("wait", false))
            {
                r["started"] = true;
                r["live"] = true;
                return Status::Done;
            }
        }
        if (P.exposing)
        {
            a.scratch["progress"] = "sub-step " + std::to_string(P.nextSub) + "/" + std::to_string(P.nSub) + ", " +
                                    std::to_string(P.queue.size() - P.queueHead) + " instances queued";
            return Status::Pending;
        }
        if (P.autoStretch && P.readTarget(ctx)) P.autoLevels();
        r["sensor"] = P.stateJson(*this);
        return Status::Done;
    }
    if (sub == "view")
    {
        const std::string v = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string("on");
        P.viewOn = !(v == "off" || v == "0");
        if (P.viewOn && !needTarget()) return fail(kNoBlend);
        r["view"] = P.viewOn;
        return Status::Done;
    }
    if (sub == "off")
    {
        P.viewOn = false;
        P.freeCpu(ctx.device);
        r["view"] = false;
        return Status::Done;
    }
    if (sub == "clear")
    {
        if (!needTarget()) return fail(kNoBlend);
        P.clearPending = true;
        P.done = false;
        P.truth.clear();
        P.accS = 0.0;
        P.bgCenter[0] = P.bgCenter[1] = P.bgCenter[2] = 0.0;
        return Status::Done;
    }
    if (sub == "stretch")
    {
        if (c.pos.size() >= 2 && lowerP(c.pos[1]) == "auto")
        {
            P.autoStretch = true;
            if (!P.exposing && P.readTarget(ctx)) P.autoLevels();
        }
        if (c.has("black") || c.has("white"))
        {
            P.autoStretch = false;
            const float b = (float)c.num("black", P.black[0]), w = (float)c.num("white", P.white[0]);
            for (int i = 0; i < 3; ++i) P.black[i] = b, P.white[i] = w;
        }
        if (c.has("beta")) P.beta = (float)std::clamp(c.num("beta", 50.0), 0.0, 1e6);
        r["stretch"] = {{"black", {P.black[0], P.black[1], P.black[2]}}, {"white", {P.white[0], P.white[1], P.white[2]}}, {"beta", P.beta}};
        return Status::Done;
    }
    if (sub == "sats")
    {
        // The truth list: every satellite streak that crossed the target, brightest first.
        std::vector<const PhotoState::SatTruth *> v;
        for (const auto &kv : P.truth) v.push_back(&kv.second);
        std::sort(v.begin(), v.end(), [](const PhotoState::SatTruth *x, const PhotoState::SatTruth *y) { return x->e[0] > y->e[0]; });
        const size_t n = std::min(v.size(), (size_t)std::max(1.0, c.num("n", 20.0)));
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < n; ++i)
        {
            const PhotoState::SatTruth &t = *v[i];
            const double flare = t.dtIn > 0.0 ? t.flareDt / t.dtIn : 0.0;
            arr.push_back({{"sat", t.idx}, {"constellation", t.constIdx < constellations.size() ? constellations[t.constIdx].name : std::string("?")},
                           {"x0", t.x0}, {"y0", t.y0}, {"x1", t.x1}, {"y1", t.y1}, {"t_in", t.tIn}, {"t_out", t.tOut},
                           {"electrons", {t.e[0], t.e[1], t.e[2]}}, {"mag_v", 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008)},
                           {"omega_arcsec_s", t.dtIn > 0.0 ? t.omegaDt / t.dtIn * kArcsecPerRadP : 0.0},
                           {"range_km", t.dtIn > 0.0 ? t.rangeDt / t.dtIn * 1e-3 : 0.0},
                           {"alt_deg", std::asin(std::clamp((double)t.sinEl, -1.0, 1.0)) / kRadP}, {"segments", t.segs}});
        }
        r["sats"] = arr;
        r["count"] = v.size();
        r["overflow"] = P.satOverflow;
        return Status::Done;
    }
    if (sub == "stats" || sub == "dump" || sub == "png")
    {
        if (!P.img) return fail("sensor " + sub + ": no exposure yet (sensor expose)");
        if (!P.readTarget(ctx)) return fail("sensor " + sub + ": could not read the target back");
        const float *px = P.cpuPx;
        const uint32_t W = P.imgW, H = P.imgH;
        const int nb = P.bands();
        const std::string dir = harnessRunner_ ? harnessRunner_->runDir() + "/captures/" : std::string();
        if (sub == "stats")
        {
            // The background: the median over a subsample (band 0 first), then the aperture at a pixel or RA/Dec.
            const size_t n = (size_t)W * H, step = std::max<size_t>(1, n / 1000000);
            nlohmann::json med = nlohmann::json::array(), tot = nlohmann::json::array(), mxj = nlohmann::json::array();
            double medv[3] = {0, 0, 0};
            std::vector<float> s;
            for (int b = 0; b < nb; ++b)
            {
                s.clear();
                double sum = 0.0;
                float mx = -1e30f;
                size_t mxi = 0;
                for (size_t i = 0; i < n; ++i)
                {
                    const float v = px[i * 4 + (size_t)b];
                    sum += v;
                    if (v > mx) mx = v, mxi = i;
                    if (i % step == 0) s.push_back(v);
                }
                std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
                medv[b] = s[s.size() / 2];
                med.push_back(medv[b]);
                tot.push_back(sum);
                mxj.push_back({{"e", mx}, {"x", mxi % W}, {"y", mxi / W}});
            }
            r["background_median_e"] = med;
            r["background_expected_e"] = {P.bgCenter[0], P.bgCenter[1], P.bgCenter[2]};
            r["total_e"] = tot;
            r["max"] = mxj;
            r["exposure_s"] = P.accS;
            r["sky_mag_centre"] = P.skyMagCenter;
            double ax = c.num("x", P.centreX()), ay = c.num("y", P.centreY());
            if (c.has("ra") && c.has("dec"))
            {
                if (!P.pixelOf(P.basisAt(P.t0), raDecDir(c.num("ra", 0.0), c.num("dec", 0.0)), ax, ay))
                    return fail("sensor stats: that RA/Dec is behind the sensor");
            }
            if (c.has("x") || c.has("ra") || c.has("r"))
            {
                const double rad = std::max(c.num("r", 4.0 * P.sigmaPx + 3.0), 0.5);
                const int x0 = std::max(0, (int)std::floor(ax - rad)), x1 = std::min((int)W - 1, (int)std::ceil(ax + rad));
                const int y0 = std::max(0, (int)std::floor(ay - rad)), y1 = std::min((int)H - 1, (int)std::ceil(ay + rad));
                double sum[3] = {0, 0, 0}, cxs = 0, cys = 0;
                size_t np = 0;
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                    {
                        const double dx = x + 0.5 - ax, dy = y + 0.5 - ay;
                        if (dx * dx + dy * dy > rad * rad) continue;
                        ++np;
                        for (int b = 0; b < nb; ++b) sum[b] += (double)px[((size_t)y * W + x) * 4 + (size_t)b] - medv[b];
                        const double v0 = (double)px[((size_t)y * W + x) * 4] - medv[0];
                        cxs += v0 * (x + 0.5);
                        cys += v0 * (y + 0.5);
                    }
                r["aperture"] = {{"x", ax}, {"y", ay}, {"r", rad}, {"pixels", np}, {"electrons", {sum[0], sum[1], sum[2]}},
                                 {"centroid", {sum[0] != 0.0 ? cxs / sum[0] : ax, sum[0] != 0.0 ? cys / sum[0] : ay}}};
            }
            return Status::Done;
        }
        if (dir.empty()) return fail("sensor " + sub + ": no run folder");
        std::string name = c.str("file", "sensor");
        for (char &ch : name)
            if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-')) ch = '_';
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (sub == "dump")
        {
            // The raw target: <name>.f32 = height x width x bands little-endian float32 electrons, row 0 at the top,
            // and <name>.sensor.json = the state (instrument, scale, pointing, exposure, truth counts).
            const std::string path = dir + name + ".f32";
            std::ofstream f(path, std::ios::binary);
            if (!f) return fail("sensor dump: cannot write " + path);
            std::vector<float> row((size_t)W * nb);
            for (uint32_t y = 0; y < H; ++y)
            {
                for (uint32_t x = 0; x < W; ++x)
                    for (int b = 0; b < nb; ++b) row[(size_t)x * nb + b] = px[((size_t)y * W + x) * 4 + (size_t)b];
                f.write(reinterpret_cast<const char *>(row.data()), (std::streamsize)(row.size() * sizeof(float)));
            }
            nlohmann::json side = P.stateJson(*this);
            side["schema"] = "sat-light-sim-sensor-dump/1";
            side["file"] = name + ".f32";
            side["width"] = W;
            side["height"] = H;
            side["bands"] = nb;
            side["dtype"] = "<f4";
            side["t0_j2000_s"] = P.t0;
            std::ofstream(dir + name + ".sensor.json") << side.dump(1);
            r["file"] = "captures/" + name + ".f32";
            r["sidecar"] = "captures/" + name + ".sensor.json";
            r["width"] = W;
            r["height"] = H;
            r["bands"] = nb;
            return Status::Done;
        }
        // png: the stretched view at the target's own resolution (the viewfinder's levels unless given).
        float bl[3], wh[3];
        for (int b = 0; b < 3; ++b) bl[b] = (float)c.num("black", P.black[b]), wh[b] = (float)c.num("white", P.white[b]);
        const double beta = c.num("beta", P.beta);
        std::vector<uint8_t> out((size_t)W * H * 3);
        for (size_t i = 0; i < (size_t)W * H; ++i)
            for (int ch = 0; ch < 3; ++ch)
            {
                const int b = nb == 3 ? ch : 0;
                const double v = ((double)px[i * 4 + (size_t)b] - bl[b]) / std::max((double)wh[b] - bl[b], 1e-12);
                out[i * 3 + (size_t)ch] = (uint8_t)std::lround(255.0 * asinhStretch(v, beta));
            }
        const std::string path = dir + name + ".png";
        stbi_write_png_compression_level = 4;
        if (!stbi_write_png(path.c_str(), (int)W, (int)H, 3, out.data(), (int)W * 3)) return fail("sensor png: cannot write " + path);
        r["file"] = "captures/" + name + ".png";
        r["width"] = W;
        r["height"] = H;
        r["stretch"] = {{"black", {bl[0], bl[1], bl[2]}}, {"white", {wh[0], wh[1], wh[2]}}, {"beta", beta}};
        return Status::Done;
    }
    return fail("sensor: state | list | use <id> [mode= bin= dx= dy=] | point [az= alt=|ra= dec=|sat= lead=] [roll=] | set ... | "
                "star ra= dec= mag= | expose [t=] [live=1] [wait=1] | stats [x= y=|ra= dec=] [r=] | sats [n=] | dump [file=] | "
                "png [file=] | stretch [auto] [black= white= beta=] | view on|off | clear | off");
}
