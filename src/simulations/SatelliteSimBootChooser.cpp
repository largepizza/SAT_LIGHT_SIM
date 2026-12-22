// ─── Startup graphics chooser (2026-10-06) ──────────────────────────────────────────────────────────
// The user: "before even loading in shaders, sat shapes, a window instructing the user to choose between
// Planetarium and Full Graphics modes ... If a machine cannot handle planetarium, then we can revert down to
// potato ... toggleable like the intro ... so we do not just freeze up someone's PC on bootup."
//
// App (App::runBootChooser) draws the chooser on the loading screen BEFORE init(): only the UI pipeline
// exists then. This file is the sim's half:
//   prepareBootChooser  — what to offer and pre-select (a cheap look at settings.json + the crash sentinel)
//   setBootChoice       — the pick, applied in init() after loadSettings (applyBootChoice)
//   fullSkyDeferred     — on a light tier init() never builds the three FULL sat_sky.frag pipelines;
//                         ensureFullSkyPipelines() builds them the first frame anything needs them
//   updateBootSafetyNet — the first seconds after loading at > 250 ms a frame step one tier down
#include "../FrameProfile.h"
#include "SatelliteSim.h"
#include "../Harness.h"
#include "../Log.h"
#include "../Paths.h"
#include "../UIRenderer.h"
#include "UIPalette.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace
{
    constexpr uint32_t kBitMinimalSkyB = 262144u, kBitLiteSkyB = 524288u;
    // The chooser's options (App shows them in this order).
    enum BootMode : int
    {
        kBootFull = 0,
        kBootPlanetarium = 1,
        kBootPotato = 2
    };
    int bootModeOf(int preset, uint32_t mask)
    {
        if (preset == (int)GraphicsPreset::Potato)
            return kBootPotato;
        if (preset == (int)GraphicsPreset::Planetarium)
            return kBootPlanetarium;
        if (preset == (int)GraphicsPreset::Custom || preset < 0)
        { // a hand-tuned Custom: whichever sky its knockout mask draws
            if (mask & kBitMinimalSkyB)
                return kBootPotato;
            if (mask & kBitLiteSkyB)
                return kBootPlanetarium;
        }
        return kBootFull;
    }
    double steadyNowS()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
} // namespace

// settings.json and the crash sentinel, read before init(): nothing here touches the GPU, and it must run
// before init() recreates the sentinel (session.lock) for this run.
void SatelliteSim::peekBootSettings()
{
    if (bootPeekDone)
        return;
    bootPeekDone = true;
    const std::filesystem::path dir = Paths::userDataDir();
    std::error_code ec;
    bootPeekCrash = std::filesystem::exists(dir / "session.lock", ec);
#ifdef SAT_FRESH_SETTINGS
    return; // every launch is a first run
#endif
    std::ifstream f(dir / "settings.json");
    if (!f.is_open())
        return;
    try
    {
        nlohmann::json j;
        f >> j;
        bootPeekHasFile = true;
        if (j.contains("display") && j["display"].is_object())
        {
            const auto &d = j["display"];
            bootPeekAsk = d.value("ask_graphics_mode", true);
            bootPeekPreset = d.value("graphics_preset", -1);
            bootPeekMask = (uint32_t)d.value("debug_disable_mask", (int64_t)0);
            // The UI theme too, so the chooser and the loading screen already use it (Night red: no
            // bright screen before the sim is up).
            if (d.contains("ui_theme") && d["ui_theme"].is_string())
            {
                uiTheme = (int)uiThemeFromKey(d["ui_theme"].get<std::string>().c_str());
                syncUiTheme();
            }
        }
    }
    catch (...)
    {
        bootPeekHasFile = false; // a malformed file: loadSettings will log it; ask as on a first run
    }
}

// The device's recommendation among the chooser's modes: the first-run seed (recommendedPresetForDevice:
// MoltenVK on a non-Apple GPU -> Potato, integrated / CPU / virtual or <= 2.25 GiB -> Planetarium, else Medium).
int SatelliteSim::deviceRecommendedBootMode(VulkanContext &ctx) const
{
    const GraphicsPreset p = seedGraphicsPresetFromDevice(ctx);
    return p == GraphicsPreset::Potato ? kBootPotato : p == GraphicsPreset::Planetarium ? kBootPlanetarium
                                                                                        : kBootFull;
}

