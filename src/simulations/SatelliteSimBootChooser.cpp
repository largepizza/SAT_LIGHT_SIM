// ─── Startup graphics chooser (2026-10-06) ──────────────────────────────────────────────────────────
// The user: "before even loading in shaders, sat shapes, a window instructing the user to choose between
// Planetarium and Full Graphics modes ... If a machine cannot handle planetarium, then we can revert down to
// potato ... toggleable like the intro ... so we do not just freeze up someone's PC on bootup."
//
// App (App::runBootChooser) draws the chooser on the loading screen BEFORE init(): only the UI pipeline
// exists then. This file is the sim's half:
//   prepareBootChooser  — what to offer and pre-select (a cheap look at settings.json + the crash sentinel)
//   setBootChoice       — the pick, applied in init() after loadSettings (applyBootChoice)
//   fullSkyDeferred     — on Potato init() never builds the three FULL sat_sky.frag pipelines;
//                         ensureFullSkyPipelines() builds them the first frame anything needs them
//   cloudsDeferred      — the same for the clouds' pipelines and noise volumes, on Planetarium too
//   updateBootSafetyNet — the first seconds after loading at > 250 ms a frame step one tier down
#include "../FrameProfile.h"
#include "SatelliteSim.h"
#include "../Phone.h"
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
    constexpr uint32_t kBitMinimalSkyB = 262144u, kBitLiteSkyB = 524288u, kBitNoCloudsB = 32768u | 16384u;
    // The chooser's options (App shows them in this order).
    enum BootMode : int
    {
        kBootFull = 0,
        kBootPlanetarium = 1,
        kBootPotato = 2
    };
    int bootModeOf(int preset, uint32_t mask, bool lite = false)
    {
        if (preset == (int)GraphicsPreset::Potato)
            return kBootPotato;
        if (preset == (int)GraphicsPreset::Planetarium)
            return kBootPlanetarium;
        if ((preset == (int)GraphicsPreset::Custom || preset < 0) && !lite) // (Lite: "Full graphics", though its mask has no clouds' march)
        { // a hand-tuned Custom: whichever sky its knockout mask draws
            if (mask & kBitMinimalSkyB)
                return kBootPotato;
            if ((mask & kBitLiteSkyB) || (mask & kBitNoCloudsB) == kBitNoCloudsB)
                return kBootPlanetarium;
        }
        return kBootFull;
    }
    double steadyNowS()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
} // namespace

// (A harness run compiles everything at the start, never waits and keeps the preset it is given; SATLIGHTSIM_WEB_HOLD: as a visitor has it.)
static bool webAsPlayed() { return !harness::active() || std::getenv("SATLIGHTSIM_WEB_HOLD"); }

