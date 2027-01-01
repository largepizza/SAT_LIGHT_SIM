// What a phone draws and how often (web/MOBILE.md "The picture"): the automatic resolution, the frame rate while nothing
// moves, the field of view of an upright screen. With phone mode off nothing here does anything.
#include "SatelliteSim.h"
#include "../FrameProfile.h"
#include "../Log.h"
#include "../PhoneWork.h"
#include "../Phone.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numeric>

#ifdef __EMSCRIPTEN__
extern "C" double vkw_gpu_ms();
extern "C" void vkw_report(double *o);
extern "C" void vkw_clocks(double *ms);
extern "C" double vkw_spent(char *b, int size, int top, const char *same, double *sameMs, double *together); // web/vkwgpu/flight.h
extern "C" void vkw_handing(double *o);
extern "C" int vkw_trace(void);
#endif

std::string fmtUtcReadable(double tJ2000); // SatelliteSimLaunches.cpp

static constexpr float kEarthR = 6371000.0f;

static double nowS()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void SatelliteSim::phoneDefaults()
{
    if (!phone::active())
        return;
    if (const char *e = std::getenv("SATLIGHTSIM_PHONE_GLARE"); e && *e == '0')
        phoneShort_.moving = false; // (glare.vert has no place for the eye's way)
    dynResEnabled = true;
    dynResTargetFps = 30.0f;
    dynResMinScale = 0.25f;
    fpsCapMode = FpsCapMode::Cap30;
    camera.fovYDeg = 60.0f; // the shorter side's
}

// ─── What Full adds ──────────────────────────────────────────────────────────────
std::string SatelliteSim::phoneProtoOn() const
{
    std::string s;
    for (const auto &[on, name] : {std::pair{phoneProtoPlumes, "plumes"}, std::pair{phoneProtoClouds, "clouds"}, std::pair{phoneProtoBeams, "beams"}, std::pair{phoneProtoWeather, "weather"}})
        if (on)
            s += (s.empty() ? "" : "+") + std::string(name);
    return s;
}

// A page that starts anew says how the last one ended (web/page/boot.js): SATLIGHTSIM_PHONE_PROTO_LOST when its graphics stopped or it
// died in view, SATLIGHTSIM_RETURN with the switches as they were (the settings may be some seconds older).
void SatelliteSim::phoneProtoStart()
{
    if (!phone::active())
        return;
    const auto take = [this](const std::string &s) {
        phoneProtoPlumes = s.find("plumes") != std::string::npos;
        phoneProtoWeather = s.find("weather") != std::string::npos;
        phoneProtoClouds = phoneProtoWeather || s.find("clouds") != std::string::npos;
        phoneProtoBeams = s.find("beams") != std::string::npos;
    };
    if (const char *e = std::getenv("SATLIGHTSIM_PHONE_PROTO"))
        take(e);
    if (const char *e = std::getenv("SATLIGHTSIM_RETURN"))
        if (const nlohmann::json j = nlohmann::json::parse(e, nullptr, false); j.is_object() && j.contains("proto") && j["proto"].is_string())
            take(j["proto"].get<std::string>());
    const char *lost = std::getenv("SATLIGHTSIM_PHONE_PROTO_LOST");
    const std::string was = phoneProtoOn();
    if (lost && *lost == '1' && !was.empty())
    {
        phoneProtoSay_ = tx(Txt::PhBackInPlanetarium);
        take("");
        saveSettings(); // (at once: the next start must not find them on)
    }
    if (!was.empty())
        Log::line("phone switches: " + was + (phoneProtoSay_.empty() ? " on" : " switched off, the graphics stopped with them on"));
}

float SatelliteSim::phoneGpuMs() const
{
#ifdef __EMSCRIPTEN__
    if (gpuMsRawTotal <= 0.0f)
        return (float)vkw_gpu_ms();
#endif
    return gpuMsRawTotal;
}

// It starts at the lowest scale, and climbs. One frame of half a second, and it is back there at once: a driver ends a job
// of about two seconds, and the graphics device with it. Three frames in a row of twice the budget count as a median.
// Else steps of 5% of the screen (several at once while a frame takes under half of what it may). The median of 24 frames (or of 1.5 s, at least 5: at half a second a frame 24 were 12 s of a
// slide show before the first step down), so a tile that streams in or a hitch moves nothing. Down as soon as
// it is over 80% of the frame (the rest is the CPU's and the heat's), as far as the model says; up by one step when the
// step is predicted to fit, and when a step up had to be taken back within 20 s the next try waits twice as long (3 s to
// 2 min): a scene at the edge of two steps settles on the lower one. The images keep their size, so a step costs nothing
// and the temporal resolve carries the picture over it.
void SatelliteSim::updatePhoneResolution()
{
    PhoneRes &r = phoneRes_;
    const float ms = phoneGpuMs();
    const float budget = 0.8f * 1000.0f / std::clamp(dynResTargetFps, 20.0f, 240.0f);
    if (potatoSkyOn())
    {
        // Potato has one size; the satellites' rest is its as well.
        if (r.atFloor)
            r.stagger = false, r.n = 0;
        r.atFloor = false;
        if (ms <= 0.0f)
            return;
        r.ms[r.n++ % kPhoneResWindow] = ms;
        if (r.n < kPhoneResWindow)
            return;
        std::nth_element(r.ms, r.ms + kPhoneResWindow / 2, r.ms + kPhoneResWindow);
        r.medianMs = r.ms[kPhoneResWindow / 2], r.n = 0;
        r.stagger = r.stagger ? r.medianMs >= 0.6f * budget : r.medianMs > budget;
        return;
    }
    if (!skyTaaWanted())
    {
        r.atFloor = false;
        return;
    }
    const float minS = std::clamp(dynResMinScale, 0.25f, kPhoneScaleMax);
    const double now = nowS();
    if (!r.atFloor || ms > 500.0f)
    {
        r.stagger = r.stagger || r.atFloor;
        if (r.atFloor && now - r.stepUpAt < 20.0)
            r.backOffS = std::min(r.backOffS * 2.0, 120.0);
        r.atFloor = true;
        if (renderScale > minS + 1e-3f)
            renderScale = minS, ++r.steps;
        r.medianMs = dynResGpuMs = ms;
        r.holdUntil = now + r.backOffS;
        r.n = -2, r.slow = 0;
        return;
    }
    if (ms <= 0.0f || skyHold_) // (a frame that kept its sky says nothing of what the size costs)
        return;
    if (r.n <= 0)
        r.t0 = now;
    if (r.n >= 0)
        r.ms[r.n % kPhoneResWindow] = ms;
    r.slow = r.n >= 0 && ms > 2.0f * budget ? r.slow + 1 : 0;
    if (r.slow >= 3 && renderScale > minS + 1e-3f)
    {
        const auto back = [&](int k) { return r.ms[(r.n + kPhoneResWindow - k) % kPhoneResWindow]; };
        const float last[3] = {back(0), back(1), back(2)};
        std::copy(last, last + 3, r.ms);
        r.n = 3, r.slow = 0;
    }
    else if (++r.n < kPhoneResWindow && (r.n < 5 || now - r.t0 < 1.5))
        return;
    const int have = std::min(r.n, kPhoneResWindow);
    float sorted[kPhoneResWindow];
    std::copy(r.ms, r.ms + have, sorted);
    std::nth_element(sorted, sorted + have / 2, sorted + have);
    r.medianMs = dynResGpuMs = sorted[have / 2];

    // The last resort, at the lowest scale and still over: the satellites' positions every second frame, as on Low.
    if (r.stagger ? r.medianMs < 0.6f * budget : r.medianMs > budget && renderScale <= dynResMinScale + 1e-3f)
        r.stagger = !r.stagger, r.n = -3;
    const float s = std::clamp(renderScale, minS, kPhoneScaleMax);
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
        while (to < kPhoneScaleMax - 1e-3f && cost(to + 0.05f) < 0.5f * budget)
            to += 0.05f;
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

// ─── A phone that has become warm ────────────────────────────────────────────
// It lowers its clocks after some minutes, and a browser says neither that nor how warm it is: what can be seen is that frames stay long.
// Over a third longer than they are to be for 4 s and more: a step down. As short as they are to be for a minute: one back up, and after
// one that had to be taken back within a minute twice as long the next time (up to 10 min). Each is made while the view moves, and in a still
// one after 20 s more.
void SatelliteSim::updatePhoneCool()
{
    PhoneCool &c = phoneCool_;
    if (!phone::active())
        return;
    if (c.fixed == -2)
    {
        const char *e = std::getenv("SATLIGHTSIM_PHONE_COOL");
        c.fixed = e && *e ? std::clamp(std::atoi(e), 0, kPhoneCoolMost) : harnessRunner_ ? 0 : -1;
        if (e && *e)
            Log::line("phone: the step for a warm phone is held at " + std::to_string(c.fixed));
    }
    const double now = nowS();
    const float ms = (float)((now - c.last) * 1000.0);
    c.last = now;
    if (glm::length(c.fwd - camFwd) > 2e-3 || glm::length(c.eye - camEyeDir) > 1e-7)
        c.movedAt = now, c.fwd = camFwd, c.eye = camEyeDir;
    const int was = c.step;
    if (c.fixed >= 0)
        c.step = c.fixed;
    else if (phoneIdleCap_ > 0.0f && phoneIdleCap_ < 15.0f)
        c.ms.clear(), c.overFrom = c.wellFrom = 0.0; // (paused, ten frames a second: they say nothing)
    else if (ms < 1000.0f) // (longer: a page that was in the background, or the start)
    {
        if (c.ms.empty())
            c.t0 = now;
        c.ms.push_back(0.5f * (ms + c.before)); // (two frames: where the sky rests every second one, long and short take turns)
        const float cap = targetFpsCap(), want = 1000.0f / std::clamp(cap > 0.0f ? cap : 30.0f, 15.0f, 30.0f);
        if (now - c.t0 >= 2.0 && c.ms.size() >= 12)
        {
            std::nth_element(c.ms.begin(), c.ms.begin() + (ptrdiff_t)(c.ms.size() / 2), c.ms.end());
            c.medianMs = c.ms[c.ms.size() / 2];
            c.overFrom = c.medianMs <= 1.35f * want ? 0.0 : c.overFrom > 0.0 ? c.overFrom : c.t0;
            c.wellFrom = c.medianMs >= 1.12f * want ? 0.0 : c.wellFrom > 0.0 ? c.wellFrom : c.t0;
            c.ms.clear();
        }
        c.before = ms;
        const bool moves = now - c.movedAt < 0.2;
        if (c.step < kPhoneCoolMost && c.overFrom > 0.0 && now - c.overFrom >= (moves ? 4.0 : 24.0))
        {
            c.holdS = now - c.upAt < 60.0 ? std::min(2.0 * c.holdS, 600.0) : 60.0;
            ++c.step;
        }
        else if (c.step > 0 && c.wellFrom > 0.0 && now - c.wellFrom >= c.holdS + (moves ? 0.0 : 20.0))
            --c.step, c.upAt = now;
    }
    if (c.step != was)
    {
        ++c.changes, c.ms.clear(), c.overFrom = c.wellFrom = 0.0;
        if (c.fixed < 0)
        {
            char b[120];
            std::snprintf(b, sizeof(b), "phone: step %d for a warm phone (was %d), frames of %.0f ms", c.step, was, c.medianMs);
            Log::line(b);
        }
    }
    c.most = std::max(c.most, c.step);
}

bool SatelliteSim::skyNoClouds() const { return cloudlessOn() && (phoneSet() || (skyCloudless && kOwnCloudlessSky)); }

void SatelliteSim::setLite(bool on)
{
    liteMode = on;
    if (!phone::active()) // (a phone's follow its own modes: phoneSetMode)
        phoneProtoPlumes = phoneProtoClouds = phoneProtoBeams = phoneProtoWeather = on;
}

bool SatelliteSim::phoneSkyOn() const
{
#if !SAT_TERRAIN_STREAM
    return false;   // (Linux, macOS: with the terrain's textures that shader reads the streamed ground; sat_sky.frag draws the preset)
#endif
    static const bool off = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_SKY"); return e && e[0] == '0'; }();
    // (`shaders reload sky_taa=<file>`: a variant of the small sky by its name, else the big one)
    return skyNc_ && skySmallNow_ && !off && !potatoSkyOn() && (skyTaaFragSpvOverride.empty() || skyTaaFragSpvOverride.find("sat_sky_phone") != std::string::npos);
}

bool SatelliteSim::phoneReflSmall()
{
    static const bool off = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_REFL"); return e && e[0] == '0'; }();
    return phone::active() && !off;
}

void SatelliteSim::ensurePhoneSky(VulkanContext &ctx)
{
    const bool small = phoneSet();
    if (skyNc_ == skyNoClouds() && skySmallNow_ == small)
        return;
    skyNc_ = skyNoClouds(), skySmallNow_ = small;
    ctx.drainFrames();
    vkDestroyPipeline(ctx.device, cloudMarchPipeline, nullptr);
    vkDestroyPipelineLayout(ctx.device, cloudMarchPipeLayout, nullptr);
    createCloudMarchPipeline(ctx);
    if (!skyTaaPipeline)
        return; // (a light tier: made when the full sky is, ensureFullSkyPipelines)
    destroySkyTaaResources(ctx.device);
    createSkyTaaResources(ctx);
}

// Width / height of the picture: a phone's as its field of view was last set for, elsewhere the window's.
float SatelliteSim::viewAspect() const
{
    if (phone::active() || !ctx_)
        return phoneAspect_;
    return (float)ctx_->swapExtent.width / (float)std::max(1u, ctx_->swapExtent.height);
}

// The view as a cone about its axis (ENU).
void SatelliteSim::phoneViewCone(glm::vec3 &axis, float &half) const
{
    const glm::mat4 V = camera.viewMatrix();
    axis = -glm::vec3(V[0][2], V[1][2], V[2][2]);
    const float t = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    const float a = viewAspect();
    half = std::atan(t * std::sqrt(1.0f + a * a));
}

static bool sphereInCone(const glm::vec3 &c, float r, const glm::vec3 &axis, float half)
{
    const float d = glm::length(c);
    return d <= r || std::acos(std::clamp(glm::dot(c, axis) / d, -1.0f, 1.0f)) <= half + std::asin(r / d);
}

// Where a comet's tail lies: the directions of its particles from the eye, sorted into the 32 x 32 cells of a cube's six sides (3.6 degrees at a
// side's middle). A cell holds the middle of its particles' distances and motions, and the widest of their Gaussians as the splat draws them.
void SatelliteSim::phoneCometCells(int slot, const comet::ParticleBuild &b, const glm::dvec3 &obsHelio)
{
    constexpr int kSide = 32;
    struct Sum { glm::dvec3 v{0.0}; double dist = 0.0, light = 0.0; float wide = 0.0f; uint32_t n = 0; };
    std::vector<Sum> sums(6 * kSide * kSide);
    const glm::vec3 off(b.anchor - obsHelio);
    for (const comet::GpuGrain &g : b.grains)
    {
        const glm::vec3 d = off + glm::vec3(g.p), a = glm::abs(d);
        const int ax = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
        const float m = std::max(a[ax], 1e-12f), u = d[(ax + 1) % 3] / m, w = d[(ax + 2) % 3] / m;
        const auto at = [&](float x) { return std::clamp((int)((x * 0.5f + 0.5f) * kSide), 0, kSide - 1); };
        Sum &s = sums[((ax * 2 + (d[ax] < 0.0f ? 1 : 0)) * kSide + at(u)) * kSide + at(w)];
        const float dist = glm::length(d);
        s.v += glm::dvec3(glm::vec3(g.v)), s.dist += dist, s.light += g.p.w / (dist * dist), ++s.n;
        s.wide = std::max(s.wide, 2.6f * g.v.w / std::max(dist, 1e-9f));
    }
    std::vector<PhoneComets::Cell> &out = phoneComets_.cells[slot];
    out.clear();
    for (int i = 0; i < (int)sums.size(); ++i)
        if (const Sum &s = sums[i]; s.n > 0)
        {
            const int ax = i / (2 * kSide * kSide);
            glm::vec3 d(0.0f);
            d[ax] = (i / (kSide * kSide)) % 2 ? -1.0f : 1.0f;
            d[(ax + 1) % 3] = ((i / kSide) % kSide + 0.5f) * 2.0f / kSide - 1.0f;
            d[(ax + 2) % 3] = (i % kSide + 0.5f) * 2.0f / kSide - 1.0f;
            out.push_back({glm::normalize(d) * (float)(s.dist / s.n) - off, glm::vec3(s.v / (double)s.n), std::min(s.wide, 1.6f), (float)s.light});
        }
}

// This frame's tails: which of them reach into the picture, over the horizon, and the rectangle of the screen they and their comae can light.
bool SatelliteSim::phoneCometRect(VulkanContext &ctx, double t, const glm::dvec3 &obsHelio)
{
    PhoneComets &pc = phoneComets_;
    pc.rect = {{0, 0}, ctx.swapExtent};
    std::fill(std::begin(pc.seen), std::end(pc.seen), true);
    if (phoneCullsOff())
        return true;
    const glm::mat3 V(camera.viewMatrix());
    const float ty = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tx = ty * viewAspect();
    const double r = glm::length(glm::dvec3(obsECI)), k = std::min((double)kEarthR / r, 1.0);
    const float limb = -(float)std::acos(k);
    glm::vec2 lo(1.0f), hi(-1.0f); // -1 .. 1 across the picture, up
    const float shown = std::exp2(globalExposureEV()) * cometTailGainDisplay;
    // The light of a cell's particles as comet_splat.vert draws them, spread over the cell: is a hundred times that less than
    // comet_composite.frag shows? (d from the eye, sun from the Sun, AU)
    const auto faint = [&](const PhoneComets::Cell &c, const glm::vec3 &d, const glm::vec3 &sun) {
        const float r2 = std::max(glm::dot(sun, sun), 1e-6f), co = glm::dot(sun, -d) / std::sqrt(r2 * std::max(glm::dot(d, d), 1e-18f));
        const float phase = std::max(1.0f, 2.05f / std::pow(1.81f - 1.8f * co, 1.5f)); // (its dustPhase, the forward lobe; no less than an ion's 1)
        const float solid = std::max(0.0035f, 0.46f * c.rad * c.rad);
        return 100.0f * 2.952e-4f * c.light * phase / std::min(r2, 1.0f) / solid * shown < 1.0f / 1024.0f;
    };
    const auto add = [&](const glm::vec3 &enu, float rad) { // a cone of `rad` about a direction: does it come into the picture?
        if (std::asin(std::clamp(enu.z, -1.0f, 1.0f)) + rad < limb)
            return false;
        const glm::vec3 c = V * enu;
        glm::vec2 a(-1.0f), b(1.0f);
        for (int i = 0; i < 2; ++i)
        {
            // the span of the angle to the side of the view's axis: that of the cone's two tangent planes
            const float side = std::sqrt(c[i] * c[i] + c.z * c.z), s = std::sin(std::min(rad, 1.5f)) / std::max(side, 1e-6f), m = std::atan2(c[i], -c.z), tn = i ? ty : tx;
            if (s >= 1.0f)
                continue; // (round the pole of that angle: any)
            const float e = std::asin(s), from = m - e, to = m + e, half = std::atan(tn);
            if (from > half || to < -half)
                return false;
            a[i] = from <= -half ? -1.0f : std::tan(from) / tn, b[i] = to >= half ? 1.0f : std::tan(to) / tn;
        }
        lo = glm::min(lo, a), hi = glm::max(hi, b);
        return true;
    };
    constexpr float kMargin = 0.0175f; // a degree: the air's lift, the way since the build
    bool any = false;
    std::fill(std::begin(pc.seen), std::end(pc.seen), false);
    for (const CometNow &cn : cometNow_)
    {
        if (cn.tailSlot < 0)
            continue;
        if (!cn.below) // the coma, as far as comet_composite.frag draws one
            any |= add(cn.headEnuDrawn, std::min(12.0f * (float)cn.g.comaRad / 2.5f, 1.4f) + kMargin);
        if (!cn.build)
            continue;
        const float dt = (float)((t - cn.build->tBuild) / 86400.0);
        const glm::vec3 off(cn.build->anchor - obsHelio);
        for (const PhoneComets::Cell &c : pc.cells[cn.tailSlot])
            if (const glm::vec3 d = off + c.at + c.v * dt; !faint(c, d, glm::vec3(cn.build->anchor) + c.at + c.v * dt))
                pc.seen[cn.tailSlot] |= add(cometEnu(glm::dvec3(glm::normalize(d)), t), 0.046f + c.rad + kMargin);
        any |= pc.seen[cn.tailSlot];
    }
    if (!any)
        return false;
    const glm::vec2 ext((float)ctx.swapExtent.width, (float)ctx.swapExtent.height);
    const glm::vec2 p0 = glm::floor((glm::vec2(lo.x, -hi.y) * 0.5f + 0.5f) * ext), p1 = glm::ceil((glm::vec2(hi.x, -lo.y) * 0.5f + 0.5f) * ext);
    const glm::ivec2 a = glm::clamp(glm::ivec2(p0) - 2, glm::ivec2(0), glm::ivec2(ext) - 1), b = glm::clamp(glm::ivec2(p1) + 2, a + 1, glm::ivec2(ext));
    pc.rect = {{a.x, a.y}, {(uint32_t)(b.x - a.x), (uint32_t)(b.y - a.y)}};
    return true;
}

// The faint streak a beam leaves in the lowest 20 km (50 with the drawn line) of its way down (cloud_march.comp): does it
// reach the view?
bool SatelliteSim::phoneBeamInView(const glm::vec3 &sat, const glm::vec3 &dir) const
{
    glm::vec3 axis;
    float half;
    phoneViewCone(axis, half);
    const glm::vec3 up(0.0f, 0.0f, (float)glm::length(obsECI));
    const glm::vec3 s = sat + up;
    const float b = glm::dot(s, dir), l = glm::length(s), disc = b * b - (l - kEarthR) * (l + kEarthR);
    if (disc < 0.0f)
        return true;
    const glm::vec3 hit = sat + dir * (-b - std::sqrt(disc));
    const float top = cv2BeamShafts > 0.0f ? 20000.0f : 50000.0f;
    const float len = top / std::max(-glm::dot(dir, glm::normalize(hit + up)), 0.08f);
    const glm::vec3 mid = hit - dir * (0.5f * len);
    return sphereInCone(mid, 0.5f * len + std::max(3000.0f, 0.007f * (glm::length(mid) + len)), axis, half + 0.05f);
}

// Can the aurora stand in the view: does its oval, widened by the ripple of its edge and the way between two points looked
// at here, reach over a point of the march's top (cloud_march.comp kAuroraMarchOuterM: 410 km, 700 in a storm) that the eye
// can see at night in this direction? Kept by sectors of 11 degrees round the eye.
bool SatelliteSim::phoneAuroraInView()
{
    PhoneAurora &a = phoneAurora_;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const double h = std::max(std::max(obsTerrainH, obsHeightOffset), 0.0f), R = kEarthR;
    // Until the Sun is 6 degrees down the sky stands at 11 to 14 mag/arcsec^2: a quiet night's curtain (19.5) keeps under
    // 1/500 of itself before it (darksky.glsl darkSkyVis, which fades it out between 40 and 100 km of height).
    if (sunDirENU.w > -0.105f && h < 40000.0 && auroraGpu_.midnight.w < 5.0f)
        return false;
    if (std::abs(t - a.t) > 20.0 || glm::length(up - a.up) > 0.005 || std::abs(h - a.h) > 0.02 * a.h + 1000.0 ||
        glm::length(a.g.oval - auroraGpu_.oval) > 0.5f || glm::length(a.g.oval2 - auroraGpu_.oval2) > 0.5f ||
        glm::length(a.g.sub - auroraGpu_.sub) > 0.2f || (a.g.oval2.x > 0.0f) != (auroraGpu_.oval2.x > 0.0f))
    {
        a.t = t, a.up = up, a.h = h, a.g = auroraGpu_, a.sectors = 0, a.ray[0][0].x = -1.0f;
        AuroraGpu g = auroraGpu_;
        const float storm = glm::smoothstep(5.0f, 8.5f, g.midnight.w);   // (auroraStormHi)
        const double cap = std::acos(R / (R + h)) + std::acos(R / (R + 410000.0 + 290000.0 * storm));
        constexpr int kRings = 28;
        const float wide = 1.5f * std::abs(g.oval2.z) + (float)glm::degrees(cap / kRings) + 7.0f * storm;
        g.oval.x += wide, g.oval.y += wide, g.oval2.y += wide;
        g.oval.z -= wide, g.oval.w -= wide;
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), north = glm::cross(up, east);
        const double th = earthRotationAngle(t), c = std::cos(th), s = std::sin(th);
        const glm::dvec3 se(sunDirECI), sun = glm::normalize(glm::dvec3(c * se.x + s * se.y, -s * se.x + c * se.y, se.z));
        for (int k = 0; k < 64; ++k)
        {
            const double az = k * (glm::two_pi<double>() / 64.0);
            const glm::dvec3 out = std::cos(az) * north + std::sin(az) * east;
            for (int i = 0; i <= kRings; ++i)
            {
                const double q = cap * i / kRings;
                const glm::dvec3 d = std::cos(q) * up + std::sin(q) * out;
                if (glm::dot(d, sun) < 0.17 && auroraOvalWeightCpu(g, d) > 1e-4f)
                {
                    a.sectors |= 1u << (k / 2);
                    if (i == 0)
                        a.sectors = 0xFFFFFFFFu;
                    break;
                }
            }
        }
    }
    if (h < 40000.0 && auroraGpu_.midnight.w < 5.0f)
        return a.sectors != 0u && phoneAuroraShows();
    if (a.sectors == 0u || a.sectors == 0xFFFFFFFFu)
        return a.sectors != 0u;
    glm::vec3 axis;
    float half;
    phoneViewCone(axis, half);
    const float flat = std::sqrt(std::max(1.0f - axis.z * axis.z, 0.0f));
    if (std::sin(half) >= flat * 0.98f)
        return true; // (the zenith or the nadir is in the view)
    const float az = std::atan2(axis.x, axis.y), w = std::asin(std::sin(half) / flat) + 0.2f;
    for (int k = 0; k < 32; ++k)
        if ((a.sectors >> k & 1u) != 0u && std::abs(std::remainder(((float)k + 0.5f) * (6.2831853f / 32.0f) - az, 6.2831853f)) < w)
            return true;
    return false;
}

