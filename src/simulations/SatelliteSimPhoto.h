// Photo mode's internal header (docs/subsystems/photo-mode.md): SatelliteSim::PhotoState and the small types its
// pipeline shares. Included only by the SatelliteSimPhoto*.cpp files (and by code that drives photo mode: a UI
// window, a source provider, a frame writer). SatelliteSim.h only forward-declares PhotoState.
//
//   SatelliteSimPhoto.cpp         the instrument table, the target's size, tracking, the exposure drivers, state
//   SatelliteSimPhotoSources.cpp  what produces splat instances: stars, planets, test sources, satellites
//   SatelliteSimPhotoDraw.cpp     the GPU objects, the splat / accumulate / view passes, the readback
//   SatelliteSimPhotoHarness.cpp  the harness command `sensor`
//   SatelliteSimPhotoPsf.cpp      the pupil PSF: its model, kernel textures, the tiers of an instance, `sensor psf`
#pragma once

#include <atomic>
#include "../Harness.h"
#include "../Log.h"
#include "../VulkanContext.h"
#include "SatPhotometry.h"
#include "SatelliteSim.h"
#include "photo/Instrument.h"
#include "photo/SkySpectrum.h"

namespace photo
{
class StarFill;
}

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace photo
{
struct PsfResult; // photo/PupilPsf.h
}