#ifdef __EMSCRIPTEN__
// web/vkwgpu/resources.cpp; web/page/warm.json has the rounds.
extern "C" void vkwWarm(int rounds, int most);
extern "C" int vkwPipelinesLeft(int rounds, double *seconds);
extern "C" void vkwWarmSoon(int rounds);
#include <emscripten.h>
EM_JS(void, web_started, (), { Module.vkwStarted = true; Diag.step('the sky is up'); Diag.state('running'); });
// The rounds each mode waits for: Potato's (every mode's), Planetarium's, the clouds' and the weather's. Nothing waits for
// the last round: something else stands in for its shaders until they are there.
constexpr int kWarmPotato = 1, kWarmPlanetarium = 3, kWarmFull = 7, kWarmBehind = 8, kWarmAll = 15;
// The storm types besides the default (clouds_v2.storm_model), a computer's: the towers' map, Towers, Mixed, Simple.
constexpr int kWarmStormMap = 16, kWarmTowers = 32, kWarmMixed = 64, kWarmSimple = 128;
constexpr int kWarmPhone = 16; // the clouds' of a phone; the next three bits the other switches' (PhoneKind)
static int warmOf(int bootMode) { return bootMode == 0 ? kWarmFull : bootMode == 1 ? kWarmPlanetarium : kWarmPotato; }
EM_JS(void, web_was_potato, (int is), { try { is ? localStorage.setItem('potato', '1') : localStorage.removeItem('potato'); } catch { /* no storage */ } });
#endif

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
        if (phone::active() && j.contains("phone") && j["phone"].is_object())
            for (const char *k : {"proto_plumes", "proto_clouds", "proto_beams", "proto_weather"})
                bootPeekSwitches |= j["phone"].value(k, false);
        if (j.contains("display") && j["display"].is_object())
        {
            const auto &d = j["display"];
            bootPeekAsk = d.value("ask_graphics_mode", true);
            bootPeekPreset = d.value("graphics_preset", -1);
            if (!kHasLite && bootPeekPreset == (int)GraphicsPreset::Lite)
                bootPeekPreset = (int)GraphicsPreset::Planetarium; // (a file from a machine that has Lite: the values are Planetarium's)
            bootPeekLite = kHasLite && (bootPeekPreset == (int)GraphicsPreset::Lite || (bootPeekPreset == (int)GraphicsPreset::Custom && d.value("lite", false)));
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
// tier, else Lite (a phone's clouds and plumes, a quarter of Low's time) — an integrated GPU's user who asked for clouds.
GraphicsPreset SatelliteSim::recommendedFullPreset(VulkanContext &ctx) const
{
    const GraphicsPreset seed = seedGraphicsPresetFromDevice(ctx);
    if (seed == GraphicsPreset::Planetarium || seed == GraphicsPreset::Potato)
        return kHasLite ? GraphicsPreset::Lite : GraphicsPreset::Low;
    return seed;
}

// "Full graphics" on the start screen ends on Lite (applyBootChoice): no full tier is saved, and the machine is a weak one.
bool SatelliteSim::bootChoiceMakesLite(VulkanContext &ctx) const
{
    return (!bootPeekHasFile || bootPeekPreset < 0 || bootModeOf(bootPeekPreset, bootPeekMask, bootPeekLite) != kBootFull) && recommendedFullPreset(ctx) == GraphicsPreset::Lite;
}

bool SatelliteSim::prepareBootChooser(VulkanContext &ctx, BootChooserSpec &spec)
{
    peekBootSettings();
    spec.title = tx(Txt::ValChooseAGraphicsMode);
    spec.subtitle = "";
    spec.options = {
        {tx(phone::active() ? Txt::OptPhFull : Txt::LblFullGraphics), tx(phone::active() ? Txt::PhBootFullDesc : Txt::ValBootFullDesc), false},
        {tx(Txt::OptPlanetarium), tx(Txt::ValBootPlanetariumDesc), false},
        {tx(phone::active() ? Txt::OptPotato : Txt::LblPotatoVeryOldHardware), tx(phone::active() ? Txt::PhBootPotatoDesc : Txt::ValBootPotatoDesc), true},
    };
    const int least = phone::active() ? kBootPlanetarium : kBootFull; // (a phone is never sent to Full: its visitor chooses it)
    const int rec = std::max(deviceRecommendedBootMode(ctx), least);
    spec.recommendedIdx = rec;
    int def = rec;
    if (bootPeekHasFile && bootPeekPreset >= 0) // a returning player: what they ran last time
        def = std::max(bootModeOf(bootPeekPreset, bootPeekMask, bootPeekLite), least);
    const char *lost = std::getenv("SATLIGHTSIM_PHONE_PROTO_LOST");
    if (phone::active() && bootPeekSwitches && def == kBootPlanetarium)
        def = bootPeekCrash || !lost || *lost != '1' ? kBootFull : kBootPlanetarium; // (a crash takes its step just below)
    if (bootPeekCrash)
    { // offer the step down: the last session never reached its clean exit
        def = std::min(def + 1, (int)kBootPotato);
        spec.note = tx(Txt::ValTheLastSessionDidNotClose);
    }
    spec.defaultIdx = def;
#ifdef __EMSCRIPTEN__
    // The question's time counts: the shaders of the likely answer compile while it is on screen.
    if (webAsPlayed())
        vkwWarm(warmOf(std::max(def, least)), 0);
#endif
    spec.askAgain = bootPeekAsk;
    return bootPeekAsk || bootPeekCrash;
}

void SatelliteSim::setBootChoice(int option, bool askAgain)
{
    bootChoiceMode = std::clamp(option, (int)kBootFull, (int)kBootPotato);
    bootChoiceFull = phone::active() && bootChoiceMode == kBootFull;
    if (bootChoiceFull)
        bootChoiceMode = kBootPlanetarium;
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
    const int now = bootModeOf((int)graphicsPreset, debugDisableMask, liteMode);
    if (phone::active())
    {
        // As a desktop's "Full graphics" keeps a full tier or a Custom: with any switch on already, Full changes nothing.
        // (A desktop's preset under them, or one dropped with an older file's: Planetarium below the same switches.)
        if (bootChoiceFull && now != kBootPotato && phoneProtoAny())
        {
            if (now == kBootFull)
                applyGraphicsPreset(GraphicsPreset::Planetarium);
        }
        else
        {
            const bool given = std::getenv("SATLIGHTSIM_PHONE_PROTO") != nullptr, p = phoneProtoPlumes, c = phoneProtoClouds, b = phoneProtoBeams, w = phoneProtoWeather;
            phoneSetMode(bootChoiceFull ? kPhoneFull : bootChoiceMode);
            if (given) // (a test's address: it says which)
                phoneProtoPlumes = p, phoneProtoClouds = c, phoneProtoBeams = b, phoneProtoWeather = w;
        }
        if (bootChoiceFull || bootChoiceMode == kBootPotato)
            phoneProtoSay_.clear(); // ("back in Planetarium" is not so)
        Log::line("boot chooser: running " + std::string(phoneProtoAny() && bootChoiceMode != kBootPotato ? "Full (" + phoneProtoOn() + ")" : kGraphicsPresetNames[(int)graphicsPreset]));
        return;
    }
    if (bootChoiceMode == kBootPlanetarium && graphicsPreset != GraphicsPreset::Planetarium)
        applyGraphicsPreset(GraphicsPreset::Planetarium);
    else if (bootChoiceMode == kBootPotato && graphicsPreset != GraphicsPreset::Potato)
        applyGraphicsPreset(GraphicsPreset::Potato);
    else if (bootChoiceMode == kBootFull && now != kBootFull)
        applyGraphicsPreset(recommendedFullPreset(ctx)); // a full tier already loaded (or Custom) is kept
    Log::line(std::string("boot chooser: running ") + kGraphicsPresetNames[(int)graphicsPreset]);
}

int SatelliteSim::phoneModeShown() const
{
    if (graphicsPreset == GraphicsPreset::Potato)
        return kPhonePotato;
    if (graphicsPreset != GraphicsPreset::Planetarium)
        return -1;
    return phoneProtoAll() ? kPhoneFull : phoneProtoAny() ? -1 : kPhonePlanetarium;
}

void SatelliteSim::phoneSetMode(int mode)
{
    const GraphicsPreset p = mode == kPhonePotato ? GraphicsPreset::Potato : GraphicsPreset::Planetarium;
    if (graphicsPreset != p)
        applyGraphicsPreset(p);
    else if (mode == kPhoneFull)
        phoneRes_.atFloor = false; // (from the lowest picture scale again, as Planetarium starts)
    phoneProtoPlumes = phoneProtoClouds = phoneProtoBeams = phoneProtoWeather = mode == kPhoneFull;
    phoneSeaWaves = true;
}

const char *SatelliteSim::modeName(GraphicsPreset p) const
{
    return phone::active() && p == GraphicsPreset::Planetarium && phoneProtoAll() ? tx(Txt::OptPhFull) : kGraphicsPresetNames[(int)p];
}

// A phone's modes are Full, Planetarium and Potato (web/MOBILE.md, "Three modes"): settings saved with a desktop's start in Planetarium. A Custom is
// what its mask draws, as everywhere (bootModeOf): with a clouds' march in it, it does not start here either.
void SatelliteSim::phoneLightModeOnly()
{
    if (!phone::active() || !webAsPlayed() || (debugDisableMask & kBitNoCloudsB) == kBitNoCloudsB)
        return;
    Log::line(std::string("phone: ") + kGraphicsPresetNames[(int)graphicsPreset] + " was saved, Planetarium instead");
    applyGraphicsPreset(GraphicsPreset::Planetarium);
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

static int secondsShown(double s) { return s > 10.0 ? (int)std::ceil(s / 5.0) * 5 : std::max((int)std::ceil(s), 1); }

// The mode this session starts in, known before init() has read the settings: the compiling starts with init(), beside
// everything it loads.
void SatelliteSim::webWarmStart(VulkanContext &ctx)
{
    peekBootSettings();
    webBoot.t0 = steadyNowS();
    vkwWarm(!webAsPlayed() ? kWarmAll
                           : warmOf(bootChoiceMode >= 0   ? bootChoiceMode
                                    : bootPeekPreset >= 0 ? bootModeOf(bootPeekPreset, bootPeekMask, bootPeekLite)
                                                          : deviceRecommendedBootMode(ctx)), 0);
}

// The loading screen stays until every shader the mode can ask for is compiled, so that nothing waits for one later: not
// another preset below it, not the storms, not the camera. A heavier mode picked later: webHoldMode.
bool SatelliteSim::bootWait(std::string &line, float &done)
{
    if (!webAsPlayed())
    {
        webReturn();
        web_started();
        return false;
    }
    const int want = warmOf(bootModeOf((int)graphicsPreset, debugDisableMask, liteMode));
    vkwWarm(want, 0); // (the settings may say otherwise than webWarmStart thought)
    double left = 0.0;
    const int n = vkwPipelinesLeft(want, &left);
    const double t = steadyNowS() - webBoot.t0;
    if (n > 0)
    {
        char buf[160];
        snprintf(buf, sizeof(buf), tx(Txt::FmtBootCompiling), secondsShown(left));
        line = buf;
        done = webBoot.done = std::max(webBoot.done, (float)(t / (t + left)));
        return true;
    }
    Log::line("web: shaders ready " + std::to_string((int)(t * 1000.0)) + " ms after the start of init");
    webModeReady(want);
    webReturn();
    web_started();
    return false;
}

int SatelliteSim::webModeNow() const
{
    const int m = webHold.active ? bootModeOf((int)webHold.preset, webHold.mask) : bootModeOf((int)graphicsPreset, debugDisableMask, liteMode);
    if (phone::active())
        return m == kBootPlanetarium && phoneProtoAny() ? kBootFull : std::max(m, (int)kBootPlanetarium);
    return m;
}

// Every shader of these rounds is there: what nothing waits for is compiled behind the running app.
void SatelliteSim::webModeReady(int rounds)
{
    const bool start = webHold.have == 0;
    webHold.have |= rounds;
    if (rounds != kWarmPotato)
    {
        static const char *l = std::getenv("SATLIGHTSIM_LATE"); // (0: at once, to compare: ?env=SATLIGHTSIM_LATE%3D0)
        const bool hold = phone::active() && !(l && *l == '0');
        vkwWarm(rounds | (hold ? 0 : kWarmBehind), rounds == kWarmFull ? 4 : 2);
        if (hold && webBoot.late == 0.0)
            webBoot.late = steadyNowS();
        if (hold && start && phoneProtoAny())
            phoneFull_.from = steadyNowS() + 15.0;
    }
    web_was_potato(rounds == kWarmPotato);
}

// A phone's models' surroundings are six to ten seconds of compiling (an S22), beside the first frames while the ground
// arrives. So they begin when it is there, 15 s after the picture at the earliest and 60 s at the latest, and at once
// when a model is drawn (lit by the plain sky until they are made). What Full adds goes before them (phoneFullTick).
void SatelliteSim::webLateShaders()
{
    if (webBoot.late <= 0.0 || phoneFull_.left > 0)
        return;
    const double t = steadyNowS() - webBoot.late;
    const bool ground = giMissing + giLoading + tsMissing + tsLoading + stMissing + stLoading > 0;
    if (meshDrawn.empty() && t < 60.0 && (t < 15.0 || ground))
        return;
    webBoot.late = -1.0;
    vkwWarm(kWarmBehind, 2);
}

// What Full adds, once the mode below it runs: its pipelines are made beside the picture there is, then the effects go on one by one,
// the clouds first. (All at once they were one frame of 3 s on an S22: nine compiles of 0.5 to 1.7 s, and every shader read in it.)
// A page that starts with Full saved asks for them 15 s after its picture: no compiling in the first seconds. Chosen later, at once.
void SatelliteSim::phoneFullTick()
{
    PhoneFull &f = phoneFull_;
    if (!phone::active() || webHold.active)
        return;
    const bool on[kPhKinds] = {phoneProtoClouds, phoneProtoPlumes, phoneProtoBeams, phoneProtoWeather};
    f.wait = std::max(f.wait - 1, 0);
    if (!phoneProtoAny())
        f.from = 0.0;
    const bool ask = steadyNowS() >= f.from;
    f.left = 0;
    for (int k = 0; k < kPhKinds; ++k)
    {
        const int bit = 1 << k;
        if (!on[k] || potatoSkyOn())
        {
            f.open &= ~bit;
            continue;
        }
        if (!(f.asked & bit) && ask)
        {
            f.asked |= bit;
            vkwWarmSoon(kWarmPhone << k);
            if (k == kPhPlumes && !phoneProtoClouds) // (the clouds have their own line, phonePages)
                phoneToast(tx(Txt::PhPlumesLoading), false);
        }
        if (f.open & bit)
            continue;
        ++f.left;
        if (f.wait == 0 && (f.asked & bit) && vkwPipelinesLeft(kWarmPhone << k, nullptr) == 0)
            f.open |= bit, f.wait = 10;
    }
}

float SatelliteSim::phoneFullShare(PhoneKind k) const
{
    if (!(phoneFull_.asked >> k & 1))
        return 0.0f;
    static int most[kPhKinds] = {};
    const int n = vkwPipelinesLeft(kWarmPhone << k, nullptr);
    most[k] = std::max(most[k], n);
    return most[k] ? 1.0f - (float)n / (float)most[k] : 1.0f;
}

// A mode picked while a lighter one runs (Settings > Display): the lighter one goes on until the last shader is there.
// Where the device is good for the heavier one they have been compiling, a few at a time, since the lighter one started.
void SatelliteSim::webHoldMode(VulkanContext &ctx)
{
    webLateShaders();
    if ((webHold.have & kWarmFull) == kWarmFull || !webAsPlayed())
        return;
    float *const fields[] = {&renderScale, &cloudCoverage, &cv2MaxIters, &cv2LightSteps, &cv2StepGrowth, &viewSamplesMin,
                             &viewSamplesMax, &lightSamples, &oceanSeaOctaves, &oceanDetailOctaves, &oceanReflSamples,
                             &terrainDistFadeStartM, &terrainDistFadeEndM, &cloudDistFadeStartM, &cloudDistFadeEndM,
                             &cv2AdaptiveRate, &cv2SparseWhenStill, &cv2FullRes, &cv2CdcMaxRate, &cv2SunVolumeMaxStepS,
                             &cv2DeepLightT, &cv2OpacityStopT, &cv2GodrayReads, &cv2GodrayFroxels, &cv2CdcSkip, &terrainRaster,
                             &terrainDetailStrength, &terrainShadowStrength, &terrainMaterialStrength, &terrainTextureStrength};
    const int want = webHold.active ? webHold.want : warmOf(bootModeOf((int)graphicsPreset, debugDisableMask, liteMode));
    if (!webHold.active)
    {
        if ((want & ~webHold.have) == 0)
        {
            const int good = warmOf(deviceRecommendedBootMode(ctx));
            if (!webBoot.behind && steadyNowS() - webBoot.t0 > 20.0 && (good & ~webHold.have))
                webBoot.behind = true, vkwWarm(good, 3);
            return;
        }
        vkwWarm(want, 0);
        ensureFullSkyPipelines(ctx);
        if (skyTaaTilePipes[3] == VK_NULL_HANDLE && !phoneSkyOn())
            createSkyTaaTilePipelines(ctx); // (first: the longest compile is one of these)
        if (want == kWarmFull)
        {
            ensureCloudsV2Full(ctx);
            ensureCv2BeamVol(ctx); // (else its shaders are first asked for, and waited for, when the mode starts)
        }
        if (vkwPipelinesLeft(want, nullptr) == 0)
        {
            webModeReady(want);
            return;
        }
        webHold.want = want;
        webHold.preset = graphicsPreset;
        webHold.mask = debugDisableMask;
        webHold.follows = computeFollowsRenderScale;
        webHold.f.clear();
        for (float *p : fields)
            webHold.f.push_back(*p);
        webHold.applying = true;
        applyGraphicsPreset(want == kWarmFull && vkwPipelinesLeft(kWarmPlanetarium, nullptr) == 0 ? GraphicsPreset::Planetarium
                                                                                                 : GraphicsPreset::Potato);
        webHold.applying = false;
        webHold.active = true;
        Log::line(std::string("web: shaders to compile for ") + kGraphicsPresetNames[(int)webHold.preset] + ", " +
                  kGraphicsPresetNames[(int)graphicsPreset] + " until then");
    }
    double left = 0.0;
    if (vkwPipelinesLeft(want, &left) > 0)
    {
        snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText), tx(Txt::FmtWebHoldMode),
                 modeName(webHold.preset), secondsShown(left), kGraphicsPresetNames[(int)graphicsPreset]);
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
    webModeReady(want);
    graphicsAutoNoticeTimer = 0.0f;
    // The slow-frame check starts over: it has only seen the lighter mode.
    bootSafetyDone = false;
    bootSafetyPrevT = 0.0;
    bootSafetyWarm = 0;
    bootSafetyMs.clear();
    Log::line(std::string("web: running ") + kGraphicsPresetNames[(int)graphicsPreset]);
}

// Another storm type picked: the cloud shaders for it are three compiles of several seconds, made only when it is asked for.
// The type before it is drawn until they are there.
bool SatelliteSim::webStormHold()
{
    static float drawn = 1.0f;         // (the default's are in the clouds' round)
    const int rounds = stormModel > 2.5f ? kWarmStormMap | kWarmMixed : stormModel > 1.5f ? kWarmStormMap | kWarmTowers
                     : stormModel > 0.5f ? 0 : kWarmSimple;
    double left = 0.0;
    if (rounds && stormModel != drawn && webAsPlayed() && !phone::active() && !potatoSkyOn())
    {
        if (!cv2ResolvePipeline)       // (no clouds yet: they start with the type whose shaders are there)
        {
            webStormKept_ = drawn;
            return false;
        }
        vkwWarmSoon(rounds);
        if (vkwPipelinesLeft(rounds, &left) > 0)
        {
            webStormKept_ = drawn;
            snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText), tx(Txt::FmtWebStormHold), secondsShown(left));
            graphicsAutoNoticeTimer = std::max(graphicsAutoNoticeTimer, 2.0f);
            return true;
        }
    }
    if (webStormKept_ >= 0.0f) graphicsAutoNoticeTimer = 0.0f;
    webStormKept_ = -1.0f;
    drawn = stormModel;
    return false;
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
    // Not on a phone: the tier below Planetarium has no terrain, and both of the first Galaxy S22 visits "in Planetarium"
    // were this switch to Potato ten frames in. A slow phone keeps what was asked for, at a lower scale (updatePhoneResolution).
    if (thresholdMs <= 0.0f || (phone::active() && !std::getenv("SATLIGHTSIM_BOOT_SAFETY_MS")))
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
    const GraphicsPreset to = bootModeOf((int)graphicsPreset, debugDisableMask, liteMode) == kBootFull ? GraphicsPreset::Planetarium
                                                                                             : GraphicsPreset::Potato;
    applyGraphicsPreset(to);
    snprintf(graphicsAutoNoticeText, sizeof(graphicsAutoNoticeText),
             "Frame time reached %.0f ms; switched to %s preset to keep the app responsive. Change in Settings > Display.",
             median, kGraphicsPresetNames[(int)graphicsPreset]);
    graphicsAutoNoticeTimer = 12.0f;
    Log::line(std::string("boot safety net: switched to ") + kGraphicsPresetNames[(int)graphicsPreset]);
}