// San Francisco lies 20 degrees from the oval: its upper edge stands there under 5 degrees of height behind 5 magnitudes of air and a city's sky,
// nothing the display shows, but by the oval's reach alone it was "in the view" of 40 degrees either side of north, marched, and the sky with it
// drawn anew every second frame. So the light is asked for: along 32 x 12 directions the oval's weight (its edge moved out by the ripple) times
// the way through the shell, as cloud_march.comp's auroraMarchCS lays it over the sky (its scale, its judgement against the sky, the air), at
// kBright times the mean of the curtains, which is their brightest. Less than half a step of the display: not there.
bool SatelliteSim::phoneAuroraShows()
{
    PhoneAurora &a = phoneAurora_;
    static constexpr float kEl[12] = {0.7f, 2.0f, 4.0f, 7.0f, 11.0f, 16.0f, 23.0f, 32.0f, 43.0f, 56.0f, 70.0f, 85.0f}; // degrees over the horizon
    static constexpr float kBright = 6.0f, kStep = 0.5f / 255.0f / 12.92f;
    const double R = kEarthR, dip = std::acos(R / (R + a.h));
    if (a.ray[0][0].x < 0.0f)
    {
        AuroraGpu g = a.g;
        const float wide = 1.5f * std::abs(g.oval2.z) + 0.3f;
        g.oval.x += wide, g.oval.y += wide, g.oval2.y += wide;
        g.oval.z -= wide, g.oval.w -= wide;
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), a.up)), north = glm::cross(a.up, east), eye = a.up * (R + a.h);
        const double th = earthRotationAngle(a.t), c = std::cos(th), s = std::sin(th);
        const glm::dvec3 se(sunDirECI), sun = glm::normalize(glm::dvec3(c * se.x + s * se.y, -s * se.x + c * se.y, se.z));
        const auto to = [&](double e, double top) { // the way to a height
            const double b = (R + a.h) * std::sin(e);
            return std::sqrt(b * b + (R + top) * (R + top) - (R + a.h) * (R + a.h)) - b;
        };
        for (int k = 0; k < 32; ++k)
            for (int j = 0; j < 12; ++j)
            {
                const double az = (k + 0.5) * (glm::two_pi<double>() / 32.0), e = glm::radians((double)kEl[j]) - dip;
                const glm::dvec3 d = std::cos(e) * (std::cos(az) * north + std::sin(az) * east) + std::sin(e) * a.up;
                constexpr int kN = 16;
                const double from = to(e, 90000.0), step = (to(e, 380000.0) - from) / kN;
                double sum = 0.0;
                for (int i = 0; i < kN; ++i)
                {
                    const glm::dvec3 p = eye + d * (from + (i + 0.5) * step);
                    const double l = glm::length(p), top = l - R - 300000.0;
                    const glm::dvec3 q = p / l;
                    if (glm::dot(q, sun) < 0.15)
                        sum += auroraOvalWeightCpu(g, q) * (top > 0.0 ? std::exp(-top / 15000.0) : 1.0);
                }
                a.ray[k][j] = {(float)(sum * step), sum > 0.0 ? (float)std::pow(10.0, -0.4 * atmExtinctionMag(eye, d, 0.0, extinctionCoeff)) : 0.0f};
            }
    }
    glm::vec3 axis;
    float half;
    phoneViewCone(axis, half);
    const float reach = std::cos(std::min(half + 0.15f, 3.1f)), expo = exp2f(globalExposureEV());
    const auto seen = [](float object, float sky) { return 1.0f / (1.0f + std::exp(-1.4f * (sky - object + 0.6f))); }; // (darksky.glsl darkSkyVis)
    a.most = 0.0f;
    for (int k = 0; k < 32; ++k)
        for (int j = 0; j < 12; ++j)
        {
            const glm::vec2 r = a.ray[k][j];
            if (r.x <= 0.0f)
                continue;
            const float az = ((float)k + 0.5f) * (6.2831853f / 32.0f), e = glm::radians(kEl[j]) - (float)dip;
            const glm::vec3 d(std::cos(e) * std::sin(az), std::cos(e) * std::cos(az), std::sin(e));
            if (glm::dot(d, axis) < reach)
                continue;
            const float light = 0.75e-6f * auroraGain * kBright * r.x, mag = 19.5f - 2.5f * std::log10(light / 0.02f);
            const float sky = 22.0f - 2.5f * std::log10(1.0f + skyglowRatioAt(az, d.z));
            a.most = std::max(a.most, light * r.y * expo * std::min(seen(mag, sky) / std::max(seen(mag, 22.0f), 1e-4f), 1.0f));
        }
    a.shows = a.most > (a.shows ? 0.5f : 1.0f) * kStep;
    return a.shows;
}

// What the half-size composite (cloud_march.comp) can still draw with the clouds off, from here and in this direction:
// 0 nothing (the pass is skipped, its images cleared once), 1 the aurora and the red airglow, 2 everything it can
// (the breakups' dust, the plumes). The beams' lines are drawn after it (recordPhoneBeams) but for the last.
int SatelliteSim::phoneComposite()
{
    if (!skyNc_ || phoneCullsOff())
        return 2;
    const uint32_t *hdr = static_cast<const uint32_t *>(kDustMapped);
    if (hdr && (hdr[1] & 0x80000000u) != 0u)
        return 2;
    if (hdr && hdr[0] > 0u)
    {
        glm::vec3 axis;
        float half;
        phoneViewCone(axis, half);
        const GpuDustCloud *d = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
        for (uint32_t i = 0; i < std::min(hdr[0], (uint32_t)kMaxDustClouds); ++i)
        {
            const glm::vec3 c(d[i].cone);
            if (d[i].cone.w <= -1.0f || glm::dot(c, c) < 0.5f ||
                std::acos(std::clamp(glm::dot(c, axis), -1.0f, 1.0f)) <= std::acos(std::clamp(d[i].cone.w, -1.0f, 1.0f)) + half + 0.01f)
                return 2;
        }
    }
    return phoneGlow();
}

int SatelliteSim::phoneGlow()
{
    // Both shine only where it is night (the cosine of the Sun's distance from the zenith there under 0.15): within the cap
    // of the shell's top (700 km in a storm) the eye can see. Under a daylit sky neither shows from the ground: the
    // airglow is 1e-6 of it, the aurora is judged against it (darksky.glsl).
    const float h = std::max(std::max(obsTerrainH, obsHeightOffset), 0.0f), R = kEarthR;
    if (sunDirENU.w > 0.0f && h < 20000.0f)
        return 0;
    // (in civil twilight and a little after it the sky is still over a thousand times brighter than the airglow)
    if (sunDirENU.w > -0.14f && h < 20000.0f && !phoneAuroraInView())
        return 0;
    const float cap = std::acos(R / (R + h)) + std::acos(R / (R + 700000.0f));
    const float sun = std::acos(std::clamp(sunDirENU.w, -1.0f, 1.0f)) + cap;
    return sun < glm::pi<float>() && std::cos(sun) > 0.151f ? 0 : 1;
}

