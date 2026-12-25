// What a phone draws and how often (web/MOBILE.md "The picture"): the automatic resolution, the frame rate while nothing
// moves, the field of view of an upright screen. With phone mode off nothing here does anything.
#include "SatelliteSim.h"
#include "../FrameProfile.h"
#include "../Log.h"
#include "../Phone.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#ifdef __EMSCRIPTEN__
extern "C" double vkw_gpu_ms();
extern "C" void vkw_report(double *o);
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

// One line every 10 s, for the log a phone's visit leaves (web/MOBILE.md, "Frames"): does it slow down with time, and is it the
// GPU, this thread or the page. "core" is a fixed piece of arithmetic: when it takes longer than in the first line, the
// phone has lowered its clock (heat, the battery saver); GPU times are to be read together with the size they are for.
void SatelliteSim::phoneReport(const VulkanContext &ctx)
{
    if (!phone::active())
        return;
    PhoneReport &r = phoneReport_;
    fprof::State::Window &w = fprof::st().win;
    const double now = nowS();
    if (!w.on)
    {
        w.on = true;
        r.t0 = r.last = now;
        return;
    }
    if (const float g = phoneGpuMs(); g > 0.0f)
        r.gpu.push_back(g);
    if (now - r.last < 10.0 || w.walls.empty())
        return;
    const auto median = [](std::vector<float> &v) {
        if (v.empty())
            return 0.0f;
        std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end());
        return v[v.size() / 2];
    };
    const double n = (double)w.walls.size(), span = (now - r.last) * 1000.0;
    double page[5] = {}; // ms waited for the GPU, ms given to the page; MB: graphics, program, page
#ifdef __EMSCRIPTEN__
    vkw_report(page);
#endif
    float sink = 1.0f;
    const auto c0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100000; ++i)
        sink = sink * 0.9999f + 1.0f / (1.0f + sink);
    const double core = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    r.sink = sink;
    char b[640];
    int at = std::snprintf(b, sizeof(b),
                           "frames: %.1f min, %.0f in %.1f s, median %.0f ms, worst %.0f; GPU %.0f ms, waited for it %.0f, own work %.0f; "
                           "core %.2f ms; %s at %.0f%% of %ux%u, %.0f km up, x%g; MB: graphics %.0f, program %.0f, page %.0f; most:",
                           (now - r.t0) / 60.0, n, span / 1000.0, median(w.walls), w.worst.netMs, median(r.gpu), page[0] / n,
                           std::max(span - page[1], 0.0) / n, core, kGraphicsPresetNames[(int)graphicsPreset], renderScaleNow * 100.0f,
                           ctx.swapExtent.width, ctx.swapExtent.height, camEyeAltM() / 1000.0,
                           timePaused ? 0.0 : (double)kTimeScales[timeScaleIdx], page[2], page[3], page[4]);
    // The largest sections, by name, a frame; the waits are in the numbers above.
    const auto waits = [](const char *s) {
        return !std::strcmp(s, "gpu.wait") || !std::strcmp(s, "app.wait_fence") || !std::strcmp(s, "app.acquire") || !std::strcmp(s, "app.record_compute");
    };
    const auto list = [&](const std::vector<fprof::Entry> &e, int most, double each) {
        for (const fprof::Entry &x : e)
            if (most > 0 && !waits(x.name) && at < (int)sizeof(b) - 60)
                at += std::snprintf(b + at, sizeof(b) - (size_t)at, " %s %.1f", x.name, x.ms / each), --most;
    };
    list(fprof::sorted(w.sum), 5, n);
    if (at < (int)sizeof(b) - 60)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; in the worst:");
    list(w.worst.e, 4, 1.0);
    Log::line(b);
    w.walls.clear(), w.sum.clear(), w.worst = {};
    r.gpu.clear();
    r.last = now;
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
