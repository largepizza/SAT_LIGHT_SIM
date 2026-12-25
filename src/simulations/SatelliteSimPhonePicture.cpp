// What a phone draws and how often (web/MOBILE.md "The picture"): the automatic resolution, the frame rate while nothing
// moves, the field of view of an upright screen. With phone mode off nothing here does anything.
#include "SatelliteSim.h"
#include "../Phone.h"
#include "../Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#ifdef __EMSCRIPTEN__
extern "C" double vkw_gpu_ms();
#endif

static double nowS()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void SatelliteSim::phoneDefaults()
{
    if (!phone::active())
        return;
    dynResEnabled = true;
    dynResTargetFps = 30.0f;
    dynResMinScale = 0.25f;
    fpsCapMode = FpsCapMode::Cap30;
    camera.fovYDeg = 60.0f; // the shorter side's
}

float SatelliteSim::phoneGpuMs() const
{
#ifdef __EMSCRIPTEN__
    if (gpuMsRawTotal <= 0.0f)
        return (float)vkw_gpu_ms();
#endif
    return gpuMsRawTotal;
}

// Steps of 5% of the screen. The median of 24 frames, so a tile that streams in or a hitch moves nothing. Down as soon as
// it is over 80% of the frame (the rest is the CPU's and the heat's), as far as the model says; up by one step when the
// step is predicted to fit, and when a step up had to be taken back within 20 s the next try waits twice as long (3 s to
// 2 min): a scene at the edge of two steps settles on the lower one. The images keep their size, so a step costs nothing
// and the temporal resolve carries the picture over it.
void SatelliteSim::updatePhoneResolution()
{
    PhoneRes &r = phoneRes_;
    const float ms = phoneGpuMs();
    if (!skyTaaWanted() || (debugDisableMask & 262144u) != 0u || ms <= 0.0f)
        return;
    if (r.n >= 0)
        r.ms[r.n % kPhoneResWindow] = ms;
    if (++r.n < kPhoneResWindow)
        return;
    float sorted[kPhoneResWindow];
    std::copy(std::begin(r.ms), std::end(r.ms), sorted);
    std::nth_element(sorted, sorted + kPhoneResWindow / 2, sorted + kPhoneResWindow);
    r.medianMs = dynResGpuMs = sorted[kPhoneResWindow / 2];

    const double now = nowS();
    const float budget = 0.8f * 1000.0f / std::clamp(dynResTargetFps, 20.0f, 240.0f);
    // The last resort, at the lowest scale and still over: the satellites' positions every second frame, as on Low.
    if (r.stagger ? r.medianMs < 0.6f * budget : r.medianMs > budget && renderScale <= dynResMinScale + 1e-3f)
        r.stagger = !r.stagger, r.n = -3;
    const float minS = std::clamp(dynResMinScale, 0.25f, kPhoneScaleMax), s = std::clamp(renderScale, minS, kPhoneScaleMax);
    const auto cost = [&](float to) { return r.medianMs * (0.35f + 0.65f * (to * to) / (s * s)); };
    float to = s;
    if (r.medianMs > budget && s > minS + 1e-3f)
    {
        do
            to -= 0.05f;
        while (to > minS + 1e-3f && cost(to) > budget);
        if (now - r.stepUpAt < 20.0)
            r.backOffS = std::min(r.backOffS * 2.0, 120.0);
        r.holdUntil = now + r.backOffS;
    }
    else if (s < kPhoneScaleMax - 1e-3f && now > r.holdUntil && cost(s + 0.05f) < 0.9f * budget)
    {
        to = s + 0.05f;
        if (now - r.stepUpAt > 60.0)
            r.backOffS = 3.0;
        r.stepUpAt = now;
        r.holdUntil = now + 3.0;
    }
    to = std::round(std::clamp(to, minS, kPhoneScaleMax) * 20.0f) / 20.0f;
    if (std::abs(to - renderScale) < 1e-3f)
        return;
    renderScale = to;
    r.n = -3; // (frames of the old size are still on their way)
    ++r.steps;
}

bool SatelliteSim::skyNoClouds() const { return phone::active() && cloudlessOn(); }

void SatelliteSim::ensurePhoneSky(VulkanContext &ctx)
{
    if (skyNc_ == skyNoClouds())
        return;
    skyNc_ = !skyNc_;
    ctx.drainFrames();
    vkDestroyPipeline(ctx.device, cloudMarchPipeline, nullptr);
    vkDestroyPipelineLayout(ctx.device, cloudMarchPipeLayout, nullptr);
    createCloudMarchPipeline(ctx);
    if (!skyTaaPipeline)
        return; // (a light tier: made when the full sky is, ensureFullSkyPipelines)
    destroySkyTaaResources(ctx.device);
    createSkyTaaResources(ctx);
}