nlohmann::json SatelliteSim::phoneCompositeJson()
{
    if (!phone::active() || !kDustMapped || !ctx_)
        return nullptr;
    const uint32_t *hdr = static_cast<const uint32_t *>(kDustMapped);
    const GpuDustCloud *d = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
    const uint32_t n = std::min(hdr[0], (uint32_t)kMaxDustClouds);
    const glm::mat3 cam = glm::transpose(glm::mat3(camera.viewMatrix()));
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx_->swapExtent.width / (float)ctx_->swapExtent.height;
    constexpr int W = 96, H = 64;
    std::vector<bool> seen(n);
    int under = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
        {
            const glm::vec3 dir = glm::normalize(cam * glm::vec3(((x + 0.5f) / W * 2.0f - 1.0f) * tX, ((y + 0.5f) / H * 2.0f - 1.0f) * tY, -1.0f));
            bool any = false;
            for (uint32_t i = 0; i < n; ++i)
            {
                const glm::vec4 c = d[i].cone;
                if (c.w <= -1.0f || glm::dot(glm::vec3(c), glm::vec3(c)) < 0.5f || glm::dot(glm::vec3(c), dir) >= c.w)
                    any = true, seen[i] = true;
            }
            under += any;
        }
    const GpuGroundBeams *gb = static_cast<const GpuGroundBeams *>(groundBeamsMapped);
    return {{"kind", phoneComposite()}, {"aurora", {phoneAurora_.sectors != 0u, phoneAurora_.shows, phoneAurora_.most * 12.92f * 255.0f}}, {"light_pools", gb ? gb->phonePoolCount : 0u}, {"light_shafts", gb && phoneBeams_.shaftPipe ? gb->phoneShaftCount : 0u}, {"bricks", (hdr[1] & 0x80000000u) != 0u}, {"gaussians", n}, {"in_view", (int)std::count(seen.begin(), seen.end(), true)},
            {"share", (float)under / (W * H)}, {"flames", {phoneFlames_.groups.size(), phoneFlames_.order.size(), phoneFlames_.share}}, {"lights_share", phoneLights_.share}};
}

// How far from an engine light a ray may pass and still show some of it: beyond this, the most phone_lights.comp's haze and lit
// ground can add there (no air in between, the light overhead) is under a quarter of a display level for all the lights
// together. Smoke would need its own term: a phone draws none (launchPlumesDrawn).
static float phoneLightSeen(const glm::vec4 &at, const glm::vec4 &colour, float reach, float eyeM, float exposure, uint32_t lights)
{
    const float light = std::max({colour.x, colour.y, colour.z}) * at.w * exposure;
    const float h = std::max(glm::length(glm::vec3(at) + glm::vec3(0.0f, 0.0f, 6371000.0f + eyeM)) - 6371000.0f, 0.0f);
    const float haze = 0.25f * 3.1416f * (1.2e-5f * std::exp(-h / 8000.0f) + 2.5e-5f * std::exp(-h / 1500.0f)), least = 0.25f / 255.0f / (float)std::max(lights, 1u);
    float r = reach;
    for (int i = 0; i < 64 && r > 1.0f; ++i, r *= 0.9f)
    {
        const float q = r * 0.9f, f = glm::clamp((q * q / (reach * reach) - 0.36f) / 0.64f, 0.0f, 1.0f);
        if (light * (haze / q + 0.15f / (q * q)) * (1.0f - f * f * (3.0f - 2.0f * f)) > least)
            break;
    }
    return r;
}

// The part of the screen the engine lights reach (lightning.frag tests every pixel against the same spheres) and where they
// add something that can be seen. False: none.
bool SatelliteSim::phoneLightRect(const VulkanContext &ctx, VkRect2D &out) const
{
    const glm::mat3 V(camera.viewMatrix());
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const GpuDustCloud *l = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16) + kMaxDustClouds;
    const float eyeM = std::max(obsHeightOffset, 0.0f);
    float x0 = 1.0f, x1 = -1.0f, y0 = 1.0f, y1 = -1.0f;
    for (uint32_t i = 0; i < engineLightCount; ++i)
    {
        const glm::vec3 c = V * glm::vec3(l[i].c);   // x right, y up, z back
        glm::vec4 b;
        if (!phoneSphereNdc(c, (phoneLightsWanted() ? phoneLightSeen(l[i].c, l[i].ia, l[i].col.z, eyeM, skyExposure(), engineLightCount) : l[i].col.z) * 1.001f, tX, tY, b))
            continue;
        x0 = std::min(x0, b.x), x1 = std::max(x1, b.z), y0 = std::min(y0, b.y), y1 = std::max(y1, b.w);
    }
    if (x1 <= x0 || y1 <= y0)
        return false;
    const float w = (float)ctx.swapExtent.width, hh = (float)ctx.swapExtent.height;
    const int px0 = std::max((int)std::floor((x0 * 0.5f + 0.5f) * w) - 2, 0), px1 = std::min((int)std::ceil((x1 * 0.5f + 0.5f) * w) + 2, (int)w);
    const int py0 = std::max((int)std::floor((0.5f - y1 * 0.5f) * hh) - 2, 0), py1 = std::min((int)std::ceil((0.5f - y0 * 0.5f) * hh) + 2, (int)hh);
    out = {{px0, py0}, {(uint32_t)std::max(px1 - px0, 1), (uint32_t)std::max(py1 - py0, 1)}};
    return true;
}

// Whether the city lights out to radiusM have anything to draw (city_sprites.comp): no light by day, from high up, or where
// the night map (18 km a texel, a mean: a village lifts it) is dark that far round. What counts as dark is a little over
// its blue base.
// The directions on the ground whose lamps the picture can hold: the view's own, a little wider for the glare; and those whose
// images in water it can: water_points.comp drops a lamp whose image in calm water lies outside the picture enlarged by
// `reach` (four times the slopes of its waves), and that image stands in the lamp's own direction.
void SatelliteSim::phoneCityWedge(CitySpritePC &c, bool water) const
{
    c.wedge = glm::vec4(0.0f, 0.0f, -2.0f, 0.0f);
    glm::vec3 axis;
    float half;
    phoneViewCone(axis, half);
    half += 0.1f;
    const float flat = std::sqrt(std::max(1.0f - axis.z * axis.z, 0.0f));
    if (half >= 1.5f || std::sin(half) >= flat * 0.98f)
        return; // (the zenith or the nadir is in the view: all round)
    float w = std::asin(std::sin(half) / flat);
    const glm::vec2 e(axis.x / flat, axis.y / flat);
    if (water)
    {
        if (waterPointsS2 <= 0.0f)
            return; // (that pass has not run yet: the sea is not known)
        const glm::mat4 V = camera.viewMatrix();
        const glm::vec3 right(V[0][0], V[1][0], V[2][0]), up(V[0][1], V[1][1], V[2][1]);
        const float t = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
        const float sig = std::max(0.1f, 1.05f * std::sqrt(0.5f * waterPointsS2)); // (its own least; last frame's sea)
        const float y = t * (1.0f + 4.0f * sig / t + 0.05f), x = y * viewAspect();
        for (int k = 0; k < 4; ++k)
        {
            const glm::vec3 d = axis + right * (k & 1 ? x : -x) + up * (k & 2 ? y : -y);
            const float ahead = d.x * e.x + d.y * e.y, beside = d.x * e.y - d.y * e.x;
            if (ahead <= 1e-3f)
                return; // (the enlarged picture holds the nadir or the zenith, or nearly)
            w = std::max(w, std::atan2(std::abs(beside), ahead));
        }
    }
    w += 0.02f;
    if (w < 3.0f)
        c.wedge = glm::vec4(e.x, e.y, std::cos(w), 0.0f);
}

// The blocks of work groups (16 x 16 cells) of one of the lamps' lattices that hold a cell city_sprites.comp -DCITY_PHONE would
// not turn away at once: {x0, y0, x1, y1}, at most three, each as wide as the rows in it need. The same tests as there, for a
// group's middle with the group's half diagonal to spare; the place of a cell is worked out as it is there.
std::vector<std::array<int, 4>> SatelliteSim::phoneCityBlocks(const CitySpritePC &c, const GpuCloudParams &cp) const
{
    constexpr double kTop = 5500.0, R = kEarthR;
    const int n = (2 * c.halfCells + 15) / 16;
    const glm::dvec3 Z = glm::normalize(glm::dvec3(c.obsECEFDir)), X = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), Z)), Y = glm::cross(Z, X);
    const glm::dvec3 a = glm::abs(Z), rel0(cp.terrainAnchorRel), anc(cp.terrainAnchorCell);
    const int f = a.x > a.y && a.x > a.z ? 0 : a.y > a.z ? 1 : 2, ax = f == 0 ? 1 : f == 1 ? 2 : 0, ay = f == 0 ? 2 : f == 1 ? 0 : 1;
    const double ox = (double)((int)anc[ax] & 1) * 2048.0, oy = (double)((int)anc[ay] & 1) * 2048.0, cell = c.cellM;
    const double cx = std::floor((rel0[ax] + ox) / cell), cy = std::floor((rel0[ay] + oy) / cell);
    const double hEye = std::max(obsTerrainH, obsHeightOffset) + 2.0; // (the drawn ground's, up to some hundred metres off this)
    const double far = (std::sqrt(2.0 * R * (std::max(hEye, 0.0) + 1000.0)) + std::sqrt(2.0 * R * kTop)) * 1.02 + 500.0;
    const auto keep = [&](int gx, int gy) {
        const double px = (cx + gx * 16 + 8 - c.halfCells) * cell - ox, py = (cy + gy * 16 + 8 - c.halfCells) * cell - oy;
        glm::dvec3 rel;
        rel[ax] = px, rel[ay] = py;
        const double wx = anc[ax] * 2048.0 + px, wy = anc[ay] * 2048.0 + py, s = R * R - wx * wx - wy * wy;
        // (On a cube's side the ground leans: a cell is up to 1 / 0.577 as long there, and more past the side's edge.)
        const double lean = std::max(std::sqrt(std::max(s, 0.0)) / R, 0.05), D = 12.2 * cell / lean + 1500.0;
        rel[f] = std::sqrt(std::max(s, 0.0)) * (anc[f] < 0 ? -1.0 : 1.0) - anc[f] * 2048.0;
        const glm::dvec3 off = rel - rel0, q(glm::dot(off, X), glm::dot(off, Y), glm::dot(off, Z));
        const double rho = std::sqrt(q.x * q.x + q.y * q.y), rq = std::sqrt(rho * rho + (q.z - hEye) * (q.z - hEye));
        if (rq - kTop - D > c.radiusM || rho - kTop - D > far)
            return false;
        if (c.wedge.z > -1.0f && rho > D + 400.0 &&
            std::acos(std::clamp((q.x * c.wedge.x + q.y * c.wedge.y) / rho, -1.0, 1.0)) > std::acos((double)c.wedge.z) + std::asin(D / rho))
            return false;
        const bool direct = c.lampMix.z < 1.5f && !(c.innerM > 0.0f && rq + kTop + D < 0.75 * c.innerM) &&
                            c.pixAng * (rq + kTop + D) * 5.0 > 0.75 * c.startFootM;
        const bool water = c.lampMix.z > 0.0f && !(c.lampMix.w > 0.0f && rq + kTop + D < 0.75 * c.lampMix.w);
        return direct || water;
    };
    std::array<std::array<int, 2>, 32> row;
    for (int y = 0; y < n; ++y)
    {
        row[y] = {n, 0};
        for (int x = 0; x < n; ++x)
            if (keep(x, y))
                row[y][0] = std::min(row[y][0], x), row[y][1] = x + 1;
    }
    // The cheapest cut into at most three (a dispatch more is worth about 12 groups, with a submit of its own 30).
    const int more = phoneRest() ? 30 : 12;
    const auto box = [&](int y0, int y1) {
        std::array<int, 4> b{n, y1, 0, y0};
        for (int y = y0; y < y1; ++y)
            if (row[y][1] > row[y][0])
                b[0] = std::min(b[0], row[y][0]), b[2] = std::max(b[2], row[y][1]), b[1] = std::min(b[1], y), b[3] = std::max(b[3], y + 1);
        return b;
    };
    const auto cost = [&](const std::array<int, 4> &b) { return b[2] > b[0] && b[3] > b[1] ? (b[2] - b[0]) * (b[3] - b[1]) + more : 0; };
    int best = cost(box(0, n)), c1 = n, c2 = n;
    for (int i = 1; i < n; ++i)
        for (int j = i + 1; j <= n; ++j)
            if (const int k = cost(box(0, i)) + cost(box(i, j)) + cost(box(j, n)); k < best)
                best = k, c1 = i, c2 = j;
    std::vector<std::array<int, 4>> out;
    for (const auto &b : {box(0, c1), box(c1, c2), box(c2, n)})
        if (cost(b) > 0)
            out.push_back(b);
    return out;
}

bool SatelliteSim::phoneCityLevel(float radiusM, float light)
{
    if (!phone::active() || phoneCullsOff())
        return true;
    if (light <= 0.0f)
        return false;
    const int W = earthNightCpuW, H = earthNightCpuH;
    if (earthNightCpu.empty())
        return true;
    const glm::vec3 up = glm::normalize(glm::vec3(obsDir));
    const float lat = std::asin(up.z), lon = std::atan2(up.y, up.x);
    const float cell = 3.14159265f / (float)H; // rad a row
    const int cx = std::clamp((int)((lon / 6.2831853f + 0.5f) * W), 0, W - 1), cy = std::clamp((int)((0.5f - lat / 3.14159265f) * H), 0, H - 1);
    if (phoneCityCell_ != cy * W + cx)
    {
        phoneCityCell_ = cy * W + cx;
        phoneCityM_ = 1e9f;
        const int rows = (int)std::ceil(1.1e6f / kEarthR / cell);
        for (int y = std::max(cy - rows, 0); y <= std::min(cy + rows, H - 1); ++y)
        {
            const float la = (0.5f - ((float)y + 0.5f) / (float)H) * 3.14159265f, c = std::cos(la);
            const int cols = std::min((int)std::ceil((float)rows * (float)W / (2.0f * (float)H) / std::max(c, 1e-3f)), W / 2);
            for (int k = -cols; k <= cols; ++k)
            {
                const int x = ((cx + k) % W + W) % W;
                if (earthNightCpu[(size_t)y * W + x] <= 16)
                    continue;
                const float lo = (((float)x + 0.5f) / (float)W - 0.5f) * 6.2831853f;
                const glm::vec3 d(c * std::cos(lo), c * std::sin(lo), std::sin(la));
                phoneCityM_ = std::min(phoneCityM_, glm::length(d - up) * kEarthR);
            }
        }
    }
    return phoneCityM_ - 1.5f * cell * kEarthR <= radiusM;
}

bool SatelliteSim::phoneSkyApKeeps(const CloudMarchPC &cpc)
{
    if (!skyNc_ || !phone::active())
        return false;
    uint64_t h = 14695981039346656037ull;
    const auto add = [&](const auto &v) {
        const auto *p = reinterpret_cast<const unsigned char *>(&v);
        for (size_t i = 0; i < sizeof(v); ++i)
            h = (h ^ p[i]) * 1099511628211ull;
    };
    add(cpc.skyView), add(cpc.fovYRad), add(cpc.aspect), add(cpc.obsEffH), add(camEyeDir), add(skyApCols());
    const glm::vec3 sun(cpc.sunDirENU);
    const bool keep = h == phoneApHash_ && phoneApAge_ < 7 && glm::length(sun - phoneApSun_) < 5e-4f; // (0.03 deg)
    phoneApHash_ = h;
    if (!keep)
        phoneApSun_ = sun;
    phoneApAge_ = keep ? phoneApAge_ + 1 : 0;
    return keep;
}

// ── The orbit pass ──────────────────────────────────────────────────────────────────────────────────────────────────
struct SatNearPC
{
    glm::vec4 up;
    float deltaT, window, limbR;
    int32_t deadBefore;
    uint32_t first, end, base, cap, which, finish;
    float ring;
    int32_t ringDead;
};
static constexpr uint32_t kAllSats = 0xFFFFFFFFu; // sat_view.comp's ALL
static constexpr double kNearDead = 900.0; // s: how far ahead the dead just outside a list are counted
static_assert(sizeof(SatNearPC) == 64); // sat_near.comp
struct SatViewPC
{
    glm::vec4 side[4];
    glm::vec3 eye;
    float deltaT;
    uint32_t first, end, base;
    float far;
    uint32_t src, which, finish;
    int32_t deadBefore;
    int32_t keep[2];
    float slack, metres;
};
static_assert(sizeof(SatViewPC) == 128); // sat_view.comp

