// SatelliteSimPhoneUI.cpp - the phone's interface (docs: web/MOBILE.md "The interface"). Drawn while phone::active() in place
// of the corner panels, the popups and the selection's panel: a time bar and a menu button that fade away, the flying controls,
// and one sheet that slides over the sky's edge. The app's windows open over all of it, full screen (phoneWindowRect).
//
// Every length here is in layout units = CSS pixels (UIRenderer::layoutScale). A press comes from a tap (UIRenderer::touchFrame),
// so a finger that lands on a button can still pull the sheet or scroll the page.
#include "SatelliteSim.h"
#include "../PhoneInput.h"
#include "../AudioSystem.h"
#include "clay.h"
#include "../UiTextClay.h"
#include "UIPalette.h"
#include "UIKitTypes.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>

namespace
{
// SatelliteSimUI.cpp loadUiIcons' order
constexpr int kIcLeft = 0, kIcRight = 1, kIcPause = 3, kIcPlay = 4, kIcSettings = 5, kIcCamera = 6, kIcEye = 8, kIcTrace = 10,
              kIcInfo = 11, kIcTrack = 16, kIcPhoto = 17, kIcBookmark = 19, kIcMissions = 21, kIcWeather = 22, kIcSkyEvents = 32,
              kIcMove = 41, kIcView = 42, kIcSearch = 46, kIcStats = 47, kIcMenu = 56, kIcGyro = 57, kIcUp = 58, kIcDown = 59,
              kIcBoost = 60, kIcClose = 61, kIcClock = 62;

constexpr float kT = 44.0f;          // the smallest thing a finger is asked to hit
constexpr float kEdge = 8.0f;        // from the screen's edge
constexpr float kBarH = 50.0f;
constexpr float kBarHoldS = 5.0f;    // the bar goes away this long after the last touch
constexpr float kStickR = 62.0f, kKnobR = 26.0f;
constexpr float kFlyBtn = 56.0f;
constexpr float kHandleH = 18.0f;
constexpr float kGyroWaitS = 3.0f;   // a sensor that has said nothing for this long is not there
// The bar's width in a room this wide; between the stick and the buttons where those stand beside it (landscape).
float barW(float room, bool beside) { return std::min({room - 2 * kEdge, 440.0f, beside ? std::max(276.0f, room - 2 * (14.0f + 2 * kStickR + 8.0f)) : 440.0f}); }
enum Ctl { kCtlGyro, kCtlBoost, kCtlUp, kCtlDown, kCtlStick }; // the flying controls (the first four: their order in phoneFlight)

enum Page { kNone = -1, kMenu, kPlaces, kTimePage, kViewPage, kConstPage, kSelPage, kWeatherPage, kPages };
const char *const kPageName[kPages] = {"menu", "places", "time", "view", "constellations", "selection", "weather"};

// A place to stand (lat, lon, metres above the ground), what to look at from there, and how far up.
struct Landmark { const char *name; double lat, lon; float aglM; double toLat, toLon; float el; };
const Landmark kLandmarks[] = {
    {"Mount Everest", 27.90, 86.88, 2500.0f, 27.988, 86.925, 0.0f},       {"Grand Canyon", 36.06, -112.14, 900.0f, 36.20, -112.05, -12.0f},
    {"Mount Fuji", 35.25, 138.75, 1500.0f, 35.361, 138.727, 4.0f},        {"Yosemite Valley", 37.72, -119.68, 1200.0f, 37.746, -119.533, -4.0f},
    {"Matterhorn", 46.02, 7.72, 1500.0f, 45.976, 7.659, 6.0f},            {"Kilimanjaro", -3.20, 37.35, 2500.0f, -3.067, 37.355, 4.0f},
    {"Golden Gate", 37.80, -122.50, 500.0f, 37.820, -122.478, -8.0f},     {"Rio de Janeiro", -22.955, -43.19, 700.0f, -22.949, -43.157, -8.0f},
    {"Pyramids of Giza", 29.965, 31.125, 300.0f, 29.978, 31.134, -10.0f}, {"Niagara Falls", 43.092, -79.07, 300.0f, 43.078, -79.076, -10.0f},
    {"Uluru", -25.38, 131.04, 400.0f, -25.345, 131.036, -2.0f},           {"Mauna Loa", 19.60, -155.50, 2500.0f, 19.476, -155.608, 0.0f},
};

Clay_String cs(const char *s) { return Clay_String{false, (int32_t)strlen(s), s}; }
Clay_String key(const char *s) { return cs(s); }
bool inBox(const Clay_BoundingBox &b, float x, float y) { return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height; }
int nameLen(const char *s) // up to its first comma or phase ("...: undocked"), as the desktop's chips cut it
{
    const char *c = strchr(s, ','), *d = strstr(s, ": ");
    if (d && (!c || d < c)) c = d;
    return c ? (int)(c - s) : (int)strlen(s);
}
} // namespace

struct SatelliteSim::PhoneUi
{
    // the sheet
    int page = kNone;
    bool fromMenu = false;             // Back goes to the menu
    float h = 0, target = 0;           // the height it shows, and the one it springs to
    int detent = 0;                    // 1 peek, 2 half, 3 full
    bool drag = false;
    float dragH0 = 0;
    bool resetScroll = false;
    Clay_BoundingBox head{}, body{};   // last frame's
    // the rest state
    float idle = 0;
    bool hidden = false;               // by a tap on the empty sky: everything goes, the flying controls too
    float barY = 0;                    // 0 shown .. 1 gone below the edge
    bool touching = false, barWas = true; // a finger is down; the bar was up when it came down
    bool fly = false;
    // flying
    // A finger on the flying controls: which one it landed on (Ctl), by where they were drawn then. They stand still under it.
    struct Hold { int id; double t0; int what; glm::vec2 c, pos; };
    std::vector<Hold> holds;
    std::vector<std::pair<int, double>> known; // every finger of the last frame: each lands once
    bool flyShown = false;             // drawn last frame, there:
    float flyBase = 0, flyRight = 0, flyW = 0, flyH = 0;
    glm::vec2 stickC{0}, btnAt[4]{};
    glm::vec2 knob{0};
    bool boost = false;
    float gyroWait = 0;                // seconds since the sensor was asked for without an answer
    // the selection, as buildSelectedSatPanel found it this frame
    bool sel = false, selSat = false, selTrack = false, selOn = false;
    const char (*selLines)[kSelInfoLineLen] = nullptr;
    int selKey = 0, selKeyPrev = 0;
    // a page's own
    std::string query, searched = "\x01", lat, lon, alt, clock;
    std::vector<PlaceHit> hits;
    uint32_t slider = 0;               // the slider under the finger
    // windows, in the order they were opened (the last one is drawn)
    std::vector<const WindowChrome *> stack;
    bool settingsList = true;          // Settings: the list of tabs, or one tab
    bool settingsWas = false;
    float kb = 0;                      // the on-screen keyboard's height
    float pressAge = 1e9f;             // seconds since a press in a window; the view then, to see that it moves
    glm::dvec3 obs0{0}, fwd0{0};
    bool ride0 = false, track0 = false;
    // geometry, layout units
    float W = 0, H = 0, L = 0, T = 0, R = 0, B = 0;
    bool land = false;
    float sheetW = 0, sheetX = 0;
};

SatelliteSim::PhoneUi &SatelliteSim::phoneUi()
{
    if (!ph_) ph_ = std::make_shared<PhoneUi>();
    return *ph_;
}

void SatelliteSim::phoneTarget() const
{
    if (harnessUi_ && phone::active()) harnessUi_->noteTarget(Clay_GetOpenElementId());
}

// Which fingers fly: one that lands on a control keeps it until it lifts, wherever it goes and whatever opens meanwhile.
void SatelliteSim::phoneHolds(UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    // The fingers, in layout units: the page's (each its own), or the mouse as the only one.
    struct F { int id; double t0; glm::vec2 pos, start; };
    std::vector<F> fs_;
    const float inv = 1.0f / UIRenderer::layoutScale();
    for (const phone::Touch &t : phone::touches())
        if (t.ui) fs_.push_back({t.id, t.t0, t.pos * inv, t.start * inv});
    float mx = 0, my = 0;
    if (phone::touches().empty() && ui.touchRaw(mx, my)) fs_.push_back({-1, 0.0, {mx, my}, {ui.touchStartX(), ui.touchStartY()}});
    std::erase_if(P.holds, [&](PhoneUi::Hold &h) {
        for (const F &f : fs_)
            if (f.id == h.id && f.t0 == h.t0) { h.pos = f.pos; return false; }
        return true;
    });
    const bool sheet = P.page != kNone && P.h > 1.0f;
    for (const F &f : fs_)
    {
        if (!P.flyShown || !P.stack.empty() || std::find(P.known.begin(), P.known.end(), std::pair{f.id, f.t0}) != P.known.end()) continue;
        if (sheet && f.start.x >= P.sheetX && f.start.x < P.sheetX + P.sheetW && f.start.y >= P.H - P.h) continue; // (it may lie over them)
        int what = -1;
        if (glm::length(f.start - P.stickC) < kStickR + 10.0f) what = kCtlStick;
        for (int i = 0; i < 4; ++i)
            if (inBox({P.btnAt[i].x - 4.0f, P.btnAt[i].y - 4.0f, kFlyBtn + 8.0f, kFlyBtn + 8.0f}, f.start.x, f.start.y)) what = i;
        if (what == kCtlStick && std::any_of(P.holds.begin(), P.holds.end(), [](const auto &h) { return h.what == kCtlStick; })) what = -1;
        if (what >= 0) P.holds.push_back({f.id, f.t0, what, P.stickC, f.pos});
    }
    P.known.clear();
    for (const F &f : fs_) P.known.push_back({f.id, f.t0});
    for (const PhoneUi::Hold &h : P.holds)
        if (h.what >= kCtlUp) ui.touchOwn(h.id); // (the other two are taps)
}

bool SatelliteSim::phoneFlying() const { return ph_ && !ph_->holds.empty(); }

// A sheet or a window lies over (part of) the picture.
bool SatelliteSim::phoneCovered() const { return ph_ && phone::active() && (!ph_->stack.empty() || (ph_->page != kNone && ph_->h > 1.0f)); }