// "Full graphics" when the saved preset is a light one (or there is none): the device seed if it is a full
// tier, else Low (Medium's effects at a 50% render scale) — an integrated GPU's user who asked for clouds.
GraphicsPreset SatelliteSim::recommendedFullPreset(VulkanContext &ctx) const
{
    const GraphicsPreset seed = seedGraphicsPresetFromDevice(ctx);
    if (seed == GraphicsPreset::Planetarium || seed == GraphicsPreset::Potato)
        return GraphicsPreset::Low;
    return seed;
}

bool SatelliteSim::prepareBootChooser(VulkanContext &ctx, BootChooserSpec &spec)
{
    peekBootSettings();
    spec.title = tx(Txt::ValChooseAGraphicsMode);
    spec.subtitle = "";
    spec.options = {
        {tx(Txt::LblFullGraphics), tx(Txt::ValBootFullDesc), false},
        {tx(Txt::OptPlanetarium), tx(Txt::ValBootPlanetariumDesc), false},
        {tx(Txt::LblPotatoVeryOldHardware), tx(Txt::ValBootPotatoDesc), true},
    };
    const int rec = deviceRecommendedBootMode(ctx);
    spec.recommendedIdx = rec;
    int def = rec;
    if (bootPeekHasFile && bootPeekPreset >= 0) // a returning player: what they ran last time
        def = bootModeOf(bootPeekPreset, bootPeekMask);
    if (bootPeekCrash)
    { // offer the step down: the last session never reached its clean exit
        def = std::min(def + 1, (int)kBootPotato);
        spec.note = tx(Txt::ValTheLastSessionDidNotClose);
    }
    spec.defaultIdx = def;
    spec.askAgain = bootPeekAsk;
    return bootPeekAsk || bootPeekCrash;
}

void SatelliteSim::setBootChoice(int option, bool askAgain)
{
    bootChoiceMode = std::clamp(option, (int)kBootFull, (int)kBootPotato);
    bootChoiceAsk = askAgain;
}

// After loadSettings (and in place of the crash path's forced Planetarium: the player has just chosen).
void SatelliteSim::applyBootChoice(VulkanContext &ctx, bool crashDetected)
{
    if (bootChoiceMode < 0)
        return;
    askGraphicsModeOnStartup = bootChoiceAsk;
    if (crashDetected)
        crashRecoveryMode = true; // still no intro benchmark this launch
    const int now = bootModeOf((int)graphicsPreset, debugDisableMask);
    if (bootChoiceMode == kBootPlanetarium && graphicsPreset != GraphicsPreset::Planetarium)
        applyGraphicsPreset(GraphicsPreset::Planetarium);
    else if (bootChoiceMode == kBootPotato && graphicsPreset != GraphicsPreset::Potato)
        applyGraphicsPreset(GraphicsPreset::Potato);
    else if (bootChoiceMode == kBootFull && now != kBootFull)
        applyGraphicsPreset(recommendedFullPreset(ctx)); // a full tier already loaded (or Custom) is kept
    Log::line(std::string("boot chooser: running ") + kGraphicsPresetNames[(int)graphicsPreset]);
}

// The FULL sat_sky.frag is drawn by: the inline sky (no light-tier bit), the low-res prepass (any tier
// below render scale 100%: it has no lite / minimal variant) and the sky TAA (full tier only).
bool SatelliteSim::fullSkyNeeded() const
{
    return (debugDisableMask & (kBitMinimalSkyB | kBitLiteSkyB)) == 0u || renderScaleNow < 0.999f;
}