uint32_t SatelliteSim::phoneNearWords() const { return 2 * (kNearCap + 64) + (phone::active() ? 2 * (kViewCap + 64) : 0); }

void SatelliteSim::createPhoneNear(VulkanContext &ctx)
{
    PhoneNear &p = phoneNear_;
    ctx.createBuffer(80, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.args, p.argsMem);
    p.rb = ctx.readbackCreate(96, (void **)&p.back, "satNear"); // (behind the first 64 bytes the water points' draw: their count; then sat_view.comp's lists)
    if (phone::active())
        createPhoneSlots(ctx);
    const char *s = std::getenv("SATLIGHTSIM_ORBIT_SHORT");
    phoneShort_.on = phone::active() && (!s || std::atoi(s) != 0); // (short pieces are for a phone's driver; elsewhere one dispatch, the list's length read on the GPU)
    const char *bs = std::getenv("SATLIGHTSIM_ORBIT_BOUND");
    phoneShort_.bound = !bs || std::atoi(bs) != 0;
    const char *rs = std::getenv("SATLIGHTSIM_REST_SHORT");
    phoneShort_.rest = !rs || std::atoi(rs) != 0;
    const char *ks = std::getenv("SATLIGHTSIM_SKY_SHORT");
    phoneSkyShort_ = !ks || std::atoi(ks) != 0;
    const char *vs = std::getenv("SATLIGHTSIM_ORBIT_VIEW");
    phoneView_.on = vs ? std::clamp(std::atoi(vs), 0, 2) : 1;
    const char *gs = std::getenv("SATLIGHTSIM_GROUND_SHORT");
    phoneShort_.ground = gs ? std::clamp(std::atoi(gs), 0, 2) : 1;
    if (const char *ds = std::getenv("SATLIGHTSIM_DRAW_RANGES"))
        phoneShort_.draws = std::clamp(std::atoi(ds), 0, 2);
    if (const char *ss = std::getenv("SATLIGHTSIM_SECOND_FRAME"))
        phoneRes_.second = std::clamp(std::atoi(ss), -1, 2);
    VkDescriptorSetLayoutBinding b[4] = {};
    for (uint32_t i = 0; i < 4; ++i)
        b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &p.layout);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &p.pool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = p.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &p.layout;
    vkAllocateDescriptorSets(ctx.device, &ai, &p.set);
    VkDescriptorBufferInfo args{p.args, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &args, nullptr};
    vkUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatNearPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &p.layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.pipeLayout);
    VkShaderModule mod = ctx.loadShader("shaders/sat_near.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = p.pipeLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p.pipe) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create sat_near compute pipeline");
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    pcr.size = sizeof(SatViewPC);
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &phoneView_.pipeLayout);
    ci.stage.module = mod = ctx.loadShader("shaders/sat_view.comp.spv");
    ci.layout = phoneView_.pipeLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &phoneView_.pipe) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create sat_view compute pipeline");
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    writeSatRosterDescriptors(ctx); // (its other three buffers)
}

int SatelliteSim::phoneSlotsWanted()
{
    static const int v = [] { const char *e = std::getenv("SATLIGHTSIM_ORBIT_SLOTS"); return e && e[0] >= '0' && e[0] <= '3' ? e[0] - '0' : -1; }();
    return v;
}

void SatelliteSim::createPhoneSlots(VulkanContext &ctx)
{
    PhoneSlots &p = phoneSlots_;
    p.mode = std::max(phoneSlotsWanted(), 0);
    if (phoneSlotsWanted() < 0)
        return;
    ctx.createBuffer(16 * kSlotBlocks, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, p.blocks, p.blocksMem);
    VkDescriptorSetLayoutBinding b[7] = {};
    for (uint32_t i = 0; i < 7; ++i)
        b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 7;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &p.layout);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 7};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &p.pool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = p.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &p.layout;
    vkAllocateDescriptorSets(ctx.device, &ai, &p.set);
    const VkBuffer bufs[] = {satListBuf, satOccListBuf, reflectBeamsBuf, beamGlowDomeBuf, p.blocks}; // from 2 on
    VkDescriptorBufferInfo infos[5];
    VkWriteDescriptorSet w[5];
    for (uint32_t i = 0; i < 5; ++i)
    {
        infos[i] = {bufs[i], 0, VK_WHOLE_SIZE};
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, i + 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr};
    }
    vkUpdateDescriptorSets(ctx.device, 5, w, 0, nullptr);
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &p.layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.pipeLayout);
    const auto make = [&](const char *spv, VkPipelineLayout layout, VkPipeline &out) {
        VkShaderModule mod = ctx.loadShader(spv);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
        ci.layout = layout;
        if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &out) != VK_SUCCESS)
            throw std::runtime_error(std::string("SatelliteSim: failed to create ") + spv);
        vkDestroyShaderModule(ctx.device, mod, nullptr);
    };
    make("shaders/sat_orbit_slots.comp.spv", orbitPipeLayout, p.orbit);
    make("shaders/sat_slots.comp.spv", p.pipeLayout, p.pipe);
}

void SatelliteSim::destroyPhoneSlots(VkDevice device)
{
    PhoneSlots &p = phoneSlots_;
    vkDestroyPipeline(device, p.pipe, nullptr);
    vkDestroyPipeline(device, p.orbit, nullptr);
    vkDestroyPipelineLayout(device, p.pipeLayout, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, p.layout, nullptr);
    if (p.blocks)
    {
        vkDestroyBuffer(device, p.blocks, nullptr);
        vmaFreeMem(device, p.blocksMem, nullptr);
    }
    p = PhoneSlots{};
}

int SatelliteSim::phoneSlotsMode()
{
    PhoneSlots &p = phoneSlots_;
    if (p.mode == 0 || !p.pipe || !p.orbit || visibleCapacity() > kSlotBlocks * kSlotBlock)
        return 0;
    return p.mode;
}

// The counts and the lists of what sat_orbit.comp -DSAT_SLOTS put at its places (sat_slots.comp), then the jobs and the beams.
void SatelliteSim::phoneSlotsFinish(VkCommandBuffer cmd, const SatOrbitPC &orbit, uint32_t places, uint32_t from)
{
    PhoneSlots &p = phoneSlots_;
    p.places = places, p.moved = from > 0;
    const uint32_t threads = (places + kSlotBlock - 1) / kSlotBlock;
    // Threads for the jobs: by the last count that came back, a quarter more; many after a jump, until one comes that is of this sky.
    p.wide = std::abs(p.t - phoneNear_.t) > 5.0 || glm::length(p.eye - phoneNear_.eye) > 20000.0 ? 6 : std::max(p.wide - 1, 0);
    p.t = phoneNear_.t, p.eye = phoneNear_.eye;
    const uint32_t was = satOccBack_ ? satOccBack_[8] : 0u,
                   room = satOcclusionActive() ? (std::min(std::max(was + was / 4 + 2048, p.wide ? 65536u : 0u), kMaxOccJobs) + 63) & ~63u : 0u;
    const auto barrier = [&]() {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    };
    for (uint32_t stage = 0; stage < 4; ++stage)
    {
        if (stage == 3)
        {
            barrier();
            SatOrbitPC o = orbit;
            o.padMask0 = kSlotLists;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.orbit);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeLayout, 0, 1, &orbitDescSet, 0, nullptr);
            vkCmdPushConstants(cmd, orbitPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(o), &o);
            vkCmdDispatch(cmd, (kMaxActiveBeams + room) / 64, 1, 1);
        }
        barrier();
        if (stage == 0 || stage == 3)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeLayout, 0, 1, &p.set, 0, nullptr);
        }
        const uint32_t c[4] = {stage, places, from, room};
        vkCmdPushConstants(cmd, p.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), c);
        vkCmdDispatch(cmd, stage & 1u ? 1u : (threads + 63) / 64, 1, 1);
    }
}

void SatelliteSim::destroyPhoneNear(VkDevice device)
{
    destroyPhoneSlots(device);
    vkDestroyPipeline(device, phoneView_.pipe, nullptr);
    vkDestroyPipelineLayout(device, phoneView_.pipeLayout, nullptr);
    phoneView_ = PhoneView{};
    PhoneNear &p = phoneNear_;
    vkDestroyPipeline(device, p.pipe, nullptr);
    vkDestroyPipelineLayout(device, p.pipeLayout, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, p.layout, nullptr);
    if (p.args)
    {
        vkDestroyBuffer(device, p.args, nullptr);
        vmaFreeMem(device, p.argsMem, nullptr);
    }
    p = PhoneNear{};
}

#ifdef __EMSCRIPTEN__
extern "C" void vkwApart(VkCommandBuffer c, int on); // web/vkwgpu/commands.cpp
extern "C" void vkwCut(VkCommandBuffer c);
extern "C" void vkwCutUploads(VkCommandBuffer c);
extern "C" void vkwWhere(float heightM, float speed, int bakes, const char *at); // web/vkwgpu/flight.h
extern "C" int vkw_frame(void);
extern "C" double vkw_slow_in(int frame, const char *pass);
#else
static void vkwApart(VkCommandBuffer, int) {}
static void vkwCut(VkCommandBuffer) {}
static void vkwCutUploads(VkCommandBuffer) {}
static void vkwWhere(float, float, int, const char *) {}
static int vkw_frame() { return 0; }
static double vkw_slow_in(int, const char *) { return 0.0; }
#endif

// `groups` in direct dispatches of at most `piece`, each with a submit to itself; `start` (a field of pc) is the piece's first thread.
void SatelliteSim::phonePieces(VkCommandBuffer cmd, VkPipelineLayout layout, uint32_t groups, uint32_t piece, void *pc, uint32_t bytes, float &start, uint32_t &count, uint32_t from, uint32_t expect)
{
    vkwApart(cmd, 1);
    for (uint32_t g = from, n; g < groups; g += n, ++count)
    {
        n = std::min(g >= expect ? std::max(piece, kEmptyPiece) : piece, groups - g);
        start = (float)(g * 64u);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, bytes, pc);
        vkCmdDispatch(cmd, n, 1, 1);
    }
    start = 0.0f;
    vkwApart(cmd, 0);
}

bool SatelliteSim::phoneRest() const { return phone::active() && phoneShort_.rest; }

// Here one submit ends and another begins, in a render pass too (its targets are written out and read back in).
void SatelliteSim::phoneCut(VkCommandBuffer cmd) const
{
    if (phoneRest())
        vkwCut(cmd);
}

// The streamed ground's: SatelliteSimTerrainClip.cpp, web/MOBILE.md "Short dispatches".
bool SatelliteSim::phoneGround() const { return phone::active() && phoneShort_.ground != 0; }
void SatelliteSim::phoneGroundCut(VkCommandBuffer cmd) const
{
    if (phoneGround())
        vkwCutUploads(cmd);
}
void SatelliteSim::phoneApart(VkCommandBuffer cmd, bool on) const
{
    if (phoneGround())
        vkwApart(cmd, on ? 1 : 0);
}
void SatelliteSim::phoneDrawCut(VkCommandBuffer cmd) const
{
    if (phoneGround())
        vkwCut(cmd);
}

// Between two passes of the sky and the blurs that take more than about 0.04 ms on a PC (web/MOBILE.md, "Short dispatches").
void SatelliteSim::phoneSkyCut(VkCommandBuffer cmd) const
{
    if (phone::active() && phoneSkyShort_)
        vkwCut(cmd);
}

// Where, when and which way: the harness's own commands, to stand there again. Only for a test's log (trace= in the page's address), else nothing.
const char *SatelliteSim::phonePlace(char *b, size_t size) const
{
    b[0] = 0;
#ifdef __EMSCRIPTEN__
    static const bool told = vkw_trace() != 0;
    if (!told)
        return b;
#endif
    std::string when = fmtUtcReadable((double)simDayJ2000 * 86400.0 + simSecInDay); // "2036-11-22 03:39:52 UTC"
    if (when.size() > 19)
        when[10] = 'T', when.resize(19), when += 'Z';
    const PhoneWater::Size &w = phoneWater_.now;
    std::snprintf(b, size, "observer lat=%.5f lon=%.5f alt=%.0f; camera az=%.1f el=%.1f fov=%.1f roll=%.1f; time set %s; in water last: %u points, %u px", obsLatDeg, obsLonDeg,
                  camEyeAltM() - 2.0, camera.azDeg, camera.elDeg, camera.fovYDeg, camera.rollDeg, when.c_str(), phoneShort_.waterPieces > 0 ? w.points : 0u, phoneShort_.waterPieces > 0 ? w.pixels : 0u);
    return b;
}

// For the flight recorder, whose lines on slow submits say where the app was: once a frame, when the ground's bakes are known.
void SatelliteSim::phoneSayWhere()
{
    if (!phone::active())
        return;
    const double now = nowS(), R = satphot::kEarthRadiusM;
    const glm::dvec3 eye = glm::normalize(glm::dvec3(obsDir)) * (R + camEyeAltM());
    const double dt = now - phoneEyeAt_;
    char at[240];
    const float speed = phoneEyeAt_ > 0.0 && dt > 1e-4 ? (float)(glm::length(eye - phoneEyeWas_) / dt) : 0.0f;
    phoneEyeWas_ = eye, phoneEyeAt_ = now;
    vkwWhere((float)camEyeAltM() - (tcGroundHeld_ ? (float)obsTerrainH : 0.0f), speed, (int)phoneShort_.groundPieces, phonePlace(at, sizeof at));
}

// Two places (ECI) with about as many satellites in sight: as high and as far north. (The Earth turns with a fast clock: 170 km in a frame at 1 h/s.)
static bool fromAlike(const glm::dvec3 &a, const glm::dvec3 &b)
{
    return std::abs(glm::length(a) - glm::length(b)) < 1.0e5 && std::abs(a.z - b.z) < 5.0e5;
}

// Do the last lengths say how long the next list is? With a clock too fast for near lists that last each frame has other satellites in sight, about
// as many as the frames before: from one place, in one direction, the clock at one speed. In a flight, following a satellite, after a leap of the
// clock or of the eye, another speed, another setting, in a quick turn they do not, and not until lengths from after it are back: then the longest
// there can be is drawn, so that no satellite is missing, also not for one frame.
void SatelliteSim::phoneListTrust(double t)
{
    PhoneList &l = phoneList_;
    const glm::mat3 look(camera.viewMatrix());
    const double height = std::max((double)obsHeightOffset, 0.0);
    const glm::dvec3 place = glm::dvec3(obsDir) * (kEarthR + height);
    const double step = t - l.t, less = std::min(std::abs(step), std::abs(l.step)), more = std::max(std::abs(step), std::abs(l.step));
    l.leapt = more > 2.0 && (step * l.step <= 0.0 || more > 4.0 * less);
    float &swung = l.swung[l.looks % 8], &went = l.went[l.looks % 8];
    swung = std::abs(camera.fovYDeg - l.fov) * 0.01745f;
    for (int i = 0; i < 3; ++i)
        swung = std::max(swung, glm::length(look[i] - l.look[i]));
    went = (float)glm::length(place - l.place);
    const float turn = std::accumulate(std::begin(l.swung), std::end(l.swung), 0.0f), way = std::accumulate(std::begin(l.went), std::end(l.went), 0.0f);
    const bool other = l.other = l.settings != l.set || std::abs((double)activeSatCount - l.roster) > activeSatCount / 16.0;
    const int why = (l.leapt ? 1 : 0) | (followActive || followFlight != 0 ? 2 : 0) | (turn > 0.05f ? 4 : 0) | (way > std::max(5.0e3, 0.1 * height) ? 8 : 0) | (other ? 16 : 0);
    if (why)
        l.why = why;
    l.doubt = why ? 20 : std::max(l.doubt - 1, 0);
    // The lit ones are those in the picture, by the exposure it has: from the dark side of the sky round to the Earth in eight frames, 36,000 km
    // up, some 40,000 were lit under the exposure still open for the dark, of 1,600 counted before: 9,361 were missing for a frame.
    const float ev = globalExposureEV(), rise = ev - *std::min_element(std::begin(l.bright), std::end(l.bright));
    l.swept = turn > 0.35f || rise > 1.0f, l.opening = rise > 0.25f;
    l.bright[l.looks % 8] = ev;
    // From the ground dusk triples them within some frames of 1 h/s, and a moonset adds some: the sky has to be as dark as one that was counted.
    const glm::vec3 up = glm::normalize(obsECI);
    l.lit = height > 1.0e5 ? glm::vec2(0.0f) : glm::vec2(std::clamp(glm::degrees(std::asin(std::clamp(glm::dot(up, sunDirECI), -1.0f, 1.0f))), -20.0f, 10.0f),
                                                         std::clamp(glm::degrees(std::asin(std::clamp(glm::dot(up, moonDirECI), -1.0f, 1.0f))), -3.0f, 15.0f));
    l.dusk = std::none_of(std::begin(l.lits), std::end(l.lits), [&](const glm::vec2 &a) { return glm::length(a - l.lit) < 2.0f; });
    l.t = t, l.step = step, l.look = look, l.fov = camera.fovYDeg, l.place = place, l.settings = l.set, l.roster = activeSatCount;
}