bool SatelliteSim::phoneSkyApKeeps(const CloudMarchPC &cpc)
{
    if (!skyNc_)
        return false;
    uint64_t h = 14695981039346656037ull;
    const auto add = [&](const auto &v) {
        const auto *p = reinterpret_cast<const unsigned char *>(&v);
        for (size_t i = 0; i < sizeof(v); ++i)
            h = (h ^ p[i]) * 1099511628211ull;
    };
    add(cpc.skyView), add(cpc.fovYRad), add(cpc.aspect), add(cpc.obsEffH), add(camEyeDir);
    const glm::vec3 sun(cpc.sunDirENU);
    const bool keep = h == phoneApHash_ && phoneApAge_ < 7 && glm::length(sun - phoneApSun_) < 5e-4f; // (0.03 deg)
    phoneApHash_ = h;
    if (!keep)
        phoneApSun_ = sun;
    phoneApAge_ = keep ? phoneApAge_ + 1 : 0;
    return keep;
}

// The meter's copy is 64 x 36 texels of the frame's central 60%, before the UI. Ground whose own Sun is 6 degrees up or more
// is never black, nor, until the Sun is 7 degrees down, the sky from the air: where nine tenths of either is for 12 readings
// running, something has failed on this device. The ground alone: drawn without its relief; all of it: Potato's simple sky.
void SatelliteSim::phoneGroundCheck(const uint16_t *px)
{
    if (phoneGroundStep_ >= 2 || (debugDisableMask & 262144u) != 0u || followActive || photoSceneBusy() || !ctx_)
        return;
    if (phoneGroundWait_ > 0)
    {
        --phoneGroundWait_; // (frames drawn before the last step)
        return;
    }
    const glm::mat3 toEnu = glm::transpose(glm::mat3(camera.viewMatrix()));
    const glm::vec3 sun = glm::normalize(glm::vec3(sunDirENU));
    const float tanH = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    const float aspect = (float)ctx_->swapExtent.width / (float)std::max(1u, ctx_->swapExtent.height);
    const double R = 6371000.0, h = (double)std::max(obsTerrainH, obsHeightOffset) + 2.0;
    int lit = 0, black = 0, air = 0, airBlack = 0;
    const bool dayAir = h < 30000.0 && sun.z > -0.12f;
    for (uint32_t y = 0; y < kMeterH; ++y)
        for (uint32_t x = 0; x < kMeterW; ++x)
        {
            const float nx = (0.2f + 0.6f * (x + 0.5f) / kMeterW) * 2.0f - 1.0f, ny = (0.2f + 0.6f * (y + 0.5f) / kMeterH) * 2.0f - 1.0f;
            const glm::dvec3 d = glm::normalize(toEnu * glm::vec3(nx * tanH * aspect, -ny * tanH, -1.0f));
            const double b = (R + h) * d.z, disc = b * b - h * (2.0 * R + h);
            const uint16_t *p = px + 4 * (y * kMeterW + x);
            // (half floats under 1e-4 of white; a NaN counts too)
            const auto none = [](uint16_t v) { return (v & 0x8000u) != 0u || (v & 0x7FFFu) < 0x068Eu || (v & 0x7C00u) == 0x7C00u; };
            const bool dark = none(p[0]) && none(p[1]) && none(p[2]);
            if (b >= 0.0 || disc <= 0.0)
            {
                if (dayAir)
                    ++air, airBlack += dark;
                continue; // the sky
            }
            const double t = h * (2.0 * R + h) / (-b + std::sqrt(disc));
            const glm::dvec3 n = glm::normalize(glm::dvec3(0.0, 0.0, R + h) + t * d);
            if (glm::dot(n, glm::dvec3(sun)) < 0.1)
                continue;
            ++lit;
            black += dark;
        }
    if (++phoneGroundReads_ == 8) // one line for the log of a visit
    {
        char msg[200];
        std::snprintf(msg, sizeof(msg), "ground under the eye: %.1f m (graphics card), %.1f m (elevation map); black: %d of %d of the sky, %d of %d of the sunlit ground",
                      terrainFrameMapped ? terrainFrameMapped[1] : -1.0f, obsTerrainH, airBlack, air, black, lit);
        Log::line(msg);
    }
    static const bool off = [] { const char *e = std::getenv("SATLIGHTSIM_GROUND_CHECK"); return e && *e == '0'; }(); // (?earthtest=1 looks itself)
    if (off)
        return;
    const bool noSky = air >= 200 && 10 * airBlack >= 9 * air;
    phoneGroundBad_ = noSky || (lit >= 60 && 10 * black >= 9 * lit) ? phoneGroundBad_ + 1 : 0;
    if (phoneGroundBad_ < 12)
        return;
    phoneGroundBad_ = 0, phoneGroundWait_ = 6;
    phoneGroundStep_ = noSky ? 2 : phoneGroundStep_ + 1;
    char msg[200];
    std::snprintf(msg, sizeof(msg), "ground: %d of %d samples of the sky and %d of %d of the sunlit ground are black: %s", airBlack, air, black, lit,
                  phoneGroundStep_ == 1 ? "drawn without the relief from here on" : "Potato's sky from here on");
    Log::line(msg);
    if (phoneGroundStep_ == 2)
        applyGraphicsPreset(GraphicsPreset::Potato);
    std::snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText), "This phone draws the picture black: %s instead.",
                  phoneGroundStep_ == 1 ? "a smooth Earth" : "Potato's simple Earth");
    graphicsAutoNoticeTimer = 12.0f;
}