// ─── Every frame ─────────────────────────────────────────────────────────────
void SatelliteSim::phoneBegin(const UIInput &inp, UIRenderer &ui, float dt)
{
    PhoneUi &P = phoneUi();
    const float s = 1.0f / UIRenderer::layoutScale();
    const phone::Insets in = phone::safeArea();
    P.W = inp.screenW; P.H = inp.screenH;
    P.L = in.left * s; P.T = in.top * s; P.R = in.right * s; P.B = in.bottom * s;
    P.land = P.W > P.H;
    P.kb = P.B > 120.0f ? P.B : 0.0f; // the page counts the open keyboard into the lower edge
    P.sheetW = P.land ? std::min(372.0f, P.W * 0.5f) : P.W;
    P.sheetX = P.land ? P.W - P.R - P.sheetW : 0.0f;

    // The windows: whichever was opened last is on top, and only that one is drawn.
    const WindowChrome *all[] = {&settingsChrome, &traceChrome, &infoChrome, &viewerChrome, &msChrome, &wxChrome, &skChrome,
                                 &satStatsChrome, &bmChrome, &cineChrome, &rpChrome, &photoChrome, &lexChrome};
    viewControlsChrome.open = false; // the desktop's key reminder
    for (const WindowChrome *c : all)
    {
        const auto at = std::find(P.stack.begin(), P.stack.end(), c);
        if (c->open && at == P.stack.end()) P.stack.push_back(c);
        else if (!c->open && at != P.stack.end()) P.stack.erase(at);
    }
    if (settingsChrome.open && !P.settingsWas) P.settingsList = !phoneSettingsDirect_;
    phoneSettingsDirect_ = false;
    P.settingsWas = settingsChrome.open;

    // A window's button that moves the view (Watch, Go to, Track, a bookmark) puts the windows away: they hide what it shows.
    P.pressAge = P.stack.empty() ? 1e9f : inp.lmbPressed ? 0.0f : P.pressAge + dt;
    if (P.pressAge < 1.0f && !settingsChrome.open &&
        ((followActive && !P.ride0) || (trackActive && !P.track0) || glm::length(glm::dvec3(obsDir) - P.obs0) > 2e-4 || glm::dot(camFwd, P.fwd0) < 0.9986))
    {
        for (const WindowChrome *c : P.stack) const_cast<WindowChrome *>(c)->open = false;
        P.stack.clear();
        if (P.page != kSelPage) phoneOpenPage(kNone);
        P.pressAge = 1e9f;
        P.idle = 0.0f;
    }
    P.obs0 = glm::dvec3(obsDir); P.fwd0 = camFwd; P.ride0 = followActive; P.track0 = trackActive;

    phoneHolds(ui);
    const bool touching = !phone::touches().empty() || inp.lmbDown;
    if (touching && !P.touching) P.barWas = P.barY < 0.5f;
    P.touching = touching;
    // Flying does not call the bar back (it would push the controls up under the thumb): a tap on the sky does.
    const bool others = phone::touches().empty() ? P.holds.empty() : P.holds.size() < phone::touches().size();
    P.idle = touching && (others || P.barY < 0.5f) ? 0.0f : P.idle + dt;

    // The sensor: a browser may have the event and never send one (no sensor, an outer page that does not pass it on).
    glm::quat q;
    if (!phone::controls().gyro || phone::attitude(q) || phone::gyroPending()) P.gyroWait = 0.0f;
    else if ((P.gyroWait += std::min(dt, 0.25f)) > kGyroWaitS)
    {
        phone::controls().gyro = false;
        phoneToast(tx(Txt::PhNoGyro), true);
    }
}

bool SatelliteSim::phoneWindowRect(WindowChrome &c)
{
    PhoneUi &P = phoneUi();
    if (P.stack.empty() || P.stack.back() != &c)
    {
        // (opened this very frame: it is drawn from the next one on, when the stack knows it)
        return false;
    }
    c.x = P.L; c.y = P.T;
    c.w = std::max(200.0f, P.W - P.L - P.R);
    c.h = std::max(120.0f, P.H - P.T - P.B);
    c.dragging = false;
    return true;
}

bool SatelliteSim::phoneSettingsList(int set)
{
    PhoneUi &P = phoneUi();
    if (set >= 0) P.settingsList = set != 0;
    return P.settingsList;
}

float SatelliteSim::phoneContentW() const
{
    if (!ph_) return 300.0f;
    const PhoneUi &P = *ph_;
    return P.stack.empty() ? P.sheetW - 28.0f - (P.land ? P.R : 0.0f) : P.W - P.L - P.R - 28.0f;
}

float SatelliteSim::phoneToastUp() const
{
    if (!ph_) return 64.0f;
    const PhoneUi &P = *ph_;
    const bool under = P.stack.empty() && !P.land && P.h > 0.0f && P.h < P.H * 0.7f;
    return P.B + (under ? P.h - P.B + 12.0f : kBarH + kEdge + 12.0f);
}

float SatelliteSim::phoneTopInset() const { return ph_ ? ph_->T : 0.0f; }

// The phone's own Back: one step out. False: nothing was open.
bool SatelliteSim::phoneBack()
{
    PhoneUi &P = phoneUi();
    if (eventWinBack()) return true; // (an event's card lies over everything)
    if (textEditing()) { textEditCancel(); return true; }
    if (!P.stack.empty())
    {
        WindowChrome *c = const_cast<WindowChrome *>(P.stack.back());
        if (c == &settingsChrome && !P.settingsList) { P.settingsList = true; return true; }
        c->open = false;
        if (c == &settingsChrome) saveSettings();
        return true;
    }
    if (P.page == kNone || P.target <= 0.0f) // (or the sheet is on its way out)
        return false;
    if (P.fromMenu) phoneOpenPage(kMenu);
    else if (P.page == kSelPage) phoneDeselect();
    else P.target = 0;
    return true;
}

void SatelliteSim::phoneDeselect()
{
    PhoneUi &P = phoneUi();
    if (!followActive)
    {
        if (trackActive) stopTrack();
        selectedSatIndex = selectedPlanetIndex = selectedCometIndex = selectedStarIndex = selectedMoonBase = -1;
        selectedMoon = false;
    }
    if (P.page == kSelPage) P.target = 0;
}

static float detentH(const SatelliteSim *, float H, float T, float B, bool land, int page, int d)
{
    const float full = H - T - (land ? kEdge : 24.0f);
    const float peek = page == kSelPage ? 176.0f + B : std::min(236.0f + B, full * 0.6f);
    if (d <= 1) return std::min(peek, full);
    if (d == 2) return std::clamp(full * (land ? 0.72f : 0.56f), std::min(peek + 40.0f, full), full);
    return full;
}

void SatelliteSim::phoneOpenPage(int page)
{
    PhoneUi &P = phoneUi();
    const bool wasMenu = P.page == kMenu;
    if (page < 0 || page >= kPages || (page == kWeatherPage && weatherHidden())) { P.target = 0; return; }
    P.fromMenu = wasMenu && page != kMenu && page != kSelPage;
    P.page = page;
    P.hidden = false;
    P.resetScroll = true;
    P.detent = page == kSelPage ? 1 : P.land ? 3 : (page == kPlaces || page == kConstPage || page == kWeatherPage) ? 3 : 2;
    P.target = detentH(this, P.H, P.T, P.B, P.land, page, P.detent);
    if (page == kTimePage || page == kPlaces) { P.query.clear(); P.hits.clear(); P.searched = "\x01"; }
}

void SatelliteSim::phoneSkyTap(bool picked)
{
    PhoneUi &P = phoneUi();
    P.idle = 0.0f;
    if (picked)
    {
        P.hidden = false;
        if (phoneSelOpens()) phoneOpenPage(kSelPage);
        return;
    }
    if (P.page != kNone && P.target > 0.0f) { P.target = 0.0f; return; } // the first tap on the sky puts the sheet away
    if (phoneFlying()) return; // (everything that hides would take the controls from the thumb on them)
    P.hidden = P.barWas; // (not where it is now: a tap on the sky is known 0.3 s late, and the finger had called it back)
}

// Whether a new selection opens its sheet. Not under a thumb that flies: its name comes up at the top (phoneChips), and opens it.
bool SatelliteSim::phoneSelOpens()
{
    const PhoneUi &P = phoneUi();
    return !phoneFlying() || (P.page == kSelPage && P.target > 0.0f);
}

// A thumb goes to the menu button from memory: that must not select the star behind it.
bool SatelliteSim::phoneFadedBarTap(float x, float y)
{
    PhoneUi &P = phoneUi();
    const float room = P.W - P.L - P.R, w = barW(room, P.land && P.fly), x0 = P.L + (room - w) * 0.5f;
    if (P.barWas || !P.stack.empty() || (P.page != kNone && P.target > 0.0f) || x < x0 || x > x0 + w || y < P.H - P.B - kEdge - kBarH)
        return false;
    P.hidden = false;
    P.idle = 0.0f;
    return true;
}

void SatelliteSim::phoneSelection(const char (*lines)[kSelInfoLineLen], bool satellite, bool canTrack, bool onScreen)
{
    PhoneUi &P = phoneUi();
    P.sel = true;
    P.selSat = satellite;
    P.selTrack = canTrack;
    P.selOn = onScreen;
    P.selLines = lines;
    P.selKey = selectedSatIndex >= 0       ? 16 + selectedSatIndex * 8
               : selectedPlanetIndex >= 0  ? 1 + selectedPlanetIndex * 8
               : selectedCometIndex >= 0   ? 2 + selectedCometIndex * 8
               : selectedStarIndex >= 0    ? 3 + selectedStarIndex * 8
               : selectedMoonBase >= 0     ? 4 + selectedMoonBase * 8
                                           : 5;
}

void SatelliteSim::phoneBuild(const UIInput &inp, UIRenderer &ui, float dt)
{
    PhoneUi &P = phoneUi();
    if (!phoneProtoSay_.empty() && !showIntro && screenshotToastTimer <= 0.0f)
    {
        phoneToast(phoneProtoSay_, true);
        screenshotToastTimer = 8.0f;
        phoneProtoSay_.clear();
    }
    if (phoneCloudsWanted() && !phoneCloudsOn() && !showIntro && (screenshotToastTimer <= 0.0f || phoneCloudsSay_))
    {
        char buf[96];
        snprintf(buf, sizeof(buf), tx(Txt::PhFmtCloudsMaking), (int)(100.0f * phoneCloudsProgress()));
        phoneToast(buf, false);
        phoneCloudsSay_ = true;
    }
    else
    {
        if (phoneCloudsSay_ && !phoneCloudsWanted()) screenshotToastTimer = 0.0f; // (switched off on the way: the line goes with them)
        phoneCloudsSay_ = false;
    }
    if (!P.sel) P.selKey = 0;
    if (P.selKey != P.selKeyPrev)
    {
        if (P.selKey != 0 && P.stack.empty() && !showIntro) { if (phoneSelOpens()) phoneOpenPage(kSelPage); }
        else if (P.selKey == 0 && P.page == kSelPage) P.target = 0;
        P.selKeyPrev = P.selKey;
    }
    if (P.stack.empty())
    {
        phoneChips(inp, ui);
        phoneFlight(inp, ui, dt);
        phoneBar(inp, ui, dt);
        phoneSheet(inp, ui, dt);
    }
    else
    {
        phone::controls().move = glm::vec2(0);
        phone::controls().climb = 0;
        phone::controls().boost = false;
        P.holds.clear();
        P.flyShown = false;
    }
    P.sel = false;
}