// How long the visible list can be in this frame: its length is known from some frames ago, an eighth is added. When that says nothing (a list
// made at once, up or down past the height without lists, a leap) the longest there is, until lengths of this place are back.
void SatelliteSim::phoneListLook(VulkanContext &ctx)
{
    PhoneList &l = phoneList_;
    // (the records in it: visibleCount has the members a merged formation's first one stands for too)
    const GpuSatListHeader *const head = static_cast<const GpuSatListHeader *>(pickedVisibleMapped);
    const uint32_t listed = head->meshCandPad[0] ? visibleCount : head->count;
    // The header here is the last finished frame's, and that of the last list made by then: while the satellites rest that is one of some frames
    // before. (Asked for by the finished frame alone it matched next to never from 14,600 km, where they rest four frames in five: the draws
    // over the lit ones did not begin, and no list was held against what had been drawn of it.)
    const PhoneList::Asked *made = nullptr;
    for (const PhoneList::Asked &a : l.asked)
        if (a.frame > l.answered && a.frame <= ctx.completedFrame() && (!made || a.frame > made->frame))
            made = &a;
    if (made)
    {
        const PhoneList::Asked &a = *made;
        l.answered = a.frame;
        for (int k = 0; k < 2; ++k)
            l.walked[k] = std::max(l.walked[k], (uint32_t)((uint64_t)listed * a.groups[k] / 256u));
        if (a.drawn != 0 && listed > a.drawn)
            ++l.cut, l.over = std::max(l.over, listed - a.drawn);
        l.held += a.drawn != 0;
        l.litNow = head->litCount;
        l.litOnes[l.looks % 8] = l.litNow;
        if (a.shown != 0 && l.litNow > a.shown)
            ++l.litCut, l.litLeft = std::max(l.litLeft, l.litNow - a.shown);
        if (a.guess != 0 && listed > a.guess) // (they grow faster than the last ones say)
            l.doubt = 20, l.why = 32, l.saved += listed <= a.drawn;
    }
    if (const uint32_t c = head->capped; l.of != VK_NULL_HANDLE && c != l.capped)
    {
        if (l.capped == 0 && c != 0) // (once: a broken number, or a graphics card that lost its place)
            Log::line("flight: the visible list's end was no number a list can have: " + std::to_string(head->cappedAt) + " of " + std::to_string(visibleCapacity()) + "; capped");
        l.capped = c;
    }
    l.now = listed;
    l.longest = std::max(l.longest, listed);
    l.lits[l.looks % 16] = made ? made->lit : glm::vec2(1000.0f);
    l.asked[ctx.frameIndex % 8] = {ctx.frameIndex, {}};
    l.asked[ctx.frameIndex % 8].lit = l.lit;
    const glm::dvec3 eye(obsECI);
    const bool whole = phoneNear_.use < 0;
    const uint32_t view = phoneView_.last < 0 ? 0u : phoneView_.list[phoneView_.last].made; // (a part of the sky with more in it)
    const bool culled = phoneView_.culled;
    const double went = glm::length(eye - l.eye), high = glm::length(eye) - kEarthR;
    // On a fast way for the height the list grows by a tenth a frame, and its length here is two frames old: half as many more, not an eighth.
    // (Boosting down through 3.4 km at 40 km/s, 0.1 s a frame: 2,660 of 35,803 were not drawn for a frame.)
    l.hasty = went > std::max(0.25 * high, 2.0e3) ? 4 : std::max(l.hasty - 1, 0);
    const bool guess = phoneShort_.guess || !phoneShort_.lists;
    const bool same = whole == l.whole && view == l.view && culled == l.culled && (went <= 5.0e5 || (guess && fromAlike(eye, l.eye)));
    const bool brief = phoneNear_.atOnce != l.atOnce || (phoneNear_.brief && !phoneShort_.lists);
    l.steady = same && brief ? l.steady + 1 : 0;
    l.lengths[l.looks % 16] = listed;
    const bool known = guess && l.steady > 20 && l.doubt == 0 && !l.dusk;  // (another list each frame, but the lengths that came back are all of such lists)
    l.jump = !same || l.other || (brief && !known) || (guess && l.leapt) ? 4 : std::max(l.jump - 1, 0);
    // (Another list of those near the eye or in the picture holds the same lit ones.)
    l.litAll = culled != l.culled || (went > 5.0e5 && !fromAlike(eye, l.eye)) || l.other || l.leapt || l.swept ? 6 : std::max(l.litAll - 1, 0);
    l.view = view, l.culled = culled;
    float &turned = l.turned[l.looks++ % 8];
    turned = 0.0f;
    if (culled)
        for (int i = 0; i < 4; ++i)
            turned = std::max(turned, glm::length(phoneView_.cullSide[i] - l.side[i])), l.side[i] = phoneView_.cullSide[i];
    l.turning = culled && std::accumulate(std::begin(l.turned), std::end(l.turned), 0.0f) > 0.01f;
    l.atOnce = phoneNear_.atOnce, l.whole = whole, l.eye = eye;
    const uint32_t share = l.hasty > 0 ? 2u : phoneView_.pixel > 0.0f ? 4u : 8u; // (a list of merged formations changes faster: one becomes ten)
    l.most = listed + listed / share + 64u; // (an eighth of a list of one is none: with every constellation off a satellite was missing for a frame)
    if (guess && brief && l.looks > 16)
    { // (the satellites are elsewhere in each frame: twice the difference between the last lengths more than the longest of them, and some for short lists)
        const auto [least, longest] = std::minmax_element(std::begin(l.lengths), std::end(l.lengths));
        const uint32_t next = std::max(*longest + *longest / share + 2u * (*longest - *least) + 8192u, 1u);
        l.asked[ctx.frameIndex % 8].guess = next;
        if (known)
            l.most = next, ++phoneShort_.guessed;
    }
    // No more than was asked about, and the lamps. In the frames after a jump all are asked about, because the new list's length is not back
    // yet: then no more than there can be, 210,000 below 40 km, else what a list of the near ones holds. (Without that a jump to another view
    // drew 1.5 million places three times over: 80 ms of an S22.)
    const uint32_t asked = std::max(phoneShort_.orbitGroups * 64u, kListMost);
    const uint32_t most = glm::length(eye) < kEarthR + 40000.0 ? kListMost : whole || (phoneNear_.back && phoneNear_.back[phoneNear_.use] > kNearCap) ? asked : std::min(asked, kNearCap + phoneShort_.records[0] + phoneShort_.records[1] + phoneShort_.records[2]);
    if (l.turning && !known) // (the picture has moved on since that count)
        l.most = std::max(l.most, std::min(phoneShort_.orbitGroups * 64u + listed / 8u, most));
    if (l.jump > 0)
        l.most = std::max(l.most, most);
    else if (known)
        l.most = std::min(l.most, std::max(most, 1u));
    l.expect = phoneShort_.guess && l.jump == 0 ? l.most : 0u;
}

// glare_cluster and water_points: their 256 groups share the list out evenly, every 16384th entry a thread, so a piece's share of the groups is
// its share of the list. As many groups (a multiple of `step`, no more than `most`) as walk `walk` entries.
uint32_t SatelliteSim::phoneListPiece(VulkanContext &ctx, int which, uint32_t walk, uint32_t step, uint32_t most)
{
    const uint32_t over = which == 0 && phoneList_.shown ? phoneList_.shown : phoneList_.most;
    if (which == 0)
        walk = walk / kOrbitPiece * phoneShort_.piece;
    const uint32_t piece = std::clamp(256u * walk / over / step * step, step, most);
    phoneList_.asked[ctx.frameIndex % 8].groups[which] = piece;
    return piece;
}

// Would points be seen to go in steps, their places a frame late every second frame? Over a pixel (of the page's, 1/360 of an S22's width)
// a frame is too much: satellites pass an eye as high as they are at any speed, a narrow field magnifies them, a meteor is quick anywhere.
// While the eye stands (stands) the pixel is one in the middle of the picture, for the nearest there can be, as it has been; in motion, where it is new
// that they rest, one anywhere in it (phoneSatWay).
bool SatelliteSim::phoneRestShows(double simDt, float pixel, bool stands)
{
    bool quick = false;
    std::vector<glm::vec4> &last = phoneRes_.fire;
    const uint32_t n = kFireMapped ? std::min(kFireCount, kFireballMax) : 0u;
    const GpuFireball *f = n ? reinterpret_cast<const GpuFireball *>(static_cast<const char *>(kFireMapped) + 16) : nullptr;
    const uint32_t had = (uint32_t)last.size();
    last.resize(n);
    // (only its own way counts: how far the eye went the draws make up for; and only what is in the picture, or can come into it by the next frame)
    const glm::dvec3 eye = phoneEye();
    const glm::vec3 went(glm::transpose(phoneEnu()) * (phoneRes_.fireEye - eye));
    phoneRes_.fireEye = eye;
    const glm::vec3 fwd = -glm::transpose(glm::mat3(camera.viewMatrix()))[2];
    const float th = std::tan(glm::radians(camera.fovYDeg) * 0.5f), edge = std::cos(std::min(std::atan(1.2f * th * std::sqrt(1.0f + phoneAspect_ * phoneAspect_)) + 0.2f, 3.1f));
    for (uint32_t i = 0; i < n; ++i)
    {
        const glm::vec3 d(f[i].dirFlare);
        const float range = std::abs(f[i].colRange.w);
        if (!quick && glm::dot(d, fwd) > edge)
            quick = i >= had || glm::length(d - glm::normalize(glm::vec3(last[i]) * last[i].w + went)) > pixel;
        last[i] = glm::vec4(d, range);
    }
    const double room = 320.0e3 - (glm::length(glm::dvec3(obsECI)) - (double)kEarthR);
    const bool   before = room >= 50.0e3 && 8.0e3 * simDt / room <= pixel;
    return quick || !(phoneShort_.moving ? (stands && before) || phoneSatWay(simDt) <= pixel : before);
}

uint32_t SatelliteSim::phoneGateStep(float cluster)
{
    const size_t n = std::size(skyGateGrid_);
    std::vector<float> &was = phoneGateWas_;
    bool moved = was.size() != n + 2 || !(std::abs(was[n] - skyGateLimMag_) <= 0.003f) || !(std::abs(was[n + 1] - cluster) <= 0.003f * was[n + 1]);
    for (size_t i = 0; i < n && !moved; ++i)
        moved = was[i] != skyGateGrid_[i] && !(std::abs(was[i] - skyGateGrid_[i]) <= 0.003f * std::abs(was[i]));
    if (moved)
    {
        was.assign(std::begin(skyGateGrid_), std::end(skyGateGrid_));
        was.push_back(skyGateLimMag_), was.push_back(cluster);
        ++phoneGateSteps_;
    }
    return phoneGateSteps_;
}

// For how many frames in a row the satellites may rest: from high above them no way they go in as many is a third of a pixel.
int SatelliteSim::phoneRestMost(double simDt, float pixel) const
{
    const double room = glm::length(glm::dvec3(obsECI)) - (double)kEarthR - 2050.0e3;
    return room > 0.0 && phoneShort_.moving ? std::clamp((int)(pixel / 3.0 / std::max(phoneSatWay(simDt), 1.0e-9)), 1, 4) : 1;
}

// The most a satellite can move in the picture in simDt by its own way (tan off the middle, as pixelAngle): along rays all over it and 0.1 rad
// round it, how near the shell they fly in is (320 to 2,050 km; what stands higher is slower and far), and what an angle is worth there, more
// towards the corners.
double SatelliteSim::phoneSatWay(double simDt) const
{
    const double r = glm::length(phoneEye()), in = (double)kEarthR + 320.0e3, out = (double)kEarthR + 2050.0e3;
    if (r >= in && r <= out)
        return 1.0e9;
    const double tv = std::tan(glm::radians((double)camera.fovYDeg) * 0.5), th = tv * std::max(phoneAspect_, 0.1f);
    const glm::dvec3 up = glm::dmat3(glm::mat3(camera.viewMatrix()))[2]; // (the view's axes in east, north, up: its third column is up)
    double most = 0.0;
    for (int y = -6; y <= 6; ++y)
        for (int x = -6; x <= 6; ++x)
        {
            const double a = x / 6.0 * (th + 0.1), b = y / 6.0 * (tv + 0.1), l2 = 1.0 + a * a + b * b;
            const double mu = glm::dot(up, glm::dvec3(a, b, -1.0)) / std::sqrt(l2), low = r * r * (1.0 - mu * mu);
            double d = -1.0;
            if (r < in)
                d = mu < 0.0 && low < (double)kEarthR * kEarthR ? -1.0 : std::sqrt(in * in - low) - r * mu;
            else if (mu < 0.0 && low < out * out)
                d = -r * mu - std::sqrt(out * out - low);
            if (d > 0.0)
                most = std::max(most, l2 / d);
        }
    return 8.2e3 * std::abs(simDt) * most;
}

// With the clock and the eye still all of the satellites should rest: where they have not for 60 frames, the log says what differs from frame
// to frame (its line in SatelliteSim.cpp), or which condition holds them, at most every 10 s.
void SatelliteSim::phoneRestSay(bool still, bool base)
{
    PhoneRestNote &n = phoneRestNote_;
    if (!still || phoneRes_.now)
    {
        n.frames = 0;
        for (PhoneRestNote::Input &e : n.in)
            e.changed = 0;
        return;
    }
    const double now = nowS();
    if (++n.frames < 60 || now - n.said < 10.0)
        return;
    n.said = now;
    std::string s;
    const auto add = [&](const std::string &w) { s += (s.empty() ? "" : ", ") + w; };
    if (!base)
    {
        if (followActive) add("a satellite is followed");
        if (meshesMove_) add("a model moves in the picture");
        if (ctx_ && ctx_->frameIndex <= censusWantFrame) add("the mirrors are counted");
        if (activeSatCount == 0) add("no satellites");
        if (s.empty()) add("their list is not for this view");
    }
    for (const PhoneRestNote::Input &e : n.in)
        if (e.changed > 1)
            add("SatelliteSim.cpp:" + std::to_string(e.line) + " (" + std::to_string(e.bytes) + " B) changed " + std::to_string(e.changed) + " times");
    if (s.empty())
        add("the list's length is not back (jump " + std::to_string(phoneList_.jump) + ", turning " + std::to_string((int)phoneList_.turning) + ")");
    Log::line("phone: clock and eye still, but the satellites did not rest for " + std::to_string(n.frames) + " frames: " + s);
}

