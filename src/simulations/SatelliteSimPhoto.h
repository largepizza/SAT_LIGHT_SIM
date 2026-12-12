// Photo mode's internal header (docs/subsystems/photo-mode.md): SatelliteSim::PhotoState and the small types its
// pipeline shares. Included only by the SatelliteSimPhoto*.cpp files (and by code that drives photo mode: a UI
// window, a source provider, a frame writer). SatelliteSim.h only forward-declares PhotoState.
//
//   SatelliteSimPhoto.cpp         the instrument table, the target's size, tracking, the exposure drivers, state
//   SatelliteSimPhotoSources.cpp  what produces splat instances: stars, planets, test sources, satellites
//   SatelliteSimPhotoDraw.cpp     the GPU objects, the splat / accumulate / view passes, the readback
//   SatelliteSimPhotoHarness.cpp  the harness command `sensor`
#pragma once

#include "../Harness.h"
#include "../Log.h"
#include "../VulkanContext.h"
#include "SatPhotometry.h"
#include "SatelliteSim.h"
#include "photo/Instrument.h"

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

namespace satphoto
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
inline ObsFrame obsFrameAt(const glm::dvec3 &obsDirEcef, double radiusM, double t)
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
inline glm::dvec3 raDecDir(double raDeg, double decDeg)
{
    const double a = raDeg * kRadP, d = decDeg * kRadP;
    return glm::dvec3(std::cos(d) * std::cos(a), std::cos(d) * std::sin(a), std::sin(d));
}
struct Basis
{
    glm::dvec3 x, y, z; // image right, image up, boresight (ECI)
};
inline std::string lowerP(std::string s)
{
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
inline double asinhStretch(double v, double beta)
{
    v = std::max(v, 0.0);
    if (beta > 0.0) v = std::asinh(beta * v) / std::asinh(beta);
    return std::clamp(v, 0.0, 1.0);
}
// The part [u0, u1] of the segment a -> b inside the rectangle [0, w] x [0, h] (Liang-Barsky). False = none.
inline bool clipSeg(double ax, double ay, double bx, double by, double w, double h, double &u0, double &u1)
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
} // namespace satphoto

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
    std::vector<satphoto::GpuSensorInst> queue;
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
    uint32_t binTiles(const satphoto::GpuSensorInst *src, uint32_t maxN);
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
    satphoto::Basis basisAt(double t) const;
    bool pixelOf(const satphoto::Basis &b, const glm::dvec3 &e, double &x, double &y) const;
    void begin(SatelliteSim &sim, bool liveRun);
    void addBatch(SatelliteSim &sim, const std::vector<double> &tb);
    void emit(const std::vector<satphoto::Basis> &B, const std::vector<double> &tb, const glm::dvec3 &e, const double rate[3]);
    void pushInst(double x0, double y0, double x1, double y1, const double e[3]);
    void collectSats(SatelliteSim &sim, VulkanContext &ctx);
    void dispatchSats(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc,
                      const std::vector<double> &tb);
    void draw(VkCommandBuffer cmd, VulkanContext &ctx);
    void autoLevels();
    nlohmann::json stateJson(SatelliteSim &sim) const;
};