// ─── Pieces ──────────────────────────────────────────────────────────────────
// A button of its own: an icon, with a word under it when there is room (h >= 54), or a word alone (icon < 0).
bool SatelliteSim::phoneIconButton(const UIInput &inp, UIRenderer &ui, const char *k, int idx, int icon, const char *label, float w,
                                   float h, bool on, bool enabled, float iconPx, bool bare)
{
    const Clay_ElementId id = CLAY_SIDI(key(k), (uint32_t)idx);
    const bool pr = enabled && Clay_PointerOver(id);
    const Clay_Color bg = on ? (pr ? Pal::btnAccentHv : Pal::btnAccent) : pr ? Pal::btnHover : bare ? Clay_Color{0, 0, 0, 0} : Pal::btnIdle;
    bool clicked = false;
    CLAY(id, {.layout = {.sizing = {w > 0.0f ? CLAY_SIZING_FIXED(w) : CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(h)},
                         .padding = {4, 4, 0, 0},
                         .childGap = 4,
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
              .backgroundColor = bg,
              .cornerRadius = CLAY_CORNER_RADIUS(10)})
    {
        const bool n = enabled && Clay_Hovered();
        if (enabled) sndClick(n, inp.lmbPressed);
        clicked = n && inp.lmbPressed;
        if (icon >= 0)
        {
            CLAY(CLAY_SIDI(key(k), (uint32_t)idx + 0x8000u),
                 {.layout = {.sizing = {CLAY_SIZING_FIXED(iconPx), CLAY_SIZING_FIXED(iconPx)}},
                  .image = {.imageData = (void *)(intptr_t)(icon + 1)}}) {}
        }
        if (label && *label && (icon < 0 || h >= 54.0f))
            CLAY_TEXT(cs(label), CLAY_TEXT_CONFIG({.textColor = enabled ? Pal::btnLabel : Pal::textHint, .fontSize = 13,
                                                   .wrapMode = CLAY_TEXT_WRAP_NONE}));
        else if (label)
            ui.tooltip(inp, Clay_Hovered(), label, 13);
    }
    return clicked;
}

// A slider for a thumb: its name and value on one line, then [-] track [+], all 44 high. It is dragged sideways only
// (UIRenderer::TouchZone::Slide), so a list full of them still scrolls.
bool SatelliteSim::phoneSlider(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, const char *label, float &v, float vmin,
                               float vmax, float step, const char *fmt, bool logScale, float fillFrom)
{
    PhoneUi &P = phoneUi();
    const uint32_t k = id.id;
    const auto sub = [&](uint32_t n) { return CLAY_IDI("PhSl", (int)((k ^ (n * 0x9E3779B1u)) & 0x7fffffffu)); };
    const Clay_ElementId track = sub(1);
    const auto toT = [&](float x) { return logScale ? std::log(std::max(x, 1e-6f) / vmin) / std::log(vmax / vmin) : (x - vmin) / (vmax - vmin); };
    bool changed = false;
    const Clay_ElementData td = Clay_GetElementData(track);
    const float kKnob = 24.0f;
    if (td.found && td.boundingBox.width > kKnob)
    {
        const Clay_BoundingBox b = td.boundingBox;
        Clay_BoundingBox sc = P.body;
        const float y0 = P.stack.empty() ? std::max(b.y, sc.y) : b.y, y1 = P.stack.empty() ? std::min(b.y + b.height, sc.y + sc.height) : b.y + b.height;
        if (y1 > y0) ui.touchZone(UIRenderer::TouchZone::Slide, b.x, y0, b.width, y1 - y0);
        if (P.slider == k && inp.lmbDown)
        {
            const float t = std::clamp((inp.mouseX - b.x - kKnob * 0.5f) / (b.width - kKnob), 0.0f, 1.0f);
            float nv = logScale ? vmin * std::pow(vmax / vmin, t) : vmin + t * (vmax - vmin);
            if (!logScale && step > 0.0f) nv = std::clamp(vmin + std::round((nv - vmin) / step) * step, vmin, vmax);
            if (!logScale && std::fabs(nv) < step * 0.5f) nv = 0.0f;
            changed = nv != v;
            v = nv;
        }
    }
    if (!inp.lmbDown && P.slider == k) P.slider = 0;
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 6, 2}, .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        CLAY(sub(2), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 8,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_BOTTOM}, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(sub(3), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
            {
                CLAY_TEXT(cs(label), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = 14}));
            }
            CLAY_TEXT(cs(uiKitStr(fmt, v)), CLAY_TEXT_CONFIG({.textColor = Pal::volValue, .fontId = ui.tabularFontId(), .fontSize = 14, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        CLAY(sub(4), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(kT)}, .childGap = 6, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            const float st = logScale ? 0.0f : step;
            if (phoneIconButton(inp, ui, "PhSlM", (int)(k & 0x3fffffffu), -1, "-", kT, kT, false))
            { v = logScale ? std::max(vmin, v / 1.1f) : std::max(vmin, v - st); changed = true; }
            CLAY(track, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}, .padding = {(uint16_t)(kKnob / 2), (uint16_t)(kKnob / 2), 0, 0},
                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}}})
            {
                const bool n = Clay_Hovered();
                phoneTarget();
                if (n && inp.lmbPressed) P.slider = k;
                const float t = std::clamp(toT(v), 0.0f, 1.0f), f0 = std::clamp(toT(fillFrom), 0.0f, 1.0f);
                const float lo = fillFrom > vmin ? std::min(t, f0) : 0.0f, hi = fillFrom > vmin ? std::max(t, f0) : t;
                const Clay_ElementId line = sub(5);
                CLAY(line, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(6)}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                            .backgroundColor = Pal::fieldBorder, .cornerRadius = CLAY_CORNER_RADIUS(3)})
                {
                    CLAY(sub(6), {.layout = {.sizing = {CLAY_SIZING_PERCENT(lo), CLAY_SIZING_GROW(0)}}}) {}
                    CLAY(sub(7), {.layout = {.sizing = {CLAY_SIZING_PERCENT(std::max(hi - lo, 0.0f)), CLAY_SIZING_GROW(0)}},
                                  .backgroundColor = Pal::btnAccent, .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
                }
                if (td.found)
                {
                    const float span = std::max(0.0f, td.boundingBox.width - kKnob);
                    CLAY(sub(8), {.layout = {.sizing = {CLAY_SIZING_FIXED(kKnob), CLAY_SIZING_FIXED(kKnob)}},
                                  .backgroundColor = P.slider == k ? Pal::textBright : Pal::volLabel,
                                  .cornerRadius = CLAY_CORNER_RADIUS(kKnob * 0.5f),
                                  .floating = {.offset = {t * span, 0}, .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_CENTER, .parent = CLAY_ATTACH_POINT_LEFT_CENTER},
                                               .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH, .attachTo = CLAY_ATTACH_TO_PARENT, .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT}}) {}
                }
            }
            if (phoneIconButton(inp, ui, "PhSlP", (int)(k & 0x3fffffffu), -1, "+", kT, kT, false))
            { v = logScale ? std::min(vmax, v * 1.1f) : std::min(vmax, v + st); changed = true; }
        }
    }
    return changed;
}