// `gpu short check=<n>`: in a rested frame, how far each n-th satellite in the picture is drawn from where it is now (the list's place through
// phoneListView, as the draws take it, against its orbit at this frame's time).
void SatelliteSim::phoneRestCheck(double t)
{
    PhoneRestCheck &k = phoneCheck_;
    const glm::dmat3 view(glm::mat3(camera.viewMatrix())), now = glm::transpose(phoneEnu()), then = glm::transpose(k.enu);
    const glm::dmat4 list(phoneListView());
    const glm::dvec3 eye = phoneEye(), from = satOrbitLastEye_;
    const double tv = std::tan(glm::radians((double)camera.fovYDeg) * 0.5), th = tv * phoneAspect_, px = 540.0 / std::min(tv, th);
    const auto place = [](const SatOrbitState &s, double t) {
        const double a = earthRotationAngle(t), c = std::cos(a), n = std::sin(a);
        return glm::dvec3(c * s.posEci.x + n * s.posEci.y, -n * s.posEci.x + c * s.posEci.y, s.posEci.z);
    };
    ++k.frames;
    for (size_t i = 0; i < std::min<size_t>(activeSatCount, satOrbits.size()); i += (size_t)k.every)
    {
        const SatOrbitElems el = orbitElemsOf(satOrbits[i]);
        const glm::dvec3 p = place(satOrbitStateAt(el, t), t), to = p - eye;
        const glm::dvec3 c = view * (now * to);
        if (c.z >= 0.0 || std::abs(c.x) > -c.z * th || std::abs(c.y) > -c.z * tv)
            continue;
        const double along = -glm::dot(eye, to) / glm::dot(to, to); // (behind the Earth)
        if (along > 0.0 && along < 1.0 && glm::length(eye + along * to) < (double)kEarthR)
            continue;
        const glm::dvec3 there = place(satOrbitStateAt(el, k.listT), k.listT) - from, was = then * there, b = k.view * was;
        const double range = glm::length(was), slack = kCullSlack * range + 60.0e3; // (sat_orbit.comp pictureHas)
        const double by = -glm::dot(from, there) / glm::dot(there, there), ext = atmExtinctionMag(eye, glm::normalize(to), glm::length(to), (double)extinctionCoeff);
        const bool aside = std::abs(b.x) > -b.z * th + slack * std::hypot(1.0, th) || std::abs(b.y) > -b.z * tv + slack * std::hypot(1.0, tv);
        const bool hidden = by > 0.0 && by < 1.0 && glm::length(from + by * there) < (double)kEarthR;
        k.out[0] += aside, k.out[1] += hidden, k.out[2] += (aside || hidden) && ext < 8.0;
        if (hidden)
            k.outExt = std::min(k.outExt, ext);
        const glm::dvec4 d = list * glm::dvec4(was / range, 1.0 / range);
        const double off = d.z < 0.0 ? px * std::hypot(c.x / c.z - d.x / d.z, c.y / c.z - d.y / d.z) : 1.0e9;
        ++k.seen;
        k.over[0] += off > 0.5, k.over[1] += off > 1.0, k.over[2] += off > 3.0;
        if (off > k.most)
            k.most = off, k.mostRange = glm::length(to), k.mostR = std::hypot(c.x, c.y) / -c.z, k.mostSat = (int)i;
    }
}

// How much higher (m) over the Earth's edge a satellite's line of sight can be now than when the list was made, age s ago: one behind the Earth
// then is not in it. The air takes 8 magnitudes from one 2 km over it. (From the eye to the edge L, from there to the satellite D.)
double SatelliteSim::phoneRimWay(double age, const glm::dvec3 &went) const
{
    const glm::dvec3 eye = phoneEye(), up = glm::normalize(eye);
    const double Re = (double)kEarthR, r = std::max(glm::length(eye), Re + 1.0), L = std::sqrt(r * r - Re * Re);
    const double rise = std::abs(glm::dot(went, up)), level = glm::length(went - glm::dot(went, up) * up);
    double most = 0.0;
    for (const double h : {320.0e3, 2050.0e3})
    {
        const double D = std::sqrt((Re + h) * (Re + h) - Re * Re);
        most = std::max(most, ((rise * Re + level * L) / r * D + 8.0e3 * std::abs(age) * D / (Re + h) * L) / (L + D));
    }
    return most;
}

// How near a satellite can be: the roster flies between 320 and 2,000 km up (what stands higher is few and far).
double SatelliteSim::phoneSatRoom() const
{
    const double h = glm::length(glm::dvec3(obsECI)) - (double)kEarthR;
    return phoneShort_.moving ? std::max(320.0e3 - h, h - 2050.0e3) : 320.0e3 - h;
}
glm::dvec3 SatelliteSim::phoneEye() const { return glm::normalize(camEyeDir) * ((double)kEarthR + (double)std::max(obsTerrainH, obsHeightOffset)); }
// East, north and up at the eye: the directions the visible list's are in.
glm::dmat3 SatelliteSim::phoneEnu() const
{
    const glm::dvec3 up = glm::normalize(camEyeDir), east = glm::normalize(glm::dvec3(-up.y, up.x, 1e-12));
    return glm::dmat3(east, glm::cross(up, east), up);
}
// In a frame the satellites rest, the list holds directions and distances from where the eye was. The draws take a place as
// view * (direction, 1 / distance): with the eye's way since then in the last column each thing on the Earth stands where it is seen from here,
// and a satellite is out by its own way in one frame, as in any rested frame. turned: east, north and up have turned with the way as well (2 of an
// S22's pixels in 12 km), and the directions are the old ones.
glm::mat4 SatelliteSim::phoneListView(bool turned) const
{
    glm::mat4 v = camera.viewMatrix();
    if (!phoneRes_.now || !phone::active())
        return v;
    const glm::dmat3 now = glm::transpose(phoneEnu()), view = glm::dmat3(glm::mat3(v));
    if (turned)
        v = glm::mat4(glm::mat3(view * now * phoneCheck_.enu));
    v[3] = glm::vec4(glm::vec3(view * now * (satOrbitLastEye_ - phoneEye())), 1.0f);
    return v;
}

void SatelliteSim::createPhoneListTail(VulkanContext &ctx)
{
    PhoneList &l = phoneList_;
    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1, li.pSetLayouts = &descLayout;
    li.pushConstantRangeCount = 1, li.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &li, nullptr, &l.tailLayout);
    VkShaderModule mod = ctx.loadShader("shaders/phone_list_tail.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = l.tailLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &l.tail) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the phone's list tail pipeline");
    vkDestroyShaderModule(ctx.device, mod, nullptr);
}

// After the last pass that adds to the list. What the draws go over, and nothing left behind the list's end.
void SatelliteSim::phoneListTail(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneList &l = phoneList_;
    l.drawn = 0;
    if (!l.tail || !phoneRest())
    {
        l.of = VK_NULL_HANDLE; // (the ends are not kept meanwhile)
        return;
    }
    const uint32_t room = visibleCapacity(), all = l.of != satVisibleBuf ? room : 0u;
    l.of = satVisibleBuf;
    l.drawn = std::min(l.most, room);
    l.asked[ctx.frameIndex % 8].drawn = l.drawn;
    // How far it may have to go: with nothing special in either list less than their two eighths.
    const uint32_t far = all ? all : l.jump > 0 || l.turning || l.was > l.drawn + kDrawWalk / 2u ? std::max(l.was, 1u) : 1u;
    l.was = l.drawn;
    const uint32_t piece = std::clamp((uint32_t)(256ull * kTailWalk / far) / 4u * 4u, 4u, 256u);
    struct { uint32_t first, turn, all, room; } pc{0, l.turn, all, room};
    l.turn ^= 1u;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, l.tail);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, l.tailLayout, 0, 1, &descSet, 0, nullptr);
    l.tailPieces = 0;
    for (uint32_t g = 0; g < 256u; g += piece, ++l.tailPieces)
    {
        if (piece < 256u)
            phoneCut(cmd);
        pc.first = g * 64u;
        vkCmdPushConstants(cmd, l.tailLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, std::min(piece, 256u - g), 1, 1);
    }
}

uint32_t SatelliteSim::visibleRecords() const { return visibleCapacity() + (phone::active() ? kLitRoom : 0u); }