namespace satphoto
{
constexpr double kPiP = 3.14159265358979323846;
constexpr double kRadP = kPiP / 180.0;
constexpr double kArcsecPerRadP = 206264.80624709636;
constexpr uint32_t kSensorSlots = 16u;    // sub-step boundaries per frame (sat_orbit.comp STATS_SLOTS under SAT_SENSOR)
constexpr uint32_t kSensorCap = 65536u;   // satellite records per boundary (SENSOR_CAP): 37k lit in a 57-deg cone seen
constexpr uint32_t kMirrorBit = 0x80000000u; // SensorRec::satIdx: the satellite's image in the water (SENSOR_MIRROR)
constexpr uint32_t kInstCap = 262144u;    // splat instances drawn per frame
#ifdef __EMSCRIPTEN__
constexpr uint32_t kMaxSide = 3200u;      // a page has 4 GB in all, and an exposure holds its frame about five times over
#else
constexpr uint32_t kMaxSide = 4096u;      // the target's long side
#endif
constexpr int kBgGx = 32, kBgGy = 20;     // the background grid's cells
constexpr VkFormat kSensorFormat = VK_FORMAT_R32G32B32A32_SFLOAT; // never a half-float: a dark sky is ~1e-2 e-/px/s
// Photo mode's big images (the target, the image layers, the camera view, the scene render) at a lower residency priority
// than the 0.5 every other allocation has: over the video-memory budget the driver pages them out before the eye view's
// memory (VulkanContext.h pageableMemoryEnabled; issue_20261212_204114).
constexpr float kPhotoVramPriority = 0.25f;

struct GpuSensorInst
{
    glm::vec4 seg;  // p0.xy, p1.xy (target pixels)
    // rgb = electrons per band over the segment. a = how it is drawn (shaders/include/sensor_psf.glsl): > 0 a Gaussian
    // of that sigma (px); -1 the pupil PSF's core kernel; -2 its whole kernel to the wide edge; <= -16 its far wings
    // out to (-a - 16) px.
    glm::vec4 flux;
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
    glm::vec4 clip; // x = a clipped sample's electrons, y = 1: the texture's alpha is the clipped weight; z = 1: linked stretch
    // x = 1: the as-shot curve (sRGB display transfer, no asinh), 0: the asinh stretch; y = 1 / the levels' midtone gamma
    // (applied to the encoded value). satphoto::displayResolve (SatelliteSimPhotoExport.cpp) writes it.
    glm::vec4 curve{0.0f, 1.0f, 0.0f, 0.0f};
};
static_assert(sizeof(SensorViewPC) == 96, "SensorViewPC layout (sensor_view.frag)");
// The Sun's flare (SatelliteSimPhotoSunFlare.cpp): the model's parameters, eight vec4 in the order of SunFlareParams in
// shaders/include/sensor_sun_flare.glsl (sun, field, fan, fanC, ringC, scatter, ghost, fallE). sensor_sun_flare.vert /
// .frag take it as their push constants.
struct SunFlarePC
{
    glm::vec4 v[8];
};
static_assert(sizeof(SunFlarePC) == 128, "SunFlarePC layout (sensor_sun_flare.vert / .frag, include/sensor_sun_flare.glsl)");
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
// The display's "neutral sky" option (PhotoState::stretchNeutral, read by the camera's worker): each band's black at
// its own background instead of the sky keeping its colour (photo::colourLevels).
inline std::atomic<bool> &neutralSkyLevels()
{
    static std::atomic<bool> v{false};
    return v;
}
inline double asinhStretch(double v, double beta)
{
    v = std::max(v, 0.0);
    if (beta > 0.0) v = std::asinh(beta * v) / std::asinh(beta);
    return std::clamp(v, 0.0, 1.0);
}
// The display stretch of one pixel (sensor_view.frag's, for the PNGs): v = (e - black) / (white - black) per band, in
// place -> 0..1. Linked (an option, Lupton et al. 2004): one asinh factor from the mean of the three, the same for
// every band, and a pixel past white scaled down by its largest band, so hue and saturation are the linear data's.
// Unlinked (the default): each band its own curve, which compresses a bright pixel's colour.
inline void displayStretch(double v[3], double beta, bool linked)
{
    if (!linked)
    {
        for (int b = 0; b < 3; ++b) v[b] = asinhStretch(v[b], beta);
        return;
    }
    for (int b = 0; b < 3; ++b) v[b] = std::max(v[b], 0.0);
    const double I = (v[0] + v[1] + v[2]) / 3.0;
    double f = 1.0;
    if (beta > 0.0) f = I > 1e-9 ? std::asinh(beta * I) / (std::asinh(beta) * I) : beta / std::asinh(beta);
    double m = 0.0;
    for (int b = 0; b < 3; ++b) m = std::max(m, v[b] *= f);
    for (int b = 0; b < 3; ++b) v[b] = m > 1.0 ? v[b] / m : v[b];
}
// A clipped raw sample goes neutral (the photo-mode.md "Highlights"): the weight of "clipped" from the largest band's
// electrons against the clip level, 0 below 90 % of it, 1 at it (a converter's highlight desaturation, so the edge of
// a clipped area does not ring with colour).
inline double clipWeight(double maxE, double clipE)
{
    if (!(clipE > 0.0)) return 0.0;
    const double t = std::clamp((maxE / clipE - 0.9) / 0.1, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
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
// ════ The four seams ══════════════════════════════════════════════════════════════════════════════════════════════
// Each one's default is what photo mode did before it existed. The registries are process-wide (one PhotoState per
// app) and are free functions because SatelliteSim::PhotoState is a private name: code outside SatelliteSim reaches
// photo mode through these and never names PhotoState.
//
// PIXEL CONVENTION (every x / y below, the splat instances, the truth lists, `sensor stats`): target pixels,
// continuous, (0, 0) = the top-left CORNER of the top-left pixel, +x right, +y DOWN; pixel (i, j) covers
// [i, i + 1) x [j, j + 1), its centre is (i + 0.5, j + 0.5). Rasters are row-major with row 0 at the TOP.
// A FITS pixel (1-based, bottom-up) is (x + 0.5, height - y + 0.5).
// The sky is seen from inside: at roll 0 with equatorial tracking, celestial north is up and RA increases to the
// LEFT (image right = west). Roll is the position angle of image-up, north through east (photo::WcsParams::rollDeg).
// RA / Dec are in the sim's inertial frame, which is the star catalogue's (raDecDir: J2000).

// ── Seam 1: source providers ──────────────────────────────────────────────────────────────────────────────────────
// One batch of sub-steps: boundaries tb[0..n] (n <= 15) and what a provider needs to turn sources into light.
struct SourceBatch
{
    const std::vector<double> &tb; // the boundary times, sim time (J2000 s)
    const std::vector<Basis> &B;   // the sensor's axes at each boundary
    const photo::Instrument &inst;
    int bands = 1, bin = 1;
    double tMid = 0.0, total = 0.0;            // the batch's middle and its length (s)
    ObsFrame obsMid;                           // the observer at tMid
    Basis basisMid;
    uint32_t width = 0, height = 0;            // the target
    double focalPx = 1.0, centreX = 0.0, centreY = 0.0; // pixels per radian of tangent plane; the boresight's pixel
    // The field: a direction e can reach the target when it is within fieldRadiusRad (the half diagonal + 0.5 deg)
    // of the boresight at the first or the last boundary: dot(e, B.front().z) or dot(e, B.back().z) >= cosField.
    double fieldRadiusRad = 0.0, cosField = 1.0;
    double extinctionCoeff = 0.0;              // mag per air mass (0 = extinction off)
    // Electrons per second (band 0, above the atmosphere) below which a source is not worth drawing. 0 today
    // (PhotoState::sourceLimitRate): the built-in providers draw everything they have. A deep catalogue skips below it.
    double limitRate = 0.0;

    // Band conversion: electrons per second above the atmosphere of a point source of magnitude V and colour B-V.
    double rate(double vmag, double bv, int band) const
    {
        return inst.pointElectronsPerSec(photo::bandMagFromV(inst.bands[(size_t)band].name, vmag, bv), band);
    }
    bool inField(const glm::dvec3 &e) const { return glm::dot(e, B.front().z) >= cosField || glm::dot(e, B.back().z) >= cosField; }
    // A unit ECI direction -> target pixels through one boundary's axes. False behind the sensor.
    virtual bool pixelOf(const Basis &b, const glm::dvec3 &e, double &x, double &y) const = 0;
    // A point source fixed on the sky (unit ECI direction, electrons per second per band above the atmosphere): field
    // and horizon cull, extinction, then one splat or one swept segment per sub-step with the PSF in use.
    virtual void addPoint(const glm::dvec3 &dirEci, const double rate[3]) = 0;
    // One swept segment in target pixels carrying `electrons` per band (already at the sensor; a moving source).
    virtual void addSegment(double x0, double y0, double x1, double y1, const double electrons[3]) = 0;
    // A smooth image: a planar float32 raster (bands x h x w, row 0 at the top) in electrons per second per pixel,
    // covering the target's rectangle [x, x + w) x [y, y + h) (clipped to the target). The batch's time x the raster
    // is added to the exposure as it is: no PSF. It is uploaded as an image layer and added on the GPU (the
    // image-add pass, PhotoState::layerCreate / layerAdd), so the viewfinder, the read-outs and the frame hook agree.
    virtual void addImage(const float *ePerSec, int x, int y, int w, int h) = 0;

    SourceBatch(const std::vector<double> &t, const std::vector<Basis> &b, const photo::Instrument &i) : tb(t), B(b), inst(i) {}
    virtual ~SourceBatch() = default;
};

// Something that adds light to an exposure. Register one object; every hook has an empty default.
struct SourceProvider
{
    virtual ~SourceProvider() = default;
    virtual const char *name() const = 0;
    // Once per batch, on the CPU: call b.addPoint / addSegment / addImage.
    virtual void addBatch(SatelliteSim &sim, SourceBatch &b) { (void)sim, (void)b; }
    // Once per batch, after every addBatch: record GPU work for the boundaries (compute, outside any render pass).
    virtual void recordBatch(SatelliteSim &sim, const std::vector<double> &tb, VkCommandBuffer cmd, VulkanContext &ctx,
                             const SatOrbitPC &livePc) { (void)sim, (void)tb, (void)cmd, (void)ctx, (void)livePc; }
    // Every frame before new batches: take the results of the GPU work of earlier frames.
    virtual void collect(SatelliteSim &sim, VulkanContext &ctx) { (void)sim, (void)ctx; }
    // True while results are still in flight: the exposure does not finish.
    virtual bool pending(SatelliteSim &sim) const { (void)sim; return false; }
    // For the truth list of a finished frame: call add for every fixed source brighter than limitMagV (kind: 0 star,
    // 1 planet, 2 test source, 3+ a provider's own; index within the kind). Photo mode projects and clips them.
    using TruthAdd = std::function<void(int kind, int index, const glm::dvec3 &dirEci, double vmag, double bv)>;
    virtual void truthSources(SatelliteSim &sim, double limitMagV, const TruthAdd &add) { (void)sim, (void)limitMagV, (void)add; }
};
// The providers, called in this order each batch. The first four are built in (stars, planets, test sources,
// satellites: PhotoState::load puts them first); registerSourceProvider appends.
std::vector<std::shared_ptr<SourceProvider>> &sourceProviders();
void registerSourceProvider(std::shared_ptr<SourceProvider> p);

// ── Seam 2: the PSF ───────────────────────────────────────────────────────────────────────────────────────────────
// What a point source's light looks like on the sensor. PhotoState::refreshPsf() configures the model in use whenever
// the instrument, the binning or the seeing changes and caches sigmaPx() / reachPx(); pushInst writes the sigma into
// each instance (GpuSensorInst::flux.a), which is all sensor_splat reads today. Providers never see the model.
struct PsfModel
{
    virtual ~PsfModel() = default;
    virtual const char *name() const = 0;
    virtual void configure(const photo::Instrument &inst, double seeingFwhmArcsec, int band, int bin) = 0;
    virtual double sigmaPx() const = 0;                              // the Gaussian the splat pass draws
    virtual double reachPx() const { return 4.0 * sigmaPx() + 2.0; } // how far from its segment an instance puts light
    // Later tiers (none today). The pupil PSF: a core kernel for every source, a wide kernel + halo + spikes
    // (PsfResult::wide, ::wings) for a source whose electrons over the exposure pass wideFluxThreshold().
    virtual const photo::PsfResult *kernels() const { return nullptr; }
    virtual double wideFluxThreshold() const { return std::numeric_limits<double>::infinity(); }
    // The sensor's roll (PhotoState::roll, degrees): structures fixed to the tube (spider, struts, a mask) turn
    // under the sensor with it. refreshPsf() passes it before configure().
    virtual void setRoll(double deg) { (void)deg; }
    // Encircled energy: the fraction of a point source's electrons in the pixels whose centre is within radiusPx of
    // it, the same for every source of a frame whatever its brightness (an aperture correction is 1 / this).
    // band: the instrument's band index (-1 = the primary one); (fracX, fracY): where the source sits in its pixel
    // (0.5 = the centre). The default is the Gaussian's continuous integral.
    virtual double encircledEnergy(double radiusPx, int band = -1, double fracX = 0.5, double fracY = 0.5) const
    {
        (void)band, (void)fracX, (void)fracY;
        const double s = std::max(sigmaPx(), 1e-6);
        return 1.0 - std::exp(-0.5 * radiusPx * radiusPx / (s * s));
    }
};
// The phase-1 profile: Instrument::psfSigmaPx (seeing + diffraction + lens blur in quadrature).
struct GaussianPsf final : PsfModel
{
    double sigma = 1.0;
    const char *name() const override { return "gaussian"; }
    void configure(const photo::Instrument &inst, double seeingFwhmArcsec, int band, int bin) override
    {
        sigma = inst.psfSigmaPx(seeingFwhmArcsec, band, bin);
    }
    double sigmaPx() const override { return sigma; }
};
// The model in use (defaultPsfModel() until assigned). Assign another, then PhotoState::refreshPsf() (begin calls it).
std::shared_ptr<PsfModel> &psfModel();
// The pupil PSF (SatelliteSimPhotoPsf.cpp): kernels from photo::buildPsf, built on another thread per instrument,
// seeing, binning, mask and focus. PhotoState::setPsfModel("gaussian") puts the GaussianPsf back for an A/B.
std::shared_ptr<PsfModel> defaultPsfModel();

// ── Seam 3: frame complete ────────────────────────────────────────────────────────────────────────────────────────
struct TruthStreak // one satellite's path across the target
{
    uint32_t satIdx = 0, constIdx = 0;      // the roster index (the sim's id) and its constellation's
    std::string constellation;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // where it enters and leaves the target (pixels)
    double tIn = 0, tOut = 0;               // ... and when (s from the exposure's start)
    double electrons[3] = {0, 0, 0};        // expected inside the target, per band
    double magV = 99.0;                     // time-mean apparent V while inside
    double rateArcsecS = 0.0, rangeKm = 0.0, altDeg = 0.0;
    int segments = 0;
};
struct TruthStar // a fixed source inside the target
{
    int kind = 0, index = 0;                // SourceProvider::truthSources
    double raDeg = 0, decDeg = 0, magV = 0, bv = 0;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // pixels at the exposure's start and end (equal when tracked)
    double rate[3] = {0, 0, 0};             // electrons per second per band at the sensor (extinction at mid-exposure)
};
struct FramePointing
{
    double raDeg = 0, decDeg = 0; // the boresight
    double paDeg = 0;             // position angle of image-up, north through east (= roll when equatorial)
};
// A finished exposure. The pointers and vectors are valid during the hook's call only.
struct HeaderCard // one FITS card the exposure hands the camera: kind 0 string, 1 real, 2 bool, 3 integer
{
    std::string key;
    int kind = 0;
    std::string s;
    double v = 0.0;
    std::string comment;
};
struct ExposureFrame
{
    uint64_t serial = 0;                    // counts exposures
    int width = 0, height = 0, bands = 1;
    const float *electrons = nullptr;       // planar: plane b at b x width x height, row-major, row 0 at the top
    photo::Instrument instrument;
    int bin = 1;
    double plateScaleArcsec = 0.0, focalPx = 0.0;
    double boresightX = 0.0, boresightY = 0.0; // the boresight's pixel (CRPIX = (boresightX + 0.5, height - boresightY + 0.5))
    FramePointing start, mid, end;          // the tracking mode moves the boresight / rotates the field between them
    double rollDeg = 0.0;                   // as set (`sensor point roll=`)
    int tracking = 2, trackSat = -1;        // as run: 0 fixed, 1 alt-az, 2 equatorial, 3 satellite-rate
    double exposureS = 0.0;                 // accumulated
    double t0J2000S = 0.0;                  // sim time of the start, seconds from J2000 (UTC)
    bool live = false;
    double seeingArcsec = 0.0, sigmaPx = 0.0;
    bool extinction = true;
    double skyMagCentre = 99.0, skyElectronsCentre[3] = {0, 0, 0};
    glm::dvec3 observerDirEcef{0.0, 0.0, 1.0};
    double observerRadiusM = 0.0;
    std::vector<TruthStreak> streaks;       // every satellite that crossed the target, brightest first
    std::vector<TruthStar> stars;           // fixed sources inside the target brighter than starLimitMagV
    double starLimitMagV = 99.0;
    std::vector<HeaderCard> lightCards;     // the light sources on, the background, the limit (PhotoState::lightCards)
};
// Called once per finished exposure, from PhotoState::deliverFrame (never inside command recording): the harness
// `sensor expose` calls it when the exposure is done; a UI calls PhotoState::finishExposure. With no hook registered
// nothing is read back or built.
using FrameHook = std::function<void(const ExposureFrame &)>;
std::vector<FrameHook> &frameHooks();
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
    int windowBin = 1;            // (a video) the window's crop, the same field, at this binning
    double cropAspect = 0.0;       // > 0: the target cut to this width / height about its centre (a video's frame)
    bool pointRaDec = false;
    double az = 180.0, alt = 60.0, ra = 0.0, dec = 0.0, roll = 0.0;
    int tracking = 2;              // 0 fixed, 1 alt-az, 2 equatorial, 3 satellite-rate, 4 the Sun (its centre, its axis up)
    double sunOffX = 0.0, sunOffY = 0.0; // track=sun: the boresight off the centre, arcsec to the right / up in its frame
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
    double sigmaPx = 1.0, psfReachPx = 6.0; // from satphoto::psfModel() (refreshPsf)
    double sourceLimitRate = 0.0;           // SourceBatch::limitRate
    double truthStarLimitMagV = 99.0;       // ExposureFrame::stars
    // The sky's colour (photo/SkySpectrum.h; photo-mode.md "The sky's colour"): per starSkyLum term and band, the band's
    // factor against its zero-colour reference (V: 1); the Sun's per band (the scene render's white). Kept for the
    // instrument's bands and the observer's place (the city lamp mix); skyColourRefresh recomputes on a change.
    mutable double skyFac[5][3] = {{1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}};
    mutable double sunFac[3] = {1, 1, 1};
    mutable double skyLampLed = 0.0, skyLampCool = 0.0;
    mutable std::string skyFacKey;
    void skyColourRefresh(const SatelliteSim &sim) const;
    // The sky model in one direction per band: starSkyLum's V level with each term's colour, 10^(-0.4 m) against band
    // b's zero-colour reference (x skyElectronsPerPxSec(0, b) = electrons). A set sky (`sky=<mag>`) is that level in
    // every band (a zero-colour sky). Returns the V level (starSkyLum).
    double skyLumBands(const SatelliteSim &sim, double bearing, double mu, double out[3]) const;

    // ── A video's exposures (SatelliteSimPhotoVideo.cpp; photo-mode.md "Video") ──
    // While a video runs the exposures follow one another a second or so apart under one setup. What an exposure
    // builds for its field is then kept for the next one while it still holds: the star list (asked for over a wider
    // cone), the deep-sky objects' and the nebulae's rasters (added at their shifts, as over the batches of one long
    // exposure), the scene's layer (a fixed mount), the city's lights. begin() keeps the image layers (their owners release
    // what they drop) and no truth list is made. False: every exposure stands alone.
    bool videoRun = false;
    bool videoKeep(uint32_t gen) const { return videoRun && gen == layersGen; }

    // ── The exposure ──
    bool viewOn = false;
    // The viewfinder's box: the photo window's frame panel (x, y, w, h in UI pixels of a viewBoxScreen-sized UI),
    // set every frame by buildPhotoWindow; w <= 0 = the whole frame. Boxed, the eye view stays live around it.
    float viewBox[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float viewBoxScreen[2] = {0.0f, 0.0f};
    bool viewBoxed() const { return viewBox[2] > 0.0f && viewBox[3] > 0.0f && viewBoxScreen[0] > 0.0f && viewBoxScreen[1] > 0.0f; }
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
    // One asinh factor for the three bands (displayStretch, Lupton): off by default, because on the twilight frame of
    // issue_20261212_193019 it doubled the sky's chroma (38 -> 79) against each band's own curve.
    bool stretchLinked = false;
    // The setup black / white were made for (levelsKey: instrument, mode, binning, exposure time). A finished exposure
    // with the fixed stretch on another setup seeds them from its own sky (autoLevels; auto stays off): a deep-sky
    // frame's levels (black 32,480 e- after 60 s) left a 1 s frame black (issue 20261212_174412).
    std::string levelsSetup;
    std::string levelsKey() const;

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
    // PARKED (2026-12-12, issue_20261212_204114 follow-up): photo mode closed with nothing running gives its video
    // memory back (parkGpu: the target, the image layers, the eye-hold image). The last frame's electrons stay in the
    // CPU copy above (host memory, not VRAM); ensureGpu makes the target again and copies them in (done kept).
    bool parked = false, parkedDone = false;
    uint32_t parkedW = 0, parkedH = 0;
    void parkGpu(VulkanContext &ctx);
    // ── Image layers: the image-add pass (SatelliteSimPhotoSky.cpp; sensor_image.vert / .frag / .comp) ──
    // "Add this float32 image, in electrons per second, times a time, into the target." A layer is a GPU texture
    // (R32_SFLOAT with one band, else R32G32B32A32_SFLOAT) covering the target's rectangle [x, x + w) x [y, y + h);
    // one texel is one target pixel, nothing is filtered and no PSF is applied. layerAdd queues layer x seconds
    // for the next draw (additive blending, or sensor_image.comp on the compute path). Layers live until
    // layerRelease (freed once no frame in flight can use it) or the next exposure / clear (layersReset).
    // layerCreate / layerAdd / layerRelease may be called from SourceProvider::addBatch (inside command recording:
    // nothing waits for the GPU); layersReset may not.
    struct Layers;
    std::shared_ptr<Layers> layers;
    VulkanContext *vk = nullptr; // set by ensureGpu
    // ePerSec: planar bands x h x w, row 0 at the top (SourceBatch::addImage's raster). The rectangle is clipped
    // to the target. Returns the layer's id, or -1 (nothing inside the target, or no GPU target yet).
    int layerCreate(const float *ePerSec, int x, int y, int w, int h);
    // A smooth raster held at nodes s target pixels apart and blended bilinearly by the add (SatelliteSimPhotoSky.cpp):
    // nodes = planar bands x ny x nx in electrons per target pixel per second, node (i, j) at target pixel
    // (x + i s, y + j s); it covers [x, x + w) x [y, y + h). layerScaledSum = what it adds per second to its pixels [ox, ox + w) x [oy, oy + h).
    // phx, phy: node 0's place, in pixels from the layer's origin to its centre (0.5 = on the first pixel's centre;
    // the smooth wing's cells sit between pixels).
    int layerCreateScaled(const float *nodes, int nx, int ny, int x, int y, int w, int h, int s, double phx = 0.5, double phy = 0.5);
    static void layerScaledSum(const float *nodes, int nx, int ny, int ox, int oy, int w, int h, int s, int bands, double out[3],
                               double phx = 0.5, double phy = 0.5);
    int layerMake(const float *srcPlanes, int sw, int sh, int cx, int cy, int lw, int lh, int x, int y, int w, int h, int scale,
                  double phx = 0.5, double phy = 0.5);
    void layerAdd(int id, double seconds, int dx = 0, int dy = 0); // dx, dy: the rectangle shifted by whole pixels
    // The layer's sub-rectangle (sx, sy, w, h in its texels) added with its first texel at target pixel (dstX, dstY).
    void layerAddRect(int id, double seconds, int sx, int sy, int w, int h, int dstX, int dstY);
    void layerRelease(int id);
    void layersReset();                                          // every layer dropped; waits for the frames in flight
    uint32_t layersGen = 0;                                      // counts layersReset: a layer id kept from before one is void
    bool layersPrepare(VkCommandBuffer cmd, VulkanContext &ctx); // draw(): uploads; true = adds are queued
    void layersDraw(VkCommandBuffer cmd, VulkanContext &ctx);    // draw(): the queued adds (in the render pass when blending)
    void layersDestroy(VkDevice device);                         // destroyAll()

    // ── Sky content (SatelliteSimPhotoSky.cpp): the deep star tiles, the faint-star fill, the deep-sky objects ──
    // and the exposure's limiting magnitude. `sensor set stars=0` (wantStars) turns all of it off.
    struct Sky;
    std::shared_ptr<Sky> sky;
    bool wantDeepStars = true, wantFill = true, wantDso = true;
    // A star is skipped when its electrons over the exposure are under limitFraction x the 1-sigma noise (sky +
    // dark + read) inside its own footprint. skyStarCap bounds the list: past it the limit moves brighter.
    double limitFraction = 0.1;
    uint32_t skyStarCap = 2000000u;
    bool skyDrawOnce = true;    // a source static on the sensor is one splat per stepped exposure (off: per batch, the A/B)
    bool skyWholePath = true;   // a moving source of a stepped exposure: its whole path in as few segments as are straight
                                // to skyPathTolPx (off: one segment per batch or per sub-step, the A/B)
    double skyPathTolPx = 0.05; // straight and uniform to this, the sky provider's test
    double skyPathTrTol = 0.002; // ... and the transmission (extinction x the scene) at its ends within this fraction
    double skyPathSigFrac = 0.2; // ... or within this fraction of a pixel's 1-sigma noise over the trail's electrons per pixel
    bool deepOwnsStars = false; // this exposure's stars come from the tiles: the built-in HYG provider draws none
    // begin(): the limit (sourceLimitRate), then the exposure's star list and objects. With the scene wanted the
    // list waits (finish = false stops after the limit, the cut and the starlight table): the limit is then taken
    // again from the background the exposure really has (skyBg*, set by the scene hook when its render is in) and
    // the list is built by skyFinish, before the first batch at the latest.
    void skyBegin(SatelliteSim &sim, bool finish = false);
    void skyFinish(SatelliteSim &sim); // the deferred list, once (the scene hook when ready; addBatch otherwise)
    // The background over the field as the exposure has it, electrons / px / s per band: the lowest tenth of its
    // sky (the skip rule must hold in the darkest part) and the median (the 5-sigma limit that is reported).
    bool skyBgValid = false;
    double skyBgLow[3] = {0, 0, 0}, skyBgMedian[3] = {0, 0, 0}, skyBgSkyFraction = 1.0;
    // The noise of an exposure of T seconds inside a star's footprint and the limits it gives (photo-mode.md, "The
    // limit"): one calculation, used by skyBegin for the exposure and by limitPreview for one that would start now.
    struct SkyNoise
    {
        double nEffPx = 0.0;               // the footprint: 4 pi (sigma^2 + 1/12) pixels
        double skyLum = 0.0;               // the sky at the boresight, 10^(-0.4 mag/arcsec^2); 0 = no sky
        double skyRate[3] = {0, 0, 0};     // electrons / px / s at the boresight
        double noiseE[3] = {0, 0, 0};      // 1 sigma inside the footprint over the exposure
        double limitRate[3] = {0, 0, 0};   // limitFraction x that, electrons / s at the sensor
        double magNoise[3] = {99, 99, 99}; // that as a magnitude in the band, above the atmosphere at the boresight
        double mag5Sigma[3] = {99, 99, 99}; // the 5-sigma point-source limit by the same noise
        double transmission = 1.0;         // the atmosphere at the boresight
    };
    SkyNoise skyNoise(SatelliteSim &sim, const satphoto::Basis &Bm, const satphoto::ObsFrame &fm, double T) const;
    // The same for an exposure started now: the pointing and the observer as they are (basisNow), exposureS, the
    // PSF in use, the model sky (a scene render is not made for it). Nothing is loaded or drawn.
    SkyNoise limitPreview(SatelliteSim &sim) const;
    nlohmann::json skyJson() const;    // `sensor state` -> "sky"
    harness::Status harnessSky(SatelliteSim &sim, harness::Active &a); // `sensor sky ...`
    static void registerSkySources();  // the provider, after the built-in four
    // ── Nebula emission layers (SatelliteSimPhotoNebula.cpp; photo-mode.md "Nebula layers in exposures") ──
    // The calibrated layers of assets/dso/nebulae (and the all-sky H-alpha underlay) as smooth light: resampled onto the target per exposure
    // (photo::NebulaLayers), each line's Rayleighs to electrons through Instrument::lineElectronsPerPxSec, added
    // through the image layers. Nothing is opened until an exposure whose field holds a layer. `sensor set
    // nebulae=0|1` (wantNebulae); `sensor nebula` for the read-out and the cache.
    struct Nebula;
    std::shared_ptr<Nebula> nebula;
    bool wantNebulae = true;
    double nebulaFeather = 0.05;        // a layer's edge fades over this fraction of its shorter side (4 to 64 layer pixels)
    // The all-sky H-alpha underlay (the manifest's "underlay": Finkbeiner's composite on six cube faces) under the
    // layers, in absolute Rayleighs: the sky is not black between the showpieces, and a layer's edge fades into it
    // (its border-match surface comes off instead of background_R). `sensor nebula underlay=0|1`, `sensor set underlay=`.
    bool nebulaUnderlay = true;
    bool nebulaUnderlayNodes = true;
    double skyPixelSigma() const; // a pixel's 1-sigma noise over this exposure (sky + dark + read), the faintest band; 0 unknown // the underlay at nodes a quarter face pixel apart, blended by the add (off: full resolution)
    void nebulaBegin(SatelliteSim &sim); // begin(), before skyBegin: the layers this exposure's field touches
    // True when this exposure draws a layer for a dso_catalog.json object: the sky provider leaves its parametric
    // model out (M27, M97, the Helix).
    bool nebulaOwns(const std::string &catalogId) const;
    nlohmann::json nebulaJson() const;  // `sensor state` -> "nebulae"
    harness::Status harnessNebula(SatelliteSim &sim, harness::Active &a); // `sensor nebula ...`
    static void registerNebulaSources(); // the provider, after the sky's
    struct NebulaSource;
    // Another filter on a mono instrument (photo::Instrument::setFilter: B V R I L g r Ha OIII SII, "" = the
    // table's own). False + err: a colour sensor or an unknown name. Not during an exposure.
    bool setFilter(const std::string &name, std::string *err = nullptr);
    // The solar filter's density on every instrument (photo::Instrument::solarNd; 0 = off, 3.8 and 5 are the films sold).
    // False + err during an exposure. solarNdFrom: "nd5", "5", "on", "nd3.8", "none"; negative = not a filter.
    bool setSolar(double nd, std::string *err = nullptr);
    static double solarNdFrom(const std::string &name);
    bool framePending = false; // an exposure finished and its frame has not been handed to the hooks

    // ── The rendered scene in the exposure (SatelliteSimPhotoSceneHook.cpp; photo-mode.md "The scene in an exposure") ──
    // With wantScene (and wantSky, and no sky override) an exposure's smooth light is the scene render
    // (SatelliteSim::photoSceneBegin ...): the air, clouds, terrain, sea, city lights, aurora, the model background, the
    // Milky Way and the zodiacal light, added through image layers; the flat sensor_bg background is then not drawn.
    // The exposure waits for the render(s) before its first batch (scenePending). Plain toggles: wantScene,
    // sceneMilkyWay, sceneZodiacal, sceneOcclude (terrain blocks and clouds dim the point sources), sceneSplit (-1 auto,
    // 0 one render, 1 two: the ground's light and the sky's as separate layers), sceneSettleFrames, sceneMaxAgeS.
    bool wantScene = true, sceneMilkyWay = true, sceneZodiacal = true, sceneOcclude = true;
    int sceneSplit = -1;
    int sceneSettleFrames = 48;
    double sceneMaxAgeS = 120.0;     // a sequence's later subs take the last render again while it is this young (sim time)
    bool sceneReuseNext = false;     // set before startExposure by a sequence's later subs; taken by the next scenePoll
    struct SceneHook;
    std::shared_ptr<SceneHook> scene;
    bool sceneWanted() const { return wantScene && wantSky && std::isnan(skyMagOverride); }
    void sceneBegin(SatelliteSim &sim);                      // begin(): this exposure wants a render (or not)
    bool scenePending() const;                               // a render is awaited: no batch yet
    bool sceneReused() const;                                // this exposure's scene is the last one's render again
    double sceneAgeS(double t) const;                        // sim seconds from the kept render to t; 1e30 with none
    bool sceneOwnsSky() const;                               // the scene layers are this exposure's sky: no sensor_bg
    void scenePoll(SatelliteSim &sim, VulkanContext &ctx);   // per frame, outside command recording
    void sceneAddBatch(SatelliteSim &sim, const std::vector<double> &tb); // addBatch: the layers' adds
    // What the scene lets through toward a unit ECI direction at sim time t: 0 behind terrain or sea, the clouds'
    // transmittance elsewhere, 1 with no scene (or outside the render).
    double sceneTransmit(const glm::dvec3 &dirEci, double t) const;
    glm::dmat3 sceneMaskAt(double t) const;                                   // for sceneTransmitM: one per time
    double sceneTransmitM(const glm::dmat3 &mask, const glm::dvec3 &dirEci, int *cls = nullptr) const; // thread-safe
    // The render's water: is there any (medians: s2 its slope variance, h the eye's height over it, m); the clouds' transmittance in front of a water
    // pixel toward a direction, 0 where the render shows none.
    bool sceneHasWater(double &s2, double &h) const;
    // landE: the elevation of the land's skyline as that water sees it, rad (0 = none; water_land.comp).
    double sceneWater(const glm::dmat3 &mask, const glm::dvec3 &dirEci, double *landE = nullptr) const;
    bool sceneWaterLand = false;   // the last scene render ran water_land.comp: landE stands for the mask's terrain
    // ── Mirrored in the water (SatelliteSimPhotoMirror.cpp; photo-mode.md "Points mirrored in water") ──
    bool wantMirror = true;        // `sensor set mirror=0|1`
    double mirrorH = 0.0;          // the eye's height over that water (m)
    double mirrorS2 = 0.0;         // this batch: the water's slope variance, 0 = nothing to mirror
    double mirrorExtK = 0.0;       // the extinction coefficient of the batch
    uint64_t mirrorInst = 0;
    struct MirrorSource;
    void mirrorPrepare();          // addBatch / dispatchSats: mirrorS2
    void mirrorEmit(const satphoto::Basis &b0, const satphoto::Basis &b1, const satphoto::ObsFrame &fr, const glm::dmat3 &mask, const glm::dvec3 &p0,
                    const glm::dvec3 &p1, bool far, const double e[3], double dt, double extK, uint32_t seed,
                    double shore = -1.0); // >= 0: a city light, what land hides of it from the water already in e; the last water
                                          // before it, as a share of the way to it (1 = its flat mirror point is water)
    void mirrorSat(const satphoto::GpuSensorRec &r0, const satphoto::GpuSensorRec &r1, double ta, double tb, uint32_t j);
    void sceneCount(uint64_t occluded, uint64_t dimmed, uint64_t hazed) const; // add to sceneTransmit's counts
    // For the city lights (SatelliteSimPhotoCity.cpp): the render this exposure uses is being drawn now (its cityParams
    // hand the ground's glitter to the points); its radians per pixel (sat_sky.frag pixAngle; 0 = no render in the
    // exposure); and what its terrain lets through toward a light at an ENU direction and range: 1 when the farthest
    // surface of the 3 x 3 render pixels round it is past 0.92..1 of the range (soft), as the eye's sprite depth test.
    bool sceneRenderingForExposure() const;
    double sceneGroundPixAng() const;
    double sceneGroundVisible(const glm::dvec3 &enuDir, double rangeM, double *cloudT = nullptr) const;
    // ── City lights as points (SatelliteSimPhotoCity.cpp; photo-mode.md "City lights as points") ──
    // The eye's far city lights are point sprites (city_sprites.comp); an exposure draws the same lattice
    // (city_sprites_sensor.comp.spv) as point sources with the PSF, in electrons, where the scene render's ground glitter
    // hands them its light. Only with the scene in the exposure. `sensor set city=0|1` (wantCity).
    struct City;
    std::shared_ptr<City> city;
    bool wantCity = true;
    void cityBegin(SatelliteSim &sim);                    // begin(): this exposure wants the lights (or not)
    bool cityWanted(const SatelliteSim &sim) const;       // wantCity, the scene wanted, the city lights on, night
    void cityDestroy(VkDevice device, VulkanContext *ctx);
    nlohmann::json cityJson() const;                      // `sensor state` -> "city"
    static void registerCitySources();                    // the provider, after the nebulae's
    struct CitySource;
    nlohmann::json sceneJson() const;                        // `sensor state` -> "scene"
    // ── The starlight this exposure does not draw as stars (SatelliteSimPhotoStarlight.cpp; photo-mode.md "What an
    // exposure's light adds up to") ── The Milky Way's diffuse light = Gaia's counts (star_counts.bin) less the stars
    // the exposure draws, + the counts' tail + the dust-scattered light; the scene render then leaves the eye's
    // panorama out. sceneStarlightCounts = false (or no count table) is the panorama under the drawn stars, as before.
    struct Starlight;
    std::shared_ptr<Starlight> starlight;
    bool sceneStarlightCounts = true;
    // skyBegin: the table (null: none), whether stars are drawn at all, the list's cut in G, the per-band rate limit
    // and where the real tier ends (the fill begins).
    void starlightBuild(const photo::StarFill *fill, bool starsDrawn, double gCut, const double limitRate[3], double tierG);
    bool starlightReady() const;
    void starlightAt(const glm::dvec3 &dirEci, double u[3]) const; // u per band, above the atmosphere
    void starlightComps(const glm::dvec3 &dirEci, double diffuse[3], double *all = nullptr) const;
    // skyBegin, once the list is built: the drawn stars' electrons / s per band, every real-tier star's (drawn or not),
    // the real tier's V light in 10th-magnitude stars, over the list's field -> scene.starlight.field.
    void starlightAccount(double fieldDeg2, const double resolved[3], const double realAll[3], double realV10, size_t stars);
    nlohmann::json starlightJson() const;                          // `sensor state` -> scene.starlight
    // The FITS cards that record what light an exposure holds and its background and limit (SatelliteSimPhotoStarlight.cpp).
    std::vector<satphoto::HeaderCard> lightCards() const;
    double psfNoiseAreaPx() const; // the PSF core's noise-equivalent area (0: not built), for the reported limit
    // ── The eye's picture held over a scene render (SatelliteSimPhotoDraw.cpp) ──
    // A render takes the frame's camera and gains for its 48 frames. With sceneHoldEye (the photo mode window sets
    // it) and the viewfinder off, the frame before the render begins is copied before the UI (one frame's wait,
    // SatelliteSim::recordPhotoEyeHoldGrab) and recordPhotoView draws that copy, opaque, until the exposure no longer
    // waits for a render: the player sees the last picture of their own view, then the view again.
    bool sceneHoldEye = false;
    int sceneHoldTail = 0;   // frames the copy stays after the last render (the eye's clouds restart their history)
    int holdState = 0;       // 0 none, 1 this frame's picture is to be copied, 2 held
    int holdTailLeft = 0;
    VkImage holdImg = VK_NULL_HANDLE;
    VmaAllocation holdMem = VK_NULL_HANDLE;
    VkImageView holdView = VK_NULL_HANDLE;
    VkDescriptorPool holdPool = VK_NULL_HANDLE;
    VkDescriptorSet holdSet = VK_NULL_HANDLE;
    uint32_t holdW = 0, holdH = 0;
    VkFormat holdFormat = VK_FORMAT_UNDEFINED;
    bool eyeHoldRequest(VulkanContext &ctx); // scenePoll, before a render: true = wait this frame, its picture is copied
    void eyeHoldTick(bool pending);          // per frame after scenePoll: the copy is let go once nothing is awaited
    void destroyEyeHold(VkDevice device);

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
    // dt: the time the segment covers (0 = one sub-step); the pupil PSF's tier test piles a fixed source's
    // instances over the exposure with it.
    void pushInst(double x0, double y0, double x1, double y1, const double e[3], double dt = 0.0);
    void addImage(const float *ePerSec, int x, int y, int w, int h, double seconds);
    bool sourcesPending(SatelliteSim &sim) const;
    struct BatchImpl;   // SourceBatch over this state (SatelliteSimPhotoSources.cpp)
    struct StarSource;  // the built-in providers
    struct PlanetSource;
    struct CometSource;
    struct TestSource;
    struct SatSource;
    struct CollisionSource;
    struct SkySource;   // SatelliteSimPhotoSky.cpp
    static void registerBuiltinSources();
    static void registerMirrorSource(); // SatelliteSimPhotoMirror.cpp
    double mirrorCosCull(double tanHalfDiag) const;
    void refreshPsf();  // seam 2: the model in use -> sigmaPx, psfReachPx
    // ── The pupil PSF on the sensor (SatelliteSimPhotoPsf.cpp) ──
    struct PsfGpu;                      // the kernel textures, their descriptor set, the tier bookkeeping
    std::shared_ptr<PsfGpu> psfGpu;
    VulkanContext *psfCtx = nullptr;
    void ensurePsfGpu(VulkanContext &ctx);  // ensureGpu calls it first: the pipelines bind its set
    void destroyPsfGpu(VkDevice device);
    void uploadPsf(VulkanContext &ctx);
    void syncPsf(bool wait);            // a finished build -> textures, sigmaPx, psfReachPx (wait: block for it)
    void beginPsf(SatelliteSim &sim);   // an exposure starts: wait for the kernels, set the wings' floor, zero the counts
    void endPsfBatch();                 // once per frame: the wide tier's threshold against its budget
    float instReach(const satphoto::GpuSensorInst &g) const; // sensor_psf.glsl psfReach, for binTiles
    bool pushPsfInst(double x0, double y0, double x1, double y1, const double e[3], double dt);
    // Every source of the exposure is queued: the smooth wing the core tier's sources owe the frame, as one image
    // layer (recordPhoto calls it before it ends the exposure). True: a layer was queued by this call.
    bool psfWingFlush();
    // The PSF on smooth light. A provider calls this on its raster before layerCreate / addImage (the deep-sky
    // provider does, when psfSmoothLight): planar bands x h x w as layerCreate takes it, convolved in place per band
    // with the PSF's core kernel (sum 1: the raster's electrons are unchanged). (rx, ry, rw, rh): only that part of the
    // raster, with reflecting edges (boxes packed into one raster do not leak into each other). False: nothing done.
    // Bounded: pixels x taps <= 4e8 with the full kernel, else its two marginals (psfSmooth.separableError).
    bool psfConvolveImage(float *planes, int w, int h, int rx = 0, int ry = 0, int rw = -1, int rh = -1);
    bool psfSmoothLight = true; // `sensor psf smooth=0|1`: providers convolve their smooth rasters with the PSF
    struct PsfSmoothStats
    {
        int convolved = 0, skipped = 0, kernelPx = 0; // band rasters convolved / left alone (PSF under a pixel) this exposure
        bool separable = false;
        double centre = 0.0, separableError = 0.0, ms = 0.0;
    } psfSmooth;
    // PsfModel::encircledEnergy of the model in use (what `sensor psf ee=` and an aperture-correction read-out show).
    double psfEncircled(double radiusPx, int band = -1, double fracX = 0.5, double fracY = 0.5) const;
    VkDescriptorSetLayout psfSetLayout() const;
    VkDescriptorSet psfSet() const;
    nlohmann::json psfJson() const;
    harness::Status harnessPsf(SatelliteSim &sim, harness::Active &a); // `sensor psf ...`
    bool deliverFrame(SatelliteSim &sim, VulkanContext &ctx); // seam 3: the finished frame to frameHooks(), once
    void collectSats(SatelliteSim &sim, VulkanContext &ctx);
    void dispatchSats(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc,
                      const std::vector<double> &tb);
    void draw(VkCommandBuffer cmd, VulkanContext &ctx);
    void autoLevels();
    nlohmann::json stateJson(SatelliteSim &sim) const;

    // ── Seam 4: control ──────────────────────────────────────────────────────────────────────────────────────────
    // Everything the harness command `sensor` sets or starts, as plain calls (a UI window uses the same ones; the
    // command is a parser over them). None may be called inside command recording: several wait for the GPU. The
    // plain toggles are the fields themselves: wantStars / wantPlanets / wantSats / wantSky, extinction,
    // satMagLimit, skyMagOverride (NaN = the sky model), autoStretch. Read-outs: stateJson, truth, readTarget + cpuPx.
    static PhotoState &ensure(SatelliteSim &sim);  // sim.photo_, made and its instrument table loaded on first use
    int findInstrument(const std::string &idLower) const; // -1 = none
    void useInstrument(int index);                 // another instrument: bin 1, the window centred, its sub-exposure and mount
    void setMode(int m);                           // 0 window, 1 binned (the binning back to 1 = the smallest that fits)
    void setBin(int b);                            // 1-64; implies binned
    void setWindow(double dx, double dy);          // the window's centre from the sensor's, native pixels
    bool applyTarget(SatelliteSim &sim, VulkanContext &ctx); // after the four above: size + make the target, clear, view on
    void pointAtRaDec(double raDeg, double decDeg);
    void pointAtAzAlt(double azDeg, double altDeg);
    // Where satellite idx will be leadS from now (RA/Dec pointing); returns its altitude then (deg).
    double pointAtSat(SatelliteSim &sim, int idx, double leadS);
    int brightestSat(const SatelliteSim &sim) const; // of the last exposure's truth list, above 30 deg; -1 = none
    void setRoll(double deg);
    struct PointingNow
    {
        double ra, dec, az, alt; // deg
    };
    PointingNow pointingNow(SatelliteSim &sim) const; // the boresight both ways at the sim's time
    // The sensor's axes at the sim's time: the running exposure's while one runs, else what an exposure started now
    // would begin with (the pointing, the tracking mode's up, the roll; satellite-rate: towards its satellite).
    satphoto::Basis basisNow(SatelliteSim &sim) const;
    void setTracking(int mode);                    // 0 fixed, 1 alt-az, 2 equatorial, 3 satellite-rate (needs setTrackSat)
    void setTrackSat(int idx);
    bool trackingValid(const SatelliteSim &sim) const; // false: satellite-rate without a roster satellite
    void setExposure(double seconds);              // clamped kMinExposureS (1/32000 s) .. 86400
    void setSubStep(double seconds);               // clamped 1e-3 .. 3600
    void setSeeing(double fwhmArcsec);             // clamped 0 .. 60; in sigmaPx at the next refreshPsf() (startExposure calls it)
    bool setAccumCompute(VulkanContext &ctx, bool compute); // force the compute path; false during an exposure
    void addTestStar(double raDeg, double decDeg, double mag, double bv);
    void clearTestStars();
    bool startExposure(SatelliteSim &sim, VulkanContext &ctx, bool liveRun); // stepped or live; false: no float32 target
    // Ends the exposure in progress with what it has accumulated: no further sub-step starts, the frame completes
    // (done, then the hooks) once the queued light has landed. Nothing happens when no exposure runs.
    void stopExposure();
    void finishExposure(SatelliteSim &sim, VulkanContext &ctx); // once `done`: the frame hooks, then the auto levels
    bool setView(SatelliteSim &sim, VulkanContext &ctx, bool on); // the viewfinder
    void viewOff(VulkanContext &ctx);              // view off and the CPU copy freed
    bool clearExposure(SatelliteSim &sim, VulkanContext &ctx);
    void stretchAuto(VulkanContext &ctx);
    void liveLevels();                             // auto stretch while exposing: levels from the analytic sky so far (no read-back)
    bool liveLevelsWanted = false;                 // recordPhotoView calls liveLevels (the window's viewfinder, set per frame)
    void setStretch(float blackE, float whiteE);   // all bands; auto off
    void setBeta(double b);                        // the asinh stretch, clamped 0 .. 1e6
    // The PSF (SatelliteSimPhotoPsf.cpp). Each call records a setting; the kernels follow on another thread:
    // psfReady() polls (call it per UI frame), psfWait() and the start of an exposure block until they are in.
    bool setPsfModel(const std::string &name);     // "pupil" (the default) | "gaussian"; false: unknown
    void setPsfFocus(double defocusWavesRms);      // Zernike defocus, waves RMS at 550 nm, on top of the instrument's
    void setPsfFocusOffset(double micrometres);    // a focuser offset: adds um / (16 sqrt(3) N^2 x 0.55) waves RMS
    void setPsfMask(int kind, double rotationDeg = 0.0, double periodMm = 0.0); // -1 the instrument's, 0 none, 1 Bahtinov (period 0: focal / 150)
    void setPsfSpider(int vanes, double widthMm = 0.0, double rotationDeg = 0.0); // -1 the instrument's; width 0: its own, or aperture / 100
    void setPsfIris(int blades, double rotationDeg = 0.0); // -1 the instrument's, 0 a round stop
    void setPsfFloor(double sigmas);               // wings are drawn down to this many sigma of the frame's pixel noise (0.1)
    void setPsfBudget(double pixelTaps);           // what the wide tier and the far wings may each spend per exposure (6e8)
    bool psfReady();                               // configure + poll: true when the kernels match the settings
    void psfWait();                                // ... and block until they do
    // ── The light meter and auto exposure (SatelliteSimPhotoMeter.cpp; the interface is satphoto::meter() in
    // SatelliteSimPhotoMeter.h; photo-mode.md "The light meter and auto exposure") ──
    void meterPoll(SatelliteSim &sim, VulkanContext &ctx); // photoScenePoll, before scenePoll: readings, apply, the auto shutter
    bool meterPending() const;                             // a meter reading is wanted or rendering (the eye's picture is held)
    void meterApply(SatelliteSim &sim);                    // the reading's recommendation into exposureS and the ISO, now
    // Feed a 32x24 GPU Live View meter grid (electrons/targetPx/s, row-major) straight into satphoto::meter().
    void meterFeedLive(SatelliteSim &sim, const std::vector<float> &meanBand, const std::vector<float> &maxBand, int gw, int gh,
                       double rateAvg, double rateCentre, double rateHi, const double rateBands[3], double specularShare = 0.0,
                       double specularGuard = 0.0);
    harness::Status harnessMeter(SatelliteSim &sim, harness::Active &a); // `sensor meter ...`

    // ── Live Viewfinder (SatelliteSimPhotoLive.cpp): GPU-resident 30-60 fps preview & aperture/ISO metering ──
    struct Live;
    std::shared_ptr<Live> liveGpu;
    bool liveView = false;                                 // user toggle (`Live` pill / `sensor live on|off`)
    bool liveActive(const SatelliteSim &sim) const;        // true when live viewfinder should render this frame
    bool liveReady() const;                                // true once at least one live frame has been rendered
    bool liveNeedsSatSnap() const;                         // true when liveSatSnapBuf needs refresh by sat_orbit.comp
    void liveSet(SatelliteSim &sim, VulkanContext &ctx, bool on);
    void liveRecordSatSnap(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &orbitPc, bool satOrbitReuse);
    void liveRecord(SatelliteSim &sim, VkCommandBuffer cmd, VulkanContext &ctx);
    void livePoll(SatelliteSim &sim, VulkanContext &ctx);
    // Overrides SensorViewPC + descriptor set in recordPhotoView when displaying Live View. Returns true if Live View owns the display.
    bool liveViewOverride(const SatelliteSim &sim, satphoto::SensorViewPC &pc, VkDescriptorSet &viewSet, float boxX, float boxY,
                          float boxW, float boxH, float &outClipE) const;
    void livePark(VkDevice device, VulkanContext *ctx);
    void liveDestroy(VkDevice device, VulkanContext *ctx);
    nlohmann::json liveJson(bool grid = false) const;
    // ── The Sun in a frame (SatelliteSimPhotoSunFlare.cpp; photo-mode.md "The Sun in a frame") ──
    // The Sun's disc is the scene render's (sat_sky.frag SKY_SENSOR, in u). What the instrument's optics make of its
    // light outside the disc (an iris's sunstar, a spider's bands, scatter, a lens's ghosts) is one model,
    // shaders/include/sensor_sun_flare.glsl, compiled into Live View's flare pass and into the C++ below.
    bool sunFlare = true; // `sensor set sunflare=0|1`
    // The model's parameters for the instrument as it is set, in an image whose centre is the boresight. sunCam = the
    // Sun's direction in that image's axes (x right, y up, z forward); tanX / tanY = tan of its half field; pixAngle =
    // a pixel's angle on the axis; rotRad = the sensor's +x axis in that image, from its +x towards +y (down): 0 when
    // the image is the sensor's own. False = no flare (off, or the Sun behind the camera / too far outside the field).
    static glm::dvec3 sunApparentEnu(const SatelliteSim &sim); // the Sun's centre as the sensor draws it: refracted (the eye's table)
    bool sunFlareSetup(const SatelliteSim &sim, const glm::dvec3 &sunCam, double tanX, double tanY, double pixAngle, double rotRad,
                       satphoto::SunFlarePC &out) const;
    // A scene render (W x H x 4: rgb in u, a = sat_sky.frag's mask) gets the flare added to its rgb: the Sun's light is
    // measured from the disc the render drew (through the air, behind terrain, the Moon and the clouds), so a hidden
    // Sun adds nothing. V = ENU -> the render's camera axes (x right, y up, z back); sensorXEnu = the sensor's +x axis
    // in ENU. added (optional) = what was added, W x H x 3, so a kept render can take it out again.
    void sunFlareAddScene(const SatelliteSim &sim, float *rgba, uint32_t W, uint32_t H, const glm::dmat3 &V, double tanX, double tanY,
                          const glm::dvec3 &sensorXEnu, std::vector<float> *added = nullptr) const;
    std::string sunFlareKey() const; // what a kept render's flare depends on (the instrument, the stop, the roll, the switch)
    mutable nlohmann::json sunFlareLast; // the last scene render's flare, for `sensor state`
    // The lens's stop (photo::Instrument::setFNumber on the current instrument; 0 = wide open). Not during an exposure;
    // false + err on a telescope. The stars' rates and the PSF follow.
    bool setFNumber(double n, std::string *err = nullptr);
    // The shortest exposure (an electronic shutter's 1/32000 s): the sim clock (J2000 seconds, a double: 2.4e-7 s apart
    // in 2041) holds it to 0.8 %; nothing else in the exposure path has a floor.
    static constexpr double kMinExposureS = 1.0 / 32000.0;
};