// Called at the top of recordCompute, before anything is recorded: the previous frame is finished (single
// frame in flight, fence waited), so the pipelines can be rebuilt the way onResize does.
void SatelliteSim::ensureFullSkyPipelines(VulkanContext &ctx)
{
    FPROF_SCOPE("ensureFullSkyPipelines");
    if (!fullSkyDeferred || !fullSkyNeeded())
        return;
    fullSkyDeferred = false;
    ctx.drainFrames(); // (frames in flight: the previous frame may still use the pipelines it replaces)
    const double t0 = steadyNowS();
    vkDestroyPipeline(ctx.device, skyBgPipeline, nullptr);
    skyBgPipeline = VK_NULL_HANDLE;
    vkDestroyPipeline(ctx.device, skyBgMinimalPipeline, nullptr);
    skyBgMinimalPipeline = VK_NULL_HANDLE;
    vkDestroyPipeline(ctx.device, skyBgLitePipeline, nullptr);
    skyBgLitePipeline = VK_NULL_HANDLE;
    createSkyBgPipeline(ctx);
    destroySkyLowResResources(ctx.device);
    createSkyLowResResources(ctx);
    destroySkyTaaResources(ctx.device);
    createSkyTaaResources(ctx);
    char msg[128];
    std::snprintf(msg, sizeof(msg), "full sky pipelines created on demand (%.0f ms)", (steadyNowS() - t0) * 1000.0);
    Log::line(msg);
}

#ifdef __EMSCRIPTEN__
extern "C" int vkwPipelinesLeft(int rounds); // web/vkwgpu/resources.cpp

// A full mode is wanted (the chooser's pick, a saved setting, Settings > Display) and its shaders are not built yet: make
// its pipelines, so that the browser compiles them in the background, and draw Planetarium until the last is back. Once
// a session. Not in a harness run (its first use of a pipeline waits) unless SATLIGHTSIM_WEB_HOLD is set.
void SatelliteSim::webHoldFullGraphics(VulkanContext &ctx)
{
    if (webHold.done)
        return;
    if (harness::active() && !std::getenv("SATLIGHTSIM_WEB_HOLD"))
    {
        webHold.done = true;
        return;
    }
    float *const fields[] = {&renderScale, &cloudCoverage, &cv2MaxIters, &cv2LightSteps, &cv2StepGrowth, &viewSamplesMin,
                             &viewSamplesMax, &lightSamples, &oceanSeaOctaves, &oceanDetailOctaves, &oceanReflSamples,
                             &terrainDistFadeStartM, &terrainDistFadeEndM, &cloudDistFadeStartM, &cloudDistFadeEndM,
                             &cv2AdaptiveRate, &cv2SparseWhenStill, &cv2FullRes, &cv2CdcMaxRate, &cv2SunVolumeMaxStepS,
                             &cv2DeepLightT, &cv2OpacityStopT, &cv2GodrayReads, &cv2GodrayFroxels, &cv2CdcSkip, &terrainRaster,
                             &terrainDetailStrength, &terrainShadowStrength, &terrainMaterialStrength, &terrainTextureStrength};
    const int rounds = 2; // web/page/warm.json: Planetarium's, Low's first frame
    if (!webHold.active)
    {
        if (bootModeOf((int)graphicsPreset, debugDisableMask) != kBootFull)
            return;
        ensureFullSkyPipelines(ctx);
        if (skyTaaTilePipes[0] == VK_NULL_HANDLE)
            createSkyTaaTilePipelines(ctx); // (first: the longest compile is one of these)
        ensureCloudsV2Full(ctx);
        ensureCv2BeamVol(ctx); // (else its shaders are first asked for, and waited for, when the mode starts)
        webHold.total = vkwPipelinesLeft(rounds);
        if (webHold.total == 0)
        {
            webHold.done = true;
            return;
        }
        webHold.preset = graphicsPreset;
        webHold.mask = debugDisableMask;
        webHold.follows = computeFollowsRenderScale;
        webHold.f.clear();
        for (float *p : fields)
            webHold.f.push_back(*p);
        webHold.applying = true;
        applyGraphicsPreset(GraphicsPreset::Planetarium);
        webHold.applying = false;
        webHold.active = true;
        Log::line("web: " + std::to_string(webHold.total) + " pipelines to go for " +
                  kGraphicsPresetNames[(int)webHold.preset] + ", Planetarium until then");
    }
    const int left = vkwPipelinesLeft(rounds);
    if (left > 0)
    {
        webHold.total = std::max(webHold.total, left);
        snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText), tx(Txt::FmtWebHoldFullGraphics),
                 webHold.total - left, webHold.total);
        graphicsAutoNoticeTimer = std::max(graphicsAutoNoticeTimer, 2.0f);
        return;
    }
    webHold.applying = true;
    applyGraphicsPreset(webHold.preset); // (a Custom only takes its name; the fields below are what it was)
    webHold.applying = false;
    for (size_t i = 0; i < webHold.f.size(); ++i)
        *fields[i] = webHold.f[i];
    debugDisableMask = webHold.mask;
    computeFollowsRenderScale = webHold.follows;
    ctx.drainFrames();
    destroySkyLowResResources(ctx.device);
    createSkyLowResResources(ctx);
    webHold.active = false;
    webHold.done = true;
    graphicsAutoNoticeTimer = 0.0f;
    // The slow-frame check starts over: it has only seen Planetarium.
    bootSafetyDone = false;
    bootSafetyPrevT = 0.0;
    bootSafetyWarm = 0;
    bootSafetyMs.clear();
    Log::line(std::string("web: running ") + kGraphicsPresetNames[(int)graphicsPreset]);
}
#endif