// The satellites, lamps and heads with light to draw once more, behind the visible list: some ten thousand among hundreds of thousands (the others,
// in shadow or too faint, stay in the list as dark records), and points, bloom, glare and its grid had to turn each of those away. After the orbit pass,
// before the first pass that adds to them. How many there are is known some frames later (phoneListLook), so more are drawn, in motion three times as
// many; what lies between is dark. Where the last lengths say nothing, or they are more than half the room, the draws go over the list itself.
void SatelliteSim::phoneLit(VkCommandBuffer cmd)
{
    PhoneList &l = phoneList_;
    const uint32_t most = *std::max_element(std::begin(l.litOnes), std::end(l.litOnes));
    l.litWide = most > (l.litWide ? kLitRoom * 2u / 5u : kLitRoom / 2u);
    const bool count = phoneShort_.lit && phoneRest() && phoneShort_.draws != 0 && (citySpritePhone_ || citySpritePipeline == VK_NULL_HANDLE);
    if (!count)
        l.litAll = 6;
    // (`loose`: the picture, the place or the clock move on faster than lengths come back)
    const bool loose = l.turning || l.opening || l.hasty > 0 || l.doubt > 0 || l.jump > 0;
    const uint32_t least = *std::min_element(std::begin(l.litOnes), std::end(l.litOnes));
    l.shown = !count || l.litWide || l.litAll > 0 || l.dusk ? 0u : std::min({loose ? 3u * most + 24576u : most + most / 4u + 2u * (most - least) + 8192u, l.most, kLitRoom});
    l.asked[ctx_->frameIndex % 8].shown = l.shown;
    const uint32_t head[4] = {0u, visibleCapacity(), count ? kLitRoom : 0u, l.shown ? 1u : 0u};
    static_assert(offsetof(GpuSatListHeader, litCount) == 32 + 4 * 5016 && offsetof(GpuSatListHeader, litCount) == offsetof(GpuSatListHeader, meshCand) + sizeof(GpuSatListHeader::meshCand) + 4 * 904);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdUpdateBuffer(cmd, satListBuf, offsetof(GpuSatListHeader, litCount), sizeof(head), head);
    if (l.shown)
        vkCmdFillBuffer(cmd, satVisibleBuf, sizeof(GpuSatVisible) * (VkDeviceSize)visibleCapacity(), sizeof(GpuSatVisible) * (VkDeviceSize)l.shown, 0u);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// The points of the visible list, in the list's order either way; or its lit ones.
void SatelliteSim::phoneListDraw(VkCommandBuffer cmd, bool cuts)
{
    PhoneList &l = phoneList_;
    if (!phoneRest() || phoneShort_.draws == 0 || l.drawn == 0)
    {
        vkCmdDrawIndirect(cmd, satListBuf, offsetof(GpuSatListHeader, drawVertexCount), 1, 0);
        return;
    }
    const uint32_t from = l.shown ? visibleCapacity() : 0u, n = l.shown ? l.shown : l.drawn;
    l.ranges = 0;
    for (uint32_t at = 0; at < n; at += kDrawWalk, ++l.ranges)
    {
        if (at != 0 && cuts && phoneShort_.draws == 2)
            phoneCut(cmd);
        vkCmdDraw(cmd, std::min(kDrawWalk, n - at), 1, from + at, 0);
    }
}

// The points in water: the lengths that came back, how far this frame's draw goes. Twice the longest of the last eight and a margin; the whole
// buffer after a jump. What a longer list has over that is missing for the few frames until its length is back.
bool SatelliteSim::phoneWaterDirect() const { return phoneRest() && phoneShort_.draws != 0; }
void SatelliteSim::phoneWaterLook(VulkanContext &ctx)
{
    PhoneWater &w = phoneWater_;
    if (const PhoneWater::Asked &a = w.asked[ctx.completedFrame() % 8]; a.frame != 0 && a.frame == ctx.completedFrame() && phoneNear_.back)
    {
        const uint32_t *b0 = phoneNear_.back + 16;
        w.now = {std::min(b0[0], kMaxWaterPoints), b0[1] * 16u, b0[2], b0[3]};
        w.seen[w.looks++ % 8] = w.now.points;
        for (PhoneWater::Size *s : {&w.line, &w.most})
            s->points = std::max(s->points, w.now.points), s->pixels = std::max(s->pixels, w.now.pixels),
            s->none = std::max(s->none, w.now.none), s->held = std::max(s->held, w.now.held);
        if (const double ms = vkw_slow_in(a.page, "water_points.frag"); ms > 0.0) // (a broken list, or a driver that stood still? Its lengths are here only now)
        {
            char b[240];
            std::snprintf(b, sizeof b, "flight: slow: the points in water of frame %d, whose submit took %.0f ms: %u points, %u px, %u of no number, %u held back; drawn to %u",
                          a.page, ms, b0[0], w.now.pixels, w.now.none, w.now.held, a.drawn);
            Log::line(b);
        }
        if (a.drawn != 0 && w.now.points > a.drawn)
            ++w.cut, w.over = std::max(w.over, w.now.points - a.drawn);
    }
    w.all = w.last + 1 != ctx.frameIndex || phoneList_.jump > 0 ? 6 : std::max(w.all - 1, 0);
    w.last = ctx.frameIndex;
    w.drawn = !phoneWaterDirect() ? 0u : w.all > 0 ? kMaxWaterPoints : std::min(2u * *std::max_element(std::begin(w.seen), std::end(w.seen)) + 4096u, kMaxWaterPoints);
    w.asked[ctx.frameIndex % 8] = {ctx.frameIndex, w.drawn, vkw_frame()};
}

// One block of a level's lamps, in as many rows of groups at a time as a piece may have.
void SatelliteSim::phoneCityRecord(VkCommandBuffer cmd, CitySpritePC &c, const std::array<int, 4> &b)
{
    const uint32_t w = (uint32_t)(b[2] - b[0]), h = (uint32_t)(b[3] - b[1]), rows = phoneRest() ? std::max(kCityPiece / w, 1u) : h;
    for (uint32_t y = 0; y < h; y += rows, ++phoneShort_.cityPieces)
    {
        if (phoneShort_.cityPieces > 0 || kFireCount > 0) // (the first: only buffer fills stand before it)
            phoneCut(cmd);
        c.at[0] = b[0] * 16, c.at[1] = (b[1] + (int)y) * 16;
        vkCmdPushConstants(cmd, citySpritePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        vkCmdDispatch(cmd, w, std::min(rows, h - y), 1);
    }
    c.at[0] = c.at[1] = 0;
}

// How long the list made under `serial` can be at most, from an earlier one whose length has come back; ~0 = not to say. A satellite
// is in a list when its direction from the Earth's centre is within lim = w + (its own horizon) + (its motion) * window of the eye's. Between
// the two makings it went at most kFastest a second and the eye's direction turned by `turn`: all of the new list were within
// (new w - old w) + turn + kFastest * (time + longer window) of the old one, and those within `ring` of it were counted.
// About how long a near list for one frame is, where nothing bounds it: by the last ones made from about here. It only says how to cut the pass over
// it into submits: what lies behind this is asked too. 0: nothing to go by.
uint32_t SatelliteSim::nearExpect() const
{
    const PhoneNear &p = phoneNear_;
    uint32_t n = 0, least = ~0u, longest = 0;
    if (phoneList_.doubt > 0)
        return 0u; // (phoneListTrust: a longer one than expected would go in long pieces)
    for (const PhoneNear::Length &l : p.lengths)
        if (l.serial != 0 && p.serial - l.serial < 14 && fromAlike(p.eye, p.madeAt[l.serial % 16]))
            ++n, least = std::min(least, l.n), longest = std::max(longest, l.n);
    return n >= 3 ? longest + longest / 8u + 2u * (longest - least) : 0u;
}

uint32_t SatelliteSim::nearBound(uint32_t serial) const
{
    const PhoneNear &p = phoneNear_;
    const PhoneNear::Made &a = p.was[serial % 16];
    uint32_t best = ~0u;
    if (!p.back || a.serial != serial)
        return best;
    constexpr double kFastest = 0.00125; // rad/s: a circular orbit at the ground
    for (int k = 0; k < 2; ++k)
    {
        const uint32_t s = p.back[2 + k];
        const PhoneNear::Made &b = p.was[s % 16];
        if (s == 0 || b.serial != s || b.gen != a.gen || b.roster != a.roster || (double)a.deadMost > (double)b.dead + kNearDead)
            continue;
        double need = 0.0;
        for (int i = 0; i < kNearSlices; ++i)
        {
            const double turn = std::acos(std::clamp(glm::dot(a.up[i], b.up[i]), -1.0, 1.0));
            need = std::max(need, a.w[i] - b.w[i] + turn + kFastest * std::max(0.0, std::abs(a.t[i] - b.t[i]) + a.window - b.window));
        }
        if (need + 0.002 <= b.ring)
            best = std::min(best, p.back[k] + p.back[12 + k]);
    }
    return best;
}

// ── The satellites in the picture (sat_view.comp) ───────────────────────────────────────────────────────────────────
// Where nothing but what is seen counts: a phone's small sky takes neither the glow nor the glints of satellites elsewhere, the mirrors that
// light the ground are in every list, and those that water can mirror into the picture are (phoneViewWater).
bool SatelliteSim::phoneViewMay() const
{
    return phone::active() && phoneView_.on && phoneView_.pipe && (phoneView_.wet || phoneViewWater().x <= 0.0f) && (phoneSkyOn() || potatoSkyOn()) && !phoneCullsOff();
}

// Where water mirrors satellites (night, below 40 km: recordWaterPoints): x = the tangent, up the picture, out to which water_points.comp
// draws the glints of one (its `reach`, for the open sea's waves, the roughest there are), y = the eye's height over the lowest water (m). 0 = it does not.
// Both a step up, or a list would be made for every metre climbed.
glm::vec2 SatelliteSim::phoneViewWater() const
{
    const float h = std::max({obsTerrainH, obsHeightOffset, 0.0f});
    if (!waterPointsOn || waterPointsComp == VK_NULL_HANDLE || sunDirENU.w >= 0.0f || h >= 40000.0f)
        return glm::vec2(0.0f);
    const auto step = [](float v, float ratio) { return std::pow(ratio, std::ceil(std::log(v) / std::log(ratio))); };
    const float tanHalf = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    return {step(1.02f * (1.05f * tanHalf + 4.0f * std::sqrt(0.5f * waterSlopeVar(1.0f))), 1.1f), step(h + 100.0f, 1.25f)};
}

// The same question for sat_orbit.comp itself, about each satellite and launch record it works on (pictureHas).
void SatelliteSim::phoneViewHeader(GpuSatTypeHeader &h)
{
    phoneView_.cull = phoneViewMay() && satOcclusionMode() == 0;
    phoneView_.water = phoneViewWater();
    phoneView_.pixel = phoneView_.merge && phoneView_.cull && phoneShort_.on && h.formationMerge >= 1.0f ? h.pixelAngle : 0.0f;
    if (satOcclusionMode() == 0) // (what it is for does not run: below 0, sat_orbit.comp leaves a merged formation to its first member)
        h.occExtinctCoeff = phoneView_.pixel > 0.0f ? -1.0f : 0.0f;
    if (!phoneView_.cull)
        return;
    const glm::mat4 V = camera.viewMatrix(); // ENU -> camera
    const auto row = [&](int r) { return glm::vec3(V[0][r], V[1][r], V[2][r]); };
    const float th = kViewWide * std::tan(glm::radians(camera.fovYDeg) * 0.5f), tw = th * phoneAspect_;
    const float ch = 1.0f / std::sqrt(1.0f + th * th), cw = 1.0f / std::sqrt(1.0f + tw * tw);
    h.occViewR = glm::vec4(row(0) * cw, tw * cw);
    h.occViewU = glm::vec4(row(1) * ch, th * ch);
    h.occViewF = glm::vec4(-row(2), 2.0f + kCullSlack);
    h.occSkyFactor = phoneView_.water.x, h.occlusionFluxFloor = phoneView_.water.y;
}

void SatelliteSim::phoneViewSides(const SatOrbitPC &orbit, glm::vec3 (&side)[4]) const
{
    const glm::mat4 V = camera.viewMatrix(); // ENU -> camera
    const auto eci = [&](int row) { return V[0][row] * glm::vec3(orbit.enuX) + V[1][row] * glm::vec3(orbit.enuY) + V[2][row] * glm::vec3(orbit.enuZ); };
    const glm::vec3 r = eci(0), u = eci(1), f = -eci(2);
    const float th = kViewWide * std::tan(glm::radians(camera.fovYDeg) * 0.5f), tw = th * phoneAspect_;
    side[0] = glm::normalize(f * tw - r), side[1] = glm::normalize(f * tw + r);
    side[2] = glm::normalize(f * th - u), side[3] = glm::normalize(f * th + u);
}

double SatelliteSim::phoneViewSpent(const PhoneView::List &l, const glm::vec3 (&side)[4], const glm::dvec3 &eye, double t) const
{
    if (l.keep[0] != selectedSatIndex || l.keep[1] != (followActive ? followSatIndex : -1))
        return 2.0;
    // (8 km/s: no roster orbit is faster)
    double s = (8000.0 * std::abs(t - l.t) + glm::length(eye - l.eye)) / l.metres;
    for (int i = 0; i < 4; ++i)
        s = std::max(s, (double)glm::length(side[i] - l.side[i]) / l.slack);
    for (int i = 0; i < kNearSlices && !l.all; ++i)
        if (std::abs(t - l.from.t[i]) > l.from.window || glm::length(eye - l.from.eye[i]) > l.from.reach)
            return 2.0;
    if (l.pixel > 0.0f)
    { // (narrower than that, or every member wanted again: some are missing in it)
        if (phoneView_.pixel < l.pixel)
            return 2.0;
        s = std::max(s, phoneView_.pixel < l.pixel * 1.1f ? 0.45 : 0.0);
    }
    const glm::vec2 w = phoneViewWater();
    if (w.x > l.water.x || w.y > l.water.y)
        return 2.0;
    if (w.x * 1.1f > l.water.x || w.y * 1.25f > l.water.y) // (the next step up would be too much)
        s = std::max(s, w.x > 0.0f ? 0.45 : 0.0);
    return s;
}

bool SatelliteSim::phoneViewHolds(const SatOrbitPC &orbit) const
{
    if (phoneView_.last < 0 && !phoneView_.culled)
        return true;
    glm::vec3 side[4];
    phoneViewSides(orbit, side);
    if (phoneView_.culled)
        for (int i = 0; i < 4; ++i)
            if (glm::length(side[i] - phoneView_.cullSide[i]) > 0.9f * kCullSlack)
                return false;
    if (const glm::vec2 w = phoneViewWater(); phoneView_.culled && (w.x > phoneView_.cullWater.x || w.y > phoneView_.cullWater.y))
        return false;
    if (phoneView_.last < 0)
        return phoneViewMay();
    return phoneViewMay() && phoneViewSpent(phoneView_.list[phoneView_.last], side, glm::dvec3(obsECI), (double)simDayJ2000 * 86400.0 + simSecInDay) <= 1.0;
}

// The near list at `src` with its `n` satellites (kAllSats: the whole roster): true = a list of those in the picture instead, at `base`. Makes the next one where the last has
// spent 40% of its room; it is used once its length is back, so every dispatch over it is a direct one.
bool SatelliteSim::phoneViewDispatch(VkCommandBuffer cmd, const SatOrbitPC &orbit, uint32_t src, uint32_t n, uint32_t &base, uint32_t &count)
{
    PhoneView &v = phoneView_;
    PhoneNear &p = phoneNear_;
    v.last = -1;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dvec3 eye(obsECI);
    glm::vec3 side[4];
    phoneViewSides(orbit, side);
    double turned = 0.0;
    for (int i = 0; i < 4; ++i)
        turned = std::max(turned, (double)glm::length(side[i] - v.side[i])), v.side[i] = side[i];
    const double moved = 8000.0 * std::abs(t - v.t) + glm::length(eye - v.eye);
    v.t = t, v.eye = eye;
    if (v.rest > 0)
        --v.rest;
    const bool all = src == kAllSats;
    if (!phoneViewMay() || v.on != 1 || !p.back || n < kViewLeast || (!all && (n > kNearCap || p.use < 0)) || v.rest > 0)
    {
        v.use = v.build = -1, ++v.frames[1];
        return false;
    }
    const uint32_t at[2] = {visibleCapacity() + 2 * (kNearCap + 64) + 32, visibleCapacity() + 2 * (kNearCap + 64) + kViewCap + 96};
    if (v.build >= 0 && p.back[22 + v.build] == v.list[v.build].made)
    {
        const bool fits = p.back[20 + v.build] <= kViewCap;
        v.use = fits ? v.build : -1, v.rest = fits ? 0 : 60, v.build = -1;
    }
    const double spent = v.use >= 0 ? phoneViewSpent(v.list[v.use], side, eye, t) : 2.0;
    if (spent > 1.0)
        v.use = -1;
    // Room for ten frames like the last one: some until the length is back, the rest in use.
    // (High up everything is far: a list with more room in it is hardly longer and lasts, for it asks the whole roster.)
    const double high = all ? glm::length(eye) - (double)kEarthR : 0.0;
    const double slack = std::max(10.0 * turned, 0.12), metres = std::max({10.0 * moved, 60.0e3, 0.02 * high});
    if (v.build < 0 && v.rest == 0 && slack < 0.5 && metres < std::max(6.0e5, 0.15 * high) && (spent > 0.4 || v.list[v.use].slack > 2.5 * slack))
    {
        const int k = v.use == 0 ? 1 : 0;
        PhoneView::List &l = v.list[k];
        std::copy(std::begin(side), std::end(side), std::begin(l.side));
        l.eye = eye, l.t = t, l.slack = slack, l.metres = metres, l.all = all, l.pixel = v.pixel * 0.8f;
        if (!all)
            l.from = p.list[p.use];
        l.keep[0] = selectedSatIndex, l.keep[1] = followActive ? followSatIndex : -1;
        l.water = phoneViewWater() * glm::vec2(1.22f, 1.57f); // (two steps up)
        l.made = ++v.serial;
        v.build = k, ++v.made;
        const auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to, VkAccessFlags reads) {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, wrote, reads};
            vkCmdPipelineBarrier(cmd, from, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
        };
        constexpr VkPipelineStageFlags kComp = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr VkAccessFlags kRW = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        const uint32_t zero = 0;
        barrier(kComp, kRW, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdUpdateBuffer(cmd, p.args, 64u + 4u * (uint32_t)k, 4, &zero);
        vkCmdUpdateBuffer(cmd, p.args, 64u + 4u * (uint32_t)(2 + k), 4, &zero);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, kComp, kRW);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v.pipeLayout, 0, 1, &p.set, 0, nullptr);
        SatViewPC c{};
        for (int i = 0; i < 4; ++i)
            c.side[i] = glm::vec4(side[i], i < 2 ? l.water[i] : 0.0f);
        c.eye = glm::vec3(eye), c.deltaT = orbit.deltaT;
        c.base = at[k], c.far = l.pixel > 0.0f ? 1.0f / l.pixel : 0.0f, c.src = src, c.which = (uint32_t)k;
        c.deadBefore = (int32_t)std::clamp(std::ceil(t - kesslerEpoch() + (all ? metres / 8000.0 + 1.0 : l.from.window)), -2147483000.0, 2147483000.0);
        c.keep[0] = l.keep[0], c.keep[1] = l.keep[1];
        c.slack = (float)slack * 1.02f, c.metres = (float)(metres * 1.02 + 2000.0); // (a formation's few km; the floats)
        vkwApart(cmd, 1);
        for (c.first = 0; c.first < n; c.first = c.end, ++phoneShort_.nearPieces)
        {
            c.end = std::min(c.first + phoneShort_.piece * 4u * 64u, n);
            vkCmdPushConstants(cmd, v.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
            vkCmdDispatch(cmd, (c.end - c.first + 63u) / 64u, 1, 1);
        }
        vkwApart(cmd, 0);
        barrier(kComp, kRW, kComp, kRW);
        c.finish = l.made;
        vkCmdPushConstants(cmd, v.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        vkCmdDispatch(cmd, 1, 1, 1);
        barrier(kComp, kRW, kComp, kRW);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeLayout, 0, 1, &orbitDescSet, 0, nullptr);
    }
    if (v.use < 0)
    {
        ++v.frames[1];
        return false;
    }
    v.last = v.use, ++v.frames[0];
    base = at[v.use], count = p.back[20 + v.use];
    return true;
}

// sat_orbit.comp over the satellites that can be seen from here, and over the launch and Kessler records (their orbits change
// under way: always all of them). A list holds for `window` seconds and `reach` metres; past 35% of either the next one is
// begun, an eighth of the roster a frame. A jump of the clock or the eye leaves none: then all of it is made in this frame,
// before it is used. The satellites, their light and their flares are the same as without lists: sat_orbit.comp still
// decides about each. False: nothing recorded (no lists here).
// With slots (phoneSlotsMode) every dispatch is a direct one, so the list's length has to come back first: a list made in time is used
// from when it has, one that was needed at once gets room for all it could hold (the shader looks at the length). So it is with
// phoneShort_, the way phones go: the same shader and lists as with one indirect dispatch, in short direct ones.
bool SatelliteSim::phoneOrbitDispatch(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &orbit)
{
    PhoneNear &p = phoneNear_;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay, rEye = glm::length(glm::dvec3(obsECI));
    const glm::dvec3 eye(obsECI);
    const double dt = std::abs(t - p.t), step = glm::length(eye - p.eye);
    const double turned = std::acos(std::clamp(glm::dot(eye / rEye, p.eye / std::max(glm::length(p.eye), 1.0)), -1.0, 1.0));
    p.t = t, p.eye = eye;
    if (phoneShort_.holdMs > 0.0f)
    { // (a test: a slow phone's frame)
        const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
        while (now() - phoneShort_.heldAt < phoneShort_.holdMs)
            std::this_thread::yield();
        phoneShort_.heldAt = now();
    }
    if (p.back)
        for (int k = 0; k < 2; ++k)
        { // A length that has come back: was enough worked through?
            PhoneNear::Made &m = p.was[p.back[2 + k] % 16];
            if (p.back[2 + k] == 0 || m.serial != p.back[2 + k] || m.looked || m.threads == 0)
                continue;
            m.looked = true, ++phoneShort_.looked;
            p.lengths[m.serial % 8] = {m.serial, p.back[k]};
            if (m.threads < (p.back[k] <= kNearCap ? p.back[k] : m.roster) && ++phoneShort_.missed <= 5)
                Log::line("near list " + std::to_string(m.serial) + ": " + std::to_string(p.back[k]) + " satellites, worked through with room for " + std::to_string(m.threads));
        }
    const int slots = phoneSlotsMode();
    const bool pieces = phoneShort_.on && slots == 0, direct = pieces || slots != 0;
    phoneShort_.orbitGroups = phoneShort_.orbitPieces = phoneShort_.nearPieces = 0;
    phoneView_.last = -1;
    phoneView_.culled = phoneView_.cull;
    if (phoneView_.culled)
        phoneViewSides(orbit, phoneView_.cullSide);
    phoneView_.cullWater = phoneView_.water;
    const auto inPieces = [&](SatOrbitPC c, uint32_t threads, uint32_t expect = 0) {
        const uint32_t groups = (threads + 63) / 64;
        phonePieces(cmd, orbitPipeLayout, groups, phoneShort_.piece, &c, sizeof(c), c.enuX.w, phoneShort_.orbitPieces, 0, expect ? (expect + 63) / 64 : UINT32_MAX);
        phoneShort_.orbitGroups += groups;
    };
    struct Part { uint32_t mask, threads, satCount; };
    std::array<Part, 3> parts;
    size_t nParts = 0;
    const auto placed = [&]() {
        uint32_t places = 0, at = 0;
        for (size_t k = 0; k < nParts; ++k)
            places += (parts[k].threads + 63) & ~63u;
        const uint32_t cap = visibleCapacity() & ~63u;
        PhoneSlots &q = phoneSlots_;
        const float share = q.places ? (float)q.filled / (float)q.places : 1.0f;
        const bool move = (slots == 2 || (slots == 3 && share < (q.moved ? 0.55f : 0.45f))) && places <= cap / 2;
        const uint32_t from = move ? cap - places : 0;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, q.orbit);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeLayout, 0, 1, &orbitDescSet, 0, nullptr);
        for (size_t k = 0; k < nParts; ++k)
        {
            SatOrbitPC c = orbit;
            c.padMask0 = parts[k].mask, c.satCount = parts[k].satCount;
            c.enuX.w = (float)(from + at), c.enuY.w = move ? 1.0f : 0.0f;
            vkCmdPushConstants(cmd, orbitPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
            vkCmdDispatch(cmd, (parts[k].threads + 63) / 64, 1, 1);
            at += (parts[k].threads + 63) & ~63u;
        }
        phoneSlotsFinish(cmd, orbit, places, from);
    };
    SatOrbitPC c = orbit;
    // (the launch records up to the last in use: 34,000 satellites on their way up or down among 60,000 places in December 2040; then the meshes' own at the block's end and the Kessler pool)
    const uint32_t shared = std::min(launchSlotsShared(), launchGpuTop_), last = std::min(launchSlotsShared(), kLaunchCap);
    const auto records = [&](uint32_t from, uint32_t n) {
        c.padMask0 = 0x80000000u | (activeSatCount + from);
        c.satCount = std::min(orbit.satCount, activeSatCount + from + n);
        if (slots)
        {
            parts[nParts++] = {c.padMask0, n, c.satCount};
            return;
        }
        if (pieces)
            return inPieces(c, n);
        vkCmdPushConstants(cmd, orbitPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        vkCmdDispatch(cmd, (n + 63) / 64, 1, 1);
    };
    const auto others = [&]() {
        if (shared > 0)
            records(0, shared);
        // The prebaked story's records (hundreds of thousands) are only read while one of them flies.
        const int32_t scen = (int32_t)std::clamp(std::floor(t - kesslerEpoch()), -2147483000.0, 2147483000.0);
        const uint32_t pool = scen >= kPoolSpan_[0] - 1 && scen <= kPoolSpan_[1] ? kPoolGpu : 0u, own = kLaunchCap - last;
        phoneShort_.records[0] = shared, phoneShort_.records[1] = own, phoneShort_.records[2] = pool;
        if (own + pool > 0)
            records(last, own + pool);
    };
    // (from high up most of them are in sight)
    // (On a PC up to 100 km: 0.6 of 3.0 ms on the ground, nothing measured from 300 km up, where most of what is worked through can be seen.)
    constexpr double kDesktopTop = 1.0e5;
    if (!p.pipe || !satNearListOn() || phoneCullsOff() || activeSatCount < 50000 ||
        rEye > kEarthR + (!phone::active() ? kDesktopTop : phoneShort_.moving ? phoneShort_.listsTo : 3.0e6))
    {
        p.use = p.build = -1, p.brief = p.stale = false;
        if (uint32_t in = 0, some = 0; pieces && phoneView_.high && p.pipe && !phoneCullsOff() && activeSatCount >= 50000 && phoneViewDispatch(cmd, orbit, kAllSats, activeSatCount, in, some))
        { // (but a third of them in the picture, and most of those in formations that are one point: sat_view.comp)
            c.padMask0 = in;
            inPieces(c, some);
            others();
            return true;
        }
        if (pieces)
        {
            inPieces(orbit, poolIdx0() + kPoolGpu);
            return true;
        }
        if (slots == 0 && (phone::active() || !satNearList))
            return false;
        if (slots == 0)
        { // (the whole roster, and of the other records those that can fly now)
            c.satCount = activeSatCount;
            vkCmdPushConstants(cmd, orbitPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
            vkCmdDispatch(cmd, (activeSatCount + 63) / 64, 1, 1);
            others();
            return true;
        }
        parts[nParts++] = {0u, poolIdx0() + kPoolGpu, orbit.satCount};
        placed();
        return true;
    }
    const auto known = [&](int k) { return p.back && p.made_[k] != 0 && p.back[2 + k] == p.made_[k]; };
    const auto waiting = [&]() { return p.build >= 0 && p.slice == kNearSlices; };
    if (waiting() && (!direct || known(p.build)))
        p.use = p.build, p.build = -1;
    const uint32_t base[2] = {visibleCapacity() + 32, visibleCapacity() + kNearCap + 96};
    const auto spent = [&](const PhoneNear::List &l) {
        double s = 0.0;
        for (int i = 0; i < kNearSlices; ++i)
            s = std::max({s, std::abs(t - l.t[i]) / l.window, glm::length(eye - l.eye[i]) / l.reach});
        return s;
    };
    const auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to, VkAccessFlags reads) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, wrote, reads};
        vkCmdPipelineBarrier(cmd, from, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
    };
    constexpr VkPipelineStageFlags kComp = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    constexpr VkAccessFlags kRW = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    bool jumped = false;
    int began = 0; // the first of the slices made in this frame
    float ring = 0.0f;
    const auto dispatch = [&](int k, uint32_t first, uint32_t end, bool finish) {
        const PhoneNear::List &l = p.list[k];
        SatNearPC c{};
        c.limbR = kEarthR * 0.99995f; // (sat_orbit.comp's own horizon stands 0.01 rad under the level at the ground)
        c.up = glm::vec4(glm::vec3(eye / rEye), (float)(std::acos(std::min((double)c.limbR / (rEye + l.reach), 1.0)) + l.reach / rEye + 0.004));
        c.deltaT = orbit.deltaT;
        c.window = (float)l.window;
        c.deadBefore = (int32_t)std::clamp(std::ceil(t - kesslerEpoch() + l.window), -2147483000.0, 2147483000.0);
        c.first = first, c.end = end;
        c.base = base[k], c.cap = kNearCap, c.which = (uint32_t)k, c.finish = finish ? (p.made_[k] = ++p.serial) : 0u;
        if (finish)
        {
            p.madeAt[p.serial % 16] = eye;
            PhoneNear::Made m = p.making;
            m.serial = p.serial, m.window = l.window;
            p.was[p.serial % 16] = m;
        }
        else
        { // (each slice under its own place and time)
            PhoneNear::Made &m = p.making;
            const int from = began, to = p.slice;
            if (from == 0)
                m = PhoneNear::Made{}, m.gen = p.gen, m.roster = activeSatCount, m.ring = ring, m.dead = m.deadMost = c.deadBefore;
            m.dead = std::min(m.dead, c.deadBefore), m.deadMost = std::max(m.deadMost, c.deadBefore);
            for (int i = from; i < to; ++i)
                m.up[i] = eye / rEye, m.t[i] = t, m.w[i] = c.up.w;
            c.ring = m.ring, c.ringDead = (int32_t)std::min((double)c.deadBefore + kNearDead, 2147483000.0);
        }
        if (finish)
        {
            vkCmdPushConstants(cmd, p.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
            vkCmdDispatch(cmd, 1, 1, 1);
            return;
        }
        vkwApart(cmd, pieces);
        for (; c.first < end; c.first = c.end)
        {
            c.end = pieces ? std::min(c.first + phoneShort_.piece * 4u * 64u, end) : end;
            vkCmdPushConstants(cmd, p.pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
            vkCmdDispatch(cmd, (c.end - c.first + 63u) / 64u, 1, 1);
            ++phoneShort_.nearPieces;
        }
        vkwApart(cmd, 0);
    };
    const auto reset = [&](int k) {
        const uint32_t zero = 0;
        barrier(kComp, kRW, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdUpdateBuffer(cmd, p.args, 4u * (uint32_t)k, 4, &zero);
        vkCmdUpdateBuffer(cmd, p.args, 4u * (uint32_t)(2 + k), 4, &zero); // (its number: a list under way has no length)
        vkCmdUpdateBuffer(cmd, p.args, 4u * (uint32_t)(12 + k), 4, &zero);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, kComp, kRW);
    };
    // Room for 8 frames of making, the frames it is used for and a clock or an eye that speeds up by half.
    double window = std::max(15.0, 40.0 * dt), reach = std::max(20000.0, 40.0 * step);
    bool spread = 0.0012 * window + reach / rEye < 0.12;
    // (A boosted flight 700 km up: 18 km a frame. Half that room, made in four frames and sooner, and a list still lasts.)
    const bool hurry = phoneShort_.moving && !spread && dt < 1.0 && 0.024 * dt + 20.0 * step / rEye < 0.16;
    if (hurry)
        spread = true, window = std::max(4.0, 20.0 * dt), reach = 20.0 * step;
    if (!spread)
        window = 0.05, reach = 50.0; // (too fast for that: a list for this frame alone)
    // (Such a list is made by asking the whole roster, and the orbit pass over it does so again, its length being unknown: `lists=0` leaves it out.)
    p.brief = !spread;
    const bool bare = pieces && !spread && !phoneShort_.lists;
    if (bare)
        p.use = p.build = -1;
    const double now = p.use >= 0 ? spent(p.list[p.use]) : 2.0;
    jumped = now > 1.0 && !bare;
    // (room for the few frames until this list's length is back, with the eye and the clock getting faster)
    const double w = std::acos(std::min((double)kEarthR * 0.99995 / (rEye + reach), 1.0)) + reach / rEye;
    ring = (float)std::min(0.04 + 6.0 * (turned + std::abs(w - p.w) + 0.00125 * dt), 1.5);
    p.w = w;
    bool worked = false;
    if (jumped || (spread && !waiting() && (p.build >= 0 || p.stale || now > (hurry ? 0.2 : 0.35))))
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeLayout, 0, 1, &p.set, 0, nullptr);
        worked = true;
    }
    if (jumped || (worked && p.build < 0))
    {
        p.build = p.use == 0 ? 1 : 0;
        p.slice = 0;
        p.stale = false;
        p.list[p.build].window = window, p.list[p.build].reach = reach;
        reset(p.build);
    }
    if (worked)
    {
        const uint32_t n = activeSatCount, part = ((n + kNearSlices - 1) / kNearSlices + 63) & ~63u;
        PhoneNear::List &l = p.list[p.build];
        const int to = jumped ? kNearSlices : std::min(p.slice + (hurry ? 2 : 1), kNearSlices);
        began = p.slice;
        const uint32_t first = std::min((uint32_t)p.slice * part, n), end = std::min((uint32_t)to * part, n);
        for (; p.slice < to; ++p.slice)
            l.t[p.slice] = t, l.eye[p.slice] = eye;
        if (end > first)
            dispatch(p.build, first, end, false);
        if (p.slice == kNearSlices)
        {
            barrier(kComp, kRW, kComp, kRW);
            dispatch(p.build, 0, n, true);
            ++p.made, p.atOnce += jumped;
            if (!direct || jumped)
                p.use = p.build, p.build = -1;
        }
        barrier(kComp, kRW, kComp | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, kRW | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, orbitPipeLayout, 0, 1, &orbitDescSet, 0, nullptr);
    }
    c.padMask0 = bare ? 0u : base[p.use];
    if (bare)
        inPieces(c, activeSatCount), ++phoneShort_.frames[2];
    else if (direct)
    {
        uint32_t n = activeSatCount;    // (the whole roster: the list did not fit, or perhaps will not)
        int how = 2;
        if (known(p.use))
            n = p.back[p.use] <= kNearCap ? p.back[p.use] : n, how = n < activeSatCount ? 0 : 2;
        else if (pieces && phoneShort_.bound)
        {
            if (const uint32_t most = nearBound(p.made_[p.use]); most <= kNearCap && most < n)
                n = most, how = 1;
        }
        else if (p.back && slots)
        { // A list of this frame's (a clock too fast for one that lasts, a jump): the last one that came back, if from about here, and half as many more
            const int k = p.back[3] > p.back[2] ? 1 : 0;
            const uint32_t made = p.back[2 + k], was = p.back[k];
            if (made != 0 && p.serial - made < 16 && was > 0 && was < kNearCap * 2 / 3 && glm::length(eye - p.madeAt[made % 16]) < 5.0e5)
                n = std::min(n, was + was / 2);
        }
        if (uint32_t in = 0, some = 0; pieces && how == 0 && phoneViewDispatch(cmd, orbit, base[p.use], n, in, some))
        {
            c.padMask0 = in;
            inPieces(c, some);
        }
        else if (pieces)
        {
            inPieces(c, n, how == 2 && phoneShort_.guess ? nearExpect() : 0u);
            ++phoneShort_.frames[how];
            PhoneNear::Made &m = p.was[p.made_[p.use] % 16];
            const uint32_t threads = (n + 63u) & ~63u;
            m.threads = m.threads ? std::min(m.threads, threads) : std::max(threads, 1u);
        }
        else if (n > 0)
            parts[nParts++] = {c.padMask0, n, orbit.satCount};
    }
    else
    {
        vkCmdPushConstants(cmd, orbitPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        vkCmdDispatchIndirect(cmd, p.args, 16u + 16u * (uint32_t)p.use);
    }
    others();
    if (slots)
        placed();
    return true;
}

static constexpr const char *kSameWork = "flare_blur";

double SatelliteSim::phoneCoreMs()
{
    float sink = 1.0f;
    const auto c0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 100000; ++i)
        sink = sink * 0.9999f + 1.0f / (1.0f + sink);
    phoneReport_.sink = sink;
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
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
#ifdef __EMSCRIPTEN__
        fprof::quiet = vkw_trace() == 0; // (nobody reads the sections: the clock costs)
#endif
        r.t0 = r.last = now;
        return;
    }
    if (const float g = phoneGpuMs(); g > 0.0f)
        r.gpu.push_back(g);
    if (now - r.coreAt >= 1.0)
        r.coreAt = now, r.core.push_back((float)phoneCoreMs());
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
    const bool lit = meshRendererInit && meshesDrawnThisFrame; // (the last frame's; models beside or behind the picture are placed, not drawn)
    const glm::uvec4 gw = lit ? meshRenderer.gbufWindow() : glm::uvec4(0u);
    const double models = (double)std::min(gw.z, ctx.swapExtent.width) * std::min(gw.w, ctx.swapExtent.height) / ((double)ctx.swapExtent.width * ctx.swapExtent.height);
    const double coreMost = r.core.empty() ? 0.0 : *std::max_element(r.core.begin(), r.core.end()), core = median(r.core), comps = std::max(r.comp[0] + r.comp[1] + r.comp[2], 1) * 0.01;
    char b[2700];
    int at = std::snprintf(b, sizeof(b),
                           "frames: %.1f min, %.0f in %.1f s, median %.0f ms, worst %.0f; GPU %.0f ms, waited for it %.0f, own work %.0f; "
                           "core %.2f ms; %s at %.0f%% of %ux%u, %.0f km up, x%g; composite: full %.0f%% of frames, aurora %.0f%%; flames or dust: %.0f%% of frames, on %.0f%% of the picture; engine lights: %u on %.0f%% of the screen; "
                           "drawn: %u satellites, at rest in %.0f%% of frames, %u models on %.0f%% of the screen, %u of 256 pieces of the ground; MB: graphics %.0f, program %.0f, page %.0f; most:",
                           (now - r.t0) / 60.0, n, span / 1000.0, median(w.walls), w.worst.netMs, median(r.gpu), page[0] / n,
                           std::max(span - page[1], 0.0) / n, core, kGraphicsPresetNames[(int)graphicsPreset], renderScaleNow * 100.0f,
                           ctx.swapExtent.width, ctx.swapExtent.height, camEyeAltM() / 1000.0,
                           timePaused ? 0.0 : (double)kTimeScales[timeScaleIdx], r.comp[2] / comps, r.comp[1] / comps, r.flames / comps, r.flames ? 100.0 * r.flameShare / r.flames : 0.0, engineLightCount, phoneLights_.share * 100.0,
                           phoneList_.now, 100.0 * phoneRes_.lineRested / std::max(phoneRes_.lineFrames, 1u), lit ? (uint32_t)meshDrawn.size() : 0u, models * 100.0, trSectorsDrawn, page[2], page[3], page[4]);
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
#ifdef __EMSCRIPTEN__
    // What the GPU did, by submit (named by its first and last pass), and one whose work is the same in every frame: when it takes
    // longer than in the first lines, the GPU has lowered its clock.
    char what[512];
    double clocks[2];
    vkw_clocks(clocks);
    double same = 0.0, together = 0.0;
    const double each = vkw_spent(what, (int)sizeof what, 8, kSameWork, &same, &together);
    if (each > 0.0 && at < (int)sizeof(b) - 60)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; %.0f submits a frame (%.0f%% came back with the one before), the GPU's ms in them:%s; the same work every frame (%s) %.2f ms", each, 100.0 * together, what, kSameWork, same);
    // Fixed work, within a submit that is there anyway: arithmetic and copying on the GPU, arithmetic here. What the view holds does not matter to them.
    if (at < (int)sizeof(b) - 120)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; the clocks: graphics %.1f ms, its memory %.1f, this thread %.2f (longest %.2f)", clocks[0], clocks[1], core, coreMost);
    double hand[3];
    vkw_handing(hand);
    if (at < (int)sizeof(b) - 100)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; handing over %.1f ms of the own work, %.1f in %.0f calls of the browser", hand[0] / n, hand[1] / n, hand[2] / n);
