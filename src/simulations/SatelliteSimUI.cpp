// SatelliteSimUI.cpp
// All Clay UI construction for SatelliteSim: HUD panels, the tabbed settings window,
// the view-controls reference window, the intro overlay, and settings.json persistence.
// Split out of SatelliteSim.cpp (session-long UI redesign) because buildUI() alone had
// grown to ~25% of that file with zero decomposition. See CLAUDE.md for the panel/window
// inventory and the WindowChrome (drag+resize+pin) primitive this file builds on.
#include "../FrameProfile.h"
#include "SatelliteSim.h"
#include "../Phone.h"
#include "../UIRenderer.h"
#include "../AudioSystem.h"
#include "Ambience.h"
#include "../Log.h"
#include "../Harness.h"
#include "version.h"
#include "clay.h"
#include "../UiTextClay.h"
#include "UIPalette.h"
#include "UIKitTypes.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <nlohmann/json.hpp>
#include <string>

void formatSimClock(double tJ2000, char *buf, size_t n, bool withDate); // SatelliteSim.cpp: "HH:MM:SS" UTC
std::string fmtUtcReadable(double tJ2000);                              // SatelliteSimLaunches.cpp: "2036-11-22 03:39:52 UTC"

// Icon index constants (match order passed to ui.loadIcons in buildUI's lazy-load block).
static constexpr int kIconAngleLeft = 0;  // pixel--angle-left.png  → slow down
static constexpr int kIconAngleRight = 1; // pixel--angle-right.png → speed up
// 2 = controller (unused in time controls)
static constexpr int kIconPause = 3;      // pixel--pause.png
static constexpr int kIconPlay = 4;       // pixel--play.png
static constexpr int kIconSettings = 5;   // pixel--settings.png
static constexpr int kIconCamera = 6;     // pixel--camera.png — UC6 screenshot button
static constexpr int kIconPhotoMode = 7;  // pixel--telescope.png — photo mode (the slot the star trails icon had)
static constexpr int kIconEye = 8;        // pixel--eye.png — follow mode (fly to the satellite)
static constexpr int kIconSelect = 9;     // pixel--crosshair.png — view/select the satellite's model
static constexpr int kIconTrace = 10;     // pixel--trace.png — "Trace pass" (magnitude over the pass)
static constexpr int kIconInfo = 11;      // pixel--info.png — "Info": the satellite's info window
static constexpr int kIconSpin = 12;      // pixel--spin.png — the free camera's idle rotation
static constexpr int kIconObserver = 13;  // pixel--observer.png — the view from the ground observer
static constexpr int kIconStudio = 14;    // pixel--studio.png — studio lighting (vs the live sky)
static constexpr int kIconMaximize = 15;  // pixel--maximize.png — pop the 3D view out / restore
static constexpr int kIconTrack = 16;     // pixel--track.png — "Track": lock the camera onto the satellite
static constexpr int kIconPhoto = 17;    // pixel--photo.png — HQ photo (supersampled screenshot)
static constexpr int kIconFilm = 18;     // pixel--film.png — the Cinematics window (review 17)
static constexpr int kIconReport = 20;   // pixel--report.png — the Issue reports window (2026-10-12)
static constexpr int kIconBookmark = 19; // pixel--bookmark.png — the Bookmarks window (2026-10-03)
static constexpr int kIconMissions = 21; // pixel--missions.png — the Missions window (2026-10-19)
static constexpr int kIconWeather = 22;  // pixel--weather.png — the Weather window (2026-10-23)
static constexpr int kIconRecord = 31;   // pixel--record.png — record a video (2026-10-25)
static constexpr int kIconMovement = 41;  // pixel--movement.png - the right HUD's Movement popup (2026-10-29)
static constexpr int kIconViewPanel = 42; // pixel--view.png - the View popup
static constexpr int kIconPin = 43;       // pixel--pin.png - pin a popup
static constexpr int kIconSearch = 46;    // pixel--search.png - the bottom bar's Look up (2026-12-02)
static constexpr int kIconSatStats = 47;  // pixel--satstats.png - Satellite light statistics window (2026-12-07)
static constexpr int kIconSkyEvents = 32; // pixel--sky-events.png — the Sky events window (2026-10-27); 33-36 its kinds

// The satellite action buttons (the selection panel's, the out-of-view chip's and the info window's)
// are ICON-ONLY: the button's name is the tooltip, never a sentence. `kSelIconBtnMin` matches the view
// window's title-bar icon targets.
static constexpr float kSelIconBtnMin = 24.0f;

// The view-preset chips drawn over a render (buildViewChips): Spin, Observer, Studio, Maximize /
// Restore — the 3D view's own controls. Select and Go to are title-bar icons now (they act on the
// subject, not on the view). The rows live in SatelliteSim::kViewChipRows.
static constexpr int kViewChipCount = 4;

// Settings schema version (NEW-5). Bump this whenever a settings.json change would make an
// old file's graphics-affecting values (photometry/clouds/render_scale) meaningless against
// new code — e.g. re-tuned defaults, or (once UC1 lands) a preset system replacing raw
// sliders. On mismatch, loadSettings() keeps camera/audio/keybindings/observer/constellations
// (those don't go stale the same way) but leaves photometry/clouds/render_scale at their
// compiled-in defaults rather than loading possibly-nonsensical old values.
static constexpr int kSettingsSchemaVersion = 1;

// ── Knockout profiling table ────────────────────────────────────────────────────────────────────
// The single source of truth for the Display tab's knockout checkboxes AND for the automated
// knockout sweep (updateKnockoutSweep / startKnockoutSweep below). Bit values are documented in
// SatelliteSim.h's debugDisableMask comment and CLAUDE.md's "GPU Performance Profiling" subsystem;
// every one has a mathematically-safe zero/no-op fallback, which is what makes them safe both as a
// profiling tool and as the backing store for the shipped graphics presets (applyGraphicsPreset).
//
// json_key is the sweep log's per-step identifier: a stable, greppable name that does NOT change
// when a display label is reworded, so sweeps captured across sessions stay comparable.
//
// The last four (8192-65536) were added 2026-08-10 for the Anchorage worst-case profiling session.
// Each covers a block that had real, suspected-large cost but NO knockout at all, so it was
// permanently invisible inside a lumped timestamp bucket: the beam pointing-ray loop and the
// satellite sky-glow bin loop additionally had no quality slider and no preset reach either, so
// they were paid in full at every tier including Planetarium.
struct DebugToggleEntry
{
    uint32_t bit;
    const char *label;   // Display tab checkbox text
    const char *jsonKey; // stable key in the sweep log
};
static constexpr DebugToggleEntry kDebugToggles[] = {
    {1u, "Terrain march", "terrain_march"},
    {2u, "Atmosphere loop (N_VIEW)", "atmosphere_loop"},
    {4u, "Sun optical depth (N_LIGHT)", "sun_optical_depth"},
    {8u, "Ocean sky reflection", "ocean_sky_reflection"},
    {16u, "Airglow red (16-step march)", "airglow_red"},
    {32u, "Aurora curtain march", "aurora_curtain"},
    {64u, "Cloud self-shadow cone", "cloud_self_shadow_cone"},
    {128u, "Reflect-Orbital beams", "reflect_beams_glow_and_spot"},
    {256u, "Cloud shadow (per-pixel)", "cloud_shadow_per_pixel"},
    {512u, "Beam self-march dispatch", "beam_self_march_dispatch"},
    {1024u, "Scene depth pass", "scene_depth_pass"},
    {2048u, "Fog + dust (clouds v2)", "fog_layer"},
    {4096u, "Satellite point cloud occlusion", "sat_point_cloud_occlusion"},
    {8192u, "Beam pointing rays (per-pixel)", "beam_pointing_rays"},
    {16384u, "Cirrus march", "cirrus_march"},
    {32768u, "Volumetric cloud march", "volumetric_cloud_march"},
    {65536u, "Satellite sky-glow bins (64)", "sat_sky_glow_bins"},
    // Not a feature knockout — an OPTIMIZATION knockout. Setting it forces cloud_march.comp's beam
    // pointing-ray loop back to the pre-2026-08-10 full-buffer scan instead of the per-tile culled
    // list. The image must be pixel-identical either way (the fallback recomputes exactly what the
    // cull supplies), so this is both the correctness A/B for the cull and the way to measure what
    // it actually bought: sweep cost_ms here is the SAVING, reported with the opposite sign to
    // every other row.
    {131072u, "Beam tile cull OFF (A/B)", "beam_tile_cull_disabled"},
    // Phase 3b occlusion between satellite parts (sat_orbit.comp, geometry-model types only).
    {1048576u, "Satellite part occlusion", "sat_part_occlusion"},
    // Phase 4c satellite meshes in the main view (SatMeshRenderer scene pass + composite).
    {2097152u, "Satellite meshes", "sat_meshes"},
    // Terrain v2 P2: the water map in the shared height function (terrain_detail.glsl tdDemAt) —
    // lake levels, the shore ramp and coves. Off = no water work at all (the DEM's own 0 m is sea).
    {4194304u, "Water map (lakes + shores)", "water_map"},
    // An OPTIMIZATION knockout (2026-10-20), like 131072: the satellite meshes' shadow rays go back to the
    // per-pixel loop over every occluder instead of SatMeshRenderer's posed, sun-binned occluders. Same image.
    {8388608u, "Mesh shadow accel OFF (A/B)", "mesh_shadow_accel_disabled"},
    // An OPTIMIZATION knockout (2026-10-21): cloud_march.comp's per-tile cull of the dust / plume / flame Gaussians
    // (cullDustForTile) off, every texel walking the whole list. Same image.
    {16777216u, "Plume tile cull + faint skip OFF (A/B)", "plume_tile_cull_disabled"},
    // ...and the CPU's drop of the plume Gaussians that cannot show (SatelliteSim::dustCullInsignificant): within
    // ~0.7 of a display level and 0.2% dimming, worst case.
    {33554432u, "Plume significance cull OFF (A/B)", "plume_cull_disabled"},
    // sat_sky_phone.frag's cities: the lamps and the points on the streets (cityOf); without them the streets' even light.
    {67108864u, "City lamps (a phone's Planetarium)", "phone_city_lamps"},
};
static constexpr int kDebugToggleCount = (int)(sizeof(kDebugToggles) / sizeof(kDebugToggles[0]));
int debugToggleTableSize() { return kDebugToggleCount; }
bool debugToggleAt(int i, uint32_t &bit, const char *&label, const char *&jsonKey)
{
    if (i < 0 || i >= kDebugToggleCount)
        return false;
    bit = kDebugToggles[i].bit;
    label = kDebugToggles[i].label;
    jsonKey = kDebugToggles[i].jsonKey;
    return true;
}
// The matching static_assert against SatelliteSim::kDebugToggleSlots lives inside
// startKnockoutSweep() — that constant is a private member, so only a member function can see it.

// 2026-08-06: "Beams" inserted at 10, shifting Attributions 10 -> 11. Everything that indexes tabs
// by number (hovTab[], the advanced-tab predicate and its bounce, the switch in
// buildSettingsTabbedBody, loadSettings' active_tab clamp) moved with it. The only user-visible
// consequence is that a settings.json saved with active_tab == 10 reopens on Beams rather than
// Attributions once — appending at 11 instead would have avoided that but put the tab button
// underneath Attributions in the strip, which reads as an afterthought.
// A tab's INDEX is persisted (display.active_tab) and indexes hovTab[] — new tabs are appended, and the
// strip shows them in kSettingsStrip (review 4 reorganisation: Weather and Night lights split out of
// Clouds and Terrain; "Aurora" became "Atmosphere", with the scattering and the airglow).
// 2026-10-03: the strip is grouped under headings (kSettingsStrip: a negative entry is a heading, -1 - its index in
// kSettingsStripHeadings); "Performance" (14) took the profiling tools out of Display; "Camera" (3) is folded into
// Controls and no longer has a button (its index still opens Controls).
// 2026-10-21: "Launches" (15, issue 20261021_175638): the Missions window's Controls tab moved here, the
// graphics grouped and the exhaust sliders added; under SKY after Constellations.
// 2026-10-28 (issue 20261028_222345, the settings round-up): "Sky" (16) under SKY: the stars, the planets (out of
// Constellations), the Moon, comets, meteors, the Moon-base glints and the refraction / mirage settings, most of which
// had no UI. The search box over the strip filters every tab (Settings search, below).
static constexpr int kSettingsTabCount = 17;
static constexpr const char *kSettingsTabNames[kSettingsTabCount] = {
    "Constellations", "Sound", "Controls", "Camera",
    "Display", "Photometry", "Clouds", "Ocean", "Terrain", "Atmosphere", "Beams", "Attributions",
    "Weather", "Night lights", "Performance", "Launches", "Sky"};
// 2026-10-30 (issue 20261029_205641, the categories redefined): Photometry = how satellites and point sources are
// drawn (+ the Reflect beams, which were the Beams tab); Sky = the natural sky (+ the Milky Way, seeing, scattering,
// airglow and the aurora, which were Photometry's and the Atmosphere tab's); Terrain = the ground (+ the Night lights
// and Ocean tabs as folds). Atmosphere (9), Beams (10), Ocean (7) and Night lights (13) have no button any more and
// their indices still resolve (settingsTabCanonical), so a saved active_tab and harness `tab=` names keep working.
static constexpr int kSettingsStrip[] = {-1, 4, 2, 1, -2, 0, 16, 15, 5, -3, 6, 12, 8, 14, -4, 11};
bool settingsTabIsAdvanced(int i) { return i == 6 || i == 8 || i == 12 || i == 14; }
int settingsTabCanonical(int i)
{
    switch (i)
    {
    case 7: case 13: return 8; // Ocean, Night lights -> Terrain
    case 9: return 16;         // Atmosphere -> Sky
    case 10: return 5;         // Beams -> Photometry
    default: return i;
    }
}
int settingsTabIndexByName(const std::string &name)
{
    if (name.size() == 6 && tolower((unsigned char)name[0]) == 'a' && tolower((unsigned char)name[1]) == 'u')
        return 16; // "Aurora": the tab's old name (now a fold of Sky)
    for (int i = 0; i < kSettingsTabCount; ++i)
    {
        const char *t = kSettingsTabNames[i];
        size_t n = strlen(t);
        if (n != name.size())
            continue;
        bool eq = true;
        for (size_t k = 0; k < n && eq; ++k)
            eq = tolower((unsigned char)t[k]) == tolower((unsigned char)name[k]);
        if (eq)
            return settingsTabCanonical(i);
    }
    return -1;
}
// kSettingsTabNames are the tabs' stable names (harness `ui open settings tab=`); what the strip shows comes from
// the UI text table.
static const Txt kSettingsTabText[kSettingsTabCount] = {
    Txt::TabConstellations, Txt::TabSound, Txt::TabControls, Txt::TabCamera, Txt::TabDisplay, Txt::TabPhotometry,
    Txt::TabClouds, Txt::TabOcean, Txt::TabTerrain, Txt::TabAtmosphere, Txt::TabBeams, Txt::TabAttributions,
    Txt::TabWeather, Txt::TabNightLights, Txt::TabPerformance, Txt::TabLaunches, Txt::TabSky};
static const Txt kSettingsStripHeadingText[] = {Txt::SecTabsGeneral, Txt::SecTabsSky, Txt::SecTabsRendering, Txt::SecTabsAbout};
const char *settingsTabName(int i) { return (i >= 0 && i < kSettingsTabCount) ? tx(kSettingsTabText[i]) : ""; }

// Helper: short display name for a GLFW key code (used in settings window + tooltips).
const char *keyDisplayName(int key) // also the reports, the video HUD (extern there)
{
    if (key < 0)
        return "-"; // unbound
    switch (key)
    {
    case GLFW_KEY_SPACE:
        return tx(Txt::SldSpace);
    case GLFW_KEY_TAB:
        return tx(Txt::ValTab);
    case GLFW_KEY_COMMA:
        return ",";
    case GLFW_KEY_PERIOD:
        return ".";
    case GLFW_KEY_ESCAPE:
        return tx(Txt::ValEsc);
    case GLFW_KEY_ENTER:
        return tx(Txt::ValEnter);
    case GLFW_KEY_LEFT_SHIFT:
        return tx(Txt::ValLshift);
    case GLFW_KEY_RIGHT_SHIFT:
        return tx(Txt::ValRshift);
    case GLFW_KEY_LEFT_CONTROL:
        return tx(Txt::ValLctrl);
    case GLFW_KEY_RIGHT_CONTROL:
        return tx(Txt::ValRctrl);
    case GLFW_KEY_LEFT_ALT:
        return tx(Txt::ValLalt);
    case GLFW_KEY_RIGHT_ALT:
        return tx(Txt::ValRalt);
    case GLFW_KEY_LEFT_SUPER:
        return tx(Txt::ValLsuper);
    case GLFW_KEY_RIGHT_SUPER:
        return tx(Txt::ValRsuper);
    case GLFW_KEY_F11:
        return "F11";
    case GLFW_KEY_F1:
        return "F1";
    case GLFW_KEY_F2:
        return "F2";
    case GLFW_KEY_F3:
        return "F3";
    case GLFW_KEY_F4:
        return "F4";
    case GLFW_KEY_F5:
        return "F5";
    case GLFW_KEY_F6:
        return "F6";
    case GLFW_KEY_F7:
        return "F7";
    case GLFW_KEY_F8:
        return "F8";
    case GLFW_KEY_F9:
        return "F9";
    case GLFW_KEY_F10:
        return "F10";
    case GLFW_KEY_F12:
        return "F12";
    case GLFW_KEY_UP:
        return tx(Txt::ValUp);
    case GLFW_KEY_DOWN:
        return tx(Txt::ValDown);
    case GLFW_KEY_LEFT:
        return tx(Txt::ValLeft);
    case GLFW_KEY_RIGHT:
        return tx(Txt::ValRight);
    case GLFW_KEY_PAGE_UP:
        return "PgUp";
    case GLFW_KEY_PAGE_DOWN:
        return "PgDn";
    case GLFW_KEY_HOME:
        return tx(Txt::ValHome);
    case GLFW_KEY_END:
        return tx(Txt::ValEnd);
    case GLFW_KEY_INSERT:
        return tx(Txt::ValIns);
    case GLFW_KEY_DELETE:
        return tx(Txt::ValDel);
    case GLFW_KEY_BACKSPACE:
        return tx(Txt::ValBksp);
    case GLFW_KEY_SLASH:
        return "/";
    case GLFW_KEY_BACKSLASH:
        return "\\";
    case GLFW_KEY_SEMICOLON:
        return ";";
    case GLFW_KEY_APOSTROPHE:
        return "'";
    case GLFW_KEY_LEFT_BRACKET:
        return "[";
    case GLFW_KEY_RIGHT_BRACKET:
        return "]";
    case GLFW_KEY_MINUS:
        return "-";
    case GLFW_KEY_EQUAL:
        return "=";
    default:
        // Rotating pool, not a single shared buffer: callers that pass two keyDisplayName()
        // results to the same snprintf/format call (e.g. the intro's "Q / E" controls hint)
        // evaluate both arguments before either is read, so a single static buffer let the
        // second call's letter silently clobber the first (shipped as "Q / Q" in the intro).
        if ((key >= GLFW_KEY_A && key <= GLFW_KEY_Z) || (key >= GLFW_KEY_0 && key <= GLFW_KEY_9))
        {
            static char bufs[4][2] = {};
            static int slot = 0;
            char *buf = bufs[slot];
            slot = (slot + 1) % 4;
            buf[0] = (key <= GLFW_KEY_Z) ? (char)('A' + (key - GLFW_KEY_A)) : (char)('0' + (key - GLFW_KEY_0));
            return buf;
        }
        return "?";
    }
}

// Helper: short display name for a GLFW gamepad button code (used in settings window).
// -1 (unbound) is handled by the caller, not here.
const char *gamepadButtonDisplayName(int button)
{
    switch (button)
    {
    case GLFW_GAMEPAD_BUTTON_A:
        return "A";
    case GLFW_GAMEPAD_BUTTON_B:
        return "B";
    case GLFW_GAMEPAD_BUTTON_X:
        return "X";
    case GLFW_GAMEPAD_BUTTON_Y:
        return "Y";
    case GLFW_GAMEPAD_BUTTON_LEFT_BUMPER:
        return tx(Txt::ValLb);
    case GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER:
        return tx(Txt::ValRb);
    case GLFW_GAMEPAD_BUTTON_BACK:
        return tx(Txt::BtnBack);
    case GLFW_GAMEPAD_BUTTON_START:
        return tx(Txt::NoteStart);
    case GLFW_GAMEPAD_BUTTON_GUIDE:
        return tx(Txt::ValGuide);
    case GLFW_GAMEPAD_BUTTON_LEFT_THUMB:
        return tx(Txt::ValLs);
    case GLFW_GAMEPAD_BUTTON_RIGHT_THUMB:
        return tx(Txt::ValRs);
    case GLFW_GAMEPAD_BUTTON_DPAD_UP:
        return tx(Txt::ValDUp);
    case GLFW_GAMEPAD_BUTTON_DPAD_RIGHT:
        return tx(Txt::ValDRight);
    case GLFW_GAMEPAD_BUTTON_DPAD_DOWN:
        return tx(Txt::ValDDown);
    case GLFW_GAMEPAD_BUTTON_DPAD_LEFT:
        return tx(Txt::ValDLeft);
    default:
        return "?";
    }
}

// ── Small member helpers (declared in SatelliteSim.h) ─────────────────────────
void SatelliteSim::sndRollover(bool nowHov, bool prevHov) const
{
    if (audio_ && nowHov && !prevHov && !phone::active()) // (a finger does not hover)
        audio_->playSfx("assets/sound/ui/buttonrollover.wav");
}
void SatelliteSim::sndClick(bool nowHov, bool lmbPressed) const
{
    if (phone::active())
        phoneTarget(); // (the open element can be pressed: the harness checks its size)
    if (audio_ && nowHov && lmbPressed)
        audio_->playSfx("assets/sound/ui/buttonclick.wav");
}

// setLat: moves the observer to a new latitude while preserving longitude direction
// and parallel-transporting obsFacing so it stays tangent after the position jump.
void SatelliteSim::setLat(float newLatDeg)
{
    newLatDeg = glm::clamp(newLatDeg, -90.0f, 90.0f);
    float sinL = sinf(glm::radians(newLatDeg));
    float cosL = cosf(glm::radians(newLatDeg));
    glm::vec2 xy = glm::vec2(obsDir.x, obsDir.y);
    float xyMag = glm::length(xy);
    if (xyMag > 1e-6f)
        xy /= xyMag;
    else
        xy = {1.0f, 0.0f};
    camSetEyeDir(glm::dvec3(xy.x * cosL, xy.y * cosL, sinL)); // (the camera rig carries the heading over)
}

// adjustLon: rotates the observer around Earth's polar (Z) axis by deltaDeg — a
// pure longitude change. Latitude is invariant under a Z-axis rotation (obsDir.z
// untouched), and obsFacing rotates identically so it stays tangent afterward.
void SatelliteSim::adjustLon(float deltaDeg)
{
    if (!camRigInit)
        camSync();
    const double rad = glm::radians((double)deltaDeg);
    const double c = std::cos(rad), s = std::sin(rad);
    auto rotZ = [&](const glm::dvec3 &v)
    { return glm::dvec3(v.x * c - v.y * s, v.x * s + v.y * c, v.z); };
    camEyeDir = rotZ(camEyeDir);
    camFwd = rotZ(camFwd);
    camUp = rotZ(camUp); // (2026-12-02: left behind, a big jump in longitude banked the view up to ~100 deg)
    camPublish();
}

// ─── HUD text entry (2026-10-03) ─────────────────────────────────────────────
// The time bar's clock, latitude, longitude and altitude are click-to-type fields (inlineTextField). The parsers
// are forgiving: a hemisphere letter or a sign, a unit or none, "lat, lon" typed into either coordinate.
namespace
{
    // Days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's days_from_civil).
    int64_t hudDaysFromCivil(int64_t y, unsigned m, unsigned d)
    {
        y -= m <= 2;
        const int64_t era = (y >= 0 ? y : y - 399) / 400;
        const unsigned yoe = (unsigned)(y - era * 400);
        const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        return era * 146097 + (int64_t)doe - 719468;
    }
    std::string hudTrim(std::string s)
    {
        s.erase(0, s.find_first_not_of(" \t"));
        s.erase(s.find_last_not_of(" \t") + 1);
        return s;
    }
    // One coordinate: "34.05", "-118.2", "34.05 N", "118.2W". `neg` = the letters that make it negative (S / W).
    bool hudParseCoord(const std::string &in, const char *pos, const char *neg, double &out)
    {
        std::string s = hudTrim(in);
        double sign = 1.0;
        if (!s.empty())
        {
            const char c = (char)toupper((unsigned char)s.back());
            if (strchr(pos, c) || strchr(neg, c))
            {
                sign = strchr(neg, c) ? -1.0 : 1.0;
                s = hudTrim(s.substr(0, s.size() - 1));
            }
        }
        // A trailing degree sign (UTF-8 C2 B0) or 'd' is allowed.
        if (s.size() >= 2 && (unsigned char)s[s.size() - 2] == 0xC2 && (unsigned char)s.back() == 0xB0)
            s.resize(s.size() - 2);
        char *end = nullptr;
        const double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || !std::isfinite(v))
            return false;
        out = sign * v;
        return true;
    }
}

// The name part of an object label: up to its first ",", ": " or " (" (a rocket's T+, a spacecraft's phase, a port
// id), for the short chips at the top of the screen.
static int labelNameLen(const char *s)
{
    int n = 0;
    for (; s[n]; ++n)
        if (s[n] == ',' || (s[n] == ':' && s[n + 1] == ' ') || (n > 0 && s[n] == ' ' && s[n + 1] == '('))
            break;
    return n;
}

void SatelliteSim::setObserverLatLon(double latDeg, double lonDeg)
{
    if (followActive)
        stopFollow(); // in follow mode the observer IS the camera beside the satellite
    setLat((float)std::clamp(latDeg, -89.999, 89.999));
    lonDeg = std::remainder(lonDeg, 360.0);
    adjustLon((float)std::remainder(lonDeg - (double)obsLonDeg, 360.0));
    obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
}

bool SatelliteSim::setLatLonFromText(const std::string &text, bool isLat)
{
    double lat = obsLatDeg, lon = obsLonDeg;
    const size_t comma = text.find(',');
    if (comma != std::string::npos)
    {
        if (!hudParseCoord(text.substr(0, comma), "N", "S", lat) || !hudParseCoord(text.substr(comma + 1), "E", "W", lon))
            return false;
    }
    else if (!(isLat ? hudParseCoord(text, "N", "S", lat) : hudParseCoord(text, "E", "W", lon)))
        return false;
    if (lat < -90.0 || lat > 90.0)
        return false;
    setObserverLatLon(lat, lon);
    return true;
}

bool SatelliteSim::setAltitudeFromText(const std::string &text)
{
    std::string s = hudTrim(text);
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    double scale = unitSystem == UnitSystem::Imperial ? 1609.344 : 1000.0; // the HUD's unit
    struct Unit
    {
        const char *suffix;
        double m;
    };
    static const Unit kUnits[] = {{"km", 1000.0}, {"mi", 1609.344}, {"ft", 0.3048}, {"m", 1.0}};
    for (const Unit &u : kUnits)
    {
        const size_t n = strlen(u.suffix);
        if (s.size() > n && s.compare(s.size() - n, n, u.suffix) == 0)
        {
            scale = u.m;
            s = hudTrim(s.substr(0, s.size() - n));
            break;
        }
    }
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(v))
        return false;
    if (followActive)
        stopFollow();
    // obsHeightOffset is the eye's altitude ABOVE SEA LEVEL, floored at the ground (terrain.glsl
    // observerEffHeight), so MSL is set directly and AGL adds the ground under the observer.
    const double ground = harnessGpuGroundValid() ? (double)terrainFrameMapped[1] : (double)obsTerrainH;
    const double meters = v * scale;
    const double asl = altModeSeaLevel ? meters : (meters <= 0.0 ? 0.0 : ground + meters);
    obsHeightOffset = (float)std::clamp(asl, 0.0, (double)kMaxObsHeightM);
    return true;
}

bool SatelliteSim::setSimTimeFromText(const std::string &text)
{
    std::string s = hudTrim(text);
    for (const char *strip : {tx(Txt::LblUtc), "utc", "Z", "z"})
    {
        if (s.rfind(strip, 0) == 0)
            s = hudTrim(s.substr(strlen(strip)));
        const size_t n = strlen(strip);
        if (s.size() >= n && s.compare(s.size() - n, n, strip) == 0)
            s = hudTrim(s.substr(0, s.size() - n));
    }
    int Y = 0, M = 0, D = 0, h = 0, mi = 0;
    double sec = 0.0;
    int64_t days;
    // The WHOLE text must be one of these forms (`%n` = characters consumed): a date that does not exist
    // ("2036-02-31", "2036-13-01") or trailing junk is refused, so the clock keeps the last valid time. Until
    // 2026-10-03 the day was only checked against 31 and days_from_civil rolled 2036-11-31 over to December 1.
    const char *c = s.c_str();
    const int len = (int)s.size();
    int used = -1;
    bool hasDate = false;
    if ((used = -1, sscanf(c, "%d-%d-%d%*[ T]%d:%d:%lf%n", &Y, &M, &D, &h, &mi, &sec, &used) == 6 && used == len) ||
        (used = -1, sec = 0.0, sscanf(c, "%d-%d-%d%*[ T]%d:%d%n", &Y, &M, &D, &h, &mi, &used) == 5 && used == len) ||
        (used = -1, h = mi = 0, sscanf(c, "%d-%d-%d%n", &Y, &M, &D, &used) == 3 && used == len))
        hasDate = true;
    else if (!((used = -1, sscanf(c, "%d:%d:%lf%n", &h, &mi, &sec, &used) == 3 && used == len) ||
               (used = -1, sec = 0.0, sscanf(c, "%d:%d%n", &h, &mi, &used) == 2 && used == len)))
        return false;
    if (h < 0 || h > 23 || mi < 0 || mi > 59 || !(sec >= 0.0 && sec < 60.0))
        return false;
    if (hasDate)
    {
        // 1800-2200: the planets' Keplerian elements are fitted to 1800-2050, and nothing past that is meaningful.
        static const int kMonthDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        if (Y < 1800 || Y > 2200 || M < 1 || M > 12 || D < 1)
            return false;
        const bool leap = (Y % 4 == 0 && Y % 100 != 0) || Y % 400 == 0;
        if (D > kMonthDays[M - 1] + (M == 2 && leap ? 1 : 0))
            return false;
        days = hudDaysFromCivil(Y, (unsigned)M, (unsigned)D);
    }
    else
    {
        // "HH:MM[:SS]": that time on the sim's current UTC date.
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        days = (int64_t)std::floor((tNow + 946728000.0) / 86400.0);
    }
    const double t = (double)(days * 86400 - 946728000) + h * 3600.0 + mi * 60.0 + sec; // s since J2000
    const double whole = std::floor(t / 86400.0);
    simDayJ2000 = (int64_t)whole;
    simSecInDay = t - whole * 86400.0;
    skyTaaHistValid = false; // a jump: nothing temporal may carry the old moment over
    cv2HistoryValid = false;
    return true;
}

// formatAltitude: converts a metres value to the current unit system's display string.
static void formatAltitude(char *buf, size_t bufSize, float meters, UnitSystem unit)
{
    if (unit == UnitSystem::Imperial)
        snprintf(buf, bufSize, tx(Txt::FmtMi), meters / 1609.344f);
    else
        snprintf(buf, bufSize, tx(Txt::FmtKm2), meters / 1000.0f);
}

// ─── buildUI ──────────────────────────────────────────────────────────────────
void SatelliteSim::syncUiTheme()
{
    uiTheme = std::clamp(uiTheme, 0, (int)UiTheme::Count - 1);
    const bool night = uiTheme == (int)UiTheme::Night;
    if ((int)Pal::current != uiTheme)
        applyUiTheme((UiTheme)uiTheme);
    if (UIRenderer::colorFilter() != night)
        UIRenderer::setColorFilter(night);
}

// (2026-10-21) The icon atlas: at load (prepareUI), or on the first buildUI that finds it missing.
void SatelliteSim::prepareUI(UIRenderer &ui) { loadUiIcons(ui); }

void SatelliteSim::loadUiIcons(UIRenderer &ui)
{
    if (!iconsLoaded && ctx_)
    {
        const char *iconPaths[] = {
            "assets/icons/ui/pixel--angle-left.png",
            "assets/icons/ui/pixel--angle-right.png",
            "assets/icons/ui/pixel--controller.png",
            "assets/icons/ui/pixel--pause.png",
            "assets/icons/ui/pixel--play.png",
            "assets/icons/ui/pixel--settings.png",
            "assets/icons/ui/pixel--camera.png",
            "assets/icons/ui/pixel--telescope.png",
            "assets/icons/ui/pixel--eye.png",
            "assets/icons/ui/pixel--crosshair.png",
            "assets/icons/ui/pixel--trace.png",
            "assets/icons/ui/pixel--info.png",
            "assets/icons/ui/pixel--spin.png",
            "assets/icons/ui/pixel--observer.png",
            "assets/icons/ui/pixel--studio.png",
            "assets/icons/ui/pixel--maximize.png",
            "assets/icons/ui/pixel--track.png",
            "assets/icons/ui/pixel--photo.png",
            "assets/icons/ui/pixel--film.png",
            "assets/icons/ui/pixel--bookmark.png",
            "assets/icons/ui/pixel--report.png",
            "assets/icons/ui/pixel--missions.png",
            "assets/icons/ui/pixel--weather.png",
            // 23-30: the Weather window's storm icons (SatelliteSimWeatherFeatured.cpp kIconStorm*, tools/make_icons.py)
            "assets/icons/ui/pixel--storm-tornado.png",
            "assets/icons/ui/pixel--storm-hurricane.png",
            "assets/icons/ui/pixel--storm-haboob.png",
            "assets/icons/ui/pixel--storm-supercell.png",
            "assets/icons/ui/pixel--storm-squall.png",
            "assets/icons/ui/pixel--storm-waterspout.png",
            "assets/icons/ui/pixel--storm-fire.png",
            "assets/icons/ui/pixel--storm-cell.png",
            "assets/icons/ui/pixel--record.png", // 31: kIconRecord
            // 32-36: the Sky events window (SatelliteSimSkyEvents.cpp kIconSky*, tools/make_icons.py)
            "assets/icons/ui/pixel--sky-events.png",
            "assets/icons/ui/pixel--sky-solar.png",
            "assets/icons/ui/pixel--sky-lunar.png",
            "assets/icons/ui/pixel--sky-conjunction.png",
            "assets/icons/ui/pixel--sky-occultation.png",
            "assets/icons/ui/pixel--sky-moonglint.png", // 37: the Moon-base glints (SatelliteSimSkyEvents.cpp)
            "assets/icons/ui/pixel--sky-meteors.png",   // 38: meteor showers (SatelliteSimSkyEvents.cpp)
            "assets/icons/ui/pixel--sky-comet.png",     // 39: comets (SatelliteSimSkyEvents.cpp)
            "assets/icons/ui/pixel--sky-supernova.png", // 40: the 2041 Betelgeuse supernova (SatelliteSimStars.cpp)
            "assets/icons/ui/pixel--movement.png",      // 41: kIconMovement (SatelliteSimHudPopups.cpp too)
            "assets/icons/ui/pixel--view.png",          // 42: kIconViewPanel
            "assets/icons/ui/pixel--pin.png",           // 43: kIconPin
            "assets/icons/ui/pixel--sky-cometstorm.png", // 44: the Great Comet meteor storm (SatelliteSimSkyEvents.cpp)
            "assets/icons/ui/pixel--sky-cme.png",       // 45: a CME / geomagnetic storm (SatelliteSimSkyEvents.cpp)
            "assets/icons/ui/pixel--search.png",        // 46: kIconSearch, the bottom bar's Look up
            "assets/icons/ui/pixel--satstats.png",      // 47: kIconSatStats, Satellite light statistics window
            // 48-54: plot corner controls & collapsible chevrons (SatelliteSim::kUiIcon*, tools/make_icons.py)
            "assets/icons/ui/pixel--zoom-in.png",       // 48: kUiIconZoomIn
            "assets/icons/ui/pixel--zoom-out.png",      // 49: kUiIconZoomOut
            "assets/icons/ui/pixel--reset-view.png",    // 50: kUiIconResetView
            "assets/icons/ui/pixel--export.png",        // 51: kUiIconExport
            "assets/icons/ui/pixel--retrace.png",       // 52: kUiIconRetrace
            "assets/icons/ui/pixel--chevron-right.png", // 53: kUiIconChevronRight
            "assets/icons/ui/pixel--chevron-down.png",  // 54: kUiIconChevronDown
            "assets/icons/ui/pixel--save.png",          // 55: save a picture (photo mode's frame panel, kIconSave there)
            // 56-61: the phone's bar and flight controls (SatelliteSimPhoneUI.cpp)
            "assets/icons/ui/pixel--menu.png",
            "assets/icons/ui/pixel--gyro.png",
            "assets/icons/ui/pixel--up.png",
            "assets/icons/ui/pixel--down.png",
            "assets/icons/ui/pixel--boost.png",
            "assets/icons/ui/pixel--close.png",
            "assets/icons/ui/pixel--clock.png",
        };
        // The count comes from the list itself — the hand-maintained "bump this when you add an icon"
        // number used to be a silent way to drop the last icon of the array.
        const int wanted = (int)(sizeof(iconPaths) / sizeof(iconPaths[0]));
        const int got = ui.loadIcons(*ctx_, iconPaths, wanted);
        // One line into the startup log (Log::path()): which directory the icons were resolved from,
        // and how many of them loaded. A stale or missing asset otherwise shows up only as a wrong or
        // magenta glyph, with nothing recorded anywhere about where it came from — the exact confusion
        // the CMake runtime-file sync (`sat_sync_runtime_sources`) exists to prevent.
        std::error_code cwdEc;
        const std::string cwd = std::filesystem::current_path(cwdEc).string();
        char iconLog[512];
        snprintf(iconLog, sizeof(iconLog), "UI: %d/%d icons loaded ('%s', cwd '%s')", got, wanted, iconPaths[0],
                 cwd.c_str());
        Log::line(iconLog);
        if (got < wanted)
            fprintf(stderr, "[icons] only %d of %d loaded — see %s\n", got, wanted, Log::path().c_str());
        iconsLoaded = true;
    }
}

void SatelliteSim::buildUI(float dt, UIRenderer &ui)
{
    // First sim entry point of the frame — publish the previous (complete) frame's CPU bucket
    // timings and clear the accumulator before anything starts filling it again. See
    // beginCpuFrameTiming()'s own comment for why the resulting one-frame staleness is deliberate
    // and matches gpuMsRaw[]'s. Must stay the FIRST statement here: the CpuTimer immediately below
    // writes into the accumulator this call resets.
    beginCpuFrameTiming();
    CpuTimer _tUI(cpuAccumMs[CPU_BUILD_UI]);
    updateBootSafetyNet(); // the first seconds after loading: > 250 ms frames step one tier down
    // Automation harness (docs/HARNESS.md): run this frame's commands before anything reads the
    // camera/observer/settings they change. A no-op outside a harness run.
    harnessUi_ = &ui;
    harnessTick();
#ifdef __EMSCRIPTEN__
    webAutosave();
#endif
    if (ctx_) photoPoll(*ctx_); // photo mode: finish exposures, run sequences (SatelliteSimPhotoExport.cpp)
    photoWindowTick();          // ... and its window's share: the viewfinder, the export's result (SatelliteSimPhotoWindow.cpp)
    // ... and the scene renders an exposure waits for (SatelliteSimPhotoSceneHook.cpp). After the window's tick: an
    // exposure's start turns the viewfinder on, the window may turn it off again, and the render's hold reads it.
    if (ctx_) photoScenePoll(*ctx_);
    // clouds_v2.storm_unified / storm_model / storm_flank_folds / storm_ice are a specialization constant of the cloud pipelines: rebuild them when it changes.
#ifdef __EMSCRIPTEN__
    webStormHold();
#endif
    if (ctx_ && cv2ResolvePipeline && stormModelDrawn() > 1.5f && !stormMap_ && !phoneSet()) createStormMap(*ctx_);
    if (ctx_ && cv2ResolvePipeline && cloudSpecWanted() != cv2StormSpecBuilt)
    {
        std::string st;
        const std::string err = reloadCloudsV2Shaders(*ctx_, cv2LastSpv[0], st, 0, 0, cv2LastSpv[1], cv2LastSpv[2], cv2LastSpv[3], cv2LastSpv[4], cv2LastSpv[5]);
        if (!err.empty()) Log::line("clouds v2: storm_unified rebuild: " + err);
    }
    fprof::markReset(); // (buildUI's own splits: ui.seg*; recordCompute resets the mark for its rc.seg*)
    cineTick(dt); // review 17: a playing / exporting cinematic owns the camera and the clock
    {
        // Seeing runs on SIM time (2026-11-03, issue 20261103_191106; it was real frame time): the turbulence warp's field
        // and the stars' twinkle advance by the sim clock's change x "Turbulence speed", so a paused sky is frozen and
        // reverse time runs them backwards. A step is capped at 1 s: past that the field has decorrelated anyway (time
        // warp, a `time set` jump) and the clock stays small.
        const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
        double sdt = turbPrevSimValid_ ? simT - turbPrevSimT_ : 0.0;
        turbPrevSimT_ = simT;
        turbPrevSimValid_ = true;
        sdt = std::clamp(sdt, -1.0, 1.0) * (double)turbSpeed;
        turbClock_ = std::fmod(turbClock_ + sdt, 1.0e6);
        twinkleClock_ = std::fmod(twinkleClock_ + sdt * kTwinkleRate + 1000.0, 1000.0);
    }
    reportTick(ui.input().dt); // KB_SAVE_SNAPSHOT / KB_REPORT_NEW: a shot into an issue report (SatelliteSimReports.cpp)
    syncUiTheme(); // after the harness: a `set display.ui_theme` shows in the frame it ran in
    updateUiScale(ui.input().screenH); // (2026-10-21) this frame's UI scale: the setting x the window's height

    // Track (the selection panel's toggle) re-aims at the selection here, before the look block below:
    // it reads obsFacing/obsDir, and that block is where this frame's look input is dropped while the
    // lock is on, so the aim ends up being the last word on the camera's direction.
    fprof::mark("ui.seg1_ticks");
    updateTrack();
    skyEventsTick(); // (the Sky events Watch keeps its bodies in frame until the player looks away)
    fprof::mark("ui.seg2_track");

    // Apply camera mouse look.
    // Yaw  (dmx): rotate obsFacing around obsDir via Rodrigues — no ENU frame, no pole issue.
    // Pitch (dmy): handled by camera.update → camera.elDeg as usual.
    //
    // Cinematic pan-drift (RMB + ALT held): mouse input adds force to a velocity that keeps
    // turning the camera after the mouse stops; releasing RMB zeroes it. Latched cinematic mode
    // (the Movement popup): while RMB is held the look rate follows the mouse rate, smoothed, and
    // on release the camera coasts at that rate (capped); with RMB up the mouse does not steer.
    // (Skipped while a cinematic plays, which drives the camera; the opening is normal play.)
    camSync(); // the camera rig: adopts a mirror an unconverted write changed, then publishes (SatelliteSimCamera.cpp)
    // The FPS mode (SatelliteSimFps.cpp): forced exits, the right press that leaves it, the OS cursor capture.
    fpsTick(ui.input(), dt);
    camera.sensMul = std::clamp(mouseSensMul, 0.05f, 10.0f);
    fpsLookedThisFrame_ = false;
    if (win && !cineActive())
    {
        // FPS mode: the mouse looks with no button held. Only a captured OS cursor's motion counts (under the harness,
        // or while it is not captured, a pointer crossing the window must not turn the camera), plus `mouse move`.
        const bool fpsHeld = fpsLive_;
        if (fpsHeld && !fpsOsCaptured_)
            dmx = dmy = 0.0f;
        // An every-frame recording (SatelliteSimVideo.cpp): the frame took longer than the step it stands for, and the
        // mouse moved for all of that time. Scaled to the step, a pan plays back at the speed of the hand.
        if (videoForcedActive())
        {
            dmx *= videoLookScale_;
            dmy *= videoLookScale_;
        }
        if (harnessMouseFrames_ > 0)
        {
            if (fpsHeld)
            {
                dmx += harnessMouseDx_;
                dmy += harnessMouseDy_;
            }
            --harnessMouseFrames_;
        }

        // Track lock: the aim above owns the camera's direction this frame, so every look input —
        // mouse deltas, their cinematic-drift velocities, the gamepad stick — is dropped rather than
        // allowed to overwrite it and fight it frame by frame. Zoom is not look input: the wheel's FOV
        // (camera.zoomBy, below) is untouched, as is RMB's capture/release, so the player can still
        // pull back to watch the satellite cross the sky.
        if (trackActive)
            dmx = dmy = gpLookYawDeg = gpLookPitchDeg = cinematicYawVel = cinematicPitchVel = 0.0f;

        // Optional per-axis look inversion (Settings > Controls). Mutate the frame's accumulated
        // deltas once, up front, so every consumer below (cinematic drift + direct control) sees
        // the inverted value; dmx/dmy are zeroed at the end of this block regardless.
        if (invertMouseX)
            dmx = -dmx;
        if (invertMouseY)
            dmy = -dmy;

        // Harness `inertial drag`: a held look button with dx / dy pixels a frame, then a release whose cursor jump
        // (the restore GLFW does on a real release) arrives the frame after, as it does from a real mouse.
        const bool hDrag = harnessDragFrames_ > 0;
        if (hDrag)
        {
            dmx += harnessDragDx_;
            dmy += harnessDragDy_;
            if (--harnessDragFrames_ == 0)
                harnessDragWarpPending_ = true;
        }
        else if (harnessDragWarpPending_)
        {
            dmx += harnessDragWarpX_;
            dmy += harnessDragWarpY_;
            harnessDragWarpPending_ = false;
        }

        // A capture change (RMB pressed / released, or the harness drag starting / ending) or a change of cinematic
        // mode drops this frame's mouse delta and the next: GLFW moves the cursor at the capture change (on release it
        // restores the press position: a delta of minus the whole drag), and in cinematic mode that jump was taken as
        // a flick (issue 20261030_142354: the camera flung off at ~200 deg/s on releasing RMB or switching the mode on).
        {
            const bool heldNow = camera.captured || hDrag || fpsHeld;
            if (heldNow != lookHeldPrev_ || cinematicLatched != cineLatchedPrev_)
                lookSkipFrames_ = kLookSkipFrames;
            if (cinematicLatched != cineLatchedPrev_)
            {
                cinematicYawVel = cinematicPitchVel = 0.0f; // switching cinematic mode on or off never starts a turn
                cineCoastDegS_ = 0.0f;
            }
            cineLatchedPrev_ = cinematicLatched;
            if (lookSkipFrames_ > 0)
            {
                --lookSkipFrames_;
                dmx = dmy = 0.0f;
            }
        }

        // Clear cinematic mode as soon as RMB is released — the toggle only lives
        // while a pan is active, so it resets automatically for the next drag.
        if (!camera.captured && !hDrag && !fpsHeld && cinematicMode)
        {
            cinematicMode = false;
            cinematicYawVel = 0.0f;
            cinematicPitchVel = 0.0f;
        }

        bool cinematic = ((camera.captured || hDrag || fpsHeld) && cinematicMode) || cinematicLatched;
        const float dtL = std::clamp(dt, 1.0e-3f, 0.1f);
        // Caps the look rate (mouse px/s) so it turns the view at most maxDegS; returns the rate in deg/s.
        auto capRate = [&](float maxDegS) {
            const float degS = sqrtf(cinematicYawVel * cinematicYawVel + cinematicPitchVel * cinematicPitchVel) * camera.lookSens();
            if (degS > maxDegS)
            {
                const float k = maxDegS / degS;
                cinematicYawVel *= k;
                cinematicPitchVel *= k;
            }
            return std::min(degS, maxDegS);
        };

        if (cinematic)
        {
            // RMB capture/release only (not in the FPS mode, where a right press leaves it); the rotation is applied below.
            if (!fpsHeld)
                camera.updateCapture(win);
            const bool held = camera.captured || hDrag || fpsHeld;

            if (held && cinematicMode)
            {
                // Alt pan-drift (RMB + Alt): mouse motion is an impulse on a velocity that keeps turning the camera
                // while RMB stays held (x 60: the original per-frame impulse at 60 fps, now a rate).
                const float kForce = 0.06f * 60.0f;
                cinematicYawVel += dmx * kForce;
                cinematicPitchVel += dmy * kForce;
                capRate(2.0f * kCineCoastMaxDegS);
            }
            else if (held)
            {
                // Latched cinematic mode, look button held: the look rate follows the mouse's own rate (pixels / s)
                // smoothed over kCineLookTauS, so the view tracks the hand with a little inertia.
                const float k = 1.0f - expf(-dtL / kCineLookTauS);
                cinematicYawVel += (dmx / dtL - cinematicYawVel) * k;
                cinematicPitchVel += (dmy / dtL - cinematicPitchVel) * k;
                capRate(kCineHeldMaxDegS);
            }
            else if (lookHeldPrev_)
            {
                // Released: the camera coasts on at the smoothed rate it had (no drag: it keeps turning until the
                // button is held again), capped; a release with the mouse at rest leaves the view still.
                cineCoastDegS_ = capRate(kCineCoastMaxDegS);
                if (cineCoastDegS_ < kCineCoastMinDegS)
                {
                    cinematicYawVel = cinematicPitchVel = 0.0f;
                    cineCoastDegS_ = 0.0f;
                }
            }
            // (Latched mode with the button up: mouse motion does not steer, it only moves the cursor.)

            // Apply this frame's rotation (rate x dt; identical math to the direct-control path).
            const float yawPx = cinematicYawVel * dtL, pitchPx = cinematicPitchVel * dtL;
            fpsFacts_.lookDeg += std::sqrt((double)yawPx * yawPx + (double)pitchPx * pitchPx) * camera.lookSens();
            if (fabsf(yawPx) > 1.0e-6f)
                camYaw(glm::radians(-(double)yawPx * camera.lookSens())); // (+ = left: look-right is a negative angle)
            camPitch(-(double)pitchPx * camera.lookSens());

            cinematicActive = true;
        }
        else
        {
            // Normal direct control: the drag (or the FPS mode, no button) turns the camera rig (screen Y down: mouse up =
            // negative dmy = look up).
            // (hDrag: harness `inertial drag`, a held right button: it turns here as a real drag does, 2026-11-17)
            const bool turning = (fpsHeld || hDrag) ? true : camera.updateCapture(win);
            if (turning)
                camPitch(-(double)dmy * camera.lookSens());
            if ((camera.captured || fpsHeld || hDrag) && dmx != 0.0f)
                camYaw(glm::radians(-(double)dmx * camera.lookSens())); // (+ = left: look-right is a negative angle)
            if ((turning || camera.captured || fpsHeld) && (dmx != 0.0f || dmy != 0.0f))
            {
                fpsFacts_.lookDeg += std::sqrt((double)dmx * dmx + (double)dmy * dmy) * camera.lookSens();
                if (!fpsHeld && (camera.captured || hDrag))
                    fpsFacts_.rightDragUsed = true;
            }

            // Kill any residual drift immediately when leaving cinematic mode.
            if (cinematicActive)
            {
                cinematicYawVel = 0.0f;
                cinematicPitchVel = 0.0f;
                cinematicActive = false;
                cineCoastDegS_ = 0.0f;
            }
        }
        lookHeldPrev_ = camera.captured || hDrag || fpsHeld;
        fpsLookedThisFrame_ = fpsHeld && (dmx != 0.0f || dmy != 0.0f);

        // Gamepad look (right stick): applied unconditionally, independent of the mouse/RMB
        // capture logic above — a controller has no cursor to capture, so it always drives
        // the camera when deflected. Filled by pollGamepad() in the previous recordCompute.
        if (gpLookYawDeg != 0.0f || gpLookPitchDeg != 0.0f)
        {
            const float gpScale = camera.fovLookScale(); // FOV scaling, as for the mouse (not its sensitivity)
            camYaw(glm::radians(-(double)gpLookYawDeg * gpScale));
            camPitch(-(double)gpLookPitchDeg * gpScale);
        }
        // (camera.azDeg follows the heading: the camera rig publishes it with every change.)
    }
    dmx = dmy = 0.0f;
    if (phone::active())
    {
        fpsSet(false, FpsWhy::Settings);
        touchTick(dt); // the view's fingers and the phone's attitude (SatelliteSimTouch.cpp)
    }

    const UIInput &inp = ui.input();
    // Text fields (2026-10-03): their per-frame strings, and the end-of-frame commit / lost-focus check on every
    // return path below.
    textFieldBufN_ = 0;
    textAreaDrawN_ = 0;
    uiKitBufN_ = 0;
    struct TextEditFrameEnd
    {
        SatelliteSim *s;
        const UIInput &in;
        ~TextEditFrameEnd() { s->textEditEndFrame(in); }
    } textEditFrameEnd{this, inp};

    // UC4/UC5: mouse click/drag/scroll means the player is at the mouse, not the pad. lmbPressed
    // specifically needs the !vCursorActive guard — App.cpp overrides inp.lmbDown/lmbPressed with
    // the gamepad cursor's own A-button click whenever the virtual cursor is active (see
    // virtualCursor()'s contract in Simulation.h), so an unqualified lmbPressed check here treated
    // every gamepad-cursor click as "player switched to mouse," immediately fighting pollGamepad's
    // own (correct) lastInputWasGamepad=true for that same press. That fight was visible as a
    // one-two-frame flicker in the Controls window's key-label order (e.g. "WASD / L stick" vs
    // "L stick / WASD") every time A was pressed with the cursor up. vCursorActive here is exactly
    // the same value App.cpp consulted to decide whether to override lmb this frame, so it
    // correctly distinguishes a real mouse click from a relayed gamepad one.
    if ((inp.lmbPressed && !vCursorActive) || inp.rmbPressed || inp.scrollY != 0.0f || camera.captured || fpsLookedThisFrame_)
        lastInputWasGamepad = false;

    // UC3, the opening: the corner toolbars (and their popups) stay hidden while the captions play until the player is
    // first in menu mode (Tab, a right click, a forced exit), after this frame's fpsTick (the look block above);
    // finishIntro shows them for good. Everything else is normal play.
    if (showIntro && introBasisValid && !fpsMode)
        introToolbarsShown = true;
    const bool introHidesToolbars = showIntro && !introToolbarsShown;
    // The hints read this frame's look (the block above) and keys, before the click handling below.
    fprof::mark("ui.seg3a_look");
    hintsTick(inp, dt); // the first run's hints: gates, signals, the scheduler (SatelliteSimHints.cpp)
    fprof::mark("ui.seg3b_hints");

    // ── Lazy icon loading (first buildUI call after init) ─────────────────────
    loadUiIcons(ui); // (normally already done by prepareUI at load)

    // ── Scroll wheel → FOV zoom (when not hovering over UI panels) ───────────
    // (+ harness `mouse scroll dy=`: notches for this frame, through the same path)
    const float scrollY = inp.scrollY + harnessScrollY_;
    harnessScrollY_ = 0.0f;
    if (scrollY != 0.0f && !ui.mouseOverUI())
    {
        if (cinematicLatched)
            cineScrollZoom += scrollY * logf(0.93f); // cinematic mode: the wheel adds to a pending zoom that eases in (recordCompute)
        else
            camera.zoomBy(powf(0.93f, scrollY)); // ~5 deg per notch at 70 deg, ~0.04 deg at 0.5 deg
        hintZoomIn_ = true;
    }

    // ── Left-click → satellite/planet pick/select ─────────────────────────────
    // Scene interaction like camera look/pan, so gated only on UI hover (not on uiVisible) —
    // left mouse button is otherwise unused for scene interaction (RMB drives camera look).
    // Planets get priority on an exact overlap (pickPlanetAt tried first, only 6 candidates) —
    // they're rare and the more interesting selection; mutually exclusive with satellite selection.
    // FPS mode: the click picks at the screen centre (the UI gets no pointer, so nothing is "over the UI"), except on
    // the selection popup, whose pointer the centre is (fpsCentreSelBtn: last frame's boxes; its button presses).
    // A pad player's virtual cursor (Start: their menu mode, the FPS mode left on) is a pointer like the mouse's: its A
    // (App's lmb) picks where it points. (Until 2026-11-18 the FPS branch swallowed that press: A on a satellite under
    // the cursor selected nothing, so the "Click a satellite" hint passed only by A without the cursor, at the centre.)
    fpsSelDrawnPrev_ = fpsSelDrawn_;
    fpsSelDrawn_ = 0;
    const bool centrePick = fpsLive_ && !vCursorActive;
    fpsCentreBtn_ = centrePick ? fpsCentreSelBtn(fpsSelDrawnPrev_) : -2;
    if (centrePick)
    {
        if (inp.lmbPressed)
            fpsCentreClick();
    }
    else if (inp.lmbPressed && !ui.mouseOverUI())
    {
        const std::string picked = pickAndSelectAt(inp.mouseX, inp.mouseY, inp.screenW, inp.screenH);
        if (phone::active())
            phoneSkyTap(!picked.empty());
    }
    hudPopupsTick(inp, ui); // an unpinned Movement / View popup closes on a click in the sim

    fprof::mark("ui.seg3c_icons_pick");
    buildHarnessConsole(inp, ui);  // the ~ console draws even with the HUD hidden
    buildHarnessHud(inp, ui);      // a harness launch's run info, top left (never captured), likewise
    buildHarnessOverlays(inp, ui); // harness `overlay` titles/labels, likewise (docs/HARNESS.md)
    buildCineHud(inp, ui);         // a playing / exporting cinematic's progress and Stop, likewise
    buildVideoHud(inp, ui);        // the REC badge while recording a video, likewise
    buildFpsRing(ui);              // the FPS mode's centre ring after a click, likewise (SatelliteSimFps.cpp)
    // The opening's captions, likewise (they drew over a hidden HUD before the opening was playable). Clear of the
    // corner toolbars when those draw this frame.
    buildIntroOverlay(inp, ui, uiVisible && !introHidesToolbars);
    fprof::mark("ui.seg3d_console_cine");
    bookmarkTick(ui);              // bookmarks: the list, thumbnail captures and uploads (window open or not)
    fprof::mark("ui.seg3e_bookmarks");
    // A screenshot / issue shot WITH the UI is taken this frame: leave out what only exists because of the shot
    // (its toast, the note bar, the Issue reports window), so the image is what the player was looking at.
    const bool hideShotChrome = shotHidesOverlays();
    if (!hideShotChrome)
        buildReportBar(inp, ui);   // the note bar after an issue snapshot, likewise
    buildEventWindow(inp, ui);     // an event window / the explode warning, likewise (SatelliteSimEventWindows.cpp)

    // ── Tab: skip all UI when hidden ─────────────────────────────────────────
    if (!uiVisible)
        return;

    fprof::mark("ui.seg3_look_pick");
    const bool onPhone = phone::active(); // its own bar, sheets and full-screen windows (SatelliteSimPhoneUI.cpp)
    if (onPhone)
        phoneBegin(inp, ui, dt);
    else if (!introHidesToolbars) // (the opening holds them back until the first menu mode: see above)
    {
        buildLeftHudPanel(inp, ui);
        buildRightHudPanel(inp, ui);
        buildHudPopup(inp, ui, 0); // the Movement and View popups (SatelliteSimHudPopups.cpp)
        buildHudPopup(inp, ui, 1);
    }
    buildSettingsWindow(inp, ui);
    buildViewControlsWindow(inp, ui);
    buildTraceWindow(inp, ui);
    buildCinematicWindow(inp, ui);
    buildBookmarksWindow(inp, ui);
    if (!hideShotChrome)
        buildReportsWindow(inp, ui);
    fprof::mark("ui.seg4_hud_settings");
    buildMissionsWindow(inp, ui);
    buildWeatherWindow(inp, ui);
    buildSkyEventsWindow(inp, ui);
    buildSatStatsWindow(inp, ui); // SatelliteSimSatStats.cpp
    buildPhotoWindow(inp, ui);    // photo mode (SatelliteSimPhotoWindow.cpp)
    buildPhotoFieldFrame(inp);    // ... and the sensor's field on the eye view while its window is open
    updateViewerView(inp, ui); // the satellite windows' shared prologue (target, drag, readouts)
    fprof::mark("ui.seg5_missions_weather");
    buildInfoWindow(inp, ui);
    buildViewPopoutWindow(inp, ui);
    buildLobeExplorerWindow(inp, ui); // SatelliteSimLobeExplorer.cpp
    if (!onPhone)
        buildFollowHud(inp, ui);
    buildSelectedSatPanel(inp, ui);
    if (onPhone)
        phoneBuild(inp, ui, dt);

    // ── Mouse capture rects ───────────────────────────────────────────────────
    // Left/right HUD panels are corner-anchored (CLAY_SIZING_FIT, no stored chrome) —
    // these are rough size estimates for capture purposes only, same approximation
    // the original hardcoded capture rects used.
    // Their real laid-out boxes (last frame's layout) once known: the time and coordinate fields change their width.
    if (!onPhone)
    {
        const Clay_ElementData l = Clay_GetElementData(CLAY_ID("LeftPanel"));
        const Clay_ElementData r = Clay_GetElementData(CLAY_ID("RightPanel"));
        if (l.found)
            ui.addMouseCaptureRect(l.boundingBox.x, l.boundingBox.y, l.boundingBox.width, l.boundingBox.height);
        else
            ui.addMouseCaptureRect(12.0f, inp.screenH - 90.0f, 320.0f, 78.0f);
        if (r.found)
            ui.addMouseCaptureRect(r.boundingBox.x, r.boundingBox.y, r.boundingBox.width, r.boundingBox.height);
        else
            ui.addMouseCaptureRect(inp.screenW - 372.0f, inp.screenH - 50.0f, 360.0f, 38.0f);
    }
    if (settingsChrome.open)
        ui.addMouseCaptureRect(settingsChrome.x, settingsChrome.y, settingsChrome.w, settingsChrome.h);
    if (viewControlsChrome.open)
        ui.addMouseCaptureRect(viewControlsChrome.x, viewControlsChrome.y, viewControlsChrome.w, viewControlsChrome.h);
    if (traceChrome.open)
        ui.addMouseCaptureRect(traceChrome.x, traceChrome.y, traceChrome.w, traceChrome.h);
    if (bmChrome.open)
        ui.addMouseCaptureRect(bmChrome.x, bmChrome.y, bmChrome.w, bmChrome.h);
    if (rpChrome.open)
        ui.addMouseCaptureRect(rpChrome.x, rpChrome.y, rpChrome.w, rpChrome.h);
    if (msChrome.open)
        ui.addMouseCaptureRect(msChrome.x, msChrome.y, msChrome.w, msChrome.h);
    // (2026-10-24) The Weather and Cinematics windows had none: every click in them (a Watch) also picked the satellite
    // behind it — a selection change and ~10 ms of picking on the click's frame.
    if (wxChrome.open)
        ui.addMouseCaptureRect(wxChrome.x, wxChrome.y, wxChrome.w, wxChrome.h);
    if (skChrome.open)
        ui.addMouseCaptureRect(skChrome.x, skChrome.y, skChrome.w, skChrome.h);
    if (satStatsChrome.open)
        ui.addMouseCaptureRect(satStatsChrome.x, satStatsChrome.y, satStatsChrome.w, satStatsChrome.h);
    if (photoChrome.open)
        ui.addMouseCaptureRect(photoChrome.x, photoChrome.y, photoChrome.w, photoChrome.h);
    if (lexChrome.open)
        ui.addMouseCaptureRect(lexChrome.x, lexChrome.y, lexChrome.w, lexChrome.h);
    if (cineChrome.open)
        ui.addMouseCaptureRect(cineChrome.x, cineChrome.y, cineChrome.w, cineChrome.h);
    // The satellite windows: without these a drag on a render also clicked the sky behind the window
    // and re-selected (or deselected) whatever satellite was under it.
    if (infoChrome.open && meshRendererInit)
        ui.addMouseCaptureRect(infoChrome.x, infoChrome.y, infoChrome.w, infoChrome.h);
    if (viewerChrome.open && meshRendererInit)
        ui.addMouseCaptureRect(viewerChrome.x, viewerChrome.y, viewerChrome.w, viewerChrome.h);

    fprof::mark("ui.seg6_info_sel");
    buildCrashRecoveryNotice(dt, inp, ui);
    buildGraphicsAutoNotice(dt, inp, ui);
    buildKesslerBanner(ui);
    if (!hideShotChrome)
        buildScreenshotToast(dt, inp, ui);
    if (!onPhone) // (they teach keys and the mouse)
        buildHints(inp, ui); // the first run's hint popup, clear of every HUD element above (SatelliteSimHints.cpp)

    // UC4: draw the virtual cursor itself — inp.mouseX/Y IS vCursorX/Y here (App overrode the
    // real mouse position before this frame's ui.beginFrame()), so no separate position plumbing
    // is needed. Drawn last so it's above every other panel.
    //
    // pointerCaptureMode = PASSTHROUGH is load-bearing, not decorative: a floating element with
    // no explicit pointerCaptureMode defaults to CLAY_POINTER_CAPTURE_MODE_CAPTURE, which stops
    // Clay_SetPointerState's root DFS dead as soon as it finds the pointer inside THAT element —
    // and the pointer is *always* inside this 10x10 dot, by construction, since it's drawn
    // exactly at the pointer's own position. Every root below it (every panel, every button)
    // never even gets hit-tested. This is why real hover/click looked totally dead while
    // stationary (the dot's own stale hitbox from last frame permanently overlapped the current
    // test point) but worked in brief "blips" while moving (the one-frame-stale dot briefly
    // lagged behind the live cursor, leaving a gap for the real element underneath to get
    // tested) — not a coordinate or deadzone bug at all. PASSTHROUGH makes the dot purely visual.
    if (vCursorActive)
    {
        Clay_Color dotCol = vCursorClick ? Pal::btnAccent : Clay_Color{255, 255, 255, 230};
        CLAY(CLAY_ID("VirtualCursor"), {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(10)}},
                                        .backgroundColor = dotCol,
                                        .cornerRadius = CLAY_CORNER_RADIUS(5),
                                        .floating = {.offset = {inp.mouseX - 5.0f, inp.mouseY - 5.0f},
                                                     .zIndex = 40,
                                                     .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                     .attachTo = CLAY_ATTACH_TO_ROOT}}) {}
    }
}

// ─── buildLeftHudPanel ──────────────────────────────────────────────────────
// Time controls: UTC clock, speed label, slower/pause|play/faster/reverse buttons, then the picture buttons
// (screenshot, HQ photo, photo mode). The windows' buttons are on the right panel (2026-10-03).
// Anchored to the bottom-left corner via Clay attachPoints — recomputed against
// the actual window size every frame, so it stays stuck to the corner across
// resizes instead of a persisted free position (dragging/pinning was tried and
// reverted per user feedback: a fixed-relative-to-window-edge panel is what's
// actually wanted here, not a movable one).
void SatelliteSim::buildLeftHudPanel(const UIInput &inp, UIRenderer &ui)
{
    static char timeBuf[32];
    {
        time_t unixSim = (time_t)(simDayJ2000 * 86400LL + (int64_t)simSecInDay) + 946728000;
        struct tm *utc = gmtime(&unixSim);
        if (utc)
            snprintf(timeBuf, sizeof(timeBuf), tx(Txt::FmtUtc2),
                     utc->tm_year + 1900, utc->tm_mon + 1, utc->tm_mday,
                     utc->tm_hour, utc->tm_min, utc->tm_sec);
        else
            snprintf(timeBuf, sizeof(timeBuf), tx(Txt::FmtUtc));
    }
    static char speedBuf[24];
    snprintf(speedBuf, sizeof(speedBuf), "%s%s",
             timeDir < 0.0f ? "REV " : "", kTimeLabels[timeScaleIdx]);

    const float kMargin = 12.0f;
    CLAY(CLAY_ID("LeftPanel"), uiHudPanel({.offset = {kMargin, -kMargin}, .zIndex = 5, .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_BOTTOM, .parent = CLAY_ATTACH_POINT_LEFT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_ROOT}, 6))
    {
        // UTC time + speed indicator in one row
        CLAY(CLAY_ID("TimeHeaderRow"), {.layout = {
                                            .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                            .childGap = 8,
                                            .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            // Click to type a time (2026-10-03): "2036-11-22 02:06", or "02:06:30" for today (setSimTimeFromText).
            std::string typed;
            if (inlineTextField(inp, ui, CLAY_ID("TimeField"), timeBuf, timeBuf + 4, typed, 0.0f, 12,
                                Pal::textDim, "Click to enter UTC time (e.g. 2040-12-08 02:06 or 02:06:30)") &&
                !setSimTimeFromText(typed))
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastNotATimeTry204012), typed.c_str());
                screenshotToastTimer = 3.0f;
                screenshotToastWarn = true;
            }

            Clay_Color speedCol = timePaused       ? Pal::speedPaused
                                  : timeDir < 0.0f ? Pal::speedRev
                                                   : Pal::speedFwd;
            Clay_String speedStr{false, (int32_t)strlen(speedBuf), speedBuf};
            // Fixed-width box sized for the worst case ("REV " + longest label, e.g.
            // "REV 1mo" = 7 chars) so toggling reverse doesn't change this row's
            // (and therefore the whole FIT-sized panel's) width — it used to grow/
            // shrink the panel every time REV turned on/off.
            CLAY(CLAY_ID("TimeSpeedBox"), {.layout = {.sizing = {CLAY_SIZING_FIXED(7.0f * fs(12) * 0.62f + 10.0f), CLAY_SIZING_FIT(0)}}})
            {
                CLAY_TEXT(speedStr, CLAY_TEXT_CONFIG({.textColor = speedCol, .fontSize = fs(12)}));
            }
        }

        // Icon button row: [◀] [⏸/▶] [▶] [R]
        const int kBtnSize = 28;
        const int kIconSize = 18;
        CLAY(CLAY_ID("TimeBtnRow"), {.layout = {
                                         .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                         .childGap = 5,
                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            // ── Slow down ─────────────────────────────────────────────────────
            Clay_Color slowBg = hovTimeSlower ? Pal::btnHover : Pal::panelBgFade;
            CLAY(CLAY_ID("TimeSlowerBtn"), {.layout = {
                                                .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                            .backgroundColor = slowBg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovTimeSlower);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    timeScaleIdx = std::max(0, timeScaleIdx - 1);
                hovTimeSlower = n;
                static char tip[32];
                snprintf(tip, sizeof(tip), tx(Txt::FmtSlowDownTime), keyDisplayName(keybindings[KB_SLOWER].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimeSlowerIcon"), {.layout = {
                                                     .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                 .image = {.imageData = (void *)(intptr_t)(kIconAngleLeft + 1)}}) {}
            }

            // ── Pause / Play ──────────────────────────────────────────────────
            Clay_Color pauseBg = timePaused
                                     ? Pal::pauseActive
                                     : (hovTimePause ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimePauseBtn"), {.layout = {
                                               .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                           .backgroundColor = pauseBg,
                                           .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovTimePause);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    timePaused = !timePaused;
                hovTimePause = n;
                static char tip[32];
                snprintf(tip, sizeof(tip), "%s (%s)", timePaused ? "Play" : "Pause", keyDisplayName(keybindings[KB_PAUSE].key));
                ui.tooltip(inp, n, tip, fs(11));
                int pauseIcon = timePaused ? kIconPlay : kIconPause;
                CLAY(CLAY_ID("TimePauseIcon"), {.layout = {
                                                    .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                .image = {.imageData = (void *)(intptr_t)(pauseIcon + 1)}}) {}
            }

            // ── Speed up ──────────────────────────────────────────────────────
            Clay_Color fastBg = hovTimeFaster ? Pal::btnHover : Pal::panelBgFade;
            CLAY(CLAY_ID("TimeFasterBtn"), {.layout = {
                                                .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                            .backgroundColor = fastBg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovTimeFaster);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    timeScaleIdx = std::min(kNumTimeScales - 1, timeScaleIdx + 1);
                hovTimeFaster = n;
                static char tip[32];
                snprintf(tip, sizeof(tip), tx(Txt::FmtSpeedUpTime), keyDisplayName(keybindings[KB_FASTER].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimeFasterIcon"), {.layout = {
                                                     .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                 .image = {.imageData = (void *)(intptr_t)(kIconAngleRight + 1)}}) {}
            }

            // ── Reverse ───────────────────────────────────────────────────────
            // No dedicated icon asset — plain "R" text glyph, styled like the other buttons.
            Clay_Color revBg = timeDir < 0.0f
                                   ? Pal::pauseActive
                                   : (hovTimeReverse ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimeReverseBtn"), {.layout = {
                                                 .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                             .backgroundColor = revBg,
                                             .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovTimeReverse);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    toggleTimeDirection();
                hovTimeReverse = n;
                static char tip[32];
                snprintf(tip, sizeof(tip), tx(Txt::FmtReverseTime), keyDisplayName(keybindings[KB_REVERSE].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY_TEXT(CLAY_STRING("R"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(13)}));
            }

            // ── Screenshot (UC6) ─────────────────────────────────────────────────
            bool shotBusy = screenshotEncoding.load() || screenshotCopyPending || screenshotRequested;
            Clay_Color shotBg = shotBusy ? Pal::pauseActive : (hovScreenshot ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimeScreenshotBtn"), {.layout = {
                                                    .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                                    .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                .backgroundColor = shotBg,
                                                .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovScreenshot);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    requestScreenshot(screenshotUiSetting);
                hovScreenshot = n;
                static char tip[32];
                snprintf(tip, sizeof(tip), tx(Txt::FmtScreenshot), keyDisplayName(keybindings[KB_SCREENSHOT].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimeScreenshotIcon"), {.layout = {
                                                         .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                     .image = {.imageData = (void *)(intptr_t)(kIconCamera + 1)}}) {}
            }

            // ── HQ photo (review 13) ─────────────────────────────────────────────
            Clay_Color photoBg = photoState != 0 ? Pal::pauseActive : (hovPhoto ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimePhotoBtn"), {.layout = {
                                               .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                           .backgroundColor = photoBg,
                                           .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovPhoto);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    requestPhoto();
                hovPhoto = n;
                static char tip[48];
                snprintf(tip, sizeof(tip), tx(Txt::FmtHqPhoto), keyDisplayName(keybindings[KB_PHOTO].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimePhotoIcon"), {.layout = {
                                                    .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                .image = {.imageData = (void *)(intptr_t)(kIconPhoto + 1)}}) {}
            }

            // ── Photo mode (SatelliteSimPhotoWindow.cpp; where the old Star Trails toggle sat) ──
            // Opens / closes the photo mode window, lit while it is open. The same action as KB_PHOTO_MODE.
            Clay_Color pmBg = photoChrome.open ? Pal::pauseActive : (hovPhotoModeBtn ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimePhotoModeBtn"), {.layout = {
                                                   .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                               .backgroundColor = pmBg,
                                               .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovPhotoModeBtn);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    photoWindowToggle();
                hovPhotoModeBtn = n;
                static char tip[48];
                snprintf(tip, sizeof(tip), tx(Txt::FmtPhotoMode), keyDisplayName(keybindings[KB_PHOTO_MODE].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimePhotoModeIcon"), {.layout = {
                                                        .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                    .image = {.imageData = (void *)(intptr_t)(kIconPhotoMode + 1)}}) {}
            }

            // ── Record video (SatelliteSimVideo.cpp) ───────────────────────────────────────────────────
            const bool vidOn = video_.busy() && !videoByHarness_;
            Clay_Color vidBg = vidOn ? Pal::recActive : (hovVideoBtn ? Pal::btnHover : Pal::panelBgFade);
            CLAY(CLAY_ID("TimeVideoBtn"), {.layout = {
                                               .sizing = {CLAY_SIZING_FIXED(kBtnSize), CLAY_SIZING_FIXED(kBtnSize)},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                           .backgroundColor = vidBg,
                                           .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovVideoBtn);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                    videoToggle();
                hovVideoBtn = n;
                static char tip[48];
                snprintf(tip, sizeof(tip), vidOn ? tx(Txt::FmtStopRecording) : tx(Txt::FmtRecordVideo),
                         keyDisplayName(keybindings[KB_VIDEO].key));
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(CLAY_ID("TimeVideoIcon"), {.layout = {
                                                    .sizing = {CLAY_SIZING_FIXED(kIconSize), CLAY_SIZING_FIXED(kIconSize)}},
                                                .image = {.imageData = (void *)(intptr_t)(kIconRecord + 1)}}) {}
            }
        }
    }
}

// ─── buildRightHudPanel ─────────────────────────────────────────────────────
// Lat/lon/altitude/fps + the menu buttons (Bookmarks, Cinematics, Settings). Anchored to the bottom-right corner,
// same fixed-to-window-edge approach as the left panel. All three geo fields
// (lat/lon/altitude) support scroll-to-adjust; holding the Move-Fast keybind
// (default LShift) multiplies the step 5x, holding Move-Fine (default LCtrl)
// divides it by 5 — reuses the same boost/fine modifiers WASD movement already
// uses, rather than inventing a separate pair of physical keys.
void SatelliteSim::buildRightHudPanel(const UIInput &inp, UIRenderer &ui)
{
    static char latBuf[20], lonBuf[20], altBuf[24], fpsBuf[24];
    float altMetersShown = 0.0f;
    {
        float absLat = fabsf(obsLatDeg);
        float absLon = fabsf(obsLonDeg);
        snprintf(latBuf, sizeof(latBuf), tx(Txt::FmtXc2Xb0), absLat, obsLatDeg >= 0.0f ? 'N' : 'S');
        snprintf(lonBuf, sizeof(lonBuf), tx(Txt::FmtXc2Xb0), absLon, obsLonDeg >= 0.0f ? 'E' : 'W');
        // obsHeightOffset is the eye's altitude above SEA LEVEL floored at the ground (the shaders' observerEffHeight),
        // so MSL = max(ground, offset) and AGL = max(0, offset - ground). Until 2026-10-03 this showed terrain + offset
        // as MSL and the offset as AGL — right only while standing on the ground.
        const float ground = harnessGpuGroundValid() ? terrainFrameMapped[1] : obsTerrainH;
        float altMeters = altModeSeaLevel ? std::max(ground, obsHeightOffset) : std::max(0.0f, obsHeightOffset - ground);
        formatAltitude(altBuf, sizeof(altBuf), altMeters, unitSystem);
        altMetersShown = altMeters;
        // inp.dt is the real frame delta (App clamps it only against multi-second hitches), so
        // 1/dt is the true frame rate. EMA-smooth it so a genuinely low rate shows a steady number.
        float instFps = inp.dt > 0.0f ? 1.0f / inp.dt : 0.0f;
        fpsBadgeEma = fpsBadgeEma > 0.0f ? fpsBadgeEma + 0.1f * (instFps - fpsBadgeEma) : instFps;
        snprintf(fpsBuf, sizeof(fpsBuf), tx(Txt::FmtFps), fpsBadgeEma);
    }
    Clay_String fpsStr{false, (int32_t)strlen(fpsBuf), fpsBuf};

    // Scroll step modifier — reuses the Move-Fast/Move-Fine keybindings (whatever
    // they're currently bound to) so a rebind stays reflected automatically.
    float scrollMult = 1.0f;
    if (win)
    {
        if (glfwGetKey(win, keybindings[KB_MOVE_BOOST].key) == GLFW_PRESS)
            scrollMult = 5.0f;
        else if (glfwGetKey(win, keybindings[KB_MOVE_FINE].key) == GLFW_PRESS)
            scrollMult = 0.2f;
    }
    static char geoTip[96];
    snprintf(geoTip, sizeof(geoTip), tx(Txt::FmtClickToTypeScrollToAdjust),
             keyDisplayName(keybindings[KB_MOVE_BOOST].key), keyDisplayName(keybindings[KB_MOVE_FINE].key));

    const int kGearSz = 28;

    // Compact (2026-10-21, low resolutions): when the full right panel would reach the left one (1024 px wide), it
    // drops the FPS readout and the version label. Decided from last frame's boxes, re-checked whenever the screen
    // or the UI scale changes (a couple of full-width frames then).
    {
        const float key = inp.screenW * 4096.0f + inp.screenH + uiScale * 0.001f;
        if (key != hudCompactKey_)
        {
            hudCompactKey_ = key;
            hudCompact_ = hudCompactNoPlace_ = false;
            hudCompactSettle_ = 2;
        }
        else if (hudCompactSettle_ > 0)
            --hudCompactSettle_;
        else if (!hudCompactNoPlace_)
        {
            // Two steps (2026-12-02): first the FPS and version, then (still too wide) the nearest-place label.
            const Clay_ElementData L = Clay_GetElementData(CLAY_ID("LeftPanel"));
            const Clay_ElementData R = Clay_GetElementData(CLAY_ID("RightPanel"));
            if (L.found && R.found && L.boundingBox.x + L.boundingBox.width + 8.0f > R.boundingBox.x)
            {
                if (hudCompact_)
                    hudCompactNoPlace_ = true;
                hudCompact_ = true;
            }
        }
    }

    CLAY(CLAY_ID("RightPanel"), {.layout = {
                                     .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(38)},
                                     .padding = {10, 10, 6, 6},
                                     .childGap = 7,
                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                 .backgroundColor = Pal::panelBg,
                                 .cornerRadius = CLAY_CORNER_RADIUS(Style::panelCornerRadius),
                                 .floating = {.offset = {-12.0f, -12.0f}, .zIndex = 5, .attachPoints = {.element = CLAY_ATTACH_POINT_RIGHT_BOTTOM, .parent = CLAY_ATTACH_POINT_RIGHT_BOTTOM}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        // ── Nearest place + Look up (2026-12-02, SatelliteSimPlaces.cpp) ──────
        // The label names the closest city / reflector site / launch site below 100 km (placesTick keeps it); the
        // field takes a name and goes there. Compact's second step (low resolutions) drops the label, never the field.
        if (nearestPlaceName_[0] && !hudCompactNoPlace_)
        {
            CLAY(CLAY_ID("SBNearest"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                   .childGap = 5,
                                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                   .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                ui.tooltip(inp, Clay_Hovered(), nearestPlaceTip_, fs(11));
                CLAY_TEXT((Clay_String{false, (int32_t)strlen(nearestPlaceName_), nearestPlaceName_}),
                          CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                if (nearestPlaceDist_[0])
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(nearestPlaceDist_), nearestPlaceDist_}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
            CLAY(CLAY_ID("SBDivNearest"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                           .backgroundColor = Pal::divider}) {}
        }
        {
            // Look up (user's design, 2026-12-02): the bar shows only a magnifier; clicking it opens a dark rounded
            // panel above it with the entry box and a rightward arrow. Enter or the arrow goes there; a click anywhere
            // outside the panel (or the magnifier again, or Tab) drops what was typed and closes it, so a stray click
            // never teleports. Esc also drops it but is not offered: Esc quits the app outside a text field.
            const Clay_ElementId btnId = CLAY_ID("SBLookupBtn");
            const Clay_ElementId fieldId = CLAY_ID("SBLookupField");
            const Clay_ElementId panelId = CLAY_ID("SBLookupPanel");
            auto focusField = [&](const std::string &text)
            {
                textEditFocus(fieldId.id, text);
                textEdit_.blurCancels = true;
                textEdit_.drawn = textEdit_.hovered = true; // the click that focused it is not a click elsewhere
            };
            {
                const float sz = (float)kGearSz;
                const bool hovPrev = Clay_PointerOver(btnId);
                const Clay_Color bg = lookupOpen_ ? Pal::btnAccent : (hovPrev ? Pal::btnHover : Pal::panelBgFade);
                CLAY(btnId, {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                                        .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                             .backgroundColor = bg,
                             .cornerRadius = CLAY_CORNER_RADIUS(4)})
                {
                    const bool n = Clay_Hovered();
                    sndRollover(n, hovLookupBtn_);
                    sndClick(n, inp.lmbPressed);
                    hovLookupBtn_ = n;
                    if (!lookupOpen_)
                        ui.tooltip(inp, n, tx(Txt::TipLookUp), fs(11));
                    if (n && inp.lmbPressed)
                    {
                        if (lookupOpen_)
                        {
                            if (textEdit_.id == fieldId.id)
                                textEditCancel();
                            lookupOpen_ = false;
                        }
                        else
                        {
                            lookupOpen_ = true;
                            lookupNotFoundT_ = 0.0f;
                            screenshotToastTimer = 0.0f; // the last "Went to" toast sits where the panel opens
                            focusField(std::string());
                        }
                    }
                    CLAY(CLAY_ID("SBLookupIcon"), {.layout = {.sizing = {CLAY_SIZING_FIXED(18), CLAY_SIZING_FIXED(18)}},
                                                   .image = {.imageData = (void *)(intptr_t)(kIconSearch + 1)}}) {}
                }
            }
            // A commit (Enter, or the arrow below) lands in doneId; anything else that ends the edit closes the panel.
            if (lookupOpen_ && textEdit_.doneId == fieldId.id)
            {
                const std::string typed = hudTrim(textEdit_.doneBuf);
                textEdit_.doneId = 0;
                std::string went;
                if (typed.empty())
                    focusField(std::string());
                else if (lookupPlace(typed, &went))
                {
                    lookupOpen_ = false;
                    snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::FmtLookUpWent), went.c_str());
                    screenshotToastTimer = 2.5f;
                    screenshotToastWarn = false;
                }
                else
                {
                    lookupNotFoundT_ = 3.0f;
                    focusField(typed); // stays open with the name selected: the next key retypes it
                }
            }
            else if (lookupOpen_ && textEdit_.id != fieldId.id)
                lookupOpen_ = false;
            if (lookupOpen_)
            {
                textEdit_.blurCancels = true;
                // Over the magnifier, centred on it, kept on screen (last frame's layout, like the HUD popups).
                const Clay_ElementData bd = Clay_GetElementData(btnId);
                const Clay_ElementData pd = Clay_GetElementData(panelId);
                const float pw = pd.found ? pd.boundingBox.width : (float)fs(12) * 18.0f;
                const float ph = pd.found ? pd.boundingBox.height : (float)fs(12) + 24.0f;
                const float bx = bd.found ? bd.boundingBox.x + bd.boundingBox.width * 0.5f : inp.screenW * 0.5f;
                const float by = bd.found ? bd.boundingBox.y : inp.screenH - 50.0f;
                Clay_FloatingElementConfig fl = {};
                fl.offset = {std::clamp(bx - pw * 0.5f, 8.0f, std::max(8.0f, inp.screenW - pw - 8.0f)),
                             std::max(8.0f, by - ph - 8.0f)};
                fl.zIndex = 6;
                fl.attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP};
                fl.attachTo = CLAY_ATTACH_TO_ROOT;
                CLAY(panelId, uiHudPanel(fl, 4))
                {
                    CLAY(CLAY_ID("SBLookupRow"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                             .childGap = 6,
                                                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                             .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        std::string none; // the box shows the live edit; a commit is read above, not here
                        textField(inp, ui, fieldId, none, (float)fs(12) * 15.0f, 12, nullptr, 96);
                        const Clay_ElementId goId = CLAY_ID("SBLookupGo");
                        const float gsz = (float)fs(12) + 8.0f;
                        const bool goHovPrev = Clay_PointerOver(goId);
                        CLAY(goId, {.layout = {.sizing = {CLAY_SIZING_FIXED(gsz), CLAY_SIZING_FIXED(gsz)},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                    .backgroundColor = goHovPrev ? Pal::btnAccentHv : Pal::btnAccent,
                                    .cornerRadius = CLAY_CORNER_RADIUS(3)})
                        {
                            const bool n = Clay_Hovered();
                            sndClick(n, inp.lmbPressed);
                            ui.tooltip(inp, n, tx(Txt::TipLookUpGo), fs(11));
                            if (n && inp.lmbPressed && textEdit_.id == fieldId.id)
                                textEditCommit(); // read above next frame, like Enter
                            CLAY(CLAY_ID("SBLookupGoIcon"), {.layout = {.sizing = {CLAY_SIZING_FIXED(gsz - 6.0f), CLAY_SIZING_FIXED(gsz - 6.0f)}},
                                                             .image = {.imageData = (void *)(intptr_t)(kIconAngleRight + 1)}}) {}
                        }
                    }
                    if (lookupNotFoundT_ > 0.0f)
                    {
                        const char *nf = tx(Txt::LblLookUpNotFound);
                        CLAY_TEXT((Clay_String{false, (int32_t)strlen(nf), nf}),
                                  CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                    // A click on the panel's own padding is not "elsewhere": only outside it drops the edit.
                    if (textEdit_.id == fieldId.id && Clay_Hovered())
                        textEdit_.hovered = true;
                }
            }
        }
        CLAY(CLAY_ID("SBDivLookup"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                      .backgroundColor = Pal::divider}) {}

        // ── Lat display (scroll to adjust) ────────────────────────────────
        CLAY(CLAY_ID("SBLatDisplay"), {.layout = {
                                           .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                           .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
        {
            bool n = Clay_Hovered();
            if (n && inp.scrollY != 0.0f && !textEditing())
                setLat(obsLatDeg + inp.scrollY * 5.0f * scrollMult);
            char edit[32];
            snprintf(edit, sizeof(edit), "%.4f", obsLatDeg);
            std::string typed;
            if (inlineTextField(inp, ui, CLAY_ID("SBLatField"), latBuf, edit, typed, (float)fs(12) * 4.6f, 12, Pal::volValue, geoTip) &&
                !setLatLonFromText(typed, true))
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastLatitudeNotUnderstood), typed.c_str());
                screenshotToastTimer = 3.0f;
                screenshotToastWarn = true;
            }
        }

        CLAY(CLAY_ID("SBDiv2"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                 .backgroundColor = Pal::divider}) {}

        // ── Lon display (scroll to adjust) ────────────────────────────────
        CLAY(CLAY_ID("SBLonDisplay"), {.layout = {
                                           .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                           .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
        {
            bool n = Clay_Hovered();
            if (n && inp.scrollY != 0.0f && !textEditing())
                adjustLon(inp.scrollY * 5.0f * scrollMult);
            char edit[32];
            snprintf(edit, sizeof(edit), "%.4f", obsLonDeg);
            std::string typed;
            if (inlineTextField(inp, ui, CLAY_ID("SBLonField"), lonBuf, edit, typed, (float)fs(12) * 4.6f, 12, Pal::volValue, geoTip) &&
                !setLatLonFromText(typed, false))
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastLongitudeNotUnderstood), typed.c_str());
                screenshotToastTimer = 3.0f;
                screenshotToastWarn = true;
            }
        }

        CLAY(CLAY_ID("SBDiv3"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                 .backgroundColor = Pal::divider}) {}

        // ── Altitude display (scroll to adjust) + MSL/AGL toggle ──────────
        CLAY(CLAY_ID("SBAltDisplay"), {.layout = {
                                           .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                           .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
        {
            bool n = Clay_Hovered();
            if (n && inp.scrollY != 0.0f && !textEditing())
            {
                float step = std::max(10.0f, obsHeightOffset * 0.05f) * scrollMult;
                obsHeightOffset = std::clamp(obsHeightOffset + inp.scrollY * step, 0.0f, kMaxObsHeightM);
            }
            char edit[32];
            snprintf(edit, sizeof(edit), "%.3f", altMetersShown / (unitSystem == UnitSystem::Imperial ? 1609.344f : 1000.0f));
            std::string typed;
            if (inlineTextField(inp, ui, CLAY_ID("SBAltField"), altBuf, edit, typed, (float)fs(12) * 5.6f, 12, Pal::volValue, geoTip) &&
                !setAltitudeFromText(typed))
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastAltitudeNotUnderstood), typed.c_str());
                screenshotToastTimer = 3.0f;
                screenshotToastWarn = true;
            }
        }
        // ── Movement and View (2026-10-29): where the MSL / AGL toggle was. Each opens a small popup (buildHudPopup:
        // pin it to keep it); the altitude gauge moved into the Movement popup. ──
        auto hudBtn = [&](Clay_ElementId id, Clay_ElementId iconId, int icon, bool &hov, HudPopup &hp, const char *tip)
        {
            const Clay_Color bg = hp.open ? Pal::btnAccent : (hov ? Pal::btnHover : Pal::panelBgFade);
            const float sz = (float)kGearSz;
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                      .backgroundColor = bg,
                      .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                const bool n = Clay_Hovered();
                sndRollover(n, hov);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                {
                    hp.open = !hp.open;
                    HudPopup &other = (&hp == &hudMove) ? hudView : hudMove;
                    if (hp.open && !other.pinned)
                        other.open = false; // one unpinned popup at a time (they share the spot over the buttons)
                }
                hov = n;
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(iconId, {.layout = {.sizing = {CLAY_SIZING_FIXED(18), CLAY_SIZING_FIXED(18)}},
                              .image = {.imageData = (void *)(intptr_t)(icon + 1)}}) {}
            }
        };
        hudBtn(CLAY_ID("HudMoveBtn"), CLAY_ID("HudMoveIcon"), kIconMovement, hovHudMoveBtn, hudMove, tx(Txt::TipMovementPanel));
        hudBtn(CLAY_ID("HudViewBtn"), CLAY_ID("HudViewIcon"), kIconViewPanel, hovHudViewBtn, hudView, tx(Txt::TipViewPanel));

        if (!hudCompact_) // (no `return`/`break` in a CLAY block: a plain if)
        {
            CLAY(CLAY_ID("SBDiv4"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                     .backgroundColor = Pal::divider}) {}

            // ── FPS ───────────────────────────────────────────────────────────
            CLAY(CLAY_ID("SBFps"), {.layout = {
                                        .sizing = {CLAY_SIZING_FIXED(50), CLAY_SIZING_FIT(0)},
                                        .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
            {
                CLAY_TEXT(fpsStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12)}));
            }

            CLAY(CLAY_ID("SBDivVersion"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                           .backgroundColor = Pal::divider}) {}

            // ── Version ───────────────────────────────────────────────────────
            // Built from APP_VERSION (CMake → version.h) so it can't drift from the VERSION file.
            static char versionBuf[48] = {};
            if (!versionBuf[0])
                snprintf(versionBuf, sizeof(versionBuf), tx(Txt::FmtSatLightSimV), APP_VERSION);
            Clay_String versionStr{false, (int32_t)strlen(versionBuf), versionBuf};
            CLAY(CLAY_ID("SBVersion"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}}})
            {
                CLAY_TEXT(versionStr,
                          CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(11)}));
            }
        }

        CLAY(CLAY_ID("SBDiv5"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_FIXED(20)}},
                                 .backgroundColor = Pal::divider}) {}

        // ── Menus: Missions, Bookmarks, Cinematics, Issue reports, Settings (2026-10-03; order 2026-10-21) ─────
        // The left panel is the clock and the picture buttons; the windows open from here. Each button is lit
        // (accent) while its window is open, the Cinematics one amber while a cinematic plays or exports.
        auto menuBtn = [&](Clay_ElementId id, Clay_ElementId iconId, int icon, bool &hov, Clay_Color onBg, bool on,
                           const char *tip, bool &toggled, bool dim = false)
        {
            toggled = false;
            const Clay_Color bg = on ? onBg : (hov ? Pal::btnHover : (dim ? Pal::btnDisabled : Pal::panelBgFade));
            const float sz = (float)kGearSz;
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                      .backgroundColor = bg,
                      .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hov);
                sndClick(n, inp.lmbPressed);
                toggled = n && inp.lmbPressed;
                hov = n;
                ui.tooltip(inp, n, tip, fs(11));
                CLAY(iconId, {.layout = {.sizing = {CLAY_SIZING_FIXED(18), CLAY_SIZING_FIXED(18)}},
                              .image = {.imageData = (void *)(intptr_t)(icon + 1)}}) {}
            }
        };
        bool toggled = false;
        menuBtn(CLAY_ID("TimeMissionsBtn"), CLAY_ID("TimeMissionsIcon"), kIconMissions, hovTimeMissions, Pal::btnAccent,
                msChrome.open, "Missions", toggled);
        if (toggled)
        {
            msChrome.open = !msChrome.open;
            if (msChrome.open)
                msNextWall = msPinWall = -1e300;
        }
        menuBtn(CLAY_ID("TimeWeatherBtn"), CLAY_ID("TimeWeatherIcon"), kIconWeather, hovTimeWeather, Pal::btnAccent,
                wxChrome.open, weatherUnavailable() ? tx(Txt::TipWeatherOff) : tx(Txt::TabWeather), toggled,
                weatherUnavailable());
        if (toggled)
        {
            wxChrome.open = !wxChrome.open;
            if (wxChrome.open)
                wxRowsWall = -1e300;
        }
        menuBtn(CLAY_ID("TimeSkyBtn"), CLAY_ID("TimeSkyIcon"), kIconSkyEvents, hovTimeSky, Pal::btnAccent, skChrome.open,
                "Sky events", toggled);
        if (toggled)
        {
            skChrome.open = !skChrome.open;
            if (skChrome.open)
                skUpcomingWall = -1e300;
        }
        menuBtn(CLAY_ID("TimeSatStatsBtn"), CLAY_ID("TimeSatStatsIcon"), kIconSatStats, hovTimeSatStats, Pal::btnAccent,
                satStatsChrome.open, "Satellite light statistics", toggled);
        if (toggled)
        {
            satStatsChrome.open = !satStatsChrome.open;
            if (satStatsChrome.open)
                satStatsWant(4);
        }
        menuBtn(CLAY_ID("TimeBookmarkBtn"), CLAY_ID("TimeBookmarkIcon"), kIconBookmark, hovTimeBookmark, Pal::btnAccent,
                bmChrome.open, "Bookmarks", toggled);
        if (toggled)
            bmChrome.open = !bmChrome.open;
        menuBtn(CLAY_ID("TimeCineBtn"), CLAY_ID("TimeCineIcon"), kIconFilm, hovTimeCine,
                cineActive() ? Pal::pauseActive : Pal::btnAccent, cineActive() || cineChrome.open, "Cinematics", toggled);
        if (toggled)
        {
            cineChrome.open = !cineChrome.open;
            if (cineChrome.open)
                cineRefreshFiles();
        }
        // Issue reports sit immediately left of Settings (2026-10-21, the user).
        menuBtn(CLAY_ID("TimeReportBtn"), CLAY_ID("TimeReportIcon"), kIconReport, hovTimeReport, Pal::btnAccent, rpChrome.open,
                "Issue reports", toggled);
        if (toggled)
        {
            rpChrome.open = !rpChrome.open;
            reportsDirty_ = true;
        }
        menuBtn(CLAY_ID("SettingsBtn"), CLAY_ID("SettingsIcon"), kIconSettings, hovSettings, Pal::btnAccent,
                settingsChrome.open, "Settings", toggled);
        if (toggled)
            settingsChrome.open = !settingsChrome.open;
    }
}

// ─── buildSelectedSatPanel ──────────────────────────────────────────────────
// Floating info panel for the satellite OR planet currently selected via left-click (see the
// click handling in buildUI above, and SatelliteSim::pickSatelliteAt/pickPlanetAt +
// formatSelectedSatInfo/formatSelectedPlanetInfo — mutually exclusive, selecting one clears the
// other). Tracks the selection's live screen position every frame by reprojecting its ENU
// direction: for a satellite that's lastPickedSkyDir, the GPU-computed direction mirrored back
// each frame via the tiny copy in recordCompute (one-frame-stale by design, same idiom as
// peakMagnitude, settles within ~2 frames of a fresh click); for a planet it's read straight out
// of planetBuf's own host-mapped memory (no GPU round-trip needed — see pickPlanetAt's comment),
// so it's never stale. When the selection is currently off-screen or below the horizon, the
// floating panel is skipped in favor of a small fixed corner chip, so it isn't silently lost.
//
// TREATMENT (2026-09-24): the panel carries name + type + the magnitude readout and one row of
// icon buttons. The orbital elements it used to list (altitude, inclination, RAAN, period, the
// flare-mitigation power) and the range/phase line live in the 3D view window now — ten text rows
// under the satellite covered the sky it is trying to show. The last line, the GPU-vs-CPU parity
// Δmag, stays: it compares this dispatch's own numbers against the CPU evaluator, which is the one
// thing the view window (a CPU-only evaluator) has no counterpart for.
// Registers an element's mouse-capture rect from its bounds in the last layout, falling back to
// the given estimate on its first frame. Estimates alone let clicks on a panel's lower rows (the
// Trace button) fall through to satellite picking, which deselected before the button could run.
static void captureLaidOut(UIRenderer &ui, Clay_ElementId id, float x, float y, float w, float h)
{
    const Clay_ElementData d = Clay_GetElementData(id);
    if (d.found)
        ui.addMouseCaptureRect(d.boundingBox.x, d.boundingBox.y, d.boundingBox.width, d.boundingBox.height);
    else
        ui.addMouseCaptureRect(x, y, w, h);
}

void SatelliteSim::buildSelectedSatPanel(const UIInput &inp, UIRenderer &ui)
{
    padHintBuf[0] = '\0';
    // A press from the pad lands on this frame's buttons only (a selection gone meanwhile drops it).
    padActivateNow = padActivatePending;
    padActivatePending = false;
    fpsPadPressNow_ = fpsPadPressPending_; // (the pad's select on the popup button under the FPS centre)
    fpsPadPressPending_ = false;
    if (selectedSatIndex != padFocusSat)
    {
        padFocusSat = selectedSatIndex;
        padFocus = 0;
        padFocusStep(0); // onto the first button this satellite has
    }
    // A star (SatelliteSimStars.cpp) gives way to any other selection, however that was made.
    if (selectedStarIndex >= 0 && (selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0))
        selectedStarIndex = -1;
    // So does a Moon-base glint (SatelliteSimMoonBases.cpp, 2026-10-28).
    if (selectedMoonBase >= 0 && (selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 || selectedStarIndex >= 0))
        selectedMoonBase = -1;
    // And the Moon itself (SatelliteSimMoonBases.cpp, 2026-12-15), to any of them, a base's glint on it included.
    if (selectedMoon && (selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 || selectedStarIndex >= 0 ||
                         selectedMoonBase >= 0))
        selectedMoon = false;
    const bool isComet = selectedSatIndex < 0 && selectedPlanetIndex < 0 && selectedCometIndex >= 0;
    const bool isStar = selectedSatIndex < 0 && selectedPlanetIndex < 0 && !isComet && selectedStarIndex >= 0;
    const bool isMoonBase = selectedSatIndex < 0 && selectedPlanetIndex < 0 && !isComet && !isStar && selectedMoonBase >= 0;
    const bool isMoon = selectedSatIndex < 0 && selectedPlanetIndex < 0 && !isComet && !isStar && !isMoonBase && selectedMoon;
    if (selectedSatIndex < 0 && selectedPlanetIndex < 0 && !isComet && !isStar && !isMoonBase && !isMoon)
        return;

    bool isPlanet = selectedPlanetIndex >= 0 || isComet || isStar || isMoonBase || isMoon; // a comet's / star's / base's / the Moon's panel is a planet's (a readout)
    glm::vec3 pickSkyDir;
    float pickFlare;
    const char (*infoLines)[kSelInfoLineLen];
    if (isComet)
    {
        pickSkyDir = glm::vec3(0, 0, 1);
        pickFlare = 0.0f;
        for (const CometNow &cn : cometNow_)
            if (cn.idx == selectedCometIndex)
            {
                pickSkyDir = cn.headEnuDrawn;
                pickFlare = 1.0f;
            }
        infoLines = cometInfoLine;
    }
    else if (isStar)
    {
        pickSkyDir = glm::vec3(0.0f, 0.0f, 1.0f);
        pickFlare = 0.0f;
        starEnuNow(selectedStarIndex, pickSkyDir, &pickFlare);
        infoLines = starInfoLine;
    }
    else if (isMoonBase)
    {
        pickSkyDir = glm::vec3(0.0f, 0.0f, 1.0f);
        pickFlare = moonBaseDrawnEnu(selectedMoonBase, pickSkyDir) && moonDirENU.z > -0.3f ? 1.0f : 0.0f;
        infoLines = moonBaseInfoLine;
    }
    else if (isMoon)
    {
        pickSkyDir = glm::vec3(0.0f, 0.0f, 1.0f);
        pickFlare = moonDrawnEnu(pickSkyDir) ? 1.0f : 0.0f;
        infoLines = moonInfoLine;
    }
    else if (isPlanet)
    {
        const GpuSatVisible *entries = static_cast<const GpuSatVisible *>(planetMapped);
        pickSkyDir = entries[selectedPlanetIndex].skyDir;
        pickFlare = entries[selectedPlanetIndex].flareIntensity;
        infoLines = planetInfoLine;
    }
    else
    {
        // Phase 4c: from the CPU orbit (updateSelectedSkyDir), not the GPU sprite record, which is
        // empty whenever the satellite draws no sprite — in Earth's shadow, or handed over to its mesh.
        pickSkyDir = selSkyDirCpu;
        pickFlare = selAboveEarth ? 1.0f : 0.0f;
        infoLines = selInfoLine;
    }

    float sx = 0.0f, sy = 0.0f;
    bool onScreen = pickFlare > 0.0f &&
                    projectSkyDirToScreen(pickSkyDir, inp.screenW, inp.screenH, sx, sy);

    if (phone::active())
        phoneSelection(infoLines, !isPlanet, !isPlanet || isMoonBase || isMoon, onScreen);

    const float kMargin = 12.0f;
    if (!onScreen)
    {
        if (phone::active())
            return;
        // The name up to its first comma: a rocket's or a train member's full label runs under the follow bar.
        // (2026-10-21 QA) A spacecraft's label carries its phase after ": " ("Progress MS at International Space
        // Station: undocked: backing out"): cut there too, and sit below the follow bar while following (the two
        // drew over each other at the top-left).
        static char chipBuf[kSelInfoLineLen + 32];
        const int nameLen = labelNameLen(infoLines[0]);
        snprintf(chipBuf, sizeof(chipBuf), tx(Txt::FmtSelectedOutOfView), nameLen, infoLines[0]);
        const float chipY = kMargin + (followActive ? (float)fs(11) + 30.0f : 0.0f);
        Clay_String chipStr{false, (int32_t)strlen(chipBuf), chipBuf};
        CLAY(CLAY_ID("SelSatChip"), {.layout = {
                                         .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                         .padding = {10, 10, 6, 6},
                                         .childGap = 10,
                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                     .backgroundColor = Pal::panelBgFade,
                                     .cornerRadius = CLAY_CORNER_RADIUS(Style::panelCornerRadius),
                                     .floating = {.offset = {kMargin, chipY}, .zIndex = 6, .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
        {
            CLAY_TEXT(chipStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12)}));
            if (!isPlanet)
            {
                buildInfoButton(inp, ui, 0);
                buildFollowButton(inp, ui, 0);
                buildTraceButton(inp, ui, 0);
                buildTrackButton(inp, ui, 0);
            }
            else if (isMoonBase || isMoon)
                buildTrackButton(inp, ui, 0);
        }
        captureLaidOut(ui, CLAY_ID("SelSatChip"), kMargin, chipY, 360.0f, 34.0f);
        return;
    }

    // ── Target reticule: 4 fixed-size corner brackets around the satellite ────────────────
    // Purely decorative (no capture rect) — Clay's default per-floating-element pointer capture
    // doesn't feed our own manual mouseOverUI() hit-testing (see CLAUDE.md's Manual Hit-Testing
    // note), so this can't accidentally swallow clicks meant for scene interaction.
    //
    // While the Track lock is on, the brackets close in and four cardinal ticks are added below: the
    // satellite is pinned to the middle of the view then, so the mark reads as a lock-on sight rather
    // than a selection box that could be anywhere on screen. Same amber either way.
    const bool tracked = trackActive;
    const float kBoxSize = 6.0f;
    const float kBorderW = 2.0f;
    float kRadius = tracked ? 7.0f : 10.0f;
    if (isPlanet && selectedPlanetIndex >= 0 && selectedPlanetIndex < kPlanetCount)   // (>= 0: a star / comet / base read planetView[-1])   // a resolved disc: the brackets round the disc (and rings)
        kRadius = std::max(kRadius, planetView[selectedPlanetIndex].discPx * (selectedPlanetIndex == kSaturn ? 2.3f : 1.0f) + 4.0f);
    if (isMoon) // the Moon's disc (x "Moon size"): the brackets round it
        kRadius = std::max(kRadius, moonDiscPx(inp.screenH) + 4.0f);
    struct ReticuleCorner
    {
        float ox, oy; // top-left offset of this corner's box, relative to (sx, sy)
        Clay_BorderWidth border;
    };
    const ReticuleCorner corners[4] = {
        {-kRadius, -kRadius, {(uint16_t)kBorderW, 0, (uint16_t)kBorderW, 0, 0}},                     // TL
        {kRadius - kBoxSize, -kRadius, {0, (uint16_t)kBorderW, (uint16_t)kBorderW, 0, 0}},           // TR
        {-kRadius, kRadius - kBoxSize, {(uint16_t)kBorderW, 0, 0, (uint16_t)kBorderW, 0}},           // BL
        {kRadius - kBoxSize, kRadius - kBoxSize, {0, (uint16_t)kBorderW, 0, (uint16_t)kBorderW, 0}}, // BR
    };
    for (int i = 0; i < 4; ++i)
    {
        const ReticuleCorner &c = corners[i];
        CLAY(CLAY_IDI("SelReticuleCorner", i), {.layout = {.sizing = {CLAY_SIZING_FIXED(kBoxSize), CLAY_SIZING_FIXED(kBoxSize)}},
                                                .floating = {.offset = {sx + c.ox, sy + c.oy}, .zIndex = 4, .attachTo = CLAY_ATTACH_TO_ROOT},
                                                .border = {.color = Pal::reticule, .width = c.border}}) {}
    }

    if (tracked)
    {
        // The lock-on part of the mark: four fixed-size bars on the cardinal axes, outside the
        // brackets' radius (7 px) with a 3 px gap left at the centre, so the satellite's own pixels —
        // which is what the player is watching — stay readable.
        const float kTickLen = 7.0f, kTickW = 2.0f, kTickGap = 3.0f;
        struct ReticuleTick
        {
            float ox, oy; // top-left offset of this bar, relative to (sx, sy)
        };
        const ReticuleTick ticks[4] = {
            {-kTickW * 0.5f, -kTickGap - kTickLen}, // top
            {-kTickW * 0.5f, kTickGap},             // bottom
            {-kTickGap - kTickLen, -kTickW * 0.5f}, // left
            {kTickGap, -kTickW * 0.5f},             // right
        };
        for (int i = 0; i < 4; ++i)
        {
            const bool vertical = i < 2;
            CLAY(CLAY_IDI("SelReticuleTick", i),
                 {.layout = {.sizing = {CLAY_SIZING_FIXED(vertical ? kTickW : kTickLen),
                                        CLAY_SIZING_FIXED(vertical ? kTickLen : kTickW)}},
                  .backgroundColor = Pal::reticule,
                  .floating = {.offset = {sx + ticks[i].ox, sy + ticks[i].oy}, .zIndex = 4, .attachTo = CLAY_ATTACH_TO_ROOT}}) {}
        }
    }

    if (phone::active())
        return; // (the sheet says the rest)
    float kOffsetX = 18.0f, kOffsetY = -8.0f; // nudge off the point itself
    float panelX = sx + kOffsetX, panelY = sy + kOffsetY;
    if (isMoon)
    {
        // Beside the disc rather than on it (a telescope's field fills the screen with it), kept on screen.
        kOffsetX = std::max(kOffsetX, kRadius + 8.0f);
        panelX = std::clamp(sx + kOffsetX, kMargin, std::max(kMargin, inp.screenW - 300.0f));
        panelY = std::clamp(sy + kOffsetY, kMargin, std::max(kMargin, inp.screenH - 160.0f));
    }
    CLAY(CLAY_ID("SelSatPanel"), uiHudPanel({.offset = {panelX, panelY}, .zIndex = 6, .attachTo = CLAY_ATTACH_TO_ROOT}))
    {
        Clay_String headStr{false, (int32_t)strlen(infoLines[0]), infoLines[0]};
        CLAY_TEXT(headStr, CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(13)}));
        if (isPlanet)
        {
            // A planet has no 3D model window to move the rest of its readout into, so it keeps the
            // whole block (type / magnitude / distance / phase / sun distance).
            for (int i = 1; i < kSelInfoLines; ++i)
            {
                if (infoLines[i][0] == '\0')
                    continue;
                Clay_String lineStr{false, (int32_t)strlen(infoLines[i]), infoLines[i]};
                CLAY_TEXT(lineStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12)}));
            }
            if (isMoonBase || isMoon) // a base's glint / the Moon can be tracked (the camera follows it across the sky)
                CLAY(CLAY_ID("SelSatButtons"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                           .childGap = 6,
                                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    buildTrackButton(inp, ui, 1);
                }
        }
        else
        {
            // A satellite shows its type here and moves the orbit lines (altitude / inclination /
            // RAAN / period / power) to the info window, which describes whatever it is showing.
            if (infoLines[1][0])
            {
                Clay_String lineStr{false, (int32_t)strlen(infoLines[1]), infoLines[1]};
                CLAY_TEXT(lineStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12)}));
            }
            // Its cluster under the Sun's Fury: how many still work, and whether it still flies with them.
            for (int li = 0; li < 2; ++li)
                if (selClusterLine[li][0])
                {
                    Clay_String lineStr{false, (int32_t)strlen(selClusterLine[li]), selClusterLine[li]};
                    CLAY_TEXT(lineStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
            // Magnitude only. The range/phase line moved to the info window's OBSERVER box, and the
            // GPU-parity Δmag readout was dropped entirely (2026-09-24) — it was a development
            // instrument in a panel the player reads, and the check still logs a mismatch.
            for (int li = 0; li < kSelPhotLines; ++li)
                if (selPhotLine[li][0])
                {
                    Clay_String lineStr{false, (int32_t)strlen(selPhotLine[li]), selPhotLine[li]};
                    CLAY_TEXT(lineStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
            CLAY(CLAY_ID("SelSatButtons"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                       .childGap = 6,
                                                       .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                       .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                buildInfoButton(inp, ui, 1);
                buildFollowButton(inp, ui, 1);
                buildTraceButton(inp, ui, 1);
                buildTrackButton(inp, ui, 1);
            }
            if (padHintBuf[0])
                CLAY_TEXT((Clay_String{false, (int32_t)strlen(padHintBuf), padHintBuf}),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    }
    // Panel size isn't known until Clay lays it out this frame — this is a rough estimate for
    // capture purposes only, same approximation the corner HUD panels' capture rects already use.
    captureLaidOut(ui, CLAY_ID("SelSatPanel"), panelX, panelY, 240.0f, 110.0f);
    fpsSelDrawn_ |= kFpsSelPanelBit; // (FPS mode: the centre is this popup's pointer)
}

// ─── buildTraceWindow (benchmarking M9) ──────────────────────────────────────
// The selected satellite's magnitude over its pass (computeSelectedTrace): apparent magnitude after
// extinction (solid), above the atmosphere (faint), phase angle on the second axis (orange), and a
// marker at the current sim time. Retrace re-runs it for the current selection and time; Export
// writes the CSV that SatModelTool --replay-trace checks.
//
// PLACEMENT (2026-09-24): default 520x380, pinned to the bottom-left just above the time controls
// panel, so it coexists with the 3D view window in the top-right corner instead of covering the sky
// between them (it used to open centered, 680x440, over the middle of the screen). Its labels are
// sized for that narrower width — the legend and the "Now …" readout wrap in two otherwise.
void SatelliteSim::buildTraceWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!traceChrome.open)
        return;
    if (traceChrome.w <= 0.0f)
    {
        // 540 x 400, shrunk on a small window so the default leaves the middle of the sky alone.
        traceChrome.w = std::min(540.0f, std::max(420.0f, inp.screenW * 0.35f));
        traceChrome.h = std::min(400.0f, std::max(320.0f, inp.screenH * 0.50f));
    }
    // Live mode: retrace at up to kTraceLiveHz, only when the result would change.
    if (traceLive && std::chrono::steady_clock::now() - traceLastRetrace >= std::chrono::duration<double>(1.0 / kTraceLiveHz) &&
        traceStale())
        computeSelectedTrace();

    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const bool nowIn = traceValid && tNow >= traceT0 && tNow <= traceT1 && traceT1 > traceT0;
    bool observerMoved = false;

    for (auto &b : traceTileBuf)
        snprintf(b, sizeof(b), "-");
    if (traceValid)
    {
        if (std::isfinite(tracePeakMag))
        {
            snprintf(traceTileBuf[0], sizeof(traceTileBuf[0]), "%.2f", tracePeakMag);
            formatSimClock(tracePeakT, traceTileBuf[1], sizeof(traceTileBuf[1]), false);
        }
        else
            snprintf(traceTileBuf[0], sizeof(traceTileBuf[0]), "Dark");
        snprintf(traceTileBuf[2], sizeof(traceTileBuf[2]), "%dm %02ds", tracePassS / 60, tracePassS % 60);
        snprintf(traceTileBuf[3], sizeof(traceTileBuf[3]), tx(Txt::FmtDeg), traceMaxEl);
    }
    if (traceValid && traceSetup.satelliteIndex >= 0 && traceSetup.satelliteIndex < (int)satOrbits.size())
    {
        const uint32_t ti = satOrbits[traceSetup.satelliteIndex].typeIdx;
        const SatelliteType &type = satTypes[ti];
        const SatTraceRow r = evalSatTraceRow(traceSetup, type.groups, type.lobes, &type.occlusion, tNow);
        formatSimClock(tNow, traceTileBuf[4], sizeof(traceTileBuf[4]), false);
        snprintf(traceTileBuf[6], sizeof(traceTileBuf[6]), tx(Txt::FmtDeg), r.elevationDeg);
        snprintf(traceTileBuf[7], sizeof(traceTileBuf[7]), tx(Txt::FmtDeg), r.phaseDeg);
        if (r.elevationDeg <= 0.0)
            snprintf(traceTileBuf[5], sizeof(traceTileBuf[5]), "Below");
        else if (!std::isfinite(r.magApparent))
            snprintf(traceTileBuf[5], sizeof(traceTileBuf[5]), "Dark");
        else
            snprintf(traceTileBuf[5], sizeof(traceTileBuf[5]), "%.2f", r.magApparent);
        const float obsRadius = obsEyeRadiusM();
        observerMoved = glm::length(glm::dvec3(obsDir) - traceSetup.obsDirEcef) > 1e-7 ||
                        std::abs((double)obsRadius - traceSetup.obsRadiusM) > 1.0;
    }

    static char titleBuf[128];
    snprintf(titleBuf, sizeof(titleBuf), tx(Txt::FmtTrace), traceTitle);
    auto text = [&](const char *s, Clay_Color c, float size)
    {
        Clay_String str{false, (int32_t)strlen(s), s};
        CLAY_TEXT(str, CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    };

    const Clay_Color kMagCol   = {140, 204, 255, 255};
    const Clay_Color kPhaseCol = {255, 173, 77, 230};
    static char retraceTip[96];
    snprintf(retraceTip, sizeof(retraceTip), tx(Txt::FmtTraceTheSelectionsPassFromNow), traceRetraceMs);
    const char *status = traceStatus[0] ? traceStatus : (observerMoved && !traceLive ? "Observer moved: Retrace to update" : nullptr);

    // Prepare plot series, ref lines, and translucent corner actions before layout.
    bool doRetrace = false, doToggleLive = false, doExport = false;
    PlotCornerAction actions[3] = {
        {"Live",    tx(Txt::TipRetraceUpTo10TimesA),      tx(Txt::OptLive), -1,            traceLive, true,       false},
        {"Retrace", retraceTip,                           nullptr,          kUiIconRetrace, false,    true,       false},
        {"Export",  tx(Txt::TipWriteThisTraceAsCsvReplay), nullptr,         kUiIconExport,  false,    traceValid, false},
    };

    tracePlotState_.series.clear();
    tracePlotState_.bands.clear();
    tracePlotState_.refLines.clear();
    if (traceValid && traceRawT_.size() >= 2)
    {
        UIPlotSeriesV2 sApp{};
        sApp.x = traceRawT_.data();
        sApp.y = traceRawMag_.data();
        sApp.count = (int)traceRawT_.size();
        sApp.name = "Apparent";
        sApp.color = {0.55f, 0.80f, 1.00f, 1.00f};
        sApp.thickness = 2.0f;
        sApp.fillAlpha = 0.16f;
        sApp.yAxis = 0;

        UIPlotSeriesV2 sAbove{};
        sAbove.x = traceRawT_.data();
        sAbove.y = traceRawMagAbove_.data();
        sAbove.count = (int)traceRawT_.size();
        sAbove.name = "Above air";
        sAbove.color = {0.55f, 0.80f, 1.00f, 0.55f};
        sAbove.thickness = 1.4f;
        sAbove.dashPeriodPx = 7.0f;
        sAbove.dashDuty = 0.55f;
        sAbove.yAxis = 0;

        UIPlotSeriesV2 sPhase{};
        sPhase.x = traceRawT_.data();
        sPhase.y = traceRawPhase_.data();
        sPhase.count = (int)traceRawT_.size();
        sPhase.name = "Phase";
        sPhase.unit = "d";
        sPhase.color = {1.00f, 0.68f, 0.30f, 0.85f};
        sPhase.thickness = 1.55f;
        sPhase.yAxis = 1;

        tracePlotState_.series.push_back(sApp);
        tracePlotState_.series.push_back(sAbove);
        tracePlotState_.series.push_back(sPhase);

        if (nowIn)
        {
            UIPlotRefLine nowRl{};
            nowRl.pos = tNow;
            nowRl.color = {0.95f, 0.96f, 1.00f, 0.60f};
            nowRl.thickness = 1.25f;
            nowRl.dashPeriodPx = 5.0f;
            nowRl.label = "Now";
            tracePlotState_.refLines.push_back(nowRl);
        }
    }

    PlotWidgetConfig pcfg{};
    pcfg.idKey = "TracePlotV2";
    pcfg.zIndex = 10;
    pcfg.fontSize = (float)fs(10);
    pcfg.padL = std::max(34.0f, (float)fs(10) * 3.4f);
    pcfg.padR = std::max(34.0f, (float)fs(10) * 3.4f);
    pcfg.padT = std::max(14.0f, (float)fs(10) * 1.45f);
    pcfg.padB = std::max(20.0f, (float)fs(10) * 2.1f);
    pcfg.fitXMin = traceValid ? traceT0 : 0.0;
    pcfg.fitXMax = traceValid ? traceT1 : 1.0;
    pcfg.fitY0Min = (double)traceMagBright;
    pcfg.fitY0Max = (double)traceMagFaint;
    pcfg.fitY1Min = 0.0;
    pcfg.fitY1Max = 180.0;
    pcfg.domainSignature = tracePlotSig_;
    pcfg.xFmt = UIPlotTickFmt::UtcTime;
    pcfg.y0Fmt = UIPlotTickFmt::Mag;
    pcfg.y0Inverted = true; // brighter magnitude at top
    pcfg.y0Title = "mag";
    pcfg.y0TitleColor = {0.55f, 0.80f, 1.00f, 0.85f};
    pcfg.y1Enabled = true;
    pcfg.y1Fmt = UIPlotTickFmt::Deg;
    pcfg.y1Title = "phase";
    pcfg.y1TitleColor = {1.00f, 0.68f, 0.30f, 0.88f};
    pcfg.allowZoomX = traceValid;
    pcfg.allowZoomY = traceValid;
    pcfg.showZoomControls = traceValid;
    pcfg.showLegend = traceValid;
    pcfg.emptyMessage = traceValid ? nullptr : "Select a satellite and click Retrace";
    pcfg.icons = plotWidgetIcons();
    pcfg.cornerActions = actions;
    pcfg.cornerActionCount = 3;
    pcfg.onButtonInteract = [this](bool h, bool pressed) { sndClick(h, pressed); };
    pcfg.customReadout = [this](double hx, PlotViewState &st) {
        char clk[32];
        formatSimClock(hx, clk, sizeof(clk), false);
        std::snprintf(st.hoverHeaderBuf, sizeof(st.hoverHeaderBuf), "%s UTC", clk);
        if (traceRows.empty()) return;
        // Binary search nearest row for exact apparent mag, above air, elevation & phase.
        auto it = std::lower_bound(traceRows.begin(), traceRows.end(), hx,
                                   [](const SatTraceRow &a, double t) { return a.tJ2000 < t; });
        size_t idx = (it == traceRows.end()) ? (traceRows.size() - 1)
                                             : (size_t)(it - traceRows.begin());
        if (idx > 0 && std::abs(traceRows[idx - 1].tJ2000 - hx) < std::abs(traceRows[idx].tJ2000 - hx))
            --idx;
        const SatTraceRow &r = traceRows[idx];
        int k = 0;
        if (std::isfinite(r.magApparent))
            std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), "%.2f", r.magApparent);
        else
            std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), r.elevationDeg <= 0.0 ? "Below" : "Dark");
        st.readouts.push_back({"Apparent", st.readoutValBuf[k], {0.55f, 0.80f, 1.00f, 1.00f}, true});
        ++k;

        if (std::isfinite(r.mag))
            std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), "%.2f", r.mag);
        else
            std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), "Dark");
        st.readouts.push_back({"Above air", st.readoutValBuf[k], {0.55f, 0.80f, 1.00f, 0.55f}, true});
        ++k;

        std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), "%.1fd", r.phaseDeg);
        st.readouts.push_back({"Phase", st.readoutValBuf[k], {1.00f, 0.68f, 0.30f, 0.90f}, true});
        ++k;

        std::snprintf(st.readoutValBuf[k], sizeof(st.readoutValBuf[0]), "%.1fd", r.elevationDeg);
        st.readouts.push_back({"Elev", st.readoutValBuf[k], {0.75f, 0.78f, 0.85f, 0.85f}, false});
    };

    buildResizableWindow(
        inp, ui, traceChrome, 2, titleBuf, true, hovTraceClose, 12.0f,
        inp.screenH - traceChrome.h - 88.0f, 420.0f, 320.0f, 1600.0f, 1000.0f,
        [&]()
        {
            CLAY(CLAY_ID("TraceBody"), {.layout = {
                                            .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                            .padding = {10, 10, 6, 8},
                                            .childGap = 6,
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM}})
            {
                if (status)
                    text(status, traceValid ? Pal::textWarn : Pal::listenKey, 11);

                // Single sleek borderless metric strip (replaces the 2x4 grid of 8 boxed tiles).
                UIMetricItem metrics[4] = {
                    {tx(Txt::LblPeakMag), traceTileBuf[0], std::isfinite(tracePeakMag) ? traceTileBuf[1] : nullptr,
                     nullptr, Pal::textBright, Pal::textDim, kMagCol, false, true},
                    {tx(Txt::LblPass), traceTileBuf[2], nullptr, nullptr, Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                    {tx(Txt::LblMaxElev), traceTileBuf[3], nullptr, nullptr, Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                    {tx(Txt::LblNow), traceTileBuf[5], traceValid ? uiKitStr("El %s", traceTileBuf[6]) : nullptr,
                     traceValid ? uiKitStr("Phase %s at %s", traceTileBuf[7], traceTileBuf[4]) : nullptr,
                     kMagCol, kPhaseCol, {0, 0, 0, 0}, false, true},
                };
                uiMetricStrip(inp, ui, "TraceMetrics", metrics, 4);

                // Generalized interactive dual-axis plot with translucent corner controls.
                buildPlotWidget(inp, ui, tracePlotState_, pcfg);
                doToggleLive = actions[0].clicked;
                doRetrace    = actions[1].clicked;
                doExport     = actions[2].clicked;

                if (traceExportStatus[0])
                {
                    CLAY(CLAY_ID("TraceExportStatus"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}},
                                                        .clip = {.horizontal = true}})
                    {
                        text(traceExportStatus, Pal::textOk, 10);
                    }
                }
            }
        });

    if (doToggleLive)
        traceLive = !traceLive;
    if (doRetrace)
        computeSelectedTrace();
    if (doExport)
        exportTrace();
}

// ─── Info window + the popped-out 3D view (Phase 4b; split 2026-09-24) ───────
// ONE satellite window by default. The info window leads with a compact 4:3 render of the subject —
// the view-preset chips sit over it — and scrolls through collapsible sections below: Satellite,
// Orbit and Photometry open, Observer / Camera / Render / Check collapsed (the Clouds tab's form).
// "Maximize" over the render pops the 3D view out into its own larger, resizable window; the small
// render stays live underneath it (one texture drawn twice, the small one showing a centred 4:3 crop
// of the larger target — see UIImage's u0..v1).
//
// One window with a pop-out rather than two permanent windows: both describe the same subject, so a
// second always-open window would double the chrome the player has to place and close. The pop-out is
// on demand, which is also what makes a small render worth having — the preset chips are one click at
// any size.
void SatelliteSim::updateViewerView(const UIInput &inp, UIRenderer &ui)
{
    FPROF_SCOPE("updateViewerView");
    // (the lobe explorer and the Mitigation Lab tab show the same render)
    const bool labViewer = msChrome.open && msTab == 4;
    if (!meshRendererInit || (!infoChrome.open && !viewerChrome.open && !lexChrome.open && !labViewer))
        return; // nothing visible: no target to size, no drag to read, no readouts to refresh
    // A viewer tracking a satellite follows the selection (as the magnitude trace does), when the
    // newly selected satellite has a model.
    if (selectedSatIndex >= 0 && selectedSatIndex != viewerLastSelected && selectedSatIndex != viewerSatIndex &&
        selectedSatIndex < (int)satOrbits.size() && meshRenderer.typeMesh((int)satOrbits[selectedSatIndex].typeIdx))
    {
        const SatOrbit &orb = satOrbits[selectedSatIndex];
        openModelViewer((int)orb.typeIdx, satTypes[orb.typeIdx].name.c_str(), orb.altM, selectedSatIndex, false,
                        infoChrome.open || viewerChrome.open); // (the explorer alone does not open the Info window)
    }
    viewerSyncModel(); // a stage, ship entry or fireball under the same index: its model now
    if (infoChrome.w <= 0.0f)
    {
        // Right edge: the trace window lives above the time controls in the bottom-left corner, so the
        // satellite windows anchor right. Narrow, because its body is a scrolling list of sections.
        // (2026-10-21) at most a third of a small screen, 350 at the least
        infoChrome.w = winDefault(470.0f, 0.33f, inp.screenW, 350.0f);
        // Tall by default (2026-10-19): the readouts are open sections under the render, not hidden behind headers.
        // Stops above the bottom-right HUD panel (its menu buttons).
        infoChrome.h = std::min(1000.0f, std::max(560.0f, inp.screenH - 12.0f - 130.0f)); // 560 = its min height
    }
    if (viewerChrome.w <= 0.0f)
    {
        // The pop-out: as large as the desktop allows, placed beside (left of) the info window so
        // opening it does not cover the window it came out of.
        viewerChrome.w = std::min(900.0f, std::max(480.0f, inp.screenW * 0.48f));
        viewerChrome.h = std::min(640.0f, std::max(360.0f, inp.screenH * 0.8f));
    }

    // ── The two view boxes, the ONE target, and each view's crop ──────────────────────────
    // Sizes are derived from the chrome rects rather than from last frame's layout, so the target and
    // the crops can never disagree with what gets drawn (a resize costs one frame of mismatch, the
    // same idiom the image element's own box already used). `kViewPad` is the padding the two builders
    // give their image frame — keep them in step with this.
    const float kViewPad = 10.0f;
    const bool phoneWide = phone::active() && inp.screenW > inp.screenH; // a phone on its side: the render beside the rest, full height
    const float px = UIRenderer::layoutScale();                          // framebuffer pixels per layout unit
    const float bandW = phoneWide ? (infoChrome.w - 2.0f * kViewPad - 6.0f) * 0.42f : std::max(32.0f, infoChrome.w - 2.0f * kViewPad - 2.0f);
    const float bandH = phoneWide ? std::max(32.0f, infoChrome.h - 66.0f) : bandW * 0.6f; // the mini view is 5:3 whatever the window is (4:3 until 2026-10-19: the readouts come first)
    viewerBandH = bandH;
    const float popW = std::max(32.0f, viewerChrome.w - 2.0f * kViewPad - 2.0f);
    const float popH = std::max(32.0f, viewerChrome.h - std::max(36.0f, (float)fs(16) + 16.0f) - 2.0f * kViewPad - 2.0f);
    const bool usePop = viewerChrome.open && popW * popH >= bandW * bandH; // the larger view drives it
    const uint32_t tw = (uint32_t)std::max(16.0f, (usePop ? popW : bandW) * px);
    const uint32_t th = (uint32_t)std::max(16.0f, (usePop ? popH : bandH) * px);
    const bool recreated = meshRenderer.ensureViewerTarget(*ctx_, tw, th);
    if (envProbes.ready())
    {
        if (envProbes.ensureViewerBg(*ctx_, tw, th))
            meshRenderer.setViewerBackground(envProbes.viewerBgView(), envProbes.sampler());
        viewerBgW = tw;
        viewerBgH = th;
    }
    if (viewerImageId == 0)
        viewerImageId = ui.registerImage(ctx_->device, meshRenderer.viewerView(), meshRenderer.viewerSampler());
    else if (recreated)
        ui.updateImage(ctx_->device, viewerImageId, meshRenderer.viewerView(), meshRenderer.viewerSampler());
    viewerAspect = (float)tw / (float)th;
    // Each view samples a centred sub-rect with its OWN aspect, so one render fills both shapes (4:3
    // and whatever the pop-out is) with no stretch. The view that drives the target samples all of it.
    {
        const float srcAspect = viewerAspect;
        float mU0 = 0.0f, mV0 = 0.0f, mU1 = 1.0f, mV1 = 1.0f;
        const float bandAspect = bandW / bandH; // 4:3
        if (srcAspect > bandAspect)
        {
            const float s = bandAspect / srcAspect;
            mU0 = (1.0f - s) * 0.5f;
            mU1 = 1.0f - mU0;
        }
        else if (srcAspect < bandAspect)
        {
            const float s = srcAspect / bandAspect;
            mV0 = (1.0f - s) * 0.5f;
            mV1 = 1.0f - mV0;
        }
        viewerUvMini[0] = mU0;
        viewerUvMini[1] = mV0;
        viewerUvMini[2] = mU1;
        viewerUvMini[3] = mV1;
        const float pU0 = 0.0f, pV0 = 0.0f, pU1 = 1.0f, pV1 = 1.0f;
        const float popAspect = popW / popH;
        if (!usePop && viewerChrome.open && popAspect > 0.0f)
        {
            // The mini view drove the target (a tiny pop-out): crop for it instead. Won't happen with
            // the default sizes, but the window is resizable all the way down.
            if (srcAspect > popAspect)
            {
                const float s = popAspect / srcAspect;
                viewerUvPop[0] = (1.0f - s) * 0.5f;
                viewerUvPop[2] = 1.0f - viewerUvPop[0];
            }
            else if (srcAspect < popAspect)
            {
                const float s = srcAspect / popAspect;
                viewerUvPop[1] = (1.0f - s) * 0.5f;
                viewerUvPop[3] = 1.0f - viewerUvPop[1];
            }
        }
        else
        {
            viewerUvPop[0] = pU0;
            viewerUvPop[1] = pV0;
            viewerUvPop[2] = pU1;
            viewerUvPop[3] = pV1;
        }
        viewerImageMini.imageId = viewerImageId;
        viewerImageMini.u0 = viewerUvMini[0];
        viewerImageMini.v0 = viewerUvMini[1];
        viewerImageMini.u1 = viewerUvMini[2];
        viewerImageMini.v1 = viewerUvMini[3];
        viewerImagePop.imageId = viewerImageId;
        viewerImagePop.u0 = viewerUvPop[0];
        viewerImagePop.v0 = viewerUvPop[1];
        viewerImagePop.u1 = viewerUvPop[2];
        viewerImagePop.v1 = viewerUvPop[3];

        // Exact aspect-matched crop for Missions > Mitigation Lab's fixed 3D preview box (zero stretch at any width).
        mitLabViewerImg.imageId = viewerImageId;
        mitLabViewerImg.u0 = 0.0f;
        mitLabViewerImg.v0 = 0.0f;
        mitLabViewerImg.u1 = 1.0f;
        mitLabViewerImg.v1 = 1.0f;
        const Clay_ElementData labBox = Clay_GetElementData(CLAY_ID("MitLabViewer"));
        if (labBox.found && labBox.boundingBox.width > 8.0f && labBox.boundingBox.height > 8.0f && srcAspect > 0.0f)
        {
            const float labAspect = labBox.boundingBox.width / labBox.boundingBox.height;
            if (srcAspect > labAspect)
            {
                const float s = labAspect / srcAspect;
                mitLabViewerImg.u0 = (1.0f - s) * 0.5f;
                mitLabViewerImg.u1 = 1.0f - mitLabViewerImg.u0;
            }
            else if (srcAspect < labAspect)
            {
                const float s = srcAspect / labAspect;
                mitLabViewerImg.v0 = (1.0f - s) * 0.5f;
                mitLabViewerImg.v1 = 1.0f - mitLabViewerImg.v0;
            }
        }
    }

    // ── Drag to orbit / scroll to zoom, on either view ────────────────────────────────────
    // Hit-tested against the two image elements' laid-out boxes (the PREVIOUS frame's, the established
    // idiom) and gated on the preset chips' hover flags: without that gate a click on a chip would also
    // grab the camera and orbit the model under the pointer.
    auto overBox = [&](const Clay_ElementData &d)
    {
        return d.found && inp.mouseX >= d.boundingBox.x && inp.mouseX < d.boundingBox.x + d.boundingBox.width &&
               inp.mouseY >= d.boundingBox.y && inp.mouseY < d.boundingBox.y + d.boundingBox.height;
    };
    const bool overImg = (infoChrome.open && overBox(Clay_GetElementData(CLAY_ID("ViewerImageMini")))) ||
                         (viewerChrome.open && overBox(Clay_GetElementData(CLAY_ID("ViewerImagePop")))) ||
                         (msChrome.open && msTab == 4 && overMsList(inp) && overBox(Clay_GetElementData(CLAY_ID("MitLabViewer"))));
    if (phone::active()) // (the info window's render never scrolls: any finger on it turns it; the lab's sits in a list)
    {
        if (infoChrome.open) ui.touchZone(UIRenderer::TouchZone::Press, Clay_GetElementData(CLAY_ID("ViewerImageMini")));
        if (msChrome.open && msTab == 4) ui.touchZone(UIRenderer::TouchZone::Slide, Clay_GetElementData(CLAY_ID("MitLabViewer")));
    }
    bool chipHover = false;
    for (int row = 0; row < kViewChipRows; ++row)
        for (int k = 0; k < kViewChipCount; ++k)
            chipHover = chipHover || hovViewChip[row][k];
    if (overImg && !chipHover && inp.lmbPressed && !infoChrome.dragging && !viewerChrome.dragging &&
        infoChrome.resizeEdge == kResizeNone && viewerChrome.resizeEdge == kResizeNone)
    {
        viewerDragging = true;
        viewerAim = 0; // taking the camera ends a preset (it continues from where the preset left it)
    }
    if (!inp.lmbDown)
        viewerDragging = false;
    if (viewerDragging)
    {
        viewerYawDeg -= inp.dMouseX * 0.4f;
        viewerPitchDeg = glm::clamp(viewerPitchDeg + inp.dMouseY * 0.3f, -85.0f, 85.0f);
    }
    else if (viewerSpin && viewerAim == 0 && !(labViewer && !infoChrome.open && !viewerChrome.open))
        viewerYawDeg += 8.0f * inp.dt;
    if (overImg && inp.scrollY != 0.0f && viewerDist > 0.0f)
        viewerDist *= powf(0.88f, inp.scrollY);

    // Photometric check result (recorded last frame, which has completed by now): integrate the
    // render's L·d² over each pixel's solid angle → radiant intensity toward the camera, per unit solar
    // irradiance, and compare with the lobe model's (both reduced to 1000 km).
    if (viewerCheckAwaiting && meshRenderer.checkPixels() && ctx_ && ctx_->completedFrame() >= viewerCheckFrame)
    {
        viewerCheckAwaiting = false;
        const int n = (int)SatMeshRenderer::kCheckSize;
        const double t = viewerCheckTanHalf, pix = 2.0 * t / n;
        const float *px = meshRenderer.checkPixels();
        double sum = 0.0;
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
            {
                const float v = px[(size_t)y * n + x];
                if (v <= 0.0f)
                    continue;
                const double sx = ((x + 0.5) / n * 2.0 - 1.0) * t, sy = ((y + 0.5) / n * 2.0 - 1.0) * t;
                sum += v * pix * pix / std::pow(1.0 + sx * sx + sy * sy, 1.5);
            }
        const double iRender = sum / glm::pi<double>();
        const double mR = satMagnitudeFromIntensity(iRender, 1.0e6), mM = satMagnitudeFromIntensity(viewerCheckModelI, 1.0e6);
        // Magnitudes at 1000 km, sun only, from the view's direction.
        if (std::isfinite(mR) && std::isfinite(mM))
        {
            snprintf(viewerCheckValue[0], sizeof(viewerCheckValue[0]), "%.2f", mR);
            snprintf(viewerCheckValue[1], sizeof(viewerCheckValue[1]), "%.2f", mM);
            snprintf(viewerCheckValue[2], sizeof(viewerCheckValue[2]), tx(Txt::FmtMag), mR - mM);
            snprintf(viewerCheckNote, sizeof(viewerCheckNote), tx(Txt::FmtSunOnlyPhaseDeg), viewerCheckPhaseDeg,
                     viewerShadows ? ", shadows" : "");
        }
        else
        {
            snprintf(viewerCheckValue[0], sizeof(viewerCheckValue[0]), "%s", std::isfinite(mR) ? "lit" : "dark");
            snprintf(viewerCheckValue[1], sizeof(viewerCheckValue[1]), "%s", std::isfinite(mM) ? "lit" : "dark");
            snprintf(viewerCheckValue[2], sizeof(viewerCheckValue[2]), "-");
            snprintf(viewerCheckNote, sizeof(viewerCheckNote), tx(Txt::FmtNotSunlitFromThisSidePhase), viewerCheckPhaseDeg);
        }
    }

    // Observer box: re-evaluated at up to 10 Hz.
    if (glfwGetTime() >= viewerObsNextWall)
    {
        viewerObsNextWall = glfwGetTime() + 0.1;
        updateViewerObserverInfo();
    }
}

// ─── buildViewChip ───────────────────────────────────────────────────────────
// One view-preset chip over a render: the icon alone, tooltip = its name (the same rule as every other
// satellite action button), on a translucent scrim so it stays readable over bright clouds or the
// Earth's limb — a bare white icon on those is invisible. `on` is the accent fill: the "obvious tell"
// that this preset is the active one.
bool SatelliteSim::buildViewChip(const UIInput &inp, UIRenderer &ui, int row, int k, const char *name, int iconIdx,
                                 bool on)
{
    const float sz = touchMin(std::max(26.0f, (float)fs(12) + 14.0f));
    const float isz = phone::active() ? 22.0f : sz - 10.0f;
    bool &hov = hovViewChip[row][k];
    bool clicked = false;
    Clay_Color bg = on ? (hov ? Pal::chipOnHover : Pal::chipOn) : (hov ? Pal::chipHover : Pal::chipIdle);
    CLAY(CLAY_SIDI(CLAY_STRING("ViewChip"), row * 8 + k),
         {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
          .backgroundColor = bg,
          .cornerRadius = CLAY_CORNER_RADIUS(5)})
    {
        bool n = Clay_Hovered();
        sndRollover(n, hov);
        sndClick(n, inp.lmbPressed);
        hov = n;
        clicked = n && inp.lmbPressed;
        ui.tooltip(inp, n, name, fs(11));
        CLAY(CLAY_SIDI(CLAY_STRING("ViewChipIcon"), row * 8 + k),
             {.layout = {.sizing = {CLAY_SIZING_FIXED(isz), CLAY_SIZING_FIXED(isz)}},
              .image = {.imageData = (void *)(intptr_t)(iconIdx + 1)}}) {}
    }
    return clicked;
}

// ─── buildViewChips ──────────────────────────────────────────────────────────
// The chip row over a render: the 3D VIEW's own controls, nothing else. Select and Go to used to
// live here too and moved back to the title bar — they act on the SUBJECT (they are the same two
// actions the selection panel carries), while these four change what the render shows.
//   Spin      — the free camera's idle rotation. A plain toggle: clicking it while lit stops it, and
//               "nothing lit" is simply the free camera (there is no Free chip to light up).
//   Observer  — the view from the ground observer's direction, which is what makes a ground flare's
//               specular show on the model. Exclusive with Spin by construction: taking a preset
//               clears the free camera, so the Spin chip reads off while it is active.
//   Studio    — LIGHTING (live sky vs the fixed studio sun). Deliberately its own group: spin + live
//               light is a legitimate combination, so it is not part of the view radio set.
//   Maximize  — pops the render out into its own window ("Restore" from inside it).
// ─── buildViewerMarkerLabels ─────────────────────────────────────────────────
// "You" / "Target" beside the viewer's marker dots: floating text anchored to the image element, placed
// from the dot's position in the render target (viewerMarkerLabels) through the view's crop of it
// (viewerUvMini / viewerUvPop) onto the element's last laid-out box. Pointer-transparent, so a drag on
// the image under a label still orbits the camera.
void SatelliteSim::buildViewerMarkerLabels(int view)
{
    if (!meshRenderer.viewerRendered() || viewerBgW == 0 || viewerBgH == 0)
        return;
    const Clay_ElementId imgId = view == 0 ? CLAY_ID("ViewerImageMini") : CLAY_ID("ViewerImagePop");
    const Clay_ElementData d = Clay_GetElementData(imgId);
    if (!d.found || d.boundingBox.width < 1.0f || d.boundingBox.height < 1.0f)
        return;
    const float *uv = view == 0 ? viewerUvMini : viewerUvPop;
    static const Clay_Color kLabelColor[2] = {{90, 242, 255, 255}, {255, 158, 46, 255}};
    const float r = std::max(4.0f, 5.0f * uiScale); // the dot's radius (recordModelViewer)
    for (int m = 0; m < 2; ++m)
    {
        const ViewerMarkerLabel &L = viewerMarkerLabels[m];
        if (!L.on)
            continue;
        const float u = L.x / (float)viewerBgW, v = L.y / (float)viewerBgH;
        const float ex = (u - uv[0]) / std::max(uv[2] - uv[0], 1e-6f) * d.boundingBox.width;
        const float ey = (v - uv[1]) / std::max(uv[3] - uv[1], 1e-6f) * d.boundingBox.height;
        if (ex < 0.0f || ey < 0.0f || ex > d.boundingBox.width || ey > d.boundingBox.height)
            continue;
        CLAY(CLAY_IDI("ViewerMarkerLabel", view * 2 + m),
             {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}, .padding = {4, 4, 1, 1}},
              .backgroundColor = {0, 0, 0, 150},
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .floating = {.offset = {ex + r + 5.0f, ey - 0.5f * (float)fs(11) - 2.0f},
                           .parentId = imgId.id,
                           .zIndex = 10, // = its window (see the trace ticks)
                           .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP, .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                           .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                           .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID}})
        {
            if (m == 0)
                CLAY_TEXT(txc(Txt::NoteYou), CLAY_TEXT_CONFIG({.textColor = kLabelColor[0], .fontSize = fs(11)}));
            else
                CLAY_TEXT(txc(Txt::NoteTarget), CLAY_TEXT_CONFIG({.textColor = kLabelColor[1], .fontSize = fs(11)}));
        }
    }
}

void SatelliteSim::buildViewChips(const UIInput &inp, UIRenderer &ui, int row)
{
    const bool popped = viewerChrome.open;
    CLAY(CLAY_SIDI(CLAY_STRING("ViewChips"), row),
         {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                     .childGap = 4,
                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        const bool spinning = viewerSpin && viewerAim == 0;
        if (buildViewChip(inp, ui, row, 0, "Spin", kIconSpin, spinning))
        {
            if (spinning)
                viewerSpin = false;
            else
            {
                viewerAim = 0; // spin belongs to the free camera, so asking for it takes it back
                viewerSpin = true;
            }
            viewerDragging = false;
        }
        if (buildViewChip(inp, ui, row, 1, "Observer", kIconObserver, viewerAim == 1))
            viewerAim = viewerAim == 1 ? 0 : 1;
        if (buildViewChip(inp, ui, row, 2, "Studio", kIconStudio, viewerStudioLight))
            viewerStudioLight = !viewerStudioLight;
        if (buildViewChip(inp, ui, row, 3, popped ? "Restore" : "Maximize", kIconMaximize, popped))
            viewerChrome.open = !viewerChrome.open;
    }
}

// ─── buildViewTitleIcons ─────────────────────────────────────────────────────
// Select and Go to, in the title bar of both satellite windows (left of the close button) — the two
// SUBJECT actions, as distinct from the view chips over the render. Icon-only with name tooltips, as
// every satellite action button is. `popout` picks which window's hover state to use, so the two
// title bars do not fight over it.
void SatelliteSim::buildViewTitleIcons(const UIInput &inp, UIRenderer &ui, bool popout)
{
    const bool tracked = viewerSatIndex >= 0 && viewerSatIndex < (int)satOrbits.size();
    if (!tracked)
        return;
    const bool isSelected = selectedSatIndex == viewerSatIndex;
    const bool isFollowed = isFollowing(viewerSatIndex);
    bool *hov = popout ? hovViewerTitleBtn : hovInfoTitleBtn;
    const int idBase = popout ? 0 : 2; // unique Clay ids across the two windows
    auto icon = [&](int k, int iconIdx, bool on, const char *name)
    {
        bool clicked = false;
        const float sz = touchMin(std::max(24.0f, (float)fs(12) + 12.0f));
        CLAY(CLAY_SIDI(CLAY_STRING("ViewTitleBtn"), idBase + k),
             {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
              .backgroundColor = hov[k] ? (on ? Pal::btnAccentHv : Pal::btnHover)
                                        : (on ? Pal::btnAccent : Pal::btnIdle),
              .cornerRadius = CLAY_CORNER_RADIUS(4)})
        {
            bool n = Clay_Hovered();
            sndRollover(n, hov[k]);
            sndClick(n, inp.lmbPressed);
            hov[k] = n;
            clicked = n && inp.lmbPressed;
            ui.tooltip(inp, n, name, fs(11));
            const float isz = phone::active() ? 24.0f : sz - 8.0f;
            CLAY(CLAY_SIDI(CLAY_STRING("ViewTitleIcon"), idBase + k),
                 {.layout = {.sizing = {CLAY_SIZING_FIXED(isz), CLAY_SIZING_FIXED(isz)}},
                  .image = {.imageData = (void *)(intptr_t)(iconIdx + 1)}}) {}
        }
        CLAY(CLAY_SIDI(CLAY_STRING("ViewTitleGap"), idBase + k),
             {.layout = {.sizing = {CLAY_SIZING_FIXED(6), CLAY_SIZING_FIXED(1)}}}) {}
        return clicked;
    };
    if (icon(0, kIconSelect, isSelected, "Select"))
        selectSatellite(viewerSatIndex);
    if (icon(1, kIconEye, isFollowed, "Go to"))
    {
        if (isFollowed)
            stopFollow(true);
        else
        {
            selectSatellite(viewerSatIndex);
            startFollow(viewerSatIndex, true);
        }
    }
}

// ─── infoExplodeSelected ─────────────────────────────────────────────────────
// The info window's Explode (one click), on the VIEWED satellite. The single call site of a
// player breakup from this window: swap the Kessler entry point here. The result goes to the toast.
void SatelliteSim::infoExplodeSelected(uint8_t kind)
{
    // The first breakup before the Sun's Fury voids its prebake: the warning first (SatelliteSimEventWindows.cpp).
    if (explodeWarnNeeded() && !evw_.open)
    {
        evw_.warnSat = viewerSatIndex;
        evw_.warnKind = kind;
        eventWinOpen(EvOcc{kEvWarn, 0.0, 0}, "explode");
        return;
    }
    infoExplodeNow(viewerSatIndex, kind);
}
void SatelliteSim::infoExplodeNow(int sat, uint8_t kind)
{
    kUiMsg[0] = '\0';
    kesslerBreakupFromUi(sat, kind); // writes kUiMsg: "<what>: <satellite>" or "Not now: <why>"
    const bool failed = !kUiMsg[0] || strncmp(kUiMsg, "Not now", 7) == 0 || strncmp(kUiMsg, "No ", 3) == 0;
    // The world is a pure function of the time: with the clock in reverse the next frame lies before the breakup and
    // the satellite was whole again (2026-12-28, issue_20261221_194700). So the clock turns forward, at the same speed.
    // Reversed or set back by hand afterwards, time still undoes the breakup.
    const bool turned = !failed && timeDir < 0.0f;
    if (turned)
        timeDir = 1.0f;
    snprintf(screenshotToastText, sizeof(screenshotToastText), turned ? tx(Txt::FmtTimeSetForward) : "%s",
             kUiMsg[0] ? kUiMsg : "Breakup refused");
    screenshotToastTimer = failed || turned ? 5.0f : 3.0f;
    screenshotToastWarn = failed;
    Log::line(std::string("info window breakup: ") + screenshotToastText);
}

// ─── buildInfoWindow (the satellite window; split + sections 2026-09-24) ─────
// Title: the subject's name, amber + "(selected)" while it is the selection. Body: the fixed 4:3 render
// at the top with the chip row over it (it does not scroll away — only the sections below do), then the
// collapsible sections: Satellite / Orbit / Photometry open, Observer / Camera / Render / Check
// collapsed. The values come from updateViewerObserverInfo (10 Hz, the CPU evaluator on the VIEWED
// satellite — the viewer can be tracking one that is not the selection).
void SatelliteSim::buildInfoWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!infoChrome.open || !meshRendererInit)
        return;
    const bool tracked = viewerSatIndex >= 0 && viewerSatIndex < (int)satOrbits.size();
    const bool isSelected = tracked && selectedSatIndex == viewerSatIndex;

    static const char *kInfoSectionNames[kInfoSectionCount] = {tx(Txt::OptStatus), tx(Txt::LblBrightness), tx(Txt::OptSkyPosition), tx(Txt::OptOrbit),
                                                               tx(Txt::OptModelTechnical), tx(Txt::OptdView), tx(Txt::OptPhotometryCheck), tx(Txt::OptMission)};
    // MISSION (2026-10-20): the viewed object's launch timeline, refreshed 4x a second or when the object changes.
    {
        missionPanelRefresh(infoMission_, tracked ? viewerSatIndex : -1);
    }
    int msJumpIdx = -1, msJumpDir = 0; // a MISSION skip, applied after the layout
    static const char *kSatLabels[kViewerSatRows] = {tx(Txt::OptType), tx(Txt::OptModel), tx(Txt::OptSize), tx(Txt::OptMesh)};
    // A rocket stage, Starship's ship or a re-entry fireball (SelTransient): no orbit, no pass, no breakup.
    const bool viewTransient = tracked && (uint32_t)viewerSatIndex == transientSatIdx();
    // Actions on a transient only while it is still the selection (its reserved slot follows the selection).
    // A roster satellite the player or the cascade destroyed, or that re-entered (2026-10-20, QA: the window kept
    // showing an exploded satellite as "Operational" with Explode, Go to and Track live).
    double infoGoneT = 0.0;
    const int infoFate = tracked && !viewTransient && (uint32_t)viewerSatIndex < activeSatCount
                             ? rosterFateAt((uint32_t)viewerSatIndex, (double)simDayJ2000 * 86400.0 + simSecInDay, &infoGoneT)
                             : 0;
    const bool actOk = tracked && (!viewTransient || selIsTransient()) && infoFate < 2;
    const bool hasMesh = tracked && meshRenderer.typeMesh((int)satOrbits[viewerSatIndex].typeIdx) != nullptr;
    // STATUS rows (every frame: a rocket's T+, height and speed move).
    infoStatusCount = 0;
    auto statusRow = [&](const char *label, const char *fmt, auto... args)
    {
        if (infoStatusCount >= kInfoStatusRows)
            return;
        infoStatusLabel[infoStatusCount] = label;
        snprintf(infoStatusValue[infoStatusCount], sizeof(infoStatusValue[0]), fmt, args...);
        ++infoStatusCount;
    };
    if (viewTransient && selIsTransient())
    {
        const SelTransient &st = selTransientCur;
        // Kinds 7-9 (fairing halves, visiting spacecraft, a cargo ship's re-entry) read as "Re-entry" with a
        // "Glowing for" row (2026-10-21 QA: a Progress on its final approach).
        static const char *kKind[10] = {tx(Txt::LblObject), tx(Txt::OptRocket), tx(Txt::OptShipEntry), tx(Txt::OptReEntry), tx(Txt::OptReEntry), tx(Txt::OptReEntry),
                                        tx(Txt::OptReEntry), tx(Txt::OptFairingHalf), tx(Txt::OptSpacecraft), tx(Txt::OptReEntry)};
        const std::string tl = transientLabel();
        statusRow(kKind[std::min<int>(st.kind, 9)], "%s", tl.c_str());
        // The title: the label up to its first comma ("Starship (ascent burn)"), not the model id openModelViewer had.
        // (and up to ": ", a visiting spacecraft's phase: "Progress MS at International Space Station: undocked: ...")
        snprintf(viewerTitle, sizeof(viewerTitle), "%s", tl.substr(0, std::min(tl.find(','), tl.find(": "))).c_str());
        statusRow("Altitude", "%.1f km", (glm::length(st.pos) - satphot::kEarthRadiusM) / 1000.0);
        {
            // Over the ground low down, inertial in orbit (as the label: on the pad it read the Earth's 0.4 km/s).
            const double hKm = (glm::length(st.pos) - satphot::kEarthRadiusM) / 1000.0;
            const glm::dvec3 vRot = st.vel - glm::dvec3(-satphot::kOmegaEarth * st.pos.y, satphot::kOmegaEarth * st.pos.x, 0.0);
            statusRow("Speed", "%.2f km/s", glm::mix(glm::length(vRot), glm::length(st.vel), glm::smoothstep(80.0, 150.0, hKm)) / 1000.0);
        }
        {
            // The label must outlive the frame (Clay keeps the pointer): a fixed set of literals is chosen by text.
            std::string tl2, tv2;
            transientTimeRow(st, tl2, tv2);
            static const char *kTimeLabels[] = {tx(Txt::OptLiftOffIn), tx(Txt::OptSinceLiftOff), tx(Txt::OptSinceSeparation), tx(Txt::OptGlowingFor),
                                                tx(Txt::OptDockedSince), tx(Txt::OptBerthedSince), tx(Txt::OptSinceUndocking), tx(Txt::OptSinceUnberthing),
                                                tx(Txt::OptSinceEntryInterface)};
            const char *lab = tx(Txt::OptTime);
            for (const char *k : kTimeLabels)
                if (tl2 == k)
                    lab = k;
            statusRow(lab, "%s", tv2.c_str());
        }
    }
    else if (tracked)
    {
        const SatOrbit &o = satOrbits[viewerSatIndex];
        const std::string lab = satLabel(viewerSatIndex);
        statusRow("Object", "%s", lab.c_str());
        if (o.constIdx < constellations.size() && (uint32_t)viewerSatIndex < activeSatCount)
            statusRow("Constellation", "%s", constellations[o.constIdx].name.c_str());
        if (const ConstMember *m = rosterMember((uint32_t)viewerSatIndex))
        {
            if (!m->operatorName.empty())
                statusRow("Operator", "%s", m->operatorName.c_str());
            if (!m->purpose.empty())
                statusRow("Mission", "%s", m->purpose.c_str());
            if (m->geo)
                statusRow("GEO slot", "%.2f %c (approx.)", std::fabs(m->lonDeg), m->lonDeg < 0.0f ? 'W' : 'E');
        }
        if (o.typeIdx < satTypes.size())
            statusRow("Satellite", "%s", satTypes[o.typeIdx].name.c_str());
        const bool dead = lab.size() > 7 && lab.compare(lab.size() - 7, 7, " (dead)") == 0;
        if ((uint32_t)viewerSatIndex < activeSatCount)
            statusRow("Status", "%s", infoFate >= 2 ? (infoFate == 3 ? "Re-entered" : "Destroyed")
                                      : dead          ? "Disabled (tumbling, no station-keeping)"
                                                      : "Operational");
        else if ((uint32_t)viewerSatIndex < poolIdx0())
            statusRow("Status", "%s", "In transit (orbit raising or deorbiting)");
        else
            statusRow("Status", "%s", "Collision debris");
    }
    static const char *kOrbitLabels[kViewerOrbitRows] = {tx(Txt::OptAltitude), tx(Txt::OptInclination), tx(Txt::OptRaan), tx(Txt::OptPeriod), tx(Txt::OptPower)};
    static const char *kObsLabels[kViewerObsRows] = {tx(Txt::OptVisibility), tx(Txt::OptElevation), tx(Txt::OptAzimuth), tx(Txt::OptRange)};
    static const char *kCheckLabels[3] = {tx(Txt::OptRender), tx(Txt::OptModel), tx(Txt::OptDifference)};
    const float lw = (float)fs(11) * 8.5f;

    // Lightweight chevron-collapsible group preserving InfoSectHdr:N IDs for harness scripts.
    auto infoSection = [&](int si, const std::function<void()> &body)
    {
        uiGroup(inp, "InfoSectHdr", si, kInfoSectionNames[si], infoSectionOpen[si], body);
    };
    auto buttonRow = [&](int id, const std::function<void()> &f)
    {
        CLAY(CLAY_IDI("InfoBtnRow", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                     .padding = {0, 0, 4, 0},
                                                     .childGap = 6,
                                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            f();
        }
    };
    // A tile's value is a number or a word that fits: the readouts' longer phrases are shortened.
    auto tileVal = [&](const char *v) -> const char *
    {
        if (!tracked || !v[0])
            return "-";
        if (strncmp(v, "In Earth", 8) == 0)
            return tx(Txt::ValDark);
        if (strncmp(v, "Below", 5) == 0)
            return tx(Txt::ValBelow);
        if (strncmp(v, "n/a", 3) == 0)
            return "n/a";
        return v;
    };

    const bool phoneWide = phone::active() && inp.screenW > inp.screenH; // a phone on its side: the render left, the rest right
    // minH 560: the render band is 4:3 (268 px at the 380 px minimum width), then the tiles and the two action
    // rows, and the sections need a usable slice under them — below that the window would be all render and no list.
    buildResizableWindow(
        inp, ui, infoChrome, 4, viewerTitle, true, hovInfoClose, inp.screenW - infoChrome.w - 12.0f, 12.0f,
        350.0f, std::min(560.0f, inp.screenH * 0.72f), 1400.0f, 1600.0f,
        [&]()
        {
            CLAY(CLAY_ID("InfoBody"), {.layout = {
                                           .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                           .padding = {10, 10, 8, 8},
                                           .childGap = 6,
                                           .layoutDirection = phoneWide ? CLAY_LEFT_TO_RIGHT : CLAY_TOP_TO_BOTTOM}})
            {
                // ── The render: fixed 4:3 with the chips over it, never scrolls away ──────────────
                // The black backing is on the PARENT: Clay emits an element's CUSTOM command before the
                // RECTANGLE for its own backgroundColor, which would cover the image (see UIImage).
                CLAY(CLAY_ID("ViewerImageFrameMini"), {.layout = {
                                                           .sizing = {phoneWide ? CLAY_SIZING_PERCENT(0.42f) : CLAY_SIZING_GROW(0), phoneWide ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIXED(viewerBandH)}},
                                                       .backgroundColor = {0, 0, 0, 255}})
                {
                    CLAY(CLAY_ID("ViewerImageMini"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                                      .custom = {.customData = meshRenderer.viewerRendered()
                                                                                   ? &viewerImageMini
                                                                                   : nullptr}}) {}
                    // Floating, anchored to the image element (not a child of it: an element's own
                    // children are laid out by it). Without the anchor a window resize slides the chips
                    // off the image.
                    CLAY(CLAY_ID("ViewChipsMini"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}},
                                                    .floating = {.offset = {8, 8},
                                                                 .parentId = CLAY_ID("ViewerImageMini").id,
                                                                 .zIndex = 10, // = its window: a window over this one hides them
                                                                 .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                                                  .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                                                 .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID}})
                    {
                        buildViewChips(inp, ui, 0);
                    }
                    buildViewerGoneLabel(0);
                    buildViewerMarkerLabels(0);
                }
                CLAY(CLAY_ID("InfoRest"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}, .childGap = 6, .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                // ── The four numbers a player looks for first (borderless typographic metric strip) ──
                {
                    const char *magV = tileVal(viewerPhotValue[0]);
                    const bool isDarkOrBelow = (strcmp(magV, tx(Txt::ValDark)) == 0 || strcmp(magV, tx(Txt::ValBelow)) == 0);
                    UIMetricItem infoMetrics[4] = {
                        {tx(Txt::LblMagnitude), magV, nullptr, nullptr,
                         isDarkOrBelow ? Pal::textDim : Pal::textBright, Pal::textDim, {0, 0, 0, 0}, false, true},
                        {tx(Txt::LblElevation), tileVal(viewerObsValue[1]), nullptr, nullptr,
                         Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                        {tx(Txt::LblRange), tileVal(viewerObsValue[3]), nullptr, nullptr,
                         Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                        {tx(Txt::LblPhase), tileVal(viewerPhotValue[4]), nullptr, nullptr,
                         Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                    };
                    uiMetricStrip(inp, ui, "InfoTile", infoMetrics, 4);
                }
                // ── ACTIONS: never collapsed, never scrolled away (2026-10-19) ─────────────────────
                // One row of equal buttons (2026-10-20, the user: "line up the Explode button"): Trace pass, Go to,
                // Track and Lobes act on the viewed satellite (selecting it first: Trace, Track and the lobe explorer
                // work on the selection), and Explode, in the danger colour, last.
                if (tracked)
                {
                    buttonRow(10, [&]()
                              {
                                  if (uiButton(inp, ui, "InfoActBtn", 0, tx(Txt::BtnTracePass),
                                               viewTransient ? tx(Txt::TipARocketOrAReEntry) : tx(Txt::TipPlotThisSatellitesMagnitudeOverIts),
                                               traceChrome.open && isSelected, actOk && !viewTransient, true))
                                  {
                                      selectSatellite(viewerSatIndex);
                                      computeSelectedTrace();
                                  }
                                  // A followed transient rides its own slot (followSlotIdx): the viewed one is it when
                                  // the selection mirrors it (selTransientUpdate).
                                  const bool following = followActive && (followSatIndex == viewerSatIndex ||
                                                                           (viewTransient && followIsTransient() &&
                                                                            selTransientKey == followTrKey));
                                  if (uiButton(inp, ui, "InfoActBtn", 1, following ? tx(Txt::BtnLeave) : tx(Txt::BtnGoTo),
                                               following ? tx(Txt::TipFlyBackToWhereYouWere) : tx(Txt::TipFlyToItAndRideAlong),
                                               following, actOk && (hasMesh || following), true))
                                  {
                                      if (following)
                                          stopFollow(true);
                                      else
                                      {
                                          selectSatellite(viewerSatIndex);
                                          startFollow(viewerSatIndex, true);
                                      }
                                  }
                                  // (as T does, during Go to too: trackToggle)
                                  const bool tracking = isSelected && trackShownOn();
                                  const char *trackTip = !followActive                 ? tx(Txt::TipKeepTheCameraOnItAs)
                                                         : isFollowing(viewerSatIndex) ? tx(Txt::TipAim)
                                                         : tracking                    ? tx(Txt::TipAimRidden)
                                                                                       : tx(Txt::TipAimSelection);
                                  if (uiButton(inp, ui, "InfoActBtn", 2, tx(Txt::BtnTrack), trackTip, tracking, actOk, true))
                                  {
                                      if (tracking)
                                          trackToggle();
                                      else
                                      {
                                          selectSatellite(viewerSatIndex);
                                          if (!trackShownOn())
                                              trackToggle();
                                      }
                                  }
                                  // The lobe explorer (2026-12-01, SatelliteSimLobeExplorer.cpp): this satellite's
                                  // brightness map and lobes. It follows the selection, so it selects it.
                                  const bool lexOn = lexChrome.open && lex_ && isSelected;
                                  if (!phone::active() && uiButton(inp, ui, "InfoActBtn", 3, tx(Txt::BtnLobes), tx(Txt::TipLobes), lexOn,
                                               actOk && !viewTransient && viewerSatIndex >= 0 &&
                                                   viewerSatIndex < (int)satOrbits.size() &&
                                                   satTypes[satOrbits[viewerSatIndex].typeIdx].isModel(),
                                               true))
                                  {
                                      if (lexOn)
                                          lexChrome.open = false;
                                      else
                                      {
                                          selectSatellite(viewerSatIndex);
                                          lobeExplorerOpen(viewerSatIndex);
                                      }
                                  }
                                  // One click (2026-10-19): the ASAT strike (a 20-kg interceptor through the collision
                                  // model) is gone from the UI; the harness keeps kind=asat for testing.
                                  const char *tip = viewTransient ? tx(Txt::ValOnlyASatelliteOrAPiece)
                                                                  : tx(Txt::ValBreakItUpNasaBreakupModel);
                                  if (!phone::active() && uiDangerButton(inp, ui, "InfoBreakBtn", 0, tx(Txt::BtnExplode), tip, false, !viewTransient && infoFate < 2, true))
                                      infoExplodeSelected(kessler::EV_EXPLOSION); });
                }
                // ── The sections: only these scroll ──────────────────────────────────────────────
                CLAY(CLAY_ID("InfoSections"), {.layout = {
                                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                   .padding = {.right = (uint16_t)(phone::active() ? 10 : 0)}, // (the thumb's place)
                                                   .childGap = 4,
                                                   .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                               .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                    // ── STATUS: standardized readout sheet with semantic status dot ──
                    infoSection(kInfoStatus, [&]()
                                {
                                    UIDataRow rows[kInfoStatusRows]{};
                                    for (int i = 0; i < infoStatusCount; ++i)
                                    {
                                        rows[i].label = infoStatusLabel[i];
                                        rows[i].value = infoStatusValue[i];
                                        rows[i].valueColor = (i == 0) ? Pal::textPrimary : Pal::volValue;
                                        rows[i].tabular = true;
                                        rows[i].wrapValue = (strlen(infoStatusValue[i]) > 28);
                                        if (infoStatusLabel[i] && strcmp(infoStatusLabel[i], "Status") == 0)
                                        {
                                            if (strncmp(infoStatusValue[i], "Operational", 11) == 0)
                                                rows[i].dotColor = Pal::textOk;
                                            else if (strncmp(infoStatusValue[i], "Dead", 4) == 0)
                                                rows[i].dotColor = Pal::textWarn;
                                            else if (strncmp(infoStatusValue[i], "Destroyed", 9) == 0 ||
                                                     strncmp(infoStatusValue[i], "Re-entered", 10) == 0)
                                                rows[i].dotColor = Pal::furyText;
                                        }
                                    }
                                    uiDataList("InfoStatusKV", 0, rows, infoStatusCount); });
                    // ── MISSION: the launch timeline (rockets, boosters, trains, retirees, satellites in operations) ──
                    if (infoMission_.s.ok)
                        infoSection(kInfoMission, [&]()
                                    { buildMissionTimeline(inp, ui, infoMission_.s, lw, msJumpIdx, msJumpDir); });
                    infoSection(kInfoBright, [&]()
                                {
                                    UIDataRow rows[kViewerPhotRows]{};
                                    for (int i = 0; i < kViewerPhotRows; ++i)
                                    {
                                        rows[i].label = kViewerPhotLabels[i];
                                        rows[i].value = tracked ? viewerPhotValue[i] : "-";
                                        rows[i].valueColor = (i == 0) ? Pal::textBright : Pal::volValue;
                                        rows[i].tabular = true;
                                    }
                                    uiDataList("InfoPhotKV", 0, rows, kViewerPhotRows); });
                    infoSection(kInfoSky, [&]()
                                {
                                    UIDataRow rows[kViewerObsRows]{};
                                    for (int i = 0; i < kViewerObsRows; ++i)
                                    {
                                        rows[i].label = kObsLabels[i];
                                        rows[i].value = viewerObsValue[i][0] ? viewerObsValue[i] : "-";
                                        rows[i].tabular = true;
                                    }
                                    uiDataList("InfoObsKV", 0, rows, kViewerObsRows); });
                    // A rocket or a re-entry is not on an orbit: its height and speed are in STATUS.
                    if (!viewTransient)
                        infoSection(kInfoOrbit, [&]()
                                    {
                                        if (viewerOrbitCount == 0)
                                        {
                                            UIDataRow r{tx(Txt::LblOrbit), "-", {}, {}, true, false};
                                            uiDataList("InfoOrbitKV", 9, &r, 1);
                                        }
                                        else
                                        {
                                            UIDataRow rows[kViewerOrbitRows]{};
                                            const int n = std::min(viewerOrbitCount, kViewerOrbitRows);
                                            for (int i = 0; i < n; ++i)
                                            {
                                                rows[i].label = kOrbitLabels[i];
                                                rows[i].value = viewerOrbitValue[i];
                                                rows[i].tabular = true;
                                            }
                                            uiDataList("InfoOrbitKV", 0, rows, n);
                                        } });
                    // ── MODEL: the technical description (type, model id, size, mesh) ──────────────────
                    infoSection(kInfoModel, [&]()
                                {
                                    UIDataRow rows[kViewerSatRows]{};
                                    for (int i = 0; i < kViewerSatRows; ++i)
                                    {
                                        rows[i].label = kSatLabels[i];
                                        rows[i].value = viewerSatValue[i];
                                        rows[i].tabular = true;
                                        rows[i].wrapValue = (strlen(viewerSatValue[i]) > 26);
                                    }
                                    uiDataList("InfoSatKV", 0, rows, kViewerSatRows); });
                    // ── VIEW: the 3D view's camera and rendering (the chips over the render carry the quick ones) ──
                    infoSection(kInfoView, [&]()
                                {
                                    static const char *kAim[3] = {tx(Txt::OptFree), tx(Txt::OptFromYou), tx(Txt::OptTowardYou)};
                                    static const char *kLight[2] = {tx(Txt::OptLive), tx(Txt::OptStudio)};
                                    static const char *kPose[2] = {tx(Txt::OptSunlit), tx(Txt::OptRest)};
                                    if (int c = uiChoiceRow(inp, ui, "InfoAim", 0, tx(Txt::LblCamera), kAim, 3, viewerAim,
                                                            tx(Txt::TipFreeOrbitFromYourDirectionThe));
                                        c >= 0)
                                        viewerAim = c;
                                    if (int c = uiChoiceRow(inp, ui, "InfoLight", 0, tx(Txt::LblLight), kLight, 2, viewerStudioLight ? 1 : 0,
                                                            tx(Txt::TipTheSimsSunAndSkyOr));
                                        c >= 0)
                                        viewerStudioLight = c == 1;
                                    if (int c = uiChoiceRow(inp, ui, "InfoPose", 0, tx(Txt::LblPose), kPose, 2, viewerSunlitPose ? 0 : 1,
                                                            tx(Txt::TipItsAttitudeNowOrEveryJoint));
                                        c >= 0)
                                        viewerSunlitPose = c == 0;
                                    uiToggleRow(inp, ui, "InfoView", 0, tx(Txt::LblSpin), viewerSpin, tx(Txt::TipTheFreeCameraTurnsSlowlyOn));
                                    uiToggleRow(inp, ui, "InfoView", 1, tx(Txt::LblShadows), viewerShadows);
                                    uiToggleRow(inp, ui, "InfoView", 2, tx(Txt::LblReflections), viewerReflections);
                                    uiToggleRow(inp, ui, "InfoView", 3, tx(Txt::LblSurfaceDetail), viewerDetail);
                                    uiToggleRow(inp, ui, "InfoView", 4, tx(Txt::LblGlare), viewerGlare, tx(Txt::TipGlareOnTheGlintsThatMake));
                                    uiToggleRow(inp, ui, "InfoView", 5, tx(Txt::LblMarkers), viewerMarkers, tx(Txt::TipYourPositionCyanAndAMirrors));
                                    buttonRow(1, [&]()
                                              {
                                                  if (uiButton(inp, ui, "InfoResetView", 0, tx(Txt::BtnResetView), nullptr))
                                                  {
                                                      viewerDist = 0.0f;
                                                      viewerYawDeg = 35.0f;
                                                      viewerPitchDeg = 18.0f;
                                                      viewerAim = 0;
                                                  } }); });
                    // ── CHECK: the render-vs-lobes cross-check ───────────────────────────────────────
                    infoSection(kInfoCheck, [&]()
                                {
                                    UIDataRow rows[3]{};
                                    for (int i = 0; i < 3; ++i)
                                    {
                                        rows[i].label = kCheckLabels[i];
                                        rows[i].value = viewerCheckValue[i][0] ? viewerCheckValue[i] : "-";
                                        rows[i].tabular = true;
                                    }
                                    uiDataList("InfoCheckKV", 0, rows, 3);
                                    if (viewerCheckNote[0])
                                        uiKV("InfoCheckKV", 3, "", viewerCheckNote, lw, &Pal::textDim);
                                    buttonRow(2, [&]()
                                              {
                                                  if (uiButton(inp, ui, "InfoCheckBtn", 0, tx(Txt::BtnRunCheck),
                                                               tx(Txt::TipIntegrateASunOnlyRenderFrom)))
                                                      viewerCheckRequested = true; }); });
                }
                // A visible thumb on the section list: without it nothing says the list continues
                // below the window's edge.
                ui.scrollbar(CLAY_ID("InfoSections"));
                }
            }
        },
        [&]()
        { buildViewTitleIcons(inp, ui, false); }, isSelected);
    if ((msJumpIdx >= 0 || msJumpDir != 0) && infoMission_.s.ok)
    {
        // Selecting the viewed object first (so the skip carries it), unless Go to rides it already.
        if (!infoMission_.s.followed && selectedSatIndex != viewerSatIndex && !viewTransient)
            selectSatellite(viewerSatIndex);
        std::string m;
        const bool ok = missionJump(infoMission_.s, msJumpDir, msJumpIdx, m);
        snprintf(screenshotToastText, sizeof(screenshotToastText), "%s", m.c_str());
        screenshotToastTimer = ok ? 2.5f : 3.0f;
        screenshotToastWarn = !ok;
        infoMission_.wall = -1e300;
    }
}

// ─── buildMissionTimeline ────────────────────────────────────────────────────
// A mission's milestones (missionSubjectOfIndex): the object and its mission, progress, Prev / Next, then one row per
// milestone (label, T+ from lift-off or "in" / "ago", UTC, a skip button), the last one passed highlighted. Shared by
// the Info window's MISSION section. A click sets jumpIdx (a row) or jumpDir (+1 / -1); the caller applies it after the
// layout (it moves time).
void SatelliteSim::buildMissionTimeline(const UIInput &inp, UIRenderer &ui, const MissionSubject &s, float lw,
                                        int &jumpIdx, int &jumpDir)
{
    const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
    int cur = -1;
    for (size_t i = 0; i < s.ms.size(); ++i)
        if (s.ms[i].t <= now)
            cur = (int)i;
    msTimelineText_.clear(); // last frame's strings: recorded by now (Clay keeps the pointers until then)
    auto str = [&](const char *fmt, auto... args) -> const char * {
        char b[256];
        snprintf(b, sizeof(b), fmt, args...);
        msTimelineText_.emplace_back(b);
        return msTimelineText_.back().c_str();
    };
    auto clayStr = [](const char *p) { return Clay_String{false, (int32_t)strlen(p), p}; };
    // The mission on its own line, wrapped (a uiKV value is one line: the title was cut).
    CLAY_TEXT(clayStr(str("%s", s.title.c_str())),
              CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
    uiKV("InfoMsKV", 1, tx(Txt::LblObject), str("%s", s.what.c_str()), lw);
    for (size_t f = 0; f < s.facts.size() && f < 6; ++f)
        uiKV("InfoMsKV", 2 + (int)f, str("%s", s.facts[f].first.c_str()), str("%s", s.facts[f].second.c_str()), lw);
    // Progress: through the MILESTONE LIST, interpolated in time between the last milestone passed and the next one
    // (2026-10-21 QA: it was the share of s.t0..s.t1 in time, so a Progress read "0% (15 of 20 milestones)" — its
    // span runs to the undocking weeks later — and "100% (17 of 20)" past it). The bar and the count now agree.
    float frac = 0.0f;
    {
        const int n = (int)s.ms.size();
        if (n == 1)
            frac = cur >= 0 ? 1.0f : 0.0f;
        else if (n > 1 && cur >= 0)
        {
            double f = (double)cur;
            if (cur < n - 1)
            {
                const double a = s.ms[cur].t, b = s.ms[cur + 1].t;
                f += b > a ? std::clamp((now - a) / (b - a), 0.0, 1.0) : 0.0;
            }
            frac = (float)std::clamp(f / (double)(n - 1), 0.0, 1.0);
        }
    }
    uiKV("InfoMsKV", 9, tx(Txt::LblProgress), str("%.0f%%  (%d of %d milestones)", frac * 100.0f, cur + 1, (int)s.ms.size()), lw);
    CLAY(CLAY_SIDI(CLAY_STRING("InfoMsBar"), 0), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(3)}},
                                      .backgroundColor = Pal::trackBg})
    {
        CLAY(CLAY_SIDI(CLAY_STRING("InfoMsBar"), 1), {.layout = {.sizing = {CLAY_SIZING_PERCENT(frac), CLAY_SIZING_GROW(0)}},
                                          .backgroundColor = Pal::progressFill}) {}
    }
    // Prev / Next.
    const MissionMilestone *nx = nullptr;
    for (const MissionMilestone &m : s.ms)
        if (m.t - m.lead > now + 0.5)
        {
            nx = &m;
            break;
        }
    bool anyPrev = false;
    for (const MissionMilestone &m : s.ms)
        if (m.t - m.lead < now - 1.5)
            anyPrev = true;
    CLAY(CLAY_SIDI(CLAY_STRING("InfoMsNav"), 100), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                   .padding = {0, 0, 4, 2},
                                                   .childGap = 6,
                                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                   .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        char kp[24], kn[24];
        snprintf(kp, sizeof(kp), "%s", keyDisplayName(keybindings[KB_MILESTONE_PREV].key));
        snprintf(kn, sizeof(kn), "%s", keyDisplayName(keybindings[KB_MILESTONE_NEXT].key));
        if (uiButton(inp, ui, "InfoMsNav", 0, tx(Txt::BtnPrevious), str("Jump to before the previous milestone (%s)", kp), false,
                     anyPrev, true))
            jumpDir = -1;
        if (uiButton(inp, ui, "InfoMsNav", 1, nx ? str("Next: %.26s%s >", nx->label.c_str(), nx->label.size() > 26 ? "..." : "") : tx(Txt::BtnNext),
                     str("Jump to %.0f s before \"%s\" at 1x (%s)", nx ? nx->lead : 10.0, nx ? nx->label.c_str() : "", kn), false,
                     nx != nullptr, true))
            jumpDir = 1;
    }
    const double tRef = s.roster ? 0.0 : s.ms.front().t; // T+ from the mission's first milestone (lift-off)
    const UITableColumn msCols[2] = {
        {"Milestone", 0.0f, false, false, false},
        {"Time",      (float)fs(10) * 8.2f, true, true, false},
    };
    uiTableHeader(inp, ui, "InfoMsHdr", msCols, 2);
    for (size_t i = 0; i < s.ms.size(); ++i)
    {
        const MissionMilestone &m = s.ms[i];
        const bool isCur = (int)i == cur, past = m.t <= now;
        char rel[48], utc[48];
        const double d = s.roster ? m.t - now : m.t - tRef;
        const long long a = (long long)std::floor(std::abs(d));
        const char *pre = s.roster ? (d >= 0.0 ? "in " : "") : (d >= 0.0 ? "T+" : "T-");
        const char *post = s.roster && d < 0.0 ? tx(Txt::ValAgo) : "";
        if (a >= 86400)
            snprintf(rel, sizeof(rel), "%s%lldd %02lldh%s", pre, a / 86400, (a % 86400) / 3600, post);
        else if (a >= 3600)
            snprintf(rel, sizeof(rel), "%s%lldh %02lldm%s", pre, a / 3600, (a % 3600) / 60, post);
        else if (a >= 60)
            snprintf(rel, sizeof(rel), "%s%lldm %02llds%s", pre, a / 60, a % 60, post);
        else
            snprintf(rel, sizeof(rel), "%s%llds%s", pre, a, post);
        snprintf(utc, sizeof(utc), "%s", fmtUtcReadable(m.t).c_str());

        UITableCell msCells[2] = {
            {str("%s%s", isCur ? "> " : "", m.label.c_str()),
             isCur ? Pal::textBright : (past ? Pal::textDim : Pal::volValue), -1.0f, {}, past},
            {str("%s", rel), isCur ? Pal::textPrimary : Pal::textHint, -1.0f, {}, !isCur},
        };
        UITableRowOpts msOpts{};
        msOpts.highlighted = isCur;
        msOpts.tip = str("%s  (%s)", utc, rel);
        uiTableRow(inp, ui, "InfoMsRow", (int)i, msCols, msCells, 2, &msOpts, [&]() {
            if (uiButton(inp, ui, "InfoMsGo", (int)i, past ? tx(Txt::BtnBack) : tx(Txt::LblSkip),
                         str("Jump to %.0f s before \"%s\" at 1x", m.lead, m.label.c_str())))
                jumpIdx = (int)i;
        });
    }
}

// ─── buildViewPopoutWindow (the maximized 3D view) ───────────────────────────
// The render on its own, resizable, with the same chip row. Opened by "Maximize" over the info
// window's small view; the small view keeps running underneath (one texture, its own crop), so
// "Restore" is just closing this one.
void SatelliteSim::buildViewPopoutWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!viewerChrome.open || !meshRendererInit)
        return;
    const bool tracked = viewerSatIndex >= 0 && viewerSatIndex < (int)satOrbits.size();
    const bool isSelected = tracked && selectedSatIndex == viewerSatIndex;

    static char titleBuf[140];
    snprintf(titleBuf, sizeof(titleBuf), "%s", viewerTitle); // amber while it is the selection (titleHighlight)

    // The pop-out opens beside (left of) the info window — or at the right edge if the info window has
    // never been placed. Only used the first time it is placed (x < 0).
    const float popDefaultX = infoChrome.x >= 0.0f ? std::max(12.0f, infoChrome.x - viewerChrome.w - 12.0f)
                                                   : inp.screenW - viewerChrome.w - 12.0f;
    buildResizableWindow(
        inp, ui, viewerChrome, 3, titleBuf, true, hovViewerClose, popDefaultX, 12.0f, 400.0f, 300.0f, 2000.0f,
        1400.0f,
        [&]()
        {
            // The black backing is on the PARENT — see the info window's copy of this note. The padding
            // is kViewPad in updateViewerView, which sizes the target from it.
            CLAY(CLAY_ID("ViewerImageFramePop"), {.layout = {
                                                      .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                      .padding = {10, 10, 10, 10}},
                                                  .backgroundColor = {0, 0, 0, 255}})
            {
                CLAY(CLAY_ID("ViewerImagePop"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                                 .custom = {.customData = meshRenderer.viewerRendered()
                                                                              ? &viewerImagePop
                                                                              : nullptr}}) {}
                CLAY(CLAY_ID("ViewChipsPop"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}},
                                               .floating = {.offset = {10, 10},
                                                            .parentId = CLAY_ID("ViewerImagePop").id,
                                                            .zIndex = 10,
                                                            .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                                             .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                                            .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID}})
                {
                    buildViewChips(inp, ui, 1);
                }
                buildViewerGoneLabel(1);
                buildViewerMarkerLabels(1);
            }
        },
        [&]()
        { buildViewTitleIcons(inp, ui, true); }, isSelected);
}

// ─── viewerGone / buildViewerGoneLabel ───────────────────────────────────────
// A roster object the 3D view shows that no longer exists (destroyed by a breakup, or re-entered: 2026-10-21 QA, a
// destroyed station's view still showed the intact model). recordModelViewer draws no model then, and the view
// carries this label instead. 0 = it exists; 2 destroyed, 3 re-entered (rosterFateAt), with when.
int SatelliteSim::viewerGoneFate(double *whenT) const
{
    if (viewerSatIndex < 0 || (uint32_t)viewerSatIndex >= activeSatCount)
        return 0;
    const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
    double when = 0.0;
    const int f = rosterFateAt((uint32_t)viewerSatIndex, now, &when);
    if (f != 2 && f != 3)
        return 0;
    if (whenT)
        *whenT = when;
    return f;
}

void SatelliteSim::buildViewerGoneLabel(int view)
{
    double when = 0.0;
    const int f = viewerGoneFate(&when);
    const bool loading = !f && ctx_ && !meshRenderer.viewerRendered() && meshRenderer.viewerView();
    if (!f && !loading)
        return;
    if (loading)
        snprintf(viewerGoneBuf_[view & 1], sizeof(viewerGoneBuf_[0]), "%s", tx(Txt::NoteViewerLoading));
    else
        snprintf(viewerGoneBuf_[view & 1], sizeof(viewerGoneBuf_[0]), "%s %s", f == 2 ? "Destroyed" : "Re-entered",
                 fmtUtcReadable(when).c_str());
    const char *s = viewerGoneBuf_[view & 1];
    CLAY(CLAY_SIDI(CLAY_STRING("ViewerGone"), (uint32_t)view),
         {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}, .padding = {10, 10, 6, 6}},
          .backgroundColor = Pal::panelSolid,
          .cornerRadius = CLAY_CORNER_RADIUS(4),
          .floating = {.offset = {0, 0},
                       .parentId = view ? CLAY_ID("ViewerImagePop").id : CLAY_ID("ViewerImageMini").id,
                       .zIndex = 10,
                       .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_CENTER, .parent = CLAY_ATTACH_POINT_CENTER_CENTER},
                       .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                       .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID}})
    {
        CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(13), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
}

// ─── viewTitleIconsHovered ───────────────────────────────────────────────────
// Reads the title-icon hover state for a window id: buildResizableWindow's title bar must NOT start a
// drag when the click landed on one of those icons (they are buttons drawn inside the title bar).
bool SatelliteSim::viewTitleIconsHovered(int winId) const
{
    switch (winId)
    {
    case 3:
        return hovViewerTitleBtn[0] || hovViewerTitleBtn[1];
    case 4:
        return hovInfoTitleBtn[0] || hovInfoTitleBtn[1];
    default:
        return false;
    }
}

// ─── buildSelActionButton ───────────────────────────────────────────────────
// One action button for the selection panel / out-of-view chip: the icon on its own, with the button's
// NAME as the tooltip ("Info" / "Go to" / "Trace pass"). No label in the row and no paragraph of
// explanation — that is the treatment for every satellite action button now, the info window's own
// icon buttons included; a button that needs a sentence to explain itself is mislabeled.
// Returns true when clicked this frame.
bool SatelliteSim::buildSelActionButton(const UIInput &inp, UIRenderer &ui, int id, const char *name, int iconIdx,
                                        bool on, bool &hov, const char *tipText)
{
    bool clicked = false;
    // FPS mode: the screen centre is the pointer of the popup by the satellite (ids 4-7), and of nothing else: its
    // button there hovers (with its tooltip at the centre) and takes the click or the pad's select.
    const bool fpsHere = id >= 4 && id < 8 && fpsLive_ && !vCursorActive && fpsCentreBtn_ == id - 4;
    if (id >= 4 && id < 8)
        fpsSelDrawn_ |= 1u << (id - 4);
    UIInput fpsInp = inp;
    if (fpsHere)
        fpsCentrePx(fpsInp.mouseX, fpsInp.mouseY);
    // The gamepad's focus (pollGamepad): a ring while the pad is in use, and A clicks it here, through
    // the same path as the mouse.
    const bool focused = padFocusVisible() && (id % 4) == padFocus;
    if (focused && padActivateNow)
    {
        clicked = true;
        padActivateNow = false;
        if (audio_)
            audio_->playSfx("assets/sound/ui/buttonclick.wav");
    }
    if (focused)
        snprintf(padHintBuf, sizeof(padHintBuf), tx(Txt::FmtChooseAPressBBack), name);
    const float sz = std::max(kSelIconBtnMin, (float)fs(12) + 12.0f);
    const float isz = phone::active() ? 24.0f : sz - 8.0f;
    const uint16_t ring = focused ? 2 : 0;
    CLAY(CLAY_SIDI(CLAY_STRING("SelActBtn"), id),
         {.layout = {.sizing = {CLAY_SIZING_FIXED(sz), CLAY_SIZING_FIXED(sz)},
                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
          .backgroundColor = (hov || focused || fpsHere) ? (on ? Pal::btnAccentHv : Pal::btnHover) : (on ? Pal::btnAccent : Pal::btnIdle),
          .cornerRadius = CLAY_CORNER_RADIUS(4),
          .border = {.color = Pal::listenKey, .width = {ring, ring, ring, ring, 0}}})
    {
        bool n = Clay_Hovered() || fpsHere;
        sndRollover(n, hov);
        sndClick(n, inp.lmbPressed || (fpsHere && fpsPadPressNow_));
        hov = n;
        clicked = clicked || (n && inp.lmbPressed) || (fpsHere && fpsPadPressNow_);
        if (fpsHere && (inp.lmbPressed || fpsPadPressNow_))
        {
            static const char *kSlot[] = {"info", "goto", "trace", "track"};
            fpsLastPopupPress_ = kSlot[id - 4]; // (harness `mouse click`'s popup)
        }
        // The tooltip is the button's name and its key (2026-10-28): I Info, G Go to, T Track.
        const int kb = (id % 4) == 0 ? (int)KB_INFO : (id % 4) == 1 ? (int)KB_FOLLOW_STAY : (id % 4) == 3 ? (int)KB_TRACK : -1;
        const char *what = tipText ? tipText : name;
        const char *tip = (kb >= 0 && keybindings[kb].key >= 0) ? uiKitStr("%s (%s)", what, keyDisplayName(keybindings[kb].key)) : what;
        ui.tooltip(fpsInp, n, tip, fs(11));
        CLAY(CLAY_SIDI(CLAY_STRING("SelActIcon"), id),
             {.layout = {.sizing = {CLAY_SIZING_FIXED(isz), CLAY_SIZING_FIXED(isz)}},
              .image = {.imageData = (void *)(intptr_t)(iconIdx + 1)}}) {}
    }
    return clicked;
}

// ─── Gamepad navigation of the selection (pollGamepad) ───────────────────────
uint32_t SatelliteSim::selActionAvailMask() const
{
    if (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size())
        return 0u;
    const bool model = meshRenderer.typeMesh((int)satOrbits[selectedSatIndex].typeIdx) != nullptr;
    if (selIsTransient())
        return (model ? 0x3u : 0u) | 0x8u; // a rocket: Info, Go to, Track; a fireball: Track (no pass to trace)
    return (model ? 0x3u : 0u) | 0xCu; // Info and Go to need a geometry model; Trace and Track do not
}

void SatelliteSim::padFocusStep(int dir)
{
    const uint32_t avail = selActionAvailMask();
    if (!avail)
        return;
    int f = std::clamp(padFocus, 0, 3);
    if (dir == 0 && (avail & (1u << f)))
        return;
    const int step = dir < 0 ? 3 : 1; // wraps
    for (int i = 0; i < 4; ++i)
    {
        f = (f + step) % 4;
        if (avail & (1u << f))
            break;
    }
    padFocus = f;
    if (dir != 0 && audio_)
        audio_->playSfx("assets/sound/ui/buttonrollover.wav");
}

// B: one layer back — the selection's windows, then Go to, then Track, then the selection itself.
bool SatelliteSim::padBack()
{
    if (viewerChrome.open)
        viewerChrome.open = false;
    else if (infoChrome.open)
        infoChrome.open = false;
    else if (traceChrome.open)
        traceChrome.open = false;
    else if (followActive)
        stopFollow(true);
    else if (trackActive)
        stopTrack();
    else if (selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 || selectedStarIndex >= 0 ||
             selectedMoonBase >= 0 || selectedMoon)
    {
        selectedSatIndex = -1;
        selectedPlanetIndex = -1;
        selectedCometIndex = -1;
        selectedStarIndex = -1;
        selectedMoonBase = -1;
        selectedMoon = false;
    }
    else
        return false;
    if (audio_)
        audio_->playSfx("assets/sound/ui/buttonclick.wav");
    return true;
}

// ─── buildInfoButton ─────────────────────────────────────────────────────────
// The "Info" button (a serif "i" icon, tooltip "Info") for a selected satellite whose type has a
// geometry model: opens the info window (the model viewer, which now leads with the satellite's orbit
// and brightness and keeps the 3D view in its left half). The button is lit while that window is
// showing this satellite.
void SatelliteSim::buildInfoButton(const UIInput &inp, UIRenderer &ui, int idx)
{
    if (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size())
        return;
    const SatOrbit &orb = satOrbits[selectedSatIndex];
    if (!meshRenderer.typeMesh((int)orb.typeIdx))
        return;
    const bool on = infoChrome.open && meshRendererInit && viewerSatIndex == selectedSatIndex;
    if (buildSelActionButton(inp, ui, idx * 4 + 0, tx(Txt::BtnInfo), kIconInfo, on, hovSelInfoBtn))
        openModelViewer((int)orb.typeIdx, satTypes[orb.typeIdx].name.c_str(), orb.altM, selectedSatIndex);
}

// ─── Follow mode UI (Phase 4e) ───────────────────────────────────────────────
// The "Go to" button (an eye icon, tooltip "Go to") next to "Info" / "Trace pass" for a selected
// satellite with a geometry model: it starts follow mode — fly to the satellite and ride along. The
// name is "Go to" because that is what the player is asking for; the mechanism is still follow mode
// everywhere else.
void SatelliteSim::buildFollowButton(const UIInput &inp, UIRenderer &ui, int idx)
{
    if (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size() ||
        !meshRenderer.typeMesh((int)satOrbits[selectedSatIndex].typeIdx))
        return;
    const bool on = isFollowing(selectedSatIndex);
    if (buildSelActionButton(inp, ui, idx * 4 + 1, tx(Txt::BtnGoTo), kIconEye, on, hovSelFollowBtn))
    {
        if (on)
            stopFollow(true);
        else
            startFollow(selectedSatIndex, true);
    }
}

// Top-centre chip while following: what, how far, the aim lock and the way back.
void SatelliteSim::buildFollowHud(const UIInput &inp, UIRenderer &ui)
{
    if (!followActive)
    {
        // After leaving Go to: a chip to follow the last object again (30 s; the key works for the session).
        // (2026-10-20, QA: after a milestone or launch jump a day on, the chip still offered "Go to Starship booster
        // (landing burn), T+423 s, 1 km up ... again" for a booster long since caught: dropped on a sim jump.)
        if (std::abs((double)simDayJ2000 * 86400.0 + simSecInDay - followAgainSimT) > 600.0)
            followAgainUntil = 0.0;
        if (followAgainUntil <= glfwGetTime() || cineActive() || (followLastIdx < 0 && !followLastIsTr))
            return;
        static char againBuf[200], againTip[96];
        snprintf(againBuf, sizeof(againBuf), tx(Txt::FmtGoToAgain), followLastLabel[0] ? labelNameLen(followLastLabel) : 15,
                 followLastLabel[0] ? followLastLabel : "the last object");
        snprintf(againTip, sizeof(againTip), tx(Txt::FmtFollowItAgainFlyingFromHere),
                 keyDisplayName(keybindings[KB_FOLLOW_RETURN].key));
        bool clicked = false;
        // (2026-10-21, low resolutions) Below the top-left selection chip when, on a narrow screen, the two would meet.
        float againY = 12.0f;
        {
            const Clay_ElementData chip = Clay_GetElementData(CLAY_ID("SelSatChip"));
            const Clay_ElementData me = Clay_GetElementData(CLAY_ID("FollowAgainBtn"));
            if (chip.found && me.found && chip.boundingBox.x + chip.boundingBox.width + 8.0f > inp.screenW * 0.5f - me.boundingBox.width * 0.5f)
                againY = chip.boundingBox.y + chip.boundingBox.height + 6.0f;
        }
        CLAY(CLAY_ID("FollowAgainBtn"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED((float)fs(11) + 13.0f)},
                                                    .padding = {10, 10, 0, 0},
                                                    .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                         .backgroundColor = hovFollowAgain ? Pal::btnHover : Pal::panelBgFade,
                                         .cornerRadius = CLAY_CORNER_RADIUS(Style::panelCornerRadius),
                                         .floating = {.offset = {0.0f, againY}, .zIndex = 6, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
        {
            bool n = Clay_Hovered();
            sndRollover(n, hovFollowAgain);
            sndClick(n, inp.lmbPressed);
            hovFollowAgain = n;
            clicked = n && inp.lmbPressed;
            ui.tooltip(inp, n, againTip, fs(11));
            Clay_String ls{false, (int32_t)strlen(againBuf), againBuf};
            CLAY_TEXT(ls, CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        captureLaidOut(ui, CLAY_ID("FollowAgainBtn"), inp.screenW * 0.5f - 150.0f, 12.0f, 300.0f, 30.0f);
        if (clicked)
        {
            std::string m;
            if (!followReturn(&m))
            {
                snprintf(screenshotToastText, sizeof(screenshotToastText), "%s", m.c_str());
                screenshotToastTimer = 3.0f;
                screenshotToastWarn = true;
            }
            followAgainUntil = 0.0;
        }
        return;
    }
    static char distBuf[64];
    const double d = glm::length(followOffset);
    if (d < 1000.0)
        snprintf(distBuf, sizeof(distBuf), tx(Txt::FmtFollowDistM), d);
    else
        snprintf(distBuf, sizeof(distBuf), tx(Txt::FmtFollowDistKm), d / 1000.0);
    auto chipButton = [&](const char *id, const char *label, bool &hov, const char *tip)
    {
        bool clicked = false;
        Clay_String ids{false, (int32_t)strlen(id), id};
        CLAY(CLAY_SID(ids), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED((float)fs(11) + 11.0f)},
                                        .padding = {8, 8, 0, 0},
                                        .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                             .backgroundColor = hov ? Pal::btnHover : Pal::btnIdle,
                             .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            bool n = Clay_Hovered();
            sndRollover(n, hov);
            sndClick(n, inp.lmbPressed);
            hov = n;
            clicked = n && inp.lmbPressed;
            ui.tooltip(inp, n, tip, fs(11));
            Clay_String ls{false, (int32_t)strlen(label), label};
            CLAY_TEXT(ls, CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        return clicked;
    };
    int followMsDir = 0;
    CLAY(CLAY_ID("FollowHud"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                           .padding = {12, 12, 6, 6},
                                           .childGap = 10,
                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                           .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                .backgroundColor = Pal::panelBgFade,
                                .cornerRadius = CLAY_CORNER_RADIUS(Style::panelCornerRadius),
                                .floating = {.offset = {0.0f, 12.0f}, .zIndex = 6, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        Clay_String ls{false, (int32_t)strlen(followLabel), followLabel};
        CLAY_TEXT(ls, CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        Clay_String ds{false, (int32_t)strlen(distBuf), distBuf};
        CLAY_TEXT(ds, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        if (chipButton("FollowAimBtn", trackActive ? tx(Txt::BtnAimSelection) : followAimLock ? tx(Txt::BtnAimLocked) : tx(Txt::BtnAimFree),
                       hovFollowAim, uiKitStr("%s (%s)", rideAimTip(), keyDisplayName(keybindings[KB_TRACK].key))))
            trackToggle();
        static char stayTip[96];
        snprintf(stayTip, sizeof(stayTip), tx(Txt::FmtTipStayHere),
                 keyDisplayName(keybindings[KB_FOLLOW_STAY].key));
        static char retTip[112];
        snprintf(retTip, sizeof(retTip), tx(Txt::FmtTipReturn),
                 keyDisplayName(keybindings[KB_FOLLOW_RETURN].key));
        if (chipButton("FollowReturnBtn", tx(Txt::BtnReturn), hovFollowReturn, retTip))
            followReturn();
        // A launch object (a rocket, its booster, a train member, a retiree, a satellite with a launch on record): its
        // mission's milestones (2026-10-20). Skips keep Go to on the object at the new time.
        {
            missionPanelRefresh(followMission_, followSatIndex);
            followMission_.s.followed = true;
            if (followMission_.s.ok)
            {
                const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
                const MissionMilestone *nx = nullptr;
                bool anyPrev = false;
                for (const MissionMilestone &m : followMission_.s.ms)
                {
                    if (!nx && m.t - m.lead > now + 0.5)
                        nx = &m;
                    if (m.t - m.lead < now - 1.5)
                        anyPrev = true;
                }
                static char prevTip[96], nextTip[160], nextLab[64];
                snprintf(prevTip, sizeof(prevTip), tx(Txt::FmtTipMilestonePrev),
                         keyDisplayName(keybindings[KB_MILESTONE_PREV].key));
                int dir = 0;
                if (anyPrev && chipButton("FollowMsPrevBtn", "<", hovFollowMsPrev, prevTip))
                    dir = -1;
                if (nx)
                {
                    snprintf(nextLab, sizeof(nextLab), tx(Txt::FmtNext), nx->label.c_str(), nx->label.size() > 18 ? "..." : "");
                    snprintf(nextTip, sizeof(nextTip), tx(Txt::FmtTipMilestoneNext), nx->lead, nx->label.c_str(),
                             keyDisplayName(keybindings[KB_MILESTONE_NEXT].key));
                    if (chipButton("FollowMsNextBtn", nextLab, hovFollowMsNext, nextTip))
                        dir = 1;
                }
                followMsDir = dir; // applied after the layout (it rewrites followLabel, which Clay still holds)
            }
        }
        if (chipButton("FollowStayBtn", tx(Txt::BtnStayHere), hovFollowStay, stayTip))
            stopFollowHere();
        if (chipButton("FollowExitBtn", tx(Txt::BtnExit), hovFollowExit, tx(Txt::TipExitFollow)))
            stopFollow(true);
    }
    captureLaidOut(ui, CLAY_ID("FollowHud"), inp.screenW * 0.5f - 250.0f, 12.0f, 500.0f, 34.0f);
    if (followMsDir != 0)
    {
        std::string m;
        const bool ok = missionJump(followMission_.s, followMsDir, -1, m);
        snprintf(screenshotToastText, sizeof(screenshotToastText), "%s", m.c_str());
        screenshotToastTimer = ok ? 2.5f : 3.0f;
        screenshotToastWarn = !ok;
        followMission_.wall = -1e300;
    }
}

// ─── buildTraceButton ────────────────────────────────────────────────────────
// "Trace pass" for the selected satellite — an icon (pixel--trace.png) + label in its floating panel,
// and in the corner chip when it is out of view or too faint to draw (the trace then finds its pass or
// its next one). Shown for every satellite: when one can't be traced (legacy type, ground-site aim) the
// window says why.
void SatelliteSim::buildTraceButton(const UIInput &inp, UIRenderer &ui, int idx)
{
    if (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size() || selIsTransient())
        return; // a rocket or a fireball has no pass to trace
    if (buildSelActionButton(inp, ui, idx * 4 + 2, tx(Txt::BtnTracePass), kIconTrace, false, hovSelTraceBtn))
        computeSelectedTrace();
}

// ─── buildTrackButton ────────────────────────────────────────────────────────
// "Track" (pixel--track.png, a sight reticle) beside "Trace pass" for the selected satellite: lock the
// CAMERA onto it and keep it centred as it crosses the sky — the observer stays where it is (unlike
// Go to, which moves it) and the wheel still zooms. A toggle: the button stays lit while the lock is
// on, and clicking it again looks away. Any satellite works (no geometry model needed) — what is
// tracked is the satellite itself, and the reticle + the out-of-view chip say where it is. The lock is
// released by the `camera` command, by deselecting, by selecting a planet and by starting or leaving Go to. During a
// ride with another object it aims from there (trackToggle); the tooltip says so.
void SatelliteSim::buildTrackButton(const UIInput &inp, UIRenderer &ui, int idx)
{
    const bool baseSel = selectedSatIndex < 0 && (selectedMoonBase >= 0 || selectedMoon); // a Moon-base glint (2026-10-28), the Moon (2026-12-15)
    if (!baseSel && (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size()))
        return;
    if (buildSelActionButton(inp, ui, idx * 4 + 3, tx(Txt::BtnTrack), kIconTrack, trackShownOn(), hovSelTrackBtn,
                             rideSelectionIsOther() ? rideAimTip() : nullptr))
        trackToggle();
}

// ─── buildResizableWindow ───────────────────────────────────────────────────
// Shared window frame: title bar (drag + optional close), 8-direction edge/corner
// resize (via UIRenderer::updateWindowChrome), subtle bevel border. `buildBody`
// declares the content — settings' tab strip + content, or view-controls' plain
// scroll list. One implementation instead of two near-duplicate windows.
bool SatelliteSim::buildResizableWindow(const UIInput &inp, UIRenderer &ui, WindowChrome &chrome,
                                        int winId, const char *title, bool closable, bool &hovCloseFlag,
                                        float defaultX, float defaultY,
                                        float minW, float minH, float maxW, float maxH,
                                        const std::function<void()> &buildBody,
                                        const std::function<void()> &titleExtras, bool titleHighlight)
{
    if (!chrome.open)
        return false;

    // No window is ever larger than the screen (2026-10-21, low resolutions): the maximum AND the minimum are capped at
    // the screen less a margin, so a window opened, or kept open, on a smaller window / after a resolution change
    // shrinks to fit (its content scrolls) and stays on screen.
    if (inp.screenW > 64.0f && inp.screenH > 64.0f)
    {
        const float scrW = inp.screenW - 2.0f * kWinScreenMargin, scrH = inp.screenH - 2.0f * kWinScreenMargin;
        maxW = std::min(maxW, scrW);
        maxH = std::min(maxH, scrH);
        minW = std::min(minW, maxW);
        minH = std::min(minH, maxH);
    }
    if (chrome.x < 0.0f)
    {
        chrome.x = defaultX;
        chrome.y = defaultY;
    }
    const bool onPhone = phone::active();
    if (onPhone)
    {
        if (!phoneWindowRect(chrome))
            return false;
    }
    else
        ui.updateWindowChrome(chrome, inp, minW, minH, maxW, maxH);
    // updateWindowChrome clamps while resizing; a minimum can also grow while the window is open (the
    // settings window's follows uiScale), so enforce the limits every frame.
    if (!onPhone)
    {
    chrome.w = std::clamp(chrome.w, minW, std::max(minW, maxW));
    chrome.h = std::clamp(chrome.h, minH, std::max(minH, maxH));
    }
    chrome.x = std::clamp(chrome.x, 0.0f, std::max(0.0f, inp.screenW - chrome.w));
    chrome.y = std::clamp(chrome.y, 0.0f, std::max(0.0f, inp.screenH - chrome.h));

    bool justClosed = false;
    // The title is ELLIPSIZED to the room left of the title-bar icons and the close button (2026-10-21 QA: a long
    // name such as "SpaceX Starmind - sun-synchronous X-ring #..." ran under the icons — the clipped GROW box still
    // took the unwrapped text's width as its minimum). The extras' width is last frame's laid-out one.
    const float closeSzT = onPhone ? 44.0f : closable ? std::max(24.0f, (float)fs(12) + 12.0f) : 0.0f;
    float extrasW = 0.0f;
    if (titleExtras)
    {
        const Clay_ElementData ed = Clay_GetElementData(CLAY_IDI("GenWinTitleExtras", winId));
        if (ed.found)
            extrasW = ed.boundingBox.width;
    }
    const float titleRoom = std::max(20.0f, chrome.w - 28.0f - closeSzT - extrasW - 8.0f);
    const char *titleShown = title;
    {
        const float fpx = (float)fs(16);
        const int len = (int)strlen(title);
        if (ui.textAdvance(title, len, fpx) > titleRoom && winId >= 0 && winId < 32)
        {
            const float dotsW = ui.textAdvance("...", 3, fpx);
            int n = len;
            while (n > 0 && ui.textAdvance(title, n, fpx) + dotsW > titleRoom)
                --n;
            while (n > 0 && title[n - 1] == ' ')
                --n;
            winTitleBuf_[winId].assign(title, (size_t)n);
            winTitleBuf_[winId] += "...";
            titleShown = winTitleBuf_[winId].c_str();
        }
    }
    Clay_String titleStr{false, (int32_t)strlen(titleShown), titleShown};
    // The panel's alpha is the "Window opacity" setting (2026-10-20): the themes' 245 let a window under another show
    // through it.
    Clay_Color winBg = Pal::panelSolid;
    winBg.a = onPhone ? 255.0f : 255.0f * std::clamp(windowOpacity, 0.6f, 1.0f);
    if (onPhone) // the whole screen is the window's, the strips beside a notch too
    {
        CLAY(CLAY_ID("PhWinBack"), {.layout = {.sizing = {CLAY_SIZING_FIXED(inp.screenW), CLAY_SIZING_FIXED(inp.screenH)}},
                                    .backgroundColor = winBg,
                                    .floating = {.zIndex = 9, .attachTo = CLAY_ATTACH_TO_ROOT}}) {}
        ui.addMouseCaptureRect(0.0f, 0.0f, inp.screenW, inp.screenH);
    }

    CLAY(CLAY_IDI("GenWin", winId), {.layout = {
                                         .sizing = {CLAY_SIZING_FIXED(chrome.w), CLAY_SIZING_FIXED(chrome.h)},
                                         .padding = {0, 0, 0, 0},
                                         .childGap = 0,
                                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                     .backgroundColor = winBg,
                                     .cornerRadius = CLAY_CORNER_RADIUS(Style::windowCornerRadius),
                                     .floating = {.offset = {chrome.x, chrome.y}, .zIndex = 10, .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_CAPTURE, .attachTo = CLAY_ATTACH_TO_ROOT},
                                     .border = {.color = Style::borderColor, .width = CLAY_BORDER_ALL(Style::borderWidthPx)}})
    {
        // Title bar height follows the UI scale; the title never wraps (a wrapped title spilled below
        // the bar into the body) and is clipped short of the close button instead.
        const float titleBarH = onPhone ? 48.0f : std::max(36.0f, (float)fs(16) + 16.0f);
        CLAY(CLAY_IDI("GenWinTitleBar", winId), {.layout = {
                                                     .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(titleBarH)},
                                                     .padding = {(uint16_t)(onPhone ? 4 : 14), (uint16_t)(onPhone ? 8 : 14), 0, 0},
                                                     .childGap = (uint16_t)(onPhone ? 4 : 0),
                                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                                 .backgroundColor = Pal::titleBar,
                                                 .cornerRadius = {Style::windowCornerRadius, Style::windowCornerRadius, 0, 0}})
        {
            if (onPhone)
            {
                // Back (kIconAngleLeft), where the thumb expects it: out of the window, or out of a Settings tab to the list.
                if (phoneIconButton(inp, ui, "GenWinBack", winId, kIconAngleLeft, nullptr, 44.0f, 44.0f, false, true, 18.0f, true))
                {
                    if (winId == 0 && !phoneSettingsList())
                        phoneSettingsList(1);
                    else
                    {
                        chrome.open = false;
                        justClosed = true;
                    }
                }
            }
            else
            {
                bool n = Clay_Hovered();
                // Title-bar icons (Select / Go to on the satellite windows) are buttons drawn INSIDE
                // the bar: a click on one of them must not also start a window drag.
                const bool overExtra = viewTitleIconsHovered(winId);
                if (n && inp.lmbPressed && !hovCloseFlag && !overExtra)
                    chrome.dragging = true;
            }

            CLAY(CLAY_IDI("GenWinTitleText", winId), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}},
                                                      .clip = {.horizontal = true}})
            {
                CLAY_TEXT(titleStr, CLAY_TEXT_CONFIG({.textColor = titleHighlight ? Pal::reticule : Pal::textPrimary,
                                                      .fontSize = fs(16),
                                                      .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }

            if (titleExtras)
            {
                CLAY(CLAY_IDI("GenWinTitleExtras", winId), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                                                        .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                        .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    titleExtras();
                }
            }

            if (closable && !onPhone)
            {
                Clay_Color closeBg = hovCloseFlag ? Pal::closeBgHov : Pal::closeBgIdle;
                const float closeSz = std::max(24.0f, (float)fs(12) + 12.0f);
                CLAY(CLAY_IDI("GenWinCloseBtn", winId), {.layout = {
                                                             .sizing = {CLAY_SIZING_FIXED(closeSz), CLAY_SIZING_FIXED(closeSz)},
                                                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                         .backgroundColor = closeBg,
                                                         .cornerRadius = CLAY_CORNER_RADIUS(4)})
                {
                    bool n = Clay_Hovered();
                    sndRollover(n, hovCloseFlag);
                    sndClick(n, inp.lmbPressed);
                    hovCloseFlag = n;
                    if (hovCloseFlag && inp.lmbPressed)
                    {
                        chrome.open = false;
                        justClosed = true;
                    }
                    CLAY_TEXT(CLAY_STRING("X"),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12)}));
                }
            }
        }

        CLAY(CLAY_IDI("GenWinBody", winId), {.layout = {
                                                 .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            buildBody();
        }
    }

    return justClosed;
}

// ─── buildSettingsWindow ────────────────────────────────────────────────────
void SatelliteSim::buildSettingsWindow(const UIInput &inp, UIRenderer &ui)
{
    if (settingsChrome.w <= 0.0f || settingsChrome.h <= 0.0f)
    {
        // 720 x 480 (its 1080p size), within the screen (2026-10-21; its minimum, 420 tall, still applies).
        settingsChrome.w = winDefault(720.0f, 0.92f, inp.screenW);
        settingsChrome.h = winDefault(480.0f, 0.75f, inp.screenH);
    }
    float defaultX = (inp.screenW - settingsChrome.w) * 0.5f;
    float defaultY = (inp.screenH - settingsChrome.h) * 0.5f;
    // minW=680: the Photometry/Clouds sliders shrink responsively with the window
    // (settingsSliderWidth()) and only need ~500 (kSliderFixedLeft+kSliderFixedRight+
    // kSliderMinW), but the Controls tab's keybinding rows do NOT — each row is five
    // CLAY_SIZING_FIXED children (action label 130 + key readout 60 + rebind btn 120 +
    // gamepad readout 70 + gamepad rebind btn 90 = 470, +4 gaps*6 +8 padding = 502) that
    // Clay does not reflow/shrink, plus the 140px tab strip + 1px divider + 28px content
    // padding = ~671 total. 500 let a user resize below that and run those rows off the
    // right edge with no clip to catch it (SettingsContent's clip is vertical-only).
    // 680 covers Controls with a little slack; also clears the Display tab's preset
    // button row (kept single-line-safe by putting its own label on its own row above
    // the buttons — see buildSettingsDisplayTab).
    static char settingsTitleBuf[64];
    if (phone::active())
        snprintf(settingsTitleBuf, sizeof(settingsTitleBuf), "%s", phoneSettingsList() ? "Settings" : settingsTabName(settingsTabCanonical(settingsActiveTab)));
    else if (!settingsTitleBuf[0])
        snprintf(settingsTitleBuf, sizeof(settingsTitleBuf), "Settings"); // the version is in the HUD; the font is ASCII-only (no em dash)
    // The Controls rows scale with uiScale (buildSettingsControlsTab), so the minimum width does too —
    // at 2.0 the fixed 680 let the "Bind Pad" column run past the window's right edge.
    const float minW = std::min(680.0f * std::max(1.0f, uiScale / 1.5f), inp.screenW - 40.0f);
    bool justClosed = buildResizableWindow(inp, ui, settingsChrome, 0, settingsTitleBuf, true, hovSettingsClose,
                                           defaultX, defaultY, minW, 420.0f, std::max(1000.0f, minW), 820.0f,
                                           [&]()
                                           { buildSettingsTabbedBody(inp, ui); });
    if (justClosed)
        saveSettings();
}

// ─── buildSettingsTabbedBody ────────────────────────────────────────────────
// The settings window's body: left tab strip + scrollable content for the active tab.
void SatelliteSim::buildSettingsTabbedBody(const UIInput &inp, UIRenderer &ui)
{
    static_assert(sizeof(hovTab) / sizeof(hovTab[0]) == kSettingsTabCount, "hovTab[] is indexed by tab");
    settingsActiveTab = settingsTabCanonical(settingsActiveTab); // tabs folded into others (Ocean, Night lights, Atmosphere, Beams)
    // A phone: the strip is a page of its own (search, then the tabs), and a tab the next one; the title's arrow goes back.
    // With a query in the search box the matches stand in the tabs' place.
    const bool onPhone = phone::active();
    if (settingsActiveTab == 12 && weatherSettingsHidden())
        settingsActiveTab = 4, phoneSettingsList(1);
    const bool phList = onPhone && phoneSettingsList(), phFind = phList && !search_.words.empty();
    if (!onPhone || phList)
    // A scroll view of its own (2026-10-03): with the headings and the advanced tabs the strip is taller than a short
    // window, and an unclipped strip stretched the window's body — the tabs and the content spilled below its edge.
    CLAY(CLAY_ID("SettingsTabStrip"), {.layout = {
                                           .sizing = {onPhone ? CLAY_SIZING_FIXED(settingsChrome.w) : CLAY_SIZING_FIXED(140), CLAY_SIZING_GROW(0)},
                                           .padding = {(uint16_t)(onPhone ? 14 : 8), (uint16_t)(onPhone ? 14 : 6), 10, 10},
                                           .childGap = 2,
                                           .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                       .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
    {
        // UC1 settings restructure: the Clouds/Ocean/Terrain/Aurora/Beams tabs are ~46 developer
        // sliders — hidden behind Display > "Show advanced settings" so a new user's front door
        // is the preset selector, not a wall of tuning knobs. hovTab[]/settingsActiveTab still
        // index by the tab's real (unchanged) id even while its button is skipped here, so
        // nothing about the other tabs' state needs remapping.
        // ── Search (2026-10-28): the query filters every tab's rows as it is typed (buildSettingsSearchBody) ──
        const Clay_ElementId searchId = CLAY_ID("SettingsSearch");
        auto clearSearch = [&]()
        {
            search_.query.clear();
            if (textEdit_.id == searchId.id)
                textEdit_.id = 0;
            if (textEdit_.doneId == searchId.id)
                textEdit_.doneId = 0;
        };
        if (searchClickPending_ >= 0) // a tab link in last frame's results
        {
            phoneSettingsList(0);
            settingsActiveTab = searchClickPending_;
            if (settingsTabIsAdvanced(searchClickPending_))
                showAdvancedSettings = true;
            searchClickPending_ = -1;
            clearSearch();
        }
        CLAY(CLAY_ID("SettingsSearchLbl"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 2, 0, 2}}})
        {
            CLAY_TEXT(txc(Txt::NoteSearch), CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        textField(inp, ui, searchId, search_.query, onPhone ? phoneContentW() : 124.0f, onPhone ? 13 : 11,
                  "Search settings across all tabs (Esc or Clear to exit)", 48);
        {
            // Live: the box's text while it is focused, the committed query otherwise.
            const std::string &live = textEdit_.id == searchId.id ? textEdit_.buf : search_.query;
            search_.words.clear();
            std::string w;
            for (size_t i = 0; i <= live.size(); ++i)
            {
                const char c = i < live.size() ? (char)std::tolower((unsigned char)live[i]) : ' ';
                if (c == ' ')
                {
                    if (!w.empty())
                        search_.words.push_back(w);
                    w.clear();
                }
                else
                    w += c;
            }
            size_t total = 0;
            for (const std::string &s : search_.words)
                total += s.size();
            if (total < 2) // one letter matches nearly every row
                search_.words.clear();
        }
        if (!search_.words.empty() || !search_.query.empty())
        {
            if (uiButton(inp, ui, "SettingsSearchClear", 0, tx(Txt::BtnClear), tx(Txt::TipBackToTheTab)))
                clearSearch();
        }
        CLAY(CLAY_ID("SettingsSearchGap"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(4)}}}) {}
        if (phFind)
            buildSettingsSearchBody(inp, ui);
        else for (int oi = 0; oi < (int)(sizeof(kSettingsStrip) / sizeof(kSettingsStrip[0])); ++oi)
        {
            const int ti = kSettingsStrip[oi];
            if (ti < 0)
            {
                // A heading, shown when the next tab under it is (RENDERING is all advanced tabs).
                const int next = oi + 1 < (int)(sizeof(kSettingsStrip) / sizeof(kSettingsStrip[0])) ? kSettingsStrip[oi + 1] : -1;
                if (next < 0 || (settingsTabIsAdvanced(next) && !showAdvancedSettings))
                    continue;
                const char *h = tx(kSettingsStripHeadingText[-ti - 1]);
                CLAY(CLAY_IDI("SettingsTabHeading", -ti), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                      .padding = {8, 8, (uint16_t)(oi == 0 ? 2 : 12), 3}}})
                {
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(h), h}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
                continue;
            }
            bool isAdvancedTab = settingsTabIsAdvanced(ti);
            if (isAdvancedTab && !showAdvancedSettings)
                continue;
            if (onPhone && ti == 2)
                continue; // Controls: keys and a gamepad (the look speed is on the View page)
            if (ti == 12 && weatherSettingsHidden())
                continue;
            bool active = search_.words.empty() && (settingsActiveTab == ti || (ti == 2 && settingsActiveTab == 3));
            Clay_Color tabBg = active ? Pal::btnAccent : (hovTab[ti] ? Pal::btnHover : Clay_Color{0, 0, 0, 0});
            CLAY(CLAY_IDI("SettingsTab", ti), {.layout = {
                                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(onPhone ? 48.0f : 26.0f)},
                                                   .padding = {(uint16_t)(onPhone ? 12 : 8), 8, 0, 0},
                                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}},
                                               .backgroundColor = tabBg,
                                               .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovTab[ti]);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed)
                {
                    settingsActiveTab = ti;
                    phoneSettingsList(0);
                    clearSearch(); // a tab ends the search
                }
                hovTab[ti] = n;
                Clay_String tabStr{false, (int32_t)strlen(settingsTabName(ti)), settingsTabName(ti)};
                // greyed: nothing in it draws on this tier (Weather; and Clouds, 2026-11-22: Planetarium has no flat
                // cloud layer any more, so no cloud setting draws anything without the volumetric clouds)
                const bool offTab = (ti == 12 && weatherUnavailable()) || (ti == 6 && cloudsNotDrawn());
                CLAY_TEXT(tabStr, CLAY_TEXT_CONFIG({.textColor = active ? Pal::textPrimary : offTab ? Pal::textHint : Pal::volLabel,
                                                    .fontSize = fs(onPhone ? 14 : 12)}));
            }
        }
    }

    if (phList)
        return;
    if (!onPhone)
        ui.scrollbar(CLAY_ID("SettingsTabStrip"));

    if (!onPhone)
    CLAY(CLAY_ID("SettingsTabDivider"), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0)}},
                                         .backgroundColor = Pal::divider}) {}

    CLAY(CLAY_ID("SettingsContent"), {.layout = {
                                          .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                          .padding = {14, 20, 10, 10}, // right: room for the scrollbar (kSliderFixedRight counts it)
                                          .childGap = 4,
                                          .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                      .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
    {
        // A query: every tab's matching rows (Settings search); else the active tab.
        if (!search_.words.empty())
            buildSettingsSearchBody(inp, ui);
        else
            buildSettingsTabBody(inp, ui, settingsActiveTab);
    }
    ui.scrollbar(CLAY_ID("SettingsContent"));
}

// One tab's body: the strip's active tab, or each tab in turn for Settings search.
void SatelliteSim::buildSettingsTabBody(const UIInput &inp, UIRenderer &ui, int tab)
{
    switch (tab)
    {
    case 0:
        buildSettingsConstellationsTab(inp, ui);
        break;
    case 1:
        buildSettingsSoundTab(inp, ui);
        break;
    case 2:
        buildSettingsControlsTab(inp, ui);
        break;
    case 3: // Camera: folded into Controls (2026-10-03)
        buildSettingsControlsTab(inp, ui);
        break;
    case 4:
        buildSettingsDisplayTab(inp, ui);
        break;
    case 5:
        buildSettingsPhotometryTab(inp, ui);
        break;
    case 6:
        if (cloudsNotDrawn() && !searchActive())
        {
            // Planetarium: no cloud is drawn without the volumetric clouds (the rows still edit settings). Not on
            // Potato, whose own shader keeps a flat deck.
            CLAY(CLAY_ID("CloudsTabOffNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                          .padding = {8, 8, 6, 6}},
                                               .backgroundColor = Pal::rowHighlight,
                                               .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                CLAY_TEXT(txc(liteMode ? Txt::LiteCloudsNote : phoneProtoClouds ? Txt::PhCloudsNoWeather : phone::active() ? Txt::PhNoClouds : Txt::NoteCloudsTabOff),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
            }
        }
        buildSettingsCloudsTab(inp, ui);
        break;
    case 7:
        buildSettingsOceanTab(inp, ui);
        break;
    case 8:
        buildSettingsTerrainTab(inp, ui);
        break;
    case 9:
        buildSettingsAuroraTab(inp, ui);
        break;
    case 10:
        buildSettingsBeamsTab(inp, ui);
        break;
    case 11:
        buildSettingsAttributionsTab(inp, ui);
        break;
    case 12:
        if (weatherUnavailable() && !searchActive())
        {
            // Planetarium / Potato: nothing here draws without the volumetric clouds (the rows still edit settings).
            CLAY(CLAY_ID("WxTabOffNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                      .padding = {8, 8, 6, 6}},
                                           .backgroundColor = Pal::rowHighlight,
                                           .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                CLAY_TEXT(txc(liteMode ? Txt::LiteCloudsNote : phoneProtoClouds ? Txt::PhCloudsNoWeather : phone::active() ? Txt::PhNoClouds : Txt::NoteWeatherTabOff),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
            }
        }
        buildSettingsWeatherTab(inp, ui);
        break;
    case 13:
        buildSettingsNightLightsTab(inp, ui);
        break;
    case 14:
        buildSettingsPerformanceTab(inp, ui);
        break;
    case 15:
        buildSettingsLaunchesTab(inp, ui);
        break;
    case 16:
        buildSettingsSkyTab(inp, ui);
        break;
    }
}

// ─── buildSettingsLaunchesTab ────────────────────────────────────────────────
// "Launches" (2026-10-21, issue 20261021_175638): the Missions window's Controls tab, given a place here. The
// graphics first (rockets and exhaust with the exhaust
// sliders, debris and re-entries: how it looks), then the simulation (LAUNCHES, THE SUN'S FURY: what happens).
// settings.json keys unchanged (launches.*, kessler.*).
void SatelliteSim::buildSettingsLaunchesTab(const UIInput &inp, UIRenderer &ui)
{
    // The graphics first (the issue: "primarily the graphics related settings"; the exhaust sliders are what gets
    // tuned), then what happens.
    if (!launchPlumesDrawn() && !phonePlumesWanted() && !searchActive())
    {
        // Planetarium / Potato (2026-11-22): no exhaust plume is built or drawn there (the rows still edit settings).
        CLAY(CLAY_ID("LaunchPlumesOffNote"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                         .padding = {8, 8, 6, 6}},
                                              .backgroundColor = Pal::rowHighlight,
                                              .cornerRadius = CLAY_CORNER_RADIUS(4)})
        {
            CLAY_TEXT(txc(phone::active() ? Txt::PhNoPlumes : Txt::NoteLaunchPlumesOff),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textWarn, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
        }
    }
    buildLaunchGraphicsSection(inp, ui);
    if (!phone::active()) buildKesslerGraphicsSection(inp, ui);
    buildLaunchSettingsSection(inp, ui);
    if (!phone::active()) buildKesslerSettingsSection(inp, ui);
}

// ─── buildSettingsSkyTab (2026-10-28, issue 20261028_222345) ──────────────────
// What is in the sky besides the satellites: the stars (the naked-eye limit, Betelgeuse), the planets (out of the
// Constellations tab), the Moon (out of Photometry), comets, meteors, the Moon-base glints and the refraction and
// mirages; since 2026-10-30 also the Milky Way, seeing, the scattering, airglow and the aurora. Slots 400-413 of
// the shared slider arrays.
void SatelliteSim::buildSettingsSkyTab(const UIInput &inp, UIRenderer &ui)
{
    if (uiFold(inp, "SkySec", 9, tx(Txt::SecEvents)))
        uiToggleRow(inp, ui, "SkyEventWins", 0, tx(Txt::LblEventWindows), eventWinEnabled, tx(Txt::TipEventWindows));
    if (uiFold(inp, "SkySec", 0, tx(Txt::SecStars)))
    {
        uiToggleRow(inp, ui, "SkyStarLimit", 0, tx(Txt::LblFaintStarsOnlyUnderDarkSkies), starSkyLimit,
                    tx(Txt::TipEachStarIsDrawnOnlyIf));
        {
            CloudSlider st[] = {
                {tx(Txt::SldNakedEyeLimitBoostMag), &starLimitBoost, -2.0f, 3.0f, 0.1f, "%.1f", 400},
                {tx(Txt::SldDarkSkyExtraStarsMag), &starDarkExtraMag, 0.0f, 3.0f, 0.1f, "%.1f", 401},
            };
            buildCloudSliderRows(inp, ui, st, 2, false);
        }
        uiToggleRow(inp, ui, "SkySupernova", 0, tx(Txt::LblBetelgeuseSupernova20411225), supernovaEnabled,
                    tx(Txt::TipTheScriptedSupernovaBrighterThanThe));
        uiToggleRow(inp, ui, "SkyBetelVar", 0, tx(Txt::LblBetelgeuseVaries), betelgeuseVariable,
                    tx(Txt::TipBeforeTheSupernovaIts416Day));

        // ── Planets ────────────────────────────────────────────────────────────
        // Same ON/OFF toggle-row pattern as the constellation list above — no new UI pattern
        // invented (RELEASE_v1_1_PLAN.md follow-up, session 30). A global "Show planets" toggle
        // sits above the per-planet rows; per-planet rows still work when the global is off (so
        // preferences survive), they're just moot until it's back on.
    }

    if (uiFold(inp, "SkySec", 1, tx(Txt::SecPlanets)))
    {
        uiToggleRow(inp, ui, "ShowPlanetsBtn", 0, tx(Txt::LblShowPlanets), showPlanets, tx(Txt::TipEachPlanetBelowKeepsItsOwn));
        uiToggleRow(inp, ui, "PlanetDiscsBtn", 0, tx(Txt::LblResolvedPlanetDiscs), planetDiscs,
                    tx(Txt::TipZoomedInAPlanetBecomesIts));
        {
            CloudSlider pg[] = {{"Planet disc brightness (x)", &planetDiscGain, 0.1f, 5.0f, 0.05f, "%.2f", 402}};
            buildCloudSliderRows(inp, ui, pg, 1, false);
        }
        for (int pi = 0; pi < kPlanetCount; ++pi)
        {
            if (!searchRow(CLAY_IDI("PlanetRow", pi).id, kPlanetNames[pi]))
                continue;
            bool hov = hovPlanetBtn[pi];
            Clay_Color rowBg = planetEnabled[pi] ? Pal::rowEnabled : Pal::rowDisabled;
            CLAY(CLAY_IDI("PlanetRow", pi), {.layout = {
                                                 .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(touchMin(24))},
                                                 .padding = {4, 4, (uint16_t)(phone::active() ? 0 : 3), (uint16_t)(phone::active() ? 0 : 3)},
                                                 .childGap = 6,
                                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                             .backgroundColor = rowBg,
                                             .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                Clay_Color btnBg = planetEnabled[pi] ? Pal::btnAccent : (hov ? Pal::btnAccentHv : Pal::btnIdle);
                CLAY(CLAY_IDI("PlanetBtn", pi), {.layout = {
                                                     .sizing = {CLAY_SIZING_FIXED(touchMin(30)), CLAY_SIZING_FIXED(touchMin(18))},
                                                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                 .backgroundColor = btnBg,
                                                 .cornerRadius = CLAY_CORNER_RADIUS(3)})
                {
                    bool n = Clay_Hovered();
                    sndRollover(n, hov);
                    sndClick(n, inp.lmbPressed);
                    hovPlanetBtn[pi] = n;
                    if (hov && inp.lmbPressed)
                        planetEnabled[pi] = !planetEnabled[pi];
                    CLAY_TEXT(planetEnabled[pi] ? txc(Txt::NoteOn) : txc(Txt::NoteOff),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(10)}));
                }
                CLAY(CLAY_IDI("PlanetName", pi), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                {
                    Clay_String nameStr{false, (int32_t)strlen(kPlanetNames[pi]), kPlanetNames[pi]};
                    CLAY_TEXT(nameStr, CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
                }
            }
        }
    }

    if (uiFold(inp, "SkySec", 2, tx(Txt::SecTheMoon)))
    {
        {
            // Moved from Photometry's EXPOSURE AND MOON (2026-10-28); slots and keys unchanged (clouds.moon_size ...).
            CloudSlider mn[] = {
                // The Moon is a body at its true distance; 1 = its real size (within a few degrees of the Sun it is always
                // drawn at its true size, so eclipses are right).
                {tx(Txt::SldMoonSizeXReal), &moonSizeScale, 0.25f, 4.0f, 0.05f, "%.2f", 220},
                // The disc's relief (2026-10-27): x the LOLA heights (0 = the smooth sphere), and the heightfield's cast
                // shadows near the terminator (crater floors, mountain shadows).
                {tx(Txt::SldMoonReliefXLolaHeights), &moonRelief, 0.0f, 4.0f, 0.05f, "%.2f", 355},
                {tx(Txt::SldMoonShadows01), &moonShadows, 0.0f, 1.0f, 1.0f, "%.0f", 356},
            };
            buildCloudSliderRows(inp, ui, mn, (int)(sizeof(mn) / sizeof(mn[0])));
        }
        uiToggleRow(inp, ui, "SkyMoonBases", 0, tx(Txt::LblMoonBaseGlints), moonBaseGlints,
                    tx(Txt::TipTheLunarBasesSolarArraysMirroring));
        {
            CloudSlider mb[] = {
                {tx(Txt::SldMoonBaseArrayErrorsX), &moonBaseJitter, 0.0f, 5.0f, 0.05f, "%.2f", 408},
                {tx(Txt::SldMoonBaseEventLimitMag), &moonBaseMagLimit, -5.0f, 8.0f, 0.25f, "%.2f", 409},
            };
            buildCloudSliderRows(inp, ui, mb, 2, false);
        }
    }

    if (uiFold(inp, "SkySec", 3, tx(Txt::SecComets)))
    {
        uiToggleRow(inp, ui, "SkyComets", 0, tx(Txt::LblComets), cometsEnabled, tx(Txt::TipTheGreatCometOf2041And));
        if (uiToggleRow(inp, ui, "SkyCometsMinor", 0, tx(Txt::LblMinorComets), cometsMinor,
                        tx(Txt::TipAFewFaintCometsAYear)))
            cometsRefreshCatalog((double)simDayJ2000 * 86400.0 + simSecInDay, true);
        uiToggleRow(inp, ui, "SkyCometTails", 0, tx(Txt::LblCometTails), cometTailsEnabled, tx(Txt::TipTheDustAndIonTailsComets));
        {
            CloudSlider cm[] = {
                {tx(Txt::SldCometTailBrightnessXPhysical), &cometTailGain, 0.0f, 10.0f, 0.05f, "%.2f", 403},
                {tx(Txt::SldCometTailDisplayX), &cometTailGainDisplay, 0.0f, 10.0f, 0.05f, "%.2f", 404},
            };
            buildCloudSliderRows(inp, ui, cm, 2, false);
        }
    }

    if (uiFold(inp, "SkySec", 4, tx(Txt::SecMeteors)))
    {
        uiToggleRow(inp, ui, "SkyMeteors", 0, tx(Txt::LblMeteors), meteorsEnabled, tx(Txt::TipTheAnnualShowersAndTheSporadic));
        {
            CloudSlider me[] = {
                {tx(Txt::SldMeteorRateX), &meteorRateGain, 0.0f, 20.0f, 0.1f, "%.1f", 405},
                {tx(Txt::SldFireballRateX), &meteorFireballGain, 0.0f, 20.0f, 0.1f, "%.1f", 406},
                {tx(Txt::SldMeteorTrainDurationX), &meteorTrainDuration, 0.0f, 2.0f, 0.05f, "%.2f", 407},
            };
            buildCloudSliderRows(inp, ui, me, 3, false);
        }
    }

    if (uiFold(inp, "SkySec", 5, tx(Txt::SecRefractionAndMirages)))
    {
        uiToggleRow(inp, ui, "SkyRefraction", 0, tx(Txt::LblRefraction), refrEnabled,
                    tx(Txt::TipTheAirBendsTheSunThe));
        {
            CloudSlider rf[] = {
                {tx(Txt::SldMirageStrengthX), &refrMirage, 0.0f, 5.0f, 0.05f, "%.2f", 410},
                // (411, the turbulence's strength, moved to the "Seeing" fold with its size and speed, 2026-11-03.)
                {tx(Txt::SldDispersionGreenRimX), &refrDispersion, 0.0f, 10.0f, 0.1f, "%.1f", 412},
                {tx(Txt::SldSunDiscBrightnessX), &sunDiscGain, 0.0f, 10.0f, 0.05f, "%.2f", 413},
                // The disc's drawn size, x its true radius (2026-11-18, issue 20261118_182727: 1 by default, like the
                // Moon's; it was a fixed ~1.5x). Near the Moon it is always the true size, so eclipses are right.
                {tx(Txt::SldSunSizeXReal), &sunSizeScale, 0.25f, 4.0f, 0.05f, "%.2f", 627},
            };
            buildCloudSliderRows(inp, ui, rf, (int)(sizeof(rf) / sizeof(rf[0])), false);
        }
    }

    // 2026-10-30 (issue 20261029_205641): the rest of the natural sky, folded like the Clouds tab's sections: the
    // dark-sky gate, the Milky Way and its zoomed star clouds, seeing (these were Photometry's), the scattering,
    // airglow / zodiacal light and the aurora (these were the Atmosphere tab's).
    buildSettingsPhotometryRows(inp, ui, 1);
    buildSettingsAuroraTab(inp, ui);
}

// ─── buildSettingsConstellationsTab ─────────────────────────────────────────
// Grouped by kind (2026-10-20, issue 20261020_190331): broadband mega-constellations, stations and depots, orbital
// data centers, reflectors, the GEO belt, science, the 2020 benchmark shells, debris. Each group folds and has
// ON / HLT for every entry in it; an entry of one satellite (a station) has Select / Go to; a List entry (the GEO
// belt) opens a searchable, paged list of its named members with Select / Go to each. Rows are one per roster
// ENTRY, never one per member: an entry is one Show / Highlight bit (GpuSatTypeHeader::constEnabled, up to 256).
void SatelliteSim::buildSettingsConstellationsTab(const UIInput &inp, UIRenderer &ui)
{
    if (phone::active() && !searchActive())
    {
        phonePageConstellations(inp, ui);
        return;
    }
    constUiText_.clear(); // Clay keeps pointers into these until the frame is recorded
    auto kitStr = [](const char *s) { return Clay_String{false, (int32_t)strlen(s), s}; };
    auto keep = [&](std::string s) -> const char * {
        constUiText_.push_back(std::move(s));
        return constUiText_.back().c_str();
    };
    // A fixed-width toggle pill (ON / HLT / SEL / GO / LIST), hover kept in uiHov_ by its id.
    auto pill = [&](const char *key, int idx, const char *label, Clay_Color bg, Clay_Color bgHv, const char *tip,
                    float w = 30.0f, bool enabled = true) -> bool {
        const Clay_ElementId id = CLAY_SIDI(kitStr(key), (uint32_t)idx);
        const bool hovPrev = enabled && uiHov_[id.id];
        bool clicked = false;
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(18)},
                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = !enabled ? Pal::rowDisabled : hovPrev ? bgHv : bg,
                  .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            const bool n = Clay_Hovered();
            if (enabled)
            {
                uiHovRoll(id.id, n);
                sndClick(n, inp.lmbPressed);
                clicked = n && inp.lmbPressed;
            }
            if (tip)
                ui.tooltip(inp, n, tip, fs(11));
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = enabled ? Pal::textPrimary : Pal::textHint,
                                                       .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        return clicked;
    };
    auto text = [&](Clay_ElementId id, const char *s, float w, Clay_Color col, int size, bool right = false) {
        CLAY(id, {.layout = {.sizing = {w > 0.0f ? CLAY_SIZING_FIXED(w) : CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .childAlignment = {.x = right ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT}},
                  .clip = {.horizontal = true}})
        {
            CLAY_TEXT(kitStr(s), CLAY_TEXT_CONFIG({.textColor = col, .fontSize = fs(size), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    };
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    auto gone = [&](int sat) { return kesslerEnabled && sat >= 0 && sat < (int)activeSatCount && rosterFateAt((uint32_t)sat, tNow) >= 2; };
    int actSel = -1, actGo = -1; // applied after the layout below

    uiSection("ConstSec", 0, tx(Txt::SecConstellations));
    // The roster sets (2026-11-30): the main roster and each file of constellation_sets/. One is flown at a time; a
    // click swaps the whole roster at the top of the next frame (applyPendingRosterSet -> rosterSet).
    if (rosterSets_.size() > 1 && !searchActive())
    CLAY(CLAY_ID("ConstSets"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                           .padding = {4, 4, 4, 2},
                                           .childGap = 6,
                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        text(CLAY_ID("ConstSetsLbl"), tx(Txt::LblRosterSet), 40, Pal::textHint, 10);
        const std::string &shown = pendingRosterSetValid_ ? pendingRosterSet_ : activeSet_;
        for (size_t si = 0; si < rosterSets_.size(); ++si)
        {
            const RosterSetInfo &rs = rosterSets_[si];
            const bool active = rs.id == shown;
            const Clay_ElementId id = CLAY_SIDI(kitStr("ConstSet"), (uint32_t)si);
            const bool hovPrev = uiHov_[id.id];
            CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIT(44), CLAY_SIZING_FIXED(18)},
                                 .padding = {8, 8, 0, 0},
                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                      .backgroundColor = active ? Pal::btnAccent : hovPrev ? Pal::btnHover : Pal::btnIdle,
                      .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool n = Clay_Hovered();
                uiHovRoll(id.id, n);
                sndClick(n, inp.lmbPressed);
                if (n && inp.lmbPressed && !active)
                {
                    pendingRosterSet_ = rs.id;
                    pendingRosterSetValid_ = true;
                }
                const char *count = rs.satellites >= 1000000 ? keep(std::string(uiKitStr("%.2fM", (double)rs.satellites / 1e6)))
                                                             : keep(std::to_string(rs.satellites));
                ui.tooltip(inp, n, keep(std::string(uiKitStr(tx(Txt::FmtRosterSetTip), rs.note.empty() ? rs.label.c_str() : rs.note.c_str(), count))),
                           fs(11));
                CLAY_TEXT(kitStr(rs.label.c_str()), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(10),
                                                                    .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
    }
    // The reference circles of the orbit lines (2026-11-30, SatelliteSimOrbitLines.cpp).
    if (!searchActive())
    CLAY(CLAY_ID("ConstRefLines"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                               .padding = {4, 4, 2, 2},
                                               .childGap = 6,
                                               .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                               .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        text(CLAY_ID("ConstRefLbl"), tx(Txt::LblOrbitRefLines), 40, Pal::textHint, 10);
        if (pill("ConstRefTerm", 0, tx(Txt::BtnTerminator), orbitShowTerminator ? Pal::btnAccent : Pal::btnIdle, Pal::btnHover,
                 tx(Txt::TipTerminatorLine), 76))
            orbitShowTerminator = !orbitShowTerminator;
        if (pill("ConstRefEq", 0, tx(Txt::BtnEquator), orbitShowEquator ? Pal::btnAccent : Pal::btnIdle, Pal::btnHover,
                 tx(Txt::TipEquatorLine), 60))
            orbitShowEquator = !orbitShowEquator;
    }
    // Column header over the buttons: Show / Highlight / actions, the name, the satellite count.
    if (!searchActive())
    CLAY(CLAY_ID("ConstHeader"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                             .padding = {4, 4, 4, 0},
                                             .childGap = 6,
                                             .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        text(CLAY_ID("ConstHdrShow"), "Show", 30, Pal::textHint, 10);
        text(CLAY_ID("ConstHdrHlt"), "Hlt", 30, Pal::textHint, 10);
        text(CLAY_ID("ConstHdrOrb"), "Orbit", 30, Pal::textHint, 10);
        text(CLAY_ID("ConstHdrView"), "Actions", 84, Pal::textHint, 10);
        text(CLAY_ID("ConstHdrName"), "Name", 0.0f, Pal::textHint, 10);
        text(CLAY_ID("ConstHdrCount"), "Count", 64, Pal::textHint, 10, true);
    }

    // Groups in a fixed order; a category nobody listed here goes after them, in roster order.
    static const char *kOrder[] = {tx(Txt::LblBroadband), "Stations", "Orbital data centers", "Reflectors", "GEO",
                                   "Science", "Benchmarks", "Debris", "Other"};
    static const char *kTitles[] = {tx(Txt::OptBroadbandConstellations), tx(Txt::OptStationsAndDepots), tx(Txt::OptOrbitalDataCenters),
                                    tx(Txt::OptReflectors), tx(Txt::OptGeostationaryBelt), tx(Txt::OptScience), tx(Txt::OptBenchmarkShells2020),
                                    tx(Txt::OptDebris), tx(Txt::OptOther)};
    std::vector<std::string> cats(std::begin(kOrder), std::end(kOrder));
    std::vector<std::vector<int>> groups(cats.size());
    const int nConst = std::min((int)constellations.size(), (int)kMaxConstellationBits);
    for (int ci = 0; ci < nConst; ++ci)
    {
        const std::string cat = constCategoryOf(constellations[ci]);
        size_t g = 0;
        while (g < cats.size() && cats[g] != cat)
            ++g;
        if (g == cats.size())
        {
            cats.push_back(cat);
            groups.emplace_back();
        }
        groups[g].push_back(ci);
    }
    auto countOf = [&](int ci) -> long long {
        if (ci == kDebrisConst) // Kessler fragments: none in the roster; the live count of drawn records
            return kesslerStateCached()["now"]["fragments"].get<long long>();
        return (long long)constellations[ci].orbitCount;
    };
    auto fmtCount = [&](long long n) {
        if (n >= 1000000)
            return keep(std::string(uiKitStr("%.2fM", (double)n / 1e6)));
        if (n >= 100000)
            return keep(std::string(uiKitStr("%.0fk", (double)n / 1e3)));
        return keep(std::to_string(n));
    };

    for (size_t g = 0; g < cats.size(); ++g)
    {
        if (groups[g].empty())
            continue;
        const std::string &cat = cats[g];
        auto openIt = constGroupOpen_.find(cat);
        const bool open = openIt == constGroupOpen_.end() ? false : openIt->second; // folded at first: the groups are the overview
        int nOn = 0, nHlt = 0;
        long long total = 0;
        for (int ci : groups[g])
        {
            nOn += constellations[ci].enabled ? 1 : 0;
            nHlt += constellations[ci].highlight ? 1 : 0;
            total += countOf(ci);
        }
        const int n = (int)groups[g].size();
        const char *title = g < std::size(kTitles) ? kTitles[g] : keep(cat);
        // Settings search: the group's title is a heading over its matching entries (all of them if it matches).
        if (searchActive())
            searchSection(title);
        // ── Group header ────────────────────────────────────────────
        else
        CLAY(CLAY_IDI("ConstGrp", (int)g), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(26)},
                                                      .padding = {4, 4, 4, 4},
                                                      .childGap = 6,
                                                      .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                      .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                           .backgroundColor = Pal::sectionHdr,
                                           .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            const bool allOn = nOn == n, allHlt = nHlt == n;
            if (pill("ConstGrpOn", (int)g, nOn == 0 ? tx(Txt::NoteOff) : allOn ? tx(Txt::NoteOn) : tx(Txt::BtnMix),
                     nOn == 0 ? Pal::btnIdle : allOn ? Pal::btnAccent : Pal::btnAccentHv, Pal::btnHover,
                     tx(Txt::TipShowOrHideEveryEntryIn)))
                for (int ci : groups[g])
                    constellations[ci].enabled = !allOn;
            if (pill("ConstGrpHlt", (int)g, tx(Txt::BtnHlt), nHlt == 0 ? Pal::btnIdle : allHlt ? Pal::btnHighlight : Pal::btnHighlightHv,
                     Pal::btnHover, tx(Txt::TipHighlightEveryEntryInThisGroup)))
                for (int ci : groups[g])
                    constellations[ci].highlight = !allHlt;
            {
                int nOrb = 0, nCan = 0;
                for (int ci : groups[g])
                {
                    nOrb += constellations[ci].orbitLines ? 1 : 0;
                    nCan += constellations[ci].rings.empty() ? 0 : 1;
                }
                const bool allOrb = nCan > 0 && nOrb >= nCan;
                if (pill("ConstGrpOrb", (int)g, tx(Txt::BtnOrb), nOrb == 0 ? Pal::btnIdle : allOrb ? Pal::btnAccent : Pal::btnAccentHv,
                         Pal::btnHover, tx(Txt::TipOrbitLinesGroup), 30.0f, nCan > 0))
                    for (int ci : groups[g])
                        constellations[ci].orbitLines = !allOrb && !constellations[ci].rings.empty();
            }
            const Clay_ElementId nid = CLAY_IDI("ConstGrpName", (int)g);
            CLAY(nid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(18)},
                                  .padding = {6, 0, 0, 0},
                                  .childGap = 6,
                                  .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                  .layoutDirection = CLAY_LEFT_TO_RIGHT},
                       .backgroundColor = uiHov_[nid.id] ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
                       .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool h = Clay_Hovered();
                uiHovRoll(nid.id, h);
                sndClick(h, inp.lmbPressed);
                if (h && inp.lmbPressed)
                    constGroupOpen_[cat] = !open;
                CLAY_TEXT(open ? CLAY_STRING("-") : CLAY_STRING("+"),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12)}));
                CLAY_TEXT(kitStr(title), CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(11),
                                                           .wrapMode = CLAY_TEXT_WRAP_NONE}));
                CLAY_TEXT(kitStr(keep(n == 1 ? std::string("1 entry") : std::to_string(n) + " entries")),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
            text(CLAY_IDI("ConstGrpCnt", (int)g), fmtCount(total), 64, Pal::textCamera, 11, true);
        }
        if (!open && !searchActive())
            continue;
        if (cat == "Benchmarks")
        {
            // The 2020 shells stand for satellites Starlink Gen1's early first fills already fly: with the deployment era
            // on they are left out of the sky unless asked for (2026-10-21; their benchmarks never need the roster).
            bool eraB = launchEraBenchmarkShells;
            if (uiToggleRow(inp, ui, "ConstBenchEra", 0, tx(Txt::LblInTheDeploymentEra), eraB,
                            tx(Txt::TipOffDefaultTheErasSkyHas)))
                launchEraBenchmarkShells = eraB;
        }
        {
            // A group with a brightness-mitigated variant (2026-11-30: Starmind) gets the switch (one setting for all).
            bool anyVariant = false;
            for (int ci : groups[g])
                anyVariant = anyVariant || constellations[ci].typeIdxMitigated >= 0;
            bool mit = constMitigation;
            if (anyVariant && uiToggleRow(inp, ui, "ConstMitig", (int)g, tx(Txt::LblBrightnessMitigation), mit,
                                          tx(Txt::TipBrightnessMitigation)))
                constMitigation = mit;
            // The group with the Reflect mirrors: their boom finish (the Mitigation Lab's switch, a setting of its own).
            bool anyReflect = false;
            for (int ci : groups[g])
                anyReflect = anyReflect || (constellations[ci].typeIdx < satTypes.size() &&
                                            satTypes[constellations[ci].typeIdx].modelId.rfind("reflect_orbital", 0) == 0);
            bool matte = reflectMatteBooms;
            if (anyReflect && uiToggleRow(inp, ui, "ConstMatteBooms", (int)g, tx(Txt::LblReflectMatteBooms), matte,
                                          tx(Txt::TipReflectMatteBooms)))
                reflectMatteBooms = matte;
        }

        // ── Entries ────────────────────────────────────────────────
        for (int ci : groups[g])
        {
            ConstellationConfig &c = constellations[ci];
            const bool isList = c.distribution == OrbitDistribution::List;
            const bool single = c.orbitCount == 1 && ci != kDebrisConst;
            Clay_Color rowBg = c.highlight ? Pal::rowHighlight : (c.enabled ? Pal::rowEnabled : Pal::rowDisabled);
            if (!searchRow(CLAY_IDI("ConstRow", ci).id, c.name.c_str()))
                continue;
            CLAY(CLAY_IDI("ConstRow", ci), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(24)},
                                                       .padding = {14, 4, 3, 3},
                                                       .childGap = 6,
                                                       .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                       .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                            .backgroundColor = rowBg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                if (pill("ConstBtn", ci, c.enabled ? tx(Txt::NoteOn) : tx(Txt::NoteOff), c.enabled ? Pal::btnAccent : Pal::btnIdle, Pal::btnAccentHv,
                         nullptr))
                    c.enabled = !c.enabled;
                if (pill("ConstHltBtn", ci, tx(Txt::BtnHlt), c.highlight ? Pal::btnHighlight : Pal::btnIdle, Pal::btnHighlightHv, nullptr))
                    c.highlight = !c.highlight;
                if (pill("ConstOrbBtn", ci, tx(Txt::BtnOrb), c.orbitLines ? Pal::btnAccent : Pal::btnIdle, Pal::btnHover,
                         tx(Txt::TipOrbitLines), 30.0f, !c.rings.empty()))
                    c.orbitLines = !c.orbitLines;
                // Actions (84 px): a station: Select + Go to; a List: its member list; else the 3D view.
                CLAY(CLAY_IDI("ConstActs", ci), {.layout = {.sizing = {CLAY_SIZING_FIXED(84), CLAY_SIZING_FIXED(18)},
                                                            .childGap = 4,
                                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (single)
                    {
                        const int sat = (int)c.orbitStart;
                        const bool ok = !gone(sat);
                        if (pill("ConstSel", ci, tx(Txt::BtnSel), Pal::btnIdle, Pal::btnHover, ok ? tx(Txt::TipSelectIt) : tx(Txt::TipDestroyed), 40, ok))
                            actSel = sat;
                        if (pill("ConstGo", ci, tx(Txt::BtnGo2), Pal::btnIdle, Pal::btnHover, ok ? tx(Txt::TipGoToItFlyThereAnd) : tx(Txt::TipDestroyed),
                                 40, ok))
                            actGo = sat;
                    }
                    else if (isList)
                    {
                        const bool lo = constListOpen_ == ci;
                        if (pill("ConstListBtn", ci, lo ? tx(Txt::BtnHide2) : tx(Txt::BtnList), lo ? Pal::btnAccent : Pal::btnIdle, Pal::btnHover,
                                 tx(Txt::TipItsSatellitesByNameSelectOne), 84))
                        {
                            constListOpen_ = lo ? -1 : ci;
                            constListPage_ = 0;
                        }
                    }
                    else
                    {
                        const bool hasMesh = meshRenderer.typeMesh((int)c.typeIdx) != nullptr && c.orbitCount > 0;
                        if (pill("ConstViewBtn", ci, tx(Txt::BtnView), Pal::btnIdle, Pal::btnHover,
                                 hasMesh ? tx(Txt::TipSelectOneOfItsSatellitesThe)
                                         : tx(Txt::TipNo3dModelThisTypeUses),
                                 84, hasMesh))
                        {
                            // a real satellite of it, where it is now — and selected, so the viewer refers to the selection
                            const int pick = pickViewerSatellite(ci);
                            selectSatellite(pick);
                            const uint32_t ti = pick >= 0 ? satOrbits[pick].typeIdx : c.typeIdx;
                            openModelViewer((int)ti, c.name.c_str(), c.altM, pick, true);
                        }
                    }
                }
                {
                    // A sun-synchronous entry with its lines on: how far its plane is from the terminator now.
                    const double off = c.orbitLines ? orbitOffTerminatorDeg(c, tNow) : -1.0;
                    text(CLAY_IDI("ConstName", ci),
                         off >= 0.0 ? keep(std::string(uiKitStr(tx(Txt::FmtOffTerminator), c.name.c_str(), off))) : c.name.c_str(),
                         0.0f, Pal::volLabel, 12);
                }
                text(CLAY_IDI("ConstCnt", ci), fmtCount(countOf(ci)), 64, Pal::textCamera, 11, true);
            }
            if (isList && constListOpen_ == ci && !searchActive())
            {
                // ── The members: search, pages of 25, sorted west to east for a GEO list ──
                CLAY(CLAY_IDI("ConstListTools", ci), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                 .padding = {24, 4, 4, 2},
                                                                 .childGap = 6,
                                                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    CLAY_TEXT(txc(Txt::NoteFind), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
                    if (textField(inp, ui, CLAY_IDI("ConstListFind", ci), constListFilter_, (float)fs(11) * 14.0f, 11,
                                  "Name or operator (e.g. Intelsat, GOES, SES)", 48))
                        constListPage_ = 0;
                }
                std::string f = constListFilter_;
                for (char &ch : f)
                    ch = (char)std::tolower((unsigned char)ch);
                std::vector<int> rows;
                for (int k = 0; k < (int)c.members.size(); ++k)
                {
                    if (!f.empty())
                    {
                        std::string h = c.members[k].name + " " + c.members[k].operatorName + " " + c.members[k].purpose;
                        for (char &ch : h)
                            ch = (char)std::tolower((unsigned char)ch);
                        if (h.find(f) == std::string::npos)
                            continue;
                    }
                    rows.push_back(k);
                }
                std::stable_sort(rows.begin(), rows.end(), [&](int a, int b) {
                    const ConstMember &A = c.members[a], &B = c.members[b];
                    return A.geo && B.geo ? A.lonDeg < B.lonDeg : A.geo > B.geo;
                });
                constexpr int kPage = 25;
                const int pages = std::max(1, ((int)rows.size() + kPage - 1) / kPage);
                constListPage_ = std::clamp(constListPage_, 0, pages - 1);
                if (!rows.empty())
                {
                    const UITableColumn memHdrCols[4] = {
                        {"",         74.0f, false, false, false},
                        {"Slot",     48.0f, true,  true,  false},
                        {"Name",     0.0f,  false, false, false},
                        {"Operator", (float)fs(11) * 11.0f, false, false, false},
                    };
                    CLAY(CLAY_IDI("ConstMemHdrPad", ci),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {18, 0, 0, 0}}})
                    {
                        uiTableHeader(inp, ui, "ConstMemHdr", memHdrCols, 4);
                    }
                }
                for (int r = constListPage_ * kPage; r < std::min((int)rows.size(), (constListPage_ + 1) * kPage); ++r)
                {
                    const int k = rows[r];
                    const ConstMember &m = c.members[k];
                    const int sat = (int)c.orbitStart + k;
                    const bool ok = !gone(sat);
                    const bool isSel = selectedSatIndex == sat;
                    CLAY(CLAY_IDI("ConstMem", sat), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(22)},
                                                                .padding = {24, 4, 2, 2},
                                                                .childGap = 6,
                                                                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                                     .backgroundColor = isSel ? Pal::rowHighlight : (r & 1) ? Pal::cardBg : Pal::rowStripe,
                                                     .cornerRadius = CLAY_CORNER_RADIUS(2)})
                    {
                        if (pill("ConstMemSel", sat, tx(Txt::BtnSel), Pal::btnIdle, Pal::btnHover, ok ? tx(Txt::TipSelectIt) : tx(Txt::TipDestroyed), 34, ok))
                            actSel = sat;
                        if (pill("ConstMemGo", sat, tx(Txt::BtnGo2), Pal::btnIdle, Pal::btnHover, ok ? tx(Txt::TipGoToItFlyThereAnd) : tx(Txt::TipDestroyed),
                                 34, ok))
                            actGo = sat;
                        text(CLAY_IDI("ConstMemSlot", sat),
                             m.geo ? keep(uiKitStr("%5.1f %c", std::fabs(m.lonDeg), m.lonDeg < 0.0f ? 'W' : 'E')) : "", 48,
                             Pal::textCamera, 11, true);
                        text(CLAY_IDI("ConstMemName", sat), m.name.c_str(), 0.0f, ok ? Pal::volLabel : Pal::textHint, 11);
                        text(CLAY_IDI("ConstMemOp", sat), m.operatorName.c_str(), (float)fs(11) * 11.0f, Pal::textDim, 10);
                    }
                }
                CLAY(CLAY_IDI("ConstListNav", ci), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                               .padding = {24, 4, 3, 6},
                                                               .childGap = 6,
                                                               .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                               .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (pill("ConstListPrev", ci, "<", Pal::btnIdle, Pal::btnHover, tx(Txt::TipPreviousPage), 26, constListPage_ > 0))
                        --constListPage_;
                    text(CLAY_IDI("ConstListPg", ci),
                         keep(rows.empty() ? std::string("No match")
                                           : std::string(uiKitStr(tx(Txt::FmtOf), constListPage_ * kPage + 1,
                                                                  std::min((int)rows.size(), (constListPage_ + 1) * kPage),
                                                                  (int)rows.size()))),
                         (float)fs(11) * 9.0f, Pal::textDim, 11);
                    if (pill("ConstListNext", ci, ">", Pal::btnIdle, Pal::btnHover, tx(Txt::TipNextPage), 26, constListPage_ + 1 < pages))
                        ++constListPage_;
                }
            }
        }
    }
    // After the layout's buttons: select / fly (Go to rewrites the follow label; the Missions window does the same).
    if (actGo >= 0)
    {
        selectSatellite(actGo);
        startFollow(actGo, true);
    }
    else if (actSel >= 0)
        selectSatellite(actSel);
}

// ─── buildSettingsSoundTab ──────────────────────────────────────────────────
void SatelliteSim::buildSettingsSoundTab(const UIInput &inp, UIRenderer &ui)
{
    static char volBufs[4][8];
    struct VolRow
    {
        const char *label;
        float vol;
        bool &hMinus;
        bool &hPlus;
        int bufIdx;
    };
    VolRow volRows[] = {
        {tx(Txt::LblMaster), audio_ ? audio_->getMasterVolume() : masterVol_, hovMasterVolMinus, hovMasterVolPlus, 0},
        {tx(Txt::LblMusic), audio_ ? audio_->getMusicVolume() : musicVol_, hovMusicVolMinus, hovMusicVolPlus, 1},
        {tx(Txt::LblEffects), audio_ ? audio_->getSfxVolume() : sfxVol_, hovSfxVolMinus, hovSfxVolPlus, 2},
        {tx(Txt::LblAmbience), audio_ ? audio_->getAmbienceVolume() : ambienceVol_, hovAmbVolMinus, hovAmbVolPlus, 3},
    };
    uiSection("SoundSec", 0, tx(Txt::SecVolume));
    for (auto &vr : volRows)
    {
        if (!searchRow(CLAY_IDI("VolRow", vr.bufIdx).id, uiKitStr(tx(Txt::FmtVolume), vr.label)))
            continue;
        if (phone::active())
        {
            float p = vr.vol * 100.0f;
            if (phoneSlider(inp, ui, CLAY_IDI("VolVal", vr.bufIdx), vr.label, p, 0.0f, 100.0f, 5.0f, "%.0f%%") && audio_)
            {
                if (vr.bufIdx == 0) audio_->setMasterVolume(p / 100.0f);
                else if (vr.bufIdx == 1) audio_->setMusicVolume(p / 100.0f);
                else if (vr.bufIdx == 2) audio_->setSfxVolume(p / 100.0f);
                else audio_->setAmbienceVolume(p / 100.0f);
            }
            continue;
        }
        snprintf(volBufs[vr.bufIdx], sizeof(volBufs[0]), "%3.0f%%", vr.vol * 100.0f);
        Clay_String volStr{false, (int32_t)strlen(volBufs[vr.bufIdx]), volBufs[vr.bufIdx]};
        CLAY(CLAY_IDI("VolRow", vr.bufIdx), {.layout = {
                                                 .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(26)},
                                                 .padding = {4, 4, 2, 2},
                                                 .childGap = 6,
                                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_IDI("VolLabel", vr.bufIdx), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(12) * 7.0f), CLAY_SIZING_FIT(0)}}})
            {
                Clay_String lblStr{false, (int32_t)strlen(vr.label), vr.label};
                CLAY_TEXT(lblStr, CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
            }
            CLAY(CLAY_IDI("VolSpc", vr.bufIdx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
            Clay_Color cMinus = vr.hMinus ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("VolMinus", vr.bufIdx), {.layout = {
                                                       .sizing = {CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20)},
                                                       .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                   .backgroundColor = cMinus,
                                                   .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, vr.hMinus);
                sndClick(n, inp.lmbPressed);
                vr.hMinus = n;
                if (vr.hMinus && inp.lmbPressed)
                {
                    if (vr.bufIdx == 0 && audio_)
                        audio_->setMasterVolume(audio_->getMasterVolume() - 0.05f);
                    else if (vr.bufIdx == 1 && audio_)
                        audio_->setMusicVolume(audio_->getMusicVolume() - 0.05f);
                    else if (vr.bufIdx == 2 && audio_)
                        audio_->setSfxVolume(audio_->getSfxVolume() - 0.05f);
                    else if (vr.bufIdx == 3 && audio_)
                        audio_->setAmbienceVolume(audio_->getAmbienceVolume() - 0.05f);
                }
                CLAY_TEXT(CLAY_STRING("-"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }
            (void)volStr;
            float pct = vr.vol * 100.0f;
            if (numberField(inp, ui, CLAY_IDI("VolVal", vr.bufIdx), pct, 0.0f, 100.0f, "%3.0f%%", 44.0f, 12, Pal::volValue) && audio_)
            {
                const float v = pct / 100.0f;
                if (vr.bufIdx == 0)
                    audio_->setMasterVolume(v);
                else if (vr.bufIdx == 1)
                    audio_->setMusicVolume(v);
                else if (vr.bufIdx == 2)
                    audio_->setSfxVolume(v);
                else
                    audio_->setAmbienceVolume(v);
            }
            Clay_Color cPlus = vr.hPlus ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("VolPlus", vr.bufIdx), {.layout = {
                                                      .sizing = {CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20)},
                                                      .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                  .backgroundColor = cPlus,
                                                  .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, vr.hPlus);
                sndClick(n, inp.lmbPressed);
                vr.hPlus = n;
                if (vr.hPlus && inp.lmbPressed)
                {
                    if (vr.bufIdx == 0 && audio_)
                        audio_->setMasterVolume(audio_->getMasterVolume() + 0.05f);
                    else if (vr.bufIdx == 1 && audio_)
                        audio_->setMusicVolume(audio_->getMusicVolume() + 0.05f);
                    else if (vr.bufIdx == 2 && audio_)
                        audio_->setSfxVolume(audio_->getSfxVolume() + 0.05f);
                    else if (vr.bufIdx == 3 && audio_)
                        audio_->setAmbienceVolume(audio_->getAmbienceVolume() + 0.05f);
                }
                CLAY_TEXT(CLAY_STRING("+"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }
        }
    }

    // ── Music player ─────────────────────────────────────────────────────────
    static char trackLine[160];
    if (!audio_ || audio_->trackCount() == 0)
        snprintf(trackLine, sizeof(trackLine), tx(Txt::FmtNoMusic));
    else
    {
        const int ti = audio_->trackIndex();
        auto mmss = [](float s, char *b, size_t n)
        {
            const int t = std::max(0, (int)s);
            snprintf(b, n, "%d:%02d", t / 60, t % 60);
        };
        char pos[16], len[16];
        mmss(audio_->trackPosition(), pos, sizeof(pos));
        mmss(audio_->trackLength(), len, sizeof(len));
        const std::string name = audio_->trackName(ti);
        const std::string next = audio_->trackName((ti + 1) % audio_->trackCount());
        if (audio_->gapRemaining() > 0.0f)
            snprintf(trackLine, sizeof(trackLine), tx(Txt::FmtNextInS), audio_->musicPaused() ? "(paused) " : "",
                     next.c_str(), (int)ceilf(audio_->gapRemaining()));
        else if (audio_->trackHasUpwell() && audio_->upwellGain() > 0.005f)
            snprintf(trackLine, sizeof(trackLine), tx(Txt::FmtUpwell), audio_->musicPaused() ? "(paused) " : "",
                     name.c_str(), pos, len, (int)lroundf(audio_->upwellGain() * 100.0f));
        else
            snprintf(trackLine, sizeof(trackLine), "%s%s  %s / %s", audio_->musicPaused() ? "(paused) " : "",
                     name.c_str(), pos, len);
    }
    uiSection("SoundSec", 1, tx(Txt::SecMusic));
    if (searchRow(CLAY_ID("MusicRow").id, "Music player (track, pause, next)"))
    CLAY(CLAY_ID("MusicRow"), {.layout = {
                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(phone::active() ? 52.0f : 30.0f)},
                                   .padding = {4, 4, 4, 4},
                                   .childGap = 6,
                                   .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                   .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        CLAY(CLAY_ID("MusicTrack"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}, .clip = {.horizontal = phone::active()}})
        {
            Clay_String tStr{false, (int32_t)strlen(trackLine), trackLine};
            CLAY_TEXT(tStr, CLAY_TEXT_CONFIG({.textColor = Pal::volValue, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        // "<<" / "||" or ">" / ">>": ASCII only (the font atlas has no media glyphs).
        const bool paused = audio_ && audio_->musicPaused();
        const char *labels[3] = {"<<", paused ? ">" : "||", ">>"};
        const char *tips[3] = {tx(Txt::OptPreviousTrack), paused ? tx(Txt::OptResumeMusic) : tx(Txt::OptPauseMusic), tx(Txt::OptNextTrack)};
        for (int b = 0; b < 3; ++b)
        {
            CLAY(CLAY_IDI("MusicBtn", b), {.layout = {
                                               .sizing = {CLAY_SIZING_FIXED(touchMin(30)), CLAY_SIZING_FIXED(touchMin(22))},
                                               .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                           .backgroundColor = hovMusicBtn[b] ? Pal::btnHover : Pal::btnIdle,
                                           .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovMusicBtn[b]);
                sndClick(n, inp.lmbPressed);
                hovMusicBtn[b] = n;
                if (n && inp.lmbPressed && audio_)
                {
                    if (b == 0)
                        audio_->prevTrack();
                    else if (b == 1)
                        audio_->setMusicPaused(!audio_->musicPaused());
                    else
                        audio_->nextTrack();
                }
                ui.tooltip(inp, n, tips[b], fs(11));
                Clay_String lStr{false, (int32_t)strlen(labels[b]), labels[b]};
                CLAY_TEXT(lStr, CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }
        }
    }

    // What the ambience is playing here, loudest first — the quickest way to tell "wrong layer"
    // from "wrong mix" while flying around.
    uiSection("SoundSec", 2, tx(Txt::SecAmbience));
    static char nowPlaying[256];
    snprintf(nowPlaying, sizeof(nowPlaying), "%s", ambienceNowPlaying().c_str());
    if (searchRow(CLAY_ID("AmbNowPlaying").id, "Ambience playing now"))
    CLAY(CLAY_ID("AmbNowPlaying"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                               .padding = {2, 2, 1, 1},
                                               .childGap = 8,
                                               .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        CLAY(CLAY_ID("AmbNowLbl"), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(11) * 8.0f), CLAY_SIZING_FIT(0)}}})
        {
            CLAY_TEXT(txc(Txt::NotePlaying), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
        }
        CLAY(CLAY_ID("AmbNowVal"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            Clay_String npStr{false, (int32_t)strlen(nowPlaying), nowPlaying};
            CLAY_TEXT(npStr, CLAY_TEXT_CONFIG({.textColor = Pal::volValue, .fontSize = fs(11)}));
        }
    }
    // The key the ambience is in (the playing track's, from its analysis — updateTonality).
    static char keyLine[224];
    {
        const std::string k = tonalityLine();
        snprintf(keyLine, sizeof(keyLine), "%s", k.rfind("Key: ", 0) == 0 ? k.c_str() + 5 : k.c_str());
    }
    uiKV("AmbKeyKV", 0, tx(Txt::LblKey), keyLine);
    // Thunder and rocket noise: with their event (on, the default since 2026-11-24), else they wait for the speed of
    // sound, at most 3 s (the second row, on) or however long it takes (off): soundDelayCapS, thunderStep, launchSounds.
    uiToggleRow(inp, ui, "SoundInstantChk", 0, tx(Txt::LblSoundInstant), ambSoundInstant, tx(Txt::TipSoundInstant));
    if (!ambSoundInstant)
        uiToggleRow(inp, ui, "SoundQuickChk", 0, tx(Txt::LblSoundQuick), ambSoundQuick, tx(Txt::TipSoundQuick));

    // ── Advanced: the mix ────────────────────────────────────────────────────
    if (!showAdvancedSettings)
        return;
    uiSection("SoundSec", 3, tx(Txt::SecAmbienceMix));
    // The key: from the music (the playing track's tonic, gliding between tracks) or the slider below.
    uiToggleRow(inp, ui, "RootFollowChk", 0, tx(Txt::LblKeyFollowsTheMusic), ambRootFollowMusic, tx(Txt::TipOffTheTonalRootSliderSets));
    // Slot idx 99..109 (see buildCloudSliderRows' arrays). Fades are multipliers on each layer's own
    // fade times; the root is the key every pitched voice (drones, whines, status tones) shares —
    // the slider's value is used only while the key does not follow the music.
    CloudSlider amb[] = {
        {tx(Txt::SldMusicGapS), &musicGapS, 0.0f, 120.0f, 5.0f, "%.0f", 99},
        {tx(Txt::SldFadeInX), &ambFadeInScale, 0.1f, 4.0f, 0.1f, "%.1f", 100},
        {tx(Txt::SldFadeOutX), &ambFadeOutScale, 0.1f, 4.0f, 0.1f, "%.1f", 101},
        {tx(Txt::SldTonalRootHz), &ambRootHz, 41.0f, 82.0f, 1.0f, "%.0f", 102},
        {tx(Txt::SldWindAir), &ambGroupGain[0], 0.0f, 2.0f, 0.05f, "%.2f", 103},
        {tx(Txt::SldWater), &ambGroupGain[1], 0.0f, 2.0f, 0.05f, "%.2f", 104},
        {tx(Txt::SldNature), &ambGroupGain[2], 0.0f, 2.0f, 0.05f, "%.2f", 105},
        {tx(Txt::SldCity), &ambGroupGain[3], 0.0f, 2.0f, 0.05f, "%.2f", 106},
        {tx(Txt::SldSpace), &ambGroupGain[4], 0.0f, 2.0f, 0.05f, "%.2f", 107},
        {tx(Txt::SldMachines), &ambGroupGain[5], 0.0f, 2.0f, 0.05f, "%.2f", 108},
        {tx(Txt::SldBeamSounds), &ambGroupGain[6], 0.0f, 2.0f, 0.05f, "%.2f", 109},
    };
    buildCloudSliderRows(inp, ui, amb, (int)(sizeof(amb) / sizeof(amb[0])), false);
    if (audio_)
        audio_->setMusicGap(musicGapS);
}

// ─── buildSettingsControlsTab ───────────────────────────────────────────────
void SatelliteSim::buildSettingsControlsTab(const UIInput &inp, UIRenderer &ui)
{
    // ── MOVEMENT: WASD speed is this many times the height above the ground per second (review 6), up to the
    // orbital speed, so clouds and small things can be explored.
    uiSection("CtrlSec", 0, tx(Txt::SecMovement));
    {
        CloudSlider mv[] = {
            {tx(Txt::SldMoveSpeedXHeightPerS), &moveSpeedPerHeight, 0.05f, 5.0f, 0.05f, "%.2f", 210},
            {tx(Txt::SldAutoLevelUpToKm), &camLevelAltKm, 10.0f, 2000.0f, 10.0f, "%.0f", 625},
        };
        buildCloudSliderRows(inp, ui, mv, 2, false);
    }
    // Horizon auto-level (camera rig, SatelliteSimCamera.cpp): below the height above, the horizon levels itself;
    // above it, or off, the camera turns freely and Z / C roll.
    uiToggleRow(inp, ui, "AutoLevelChk", 0, tx(Txt::LblAutoLevelHorizon), camLevelEnabled, tx(Txt::TipAutoLevelHorizon));

    // ── KEY BINDINGS: column widths and the row height scale with uiScale like the fonts in them (fixed pixels
    // wrapped "Lower Elevation" and ran "[D-Right]" into its button at 2.0 — the harness's `ui dump` overlap check).
    uiSection("CtrlSec", 1, tx(Txt::SecBindings));
    const float cs = uiScale / 1.5f;
    auto colText = [&](Clay_ElementId id, float w, const char *s, Clay_Color c, uint16_t size)
    {
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIT(0)}}})
        {
            CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}), CLAY_TEXT_CONFIG({.textColor = c, .fontSize = size, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    };
    if (!searchActive())
    CLAY(CLAY_ID("KbHeader"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                          .padding = {4, 4, 4, 0},
                                          .childGap = 6,
                                          .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        colText(CLAY_ID("KbHdrAction"), 130 * cs, "Action", Pal::textHint, fs(10));
        colText(CLAY_ID("KbHdrKey"), (60 + 120) * cs + 6, "Keyboard", Pal::textHint, fs(10));
        colText(CLAY_ID("KbHdrPad"), (70 + 90) * cs + 6, "Gamepad", Pal::textHint, fs(10));
    }
    static char kbKeyBuf[KB_COUNT][16];
    static char kbPadBuf[KB_COUNT][16];
    for (int ki = 0; ki < (int)keybindings.size() && ki < KB_COUNT; ++ki)
    {
        KeyBinding &kb = keybindings[ki];
        if (!searchRow(CLAY_IDI("KbRow", ki).id, kb.action))
            continue;
        snprintf(kbKeyBuf[ki], sizeof(kbKeyBuf[ki]), "%s", keyDisplayName(kb.key));
        snprintf(kbPadBuf[ki], sizeof(kbPadBuf[ki]), "%s", kb.gpButton >= 0 ? gamepadButtonDisplayName(kb.gpButton) : "-");
        const Clay_Color rowBg = (kb.listening || kb.listeningPad) ? Pal::listenRow : (ki % 2 ? Pal::rowStripe : Clay_Color{0, 0, 0, 0});
        CLAY(CLAY_IDI("KbRow", ki), {.layout = {
                                         .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(26 * cs)},
                                         .padding = {4, 4, 2, 2},
                                         .childGap = 6,
                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                     .backgroundColor = rowBg,
                                     .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            colText(CLAY_IDI("KbAction", ki), 130 * cs, kb.action, Pal::volLabel, fs(12));
            colText(CLAY_IDI("KbKey", ki), 60 * cs, kbKeyBuf[ki], kb.listening ? Pal::listenKey : Pal::volValue, fs(12));
            const Clay_Color rebindBg = kb.listening ? Pal::listenBtn : (hovRebind[ki] ? Pal::btnHover : Pal::btnIdle);
            CLAY(CLAY_IDI("KbRebind", ki), {.layout = {
                                                .sizing = {CLAY_SIZING_FIXED(120 * cs), CLAY_SIZING_FIXED(20 * cs)},
                                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                            .backgroundColor = rebindBg,
                                            .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovRebind[ki]);
                sndClick(n, inp.lmbPressed);
                hovRebind[ki] = n;
                if (hovRebind[ki] && inp.lmbPressed)
                {
                    for (auto &other : keybindings)
                    {
                        other.listening = false;
                        other.listeningPad = false;
                    }
                    kb.listening = true;
                }
                CLAY_TEXT(kb.listening ? txc(Txt::NotePressAKey) : txc(Txt::NoteRebind),
                          CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(10)}));
            }
            colText(CLAY_IDI("KbPad", ki), 70 * cs, kbPadBuf[ki], kb.listeningPad ? Pal::listenKey : Pal::volValue, fs(12));
            const Clay_Color rebindPadBg = kb.listeningPad ? Pal::listenBtn : (hovRebindPad[ki] ? Pal::btnHover : Pal::btnIdle);
            CLAY(CLAY_IDI("KbRebindPad", ki), {.layout = {
                                                   .sizing = {CLAY_SIZING_FIXED(90 * cs), CLAY_SIZING_FIXED(20 * cs)},
                                                   .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                               .backgroundColor = rebindPadBg,
                                               .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovRebindPad[ki]);
                sndClick(n, inp.lmbPressed);
                hovRebindPad[ki] = n;
                if (hovRebindPad[ki] && inp.lmbPressed)
                {
                    for (auto &other : keybindings)
                    {
                        other.listening = false;
                        other.listeningPad = false;
                    }
                    kb.listeningPad = true;
                }
                CLAY_TEXT(kb.listeningPad ? txc(Txt::NotePressAButton) : txc(Txt::NoteBind),
                          CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(10)}));
            }
        }
    }

    // ── MOUSE: the two inputs that are not bindings (the old Camera tab) ──────────────────────────────────
    uiSection("CtrlSec", 2, tx(Txt::SecMouse));
    uiKV("CtrlMouseKV", 0, tx(Txt::LblLookAround),
         uiKitStr(tx(Txt::FmtLookAroundModes), keyDisplayName(keybindings[KB_TOGGLE_CURSOR].key)), 130 * cs);
    uiKV("CtrlMouseKV", 1, tx(Txt::LblZoom), tx(Txt::ValScrollWheel), 130 * cs);
    uiKV("CtrlMouseKV", 2, tx(Txt::LblSelect), tx(Txt::ValLeftClickFps), 130 * cs);
    {
        // Mouse sensitivity: x the 0.12 deg / px look rate, both look modes (camera.sensMul).
        CloudSlider ms[] = {{tx(Txt::SldMouseSensitivity), &mouseSensMul, 0.1f, 4.0f, 0.05f, "%.2f", 626}};
        buildCloudSliderRows(inp, ui, ms, 1, false);
    }

    // ── INVERT LOOK: applied where the mouse and right-stick look deltas are consumed (buildUI's look block) ──
    uiSection("CtrlSec", 3, tx(Txt::SecInvertLook));
    uiToggleRow(inp, ui, "InvertChk", 0, tx(Txt::LblMouseHorizontal), invertMouseX);
    uiToggleRow(inp, ui, "InvertChk", 1, tx(Txt::LblMouseVertical), invertMouseY);
    uiToggleRow(inp, ui, "InvertChk", 2, tx(Txt::LblControllerHorizontal), invertPadX);
    uiToggleRow(inp, ui, "InvertChk", 3, tx(Txt::LblControllerVertical), invertPadY);

    // ── MOVEMENT: the Movement popup's cinematic mode (latched), the same switch ──
    uiSection("CtrlSec", 5, tx(Txt::SecMovement));
    uiToggleRow(inp, ui, "CinematicChk", 0, tx(Txt::LblCinematicMovement), cinematicLatched, tx(Txt::TipCinematicMovement));

    // ── HELP: the floating quick-reference window no longer opens on its own (demo footage was full of it). ──
    uiSection("CtrlSec", 4, tx(Txt::SecHelp));
    {
        bool open = viewControlsChrome.open;
        if (uiToggleRow(inp, ui, "OpenControlsWindowBtn", 0, tx(Txt::LblControlsOverlay), open, tx(Txt::TipASmallFloatingWindowListingThe)))
            viewControlsChrome.open = open;
    }
}

// A row of buttons (Replay intro ...): searching, the buttons are rows of their own (each matched by
// its label), so the row container is left out and a heading never lands inside it.
template <class F>
static void settingsButtonRow(bool flat, Clay_ElementId id, F &&body)
{
    if (flat)
    {
        body();
        return;
    }
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                         .padding = {2, 2, 4, 2},
                         .childGap = 6,
                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        body();
    }
}

// ─── buildSettingsDisplayTab ────────────────────────────────────────────────
void SatelliteSim::buildSettingsDisplayTab(const UIInput &inp, UIRenderer &ui)
{
    // 2026-10-03: sections in the Cinematics window's form (uiSection), every row a kit row. The profiling tools that
    // used to fill the bottom of this tab (frame breakdowns, knockouts, snapshot, sweep) are the Performance tab.
    // A labelled row whose right side is a [-] value [+] stepper (the value can be typed).
    auto stepper = [&](const char *key, const char *label, float &v, float vmin, float vmax, float step, const char *fmt,
                       float shownScale, const char *tip) -> bool
    {
        bool changed = false;
        const Clay_String ks{false, (int32_t)strlen(key), key};
        if (!searchRow(CLAY_SIDI(ks, 0x60000u).id, label))
            return false;
        SearchRowScope inRow(*this);
        CLAY(CLAY_SIDI(ks, 0x60000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT((float)fs(20) + 6.0f)},
                                                                                            .padding = {2, 2, 2, 2},
                                                                                            .childGap = 4,
                                                                                            .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_SIDI(ks, 0x60001u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
            {
                const bool h = Clay_Hovered();
                if (tip)
                    ui.tooltip(inp, h, tip, fs(11));
                CLAY_TEXT((Clay_String{false, (int32_t)strlen(label), label}), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
            }
            if (uiButton(inp, ui, key, 0, "-", nullptr))
            {
                v = std::max(vmin, v - step);
                changed = true;
            }
            float shown = v * shownScale;
            if (numberField(inp, ui, CLAY_SIDI(ks, 0x60002u), shown, vmin * shownScale,
                            vmax * shownScale, fmt, (float)fs(44), 12, Pal::volValue))
            {
                v = std::clamp(shown / shownScale, vmin, vmax);
                changed = true;
            }
            if (uiButton(inp, ui, key, 1, "+", nullptr))
            {
                v = std::min(vmax, v + step);
                changed = true;
            }
        }
        return changed;
    };

    // ── GRAPHICS ───────────────────────────────────────────────────────────────────────────────────────────
    uiSection("DispSec", 0, tx(Txt::SecGraphics));
    {
        // Display order is cheapest -> most expensive, independent of the enum's numeric order (Potato is enum value
        // 6, appended after Custom). Custom has no button: it is a status ("an advanced slider was edited by hand").
        static const char *kPresetLabels[7] = {tx(Txt::OptPotato), tx(Txt::OptPlanetarium), tx(Txt::OptLite), tx(Txt::OptLow), tx(Txt::OptMedium), tx(Txt::OptHigh), tx(Txt::OptUltra)};
        static const GraphicsPreset kPresetValues[7] = {
            GraphicsPreset::Potato, GraphicsPreset::Planetarium, GraphicsPreset::Lite, GraphicsPreset::Low,
            GraphicsPreset::Medium, GraphicsPreset::High, GraphicsPreset::Ultra};
        if (phone::active()) // (its own three: phoneSetMode)
        {
            static const char *kModes[3] = {tx(Txt::OptPotato), tx(Txt::OptPlanetarium), tx(Txt::OptPhFull)};
            const int m = phoneModeShown();
            if (const int c = uiChoiceRow(inp, ui, "PresetBtn", 0, tx(m < 0 ? Txt::LblPresetCustom : Txt::LblPreset), kModes, 3, m < 0 ? -1 : 2 - m, tx(Txt::PhTipPreset)); c >= 0)
                phoneSetMode(2 - c);
            phoneSwitchRows(inp, ui);
        }
        // (Lite, the third, is not offered everywhere: kHasLite)
        static const char *kNoLiteLabels[6] = {kPresetLabels[0], kPresetLabels[1], kPresetLabels[3], kPresetLabels[4], kPresetLabels[5], kPresetLabels[6]};
        static const GraphicsPreset kNoLiteValues[6] = {kPresetValues[0], kPresetValues[1], kPresetValues[3], kPresetValues[4], kPresetValues[5], kPresetValues[6]};
        const char *const *labels = kHasLite ? kPresetLabels : kNoLiteLabels;
        const GraphicsPreset *values = kHasLite ? kPresetValues : kNoLiteValues;
        const int nPresets = kHasLite ? 7 : 6;
        int cur = -1;
        for (int i = 0; i < nPresets; ++i)
            if (graphicsPreset == values[i])
                cur = i;
        if (int c = phone::active() ? -1 : uiChoiceRow(inp, ui, "PresetBtn", 0, graphicsPreset == GraphicsPreset::Custom ? tx(Txt::LblPresetCustom) : tx(Txt::LblPreset),
                                labels, nPresets, cur, tx(Txt::TipSetsEveryQualitySettingAtOnce));
            c >= 0)
            applyGraphicsPreset(values[c]);
    }
    // Show advanced settings: one plain row under the preset (2026-10-30, issue 20261029_205237: the highlighted card
    // with a tagline was too much). Dev mode stays under SETTINGS below.
    {
        bool adv = showAdvancedSettings;
        if (uiToggleRow(inp, ui, "AdvancedToggle", 0, tx(Txt::BtnShowAdvancedSettings), adv,
                        tx(Txt::TipTheRenderingTabsCloudsWeatherAtmosphere)))
        {
            showAdvancedSettings = adv;
            // A hidden tab can't be clicked back to: bounce off it now.
            if (!showAdvancedSettings && settingsTabIsAdvanced(settingsActiveTab))
                settingsActiveTab = 4; // Display
        }
    }
    // Below 100% the sky/terrain/ocean background renders at reduced resolution and is upscaled; satellites, stars
    // and the UI stay native. (Not in Potato on a phone, which always draws at 100%: refreshRenderScaleNow.)
    if (!(phone::active() && potatoSkyOn()) &&
        stepper("RenderScale", tx(Txt::LblRenderScale), renderScale, phone::active() ? 0.25f : 0.5f, 1.0f, 0.05f, "%.0f%%", 100.0f,
                tx(Txt::TipBackgroundAndCloudResolutionSatellitesSt)) &&
        ctx_)
    {
        renderScale = std::round(renderScale * 100.0f) / 100.0f;
        graphicsPreset = GraphicsPreset::Custom; // the preset table owns renderScale: a named preset re-derives it on load
        ctx_->drainFrames(); // (frames in flight: the previous frame may still use the low-res sky pass)
        destroySkyLowResResources(ctx_->device);
        createSkyLowResResources(*ctx_);
    }
    // The orbit render scale (2026-11-23, SatelliteSim.h "THE ORBIT RENDER SCALE"): the row above stays the user's
    // ground scale; this one says when it is the one in use. The switch itself is updateOrbitRenderScale's, next frame.
    uiToggleRow(inp, ui, "OrbitScaleOn", 0, tx(Txt::LblOrbitRenderScaleOn), orbitRenderScaleOn,
                tx(Txt::TipOrbitRenderScaleOn));
    if (orbitRenderScaleOn)
    {
        if (stepper("OrbitScale", orbitScaleLatched ? tx(Txt::LblOrbitRenderScaleInUse) : tx(Txt::LblOrbitRenderScale),
                    orbitRenderScale, 0.5f, 1.0f, 0.05f, "%.0f%%", 100.0f, tx(Txt::TipOrbitRenderScale)))
            orbitRenderScale = std::round(orbitRenderScale * 100.0f) / 100.0f;
    }
    uiToggleRow(inp, ui, "DynRes", 0, tx(Txt::LblAutomaticRenderScale), dynResEnabled,
                tx(Txt::TipLowersTheRenderScale5Teps));
    if (dynResEnabled)
    {
        stepper("DynResFps", tx(Txt::LblTargetFrameRate), dynResTargetFps, 30.0f, 144.0f, 5.0f, "%.0f fps", 1.0f,
                tx(Txt::TipTheAutomaticRenderScaleKeepsThe));
        stepper("DynResMin", tx(Txt::LblLowestRenderScale), dynResMinScale, phone::active() ? 0.25f : 0.5f, phone::active() ? kPhoneScaleMax : 1.0f, 0.05f, "%.0f%%", 100.0f,
                tx(Txt::TipTheAutomaticRenderScaleNeverGoes));
    }
    if (uiToggleRow(inp, ui, "CloudsFollowScale", 0, tx(Txt::LblCloudsFollowRenderScale), computeFollowsRenderScale,
                    tx(Txt::TipBelow100HeCloudsAndThe)))
        graphicsPreset = GraphicsPreset::Custom; // in the preset table since 2026-10-20 (applyGraphicsPreset)
    uiToggleRow(inp, ui, "SkyTaa", 0, tx(Txt::LblTemporalAntiAliasing), skyTaaEnabled,
                tx(Txt::TipTerrainSkyAndSeaBelow100));
    if (skyTaaEnabled && showAdvancedSettings)
    {
        // 2026-10-28: had no UI (display.sky_taa_weight / _moving): the new frame's share, still and in motion.
        CloudSlider taa[] = {
            {tx(Txt::SldTaaNewFrameStill), &skyTaaWeightStill, 0.02f, 1.0f, 0.01f, "%.2f", 426},
            {tx(Txt::SldTaaNewFrameMoving), &skyTaaWeightMoving, 0.02f, 1.0f, 0.01f, "%.2f", 427},
        };
        buildCloudSliderRows(inp, ui, taa, 2, false);
    }
#if SAT_TERRAIN_STREAM
    uiToggleRow(inp, ui, "TerrRoadLamps", 0, tx(Txt::LblStreetLamps), cityRoadLamps, tx(Txt::TipStreetLamps));
    uiToggleRow(inp, ui, "TerrRoadCars", 0, tx(Txt::LblRoadCars), roadCars, tx(Txt::TipRoadCars));
#endif
    {
        // MAILBOX was the old unconditional default, which runs the GPU flat out on a laptop; V-Sync (FIFO) is.
        static const char *kFpsCapLabels[5] = {tx(Txt::LblOff), "30", "60", "120", tx(Txt::OptVSync)};
        static const FpsCapMode kFpsCapValues[5] = {FpsCapMode::Off, FpsCapMode::Cap30, FpsCapMode::Cap60, FpsCapMode::Cap120,
                                                    FpsCapMode::VSync};
        int cur = 0;
        for (int i = 0; i < 5; ++i)
            if (fpsCapMode == kFpsCapValues[i])
                cur = i;
        if (int c = uiChoiceRow(inp, ui, "FpsCapBtn", 0, tx(Txt::LblFrameLimiter), kFpsCapLabels, 5, cur); c >= 0)
        {
            fpsCapMode = kFpsCapValues[c];
            applyFpsCapMode();
        }
    }
    // The Beams tab owns the same toggle beside the beam diagnostics; here for a low preset + beams "planetarium
    // demo" in one tab.
    uiToggleRow(inp, ui, "BeamRaysQuick", 0, tx(Txt::LblBeamPointingRays), showBeamDebugRays, tx(Txt::TipTheReflectOrbitalMirrorsBeamsAs2));

    // ── WINDOW ─────────────────────────────────────────────────────────────────────────────────────────────
    uiSection("DispSec", 1, tx(Txt::SecWindow));
    if (!phone::active()) // (a phone's browser has one window, its page)
    {
        const bool isFs = win && glfwGetWindowMonitor(win) != nullptr;
        static const char *kWinModes[2] = {tx(Txt::OptWindowed), tx(Txt::OptFullscreen)};
        if (int c = uiChoiceRow(inp, ui, "WinMode", 0, tx(Txt::LblWindowMode), kWinModes, 2, isFs ? 1 : 0);
            c >= 0 && win && !harness::active()) // (a run stays in its window)
        {
            if (c == 1)
            {
                glfwGetWindowPos(win, &windowedX, &windowedY);
                glfwGetWindowSize(win, &windowedW, &windowedH);
                GLFWmonitor *mon = glfwGetPrimaryMonitor();
                const GLFWvidmode *mode = glfwGetVideoMode(mon);
                glfwSetWindowMonitor(win, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
            }
            else
                glfwSetWindowMonitor(win, nullptr, windowedX, windowedY, windowedW, windowedH, 0);
        }
    }
    {
        float s = uiScaleUser;
        // 0.75-4 (2026-12-03): the UI is drawn at this x Windows' display scaling for the window's monitor (uiDpiScale).
        if (stepper("UiScale", tx(Txt::LblTextScale), s, kUiScaleUserMin, kUiScaleUserMax, 0.125f, "%.2fx", 1.0f,
                    tx(Txt::TipTextScaleDisplayScaling)))
            uiScaleUser = s;
    }
    // (2026-10-21) The automatic part of the UI scale: smaller on a short window (1 at 1000 px and up, 0.77 at 768, 0.72 at 720),
    // times the Text scale above; text never shrinks below 12 px through it (16 px before the SDF font).
    if (!phone::active())
        uiToggleRow(inp, ui, "UiAutoScale", 0, tx(Txt::LblScaleWithWindow), uiScaleAuto,
                tx(Txt::TipShrinkTheInterfaceOnAShort));
    {
        static const char *kUnits[2] = {tx(Txt::OptMetric), tx(Txt::OptImperial)};
        if (int c = uiChoiceRow(inp, ui, "Units", 0, tx(Txt::LblUnits), kUnits, 2, unitSystem == UnitSystem::Metric ? 0 : 1); c >= 0)
            unitSystem = c == 0 ? UnitSystem::Metric : UnitSystem::Imperial;
    }
    {
        // The right HUD's altitude readout (also the Movement popup's "Altitude gauge").
        static const char *kGauge[2] = {tx(Txt::NoteMsl), tx(Txt::NoteAgl)};
        if (int c = uiChoiceRow(inp, ui, "AltGauge", 0, tx(Txt::LblAltitudeGauge), kGauge, 2, altModeSeaLevel ? 0 : 1); c >= 0)
            altModeSeaLevel = c == 0;
    }
    if (int c = uiChoiceRow(inp, ui, "UiTheme", 0, tx(Txt::LblUiTheme), kUiThemeNames, (int)UiTheme::Count, uiTheme,
                            tx(Txt::TipPanelColoursNightRedKeepsThe));
        c >= 0)
        uiTheme = c; // applied next frame (syncUiTheme)
    {
        float o = windowOpacity;
        if (stepper("WinOpacity", tx(Txt::LblWindowOpacity), o, 0.6f, 1.0f, 0.05f, "%.0f%%", 100.0f,
                    tx(Txt::TipTheWindowsBackground100OpaqueA)))
            windowOpacity = std::clamp(o, 0.6f, 1.0f);
    }

    // ── SCREENSHOTS: keep the interface in the picture (requestScreenshot / reportTakeShot) ──────────────────
    uiSection("DispSec", 6, tx(Txt::SecScreenshots));
    {
        char k1[24], k2[24]; // keyDisplayName's letters rotate through a small pool: copy
        snprintf(k1, sizeof(k1), "%s", keyDisplayName(keybindings[KB_SCREENSHOT].key));
        snprintf(k2, sizeof(k2), "%s", keyDisplayName(keybindings[KB_SCREENSHOT_UI].key));
        uiToggleRow(inp, ui, "ShotUi", 0, uiKitStr(tx(Txt::FmtScreenshotsIncludeTheUi), k1), screenshotUiSetting,
                    uiKitStr(tx(Txt::FmtOffTheSceneAloneTakesOne), k2));
        if (!phone::active())
            uiToggleRow(inp, ui, "ShotUi", 1, tx(Txt::LblIssueReportShotsIncludeTheUi), reportShotUiSetting,
                    tx(Txt::TipTheWindowsAndPanelsYouHad));
    }

    // ── VIDEO (SatelliteSimVideo.cpp): the key / the HUD's video button record to <user data>/videos/ ─────────────
    if (!phone::active()) // (desktop only: a phone records its screen itself)
    {
        uiSection("DispSec", 7, tx(Txt::SecVideo));
        char k1[24];
        snprintf(k1, sizeof(k1), "%s", keyDisplayName(keybindings[KB_VIDEO].key));
        uiToggleRow(inp, ui, "VideoUi", 0, uiKitStr(tx(Txt::FmtVideosIncludeTheUi), k1), videoUiSetting,
                    tx(Txt::TipOffTheSceneAloneYouStill));
        static const char *kFps[] = {"30", "60"};
        const int fc = uiChoiceRow(inp, ui, "VideoFps", 0, tx(Txt::LblFrameRate), kFps, 2, videoFpsSetting > 45.0f ? 1 : 0,
                                   tx(Txt::TipFramesPerSecondOfTheVideo));
        if (fc >= 0)
            videoFpsSetting = fc == 1 ? 60.0f : 30.0f;
        {
            char k2[24];
            snprintf(k2, sizeof(k2), "%s", keyDisplayName(keybindings[KB_VIDEO_FORCED].key));
            uiKV("VideoForced", 0, tx(Txt::LblRecordEveryFrame), uiKitStr(tx(Txt::FmtRecordEveryFrameNote), k2));
        }
        static const char *kScale[] = {"100%", "75%", "50%"};
        const int cur = videoScaleSetting > 0.87f ? 0 : (videoScaleSetting > 0.62f ? 1 : 2);
        const int sc = uiChoiceRow(inp, ui, "VideoScale", 0, tx(Txt::LblResolutionOfTheWindow), kScale, 3, cur,
                                   tx(Txt::TipSmallerFilesTheFrameIsScaled));
        if (sc >= 0)
            videoScaleSetting = sc == 0 ? 1.0f : (sc == 1 ? 0.75f : 0.5f);
        const char *kSound[] = {tx(Txt::OptVideoSoundOff), tx(Txt::OptVideoSoundAll), tx(Txt::OptVideoSoundAmbience)};
        const int so = uiChoiceRow(inp, ui, "VideoSound", 0, tx(Txt::LblVideoSound), kSound, 3,
                                   std::clamp(videoSoundSetting, 0, 2), tx(Txt::TipVideoSound));
        if (so >= 0)
            videoSoundSetting = so;
        if (!videoLastFile_.empty())
            uiKV("VideoLast", 0, tx(Txt::LblLastVideo), uiKitStr("%s", videoLastFile_.c_str()));
    }

    // ── HQ PHOTO (requestPhoto) ────────────────────────────────────────────────────────────────────────────
    uiSection("DispSec", 2, tx(Txt::SecHqPhoto));
    {
        CloudSlider ph[] = {
            {tx(Txt::SldResolutionXWindow), &photoScaleSetting, 1.0f, 4.0f, 1.0f, "%.0f", 227},
            {tx(Txt::SldSettleFrames), &photoSettleFrames, 4.0f, 240.0f, 4.0f, "%.0f", 228},
        };
        buildCloudSliderRows(inp, ui, ph, 2, false);
    }

    // ── STARTUP ────────────────────────────────────────────────────────────────────────────────────────────
    // Turning the intro off does not move the observer: the observer and camera are restored from settings.json.
    uiSection("DispSec", 3, tx(Txt::SecStartup));
    uiToggleRow(inp, ui, "PlayIntro", 0, tx(Txt::LblPlayIntroOnStartup), playIntroOnStartup);
    // The startup graphics chooser (SatelliteSimBootChooser.cpp): asked on the loading screen, before
    // anything heavy loads. A crashed last session shows it regardless.
    uiToggleRow(inp, ui, "AskGfxMode", 0, tx(Txt::LblAskForGraphicsModeOnStartup), askGraphicsModeOnStartup);
    // The hints (SatelliteSimHints.cpp): the first run's and the contextual ones. Replay Intro teaches them again.
    uiToggleRow(inp, ui, "ShowHints", 0, tx(Txt::LblShowHints), hintsEnabled, tx(Txt::TipShowHints));
    settingsButtonRow(searchActive(), CLAY_ID("DispStartupBtns"), [&]()
    {
        if (uiButton(inp, ui, "ReplayIntroBtn", 0, tx(Txt::BtnReplayIntro), nullptr))
        {
            settingsChrome.open = false; // the opening plays over the view, not this window
            startIntroReplay();
        }
    });

    // ── SETTINGS ───────────────────────────────────────────────────────────────────────────────────────────
    uiSection("DispSec", 4, tx(Txt::SecSettings));
    {
        // "Show advanced settings" is the card at the top of this tab.
        if (showAdvancedSettings)
            uiToggleRow(inp, ui, "DevUnboundedToggle", 0, tx(Txt::LblDevModeUnboundedValues), devUnboundedValues,
                        tx(Txt::TipANumberTypedIntoASettings));
    }
    // Deletes settings.json from the user data directory and asks for a restart (a live in-place reset would need
    // a third hand-kept copy of the settings field list).
    if (resetDefaultsMsgTimer > 0.0f)
        resetDefaultsMsgTimer = std::max(0.0f, resetDefaultsMsgTimer - inp.dt);
    settingsButtonRow(searchActive(), CLAY_ID("DispResetRow"), [&]()
    {
        if (uiButton(inp, ui, "ResetDefaultsBtn", 0, resetDefaultsMsgTimer > 0.0f ? tx(Txt::BtnRestartToApply) : tx(Txt::BtnResetToDefaults),
                     tx(Txt::TipDeleteSavedSettingsAndRestoreThe), resetDefaultsMsgTimer > 0.0f))
        {
            std::error_code ec;
            std::filesystem::remove((std::filesystem::path(userDataDir_) / "settings.json"), ec);
            resetDefaultsMsgTimer = 3.0f;
        }
    });
}

// ─── buildSettingsPerformanceTab (2026-10-03, out of the Display tab) ──────
// The frame breakdowns, the knockout toggles, Save snapshot and the automated sweep: profiling tools, behind
// "Show advanced settings".
void SatelliteSim::buildSettingsPerformanceTab(const UIInput &inp, UIRenderer &ui)
{
    const float lw = (float)fs(11) * 14.0f;
    // ── GPU frame breakdown: standardized table with inline proportional timing bars ──────────────────────
    uiSection("PerfSec", 0, tx(Txt::SecGpuFrameMs));
    const float gpuDenom = std::max(gpuMsTotalSmoothed, 0.1f);
    const UITableColumn perfCols[2] = {
        {"Pass", 0.0f, false, false, false},
        {"ms",   (float)fs(11) * 5.2f, true, true, false},
    };
    const Clay_Color kGpuBarCol{110, 185, 255, 130};
    const Clay_Color kCpuBarCol{235, 165, 85, 130};
    if (!searchActive())
        uiTableHeader(inp, ui, "PerfGpuHdr", perfCols, 2);
    static const char *kPerfLabels[8] = {
        tx(Txt::OptSceneDepth), "", tx(Txt::OptOrbitCompute), tx(Txt::OptCloudMarch), tx(Txt::OptFlareCompute), tx(Txt::OptSkyBackgroundDraw), tx(Txt::OptSatelliteStarDraw), tx(Txt::OptUiOverlay)};
    for (int pi = 0; pi < 8; ++pi)
        if (pi != 1) // slot 1 (the retired beam cloud block) always reads 0: no row
        {
            if (searchActive())
                uiKV("PerfGpuKV", pi, kPerfLabels[pi], uiKitStr("%.2f", gpuMsSmoothed[pi]), lw);
            else
            {
                UITableCell c[2] = {
                    {kPerfLabels[pi], Pal::textPrimary, std::clamp(gpuMsSmoothed[pi] / gpuDenom, 0.0f, 1.0f), kGpuBarCol, false},
                    {uiKitStr("%.2f", gpuMsSmoothed[pi]), Pal::volValue, -1.0f, {}, false},
                };
                uiTableRow(inp, ui, "PerfGpuKV", pi, perfCols, c, 2);
            }
        }
    // The 3D models' own buckets (kGpuBucketKeys 8-10): environment probes, the mesh pass, sharp reflections.
    static const char *kPerfLabelsMesh[3] = {tx(Txt::OptEnvProbes), tx(Txt::OptMeshScene), tx(Txt::OptSharpRefl)};
    for (int pi = 0; pi < 3; ++pi)
    {
        if (searchActive())
            uiKV("PerfGpuKV", 9 + pi, kPerfLabelsMesh[pi], uiKitStr("%.2f", gpuMsSmoothed[8 + pi]), lw);
        else
        {
            UITableCell c[2] = {
                {kPerfLabelsMesh[pi], Pal::textPrimary, std::clamp(gpuMsSmoothed[8 + pi] / gpuDenom, 0.0f, 1.0f), kGpuBarCol, false},
                {uiKitStr("%.2f", gpuMsSmoothed[8 + pi]), Pal::volValue, -1.0f, {}, false},
            };
            uiTableRow(inp, ui, "PerfGpuKV", 9 + pi, perfCols, c, 2);
        }
    }
    if (searchActive())
        uiKV("PerfGpuKV", 8, tx(Txt::LblTotal), uiKitStr("%.2f", gpuMsTotalSmoothed), lw, &Pal::textPrimary);
    else
    {
        UITableCell totC[2] = {
            {tx(Txt::LblTotal), Pal::textBright, -1.0f, {}, false},
            {uiKitStr("%.2f", gpuMsTotalSmoothed), Pal::textBright, -1.0f, {}, false},
        };
        UITableRowOpts totO{};
        totO.selected = true;
        uiTableRow(inp, ui, "PerfGpuKV", 8, perfCols, totC, 2, &totO);
    }

    // ── CPU frame breakdown: standardized table with inline timing bars ──────────────────────────────────
    uiSection("PerfSec", 1, tx(Txt::SecCpuFrameMs));
    {
        static const char *kCpuLabels[CPU_COUNT] = {
            tx(Txt::OptBuildUiClay), tx(Txt::OptUpdatePositions), tx(Txt::OptBeamReadbackCluster),
            tx(Txt::OptUpdateStars), tx(Txt::OptLightPollutionDome), tx(Txt::OptUpdatePlanets), tx(Txt::OptOrbitRebake), tx(Txt::OptDebrisCascade), tx(Txt::OptLaunches)};
        float measured = 0.0f;
        for (int ci = 0; ci < CPU_COUNT; ++ci)
            measured += cpuMsSmoothed[ci];
        const float other = std::max(0.0f, inp.dt * 1000.0f - gpuMsTotalSmoothed - measured);
        const float cpuDenom = std::max(measured + other, 0.1f);
        if (!searchActive())
            uiTableHeader(inp, ui, "PerfCpuHdr", perfCols, 2);
        for (int ci = 0; ci < CPU_COUNT; ++ci)
        {
            if (searchActive())
                uiKV("PerfCpuKV", ci, kCpuLabels[ci], uiKitStr("%.2f", cpuMsSmoothed[ci]), lw);
            else
            {
                UITableCell c[2] = {
                    {kCpuLabels[ci], Pal::textPrimary, std::clamp(cpuMsSmoothed[ci] / cpuDenom, 0.0f, 1.0f), kCpuBarCol, false},
                    {uiKitStr("%.2f", cpuMsSmoothed[ci]), Pal::volValue, -1.0f, {}, false},
                };
                uiTableRow(inp, ui, "PerfCpuKV", ci, perfCols, c, 2);
            }
        }
        if (searchActive())
            uiKV("PerfCpuKV", CPU_COUNT, tx(Txt::LblOtherPresentSubmitApp), uiKitStr("%.2f", other), lw, &Pal::textPrimary);
        else
        {
            UITableCell c[2] = {
                {tx(Txt::LblOtherPresentSubmitApp), Pal::textBright, std::clamp(other / cpuDenom, 0.0f, 1.0f), kCpuBarCol, false},
                {uiKitStr("%.2f", other), Pal::textBright, -1.0f, {}, false},
            };
            uiTableRow(inp, ui, "PerfCpuKV", CPU_COUNT, perfCols, c, 2);
        }
    }

    // ── Records: Save snapshot (perf_profiles/profile_log.jsonl) and the automated knockout sweep ──────────
    uiSection("PerfSec", 2, tx(Txt::SecRecord));
    if (snapshotMsgTimer > 0.0f)
        snapshotMsgTimer = std::max(0.0f, snapshotMsgTimer - inp.dt);
    settingsButtonRow(searchActive(), CLAY_ID("PerfRecordBtns"), [&]()
    {
        if (uiButton(inp, ui, "SaveSnapshotBtn", 0, snapshotMsgTimer > 0.0f ? tx(Txt::BtnSaved) : tx(Txt::BtnSaveSnapshot),
                     tx(Txt::TipAppendTheCurrentViewSettingsAnd), snapshotMsgTimer > 0.0f))
            savePerfSnapshot(inp.dt);
        if (phone::active())
            return;
        // +2 steps: the baseline, every measured bit, and the trailing baseline re-measure.
        const char *sweepLabel = sweepActive              ? uiKitStr(tx(Txt::FmtSweeping), sweepStep + 1, sweepBitCount + 2)
                                 : sweepDoneMsgTimer > 0.0f ? tx(Txt::ValSweepSaved)
                                                            : tx(Txt::ValRunKnockoutSweep);
        if (uiButton(inp, ui, "RunSweepBtn", 0, sweepLabel,
                     tx(Txt::TipMeasuresEveryKnockoutBelowInTurn),
                     sweepActive || sweepDoneMsgTimer > 0.0f) &&
            !sweepActive)
            startKnockoutSweep();
    });

    // ── Knockouts: each disables one shader block or dispatch (rendering is wrong while on) to read its cost from
    // the breakdowns above. kDebugToggles drives these rows and the sweep. 1024 (the scene depth pass) reverts the
    // whole shared-depth architecture to pre-unification occlusion.
    if (phone::active()) // (two of them turn the clouds' march on, which no phone runs: web/MOBILE.md, "Three modes")
        return;
    uiSection("PerfSec", 3, tx(Txt::SecKnockoutsSkipAPassToMeasure));
    for (int ti = 0; ti < kDebugToggleCount; ++ti)
    {
        bool on = (debugDisableMask & kDebugToggles[ti].bit) != 0u;
        // "On" = skipped. A sweep owns the mask while it runs.
        if (uiToggleRow(inp, ui, "DebugToggleChk", ti, kDebugToggles[ti].label, on, nullptr, tx(Txt::LblSkip), tx(Txt::LblOn)) && !sweepActive)
            debugDisableMask ^= kDebugToggles[ti].bit;
    }
}

// Everything in a Photometry/Clouds slider row except the slider itself is fixed
// width — this is what's left of the window's total width once the tab strip,
// divider, paddings, label, value readout, gaps, and +/- buttons are subtracted.
// Used for both the CLAY_SIZING_FIXED() the slider renders at AND the hit-test
// math, so they can never disagree — the slider now shrinks with the window
// instead of the old fixed 228px (which could extend past a narrow window).
// Label column width. Was 110, which the longest labels in use ("Mirror slew rate (deg/s)",
// "Beam near-field fade (m)" — 24 chars) overflowed at fs(12) even at uiScale 1.0, and which
// most of the two-word labels overflowed once uiScale went up (fs() scales the FONT; none of
// these layout constants scale with it). 150 fits every current label on one line at uiScale 1.0.
// Raising this costs slider width 1:1 via kSliderFixedLeft, but the slider is clamped to
// kSliderMaxW long before that matters: at the window's 680px minimum the slider still gets
// 680-315-138 = 227 of its 228 max.
static constexpr float kSliderLabelW = 150.0f;
// Minimum slider-row height. The row is FIT, not FIXED, at this value — a label that still wraps
// (long label + high uiScale) grows its row instead of spilling over the next one. It was FIXED,
// which is what made wrapped label text overlap the row below it and run past the bottom of the
// scroll content.
static constexpr float kSliderRowMinH = 28.0f;
static constexpr float kSliderFixedLeft = 140.0f + 1.0f + 14.0f + 4.0f + kSliderLabelW + 6.0f;        // tab strip+divider+pad+label+gap = 315
static constexpr float kSliderFixedRight = 6.0f + 58.0f + 6.0f + 22.0f + 6.0f + 22.0f + 4.0f + 20.0f; // gap+value+gap+minus+gap+plus+pad = 144
static constexpr float kSliderMinW = 80.0f;
static constexpr float kSliderMaxW = 228.0f;
static float settingsSliderWidth(float chromeW)
{
    return glm::clamp(chromeW - kSliderFixedLeft - kSliderFixedRight, kSliderMinW, kSliderMaxW);
}

// ─── buildSettingsPhotometryTab ─────────────────────────────────────────────
void SatelliteSim::buildSettingsPhotometryTab(const UIInput &inp, UIRenderer &ui)
{
    buildSettingsPhotometryRows(inp, ui, 0);
}

// 2026-10-30 (issue 20261029_205641): the photometry slider table serves two tabs. Part 0 is the Photometry tab (how
// satellites and point sources are drawn: exposure, brightness, sky dimming, points, bloom and glare, models,
// the Reflect beams, the bulk export); part 1 is the natural sky the Sky tab shows (the dark-sky gate, the Milky Way
// and its zoomed star clouds, seeing). Slot ids, fold ids and settings keys are unchanged.
void SatelliteSim::buildSettingsPhotometryRows(const UIInput &inp, UIRenderer &ui, int part)
{
    // Layout constants — must match Clay sizing declarations exactly for slider hit-test.
    // Row: [Label(110)] [Slider(responsive)] [Value(58)] [-(22)] [+(22)]  childGap=6
    const float kSliderAbsX = settingsChrome.x + kSliderFixedLeft;
    const float kSliderW = settingsSliderWidth(settingsChrome.w);

    struct PhotoParam
    {
        const char *label;
        float *val;
        float vmin, vmax, step;
        const char *fmt;
        int idx;
    };
    static char photoBufs[57][12];
    PhotoParam photoParams[] = {
        {tx(Txt::SldBrightness), &brightnessScale, 0.05f, 20.0f, 0.25f, "%.2f", 0},
        {tx(Txt::SldDaySuppress), &daySuppression, 5.0f, 5000.0f, 5.0f, "%.0f", 1},
        {tx(Txt::SldMirrorBoost), &mirrorBoost, 50.0f, 1000.0f, 25.0f, "%.0f", 2},
        {tx(Txt::SldVisThreshold), &visThresh, 0.0001f, 0.1f, 0.0001f, "%.3f", 3},
        {tx(Txt::SldHighlightFlare), &highlightFlare, 0.01f, 1.0f, 0.01f, "%.2f", 4},
        {tx(Txt::SldMoonSuppress), &moonSuppression, 0.0f, 500.0f, 5.0f, "%.0f", 5},
        // x the calibrated skyglow model (updateLightPollutionDome): 1 = the sky brightness measured at real sites.
        {tx(Txt::SldSkyglowXCalibrated), &skyglowGain, 0.0f, 10.0f, 0.05f, "%.2f", 6},
        {tx(Txt::SldExtinction), &extinctionCoeff, 0.0f, 1.0f, 0.02f, "%.2f", 7},
        {tx(Txt::SldSunlitSkyVis), &sunlitBgVisibility, 0.0f, 1.0f, 0.01f, "%.2f", 8},
        // Flare architecture overhaul: replaces the deleted per-pixel flareEntries loop with a
        // render-to-texture + blur/streak pipeline (see FlareSourcePC's comment in SatelliteSim.h).
        {tx(Txt::SldFlareGlowGain), &flareGlowGain, 0.0f, 0.01f, 0.0005f, "%.2f", 9},
        {tx(Txt::SldFlareStreak), &flareStreakGain, 0.0f, 1.0f, 0.02f, "%.2f", 10},
        // Dark-sky exposure gate (Milky Way / zodiacal / aurora): the twilight half (the city half is the skyglow
        // model above; slots 11-13 were its old log-ramp sliders, removed 2026-10-28).
        // Twilight half of the same gate. "Twilight end" is the one to reach for first: it is the
        // solar depression at which the sky is considered fully dark, so it directly sets how long
        // after sunset dark-sky features come out (18 deg = real astronomical twilight).
        {tx(Txt::SldTwilightSkyMag), &darkSkyTwilightMag0, 4.0f, 16.0f, 0.25f, "%.1f", 14},
        {tx(Txt::SldTwilightEndDeg), &darkSkyTwilightEndDeg, 0.0f, 30.0f, 0.5f, "%.1f", 15},
        {tx(Txt::SldTwilightAniso), &darkSkyTwilightAniso, 0.0f, 8.0f, 0.25f, "%.2f", 16},
        {tx(Txt::SldMwFadeInS), &mwFadeInTimeS, 0.0f, 120.0f, 1.0f, "%.1f", 17},
        {tx(Txt::SldMwFadeOutS), &mwFadeOutTimeS, 0.0f, 60.0f, 0.5f, "%.1f", 18},
        // (19 / 20 were the old star trails' decay and gain, removed 2026-12-12: free slots.)
        // Datacenter flare mitigation tilt — see AttitudeMode::SunTrackingTilted (SatelliteSim.h)
        // and formatSelectedSatInfo's "Power output" readout. 0-45 deg: past ~45 deg the specular
        // lobe is pitched further from nadir than from zenith, so mitigation gains diminish while
        // the cos(tilt) power cost keeps climbing — not a hard physical limit, just past the
        // useful range for a gimbal-limited real panel.
        {tx(Txt::SldFlareMitigateTiltDeg), &flareMitigationTiltDeg, 0.0f, 45.0f, 1.0f, "%.0f", 21},
        // The mitigated Starmind's bus pitch, live (applyStarmindBusPitch; slot 19 was a removed star-trail slider).
        {tx(Txt::SldStarmindBusPitchDeg), &starmindBusPitchDeg, 0.0f, 40.0f, 1.0f, "%.0f", 19},
        // Shared point-source model (point_style.glsl): satellites, stars and planets are all drawn
        // from their apparent magnitude through these, so equal magnitudes look equal.
        {tx(Txt::SldPointPeakMag), &pointRefMag, -4.0f, 6.0f, 0.1f, "%.1f", 22},
        {tx(Txt::SldPointContrast), &pointGamma, 0.2f, 1.5f, 0.05f, "%.2f", 23},
        {tx(Txt::SldPointLimitMag), &pointLimitMag, 3.0f, 12.0f, 0.1f, "%.1f", 24},
        {tx(Txt::SldPointSizePx), &pointSigmaPx, 0.2f, 2.0f, 0.05f, "%.2f", 25},
        {tx(Txt::SldPointMaxSizePx), &pointSigmaMaxPx, 1.0f, 20.0f, 0.5f, "%.1f", 26},
        {tx(Txt::SldPointScreenScale), &pointScreenScale, 0.0f, 5.0f, 0.05f, "%.2f", 54},
        // Zoom optics (SatelliteSim.h, opticsGainMag): zooming in gathers light like a telescope
        // whose aperture grows with magnification up to this; 7 mm = naked eye (no gain).
        {tx(Txt::SldZoomApertureMaxMm), &zoomApertureMaxMm, 7.0f, 1000.0f, 1.0f, "%.0f", 27},
        // Per-satellite glare sprites (glare.vert/.frag): sharp rays + an anamorphic streak on the
        // brightest glints, over the broad "Flare" bloom above.
        {tx(Txt::SldGlareGain), &glareGain, 0.0f, 4.0f, 0.05f, "%.2f", 28},
        {tx(Txt::SldGlareSizePx), &glareSizePx, 4.0f, 200.0f, 2.0f, "%.0f", 29},
        {tx(Txt::SldGlareThreshold), &glareThreshold, 0.0f, 3.5f, 0.05f, "%.2f", 30},
        {tx(Txt::SldGlareFalloff), &glareFalloff, 0.5f, 8.0f, 0.1f, "%.1f", 31},
        {tx(Txt::SldGlareSpikes), &glareSpikes, 3.0f, 32.0f, 1.0f, "%.0f", 32},
        // Proximity (2026-09-26): the same satellite's glare widens as the camera nears it — 1.0 × the
        // size above at this range and beyond, up to the gain below at zero range. The viewer's model
        // and a mesh resolved in the main view are metres away and take the full gain; a satellite's
        // point sprite from the ground, hundreds of km off, keeps the look tuned on "Glare size (px)".
        {tx(Txt::SldGlareNearGain), &glareNearGain, 1.0f, 8.0f, 0.25f, "%.2f", 33},
        {tx(Txt::SldGlareNearRangeKm), &glareNearRangeKm, 1.0f, 20000.0f, 10.0f, "%.0f", 34},
        // Clusters (2026-10-20, include/glare.glsl): a glare among brighter / many glaring lights gives up its
        // spikes to a soft glow (a pad's floods, a train, the Reflect ring). 0 = every light its own star.
        {tx(Txt::SldGlareClusterMerge), &glareClusterMerge, 0.0f, 1.0f, 0.05f, "%.2f", 38},
        {tx(Txt::SldGlareCrowdShrink), &glareCrowdShrink, 0.0f, 1.0f, 0.05f, "%.2f", 56},
        // Satellite display (2026-10-07, point_style.glsl / sat_flare.comp): a satellite whose model resolves takes
        // its model's surface brightness (0 = the old bright point to the hand-off); bright resolved satellites in view
        // hide faint points, as an eye adapts (0 = off); an unresolved formation is drawn as one point (0 = each member).
        {tx(Txt::SldResolvedSatellites), &satResolvedStrength, 0.0f, 1.0f, 0.05f, "%.2f", 35},
        {tx(Txt::SldSatelliteAdaptation), &satAdaptationStrength, 0.0f, 2.0f, 0.05f, "%.2f", 36},
        {tx(Txt::SldMergeFormations), &formationMergeStrength, 0.0f, 1.0f, 0.05f, "%.2f", 37},
        // The Milky Way (2026-10-28, sat_sky.frag "Milky Way"): its gain under the air and above it, the contrast above it
        // (1 = the photograph's), the blue-grey of rod vision under the air, and the zoomed view's star clouds (the share of
        // the light in sub-texel points) and dust detail.
        {tx(Txt::SldMilkyWayGainGround), &mwGainGround, 0.0f, 4.0f, 0.05f, "%.2f", 39},
        {tx(Txt::SldMilkyWayGainSpace), &mwGainSpace, 0.0f, 8.0f, 0.05f, "%.2f", 40},
        {tx(Txt::SldMilkyWayContrastSpace), &mwContrastSpace, 0.5f, 2.0f, 0.05f, "%.2f", 41},
        {tx(Txt::SldMilkyWayNightVision), &mwNightVision, 0.0f, 1.0f, 0.05f, "%.2f", 42},
        {tx(Txt::SldMilkyWayStarClouds), &mwStarClouds, 0.0f, 1.0f, 0.05f, "%.2f", 43},
        {tx(Txt::SldMilkyWayZoomDetail), &mwZoomDetail, 0.0f, 2.0f, 0.05f, "%.2f", 44},
        // The zoomed star clouds (2026-10-28, issue 20261028_191142): where the zoomed view starts / is complete (an input
        // pixel per panorama texel), the share of lattice cells holding a point, a point's size, the lattice cell (smaller
        // = denser, fainter points), the brightness spread (0 = all points equal), the glow below / above which the faint
        // sky has no / its full share of points, and how fully the emission nebulae stay a smooth glow.
        {tx(Txt::SldMwStarZoomFromPxTexel), &mwZoomFrom, 0.1f, 8.0f, 0.05f, "%.2f", 45},
        {tx(Txt::SldMwStarZoomFullPxTexel), &mwZoomFull, 0.05f, 1.5f, 0.05f, "%.2f", 46},
        {tx(Txt::SldMwStarFill), &mwStarFill, 0.05f, 1.0f, 0.05f, "%.2f", 47},
        {tx(Txt::SldMwStarSizePx), &mwStarSize, 0.3f, 3.0f, 0.05f, "%.2f", 48},
        {tx(Txt::SldMwStarSpacingPx), &mwStarCellPx, 1.0f, 16.0f, 0.25f, "%.2f", 49},
        {tx(Txt::SldMwStarBrightnessSpread), &mwStarLumExp, 0.0f, 0.9f, 0.05f, "%.2f", 50},
        {tx(Txt::SldMwStarFaintSkyFrom), &mwStarFaintLo, 0.0f, 0.05f, 0.0005f, "%.4f", 51},
        {tx(Txt::SldMwStarFaintSkyFull), &mwStarFaintHi, 0.001f, 0.2f, 0.001f, "%.3f", 52},
        {tx(Txt::SldMwStarNebulaExclusion), &mwStarNebula, 0.0f, 1.0f, 0.05f, "%.2f", 53},
        // (55, "Star twinkle rate" / "Turbulence warp", retired 2026-11-03: seeing's three sliders sit in the Sky
        // tab's "Refraction and mirages" section, ids 411 / 440 / 441.)
    };
    auto photoRow = [&](PhotoParam &pp)
    {
        int pi = pp.idx;
        if (!searchRow(CLAY_IDI("PhotoRow", pi).id, pp.label))
            return;
        SearchRowScope inRow(*this);
        if (phone::active())
        {
            phoneSlider(inp, ui, CLAY_IDI("PhotoRow", pi), pp.label, *pp.val, pp.vmin, pp.vmax, pp.step, pp.fmt);
            return;
        }
        snprintf(photoBufs[pi], sizeof(photoBufs[pi]), pp.fmt, *pp.val);
        Clay_String valStr{false, (int32_t)strlen(photoBufs[pi]), photoBufs[pi]};
        float t = glm::clamp((*pp.val - pp.vmin) / (pp.vmax - pp.vmin), 0.0f, 1.0f);

        CLAY(CLAY_IDI("PhotoRow", pi), {.layout = {
                                            .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kSliderRowMinH)},
                                            .padding = {4, 4, 4, 4},
                                            .childGap = 6,
                                            .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_IDI("PhotoLbl", pi), {.layout = {.sizing = {CLAY_SIZING_FIXED(kSliderLabelW), CLAY_SIZING_FIT(0)}}})
            {
                Clay_String lblStr{false, (int32_t)strlen(pp.label), pp.label};
                CLAY_TEXT(lblStr, CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
            }

            CLAY(CLAY_IDI("PhotoSlider", pi), {.layout = {
                                                   .sizing = {CLAY_SIZING_FIXED(kSliderW), CLAY_SIZING_FIXED(16)},
                                                   .childGap = 0,
                                                   .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                               .backgroundColor = Pal::trackBg,
                                               .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool hov = Clay_Hovered();
                if (hov && inp.lmbPressed)
                    draggingPhoto[pi] = true;
                if (!inp.lmbDown)
                    draggingPhoto[pi] = false;
                if (draggingPhoto[pi])
                {
                    float nt = (inp.mouseX - kSliderAbsX) / kSliderW;
                    *pp.val = glm::clamp(pp.vmin + nt * (pp.vmax - pp.vmin), pp.vmin, pp.vmax);
                }
                float fillW = t * kSliderW;
                if (fillW >= 1.0f)
                {
                    CLAY(CLAY_IDI("PhotoFill", pi), {.layout = {.sizing = {CLAY_SIZING_FIXED(fillW), CLAY_SIZING_GROW(0)}},
                                                     .backgroundColor = Pal::btnAccent,
                                                     .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
                }
            }

            (void)valStr;
            numberField(inp, ui, CLAY_IDI("PhotoVal", pi), *pp.val, pp.vmin, pp.vmax, pp.fmt, 58.0f, 12, Pal::volValue, true);

            Clay_Color cMinus = hovPhotoMinus[pi] ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("PhotoMinus", pi), {.layout = {
                                                  .sizing = {CLAY_SIZING_FIXED(22), CLAY_SIZING_FIXED(22)},
                                                  .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                              .backgroundColor = cMinus,
                                              .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovPhotoMinus[pi]);
                sndClick(n, inp.lmbPressed);
                hovPhotoMinus[pi] = n;
                if (hovPhotoMinus[pi] && inp.lmbPressed)
                    *pp.val = sliderStep(*pp.val, -pp.step, pp.vmin, pp.vmax);
                CLAY_TEXT(CLAY_STRING("-"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }

            Clay_Color cPlus = hovPhotoPlus[pi] ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("PhotoPlus", pi), {.layout = {
                                                 .sizing = {CLAY_SIZING_FIXED(22), CLAY_SIZING_FIXED(22)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                             .backgroundColor = cPlus,
                                             .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovPhotoPlus[pi]);
                sndClick(n, inp.lmbPressed);
                hovPhotoPlus[pi] = n;
                if (hovPhotoPlus[pi] && inp.lmbPressed)
                    *pp.val = sliderStep(*pp.val, pp.step, pp.vmin, pp.vmax);
                CLAY_TEXT(CLAY_STRING("+"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }
        }
    };
    // 2026-10-06: the scene-wide exposure (the sky's tonemap: every point source, the Milky Way, clouds) and
    // the Moon's drawn size, moved here from the Clouds / Atmosphere tabs. They keep their cloud slider slots
    // (CloudVal:158 etc.) and settings keys (clouds_v2.exposure_ev ..., clouds.moon_size).
    {
        CloudSlider secExposure[] = {
            {tx(Txt::SldExposureEv), &cv2ExposureEV, -3.0f, 3.0f, 0.05f, "%+.2f", 158},
            {tx(Txt::SldAutoExposureDay), &cv2AutoExposure, 0.0f, 1.0f, 0.05f, "%.2f", 163},
            {tx(Txt::SldAutoExposureTarget), &cv2AutoExposureTarget, 0.2f, 0.6f, 0.01f, "%.2f", 538},
            {tx(Txt::SldHighlightRollOff), &cv2HighlightRolloff, 0.0f, 1.0f, 0.05f, "%.2f", 159},
            {tx(Txt::SldWhiteBalance), &cv2WhiteBalance, 0.0f, 1.0f, 0.05f, "%.2f", 160},
            {tx(Txt::SldWhiteBalanceAtEye), &cv2WbAtEye, 0.0f, 1.0f, 1.0f, "%.0f", 512},
            {tx(Txt::SldWhiteBalanceHoldDeg), &cv2WbHoldDeg, 1.5f, 15.0f, 0.5f, "%.1f", 513},
            {tx(Txt::SldWhiteBalanceCloudSun), &cv2WbCloudSun, 0.0f, 1.0f, 1.0f, "%.0f", 537},
            {tx(Txt::SldTonemap0Exponential1Agx), &cv2Tonemap, 0.0f, 1.0f, 1.0f, "%.0f", 349},
            {tx(Txt::SldAgxSaturation), &cv2ToneSat, 0.0f, 2.0f, 0.05f, "%.2f", 350},
            {tx(Txt::SldAgxContrast), &cv2ToneContrast, 0.5f, 2.0f, 0.05f, "%.2f", 351},
            {tx(Txt::SldAgxRange), &cv2ToneRange, 0.5f, 2.0f, 0.05f, "%.2f", 536},
            // The Moon's size, relief and shadows: the Sky tab (2026-10-28).
        };
        if (part == 0 && uiFold(inp, "PhotoSec", 20, tx(Txt::SecExposure))) // (folds like the Clouds tab's sections, 2026-10-30)
        {
            buildCloudSliderRows(inp, ui, secExposure, (int)(sizeof(secExposure) / sizeof(secExposure[0])));
            uiToggleRow(inp, ui, "PhotoCoronagraph", 0, tx(Txt::LblCoronagraph), inertialOcculter, tx(Txt::TipCoronagraph));
            uiToggleRow(inp, ui, "PhotoEclipseGlasses", 0, tx(Txt::LblEclipseGlasses), eclipseGlasses, tx(Txt::TipEclipseGlasses));
        }
    }
    // 2026-10-03: grouped by what they act on (each row keeps its idx: PhotoVal:<idx> etc.).
    struct PhotoGroup
    {
        const char *title;
        int ids[11];
        int n;
    };
    static const PhotoGroup kGroups[] = {
        {tx(Txt::SecBrightness), {0, 2, 3, 4, 21, 19}, 6}, // 19 (2026-12-13): the mitigated Starmind's bus pitch
        {tx(Txt::LblSkyDimming), {1, 5, 6, 7, 8}, 5},
        // 35-38 (2026-10-21): in the table since 2026-10-07 / 10-20 but in no group, so never drawn (settings.json only).
        {tx(Txt::LblPointSources), {22, 23, 24, 25, 26, 27, 35, 36, 37}, 9},
        {tx(Txt::LblBloomAndGlare), {9, 10, 28, 29, 30, 31, 32, 33, 34, 38, 56}, 11},
        {tx(Txt::LblDarkSkyMilkyWayZodiacalLight), {11, 12, 13, 14, 15, 16, 17, 18}, 8},
        // 39-53 (2026-10-28): the Milky Way's look (in the table since the morning but in no group: settings.json only)
        // and its zoomed star clouds (issue 20261028_191142).
        {tx(Txt::LblMilkyWay), {39, 40, 41, 42, 44}, 5},
        {tx(Txt::LblMilkyWayStarCloudsZoomedIn), {43, 45, 46, 47, 48, 49, 50, 51, 52, 53}, 10},
        // Seeing: no photometry rows since 2026-11-03 (54 / 55 retired); its three sliders are drawn below.
        {tx(Txt::LblSeeingTwinkleTurbulence), {}, 0},
    };
    for (int g = 0; g < (int)(sizeof(kGroups) / sizeof(kGroups[0])); ++g)
    {
        // Groups 4, 5, 6 and 7 (dark sky, Milky Way, its star clouds, seeing) are the Sky tab's.
        const bool skyGroup = g == 4 || g == 5 || g == 6 || g == 7;
        if (skyGroup != (part == 1))
            continue;
        if (!uiFold(inp, "PhotoSec", g, kGroups[g].title))
            continue;
        // 2026-10-28 (the settings round-up): the switch beside its sliders (the zoomed Milky Way had no UI).
        if (strncmp(kGroups[g].title, "MILKY WAY STAR CLOUDS", 21) == 0)
            uiToggleRow(inp, ui, "PhotoMwZoom", 0, tx(Txt::LblMilkyWayZoomedDetail), mwZoomOn,
                        tx(Txt::TipZoomedInTheDenoisedGlowDust));
        if (strcmp(kGroups[g].title, tx(Txt::LblSeeingTwinkleTurbulence)) == 0)
        {
            // Seeing (2026-11-03, issue 20261103_191106): the turbulence's strength (x Cn^2: the image motion, the blur
            // and the stars' twinkle), its eddy size and how fast it evolves on sim time (SatelliteSimTurbulence.cpp).
            CloudSlider se[] = {
                {tx(Txt::SldAirTurbulenceX), &refrTurbulence, 0.0f, 20.0f, 0.1f, "%.1f", 411},
                {tx(Txt::SldTurbulenceCellSizeX), &turbCellSize, 0.25f, 4.0f, 0.05f, "%.2f", 440},
                {tx(Txt::SldTurbulenceSpeedX), &turbSpeed, 0.0f, 4.0f, 0.05f, "%.2f", 441},
            };
            buildCloudSliderRows(inp, ui, se, (int)(sizeof(se) / sizeof(se[0])), false);
        }
        for (int k = 0; k < kGroups[g].n; ++k)
            for (auto &pp : photoParams)
                if (pp.idx == kGroups[g].ids[k])
                    photoRow(pp);
        if (strcmp(kGroups[g].title, tx(Txt::LblBloomAndGlare)) == 0)
        {
            // Model glare (2026-11-12, issue 20261112_195153, mesh_bloom.frag): a resolved model's own bloom past white.
            // Slot 620 (621 reserved).
            CloudSlider mg[] = {{tx(Txt::SldModelGlare), &meshGlareGain, 0.0f, 4.0f, 0.05f, "%.2f", 620}};
            buildCloudSliderRows(inp, ui, mg, 1, false);
        }
    }

    if (part == 1)
        return;
    // Occlusion between satellite parts (geometry-model types): 0 = Off, 1 = Starmind (default), 2 = All.
    if (uiFold(inp, "PhotoSec", 10, tx(Txt::SecSatelliteModels)))
    {
        if (!phone::active())
        {
            static const char *kOccModes[3] = {tx(Txt::OptOccOff), tx(Txt::OptOccStarmind), tx(Txt::OptOccAll)};
            if (int c = uiChoiceRow(inp, ui, "SatOcclusionChk", 0, tx(Txt::LblPartOcclusion), kOccModes, 3,
                                    std::clamp(satPartOcclusion, 0, 2), tx(Txt::TipPartsOfAModelledSatelliteShadow));
                c >= 0)
                satPartOcclusion = c;
        }
        uiToggleRow(inp, ui, "EnvReflChk", 0, tx(Txt::LblFullRendererReflections), envReflections,
                    tx(Txt::TipSatelliteModelsReflectAndAreLit));
        uiToggleRow(inp, ui, "SharpReflChk", 0, tx(Txt::LblSharpMirrorReflections), sharpReflections,
                    tx(Txt::TipMirrorsAReflectOrbitalMembraneQuartz));
        uiToggleRow(inp, ui, "MeshShadowChk", 0, tx(Txt::LblMeshShadowMaps), meshShadowMaps,
                    tx(Txt::TipMeshShadowMaps));
    }
    // The Reflect-Orbital beams were their own tab (Beams); they are satellite lighting, so they fold in here.
    if (uiFold(inp, "PhotoSec", 30, tx(Txt::SecReflectOrbitalBeams)))
        buildSettingsBeamsTab(inp, ui);
    if (!phone::active()) buildBulkExportRows(inp, ui); // (it writes a CSV beside the app)
}

// ─── buildBulkExportRows (benchmarking M10) ──────────────────────────────────
// Photometry tab: source (the selected satellite or a constellation), window, cadence, and an
// Export / Cancel button with progress. The constraints are SatBench's defaults, stated in the UI.
void SatelliteSim::buildBulkExportRows(const UIInput &inp, UIRenderer &ui)
{
    // Pick up a finished worker's result (and join it) on the UI thread.
    if (!bulkRunning.load() && bulkThread.joinable())
    {
        bulkThread.join();
        std::lock_guard<std::mutex> lk(bulkMutex);
        snprintf(bulkStatus, sizeof(bulkStatus), "%s", bulkResult.c_str());
    }
    if (bulkSource >= (int)constellations.size())
        bulkSource = -1;
    if (bulkSource < 0)
        snprintf(bulkSourceBuf, sizeof(bulkSourceBuf), tx(Txt::FmtSelectedSatellite));
    else
        snprintf(bulkSourceBuf, sizeof(bulkSourceBuf), "%s", constellations[bulkSource].name.c_str());
    snprintf(bulkWindowBuf, sizeof(bulkWindowBuf), bulkWindowIdx == 0 ? tx(Txt::FmtNext24H) : tx(Txt::FmtNext7Days));
    snprintf(bulkCadenceBuf, sizeof(bulkCadenceBuf), tx(Txt::FmtEveryS), kBulkCadenceS[bulkCadenceIdx]);
    const bool running = bulkRunning.load();
    if (running)
        snprintf(bulkProgressBuf, sizeof(bulkProgressBuf), tx(Txt::FmtCancel), 100.0f * bulkProgress.load());

    auto label = [&](const char *s, Clay_Color c, float size)
    {
        Clay_String str{false, (int32_t)strlen(s), s};
        CLAY_TEXT(str, CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size)}));
    };
    // One labelled row with a button; returns true when the button was clicked.
    auto row = [&](int id, const char *name, const char *value, bool &hov, const char *tip)
    {
        bool clicked = false;
        if (!searchRow(CLAY_IDI("BulkRow", id).id, uiKitStr(tx(Txt::FmtBulkExport), name)))
            return false;
        SearchRowScope inRow(*this);
        CLAY(CLAY_IDI("BulkRow", id), {.layout = {
                                           .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28)},
                                           .padding = {4, 4, 4, 4},
                                           .childGap = 8,
                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_IDI("BulkRowLbl", id), {.layout = {.sizing = {CLAY_SIZING_FIXED(kSliderLabelW), CLAY_SIZING_FIT(0)}}})
            {
                label(name, Pal::volLabel, 12);
            }
            CLAY(CLAY_IDI("BulkRowBtn", id), {.layout = {
                                                  .sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(22)},
                                                  .padding = {10, 10, 0, 0},
                                                  .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                              .backgroundColor = hov ? Pal::btnHover : Pal::btnIdle,
                                              .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hov);
                sndClick(n, inp.lmbPressed);
                hov = n;
                clicked = n && inp.lmbPressed;
                ui.tooltip(inp, n, tip, fs(11));
                label(value, Pal::btnLabel, 11);
            }
        }
        return clicked;
    };

    uiSection("PhotoSec", 11, tx(Txt::SecBulkExportSamplesCsv));
    if (row(0, "Source", bulkSourceBuf, hovBulkSource, "Click to cycle between selected satellite and constellation") &&
        !running)
        bulkSource = bulkSource + 1 >= (int)constellations.size() ? -1 : bulkSource + 1;
    if (row(1, "Window", bulkWindowBuf, hovBulkWindow, "From current simulation time") && !running)
        bulkWindowIdx = (bulkWindowIdx + 1) % 2;
    if (row(2, "Cadence", bulkCadenceBuf, hovBulkCadence, "Sampling interval during each pass") && !running)
        bulkCadenceIdx = (bulkCadenceIdx + 1) % 3;
    if (row(3, "Export", running ? bulkProgressBuf : "Export CSV", hovBulkGo,
            running ? "Cancel export" : "Sample all visible passes for the current observer"))
        startBulkExport();
    if (!searchActive())
    CLAY(CLAY_ID("BulkNotes"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                           .padding = {4, 4, 2, 2},
                                           .childGap = 2,
                                           .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        if (bulkStatus[0])
            label(bulkStatus, Pal::textDim, 11);
    }
}

// ─── UI kit (2026-10-03) ─────────────────────────────────────────────────────
// The shared blocks of the info, trace, bookmarks and settings windows, in the Cinematics window's style (see the
// header's comment). Every id is (key, index): a key is a literal per call site, the index separates rows.
namespace
{
    Clay_String kitStr(const char *s) { return Clay_String{false, (int32_t)strlen(s), s}; }
    constexpr Clay_Color kInset = {14, 14, 16, 220};      // stat tiles, lists
    constexpr Clay_Color kBtnOff = {24, 24, 25, 160};     // a disabled button
}

const char *SatelliteSim::uiKitStr(const char *fmt, ...)
{
    static char ring[1024][160];
    char *b = ring[uiKitBufN_ % 1024];
    ++uiKitBufN_;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(ring[0]), fmt, ap);
    va_end(ap);
    return b;
}

bool SatelliteSim::uiHovRoll(uint32_t id, bool nowHov)
{
    bool &prev = uiHov_[id];
    sndRollover(nowHov, prev);
    prev = nowHov;
    return nowHov;
}

Clay_ElementDeclaration SatelliteSim::uiHudPanel(const Clay_FloatingElementConfig &fl, uint16_t childGap)
{
    Clay_ElementDeclaration d{};
    d.layout.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)};
    d.layout.padding = {10, 10, 8, 8};
    d.layout.childGap = childGap;
    d.layout.layoutDirection = CLAY_TOP_TO_BOTTOM;
    d.backgroundColor = Pal::panelBg;
    d.cornerRadius = CLAY_CORNER_RADIUS(Style::panelCornerRadius);
    d.floating = fl;
    return d;
}

void SatelliteSim::uiKeycap(Clay_ElementId id, float w, float h, Clay_CornerRadius rad, const char *label, uint16_t fsz,
                            bool target, bool down, float pulse, const Clay_FloatingElementConfig *fl, float alpha)
{
    auto mix = [](Clay_Color a, Clay_Color b, float t) -> Clay_Color
    { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; };
    Clay_Color bg = down     ? Pal::tutHeld
                    : target ? mix(Pal::tutTargetDim, Pal::tutTargetLit, pulse)
                             : Pal::btnIdle;
    Clay_Color bc = (target || down) ? Clay_Color{Pal::tutHot.r, Pal::tutHot.g, Pal::tutHot.b, 140.0f + 115.0f * pulse}
                                     : Clay_Color{Pal::textPrimary.r, Pal::textPrimary.g, Pal::textPrimary.b, 40};
    Clay_Color lc = Pal::btnLabel;
    bg.a *= alpha;
    bc.a *= alpha;
    lc.a *= alpha;
    const uint16_t bw = target ? 2 : 1;
    Clay_ElementDeclaration d{};
    d.layout.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(h)};
    d.layout.childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER};
    d.backgroundColor = bg;
    d.cornerRadius = rad;
    if (fl)
        d.floating = *fl;
    d.border = {.color = bc, .width = {bw, bw, bw, bw, 0}};
    CLAY(id, d)
    {
        if (label && label[0])
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = lc, .fontSize = fsz, .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
}

SatelliteSim::ActionLabel SatelliteSim::actionLabel(int kb, bool gamepad) const
{
    ActionLabel l{};
    const char *s = "-"; // unbound, or no such action
    if (kb >= 0 && kb < (int)keybindings.size())
    {
        const KeyBinding &b = keybindings[kb];
        if (gamepad)
            s = b.gpButton < 0 ? "-" : gamepadButtonDisplayName(b.gpButton);
        else
            s = keyDisplayName(b.key); // "-" for an unbound key
    }
    snprintf(l.s, sizeof(l.s), "%s", s);
    return l;
}

float SatelliteSim::uiBottomClearance(float screenH, float minClear, float gap)
{
    float clear = minClear;
    for (const Clay_ElementId id : {CLAY_ID("LeftPanel"), CLAY_ID("RightPanel")})
        if (const Clay_ElementData d = Clay_GetElementData(id); d.found && d.boundingBox.height > 0.0f)
            clear = std::max(clear, screenH - d.boundingBox.y + gap);
    return clear;
}

// ─── Settings search (2026-10-28, issue 20261028_222345) ─────────────────────────────────────────────────
// See SettingsSearch in SatelliteSim.h. A row matches when every word of the query is in its label (or in its
// section's title, which lists the whole section). Case-insensitive substrings; no ranking: rows keep their tab
// and section order, under the tab's and the section's headings.
bool SatelliteSim::searchMatch(const char *text) const
{
    if (!text || !*text || search_.words.empty())
        return false;
    std::string t = text;
    for (char &c : t)
        c = (char)std::tolower((unsigned char)c);
    for (const std::string &w : search_.words)
        if (t.find(w) == std::string::npos)
            return false;
    return true;
}

void SatelliteSim::searchSection(const char *title)
{
    if (!search_.on)
        return;
    search_.sec = title ? title : "";
    search_.secShown = false;
    search_.secMatch = searchMatch(title);
}

bool SatelliteSim::searchRow(uint32_t id, const char *label, const char *tip)
{
    SettingsSearch &S = search_;
    if (!S.on || S.rowDepth > 0)
        return true;
    if (id != 0u && S.seen.count(id))
        return false; // drawn already (a slider slot listed in two tabs)
    (void)tip;        // labels only: tips are sentences, and matched every row of a tab
    if (!S.secMatch && !searchMatch(label))
        return false;
    if (id != 0u)
        S.seen.insert(id);
    if (S.countOnly)
    {
        ++S.hiddenMatches;
        return false;
    }
    ++S.matches;
    // The headings this row sits under, drawn once: the tab (a link to it), then its section.
    if (!S.tabShown)
    {
        S.tabShown = true;
        const char *tn = settingsTabName(S.tab);
        const Clay_ElementId hid = CLAY_IDI("SrchTab", S.tab);
        CLAY(hid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(touchMin(0.0f))},
                              .padding = {6, 6, 4, 4},
                              .childGap = 8,
                              .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                              .layoutDirection = CLAY_LEFT_TO_RIGHT},
                   .backgroundColor = uiHov_[hid.id] ? Pal::btnHover : Pal::sectionHdr,
                   .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            const bool h = Clay_Hovered();
            phoneTarget();
            uiHovRoll(hid.id, h);
            CLAY_TEXT((Clay_String{false, (int32_t)strlen(tn), tn}),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            CLAY(CLAY_IDI("SrchTabGap", S.tab), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
            CLAY_TEXT(txc(Txt::NoteOpenTab), CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            if (h && searchClickPending_ < 0 && uiInputLmbPressed_)
                searchClickPending_ = S.tab;
        }
    }
    if (!S.secShown && !S.sec.empty())
    {
        S.secShown = true;
        const uint32_t n = (uint32_t)(S.hdrN++);
        CLAY(CLAY_IDI("SrchSec", n), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {2, 0, 6, 1}}})
        {
            S.text.push_back(S.sec); // Clay reads the text when the frame is recorded: a copy that outlives S.sec
            const std::string &t = S.text.back();
            CLAY_TEXT((Clay_String{false, (int32_t)t.size(), t.c_str()}),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    }
    return true;
}

// The Settings body with a query: the tabs whose name matches, then every tab's matching rows in the strip's order.
// The advanced tabs are searched while they are hidden too, and counted ("N more in the advanced tabs").
void SatelliteSim::buildSettingsSearchBody(const UIInput &inp, UIRenderer &ui)
{
    SettingsSearch &S = search_;
    S.matches = S.hiddenMatches = S.hdrN = 0;
    S.seen.clear();
    S.text.clear();
    uiInputLmbPressed_ = inp.lmbPressed;
    // Tabs by name.
    int tabHits = 0;
    for (int ti : kSettingsStrip)
    {
        if (ti < 0 || (settingsTabIsAdvanced(ti) && !showAdvancedSettings) || !searchMatch(settingsTabName(ti)) || (ti == 12 && weatherSettingsHidden()))
            continue;
        if (tabHits++ == 0)
            uiKV("SrchTabsKV", 0, "", tx(Txt::ValTabs), 4.0f, &Pal::textHint);
        if (uiButton(inp, ui, "SrchTabBtn", ti, uiKitStr(tx(Txt::FmtOpen), settingsTabName(ti)), nullptr))
            searchClickPending_ = ti;
    }
    S.on = true;
    for (int ti : kSettingsStrip)
    {
        if (ti < 0 || ti == 11 || (ti == 12 && weatherSettingsHidden())) // headings; Attributions has no settings
            continue;
        S.tab = ti;
        S.tabShown = false;
        S.sec.clear();
        S.secShown = S.secMatch = false;
        S.countOnly = settingsTabIsAdvanced(ti) && !showAdvancedSettings;
        buildSettingsTabBody(inp, ui, ti);
    }
    S.on = false;
    S.countOnly = false;
    S.rowDepth = 0;
    if (S.hiddenMatches > 0)
    {
        uiKV("SrchHiddenKV", 0, "",
             uiKitStr(tx(Txt::FmtMoreInTheAdvancedTabsThe), S.hiddenMatches),
             4.0f, &Pal::textDim);
        if (uiButton(inp, ui, "SrchShowAdv", 0, tx(Txt::BtnShowAdvancedSettings), tx(Txt::TipShowTheRenderingTabsDisplayShow)))
            showAdvancedSettings = true;
    }
    if (S.matches == 0 && S.hiddenMatches == 0 && tabHits == 0)
        uiKV("SrchNoneKV", 0, "", tx(Txt::ValNoSettingMatchesTheSearch), 4.0f, &Pal::textDim);
}

void SatelliteSim::uiSection(const char *key, int idx, const char *title)
{
    if (search_.on)
    {
        searchSection(title); // a heading, drawn above its first matching row
        return;
    }
    CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx * 2u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                 .padding = {0, 0, 10, 2}}})
    {
        CLAY_TEXT(kitStr(title), CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx * 2u + 1u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}},
                                                           .backgroundColor = Pal::divider}) {}
}

bool SatelliteSim::uiFold(const UIInput &inp, const char *key, int idx, const char *title)
{
    if (search_.on)
    {
        searchSection(title);
        return true;
    }
    const Clay_ElementId id = CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x50000u);
    bool &open = uiFoldOpen_[id.id];
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(touchMin(24))},
                         .padding = {8, 10, 0, 0},
                         .childGap = 8,
                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
              .backgroundColor = uiHov_[id.id] ? Pal::btnHover : Pal::sectionHdr,
              .cornerRadius = CLAY_CORNER_RADIUS(3)})
    {
        const bool n = Clay_Hovered();
        uiHovRoll(id.id, n);
        phoneTarget();
        if (n && inp.lmbPressed)
            open = !open;
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x60000u), {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIT(0)},
                                                                              .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
        {
            CLAY_TEXT(open ? CLAY_STRING("-") : CLAY_STRING("+"),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12)}));
        }
        CLAY_TEXT(kitStr(title), CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    return open;
}

void SatelliteSim::uiKV(const char *key, int idx, const char *label, const char *value, float labelW, const Clay_Color *valueColor)
{
    // Searching: a readout with a label is a row; a note (no label) is left out.
    if (search_.on && search_.rowDepth == 0 && (!label || !*label || !searchRow(CLAY_SIDI(kitStr(key), (uint32_t)idx).id, label)))
        return;
    // (a phone: the label over its value where both would not fit side by side)
    const bool stacked = phone::active() && labelW > 0.0f && labelW > settingsChrome.w * 0.45f && label && *label;
    const float lw = labelW > 0.0f ? labelW : (float)fs(11) * 8.0f;
    CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                            .padding = {2, 2, 1, 1},
                                                            .childGap = 8,
                                                            .childAlignment = {.y = stacked ? CLAY_ALIGN_Y_TOP : CLAY_ALIGN_Y_CENTER},
                                                            .layoutDirection = stacked ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
    {
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x10000u), {.layout = {.sizing = {CLAY_SIZING_FIXED(lw), CLAY_SIZING_FIT(0)}}})
        {
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
        // No clip here: Clay never compresses a clip (scroll) container's children, so the text below could not wrap.
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x20000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            // Words wrap (2026-10-21 QA): a long value ("Next launch: Starship, Pacific polar sea platform 2 off
            // Point Conception (fictional), in 0.3 h") ran past the window's edge and was cut mid-word.
            CLAY_TEXT(kitStr(value), CLAY_TEXT_CONFIG({.textColor = valueColor ? *valueColor : Pal::volValue, .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_WORDS}));
        }
    }
}

void SatelliteSim::uiStatTile(const char *key, int idx, const char *label, const char *value, Clay_Color valueColor)
{
    if (!searchRow(CLAY_SIDI(kitStr(key), (uint32_t)idx).id, label))
        return;
    CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                            .padding = {8, 8, 5, 6},
                                                            .childGap = 1,
                                                            .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                                 .backgroundColor = kInset,
                                                 .cornerRadius = CLAY_CORNER_RADIUS(4),
                                                 .clip = {.horizontal = true}})
    {
        CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        CLAY_TEXT(kitStr(value), CLAY_TEXT_CONFIG({.textColor = valueColor, .fontSize = fs(15), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
}

bool SatelliteSim::uiButton(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, const char *tip,
                            bool on, bool enabled, bool grow)
{
    const Clay_ElementId id = CLAY_SIDI(kitStr(key), (uint32_t)idx);
    if (!searchRow(id.id, label)) // a button on its own is a row (Settings search); inside a row it always draws
        return false;
    const bool hovPrev = enabled && uiHov_[id.id];
    const Clay_Color bg = !enabled ? kBtnOff : on ? (hovPrev ? Pal::btnAccentHv : Pal::btnAccent) : (hovPrev ? Pal::btnHover : Pal::btnIdle);
    bool clicked = false;
    CLAY(id, {.layout = {.sizing = {grow ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(touchMin(0.0f)), CLAY_SIZING_FIXED(touchMin((float)fs(20)))},
                         .padding = {(uint16_t)(phone::active() ? 12 : 8), (uint16_t)(phone::active() ? 12 : 8), 0, 0},
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
              .backgroundColor = bg,
              .cornerRadius = CLAY_CORNER_RADIUS(3)})
    {
        const bool n = Clay_Hovered();
        if (enabled)
        {
            uiHovRoll(id.id, n);
            sndClick(n, inp.lmbPressed);
            clicked = n && inp.lmbPressed;
        }
        if (tip)
            ui.tooltip(inp, n, tip, fs(11));
        CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = enabled ? Pal::btnLabel : Pal::textHint, .fontSize = fs(11),
                                                   .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    return clicked;
}

bool SatelliteSim::uiDangerButton(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, const char *tip,
                                  bool armed, bool enabled, bool grow)
{
    const Clay_ElementId id = CLAY_SIDI(kitStr(key), (uint32_t)idx);
    if (!searchRow(id.id, label))
        return false;
    const bool hovPrev = enabled && uiHov_[id.id];
    const Clay_Color bg = !enabled ? kBtnOff : armed ? Pal::btnDangerArmed : (hovPrev ? Pal::btnDangerHv : Pal::btnDanger);
    bool clicked = false;
    // The same size as uiButton (2026-10-20: Explode sits in one row with Trace pass / Go to / Track).
    CLAY(id, {.layout = {.sizing = {grow ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(touchMin(0.0f)), CLAY_SIZING_FIXED(touchMin((float)fs(20)))},
                         .padding = {(uint16_t)(phone::active() ? 12 : 8), (uint16_t)(phone::active() ? 12 : 8), 0, 0},
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
              .backgroundColor = bg,
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .border = {.color = enabled ? Pal::btnDangerArmed : kBtnOff, .width = CLAY_BORDER_ALL(1)}})
    {
        const bool n = Clay_Hovered();
        if (enabled)
        {
            uiHovRoll(id.id, n);
            sndClick(n, inp.lmbPressed);
            clicked = n && inp.lmbPressed;
        }
        if (tip)
            ui.tooltip(inp, n, tip, fs(11));
        CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = enabled ? Pal::btnLabel : Pal::textHint, .fontSize = fs(11),
                                                   .wrapMode = CLAY_TEXT_WRAP_NONE}));
    }
    return clicked;
}

bool SatelliteSim::uiToggleRow(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label, bool &v,
                               const char *tip, const char *onText, const char *offText)
{
    if (!searchRow(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x30000u).id, label, tip))
        return false;
    SearchRowScope inRow(*this);
    bool changed = false;
    const bool onPhone = phone::active(); // the whole line is the switch
    const Clay_ElementId rowId = CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x30000u);
    const bool rowPr = onPhone && Clay_PointerOver(rowId);
    CLAY(rowId, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(touchMin((float)fs(20) + 6.0f))},
                                                                        .padding = {2, 2, 2, 2},
                                                                        .childGap = 8,
                                                                        .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                        .layoutDirection = CLAY_LEFT_TO_RIGHT},
                 .backgroundColor = rowPr ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
                 .cornerRadius = CLAY_CORNER_RADIUS(6)})
    {
        if (onPhone)
        {
            const bool n = Clay_Hovered();
            sndClick(n, inp.lmbPressed);
            if (n && inp.lmbPressed)
            {
                v = !v;
                changed = true;
            }
        }
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x40000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            const bool h = Clay_Hovered();
            if (tip)
                ui.tooltip(inp, h, tip, fs(11));
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
        }
        const Clay_ElementId id = CLAY_SIDI(kitStr(key), (uint32_t)idx);
        const bool hovPrev = !onPhone && uiHov_[id.id];
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(onPhone ? 46 : 40)), CLAY_SIZING_FIXED((float)fs(onPhone ? 24 : 20))},
                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = v ? (hovPrev ? Pal::btnAccentHv : Pal::btnAccent) : (hovPrev ? Pal::btnHover : Pal::btnIdle),
                  .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            const bool n = !onPhone && Clay_Hovered();
            uiHovRoll(id.id, n);
            if (!onPhone)
                sndClick(n, inp.lmbPressed);
            if (tip)
                ui.tooltip(inp, n, tip, fs(11));
            if (n && inp.lmbPressed)
            {
                v = !v;
                changed = true;
            }
            CLAY_TEXT(kitStr(v ? onText : offText), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(11)}));
        }
    }
    return changed;
}

int SatelliteSim::uiChoiceRow(const UIInput &inp, UIRenderer &ui, const char *key, int idx, const char *label,
                              const char *const *options, int count, int current, const char *tip)
{
    if (!searchRow(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x30000u).id, label, tip))
        return -1;
    SearchRowScope inRow(*this);
    int picked = -1;
    if (phone::active()) // the label over its choices, as many to a line as fit
    {
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x30000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                            .padding = {2, 2, 6, 4},
                                                                            .childGap = 6,
                                                                            .layoutDirection = CLAY_TOP_TO_BOTTOM}})
        {
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
            float widest = 0.0f;
            for (int i = 0; i < count; ++i)
                widest = std::max(widest, ui.textAdvance(options[i], (int)strlen(options[i]), 13.0f) + 14.0f);
            const float room = phoneContentW();
            const int cols = std::clamp((int)((room + 6.0f) / (std::max(widest, 44.0f) + 6.0f)), 1, std::max(1, count));
            const int c = phoneGrid(inp, ui, key, nullptr, options, count, cols, 44.0f, current);
            if (c >= 0 && c != current)
                picked = c;
        }
        return picked;
    }
    CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x30000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT((float)fs(20) + 6.0f)},
                                                                        .padding = {2, 2, 2, 2},
                                                                        .childGap = 4,
                                                                        .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                        .layoutDirection = CLAY_LEFT_TO_RIGHT}})
    {
        CLAY(CLAY_SIDI(kitStr(key), (uint32_t)idx + 0x40000u), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
        {
            const bool h = Clay_Hovered();
            if (tip)
                ui.tooltip(inp, h, tip, fs(11));
            CLAY_TEXT(kitStr(label), CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
        }
        for (int i = 0; i < count; ++i)
            if (uiButton(inp, ui, key, idx * 32 + i + 0x50000, options[i], nullptr, i == current) && i != current)
                picked = i;
    }
    return picked;
}

// Text shown as a readout until clicked, then a text box (the time bar's clock, the coordinates): the readout keeps
// its own formatting (units, a hemisphere letter), the box starts with `editText`.
bool SatelliteSim::inlineTextField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, const char *shown,
                                   const std::string &editText, std::string &out, float width, float fontPx,
                                   Clay_Color color, const char *tip)
{
    bool committed = false;
    if (textEdit_.doneId == id.id)
    {
        out = textEdit_.doneBuf;
        textEdit_.doneId = 0;
        committed = true;
    }
    if (textEdit_.id == id.id)
    {
        // width <= 0: the box keeps the width the readout had (last frame's layout), so nothing beside it moves.
        float w = width;
        if (w <= 0.0f)
        {
            const Clay_ElementData d = Clay_GetElementData(id);
            w = d.found ? d.boundingBox.width : (float)fs((int)fontPx) * 12.0f;
        }
        std::string v = editText;
        textField(inp, ui, id, v, w, fontPx, nullptr, 96);
        return committed;
    }
    const uint16_t f = fs((int)fontPx);
    const bool hovPrev = Clay_PointerOver(id);
    CLAY(id, {.layout = {.sizing = {width > 0.0f ? CLAY_SIZING_FIXED(width) : CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(touchMin((float)f + 8.0f))},
                         .padding = {4, 4, 0, 0},
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
              .backgroundColor = hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .border = {.color = hovPrev ? Pal::fieldBorderHv : Clay_Color{0, 0, 0, 0}, .width = CLAY_BORDER_ALL(1)}})
    {
        const bool hov = Clay_Hovered();
        phoneTarget();
        if (tip)
            ui.tooltip(inp, hov, tip, fs(11));
        const char *s = textFieldStr(shown);
        CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                  CLAY_TEXT_CONFIG({.textColor = color, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        if (hov && inp.lmbPressed)
        {
            textEditFocus(id.id, editText);
            textEdit_.drawn = textEdit_.hovered = true;
        }
    }
    return committed;
}

// ─── Text fields (2026-10-03) ────────────────────────────────────────────────
// One field at a time has the keyboard (textEdit_). Click a field to focus it with its text selected (the first
// key replaces it); Left/Right/Home/End move the caret, Backspace/Delete edit, Ctrl+A selects all, Ctrl+C/V copy
// and paste; Enter or Tab or a click elsewhere commits, Esc cancels. A field learns its edit was committed when it
// is next drawn (doneId / doneBuf), so the caller just reads the return value. While a field is focused the game
// keys (WASD, Q/E, zoom, shortcuts) are off and Esc does not quit (capturesKeyboard).
const char *SatelliteSim::textFieldStr(const std::string &s)
{
    // Clay keeps raw string pointers until the frame is recorded: each display string lives in a slot that is
    // not reused before the next buildUI.
    char *b = textFieldBufs_[textFieldBufN_ % 256];
    ++textFieldBufN_;
    snprintf(b, sizeof(textFieldBufs_[0]), "%s", s.c_str());
    return b;
}

void SatelliteSim::textEditFocus(uint32_t id, const std::string &text)
{
    if (textEdit_.id != 0 && textEdit_.id != id)
        textEditBlur(); // clicking another field commits this one (or drops it: blurCancels)
    textEdit_.id = id;
    textEdit_.blurCancels = false;
    textEdit_.buf = text;
    textEdit_.caret = (int)text.size();
    textEdit_.selAll = true;
    textEdit_.anchor = -1;
    textEdit_.t0 = glfwGetTime();
    textEdit_.multiline = false;
    textEdit_.enterCommits = false;
    textEdit_.ensureCaret = true;
    textEdit_.maxLen = 120;
    taDragging_ = false;
}

void SatelliteSim::textEditCommit()
{
    if (textEdit_.id == 0)
        return;
    textEdit_.doneId = textEdit_.id;
    textEdit_.doneBuf = textEdit_.buf;
    textEdit_.doneAge = 0;
    textEdit_.id = 0;
    textEdit_.selAll = false;
    textEdit_.anchor = -1;
    taDragging_ = false;
}

void SatelliteSim::textEditCancel()
{
    textEdit_.id = 0;
    textEdit_.selAll = false;
    textEdit_.anchor = -1;
    textEdit_.blurCancels = false;
    taDragging_ = false;
}

bool SatelliteSim::textEditSel(int &lo, int &hi) const
{
    const TextEdit &e = textEdit_;
    const int n = (int)e.buf.size();
    lo = hi = std::clamp(e.caret, 0, n);
    if (e.selAll)
    {
        lo = 0;
        hi = n;
        return n > 0;
    }
    if (e.anchor < 0 || e.anchor == e.caret)
        return false;
    lo = std::clamp(std::min(e.anchor, e.caret), 0, n);
    hi = std::clamp(std::max(e.anchor, e.caret), 0, n);
    return hi > lo;
}

bool SatelliteSim::textEditDropSel()
{
    TextEdit &e = textEdit_;
    int lo, hi;
    const bool had = textEditSel(lo, hi);
    const bool all = e.selAll; // (an empty field with "all" selected still counts: Backspace then does nothing more)
    if (had)
    {
        e.buf.erase((size_t)lo, (size_t)(hi - lo));
        e.caret = lo;
    }
    e.selAll = false;
    e.anchor = -1;
    return had || all;
}

// A text's lines at a wrap width: [first, last) each, the next starting at `last` (after a soft wrap) or one past
// it (after a line break). A word longer than the width is cut where it must be; a space never starts a wrap.
void SatelliteSim::textWrapLines(const UIRenderer &ui, const std::string &s, float fontPx, float maxW,
                                 std::vector<std::pair<int, int>> &lines)
{
    lines.clear();
    const int n = (int)s.size();
    int a = 0, lastBreak = -1;
    float w = 0.0f;
    for (int i = 0; i <= n; ++i)
    {
        if (i == n)
        {
            lines.emplace_back(a, n);
            break;
        }
        const char ch = s[(size_t)i];
        if (ch == '\n')
        {
            lines.emplace_back(a, i);
            a = i + 1;
            w = 0.0f;
            lastBreak = -1;
            continue;
        }
        const float adv = ui.textAdvance(&s[(size_t)i], 1, fontPx);
        if (w + adv > maxW && ch != ' ' && i > a)
        {
            if (lastBreak > a)
            {
                lines.emplace_back(a, lastBreak);
                a = lastBreak;
                w = ui.textAdvance(&s[(size_t)a], i - a, fontPx);
            }
            else
            {
                lines.emplace_back(a, i);
                a = i;
                w = 0.0f;
            }
            lastBreak = -1;
        }
        w += adv;
        if (ch == ' ')
            lastBreak = i + 1;
    }
}

bool SatelliteSim::textEditKey(int key, int action)
{
    if (textEdit_.id == 0)
        return false;
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
        return true; // releases of keys pressed while typing must not reach the game
    TextEdit &e = textEdit_;
    auto down = [&](int k) { return win && glfwGetKey(win, k) == GLFW_PRESS; };
    const bool ctrl = down(GLFW_KEY_LEFT_CONTROL) || down(GLFW_KEY_RIGHT_CONTROL);
    const bool shift = down(GLFW_KEY_LEFT_SHIFT) || down(GLFW_KEY_RIGHT_SHIFT);
    const int n = (int)e.buf.size();
    e.caret = std::clamp(e.caret, 0, n);
    e.t0 = glfwGetTime();
    e.ensureCaret = true;
    // A caret move: Shift extends the selection from where the caret was, without it the selection ends.
    auto moveTo = [&](int c)
    {
        if (shift)
        {
            if (e.selAll)
                e.anchor = 0;
            else if (e.anchor < 0)
                e.anchor = e.caret;
        }
        else
            e.anchor = -1;
        e.selAll = false;
        e.caret = std::clamp(c, 0, (int)e.buf.size());
    };
    auto isWord = [&](int i) { return e.buf[(size_t)i] != ' ' && e.buf[(size_t)i] != '\n'; };
    int lo, hi;
    const bool hasSel = textEditSel(lo, hi);
    switch (key)
    {
    case GLFW_KEY_ENTER:
    case GLFW_KEY_KP_ENTER:
        if (e.multiline && (e.enterCommits ? shift : !ctrl))
        {
            textEditDropSel();
            if (e.buf.size() < e.maxLen)
                e.buf.insert(e.buf.begin() + e.caret++, '\n');
            break;
        }
        if (action == GLFW_PRESS)
            textEditCommit();
        break;
    case GLFW_KEY_TAB: // Tab leaves the field: commits, or drops the edit where a click elsewhere would (blurCancels)
        if (action == GLFW_PRESS)
            textEditBlur();
        break;
    case GLFW_KEY_ESCAPE:
        if (action == GLFW_PRESS)
            textEditCancel();
        break;
    case GLFW_KEY_BACKSPACE:
        if (!textEditDropSel() && e.caret > 0)
            e.buf.erase(e.buf.begin() + --e.caret);
        break;
    case GLFW_KEY_DELETE:
        if (!textEditDropSel() && e.caret < (int)e.buf.size())
            e.buf.erase(e.buf.begin() + e.caret);
        break;
    case GLFW_KEY_LEFT:
        if (hasSel && !shift)
            moveTo(lo);
        else if (ctrl)
        {
            int c = e.caret;
            while (c > 0 && !isWord(c - 1))
                --c;
            while (c > 0 && isWord(c - 1))
                --c;
            moveTo(c);
        }
        else
            moveTo(e.caret - 1);
        break;
    case GLFW_KEY_RIGHT:
        if (hasSel && !shift)
            moveTo(hi);
        else if (ctrl)
        {
            int c = e.caret;
            while (c < n && isWord(c))
                ++c;
            while (c < n && !isWord(c))
                ++c;
            moveTo(c);
        }
        else
            moveTo(e.caret + 1);
        break;
    case GLFW_KEY_UP:
    case GLFW_KEY_DOWN:
        if (e.multiline && taUi_ && taWrapW_ > 0.0f)
        {
            // The same column (by width) on the wrapped line above / below.
            std::vector<std::pair<int, int>> lines;
            textWrapLines(*taUi_, e.buf, taFontPx_, taWrapW_, lines);
            int li = 0;
            for (int k = 0; k < (int)lines.size(); ++k)
                if (lines[(size_t)k].first <= e.caret)
                    li = k;
            const int to = li + (key == GLFW_KEY_UP ? -1 : 1);
            if (to < 0)
                moveTo(0);
            else if (to >= (int)lines.size())
                moveTo(n);
            else
            {
                const float x = taUi_->textAdvance(e.buf.data() + lines[(size_t)li].first, e.caret - lines[(size_t)li].first, taFontPx_);
                int c = lines[(size_t)to].first;
                float acc = 0.0f;
                for (; c < lines[(size_t)to].second; ++c)
                {
                    const float adv = taUi_->textAdvance(e.buf.data() + c, 1, taFontPx_);
                    if (x < acc + adv * 0.5f)
                        break;
                    acc += adv;
                }
                moveTo(c);
            }
        }
        break;
    case GLFW_KEY_HOME:
        if (e.multiline && !e.selAll && !ctrl && e.caret > 0)
        { // the start of this line
            const size_t br = e.buf.rfind('\n', (size_t)e.caret - 1);
            moveTo(br == std::string::npos ? 0 : (int)br + 1);
        }
        else
            moveTo(0);
        break;
    case GLFW_KEY_END:
        if (e.multiline && !e.selAll && !ctrl)
        { // the end of this line
            const size_t br = e.buf.find('\n', (size_t)e.caret);
            moveTo(br == std::string::npos ? n : (int)br);
        }
        else
            moveTo(n);
        break;
    case GLFW_KEY_A:
        if (ctrl)
        {
            e.selAll = true;
            e.anchor = -1;
        }
        break;
    case GLFW_KEY_C:
    case GLFW_KEY_X:
        if (ctrl && win)
        {
            // The selection, or the whole text when nothing is selected (a copy only).
            glfwSetClipboardString(win, hasSel ? e.buf.substr((size_t)lo, (size_t)(hi - lo)).c_str() : e.buf.c_str());
            if (key == GLFW_KEY_X && hasSel)
                textEditDropSel();
        }
        break;
    case GLFW_KEY_V:
        if (ctrl && win)
            if (const char *clip = glfwGetClipboardString(win))
            {
                textEditDropSel();
                std::string add;
                for (const char *p = clip; *p && e.buf.size() + add.size() < e.maxLen; ++p)
                {
                    if ((*p >= 32 && *p < 127) || (e.multiline && *p == '\n'))
                        add += *p;
                    else if (*p == '\t')
                        add += ' ';
                }
                e.buf.insert((size_t)e.caret, add);
                e.caret += (int)add.size();
            }
        break;
    default:
        break; // printable keys arrive through onChar
    }
    return true;
}

void SatelliteSim::textEditEndFrame(const UIInput &inp)
{
    if (textEdit_.id != 0)
    {
        if (!textEdit_.drawn)
        {
            // The field is gone (its window closed, its section collapsed): nothing left to apply it to.
            textEdit_.id = 0;
            textEdit_.selAll = false;
            textEdit_.anchor = -1;
        }
        else if (inp.lmbPressed && !textEdit_.hovered)
            textEditBlur(); // a click elsewhere commits (Look up: drops it)
    }
    if (textEdit_.id == 0 || !inp.lmbDown)
        taDragging_ = false;
    textEdit_.drawn = textEdit_.hovered = false;
    if (textEdit_.doneId != 0 && ++textEdit_.doneAge > 2)
        textEdit_.doneId = 0; // its field was not drawn again
}

bool SatelliteSim::textArea(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, std::string &value, float width,
                            int minLines, float fontPx, const char *placeholder, size_t maxLen, int maxLines,
                            bool enterCommits, const Clay_Color *readOnlyColor, int16_t layerZ)
{
    const bool ro = readOnlyColor != nullptr;
    bool committed = false;
    if (!ro && textEdit_.doneId == id.id)
    {
        std::string v = textEdit_.doneBuf.substr(0, maxLen);
        while (!v.empty() && (v.back() == '\n' || v.back() == ' '))
            v.pop_back();
        textEdit_.doneId = 0;
        committed = v != value;
        value = v;
    }
    bool focused = !ro && textEdit_.id == id.id;
    const float f = (float)fs((int)fontPx);
    const float lineH = f + 4.0f, padX = ro ? 0.0f : 6.0f, padY = ro ? 0.0f : 5.0f, gutter = 8.0f;
    const float wrapW = std::max(40.0f, width - 2.0f * padX - gutter);

    if ((int)textAreaDraws_.size() <= textAreaDrawN_)
        textAreaDraws_.push_back(std::make_unique<TextAreaDraw>());
    TextAreaDraw &d = *textAreaDraws_[(size_t)textAreaDrawN_++];
    d.runs.clear();
    d.quads.clear();
    Clay_Color col = ro ? *readOnlyColor : Pal::textPrimary;
    const bool hint = !focused && value.empty();
    if (focused)
    {
        TextEdit &e = textEdit_;
        e.drawn = true;
        e.multiline = true;
        e.maxLen = maxLen;
        e.enterCommits = enterCommits;
        if (e.buf.size() > maxLen)
            e.buf.resize(maxLen);
        if (e.selAll)
        { // (shown, and replaced by the next key, as a range)
            e.selAll = false;
            e.anchor = 0;
            e.caret = (int)e.buf.size();
        }
        e.caret = std::clamp(e.caret, 0, (int)e.buf.size());
        d.text = e.buf;
        col = {240, 240, 245, 255};
        taUi_ = &ui;
        taWrapW_ = wrapW;
        taFontPx_ = f;
    }
    else if (hint)
    {
        d.text = placeholder ? placeholder : "";
        col = Pal::textHint;
    }
    else
        d.text = value;
    // A text from a file can be longer than the box would ever keep: only that much is laid out.
    if (d.text.size() > maxLen)
        d.text.resize(maxLen);

    std::vector<std::pair<int, int>> &lines = taLines_;
    textWrapLines(ui, d.text, f, wrapW, lines);
    const int nLines = (int)lines.size();
    const int vis = std::clamp(nLines, std::max(1, minLines), std::max(std::max(1, minLines), maxLines));
    const float viewH = (float)vis * lineH, contentH = (float)nLines * lineH;
    const bool overflow = nLines > vis;
    auto lineOf = [&](int c)
    {
        int li = 0;
        for (int k = 0; k < nLines; ++k)
            if (lines[(size_t)k].first <= c)
                li = k;
        return li;
    };

    // The scroll position is Clay's (the box is a scroll container while it overflows): read it, keep the caret
    // in view after a key, and write it back before the element opens.
    const Clay_ElementId cid = CLAY_IDI("TaContent", (int)(id.id & 0x7fffffff));
    Clay_ScrollContainerData sd{};
    if (overflow)
        sd = Clay_GetScrollContainerData(id);
    const bool haveScroll = overflow && sd.found && sd.scrollPosition;
    const float maxScroll = std::max(0.0f, contentH - viewH);
    float scroll = haveScroll ? std::clamp(-sd.scrollPosition->y, 0.0f, maxScroll) : 0.0f;
    if (focused && textEdit_.ensureCaret)
    {
        if (haveScroll)
        {
            const float top = (float)lineOf(textEdit_.caret) * lineH;
            if (top < scroll)
                scroll = top;
            else if (top + lineH > scroll + viewH)
                scroll = top + lineH - viewH;
        }
        if (haveScroll || !overflow)
            textEdit_.ensureCaret = false; // (a box that only now overflows scrolls on its next frame)
    }
    const Clay_ElementData cd = Clay_GetElementData(cid), bd = Clay_GetElementData(id);
    // The character under a point (last frame's layout, which is what the pointer is over).
    auto indexAt = [&](float mx, float my) -> int
    {
        if (!cd.found || hint)
            return 0;
        const int li = std::clamp((int)std::floor((my - cd.boundingBox.y) / lineH), 0, nLines - 1);
        const int a = lines[(size_t)li].first, b = lines[(size_t)li].second;
        const float x = mx - cd.boundingBox.x;
        float acc = 0.0f;
        int i = a;
        for (; i < b; ++i)
        {
            const float adv = ui.textAdvance(&d.text[(size_t)i], 1, f);
            if (x < acc + adv * 0.5f)
                break;
            acc += adv;
        }
        return i;
    };
    if (focused && taDragging_ && inp.lmbDown && !inp.lmbPressed)
    {
        // A drag selects; past the top or bottom edge it scrolls.
        ui.holdDragScroll();
        textEdit_.caret = std::clamp(indexAt(inp.mouseX, inp.mouseY), 0, (int)textEdit_.buf.size());
        if (haveScroll && bd.found)
        {
            if (inp.mouseY < bd.boundingBox.y)
                scroll -= lineH * 0.5f;
            else if (inp.mouseY > bd.boundingBox.y + bd.boundingBox.height)
                scroll += lineH * 0.5f;
        }
    }
    scroll = std::clamp(scroll, 0.0f, maxScroll);
    if (haveScroll)
        sd.scrollPosition->y = -scroll;

    const bool hovPrev = !ro && Clay_PointerOver(id);
    const Clay_Color border = ro ? Clay_Color{0, 0, 0, 0}
                                 : (focused ? Pal::btnAccent : (hovPrev ? Pal::fieldBorderHv : Pal::fieldBorder));
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(width), CLAY_SIZING_FIXED(viewH + 2.0f * padY)},
                         .padding = {(uint16_t)padX, (uint16_t)(padX + gutter), (uint16_t)padY, (uint16_t)padY},
                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
              .backgroundColor = ro ? Clay_Color{0, 0, 0, 0} : (focused ? Pal::fieldBgFocus : Pal::fieldBg),
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .clip = overflow ? Clay_ClipElementConfig{.vertical = true, .childOffset = Clay_GetScrollOffset()} : Clay_ClipElementConfig{},
              .border = {.color = border, .width = CLAY_BORDER_ALL((uint16_t)(ro ? 0 : 1))}})
    {
        const bool hov = Clay_Hovered();
        if (!ro && hov && inp.lmbPressed)
        {
            const int idx = indexAt(inp.mouseX, inp.mouseY);
            const bool shift = win && (glfwGetKey(win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS || glfwGetKey(win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS);
            const bool was = focused;
            if (!focused)
            {
                textEditFocus(id.id, value.substr(0, maxLen));
                textEdit_.selAll = false; // (a first key that replaced a whole description would be a trap)
                textEdit_.multiline = true;
                textEdit_.maxLen = maxLen;
                textEdit_.enterCommits = enterCommits;
                textEdit_.drawn = true;
                focused = true;
                taUi_ = &ui;
                taWrapW_ = wrapW;
                taFontPx_ = f;
            }
            TextEdit &e = textEdit_;
            const int ci = std::clamp(idx, 0, (int)e.buf.size());
            const double now = glfwGetTime();
            if (was && now - taClickT_ < 0.35 && std::abs(ci - taClickIdx_) <= 1)
            {
                // A double click: the word.
                int a = ci, b = ci;
                auto word = [&](int i) { return e.buf[(size_t)i] != ' ' && e.buf[(size_t)i] != '\n'; };
                while (a > 0 && word(a - 1))
                    --a;
                while (b < (int)e.buf.size() && word(b))
                    ++b;
                e.anchor = a;
                e.caret = b;
                taDragging_ = false;
            }
            else
            {
                e.anchor = (shift && was) ? (e.anchor >= 0 ? e.anchor : e.caret) : ci;
                e.caret = ci;
                taDragging_ = true;
                ui.holdDragScroll();
            }
            taClickT_ = now;
            taClickIdx_ = ci;
            e.t0 = now;
            e.ensureCaret = false;
        }
        if (focused)
            textEdit_.hovered = textEdit_.hovered || hov;

        // The visible lines, the selection behind them and the caret.
        const int l0 = std::clamp((int)std::floor(scroll / lineH), 0, nLines - 1);
        const int l1 = std::clamp((int)std::ceil((scroll + viewH) / lineH) + 1, l0 + 1, nLines);
        int selLo = 0, selHi = 0;
        const bool sel = focused && textEditSel(selLo, selHi);
        for (int li = l0; li < l1; ++li)
        {
            const int a = lines[(size_t)li].first, b = lines[(size_t)li].second;
            const float y = (float)li * lineH;
            if (sel && selLo <= b && selHi > a)
            {
                const int s0 = std::max(selLo, a), s1 = std::min(selHi, b);
                const float x0 = ui.textAdvance(d.text.data() + a, s0 - a, f);
                const float x1 = ui.textAdvance(d.text.data() + a, s1 - a, f) + (selHi > b ? 5.0f : 0.0f); // (the line's end)
                if (x1 > x0)
                    d.quads.push_back({x0, y, x1 - x0, lineH, {0.47f, 0.12f, 0.12f, 1.0f}});
            }
            if (b > a)
                d.runs.push_back({d.text.data() + a, b - a, 0.0f, y + 2.0f});
        }
        if (focused && std::fmod(glfwGetTime() - textEdit_.t0, 1.0) < 0.6)
        {
            const int c = std::clamp(textEdit_.caret, 0, (int)d.text.size());
            const int li = lineOf(c);
            const float x = ui.textAdvance(d.text.data() + lines[(size_t)li].first, c - lines[(size_t)li].first, f);
            d.quads.push_back({x, (float)li * lineH + 1.0f, 1.5f, lineH - 2.0f, {0.94f, 0.94f, 0.96f, 1.0f}});
        }
        d.block.runs = d.runs.data();
        d.block.runCount = (int)d.runs.size();
        d.block.quads = d.quads.data();
        d.block.quadCount = (int)d.quads.size();
        d.block.fontSize = f;
        d.block.color = {col.r / 255.0f, col.g / 255.0f, col.b / 255.0f, col.a / 255.0f};
        CLAY(cid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(contentH)}}, .custom = {.customData = &d.block}}) {}
    }
    if (overflow)
        ui.scrollbar(id, layerZ); // the thumb on the right edge: there is more than the box shows
    return committed;
}

bool SatelliteSim::textField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, std::string &value, float width,
                             float fontPx, const char *tip, size_t maxLen)
{
    bool committed = false;
    if (textEdit_.doneId == id.id)
    {
        std::string v = textEdit_.doneBuf.substr(0, maxLen);
        textEdit_.doneId = 0;
        committed = v != value;
        value = v;
    }
    const bool focused = textEdit_.id == id.id;
    const uint16_t f = fs((int)fontPx);
    const bool hovPrev = Clay_PointerOver(id);
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(width), CLAY_SIZING_FIXED(touchMin((float)f + 8.0f))},
                         .padding = {6, 6, 0, 0},
                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
              .backgroundColor = focused ? Pal::fieldBgFocus : Pal::fieldBg,
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .clip = {.horizontal = true},
              .border = {.color = focused ? Pal::btnAccent : (hovPrev ? Pal::fieldBorderHv : Pal::fieldBorder),
                         .width = CLAY_BORDER_ALL(1)}})
    {
        const bool hov = Clay_Hovered();
        phoneTarget();
        if (!focused && tip)
            ui.tooltip(inp, hov, tip, fs(11));
        if (hov && inp.lmbPressed && !focused)
            textEditFocus(id.id, value);
        if (textEdit_.id == id.id)
        {
            textEdit_.drawn = true;
            textEdit_.hovered = textEdit_.hovered || hov;
            const TextEdit &e = textEdit_;
            const int c = std::clamp(e.caret, 0, (int)e.buf.size());
            const bool blinkOn = std::fmod(glfwGetTime() - e.t0, 1.0) < 0.6;
            if (e.selAll && !e.buf.empty())
            {
                CLAY(CLAY_IDI("TfSel", (int)(id.id & 0x7fffffff)), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}},
                                                                     .backgroundColor = Pal::textSelBg})
                {
                    const char *s = textFieldStr(e.buf);
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
            }
            else
            {
                const char *a = textFieldStr(e.buf.substr(0, (size_t)c));
                const char *b = textFieldStr(e.buf.substr((size_t)c));
                if (*a)
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(a), a}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
                CLAY(CLAY_IDI("TfCaret", (int)(id.id & 0x7fffffff)), {.layout = {.sizing = {CLAY_SIZING_FIXED(1.5f), CLAY_SIZING_FIXED((float)f)}},
                                                                       .backgroundColor = blinkOn ? Pal::caret : Clay_Color{0, 0, 0, 0}}) {}
                if (*b)
                    CLAY_TEXT((Clay_String{false, (int32_t)strlen(b), b}),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
        else
        {
            const char *s = textFieldStr(value);
            CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                      CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    }
    return committed;
}

// A number: plain text until clicked (a slider's value label), then a text box. Accepts anything strtod reads
// ("2", "-0.5", "1e-3"); a value outside [vmin, vmax] is clamped (not in dev mode, for a field that allows it),
// text that is not a number is ignored.
bool SatelliteSim::numberFieldD(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, double &v, double vmin, double vmax,
                                const char *fmt, float width, float fontPx, Clay_Color color, bool devUnbound)
{
    const bool unbound = devUnbound && devUnboundedValues;
    bool committed = false;
    if (textEdit_.doneId == id.id)
    {
        const std::string s = textEdit_.doneBuf;
        textEdit_.doneId = 0;
        char *end = nullptr;
        const double nv = std::strtod(s.c_str(), &end);
        if (end != s.c_str() && std::isfinite(nv))
        {
            const double cv = unbound ? nv : std::clamp(nv, vmin, vmax);
            committed = cv != v;
            v = cv;
        }
    }
    char shown[64];
    snprintf(shown, sizeof(shown), fmt, v);
    if (textEdit_.id == id.id)
    {
        std::string val = shown;
        textField(inp, ui, id, val, width, fontPx);
        return committed;
    }
    const uint16_t f = fs((int)fontPx);
    const bool hovPrev = Clay_PointerOver(id);
    CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIXED(width), CLAY_SIZING_FIXED(touchMin((float)f + 8.0f))},
                         .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
              .backgroundColor = hovPrev ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
              .cornerRadius = CLAY_CORNER_RADIUS(3),
              .border = {.color = hovPrev ? Pal::fieldBorderHv : Clay_Color{0, 0, 0, 0}, .width = CLAY_BORDER_ALL(1)}})
    {
        const bool hov = Clay_Hovered();
        phoneTarget();
        ui.tooltip(inp, hov, unbound ? tx(Txt::TipClickToTypeAValueDev) : tx(Txt::TipClickToTypeAValue), fs(11));
        const char *s = textFieldStr(shown);
        // Amber while the value sits outside its slider's range.
        const bool outside = unbound && (v < vmin || v > vmax);
        CLAY_TEXT((Clay_String{false, (int32_t)strlen(s), s}),
                  CLAY_TEXT_CONFIG({.textColor = outside ? Pal::textWarn : color, .fontSize = f, .wrapMode = CLAY_TEXT_WRAP_NONE}));
        if (hov && inp.lmbPressed)
        {
            // The text to edit: the shown value without padding.
            std::string t = shown;
            t.erase(0, t.find_first_not_of(' '));
            textEditFocus(id.id, t);
            textEdit_.drawn = textEdit_.hovered = true;
        }
    }
    return committed;
}

bool SatelliteSim::numberField(const UIInput &inp, UIRenderer &ui, Clay_ElementId id, float &v, float vmin, float vmax,
                               const char *fmt, float width, float fontPx, Clay_Color color, bool devUnbound)
{
    double d = v;
    // fmt is a float format; a double prints the same through varargs.
    if (!numberFieldD(inp, ui, id, d, vmin, vmax, fmt, width, fontPx, color, devUnbound))
        return false;
    v = (float)d;
    return true;
}

// ─── buildCloudSliderRows ────────────────────────────────────────────────────
// Shared row-renderer for the Clouds/Ocean/Terrain/Aurora tabs (split from one combined "Clouds"
// tab, session 28 follow-up #9 — 33 sliders in one list had become unmanageable). `idx` on each
// CloudSlider keeps its ORIGINAL global value (0-32) regardless of which tab it's rendered from,
// so the shared draggingCloud/hovCloudMinus/hovCloudPlus member arrays and the function-local
// static text-buffer array below don't need per-tab remapping.
void SatelliteSim::buildCloudSliderRows(const UIInput &inp, UIRenderer &ui, CloudSlider *sliders, int count,
                                        bool marksPreset)
{
    const float kSliderAbsX = settingsChrome.x + kSliderFixedLeft;
    const float kSliderW = settingsSliderWidth(settingsChrome.w);
    // Was [46] — undersized again relative to the live idx range (idx 61/62, "Opacity scale" and
    // "City light blur LOD"), same class of bug as the [33]->[46] fix documented in
    // feedback_cloud_slider_arrays memory: an OOB static-array write that doesn't crash, it just
    // silently corrupts a neighboring slider's display text — reported as "Opacity scale has a
    // bugged display, can't see what value is selected." Must stay >= (highest idx in use) + 1,
    // same as hovCloudMinus/hovCloudPlus/draggingCloud above.
    static char cloudBufs[kCloudSliderSlots][16];

    for (int si = 0; si < count; ++si)
    {
        CloudSlider &cs = sliders[si];
        int ci = cs.idx;
        if (ci < 0 || ci >= kCloudSliderSlots)
            continue; // an id past the shared arrays would write into their neighbours
        if (!searchRow(CLAY_IDI("CloudRow", ci).id, cs.label))
            continue; // Settings search
        SearchRowScope inRow(*this);
        if (phone::active())
        {
            if (phoneSlider(inp, ui, CLAY_IDI("CloudRow", ci), cs.label, *cs.val, cs.vmin, cs.vmax, cs.step, cs.fmt) && marksPreset)
                graphicsPreset = GraphicsPreset::Custom;
            continue;
        }
        snprintf(cloudBufs[ci], sizeof(cloudBufs[ci]), cs.fmt, *cs.val);
        Clay_String valStr{false, (int32_t)strlen(cloudBufs[ci]), cloudBufs[ci]};
        float t = glm::clamp((*cs.val - cs.vmin) / (cs.vmax - cs.vmin), 0.0f, 1.0f);

        CLAY(CLAY_IDI("CloudRow", ci), {.layout = {
                                            .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(kSliderRowMinH)},
                                            .padding = {4, 4, 4, 4},
                                            .childGap = 6,
                                            .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_IDI("CloudLbl", ci), {.layout = {.sizing = {CLAY_SIZING_FIXED(kSliderLabelW), CLAY_SIZING_FIT(0)}}})
            {
                Clay_String lblStr{false, (int32_t)strlen(cs.label), cs.label};
                CLAY_TEXT(lblStr, CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(12)}));
            }

            CLAY(CLAY_IDI("CloudSlider", ci), {.layout = {
                                                   .sizing = {CLAY_SIZING_FIXED(kSliderW), CLAY_SIZING_FIXED(16)},
                                                   .childGap = 0,
                                                   .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                               .backgroundColor = Pal::trackBg,
                                               .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                bool hov = Clay_Hovered();
                if (hov && inp.lmbPressed)
                    draggingCloud[ci] = true;
                if (!inp.lmbDown)
                    draggingCloud[ci] = false;
                if (draggingCloud[ci])
                {
                    float nt = (inp.mouseX - kSliderAbsX) / kSliderW;
                    *cs.val = glm::clamp(cs.vmin + nt * (cs.vmax - cs.vmin), cs.vmin, cs.vmax);
                    if (marksPreset)
                        graphicsPreset = GraphicsPreset::Custom; // UC1: any advanced-tab edit leaves a preset
                }
                float fillW = t * kSliderW;
                if (fillW >= 1.0f)
                {
                    CLAY(CLAY_IDI("CloudFill", ci), {.layout = {.sizing = {CLAY_SIZING_FIXED(fillW), CLAY_SIZING_GROW(0)}},
                                                     .backgroundColor = Pal::btnAccent,
                                                     .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
                }
            }

            // 2026-10-03: the value is a text box on click (type an exact value; Enter applies, Esc cancels).
            (void)valStr;
            if (numberField(inp, ui, CLAY_IDI("CloudVal", ci), *cs.val, cs.vmin, cs.vmax, cs.fmt, 58.0f, 12, Pal::volValue, true) &&
                marksPreset)
                graphicsPreset = GraphicsPreset::Custom;

            Clay_Color cMinus = hovCloudMinus[ci] ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("CloudMinus", ci), {.layout = {
                                                  .sizing = {CLAY_SIZING_FIXED(22), CLAY_SIZING_FIXED(22)},
                                                  .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                              .backgroundColor = cMinus,
                                              .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovCloudMinus[ci]);
                sndClick(n, inp.lmbPressed);
                hovCloudMinus[ci] = n;
                if (hovCloudMinus[ci] && inp.lmbPressed)
                {
                    *cs.val = sliderStep(*cs.val, -cs.step, cs.vmin, cs.vmax);
                    if (marksPreset)
                        graphicsPreset = GraphicsPreset::Custom;
                }
                CLAY_TEXT(CLAY_STRING("-"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }

            Clay_Color cPlus = hovCloudPlus[ci] ? Pal::btnHover : Pal::btnIdle;
            CLAY(CLAY_IDI("CloudPlus", ci), {.layout = {
                                                 .sizing = {CLAY_SIZING_FIXED(22), CLAY_SIZING_FIXED(22)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                             .backgroundColor = cPlus,
                                             .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                bool n = Clay_Hovered();
                sndRollover(n, hovCloudPlus[ci]);
                sndClick(n, inp.lmbPressed);
                hovCloudPlus[ci] = n;
                if (hovCloudPlus[ci] && inp.lmbPressed)
                {
                    *cs.val = sliderStep(*cs.val, cs.step, cs.vmin, cs.vmax);
                    if (marksPreset)
                        graphicsPreset = GraphicsPreset::Custom;
                }
                CLAY_TEXT(CLAY_STRING("+"), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(12)}));
            }
        }
    }
}

// ─── buildCloudSliderSections ────────────────────────────────────────────────
// Collapsible category headers wrapping buildCloudSliderRows. The Clouds tab had grown to ~47
// sliders in one flat list — long past the point where scrolling to a known knob was faster than
// reading every label on the way there. Sections are pure presentation: each one just gates
// whether its slice of the array gets rendered this frame, so every slider keeps its original
// global `idx` (and therefore its draggingCloud/hovCloudMinus/hovCloudPlus/cloudBufs slots)
// regardless of which category it is filed under. Regrouping is free; renumbering is never needed.
//
// Collapse state is deliberately NOT persisted to settings.json — it is transient view state, not
// a preference, and every section starts collapsed so the tab opens as a short list of categories.
void SatelliteSim::buildCloudSliderSections(const UIInput &inp, UIRenderer &ui,
                                            CloudSliderSection *sections, int count, int base)
{
    static char sectCountBufs[kCloudSectionSlots][8];
    for (int ci = 0; ci < count && base + ci < kCloudSectionSlots; ++ci)
    {
        const int si = base + ci;
        CloudSliderSection &sec = sections[ci];
        if (search_.on)
        {
            // Searching: no fold; the title is a heading above the section's first match (all of it if it matches).
            searchSection(sec.title);
            if (sec.extra)
                sec.extra();
            buildCloudSliderRows(inp, ui, sec.sliders, sec.count);
            continue;
        }
        bool open = cloudSectionOpen[si];
        snprintf(sectCountBufs[si], sizeof(sectCountBufs[si]), "%d", sec.count);
        Clay_String cntStr{false, (int32_t)strlen(sectCountBufs[si]), sectCountBufs[si]};

        CLAY(CLAY_IDI("CloudSectHdr", si), {.layout = {
                                                .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(touchMin(24))},
                                                .padding = {8, 10, 0, 0},
                                                .childGap = 8,
                                                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                            .backgroundColor = hovCloudSection[si] ? Pal::btnHover : Pal::sectionHdr,
                                            .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            bool n = Clay_Hovered();
            sndRollover(n, hovCloudSection[si]);
            sndClick(n, inp.lmbPressed);
            hovCloudSection[si] = n;
            if (n && inp.lmbPressed)
                cloudSectionOpen[si] = !open;

            // "-"/"+" rather than a chevron glyph: the font atlas bakes ASCII 32-126 only
            // (see CLAUDE.md, "Font atlas is a fixed-size bitmap") — a Unicode triangle would
            // render as a missing-glyph box.
            CLAY(CLAY_IDI("CloudSectMark", si), {.layout = {
                                                     .sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIT(0)},
                                                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
            {
                CLAY_TEXT(open ? CLAY_STRING("-") : CLAY_STRING("+"),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12)}));
            }
            CLAY(CLAY_IDI("CloudSectTitle", si), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
            {
                Clay_String tStr{false, (int32_t)strlen(sec.title), sec.title};
                CLAY_TEXT(tStr, CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12)}));
            }
            CLAY_TEXT(cntStr, CLAY_TEXT_CONFIG({.textColor = Pal::volLabel, .fontSize = fs(11)}));
        }

        if (cloudSectionOpen[si])
        {
            if (sec.extra)
                sec.extra();
            buildCloudSliderRows(inp, ui, sec.sliders, sec.count);
        }
    }
}

// ─── buildSettingsCloudsTab ──────────────────────────────────────────────────
// Sliders are grouped into collapsible categories (buildCloudSliderSections). Grouping is by what
// a knob *does* to the render, not by which shader it lands in — a user hunting for "why are my
// clouds too dark at sunset" should find every relevant knob in one place.
void SatelliteSim::buildSettingsCloudsTab(const UIInput &inp, UIRenderer &ui)
{
    // Review 4 reorganisation: storms, lightning, rain/snow, weather evolution, fog/dust and god rays
    // moved to the Weather tab; the scattering to Atmosphere; the city light on clouds to Night lights;
    // the beam light in clouds to Beams. Slot ids and settings keys unchanged.
    CloudSlider secCoverage[] = {
        {tx(Txt::SldMapCoverageGain), &cv2Coverage, 0.0f, 2.0f, 0.05f, "%.2f", 112},
        {tx(Txt::SldMapClearBelow), &cv2CoverClear, 0.0f, 0.6f, 0.002f, "%.3f", 113},
        {tx(Txt::SldMapOvercastAbove), &cv2CoverFull, 0.1f, 1.0f, 0.01f, "%.2f", 114},
        {tx(Txt::SldDensity), &cv2Density, 0.1f, 4.0f, 0.05f, "%.2f", 115},
        {tx(Txt::SldWeatherWarpKm), &cv2WeatherWarpKm, 0.0f, 30.0f, 0.5f, "%.1f", 116},
        {tx(Txt::SldFlowWarpCurvedSystems), &cv2FlowWarp, 0.0f, 0.1f, 0.005f, "%.3f", 50},
        {tx(Txt::SldFlowScaleKm), &cv2FlowPeriodKm, 400.0f, 8000.0f, 100.0f, "%.0f", 61},
        {tx(Txt::SldLayerSpreadMidHigh), &cv2LayerSpread, 0.0f, 1.0f, 0.05f, "%.2f", 71},
        {tx(Txt::SldMidLayerAcAs), &cv2MidAmount, 0.0f, 2.0f, 0.05f, "%.2f", 146},
        {tx(Txt::SldMidLayerDensity), &cv2MidDensity, 0.0f, 4.0f, 0.05f, "%.2f", 8},
        // 2026-10-11: the altostratus sheets' own density, the layer's thickness, how large its sheets are, how much
        // of the sky they take, and how hard a shadow it casts on the clouds that rise through it.
        {tx(Txt::SldAltostratusDensityX), &cv2AsDensity, 0.0f, 12.0f, 0.1f, "%.1f", 273},
        {tx(Txt::SldAltostratusVeil), &cv2AsVeil, 0.0f, 1.0f, 0.05f, "%.2f", 531},
        {tx(Txt::SldMidLayerThicknessX), &cv2MidThick, 0.25f, 3.0f, 0.05f, "%.2f", 274},
        {tx(Txt::SldMidLayerFieldSizeKm0), &cv2MidFieldKm, 0.0f, 3000.0f, 50.0f, "%.0f", 276},
        {tx(Txt::SldMidLayerCoverBias), &cv2MidCover, -2.0f, 4.0f, 0.1f, "%.1f", 277},
        {tx(Txt::SldMidLayerShadow), &cv2MidShadow, 0.0f, 1.0f, 0.05f, "%.2f", 275},
        // The near field's low puffs under the coverage threshold (what the view from orbit shows as scattered cloud).
        {tx(Txt::SldSmallCumulus), &cv2SmallCumulus, 0.0f, 0.3f, 0.01f, "%.2f", 270},
        {tx(Txt::SldMapDrift1e6), &cloudDriftRate, 0.0f, 20e-6f, 0.5e-6f, "%.1e", 4},
        {tx(Txt::SldWindMS), &cv2WindMps, 0.0f, 40.0f, 0.5f, "%.1f", 117},
    };

    CloudSlider secShape[] = {
        {tx(Txt::SldErosionDetail), &cv2Detail, 0.0f, 2.0f, 0.05f, "%.2f", 118},
        {tx(Txt::SldEdgeSharpness), &cv2EdgeSharpness, 1.0f, 8.0f, 0.1f, "%.1f", 119},
        {tx(Txt::SldLobes3d), &cv2Wobble, 0.0f, 1.0f, 0.01f, "%.2f", 120},
        {tx(Txt::SldTowerLean), &cv2Lean, 0.0f, 1.0f, 0.01f, "%.2f", 121},
        {tx(Txt::SldSurfaceHardness), &cv2ColumnEdge, 0.5f, 16.0f, 0.25f, "%.2f", 122},
        {tx(Txt::SldInteriorErosion), &cv2InteriorErosion, 0.0f, 1.0f, 0.05f, "%.2f", 123},
        // The erosion's size (the detail volume's period: also under Noise scales) and its variation by region.
        {tx(Txt::SldErosionSizeM), &cv2DetailPeriodM, 200.0f, 8000.0f, 50.0f, "%.0f", 142},
        {tx(Txt::SldErosionVariation), &cv2ErosionVar, 0.0f, 1.5f, 0.05f, "%.2f", 271},
        {tx(Txt::SldLobeSizeM), &cv2ShapePeriodM, 1000.0f, 30000.0f, 250.0f, "%.0f", 141},
        {tx(Txt::SldLobeVariation), &cv2LobeVar, 0.0f, 1.0f, 0.05f, "%.2f", 272},
        {tx(Txt::SldBaseRoughness), &cv2BaseRoughness, 0.0f, 3.0f, 0.05f, "%.2f", 150},
        {tx(Txt::SldTopHeavyCumulus), &cv2TopHeavy, 0.0f, 2.0f, 0.05f, "%.2f", 72},
        {tx(Txt::SldTowerTop), &cv2TowerTop, 0.3f, 0.95f, 0.01f, "%.2f", 73},   // (0 = the pass-11 cones until 2026-10-13: removed)
        {tx(Txt::SldBaseFlatnessCumulus), &cv2BaseFlatness, 0.0f, 1.0f, 0.05f, "%.2f", 76},
        {tx(Txt::SldCumulusLobesBottom), &cv2CuLobesBottom, 0.0f, 1.0f, 0.01f, "%.2f", 244},
        {tx(Txt::SldCumulusLobesTop), &cv2CuLobesTop, 0.0f, 1.0f, 0.01f, "%.2f", 245},
        // 2026-10-13 (issue 20261012_235712): tops of different heights, sheets broken into puffs, no flat ceilings,
        // small lobes on the storm-scale ones, frayed edges.
        {tx(Txt::SldCumulusHeightVariation), &cv2CuHeightVar, 0.0f, 1.0f, 0.05f, "%.2f", 289},
        {tx(Txt::SldCumulusBreakUp), &cv2CuBreakup, 0.0f, 1.0f, 0.05f, "%.2f", 290},
        {tx(Txt::SldCumulusTopHeadroom), &cv2CuHeadroom, 0.0f, 2.0f, 0.05f, "%.2f", 291},
        {tx(Txt::SldStormCumulusFineLobes), &cv2CuFineLobes, 0.0f, 2.0f, 0.05f, "%.2f", 292},
        {tx(Txt::SldCbTowerFineLobes), &cv2CbFineLobes, 0.0f, 2.0f, 0.05f, "%.2f", 293},
        {tx(Txt::SldCumulusWisps), &cv2CuWisps, 0.0f, 1.0f, 0.05f, "%.2f", 294},
        {tx(Txt::SldCumulusShreds), &cv2CuShreds, 0.0f, 2.0f, 0.05f, "%.2f", 522},
        {tx(Txt::SldNaturalBases), &cv2NatBases, 0.0f, 1.0f, 0.05f, "%.2f", 547},
        {tx(Txt::SldCumulusClustering), &cv2CuCluster, 0.0f, 1.0f, 0.05f, "%.2f", 524},
        // Cumulus turrets (2026-11-04, issue 20261104_181014): slots 476-479.
        {tx(Txt::SldCumulusTurrets), &cv2CuTurrets, 0.0f, 2.0f, 0.05f, "%.2f", 476},
        {tx(Txt::SldTurretStretch), &cv2CuTurretStretch, 0.0f, 0.8f, 0.05f, "%.2f", 477},
        {tx(Txt::SldTurretLean), &cv2CuTurretLean, 0.0f, 6.0f, 0.1f, "%.1f", 478},
        {tx(Txt::SldTurretSkew), &cv2CuTurretSkew, 0.0f, 3.0f, 0.05f, "%.2f", 479},
        {tx(Txt::SldCumulusBody), &cv2CuBody, 0.0f, 4.0f, 0.05f, "%.2f", 480},
        {tx(Txt::SldCumulusEdge), &cv2CuEdge, 0.5f, 8.0f, 0.1f, "%.1f", 481},
        {tx(Txt::SldShowersAsCells), &cv2CuShowerCells, 0.0f, 1.0f, 0.05f, "%.2f", 482},
        {tx(Txt::SldShowersFromCores), &cv2CuShowerCores, 0.0f, 1.0f, 0.05f, "%.2f", 483},
        // Cumulus bubbles (2026-11-04, structure round): slots 494-495.
        {tx(Txt::SldCumulusBubbles), &cv2CuBubbles, 0.0f, 4.0f, 0.1f, "%.1f", 494},
        {tx(Txt::SldBubbleRelief), &cv2CuBubbleGain, 0.1f, 3.0f, 0.05f, "%.2f", 495},
        // Bubble hierarchy (2026-11-05, shape2): slots 496-498 (496-503 reserved).
        {tx(Txt::SldBubbleHierarchy), &cv2CuBubbleFine, 0.0f, 3.0f, 0.05f, "%.2f", 496},
        {tx(Txt::SldBubbleSize), &cv2CuBubbleSize, 0.0f, 1.0f, 0.05f, "%.2f", 497},
        {tx(Txt::SldBubbleBase), &cv2CuBubbleBase, 0.0f, 1.0f, 0.05f, "%.2f", 498},
        // Cumulus envelope (2026-11-05, envelope): slot 552 (552-559 reserved).
        {tx(Txt::SldCumulusTowerSpread), &cv2CuEnvTowers, 0.0f, 0.9f, 0.05f, "%.2f", 552},
        {tx(Txt::SldCumulusCore), &cv2CuCore, 0.0f, 1.0f, 0.05f, "%.2f", 553},
        {tx(Txt::SldCumulusBubbleWarp), &cv2CuBubbleWarp, 0.0f, 400.0f, 10.0f, "%.0f", 554},
        {tx(Txt::SldCumulusHeadWidth), &cv2CuHeadWidth, 0.0f, 1.0f, 0.05f, "%.2f", 555},
        {tx(Txt::SldCumulusHeaps), &cv2CuHeaps, 0.0f, 1.0f, 0.05f, "%.2f", 549},
        {tx(Txt::SldCumulusHeapDepth), &cv2CuHeapDepth, 0.0f, 2.0f, 0.05f, "%.2f", 550},
        {tx(Txt::SldLobeNoise012), &cv2ShapeCaps, 0.0f, 2.0f, 1.0f, "%.0f", 307},
    };

    CloudSlider secLighting[] = {
        // Exposure, highlight roll-off, auto exposure and white balance (scene-wide: the sky's tonemap)
        // moved to the Photometry tab's EXPOSURE AND MOON section (2026-10-06); slots and keys unchanged.
        {tx(Txt::SldCloudSunlightRayleigh), &cv2CloudSunRayleigh, 0.0f, 3.0f, 0.05f, "%.2f", 9},
        {tx(Txt::SldTwilightSkyLight), &cv2TwilightSky, 0.0f, 8.0f, 0.1f, "%.1f", 16},
        {tx(Txt::SldSunGain), &cv2SunGain, 0.0f, 4.0f, 0.05f, "%.2f", 124},
        {tx(Txt::SldMoonGain), &cv2MoonGain, 0.0f, 8.0f, 0.1f, "%.2f", 125},
        {tx(Txt::SldSkyAmbient), &cv2AmbientGain, 0.0f, 8.0f, 0.05f, "%.2f", 126},
        {tx(Txt::SldGroundBounce), &cv2BounceGain, 0.0f, 4.0f, 0.05f, "%.2f", 127},
        {tx(Txt::SldPowder), &cv2Powder, 0.0f, 1.0f, 0.05f, "%.2f", 128},
        {tx(Txt::SldMultiScatterReach), &cv2MsExtinction, 0.05f, 0.9f, 0.01f, "%.2f", 129},
        {tx(Txt::SldMultiScatterStrength), &cv2MsStrength, 0.0f, 1.0f, 0.01f, "%.2f", 130},
        {tx(Txt::SldOpticsHalosRainbows), &cv2OpticsGain, 0.0f, 3.0f, 0.05f, "%.2f", 156},
        // 2026-11-10 (optics, issue_20261110_180734): the ice halos from the traced crystal table. Slots 584-586.
        {tx(Txt::SldIceOpticsTable), &cv2IceOpticsTable, 0.0f, 1.0f, 1.0f, "%.0f", 584},
        {tx(Txt::SldIceOpticsColumns), &cv2IceOpticsColumns, 0.0f, 1.0f, 0.05f, "%.2f", 585},
        {tx(Txt::SldIceOpticsParry), &cv2IceOpticsParry, 0.0f, 1.0f, 0.05f, "%.2f", 586},
        {tx(Txt::SldForwardScatterG), &cv2PhaseG, 0.0f, 0.95f, 0.01f, "%.2f", 131},
        {tx(Txt::SldLightMarchM), &cv2LightLenM, 250.0f, 16000.0f, 50.0f, "%.0f", 132},
        {tx(Txt::SldLightSteps), &cv2LightSteps, 1.0f, 12.0f, 1.0f, "%.0f", 133},
        // 0 = off (the default): the 2-step light march is noisy and brighter than the full one at a long light march.
        {tx(Txt::SldLightLodFootprintM), &cv2LightLodFootprintM, 0.0f, 200.0f, 5.0f, "%.0f", 178},
        {tx(Txt::SldLightMarchFootprintXLength), &cv2LightFootprint, 0.0f, 0.2f, 0.005f, "%.3f", 283},
        {tx(Txt::SldMultiScatterOctaves), &cv2MsOctaves, 1.0f, 8.0f, 1.0f, "%.0f", 284},
        {tx(Txt::SldMultiScatterModel0Octaves1), &cv2MsModel, 0.0f, 1.0f, 1.0f, "%.0f", 342},
        {tx(Txt::SldMultiScatterDropletG), &cv2MsDiffG, 0.0f, 0.95f, 0.01f, "%.2f", 343},
        {tx(Txt::SldMultiScatterDiffuseStrength), &cv2MsDiffGain, 0.0f, 4.0f, 0.05f, "%.2f", 344},
        {tx(Txt::SldMultiScatterReachAwayFromLight), &cv2MsBackM, 50.0f, 4000.0f, 50.0f, "%.0f", 345},
        {tx(Txt::SldDropletPhase01), &cv2DropletPhase, 0.0f, 1.0f, 1.0f, "%.0f", 486},
        {tx(Txt::SldDropletSize), &cv2DropletSize, 0.5f, 2.0f, 0.05f, "%.2f", 487},
        {tx(Txt::SldDropletMultiScatterGain), &cv2DropletMsGain, 0.0f, 4.0f, 0.05f, "%.2f", 488},
        {tx(Txt::SldSkyLightModel0Zenith1), &cv2SkyLightModel, 0.0f, 1.0f, 1.0f, "%.0f", 346},
        {tx(Txt::SldSkyLightOnCloudsXPhysical), &cv2SkyLightGain, 0.0f, 4.0f, 0.05f, "%.2f", 347},
        {tx(Txt::SldGroundAlbedoSkyLight), &cv2SkyGroundAlbedo, 0.0f, 1.0f, 0.01f, "%.2f", 348},
        {tx(Txt::SldSkyLightKeepsHue), &cv2SkyLightHue, 0.0f, 1.0f, 0.05f, "%.2f", 473},
        {tx(Txt::SldSkyLightThroughCloud), &cv2SkyLightThrough, 0.0f, 1.0f, 0.05f, "%.2f", 635},
        {tx(Txt::SldSkyLightDepth), &cv2SkyLightDepth, 0.0f, 1.0f, 0.05f, "%.2f", 637},
        {tx(Txt::SldSunFarShadow), &cv2SunFarShadow, 0.0f, 1.0f, 1.0f, "%.0f", 638},
        {tx(Txt::SldStormFlankFolds), &cv2StormFlankFolds, 0.0f, 1.0f, 1.0f, "%.0f", 636},
        {tx(Txt::SldStormIce), &cv2StormIce, 0.0f, 1.0f, 1.0f, "%.0f", 646},
        {tx(Txt::SldMultiScatterSideEscape), &cv2MsSideEscape, 0.0f, 0.4f, 0.01f, "%.2f", 474},
        {tx(Txt::SldSkyModel0Single1Multi), &cv2SkyMs, 0.0f, 1.0f, 1.0f, "%.0f", 352},
        {tx(Txt::SldGroundLightUnderCloud01), &cv2GroundOvercast, 0.0f, 1.0f, 1.0f, "%.0f", 353},
        {tx(Txt::SldLobeOcclusionSkyLight), &cv2LobeOcclusion, 0.0f, 1.0f, 0.05f, "%.2f", 285},
        {tx(Txt::SldSilverLining), &cv2SilverLining, 0.0f, 4.0f, 0.05f, "%.2f", 295},
        {tx(Txt::SldMiePhasePhysicalShare), &cv2MiePhase, 0.0f, 1.0f, 0.05f, "%.2f", 304},
        {tx(Txt::SldMieOpticsBowsGloryCorona), &cv2MieOptics, 0.0f, 2.0f, 0.05f, "%.2f", 305},
        {tx(Txt::SldDropletRadiusUm), &cv2DropletReffUm, 4.0f, 30.0f, 0.5f, "%.1f", 306},
    };

    CloudSlider secHigh[] = {
        {tx(Txt::SldHighLayerAmountCiCsCc), &cv2HighAmount, 0.0f, 2.0f, 0.05f, "%.2f", 151},
        {tx(Txt::SldHighLayerDensity), &cv2HighDensity, 0.0f, 4.0f, 0.05f, "%.2f", 152},
        {tx(Txt::SldCirrusFieldSizeKm), &cv2CirrusFieldKm, 100.0f, 5000.0f, 50.0f, "%.0f", 74},
        {tx(Txt::SldCirrusFlowXLowFlow), &cv2CirrusFlow, 0.0f, 4.0f, 0.05f, "%.2f", 75},
        {tx(Txt::SldCirrusStretch), &cv2CirrusStretch, 1.0f, 30.0f, 0.5f, "%.1f", 153},
        {tx(Txt::SldCirrusDirectionWarp), &cv2CirrusDirWarp, 0.0f, 1.2f, 0.05f, "%.2f", 278},
        {tx(Txt::SldCirrusWindMS), &cv2CirrusWindMps, 0.0f, 80.0f, 1.0f, "%.0f", 154},
        // 2026-11-08 (weather salvage): the fibres ride the wind through a flow map renewed every window (0 = off).
        {tx(Txt::SldCirrusFlowWindowH), &cv2CirrusFlowWindowH, 0.0f, 12.0f, 0.25f, "%.2f", 546},
        {tx(Txt::SldCirrusFibrePeriodM), &cv2CirrusPeriodM, 1000.0f, 30000.0f, 250.0f, "%.0f", 2},
        // Fibrous cirrus (2026-11-05, cirrus-hurr): slots 520-521.
        {tx(Txt::SldCirrusFibres), &cv2CirrusFibres, 0.0f, 2.0f, 0.05f, "%.2f", 520},
        {tx(Txt::SldCirrusHooks), &cv2CirrusHooks, 0.0f, 2.0f, 0.05f, "%.2f", 521},
        // Vertical variation (2026-11-05, vertical): varied bases, mid-level wisps, orographic clouds. Slots 528-535 (531 free:
        // "Fractus" was removed 2026-11-18, issue_20261118_210125).
        {tx(Txt::SldCloudBaseLcl), &cv2BaseLcl, 0.0f, 2.0f, 0.05f, "%.2f", 528},
        {tx(Txt::SldCloudBaseCellM), &cv2BaseCellM, 0.0f, 400.0f, 10.0f, "%.0f", 529},
        {tx(Txt::SldCloudBaseRegional), &cv2BaseRegional, 0.0f, 2.0f, 0.05f, "%.2f", 530},
        {tx(Txt::SldMidWisps), &cv2MidWisps, 0.0f, 2.0f, 0.05f, "%.2f", 532},
        {tx(Txt::SldOroClouds), &cv2OroAmount, 0.0f, 2.0f, 0.05f, "%.2f", 533},
        {tx(Txt::SldOroWindMps), &cv2OroWindMps, 0.0f, 40.0f, 1.0f, "%.0f", 534},
        {tx(Txt::SldOroWindDir), &cv2OroWindDirDeg, -1.0f, 360.0f, 5.0f, "%.0f", 535},
    };

    CloudSlider secQuality[] = {
        {tx(Txt::SldStepAtEyeM), &cv2StepBaseM, 10.0f, 400.0f, 5.0f, "%.0f", 134},
        {tx(Txt::SldStepGrowth), &cv2StepGrowth, 0.002f, 0.05f, 0.001f, "%.3f", 135},
        {tx(Txt::SldStepMaxM), &cv2StepMaxM, 200.0f, 4000.0f, 50.0f, "%.0f", 136},
        {tx(Txt::SldMarchBudget), &cv2MaxIters, 64.0f, 1024.0f, 16.0f, "%.0f", 137},
        {tx(Txt::SldMaxDistanceKm), &cv2MaxDistKm, 50.0f, 1500.0f, 10.0f, "%.0f", 138},
        {tx(Txt::SldDetailFadeStartM), &cv2DetailLodStartM, 2000.0f, 100000.0f, 1000.0f, "%.0f", 139},
        // Still view only, capped at 0.15: the sparse march refreshes a pixel every 4th frame, and a high
        // weight swaps it between its own ray and its neighbours' estimate each frame — a woven checker
        // over every cloud at 0.3 and up (user review 2, snapshots 4 and 6 at 1.0). Motion has its own.
        {tx(Txt::SldHistoryWeight), &cv2HistoryWeight, 0.02f, 0.15f, 0.01f, "%.2f", 140},
        // The new-sample weight once the view moves (parallax): high, so small clouds don't ghost; the
        // still weight above stays low, so a still view has no checkerboard flicker.
        {tx(Txt::SldHistoryWeightMoving), &cv2HistoryWeightMoving, 0.05f, 0.5f, 0.01f, "%.2f", 203},
        // 2026-10-11, the resolve's sampler: each pixel counts the samples in its history and takes their running
        // mean until this many (0 = the fixed weights alone); a young pixel leans on its neighbours' estimate; and
        // how far (sd of the new samples around) a moving view's history may differ before it is clamped.
        {tx(Txt::SldAccumulationSamples0Off), &cv2SampAccum, 0.0f, 128.0f, 1.0f, "%.0f", 279},
        {tx(Txt::SldNewPixelSmoothing), &cv2SampNewSmooth, 0.0f, 1.0f, 0.05f, "%.2f", 280},
        {tx(Txt::SldMotionClampSd), &cv2SampClampSd, 0.5f, 4.0f, 0.05f, "%.2f", 281},
        {tx(Txt::SldFullRateAboveKm), &cv2FullRateAboveKm, 0.0f, 400.0f, 1.0f, "%.0f", 145},
        {tx(Txt::SldSparseWhenStill01), &cv2SparseWhenStill, 0.0f, 1.0f, 1.0f, "%.0f", 176},
        {tx(Txt::SldHalfRateWhileMoving01), &cv2HalfRateMoving, 0.0f, 1.0f, 1.0f, "%.0f", 186},
        {tx(Txt::SldFastFlightCloudLod01), &cv2FastFlightLod, 0.0f, 2.0f, 1.0f, "%.0f", 246},
        {tx(Txt::SldFoveatedFullRateRadius), &cv2FoveaRadius, 0.0f, 2.0f, 0.05f, "%.2f", 247},
        {tx(Txt::SldAdaptiveRateWhileMoving01), &cv2AdaptiveRate, 0.0f, 1.0f, 1.0f, "%.0f", 192},
        {tx(Txt::SldAdaptiveParallaxPx), &cv2AdaptiveParallaxPx, 0.1f, 8.0f, 0.1f, "%.1f", 193},
        {tx(Txt::SldOccupancyClipmap0Off2On), &cv2CdcSkip, 0.0f, 2.0f, 1.0f, "%.0f", 302},
        {tx(Txt::SldLightMarchFromClipmap01), &cv2CdcLight, 0.0f, 1.0f, 1.0f, "%.0f", 308},
        // The whole "half-res" chain at full resolution. Pair it with a sparse march ("Full rate above (km)" high)
        // for the half-res full-rate cost.
        {tx(Txt::SldFullResolutionClouds01), &cv2FullRes, 0.0f, 1.0f, 1.0f, "%.0f", 309},
        // Inside the high layer its near haze in strides of this many steps (1 = off).
        {tx(Txt::SldNearCirrusStride1Off), &cv2NearCirrusStride, 1.0f, 4.0f, 1.0f, "%.0f", 335},
        // With full-resolution clouds, smooth 32x32 tiles at half density (0 = every tile at full density).
        {tx(Txt::SldSmoothTilesAtHalfDensity0), &cv2SmoothTiles, 0.0f, 1.0f, 1.0f, "%.0f", 339},
        {tx(Txt::SldSmoothTileThresholdLevels), &cv2SmoothTileThresh, 0.5f, 32.0f, 0.5f, "%.1f", 340},
    };

    CloudSlider secNoise[] = {
        // (The low cloud's shape period and the detail period are in Shape: "Lobe size", "Erosion size".)
        {tx(Txt::SldMidLayerPeriodM), &cv2MidPeriodM, 1000.0f, 30000.0f, 250.0f, "%.0f", 7},
        {tx(Txt::SldCellPeriodM), &cv2CellPeriodM, 4000.0f, 128000.0f, 1000.0f, "%.0f", 143},
        {tx(Txt::SldClusterPeriodM), &cv2ClusterPeriodM, 32000.0f, 1024000.0f, 8000.0f, "%.0f", 144},
        {tx(Txt::SldMorphologyOrbit), &cv2MorphOrbit, 0.0f, 1.0f, 0.05f, "%.2f", 234},
        {tx(Txt::SldImageryShare), &cv2ImageryShare, 0.0f, 1.0f, 0.05f, "%.2f", 235},
        {tx(Txt::SldMorphologyPeriodKm), &cv2MorphPeriodKm, 80.0f, 1000.0f, 10.0f, "%.0f", 236},
        {tx(Txt::SldFarFieldSharpness), &cv2MorphBreakup, 0.0f, 3.0f, 0.1f, "%.1f", 238},
        {tx(Txt::SldFarCloudLayerFromKm), &cv2FarLayerFromKm, 50.0f, 100000.0f, 50.0f, "%.0f", 239},
        {tx(Txt::SldFarCloudLayerFullAtKm), &cv2FarLayerFullKm, 100.0f, 100000.0f, 50.0f, "%.0f", 240},
        {tx(Txt::SldFarCloudLayerSunlight), &cv2FarKeyGain, 0.0f, 20.0f, 0.1f, "%.1f", 241},
        {tx(Txt::SldFarCloudLayerSkyLight), &cv2FarSkyGain, 0.0f, 4.0f, 0.05f, "%.2f", 242},
        // Review 24: the far layer's coverage and depth, to match the march across the hand-off (600-1500 km).
        {tx(Txt::SldFarCloudLayerSlantCoverage), &cv2FarSlant, 0.0f, 3.0f, 0.05f, "%.2f", 251},
        {tx(Txt::SldFarCloudLayerCoverageBias), &cv2FarCoverBias, -0.3f, 0.3f, 0.01f, "%.2f", 252},
        {tx(Txt::SldFarCloudLayerDensity), &cv2FarDensity, 0.0f, 4.0f, 0.05f, "%.2f", 253},
        {tx(Txt::SldFarCloudLayerEdgeSoftness), &cv2FarSoftness, 0.2f, 4.0f, 0.05f, "%.2f", 254},
        {tx(Txt::SldFarCloudLayerLowSunLight), &cv2FarLowSun, 0.0f, 3.0f, 0.05f, "%.2f", 255},
    };

    CloudSlider secFlat[] = {
        {tx(Txt::SldFlatCoverageScale), &flatCoverageScale, 0.1f, 2.0f, 0.01f, "%.2f", 51},
        {tx(Txt::SldFlatSunGainScale), &flatSunGainScale, 0.1f, 10.0f, 0.05f, "%.2f", 52},
        {tx(Txt::SldFlatDensityScale), &flatDensityScale, 0.1f, 8.0f, 0.1f, "%.2f", 78},
        {tx(Txt::SldFlatSunElevBand), &sunGainElevBand, 0.02f, 1.0f, 0.01f, "%.2f", 47},
        {tx(Txt::SldFlatRayleighGain), &flatRayleighGain, 0.0f, 4.0f, 0.05f, "%.2f", 79},
        {tx(Txt::SldTwilightAmbient), &cloudTwilightAmbientGain, 0.0f, 20.0f, 0.05f, "%.2f", 33},
        {tx(Txt::SldFlatTwilightAmbient), &flatTwilightAmbientGain, 0.0f, 4.0f, 0.05f, "%.2f", 80},
        {tx(Txt::SldTwilightBandHi), &twilightBandHi, -0.1f, 0.8f, 0.01f, "%.2f", 48},
        {tx(Txt::SldTwilightBandLo), &twilightBandLo, -0.9f, 0.0f, 0.01f, "%.2f", 49},
    };

    CloudSlider secCirrus[] = {
        {tx(Txt::SldCirrusCoverage), &cloudCoverage, 0.0f, 1.0f, 0.05f, "%.2f", 0},
        {tx(Txt::SldCirrusDensity), &cloudDensity, 0.1f, 10.0f, 0.1f, "%.1f", 1},
        {tx(Txt::SldCirrusAltitudeM), &cloudTopAltM, 4000.0f, 15000.0f, 250.0f, "%.0f", 3},
        {tx(Txt::SldCirrusSunHorizon), &cloudSunGain, 0.0f, 8.0f, 0.1f, "%.2f", 5},
        {tx(Txt::SldCirrusSunZenith), &cloudSunGainZenith, 0.0f, 8.0f, 0.1f, "%.2f", 37},
        {tx(Txt::SldCirrusWindDeg), &cloudCirrusWindDeg, 0.0f, 360.0f, 5.0f, "%.0f", 10},
        {tx(Txt::SldCirrusStretch), &cloudCirrusStretch, 1.0f, 10.0f, 0.5f, "%.1f", 11},
        {tx(Txt::SldCirrusErosionEdge), &cloudErosionEdge, 0.0f, 1.0f, 0.05f, "%.2f", 35},
        {tx(Txt::SldCirrusErosionCore), &cloudErosionCore, 0.0f, 1.0f, 0.05f, "%.2f", 36},
        {tx(Txt::SldCirrusBillow), &cloudErosionBillow, 0.0f, 1.0f, 0.05f, "%.2f", 68},
        {tx(Txt::SldCirrusBillowHeight), &cloudErosionBillowH, 0.0f, 1.0f, 0.05f, "%.2f", 69},
        {tx(Txt::SldCirrusErosionFreq), &cloudErosionFreq, 0.5f, 6.0f, 0.1f, "%.2f", 70},
        {tx(Txt::SldCirrusSurfaceCarve), &cloudSurfaceCarve, 0.0f, 1.0f, 0.05f, "%.2f", 67},
        // Domain-warp shear. The noise field folds (pinched/banded/"wavy chip" clouds) once
        // strength * 2 * freq / 480 exceeds ~1 — see cloud_params.glsl.
        {tx(Txt::SldCirrusWarpStrength), &cloudWarpStrength, 0.0f, 64.0f, 1.0f, "%.0f", 65},
        {tx(Txt::SldCirrusWarpFrequency), &cloudWarpFreq, 0.5f, 12.0f, 0.25f, "%.2f", 66},
        {tx(Txt::SldCirrus3dFadeStartM), &cloudDistFadeStartM, 5000.0f, 800000.0f, 5000.0f, "%.0f", 53},
        {tx(Txt::SldCirrus3dFadeEndM), &cloudDistFadeEndM, 10000.0f, 2000000.0f, 10000.0f, "%.0f", 54},
    };
#define CLOUD_SEC(title, arr) {title, arr, (int)(sizeof(arr) / sizeof((arr)[0]))}
    CloudSliderSection sections[] = {
        CLOUD_SEC(tx(Txt::SecCoverageLayers), secCoverage),
        CLOUD_SEC(tx(Txt::SecShape), secShape),
        CLOUD_SEC(tx(Txt::SecLighting), secLighting),
        CLOUD_SEC(tx(Txt::SecCirrusHighLayer), secHigh),
        CLOUD_SEC(tx(Txt::SecQualityPerformance), secQuality),
        CLOUD_SEC(tx(Txt::SecNoiseScales), secNoise),
        CLOUD_SEC(tx(Txt::SecFlatLayers), secFlat),
        CLOUD_SEC(tx(Txt::SecLegacyCirrusMarchKnockedOutOnly), secCirrus),
    };
#undef CLOUD_SEC
    buildCloudSliderSections(inp, ui, sections, (int)(sizeof(sections) / sizeof(sections[0])), 0);
}

// ─── buildSettingsWeatherTab ─────────────────────────────────────────────────
// What the weather does (review 4 reorganisation, out of the Clouds tab): storms, lightning, rain and
// snow, the weather map's evolution, fog / dust / ice fog, and the experimental god rays.
void SatelliteSim::buildSettingsWeatherTab(const UIInput &inp, UIRenderer &ui)
{
    // The storm objects (2026-10-22, .plans/WEATHER_EVENTS_PLAN.md): how many, how long they live, and the cloud each
    // brings into the weather map round it (cloud_v2_weather.comp stormStamp). "Storm objects" (on / off) is the
    // settings key clouds_v2.storm_objects.
    CloudSlider secStormObjects[] = {
        {tx(Txt::SldStormFrequencyX), &stormFrequency, 0.0f, 10.0f, 0.05f, "%.2f", 321},
        {tx(Txt::SldStormLifetimeX), &stormLifeScale, 0.1f, 5.0f, 0.05f, "%.2f", 322},
        // 2026-11-03 (issue 20261030_210137): the anvil shield's spread and linger (were a fixed 15 / 35 min).
        {tx(Txt::SldTowerGrowthTimeMin), &stormTowerRiseMin, 0.0f, 120.0f, 1.0f, "%.0f", 452},
        {tx(Txt::SldAnvilFormationTimeMin), &stormAnvilFormMin, 1.0f, 240.0f, 1.0f, "%.0f", 450},
        {tx(Txt::SldAnvilDecayTimeMin), &stormAnvilDecayMin, 1.0f, 240.0f, 1.0f, "%.0f", 451},
        // 2026-11-08: the organised systems carry the anvils, spaced; single cells only as supercells (by default).
        {tx(Txt::SldSingleStormAnvils), &stormSingleAnvils, 0.0f, 2.0f, 1.0f, "%.0f", 544},
        {tx(Txt::SldStormComplexGap), &stormComplexGap, 0.0f, 8.0f, 1.0f, "%.0f", 545},
        {tx(Txt::SldStormCloudField), &stormCloudField, 0.0f, 3.0f, 0.05f, "%.2f", 323},
        {tx(Txt::SldStormClearMoat), &stormMoat, 0.0f, 3.0f, 0.05f, "%.2f", 324},
        // 2026-11-10 (storms, issues 20261110_185127 / 183113): the moat's width, feathering and frequency; the cumulus inside a
        // storm object (its height as a share of the Cb top, fullness, overhang, puffiness). Slots 568-574.
        {tx(Txt::SldStormMoatWidthKm), &stormMoatWidthKm, 0.0f, 60.0f, 0.5f, "%.1f", 568},
        {tx(Txt::SldStormMoatFeather), &stormMoatFeather, 0.0f, 1.0f, 0.05f, "%.2f", 569},
        {tx(Txt::SldStormMoatFrequency), &stormMoatFrequency, 0.0f, 1.0f, 0.05f, "%.2f", 570},
        {tx(Txt::SldStormTowerHeight), &stormTowerHeight, 0.2f, 1.0f, 0.05f, "%.2f", 571},
        {tx(Txt::SldStormFullness), &stormFullness, 0.0f, 1.0f, 0.05f, "%.2f", 572},
        {tx(Txt::SldStormOverhang), &stormOverhang, 0.0f, 1.0f, 0.05f, "%.2f", 573},
        {tx(Txt::SldStormPuffiness), &stormPuffiness, 0.0f, 2.0f, 0.05f, "%.2f", 574},
        {tx(Txt::SldStormTurretPace), &stormTurretPace, 0.1f, 5.0f, 0.1f, "%.1f", 662},     // (storm_model 2)
        {tx(Txt::SldStormTurretSize), &stormTurretSize, 0.5f, 2.0f, 0.05f, "%.2f", 663},
        {tx(Txt::SldStormMapRegions), &stormMapRegions, 0.0f, 2.0f, 0.05f, "%.2f", 664},
        // 2026-11-12 (storms, issue_20261112_220642): the cumulus-scale lobes on deep convection. Slot 622.
        {tx(Txt::SldStormBillowLobes), &stormBillowLobes, 0.0f, 4.0f, 0.05f, "%.2f", 622},
        {tx(Txt::SldStormComplexesX), &stormComplexes, 0.0f, 10.0f, 0.05f, "%.2f", 325},
        {tx(Txt::SldTropicalCyclonesX), &stormCyclones, 0.0f, 10.0f, 0.05f, "%.2f", 326},
        // 2026-10-28 (the settings round-up): until then only in the Weather window's Controls tab.
        {tx(Txt::SldHurricaneArmCirrus), &stormArmCirrus, 0.0f, 3.0f, 0.05f, "%.2f", 414},
        // 2026-11-03 (issue 20261030_205220): a tropical cyclone's shape (wx::CycloneShape).
        {tx(Txt::SldHurricaneMainArms), &stormCycArms, 0.0f, 6.0f, 1.0f, "%.0f", 455},
        {tx(Txt::SldHurricaneArmTightness), &stormCycTightness, 0.25f, 4.0f, 0.05f, "%.2f", 456},
        {tx(Txt::SldHurricaneArmSpeed), &stormCycArmSpeed, 0.0f, 10.0f, 0.05f, "%.2f", 457},
        {tx(Txt::SldHurricaneMinorSwirls), &stormCycMinorSwirls, 0.0f, 2.0f, 0.05f, "%.2f", 458},
        {tx(Txt::SldHurricaneDeckSpiral), &stormCycDeckSpiral, 0.0f, 1.0f, 0.05f, "%.2f", 459},
        {tx(Txt::SldStormMass), &cv2StormMass, 0.0f, 1.0f, 0.05f, "%.2f", 548},
        // 2026-11-08 (hurricane, issue_20261108_173906): the CDO sheet's spiral outline / ripple, the eyewall. Slots 556-557.
        {tx(Txt::SldHurricaneSheetSwirl), &cv2HurrSheetSwirl, 0.0f, 1.0f, 0.05f, "%.2f", 556},
        {tx(Txt::SldHurricaneEyewall), &cv2HurrEyewall, 0.0f, 1.0f, 0.05f, "%.2f", 557},
        // 2026-11-10 (hurrshape, issues 20261109_184510 / 184650): the low field's ramp to the sheet, its smoothing. Slots 600-601.
        {tx(Txt::SldHurricaneFill), &cv2HurrFill, 0.0f, 1.0f, 0.05f, "%.2f", 600},
        {tx(Txt::SldHurricaneSmoothing), &cv2HurrSmooth, 0.0f, 1.0f, 0.05f, "%.2f", 601},
        // 2026-11-11 (hurrlook, issue_20261111_165853): the low cloud on the eye's floor. Slot 608.
        {tx(Txt::SldHurricaneEyeCloud), &cv2HurrEyeCloud, 0.0f, 1.0f, 0.05f, "%.2f", 608},
        // 2026-11-10 (flowmaps, issue_20261109_184801): the cyclone flow map (clouds_v2.glsl cv2CycFlowAt). Slots 560-563.
        {tx(Txt::SldHurricaneRotation), &cv2HurrRotation, 0.0f, 2.0f, 0.05f, "%.2f", 560},
        {tx(Txt::SldHurricaneFlowTurns), &cv2HurrFlowTurns, 0.1f, 3.0f, 0.05f, "%.2f", 561},
        {tx(Txt::SldHurricaneFlowBlend), &cv2HurrFlowBlend, 0.02f, 0.45f, 0.01f, "%.2f", 562},
        {tx(Txt::SldHurricaneOutflowCirrus), &stormCycOutflow, 0.0f, 3.0f, 0.05f, "%.2f", 460},
        {tx(Txt::SldHurricaneOutflowStreaks), &stormCycStreaks, 0.0f, 1.0f, 0.05f, "%.2f", 461},
        // 2026-11-05 (cirrus-hurr): the CDO's top, a smooth swirl with streaks along the flow. Slots 522-524.
        {tx(Txt::SldStormSurgeX), &stormSurge, 0.0f, 2.0f, 0.05f, "%.2f", 415},
    };
    // Wildfires and haboobs (the Weather window's Controls tab had them; settings keys clouds_v2.wildfire* / haboobs).
    CloudSlider secFire[] = {
        {tx(Txt::SldWildfiresX), &wildfireRate, 0.0f, 10.0f, 0.05f, "%.2f", 416},
        {tx(Txt::SldWildfireSmoke), &wildfireSmoke, 0.0f, 5.0f, 0.05f, "%.2f", 417},
        {tx(Txt::SldSmokeBrightness), &wildfireSmokeBright, 0.0f, 5.0f, 0.05f, "%.2f", 418},
        {tx(Txt::SldSmokeTint1Blue1Brown), &wildfireSmokeTint, -1.0f, 1.0f, 0.05f, "%.2f", 419},
        {tx(Txt::SldSmokeSpreadX), &wildfireSmokeSpread, 0.25f, 4.0f, 0.05f, "%.2f", 420},
        {tx(Txt::SldSmokeSpectralX), &wildfireSmokeSpectral, 0.0f, 2.0f, 0.05f, "%.2f", 421},
        {tx(Txt::SldWildfireLight), &wildfireLight, 0.0f, 5.0f, 0.05f, "%.2f", 422},
        // (423: "Haboobs x", retired 2026-11-06 with the haboobs)
    };
    CloudSlider secStorms[] = {
        {tx(Txt::SldCbFillShareOfCells), &cv2CbFill, 0.05f, 1.0f, 0.05f, "%.2f", 189},
        {tx(Txt::SldCbColumns0None), &cv2CbColumns, 0.0f, 4.0f, 0.05f, "%.2f", 164},
        {tx(Txt::SldCbSpacingKm), &cv2CbSpacingKm, 8.0f, 120.0f, 1.0f, "%.0f", 165},
        {tx(Txt::SldCbTowerRadiusKm), &cv2CbRadiusKm, 1.0f, 20.0f, 0.25f, "%.2f", 166},
        {tx(Txt::SldCbWaistXRadius), &cv2CbWaist, 0.2f, 1.5f, 0.05f, "%.2f", 168},
        {tx(Txt::SldCbHeadFlareXRadius), &cv2CbFlare, 0.5f, 3.0f, 0.05f, "%.2f", 169},
        {tx(Txt::SldCbHeadDriftKm), &cv2CbHeadDriftKm, 0.0f, 30.0f, 0.5f, "%.1f", 170},
        {tx(Txt::SldCbLobes), &cv2CbLobes, 0.0f, 1.5f, 0.05f, "%.2f", 171},
        {tx(Txt::SldCbHeadLobes), &cv2CbHeadLobes, 0.0f, 1.5f, 0.02f, "%.2f", 207},
        {tx(Txt::SldAnvilPuffiness), &cv2AnvilPuff, 0.0f, 2.0f, 0.05f, "%.2f", 310},
        {tx(Txt::SldAnvilTopLiftM), &cv2AnvilLiftM, 0.0f, 3000.0f, 50.0f, "%.0f", 311},
        // Storms in the cumulus look (2026-11-05, storm3): slots 504-506.
        {tx(Txt::SldAnvilFibres), &cv2AnvilFibres, 0.0f, 2.0f, 0.05f, "%.2f", 504},
        {tx(Txt::SldAnvilErosion), &cv2AnvilErosion, 0.0f, 1.0f, 0.05f, "%.2f", 505},
        {tx(Txt::SldStormBubbles), &cv2StormBubbles, 0.0f, 2.0f, 0.05f, "%.2f", 506},
        {tx(Txt::SldCbSparsity), &cv2CbSparsity, 0.0f, 1.0f, 0.05f, "%.2f", 172},
        {tx(Txt::SldCbOvershootKm), &cv2CbOvershootKm, 0.0f, 3.0f, 0.05f, "%.2f", 173},
        {tx(Txt::SldStormCumulusTopKm), &cv2CbCumulusTopKm, 2.0f, 12.0f, 0.25f, "%.2f", 167},
        {tx(Txt::SldStormCumulusVariation), &cv2CbCumulusVar, 0.0f, 0.8f, 0.05f, "%.2f", 190},
        {tx(Txt::SldStormCumulusReachKm), &cv2CbCumulusReachKm, 0.0f, 60.0f, 1.0f, "%.0f", 177},
        {tx(Txt::SldStormFeatureSize), &cv2StormScale, 0.5f, 12.0f, 0.1f, "%.2f", 147},
        {tx(Txt::SldStormErosion), &cv2StormDetail, 0.0f, 1.5f, 0.05f, "%.2f", 148},
        {tx(Txt::SldAnvils), &cv2Anvil, 0.0f, 2.0f, 0.05f, "%.2f", 149},
        {tx(Txt::SldAnvilThicknessKm), &cv2AnvilThickKm, 0.3f, 6.0f, 0.1f, "%.1f", 174},
        {tx(Txt::SldAnvilHangKm), &cv2AnvilHangKm, 0.0f, 6.0f, 0.1f, "%.1f", 175},
    };

    CloudSlider secLightning[] = {
        {tx(Txt::SldLightningRateStormsMinPer20), &cv2LightningStormRate, 0.0f, 10.0f, 0.05f, "%.2f", 267},
        {tx(Txt::SldLightningRateCbTowersMinEach), &cv2LightningRate, 0.0f, 30.0f, 0.1f, "%.1f", 179},
        {tx(Txt::SldLightningRateHeavyRainMinPer20), &cv2LightningRainRate, 0.0f, 10.0f, 0.05f, "%.2f", 630},
        {tx(Txt::SldLightningCgShare), &cv2LightningCgShare, 0.0f, 1.0f, 0.01f, "%.2f", 629},
        {tx(Txt::SldLightningGlow), &cv2LightningGlow, 0.0f, 5.0f, 0.05f, "%.2f", 180},
        {tx(Txt::SldLightningBolts), &cv2LightningBolt, 0.0f, 5.0f, 0.05f, "%.2f", 181},
        {tx(Txt::SldLightningGlowColour), &cv2LightningColour, 0.0f, 2.0f, 0.05f, "%.2f", 628},
        {tx(Txt::SldLightningTendrils), &cv2LightningTendrils, 0.0f, 4.0f, 0.05f, "%.2f", 268},
        {tx(Txt::SldLightningSpritesChance), &cv2LightningSprites, 0.0f, 1.0f, 0.02f, "%.2f", 191},
    };

    CloudSlider secRain[] = {
        {tx(Txt::SldRain), &cv2RainAmount, 0.0f, 3.0f, 0.05f, "%.2f", 155},
        {tx(Txt::SldDropsAtTheEyeVisibility), &cv2RainStreaks, 0.0f, 10.0f, 0.05f, "%.2f", 157},
        {tx(Txt::SldDropReachM), &cv2DropDistM, 4.0f, 64.0f, 4.0f, "%.0f", 208},
        {tx(Txt::SldDropParticlesX1000NearestBox), &cv2RainParticlesK, 0.5f, 64.0f, 0.5f, "%.1f", 261},
        {tx(Txt::SldDropShutterMs), &cv2RainShutterMs, 1.0f, 100.0f, 1.0f, "%.0f", 262},
        {tx(Txt::SldDropFallSpeedXPhysical), &cv2RainFallSpeed, 0.3f, 5.0f, 0.05f, "%.2f", 330},
        {tx(Txt::SldDropPersistenceMs0NeverRedrawn), &cv2DropPersistMs, 0.0f, 500.0f, 5.0f, "%.0f", 334},
        {tx(Txt::SldSurfaceWindX), &cv2RainWindGain, 0.0f, 4.0f, 0.05f, "%.2f", 331},
        {tx(Txt::SldStormOutflowMS), &cv2RainStormWind, 0.0f, 40.0f, 0.5f, "%.1f", 332},
        {tx(Txt::SldGustFronts), &cv2GustFronts, 0.0f, 3.0f, 0.05f, "%.2f", 333},
        {tx(Txt::SldWindTurbulence), &cv2RainGusts, 0.0f, 3.0f, 0.05f, "%.2f", 266},
        {tx(Txt::SldSnowDriftXSurfaceWind), &cv2SnowWind, 0.0f, 4.0f, 0.05f, "%.2f", 209},
    };

    CloudSlider secEvo[] = {
        {tx(Txt::SldWeatherEvolutionWindMS), &cv2EvoWindMps, 0.0f, 40.0f, 0.5f, "%.1f", 182},
        {tx(Txt::SldWeatherGrowthDecay), &cv2EvoGrowth, 0.0f, 0.5f, 0.01f, "%.2f", 183},
        {tx(Txt::SldWeatherEvolutionWindowH), &cv2EvoWindowH, 0.1f, 24.0f, 0.05f, "%.2f", 184},
        {tx(Txt::SldAfternoonLandConvection), &cv2EvoDiurnal, 0.0f, 1.5f, 0.05f, "%.2f", 185},
    };

    CloudSlider secFog[] = {
        {tx(Txt::SldFogAmount), &cv2FogAmount, 0.0f, 2.0f, 0.05f, "%.2f", 194},
        {tx(Txt::SldFogDepthM), &cv2FogDepthM, 20.0f, 1500.0f, 10.0f, "%.0f", 195},
        {tx(Txt::SldFogDensity1M), &cv2FogDensity, 0.0f, 0.1f, 0.001f, "%.3f", 196},
        {tx(Txt::SldDustAmount), &cv2DustAmount, 0.0f, 3.0f, 0.05f, "%.2f", 197},
        {tx(Txt::SldDustHeightM), &cv2DustHeightM, 100.0f, 6000.0f, 50.0f, "%.0f", 198},
        {tx(Txt::SldDustDensity1M), &cv2DustDensity, 0.0f, 0.002f, 0.00001f, "%.5f", 199},
        // Diamond dust over the ice sheets, with the ice optics (halos, sundogs, pillars).
        {tx(Txt::SldIceFogAmount), &cv2IceFogAmount, 0.0f, 3.0f, 0.05f, "%.2f", 204},
        {tx(Txt::SldIceFogDensity1M), &cv2IceFogDensity, 0.0f, 0.003f, 0.000005f, "%.6f", 205},
    };

    CloudSlider secGod[] = {
        // The 250-m shadow lattice's two rings: a ring reaches 56 x its cell from the eye (14 km at 250 m).
        {tx(Txt::SldSunShadowCellM), &cv2ShadowRing1CellM, 100.0f, 1000.0f, 10.0f, "%.0f", 286},
        // The mid / high layers' shadow on everything under them, at any distance (the layer shadow map, 2026-10-14).
        {tx(Txt::SldGodRays), &cv2Godrays, 0.0f, 1.0f, 0.05f, "%.2f", 187},
        // 2026-10-22: the terrain shadows the air and the fog too (the terrain Sun-horizon map, cloud_v2_terrsun.comp).
        {tx(Txt::SldTerrainGodRays01), &cv2TerrainGodrays, 0.0f, 1.0f, 1.0f, "%.0f", 297},
        {tx(Txt::SldHazeNearClouds), &cv2HazeAloft, 0.0f, 20.0f, 0.1f, "%.1f", 188},
        {tx(Txt::SldGodRayFroxels01), &cv2GodrayFroxels, 0.0f, 1.0f, 1.0f, "%.0f", 303},
        // 2026-10-24 (perf pass 3): the sky pass's god-ray reads a step within 30 km (8 = as built; 4 is cheaper).
        {tx(Txt::SldGodRayReadsNear8Full), &cv2GodrayReads, 2.0f, 8.0f, 1.0f, "%.0f", 336},
    };
#define CLOUD_SEC(title, arr) {title, arr, (int)(sizeof(arr) / sizeof((arr)[0]))}
    CloudSliderSection sections[] = {
        {tx(Txt::LblStormObjects), secStormObjects, (int)(sizeof(secStormObjects) / sizeof(secStormObjects[0])),
         [&]()
         {
             bool v = stormObjects;
             if (uiToggleRow(inp, ui, "WxSetOn", 0, tx(Txt::LblStormObjects), v, tx(Txt::TipOffNoStormTowersAnvilsTornadoes)))
             {
                 stormObjects = v;
                 graphicsPreset = GraphicsPreset::Custom;
                 wxRowsWall = -1e300;
             }
             // (clouds_v2.storm_model. A phone draws its storms its own way, phone_storms.glsl.)
             static const char *kKinds[4] = {tx(Txt::OptStormRecorded), tx(Txt::OptStormMixed), tx(Txt::OptStormTowers), tx(Txt::OptStormSimple)};
             static const int kModel[4] = {1, 3, 2, 0};
             int cur = 0;
             for (int i = 0; i < 4; ++i)
                 if (kModel[i] == (int)std::lround(stormModel)) cur = i;
             if (!phone::active())
                 if (const int c = uiChoiceRow(inp, ui, "StormType", 0, tx(Txt::LblStormType), kKinds, 4, cur, tx(Txt::TipStormType)); c >= 0)
                     stormModel = (float)kModel[c];
         }},
        CLOUD_SEC(tx(Txt::SecStormsCumulonimbus), secStorms),
        {tx(Txt::SecWildfiresHaboobs), secFire, (int)(sizeof(secFire) / sizeof(secFire[0])),
         [&]()
         {
             uiToggleRow(inp, ui, "WxSetOn", 2, tx(Txt::LblWildfireBurnScars), wildfireScars, tx(Txt::TipTheBurntGroundUnderAFire));
         }},
        CLOUD_SEC(tx(Txt::SecLightning2), secLightning),
        {tx(Txt::SecRainSnow), secRain, (int)(sizeof(secRain) / sizeof(secRain[0])),
         [&]() { uiToggleRow(inp, ui, "WxSetOn", 3, tx(Txt::LblPrecipitationParticles), precipParticles, tx(Txt::TipPrecipitationParticles)); }},
        CLOUD_SEC(tx(Txt::SecWeatherEvolution), secEvo),
        CLOUD_SEC(tx(Txt::SecFogDustIceFog), secFog),
        CLOUD_SEC(tx(Txt::SecCloudShadowsGodRays), secGod),
    };
#undef CLOUD_SEC
    buildCloudSliderSections(inp, ui, sections, (int)(sizeof(sections) / sizeof(sections[0])), 12);
}

// ─── buildSettingsOceanTab ───────────────────────────────────────────────────
void SatelliteSim::buildSettingsOceanTab(const UIInput &inp, UIRenderer &ui)
{
    CloudSlider sliders[] = {
        {tx(Txt::SldSeaOctaves), &oceanSeaOctaves, 1.0f, 3.0f, 1.0f, "%.0f", 21},
        {tx(Txt::SldDetailOctaves), &oceanDetailOctaves, 1.0f, 5.0f, 1.0f, "%.0f", 22},
        {tx(Txt::SldReflSamples), &oceanReflSamples, 1.0f, 6.0f, 1.0f, "%.0f", 23},
        // Satellite mirror-flare glints on the water (sat_sky.frag's OceanGlintBuf loop — the entries
        // sat_flare.comp appends, composited onto sea-level hits only). Added 2026-09-26: the ocean
        // end of a flare was the one part of the photometry with no control at all, so a mild
        // satellite's glint could only be turned down by dimming the satellite itself (the point
        // sprite, bloom, glare and this all share brightnessScale/flareGlowGain).
        // "Flare refl floor" is the surgical one: an entry below it is dropped before any per-pixel
        // work, so faint satellites stop appearing on the water while a spectacular mirror flare is
        // untouched — the gain dims both by the same factor. The list sat_flare.comp hands over never
        // carries an effectFlare below 1.0 (its own OCEAN_GLINT_THRESH), so 0 is simply "draw
        // everything the list carries". The compiled-in defaults are the tuned pair from
        // build-win-release/Release/settings.json (0.02 / 37.9 — see SatelliteSim.h), not the
        // hardcoded 1.0/2.0 they shipped with earlier the same day.
        // Slotted at the last two free idx slots (110/111 — the shared arrays are 112) rather than
        // next to "Ocean MW refl" in the Aurora tab: renumbering a slider table means renumbering
        // hovCloudMinus/hovCloudPlus/draggingCloud/cloudBufs in lockstep, and those four have drifted
        // apart before. See [[feedback_cloud_slider_arrays]].
        // 2026-09-30: waves follow the weather (sat_sky.frag oceanSeaState: the weather cube's storms, a regional
        // wind with the westerly belts) and break into whitecaps as the sea rises. 0 = the old fixed sea.
        {tx(Txt::SldSeaStateFromWeather), &oceanSeaStateGain, 0.0f, 2.0f, 0.05f, "%.2f", 213},
        {tx(Txt::SldWhitecaps), &oceanWhitecapGain, 0.0f, 3.0f, 0.05f, "%.2f", 214},
        // Review 21: the waves reached only 3-8 km (a fixed fade) and their octaves dropped out at 2 pixel footprints:
        // the sea went to a mirror close in. The range and the filter's sharpness (lower = finer octaves kept longer).
        {tx(Txt::SldSeaWaveRangeKm), &oceanWaveRangeKm, 5.0f, 200.0f, 1.0f, "%.0f", 237},
        // Review 28: how much of the range the waves fade out over (1 = from the observer out; 0.4 = the last 40%).
        {tx(Txt::SldSeaWaveRangeFade), &oceanWaveRangeFade, 0.05f, 1.0f, 0.05f, "%.2f", 257},
        {tx(Txt::SldSeaWaveSharpness), &oceanWaveSharpness, 0.1f, 1.0f, 0.05f, "%.2f", 243},
        // 2026-10-04: a stormy sea keeps the temporal AA's history unclipped, so its crests smear like spray (the
        // user liked the look when it was a bug). Needs Temporal AA; 0 = off.
        {tx(Txt::SldStormSeaTrails), &oceanStormTrails, 0.0f, 1.0f, 0.05f, "%.2f", 260},
        // Review 24: the far sea's resolvable ripple (columns of light instead of a mirror past the waves) and the
        // wave field's warp (higher = the ridges meander more, and stretch in places).
        {tx(Txt::SldFarSeaRipple), &oceanFarRipple, 0.0f, 15.0f, 0.05f, "%.2f", 248},
        {tx(Txt::SldFarSeaRippleSizePx), &oceanFarRippleSize, 1.5f, 16.0f, 0.25f, "%.2f", 256},
        {tx(Txt::SldSeaWarp), &oceanWarp, 0.0f, 6.0f, 0.1f, "%.1f", 249},
        {tx(Txt::SldSeaWarpDetail), &oceanWarpDetail, 0.0f, 3.0f, 0.05f, "%.2f", 250},
        // 2026-10-27 (issue 20261027_001448): x the Sun's glint on the waves, its path and its sparkles.
        {tx(Txt::SldSeaGlitterSun), &oceanSunGlitter, 0.0f, 20.0f, 0.1f, "%.1f", 354},
        // 2026-12-30: the satellites' flares and beams mirrored by the waves that are drawn (sea_glitter.comp). 0 = round images
        // and a smooth lobe, as before. And the Sun's path with the slopes its waves lack at a distance (0 = as before).
        {tx(Txt::SldSeaGlitterSat), &oceanSeaGlitter, 0.0f, 4.0f, 0.05f, "%.2f", 657},
        {tx(Txt::SldSunLostWaves), &oceanSunLostWaves, 0.0f, 1.0f, 0.05f, "%.2f", 658},
        // 2026-12-30: 1 = a city light's images in the water stand, over the drawn waves, and flash; 0 = they swing, as before.
        {tx(Txt::SldLampsStand), &oceanLampsStand, 0.0f, 1.0f, 1.0f, "%.0f", 659},
        // 2026-12-22: the mountains and shores mirrored in lakes and the sea (water_land.comp). 0 = off, no cost.
        {tx(Txt::SldLandRefl), &waterLandRefl, 0.0f, 1.0f, 0.05f, "%.2f", 631},
        {tx(Txt::SldOceanFlareRefl), &oceanGlintGain, 0.0f, 4.0f, 0.05f, "%.2f", 110},
        {tx(Txt::SldFlareReflFloor), &oceanGlintMinFlux, 0.0f, 64.0f, 0.5f, "%.1f", 111},
        // 2026-10-22: the wave octaves filtered at the pixel footprint while the eye moves (1 = on; 0 = shimmer kept).
        {tx(Txt::SldWaveMotionFilter), &oceanMotionFilter, 0.0f, 1.0f, 0.05f, "%.2f", 424},
    };
    buildCloudSliderRows(inp, ui, sliders, (int)(sizeof(sliders) / sizeof(sliders[0])));
}

// ─── buildSettingsTerrainTab ─────────────────────────────────────────────────
// Main atmosphere-loop quality (view/light samples) lives here rather than Clouds or Ocean —
// N_VIEW/N_LIGHT run unconditionally on every pixel (terrain, ocean, cloud, sky alike), but
// terrain/ground-level view is where this quality-vs-perf tradeoff matters most directly.
void SatelliteSim::buildSettingsTerrainTab(const UIInput &inp, UIRenderer &ui)
{
    // (The city lights moved to the Night lights tab, the atmosphere samples to Atmosphere: review 4.)
    CloudSlider secRelief[] = {
        // Procedural terrain detail (terrain_detail.glsl, 2026-09-25). Strength 0 = the plain DEM.
        {tx(Txt::SldTerrainDetail), &terrainDetailStrength, 0.0f, 2.0f, 0.05f, "%.2f", 91},
        {tx(Txt::SldDetailHeightM), &terrainDetailAmpM, 0.0f, 800.0f, 10.0f, "%.0f", 92},
        {tx(Txt::SldDetailRoughness), &terrainDetailGain, 0.3f, 0.7f, 0.01f, "%.2f", 93},
        {tx(Txt::SldDetailErosion), &terrainDetailErode, 0.0f, 6.0f, 0.1f, "%.1f", 94},
        // Erosion octaves (tdErosion): gullies that run downhill and branch.
        {tx(Txt::SldErosionStrength), &terrainErosionStrength, 0.0f, 1.5f, 0.05f, "%.2f", 97},
        {tx(Txt::SldErosionSizeX051), &terrainErosionSize, 0.5f, 4.0f, 0.5f, "%.1f", 211},
        {tx(Txt::SldErosionBranching), &terrainErosionBranch, 0.0f, 3.0f, 0.1f, "%.1f", 98},
        // S4 (RELEASE_v1_1_PLAN.md): terrain-relief march distance fade — see cloud_params.glsl.
        {tx(Txt::SldTerrainFadeStartM), &terrainDistFadeStartM, 50000.0f, 1000000.0f, 10000.0f, "%.0f", 59},
        {tx(Txt::SldTerrainFadeEndM), &terrainDistFadeEndM, 100000.0f, 4000000.0f, 25000.0f, "%.0f", 60},
        // Review 8: where the procedural fields stop (a pixel footprint): past it the plain day map.
        {tx(Txt::SldGroundPatternRangeMPx), &groundPatternRangeM, 100.0f, 3000.0f, 25.0f, "%.0f", 212},
#if SAT_TERRAIN_STREAM
        // Real elevation round the observer, fetched as it is needed (SatelliteSimTerrainStream.cpp).
        {tx(Txt::SldTerrainStream01), &terrainStream, 0.0f, 1.0f, 1.0f, "%.0f", 632},
        // Satellite pictures of the ground, the same way (SatelliteSimGroundImagery.cpp).
        {tx(Txt::SldGroundImagery01), &groundImagery, 0.0f, 1.0f, 1.0f, "%.0f", 633},
        // The real streets: the cities' lights and the roads by day (SatelliteSimStreets.cpp).
        {tx(Txt::SldGroundStreets01), &groundStreets, 0.0f, 1.0f, 1.0f, "%.0f", 634},
#endif
    };

    CloudSlider secSurface[] = {
        {tx(Txt::SldTerrainMaterials), &terrainMaterialStrength, 0.0f, 1.0f, 0.05f, "%.2f", 96},
        // Terrain v2 P3: close-up material textures (grass, forest floor, rock, snow, sand, dirt) within
        // a few metres per pixel. 0 = the procedural mottle alone.
        {tx(Txt::SldCloseUpTextures), &terrainTextureStrength, 0.0f, 1.0f, 0.05f, "%.2f", 57},
        {tx(Txt::SldTerrainShadows), &terrainShadowStrength, 0.0f, 1.0f, 0.05f, "%.2f", 95},
        // Terrain v2 P1 lighting: the sky dome's light on the ground (x the zenith integral's 0.4) and
        // the moonless night sky's (a fraction of the full Moon overhead) on the day albedo.
        {tx(Txt::SldTerrainSkyLight), &terrainSkyLight, 0.0f, 20.0f, 0.25f, "%.2f", 55},
        {tx(Txt::SldMoonGain), &moonGain, 0.0f, 0.2f, 0.005f, "%.3f", 24},
        {tx(Txt::SldCloudShadowRangeM), &cloudShadowRangeM, 5000.0f, 300000.0f, 5000.0f, "%.0f", 38},
        // 2026-10-25: the terrain's sun shadow from the half-res depth pass (0 = marched per pixel).
        {tx(Txt::SldTerrainShadowsAtHalfResolution0), &terrainShadowHalfRes, 0.0f, 1.0f, 1.0f, "%.0f", 341},
    };
#define CLOUD_SEC(title, arr) {title, arr, (int)(sizeof(arr) / sizeof((arr)[0]))}
    CloudSliderSection sections[] = {
        CLOUD_SEC(tx(Txt::SecRelief), secRelief),
        CLOUD_SEC(tx(Txt::SecSurfaceLighting), secSurface),
    };
#undef CLOUD_SEC
    // 2026-10-28: had no UI (terrain.solar_arrays). 2026-10-30: inside Surface & lighting, not loose between sections.
    sections[1].extra = [&]()
    {
        uiToggleRow(inp, ui, "TerrSolarParks", 0, tx(Txt::LblSolarParks), solarArraysEnabled,
                    tx(Txt::TipThePvParksAtTheReflect));
    };
    buildCloudSliderSections(inp, ui, sections, (int)(sizeof(sections) / sizeof(sections[0])), 30);
    // 2026-10-30 (issue 20261029_205641): the night lights and the sea are parts of the ground, so they fold in here.
    if (uiFold(inp, "TerrSec", 0, tx(Txt::SecNightLights)))
        buildSettingsNightLightsTab(inp, ui);
    if (uiFold(inp, "TerrSec", 1, tx(Txt::SecOcean)))
        buildSettingsOceanTab(inp, ui);
}

// ─── buildSettingsNightLightsTab ─────────────────────────────────────────────
// The lights of the night side (review 4 reorganisation): the procedural city lights, the roads, the
// city light sprites, and the city's light on clouds; the moonless night sky on the ground.
void SatelliteSim::buildSettingsNightLightsTab(const UIInput &inp, UIRenderer &ui)
{
    CloudSlider sliders[] = {
        // Procedural city lights (.plans/CITIES_PLAN.md): street grids generated where the night map
        // has lights, and the major roads. 0 = the old tiled night detail texture.
        {tx(Txt::SldCityStreetLights), &cityLightsStrength, 0.0f, 1.0f, 0.05f, "%.2f", 58},
        {tx(Txt::SldMajorRoadLights), &cityRoadsStrength, 0.0f, 2.0f, 0.05f, "%.2f", 77},
        // City lights as satellite point sprites (city_sprites.comp): twinkling, blooming points.
        {tx(Txt::SldCityLightSprites), &citySpriteGain, 0.0f, 4.0f, 0.05f, "%.2f", 200},
        // Sprites only past the range where a pixel spans this much ground: lower = nearer.
        {tx(Txt::SldCitySpritesFromMPx), &citySpriteStartFootM, 2.0f, 200.0f, 1.0f, "%.0f", 206},
        // Where the sprites carry the far lights, the share of the ground's own glitter kept under them.
        {tx(Txt::SldGroundGlitterUnderSprites), &citySpriteGround, 0.0f, 1.0f, 0.05f, "%.2f", 202},
        {tx(Txt::SldCityLightTwinkleRate), &cityTwinkleRate, 0.0f, 4.0f, 0.05f, "%.2f", 201},
        // LOD (review 13): where each layer of the procedural lights ends, as the ground a pixel spans
        // (m). Each fades in from ~0.4x its value; lower = they stop nearer the observer.
        {tx(Txt::SldLampPostsToMPx), &cityPostsFootM, 1.0f, 100.0f, 0.5f, "%.1f", 221},
        {tx(Txt::SldStreetGridToMPx), &cityGridFootM, 10.0f, 1000.0f, 5.0f, "%.0f", 222},
        {tx(Txt::SldMajorRoadsToMPx), &cityRoadsFootM, 10.0f, 2000.0f, 5.0f, "%.0f", 223},
        {tx(Txt::SldStreetLayoutToMPx), &cityLayoutFootM, 50.0f, 2000.0f, 10.0f, "%.0f", 224},
        {tx(Txt::SldStreetLightShareNear), &cityStreetShareNear, 0.0f, 1.0f, 0.01f, "%.2f", 225},
        {tx(Txt::SldStreetLightShareFar), &cityStreetShareFar, 0.0f, 1.0f, 0.01f, "%.2f", 226},
        {tx(Txt::SldCityLightOnClouds), &cloudAmbientGain, 0.0f, 20.0f, 0.05f, "%.2f", 6},
        // 0 = amber, 1 = the lamps 2040 will have. (Slot 62 was "City light blur LOD", removed 2026-10-06.)
        {tx(Txt::SldCityLampColour), &cityLampColour, 0.0f, 1.0f, 0.05f, "%.2f", 62},
        {tx(Txt::SldNightSkyLight), &terrainNightSkyLight, 0.0f, 0.5f, 0.005f, "%.3f", 56},
    };
    buildCloudSliderRows(inp, ui, sliders, (int)(sizeof(sliders) / sizeof(sliders[0])));
    uiToggleRow(inp, ui, "TerrCityDetail", 0, tx(Txt::LblFineCityLights), cityLightDetail, tx(Txt::TipFineCityLights));
}

// ─── buildSettingsBeamsTab ───────────────────────────────────────────────────
// Reflect-Orbital mirror beams (C12), split out of Terrain 2026-08-06. They had accumulated there
// for no reason beyond the ground spot landing on terrain — the sliders tune a satellite
// subsystem, not the ground, and by the time there were seven of them they were the majority of a
// tab whose name gave no hint they existed. The live beam-count readout and the pointing-ray debug
// toggle came over from Display at the same time so everything beam-related is in one place.
//
// Slider `idx` values are unchanged by the move (39/41-46) — they are global ids indexing
// hovCloudMinus/hovCloudPlus/draggingCloud/cloudBufs, not per-tab positions. See
// [[feedback_cloud_slider_arrays]]: those four arrays are sized against the id space, so moving a
// row between tabs is free but adding one is not.
void SatelliteSim::buildSettingsBeamsTab(const UIInput &inp, UIRenderer &ui)
{
    CloudSlider sliders[] = {
        {tx(Txt::SldBeamGain), &beamGain, 0.0f, 1.0f, 0.0001f, "%.3f", 39},
        // 2026-08-06 same-day follow-up: reuses slot 40, freed by C12 follow-up #34's removed
        // "Beam footprint (m)" slider (see [[feedback_cloud_slider_arrays]] — no array resize
        // needed, this is filling an already-accounted-for index). Real angular-rate cap for the
        // TargetedReflector orientation ease — see sat_orbit.comp's TargetedReflector block.
        {tx(Txt::SldMirrorMaxSlewRateDegS), &mirrorMaxRateDegPerSec, 0.001f, 3.0f, 0.01f, "%.2f", 40},
        {tx(Txt::SldBeamMaxRangeM), &beamMaxRangeM, 50000.0f, 2000000.0f, 50000.0f, "%.0f", 41},
        {tx(Txt::SldBeamSkyGlowGain), &beamSkyGlowGain, 0.0f, 0.05f, 0.001f, "%.3f", 42},
        // 2026-08-06 reversibility rework: replaces the old rate-limited "Mirror slew rate
        // (deg/s)" slider — target lock is now a fixed sim-time window instead of a persisted
        // per-satellite lock, so the tunable is a duration, not a rate. Same slot (43).
        {tx(Txt::SldTargetLockWindowS), &reflectorLockWindowS, 10.0f, 300.0f, 5.0f, "%.0f", 43},
        // S1 follow-up (RELEASE_v1_1_PLAN.md): reuses slot 44, freed by C12 follow-up #44's
        // removed "Beam extinction" slider — see that removal's comment (still accurate re: why
        // the slot was empty; this is the first thing to reuse it).
        {tx(Txt::SldMinBeamElevationDeg), &reflectorMinElevDeg, 0.0f, 60.0f, 1.0f, "%.0f", 44},
        {tx(Txt::SldBeamGlowBleedGain), &beamGlowBleedGain, 0.0f, 0.01f, 0.0001f, "%.2f", 45},
        {tx(Txt::SldBeamNearFieldFadeM), &beamNearFieldFadeM, 1000.0f, 500000.0f, 1000.0f, "%.0f", 46},
        // 2026-08-09: new slot (83) — see [[feedback_cloud_slider_arrays]], hovCloudMinus/Plus/
        // draggingCloud/cloudBufs all resized to 84 for this one. 2026-08-12: the member's meaning
        // changed (it is now the angular SIZE of a fixed direction bucket rather than a
        // running-average merge tolerance) but the label, slot, range and direction of effect are
        // all unchanged, so nothing here needed touching — see the member's own comment.
        {tx(Txt::SldBeamClusterDirectionThresholdDeg), &beamClusterDirThresholdDeg, 1.0f, 90.0f, 1.0f, "%.0f", 83},
        // 2026-08-12: new slots (86/87) — hovCloudMinus/Plus/draggingCloud/cloudBufs all resized
        // 86 -> 88 for these two, per [[feedback_cloud_slider_arrays]]. Cross-frame fade for the
        // cloud-light list, which only became possible once lights got stable identities; see
        // TrackedBeamLight in SatelliteSim.h.
        {tx(Txt::SldBeamLightFadeInS), &beamClusterFadeInS, 0.0f, 3.0f, 0.05f, "%.2f", 86},
        {tx(Txt::SldBeamLightFadeOutS), &beamClusterFadeOutS, 0.0f, 6.0f, 0.05f, "%.2f", 87},
        // Beams in clouds (from the Clouds tab, review 4).
        {tx(Txt::SldBeamShafts0DrawnLine), &cv2BeamShafts, 0.0f, 4.0f, 0.05f, "%.2f", 161},
        {tx(Txt::SldBeamHazeDust), &cv2BeamHaze, 0.0f, 10.0f, 0.1f, "%.1f", 162},
        {tx(Txt::SldBeamLightOnCloud), &cv2BeamLight, 0.0f, 300.0f, 1.0f, "%.0f", 17},
        {tx(Txt::SldBeamLinesPerBeam), &cv2BeamLines, 0.0f, 2.0f, 0.05f, "%.2f", 34},
    };
    buildCloudSliderRows(inp, ui, sliders, (int)(sizeof(sliders) / sizeof(sliders[0])));

    // ── Diagnostics (C12; kit readouts since 2026-10-28, so Settings search finds them) ──────────────────────────
    // Active beams / nearest: read back from reflectBeamsBuf each frame (one frame stale) — is anything being written,
    // and how far is the nearest one. Cloud lights: live tracked lights in each reserved pool against their caps
    // (pinned at the cap = entries respawning instead of matching; see TrackedBeamLight). blockOpacity: raw min / max /
    // avg across every active beam (beam_self_march.comp; max stuck at 0 under visible cloud = the march finds none).
    // Beam sound: the ambience's beam_glare / beam_site_hum drivers.
    uiSection("BeamSec", 0, tx(Txt::SecDiagnostics));
    {
        const float lw = (float)fs(12) * 13.0f;
        uiKV("BeamDiagKV", 0, tx(Txt::LblActiveBeamsNearest),
             lastNearestBeamDistM >= 0.0f ? uiKitStr(tx(Txt::FmtKm), lastActiveBeamCount, lastNearestBeamDistM / 1000.0f)
                                          : uiKitStr(tx(Txt::FmtNone), lastActiveBeamCount),
             lw);
        uiKV("BeamDiagKV", 1, tx(Txt::LblCloudLights),
             uiKitStr(tx(Txt::FmtClustersIndividual), lastClusterLightCount, kMaxClusterCloudLights, lastIndividualLightCount,
                      kMaxIndividualCloudLights),
             lw);
        uiKV("BeamDiagKV", 2, tx(Txt::LblBeamBlockopacity),
             uiKitStr(tx(Txt::FmtMinMaxAvgOccluded), dbgBeamOpacityMin, dbgBeamOpacityMax, dbgBeamOpacityAvg,
                      dbgBeamOccludedCount, dbgBeamSampleCount),
             lw);
        uiKV("BeamDiagKV", 3, tx(Txt::LblBeamSound),
             uiKitStr(tx(Txt::FmtGlareSite), ambGlareN, ambGlareSum, ambGlareCount, std::max(ambBeamSite, 0.0f)), lw);
    }
    // Each active beam's mirror's ACTUAL reflected-sunlight direction as a thin ray from the satellite (C12 follow-up
    // #12): not a knockout, so a toggle of its own (also on the Display tab).
    uiToggleRow(inp, ui, "BeamDebugRayChk", 0, tx(Txt::LblShowBeamPointingRays), showBeamDebugRays,
                tx(Txt::TipTheReflectOrbitalMirrorsBeamsAs));
}

// ─── buildSettingsAuroraTab ──────────────────────────────────────────────────
// The scattering, airglow / zodiacal light and the aurora: folds of the Sky tab since 2026-10-30 (was the Atmosphere tab).
void SatelliteSim::buildSettingsAuroraTab(const UIInput &inp, UIRenderer &ui)
{
    // The "Atmosphere" tab (was "Aurora"; review 4): the scattering, the sky march's samples, airglow and
    // zodiacal light, and the aurora.
    CloudSlider secScatter[] = {
        {tx(Txt::SldRayleighGain), &atmosRayleighGain, 0.0f, 3.0f, 0.05f, "%.2f", 63},
        {tx(Txt::SldMieHazeGain), &atmosMieGain, 0.0f, 3.0f, 0.05f, "%.2f", 64},
        {tx(Txt::SldSunsetColour), &sunsetColour, 0.0f, 1.0f, 0.05f, "%.2f", 640},
        {tx(Txt::SldHazeByPlace), &hazeByPlace, 0.0f, 1.0f, 0.05f, "%.2f", 642},
        {tx(Txt::SldCirrusSelfShadow), &cirrusSelfShadow, 0.0f, 1.0f, 0.05f, "%.2f", 641},
        // Orbital terminator gate — artistic suppression of scattered sunlight past the
        // terminator, inert below 40 km observer altitude. See cloud_params.glsl.
        {tx(Txt::SldTerminatorCut), &atmosTermStrength, 0.0f, 1.0f, 0.05f, "%.2f", 81},
        {tx(Txt::SldTerminatorWidth), &atmosTermWidth, 0.01f, 0.40f, 0.005f, "%.3f", 82},
        {tx(Txt::SldViewSamplesMin), &viewSamplesMin, 2.0f, 32.0f, 1.0f, "%.0f", 18},
        {tx(Txt::SldViewSamplesMax), &viewSamplesMax, 32.0f, 256.0f, 4.0f, "%.0f", 19},
        {tx(Txt::SldLightSamples), &lightSamples, 2.0f, 12.0f, 1.0f, "%.0f", 20},
    };

    CloudSlider secGlow[] = {
        {tx(Txt::SldAirglowGain), &airglowGain, 0.0f, 5.0f, 0.1f, "%.2f", 12},
        {tx(Txt::SldAirglowGreen), &airglowGreenGain, 0.0f, 3.0f, 0.1f, "%.2f", 13},
        {tx(Txt::SldAirglowRed), &airglowRedGain, 0.0f, 3.0f, 0.1f, "%.2f", 14},
        {tx(Txt::SldAirglowSodium), &airglowSodiumGain, 0.0f, 3.0f, 0.1f, "%.2f", 15},
        {tx(Txt::SldAirglowCoverage), &airglowCoverageGain, 0.0f, 1.0f, 0.05f, "%.2f", 84},
        {tx(Txt::SldAirglowPolarBoostRed), &airglowPolarGain, 0.0f, 6.0f, 0.1f, "%.2f", 85},
        {tx(Txt::SldZodiacalGain), &zodiacalGain, 0.0f, 0.1f, 0.001f, "%.3f", 88},
        {tx(Txt::SldZodiacalWidthDeg), &zodiacalWidthDeg, 5.0f, 60.0f, 1.0f, "%.0f", 89},
        // Ocean Milky Way reflection (2026-09-08). Appended at the next free index rather than
        // slotted next to the other sky-feature gains: renumbering this table means renumbering
        // hovCloudMinus/hovCloudPlus/draggingCloud/cloudBufs in lockstep, and those four have
        // drifted apart before.
        {tx(Txt::SldOceanMwRefl), &oceanMwReflGain, 0.0f, 8.0f, 0.1f, "%.2f", 90},
    };

    CloudSlider secAurora[] = {
        // 2026-10-03: activity from a deterministic space-weather history (SpaceWeather.cpp) or a fixed Kp.
        {tx(Txt::SldSpaceWeather0Manual1Auto), &auroraActivityAuto, 0.0f, 1.0f, 1.0f, "%.0f", 258},
        {tx(Txt::SldAuroraKpManual), &auroraKpManual, 0.0f, 11.0f, 0.1f, "%.1f", 25},
        {tx(Txt::SldStormFrequencyX), &auroraStormRate, 0.0f, 5.0f, 0.1f, "%.1f", 259},
        {tx(Txt::SldAuroraGain), &auroraGain, 0.0f, 0.1f, 0.001f, "%.3f", 26},
        {tx(Txt::SldCoverageFreq), &auroraCoverageFreq, 0.05f, 2.0f, 0.05f, "%.2f", 29},
        {tx(Txt::SldCoverageAzFreq), &auroraCoverageAzFreq, 0.0f, 6.0f, 0.1f, "%.1f", 30},
        {tx(Txt::SldCoverageDrift), &auroraCoverageDriftRate, 0.0f, 0.002f, 0.00002f, "%.1e", 31},
        {tx(Txt::SldFoldShimmerRate), &auroraShimmerRate, 0.0f, 0.2f, 0.002f, "%.3f", 32},
        // 2026-09-30: thin sheets over the diffuse volume (crisp folded curtains, edge-on ribbons).
        {tx(Txt::SldCurtainSheets), &auroraSheetGain, 0.0f, 4.0f, 0.05f, "%.2f", 215},
        {tx(Txt::SldSheetSpacingDeg), &auroraSheetSpacingDeg, 0.05f, 1.5f, 0.01f, "%.2f", 216},
        {tx(Txt::SldCrispSheetsShare), &auroraSheetCrisp, 0.0f, 1.0f, 0.05f, "%.2f", 217},
        {tx(Txt::SldSheetFolds), &auroraSheetFold, 0.0f, 2.0f, 0.05f, "%.2f", 218},
        // 2026-10-14: the storm look (issue 20261014_193231): few bright arc systems, red tops, magenta borders,
        // the red glow equatorward of the oval, rare blue rays.
        {tx(Txt::SldArcSystems), &auroraArcSystems, 0.0f, 1.0f, 0.05f, "%.2f", 300},
        {tx(Txt::SldStormFeaturesRedMagenta), &auroraStormFeatures, 0.0f, 2.0f, 0.05f, "%.2f", 298},
        {tx(Txt::SldStormRedGlow), &auroraStormRedGain, 0.0f, 3.0f, 0.05f, "%.2f", 301},
        {tx(Txt::SldBlueRaysChance), &auroraBlueRayChance, 0.0f, 0.05f, 0.001f, "%.3f", 299},
        // "Moon size (x real)" (slot 220) moved to the Photometry tab's EXPOSURE AND MOON section (2026-10-06).
    };
    // The Sky tab's folds (2026-10-30; this was the Atmosphere tab).
    if (uiFold(inp, "SkySec", 6, tx(Txt::SecScattering)))
    {
        buildCloudSliderRows(inp, ui, secScatter, (int)(sizeof(secScatter) / sizeof(secScatter[0])));
        // The look of the Earth from space, and the sky pass's aerial-perspective volume (both were elsewhere).
        CloudSlider skyRender[] = {
            // 2026-09-30: the look of the Earth from space, fitted to the Artemis II photographs.
            {tx(Txt::SldOrbitColourGrade), &orbitGrade, 0.0f, 1.0f, 0.05f, "%.2f", 219},
            {tx(Txt::SldAerialPerspectiveVolume01), &cv2SkyAp, 0.0f, 1.0f, 1.0f, "%.0f", 337},
            {tx(Txt::SldAerialPerspectiveHorizonBandDeg), &cv2SkyApBandDeg, 0.0f, 10.0f, 0.25f, "%.2f", 338},
        };
        buildCloudSliderRows(inp, ui, skyRender, 3, false);
    }
    if (uiFold(inp, "SkySec", 7, tx(Txt::SecAirglowZodiacalLight)))
        buildCloudSliderRows(inp, ui, secGlow, (int)(sizeof(secGlow) / sizeof(secGlow[0])));
    if (uiFold(inp, "SkySec", 8, tx(Txt::SecAurora)))
    {
    // The aurora's activity right now (SpaceWeather.cpp, this frame's), above the sliders.
    {
        const SpaceWeather &w = spaceWeather_;
        const float lw = (float)fs(11) * 11.0f;
        static const char *kG[6] = {"quiet", tx(Txt::OptG1MinorStorm), tx(Txt::OptG2ModerateStorm), tx(Txt::OptG3StrongStorm),
                                    tx(Txt::OptG4SevereStorm), tx(Txt::OptG5ExtremeStorm)};
        const int g = geomagStormScale(w.kp);
        uiSection("AuroraNowSec", 0, tx(Txt::SecAuroraNow));
        uiKV("AuroraNowKV", 0, tx(Txt::LblActivity),
             uiKitStr(tx(Txt::FmtKp), w.kp, g > 0 ? kG[g] : (w.kp >= 4.0 ? "active" : "quiet"),
                      auroraActivityAuto >= 0.5f ? "" : "  (manual)"), lw);
        uiKV("AuroraNowKV", 1, tx(Txt::LblDriver),
             auroraActivityAuto < 0.5f ? tx(Txt::ValFixedKp)
             : w.cmePeakKp > 0.0 && w.cme >= w.hss && w.cme >= w.kpQuiet
                 ? uiKitStr(tx(Txt::FmtCmeStormHSinceItArrived), w.cmeHoursSince)
             : w.hss > w.kpQuiet ? tx(Txt::ValHighSpeedSolarWindStream)
                                 : uiKitStr(tx(Txt::FmtBackgroundSolarCycle), w.cycle * 100.0), lw);
        uiKV("AuroraNowKV", 2, tx(Txt::LblSubstorm),
             w.subMinutes >= 0.0 && w.subI > 0.05
                 ? uiKitStr(tx(Txt::FmtMinNearHMlt), w.subMinutes < 30.0 ? "expansion" : "recovery", w.subMinutes,
                            24.0 + w.subMltRad * 12.0 / 3.14159265)
                 : "none", lw);
        const AuroraOvalBounds b = auroraOvalBounds(w.kp);
        uiKV("AuroraNowKV", 3, tx(Txt::LblOvalAtMidnight),
             uiKitStr(tx(Txt::FmtDegMagneticLatitude), 90.0 - b.eqMid, 90.0 - b.polMid), lw);
    }
    buildCloudSliderRows(inp, ui, secAurora, (int)(sizeof(secAurora) / sizeof(secAurora[0])));
    }
}

// ─── buildSettingsAttributionsTab ───────────────────────────────────────────
// Mirrors THIRD_PARTY_NOTICES.txt (which carries the full license texts): keep the two in step when an
// asset or library is added. Every line is a string literal, so Clay's stored pointers stay valid.
void SatelliteSim::buildSettingsAttributionsTab(const UIInput &inp, UIRenderer &ui)
{
    (void)inp;
    (void)ui;
    auto lit = [](const char *s) { return Clay_String{false, (int32_t)strlen(s), s}; };
    auto divider = [](int i) {
        CLAY(CLAY_IDI("AttrDiv", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)},
                                                 .padding = {0, 0, 2, 2}},
                                      .backgroundColor = Pal::divider}) {}
    };
    // One credit: a title, up to two dim lines and a hint line (source / license).
    auto entry = [&](int i, const char *title, const char *line1, const char *line2, const char *hint) {
        CLAY(CLAY_IDI("Attr", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                              .padding = {6, 6, 5, 5},
                                              .childGap = 4,
                                              .layoutDirection = CLAY_TOP_TO_BOTTOM}})
        {
            CLAY_TEXT(lit(title), CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12)}));
            if (line1)
                CLAY_TEXT(lit(line1), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
            if (line2)
                CLAY_TEXT(lit(line2), CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
            if (hint)
                CLAY_TEXT(lit(hint), CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(11)}));
        }
        divider(i);
    };

    CLAY(CLAY_ID("AttrAbout"), {.layout = {
                                    .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                    .padding = {6, 6, 5, 5},
                                    .childGap = 4,
                                    .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        CLAY_TEXT(txc(Txt::NoteSatLightSim2),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12)}));
        static char aboutBuf[64];
        if (!aboutBuf[0])
            snprintf(aboutBuf, sizeof(aboutBuf), tx(Txt::FmtVBuilt), APP_VERSION, APP_GIT_COMMIT, APP_BUILD_DATE);
        Clay_String aboutStr{false, (int32_t)strlen(aboutBuf), aboutBuf};
        CLAY_TEXT(aboutStr, CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
        CLAY_TEXT(txc(Txt::NoteConstellationParametersAreDrawnFromPubli),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(11)}));
        CLAY_TEXT(txc(Txt::NoteThisSimulatorUsesAiGeneratedCode),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(11)}));
    }
    divider(100);

    int i = 0;
    entry(i++, "Satellite constellation data", "Jonathan McDowell", nullptr,
          "planet4589.org/space/con/conlist.html");
    entry(i++, "Earth day, night, cloud, water-mask and elevation maps", "Solar System Scope",
          "(the light-pollution sources are derived from the night map)",
          "solarsystemscope.com/textures (CC BY 4.0)");
    entry(i++, "Milky Way skybox", "\"The Milky Way panorama\" (eso0932a) - ESO/S. Brunier", nullptr,
          "European Southern Observatory - eso.org (CC BY 4.0)");
    entry(i++, "Moon albedo and elevation maps",
          "NASA SVS CGI Moon Kit: LRO Camera WAC colour mosaic, LOLA elevation", nullptr,
          "svs.gsfc.nasa.gov/4720 (NASA, public domain)");
    entry(i++, "Mars, Jupiter and Saturn surface maps (resolved planets)", "Solar System Scope (based on NASA imagery)", nullptr,
          "solarsystemscope.com/textures (CC BY 4.0)");
    entry(i++, "Full moon texture (Potato preset)", "papereater", nullptr, nullptr);
    entry(i++, "City lights detail textures",
          "From KSP mod RSSVE, NASA Visible Earth imagery, edited by Theysen", nullptr,
          "CC BY-NC-SA 4.0 - Sat Light Sim is distributed as free software");
    entry(i++, "Cloud morphology textures",
          "MODIS imagery from NASA's Global Imagery Browse Services (GIBS),",
          "part of NASA's Earth Science Data and Information System (ESDIS)", "NASA open data");
    entry(i++, "Terrain material textures",
          "ambientCG: Grass004, Ground037, Rock051, Snow010A, Ground054, Ground109", nullptr,
          "ambientcg.com (CC0 1.0)");
    entry(i++, "Major roads, shorelines and launch-site coasts", "Natural Earth 1:10m: Roads; Land and Lakes", nullptr,
          "naturalearthdata.com (public domain)");
#if SAT_TERRAIN_STREAM
    entry(i++, "Streamed elevation: Terrain Tiles (Mapzen / Tilezen Joerd) on the Registry of Open Data on AWS",
          "SRTM, GMTED2010 and 3DEP (USGS), ETOPO1 (NOAA), EU-DEM (Copernicus), ArcticDEM (NSF), CDEM (Canada),",
          "LINZ (New Zealand), data.gov.uk, data.gv.at, Kartverket (Norway), INEGI (Mexico), Geoscience Australia",
          "github.com/tilezen/joerd/blob/master/docs/attribution.md");
    entry(i++, "Streamed ground colour: EOxCloudless by EOX IT Services GmbH", "Contains modified Copernicus Sentinel data 2016",
          "Changed: brightness and tint fitted to the day map", "cloudless.eox.at (CC BY 4.0)");
    entry(i++, "Streets, streamed: OpenFreeMap (c) OpenMapTiles", "Data from OpenStreetMap, (c) OpenStreetMap contributors",
          "openstreetmap.org/copyright (ODbL 1.0)", "openfreemap.org, openmaptiles.org");
#endif
    entry(i++, "Music", "papereater", nullptr, nullptr);
    entry(i++, "Ambient sound recordings",
          "freesound.org: sengjinn, Mrthenoronha, priesjensen, SamsterBirdies, felix.blume,",
          "jmbphilmes, janbezouska, Noted451, Soojay",
          "CC0 1.0 - per-recording credits in assets/sound/ambience/CREDITS.txt");
    entry(i++, "Noise texture", "Default RGBA noise texture, shadertoy.com", nullptr, nullptr);
    entry(i++, "Lens flare shader (modified)", "\"Lens Flare Example\" by peterekepeter", nullptr,
          "shadertoy.com/view/4sX3Rs");
    entry(i++, "Ocean shader (heavy inspiration, modified)",
          "\"Seascape\" by Alexander Alekseev aka TDM - 2014", nullptr,
          "shadertoy.com/view/Ms2SD1 (CC BY-NC-SA 3.0)");
    entry(i++, "Star catalogue", "HYG database v4.1, Astronomy Nexus (Hipparcos, Yale BSC, Gliese; IAU names)",
          "Fallback: Yale Bright Star Catalogue (Hoffleit & Warren 1991, CDS V/50)",
          "github.com/astronexus/HYG-Database (CC BY-SA 4.0)");
    entry(i++, "Icons", "HackerNoon's Pixel Icon Library", nullptr,
          "github.com/hackernoon/pixel-icon-library (MIT)");

    CLAY(CLAY_ID("AttrLibs"), {.layout = {
                                   .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                   .padding = {6, 6, 5, 5},
                                   .childGap = 4,
                                   .layoutDirection = CLAY_TOP_TO_BOTTOM}})
    {
        CLAY_TEXT(txc(Txt::NoteSoftwareLibraries),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12)}));
        CLAY_TEXT(txc(Txt::NoteGlfwZlibGlmMitClayZlib),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
        CLAY_TEXT(txc(Txt::NoteNlohmannJsonMitFullLicenseTexts),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontSize = fs(11)}));
        CLAY_TEXT(txc(Txt::NoteNextToTheExecutable),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(11)}));
    }
}

// ─── buildViewControlsWindow ─────────────────────────────────────────────────
// Quick-reference list of simulation controls. No longer shown automatically on startup — it used
// to (gated by a since-removed showControlsOnStartup setting), but user testing found almost nobody
// closed it, so demo recordings consistently had it sitting in the top-left. Now closed by default
// every launch and only opened via the "Show window" button in Settings > Controls
// (buildSettingsControlsTab); closing it (or leaving it open) only lasts for the current run either
// way — open state itself is not persisted. Uses the same buildResizableWindow frame as the
// settings window (was a hand-rolled near-duplicate before; now one window implementation).
void SatelliteSim::buildViewControlsWindow(const UIInput &inp, UIRenderer &ui)
{
    if (viewControlsChrome.w <= 0.0f || viewControlsChrome.h <= 0.0f)
    {
        // 300 x 340, and on a short screen it stops above the bottom-left HUD panel (2026-10-21)
        viewControlsChrome.w = winDefault(300.0f, 0.4f, inp.screenW);
        viewControlsChrome.h = winDefault(340.0f, 1.0f, inp.screenH - 12.0f - 110.0f, 220.0f);
    }
    buildResizableWindow(inp, ui, viewControlsChrome, 1, tx(Txt::TtlControls), true, hovViewControlsClose,
                         12.0f, 12.0f, 260.0f, 220.0f, 600.0f, 700.0f,
                         [&]()
                         { buildViewControlsBody(inp, ui); });
}

// ─── buildViewControlsBody ──────────────────────────────────────────────────
// UC4: two clearly-separated groups. "Digital" rows are all real keybindings entries — looked up
// live, so a rebind (or a controller with a custom gpButton) is reflected immediately, including
// KB_RAISE_ELEV/KB_LOWER_ELEV (Q/E), which used to be a hardcoded, non-rebind-aware string here.
// "Analog" rows are the axes (WASD+stick move, mouse-drag+stick look, scroll zoom, trigger
// elevation) that have no keybindings entry at all — deliberately not rebindable (see
// gpElevRaise/gpElevLower's comment in SatelliteSim.h) — labeled as such instead of being mixed
// in with the rebindable list. Within each row, lastInputWasGamepad puts whichever device the
// player is actually holding first (RELEASE_v1_1_PLAN.md UC4: "show the active input device's
// column first").
void SatelliteSim::buildViewControlsBody(const UIInput &inp, UIRenderer &ui)
{
    struct DigitalRow
    {
        const char *label;
        int kbIdx;
    };
    DigitalRow digitalRows[] = {
        {keybindings[KB_ZOOM_IN].action, KB_ZOOM_IN},
        {keybindings[KB_ZOOM_OUT].action, KB_ZOOM_OUT},
        {keybindings[KB_ZOOM_RESET].action, KB_ZOOM_RESET},
        {keybindings[KB_MOVE_BOOST].action, KB_MOVE_BOOST},
        {keybindings[KB_MOVE_FINE].action, KB_MOVE_FINE},
        {keybindings[KB_RAISE_ELEV].action, KB_RAISE_ELEV},
        {keybindings[KB_LOWER_ELEV].action, KB_LOWER_ELEV},
        {keybindings[KB_RESET_ELEV].action, KB_RESET_ELEV},
        {keybindings[KB_SELECT_SAT].action, KB_SELECT_SAT},
        {keybindings[KB_CINEMATIC].action, KB_CINEMATIC},
        {keybindings[KB_PAUSE].action, KB_PAUSE},
        {keybindings[KB_SLOWER].action, KB_SLOWER},
        {keybindings[KB_FASTER].action, KB_FASTER},
        {keybindings[KB_REVERSE].action, KB_REVERSE},
        {keybindings[KB_TOGGLE_UI].action, KB_TOGGLE_UI},
        {keybindings[KB_SCREENSHOT].action, KB_SCREENSHOT},
        {keybindings[KB_SCREENSHOT_UI].action, KB_SCREENSHOT_UI},
        {keybindings[KB_PHOTO].action, KB_PHOTO},
        {keybindings[KB_VIDEO].action, KB_VIDEO},
        {keybindings[KB_VIDEO_FORCED].action, KB_VIDEO_FORCED},
        {keybindings[KB_SAVE_SNAPSHOT].action, KB_SAVE_SNAPSHOT},
        {keybindings[KB_REPORT_NEW].action, KB_REPORT_NEW},
        {keybindings[KB_MISSIONS].action, KB_MISSIONS},
        {keybindings[KB_INFO].action, KB_INFO},
        {keybindings[KB_FOLLOW_STAY].action, KB_FOLLOW_STAY},
        {keybindings[KB_TRACK].action, KB_TRACK},
        {keybindings[KB_FOLLOW_RETURN].action, KB_FOLLOW_RETURN},
        {keybindings[KB_TOGGLE_CURSOR].action, KB_TOGGLE_CURSOR},
    };
    struct AnalogRow
    {
        const char *label;
        const char *kbText;  // nullptr = no keyboard/mouse equivalent
        const char *padText; // nullptr = no gamepad equivalent
    };
    AnalogRow analogRows[] = {
        {tx(Txt::LblMove), "WASD", "L stick"},
        {tx(Txt::LblLookAround), "Right-click drag", "R stick"},
        {tx(Txt::LblZoomFov), "Scroll wheel", nullptr},
        {tx(Txt::LblRaiseLowerElevation), nullptr, "RT / LT trigger"},
        {tx(Txt::LblSelectionChooseAButton), nullptr, "D-pad Left/Right"},
        {tx(Txt::LblSelectionPressItBack), nullptr, "A / B"},
    };

    auto ctrlRow = [&](int idx, const char *label, const char *keyText)
    {
        CLAY(CLAY_IDI("CtrlRow", idx), {.layout = {
                                            .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(20)},
                                            .childGap = 6,
                                            .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            Clay_String lblStr{false, (int32_t)strlen(label), label};
            CLAY_TEXT(lblStr, CLAY_TEXT_CONFIG({.textColor = Pal::textSection, .fontSize = fs(12)}));
            CLAY(CLAY_IDI("CtrlSpacer", idx), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
            Clay_String keyStr{false, (int32_t)strlen(keyText), keyText};
            CLAY_TEXT(keyStr, CLAY_TEXT_CONFIG({.textColor = Pal::keyText, .fontSize = fs(12)}));
        }
    };

    CLAY(CLAY_ID("ViewControlsScroll"), {.layout = {
                                             .sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                             .padding = {12, 12, 8, 8},
                                             .childGap = 3,
                                             .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                         .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
    {
        static char keyBufs[KB_COUNT + 8][40];
        int idx = 0;
        for (auto &row : digitalRows)
        {
            const KeyBinding &kb = keybindings[row.kbIdx];
            const char *kbStr = keyDisplayName(kb.key);
            if (kb.gpButton >= 0)
            {
                const char *padStr = gamepadButtonDisplayName(kb.gpButton);
                if (lastInputWasGamepad)
                    snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s / %s", padStr, kbStr);
                else
                    snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s / %s", kbStr, padStr);
            }
            else
                snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s", kbStr);
            ctrlRow(idx, row.label, keyBufs[idx]);
            ++idx;
        }

        CLAY(CLAY_ID("AnalogDiv"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)},
                                               .padding = {0, 0, 4, 4}},
                                    .backgroundColor = Pal::divider}) {}
        CLAY_TEXT(txc(Txt::NoteAnalogNotRebindable),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontSize = fs(10)}));
        for (auto &row : analogRows)
        {
            if (row.kbText && row.padText)
            {
                if (lastInputWasGamepad)
                    snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s / %s", row.padText, row.kbText);
                else
                    snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s / %s", row.kbText, row.padText);
            }
            else
                snprintf(keyBufs[idx], sizeof(keyBufs[idx]), "%s", row.kbText ? row.kbText : row.padText);
            ctrlRow(idx, row.label, keyBufs[idx]);
            ++idx;
        }
    }
    ui.scrollbar(CLAY_ID("ViewControlsScroll"));
}

// ─── buildCrashRecoveryNotice ────────────────────────────────────────────────
// NEW-3: dismissible-by-timeout banner shown for a few seconds when init() detected the previous
// session's sentinel still present (see the "session.lock" comment in SatelliteSim::init/cleanup).
void SatelliteSim::buildCrashRecoveryNotice(float dt, const UIInput &inp, UIRenderer &ui)
{
    (void)inp;
    if (crashRecoveryNoticeTimer <= 0.0f)
        return;
    crashRecoveryNoticeTimer -= dt;

    CLAY(CLAY_ID("CrashNotice"), {.layout = {
                                      .sizing = {CLAY_SIZING_FIT(0, phone::active() ? inp.screenW - 24.0f : 100000.0f), CLAY_SIZING_FIT(0)},
                                      .padding = {16, 16, 10, 10},
                                      .childAlignment = {.x = CLAY_ALIGN_X_CENTER}},
                                  .backgroundColor = Pal::toastWarn,
                                  .cornerRadius = CLAY_CORNER_RADIUS(6),
                                  .floating = {.offset = {0, 16 + phoneTopInset()}, .zIndex = 25, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        std::snprintf(crashNoticeBuf, sizeof(crashNoticeBuf),
                      tx(Txt::FmtRecoveredFromAnUnexpectedExitLast), modeName(graphicsPreset));
        CLAY_TEXT((Clay_String{false, (int32_t)std::strlen(crashNoticeBuf), crashNoticeBuf}),
                  CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = fs(13)}));
    }
}

// ─── buildIntroOverlay ───────────────────────────────────────────────────────
// UC3, the opening: the current beat's caption over the player's own view. It never takes input (no capture rect,
// a passthrough band): the player looks, moves and clicks through it. Bottom-centred 90 px up, or higher when the
// corner toolbars draw (clearToolbars): far enough to clear them (uiBottomClearance).
void SatelliteSim::buildIntroOverlay(const UIInput &inp, UIRenderer &ui, bool clearToolbars)
{
    (void)ui;
    introCaptionBuilt_ = false; // (buildHints attaches its popup to the band when it is declared)
    if (!showIntro)
        return;

    // Fade the current caption in over its first 0.8s; fade everything out over the last 1.0s of
    // the whole sequence so the final line doesn't just vanish at the auto-handoff.
    float capStartT = kIntroKeyframes[introCaptionIndex].t;
    float alphaIn = glm::clamp((introElapsed - capStartT) / 0.8f, 0.0f, 1.0f);
    float tEnd = kIntroKeyframes[kIntroKeyframeCount - 1].t;
    float alphaOut = glm::clamp((tEnd - introElapsed) / 1.0f, 0.0f, 1.0f);
    uint8_t textA = (uint8_t)(255.0f * std::min(alphaIn, alphaOut));

    bool isYearBeat = (introCaptionIndex == kIntroYearIndex);
    bool isTitleBeat = (introCaptionIndex == kIntroTitleIndex);
    const Txt capId = kIntroKeyframes[introCaptionIndex].text;
    // (on a phone a sheet or a window has the caption's place: it goes on when they are put away)
    const char *text = capId == kIntroNoCaption || phoneCovered() ? nullptr : tx(capId);

    if (text && textA > 0)
    {
        const float bottomPad = clearToolbars ? std::max(90.0f, uiBottomClearance((float)inp.screenH)) : 90.0f;
        CLAY(CLAY_ID("IntroCaptionOuter"), {.layout = {
                                                .sizing = {CLAY_SIZING_FIXED((float)inp.screenW),
                                                           CLAY_SIZING_FIXED((float)inp.screenH)},
                                                .padding = {40, 40, 0, (uint16_t)bottomPad},
                                                .childAlignment = {.x = CLAY_ALIGN_X_CENTER,
                                                                   .y = CLAY_ALIGN_Y_BOTTOM},
                                                .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                            .floating = {.zIndex = 30,
                                                         .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                                         .attachTo = CLAY_ATTACH_TO_ROOT}})
        {
            // No background panel here (deliberately — a translucent rounded rectangle used to sit
            // behind this text; user testing found it read as UI clutter, especially since players
            // rarely dismissed the intro quickly, so demo footage was full of it). A dedicated
            // serif face was tried in its place (2026-09-08) but reverted the same day: the stbtt
            // baked-bitmap atlas the renderer used then had no per-size re-rasterization, and the
            // serif face's hinting produced visibly misaligned glyphs at these large caption sizes
            // (most obviously "2036"'s 3/6) once scaled up from the bake. The atlas is an SDF since
            // 2026-10-21 (crisp edges at caption sizes), so a second face could be tried again;
            // the regular UI font is still the only font.
            // The caption band (2026-11-16): a stable id for layout checks (ui_lowres.py, `ui dump` lists it as a
            // "box": it draws nothing) and a width cap, so a long line wraps by words inside a small window instead
            // of running to its edges. The title stays one line (WRAP_NONE below).
            const float capMaxW = std::min((float)inp.screenW - 24.0f, (float)fs(19) * 40.0f);
            introCaptionBuilt_ = true;
            CLAY(CLAY_ID("CineCaption"), {.layout = {
                                                    .sizing = {CLAY_SIZING_FIT(0, capMaxW), CLAY_SIZING_FIT(0)},
                                                    .padding = {24, 24, 16, 16},
                                                    .childGap = 4,
                                                    .childAlignment = {.x = CLAY_ALIGN_X_CENTER},
                                                    .layoutDirection = CLAY_TOP_TO_BOTTOM}})
            {
                if (isYearBeat)
                {
                    CLAY_TEXT(txc(Txt::NoteIntroYear),
                              CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, (float)textA}, .fontSize = fs(48)}));
                }
                else if (isTitleBeat)
                {
                    // One line (it wrapped to "SAT LIGHT / SIM": the panel's FIT width measured short at this size).
                    CLAY_TEXT(txc(Txt::NoteSatLightSim),
                              CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, (float)textA}, .fontSize = fs(34),
                                                .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }
                else
                {
                    Clay_String txtStr{false, (int32_t)strlen(text), text};
                    CLAY_TEXT(txtStr, CLAY_TEXT_CONFIG({.textColor = {255, 255, 255, (float)textA}, .fontSize = fs(19)}));
                }
            }
        }
    }
}

// ─── buildGraphicsAutoNotice ─────────────────────────────────────────────────
// UC1 mechanism 3: dismissible-by-timeout banner shown once, right after the intro cinematic
// finishes, telling the user what preset the UC1 benchmark chose. Same pattern as
// buildCrashRecoveryNotice, kept as its own timer/text pair since the two notices are triggered
// by unrelated events and can in principle both be live (though crashRecoveryMode suppresses the
// benchmark that feeds this one — see finishIntro()).
// (2026-11-18) Also the light-preset notice (finishIntro): a paragraph, so the band is capped in width and wraps.
void SatelliteSim::buildGraphicsAutoNotice(float dt, const UIInput &inp, UIRenderer &ui)
{
    (void)ui;
    if (graphicsAutoNoticeTimer <= 0.0f)
        return;
    graphicsAutoNoticeTimer -= dt;

    Clay_String msgStr{false, (int32_t)strlen(graphicsAutoNoticeText), graphicsAutoNoticeText};
    const float maxW = std::max(120.0f, std::min((float)inp.screenW - 32.0f, (float)fs(13) * 46.0f));
    // Below whatever already sits at the top across its width (the selection's out-of-view chip, follow mode's bar,
    // "Go to ... again", the cinematic bar: declared earlier this frame, last frame's boxes), 16 px down otherwise.
    float w = maxW;
    {
        const Clay_ElementData me = Clay_GetElementData(CLAY_ID("GraphicsAutoNotice"));
        if (me.found && me.boundingBox.width > 0.0f)
            w = std::min(maxW, me.boundingBox.width);
    }
    const float x0 = ((float)inp.screenW - w) * 0.5f, x1 = x0 + w;
    float top = 16.0f + phoneTopInset();
    for (const Clay_ElementId id : {CLAY_ID("PhChip"), CLAY_ID("SelSatChip"), CLAY_ID("FollowHud"), CLAY_ID("FollowAgainBtn"), CLAY_ID("CineHud")})
    {
        Clay_BoundingBox bb{};
        if (UIRenderer::declaredThisFrame(id, &bb) && bb.y < (float)inp.screenH * 0.3f && bb.x < x1 && bb.x + bb.width > x0)
            top = std::max(top, bb.y + bb.height + 8.0f);
    }
    CLAY(CLAY_ID("GraphicsAutoNotice"), {.layout = {
                                             .sizing = {CLAY_SIZING_FIT(0, maxW), CLAY_SIZING_FIT(0)},
                                             .padding = {16, 16, 10, 10},
                                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER}},
                                         .backgroundColor = Pal::toastInfo,
                                         .cornerRadius = CLAY_CORNER_RADIUS(6),
                                         .floating = {.offset = {0, top}, .zIndex = 25, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        CLAY_TEXT(msgStr, CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = fs(13)}));
    }
}

// ─── buildCinematicWindow (review 17; redesigned 2026-10-03) ─────────────────
// The camera-path editor: shots of keyframes (Cinematic.h), played in real time or exported frame by frame
// (preview: as rendered in motion; HQ: each frame a settled HQ photo). The harness's `path` / `cine` commands
// edit the same shot (docs/HARNESS.md "Cinematics").
//
// Top to bottom: the cinematic (name, Save, New, the saved files), the shots (one tab each), the current shot's
// timeline (click or drag to scrub, drag a key to retime it) and keys (each key's time can be typed), the shot's
// options, playback, and export (with the HQ export's expected duration — it can be tens of minutes).
void SatelliteSim::buildCinematicWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!cineChrome.open)
        return;
    if (cineChrome.w <= 0.0f)
    {
        cineChrome.w = winDefault(560.0f, 0.45f, inp.screenW, 420.0f); // (2026-10-21: <= 45% of a small screen)
        // Clear of the time bar at the bottom (a taller window ran under it).
        const float top = cineChrome.y > 0.0f ? cineChrome.y : 140.0f;
        cineChrome.h = std::max(380.0f, std::min(760.0f, inp.screenH - top - 80.0f));
    }
    cineKeys(); // a shot exists from here on
    auto text = [&](const char *str, Clay_Color c, float size)
    {
        Clay_String cs{false, (int32_t)strlen(str), str};
        CLAY_TEXT(cs, CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    };
    auto wrapText = [&](const char *str, Clay_Color c, float size)
    {
        Clay_String cs{false, (int32_t)strlen(str), str};
        CLAY_TEXT(cs, CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size)}));
    };
    auto btnH = [&](Clay_ElementId id, const char *label, bool &hov, const char *tip, bool on = false, bool enabled = true)
    {
        bool clicked = false;
        const Clay_Color bg = !enabled ? Pal::btnDisabled
                                       : on ? (hov ? Pal::btnAccentHv : Pal::btnAccent) : (hov ? Pal::btnHover : Pal::btnIdle);
        CLAY(id, {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED((float)fs(20))},
                             .padding = {8, 8, 0, 0},
                             .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                  .backgroundColor = bg,
                  .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            bool n = Clay_Hovered();
            if (enabled)
            {
                sndRollover(n, hov);
                sndClick(n, inp.lmbPressed);
            }
            hov = n;
            clicked = enabled && n && inp.lmbPressed;
            if (tip)
                ui.tooltip(inp, n, tip, fs(11));
            text(label, enabled ? Pal::btnLabel : Pal::textHint, 11);
        }
        return clicked;
    };
    auto btn = [&](int id, const char *label, const char *tip, bool on = false, bool enabled = true)
    {
        return btnH(CLAY_IDI("CineBtn", id), label, hovCineBtn[id], tip, on, enabled);
    };
    auto row = [&](int id, const std::function<void()> &f)
    {
        CLAY(CLAY_IDI("CineRow", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                  .childGap = 4,
                                                  .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                  .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            f();
        }
    };
    auto spacer = [&](int id)
    {
        CLAY(CLAY_IDI("CineSpacer", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
    };
    auto section = [&](int id, const char *title)
    {
        CLAY(CLAY_IDI("CineSection", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                      .padding = {0, 0, 6, 1}}})
        {
            text(title, Pal::textSection, 11);
        }
        CLAY(CLAY_IDI("CineSectionLine", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}},
                                               .backgroundColor = Pal::divider}) {}
    };
    // A slider hit-tested on its own track's laid-out box (last frame's layout); its value can be typed.
    static char sliderLab[8][64];
    auto slider = [&](int id, const char *label, float &v, float vmin, float vmax, float step, const char *fmt, const char *tip = nullptr)
    {
        bool changed = false;
        const Clay_ElementId tid = CLAY_IDI("CineSliderTrack", id);
        const Clay_ElementData td = Clay_GetElementData(tid);
        if (td.found)
        {
            const Clay_BoundingBox bb = td.boundingBox;
            const bool over = inp.mouseX >= bb.x && inp.mouseX <= bb.x + bb.width && inp.mouseY >= bb.y - 3 &&
                              inp.mouseY <= bb.y + bb.height + 3;
            if (inp.lmbPressed && over)
                cineDragSlider_ = id;
            if (cineDragSlider_ == id && inp.lmbDown && bb.width > 1.0f)
            {
                float nv = vmin + std::clamp((inp.mouseX - bb.x) / bb.width, 0.0f, 1.0f) * (vmax - vmin);
                if (step > 0.0f)
                    nv = std::round(nv / step) * step;
                nv = std::clamp(nv, vmin, vmax);
                changed = nv != v;
                v = nv;
            }
        }
        if (!inp.lmbDown && cineDragSlider_ == id)
            cineDragSlider_ = -1;
        snprintf(sliderLab[id], sizeof(sliderLab[id]), "%s", label);
        CLAY(CLAY_IDI("CineSliderRow", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                        .childGap = 6,
                                                        .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                        .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_IDI("CineSliderLab", id), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(140)), CLAY_SIZING_FIT(0)}}})
            {
                const bool h = Clay_Hovered();
                if (tip)
                    ui.tooltip(inp, h, tip, fs(11));
                text(sliderLab[id], Pal::textDim, 11);
            }
            CLAY(tid, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED((float)fs(10))}},
                       .backgroundColor = Pal::trackBg,
                       .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const float f = vmax > vmin ? std::clamp((v - vmin) / (vmax - vmin), 0.0f, 1.0f) : 0.0f;
                CLAY(CLAY_IDI("CineSliderFill", id), {.layout = {.sizing = {CLAY_SIZING_PERCENT(f), CLAY_SIZING_GROW(0)}},
                                                      .backgroundColor = Pal::btnAccent,
                                                      .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
            }
            if (numberField(inp, ui, CLAY_IDI("CineSliderVal", id), v, vmin, vmax, fmt, (float)fs(56), 11, Pal::textPrimary))
                changed = true;
        }
        return changed;
    };

    static char titleBuf[96];
    snprintf(titleBuf, sizeof(titleBuf), tx(Txt::FmtCinematics), cine_.name.c_str());
    buildResizableWindow(
        inp, ui, cineChrome, 5, titleBuf, true, hovCineClose, 12.0f, 140.0f, 420.0f, 380.0f, 1200.0f, 1400.0f,
        [&]()
        {
            CLAY(CLAY_ID("CineBody"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                  .padding = {12, 12, 8, 10},
                                                  .childGap = 6,
                                                  .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                       .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
            {
                // ── The cinematic ───────────────────────────────────────────────────────────────────
                row(10, [&]()
                    {
                    text(tx(Txt::NoteName), Pal::textDim, 11);
                    std::string nm = cine_.name;
                    if (textField(inp, ui, CLAY_ID("CineNameField"), nm, (float)fs(210), 12,
                                  "Cinematic filename (saved as <name>.json; renaming saves a copy)"))
                        cine_.name = nm.empty() ? "untitled" : nm;
                    if (btn(14, "Save", "Save to user_data/cinematics/<name>.json"))
                    {
                        std::string err;
                        if (!cineSave("", err))
                            cineStatus_ = err;
                    }
                    if (btn(13, "New", "Create a new empty cinematic (save current changes first)"))
                    {
                        cineStop("New");
                        cine_ = Cinematic{};
                        char nm2[48];
                        const time_t now = time(nullptr);
                        struct tm lt;
#ifdef _WIN32
                        localtime_s(&lt, &now);
#else
                        localtime_r(&now, &lt);
#endif
                        strftime(nm2, sizeof(nm2), "cine_%Y%m%d_%H%M%S", &lt);
                        cine_.name = nm2;
                        cineShot_ = 0;
                        cineScrub_ = 0.0f;
                        cineFile_.clear();
                        cineKeys();
                    } });
                {
                    const std::string savedAs = cineFile_.empty() ? std::string("not saved yet")
                                                                  : tx(Txt::ValFile) + std::filesystem::path(cineFile_).filename().string();
                    snprintf(cineInfoBuf_, sizeof(cineInfoBuf_), tx(Txt::FmtShotS), savedAs.c_str(),
                             (int)cine_.shots.size(), cine_.shots.size() == 1 ? "" : "s", cine_.duration());
                    text(cineInfoBuf_, Pal::textDim, 11);
                }
                if (!cineStatus_.empty())
                    wrapText(cineStatus_.c_str(), {230, 190, 120, 255}, 11);

                // ── Shots: one tab each ─────────────────────────────────────────────────────────────
                section(0, "SHOTS");
                row(0, [&]()
                    {
                    static char tabLab[16][40];
                    for (int i = 0; i < (int)cine_.shots.size() && i < 16; ++i)
                    {
                        snprintf(tabLab[i], sizeof(tabLab[i]), "%d  %.20s", i + 1, cine_.shots[i].name.c_str());
                        if (btnH(CLAY_IDI("CineShotTab", i), tabLab[i], hovCineShotTab[i], nullptr, i == cineShot_) && i != cineShot_)
                        {
                            cineShot_ = i;
                            cineScrub_ = 0.0f;
                        }
                    }
                    if (btn(2, "+", "Insert a new shot after this one at the current view"))
                    {
                        CineShot ns;
                        ns.name = tx(Txt::ValShot) + std::to_string(cine_.shots.size() + 1);
                        ns.keys.push_back(cineCurrentPose());
                        ns.keys.back().t = 0.0;
                        ns.simStartValid = true;
                        ns.simStart = ns.keys.back().simT;
                        if (followActive)
                            ns.followSat = followSatIndex; // the view is a follow view: ride with that satellite
                        cine_.shots.insert(cine_.shots.begin() + cineShot_ + 1, ns);
                        ++cineShot_;
                        cineScrub_ = 0.0f;
                    } });
                row(5, [&]()
                    {
                    text(tx(Txt::NoteShotName), Pal::textDim, 11);
                    std::string sn = cine_.shots[cineShot_].name;
                    if (textField(inp, ui, CLAY_ID("CineShotNameField"), sn, (float)fs(150), 12, "Shot name"))
                        cine_.shots[cineShot_].name = sn;
                    spacer(0);
                    if (btn(17, "Duplicate", "Duplicate this shot (keyframes, look, follow settings)"))
                    {
                        CineShot cp = cine_.shots[cineShot_];
                        cp.name += " copy";
                        cine_.shots.insert(cine_.shots.begin() + cineShot_ + 1, cp);
                        ++cineShot_;
                    }
                    else if (btn(3, "Delete shot", "Delete this shot", false, cine_.shots.size() > 1))
                    {
                        cine_.shots.erase(cine_.shots.begin() + cineShot_);
                        cineShot_ = std::max(0, cineShot_ - 1);
                        cineScrub_ = 0.0f;
                    } });
                // Taken after every edit of the shot list above (an insert may move the shots).
                std::vector<CineKey> &K = cineKeys();
                CineShot &S = cine_.shots[cineShot_];
                static std::string why; // tooltips keep the pointer until the frame is drawn

                // ── This shot: options ─────────────────────────────────────────────────────────────
                row(6, [&]()
                    {
                    if (btn(4, S.settings.is_null() ? "Store look" : "Look stored",
                            S.settings.is_null() ? "Save current clouds, lighting, constellations, and render settings to this shot"
                                                 : "Shot applies saved look settings on cut. Click to clear",
                            !S.settings.is_null()))
                    {
                        S.settings = S.settings.is_null() ? cineLookSettings() : nlohmann::json();
                        S.hasDrift = !S.settings.is_null();
                        S.driftOffset = cloudDriftPhaseOffset;
                        S.driftRate = cloudDriftRate;
                    }
                    // Follow: the shot rides with a satellite. It takes the satellite being followed (Go to), else the
                    // selected one; the keys are then the camera's offset and view in the satellite's frame.
                    const int cand = followActive ? followSatIndex : selectedSatIndex;
                    if (btn(16, S.followSat >= 0 ? "Following" : "Follow satellite",
                            S.followSat >= 0 ? "Shot follows its satellite. Click to switch to a free camera"
                                             : "Follow the active or selected satellite; keyframes store camera offset and view in its reference frame",
                            S.followSat >= 0, S.followSat >= 0 || cand >= 0))
                    {
                        if (S.followSat >= 0)
                            S.followSat = -1;
                        else
                        {
                            S.followSat = cand;
                            if (!followActive || followSatIndex != cand)
                                startFollow(cand, true);
                            if (!followActive)
                            {
                                S.followSat = -1;
                                cineStatus_ = tx(Txt::ValThatSatelliteHasNoGeometryModel);
                            }
                            else if (!K.empty())
                                cineStatus_ = tx(Txt::ValFollowOnTheKeysTakenBefore);
                        }
                    }
                    if (btn(6, "Sim time from now", "Set shot start time to current simulation time"))
                    {
                        S.simStartValid = true;
                        S.simStart = (double)simDayJ2000 * 86400.0 + simSecInDay;
                    } });
                if (S.followSat >= 0 && S.followSat < (int)satOrbits.size())
                {
                    static char followBuf[160];
                    const bool on = followActive && followSatIndex == S.followSat;
                    snprintf(followBuf, sizeof(followBuf), tx(Txt::FmtFollows), satTypes[satOrbits[S.followSat].typeIdx].name.c_str(),
                             S.followSat, on ? "" : "  -  not currently following; activate Go to before adding keyframes");
                    text(followBuf, on ? Pal::textDim : Pal::textWarn, 11);
                }
                else if (followActive)
                    text(tx(Txt::NoteYouAreFollowingASatelliteSwitch), {230, 190, 120, 255}, 11);

                // ── Timeline ───────────────────────────────────────────────────────────────────────
                section(1, "TIMELINE  (click / drag to scrub, drag a key to retime it)");
                const double t0 = K.empty() ? 0.0 : K.front().t;
                const double dur = std::max(S.duration(), 0.0);
                {
                    const Clay_ElementId tlId = CLAY_ID("CineTimeline");
                    const Clay_ElementData td = Clay_GetElementData(tlId);
                    const float tlW = td.found ? td.boundingBox.width : 300.0f;
                    const float pad = 6.0f, usable = std::max(tlW - 2.0f * pad, 10.0f);
                    auto xOf = [&](double t) { return pad + (float)(dur > 0.0 ? std::clamp((t - t0) / dur, 0.0, 1.0) : 0.0) * usable; };
                    auto tOf = [&](float x) { return t0 + std::clamp((double)(x - pad) / usable, 0.0, 1.0) * dur; };
                    if (td.found && !cineActive())
                    {
                        const Clay_BoundingBox bb = td.boundingBox;
                        const bool over = inp.mouseX >= bb.x && inp.mouseX <= bb.x + bb.width && inp.mouseY >= bb.y &&
                                          inp.mouseY <= bb.y + bb.height;
                        const float mx = inp.mouseX - bb.x;
                        if (inp.lmbPressed && over)
                        {
                            cineTimelineDrag_ = -2;
                            for (int i = 1; i < (int)K.size(); ++i) // the first key anchors the shot: not draggable
                                if (std::abs(mx - xOf(K[i].t)) <= 5.0f)
                                    cineTimelineDrag_ = i;
                        }
                        if (!inp.lmbDown)
                            cineTimelineDrag_ = -1;
                        if (cineTimelineDrag_ >= 1 && cineTimelineDrag_ < (int)K.size() && dur > 0.0)
                        {
                            const int i = cineTimelineDrag_;
                            const double lo = K[i - 1].t + 0.05, hi = i + 1 < (int)K.size() ? K[i + 1].t - 0.05 : 1e9;
                            // The last key moves the shot's end: the scale is that of the drag's start (no feedback loop).
                            const double nt = std::clamp(t0 + (double)(mx - pad) / usable * dur, lo, hi);
                            K[i].t = std::round(nt * 20.0) / 20.0;
                        }
                        else if (cineTimelineDrag_ == -2 && K.size() >= 2)
                        {
                            cineScrub_ = (float)(tOf(mx) - t0);
                            const bool one = cinePlayOneShot_;
                            cinePlayOneShot_ = true;
                            cineApplyAt(cineScrub_, true);
                            cinePlayOneShot_ = one;
                        }
                    }
                    // The bar: fixed-width gaps between markers (no floating elements, so it clips with the scroll).
                    struct Mark
                    {
                        float x;
                        int kind; // 0 = key, 1 = playhead
                        int key;
                    };
                    std::vector<Mark> marks;
                    for (int i = 0; i < (int)K.size() && i < 64; ++i)
                        marks.push_back({xOf(K[i].t), 0, i});
                    const double playT = cineActive() && cineRun_ == CineRun::Play && !cinePlayOneShot_ ? -1.0 : t0 + cineScrub_;
                    if (playT >= 0.0)
                        marks.push_back({xOf(playT), 1, -1});
                    std::sort(marks.begin(), marks.end(), [](const Mark &a, const Mark &b) { return a.x < b.x; });
                    CLAY(tlId, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED((float)fs(26))},
                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                           .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                .backgroundColor = Pal::cardBg,
                                .cornerRadius = CLAY_CORNER_RADIUS(4),
                                .border = {.color = Pal::fieldBorder, .width = CLAY_BORDER_ALL(1)}})
                    {
                        hovCineTimeline_ = Clay_Hovered();
                        float x = 0.0f;
                        int gi = 0;
                        for (const Mark &m : marks)
                        {
                            const float w = m.kind == 1 ? 2.0f : 4.0f;
                            const float left = std::max(0.0f, m.x - w * 0.5f - x);
                            CLAY(CLAY_IDI("CineTlGap", gi++), {.layout = {.sizing = {CLAY_SIZING_FIXED(left), CLAY_SIZING_FIXED(1)}}}) {}
                            const bool hot = m.kind == 0 && (cineTimelineDrag_ == m.key);
                            const Clay_Color c = m.kind == 1 ? Pal::caret
                                                 : hot      ? Pal::listenKey
                                                            : Pal::btnAccent;
                            const float mh = m.kind == 1 ? (float)fs(24) : (float)fs(14);
                            const float mr = m.kind == 1 ? 1.0f : 2.0f;
                            CLAY(CLAY_IDI("CineTlMark", gi), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIXED(mh)}},
                                                              .backgroundColor = c,
                                                              .cornerRadius = CLAY_CORNER_RADIUS(mr)}) {}
                            x += left + w;
                        }
                    }
                    static char tlBuf[96];
                    snprintf(tlBuf, sizeof(tlBuf), tx(Txt::FmtPlayheadSOfSKeys), (double)cineScrub_, dur, (int)K.size());
                    text(tlBuf, Pal::textDim, 11);
                }

                // ── Keys ───────────────────────────────────────────────────────────────────────────
                CLAY(CLAY_ID("CineKeys"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                      .padding = {4, 4, 4, 4},
                                                      .childGap = 3,
                                                      .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                           .backgroundColor = Pal::cardBg,
                                           .cornerRadius = CLAY_CORNER_RADIUS(4)})
                {
                    if (K.empty())
                        text(tx(Txt::NoteNoKeysFrameAViewAnd), Pal::textDim, 11);
                    int del = -1;
                    const bool mismatch = cineKeyFollowMismatch(why);
                    for (int i = 0; i < (int)K.size() && i < 24; ++i)
                    {
                        const CineKey k = K[i];
                        if (S.followSat >= 0) // a follow shot's keys are offsets from the satellite (m)
                            snprintf(cineKeyBuf_[i], sizeof(cineKeyBuf_[i]), "%s %.0f, %.0f, %.0f m  %s  fov %.0f",
                                     k.hasOffset ? "offset" : "NO OFFSET (Set)", k.ox, k.oy, k.oz, k.hasView ? "framed" : "aimed", k.fov);
                        else
                            snprintf(cineKeyBuf_[i], sizeof(cineKeyBuf_[i]), "%.2f, %.2f  %.1f km  az %.0f el %.0f  fov %.0f",
                                     k.lat, k.lon, k.alt / 1000.0, k.az, k.el, k.fov);
                        const bool atHead = std::abs((k.t - t0) - cineScrub_) < 0.03;
                        CLAY(CLAY_IDI("CineKeyRow", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                    .padding = {2, 2, 1, 1},
                                                                    .childGap = 4,
                                                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                                         .backgroundColor = atHead ? Pal::rowEnabled : Clay_Color{0, 0, 0, 0},
                                                         .cornerRadius = CLAY_CORNER_RADIUS(3)})
                        {
                            static char idxBuf[24][8];
                            snprintf(idxBuf[i], sizeof(idxBuf[i]), "%2d", i + 1);
                            text(idxBuf[i], Pal::textDim, 11);
                            // Its time, typed: moves this key and every later one by the same amount (the later
                            // segments keep their lengths). The first key anchors the shot and stays put.
                            double kt = k.t - t0;
                            if (i > 0 && numberFieldD(inp, ui, CLAY_IDI("CineKeyT", i), kt, K[i - 1].t - t0 + 0.05, 1e6, "%.2f s",
                                                      (float)fs(58), 11, Pal::textPrimary))
                            {
                                const double d = (kt + t0) - K[i].t;
                                for (int j = i; j < (int)K.size(); ++j)
                                    K[j].t += d;
                            }
                            else if (i == 0)
                            {
                                CLAY(CLAY_IDI("CineKeyT0", i), {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(58)), CLAY_SIZING_FIT(0)},
                                                                           .childAlignment = {.x = CLAY_ALIGN_X_CENTER}}})
                                {
                                    text("0.00 s", Pal::textDim, 11);
                                }
                            }
                            CLAY(CLAY_IDI("CineKeyText", i), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}},
                                                              .clip = {.horizontal = true}})
                            {
                                Clay_String cs{false, (int32_t)strlen(cineKeyBuf_[i]), cineKeyBuf_[i]};
                                CLAY_TEXT(cs, CLAY_TEXT_CONFIG({.textColor = (S.followSat >= 0 && !k.hasOffset) ? Pal::textWarn : Pal::textPrimary,
                                                                .fontSize = fs(11), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                            }
                            if (btnH(CLAY_IDI("CineKeyGo", i), "Go", hovCineKey[i][0], "Jump to this keyframe's view", false, !cineActive()))
                            {
                                const bool one = cinePlayOneShot_;
                                cinePlayOneShot_ = true;
                                cineScrub_ = (float)(k.t - t0);
                                cineApplyAt(cineScrub_, true);
                                cinePlayOneShot_ = one;
                            }
                            if (btnH(CLAY_IDI("CineKeySet", i), "Set", hovCineKey[i][1],
                                     mismatch ? why.c_str() : "Update this keyframe with the current view (keeps timestamp)", false, !mismatch && !cineActive()))
                            {
                                CineKey n = cineCurrentPose();
                                n.t = k.t;
                                n.hasSim = k.hasSim;
                                if (k.hasSim)
                                    n.simT = k.simT;
                                K[i] = n;
                            }
                            if (btnH(CLAY_IDI("CineKeyDel", i), "x", hovCineKey[i][4], "Delete keyframe", false, !cineActive()))
                                del = i;
                        }
                    }
                    if ((int)K.size() > 24)
                        text(tx(Txt::NoteMoreKeysThanShownTheList), Pal::textDim, 11);
                    if (del >= 0)
                        K.erase(K.begin() + del);
                }
                row(1, [&]()
                    {
                    const bool mismatch = cineKeyFollowMismatch(why);
                    if (btn(5, "+ Key at view", mismatch ? why.c_str() : "Append current view as a new keyframe after the specified gap",
                            false, !mismatch && !cineActive()))
                    {
                        CineKey n = cineCurrentPose();
                        n.t = K.empty() ? 0.0 : K.back().t + std::max(0.05, (double)cineKeyGap_);
                        if (K.empty())
                        {
                            S.simStartValid = true;   // the first key fixes the shot's sim time
                            S.simStart = n.simT;
                        }
                        K.push_back(n);
                        cineScrub_ = (float)(n.t - K.front().t);
                    }
                    text("after", Pal::textDim, 11);
                    numberField(inp, ui, CLAY_ID("CineKeyGap"), cineKeyGap_, 0.05f, 600.0f, "%.1f s", (float)fs(52), 11, Pal::textPrimary); });

                cineSimRateUi_ = (float)S.simRate;
                if (slider(0, "Sim time rate (x)", cineSimRateUi_, 0.0f, 600.0f, 1.0f, "%.0f",
                           "Simulation time rate during this shot (overridden by keyframe timestamps)"))
                    S.simRate = cineSimRateUi_;
                cineEaseUi_ = (float)S.ease;
                if (slider(5, "Ease in / out", cineEaseUi_, 0.0f, 1.0f, 0.05f, "%.2f", "Easing factor (0 = constant speed, 1 = smooth ease in/out)"))
                    S.ease = cineEaseUi_;

                // ── Playback ───────────────────────────────────────────────────────────────────────
                section(2, "PLAYBACK  (Esc stops)");
                row(2, [&]()
                    {
                    if (btn(8, "Play shot", "Play this shot", cineRun_ == CineRun::Play && cinePlayOneShot_))
                        cineStart(CineRun::Play, true);
                    if (btn(7, "Play all", "Play all shots in sequence", cineRun_ == CineRun::Play && !cinePlayOneShot_))
                        cineStart(CineRun::Play, false);
                    if (btn(9, "Stop", "Stop playback or export", false, cineActive()))
                        cineStop("Stopped");
                    if (btn(10, cineLoop_ ? "Loop on" : "Loop off", "Loop playback", cineLoop_))
                        cineLoop_ = !cineLoop_; });

                // ── Export ─────────────────────────────────────────────────────────────────────────
                section(3, "EXPORT  (frames to screenshots/cinematics/)");
                slider(2, "Frames per second", cineExportFps_, 12.0f, 60.0f, 6.0f, "%.0f");
                slider(3, "HQ resolution (x window)", photoScaleSetting, 1.0f, 4.0f, 1.0f, "%.0f",
                       "HQ resolution multiplier relative to window size (2 = 4x pixels)");
                slider(4, "HQ settle frames", photoSettleFrames, 4.0f, 240.0f, 4.0f, "%.0f",
                       "Accumulation frames rendered per pose for cloud and TAA convergence");
                slider(6, "Motion blur (subframes)", cineBlurSubs_, 1.0f, 16.0f, 1.0f, "%.0f");
                {
                    static char estBuf[200];
                    const double est = cineEstimateHqS();
                    const double frames = std::floor(cine_.duration() * std::clamp((double)cineExportFps_, 1.0, 240.0) + 1e-6) + 1.0;
                    const double s = std::clamp(std::round((double)photoScaleSetting), 1.0, 4.0);
                    snprintf(estBuf, sizeof(estBuf), tx(Txt::FmtHqFramesAtXAboutEstimated),
                             frames, s * inp.screenW, s * inp.screenH, est >= 120.0 ? est / 60.0 : est,
                             est >= 120.0 ? "min" : "s");
                    wrapText(estBuf, est > 600.0 ? Pal::textWarn : Pal::textDim, 11);
                }
                row(3, [&]()
                    {
                    if (btn(11, "Export preview", "Export real-time preview frames at the selected FPS (fast)",
                            cineRun_ == CineRun::ExportPreview && !cineVideoExport_, !cineActive()))
                    {
                        cineVideoExport_ = false;
                        cineStart(CineRun::ExportPreview, false);
                    }
                    if (btn(13, "Export video", "Export preview as an H.264 .mp4 video (no motion blur)",
                            cineRun_ == CineRun::ExportPreview && cineVideoExport_, !cineActive() && !video_.busy()))
                    {
                        cineVideoExport_ = true;
                        cineStart(CineRun::ExportPreview, false);
                    }
                    if (btn(12, "Export HQ", "Export each frame as a settled HQ render (slow; see estimate above). Press Esc to cancel",
                            cineRun_ == CineRun::ExportHQ, !cineActive()))
                        cineStart(CineRun::ExportHQ, false); });

                // ── Saved cinematics ───────────────────────────────────────────────────────────────
                section(4, "SAVED  (user data/cinematics)");
                if (cineFiles_.empty())
                    text(tx(Txt::NoteNoneYetNameThisOneAnd), Pal::textDim, 11);
                static char fileLab[16][128];
                bool deleted = false;
                for (int f = 0; f < (int)cineFiles_.size() && f < 16; ++f)
                {
                    const bool current = !cineFile_.empty() && std::filesystem::path(cineFiles_[f]) == std::filesystem::path(cineFile_);
                    snprintf(fileLab[f], sizeof(fileLab[f]), "%s%s", std::filesystem::path(cineFiles_[f]).stem().string().c_str(),
                             current ? "   (open)" : "");
                    CLAY(CLAY_IDI("CineFileRow", f), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                 .childGap = 4,
                                                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        CLAY(CLAY_IDI("CineFileName", f), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}},
                                                           .clip = {.horizontal = true}})
                        {
                            text(fileLab[f], current ? Pal::textPrimary : Pal::textDim, 11);
                        }
                        if (btnH(CLAY_IDI("CineFileLoad", f), "Load", hovCineFile[f][0], "Load cinematic (discards unsaved changes)",
                                 false, !cineActive()))
                        {
                            std::string err;
                            if (!cineLoad(cineFiles_[f], err))
                                cineStatus_ = err;
                        }
                        const bool armed = cineDeleteArmed_ == cineFiles_[f];
                        if (btnH(CLAY_IDI("CineFileDel", f), armed ? "Confirm" : "Delete", hovCineFile[f][1],
                                 armed ? "Click again to delete file" : "Delete file (requires confirmation)", armed, !cineActive()))
                        {
                            if (!armed)
                                cineDeleteArmed_ = cineFiles_[f];
                            else
                            {
                                std::error_code ec;
                                std::filesystem::remove(cineFiles_[f], ec);
                                cineStatus_ = ec ? tx(Txt::ValCouldNotDelete) + ec.message()
                                                 : tx(Txt::ValDeleted) + std::filesystem::path(cineFiles_[f]).filename().string();
                                if (!ec && current)
                                    cineFile_.clear();
                                cineDeleteArmed_.clear();
                                deleted = true; // the list is refreshed after the loop (no break inside an element)
                            }
                        }
                    }
                }
                if (deleted)
                    cineRefreshFiles();
                if (inp.lmbPressed && !cineDeleteArmed_.empty())
                {
                    // Any click other than the armed Delete button disarms it.
                    bool onArmed = false;
                    for (int f = 0; f < (int)cineFiles_.size() && f < 16; ++f)
                        if (cineFiles_[f] == cineDeleteArmed_ && hovCineFile[f][1])
                            onArmed = true;
                    if (!onArmed)
                        cineDeleteArmed_.clear();
                }
                row(4, [&]()
                    {
                    if (btn(15, "Refresh list", "Refresh saved cinematics list"))
                        cineRefreshFiles(); });
            }
            ui.scrollbar(CLAY_ID("CineBody"));
        });
}

// Over everything while a cinematic plays or exports (even with the window closed or the HUD hidden): what is
// running, how far, the time left, and Stop. An HQ export renders offscreen; this is drawn on the progress frames
// App presents a few times a second.
void SatelliteSim::buildCineHud(const UIInput &inp, UIRenderer &ui)
{
    if (!cineActive())
        return;
    static char line[200];
    float frac = 0.0f;
    const double el = glfwGetTime() - cineExportT0_;
    if (cineRun_ == CineRun::Play)
    {
        const double dur = cinePlayOneShot_ && !cine_.shots.empty() ? cine_.shots[std::clamp(cineShot_, 0, (int)cine_.shots.size() - 1)].duration()
                                                                     : cine_.duration();
        frac = dur > 0.0 ? (float)std::clamp(cineT_ / dur, 0.0, 1.0) : 0.0f;
        snprintf(line, sizeof(line), tx(Txt::FmtPlayingSEscStops), cine_.name.c_str(), cinePlayOneShot_ ? " (shot)" : "",
                 cineT_, dur);
    }
    else
    {
        frac = cineFrames_ > 0 ? (float)cineFrame_ / (float)cineFrames_ : 0.0f;
        char left[48] = "";
        if (cineFrame_ > 0 && el > 1.0)
        {
            const double rem = el / cineFrame_ * (cineFrames_ - cineFrame_);
            if (rem >= 3600.0)
                snprintf(left, sizeof(left), tx(Txt::FmtHMinLeft), std::floor(rem / 3600.0), std::fmod(rem / 60.0, 60.0));
            else if (rem >= 60.0)
                snprintf(left, sizeof(left), tx(Txt::FmtMinSLeft), std::floor(rem / 60.0), std::fmod(rem, 60.0));
            else
                snprintf(left, sizeof(left), tx(Txt::FmtSLeft), rem);
        }
        snprintf(line, sizeof(line), tx(Txt::FmtExportingFrameEscStops),
                 cineRun_ == CineRun::ExportHQ ? "HQ" : "preview", cine_.name.c_str(), cineFrame_, cineFrames_, 100.0f * frac, left);
    }
    const float w = std::min(560.0f, inp.screenW - 40.0f);
    CLAY(CLAY_ID("CineHud"), {.layout = {.sizing = {CLAY_SIZING_FIXED(w), CLAY_SIZING_FIT(0)},
                                         .padding = {12, 12, 8, 8},
                                         .childGap = 5,
                                         .layoutDirection = CLAY_TOP_TO_BOTTOM},
                              .backgroundColor = Pal::popupBg,
                              .cornerRadius = CLAY_CORNER_RADIUS(6),
                              .floating = {.offset = {0, 12}, .zIndex = 45, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_TOP, .parent = CLAY_ATTACH_POINT_CENTER_TOP}, .attachTo = CLAY_ATTACH_TO_ROOT},
                              .border = {.color = Pal::popupBorder, .width = CLAY_BORDER_ALL(1)}})
    {
        CLAY(CLAY_ID("CineHudRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                .childGap = 8,
                                                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            CLAY(CLAY_ID("CineHudText"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}, .clip = {.horizontal = true}})
            {
                CLAY_TEXT((Clay_String{false, (int32_t)strlen(line), line}),
                          CLAY_TEXT_CONFIG({.textColor = Pal::textPrimary, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
            CLAY(CLAY_ID("CineHudStop"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED((float)fs(20))},
                                                     .padding = {10, 10, 0, 0},
                                                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                          .backgroundColor = hovCineHudStop ? Pal::closeBgHov : Pal::closeBgIdle,
                                          .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                const bool n = Clay_Hovered();
                sndRollover(n, hovCineHudStop);
                sndClick(n, inp.lmbPressed);
                hovCineHudStop = n;
                if (n && inp.lmbPressed)
                    cineStop("Stopped");
                CLAY_TEXT(txc(Txt::NoteStop), CLAY_TEXT_CONFIG({.textColor = Pal::btnLabel, .fontSize = fs(11)}));
            }
        }
        CLAY(CLAY_ID("CineHudBar"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(6)}},
                                     .backgroundColor = Pal::trackBg,
                                     .cornerRadius = CLAY_CORNER_RADIUS(3)})
        {
            CLAY(CLAY_ID("CineHudFill"), {.layout = {.sizing = {CLAY_SIZING_PERCENT(frac), CLAY_SIZING_GROW(0)}},
                                          .backgroundColor = Pal::btnAccent,
                                          .cornerRadius = CLAY_CORNER_RADIUS(3)}) {}
        }
    }
    if (const Clay_ElementData d = Clay_GetElementData(CLAY_ID("CineHud")); d.found)
        ui.addMouseCaptureRect(d.boundingBox.x, d.boundingBox.y, d.boundingBox.width, d.boundingBox.height);
}

// ─── buildScreenshotToast ────────────────────────────────────────────────────
// UC6: bottom-center confirmation toast ("Saved satlight_....png") after F12. Same dismissible-
// timer-banner pattern as buildCrashRecoveryNotice/buildGraphicsAutoNotice, anchored to the
// bottom instead of the top so it doesn't collide with either of those (both top-anchored).
void SatelliteSim::buildScreenshotToast(float dt, const UIInput &inp, UIRenderer &ui)
{
    (void)inp;
    if (screenshotToastTimer <= 0.0f)
        return;
    screenshotToastTimer -= dt;

    Clay_String msgStr{false, (int32_t)strlen(screenshotToastText), screenshotToastText};
    CLAY(CLAY_ID("ScreenshotToast"), {.layout = {
                                          .sizing = {CLAY_SIZING_FIT(0, phone::active() ? inp.screenW - 24.0f : 100000.0f), CLAY_SIZING_FIT(0)},
                                          .padding = {14, 14, 8, 8},
                                          .childAlignment = {.x = CLAY_ALIGN_X_CENTER}},
                                      .backgroundColor = screenshotToastWarn ? Pal::toastWarn : Pal::toastOk,
                                      .cornerRadius = CLAY_CORNER_RADIUS(6),
                                      // Above the bottom HUD panels (a long message at bottom centre ran into the right one).
                                      .floating = {.offset = {0, phone::active() ? -phoneToastUp() : -64.0f}, .zIndex = 25, .attachPoints = {.element = CLAY_ATTACH_POINT_CENTER_BOTTOM, .parent = CLAY_ATTACH_POINT_CENTER_BOTTOM}, .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        CLAY_TEXT(msgStr, CLAY_TEXT_CONFIG({.textColor = Pal::textBright, .fontSize = fs(13)}));
    }
}

// ─── Harness console (docs/HARNESS.md) ───────────────────────────────────────
// A translucent strip across the top: the recent command/result lines and the input line. Key and
// text handling live in SatelliteSimHarness.cpp (consoleKey / onChar).
void SatelliteSim::buildHarnessConsole(const UIInput &inp, UIRenderer &ui)
{
    if (!consoleOpen_)
        return;
    consoleView_.clear();
    const int maxLines = std::max(4, (int)(inp.screenH * 0.38f / (fs(12) + 4)) - 2);
    if (harnessRunner_)
    {
        const auto &lines = harnessRunner_->consoleLines();
        const int first = std::max(0, (int)lines.size() - maxLines);
        for (int i = first; i < (int)lines.size(); ++i)
            consoleView_.push_back(lines[i]);
    }
    else
        consoleView_.push_back("Harness console - `help` lists commands; Enter runs, Up/Down history, Esc or ~ closes.");
    consoleView_.push_back("> " + consoleInput_ + "_");
    const float h = inp.screenH * 0.40f;
    ui.addMouseCaptureRect(0.0f, 0.0f, inp.screenW, h);
    CLAY(CLAY_ID("HarnessConsole"), {.layout = {.sizing = {CLAY_SIZING_FIXED(inp.screenW), CLAY_SIZING_FIXED(h)},
                                                .padding = {12, 12, 8, 8},
                                                .childGap = 4,
                                                .childAlignment = {.y = CLAY_ALIGN_Y_BOTTOM},
                                                .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                     .backgroundColor = {6, 8, 10, 225},
                                     .floating = {.offset = {0, 0}, .zIndex = 60, .attachTo = CLAY_ATTACH_TO_ROOT},
                                     .clip = {.vertical = true}})
    {
        for (size_t i = 0; i < consoleView_.size(); ++i)
        {
            const std::string &l = consoleView_[i];
            const bool input = i + 1 == consoleView_.size();
            const bool err = l.rfind("  ERROR", 0) == 0;
            const bool echo = l.rfind("> ", 0) == 0;
            Clay_Color col = input  ? Clay_Color{255, 255, 255, 255}
                             : err  ? Clay_Color{255, 110, 100, 255}
                             : echo ? Clay_Color{150, 200, 255, 255}
                                    : Clay_Color{200, 200, 200, 255};
            Clay_String s{false, (int32_t)l.size(), l.c_str()};
            CLAY_TEXT(s, CLAY_TEXT_CONFIG({.textColor = col, .fontSize = fs(12), .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    }
}

// ─── Harness run HUD (docs/HARNESS.md "Run HUD") ─────────────────────────────
// What a harness launch is doing, for the person watching it: the run folder and script, progress, the
// statement executing now (with its file:line) and the last one finished. Built after harnessTick, so a
// statement that finished within this frame shows as "last". Drawn only on frames nobody records: a clean
// capture skips the whole UI (App), and here it leaves out a ui=on shot, a video taken with the UI and a
// `ui dump` frame (so ui_lowres / selftest layout checks never see it). Hidden while the console is open
// (the console shows the same lines) and outside harness launches (the console's lazy runner).
void SatelliteSim::buildHarnessHud(const UIInput &inp, UIRenderer &ui)
{
    (void)inp;
    if (!harnessRunner_ || !harness::active() || consoleOpen_)
        return;
    if ((screenshotRequested && screenshotIncludeUI) || (video_.recording() && video_.options().ui) ||
        ui.layoutDumpPending())
        return;
    const harness::Runner &run = *harnessRunner_;
    const harness::Options &opt = harness::options();
    auto clip = [](std::string t, size_t n) {
        for (char &ch : t)
            if (ch == '\n' || ch == '\r' || ch == '\t')
                ch = ' ';
        if (t.size() > n)
            t = t.substr(0, n - 3) + "...";
        return t;
    };
    auto clock = [](double s) {
        char b[32];
        const int t = (int)std::max(0.0, s);
        if (t >= 3600)
            snprintf(b, sizeof(b), "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
        else
            snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
        return std::string(b);
    };
    harnessHudView_.clear();
    harnessHudKind_.clear();
    auto add = [&](std::string l, int kind) {
        harnessHudView_.push_back(std::move(l));
        harnessHudKind_.push_back(kind);
    };

    const std::string runName = std::filesystem::path(run.runDir()).filename().string();
    std::string mode = !opt.scriptPath.empty() ? std::filesystem::path(opt.scriptPath).filename().string() : "";
    if (run.liveActive())
        mode += mode.empty() ? "live" : " + live";
    add("HARNESS  " + clip(runName, 70) + (mode.empty() ? "" : "   [" + clip(mode, 40) + "]"), 0);

    const harness::Active *cur = run.current();
    const int done = run.commandCount();
    const size_t total = (size_t)done + run.queued() + (cur ? 1 : 0);
    char info[160];
    snprintf(info, sizeof(info), "cmd %d/%zu   errors %d   elapsed %s   app frame %llu", done + (cur ? 1 : 0), total,
             run.errorCount(), clock(harness::nowS() - run.startWall()).c_str(), (unsigned long long)run.frame());
    add(info, 1);

    if (cur)
    {
        char t[64];
        snprintf(t, sizeof(t), "   (frame %d, %.1f s)", cur->frame, harness::nowS() - cur->startWall);
        add("> " + cur->cmd.source + "  " + clip(cur->cmd.text, 110) + t, 2);
    }
    else
        add(run.scriptFinished() ? "> script finished" : run.liveActive() ? "> idle, waiting for live commands" : "> idle", 2);

    if (const harness::Runner::Finished *last = run.lastFinished())
    {
        char t[64];
        snprintf(t, sizeof(t), "   (%d fr, %.0f ms)", last->frames, last->wallMs);
        add(std::string(last->ok ? "last ok   " : "last ERR  ") + last->source + "  " + clip(last->text, 90) + t,
            last->ok ? 3 : 4);
        if (!last->ok)
            add("          " + clip(last->error, 120), 4);
    }

    const uint16_t size = fs(12);
    CLAY(CLAY_ID("HarnessHud"), {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)},
                                            .padding = {8, 8, 5, 5},
                                            .childGap = 2,
                                            .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                 .backgroundColor = {6, 8, 10, 190},
                                 .cornerRadius = CLAY_CORNER_RADIUS(4),
                                 .floating = {.offset = {6, 6},
                                              .zIndex = 61,
                                              .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                              .attachTo = CLAY_ATTACH_TO_ROOT}})
    {
        for (size_t i = 0; i < harnessHudView_.size(); ++i)
        {
            const std::string &l = harnessHudView_[i];
            static const Clay_Color kCol[] = {{255, 200, 90, 255},  // header: amber, reads as "automation"
                                              {190, 190, 190, 255}, // info
                                              {255, 255, 255, 255}, // executing now
                                              {150, 200, 255, 255}, // last ok
                                              {255, 110, 100, 255}}; // last error
            Clay_String s{false, (int32_t)l.size(), l.c_str()};
            CLAY_TEXT(s, CLAY_TEXT_CONFIG({.textColor = kCol[harnessHudKind_[i]], .fontSize = size,
                                           .wrapMode = CLAY_TEXT_WRAP_NONE}));
        }
    }
}

// ─── Harness overlays (docs/HARNESS.md `overlay`) ─────────────────────────────
// Screen text and target-following labels for scripted shots and videos. A dark copy offset by
// 1-2 px behind each string keeps it legible on any sky.
void SatelliteSim::buildHarnessOverlays(const UIInput &inp, UIRenderer &ui)
{
    (void)ui;
    for (size_t i = 0; i < harnessOverlays_.size(); ++i)
    {
        const HarnessOverlay &o = harnessOverlays_[i];
        float px, py;
        if (o.target < 0)
        {
            px = o.x * inp.screenW;
            py = o.y * inp.screenH;
        }
        else
        {
            glm::vec3 d;
            if (!harnessLookDir(o.target, o.planet, d) || !projectSkyDirToScreen(d, inp.screenW, inp.screenH, px, py))
                continue;
            px += o.x;
            py += o.y;
        }
        const uint16_t size = (uint16_t)std::max(8.0f, o.size);
        // Width estimate only for centring (the font is proportional; ~0.5 em per glyph).
        const float w = o.center ? 0.5f * size * (float)o.text.size() : 0.0f;
        Clay_String s{false, (int32_t)o.text.size(), o.text.c_str()};
        const float shadow = std::max(1.0f, size / 16.0f);
        for (int pass = 0; pass < 2; ++pass)
        {
            const float off = pass == 0 ? shadow : 0.0f;
            const Clay_Color col = pass == 0 ? Clay_Color{0, 0, 0, 200}
                                             : Clay_Color{o.color.r, o.color.g, o.color.b, o.color.a};
            CLAY(CLAY_IDI("HarnessOverlay", (int)(i * 2 + pass)),
                 {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0)}},
                  .floating = {.offset = {px - w * 0.5f + off, py - size * 0.5f + off},
                               .zIndex = (int16_t)(58 + pass),
                               .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                               .attachTo = CLAY_ATTACH_TO_ROOT}})
            {
                CLAY_TEXT(s, CLAY_TEXT_CONFIG({.textColor = col, .fontSize = size, .wrapMode = CLAY_TEXT_WRAP_NONE}));
            }
        }
    }
}

// ─── seedGraphicsPresetFromDevice ────────────────────────────────────────────
// UC1 mechanism 1 of 3 (RELEASE_v1_1_PLAN.md): coarse device-type seed. Deliberately NOT a
// GPU-name lookup table — deviceType is the only signal guaranteed never catastrophically wrong.
// Mechanism 2 (an in-app benchmark during the UC3 intro cinematic) is a later phase; mechanism 3
// (tell the user, never silently re-decide) is the fprintf + one-shot-ness in loadSettings below.
// The tier a device should start on (2026-10-06). The startup chooser pre-selects it; a first run with no
// settings.json applies it (seedGraphicsPresetFromDevice). Coarse on purpose (RELEASE_v1_1_PLAN.md UC1: no
// GPU-name table):
//   - MoltenVK (macOS) on anything but Apple's own GPUs: Potato. The 2015 MacBook Pro's R9 M370X (GCN 1.0,
//     2 GB, a DISCRETE GPU) ran the full sky at ~490 ms a frame and SKY_LITE at ~20 FPS; the Intel Iris parts
//     of that era are slower still. Apple silicon follows the integrated rule.
//   - a discrete GPU with at most ~2 GB of device-local memory (the shipped textures alone are ~500 MB, and
//     the full tiers' cloud and mesh targets more): Planetarium.
//   - discrete GPUs with ~6 GB or more: High (the compiled-in defaults); other discrete GPUs: Medium;
//     integrated / CPU / virtual: Planetarium.
GraphicsPreset SatelliteSim::recommendedPresetForDevice(VkPhysicalDevice pd, std::string *why)
{
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd, &props);
    bool moltenVk = false;
#ifdef __APPLE__
    moltenVk = true;   // the only Vulkan there is
#endif
    if (props.apiVersion >= VK_API_VERSION_1_2)
    {
        VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &drv;
        vkGetPhysicalDeviceProperties2(pd, &p2);
        moltenVk = moltenVk || drv.driverID == VK_DRIVER_ID_MOLTENVK;
    }
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(pd, &mem);
    VkDeviceSize vram = 0;
    for (uint32_t i = 0; i < mem.memoryHeapCount; ++i)
        if (mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            vram = std::max(vram, mem.memoryHeaps[i].size);
    const double vramGiB = (double)vram / (1024.0 * 1024.0 * 1024.0);
    const bool apple = props.vendorID == 0x106B;
    const bool smallVram = vram > 0 && vramGiB <= 2.25;   // "2 GB" parts report a little under or over 2 GiB

    GraphicsPreset p;
    const char *reason;
    if (moltenVk && !apple)
    {
        p = GraphicsPreset::Potato;
        reason = tx(Txt::ValMoltenvkOnANonAppleGpu);
    }
    else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
    {
        // 2026-10-20: a discrete GPU with ~6 GB or more (an RTX 3070 Ti has 8) starts on High, the compiled-in
        // defaults = the author's tuned look at 100% render scale (a packaged build has no settings.json, and
        // Medium's 67% scale, sparse cloud march and smaller budgets were what a fresh install showed).
        const bool bigVram = vramGiB >= 5.5;
        p = smallVram ? GraphicsPreset::Planetarium : bigVram ? GraphicsPreset::High : GraphicsPreset::Medium;
        reason = smallVram ? tx(Txt::ValDiscreteGpuWith2GbOf)
                 : bigVram ? tx(Txt::ValDiscreteGpuWith6GbOf2)
                           : tx(Txt::ValDiscreteGpuWith6GbOf);
    }
    else
    {
        // Planetarium, the "everything off" tier (no volumetric clouds), since 2026-10-04: Low became Medium's
        // effects at a 50% render scale, too heavy to start an unknown laptop on. The light-preset notice at the
        // first run's opening end says so and points at the preset (finishIntro).
        p = GraphicsPreset::Planetarium;
        reason = tx(Txt::ValIntegratedCpuVirtualGpu);
    }
    char buf[320];
    std::snprintf(buf, sizeof(buf), tx(Txt::FmtVendor0xTypeGibDeviceLocal), reason,
                  props.deviceName, props.vendorID, (int)props.deviceType, vramGiB, moltenVk ? ", MoltenVK" : "");
    if (why)
        *why = buf;
    return p;
}

GraphicsPreset SatelliteSim::crashRecoveryPreset(GraphicsPreset current)
{
    switch (current)
    {
    case GraphicsPreset::Potato:
    case GraphicsPreset::Planetarium:
        return GraphicsPreset::Potato;
    default:
        return GraphicsPreset::Planetarium;
    }
}

GraphicsPreset SatelliteSim::seedGraphicsPresetFromDevice(VulkanContext &ctx) const
{
    std::string why;
    const GraphicsPreset p = recommendedPresetForDevice(ctx.physicalDevice, &why);
    static std::string said; // the interface asks on every frame
    if (said != why)
        Log::line(std::string("graphics: recommended preset ") + kGraphicsPresetNames[(int)p] + ": " + (said = why));
    return p;
}

// ─── applyGraphicsPreset ─────────────────────────────────────────────────────
// UC1: the preset table. Planetarium/Low/Medium/High/Ultra each overwrite debugDisableMask,
// renderScale, and the "advanced" Clouds/Ocean/Terrain/Aurora sliders wholesale; Custom is a
// no-op (see GraphicsPreset comment in SatelliteSim.h). debugDisableMask bit values are the
// documented knockout bits from CLAUDE.md's "GPU Performance Profiling" subsystem — every one of
// them already has "a mathematically-safe zero/no-op fallback" per that doc, which is what makes
// promoting them from a profiling tool to a shipped preset system safe to do without touching
// shader code. High's numbers are the compiled-in class member defaults verbatim (today's tuned
// values); Ultra pushes each slider toward its UI-exposed ceiling; Low/Medium/Planetarium pull
// them down, roughly halving each tier's cost band per RELEASE_v1_1_PLAN.md's preset table.
//
// TIER ORDERING IS A REAL INVARIANT, and one field can silently break it: terrainFadeStartM is the
// distance at which the terrain march's step budget BEGINS fading out, so a LOWER value is CHEAPER,
// the opposite direction from every other number in this table. When the 2026-08-06 tuning pass
// took the compiled-in default from 300000 down to 50000 (for a long gradual relief roll-off rather
// than a late abrupt one), High became cheaper on that axis than Medium and Low, which still had
// 200000/100000. Fixed by pinning Planetarium/Low/Medium/High all to the same 50000 start and
// letting terrainFadeEndM alone carry the tier scaling (equal start + lower end = strictly fewer
// samples at every distance, so the ordering holds by construction and can't invert again).
// Ultra deliberately keeps a much higher start (900000) — that is the "no fade until far" end.
void SatelliteSim::applyGraphicsPreset(GraphicsPreset p)
{
#ifdef __EMSCRIPTEN__
    if (!webHold.applying) webHold.active = false; // the person's own choice while a lighter mode stands in: it wins
#endif
    if (!kHasLite && p == GraphicsPreset::Lite)
        p = GraphicsPreset::Low;
    if (p == GraphicsPreset::Custom)
    {
        graphicsPreset = p;
        return; // nothing to apply — trust whatever is currently loaded/set
    }

    static constexpr uint32_t kBitTerrain = 1u, kBitOceanRefl = 8u, kBitAirglowRed = 16u,
                              kBitAurora = 32u, kBitBeams = 128u, kBitCloudShadow = 256u,
                              kBitBeamBlock = 512u, kBitFog = 2048u;
    // Potato-only knockout bits (see CLAUDE.md "GPU Performance Profiling" bit table). Each has a
    // documented math-safe fallback, same as the ones above.
    static constexpr uint32_t kBitSceneDepth = 1024u, kBitBeamRayLoop = 8192u,
                              kBitCirrusMarch = 16384u, kBitCloudMarch = 32768u,
                              kBitSkyGlowLoop = 65536u, kBitMinimalSky = 262144u;

    struct PresetValues
    {
        uint32_t mask;
        float renderScale;
        float cloudCoverage, cv2MaxIters, cv2LightSteps, cv2StepGrowth;
        float viewSamplesMin, viewSamplesMax, lightSamples;
        float oceanSeaOctaves, oceanDetailOctaves, oceanReflSamples;
        float terrainFadeStartM, terrainFadeEndM;
        float cloudFadeStartM, cloudFadeEndM;
    } v{};
    // 2026-10-20: the cloud march's rate and the half-res passes' size follow the tier too. High / Ultra keep the
    // compiled-in defaults (full rate always, compute at full size whatever the render scale: the author's look);
    // the lighter tiers keep the cheap configuration they were measured with (adaptive rate, sparse when still,
    // the half-res passes following the render scale).
    const bool cheapClouds = !(p == GraphicsPreset::High || p == GraphicsPreset::Ultra);

    switch (p)
    {
    case GraphicsPreset::Potato:
        // Below Planetarium, for machines that can't sustain the fullscreen raymarch at all
        // (2015-era / integrated GPUs, MoltenVK translation). Everything Planetarium turns off,
        // PLUS: the half-res scene-depth pass (bit 1024 — Earth is flat here anyway, nothing
        // consumes real terrain depth), the per-pixel beam pointing-ray loop (8192), and the two
        // volumetric-march compute kernels + the 64-bin sky-glow loop (16384/32768/65536 — all
        // no-ops at cloudCoverage 0). Atmosphere scattering (bit 2) is deliberately LEFT ON —
        // measured on a MoltenVK/GCN1 target it cost only a few ms while its absence removed the
        // entire sky gradient. viewSamples at the floor so the atmosphere it keeps is cheap.
        //
        // renderScale 1.0, NOT 0.5: on MoltenVK the < 1.0 path adds a whole extra offscreen render
        // pass + a vkCmdBlitImage into the swapchain every frame, and each is another command-
        // encoder boundary — on this driver that costs more than the pixels it saves (which the
        // knockout sweep already proved don't matter here). Matches CLAUDE.md's "prefer 100%".
        v = {kBitTerrain | kBitOceanRefl | kBitAirglowRed | kBitAurora | kBitBeams | kBitCloudShadow |
                 kBitBeamBlock | kBitFog | kBitSceneDepth | kBitBeamRayLoop |
                 kBitCirrusMarch | kBitCloudMarch | kBitSkyGlowLoop | kBitMinimalSky,
             1.0f, 0.0f, 160.0f, 3.0f, 0.025f, 6.0f, 20.0f, 2.0f, 3.0f, 5.0f, 3.0f, 50000.0f, 100000.0f, 5000.0f, 10000.0f};
        break;
    case GraphicsPreset::Lite: // (its own sky, clouds and plumes: setLite below)
    case GraphicsPreset::Planetarium:
        // Low without the clouds (2026-12-23, the user: "it may just be worth it to have the streamed terrain in
        // Planetarium, where the jump to low just adds the clouds. Potato can stay potato"). Low's row, with both cloud
        // marches, their shadow and what they block of the beams knocked out and no coverage. That pair of bits
        // (cloudlessOn) also leaves out the launch plumes and the wildfire smoke: the user, 2026-11-22: "I don't think
        // plumes in planetarium mode are necessary" (they are also ~4 ms of a frame's CPU). Measured against the flat
        // Earth of before (SKY_LITE): render-pipeline.md "Planetarium is Low without the clouds".
        v = {kBitCloudMarch | kBitCirrusMarch | kBitCloudShadow | kBitBeamBlock,
             0.5f, 0.0f, 180.0f, 4.0f, 0.024f, 6.0f, 96.0f, 2.0f, 3.0f, 5.0f, 6.0f, 50000.0f, 400000.0f, 80000.0f, 160000.0f};
        break;
    case GraphicsPreset::Low:
        // Terrain stays on (a bare sea-level sphere with no relief reads as more "wrong" than
        // "fast" to a player who came for the planet) but with a tight fade budget; clouds forced
        // fully flat-2D (cloudFadeStartM at its UI-slider floor — "2D cloud paste only" — but
        // cloudFadeEndM raised to 50000 so a sea-level player looking straight up still catches the
        // volumetric layer at the zenith instead of transitioning to flat before it's ever visible;
        // this was the main source of Low looking broken rather than just cheap). Ocean sea/detail/
        // reflection octaves matched to Medium/High/Ultra (3/5/6) per the same "never compromise on
        // ocean quality" directive — those sliders are effectively free relative to everything else
        // this tier turns down.
        // 2026-10-04 (the user): Low is Medium's look at half resolution — every effect on (aurora, beams, fog,
        // terrain detail), render scale 50%. The clouds and the depth pass follow the render scale and the sky
        // TAA upscales, so this is ~half Medium's GPU frame. Planetarium is the "everything off" tier.
        // Render rework Phase 5B (2026-11-30): rebalance Low's march budgets (180 iters, 4 light steps, 0.024 step
        // growth, tighter terrain/cloud reach) + deep-light reuse / early opacity stop / true-surface raster terrain
        // so GTX 970M-class GPUs reach ~50-60 FPS while keeping every planetary effect on.
        v = {0u,
             0.5f, 1.0f, 180.0f, 4.0f, 0.024f, 6.0f, 96.0f, 2.0f, 3.0f, 5.0f, 6.0f, 50000.0f, 400000.0f, 80000.0f, 160000.0f};
        break;
    case GraphicsPreset::Medium:
        // Nothing disabled outright — volumetric clouds and aurora both run, at reduced step
        // budgets and a tighter terrain/cloud reach than High. Ocean sea/detail octaves and
        // reflection samples are maxed out here (matching High/Ultra) rather than scaled down
        // with everything else — measured cost of those three sliders is negligible, so there is
        // no real budget to save by tightening them at this tier.
        // Review 16: light steps 4 -> 6. With 4 over 2.5 km a Cb head lit at a grazing Sun never settled (mean
        // |diff| between two settles 7.4 levels; 6: 5.3), for +0.14 ms in that storm view.
        // 2026-10-04: render scale 67% (was 85%): the clouds follow it and the sky TAA upscales.
        v = {0u,
             0.67f, 1.0f, 300.0f, 6.0f, 0.015f, 6.0f, 96.0f, 2.0f, 3.0f, 5.0f, 6.0f, 50000.0f, 600000.0f, 80000.0f, 200000.0f};
        break;
    case GraphicsPreset::High:
        // The compiled-in class member defaults, verbatim — "today's tuned values." Re-synced
        // 2026-08-15 with the 2-significant-figure default cleanup (every tuned default in
        // SatelliteSim.h was rounded to 2 s.f. for legibility; the four sample counts and two
        // cloud-fade distances below moved with them). If you change a default in
        // SatelliteSim.h that appears in PresetValues, change it here in the same edit.
        v = {0u,
             1.0f, 1.0f, 430.0f, 7.0f, 0.014f, 6.5f, 160.0f, 2.4f, 3.0f, 5.0f, 6.0f,
             50000.0f, 900000.0f, 150000.0f, 400000.0f};
        break;
    case GraphicsPreset::Ultra:
        // Uncapped for showcase/screenshots — pushed to each slider's UI-exposed ceiling.
        v = {0u,
             1.0f, 1.0f, 640.0f, 8.0f, 0.008f, 16.0f, 256.0f, 4.0f, 3.0f, 5.0f, 6.0f,
             900000.0f, 3600000.0f, 400000.0f, 900000.0f};
        break;
    default:
        return;
    }

    // A phone's screen has ~2.3 pixels to one of a monitor's as the eye sees them: 40% of them each way is a monitor's
    // full resolution, so that is where the lighter tiers stand with the automatic scale off (on, it starts at the lowest: updatePhoneResolution).
    // Potato stays at 100%: a scaled background is drawn by the full sky shader (createSkyLowResResources), many times the
    // cost of Potato's own at full size.
    if (phone::active() && p != GraphicsPreset::Potato)
        v.renderScale = dynResEnabled ? 0.25f : p == GraphicsPreset::High || p == GraphicsPreset::Ultra ? 0.5f : 0.4f;
    phoneRes_ = {};
    setLite(p == GraphicsPreset::Lite);

    debugDisableMask = v.mask;
    renderScale = v.renderScale;
    cloudCoverage = v.cloudCoverage;
    cv2MaxIters = v.cv2MaxIters;
    cv2LightSteps = v.cv2LightSteps;
    cv2StepGrowth = v.cv2StepGrowth;
    viewSamplesMin = v.viewSamplesMin;
    viewSamplesMax = v.viewSamplesMax;
    lightSamples = v.lightSamples;
    oceanSeaOctaves = v.oceanSeaOctaves;
    oceanDetailOctaves = v.oceanDetailOctaves;
    oceanReflSamples = v.oceanReflSamples;
    terrainDistFadeStartM = v.terrainFadeStartM;
    terrainDistFadeEndM = v.terrainFadeEndM;
    cloudDistFadeStartM = v.cloudFadeStartM;
    cloudDistFadeEndM = v.cloudFadeEndM;
    cv2AdaptiveRate = cheapClouds ? 1.0f : 0.0f;
    cv2SparseWhenStill = cheapClouds ? 1.0f : 0.0f;
    computeFollowsRenderScale = cheapClouds;
    // Full-resolution clouds on Medium, High and Ultra (2026-10-22, S9; Medium added the same day by the user, issue
    // 20261022_180607: at Medium's 67% render scale the half-res clouds flickered badly and Medium + full res ran ~60 fps).
    cv2FullRes = (p == GraphicsPreset::Medium || !cheapClouds) ? 1.0f : 0.0f;
    // The light shafts in time-lapse (2026-11-10, issue_20261110_190018 "Light rays under timewarp": "at least have those
    // rays on for Ultra"). The shafts through a deck's gaps are the light march reading the occupancy clipmap's light
    // (cdc_light; with it off, or with the clipmap off, the deck reads flat), and the clipmap is off past cdc_max_rate x
    // real time (4: 10x already lost them); the Sun volume (the clouds' shadow on the sea and the air's god rays) restarts
    // on a clock jump (since 2026-11-21 time running never switches it off, on any tier: SatelliteSim.h
    // cv2SunVolumeMaxStepS). Ultra keeps the clipmap at any time rate and the volume through jumps (+~3-6 ms there,
    // contended); the other tiers keep the compiled-in values (High = the defaults). A settings file saved at Ultra takes these at load (the
    // named preset re-derives its row in applySettingsJson); Custom keeps what it was saved with.
    cv2CdcMaxRate = (p == GraphicsPreset::Ultra) ? 1.0e6f : 4.0f;
    cv2SunVolumeMaxStepS = (p == GraphicsPreset::Ultra) ? 1.0e6f : 1.0f;
    // Render rework Phase 5B/5C + Phase 6: preset fast paths (explicitly reset on High/Ultra so switching
    // presets never leaks settings). Disabling CDC on Low avoids both the 96 MB clipmap allocation (lazy
    // ensureCv2CdcBuf) and 0.9-1.8 ms/frame cell-check/bake overhead on half-res sparse clouds.
    // terrainRaster: 4 = un-lifted true surface (Low), 5 = 2-tap refined true surface (Medium/High), 1 = conservative seed (Ultra).
    {
        const bool isLow = (p == GraphicsPreset::Low || p == GraphicsPreset::Planetarium || p == GraphicsPreset::Lite);
        const bool isMedOrHigh = (p == GraphicsPreset::Medium || p == GraphicsPreset::High);
        cv2DeepLightT = isLow ? 0.30f : 0.10f;
        cv2OpacityStopT = isLow ? 0.06f : 0.0f;
        cv2GodrayReads = isLow ? 2.0f : 4.0f;
        cv2GodrayFroxels = isLow ? 0.0f : 1.0f;
        cv2CdcSkip = isLow ? 0.0f : 2.0f;
        terrainRaster = isLow ? 4.0f : isMedOrHigh ? 5.0f : 1.0f;
        waterLandRefl = isLow ? 0.0f : 1.0f; // the land mirrored in water (~0.5 ms on an RTX 3070 Ti at full size)
    }
    // Procedural terrain detail (terrain_detail.glsl). Measured with the harness on an RTX 3070 Ti:
    // +3 ms at Medium in the Anchorage worst case (10.0 vs 6.9 ms), +5-8 ms at High on the ground in
    // mountains, ~+1 ms from aircraft altitude. Off on Potato: its sky shader could not draw it anyway, while
    // scene_depth.comp would still march it.
    {
        const bool detail = p != GraphicsPreset::Potato;
        terrainDetailStrength = detail ? 1.0f : 0.0f;
        terrainShadowStrength = detail ? 1.0f : 0.0f;
        terrainMaterialStrength = detail ? 1.0f : 0.0f;
        terrainTextureStrength = detail ? 1.0f : 0.0f; // terrain v2 P3 close-up textures
    }
    graphicsPreset = p;

    if (std::getenv("SATLIGHTSIM_FRAME_TRACE"))
        fprintf(stderr, "[sky] applyGraphicsPreset(%s): mask=%u renderScale=%.3f ctx_=%p\n",
                kGraphicsPresetNames[(int)p], debugDisableMask, renderScale, (void *)ctx_);

    if (ctx_)
    {
        // Frames in flight: the previous frame may still be drawing with the low-res sky pass (render scale < 100%
        // with the sky TAA off). Destroying its pipeline / framebuffer / image under it aborted the app silently
        // (wave 20261122 c29: TAA off, TAA on + `preset Planetarium` in one frame).
        ctx_->drainFrames();
        destroySkyLowResResources(ctx_->device);
        createSkyLowResResources(*ctx_);
    }
}

// ─── loadSettings ─────────────────────────────────────────────────────────────
// Reads settings.json from the exe directory.  Silently skips if the file is
// missing (first run).  Logs a warning and returns on parse error.
// Must be called after initConstellation() so constellations[] is populated.
void SatelliteSim::loadSettings()
{
#ifdef SAT_FRESH_SETTINGS
    // Fresh-settings build (SatLightSimFresh / -DSAT_FRESH_SETTINGS): never read a persisted
    // settings.json, so every launch is a genuine out-of-the-box first run. Still seed the
    // graphics preset from the device the same way a real first run does (below), so what's
    // being tested is the true default experience, not an unseeded High.
    fprintf(stderr, "[SatelliteSim] FRESH build: ignoring any settings.json; using defaults.\n");
    applyGraphicsPreset(seedGraphicsPresetFromDevice(*ctx_));
    return;
#endif
    auto path = (std::filesystem::path(userDataDir_) / "settings.json").string();
    std::ifstream f(path);
    if (!f.is_open())
    {
        // UC1 first-run graphics selection: no persisted preference at all, so seed a preset
        // from the device's VkPhysicalDeviceProperties::deviceType rather than leaving whatever
        // the compiled-in defaults (High) happen to be — those are the author's own tuned values
        // on the author's own GPU, not a safe default for unknown hardware. Everything else
        // (camera, audio, keybindings, ...) has no persisted value either, so this is genuinely
        // first-run only, never a silent re-decision on a later launch (see RELEASE_v1_1_PLAN.md
        // UC1, "always tell the user, never silently re-decide" — the visible notice is UC3's
        // job; this is the mechanism it reads from).
        applyGraphicsPreset(seedGraphicsPresetFromDevice(*ctx_));
        fprintf(stderr, "[SatelliteSim] First run: seeded graphics preset %d from device type.\n",
                (int)graphicsPreset);
        return;
    }

    nlohmann::json j;
    try
    {
        f >> j;
    }
    catch (const nlohmann::json::exception &e)
    {
        fprintf(stderr, "[SatelliteSim] Failed to parse settings.json: %s\n", e.what());
        return;
    }

    applySettingsJson(j, false);

    fprintf(stderr, "[SatelliteSim] Loaded settings from %s\n", path.c_str());
}

// ─── applySettingsJson ────────────────────────────────────────────────────────
// The body of loadSettings, shared with the harness's `set` command (docs/HARNESS.md): every
// field reads `value(key, current)`, so a partial object (one key) changes exactly that key.
// isPatch: the object is a harness patch rather than a settings.json (see its three uses below).
void SatelliteSim::applySettingsJson(const nlohmann::json &j, bool isPatch)
{
    // Schema versioning (NEW-5): an old/missing schema_version means the graphics-affecting
    // sections below (photometry/clouds/render_scale) may hold values that no longer make sense
    // against current code (re-tuned defaults, or — once UC1 lands — a preset system). Camera,
    // audio, keybindings, observer position, time scale, and constellation toggles are not
    // "graphics" and stay loaded regardless; only photometry/clouds/render_scale are gated.
    int loadedSchemaVersion = j.value("schema_version", 0);
    // A harness patch (`set section.key value`) carries no schema_version: it is written against
    // the running build by definition.
    bool schemaMatches = isPatch || loadedSchemaVersion == kSettingsSchemaVersion;
    if (!schemaMatches)
        fprintf(stderr, "[SatelliteSim] settings.json schema %d != current %d — resetting "
                        "photometry/clouds/render_scale to defaults, keeping the rest.\n",
                loadedSchemaVersion, kSettingsSchemaVersion);

    if (schemaMatches && j.contains("photometry"))
    {
        auto &p = j["photometry"];
        brightnessScale = p.value("brightness_scale", brightnessScale);
        daySuppression = p.value("day_suppression", daySuppression);
        mirrorBoost = p.value("mirror_boost", mirrorBoost);
        visThresh = p.value("vis_thresh", visThresh);
        highlightFlare = p.value("highlight_flare", highlightFlare);
        moonSuppression = p.value("moon_suppression", moonSuppression);
        skyglowGain = p.value("skyglow_gain", skyglowGain); // light_pollution_gain (x25 of an older model) is not read
        extinctionCoeff = p.value("extinction_coeff", extinctionCoeff);
        pointRefMag = p.value("point_ref_mag", pointRefMag);
        pointGamma = p.value("point_gamma", pointGamma);
        pointLimitMag = p.value("point_limit_mag", pointLimitMag);
        zoomApertureMaxMm = p.value("zoom_aperture_max_mm", zoomApertureMaxMm);
        pointSigmaPx = p.value("point_sigma_px", pointSigmaPx);
        pointSigmaMaxPx = p.value("point_sigma_max_px", pointSigmaMaxPx);
        pointScreenScale = p.value("point_screen_scale", pointScreenScale);
        sunlitBgVisibility = p.value("sunlit_bg_visibility", sunlitBgVisibility);
        flareGlowGain = p.value("flare_glow_gain", flareGlowGain);
        flareStreakGain = p.value("flare_streak_gain", flareStreakGain);
        glareGain = p.value("glare_gain", glareGain);
        glareSizePx = p.value("glare_size_px", glareSizePx);
        glareTight = p.value("glare_tight", glareTight);
        glareThreshold = p.value("glare_threshold", glareThreshold);
        glareFalloff = p.value("glare_falloff", glareFalloff);
        glareSpikes = p.value("glare_spikes", glareSpikes);
        glareNearGain = p.value("glare_near_gain", glareNearGain);
        meshGlareGain = settingClamp(p.value("model_glare", meshGlareGain), 0.0f, 4.0f);
        glareNearRangeKm = p.value("glare_near_range_km", glareNearRangeKm);
        glareClusterMerge = p.value("glare_cluster_merge", glareClusterMerge);
        glareCrowdShrink = p.value("glare_crowd_shrink", glareCrowdShrink);
        satResolvedStrength = p.value("sat_resolved", satResolvedStrength);
        satAdaptationStrength = p.value("sat_adaptation", satAdaptationStrength);
        formationMergeStrength = p.value("formation_merge", formationMergeStrength);
        mwGainGround = p.value("milky_way_gain_ground", mwGainGround);
        mwGainSpace = p.value("milky_way_gain_space", mwGainSpace);
        mwContrastSpace = p.value("milky_way_contrast_space", mwContrastSpace);
        mwNightVision = p.value("milky_way_night_vision", mwNightVision);
        eyePhotoColours = p.value("eye_photo_colours", eyePhotoColours);
        mwStarClouds = p.value("milky_way_star_clouds", mwStarClouds);
        mwZoomDetail = p.value("milky_way_zoom_detail", mwZoomDetail);
        mwZoomOn = p.value("milky_way_zoom", mwZoomOn);
        coronaDisplayLift = settingClamp(p.value("corona_display_lift", coronaDisplayLift), 0.0f, 4.0f);
        mwZoomFrom = p.value("milky_way_star_zoom_from", mwZoomFrom);
        mwZoomFull = p.value("milky_way_star_zoom_full", mwZoomFull);
        mwStarFill = p.value("milky_way_star_fill", mwStarFill);
        mwStarSize = p.value("milky_way_star_size_px", mwStarSize);
        mwStarCellPx = p.value("milky_way_star_spacing_px", mwStarCellPx);
        mwStarLumExp = p.value("milky_way_star_brightness_spread", mwStarLumExp);
        mwStarFaintLo = p.value("milky_way_star_faint_from", mwStarFaintLo);
        mwStarFaintHi = p.value("milky_way_star_faint_full", mwStarFaintHi);
        mwStarNebula = p.value("milky_way_star_nebula_exclusion", mwStarNebula);
        // (keys renamed 2026-12-12 with the ramp's new shape: an old mag0 / end / aniso set the straight ramp, and
        //  carried over would put the zenith 3-5 mag off the measured twilight; deliberately not migrated)
        darkSkyTwilightMag0 = p.value("dark_sky_twilight_zenith_mag0", darkSkyTwilightMag0);
        darkSkyTwilightEndDeg = p.value("dark_sky_twilight_table_deg", darkSkyTwilightEndDeg);
        darkSkyTwilightAniso = p.value("dark_sky_twilight_aniso_zenith", darkSkyTwilightAniso);
        mwFadeInTimeS = p.value("mw_fade_in_time_s", mwFadeInTimeS);
        mwFadeOutTimeS = p.value("mw_fade_out_time_s", mwFadeOutTimeS);
        flareMitigationTiltDeg = p.value("flare_mitigation_tilt_deg", flareMitigationTiltDeg);
        starmindBusPitchDeg = p.value("starmind_bus_pitch_deg", starmindBusPitchDeg); // applied by recordCompute
        starmindBusPitch30Deg = p.value("starmind_bus_pitch_30_deg", starmindBusPitchDeg);
        starmindArrayTiltSsoDeg = p.value("starmind_array_tilt_sso_deg", starmindArrayTiltSsoDeg);
        starmindArrayTilt30Deg = p.value("starmind_array_tilt_30_deg", starmindArrayTilt30Deg);
        constMitigation = p.value("brightness_mitigation", constMitigation); // applied by recordCompute
        reflectMatteBooms = p.value("reflect_matte_booms", reflectMatteBooms); // applied by recordCompute
        if (p.contains("sat_part_occlusion"))
        {
            const auto &v = p["sat_part_occlusion"];
            if (v.is_boolean())
                satPartOcclusion = v.get<bool>() ? 2 : 0;
            else if (v.is_number_integer())
                satPartOcclusion = std::clamp(v.get<int>(), 0, 2);
            else if (v.is_string())
            {
                std::string s = v.get<std::string>();
                for (char &ch : s)
                    ch = (char)std::tolower((unsigned char)ch);
                if (s == "off" || s == "false" || s == "0")
                    satPartOcclusion = 0;
                else if (s == "starmind" || s == "1")
                    satPartOcclusion = 1;
                else if (s == "all" || s == "on" || s == "true" || s == "2")
                    satPartOcclusion = 2;
            }
        }
        envReflections = p.value("full_renderer_reflections", envReflections);
        sharpReflections = p.value("sharp_mirror_reflections", sharpReflections);
        meshShadowMaps = p.value("mesh_shadow_maps", meshShadowMaps);
    }

    if (phoneSet() && j.contains("phone"))
    {
        auto &p = j["phone"];
        phoneProtoPlumes = p.value("proto_plumes", phoneProtoPlumes);
        phoneProtoClouds = p.value("proto_clouds", phoneProtoClouds);
        phoneProtoWeather = p.value("proto_weather", phoneProtoWeather);
        phoneCloudsMotion = p.value("clouds_motion", phoneCloudsMotion);
        phoneCloudsFarKm = p.value("clouds_far_km", phoneCloudsFarKm);
        phonePlumeCap = p.value("plume_cap", phonePlumeCap);
        phoneProtoBeams = p.value("proto_beams", phoneProtoBeams);
        phoneSeaWaves = p.value("sea_waves", phoneSeaWaves);
    }
    if (j.contains("display"))
    {
        auto &d = j["display"];
        if (schemaMatches)
        {
            uiScaleUser = std::clamp(d.value("ui_scale", uiScaleUser), kUiScaleUserMin, kUiScaleUserMax);
            uiScaleAuto = d.value("ui_auto_scale", uiScaleAuto);
            renderScale = d.value("render_scale", renderScale);
            computeFollowsRenderScale = d.value("clouds_follow_render_scale", computeFollowsRenderScale);
            orbitRenderScaleOn = d.value("orbit_render_scale_on", orbitRenderScaleOn);
            orbitRenderScale = settingClamp(d.value("orbit_render_scale", orbitRenderScale), 0.5f, 1.0f);
            dynResEnabled = d.value("dynamic_resolution", dynResEnabled);
            dynResTargetFps = settingClamp(d.value("dynamic_target_fps", dynResTargetFps), 20.0f, 240.0f);
            dynResMinScale = settingClamp(d.value("dynamic_min_scale", dynResMinScale), phone::active() ? 0.25f : 0.5f, 1.0f);
            skyTaaEnabled = d.value("sky_taa", skyTaaEnabled);
            skyTaaWeightStill = settingClamp(d.value("sky_taa_weight", skyTaaWeightStill), 0.02f, 1.0f);
            skyTaaWeightMoving = settingClamp(d.value("sky_taa_weight_moving", skyTaaWeightMoving), 0.02f, 1.0f);
            skyTaaParallaxFloorM = settingClamp(d.value("sky_taa_parallax_floor_m", skyTaaParallaxFloorM), 0.0f, 100000.0f);
            skyTaaDebug = std::clamp(d.value("sky_taa_debug", skyTaaDebug), 0, 5);
            skyTaaEyeFromGpuGround = d.value("sky_taa_gpu_eye", skyTaaEyeFromGpuGround);
            skyGrain = d.value("sky_grain", skyGrain);
            satNearList = d.value("sat_near_list", satNearList);
            skyCloudless = d.value("sky_cloudless", skyCloudless);
            if (const bool lite = kHasLite && d.value("lite", liteMode); lite != liteMode)
                setLite(lite);
            satRestLow = d.value("sat_rest", satRestLow);
            int fpsCapVal = d.value("fps_cap_mode", (int)fpsCapMode);
            fpsCapMode = (fpsCapVal >= 0 && fpsCapVal <= 4) ? (FpsCapMode)fpsCapVal : FpsCapMode::VSync;
            // UC1: default to Custom (NOT a device-seeded preset) when the key is simply absent —
            // upgrading from a pre-UC1 settings.json must never silently overwrite hand-tuned
            // values. True first-run device seeding only happens in the "no file at all" branch
            // above; this is a different case (file exists, schema matches, preset just never
            // existed as a concept yet).
            int presetVal = d.value("graphics_preset", (int)GraphicsPreset::Custom);
            graphicsPreset = (presetVal >= 0 && presetVal <= (int)GraphicsPreset::Lite)
                                 ? (GraphicsPreset)presetVal
                                 : GraphicsPreset::Custom;
            if (!kHasLite && graphicsPreset == GraphicsPreset::Lite)
                graphicsPreset = GraphicsPreset::Planetarium; // (a file from a machine that has Lite: the values are Planetarium's)
            showAdvancedSettings = d.value("show_advanced_settings", showAdvancedSettings);
            devUnboundedValues = d.value("dev_unbounded_values", devUnboundedValues);
            debugDisableMask = (uint32_t)d.value("debug_disable_mask", (int64_t)debugDisableMask);
        }
        settingsChrome.x = d.value("win_x", settingsChrome.x);
        settingsChrome.y = d.value("win_y", settingsChrome.y);
        settingsChrome.w = d.value("win_w", settingsChrome.w);
        settingsChrome.h = d.value("win_h", settingsChrome.h);
        settingsActiveTab = std::clamp(d.value("active_tab", settingsActiveTab), 0, kSettingsTabCount - 1);
        if (d.contains("ui_theme") && d["ui_theme"].is_string())
            uiTheme = (int)uiThemeFromKey(d["ui_theme"].get<std::string>().c_str());
        windowOpacity = std::clamp(d.value("window_opacity", windowOpacity), 0.6f, 1.0f);
        int unitVal = d.value("unit_system", unitSystem == UnitSystem::Imperial ? 1 : 0);
        unitSystem = unitVal == 1 ? UnitSystem::Imperial : UnitSystem::Metric;
        // (display.trail_enabled and photometry.trail_decay_seconds / trail_composite_gain, the old star
        // trails' keys, are no longer read or written: a file that still carries them loads as before.)
        photoScaleSetting = std::clamp(d.value("photo_scale", photoScaleSetting), 1.0f, 4.0f);
        screenshotUiSetting = d.value("screenshot_ui", screenshotUiSetting);
        reportShotUiSetting = d.value("report_shot_ui", reportShotUiSetting);
        videoUiSetting = d.value("video_ui", videoUiSetting);
        videoFpsSetting = std::clamp(d.value("video_fps", videoFpsSetting), 10.0f, 120.0f);
        videoScaleSetting = std::clamp(d.value("video_scale", videoScaleSetting), 0.25f, 1.0f);
        videoSoundSetting = std::clamp(d.value("video_sound", videoSoundSetting), 0, 2);
        photoSettleFrames = std::clamp(d.value("photo_frames", photoSettleFrames), 4.0f, 240.0f);
        // UC3 follow-up: back to real persisted behavior now that the cinematic itself is settled
        // (the always-on-every-launch testing override is gone). "play_intro_on_startup" absent
        // (upgrading from a build that predates this key) defaults to false, not the compiled-in
        // true, so upgrading players don't suddenly get a cinematic that didn't exist in their
        // version — a true first run never reaches this block at all (see the "no file" early
        // return above), so it still keeps the compiled-in true default there.
        if (!isPatch || d.contains("play_intro_on_startup"))
        {
            playIntroOnStartup = d.value("play_intro_on_startup", false);
            if (!isPatch) // (a patch changes the preference; it never starts the opening mid-session)
                showIntro = playIntroOnStartup;
        }
        // The first run is over (the key's name is the card tutorial's, which the hints replaced). Absent (every
        // settings.json before 2026-10-03) = not done: those players are the ones who never found the controls.
        firstRunDone = d.value("tutorial_done", isPatch ? firstRunDone : false);
        // The hints (SatelliteSimHints.cpp): on unless switched off; the contextual hints' gates and offer counts.
        hintsEnabled = d.value("hints", hintsEnabled);
        hintsLoadSaved(d);
        // The startup graphics chooser. Absent = ask (it is the safety net for a machine that cannot run
        // the full renderer, so an upgrading player sees it once and can untick it there).
        askGraphicsModeOnStartup = d.value("ask_graphics_mode", isPatch ? askGraphicsModeOnStartup : true);
    }

    // Left/right HUD panels are corner-anchored, not persisted (see buildLeftHudPanel/
    // buildRightHudPanel) — only the right panel's altitude display mode survives.
    if (j.contains("hud") && j["hud"].contains("right_panel"))
    {
        const auto &rp = j["hud"]["right_panel"];
        altModeSeaLevel = rp.value("alt_mode_sea_level", altModeSeaLevel);
        cinematicLatched = rp.value("cinematic_mode", cinematicLatched); // the Movement popup's cinematic mode (latched)
        inertialOcculter = rp.value("coronagraph", inertialOcculter);    // the View popup's coronagraph
        eclipseGlasses = rp.value("eclipse_glasses", eclipseGlasses);    // the View popup's eclipse glasses
    }
    if (j.contains("hud") && j["hud"].is_object())
        for (int w = 0; w < 2; ++w)
        {
            const char *k = w ? "view_panel" : "movement_panel";
            if (!j["hud"].contains(k) || !j["hud"][k].is_object())
                continue;
            HudPopup &hp = w ? hudView : hudMove;
            hp.pinned = j["hud"][k].value("pinned", hp.pinned);
            hp.open = hp.pinned && j["hud"][k].value("open", hp.open); // only a pinned panel outlives the session
            hp.x = j["hud"][k].value("x", hp.x);
            hp.y = j["hud"][k].value("y", hp.y);
        }

    if (j.contains("audio"))
    {
        auto &a = j["audio"];
        masterVol_ = a.value("master_vol", masterVol_);
        musicVol_ = a.value("music_vol", musicVol_);
        sfxVol_ = a.value("sfx_vol", sfxVol_);
        ambienceVol_ = a.value("ambience_vol", ambienceVol_);
        musicGapS = a.value("music_gap_s", musicGapS);
        ambFadeInScale = a.value("ambience_fade_in_scale", ambFadeInScale);
        ambFadeOutScale = a.value("ambience_fade_out_scale", ambFadeOutScale);
        ambRootHz = a.value("ambience_root_hz", ambRootHz);
        ambRootFollowMusic = a.value("ambience_root_follow_music", ambRootFollowMusic);
        ambSoundQuick = a.value("sound_quick", ambSoundQuick);
        ambSoundInstant = a.value("sound_instant", ambSoundInstant);
        if (a.contains("ambience_groups") && a["ambience_groups"].is_object())
            for (size_t g = 0; g < Ambience::groupNames().size() && g < 7; ++g)
                ambGroupGain[g] = a["ambience_groups"].value(Ambience::groupNames()[g], ambGroupGain[g]);
        if (audio_)
            audio_->setMusicGap(musicGapS);
        if (audio_ && isPatch) // a harness `set audio.*` patch; at load time setAudio applies them
        {
            audio_->setMasterVolume(masterVol_);
            audio_->setMusicVolume(musicVol_);
            audio_->setSfxVolume(sfxVol_);
            audio_->setAmbienceVolume(ambienceVol_);
        }
        // audio_ is null here (setAudio not called yet); volumes are applied there.
    }

    if (j.contains("camera"))
    {
        auto &c = j["camera"];
        // The elevation, through the camera rig. camera.az_deg is not applied: the heading was always re-derived from
        // obsFacing on the next frame, and the observer block below faces north (kept as it was, 2026-11-14).
        if (!camRigInit)
            camSync();
        camSetLook(camFacing(), c.value("el_deg", camera.elDeg));
        camera.fovYDeg = c.value("fov_y_deg", camera.fovYDeg);
        phoneAspect_ = 0.0f; // (the shorter side's angle: updatePhoneFov turns it for the screen)
        moveSpeedPerHeight = c.value("move_speed_per_height", moveSpeedPerHeight);
        camLevelEnabled = c.value("auto_level", camLevelEnabled);
        camLevelAltKm = settingClamp(c.value("auto_level_km", camLevelAltKm), 10.0f, 2000.0f);
        // The FPS mode (absent = on, the compiled default), from the settings file only: a patch (a cinematic shot's
        // look, a snapshot, harness `set`) never changes the mode, and a harness run keeps it off (harnessInit) whatever
        // its settings file says: only `fps on` turns it on there.
        if (!isPatch && !harness::active())
            fpsSet(c.value("fps_mode", fpsMode), FpsWhy::Settings);
    }

    if (j.contains("observer"))
    {
        float latDeg = j["observer"].value("lat_deg", obsLatDeg);
        float lonDeg = j["observer"].value("lon_deg", obsLonDeg);
        const double lat = glm::radians((double)latDeg);
        const double lon = glm::radians((double)lonDeg);
        camSetEyeDir(glm::dvec3(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat)));
        // Facing north (the saved camera.az_deg above does not survive this, as before the camera rig: camera.azDeg
        // was always re-derived from this north facing on the next frame).
        camSetLook(glm::dvec3(-std::sin(lat) * std::cos(lon), -std::sin(lat) * std::sin(lon), std::cos(lat)), camElDeg());
    }

    if (j.contains("time"))
    {
        timeScaleIdx = j["time"].value("scale_idx", timeScaleIdx);
        timeScaleIdx = std::clamp(timeScaleIdx, 0, kNumTimeScales - 1);
    }

    if (j.contains("controls"))
    {
        auto &ctl = j["controls"];
        invertMouseX = ctl.value("invert_mouse_x", invertMouseX);
        invertMouseY = ctl.value("invert_mouse_y", invertMouseY);
        invertPadX = ctl.value("invert_pad_x", invertPadX);
        invertPadY = ctl.value("invert_pad_y", invertPadY);
        mouseSensMul = settingClamp(ctl.value("mouse_sensitivity", mouseSensMul), 0.1f, 4.0f);
    }

    if (j.contains("controls") && j["controls"].contains("keybindings"))
    {
        // hasGp distinguishes "no gp_button key in this settings.json" (older file, predating
        // gamepad support — keep the compiled-in default gpButton) from an explicit rebind.
        struct LoadedBinding
        {
            int key;
            int gpButton;
            bool hasGp;
        };
        // Pad layout 2 (2026-10-03): D-pad up/down = time, X pause, Y reverse, RS reset zoom, and D-pad
        // left/right + A + B navigate the selection (pollGamepad). Pad buttons saved under the old layout
        // are dropped once, or B would still pause and the D-pad still change the time scale.
        const bool padLayoutCurrent = j["controls"].value("pad_layout", 1) >= kPadLayoutVersion;
        std::unordered_map<std::string, LoadedBinding> actionKey;
        const int keyLayoutSaved = j["controls"].value("key_layout", 1);
        for (const auto &kb : j["controls"]["keybindings"])
            if (kb.contains("action") && kb.contains("key"))
            {
                std::string act = kb["action"].get<std::string>();
                if (act == "Leave Go To Here")
                    act = "Go To / Leave Here"; // renamed in key layout 2
                if (act == "Star Trails")
                    act = "Photo Mode"; // the old star trails' slot opens photo mode (2026-12-12): the saved key carries over
                int k = kb["key"].get<int>();
                if (keyLayoutSaved < 2 && act == "Select Satellite" && k == GLFW_KEY_T)
                    k = -1; // T is Track since key layout 2
                if (keyLayoutSaved < 3 && act == "Reset Elevation" && k == GLFW_KEY_Z)
                    k = GLFW_KEY_X; // Z / C roll since key layout 3
                if (keyLayoutSaved < 3 && act == "Toggle Cursor" && k == GLFW_KEY_C)
                    k = -1;
                // Key layout 4: Tab toggles the FPS mode (Toggle Cursor) and Toggle UI moves to U. Only the old
                // defaults move (a Tab on Toggle UI, no key on Toggle Cursor); the free-key check below follows.
                if (keyLayoutSaved < 4 && act == "Toggle UI" && k == GLFW_KEY_TAB)
                    k = GLFW_KEY_U;
                if (keyLayoutSaved < 4 && act == "Toggle Cursor" && k < 0)
                    k = GLFW_KEY_TAB;
                actionKey[act] = {k, kb.value("gp_button", -1), kb.contains("gp_button")};
            }
        if (keyLayoutSaved < 4)
        {
            // A migrated default key that another saved binding already uses is dropped (the player's own
            // bindings win): Tab for Toggle Cursor, U for Toggle UI.
            auto migratedClash = [&](const char *act, int key) {
                auto it = actionKey.find(act);
                if (it == actionKey.end() || it->second.key != key)
                    return;
                for (const auto &kv : actionKey)
                    if (kv.first != act && kv.second.key == key)
                    {
                        it->second.key = -1;
                        return;
                    }
            };
            migratedClash("Toggle Cursor", GLFW_KEY_TAB);
            migratedClash("Toggle UI", GLFW_KEY_U);
        }
        for (auto &kb : keybindings)
        {
            auto it = actionKey.find(kb.action);
            if (it != actionKey.end())
            {
                kb.key = it->second.key;
                if (it->second.hasGp && padLayoutCurrent)
                    kb.gpButton = it->second.gpButton;
            }
        }
        // Actions new in this build keep their default key only where no saved binding already uses it (the
        // player's own bindings win).
        for (int ni : {(int)KB_INFO, (int)KB_TRACK, (int)KB_ROLL_LEFT, (int)KB_ROLL_RIGHT})
            if (actionKey.find(keybindings[ni].action) == actionKey.end())
                for (int o = 0; o < (int)keybindings.size(); ++o)
                    if (o != ni && keybindings[o].key >= 0 && keybindings[o].key == keybindings[ni].key)
                        keybindings[ni].key = -1;
    }

    // Photo mode's window (SatelliteSimPhotoWindow.cpp): kept as loaded until the window is first opened (a file
    // without the block leaves it "nothing configured"), applied to the live state once it has been.
    if (j.contains("photo"))
        photoPrefsLoad(j["photo"], isPatch);

    if (j.contains("constellations"))
    {
        std::unordered_map<std::string, const nlohmann::json *> byName;
        for (const auto &jc : j["constellations"])
            if (jc.contains("name"))
                byName[jc["name"].get<std::string>()] = &jc;
        // (the definitions too: the roster sets' entries live only there until their set is flown)
        for (std::vector<ConstellationConfig> *list : {&constellations, &constellationDefs})
            for (auto &c : *list)
            {
                auto it = byName.find(c.name);
                if (it != byName.end())
                {
                    c.enabled = it->second->value("enabled", c.enabled);
                    c.highlight = it->second->value("highlight", c.highlight);
                    c.orbitLines = it->second->value("orbits", c.orbitLines);
                }
            }
    }
    if (j.contains("constellations_ui") && j["constellations_ui"].is_object())
    {
        const auto &cu = j["constellations_ui"];
        if (cu.contains("groups_open") && cu["groups_open"].is_object())
            for (auto it = cu["groups_open"].begin(); it != cu["groups_open"].end(); ++it)
                if (it.value().is_boolean())
                    constGroupOpen_[it.key()] = it.value().get<bool>();
        if (cu.contains("list_filter") && cu["list_filter"].is_string())
            constListFilter_ = cu["list_filter"].get<std::string>().substr(0, 48);
        if (cu.contains("list_open") && cu["list_open"].is_string())
        {
            const std::string nm = cu["list_open"].get<std::string>();
            constListOpen_ = -1;
            for (size_t c = 0; c < constellations.size(); ++c)
                if (!nm.empty() && constellations[c].name == nm)
                    constListOpen_ = (int)c;
        }
    }

    if (j.contains("kessler") && j["kessler"].is_object())
    {
        const auto &kj = j["kessler"];
        const bool e0 = kesslerEnabled;
        const float r0 = kesslerRateMult, a0 = kesslerAvoidance, h0 = kesslerHorizonYears;
        kesslerEnabled = !phone::active() && kj.value("enabled", kesslerEnabled);
        kesslerRateMult = settingClamp(kj.value("rate_multiplier", kesslerRateMult), 0.0f, 1000.0f);
        kesslerAvoidance = settingClamp(kj.value("avoidance", kesslerAvoidance), 0.0f, 1.0f);
        kesslerHorizonYears = settingClamp(kj.value("horizon_years", kesslerHorizonYears), 1.0f, 200.0f);
        kesslerDustGain = settingClamp(kj.value("dust_gain", kesslerDustGain), 0.0f, 100000.0f);
        kesslerCollisionCloseup = kj.value("collision_closeup", kesslerCollisionCloseup);
        kesslerDustJets = kj.value("dust_jets", kesslerDustJets);
        kesslerDustRingsOn = kj.value("dust_rings", kesslerDustRingsOn);
        kesslerDustRingGain = kj.value("dust_ring_gain", kesslerDustRingGain);
        kesslerSmallReGain = settingClamp(kj.value("small_reentry_gain", kesslerSmallReGain), 0.0f, 10000.0f);
        kesslerFireColor = settingClamp(kj.value("fireball_colors", kesslerFireColor), 0.0f, 1.0f);
        kesslerSnapshots = kj.value("snapshots", kesslerSnapshots); // (2026-10-29: world snapshots in the user cache)
        // Applied at launch; a later change (a harness `set`, a snapshot's settings) re-simulates next frame.
        if (kInitDone && (e0 != kesslerEnabled || r0 != kesslerRateMult || a0 != kesslerAvoidance || h0 != kesslerHorizonYears))
            kRestartPending = true;
    }

    if (j.contains("refraction") && j["refraction"].is_object())
    {
        // Refraction, mirages and turbulence (2026-10-26, SatelliteSimRefraction.cpp): a change rebuilds the table.
        const auto &rj = j["refraction"];
        refrEnabled = rj.value("enabled", refrEnabled);
        refrMirage = settingClamp(rj.value("mirage", refrMirage), 0.0f, 5.0f);
        refrTurbulence = settingClamp(rj.value("turbulence", refrTurbulence), 0.0f, 20.0f);
        refrDispersion = settingClamp(rj.value("dispersion", refrDispersion), 0.0f, 10.0f);
        turbCellSize = settingClamp(rj.value("cell_size", turbCellSize), 0.25f, 4.0f);
        turbSpeed = settingClamp(rj.value("speed", turbSpeed), 0.0f, 4.0f);
        sunDiscGain = settingClamp(rj.value("sun_disc_gain", sunDiscGain), 0.0f, 10.0f);
        furySpotMsh = settingClamp(rj.value("fury_spot_msh", furySpotMsh), 100.0f, 40000.0f);
        refrForceDt = rj.value("force_sea_air_dt", refrForceDt);
        refrForceInvZ = rj.value("force_inversion_m", refrForceInvZ);
        refrForceInvDT = rj.value("force_inversion_dt", refrForceInvDT);
        refrForceInvDz = settingClamp(rj.value("force_inversion_dz", refrForceInvDz), 0.5f, 500.0f);
        refrLastStart = {};   // rebuild now
    }

    if (j.contains("moon_bases") && j["moon_bases"].is_object())
    {
        // The lunar bases' solar-array glints (2026-10-27, SatelliteSimMoonBases.cpp). A change of the jitter or the
        // limit re-runs the sky-event search.
        const auto &mj = j["moon_bases"];
        const float j0 = moonBaseJitter, l0 = moonBaseMagLimit;
        moonBaseGlints = mj.value("enabled", moonBaseGlints);
        moonBaseJitter = settingClamp(mj.value("tilt_jitter_scale", moonBaseJitter), 0.0f, 5.0f);
        moonBaseMagLimit = settingClamp(mj.value("event_mag_limit", moonBaseMagLimit), -10.0f, 12.0f);
        if (j0 != moonBaseJitter || l0 != moonBaseMagLimit) skScanBase = -1e300;
    }

    if (j.contains("meteors") && j["meteors"].is_object())
    {
        // Meteor showers (2026-10-27, SatelliteSimMeteors.cpp).
        const auto &mj = j["meteors"];
        meteorsEnabled = mj.value("enabled", meteorsEnabled);
        meteorRateGain = settingClamp(mj.value("rate", meteorRateGain), 0.0f, 100.0f);
        meteorFireballGain = settingClamp(mj.value("fireball_rate", meteorFireballGain), 0.0f, 100.0f);
        meteorTrainDuration = settingClamp(mj.value("train_duration", meteorTrainDuration), 0.0f, 10.0f);
        meteorTimelapse = mj.value("timelapse", meteorTimelapse);
        meteorTimelapseExposureS = settingClamp(mj.value("timelapse_exposure_s", meteorTimelapseExposureS), 0.1f, 600.0f);
        meteorTimelapseHeadCap = mj.value("timelapse_head_cap", meteorTimelapseHeadCap);
    }

    if (j.contains("comets") && j["comets"].is_object())
    {
        // Comets (2026-10-27, SatelliteSimComets.cpp). The minor comets change the catalog and the sky-event search.
        const auto &cj = j["comets"];
        const bool m0 = cometsMinor;
        cometsEnabled = cj.value("enabled", cometsEnabled);
        cometsMinor = cj.value("minor", cometsMinor);
        cometTailsEnabled = cj.value("tails", cometTailsEnabled);
        cometTailGain = settingClamp(cj.value("tail_gain", cometTailGain), 0.0f, 100.0f);
        cometTailGainDisplay = settingClamp(cj.value("display_gain", cometTailGainDisplay), 0.0f, 100.0f);
        cometParticlesSync = cj.value("particles_sync", cometParticlesSync);
        cometTailCull = cj.value("tail_cull", cometTailCull);
        cometTailDetail = settingClamp(cj.value("tail_detail", cometTailDetail), 0.0f, 4.0f);
        cometTailDebug = cj.value("tail_debug", cometTailDebug);
        cometFieldFloorPx = settingClamp(cj.value("field_floor_px", cometFieldFloorPx), 0.0f, 2.0f);
        if (m0 != cometsMinor)
        {
            cometsCatalogT = -1e300;
            skScanBase = -1e300;
        }
    }

    if (j.contains("stars") && j["stars"].is_object())
    {
        // The stars (2026-10-27, SatelliteSimStars.cpp): faint stars only under dark skies, the 2041 supernova.
        const auto &sj = j["stars"];
        const bool sn0 = supernovaEnabled;
        starSkyLimit = sj.value("sky_limit", starSkyLimit);
        starLimitBoost = settingClamp(sj.value("limit_boost", starLimitBoost), -2.0f, 3.0f);
        starDarkExtraMag = settingClamp(sj.value("dark_sky_extra", starDarkExtraMag), 0.0f, 3.0f);
        supernovaEnabled = sj.value("supernova", supernovaEnabled);
        betelgeuseVariable = sj.value("betelgeuse_variable", betelgeuseVariable);
        if (sn0 != supernovaEnabled) skScanBase = -1e300;
    }
    if (j.contains("sky_events") && j["sky_events"].is_object())
        eventWinEnabled = j["sky_events"].value("windows", eventWinEnabled); // the event windows (SatelliteSimEventWindows.cpp)

    if (j.contains("launches") && j["launches"].is_object())
    {
        const auto &lj = j["launches"];
        launchesEnabled = lj.value("enabled", launchesEnabled);
        launchLifeScale = settingClamp(lj.value("life_scale", launchLifeScale), 0.1f, 20.0f);
        launchPlumeGain = settingClamp(lj.value("plume_gain", launchPlumeGain), 0.0f, 100.0f);
        plumeBricksOn = lj.value("plume_bricks", plumeBricksOn);
        plumeShellOn = lj.value("plume_shell", plumeShellOn);
        plumeBrickLobes = settingClamp(lj.value("plume_brick_lobes", plumeBrickLobes), 0.0f, 4.0f);
        plumeIridescence = settingClamp(lj.value("plume_iridescence", plumeIridescence), 0.0f, 4.0f);
        plumeMieOn = lj.value("plume_mie", plumeMieOn);
        nlcOn = lj.value("nlc", nlcOn);
        nlcFibres = settingClamp(lj.value("nlc_fibres", nlcFibres), 0.0f, 2.0f);
        launchRocketGain = settingClamp(lj.value("rocket_gain", launchRocketGain), 0.0f, 100.0f);
        engineLightGain = settingClamp(lj.value("engine_light_gain", engineLightGain), 0.0f, 100.0f);
        engineLightVolume = lj.value("engine_light_volume", engineLightVolume);
        launchPlumeBright = settingClamp(lj.value("plume_brightness", launchPlumeBright), 0.0f, 100.0f);
        launchPlumeWidth = settingClamp(lj.value("plume_width", launchPlumeWidth), 0.05f, 20.0f);
        launchPlumeBillows = settingClamp(lj.value("plume_billows", launchPlumeBillows), 0.0f, 10.0f);
        launchPlumeGrowth = settingClamp(lj.value("plume_growth", launchPlumeGrowth), 0.0f, 20.0f);
        launchPlumeDispersal = settingClamp(lj.value("plume_dispersal", launchPlumeDispersal), 0.0f, 20.0f);
        launchPlumeCoverMax = settingClamp(lj.value("plume_cover_max", launchPlumeCoverMax), 0.0f, 1000.0f);
        launchOrbitVent = settingClamp(lj.value("orbit_vent", launchOrbitVent), 0.0f, 20.0f);
        launchVentRimLod = lj.value("vent_rim_lod", launchVentRimLod);
        launchStreakCount = settingClamp(lj.value("jelly_streak_count", launchStreakCount), 0.0f, 12.0f);
        launchStreakBright = settingClamp(lj.value("jelly_streak_brightness", launchStreakBright), 0.0f, 5.0f);
        launchStreakSpread = settingClamp(lj.value("jelly_streak_spread", launchStreakSpread), 0.0f, 5.0f);
        launchStreakLengthS = settingClamp(lj.value("jelly_streak_length_s", launchStreakLengthS), 2.0f, 240.0f);
        launchStreakDiffusion = settingClamp(lj.value("jelly_streak_diffusion", launchStreakDiffusion), 0.0f, 10.0f);
        launchNucleusBright = settingClamp(lj.value("jelly_nucleus_brightness", launchNucleusBright), 0.0f, 10.0f);
        launchStagingCloud = settingClamp(lj.value("jelly_staging_cloud", launchStagingCloud), 0.0f, 5.0f);
        launchGroundCloudGain = settingClamp(lj.value("ground_cloud_gain", launchGroundCloudGain), 0.0f, 100.0f);
        launchAfterStorm = settingClamp(lj.value("after_storm", launchAfterStorm), 0, 1);
        launchPadGraphics = lj.value("pad_graphics", launchPadGraphics);
        launchDeployEra = lj.value("deployment_era", launchDeployEra);
        launchEraBenchmarkShells = lj.value("era_benchmark_shells", launchEraBenchmarkShells);
    }

    if (j.contains("orbit_lines") && j["orbit_lines"].is_object())
    {
        const auto &oj = j["orbit_lines"];
        orbitShowTerminator = oj.value("terminator", orbitShowTerminator);
        orbitShowEquator = oj.value("equator", orbitShowEquator);
        orbitReferenceAltKm = settingClamp(oj.value("reference_alt_km", orbitReferenceAltKm), 0.0f, 40000.0f);
        orbitLineWidthPx = settingClamp(oj.value("width_px", orbitLineWidthPx), 1.0f, 8.0f);
        orbitLineOpacity = settingClamp(oj.value("opacity", orbitLineOpacity), 0.0f, 1.0f);
    }

    if (j.contains("planets"))
    {
        auto &pj = j["planets"];
        showPlanets = pj.value("show_planets", showPlanets);
        planetDiscs = pj.value("resolved_discs", planetDiscs);
        planetDiscGain = settingClamp(pj.value("disc_gain", planetDiscGain), 0.1f, 10.0f);
        if (pj.contains("list"))
        {
            std::unordered_map<std::string, const nlohmann::json *> byName;
            for (const auto &jp : pj["list"])
                if (jp.contains("name"))
                    byName[jp["name"].get<std::string>()] = &jp;
            for (int pi = 0; pi < kPlanetCount; ++pi)
            {
                auto it = byName.find(kPlanetNames[pi]);
                if (it != byName.end())
                    planetEnabled[pi] = it->second->value("enabled", planetEnabled[pi]);
            }
        }
    }

    // Clouds v2 (.plans/CLOUDS_V2_PLAN.md). Not schema-gated: a new section, and "enabled" is a
    // choice between renderers, not a graphics-tuning value a schema bump should reset.
    if (j.contains("clouds_v2"))
    {
        auto &c = j["clouds_v2"];
        cv2Coverage = c.value("coverage", cv2Coverage);
        cv2Density = c.value("density", cv2Density);
        cv2Detail = c.value("detail", cv2Detail);
        cv2AmbientGain = c.value("ambient_gain", cv2AmbientGain);
        cv2SunGain = c.value("sun_gain", cv2SunGain);
        cv2BounceGain = c.value("bounce_gain", cv2BounceGain);
        cv2Powder = c.value("powder", cv2Powder);
        cv2HistoryWeight = settingClamp(c.value("history_weight", cv2HistoryWeight), 0.02f, 0.15f);
        // Capped at 0.5 (review 8): at 1.0 a moving view showed this frame's quarter-grid rays raw (2x2 blocks,
        // "wood grain"); at most half of this frame keeps a temporal smear the clamp box bounds.
        cv2HistoryWeightMoving = settingClamp(c.value("history_weight_moving", cv2HistoryWeightMoving), 0.05f, 0.5f);
        cv2LightLenM = c.value("light_len_m", cv2LightLenM);
        cv2LightSteps = c.value("light_steps", cv2LightSteps);
        cv2LightLodFootprintM = c.value("light_lod_footprint_m", cv2LightLodFootprintM);
        cv2LightningRate = c.value("lightning_rate", cv2LightningRate);
        cv2LightningGlow = c.value("lightning_glow", cv2LightningGlow);
        cv2LightningBolt = c.value("lightning_bolt", cv2LightningBolt);
        cv2LightningSprites = c.value("lightning_sprites", cv2LightningSprites);
        cv2CbFill = c.value("cb_fill", cv2CbFill);
        cv2CbCumulusVar = c.value("cb_cumulus_variation", cv2CbCumulusVar);
        cv2EvoWindMps = c.value("evo_wind_mps", cv2EvoWindMps);
        stormObjects = c.value("storm_objects", stormObjects);
        stormFrequency = settingClamp(c.value("storm_frequency", stormFrequency), 0.0f, 10.0f);
        stormLifeScale = settingClamp(c.value("storm_life", stormLifeScale), 0.1f, 5.0f);
        stormAnvilFormMin = settingClamp(c.value("storm_anvil_form_min", stormAnvilFormMin), 1.0f, 240.0f);
        stormTowerRiseMin = settingClamp(c.value("storm_tower_rise_min", stormTowerRiseMin), 0.0f, 120.0f);
        stormAnvilDecayMin = settingClamp(c.value("storm_anvil_decay_min", stormAnvilDecayMin), 1.0f, 240.0f);
        stormSingleAnvils = settingClamp(c.value("storm_single_anvils", stormSingleAnvils), 0.0f, 2.0f);
        stormComplexGap = settingClamp(c.value("storm_complex_gap", stormComplexGap), 0.0f, 8.0f);
        stormCloudField = settingClamp(c.value("storm_field", stormCloudField), 0.0f, 3.0f);
        stormMoat = settingClamp(c.value("storm_moat", stormMoat), 0.0f, 3.0f);
        stormMoatWidthKm = settingClamp(c.value("storm_moat_width_km", stormMoatWidthKm), 0.0f, 60.0f);
        stormMoatFeather = settingClamp(c.value("storm_moat_feather", stormMoatFeather), 0.0f, 1.0f);
        stormMoatFrequency = settingClamp(c.value("storm_moat_frequency", stormMoatFrequency), 0.0f, 1.0f);
        stormTowerHeight = settingClamp(c.value("storm_tower_height", stormTowerHeight), 0.2f, 1.0f);
        stormFullness = settingClamp(c.value("storm_fullness", stormFullness), 0.0f, 1.0f);
        stormOverhang = settingClamp(c.value("storm_overhang", stormOverhang), 0.0f, 1.0f);
        stormPuffiness = settingClamp(c.value("storm_puffiness", stormPuffiness), 0.0f, 2.0f);
        stormBillowLobes = settingClamp(c.value("storm_billow_lobes", stormBillowLobes), 0.0f, 4.0f);
        cv2ZeroCoverFade = settingClamp(c.value("zero_cover_fade", cv2ZeroCoverFade), 0.0f, 0.5f);
        stormArmCirrus = settingClamp(c.value("storm_arm_cirrus", stormArmCirrus), 0.0f, 3.0f);
        stormCycArms = settingClamp(c.value("storm_cyc_arms", stormCycArms), 0.0f, 6.0f);
        stormCycTightness = settingClamp(c.value("storm_cyc_tightness", stormCycTightness), 0.25f, 4.0f);
        stormCycArmSpeed = settingClamp(c.value("storm_cyc_arm_speed", stormCycArmSpeed), 0.0f, 10.0f);
        stormCycMinorSwirls = settingClamp(c.value("storm_cyc_minor_swirls", stormCycMinorSwirls), 0.0f, 2.0f);
        stormCycDeckSpiral = settingClamp(c.value("storm_cyc_deck_spiral", stormCycDeckSpiral), 0.0f, 1.0f);
        cv2StormMass = settingClamp(c.value("storm_mass", cv2StormMass), 0.0f, 1.0f);
        cv2HurrSheetSwirl = settingClamp(c.value("hurricane_sheet_swirl", cv2HurrSheetSwirl), 0.0f, 1.0f);
        cv2HurrEyewall = settingClamp(c.value("hurricane_eyewall", cv2HurrEyewall), 0.0f, 1.0f);
        cv2HurrFill = settingClamp(c.value("hurricane_fill", cv2HurrFill), 0.0f, 1.0f);
        cv2HurrSmooth = settingClamp(c.value("hurricane_smoothing", cv2HurrSmooth), 0.0f, 1.0f);
        cv2HurrEyeCloud = settingClamp(c.value("hurricane_eye_cloud", cv2HurrEyeCloud), 0.0f, 1.0f);
        cv2HurrRotation = settingClamp(c.value("hurricane_rotation", cv2HurrRotation), 0.0f, 2.0f);
        cv2HurrFlowTurns = settingClamp(c.value("hurricane_flow_turns", cv2HurrFlowTurns), 0.1f, 3.0f);
        cv2HurrFlowBlend = settingClamp(c.value("hurricane_flow_blend", cv2HurrFlowBlend), 0.02f, 0.45f);
        stormCycOutflow = settingClamp(c.value("storm_cyc_outflow", stormCycOutflow), 0.0f, 3.0f);
        stormCycStreaks = settingClamp(c.value("storm_cyc_streaks", stormCycStreaks), 0.0f, 1.0f);
        stormCycSpiralAB = c.value("storm_cyc_spiral", stormCycSpiralAB);
        stormIndexTight = c.value("storm_index_tight", stormIndexTight);
        stormShieldBinsAB = c.value("storm_shield_bins_ab", stormShieldBinsAB);
        wildfireRate = settingClamp(c.value("wildfire_rate", wildfireRate), 0.0f, 10.0f); // (not the old "wildfires": off once)
        wildfireSmoke = settingClamp(c.value("wildfire_smoke", wildfireSmoke), 0.0f, 5.0f);
        wildfireLight = settingClamp(c.value("wildfire_light", wildfireLight), 0.0f, 5.0f);
        wildfireSmokeBright = settingClamp(c.value("wildfire_smoke_brightness", wildfireSmokeBright), 0.0f, 5.0f);
        wildfireSmokeTint = settingClamp(c.value("wildfire_smoke_tint", wildfireSmokeTint), -1.0f, 1.0f);
        wildfireSmokeSpread = settingClamp(c.value("wildfire_smoke_spread", wildfireSmokeSpread), 0.25f, 4.0f);
        wildfireSmokeAlloc = c.value("wildfire_smoke_alloc", wildfireSmokeAlloc);
        wildfireScars = c.value("wildfire_scars", wildfireScars);
        wildfireDebug = c.value("wildfire_debug", wildfireDebug);
        wildfireSmokeCurtain = c.value("wildfire_smoke_curtain", wildfireSmokeCurtain);
        wildfireFlameBand = c.value("wildfire_flame_band", wildfireFlameBand);
        wildfireSmokeSpectral = settingClamp(c.value("wildfire_smoke_spectral", wildfireSmokeSpectral), 0.0f, 2.0f);
        wildfireDustShare = c.value("wildfire_dust_share", wildfireDustShare);
        wildfireSmokeLayer = settingClamp(c.value("wildfire_smoke_layer", wildfireSmokeLayer), 0.0f, 5.0f);
        wildfireSmokeLayerSpreadKm = settingClamp(c.value("wildfire_smoke_layer_spread_km", wildfireSmokeLayerSpreadKm), 0.0f, 1000.0f);
        haboobGain = settingClamp(c.value("haboobs", haboobGain), 0.0f, 5.0f);
        haboobField = c.value("haboob_field", haboobField);
        stormComplexes = settingClamp(c.value("storm_complexes", stormComplexes), 0.0f, 10.0f);
        stormCyclones = settingClamp(c.value("storm_cyclones", stormCyclones), 0.0f, 10.0f);
        stormSurge = settingClamp(c.value("storm_surge", stormSurge), 0.0f, 2.0f);
        cv2EvoGrowth = c.value("evo_growth", cv2EvoGrowth);
        cv2EvoWindowH = c.value("evo_window_h", cv2EvoWindowH);
        cv2EvoDiurnal = c.value("evo_diurnal", cv2EvoDiurnal);
        cv2HalfRateMoving = c.value("half_rate_moving", cv2HalfRateMoving);
        cv2AdaptiveRate = c.value("adaptive_rate", cv2AdaptiveRate);
        cv2FogAmount = c.value("fog_amount", cv2FogAmount);
        cv2FogDepthM = c.value("fog_depth_m", cv2FogDepthM);
        cv2FogDensity = c.value("fog_density", cv2FogDensity);
        cv2DustAmount = c.value("dust_amount", cv2DustAmount);
        cv2DustHeightM = c.value("dust_height_m", cv2DustHeightM);
        cv2DustDensity = c.value("dust_density", cv2DustDensity);
        cv2IceFogAmount = c.value("ice_fog_amount", cv2IceFogAmount);
        cv2IceFogDensity = c.value("ice_fog_density", cv2IceFogDensity);
        cv2AdaptiveParallaxPx = c.value("adaptive_parallax_px", cv2AdaptiveParallaxPx);
        cv2Godrays = settingClamp(c.value("godrays", cv2Godrays), 0.0f, 1.0f);   // (it ran to 3 while it scaled the old light volume)
        cv2MiePhase = c.value("mie_phase", cv2MiePhase);
        cv2GodrayFroxels = c.value("godray_froxels", cv2GodrayFroxels);
        cv2NearCirrusStride = settingClamp(c.value("near_cirrus_stride", cv2NearCirrusStride), 1.0f, 4.0f);
        cv2GodrayReads = settingClamp(c.value("godray_reads", cv2GodrayReads), 2.0f, 8.0f);
        cv2SkyAp = settingClamp(c.value("sky_ap", cv2SkyAp), 0.0f, 1.0f);
        cv2SkyApBandDeg = settingClamp(c.value("sky_ap_band_deg", cv2SkyApBandDeg), 0.0f, 10.0f);
        cv2SkyApBandSteps = settingClamp(c.value("sky_ap_band_steps", cv2SkyApBandSteps), 1.0f, 16.0f);
        cv2SkyApLimb = settingClamp(c.value("sky_ap_limb", cv2SkyApLimb), 0.0f, 1.0f);
        cv2MarchStages = settingClamp(c.value("march_stages", cv2MarchStages), 0.0f, 1.0f);
        cv2PassOverlap = settingClamp(c.value("pass_overlap", cv2PassOverlap), 0.0f, 1.0f);
        cv2MarchMb = settingClamp(c.value("march_mb", cv2MarchMb), 0.0f, 1024.0f);
        cv2SmoothTiles = settingClamp(c.value("smooth_tiles", cv2SmoothTiles), 0.0f, 1.0f);
        cv2SmoothTileThresh = settingClamp(c.value("smooth_tile_threshold", cv2SmoothTileThresh), 0.5f, 32.0f);
        cv2TerrainGodrays = settingClamp(c.value("terrain_godrays", cv2TerrainGodrays), 0.0f, 1.0f);
        cv2MieOptics = c.value("mie_optics", cv2MieOptics);
        // "shape_lobes" (2026-11-04) replaced the 0/1 "shape_caps": a new key, so the billows (2) are on for settings saved
        // with caps on. The old key is not read.
        cv2ShapeCaps = settingClamp(c.value("shape_lobes", cv2ShapeCaps), 0.0f, 2.0f);
        cv2DropletReffUm = c.value("droplet_reff_um", cv2DropletReffUm);
        cv2CdcSkip = c.value("cdc_skip", cv2CdcSkip);
        cv2DeepLightT = settingClamp(c.value("deep_light_t", cv2DeepLightT), 0.0f, 0.5f);
        cv2OpacityStopT = settingClamp(c.value("opacity_stop_t", cv2OpacityStopT), 0.0f, 0.2f);
        cv2CdcBudget = c.value("cdc_budget", cv2CdcBudget);
        cv2CdcFp = c.value("cdc_fp", cv2CdcFp);
        cv2CdcBaseBand = c.value("cdc_base_band", cv2CdcBaseBand);
        cv2CdcMaxLevel = c.value("cdc_max_level", cv2CdcMaxLevel);
        cv2CdcMaxRate = c.value("cdc_max_rate", cv2CdcMaxRate);
        cv2CdcMotionGuard = c.value("cdc_motion_guard", cv2CdcMotionGuard);
        cv2CdcMotionLowFrac = c.value("cdc_motion_low_frac", cv2CdcMotionLowFrac);
        cv2CdcMotionLowEpoch = c.value("cdc_motion_low_epoch", cv2CdcMotionLowEpoch);
        cv2CdcMotionLowMaxM = c.value("cdc_motion_low_max_m", cv2CdcMotionLowMaxM);
        cv2StormUnified = c.value("storm_unified", cv2StormUnified);
        stormModel = std::round(settingClamp(c.value("storm_model", stormModel), 0.0f, 3.0f));
        stormTurretPace = settingClamp(c.value("storm_turret_pace", stormTurretPace), 0.1f, 5.0f);
        stormTurretSize = settingClamp(c.value("storm_turret_size", stormTurretSize), 0.5f, 2.0f);
        stormMapRegions = settingClamp(c.value("storm_map_regions", stormMapRegions), 0.0f, 2.0f);
        stormMapRows = settingClamp(c.value("storm_map_rows", stormMapRows), 0.0f, 64.0f);
        cv2StormUnifiedScaleM = settingClamp(c.value("storm_unified_scale_m", cv2StormUnifiedScaleM), 200.0f, 50000.0f);
        cv2StormUnifiedRampM = settingClamp(c.value("storm_unified_ramp_m", cv2StormUnifiedRampM), 20.0f, 5000.0f);
        cv2StormUnifiedLobes = settingClamp(c.value("storm_unified_lobes", cv2StormUnifiedLobes), 0.0f, 4.0f);
        cv2AnvilFibres = settingClamp(c.value("anvil_fibres", cv2AnvilFibres), 0.0f, 2.0f);
        cv2AnvilFibreAlongKm = settingClamp(c.value("anvil_fibre_along_km", cv2AnvilFibreAlongKm), 2.0f, 400.0f);
        cv2AnvilFibreAcrossM = settingClamp(c.value("anvil_fibre_across_m", cv2AnvilFibreAcrossM), 100.0f, 20000.0f);
        cv2StormBubbles = settingClamp(c.value("storm_bubbles", cv2StormBubbles), 0.0f, 2.0f);
        cv2AnvilErosion = settingClamp(c.value("anvil_erosion", cv2AnvilErosion), 0.0f, 1.0f);
        cv2AnvilLidLobes = settingClamp(c.value("anvil_lid_lobes", cv2AnvilLidLobes), 0.0f, 1.0f);
        cv2AnvilUnderLobes = settingClamp(c.value("anvil_under_lobes", cv2AnvilUnderLobes), 0.0f, 1.5f);
        cv2EyeHeightNow = c.value("eye_height_now", cv2EyeHeightNow);
        cv2SunVolumeOn = c.value("sun_volume", cv2SunVolumeOn);
        cv2NightVolumeOn = c.value("night_volume", cv2NightVolumeOn);
        cv2BeamVolOn = c.value("beam_volume", cv2BeamVolOn);
        cv2SunVolumeMaxStepS = settingClamp(c.value("sun_volume_max_step_s", cv2SunVolumeMaxStepS), 0.01f, 1e6f);
        cv2SunVolumeTimelapse = c.value("sun_volume_timelapse", cv2SunVolumeTimelapse);
        cv2GridSnap = c.value("grid_snap", cv2GridSnap);
        cv2ReprojWindVertical = settingClamp(c.value("reproj_wind_vertical", cv2ReprojWindVertical), 0.0f, 1.0f);
        cv2CdcLight = c.value("cdc_light", cv2CdcLight);
        cv2CdcLightLevels = c.value("cdc_light_levels", cv2CdcLightLevels);
        cv2CdcNearM = c.value("cdc_near_m", cv2CdcNearM);
        cv2FullRes = c.value("full_res", cv2FullRes);
        cv2FullResMovingMode = std::clamp(c.value("full_res_moving_mode", cv2FullResMovingMode), 0.0f, 2.0f);
        cv2SparseBlock = std::clamp(c.value("sparse_block", cv2SparseBlock), 2.0f, 4.0f);
        cv2SparseBlockStill = std::clamp(c.value("sparse_block_still", cv2SparseBlockStill), 2.0f, 4.0f);
        cv2SparseBlockOrbit = std::clamp(c.value("sparse_block_orbit", cv2SparseBlockOrbit), 2.0f, 4.0f);
        cv2SparseBlockOrbitMoving = std::clamp(c.value("sparse_block_orbit_moving", cv2SparseBlockOrbitMoving), 0.0f, 1.0f);
        cv2OrbitGate = std::clamp(c.value("orbit_gate", cv2OrbitGate), 0.0f, 1.0f);
        cv2OrbitTurnPxS = std::clamp(c.value("orbit_turn_px_s", cv2OrbitTurnPxS), 0.0f, 100000.0f);
        cv2OrbitTurnPxFrame = std::clamp(c.value("orbit_turn_px_frame", cv2OrbitTurnPxFrame), 0.0f, 10000.0f);
        cv2OrbitBurstPx = std::clamp(c.value("orbit_burst_px", cv2OrbitBurstPx), 0.0f, 10000.0f);
        cv2OrbitWaitS = std::clamp(c.value("orbit_wait_s", cv2OrbitWaitS), 0.0f, 30.0f);
        cv2OrbitWaitFrames = std::clamp(c.value("orbit_wait_frames", cv2OrbitWaitFrames), 1.0f, 1000.0f);
        cv2OrbitJumpFrames = std::clamp(c.value("orbit_jump_frames", cv2OrbitJumpFrames), 1.0f, 1000.0f);
        cv2OrbitJumpS = std::clamp(c.value("orbit_jump_s", cv2OrbitJumpS), 0.0f, 30.0f);
        cv2OrbitZoomFrames = std::clamp(c.value("orbit_zoom_frames", cv2OrbitZoomFrames), 1.0f, 1000.0f);
        cv2OrbitTurnAccum = std::clamp(c.value("orbit_turn_accum", cv2OrbitTurnAccum), 0.0f, 256.0f);
        cv2HistoryJumpFrac = std::clamp(c.value("history_jump_frac", cv2HistoryJumpFrac), 0.0f, 1.0f);
        cv2HistoryTimeJumpS = std::clamp(c.value("history_time_jump_s", cv2HistoryTimeJumpS), 0.0f, 600.0f);
        cv2FarLayerMinBlend = std::clamp(c.value("far_layer_min_share", cv2FarLayerMinBlend), 0.0f, 0.5f);
        cv2CdcFarExpiry = std::clamp(c.value("cdc_far_expiry", cv2CdcFarExpiry), 0.0f, 1.0f);
        cv2SeaReflMarch = std::clamp(c.value("sea_refl_march", cv2SeaReflMarch), 0.0f, 1.0f);
        cv2SmoothMoving = std::clamp(c.value("smooth_moving", cv2SmoothMoving), 0.0f, 2.0f);
        cv2HistDepthTest = std::clamp(c.value("history_depth_test", cv2HistDepthTest), 0.0f, 1.0f);
        cv2ShadowRing1CellM = c.value("shadow_ring1_cell_m", cv2ShadowRing1CellM);
        cv2SmallCumulus = c.value("small_cumulus", cv2SmallCumulus);
        cv2ErosionVar = c.value("erosion_variation", cv2ErosionVar);
        cv2LobeVar = c.value("lobe_variation", cv2LobeVar);
        cv2CuHeightVar = c.value("cumulus_height_variation", cv2CuHeightVar);
        cv2CuBreakup = c.value("cumulus_breakup", cv2CuBreakup);
        cv2CuHeadroom = c.value("cumulus_top_headroom", cv2CuHeadroom);
        cv2CuFineLobes = c.value("storm_cumulus_fine_lobes", cv2CuFineLobes);
        cv2CbFineLobes = c.value("cb_fine_lobes", cv2CbFineLobes);
        cv2CuWisps = c.value("cumulus_wisps", cv2CuWisps);
        cv2CuShreds = c.value("cumulus_shreds", cv2CuShreds);
        cv2NatBases = c.value("natural_bases", cv2NatBases);
        cv2CuCluster = c.value("cumulus_clustering", cv2CuCluster);
        cv2AsVeil = c.value("altostratus_veil", cv2AsVeil);
        cv2CuTurrets = c.value("cumulus_turrets", cv2CuTurrets);
        cv2CuTurretStretch = c.value("cumulus_turret_stretch", cv2CuTurretStretch);
        cv2CuTurretLean = c.value("cumulus_turret_lean", cv2CuTurretLean);
        cv2CuTurretSkew = c.value("cumulus_turret_skew", cv2CuTurretSkew);
        cv2CuBody = c.value("cumulus_body", cv2CuBody);
        cv2CuEdge = c.value("cumulus_edge", cv2CuEdge);
        cv2CuShowerCells = c.value("showers_as_cells", cv2CuShowerCells);
        cv2CuShowerCores = c.value("showers_from_cores", cv2CuShowerCores);
        cv2CuBubbles = c.value("cumulus_bubbles", cv2CuBubbles);
        cv2CirrusFibres = settingClamp(c.value("cirrus_fibres", cv2CirrusFibres), 0.0f, 2.0f);
        cv2CirrusHooks = settingClamp(c.value("cirrus_hooks", cv2CirrusHooks), 0.0f, 2.0f);
        cv2BaseLcl = settingClamp(c.value("base_lcl", cv2BaseLcl), 0.0f, 2.0f);
        cv2BaseCellM = settingClamp(c.value("base_cell_m", cv2BaseCellM), 0.0f, 400.0f);
        cv2BaseRegional = settingClamp(c.value("base_regional", cv2BaseRegional), 0.0f, 2.0f);
        // ("fractus" in an older file is ignored: the feature was removed 2026-11-18.)
        cv2MidWisps = settingClamp(c.value("mid_wisps", cv2MidWisps), 0.0f, 2.0f);
        cv2OroAmount = settingClamp(c.value("oro_amount", cv2OroAmount), 0.0f, 2.0f);
        cv2OroWindMps = settingClamp(c.value("oro_wind_mps", cv2OroWindMps), 0.0f, 40.0f);
        cv2OroWindDirDeg = settingClamp(c.value("oro_wind_dir_deg", cv2OroWindDirDeg), -1.0f, 360.0f);
        cv2OroMoist = settingClamp(c.value("oro_moist", cv2OroMoist), 0.0f, 1.0f);
        cv2CuBubbleGain = c.value("cumulus_bubble_relief", cv2CuBubbleGain);
        cv2CuBubbleFine = c.value("cumulus_bubble_hierarchy", cv2CuBubbleFine);
        cv2CuBubbleSize = c.value("cumulus_bubble_size", cv2CuBubbleSize);
        cv2CuBubbleBase = c.value("cumulus_bubble_base", cv2CuBubbleBase);
        cv2CuEnvTowers = settingClamp(c.value("cumulus_tower_spread", cv2CuEnvTowers), 0.0f, 0.9f);
        cv2CuCore = settingClamp(c.value("cumulus_core", cv2CuCore), 0.0f, 1.0f);
        cv2CuBubbleWarp = settingClamp(c.value("cumulus_bubble_warp", cv2CuBubbleWarp), 0.0f, 400.0f);
        cv2CuHeadWidth = settingClamp(c.value("cumulus_head_width", cv2CuHeadWidth), 0.0f, 1.0f);
        cv2CuHeaps = settingClamp(c.value("cumulus_heaps", cv2CuHeaps), 0.0f, 1.0f);
        cv2CuHeapDepth = settingClamp(c.value("cumulus_heap_depth", cv2CuHeapDepth), 0.0f, 2.0f);
        cv2SilverLining = c.value("silver_lining", cv2SilverLining);
        cv2CirrusDirWarp = c.value("cirrus_direction_warp", cv2CirrusDirWarp);
        cv2AsDensity = c.value("altostratus_density", cv2AsDensity);
        cv2MidThick = c.value("mid_thickness", cv2MidThick);
        cv2MidShadow = c.value("mid_shadow", cv2MidShadow);
        cv2MidFieldKm = c.value("mid_field_km", cv2MidFieldKm);
        cv2MidCover = c.value("mid_cover_bias", cv2MidCover);
        cv2SampAccum = c.value("sampler_accumulation", cv2SampAccum);
        cv2LightFootprint = c.value("light_sample_footprint", cv2LightFootprint);
        cv2MsOctaves = c.value("ms_octaves", cv2MsOctaves);
        cv2MsModel    = settingClamp(c.value("ms_model", cv2MsModel), 0.0f, 1.0f);
        cv2MsDiffG    = settingClamp(c.value("ms_diffusion_g", cv2MsDiffG), 0.0f, 0.95f);
        cv2MsDiffGain = settingClamp(c.value("ms_diffuse_gain", cv2MsDiffGain), 0.0f, 4.0f);
        cv2MsBackM    = settingClamp(c.value("ms_back_m", cv2MsBackM), 50.0f, 4000.0f);
        cv2DropletPhase  = settingClamp(c.value("droplet_phase", cv2DropletPhase), 0.0f, 1.0f);
        cv2DropletSize   = settingClamp(c.value("droplet_size", cv2DropletSize), 0.5f, 2.0f);
        cv2DropletMsGain = settingClamp(c.value("droplet_ms_gain", cv2DropletMsGain), 0.0f, 4.0f);
        cv2SkyLightModel   = settingClamp(c.value("sky_light_model", cv2SkyLightModel), 0.0f, 1.0f);
        cv2SkyLightGain    = settingClamp(c.value("sky_light_gain", cv2SkyLightGain), 0.0f, 4.0f);
        cv2SkyGroundAlbedo = settingClamp(c.value("sky_ground_albedo", cv2SkyGroundAlbedo), 0.0f, 1.0f);
        cv2SkyLightHue     = settingClamp(c.value("sky_light_hue", cv2SkyLightHue), 0.0f, 1.0f);
        cv2StormFlankFolds = settingClamp(c.value("storm_flank_folds", cv2StormFlankFolds), 0.0f, 1.0f);
        cv2StormIce = settingClamp(c.value("storm_ice", cv2StormIce), 0.0f, 1.0f);
        cv2SkyLightThrough = settingClamp(c.value("sky_light_through", cv2SkyLightThrough), 0.0f, 1.0f);
        cv2SunFarShadow = settingClamp(c.value("low_sun_shadow", cv2SunFarShadow), 0.0f, 1.0f);
        cv2LowSunHaze = settingClamp(c.value("low_sun_haze", cv2LowSunHaze), 0.0f, 1.0f);
        cv2LowSunIce = settingClamp(c.value("low_sun_ice", cv2LowSunIce), 0.0f, 1.0f);
        cv2SkyLightDepth = settingClamp(c.value("sky_light_depth", cv2SkyLightDepth), 0.0f, 1.0f);
        cv2MsSideEscape    = settingClamp(c.value("ms_side_escape", cv2MsSideEscape), 0.0f, 0.4f);
        cv2SkyMs           = settingClamp(c.value("sky_multiple_scattering", cv2SkyMs), 0.0f, 1.0f);
        cv2GroundOvercast  = settingClamp(c.value("ground_overcast", cv2GroundOvercast), 0.0f, 1.0f);
        cv2LobeOcclusion = c.value("lobe_occlusion", cv2LobeOcclusion);
        cv2SampNewSmooth = c.value("sampler_new_smoothing", cv2SampNewSmooth);
        cv2SampClampSd = c.value("sampler_motion_clamp_sd", cv2SampClampSd);
        cv2GodrayRangeKm = c.value("godray_range_km", cv2GodrayRangeKm);
        cv2HazeAloft = settingClamp(c.value("haze_aloft", cv2HazeAloft), 0.0f, 20.0f);
        cv2StepBaseM = c.value("step_base_m", cv2StepBaseM);
        cv2StepGrowth = c.value("step_growth", cv2StepGrowth);
        cv2StepMaxM = c.value("step_max_m", cv2StepMaxM);
        cv2MaxDistKm = c.value("max_dist_km", cv2MaxDistKm);
        cv2DetailLodStartM = c.value("detail_lod_start_m", cv2DetailLodStartM);
        cv2ShapePeriodM = c.value("shape_period_m", cv2ShapePeriodM);
        cv2DetailPeriodM = c.value("detail_period_m", cv2DetailPeriodM);
        cv2CellPeriodM = c.value("cell_period_m", cv2CellPeriodM);
        cv2ClusterPeriodM = c.value("cluster_period_m", cv2ClusterPeriodM);
        cv2MorphOrbit = c.value("morph_orbit", cv2MorphOrbit);
        cv2ImageryShare = settingClamp(c.value("imagery_share", cv2ImageryShare), 0.0f, 1.0f);
        cv2MorphPeriodKm = c.value("morph_period_km", cv2MorphPeriodKm);
        cv2MorphBreakup = c.value("far_sharpness", cv2MorphBreakup);
        cv2FarLayerFromKm = c.value("far_layer_from_km", cv2FarLayerFromKm);
        cv2FarLayerFullKm = c.value("far_layer_full_km", cv2FarLayerFullKm);
        cv2FarKeepStorms = c.value("far_keep_storms", cv2FarKeepStorms);
        cv2FarKeyGain = c.value("far_layer_sun_gain", cv2FarKeyGain);
        cv2FarSkyGain = c.value("far_layer_sky_gain", cv2FarSkyGain);
        cv2FarSlant = c.value("far_layer_slant", cv2FarSlant);
        cv2FarCoverBias = c.value("far_layer_cover_bias", cv2FarCoverBias);
        cv2FarDensity = c.value("far_layer_density", cv2FarDensity);
        cv2FarSoftness = c.value("far_layer_softness", cv2FarSoftness);
        cv2FarLowSun = c.value("far_layer_low_sun", cv2FarLowSun);
        cv2WindMps = c.value("wind_mps", cv2WindMps);
        cv2EdgeSharpness = c.value("edge_sharpness", cv2EdgeSharpness);
        cv2WeatherWarpKm = c.value("weather_warp_km", cv2WeatherWarpKm);
        cv2DebugView = c.value("debug_view", cv2DebugView);
        cv2WxOneFace = c.value("weather_one_face", cv2WxOneFace);
        cv2WxRectBake = c.value("weather_rect_bake", cv2WxRectBake);
        stormEnvAsync = c.value("storm_env_async", stormEnvAsync);
        cv2WxRectMaxShare = c.value("weather_rect_max_share", cv2WxRectMaxShare);
        cv2WxRectMarginDeg = c.value("weather_rect_margin_deg", cv2WxRectMarginDeg);
        cv2WxRectLevels = std::clamp(c.value("weather_rect_levels", cv2WxRectLevels), 0, 9);
        cv2WxTickS = settingClamp(c.value("weather_tick_s", cv2WxTickS), 0.5f, 120.0f);
        cv2CoverClear = c.value("cover_clear", cv2CoverClear);
        cv2CoverFull = c.value("cover_full", cv2CoverFull);
        cv2Wobble = c.value("wobble", cv2Wobble);
        cv2Lean = c.value("lean", cv2Lean);
        cv2InteriorErosion = c.value("interior_erosion", cv2InteriorErosion);
        cv2ColumnEdge = c.value("column_edge", cv2ColumnEdge);
        cv2MoonGain = c.value("moon_gain", cv2MoonGain);
        cv2MsExtinction = c.value("ms_extinction", cv2MsExtinction);
        cv2MsStrength = c.value("ms_strength", cv2MsStrength);
        cv2PhaseG = c.value("phase_g", cv2PhaseG);
        cv2MaxIters = c.value("max_iters", cv2MaxIters);
        cv2FullRateAboveKm = c.value("full_rate_above_km", cv2FullRateAboveKm);
        cv2SparseWhenStill = c.value("sparse_when_still", cv2SparseWhenStill);
        cv2MidAmount = c.value("mid_amount", cv2MidAmount);
        cv2StormScale = c.value("storm_scale", cv2StormScale);
        cv2StormDetail = c.value("storm_erosion", cv2StormDetail);
        cv2Anvil = c.value("anvil", cv2Anvil);
        cv2BaseRoughness = c.value("base_roughness", cv2BaseRoughness);
        cv2HighAmount = c.value("high_amount", cv2HighAmount);
        cv2HighDensity = c.value("high_density", cv2HighDensity);
        cv2CirrusStretch = c.value("cirrus_stretch", cv2CirrusStretch);
        cv2CirrusWindMps = c.value("cirrus_wind_mps", cv2CirrusWindMps);
        cv2CirrusFlowWindowH = settingClamp(c.value("cirrus_flow_window_h", cv2CirrusFlowWindowH), 0.0f, 12.0f);
        cv2CirrusFlowBlend = settingClamp(c.value("cirrus_flow_blend", cv2CirrusFlowBlend), 0.02f, 0.45f);
        cv2RainAmount = c.value("rain_amount", cv2RainAmount);
        cv2OpticsGain = c.value("optics_gain", cv2OpticsGain);
        cv2IceOpticsTable = settingClamp(c.value("ice_optics_table", cv2IceOpticsTable), 0.0f, 1.0f);
        cv2IceOpticsColumns = settingClamp(c.value("ice_optics_columns", cv2IceOpticsColumns), 0.0f, 1.0f);
        cv2IceOpticsParry = settingClamp(c.value("ice_optics_parry", cv2IceOpticsParry), 0.0f, 1.0f);
        cv2RainStreaks = c.value("rain_streaks", cv2RainStreaks);
        precipParticles = c.value("precipitation", precipParticles);
        // "drop_reach_m": the rain particles' reach (2026-10-04). The old "drop_distance_m" was the per-pixel lattice's
        // last layer (to 512 m, default 128) and is not read: it would have put every saved setting at the 64-m maximum.
        cv2DropDistM = settingClamp(c.value("drop_reach_m", cv2DropDistM), 4.0f, 64.0f);
        cv2RainParticlesK = c.value("rain_particles_k", cv2RainParticlesK);
        cv2RainShutterMs = c.value("rain_shutter_ms", cv2RainShutterMs);
        // The rain / snow motion's keys changed with the model (2026-10-23): "rain_fall_speed", "rain_wind_gain",
        // "rain_storm_wind_mps" and "rain_gusts" are not read (tuned against the lumped drops' drift: fall x10).
        cv2RainFallSpeed = c.value("drop_fall_speed", cv2RainFallSpeed);
        cv2DropPersistMs = c.value("drop_persistence_ms", cv2DropPersistMs);
        cv2GustFronts = c.value("gust_fronts", cv2GustFronts);
        cv2LightningStormRate = c.value("lightning_storm_rate_per_area", cv2LightningStormRate);
        cv2LightningTendrils = c.value("lightning_tendrils", cv2LightningTendrils);
        cv2LightningLight = c.value("lightning_light", cv2LightningLight);
        cv2LightningColour = c.value("lightning_colour", cv2LightningColour);
        cv2LightningCgShare = c.value("lightning_cg_share", cv2LightningCgShare);
        cv2LightningRainRate = c.value("lightning_rain_rate", cv2LightningRainRate);
        cv2RainWindGain = c.value("surface_wind_gain", cv2RainWindGain);
        cv2RainStormWind = c.value("storm_outflow_mps", cv2RainStormWind);
        cv2RainGusts = c.value("wind_turbulence", cv2RainGusts);
        cv2SnowWind = c.value("snow_drift", cv2SnowWind);   // "snow_wind" (x the old, stronger wind) is not read
        // A settings file from before the rework (old keys, no new ones): a value the player had CHANGED from the old
        // default carries the same ratio onto the new default (the old values were tuned against the lumped drift, so a
        // plain copy would be wrong: the old defaults were 0.42 / 9.5 m/s / 1.38 / 1.2). The fall speed is not carried:
        // it was x10 to fight the floatiness the physical drop speed fixes. Saving writes only the new keys.
        if (!isPatch)
        {
            auto carry = [&](const char *oldKey, float oldDef, const char *newKey, float &v, float lo, float hi) {
                if (!c.contains(oldKey) || c.contains(newKey) || !c[oldKey].is_number()) return;
                const float o = c[oldKey].get<float>();
                if (std::abs(o - oldDef) <= 1e-3f * std::max(1.0f, std::abs(oldDef))) return;   // untouched: the new default
                v = std::clamp(v * o / oldDef, lo, hi);
                Log::line(std::string("settings: carried clouds_v2.") + oldKey + " " + std::to_string(o) + " -> " + newKey + " " +
                          std::to_string(v));
            };
            carry("rain_wind_gain", 0.42f, "surface_wind_gain", cv2RainWindGain, 0.0f, 4.0f);
            carry("rain_storm_wind_mps", 9.5f, "storm_outflow_mps", cv2RainStormWind, 0.0f, 40.0f);
            carry("rain_gusts", 1.38f, "wind_turbulence", cv2RainGusts, 0.0f, 3.0f);
            carry("snow_wind", 1.2f, "snow_drift", cv2SnowWind, 0.0f, 4.0f);
        }
        cv2ExposureEV = c.value("exposure_ev", cv2ExposureEV);
        cv2HighlightProtect = settingClamp(c.value("highlight_protect", cv2HighlightProtect), 0.0f, 1.0f);
        cv2HighlightRolloff = c.value("highlight_rolloff", cv2HighlightRolloff);
        cv2Tonemap      = settingClamp(c.value("tonemap", cv2Tonemap), 0.0f, 1.0f);
        cv2ToneSat      = settingClamp(c.value("tonemap_saturation", cv2ToneSat), 0.0f, 2.0f);
        cv2ToneContrast = settingClamp(c.value("tonemap_contrast", cv2ToneContrast), 0.5f, 2.0f);
        cv2ToneRange = settingClamp(c.value("tonemap_range", cv2ToneRange), 0.5f, 2.0f);
        cv2WbCloudSun = settingClamp(c.value("white_balance_cloud_sun", cv2WbCloudSun), 0.0f, 1.0f);
        cv2WhiteBalance = c.value("white_balance", cv2WhiteBalance);
        cv2WbAtEye      = settingClamp(c.value("white_balance_at_eye", cv2WbAtEye), 0.0f, 1.0f);
        cv2WbHoldDeg    = settingClamp(c.value("white_balance_hold_deg", cv2WbHoldDeg), 1.5f, 15.0f);
        cv2BeamShafts = c.value("beam_shafts", cv2BeamShafts);
        cv2BeamHaze = c.value("beam_haze", cv2BeamHaze);
        cv2BeamLight = c.value("beam_light", cv2BeamLight);
        cv2CirrusPeriodM = c.value("cirrus_period_m", cv2CirrusPeriodM);
        cv2MidPeriodM = c.value("mid_period_m", cv2MidPeriodM);
        cv2MidDensity = c.value("mid_density", cv2MidDensity);
        cv2CloudSunRayleigh = c.value("cloud_sun_rayleigh", cv2CloudSunRayleigh);
        cv2TwilightSky = c.value("twilight_sky", cv2TwilightSky);
        cv2BeamLines = c.value("beam_lines", cv2BeamLines);
        cv2FlowWarp = c.value("flow_warp", cv2FlowWarp);
        cv2FlowPeriodKm = c.value("flow_period_km", cv2FlowPeriodKm);
        cv2LayerSpread = c.value("layer_spread", cv2LayerSpread);
        cv2TopHeavy = c.value("top_heavy", cv2TopHeavy);
        cv2TowerTop = c.value("tower_top", cv2TowerTop);
        cv2CirrusFieldKm = c.value("cirrus_field_km", cv2CirrusFieldKm);
        cv2CirrusFlow = c.value("cirrus_flow", cv2CirrusFlow);
        cv2BaseFlatness = c.value("base_flatness", cv2BaseFlatness);
        cv2CuLobesBottom = c.value("cumulus_lobes_bottom", cv2CuLobesBottom);
        cv2CuLobesTop = c.value("cumulus_lobes_top", cv2CuLobesTop);
        cv2FastFlightLod = c.value("fast_flight_lod", cv2FastFlightLod);
        cv2FoveaRadius = c.value("fovea_radius", cv2FoveaRadius);
        cv2CbColumns = c.value("cb_columns", cv2CbColumns);
        cv2CbSpacingKm = c.value("cb_spacing_km", cv2CbSpacingKm);
        cv2CbRadiusKm = c.value("cb_radius_km", cv2CbRadiusKm);
        cv2CbCumulusTopKm = c.value("cb_cumulus_top_km", cv2CbCumulusTopKm);
        cv2CbWaist = c.value("cb_waist", cv2CbWaist);
        cv2CbFlare = c.value("cb_flare", cv2CbFlare);
        cv2CbHeadDriftKm = c.value("cb_head_drift_km", cv2CbHeadDriftKm);
        cv2CbLobes = c.value("cb_lobes", cv2CbLobes);
        cv2CbHeadLobes = c.value("cb_head_lobes", cv2CbHeadLobes);
        cv2AnvilPuff = c.value("anvil_puffiness", cv2AnvilPuff);
        cv2AnvilLiftM = c.value("anvil_lift_m", cv2AnvilLiftM);
        cv2CbSparsity = c.value("cb_sparsity", cv2CbSparsity);
        cv2CbOvershootKm = c.value("cb_overshoot_km", cv2CbOvershootKm);
        cv2CbCumulusReachKm = c.value("cb_cumulus_reach_km", cv2CbCumulusReachKm);
        cv2AnvilThickKm = c.value("anvil_thick_km", cv2AnvilThickKm);
        cv2AnvilHangKm = c.value("anvil_hang_km", cv2AnvilHangKm);
        cv2AutoExposure = c.value("auto_exposure", cv2AutoExposure);
        cv2AutoExposureTarget = settingClamp(c.value("auto_exposure_target", cv2AutoExposureTarget), 0.2f, 0.6f);
    }

    if (schemaMatches && j.contains("clouds"))
    {
        auto &c = j["clouds"];
        cloudCoverage = c.value("coverage", cloudCoverage);
        cloudDensity = c.value("density", cloudDensity);
        cloudTopAltM = c.value("top_alt_m", cloudTopAltM);
        cloudDriftRate = c.value("drift_rate", cloudDriftRate);
        cloudSunGain = c.value("sun_gain", cloudSunGain);
        cloudSunGainZenith = c.value("sun_gain_zenith", cloudSunGainZenith);
        cloudAmbientGain = c.value("ambient_gain", cloudAmbientGain);
        // Key renamed with the term's meaning; an old night_ambient_gain value is not
        // meaningful for the twilight bell, so it is deliberately not migrated.
        cloudTwilightAmbientGain = c.value("twilight_ambient_gain", cloudTwilightAmbientGain);
        sunGainElevBand = c.value("sun_gain_elev_band", sunGainElevBand);
        twilightBandHi = c.value("twilight_band_hi", twilightBandHi);
        twilightBandLo = c.value("twilight_band_lo", twilightBandLo);
        flatCoverageScale = c.value("flat_coverage_scale", flatCoverageScale);
        flatSunGainScale = c.value("flat_sun_gain_scale", flatSunGainScale);
        cloudDistFadeStartM = c.value("cloud_dist_fade_start_m", cloudDistFadeStartM);
        cloudDistFadeEndM = c.value("cloud_dist_fade_end_m", cloudDistFadeEndM);
        terrainDistFadeStartM = c.value("terrain_dist_fade_start_m", terrainDistFadeStartM);
        terrainDistFadeEndM = c.value("terrain_dist_fade_end_m", terrainDistFadeEndM);
        terrainDetailStrength = c.value("terrain_detail_strength", terrainDetailStrength);
        terrainDetailAmpM = c.value("terrain_detail_amp_m", terrainDetailAmpM);
        terrainDetailGain = c.value("terrain_detail_gain", terrainDetailGain);
        terrainDetailErode = c.value("terrain_detail_erode", terrainDetailErode);
        terrainShadowStrength = c.value("terrain_shadow_strength", terrainShadowStrength);
        terrainShadowHalfRes = settingClamp(c.value("terrain_shadow_half_res", terrainShadowHalfRes), 0.0f, 1.0f);
        terrainClipmap = settingClamp(c.value("terrain_clipmap", terrainClipmap), 0.0f, 1.0f);
        terrainStream = settingClamp(c.value("terrain_stream", terrainStream), 0.0f, 1.0f);
        shoreMask = settingClamp(c.value("shore_mask", shoreMask), 0.0f, 1.0f);
        groundImagery = settingClamp(c.value("ground_imagery", groundImagery), 0.0f, 1.0f);
        groundStreets = settingClamp(c.value("ground_streets", groundStreets), 0.0f, 1.0f);
        // (numbers from before there was a switch: 0 = off, all else on)
        const auto flag = [&](const char *k, bool v) { const auto it = c.find(k); return it == c.end() ? v : it->is_boolean() ? it->get<bool>() : it->is_number() ? it->get<double>() != 0.0 : v; };
        cityRoadLamps = flag("city_road_lamps", cityRoadLamps);
        cityLightDetail = flag("city_light_detail", cityLightDetail);
        cityLampColour = settingClamp(c.value("city_lamp_colour", cityLampColour), 0.0f, 1.0f);
        roadCars = flag("city_cars", roadCars);
        roadCarGain = settingClamp(c.value("city_cars_gain", roadCarGain), 0.0f, 10.0f);
        terrainRaster = settingClamp(c.value("terrain_raster", terrainRaster), 0.0f, 5.0f);
        terrainRasterLift = settingClamp(c.value("terrain_raster_lift", terrainRasterLift), 0.0f, 1.0f);
        terrainRasterSamples = settingClamp(c.value("terrain_raster_samples", terrainRasterSamples), 1.0f, 5.0f);
        terrainMaterialStrength = c.value("terrain_material_strength", terrainMaterialStrength);
        terrainErosionStrength = c.value("terrain_erosion_strength", terrainErosionStrength);
        terrainErosionSize = c.value("terrain_erosion_size", terrainErosionSize);
        groundPatternRangeM = c.value("ground_pattern_range_m", groundPatternRangeM);
        terrainErosionBranch = c.value("terrain_erosion_branch", terrainErosionBranch);
        terrainSkyLight = c.value("terrain_sky_light", terrainSkyLight);
        terrainNightSkyLight = c.value("terrain_night_sky_light", terrainNightSkyLight);
        terrainTextureStrength = c.value("terrain_texture_strength", terrainTextureStrength);
        solarArraysEnabled = c.value("solar_arrays", solarArraysEnabled);
        cityLightsStrength = c.value("city_lights_strength", cityLightsStrength);
        cityRoadsStrength = c.value("city_roads_strength", cityRoadsStrength);
        citySpriteGain = c.value("city_sprite_gain", citySpriteGain);
        citySpriteGround = c.value("city_sprite_ground", citySpriteGround);
        cityTwinkleRate = c.value("city_twinkle_rate", cityTwinkleRate);
        citySpriteStartFootM = c.value("city_sprite_start_footprint_m", citySpriteStartFootM);
        cityPostsFootM = c.value("city_posts_footprint_m", cityPostsFootM);
        cityGridFootM = c.value("city_grid_footprint_m", cityGridFootM);
        cityRoadsFootM = c.value("city_roads_footprint_m", cityRoadsFootM);
        cityLayoutFootM = c.value("city_layout_footprint_m", cityLayoutFootM);
        cityStreetShareNear = c.value("city_street_share_near", cityStreetShareNear);
        cityStreetShareFar = c.value("city_street_share_far", cityStreetShareFar);
        cloudErosionEdge = c.value("cloud_erosion_edge", cloudErosionEdge);
        cloudErosionCore = c.value("cloud_erosion_core", cloudErosionCore);
        // Satellite ocean-glint gain/floor (Ocean tab's "Ocean flare refl"/"Flare refl floor",
        // 2026-09-26). Stored under "clouds" because they are GpuCloudParams fields, same as the
        // airglow/zodiacal/ocean-MW block below.
        oceanGlintGain = c.value("ocean_glint_gain", oceanGlintGain);
        oceanSunGlitter = settingClamp(c.value("ocean_sun_glitter", oceanSunGlitter), 0.0f, 20.0f);
        oceanSeaGlitter = settingClamp(c.value("ocean_sea_glitter", oceanSeaGlitter), 0.0f, 4.0f);
        oceanSunLostWaves = settingClamp(c.value("ocean_sun_lost_waves", oceanSunLostWaves), 0.0f, 1.0f);
        oceanLampsStand = settingClamp(c.value("ocean_lamps_stand", oceanLampsStand), 0.0f, 1.0f);
        oceanSeaStateGain = c.value("ocean_sea_state", oceanSeaStateGain);
        auroraSheetGain = c.value("aurora_sheets", auroraSheetGain);
        orbitGrade = c.value("orbit_grade", orbitGrade);
        moonSizeScale = c.value("moon_size", moonSizeScale);
        sunSizeScale = settingClamp(c.value("sun_size", sunSizeScale), 0.25f, 4.0f);
        moonRelief = c.value("moon_relief", moonRelief);
        moonEclipseFloor = settingClamp(c.value("moon_eclipse_floor", moonEclipseFloor), 0.0f, 1.0f);
        auroraLightGain = settingClamp(c.value("aurora_light", auroraLightGain), 0.0f, 10.0f);
        moonShadows = c.value("moon_shadows", moonShadows);
        auroraSheetSpacingDeg = c.value("aurora_sheet_spacing_deg", auroraSheetSpacingDeg);
        auroraSheetCrisp = c.value("aurora_sheet_crisp", auroraSheetCrisp);
        auroraSheetFold = c.value("aurora_sheet_fold", auroraSheetFold);
        auroraStormFeatures = c.value("aurora_storm_features", auroraStormFeatures);
        auroraBlueRayChance = c.value("aurora_blue_rays", auroraBlueRayChance);
        auroraArcSystems = settingClamp(c.value("aurora_arc_systems", auroraArcSystems), 0.0f, 1.0f); // old files: 2
        auroraStormRedGain = c.value("aurora_storm_red", auroraStormRedGain);
        oceanWhitecapGain = c.value("ocean_whitecaps", oceanWhitecapGain);
        waterPointsOn = c.value("ocean_point_reflections", waterPointsOn);
        waterLandRefl = settingClamp(c.value("ocean_land_reflection", waterLandRefl), 0.0f, 1.0f);
        oceanWaveRangeKm = settingClamp(c.value("ocean_wave_range_km", oceanWaveRangeKm), 5.0f, 200.0f);
        oceanWaveSharpness = settingClamp(c.value("ocean_wave_sharpness", oceanWaveSharpness), 0.1f, 1.0f);
        oceanMotionFilter = settingClamp(c.value("ocean_motion_filter", oceanMotionFilter), 0.0f, 1.0f);
        oceanFarRipple = c.value("ocean_far_ripple", oceanFarRipple);
        oceanFarRippleSize = c.value("ocean_far_ripple_size", oceanFarRippleSize);
        oceanWaveRangeFade = settingClamp(c.value("ocean_wave_range_fade", oceanWaveRangeFade), 0.05f, 1.0f);
        oceanStormTrails = settingClamp(c.value("ocean_storm_trails", oceanStormTrails), 0.0f, 1.0f);
        oceanWarp = c.value("ocean_warp", oceanWarp);
        oceanWarpDetail = c.value("ocean_warp_detail", oceanWarpDetail);
        oceanGlintMinFlux = c.value("ocean_glint_min_flux", oceanGlintMinFlux);
        cloudCirrusWindDeg = c.value("cirrus_wind_deg", cloudCirrusWindDeg);
        cloudCirrusStretch = c.value("cirrus_stretch", cloudCirrusStretch);
        {
            const float was = airglowGain;
            airglowGain = c.value("airglow_gain", airglowGain);
            if (std::abs(airglowGain - 0.77f) < 1e-4f) // the default until 2026-12-22, saved without ever being chosen
                airglowGain = was;
        }
        airglowGreenGain = c.value("airglow_green_gain", airglowGreenGain);
        airglowRedGain = c.value("airglow_red_gain", airglowRedGain);
        airglowSodiumGain = c.value("airglow_sodium_gain", airglowSodiumGain);
        airglowCoverageGain = c.value("airglow_coverage_gain", airglowCoverageGain);
        airglowPolarGain = c.value("airglow_polar_gain", airglowPolarGain);
        zodiacalGain = c.value("zodiacal_gain", zodiacalGain);
        oceanMwReflGain = c.value("ocean_mw_refl_gain", oceanMwReflGain);
        zodiacalWidthDeg = c.value("zodiacal_width_deg", zodiacalWidthDeg);
        viewSamplesMin = c.value("view_samples_min", viewSamplesMin);
        viewSamplesMax = c.value("view_samples_max", viewSamplesMax);
        lightSamples = c.value("light_samples", lightSamples);
        oceanSeaOctaves = c.value("ocean_sea_octaves", oceanSeaOctaves);
        oceanDetailOctaves = c.value("ocean_detail_octaves", oceanDetailOctaves);
        oceanReflSamples = c.value("ocean_refl_samples", oceanReflSamples);
        moonGain = c.value("moon_gain", moonGain);
        auroraActivityAuto = c.value("aurora_activity_auto", auroraActivityAuto) >= 0.5f ? 1.0f : 0.0f;
        auroraKpManual = settingClamp(c.value("aurora_kp_manual", auroraKpManual), 0.0f, 11.0f);
        auroraStormRate = settingClamp(c.value("aurora_storm_rate", auroraStormRate), 0.0f, 5.0f);
        auroraGain = c.value("aurora_gain", auroraGain);
        auroraGroundGain = c.value("aurora_ground_gain", auroraGroundGain);
        auroraCoverageFreq = c.value("aurora_coverage_freq", auroraCoverageFreq);
        auroraCoverageAzFreq = c.value("aurora_coverage_az_freq", auroraCoverageAzFreq);
        auroraCoverageDriftRate = c.value("aurora_coverage_drift_rate", auroraCoverageDriftRate);
        auroraShimmerRate = c.value("aurora_shimmer_rate", auroraShimmerRate);
        beamGain = c.value("beam_gain", beamGain);
        beamMaxRangeM = c.value("beam_max_range_m", beamMaxRangeM);
        passingBeamsOn = c.value("passing_beams", passingBeamsOn);
        beamSkyGlowGain = c.value("beam_sky_glow_gain", beamSkyGlowGain);
        // mirror_slew_deg_per_sec: pre-2026-08-06 key, superseded by reflector_lock_window_s
        // below (rate-limited slew replaced by a fixed sim-time lock window) — absent-key default
        // pattern means an old settings.json simply falls back to the compiled-in default here.
        reflectorLockWindowS = c.value("reflector_lock_window_s", reflectorLockWindowS);
        mirrorMaxRateDegPerSec = c.value("mirror_max_rate_deg_per_sec", mirrorMaxRateDegPerSec);
        reflectorMinElevDeg = c.value("reflector_min_elev_deg", reflectorMinElevDeg);
        // beam_extinction_mult: C12 follow-up #44 — key deliberately no longer read; a stale
        // value in an old settings.json is simply ignored (no member left to load it into).
        beamGlowBleedGain = c.value("beam_glow_bleed_gain", beamGlowBleedGain);
        cloudShadowRangeM = c.value("cloud_shadow_range_m", cloudShadowRangeM);
        beamNearFieldFadeM = c.value("beam_near_field_fade_m", beamNearFieldFadeM);
        beamClusterDirThresholdDeg = c.value("beam_cluster_dir_threshold_deg", beamClusterDirThresholdDeg);
        beamClusterFadeInS = c.value("beam_cluster_fade_in_s", beamClusterFadeInS);
        beamClusterFadeOutS = c.value("beam_cluster_fade_out_s", beamClusterFadeOutS);
        // city_light_blur_lod: no longer read (the blur under cloud was removed 2026-10-06).
        cloudWarpStrength = c.value("cloud_warp_strength", cloudWarpStrength);
        cloudWarpFreq = c.value("cloud_warp_freq", cloudWarpFreq);
        cloudSurfaceCarve = c.value("cloud_surface_carve", cloudSurfaceCarve);
        cloudErosionBillow = c.value("cloud_erosion_billow", cloudErosionBillow);
        cloudErosionBillowH = c.value("cloud_erosion_billow_h", cloudErosionBillowH);
        cloudErosionFreq = c.value("cloud_erosion_freq", cloudErosionFreq);
        flatDensityScale = c.value("cloud_flat_density_scale", flatDensityScale);
        flatRayleighGain = c.value("cloud_flat_rayleigh_gain", flatRayleighGain);
        flatTwilightAmbientGain =
            c.value("cloud_flat_twilight_ambient_gain", flatTwilightAmbientGain);
        atmosRayleighGain = c.value("atmos_rayleigh_gain", atmosRayleighGain);
        atmosMieGain = c.value("atmos_mie_gain", atmosMieGain);
        sunsetColour = settingClamp(c.value("sunset_colour", sunsetColour), 0.0f, 1.0f);
        cirrusSelfShadow = settingClamp(c.value("cirrus_self_shadow", cirrusSelfShadow), 0.0f, 1.0f);
        hazeByPlace = settingClamp(c.value("haze_by_place", hazeByPlace), 0.0f, 1.0f);
        hazeByPlaceDay = settingClamp(c.value("haze_by_place_day", hazeByPlaceDay), 0.0f, 1.0f);
        hazeFixedAod = settingClamp(c.value("haze_fixed_aod", hazeFixedAod), -1.0f, 5.0f);
        atmosTermStrength = c.value("atmos_term_strength", atmosTermStrength);
        atmosTermWidth = c.value("atmos_term_width", atmosTermWidth);
    }

    // UC1: a named preset (anything but Custom) is the authority on debugDisableMask/renderScale/
    // the advanced sliders — re-derive them from the table now. This makes preset-table retuning
    // in a later build reach existing installs automatically, and means whatever was loaded above
    // (which predates presets on an older file, or could otherwise disagree) never wins over the
    // preset's own name. Custom is intentionally skipped — it means "trust what was just loaded."
    // A patch re-derives only when it names the preset itself: `set clouds.coverage 0.2` must not be
    // overwritten by the preset table it is deliberately departing from.
    const bool patchNamesPreset = isPatch && j.contains("display") && j["display"].contains("graphics_preset");
    if (graphicsPreset != GraphicsPreset::Custom && (!isPatch || patchNamesPreset))
        applyGraphicsPreset(graphicsPreset);
}

// ─── saveSettings ─────────────────────────────────────────────────────────────
// Writes the current runtime state to settings.json in the per-user data directory (NEW-4).
// Called on cleanup() and when the settings window is closed.
void SatelliteSim::saveSettings()
{
#ifdef SAT_FRESH_SETTINGS
    // Fresh-settings build: never persist, so the next launch stays pristine. See loadSettings().
    return;
#endif
    if (userDataDir_.empty())
        return;

    nlohmann::json j = buildSettingsJson();
    // A cinematic running (the app closing mid-play, a hint's save): the look is its shot's, not the player's.
    // Persist the player's, saved at cineStart (issue_20261210_185039).
    if (cineActive() && cineSavedLook_.is_object())
        j.merge_patch(cineSavedLook_);
    auto path = (std::filesystem::path(userDataDir_) / "settings.json").string();
    try
    {
        std::ofstream f(path);
        f << j.dump(4) << '\n';
    }
    catch (const std::exception &e)
    {
        fprintf(stderr, "[SatelliteSim] Failed to save settings.json: %s\n", e.what());
    }
}

#ifdef __EMSCRIPTEN__
void SatelliteSim::webAutosave()
{
    static double next = 0.0;
    static size_t saved = 0;
    const double now = glfwGetTime();
    if (now < next || cineActive() || webHold.active) return;
    next = now + 4.0;
    // The crash sentinel (init): a tab is closed or reloaded without a word to the app, so every return would look like a
    // crash and step the graphics down. Ten seconds of frames count as a session that works (page/boot.js removes it on
    // `pagehide` before that).
    static const double first = now;
    static bool cleared = false;
    if (!cleared && now - first > 10.0)
    {
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(userDataDir_) / "session.lock", ec);
        cleared = true;
    }
    const size_t h = std::hash<std::string>{}(buildSettingsJson().dump());
    if (h == saved) return;
    saved = h;
    saveSettings();
}
#endif

// Everything saveSettings persists, as one object. Also the harness's `get` (docs/HARNESS.md).
SAT_SELDOM nlohmann::json SatelliteSim::buildSettingsJson()
{
    nlohmann::json j;

    j["schema_version"] = kSettingsSchemaVersion;
    j["app_version"] = APP_VERSION;
    j["git_commit"] = APP_GIT_COMMIT;

    j["photometry"] = SAT_OWN_JSON { return {
        {"brightness_scale", brightnessScale},
        {"day_suppression", daySuppression},
        {"mirror_boost", mirrorBoost},
        {"vis_thresh", visThresh},
        {"highlight_flare", highlightFlare},
        {"moon_suppression", moonSuppression},
        {"skyglow_gain", skyglowGain},
        {"extinction_coeff", extinctionCoeff},
        {"point_ref_mag", pointRefMag},
        {"point_gamma", pointGamma},
        {"point_limit_mag", pointLimitMag},
        {"zoom_aperture_max_mm", zoomApertureMaxMm},
        {"point_sigma_px", pointSigmaPx},
        {"point_sigma_max_px", pointSigmaMaxPx},
        {"point_screen_scale", pointScreenScale},
        {"sunlit_bg_visibility", sunlitBgVisibility},
        {"flare_glow_gain", flareGlowGain},
        {"flare_streak_gain", flareStreakGain},
        {"glare_gain", glareGain},
        {"glare_size_px", glareSizePx},
        {"glare_tight", glareTight},
        {"glare_threshold", glareThreshold},
        {"glare_falloff", glareFalloff},
        {"glare_spikes", glareSpikes},
        {"glare_near_gain", glareNearGain},
        {"model_glare", meshGlareGain},
        {"glare_near_range_km", glareNearRangeKm},
        {"glare_cluster_merge", glareClusterMerge},
        {"glare_crowd_shrink", glareCrowdShrink},
        {"sat_resolved", satResolvedStrength},
        {"sat_adaptation", satAdaptationStrength},
        {"formation_merge", formationMergeStrength},
        {"milky_way_gain_ground", mwGainGround},
        {"milky_way_gain_space", mwGainSpace},
        {"milky_way_contrast_space", mwContrastSpace},
        {"milky_way_night_vision", mwNightVision},
        {"eye_photo_colours", eyePhotoColours},
        {"milky_way_star_clouds", mwStarClouds},
        {"milky_way_zoom_detail", mwZoomDetail},
        {"milky_way_zoom", mwZoomOn},
        {"corona_display_lift", coronaDisplayLift},
        {"milky_way_star_zoom_from", mwZoomFrom},
        {"milky_way_star_zoom_full", mwZoomFull},
        {"milky_way_star_fill", mwStarFill},
        {"milky_way_star_size_px", mwStarSize},
        {"milky_way_star_spacing_px", mwStarCellPx},
        {"milky_way_star_brightness_spread", mwStarLumExp},
        {"milky_way_star_faint_from", mwStarFaintLo},
        {"milky_way_star_faint_full", mwStarFaintHi},
        {"milky_way_star_nebula_exclusion", mwStarNebula},
        {"dark_sky_twilight_zenith_mag0", darkSkyTwilightMag0},
        {"dark_sky_twilight_table_deg", darkSkyTwilightEndDeg},
        {"dark_sky_twilight_aniso_zenith", darkSkyTwilightAniso},
        {"mw_fade_in_time_s", mwFadeInTimeS},
        {"mw_fade_out_time_s", mwFadeOutTimeS},
        {"flare_mitigation_tilt_deg", flareMitigationTiltDeg},
        {"starmind_bus_pitch_deg", starmindBusPitchDeg},
        {"starmind_bus_pitch_30_deg", starmindBusPitch30Deg},
        {"starmind_array_tilt_sso_deg", starmindArrayTiltSsoDeg},
        {"starmind_array_tilt_30_deg", starmindArrayTilt30Deg},
        {"brightness_mitigation", constMitigation},
        {"reflect_matte_booms", reflectMatteBooms},
        {"sat_part_occlusion", satPartOcclusion},
        {"full_renderer_reflections", envReflections},
        {"sharp_mirror_reflections", sharpReflections},
        {"mesh_shadow_maps", meshShadowMaps}}; }();

    if (phoneSet())
        j["phone"] = {{"proto_plumes", phoneProtoPlumes}, {"proto_clouds", phoneProtoClouds}, {"clouds_motion", phoneCloudsMotion}, {"clouds_far_km", phoneCloudsFarKm}, {"plume_cap", phonePlumeCap}, {"proto_beams", phoneProtoBeams}, {"proto_weather", phoneProtoWeather}, {"sea_waves", phoneSeaWaves}};
    j["display"] = SAT_OWN_JSON { return {
        {"ui_scale", uiScaleUser},
        {"ui_auto_scale", uiScaleAuto},
        {"render_scale", renderScale},
        {"clouds_follow_render_scale", computeFollowsRenderScale},
        {"orbit_render_scale_on", orbitRenderScaleOn},
        {"orbit_render_scale", orbitRenderScale},
        {"dynamic_resolution", dynResEnabled},
        {"dynamic_target_fps", dynResTargetFps},
        {"dynamic_min_scale", dynResMinScale},
        {"sky_taa", skyTaaEnabled},
        {"sky_taa_weight", skyTaaWeightStill},
        {"sky_taa_weight_moving", skyTaaWeightMoving},
        {"sky_taa_parallax_floor_m", skyTaaParallaxFloorM},
        {"sky_taa_debug", skyTaaDebug},
        {"sky_taa_gpu_eye", skyTaaEyeFromGpuGround},
        {"sky_grain", skyGrain},
        {"sat_near_list", satNearList},
        {"sky_cloudless", skyCloudless},
        {"lite", liteMode},
        {"sat_rest", satRestLow},
        {"fps_cap_mode", (int)fpsCapMode},
        {"graphics_preset", (int)graphicsPreset},
        {"show_advanced_settings", showAdvancedSettings},
        {"dev_unbounded_values", devUnboundedValues},
        {"debug_disable_mask", debugDisableMask},
        {"active_tab", settingsActiveTab},
        {"unit_system", unitSystem == UnitSystem::Imperial ? 1 : 0},
        {"ui_theme", kUiThemeKeys[std::clamp(uiTheme, 0, (int)UiTheme::Count - 1)]},
        {"window_opacity", windowOpacity},
        {"play_intro_on_startup", playIntroOnStartup},
        {"tutorial_done", firstRunDone},
        {"hints", hintsEnabled},
        {"hint_gates", hintsSavedGatesJson()},
        {"hint_offers", hintsSavedOffersJson()},
        {"ask_graphics_mode", askGraphicsModeOnStartup},
        {"photo_scale", photoScaleSetting},
        {"screenshot_ui", screenshotUiSetting},
        {"report_shot_ui", reportShotUiSetting},
        {"video_ui", videoUiSetting},
        {"video_fps", videoFpsSetting},
        {"video_scale", videoScaleSetting},
        {"video_sound", videoSoundSetting},
        {"photo_frames", photoSettleFrames}}; }();
    if (settingsChrome.x >= 0.0f)
    {
        j["display"]["win_x"] = settingsChrome.x;
        j["display"]["win_y"] = settingsChrome.y;
        j["display"]["win_w"] = settingsChrome.w;
        j["display"]["win_h"] = settingsChrome.h;
    }

    // Left/right HUD panels are corner-anchored, not persisted — only the right
    // panel's altitude display mode survives.
    j["hud"]["right_panel"] = {{"alt_mode_sea_level", altModeSeaLevel}, {"cinematic_mode", cinematicLatched}, {"coronagraph", inertialOcculter},
                                {"eclipse_glasses", eclipseGlasses}};
    j["hud"]["movement_panel"] = {{"open", hudMove.open && hudMove.pinned}, {"pinned", hudMove.pinned}, {"x", hudMove.x}, {"y", hudMove.y}};
    j["hud"]["view_panel"] = {{"open", hudView.open && hudView.pinned}, {"pinned", hudView.pinned}, {"x", hudView.x}, {"y", hudView.y}};

    j["audio"] = SAT_OWN_JSON { return {
        {"master_vol", audio_ ? audio_->getMasterVolume() : masterVol_},
        {"music_vol", audio_ ? audio_->getMusicVolume() : musicVol_},
        {"sfx_vol", audio_ ? audio_->getSfxVolume() : sfxVol_},
        {"ambience_vol", audio_ ? audio_->getAmbienceVolume() : ambienceVol_},
        {"music_gap_s", musicGapS},
        {"ambience_fade_in_scale", ambFadeInScale},
        {"ambience_fade_out_scale", ambFadeOutScale},
        {"ambience_root_hz", ambRootHz},
        {"ambience_root_follow_music", ambRootFollowMusic},
        {"sound_quick", ambSoundQuick},
        {"sound_instant", ambSoundInstant}}; }();
    {
        nlohmann::json g = nlohmann::json::object();
        for (size_t k = 0; k < Ambience::groupNames().size() && k < 7; ++k)
            g[Ambience::groupNames()[k]] = ambGroupGain[k];
        j["audio"]["ambience_groups"] = g;
    }

    // Follow mode (Phase 4e) persists the ground observer it will return to, not the orbit.
    const glm::vec3 saveObsDir = followActive ? followSavedObsDir : obsDir;
    j["camera"] = {
        {"az_deg", camera.azDeg},
        {"el_deg", followActive ? followSavedEl : camera.elDeg},
        {"fov_y_deg", shortFov(followActive ? followSavedFov : camera.fovYDeg)},
        {"move_speed_per_height", moveSpeedPerHeight},
        {"auto_level", camLevelEnabled},
        {"auto_level_km", camLevelAltKm},
        {"fps_mode", fpsMode}};

    j["observer"] = {{"lat_deg", glm::degrees(asinf(glm::clamp(saveObsDir.z, -1.0f, 1.0f)))},
                     {"lon_deg", glm::degrees(atan2f(saveObsDir.y, saveObsDir.x))}};

    j["time"] = {{"scale_idx", timeScaleIdx}};

    j["clouds"] = SAT_OWN_JSON { return {
        {"coverage", cloudCoverage},
        {"density", cloudDensity},
        {"top_alt_m", cloudTopAltM},
        {"drift_rate", cloudDriftRate},
        {"sun_gain", cloudSunGain},
        {"sun_gain_zenith", cloudSunGainZenith},
        {"ambient_gain", cloudAmbientGain},
        {"twilight_ambient_gain", cloudTwilightAmbientGain},
        {"sun_gain_elev_band", sunGainElevBand},
        {"twilight_band_hi", twilightBandHi},
        {"twilight_band_lo", twilightBandLo},
        {"flat_coverage_scale", flatCoverageScale},
        {"flat_sun_gain_scale", flatSunGainScale},
        {"cloud_dist_fade_start_m", cloudDistFadeStartM},
        {"cloud_dist_fade_end_m", cloudDistFadeEndM},
        {"terrain_dist_fade_start_m", terrainDistFadeStartM},
        {"terrain_dist_fade_end_m", terrainDistFadeEndM},
        {"terrain_detail_strength", terrainDetailStrength},
        {"terrain_detail_amp_m", terrainDetailAmpM},
        {"terrain_detail_gain", terrainDetailGain},
        {"terrain_detail_erode", terrainDetailErode},
        {"terrain_shadow_strength", terrainShadowStrength},
        {"terrain_shadow_half_res", terrainShadowHalfRes},
        {"terrain_clipmap", terrainClipmap},
        {"terrain_stream", terrainStream},
        {"shore_mask", shoreMask},
        {"ground_imagery", groundImagery},
        {"ground_streets", groundStreets},
        {"city_road_lamps", cityRoadLamps},
        {"city_light_detail", cityLightDetail},
        {"city_lamp_colour", cityLampColour},
        {"city_cars", roadCars},
        {"city_cars_gain", roadCarGain},
        {"terrain_raster", terrainRaster},
        {"terrain_raster_lift", terrainRasterLift},
        {"terrain_raster_samples", terrainRasterSamples},
        {"terrain_material_strength", terrainMaterialStrength},
        {"terrain_erosion_strength", terrainErosionStrength},
        {"terrain_erosion_size", terrainErosionSize},
        {"ground_pattern_range_m", groundPatternRangeM},
        {"terrain_erosion_branch", terrainErosionBranch},
        {"terrain_sky_light", terrainSkyLight},
        {"terrain_night_sky_light", terrainNightSkyLight},
        {"terrain_texture_strength", terrainTextureStrength},
        {"solar_arrays", solarArraysEnabled},
        {"city_lights_strength", cityLightsStrength},
        {"city_roads_strength", cityRoadsStrength},
        {"city_sprite_gain", citySpriteGain},
        {"city_sprite_ground", citySpriteGround},
        {"city_twinkle_rate", cityTwinkleRate},
        {"city_sprite_start_footprint_m", citySpriteStartFootM},
        {"city_posts_footprint_m", cityPostsFootM},
        {"city_grid_footprint_m", cityGridFootM},
        {"city_roads_footprint_m", cityRoadsFootM},
        {"city_layout_footprint_m", cityLayoutFootM},
        {"city_street_share_near", cityStreetShareNear},
        {"city_street_share_far", cityStreetShareFar},
        {"cloud_erosion_edge", cloudErosionEdge},
        {"cloud_erosion_core", cloudErosionCore},
        {"cirrus_wind_deg", cloudCirrusWindDeg},
        {"cirrus_stretch", cloudCirrusStretch},
        {"airglow_gain", airglowGain},
        {"airglow_green_gain", airglowGreenGain},
        {"airglow_red_gain", airglowRedGain},
        {"airglow_sodium_gain", airglowSodiumGain},
        {"airglow_coverage_gain", airglowCoverageGain},
        {"airglow_polar_gain", airglowPolarGain},
        {"zodiacal_gain", zodiacalGain},
        {"ocean_mw_refl_gain", oceanMwReflGain},
        {"ocean_glint_gain", oceanGlintGain},
        {"ocean_sun_glitter", oceanSunGlitter},
        {"ocean_sea_glitter", oceanSeaGlitter},
        {"ocean_sun_lost_waves", oceanSunLostWaves},
        {"ocean_lamps_stand", oceanLampsStand},
        {"ocean_sea_state", oceanSeaStateGain},
        {"aurora_sheets", auroraSheetGain},
        {"orbit_grade", orbitGrade},
        {"moon_size", moonSizeScale},
        {"sun_size", sunSizeScale},
        {"moon_relief", moonRelief},
        {"moon_eclipse_floor", moonEclipseFloor},
        {"aurora_light", auroraLightGain},
        {"moon_shadows", moonShadows},
        {"aurora_sheet_spacing_deg", auroraSheetSpacingDeg},
        {"aurora_sheet_crisp", auroraSheetCrisp},
        {"aurora_sheet_fold", auroraSheetFold},
        {"aurora_storm_features", auroraStormFeatures},
        {"aurora_blue_rays", auroraBlueRayChance},
        {"aurora_arc_systems", auroraArcSystems},
        {"aurora_storm_red", auroraStormRedGain},
        {"ocean_whitecaps", oceanWhitecapGain},
        {"ocean_wave_range_km", oceanWaveRangeKm},
        {"ocean_point_reflections", waterPointsOn},
        {"ocean_land_reflection", waterLandRefl},
        {"ocean_wave_sharpness", oceanWaveSharpness},
        {"ocean_motion_filter", oceanMotionFilter},
        {"ocean_far_ripple", oceanFarRipple},
        {"ocean_far_ripple_size", oceanFarRippleSize},
        {"ocean_wave_range_fade", oceanWaveRangeFade},
        {"ocean_storm_trails", oceanStormTrails},
        {"ocean_warp", oceanWarp},
        {"ocean_warp_detail", oceanWarpDetail},
        {"ocean_glint_min_flux", oceanGlintMinFlux},
        {"zodiacal_width_deg", zodiacalWidthDeg},
        {"view_samples_min", viewSamplesMin},
        {"view_samples_max", viewSamplesMax},
        {"light_samples", lightSamples},
        {"ocean_sea_octaves", oceanSeaOctaves},
        {"ocean_detail_octaves", oceanDetailOctaves},
        {"ocean_refl_samples", oceanReflSamples},
        {"moon_gain", moonGain},
        {"aurora_activity_auto", auroraActivityAuto},
        {"aurora_kp_manual", auroraKpManual},
        {"aurora_storm_rate", auroraStormRate},
        {"aurora_gain", auroraGain},
        {"aurora_ground_gain", auroraGroundGain},
        {"aurora_coverage_freq", auroraCoverageFreq},
        {"aurora_coverage_az_freq", auroraCoverageAzFreq},
        {"aurora_coverage_drift_rate", auroraCoverageDriftRate},
        {"aurora_shimmer_rate", auroraShimmerRate},
        {"beam_gain", beamGain},
        {"beam_max_range_m", beamMaxRangeM},
        {"passing_beams", passingBeamsOn},
        {"beam_sky_glow_gain", beamSkyGlowGain},
        {"reflector_lock_window_s", reflectorLockWindowS},
        {"mirror_max_rate_deg_per_sec", mirrorMaxRateDegPerSec},
        {"reflector_min_elev_deg", reflectorMinElevDeg},
        {"beam_glow_bleed_gain", beamGlowBleedGain},
        {"cloud_shadow_range_m", cloudShadowRangeM},
        {"beam_near_field_fade_m", beamNearFieldFadeM},
        {"beam_cluster_dir_threshold_deg", beamClusterDirThresholdDeg},
        {"beam_cluster_fade_in_s", beamClusterFadeInS},
        {"beam_cluster_fade_out_s", beamClusterFadeOutS},
        {"cloud_warp_strength", cloudWarpStrength},
        {"cloud_warp_freq", cloudWarpFreq},
        {"cloud_surface_carve", cloudSurfaceCarve},
        {"cloud_erosion_billow", cloudErosionBillow},
        {"cloud_erosion_billow_h", cloudErosionBillowH},
        {"cloud_erosion_freq", cloudErosionFreq},
        {"cloud_flat_density_scale", flatDensityScale},
        {"cloud_flat_rayleigh_gain", flatRayleighGain},
        {"cloud_flat_twilight_ambient_gain", flatTwilightAmbientGain},
        {"atmos_rayleigh_gain", atmosRayleighGain},
        {"atmos_mie_gain", atmosMieGain},
        {"sunset_colour", sunsetColour},
        {"cirrus_self_shadow", cirrusSelfShadow},
        {"haze_by_place", hazeByPlace},
        {"haze_fixed_aod", hazeFixedAod},
        {"haze_by_place_day", hazeByPlaceDay},
        {"atmos_term_strength", atmosTermStrength},
        {"atmos_term_width", atmosTermWidth}}; }();
    j["clouds_v2"] = SAT_OWN_JSON { return {
        {"coverage", cv2Coverage},
        {"density", cv2Density},
        {"detail", cv2Detail},
        {"ambient_gain", cv2AmbientGain},
        {"sun_gain", cv2SunGain},
        {"bounce_gain", cv2BounceGain},
        {"powder", cv2Powder},
        {"history_weight", cv2HistoryWeight},
        {"history_weight_moving", cv2HistoryWeightMoving},
        {"light_len_m", cv2LightLenM},
        {"light_steps", cv2LightSteps},
        {"light_lod_footprint_m", cv2LightLodFootprintM},
        {"lightning_rate", cv2LightningRate},
        {"lightning_glow", cv2LightningGlow},
        {"lightning_bolt", cv2LightningBolt},
        {"lightning_sprites", cv2LightningSprites},
        {"cb_fill", cv2CbFill},
        {"cb_cumulus_variation", cv2CbCumulusVar},
        {"evo_wind_mps", cv2EvoWindMps},
        {"storm_objects", stormObjects},
        {"storm_frequency", stormFrequency},
        {"storm_life", stormLifeScale},
        {"storm_anvil_form_min", stormAnvilFormMin},
        {"storm_tower_rise_min", stormTowerRiseMin},
        {"storm_anvil_decay_min", stormAnvilDecayMin},
        {"storm_single_anvils", stormSingleAnvils},
        {"storm_complex_gap", stormComplexGap},
        {"storm_field", stormCloudField},
        {"storm_moat", stormMoat},
        {"storm_moat_width_km", stormMoatWidthKm},
        {"storm_moat_feather", stormMoatFeather},
        {"storm_moat_frequency", stormMoatFrequency},
        {"storm_tower_height", stormTowerHeight},
        {"storm_fullness", stormFullness},
        {"storm_overhang", stormOverhang},
        {"storm_puffiness", stormPuffiness},
        {"storm_billow_lobes", stormBillowLobes},
        {"zero_cover_fade", cv2ZeroCoverFade},
        {"storm_arm_cirrus", stormArmCirrus},
        {"storm_cyc_arms", stormCycArms},
        {"storm_cyc_tightness", stormCycTightness},
        {"storm_cyc_arm_speed", stormCycArmSpeed},
        {"storm_cyc_minor_swirls", stormCycMinorSwirls},
        {"storm_cyc_deck_spiral", stormCycDeckSpiral},
        {"storm_mass", cv2StormMass},
        {"hurricane_sheet_swirl", cv2HurrSheetSwirl},
        {"hurricane_eyewall", cv2HurrEyewall},
        {"hurricane_fill", cv2HurrFill},
        {"hurricane_smoothing", cv2HurrSmooth},
        {"hurricane_eye_cloud", cv2HurrEyeCloud},
        {"hurricane_rotation", cv2HurrRotation},
        {"hurricane_flow_turns", cv2HurrFlowTurns},
        {"hurricane_flow_blend", cv2HurrFlowBlend},
        {"storm_cyc_outflow", stormCycOutflow},
        {"storm_cyc_streaks", stormCycStreaks},
        {"storm_cyc_spiral", stormCycSpiralAB},
        {"storm_index_tight", stormIndexTight},
        {"storm_shield_bins_ab", stormShieldBinsAB},
        {"wildfire_rate", wildfireRate},
        {"wildfire_smoke", wildfireSmoke},
        {"wildfire_light", wildfireLight},
        {"wildfire_smoke_brightness", wildfireSmokeBright},
        {"wildfire_smoke_tint", wildfireSmokeTint},
        {"wildfire_smoke_spread", wildfireSmokeSpread},
        {"wildfire_smoke_alloc", wildfireSmokeAlloc},
        {"wildfire_scars", wildfireScars},
        {"wildfire_debug", wildfireDebug},
        {"wildfire_smoke_curtain", wildfireSmokeCurtain},
        {"wildfire_flame_band", wildfireFlameBand},
        {"wildfire_smoke_spectral", wildfireSmokeSpectral},
        {"wildfire_dust_share", wildfireDustShare},
        {"wildfire_smoke_layer", wildfireSmokeLayer},
        {"wildfire_smoke_layer_spread_km", wildfireSmokeLayerSpreadKm},
        {"haboobs", haboobGain},
        {"haboob_field", haboobField},
        {"storm_complexes", stormComplexes},
        {"storm_cyclones", stormCyclones},
        {"storm_surge", stormSurge},
        {"evo_growth", cv2EvoGrowth},
        {"evo_window_h", cv2EvoWindowH},
        {"evo_diurnal", cv2EvoDiurnal},
        {"half_rate_moving", cv2HalfRateMoving},
        {"adaptive_rate", cv2AdaptiveRate},
        {"fog_amount", cv2FogAmount},
        {"fog_depth_m", cv2FogDepthM},
        {"fog_density", cv2FogDensity},
        {"dust_amount", cv2DustAmount},
        {"dust_height_m", cv2DustHeightM},
        {"dust_density", cv2DustDensity},
        {"ice_fog_amount", cv2IceFogAmount},
        {"ice_fog_density", cv2IceFogDensity},
        {"adaptive_parallax_px", cv2AdaptiveParallaxPx},
        {"godrays", cv2Godrays},
        {"mie_phase", cv2MiePhase},
        {"godray_froxels", cv2GodrayFroxels},
        {"near_cirrus_stride", cv2NearCirrusStride},
        {"godray_reads", cv2GodrayReads},
        {"sky_ap", cv2SkyAp},
        {"sky_ap_band_deg", cv2SkyApBandDeg},
        {"sky_ap_band_steps", cv2SkyApBandSteps},
        {"sky_ap_limb", cv2SkyApLimb},
        {"march_stages", cv2MarchStages},
        {"march_mb", cv2MarchMb},
        {"pass_overlap", cv2PassOverlap},
        {"smooth_tiles", cv2SmoothTiles},
        {"smooth_tile_threshold", cv2SmoothTileThresh},
        {"terrain_godrays", cv2TerrainGodrays},
        {"mie_optics", cv2MieOptics},
        {"shape_lobes", cv2ShapeCaps},
        {"droplet_reff_um", cv2DropletReffUm},
        {"cdc_skip", cv2CdcSkip},
        {"deep_light_t", cv2DeepLightT},
        {"opacity_stop_t", cv2OpacityStopT},
        {"cdc_budget", cv2CdcBudget},
        {"cdc_fp", cv2CdcFp},
        {"cdc_base_band", cv2CdcBaseBand},
        {"cdc_max_level", cv2CdcMaxLevel},
        {"cdc_max_rate", cv2CdcMaxRate},
        {"cdc_motion_guard", cv2CdcMotionGuard},
        {"cdc_motion_low_frac", cv2CdcMotionLowFrac},
        {"cdc_motion_low_epoch", cv2CdcMotionLowEpoch},
        {"cdc_motion_low_max_m", cv2CdcMotionLowMaxM},
        {"storm_unified", cv2StormUnified},
        {"storm_model", stormModel},
        {"storm_turret_pace", stormTurretPace},
        {"storm_turret_size", stormTurretSize},
        {"storm_map_regions", stormMapRegions},
        {"storm_map_rows", stormMapRows},
        {"storm_unified_scale_m", cv2StormUnifiedScaleM},
        {"storm_unified_ramp_m", cv2StormUnifiedRampM},
        {"storm_unified_lobes", cv2StormUnifiedLobes},
        {"anvil_fibres", cv2AnvilFibres},
        {"anvil_fibre_along_km", cv2AnvilFibreAlongKm},
        {"anvil_fibre_across_m", cv2AnvilFibreAcrossM},
        {"storm_bubbles", cv2StormBubbles},
        {"anvil_erosion", cv2AnvilErosion},
        {"anvil_lid_lobes", cv2AnvilLidLobes},
        {"anvil_under_lobes", cv2AnvilUnderLobes},
        {"eye_height_now", cv2EyeHeightNow},
        {"sun_volume", cv2SunVolumeOn},
        {"night_volume", cv2NightVolumeOn},
        {"beam_volume", cv2BeamVolOn},
        {"sun_volume_max_step_s", cv2SunVolumeMaxStepS},
        {"sun_volume_timelapse", cv2SunVolumeTimelapse},
        {"grid_snap", cv2GridSnap},
        {"reproj_wind_vertical", cv2ReprojWindVertical},
        {"cdc_light", cv2CdcLight},
        {"cdc_light_levels", cv2CdcLightLevels},
        {"cdc_near_m", cv2CdcNearM},
        {"full_res", cv2FullRes},
        {"full_res_moving_mode", cv2FullResMovingMode},
        {"sparse_block", cv2SparseBlock},
        {"sparse_block_still", cv2SparseBlockStill},
        {"sparse_block_orbit", cv2SparseBlockOrbit},
        {"sparse_block_orbit_moving", cv2SparseBlockOrbitMoving},
        {"orbit_gate", cv2OrbitGate},
        {"orbit_turn_px_s", cv2OrbitTurnPxS},
        {"orbit_turn_px_frame", cv2OrbitTurnPxFrame},
        {"orbit_burst_px", cv2OrbitBurstPx},
        {"orbit_wait_s", cv2OrbitWaitS},
        {"orbit_wait_frames", cv2OrbitWaitFrames},
        {"orbit_jump_frames", cv2OrbitJumpFrames},
        {"orbit_jump_s", cv2OrbitJumpS},
        {"orbit_zoom_frames", cv2OrbitZoomFrames},
        {"orbit_turn_accum", cv2OrbitTurnAccum},
        {"history_jump_frac", cv2HistoryJumpFrac},
        {"history_time_jump_s", cv2HistoryTimeJumpS},
        {"far_layer_min_share", cv2FarLayerMinBlend},
        {"cdc_far_expiry", cv2CdcFarExpiry},
        {"sea_refl_march", cv2SeaReflMarch},
        {"smooth_moving", cv2SmoothMoving},
        {"history_depth_test", cv2HistDepthTest},
        {"shadow_ring1_cell_m", cv2ShadowRing1CellM},
        {"small_cumulus", cv2SmallCumulus},
        {"erosion_variation", cv2ErosionVar},
        {"lobe_variation", cv2LobeVar},
        {"cumulus_height_variation", cv2CuHeightVar},
        {"cumulus_breakup", cv2CuBreakup},
        {"cumulus_top_headroom", cv2CuHeadroom},
        {"storm_cumulus_fine_lobes", cv2CuFineLobes},
        {"cb_fine_lobes", cv2CbFineLobes},
        {"cumulus_wisps", cv2CuWisps},
        {"cumulus_shreds", cv2CuShreds},
        {"natural_bases", cv2NatBases},
        {"cumulus_clustering", cv2CuCluster},
        {"altostratus_veil", cv2AsVeil},
        {"cumulus_turrets", cv2CuTurrets},
        {"cumulus_turret_stretch", cv2CuTurretStretch},
        {"cumulus_turret_lean", cv2CuTurretLean},
        {"cumulus_turret_skew", cv2CuTurretSkew},
        {"cumulus_body", cv2CuBody},
        {"cumulus_edge", cv2CuEdge},
        {"showers_as_cells", cv2CuShowerCells},
        {"showers_from_cores", cv2CuShowerCores},
        {"cumulus_bubbles", cv2CuBubbles},
        {"cirrus_fibres", cv2CirrusFibres},
        {"cirrus_hooks", cv2CirrusHooks},
        {"base_lcl", cv2BaseLcl},
        {"base_cell_m", cv2BaseCellM},
        {"base_regional", cv2BaseRegional},
        {"mid_wisps", cv2MidWisps},
        {"oro_amount", cv2OroAmount},
        {"oro_wind_mps", cv2OroWindMps},
        {"oro_wind_dir_deg", cv2OroWindDirDeg},
        {"oro_moist", cv2OroMoist},
        {"cumulus_bubble_relief", cv2CuBubbleGain},
        {"cumulus_bubble_hierarchy", cv2CuBubbleFine},
        {"cumulus_bubble_size", cv2CuBubbleSize},
        {"cumulus_bubble_base", cv2CuBubbleBase},
        {"cumulus_tower_spread", cv2CuEnvTowers},
        {"cumulus_core", cv2CuCore},
        {"cumulus_bubble_warp", cv2CuBubbleWarp},
        {"cumulus_head_width", cv2CuHeadWidth},
        {"cumulus_heaps", cv2CuHeaps},
        {"cumulus_heap_depth", cv2CuHeapDepth},
        {"silver_lining", cv2SilverLining},
        {"cirrus_direction_warp", cv2CirrusDirWarp},
        {"altostratus_density", cv2AsDensity},
        {"mid_thickness", cv2MidThick},
        {"mid_shadow", cv2MidShadow},
        {"mid_field_km", cv2MidFieldKm},
        {"mid_cover_bias", cv2MidCover},
        {"sampler_accumulation", cv2SampAccum},
        {"light_sample_footprint", cv2LightFootprint},
        {"ms_octaves", cv2MsOctaves},
        {"ms_model", cv2MsModel},
        {"ms_diffusion_g", cv2MsDiffG},
        {"ms_diffuse_gain", cv2MsDiffGain},
        {"ms_back_m", cv2MsBackM},
        {"droplet_phase", cv2DropletPhase},
        {"droplet_size", cv2DropletSize},
        {"droplet_ms_gain", cv2DropletMsGain},
        {"sky_light_model", cv2SkyLightModel},
        {"sky_light_gain", cv2SkyLightGain},
        {"sky_ground_albedo", cv2SkyGroundAlbedo},
        {"sky_light_hue", cv2SkyLightHue},
        {"sky_light_through", cv2SkyLightThrough},
        {"sky_light_depth", cv2SkyLightDepth},
        {"low_sun_shadow", cv2SunFarShadow},
        {"low_sun_haze", cv2LowSunHaze},
        {"low_sun_ice", cv2LowSunIce},
        {"storm_flank_folds", cv2StormFlankFolds},
        {"storm_ice", cv2StormIce},
        {"ms_side_escape", cv2MsSideEscape},
        {"sky_multiple_scattering", cv2SkyMs},
        {"ground_overcast", cv2GroundOvercast},
        {"lobe_occlusion", cv2LobeOcclusion},
        {"sampler_new_smoothing", cv2SampNewSmooth},
        {"sampler_motion_clamp_sd", cv2SampClampSd},
        {"godray_range_km", cv2GodrayRangeKm},
        {"haze_aloft", cv2HazeAloft},
        {"step_base_m", cv2StepBaseM},
        {"step_growth", cv2StepGrowth},
        {"step_max_m", cv2StepMaxM},
        {"max_dist_km", cv2MaxDistKm},
        {"detail_lod_start_m", cv2DetailLodStartM},
        {"shape_period_m", cv2ShapePeriodM},
        {"detail_period_m", cv2DetailPeriodM},
        {"cell_period_m", cv2CellPeriodM},
        {"cluster_period_m", cv2ClusterPeriodM},
        {"morph_orbit", cv2MorphOrbit},
        {"imagery_share", cv2ImageryShare},
        {"morph_period_km", cv2MorphPeriodKm},
        {"far_sharpness", cv2MorphBreakup},
        {"far_layer_from_km", cv2FarLayerFromKm},
        {"far_layer_full_km", cv2FarLayerFullKm},
        {"far_keep_storms", cv2FarKeepStorms},
        {"far_layer_sun_gain", cv2FarKeyGain},
        {"far_layer_sky_gain", cv2FarSkyGain},
        {"far_layer_slant", cv2FarSlant},
        {"far_layer_cover_bias", cv2FarCoverBias},
        {"far_layer_density", cv2FarDensity},
        {"far_layer_softness", cv2FarSoftness},
        {"far_layer_low_sun", cv2FarLowSun},
        {"wind_mps", cv2WindMps},
        {"edge_sharpness", cv2EdgeSharpness},
        {"weather_warp_km", cv2WeatherWarpKm},
        {"debug_view", cv2DebugView},
        {"weather_one_face", cv2WxOneFace},
        {"weather_rect_bake", cv2WxRectBake},
        {"storm_env_async", stormEnvAsync},
        {"weather_rect_max_share", cv2WxRectMaxShare},
        {"weather_rect_margin_deg", cv2WxRectMarginDeg},
        {"weather_rect_levels", cv2WxRectLevels},
        {"weather_tick_s", cv2WxTickS},
        {"cover_clear", cv2CoverClear},
        {"cover_full", cv2CoverFull},
        {"wobble", cv2Wobble},
        {"lean", cv2Lean},
        {"interior_erosion", cv2InteriorErosion},
        {"column_edge", cv2ColumnEdge},
        {"moon_gain", cv2MoonGain},
        {"ms_extinction", cv2MsExtinction},
        {"ms_strength", cv2MsStrength},
        {"phase_g", cv2PhaseG},
        {"max_iters", cv2MaxIters},
        {"full_rate_above_km", cv2FullRateAboveKm},
        {"sparse_when_still", cv2SparseWhenStill},
        {"mid_amount", cv2MidAmount},
        {"storm_scale", cv2StormScale},
        {"storm_erosion", cv2StormDetail},
        {"anvil", cv2Anvil},
        {"base_roughness", cv2BaseRoughness},
        {"high_amount", cv2HighAmount},
        {"high_density", cv2HighDensity},
        {"cirrus_stretch", cv2CirrusStretch},
        {"cirrus_wind_mps", cv2CirrusWindMps},
        {"cirrus_flow_window_h", cv2CirrusFlowWindowH},
        {"cirrus_flow_blend", cv2CirrusFlowBlend},
        {"rain_amount", cv2RainAmount},
        {"optics_gain", cv2OpticsGain},
        {"ice_optics_table", cv2IceOpticsTable},
        {"ice_optics_columns", cv2IceOpticsColumns},
        {"ice_optics_parry", cv2IceOpticsParry},
        {"rain_streaks", cv2RainStreaks},
        {"precipitation", precipParticles},
        {"drop_reach_m", cv2DropDistM},
        {"rain_particles_k", cv2RainParticlesK},
        {"rain_shutter_ms", cv2RainShutterMs},
        {"drop_fall_speed", cv2RainFallSpeed},
        {"drop_persistence_ms", cv2DropPersistMs},
        {"gust_fronts", cv2GustFronts},
        {"lightning_storm_rate_per_area", cv2LightningStormRate},
        {"lightning_tendrils", cv2LightningTendrils},
        {"lightning_light", cv2LightningLight},
        {"lightning_colour", cv2LightningColour},
        {"lightning_cg_share", cv2LightningCgShare},
        {"lightning_rain_rate", cv2LightningRainRate},
        {"surface_wind_gain", cv2RainWindGain},
        {"storm_outflow_mps", cv2RainStormWind},
        {"wind_turbulence", cv2RainGusts},
        {"snow_drift", cv2SnowWind},
        {"exposure_ev", cv2ExposureEV},
        {"highlight_protect", cv2HighlightProtect},
        {"highlight_rolloff", cv2HighlightRolloff},
        {"tonemap", cv2Tonemap},
        {"tonemap_saturation", cv2ToneSat},
        {"tonemap_contrast", cv2ToneContrast},
        {"tonemap_range", cv2ToneRange},
        {"white_balance_cloud_sun", cv2WbCloudSun},
        {"white_balance", cv2WhiteBalance},
        {"white_balance_at_eye", cv2WbAtEye},
        {"white_balance_hold_deg", cv2WbHoldDeg},
        {"beam_shafts", cv2BeamShafts},
        {"beam_haze", cv2BeamHaze},
        {"beam_light", cv2BeamLight},
        {"cirrus_period_m", cv2CirrusPeriodM},
        {"mid_period_m", cv2MidPeriodM},
        {"mid_density", cv2MidDensity},
        {"cloud_sun_rayleigh", cv2CloudSunRayleigh},
        {"twilight_sky", cv2TwilightSky},
        {"beam_lines", cv2BeamLines},
        {"flow_warp", cv2FlowWarp},
        {"flow_period_km", cv2FlowPeriodKm},
        {"layer_spread", cv2LayerSpread},
        {"top_heavy", cv2TopHeavy},
        {"tower_top", cv2TowerTop},
        {"cirrus_field_km", cv2CirrusFieldKm},
        {"cirrus_flow", cv2CirrusFlow},
        {"base_flatness", cv2BaseFlatness},
        {"cumulus_lobes_bottom", cv2CuLobesBottom},
        {"cumulus_lobes_top", cv2CuLobesTop},
        {"fast_flight_lod", cv2FastFlightLod},
        {"fovea_radius", cv2FoveaRadius},
        {"cb_columns", cv2CbColumns},
        {"cb_spacing_km", cv2CbSpacingKm},
        {"cb_radius_km", cv2CbRadiusKm},
        {"cb_cumulus_top_km", cv2CbCumulusTopKm},
        {"cb_waist", cv2CbWaist},
        {"cb_flare", cv2CbFlare},
        {"cb_head_drift_km", cv2CbHeadDriftKm},
        {"cb_lobes", cv2CbLobes},
        {"cb_head_lobes", cv2CbHeadLobes},
        {"anvil_puffiness", cv2AnvilPuff},
        {"anvil_lift_m", cv2AnvilLiftM},
        {"cb_sparsity", cv2CbSparsity},
        {"cb_overshoot_km", cv2CbOvershootKm},
        {"cb_cumulus_reach_km", cv2CbCumulusReachKm},
        {"anvil_thick_km", cv2AnvilThickKm},
        {"anvil_hang_km", cv2AnvilHangKm},
        {"auto_exposure", cv2AutoExposure},
        {"auto_exposure_target", cv2AutoExposureTarget}}; }();

    nlohmann::json kbArr = nlohmann::json::array();
    for (const auto &kb : keybindings)
        kbArr.push_back({{"action", kb.action}, {"key", kb.key}, {"gp_button", kb.gpButton}});
    j["controls"]["keybindings"] = kbArr;
    j["controls"]["pad_layout"] = kPadLayoutVersion;
    j["controls"]["key_layout"] = kKeyLayoutVersion;
    j["controls"]["invert_mouse_x"] = invertMouseX;
    j["controls"]["invert_mouse_y"] = invertMouseY;
    j["controls"]["invert_pad_x"] = invertPadX;
    j["controls"]["invert_pad_y"] = invertPadY;
    j["controls"]["mouse_sensitivity"] = mouseSensMul;

    // Photo mode's window: written once it has been opened (or was configured by an earlier session).
    if (nlohmann::json pj = photoPrefsJson(); !pj.is_null())
        j["photo"] = std::move(pj);

    // Every roster set's entries (the roster holds one set's; the others keep their state in the definitions).
    nlohmann::json constArr = nlohmann::json::array();
    for (const auto &c : constellations)
        constArr.push_back({{"name", c.name}, {"enabled", c.enabled}, {"highlight", c.highlight}, {"orbits", c.orbitLines}});
    for (const auto &d : constellationDefs)
    {
        bool flying = false;
        for (const auto &c : constellations)
            flying = flying || c.name == d.name;
        if (!flying && d.set != activeSet_)
            constArr.push_back({{"name", d.name}, {"enabled", d.enabled}, {"highlight", d.highlight}, {"orbits", d.orbitLines}});
    }
    j["orbit_lines"] = {{"terminator", orbitShowTerminator}, {"equator", orbitShowEquator},
                        {"reference_alt_km", orbitReferenceAltKm}, {"width_px", orbitLineWidthPx},
                        {"opacity", orbitLineOpacity}};
    j["constellations"] = constArr;
    // The Constellations tab's view (2026-10-21): which groups are unfolded, the open member list and its search.
    {
        nlohmann::json open = nlohmann::json::object();
        for (const auto &kv : constGroupOpen_)
            open[kv.first] = kv.second;
        j["constellations_ui"] = {{"groups_open", open},
                                  {"list_open", constListOpen_ >= 0 && constListOpen_ < (int)constellations.size()
                                                    ? constellations[constListOpen_].name : std::string()},
                                  {"list_filter", constListFilter_}};
    }

    // Planets (RELEASE_v1_1_PLAN.md follow-up, session 30) — same shape as constellations above,
    // ungated by schema_version like constellations_enabled/constellations: this isn't a
    // graphics-tuning value that a version mismatch could make dangerous to silently reapply.
    nlohmann::json planetArr = nlohmann::json::array();
    for (int pi = 0; pi < kPlanetCount; ++pi)
        planetArr.push_back({{"name", kPlanetNames[pi]}, {"enabled", planetEnabled[pi]}});
    j["planets"] = {{"show_planets", showPlanets}, {"resolved_discs", planetDiscs}, {"disc_gain", planetDiscGain}, {"list", planetArr}};
    // Kessler ("The Sun's Fury"): applied at launch (the world is built once the roster is).
    j["kessler"] = SAT_OWN_JSON { return {{"enabled", kesslerEnabled || phone::active()}, // (a phone cannot choose: the desktop's default)
                    {"rate_multiplier", kesslerRateMult},
                    {"avoidance", kesslerAvoidance},
                    {"horizon_years", kesslerHorizonYears},
                    {"dust_gain", kesslerDustGain},
                    {"collision_closeup", kesslerCollisionCloseup},
                    {"dust_jets", kesslerDustJets},
                    {"dust_rings", kesslerDustRingsOn},
                    {"dust_ring_gain", kesslerDustRingGain},
                    {"small_reentry_gain", kesslerSmallReGain},
                    {"fireball_colors", kesslerFireColor},
                    {"snapshots", kesslerSnapshots}}; }();
    j["refraction"] = SAT_OWN_JSON { return {{"enabled", refrEnabled},
                       {"mirage", refrMirage},
                       {"turbulence", refrTurbulence},
                       {"dispersion", refrDispersion},
                       {"cell_size", turbCellSize},
                       {"speed", turbSpeed},
                       {"sun_disc_gain", sunDiscGain},
                       {"fury_spot_msh", furySpotMsh},
                       {"force_sea_air_dt", refrForceDt},
                       {"force_inversion_m", refrForceInvZ},
                       {"force_inversion_dt", refrForceInvDT},
                       {"force_inversion_dz", refrForceInvDz}}; }();
    j["comets"] = {{"enabled", cometsEnabled}, {"minor", cometsMinor}, {"tails", cometTailsEnabled}, {"tail_gain", cometTailGain},
                   {"display_gain", cometTailGainDisplay}, {"particles_sync", cometParticlesSync},
                   {"tail_cull", cometTailCull}, {"tail_detail", cometTailDetail}, {"tail_debug", cometTailDebug}, {"field_floor_px", cometFieldFloorPx}};
    j["moon_bases"] = {{"enabled", moonBaseGlints}, {"tilt_jitter_scale", moonBaseJitter}, {"event_mag_limit", moonBaseMagLimit}};
    j["meteors"] = {{"enabled", meteorsEnabled}, {"rate", meteorRateGain}, {"fireball_rate", meteorFireballGain},
                       {"train_duration", meteorTrainDuration}, {"timelapse", meteorTimelapse},
                       {"timelapse_exposure_s", meteorTimelapseExposureS}, {"timelapse_head_cap", meteorTimelapseHeadCap}};
    j["stars"] = {{"sky_limit", starSkyLimit}, {"limit_boost", starLimitBoost}, {"dark_sky_extra", starDarkExtraMag}, {"supernova", supernovaEnabled},
                  {"betelgeuse_variable", betelgeuseVariable}};
    j["sky_events"] = {{"windows", eventWinEnabled}};
    // Launches (SatelliteSimLaunches.cpp).
    j["launches"] = SAT_OWN_JSON { return {{"enabled", launchesEnabled},
                     {"life_scale", launchLifeScale},
                     {"plume_gain", launchPlumeGain}, {"plume_bricks", plumeBricksOn}, {"plume_shell", plumeShellOn}, {"plume_brick_lobes", plumeBrickLobes}, {"plume_iridescence", plumeIridescence}, {"plume_mie", plumeMieOn}, {"nlc", nlcOn}, {"nlc_fibres", nlcFibres},
                     {"rocket_gain", launchRocketGain},
                     {"engine_light_gain", engineLightGain},
                     {"engine_light_volume", engineLightVolume},
                     {"plume_brightness", launchPlumeBright},
                     {"plume_width", launchPlumeWidth},
                     {"plume_billows", launchPlumeBillows},
                     {"plume_growth", launchPlumeGrowth},
                     {"plume_dispersal", launchPlumeDispersal},
                     {"plume_cover_max", launchPlumeCoverMax},
                     {"orbit_vent", launchOrbitVent},
                     {"vent_rim_lod", launchVentRimLod},
                     {"jelly_streak_count", launchStreakCount},
                     {"jelly_streak_brightness", launchStreakBright},
                     {"jelly_streak_spread", launchStreakSpread},
                     {"jelly_streak_length_s", launchStreakLengthS},
                     {"jelly_streak_diffusion", launchStreakDiffusion},
                     {"jelly_nucleus_brightness", launchNucleusBright},
                     {"jelly_staging_cloud", launchStagingCloud},
                     {"ground_cloud_gain", launchGroundCloudGain},
                     {"after_storm", launchAfterStorm},
                     {"pad_graphics", launchPadGraphics},
                     {"deployment_era", launchDeployEra},
                     {"era_benchmark_shells", launchEraBenchmarkShells}}; }();
    return j;
}

// ─── savePerfSnapshot ───────────────────────────────────────────────────────
// Appends one JSON record — system status + the EMA-averaged GPU pass timings
// from gpuMsSmoothed[]/gpuMsTotalSmoothed (see updateGpuTimingStats in
// SatelliteSim.cpp) — to perf_profiles/profile_log.jsonl in the per-user data
// directory (NEW-4). JSON Lines (one object per line) rather than a JSON array
// so the log can grow across sessions/restarts by simple appending and be
// bulk-loaded later (e.g. pandas.read_json(path, lines=True)) without ever
// re-parsing the whole file to add an entry.
// Split out of savePerfSnapshot() so the automated knockout sweep can reuse every context field
// (build identity, GPU, resolution, observer, camera, sim time, quality settings, ...) verbatim
// and simply attach its own "knockout_sweep" object — rather than growing a second, inevitably
// drifting copy of the same 100 lines. savePerfSnapshot() is now just this plus a write.
nlohmann::json SatelliteSim::buildPerfSnapshotJson(float cpuDt)
{
    nlohmann::json j;

    // Build identity (NEW-1) — without this, snapshots from different builds/commits can't be
    // told apart once re-tuned defaults or quality-slider ranges change.
    j["app_version"] = APP_VERSION;
    j["git_commit"] = APP_GIT_COMMIT;

    // Host wall-clock capture time — distinct from simulated UTC below — so
    // records can be sorted/deduped by when they were actually taken.
    {
        time_t now = time(nullptr);
        struct tm *utc = gmtime(&now);
        char buf[32];
        if (utc)
            snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                     utc->tm_year + 1900, utc->tm_mon + 1, utc->tm_mday,
                     utc->tm_hour, utc->tm_min, utc->tm_sec);
        else
            snprintf(buf, sizeof(buf), "unknown");
        j["captured_at_utc"] = buf;
        j["captured_at_unix"] = (int64_t)now;
    }

    // GPU device name is the main cross-hardware categorization key — without
    // it, snapshots from different users' machines can't be told apart.
    if (ctx_)
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(ctx_->physicalDevice, &props);
        j["gpu_device"] = props.deviceName;
        j["resolution"] = {{"width", ctx_->swapExtent.width}, {"height", ctx_->swapExtent.height}};
    }

    j["observer"] = {
        {"lat_deg", obsLatDeg},
        {"lon_deg", obsLonDeg},
        {"height_offset_m", obsHeightOffset},
        {"terrain_h_m", obsTerrainH},
        {"alt_mode", altModeSeaLevel ? "MSL" : "AGL"}};

    j["camera"] = {
        {"az_deg", camera.azDeg},
        {"el_deg", camera.elDeg},
        {"fov_y_deg", camera.fovYDeg}};

    // Simulated UTC — same J2000-epoch conversion as the left HUD clock (buildLeftHudPanel).
    {
        time_t unixSim = (time_t)(simDayJ2000 * 86400LL + (int64_t)simSecInDay) + 946728000;
        struct tm *utc = gmtime(&unixSim);
        char buf[32];
        if (utc)
            snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                     utc->tm_year + 1900, utc->tm_mon + 1, utc->tm_mday,
                     utc->tm_hour, utc->tm_min, utc->tm_sec);
        else
            snprintf(buf, sizeof(buf), "unknown");
        j["sim_time"] = {
            {"utc", buf},
            {"day_j2000", simDayJ2000},
            {"sec_in_day", simSecInDay}};
    }

    // Everything the harness `snapshot` command needs to reproduce this exact view (2026-09-28):
    // lat/lon/time alone did not — the cloud map's drift phase is session state (the intro sets it),
    // and the look depends on every setting. obs_dir is the ECEF unit vector itself (lat/lon round).
    j["view"] = {
        {"obs_dir", {obsDir.x, obsDir.y, obsDir.z}},
        {"height_offset_m", obsHeightOffset},
        {"az_deg", camera.azDeg},
        {"el_deg", camera.elDeg},
        {"fov_y_deg", camera.fovYDeg},
        {"cloud_drift_phase", cloudDriftPhase()},
        {"cloud_drift_rate", cloudDriftRate},
        {"following", followActive}};
    j["settings"] = buildSettingsJson();

    j["time_scale"] = {
        {"idx", timeScaleIdx},
        {"label", kTimeLabels[timeScaleIdx]},
        {"multiplier", kTimeScales[timeScaleIdx]},
        {"paused", timePaused},
        {"reverse", timeDir < 0.0f}};

    j["satellites"] = {
        {"active_count", activeSatCount},
        {"visible_count", visibleCount},
        {"gpu_count", gpuSatCount},
        {"peak_magnitude", peakMagnitude}};

    nlohmann::json enabledConst = nlohmann::json::array();
    for (const auto &c : constellations)
        if (c.enabled)
            enabledConst.push_back(c.name);
    j["constellations_enabled"] = enabledConst;

    // Settings that materially affect GPU cost — needed to tell "this location is
    // slow" apart from "quality was cranked up when this was captured".
    j["quality"] = {
        // render_scale matters more than any other quality field for interpreting these numbers:
        // the sky/terrain/cloud background renders at this fraction of the swapchain extent, and
        // (clouds_follow_render_scale, since 2026-10-04) so do scene_depth and the cloud targets.
        // Two snapshots at different render scales are not comparable even at identical resolution.
        {"render_scale", renderScale},
        {"render_scale_now", renderScaleNow},   // the orbit render scale (above 30 km) or the user's
        {"clouds_follow_render_scale", computeFollowsRenderScale},
        {"cloud_march_budget", cv2MaxIters},
        {"cloud_light_steps", cv2LightSteps},
        {"cloud_step_growth", cv2StepGrowth},
        {"cloud_coverage", cv2Coverage},
        // The three that actually bound cloud_march's cost, added while tuning the sun
        // self-shadow cone (CLOUD_PERF_PLAN.md Tier 3): without shadow_max_dist_m in particular,
        // two captures at the same viewpoint and the same light-step count were indistinguishable
        // in the log even though the shadow range between them had been changed deliberately —
        // which is the whole reason the capture was taken.
        {"cloud_max_dist_km", cv2MaxDistKm},
        {"cloud_dist_fade_end_m", cloudDistFadeEndM},
        {"view_samples_min", viewSamplesMin},
        {"view_samples_max", viewSamplesMax},
        {"light_samples", lightSamples},
        {"ocean_sea_octaves", oceanSeaOctaves},
        {"ocean_detail_octaves", oceanDetailOctaves},
        {"ocean_refl_samples", oceanReflSamples}};

    // GPU pass breakdown is already EMA-smoothed over recent frames (see the
    // gpuMsSmoothed comments in SatelliteSim.h) — this is an averaged snapshot,
    // not one noisy single-frame sample. CPU frame time is the current frame's
    // raw dt (same source as the HUD fps badge), included for comparison against
    // the GPU total (a gap between them points at CPU-side or present/vsync cost).
    // Index order matches gpuMsSmoothed[]'s slot semantics (C12 follow-up #22: orbit now runs
    // before cloud march — see updateGpuTimingStats()'s comment) — key NAMES, not indices, are
    // what matter for reading old snapshots; a re-ordering like this changes which index a given
    // name reads from going forward, so don't compare index positions across the reorder.
    // beam_cloud_block is new as of the pipeline-unification pass; snapshots taken before it
    // exists have no such key, and their orbit_compute value silently INCLUDES this cost.
    // cloud_shadow_map disappeared when that dispatch was folded into cloud_march.comp - its
    // cost now lives inside the cloud_march bucket. Snapshots that still carry the old key
    // predate that change.
    // 2026-08-09: beam_cloud_block.comp itself was retired (replaced by beam_self_march.comp,
    // dispatched in a different pipeline position — see SatelliteSim.cpp's recordCompute) but its
    // timestamp slot (gpuMsSmoothed[1]) was deliberately left in place rather than rewired, so this
    // key now reads ~0 always. beam_self_march.comp's real cost instead folds into orbit_compute
    // (gpuMsSmoothed[2]) — it's dispatched between sat_orbit.comp's own barriers and that bucket's
    // timestamp write, the same reasoning bit-1024/scene-depth's "reads ~0 when skipped" convention
    // already establishes for a bucket with nothing left to measure.
    j["gpu_timing_ms"] = {
        {"scene_depth", gpuMsSmoothed[0]},
        {"beam_cloud_block", gpuMsSmoothed[1]},
        {"orbit_compute", gpuMsSmoothed[2]},
        {"cloud_march", gpuMsSmoothed[3]},
        {"flare_compute", gpuMsSmoothed[4]},
        {"sky_background_draw", gpuMsSmoothed[5]},
        {"satellite_star_draw", gpuMsSmoothed[6]},
        {"ui_overlay", gpuMsSmoothed[7]},
        {"env_probes", gpuMsSmoothed[8]},
        {"mesh_scene", gpuMsSmoothed[9]},
        {"sharp_refl", gpuMsSmoothed[10]},
        {"total", gpuMsTotalSmoothed}};
    j["cpu_frame"] = {
        {"dt_ms", cpuDt * 1000.0f},
        {"fps", cpuDt > 0.0f ? 1.0f / cpuDt : 0.0f}};
    // EMA-smoothed CPU bucket breakdown (2026-08-10) — the counterpart to gpu_timing_ms. On a
    // knockout_sweep record this is superseded by knockout_sweep.baseline_cpu, which is averaged
    // over the sweep's own window rather than EMA-smoothed; both are kept so a plain snapshot
    // still carries the breakdown.
    {
        static const char *kKeys[CPU_COUNT] = {
            "build_ui", "update_positions", "beam_readback", "update_stars",
            "light_pollution_dome", "update_planets", "orbit_rebake", "kessler", "launches"};
        nlohmann::json c;
        float measured = 0.0f;
        for (int i = 0; i < CPU_COUNT; ++i)
        {
            c[kKeys[i]] = cpuMsSmoothed[i];
            measured += cpuMsSmoothed[i];
        }
        c["measured_total"] = measured;
        c["other"] = cpuDt * 1000.0f - gpuMsTotalSmoothed - measured;
        j["cpu_timing_ms"] = c;
    }
    // Which knockout toggles (if any) were active when this snapshot was taken — a
    // snapshot captured mid-profiling with bits set is only meaningful alongside this.
    j["debug_disable_mask"] = debugDisableMask;

    // Reflect-Orbital beam load (2026-08-10). Added because the Anchorage worst-case captures were
    // uninterpretable without it: the per-pixel pointing-ray loop in cloud_march.comp iterates
    // min(beamCount, 2048) times for EVERY half-res pixel, so beam count is a first-order driver of
    // that bucket's cost — yet nothing in the log recorded it, and it varies enormously by observer
    // location (a site that is itself a reflector target with few neighbours concentrates far more
    // beams than a typical viewpoint). show_beam_rays matters for the same reason: it is the only
    // thing that gated that loop before bit 8192 existed, so two otherwise-identical snapshots can
    // differ by several ms on this field alone.
    j["beams"] = {
        {"active_count", lastActiveBeamCount},
        {"ground_spot_count", lastGroundBeamCount},
        {"max_active_capacity", kMaxActiveBeams},
        {"ground_spot_capacity", kMaxGroundBeams},
        {"show_beam_rays", showBeamDebugRays},
        {"max_range_m", beamMaxRangeM}};

    j["graphics_preset"] = kGraphicsPresetNames[(int)graphicsPreset];

    // Frame limiter (2026-08-10). Without it a CPU-vs-GPU gap is ambiguous: under VSync/FIFO the
    // wall-clock frame time is quantised to the display's refresh interval, so a frame that
    // "costs" 16.7 ms may really be 6 ms of work waiting on present — which is exactly what
    // Planetarium looked like once its GPU total fell to ~6 ms. Under a numeric cap or Off there
    // is no such quantisation and the gap is real work. Also records the build config, since these
    // numbers were being read across Debug and Release captures and only the CPU side differs.
    {
        static const char *kCapNames[] = {tx(Txt::LblOff), "Cap30", "Cap60", "Cap120", "VSync"};
        int capIdx = (int)fpsCapMode;
        j["frame_limiter"] = (capIdx >= 0 && capIdx < 5) ? kCapNames[capIdx] : "unknown";
    }
#ifdef NDEBUG
    j["build_config"] = "Release";
#else
    j["build_config"] = "Debug";
#endif

    return j;
}

// One JSONL line appended to perf_profiles/profile_log.jsonl in the per-user data directory.
void SatelliteSim::appendPerfRecord(const nlohmann::json &j)
{
    if (userDataDir_.empty())
        return;
    auto dir = std::filesystem::path(userDataDir_) / "perf_profiles";
    auto path = dir / "profile_log.jsonl";
    try
    {
        std::filesystem::create_directories(dir);
        std::ofstream f(path, std::ios::app);
        f << j.dump() << '\n';
    }
    catch (const std::exception &e)
    {
        fprintf(stderr, "[SatelliteSim] Failed to append perf record: %s\n", e.what());
    }
}

void SatelliteSim::savePerfSnapshot(float cpuDt)
{
    if (userDataDir_.empty())
        return;
    nlohmann::json j = buildPerfSnapshotJson(cpuDt);
    j["record_kind"] = "snapshot";
    appendPerfRecord(j);
    snapshotMsgTimer = 1.5f;
}

// ─── Automated knockout sweep ────────────────────────────────────────────────
// Walks kDebugToggles on its own: step 0 measures the baseline (mask 0), steps 1..N each measure
// exactly one bit set. Every step holds its mask for kSweepSettleFrames discarded frames and then
// accumulates gpuMsRaw[] over kSweepSampleFrames, so the result is a real average over a fixed
// window rather than a single noisy sample or a half-settled EMA read.
//
// Two things are forced for the sweep's duration and restored afterwards:
//   - the user's own debugDisableMask (the sweep needs a clean baseline to subtract, and a
//     user-set bit would make every "delta" a difference against the wrong reference)
//   - sim time is PAUSED, so all N+1 steps measure the same frame. Without this a sweep of even a
//     few seconds at 30fps sees satellites move, beams re-target and clouds drift, and the
//     resulting per-bit deltas mix real cost against scene change — the single most likely way to
//     read a spurious result out of this tool.
// Camera/observer are already static unless the user moves them, which is what the on-screen
// progress readout is for.
void SatelliteSim::startKnockoutSweep()
{
    static_assert(kDebugToggleCount == kDebugToggleSlots,
                  "hovDebugToggle[]/sweepAccum[] in SatelliteSim.h are sized by kDebugToggleSlots — "
                  "bump it in the same edit that adds a kDebugToggles row");
    if (sweepActive || userDataDir_.empty())
        return;
    // Every number the sweep produces comes from the timestamp query pool. Without it the record
    // would be a full page of zeros that looks like a measurement — refuse rather than mislead.
    if (!ctx_ || ctx_->timestampPeriodNs <= 0.0)
    {
        fprintf(stderr, "[SatelliteSim] Knockout sweep unavailable: GPU timestamp queries not supported.\n");
        return;
    }
    sweepActive = true;
    sweepStep = 0;
    sweepFrame = 0;
    sweepSavedMask = debugDisableMask; // the BASELINE — see the header comment on why this is not 0
    sweepSavedPaused = timePaused;
    timePaused = true;
    // Measure only what this configuration still renders. A bit the preset already disables has
    // nothing left to knock out, so setting it again would just re-measure the baseline.
    sweepBitCount = 0;
    for (int i = 0; i < kDebugToggleCount; ++i)
        if ((sweepSavedMask & kDebugToggles[i].bit) == 0u)
            sweepBits[sweepBitCount++] = i;
    for (int s = 0; s <= kDebugToggleSlots + 1; ++s)
    {
        sweepAccumTotal[s] = 0.0f;
        sweepAccumCpu[s] = 0.0f;
        for (int b = 0; b < kGpuBuckets; ++b)
            sweepAccum[s][b] = 0.0f;
        for (int c = 0; c < CPU_COUNT; ++c)
            sweepAccumCpuBucket[s][c] = 0.0f;
    }
}

void SatelliteSim::updateKnockoutSweep(float cpuDt)
{
    if (sweepDoneMsgTimer > 0.0f)
        sweepDoneMsgTimer = std::max(0.0f, sweepDoneMsgTimer - cpuDt);
    if (!sweepActive)
        return;

    ++sweepFrame;
    if (sweepFrame > kSweepSettleFrames)
    {
        for (int b = 0; b < kGpuBuckets; ++b)
            sweepAccum[sweepStep][b] += gpuMsRaw[b];
        sweepAccumTotal[sweepStep] += gpuMsRawTotal;
        sweepAccumCpu[sweepStep] += cpuDt * 1000.0f;
        for (int c = 0; c < CPU_COUNT; ++c)
            sweepAccumCpuBucket[sweepStep][c] += cpuMsRaw[c];
    }
    if (sweepFrame < kSweepSettleFrames + kSweepSampleFrames)
        return;

    // Step complete — advance, or finish and write the record.
    ++sweepStep;
    sweepFrame = 0;
    if (sweepStep <= sweepBitCount)
    {
        // Baseline mask PLUS this row's bit — an incremental knockout on top of whatever the
        // preset already disables, not a from-scratch mask.
        debugDisableMask = sweepSavedMask | kDebugToggles[sweepBits[sweepStep - 1]].bit;
        return;
    }
    if (sweepStep == sweepBitCount + 1)
    {
        // Trailing baseline re-measure — see the sweepStep comment in SatelliteSim.h for why.
        debugDisableMask = sweepSavedMask;
        return;
    }

    const float inv = 1.0f / (float)kSweepSampleFrames;
    // Bucket key order matches gpuMsSmoothed[]'s slot semantics — same names savePerfSnapshot's
    // gpu_timing_ms uses, so a sweep step and a plain snapshot are directly comparable.
    static constexpr const char *const *kBucketKeys = kGpuBucketKeys;
    // Order must match the CpuBucket enum in SatelliteSim.h.
    static const char *kCpuBucketKeys[CPU_COUNT] = {
        "build_ui", "update_positions", "beam_readback", "update_stars",
        "light_pollution_dome", "update_planets", "orbit_rebake", "kessler", "launches"};
    auto bucketsOf = [&](int step)
    {
        nlohmann::json o;
        for (int b = 0; b < kGpuBuckets; ++b)
            o[kBucketKeys[b]] = sweepAccum[step][b] * inv;
        o["total"] = sweepAccumTotal[step] * inv;
        // Wall-clock frame time over the same window. `cpu_frame_ms` MINUS `total` is the
        // non-GPU-shader part of the frame — CPU work, present/vsync pacing, driver overhead — and
        // once the GPU total drops below the frame-cap interval that difference is what actually
        // bounds frame rate, so it belongs in the same record as the GPU buckets rather than being
        // reconstructed from a separate one-frame sample.
        o["cpu_frame_ms"] = sweepAccumCpu[step] * inv;
        return o;
    };
    // CPU bucket breakdown, same windows. "other" is what the wall-clock frame cost beyond the GPU
    // total and every measured bucket — present/vsync wait, driver submit, App-side work, and any
    // CPU block that doesn't have a bucket yet. Reported rather than hidden precisely because a
    // large "other" is the signal that the cost is somewhere this table doesn't look.
    auto cpuBucketsOf = [&](int step)
    {
        nlohmann::json o;
        float measured = 0.0f;
        for (int c = 0; c < CPU_COUNT; ++c)
        {
            float v = sweepAccumCpuBucket[step][c] * inv;
            o[kCpuBucketKeys[c]] = v;
            measured += v;
        }
        float wall = sweepAccumCpu[step] * inv;
        o["measured_total"] = measured;
        o["other"] = wall - sweepAccumTotal[step] * inv - measured;
        return o;
    };

    // Restore the user's state BEFORE building the record, so the record's own
    // debug_disable_mask/time_scale fields describe the session rather than the sweep's last step.
    debugDisableMask = sweepSavedMask;
    timePaused = sweepSavedPaused;
    sweepActive = false;

    nlohmann::json j = buildPerfSnapshotJson(cpuDt);
    j["record_kind"] = "knockout_sweep";
    // Overwrite the EMA-derived gpu_timing_ms buildPerfSnapshotJson just filled in. At this instant
    // gpuMsSmoothed[] is still decaying out of the sweep's LAST knockout step, so it describes a
    // deliberately-broken renderer, not this viewpoint. The sweep's own baseline window is the
    // honest answer to "what does this scene cost", and putting it under the standard key keeps
    // sweep records directly comparable to plain snapshots in the same log.
    j["gpu_timing_ms"] = bucketsOf(0);

    nlohmann::json steps = nlohmann::json::array();
    const float baseTotal = sweepAccumTotal[0] * inv;
    // Rows the baseline mask already disabled were never measured — list them by key so a reader
    // can tell "this preset doesn't render that" apart from "that turned out to be free."
    nlohmann::json alreadyOff = nlohmann::json::array();
    for (int i = 0; i < kDebugToggleCount; ++i)
        if ((sweepSavedMask & kDebugToggles[i].bit) != 0u)
            alreadyOff.push_back(kDebugToggles[i].jsonKey);
    for (int si = 0; si < sweepBitCount; ++si)
    {
        const int i = sweepBits[si];
        nlohmann::json s;
        s["key"] = kDebugToggles[i].jsonKey;
        s["label"] = kDebugToggles[i].label;
        s["bit"] = kDebugToggles[i].bit;
        s["buckets"] = bucketsOf(si + 1);
        // Positive = this block costs that many ms. A knockout can legitimately come out slightly
        // NEGATIVE (measurement noise, or a skip that makes a later pass do more work because
        // nothing occludes it any more — bit 1024/scene depth is the standing example), so this is
        // deliberately not clamped: a negative number is information, not an error to hide.
        // si + 1, NOT i + 1. `i` is the row's index in kDebugToggles; `si` is its slot in the
        // accumulators, and the two only coincide when the baseline mask is 0 (which is why this
        // read correctly on Medium/Ultra and produced garbage on Planetarium, whose mask skips
        // eight rows: it indexed accumulator slots that were never written, so cost_ms came back as
        // the full baseline). The stored buckets were always right — only this scalar was wrong.
        s["cost_ms"] = baseTotal - sweepAccumTotal[si + 1] * inv;
        steps.push_back(s);
    }
    j["knockout_sweep"] = {
        {"settle_frames", kSweepSettleFrames},
        {"sample_frames", kSweepSampleFrames},
        {"baseline_mask", sweepSavedMask},
        {"baseline", bucketsOf(0)},
        {"baseline_cpu", cpuBucketsOf(0)},
        // Same mask, measured again after every knockout step. If baseline_end differs materially
        // from baseline, the scene moved during the sweep and every cost_ms carries that drift —
        // retake rather than reason around it.
        {"baseline_end", bucketsOf(sweepBitCount + 1)},
        {"baseline_drift_ms", sweepAccumTotal[sweepBitCount + 1] * inv - baseTotal},
        {"already_disabled", alreadyOff},
        {"steps", steps}};

    appendPerfRecord(j);
    lastSweepRecordJson = j.dump();
    ++sweepsCompleted;
    sweepDoneMsgTimer = 3.0f;
    printf("[SatelliteSim] Knockout sweep complete (%d steps measured, %d already disabled by the "
           "baseline mask 0x%X, baseline %.2f ms) -> profile_log.jsonl\n",
           sweepBitCount, kDebugToggleCount - sweepBitCount, sweepSavedMask, baseTotal);
}