// ─── What is followed or tracked while no sheet says so, and "Go to ... again" ──
void SatelliteSim::phoneChips(const UIInput &inp, UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    const bool sheet = P.page != kNone && (P.page == kSelPage || P.h > P.H * 0.7f);
    if (sheet || P.hidden) return;
    const char *text = nullptr;
    int act = 0;
    if (followActive)
    {   // (followLabel is tx(FmtFollowing) around the name: the words before its %s go)
        const char *f = tx(Txt::FmtFollowing), *at = strstr(f, "%s"), *name = followLabel;
        if (at && strncmp(name, f, (size_t)(at - f)) == 0) name += at - f;
        text = uiKitStr(tx(Txt::PhFmtFollowing), nameLen(name), name);
        act = 1;
    }
    else if (trackActive && P.sel) { text = uiKitStr(tx(Txt::PhFmtTracking), nameLen(P.selLines[0]), P.selLines[0]); act = 2; }
    else if (P.sel) { text = uiKitStr("%.*s", nameLen(P.selLines[0]), P.selLines[0]); act = 3; }
    else if (P.idle < kBarHoldS && followAgainUntil > glfwGetTime() && !cineActive() && (followLastIdx >= 0 || followLastIsTr) &&
             std::abs((double)simDayJ2000 * 86400.0 + simSecInDay - followAgainSimT) <= 600.0)
    { text = uiKitStr(tx(Txt::PhFmtBackTo), followLastLabel[0] ? nameLen(followLastLabel) : 15, followLastLabel[0] ? followLastLabel : "the last object"); act = 4; }
    if (!text) return;
    {   // its end gives way where it does not fit
        const float room = P.W - P.L - P.R - 2 * kEdge - kT - 24.0f;
        int n = (int)strlen(text);
        if (ui.textAdvance(text, n, 14.0f) > room)
        {
            while (n > 1 && ui.textAdvance(text, n, 14.0f) + ui.textAdvance("...", 3, 14.0f) > room) --n;
            text = uiKitStr("%.*s...", n, text);
        }
    }
    bool open = false, stop = false;
    CLAY(CLAY_ID("PhChip"), {.layout = {.sizing = {CLAY_SIZING_FIT(0, P.W - P.L - P.R - 2 * kEdge), CLAY_SIZING_FIXED(kT)}, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                             .backgroundColor = Pal::panelBg, .cornerRadius = CLAY_CORNER_RADIUS(kT * 0.5f),
                             .floating = {.offset = {(P.L - P.R) * 0.5f, P.T + kEdge}, .zIndex = 5, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        CLAY(CLAY_ID("PhChipText"), {.layout = {.sizing = {CLAY_SIZING_FIT(kT), CLAY_SIZING_FIXED(kT)}, .padding = {16, 6, 0, 0}, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}}, .clip = {.horizontal = true}})
        {
            const bool n = Clay_Hovered();
            sndClick(n, inp.lmbPressed);
            open = n && inp.lmbPressed;
            CLAY_TEXT(cs(text), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = 14, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        stop = phoneIconButton(inp, ui, "PhChipX", 0, kIcClose, nullptr, kT, kT, false, true, 14.0f, true);
    }
    phoneCapture(ui, CLAY_ID("PhChip"));
    if (act == 4)
    {
        if (open)
        {
            std::string m;
            if (!followReturn(&m)) phoneToast(m, true);
        }
        if (open || stop) followAgainUntil = 0.0;
    }
    else if (stop)
    {
        if (followActive) stopFollow(true);
        phoneDeselect();
    }
    else if (open) // (following without a selection: what is followed becomes it)
    {
        if (!P.sel && followSatIndex >= 0) selectSatellite(followSatIndex);
        phoneOpenPage(kSelPage);
    }
}

void SatelliteSim::phoneToast(const std::string &m, bool warn)
{
    snprintf(screenshotToastText, sizeof(screenshotToastText), "%s", m.c_str());
    screenshotToastTimer = 2.5f;
    screenshotToastWarn = warn;
}

void SatelliteSim::phoneCapture(UIRenderer &ui, Clay_ElementId id)
{
    const Clay_ElementData d = Clay_GetElementData(id);
    if (d.found) ui.addMouseCaptureRect(d.boundingBox.x, d.boundingBox.y, d.boundingBox.width, d.boundingBox.height);
}

// ─── The bar ─────────────────────────────────────────────────────────────────
void SatelliteSim::phoneBar(const UIInput &inp, UIRenderer &ui, float dt)
{
    PhoneUi &P = phoneUi();
    const bool sheet = P.page != kNone && P.target > 0.0f;
    const float room = P.W - P.L - P.R - (sheet && P.land ? P.sheetW : 0.0f);
    const float w = barW(room, P.land && P.fly);
    const bool fits = !sheet || (P.land && !P.fly && w >= 330.0f);
    const bool want = fits && !P.hidden && P.idle < kBarHoldS;
    if (P.land || P.holds.empty()) // (in portrait the flying controls stand on it: not while one is held)
        P.barY += ((want ? 0.0f : 1.0f) - P.barY) * std::min(1.0f, dt * (want ? 14.0f : 7.0f));
    if (P.barY > 0.985f) { P.barY = 1.0f; return; }
    if (P.barY < 0.004f) P.barY = 0.0f;
    static char date[24], clock[16];
    {
        time_t t = (time_t)(simDayJ2000 * 86400LL + (int64_t)simSecInDay) + 946728000;
        if (struct tm *u = gmtime(&t))
        {
            snprintf(date, sizeof(date), "%04d-%02d-%02d", u->tm_year + 1900, u->tm_mon + 1, u->tm_mday);
            snprintf(clock, sizeof(clock), "%02d:%02d:%02d", u->tm_hour, u->tm_min, u->tm_sec);
        }
    }
    const float x = P.L + (room - w) * 0.5f, y = P.H - P.B - kEdge - kBarH + P.barY * (kBarH + kEdge + P.B + 4.0f);
    CLAY(CLAY_ID("PhBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(kBarH)}, .padding = {4, 3, 3, 3}, .childGap = 2,
                                       .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                            .backgroundColor = Pal::panelBg, .cornerRadius = CLAY_CORNER_RADIUS(14),
                            .floating = {.offset = {x, y}, .zIndex = 5, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        const Clay_ElementId tid = CLAY_ID("PhBarClock");
        CLAY(tid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(kT)}, .padding = {10, 4, 0, 0}, .childGap = 1,
                              .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                   .backgroundColor = Clay_PointerOver(tid) ? Pal::btnHover : Clay_Color{0, 0, 0, 0}, .cornerRadius = CLAY_CORNER_RADIUS(10)})
        {
            const bool n = Clay_Hovered();
            sndClick(n, inp.lmbPressed);
            if (n && inp.lmbPressed) phoneOpenPage(kTimePage);
            CLAY_TEXT(cs(clock), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontId = ui.tabularFontId(), .fontSize = 16, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            CLAY_TEXT(cs(date), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontId = ui.tabularFontId(), .fontSize = 13, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        if (phoneIconButton(inp, ui, "PhBarPlay", 0, timePaused ? kIcPlay : kIcPause, nullptr, kT, kT, timePaused, true, 18.0f, true))
            timePaused = !timePaused;
        const char *sp = uiKitStr("%s%s", timeDir < 0.0f ? "-" : "", kTimeLabels[timeScaleIdx]);
        if (phoneIconButton(inp, ui, "PhBarSpeed", 0, -1, sp, 48.0f, kT, false, true, 0.0f, true)) phoneOpenPage(kTimePage);
        if (phoneIconButton(inp, ui, "PhBarFly", 0, kIcMove, nullptr, kT, kT, P.fly, true, 22.0f, true)) P.fly = !P.fly;
        if (phoneIconButton(inp, ui, "PhBarMenu", 0, kIcMenu, nullptr, kT, kT, false, true, 22.0f, true)) phoneOpenPage(kMenu);
    }
    if (P.barY < 0.6f) phoneCapture(ui, CLAY_ID("PhBar"));
}

// ─── Flying ──────────────────────────────────────────────────────────────────
void SatelliteSim::phoneFlight(const UIInput &inp, UIRenderer &ui, float dt)
{
    PhoneUi &P = phoneUi();
    phone::Controls &C = phone::controls();
    C.move = glm::vec2(0);
    C.climb = 0.0f;
    // Portrait: a sheet above its peek has the thumbs' place.
    const bool sheet = P.page != kNone && P.target > 0.0f;
    const bool covered = sheet && !P.land && P.h > 290.0f + P.B;
    const bool show = P.fly && !P.hidden && !covered && !showIntro;
    C.boost = P.fly && P.boost;
    if (!show)
    {
        P.holds.clear();
        P.flyShown = false;
        P.knob = glm::vec2(0);
        if (!P.fly) C.boost = false;
        return;
    }
    // They stand on the bar or the sheet, and beside it in landscape; but still while a finger is on one (a turn of the screen moves them).
    if (P.holds.empty() || !P.flyShown || P.flyW != P.W || P.flyH != P.H)
    {
        P.flyBase = sheet && !P.land ? P.H - P.h : P.H - P.B - (P.land ? 0.0f : (kBarH + kEdge) * (1.0f - P.barY));
        P.flyRight = P.W - P.R - (sheet && P.land ? P.sheetW : 0.0f);
    }
    P.flyShown = true;
    P.flyW = P.W; P.flyH = P.H;
    const float base = P.flyBase, right = P.flyRight;
    const glm::vec2 c = P.stickC = glm::vec2(P.L + 14.0f + kStickR, base - 14.0f - kStickR);

    const auto st = std::find_if(P.holds.begin(), P.holds.end(), [](const auto &h) { return h.what == kCtlStick; });
    const bool steer = st != P.holds.end();
    if (steer)
    {
        glm::vec2 d = (st->pos - st->c) / (kStickR - kKnobR * 0.4f);
        const float l = glm::length(d);
        if (l > 1.0f) d /= l;
        P.knob = d;
        const float m = std::min(l, 1.0f), dead = 0.12f;
        if (m > dead) C.move = glm::vec2(d.x, -d.y) / std::max(glm::length(d), 1e-4f) * ((m - dead) / (1.0f - dead));
    }
    else P.knob -= P.knob * std::min(1.0f, dt * 20.0f);

    CLAY(CLAY_ID("PhStick"), {.layout = {.sizing = {CLAY_SIZING_FIXED(kStickR * 2), CLAY_SIZING_FIXED(kStickR * 2)}},
                              .backgroundColor = Clay_Color{0, 0, 0, 70}, .cornerRadius = CLAY_CORNER_RADIUS(kStickR),
                              .floating = {.offset = {c.x - kStickR, c.y - kStickR}, .zIndex = 4, .attachTo = CLAY_ATTACH_TO_ROOT},
                              .border = {.color = {255, 255, 255, 70}, .width = CLAY_BORDER_ALL(1)}})
    {
        phoneTarget();
        CLAY(CLAY_ID("PhStickKnob"), {.layout = {.sizing = {CLAY_SIZING_FIXED(kKnobR * 2), CLAY_SIZING_FIXED(kKnobR * 2)}},
                                      .backgroundColor = steer ? Clay_Color{255, 255, 255, 150} : Clay_Color{255, 255, 255, 84}, .cornerRadius = CLAY_CORNER_RADIUS(kKnobR),
                                      .floating = {.offset = {P.knob.x * (kStickR - kKnobR), P.knob.y * (kStickR - kKnobR)}, .zIndex = 4,
                                                   .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER},
                                                   .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH, .attachTo = CLAY_ATTACH_TO_PARENT}}) {}
    }
    ui.addMouseCaptureRect(c.x - kStickR - 10.0f, c.y - kStickR - 10.0f, 2 * kStickR + 20.0f, 2 * kStickR + 20.0f);

    // Right: up over down at the thumb, boost and the gyroscope beside them.
    const float gap = 8.0f, gx = right - 14.0f - 2 * kFlyBtn - gap, gy = base - 14.0f - 2 * kFlyBtn - gap;
    struct B { const char *id; int icon; const char *label; int col, row; };
    const B bs[4] = {{"PhFlyGyro", kIcGyro, "Gyro", 0, 0}, {"PhFlyBoost", kIcBoost, "Boost", 0, 1}, {"PhFlyUp", kIcUp, "Up", 1, 0}, {"PhFlyDown", kIcDown, "Down", 1, 1}};
    for (int i = 0; i < 4; ++i)
    {
        const float x = gx + bs[i].col * (kFlyBtn + gap), y = gy + bs[i].row * (kFlyBtn + gap);
        P.btnAt[i] = {x, y};
        const bool held = i >= kCtlUp && std::any_of(P.holds.begin(), P.holds.end(), [&](const auto &h) { return h.what == i; });
        if (held) C.climb += i == kCtlUp ? 1.0f : -1.0f;
        const bool on = i == kCtlGyro ? C.gyro : i == kCtlBoost ? P.boost : held;
        const Clay_ElementId id = CLAY_SID(key(bs[i].id));
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(kFlyBtn), CLAY_SIZING_FIXED(kFlyBtn)}, .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = on ? Pal::btnAccent : Clay_Color{0, 0, 0, 110}, .cornerRadius = CLAY_CORNER_RADIUS(kFlyBtn * 0.5f),
                  .floating = {.offset = {x, y}, .zIndex = 4, .attachTo = CLAY_ATTACH_TO_ROOT},
                  .border = {.color = {255, 255, 255, 70}, .width = CLAY_BORDER_ALL(1)}})
        {
            const bool h = Clay_Hovered();
            if (i < 2)
            {
                sndClick(h, inp.lmbPressed);
                if (h && inp.lmbPressed) { if (i == 0) phoneGyro(!C.gyro); else P.boost = !P.boost; }
            }
            else phoneTarget();
            ui.tooltip(inp, h, bs[i].label, 13);
            CLAY(CLAY_SIDI(key(bs[i].id), 1u), {.layout = {.sizing = {CLAY_SIZING_FIXED(24), CLAY_SIZING_FIXED(24)}}, .image = {.imageData = (void *)(intptr_t)(bs[i].icon + 1)}}) {}
        }
        ui.addMouseCaptureRect(x - 4.0f, y - 4.0f, kFlyBtn + 8.0f, kFlyBtn + 8.0f);
    }
    C.climb = std::clamp(C.climb, -1.0f, 1.0f);
    C.boost = P.boost;
}

void SatelliteSim::phoneGyro(bool on)
{
    phone::controls().gyro = on;
    if (on)
    {
        glm::quat q;
        if (!phone::requestGyro() && !phone::attitude(q)) { phone::controls().gyro = false; phoneToast(tx(Txt::PhNoGyro), true); }
    }
}

// ─── The sheet ───────────────────────────────────────────────────────────────
void SatelliteSim::phoneSheet(const UIInput &inp, UIRenderer &ui, float dt)
{
    PhoneUi &P = phoneUi();
    if (P.page == kNone) return;
    const float hs[4] = {0.0f, detentH(this, P.H, P.T, P.B, P.land, P.page, 1), detentH(this, P.H, P.T, P.B, P.land, P.page, 2), detentH(this, P.H, P.T, P.B, P.land, P.page, 3)};
    if (P.target > 0.0f && !P.drag) P.target = hs[std::clamp(P.detent, 1, 3)]; // (the screen turned, the keyboard came)
    if (P.kb > 0.0f && P.target > 0.0f) P.target = hs[3];

    // A finger on it: the header pulls it both ways; the page pulls it up until it is full, and down when it is at its top.
    const Clay_ElementId bodyId = CLAY_IDI("PhSheetBody", P.page);
    const Clay_ScrollContainerData sd = Clay_GetScrollContainerData(bodyId);
    if (P.resetScroll && sd.found) { sd.scrollPosition->y = 0; P.resetScroll = false; }
    if (ui.touchUndecided())
    {
        const float sx = ui.touchStartX(), sy = ui.touchStartY();
        const bool atTop = !sd.found || sd.scrollPosition->y > -0.5f;
        if (inBox(P.head, sx, sy)) ui.touchClaim(true, true);
        else if (inBox(P.body, sx, sy)) ui.touchClaim(P.detent < 3 && hs[3] > P.h + 4.0f, atTop);
    }
    if (ui.touchClaimed())
    {
        if (!P.drag) { P.drag = true; P.dragH0 = P.h; }
        P.h = std::clamp(P.dragH0 - ui.touchDy(), 0.0f, hs[3]);
    }
    else if (P.drag)
    {
        P.drag = false;
        const int was = P.detent;
        // Where it was heading a moment on; a flick always takes the next stop that way.
        const float v = -ui.touchVelY(), to = P.h + v * 0.18f;
        int best = 0;
        for (int i = 1; i < 4; ++i)
            if (std::fabs(hs[i] - to) < std::fabs(hs[best] - to)) best = i;
        if (std::fabs(v) > 500.0f)
        {
            best = v > 0 ? 3 : 0;
            for (int i = 1; i < 4; ++i)
                if (v > 0 ? hs[4 - i] > P.h + 8.0f : hs[i] < P.h - 8.0f) best = v > 0 ? 4 - i : i;
        }
        if (best == 0)
        {
            P.target = 0.0f;
            if (P.page == kSelPage && !followActive && !trackActive) phoneDeselect();
        }
        else { P.detent = best; P.target = hs[best]; }
        if (best == 1 && was != 1) P.resetScroll = true; // (the peek is the page's top: the buttons)
    }
    if (!P.drag)
    {
        P.h += (P.target - P.h) * std::min(1.0f, dt * 16.0f);
        if (std::fabs(P.h - P.target) < 0.7f) P.h = P.target;
    }
    if (P.h <= 1.0f && P.target <= 0.0f && !P.drag)
    {
        P.page = kNone;
        P.h = 0.0f;
        P.idle = 0.0f;
        P.head = P.body = Clay_BoundingBox{};
        return;
    }

    const int page = P.page;
    static const Txt kTitle[kPages] = {Txt::PhMenu, Txt::PhPlaces, Txt::PhTime, Txt::PhView, Txt::PhTileConst, Txt::PhMenu, Txt::PhTileWeather};
    const float bodyPadB = P.B + 14.0f;
    Clay_Color bg = Pal::panelSolid;
    bg.a = 255.0f; // (a few percent of a sunlit station is already too much behind text)
    CLAY(CLAY_ID("PhSheet"), {.layout = {.sizing = {CLAY_SIZING_FIXED(P.sheetW), CLAY_SIZING_FIXED(std::max(P.h, 1.0f))}, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                              .backgroundColor = bg, .cornerRadius = {18, 18, 0, 0},
                              .floating = {.offset = {P.sheetX, P.H - P.h}, .zIndex = 8, .attachTo = CLAY_ATTACH_TO_ROOT},
                              .clip = {.horizontal = true}, // (not vertical: a box clipped that way lets its page grow instead of scroll)
                              .border = {.color = Pal::windowBorder, .width = {.top = 1}}})
    {
        CLAY(CLAY_ID("PhSheetHead"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_CENTER}, .layoutDirection = CLAY_TOP_TO_BOTTOM}})
        {
            CLAY(CLAY_ID("PhSheetGrip"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(kHandleH)}, .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
            {
                CLAY(CLAY_ID("PhSheetGripBar"), {.layout = {.sizing = {CLAY_SIZING_FIXED(40), CLAY_SIZING_FIXED(4)}}, .backgroundColor = Pal::textHint, .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
            }
            CLAY(CLAY_ID("PhSheetTitleRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kT)}, .padding = {(uint16_t)(P.fromMenu ? 4 : 16), 6, 0, 0}, .childGap = 6,
                                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                if (page == kSelPage) phonePageSelection(inp, ui, true);
                else
                {
                    if (P.fromMenu && phoneIconButton(inp, ui, "PhSheetBack", 0, kIcLeft, nullptr, kT, kT, false, true, 18.0f, true)) phoneOpenPage(kMenu);
                    CLAY(CLAY_ID("PhSheetTitle"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                    {
                        CLAY_TEXT(txc(kTitle[page]), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = 18, .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                    if (phoneIconButton(inp, ui, "PhSheetClose", 0, kIcClose, nullptr, kT, kT, false, true, 16.0f, true)) P.target = 0.0f;
                }
            }
        }
        CLAY(bodyId, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}, .padding = {14, (uint16_t)(14 + (P.land ? P.R : 0.0f)), 6, (uint16_t)bodyPadB}, .childGap = 6, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                      .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
        {
            switch (page)
            {
            case kMenu: phonePageMenu(inp, ui); break;
            case kPlaces: phonePagePlaces(inp, ui); break;
            case kTimePage: phonePageTime(inp, ui); break;
            case kViewPage: phonePageView(inp, ui); break;
            case kConstPage: phonePageConstellations(inp, ui); break;
            case kSelPage: phonePageSelection(inp, ui, false); break;
            case kWeatherPage: phonePageWeather(inp, ui); break;
            default: break;
            }
        }
    }
    const Clay_ElementData hd = Clay_GetElementData(CLAY_ID("PhSheetHead")), bd = Clay_GetElementData(bodyId);
    P.head = hd.found ? hd.boundingBox : Clay_BoundingBox{};
    P.body = bd.found ? bd.boundingBox : Clay_BoundingBox{};
    ui.addMouseCaptureRect(P.sheetX, P.H - P.h, P.sheetW, P.h);
}

void SatelliteSim::phoneHeading(const char *k, int idx, const char *text)
{
    CLAY(CLAY_SIDI(key(k), (uint32_t)idx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 10, 2}}})
    {
        CLAY_TEXT(cs(text), CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = 13, .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
}

// Buttons of equal width, `cols` to a row. The one pressed, or -1. `on`: a lit one.
int SatelliteSim::phoneGrid(const UIInput &inp, UIRenderer &ui, const char *k, const int *icons, const char *const *labels, int count, int cols, float h, int on, uint32_t disabled)
{
    int hit = -1;
    for (int r = 0; r * cols < count; ++r)
        CLAY(CLAY_SIDI(key(k), 0x4000u + (uint32_t)r), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 6, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            for (int c = 0; c < cols; ++c)
            {
                const int i = r * cols + c;
                if (i >= count) { CLAY(CLAY_SIDI(key(k), 0x5000u + (uint32_t)i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {} continue; }
                // Equal shares of the row: GROW alone would give a long word more than its neighbours.
                CLAY(CLAY_SIDI(key(k), 0x6000u + (uint32_t)i), {.layout = {.sizing = {CLAY_SIZING_PERCENT(1.0f / cols), CLAY_SIZING_FIT(0)}}})
                {
                    if (phoneIconButton(inp, ui, k, i, icons ? icons[i] : -1, labels[i], 0.0f, h, on == i, !(disabled >> i & 1u))) hit = i;
                }
            }
        }
    return hit;
}

// ─── Pages ───────────────────────────────────────────────────────────────────
void SatelliteSim::phonePageMenu(const UIInput &inp, UIRenderer &ui)
{
    enum Tile { Places, Bookmarks, Sky, Missions, Satellites, Time, View, Stats, Picture, Hq, Weather, Settings };
    struct Entry { Tile tile; int icon; Txt name; };
    static const Entry kTiles[] = {{Places, kIcSearch, Txt::PhTilePlaces}, {Bookmarks, kIcBookmark, Txt::PhTileBookmarks}, {Sky, kIcSkyEvents, Txt::PhTileSky},
                                   {Missions, kIcMissions, Txt::PhTileMissions}, {Satellites, kIcTrack, Txt::PhTileConst}, {Time, kIcClock, Txt::PhTileTime},
                                   {View, kIcView, Txt::PhTileView}, {Stats, kIcStats, Txt::PhTileStats}, {Picture, kIcCamera, Txt::PhTilePicture},
                                   {Hq, kIcPhoto, Txt::PhTileHq}, {Weather, kIcWeather, Txt::PhTileWeather}, {Settings, kIcSettings, Txt::PhTileSettings}};
    constexpr int kMost = (int)(sizeof(kTiles) / sizeof(kTiles[0]));
    int icons[kMost], n = 0;
    const char *labels[kMost];
    Tile tiles[kMost];
    for (const Entry &e : kTiles)
        if (e.tile != Weather || !weatherHidden())
            tiles[n] = e.tile, icons[n] = e.icon, labels[n++] = tx(e.name);
    // (four to a row on its side: all of them show)
    const int c = phoneGrid(inp, ui, "PhTile", icons, labels, n, phoneUi().land ? 4 : 3, 72.0f, -1);
    if (c < 0) return;
    const auto window = [&](WindowChrome &w) { w.open = true; phoneUi().target = 0.0f; };
    switch (tiles[c])
    {
    case Places: phoneOpenPage(kPlaces); break;
    case Bookmarks: window(bmChrome); break;
    case Sky: window(skChrome); skUpcomingWall = -1e300; break;
    case Missions: window(msChrome); msNextWall = msPinWall = -1e300; break;
    case Satellites: phoneOpenPage(kConstPage); break;
    case Time: phoneOpenPage(kTimePage); break;
    case View: phoneOpenPage(kViewPage); break;
    case Stats: window(satStatsChrome); satStatsWant(4); break;
    case Picture: requestScreenshot(false); phoneUi().target = 0.0f; break;
    case Hq: requestPhoto(); phoneUi().target = 0.0f; break;
    case Weather: phoneOpenPage(kWeatherPage); wxRowsWall = -1e300; break;
    case Settings: window(settingsChrome); break;
    }
}

void SatelliteSim::phonePagePlaces(const UIInput &inp, UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    const float w = phoneContentW();
    const Clay_ElementId fid = CLAY_ID("PhPlaceField");
    const bool committed = textField(inp, ui, fid, P.query, w, 14, nullptr, 80);
    const std::string live = textEdit_.id == fid.id ? textEdit_.buf : P.query;
    if (live != P.searched)
    {
        P.searched = live;
        P.hits.clear();
        if (live.size() >= 2) placeSearch(live, 8, P.hits);
    }
    const auto went = [&](const std::string &name) { phoneToast(name, false); P.target = 0.0f; P.query.clear(); };
    if (live.empty())
        CLAY(CLAY_ID("PhPlaceNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 0}}})
        {
            CLAY_TEXT(txc(Txt::PhNotePlace), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13}));
        }
    if (committed)
    {
        if (!P.hits.empty()) { const PlaceHit h = P.hits[0]; placeGo(h); went(h.name); return; }
        if (P.query.find(',') != std::string::npos && setLatLonFromText(P.query, true)) { went(P.query); return; }
        phoneToast(tx(Txt::PhNoMatch), true);
    }
    if (live.size() >= 2)
    {
        for (size_t i = 0; i < P.hits.size(); ++i)
            if (phoneRow(inp, ui, "PhPlace", (int)i, P.hits[i].name.c_str(), nullptr)) { textEditCancel(); const PlaceHit h = P.hits[i]; placeGo(h); went(h.name); return; }
        if (P.hits.empty()) phoneHeading("PhPlaceNone", 0, tx(Txt::PhNoMatch));
        return;
    }
    phoneHeading("PhPlHd", 0, tx(Txt::PhSecLandmarks));
    {
        const char *names[std::size(kLandmarks)];
        for (size_t i = 0; i < std::size(kLandmarks); ++i) names[i] = kLandmarks[i].name;
        const int c = phoneGrid(inp, ui, "PhLandmark", nullptr, names, (int)std::size(kLandmarks), 2, kT);
        if (c >= 0)
        {
            const Landmark &k = kLandmarks[c];
            placeGoTo(k.lat, k.lon, 0.0f, k.aglM);
            camAimAzEl(glm::degrees(std::atan2((k.toLon - k.lon) * std::cos(glm::radians(k.lat)), k.toLat - k.lat)), k.el);
            went(k.name);
            return;
        }
    }
    phoneHeading("PhPlHd", 1, tx(Txt::PhSecHeight));
    {
        static const char *names[] = {"2 m", "100 m", "1 km", "10 km", "100 km", "550 km", "2000 km", "35786 km"};
        const int c = phoneGrid(inp, ui, "PhHeight", nullptr, names, 8, 4, kT);
        if (c >= 0)
        {
            const bool msl = altModeSeaLevel;
            altModeSeaLevel = false; // above the ground, whatever the gauge shows
            setAltitudeFromText(names[c]);
            altModeSeaLevel = msl;
        }
    }
    phoneHeading("PhPlHd", 2, tx(Txt::PhSecWhere));
    {
        const char *lab[3] = {tx(Txt::PhLblLat), tx(Txt::PhLblLon), tx(Txt::PhLblAlt)};
        std::string *val[3] = {&P.lat, &P.lon, &P.alt};
        for (int i = 0; i < 3; ++i)
        {
            const Clay_ElementId id = CLAY_IDI("PhCoord", i);
            if (textEdit_.id != id.id && textEdit_.doneId != id.id)
                *val[i] = i == 0 ? uiKitStr("%.4f %c", std::fabs(obsLatDeg), obsLatDeg < 0 ? 'S' : 'N')
                        : i == 1 ? uiKitStr("%.4f %c", std::fabs(obsLonDeg), obsLonDeg < 0 ? 'W' : 'E')
                                 : uiKitStr(unitSystem == UnitSystem::Imperial ? "%.2f mi" : "%.2f km", obsHeightOffset / (unitSystem == UnitSystem::Imperial ? 1609.344f : 1000.0f));
            CLAY(CLAY_IDI("PhCoordRow", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 8, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                CLAY(CLAY_IDI("PhCoordLbl", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                {
                    CLAY_TEXT(cs(lab[i]), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = 14, .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
                if (textField(inp, ui, id, *val[i], w * 0.6f, 12, nullptr, 40) && !(i == 2 ? setAltitudeFromText(*val[i]) : setLatLonFromText(*val[i], i == 0)))
                    phoneToast(uiKitStr("%s?", val[i]->c_str()), true);
            }
        }
    }
}

// A line that is one button: a name, and a word at its right end.
bool SatelliteSim::phoneRow(const UIInput &inp, UIRenderer &ui, const char *k, int idx, const char *label, const char *right, bool on)
{
    (void)ui;
    const Clay_ElementId id = CLAY_SIDI(key(k), (uint32_t)idx);
    bool clicked = false;
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kT + 2.0f)}, .padding = {12, 12, 6, 6}, .childGap = 8, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
              .backgroundColor = Clay_PointerOver(id) ? Pal::btnHover : on ? Pal::btnAccent : Pal::btnIdle, .cornerRadius = CLAY_CORNER_RADIUS(10)})
    {
        const bool n = Clay_Hovered();
        sndClick(n, inp.lmbPressed);
        clicked = n && inp.lmbPressed;
        CLAY(CLAY_SIDI(key(k), (uint32_t)idx + 0x8000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            CLAY_TEXT(cs(label), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = 15}));
        }
        if (right) CLAY_TEXT(cs(right), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13, .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    return clicked;
}

void SatelliteSim::phonePageTime(const UIInput &inp, UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    const float w = phoneContentW();
    const Clay_ElementId fid = CLAY_ID("PhTimeField");
    if (textEdit_.id != fid.id && textEdit_.doneId != fid.id)
    {
        time_t t = (time_t)(simDayJ2000 * 86400LL + (int64_t)simSecInDay) + 946728000;
        if (struct tm *u = gmtime(&t))
            P.clock = uiKitStr("%04d-%02d-%02d %02d:%02d:%02d", u->tm_year + 1900, u->tm_mon + 1, u->tm_mday, u->tm_hour, u->tm_min, u->tm_sec);
    }
    if (textField(inp, ui, fid, P.clock, w, 15, nullptr, 40) && !setSimTimeFromText(P.clock))
        phoneToast(uiKitStr(tx(Txt::ToastNotATimeTry204012), P.clock.c_str()), true);
    {
        const int ic[4] = {-1, kIcLeft, timePaused ? kIcPlay : kIcPause, kIcRight};
        const char *lb[4] = {tx(Txt::PhBtnReverse), tx(Txt::PhBtnSlower), timePaused ? tx(Txt::PhBtnPlay) : tx(Txt::PhBtnPause), tx(Txt::PhBtnFaster)};
        const uint32_t off = (timeScaleIdx <= 0 ? 2u : 0u) | (timeScaleIdx >= kNumTimeScales - 1 ? 8u : 0u);
        switch (phoneGrid(inp, ui, "PhTimeBtn", ic, lb, 4, 4, 58.0f, timeDir < 0.0f ? 0 : -1, off))
        {
        case 0: toggleTimeDirection(); break;
        case 1: timeScaleIdx = std::max(0, timeScaleIdx - 1); break;
        case 2: timePaused = !timePaused; break;
        case 3: timeScaleIdx = std::min(kNumTimeScales - 1, timeScaleIdx + 1); break;
        default: break;
        }
    }
    phoneHeading("PhTiHd", 0, tx(Txt::PhSecSpeed));
    if (const int c = phoneGrid(inp, ui, "PhSpeed", nullptr, kTimeLabels, kNumTimeScales, 5, kT, timeScaleIdx); c >= 0) timeScaleIdx = c;
    phoneHeading("PhTiHd", 1, tx(Txt::PhSecJump));
    static const char *kJump[] = {"-1 d", "-1 h", "-10 m", "+10 m", "+1 h", "+1 d"};
    static const double kJumpS[] = {-86400, -3600, -600, 600, 3600, 86400};
    if (const int c = phoneGrid(inp, ui, "PhJump", nullptr, kJump, 6, 3, kT); c >= 0)
    {
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay + kJumpS[c], d = std::floor(t / 86400.0);
        simDayJ2000 = (int64_t)d;
        simSecInDay = t - d * 86400.0;
        skyTaaHistValid = false; // as setSimTimeFromText: nothing temporal may carry the old moment over
        cv2HistoryValid = false;
    }
}

void SatelliteSim::phonePageView(const UIInput &inp, UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    float fov = shortFov(camera.fovYDeg); // (the shorter side's, as it is saved: it stays when the phone is turned)
    if (phoneSlider(inp, ui, CLAY_ID("PhFov"), tx(Txt::PhLblFov), fov, camera.kMinFovDeg, std::max(shortFov(camera.kMaxFovDeg), fov), 1.0f, "%.1f", true))
        camera.fovYDeg = std::clamp(viewFov(fov), camera.kMinFovDeg, camera.kMaxFovDeg);
    phoneSlider(inp, ui, CLAY_ID("PhExposure"), tx(Txt::PhLblExposure), cv2ExposureEV, -3.0f, 3.0f, 0.1f, "%+.1f", false, 0.0f);
    bool autoOn = cv2AutoExposure > 0.01f;
    if (autoOn) hudAutoExpSaved_ = cv2AutoExposure;
    if (uiToggleRow(inp, ui, "PhAutoExp", 0, tx(Txt::LblAutoExposure), autoOn)) cv2AutoExposure = autoOn ? std::clamp(hudAutoExpSaved_, 0.1f, 1.0f) : 0.0f;
    bool gyro = phone::controls().gyro;
    if (uiToggleRow(inp, ui, "PhGyroRow", 0, tx(Txt::PhLblGyro), gyro)) phoneGyro(gyro);
    uiToggleRow(inp, ui, "PhFlyRow", 0, tx(Txt::PhLblFly), P.fly);
    static const char *kFrames[2] = {tx(Txt::OptFrameEarth), tx(Txt::OptFrameStars)};
    if (const int c = uiChoiceRow(inp, ui, "PhFrame", 0, tx(Txt::LblReferenceFrame), kFrames, 2, inertialActive ? 1 : 0); c >= 0 && (c == 1) != inertialActive)
    {
        if (c == 1) inertialStart(obsHeightOffset > 100000.0f);
        else inertialStop();
    }
    uiToggleRow(inp, ui, "PhCine", 0, tx(Txt::LblCinematicMode), cinematicLatched);
    uiToggleRow(inp, ui, "PhCorona", 0, tx(Txt::LblCoronagraph), inertialOcculter);
    uiToggleRow(inp, ui, "PhGlasses", 0, tx(Txt::LblEclipseGlasses), eclipseGlasses);
    uiToggleRow(inp, ui, "PhTermLine", 0, tx(Txt::BtnTerminator), orbitShowTerminator);
}

// Under the preset in Settings > Display: what Full adds to Planetarium, each by its name. Potato draws none of them and has no such rows.
void SatelliteSim::phoneSwitchRows(const UIInput &inp, UIRenderer &ui)
{
    if (potatoSkyOn()) return;
    const bool sky = phoneProtoClouds, wx = phoneProtoWeather;
    uiToggleRow(inp, ui, "PhSwitch", 0, tx(Txt::PhProtoClouds), phoneProtoClouds);
    uiToggleRow(inp, ui, "PhSwitch", 1, tx(Txt::PhProtoWeather), phoneProtoWeather);
    if (phoneProtoWeather && !wx) phoneProtoClouds = true; // (the storms stand in the clouds: one switch takes the other with it)
    if (!phoneProtoClouds && sky) phoneProtoWeather = false;
    uiToggleRow(inp, ui, "PhSwitch", 2, tx(Txt::PhProtoPlumes), phoneProtoPlumes);
    uiToggleRow(inp, ui, "PhSwitch", 3, tx(Txt::PhProtoBeams), phoneProtoBeams);
}

// The storms, a button each that takes you to it: what of the Weather window works on a phone (phoneStormsWanted).
void SatelliteSim::phonePageWeather(const UIInput &inp, UIRenderer &ui)
{
    PhoneUi &P = phoneUi();
    if (weatherHidden()) { P.target = 0.0f; return; }
    wxText_.clear(); // (last frame's strings: recorded by now)
    weatherRefreshRows(false);
    int idx = 0;
    uint64_t go = 0;
    const auto rows = [&](const std::vector<WxStormRow> &v, size_t most) {
        for (size_t i = 0, n = 0; i < v.size() && n < most; ++i)
            if (v[i].id != 0)
            {
                ++n;
                if (phoneRow(inp, ui, "PhStorm", idx++, weatherStormLine(v[i]), tx(Txt::BtnWatch), false)) go = v[i].id;
            }
    };
    phoneHeading("PhWxHd", 0, tx(Txt::PhSecStormsNear));
    rows(wxNearSlots, 4);
    if (idx == 0)
        CLAY(CLAY_ID("PhWxNone"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 0}}})
        {
            CLAY_TEXT(txc(Txt::NoteNoOrganisedStormNearYou), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13}));
        }
    phoneHeading("PhWxHd", 1, tx(Txt::PhSecStormsWorld));
    rows(wxWorld, 8);
    if (go == 0) return;
    std::string msg;
    const bool ok = phoneWatchStorm(go, msg);
    phoneToast(msg, !ok);
    if (ok) P.target = 0.0f;
}

// Settings > Constellations for a thumb, and the menu's own page: groups, then a line per entry with three toggles.
void SatelliteSim::phonePageConstellations(const UIInput &inp, UIRenderer &ui)
{
    constUiText_.clear();
    CLAY(CLAY_ID("PhConstNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 6, .childAlignment = {.y = CLAY_ALIGN_Y_BOTTOM}, .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        // (a width of its own: left to grow, the line did not break on a phone on its side and pushed the last toggles off the sheet)
        CLAY(CLAY_ID("PhConstNoteT"), {.layout = {.sizing = {CLAY_SIZING_FIXED(phoneContentW() - 3.0f * (kT + 2.0f + 6.0f)), CLAY_SIZING_FIT(0)}}})
        {
            CLAY_TEXT(txc(Txt::PhNoteConst), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13}));
        }
        const Txt cols[3] = {Txt::PhColShow, Txt::PhColHighlight, Txt::PhColOrbit};
        for (int i = 0; i < 3; ++i)
            CLAY(CLAY_IDI("PhConstCol", i), {.layout = {.sizing = {CLAY_SIZING_FIXED(kT + 2), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
            {
                CLAY_TEXT(txc(cols[i]), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
    }
    // the three toggles at a line's end; `state` 0 off, 1 some, 2 on, -1 none here
    const auto pill = [&](const char *k, int idx, int state, Clay_Color lit) {
        const Clay_ElementId id = CLAY_SIDI(key(k), (uint32_t)idx);
        bool hit = false;
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(kT + 2), CLAY_SIZING_FIXED(kT)}, .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = state >= 0 && Clay_PointerOver(id) ? Pal::btnHover : Clay_Color{0, 0, 0, 0}, .cornerRadius = CLAY_CORNER_RADIUS(10)})
        {
            const bool n = Clay_Hovered();
            if (state >= 0) sndClick(n, inp.lmbPressed);
            hit = state >= 0 && n && inp.lmbPressed;
            // a switch: a track with its knob left, in the middle (some of a group) or right
            const float tw = 32.0f, th = 18.0f;
            if (state >= 0)
                CLAY(CLAY_SIDI(key(k), (uint32_t)idx + 0x8000u), {.layout = {.sizing = {CLAY_SIZING_FIXED(tw), CLAY_SIZING_FIXED(th)}, .padding = {(uint16_t)(2 + state * 7), 2, 2, 2}},
                                                                  .backgroundColor = state == 0 ? Pal::fieldBorder : lit, .cornerRadius = CLAY_CORNER_RADIUS(th * 0.5f)})
                {
                    CLAY(CLAY_SIDI(key(k), (uint32_t)idx + 0x10000u), {.layout = {.sizing = {CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14)}},
                                                                       .backgroundColor = state == 0 ? Pal::textDim : Pal::textBright, .cornerRadius = CLAY_CORNER_RADIUS(7)}) {}
                }
        }
        return hit;
    };
    std::vector<std::string> cats;
    std::vector<std::vector<int>> groups;
    const int nConst = std::min((int)constellations.size(), (int)kMaxConstellationBits);
    for (int ci = 0; ci < nConst; ++ci)
    {
        if (constellations[ci].orbitCount == 0) continue; // (Kessler debris before the storm)
        const std::string cat = constCategoryOf(constellations[ci]);
        const size_t g = std::find(cats.begin(), cats.end(), cat) - cats.begin();
        if (g == cats.size()) { cats.push_back(cat); groups.emplace_back(); }
        groups[g].push_back(ci);
    }
    int pick = -1;
    const auto line = [&](Clay_ElementId id, const char *name, const char *sub, bool head, int idx, const int st[3], int &what) {
        what = -1;
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kT + 4.0f)}, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_LEFT_TO_RIGHT},
                  .backgroundColor = head ? Pal::sectionHdr : Clay_Color{0, 0, 0, 0}, .cornerRadius = CLAY_CORNER_RADIUS(8)})
        {
            const Clay_ElementId nid = CLAY_SIDI(key("PhConstName"), (uint32_t)idx);
            CLAY(nid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kT)}, .padding = {(uint16_t)(head ? 8 : 14), 4, 2, 2}, .childGap = 1, .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}, .layoutDirection = CLAY_TOP_TO_BOTTOM},
                       .backgroundColor = Clay_PointerOver(nid) ? Pal::btnHover : Clay_Color{0, 0, 0, 0}, .cornerRadius = CLAY_CORNER_RADIUS(8)})
            {
                const bool n = Clay_Hovered();
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed) what = 3;
                CLAY_TEXT(cs(name), CLAY_TEXT_CONFIG({.textColor = head ? Pal::textPrimary : Pal::volLabel, .fontSize = 14}));
                CLAY_TEXT(cs(sub), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 13, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
            static const char *const ks[3] = {"PhConstOn", "PhConstHl", "PhConstOrb"};
            const Clay_Color lit[3] = {Pal::btnAccent, Pal::btnHighlight, Pal::btnAccent};
            for (int i = 0; i < 3; ++i)
                if (pill(ks[i], idx, st[i], lit[i])) what = i;
        }
    };
    const auto count = [&](long long n) { return n >= 1000000 ? uiKitStr("%.2fM satellites", (double)n / 1e6) : n >= 10000 ? uiKitStr("%.0fk satellites", (double)n / 1e3) : n == 1 ? "1 satellite" : uiKitStr("%lld satellites", n); };
    for (size_t g = 0; g < cats.size(); ++g)
    {
        int nOn = 0, nHl = 0, nOrb = 0, nCan = 0;
        long long total = 0;
        const int n = (int)groups[g].size();
        for (int ci : groups[g])
        {
            const ConstellationConfig &c = constellations[ci];
            nOn += c.enabled; nHl += c.highlight; nOrb += c.orbitLines; nCan += !c.rings.empty();
            total += (long long)c.orbitCount;
        }
        bool &open = constGroupOpen_[cats[g]];
        constUiText_.push_back((open ? "-  " : "+  ") + cats[g]);
        const int st[3] = {nOn == 0 ? 0 : nOn == n ? 2 : 1, nHl == 0 ? 0 : nHl == n ? 2 : 1, nCan == 0 ? -1 : nOrb == 0 ? 0 : nOrb >= nCan ? 2 : 1};
        int what;
        line(CLAY_IDI("PhConstGrp", (int)g), constUiText_.back().c_str(), count(total), true, 0x1000 + (int)g, st, what);
        for (int ci : groups[g])
        {
            ConstellationConfig &c = constellations[ci];
            if (what == 0) c.enabled = st[0] != 2;
            if (what == 1) c.highlight = st[1] != 2;
            if (what == 2) c.orbitLines = st[2] != 2 && !c.rings.empty();
        }
        if (what == 3) open = !open;
        if (!open) continue;
        for (int ci : groups[g])
        {
            ConstellationConfig &c = constellations[ci];
            const int sc[3] = {c.enabled ? 2 : 0, c.highlight ? 2 : 0, c.rings.empty() ? -1 : c.orbitLines ? 2 : 0};
            int w;
            line(CLAY_IDI("PhConstRow", ci), c.name.c_str(), count((long long)c.orbitCount), false, ci, sc, w);
            if (w == 0) c.enabled = !c.enabled;
            if (w == 1) c.highlight = !c.highlight;
            if (w == 2) c.orbitLines = !c.orbitLines;
            if (w == 3) pick = ci;
        }
    }
    if (pick >= 0)
    {
        constellations[pick].enabled = true;
        const int sat = constellations[pick].orbitCount == 1 ? (int)constellations[pick].orbitStart : pickViewerSatellite(pick);
        if (sat >= 0)
        {
            settingsChrome.open = false;
            selectSatellite(sat);
            phoneOpenPage(kSelPage);
        }
    }
}

// The selected thing. top: the sheet's header (its name, its light and height, close) - what the peek shows with the buttons under it.
void SatelliteSim::phonePageSelection(const UIInput &inp, UIRenderer &ui, bool top)
{
    PhoneUi &P = phoneUi();
    if (!P.sel || !P.selLines) return;
    const char(*L)[kSelInfoLineLen] = P.selLines;
    const bool sat = P.selSat && selectedSatIndex >= 0 && selectedSatIndex < (int)satOrbits.size();
    if (top)
    {
        CLAY(CLAY_ID("PhSelHead"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .childGap = 2, .layoutDirection = CLAY_TOP_TO_BOTTOM}})
        {
            // The name on one line, its end dropped where it does not fit (the whole of it is in Details).
            const float room = P.sheetW - 16.0f - 6.0f - kT - 6.0f - (P.land ? P.R : 0.0f) - 4.0f;
            int n = sat ? nameLen(L[0]) : (int)strlen(L[0]);
            const char *nm = uiKitStr("%.*s", n, L[0]);
            if (ui.textAdvance(L[0], n, 17.0f) > room)
            {
                while (n > 1 && ui.textAdvance(L[0], n, 17.0f) + ui.textAdvance("...", 3, 17.0f) > room) --n;
                nm = uiKitStr("%.*s...", n, L[0]);
            }
            CLAY_TEXT(cs(nm), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = 17, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            const char *mag = sat ? selPhotLine[0] : L[1];
            std::string s = mag;
            if (s.compare(0, 3, "Mag") == 0)
            {   // "Mag: 5.32  (...)" -> "Mag 5.32"; no number there ("dark", "below the horizon", "n/a (aimed ...)") -> the words alone
                s.erase(0, s.find_first_not_of(": ", 3));
                if (s.compare(0, 5, "n/a (") == 0) { s.erase(0, 5); s.erase(std::min(s.size(), s.find(')')), 1); }
                if (!s.empty() && (isdigit((unsigned char)s[0]) || s[0] == '-' || s[0] == '+')) s.insert(0, "Mag ");
                else if (!s.empty()) s[0] = (char)toupper((unsigned char)s[0]);
            }
            const bool set = s.find("horizon") != std::string::npos; // (that says that it is out of view)
            if (sat)
            {
                // "Mag 5.3  (above the air ...)": the number alone here
                const size_t cut = s.find("  ");
                if (cut != std::string::npos) s.resize(cut);
                double altM = satOrbits[selectedSatIndex].altM;
                if (selIsTransient()) altM = 0;
                float km = 0;
                if (sscanf(L[2], "Alt: %f", &km) == 1) altM = km * 1000.0;
                if (altM > 0) s += (s.empty() ? "" : ", ") + std::string(uiKitStr(tx(Txt::PhFmtUp), altM / 1000.0));
            }
            if (!P.selOn && !set) s += (s.empty() ? "" : ", ") + std::string(tx(Txt::PhOutOfView));
            CLAY(CLAY_ID("PhSelSub"), {.layout = {.sizing = {CLAY_SIZING_FIXED(room), CLAY_SIZING_FIT(0)}}, .clip = {.horizontal = true}})
            {
                CLAY_TEXT(cs(uiKitStr("%s", s.c_str())), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = 14, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
        if (phoneIconButton(inp, ui, "PhSheetClose", 0, kIcClose, nullptr, kT, kT, false, true, 16.0f, true))
        {
            phoneDeselect();
            P.target = 0.0f;
        }
        return;
    }
    const int typeIdx = sat ? (int)satOrbits[selectedSatIndex].typeIdx : -1;
    const bool model = sat && meshRenderer.typeMesh(typeIdx) != nullptr;
    const bool here = sat && isFollowing(selectedSatIndex);
    if (sat || P.selTrack)
    {
        const int ic[4] = {kIcEye, kIcTrack, kIcInfo, kIcTrace};
        const char *lb[4] = {here ? tx(Txt::PhBtnLeave) : tx(Txt::PhBtnFollow), trackShownOn() ? tx(Txt::PhBtnTracking) : tx(Txt::PhBtnTrack), tx(Txt::PhBtnInfo), tx(Txt::PhBtnTrace)};
        const uint32_t off = (model ? 0u : 5u) | (sat && !selIsTransient() ? 0u : 8u);
        const int lit = here ? 0 : trackShownOn() ? 1 : -1;
        switch (phoneGrid(inp, ui, "PhSel", ic, lb, 4, 4, 62.0f, lit, off))
        {
        case 0:
            if (here) stopFollow(true);
            else startFollow(selectedSatIndex, true);
            P.detent = 1;
            P.resetScroll = true;
            break;
        case 1: trackToggle(); break;
        case 2: openModelViewer(typeIdx, satTypes[typeIdx].name.c_str(), satOrbits[selectedSatIndex].altM, selectedSatIndex); break;
        case 3: computeSelectedTrace(); break;
        default: break;
        }
    }
    int ms = 0;
    if (followActive)
    {
        phoneHeading("PhSelHd", 0, tx(Txt::PhSecFollow));
        if (uiToggleRow(inp, ui, "PhAim", 0, tx(Txt::PhLblAim), followAimLock) && trackActive)
        {
            stopTrack(); // aimed at the selection until now: back onto the ridden object
            followAimLock = true;
        }
        const char *lb[4] = {tx(Txt::BtnStayHere), tx(Txt::BtnReturn), tx(Txt::PhBtnPrevStep), tx(Txt::PhBtnNextStep)};
        missionPanelRefresh(followMission_, followSatIndex);
        followMission_.s.followed = true;
        const bool steps = followMission_.s.ok, coming = !steps && followMission_.pending; // (its place kept, dimmed, while it is worked out)
        const int c = phoneGrid(inp, ui, "PhFollow", nullptr, lb, steps || coming ? 4 : 2, 2, kT, -1, coming ? 12u : 0u);
        if (c == 0) stopFollowHere();
        if (c == 1) followReturn();
        if (c == 2) ms = -1;
        if (c == 3) ms = 1;
    }
    if (sat)
    {
        const uint32_t ci = satOrbits[selectedSatIndex].constIdx;
        if (ci < constellations.size() && !selIsTransient())
        {
            ConstellationConfig &c = constellations[ci];
            phoneHeading("PhSelHd", 1, c.name.c_str());
            uiToggleRow(inp, ui, "PhSelConst", 0, tx(Txt::PhColShow), c.enabled);
            uiToggleRow(inp, ui, "PhSelConst", 1, tx(Txt::PhColHighlight), c.highlight);
            if (!c.rings.empty()) uiToggleRow(inp, ui, "PhSelConst", 2, tx(Txt::PhColOrbit), c.orbitLines);
        }
    }
    phoneHeading("PhSelHd", 2, tx(Txt::PhSecDetails));
    CLAY(CLAY_ID("PhSelLines"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 0}, .childGap = 5, .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        for (int i = 0; i < kSelInfoLines; ++i)
            if (L[i][0] && (i > 0 || L[0][nameLen(L[0])])) CLAY_TEXT(cs(L[i]), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = 14}));
        if (sat)
            for (int i = 0; i < kSelPhotLines; ++i)
                if (selPhotLine[i][0] && !(i == 0 && strstr(selPhotLine[0], "below the horizon"))) CLAY_TEXT(cs(selPhotLine[i]), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = 14}));
    }
    if (ms != 0)
    {
        std::string m;
        const bool ok = missionJump(followMission_.s, ms, -1, m);
        phoneToast(m, !ok);
        followMission_.wall = -1e300;
    }
}

// ─── The harness ─────────────────────────────────────────────────────────────
bool SatelliteSim::phoneCommand(const std::string &what, std::string &msg)
{
    PhoneUi &P = phoneUi();
    if (!phone::active()) { msg = "phone mode is off (SATLIGHTSIM_PHONE=<density>)"; return false; }
    if (what == "back") { msg = phoneBack() ? "closed one" : "nothing open"; return true; }
    if (what == "close") { P.stack.clear(); phoneOpenPage(kNone); return true; }
    if (what == "show") { P.hidden = false; P.idle = 0.0f; return true; }
    if (what == "hide") { P.hidden = true; return true; }
    if (what == "fly" || what == "nofly") { P.fly = what == "fly"; P.hidden = false; P.idle = 0.0f; return true; }
    if (what == "peek" || what == "half" || what == "full")
    {
        P.detent = what == "peek" ? 1 : what == "half" ? 2 : 3;
        if (P.detent == 1) P.resetScroll = true;
        P.target = detentH(this, P.H, P.T, P.B, P.land, P.page, P.detent);
        return P.page != kNone;
    }
    for (int i = 0; i < kPages; ++i)
        if (what == kPageName[i]) { phoneOpenPage(i); return true; }
    msg = "ui phone menu|places|time|view|constellations|selection|weather|peek|half|full|close|show|hide|fly|nofly|back";
    return false;
}

nlohmann::json SatelliteSim::phoneState()
{
    PhoneUi &P = phoneUi();
    const phone::Controls &c = phone::controls();
    return {{"page", P.page == kNone ? "" : kPageName[P.page]}, {"detent", P.page == kNone ? 0 : P.detent}, {"height", P.h}, {"target", P.target}, {"hidden", P.hidden},
            {"bar", 1.0f - P.barY}, {"fly", P.fly}, {"windows", P.stack.size()}, {"selection", P.selKeyPrev}, {"layout", {P.W, P.H}}, {"density", UIRenderer::layoutScale()},
            {"keyboard", P.kb}, {"mode", phoneModeShown() < 0 ? "custom" : modeName(graphicsPreset)}, {"switches", phoneProtoOn()}, {"controls", {{"move", {c.move.x, c.move.y}}, {"climb", c.climb}, {"boost", c.boost}, {"gyro", c.gyro}}}};
}