#endif
    if (at < (int)sizeof(b) - 200)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; beside it (ms a second):");
    for (int i = 0; i < (int)phone::Work::Count; ++i)
        if (const int us = phone::gWorkUs[i].exchange(0); us > 0 && at < (int)sizeof(b) - 60)
            at += std::snprintf(b + at, sizeof(b) - (size_t)at, " %s %.0f", phone::kWorkNames[i], us / span);
    if (const PhoneWater::Size &s = phoneWater_.line; s.points > 0 && at < (int)sizeof(b) - 100)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; the most in water: %u points on %.3f Mpx, %u of no number, %u held back", s.points, s.pixels * 1e-6, s.none, s.held);
    phoneWater_.line = {};
    if (at < (int)sizeof(b) - 60)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; warm step %d (most %d, changed %d times)", phoneCool_.step, phoneCool_.most, phoneCool_.changes);
    phoneCool_.most = phoneCool_.step;
    char where[240];
    if (*phonePlace(where, sizeof where) && at < (int)sizeof(b) - 260)
        at += std::snprintf(b + at, sizeof(b) - (size_t)at, "; at %s", where);
    Log::line(b);
    w.walls.clear(), w.sum.clear(), w.worst = {};
    r.gpu.clear(), r.core.clear();
    r.comp[0] = r.comp[1] = r.comp[2] = r.flames = 0, r.flameShare = 0.0;
    r.last = now;
    phoneRes_.lineFrames = phoneRes_.lineRested = 0;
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