// The automatic step down: if the first frames after loading run slower than 250 ms each (median of 10,
// after ~2 s of warm-up for the first-frame pipeline compiles), drop one tier — a full tier to Planetarium,
// Planetarium to Potato — and say so. Once per launch, wall clock. Off in a harness run unless
// SATLIGHTSIM_BOOT_SAFETY_MS sets the threshold (to test it).
void SatelliteSim::updateBootSafetyNet()
{
    if (bootSafetyDone)
        return;
    float thresholdMs = 250.0f;
    if (const char *e = std::getenv("SATLIGHTSIM_BOOT_SAFETY_MS"))
        thresholdMs = (float)std::atof(e);
    else if (harness::active())
    {
        bootSafetyDone = true;
        return;
    }
    if (thresholdMs <= 0.0f)
    {
        bootSafetyDone = true;
        return;
    }
    const double now = steadyNowS();
    if (bootSafetyPrevT == 0.0)
    {
        bootSafetyT0 = bootSafetyPrevT = now;
        return;
    }
    const float ms = (float)((now - bootSafetyPrevT) * 1000.0);
    bootSafetyPrevT = now;
    // Warm-up: the first frames compile pipelines and fill caches. Then 10 frames — or, on a machine so slow
    // that 10 frames would take long, as many as fit in 5 s (at least 3).
    if (++bootSafetyWarm <= 5 || now - bootSafetyT0 < 2.0 || photoScaleActive)
        return;
    bootSafetyMs.push_back(ms);
    float sampledMs = 0.0f;
    for (float x : bootSafetyMs)
        sampledMs += x;
    if (bootSafetyMs.size() < 10 && !(bootSafetyMs.size() >= 3 && sampledMs > 5000.0f))
        return;
    bootSafetyDone = true;
    std::vector<float> v = bootSafetyMs;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    const float median = v[v.size() / 2];
    char msg[160];
    std::snprintf(msg, sizeof(msg), "boot safety net: median %.0f ms over %zu frames on %s (threshold %.0f)", median,
                  v.size(), kGraphicsPresetNames[(int)graphicsPreset], thresholdMs);
    Log::line(msg);
    if (median <= thresholdMs || graphicsPreset == GraphicsPreset::Potato)
        return;
    const GraphicsPreset to = bootModeOf((int)graphicsPreset, debugDisableMask) == kBootFull ? GraphicsPreset::Planetarium
                                                                                             : GraphicsPreset::Potato;
    applyGraphicsPreset(to);
    snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText),
             "Frames took %.0f ms: switched to %s to keep this computer responsive. Change it in Settings > Display.",
             median, kGraphicsPresetNames[(int)graphicsPreset]);
    graphicsAutoNoticeTimer = 12.0f;
    Log::line(std::string("boot safety net: switched to ") + kGraphicsPresetNames[(int)graphicsPreset]);
}