// Heat: what does not change need not be drawn 30 times a second. Paused with the eye still, 10 a second; at real time or
// slower, untouched for 8 s, 20 (the satellites and the sea still move). A touch, a turn of the phone (the gyro turns the
// eye) or a faster clock is back at the full rate with the next frame. Never while the harness measures.
void SatelliteSim::updatePhoneIdle()
{
    phoneIdleCap_ = 0.0f;
    if (!phone::active() || harnessRunner_)
        return;
    const double now = nowS();
    const phone::Controls &c = phone::controls();
    const bool eye = glm::length(camEyeDir - phoneLastEye_) > 1e-10 || glm::length(camFwd - phoneLastFwd_) > 1e-6 ||
                     glm::length(camUp - phoneLastUp_) > 1e-6 || camera.fovYDeg != phoneLastFov_ ||
                     std::abs(obsHeightOffset - phoneLastHeight_) > 0.01f;
    phoneLastEye_ = camEyeDir, phoneLastFwd_ = camFwd, phoneLastUp_ = camUp;
    phoneLastFov_ = camera.fovYDeg, phoneLastHeight_ = obsHeightOffset;
    const bool fast = !timePaused && kTimeScales[timeScaleIdx] > 1.0f;
    if (eye || fast || !phone::touches().empty() || glm::length(c.move) > 0.0f || c.climb != 0.0f || followActive ||
        cineActive() || videoForcedActive() || cinematicActive)
        phoneActiveAt_ = now;
    const double still = now - phoneActiveAt_;
    if (timePaused && still > 2.0)
        phoneIdleCap_ = 10.0f;
    else if (still > 8.0)
        phoneIdleCap_ = 20.0f;
}

// The shorter side carries the field of view: upright and on its side a phone then shows the world at the same size (the
// focal length in pixels stays when it is turned), and upright the long side gains what the screen has there. A vertical
// field kept through the turn would leave 36 deg across an upright screen from 70 deg up and down.
static float toVertical(float shortDeg, float aspect)
{
    return glm::degrees(2.0f * std::atan(std::tan(glm::radians(shortDeg) * 0.5f) / std::min(aspect, 1.0f)));
}
static float toShort(float verticalDeg, float aspect)
{
    return glm::degrees(2.0f * std::atan(std::tan(glm::radians(verticalDeg) * 0.5f) * std::min(aspect, 1.0f)));
}
float SatelliteSim::viewFov(float shortDeg) const { return phoneAspect_ > 0.0f ? toVertical(shortDeg, phoneAspect_) : shortDeg; }
float SatelliteSim::shortFov(float verticalDeg) const { return phoneAspect_ > 0.0f ? toShort(verticalDeg, phoneAspect_) : verticalDeg; }

void SatelliteSim::updatePhoneFov(const VulkanContext &ctx)
{
    if (!phone::active())
        return;
    const float a = (float)ctx.swapExtent.width / (float)std::max(1u, ctx.swapExtent.height);
    if (a == phoneAspect_)
        return;
    const float from = phoneAspect_ > 0.0f ? phoneAspect_ : 1.0f;
    for (float *f : {&camera.fovYDeg, &followSavedFov, &followFlightFov0})
        *f = std::min(toVertical(toShort(*f, from), a), SkyCamera::kMaxFovDeg);
    phoneAspect_ = a;
}
