// SatelliteSimMitigationLab.cpp — Missions > Mitigation Lab tab (2026-12-13).
//
// Dedicated engineering & sky-impact laboratory for the two speculative mega-constellations:
//   1. SpaceX Starmind (independent SSO X-ring & 30 deg shell profiles): brightness mitigation toggle, independent
//      live bus pitch (0-40 deg) and array tilt (0-40 deg SSO, 0-15 deg 30 deg shells), named presets, live GPU sky
//      visibility counts (>20 deg alt, mag < 6 & IAU mag < 7), fleet GW power efficiency & loss, and two fixed
//      unstretched annotated views (live vector Side Profile + aspect-matched 3D SatMeshRenderer view).
//   2. Reflect Orbital (55 m quad-sail mirrors): min beam elevation (0-60 deg), target lock window (10-300 s),
//      max mirror slew rate (0.05-3.00 deg/s), named presets, live global mirror census & optical MW, local sky
//      glint/beam stats, and two fixed annotated views (live Orbital Profile + aspect-matched 3D mirror view).
#include "SatelliteSim.h"
#include "SatPhotometry.h"
#include "UIKitTypes.h"
#include "UIPalette.h"
#include "../UIRenderer.h"
#include "clay.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
constexpr float kPiF = 3.14159265358979323846f;
constexpr float kRadF = kPiF / 180.0f;

Clay_String csM(const char *s)
{
    return {false, (int32_t)std::strlen(s), s};
}

// Starmind AI1 solar cell geometry from data/satellite_models/spacex_ai_sat.json:
// 2 wings x 3 strips x (3.2333 m x 32.5 m) = 630.5 m^2 solar cell area per spacecraft.
constexpr double kStarmindArrayAreaM2 = 630.5;
constexpr double kSolarConstantWm2 = 1361.0;
constexpr double kSolarCellEff = 0.30; // triple-junction space PV
constexpr double kStarmindPeakKw = kStarmindArrayAreaM2 * kSolarConstantWm2 * kSolarCellEff * 1e-3; // ~257.4 kW

// Reflect Orbital quad-sail mirror from data/satellite_models/reflect_orbital.json:
// 55.0 m side -> 2819.3 m^2 aluminised film, ~0.85 specular reflectivity, ~0.78 mean cos(incidence).
constexpr double kReflectMirrorAreaM2 = 2819.3;
constexpr double kReflectMeanPowerMw = kReflectMirrorAreaM2 * kSolarConstantWm2 * 0.85 * 0.78 * 1e-6; // ~2.54 MW/mirror

struct StarmindPreset
{
    const char *id;
    const char *label;
    const char *tip;
    bool mitigate;
    float pitchSsoDeg;
    float pitch30Deg;
    float tiltSsoDeg;
    float tilt30Deg;
};
constexpr StarmindPreset kStarmindPresets[] = {
    {"unmitigated", "Unmitigated",
     "Filed base AI1 geometry: bright metal bus, sun-tracking arrays, 100% power, worst-case naked-eye sky.",
     false, 0.0f, 0.0f, 0.0f, 0.0f},
    {"balanced", "Balanced (Default)",
     "Recommended default: V3 dielectric nadir film + dark backsheet + 12 deg bus pitch + 15 deg array tilt on both shells (~96.6% power, -89% mag<6).",
     true, 12.0f, 12.0f, 15.0f, 15.0f},
    {"aggressive", "Aggressive Dark",
     "Steep 22 deg bus pitch + 30 deg SSO array tilt (30 deg shells at 15 deg cap): near-minimum brightness for ~91.6% fleet power.",
     true, 22.0f, 22.0f, 30.0f, 15.0f},
    {"max_tilt", "Max Tilt (40 deg)",
     "Upper envelope: 30 deg bus pitch + 40 deg SSO array tilt (76.6% SSO power). Shows diminishing sky returns vs Aggressive Dark.",
     true, 30.0f, 30.0f, 40.0f, 15.0f},
};

struct ReflectPreset
{
    const char *id;
    const char *label;
    const char *tip;
    float minElevDeg;
    float lockWindowS;
    float slewDegS;
};
constexpr ReflectPreset kReflectPresets[] = {
    {"baseline", "Baseline (Default)",
     "Default model: 20 deg min elevation (~5-6 min passes), 45 s lock window, 0.75 deg/s gossamer sail slew.",
     20.0f, 45.0f, 0.75f},
    {"grazing", "High-Yield Grazing",
     "Aggressive 10 deg elevation cutoff and fast 1.50 deg/s slew: longer passes & more lit sites, but heavy horizon glare.",
     10.0f, 90.0f, 1.50f},
    {"low_impact", "Low-Impact Cutoff",
     "Strict 40 deg elevation floor: tighter ground spots and minimal grazing skyglow, with fewer simultaneously lit sites.",
     40.0f, 30.0f, 0.75f},
    {"slow_sail", "Slow Sail Slew",
     "Conservative 0.25 deg/s structural slew cap for a 55 m tensioned sail: slower retargeting and lower duty cycle.",
     20.0f, 60.0f, 0.25f},
};

// Small 2D vector drawing helpers for the live schematic panel
void pushSeg(std::vector<UILineSeg> &v, float x0, float y0, float x1, float y1)
{
    v.push_back({x0, y0, x1, y1});
}

void pushDashed(std::vector<UILineSeg> &v, float x0, float y0, float x1, float y1, float dash = 5.0f, float gap = 4.0f)
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-3f) return;
    const float ux = dx / len, uy = dy / len;
    for (float s = 0.0f; s < len; s += dash + gap)
    {
        const float e = std::min(s + dash, len);
        v.push_back({x0 + ux * s, y0 + uy * s, x0 + ux * e, y0 + uy * e});
    }
}

void pushArrow(std::vector<UILineSeg> &v, float x0, float y0, float x1, float y1, float headLen = 6.0f)
{
    v.push_back({x0, y0, x1, y1});
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-3f) return;
    const float ux = dx / len, uy = dy / len;
    const float px = -uy, py = ux;
    v.push_back({x1, y1, x1 - ux * headLen + px * (0.45f * headLen), y1 - uy * headLen + py * (0.45f * headLen)});
    v.push_back({x1, y1, x1 - ux * headLen - px * (0.45f * headLen), y1 - uy * headLen - py * (0.45f * headLen)});
}

void pushArc(std::vector<UILineSeg> &v, float cx, float cy, float r, float a0Rad, float a1Rad, int segs = 12)
{
    if (std::abs(a1Rad - a0Rad) < 1e-3f) return;
    float px = cx + r * std::cos(a0Rad), py = cy + r * std::sin(a0Rad);
    for (int i = 1; i <= segs; ++i)
    {
        const float a = a0Rad + (a1Rad - a0Rad) * ((float)i / (float)segs);
        const float nx = cx + r * std::cos(a), ny = cy + r * std::sin(a);
        v.push_back({px, py, nx, ny});
        px = nx;
        py = ny;
    }
}
} // namespace

// ── Live JSON summary for harness (`missions mitigation`) ───────────────────────────────────────────────────────────
// The lab's 3D view and slider tracks are hit-tested by their boxes, which go on past the scrolled list's edge (under the
// tabs, outside the window): a press there is not theirs.
bool SatelliteSim::overMsList(const UIInput &inp) const
{
    const Clay_ElementData d = Clay_GetElementData(CLAY_ID("MsList"));
    return d.found && inp.mouseX >= d.boundingBox.x && inp.mouseX < d.boundingBox.x + d.boundingBox.width &&
           inp.mouseY >= d.boundingBox.y && inp.mouseY < d.boundingBox.y + d.boundingBox.height;
}

nlohmann::json SatelliteSim::mitigationLabJson() const
{
    int ciSso = -1, ci30 = -1, ciRef = -1;
    for (int i = 0; i < (int)constellations.size(); ++i)
    {
        const std::string &n = constellations[(size_t)i].name;
        if (n.find("Starmind") != std::string::npos)
        {
            if (n.find("sun-synchronous") != std::string::npos || n.find("X-ring") != std::string::npos)
                ciSso = i;
            else
                ci30 = i;
        }
        else if (ciRef < 0 && isReflectOrbital(n)) // (the first of its bands: the one the 3D view shows)
            ciRef = i;
    }

    auto effTiltDegFor = [&](int ci) -> double {
        if (ci < 0) return 0.0;
        const ConstellationConfig &c = constellations[(size_t)ci];
        const int ti = (constMitigation && c.typeIdxMitigated >= 0) ? c.typeIdxMitigated : c.typeIdx;
        if (ti < 0 || ti >= (int)satTypes.size()) return 0.0;
        const SatelliteType &t = satTypes[(size_t)ti];
        for (const AttitudeGroup &g : t.groups)
            if (g.jointMode == JointMode::FlareMitigationTilt)
                return glm::degrees(attFlareTiltRad(g, glm::radians((double)flareMitigationTiltDeg)));
        return 0.0;
    };

    const uint64_t nSso = (ciSso >= 0 && constellations[(size_t)ciSso].enabled) ? (uint64_t)constellations[(size_t)ciSso].orbitCount : 0ull;
    const uint64_t n30 = (ci30 >= 0 && constellations[(size_t)ci30].enabled) ? (uint64_t)constellations[(size_t)ci30].orbitCount : 0ull;
    const double tiltSso = effTiltDegFor(ciSso);
    const double tilt30 = effTiltDegFor(ci30);
    const double effSso = std::cos(glm::radians(tiltSso));
    const double eff30 = std::cos(glm::radians(tilt30));
    const double maxGw = (double)(nSso + n30) * kStarmindPeakKw * 1e-6;
    const double netGw = ((double)nSso * effSso + (double)n30 * eff30) * kStarmindPeakKw * 1e-6;
    const double fleetEffPct = (nSso + n30) > 0 ? (netGw / std::max(maxGw, 1e-9)) * 100.0 : 100.0;

    SatStatsConstLive sSso{}, s30{}, sRef{};
    const bool hasSso = satStatsLiveConst(ciSso, sSso);
    const bool has30 = satStatsLiveConst(ci30, s30);
    const bool hasRef = satStatsLiveReflect(sRef);

    nlohmann::json j;
    j["focus"] = mitLabFocus == 0 ? "starmind" : "reflect";
    j["starmind"] = {
        {"mitigation_on", constMitigation},
        {"editing_shell", mitLabStarmindShell == 0 ? "sso" : "30deg"},
        {"bus_pitch_deg", starmindBusPitchDeg},
        {"bus_pitch_sso_deg", starmindBusPitchDeg},
        {"bus_pitch_30_deg", starmindBusPitch30Deg},
        {"array_tilt_sso_deg", starmindArrayTiltSsoDeg},
        {"array_tilt_30_deg", starmindArrayTilt30Deg},
        {"flare_tilt_slider_deg", flareMitigationTiltDeg},
        {"sso_enabled", ciSso >= 0 && constellations[(size_t)ciSso].enabled},
        {"shells30_enabled", ci30 >= 0 && constellations[(size_t)ci30].enabled},
        {"eff_tilt_sso_deg", tiltSso},
        {"eff_tilt_30_deg", tilt30},
        {"power_eff_sso_pct", effSso * 100.0},
        {"power_eff_30_pct", eff30 * 100.0},
        {"fleet_power_eff_pct", fleetEffPct},
        {"fleet_peak_gw", netGw},
        {"fleet_lost_gw", std::max(0.0, maxGw - netGw)},
        {"active_sats", nSso + n30},
        {"sky_live", hasSso || has30},
        {"vis_mag6_above20", sSso.visMag6Above20 + s30.visMag6Above20},
        {"vis_mag7_above20", sSso.visMag7Above20 + s30.visMag7Above20},
        {"sunlit_above_horiz", sSso.sunlit + s30.sunlit},
        {"peak_mag", std::min(sSso.peakMag, s30.peakMag)},
    };
    j["reflect"] = {
        {"enabled", ciRef >= 0 && constellations[(size_t)ciRef].enabled},
        {"min_elev_deg", reflectorMinElevDeg},
        {"lock_window_s", reflectorLockWindowS},
        {"slew_rate_deg_s", mirrorMaxRateDegPerSec},
        {"beam_gain", beamGain},
        {"show_beams", showBeamDebugRays},
        {"matte_black_booms", reflectMatteBooms},
        {"global_mirrors", rsMirrors},
        {"global_lit_mirrors", rsLit},
        {"global_duty_pct", rsMirrors > 0 ? 100.0 * (double)rsLit / (double)rsMirrors : 0.0},
        {"global_lit_sites", rsRows.size()},
        {"global_reflected_mw", (double)rsLit * kReflectMeanPowerMw},
        {"active_beams_local", lastActiveBeamCount},
        {"ground_spots_local", lastGroundBeamCount},
        {"sky_live", hasRef},
        {"vis_mag6_above20", sRef.visMag6Above20},
        {"glints_above20", sRef.glintsAbove20},
        {"peak_mag", sRef.peakMag},
    };
    return j;
}

// ── Missions > Mitigation Lab tab ───────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::buildMitigationLabTab(const UIInput &inp, UIRenderer &ui)
{
    satStatsWant(30);        // live GPU sky census for Starmind & Reflect visibility
    reflectorCensusWant(30); // live global Reflect mirror census

    auto text = [&](const char *s, Clay_Color c, int size, bool wrap = false) {
        CLAY_TEXT(csM(s), CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size),
                                            .wrapMode = wrap ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE}));
    };

    // Inline drag + stepper slider (avoids touching Settings' kCloudSliderSlots arrays).
    if (!inp.lmbDown)
        mitLabDragSlider = -1;
    auto labSlider = [&](int id, const char *label, float &val, float lo, float hi, float step,
                         const char *fmt, const char *tip, bool enabled = true) -> bool {
        bool changed = false;
        const float orig = val;
        if (phone::active())
        {
            const float was = val;
            if (enabled && phoneSlider(inp, ui, CLAY_IDI("MitSldRow", id), label, val, lo, hi, step, fmt))
                changed = val != was;
            return changed;
        }
        CLAY(CLAY_IDI("MitSldRow", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                    .padding = {2, 2, 2, 2},
                                                    .childGap = 6,
                                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (tip)
                ui.tooltip(inp, Clay_Hovered(), tip, fs(11));
            CLAY(CLAY_IDI("MitSldLbl", id), {.layout = {.sizing = {CLAY_SIZING_FIXED(144.0f), CLAY_SIZING_FIT(0)}}})
            {
                text(label, enabled ? Pal::textPrimary : Pal::textDim, 11);
            }
            if (uiButton(inp, ui, "MitSldDec", id, "-", nullptr, false, enabled))
            {
                val = std::clamp(std::round((val - step) / step) * step, lo, hi);
                changed = true;
            }
            const Clay_ElementId trkId = CLAY_IDI("MitSldTrk", id);
            const Clay_ElementData trkBox = Clay_GetElementData(trkId);
            const bool overTrk = enabled && trkBox.found && overMsList(inp) && inp.mouseX >= trkBox.boundingBox.x &&
                                 inp.mouseX <= trkBox.boundingBox.x + trkBox.boundingBox.width &&
                                 inp.mouseY >= trkBox.boundingBox.y - 4.0f &&
                                 inp.mouseY <= trkBox.boundingBox.y + trkBox.boundingBox.height + 4.0f;
            if (overTrk && inp.lmbPressed && !msChrome.dragging && msChrome.resizeEdge == kResizeNone)
                mitLabDragSlider = id;
            if (enabled && mitLabDragSlider == id && trkBox.found && trkBox.boundingBox.width > 4.0f)
            {
                const float f = std::clamp((inp.mouseX - trkBox.boundingBox.x) / trkBox.boundingBox.width, 0.0f, 1.0f);
                const float raw = lo + f * (hi - lo);
                val = std::clamp(std::round(raw / step) * step, lo, hi);
                changed = true;
            }
            const float frac = std::clamp((val - lo) / std::max(hi - lo, 1e-6f), 0.0f, 1.0f);
            CLAY(trkId, {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(12.0f)},
                                    .padding = {0, 0, 4, 4},
                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER}},
                         .cornerRadius = CLAY_CORNER_RADIUS(3)})
            {
                CLAY(CLAY_IDI("MitSldBg", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(4.0f)}},
                                                .backgroundColor = Pal::trackBg,
                                                .cornerRadius = CLAY_CORNER_RADIUS(2)})
                {
                    CLAY(CLAY_IDI("MitSldFill", id), {.layout = {.sizing = {CLAY_SIZING_PERCENT(frac), CLAY_SIZING_GROW(0)}},
                                                      .backgroundColor = enabled ? Pal::progressFill : Pal::textDim,
                                                      .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
                }
            }
            if (uiButton(inp, ui, "MitSldInc", id, "+", nullptr, false, enabled))
            {
                val = std::clamp(std::round((val + step) / step) * step, lo, hi);
                changed = true;
            }
            CLAY(CLAY_IDI("MitSldVal", id), {.layout = {.sizing = {CLAY_SIZING_FIXED(58.0f), CLAY_SIZING_FIT(0)},
                                                        .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
            {
                text(msStr(fmt, val), enabled ? Pal::volValue : Pal::textDim, 11);
            }
        }
        return changed && std::abs(val - orig) > 1e-6f;
    };

    // Locate Starmind (SSO + 30 deg) and Reflect Orbital in the active roster
    int ciSso = -1, ci30 = -1, ciRef = -1;
    for (int i = 0; i < (int)constellations.size(); ++i)
    {
        const std::string &n = constellations[(size_t)i].name;
        if (n.find("Starmind") != std::string::npos)
        {
            if (n.find("sun-synchronous") != std::string::npos || n.find("X-ring") != std::string::npos)
                ciSso = i;
            else
                ci30 = i;
        }
        else if (ciRef < 0 && isReflectOrbital(n)) // (the first of its bands: the one the 3D view shows)
            ciRef = i;
    }

    // ── Constellation switcher ──
    {
        static const char *kFocusLabels[] = {"SpaceX Starmind", "Reflect Orbital"};
        static const char *kFocusTips[] = {
            "Orbital data center megaconstellation: independent SSO & 30 deg shell pitch/tilt profiles, fleet GW cost & sky impact",
            "Space solar reflector constellation: elevation cutoffs, target lock window, sail slew rate & global optical yield"};
        const int picked = uiSegmented(inp, ui, "MitFocus", kFocusLabels, kFocusTips, 2, mitLabFocus);
        if (picked >= 0)
            mitLabFocus = picked;
    }

    // Apply a clean fixed camera angle to the 3D showcase panel (no dizzying auto-spin)
    auto applyFixed3dAngle = [&](int preset) {
        if (infoChrome.open || viewerChrome.open) return;
        viewerAim = 0;
        viewerSpin = false;
        if (preset == 1)      { viewerYawDeg = 90.0f; viewerPitchDeg = 4.0f; }   // Side profile
        else if (preset == 2) { viewerYawDeg = 0.0f;  viewerPitchDeg = 82.0f; }  // Nadir / top-down
        else                  { viewerYawDeg = 38.0f; viewerPitchDeg = 20.0f; }  // 3/4 Sun showcase
    };

    // ── Keep the shared 3D model viewer pointed at the active lab spacecraft ──
    auto pickLabSatellite = [&](bool force) {
        if (infoChrome.open && !force) return;
        const int targetConst = (mitLabFocus == 0) ? (mitLabStarmindShell == 0 ? ciSso : ci30) : ciRef;
        if (targetConst < 0 || targetConst >= (int)constellations.size()) return;
        const ConstellationConfig &cc = constellations[(size_t)targetConst];
        const int wantType = (mitLabFocus == 0 && constMitigation && cc.typeIdxMitigated >= 0) ? cc.typeIdxMitigated : cc.typeIdx;
        if (wantType < 0 || wantType >= (int)satTypes.size()) return;
        const bool switched = force || mitLabLastFocus != mitLabFocus || mitLabLastShell != mitLabStarmindShell ||
                              mitLabLastMit != constMitigation || viewerType != wantType;
        if (!switched) return;
        int satIdx = pickViewerSatellite(targetConst);
        if (satIdx >= 0 && satIdx < (int)satOrbits.size())
        {
            openModelViewer(wantType, satTypes[(size_t)wantType].name.c_str(), satOrbits[(size_t)satIdx].altM, satIdx, false, false);
            mitLabLastSat = satIdx;
        }
        else
        {
            openModelViewer(wantType, satTypes[(size_t)wantType].name.c_str(), 620000.0f, -1, false, false);
            mitLabLastSat = -1;
        }
        applyFixed3dAngle(mitLabViewPreset);
        mitLabLastFocus = mitLabFocus;
        mitLabLastShell = mitLabStarmindShell;
        mitLabLastMit = constMitigation;
    };
    pickLabSatellite(false);

    // ── Honest speculative banner ──
    CLAY(CLAY_ID("MitSpecBanner"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                               .padding = {8, 8, 5, 5},
                                               .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                    .backgroundColor = Pal::cardBg,
                                    .cornerRadius = CLAY_CORNER_RADIUS(4),
                                    .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
    {
        if (mitLabFocus == 0)
            text("SPECULATIVE MODEL: SpaceX has not committed to optical mitigations for Starmind. SSO X-Ring and 30 deg shells have independent bus pitch & array tilt profiles below.",
                 Pal::textDim, 10, true);
        else
            text("SPECULATIVE MODEL: Reflect Orbital's 55 m quad-sail mirror and first 600-625 km SSO shells follow published plans, the 50,000 mirrors in three altitude bands are a guess; elevation cutoff, lock window, and sail slew rate explore yield vs glare.",
                 Pal::textDim, 10, true);
    }

    // Precompute effective tilts so both the live schematic diagram and metrics share identical numbers
    auto effTiltDegFor = [&](int ci) -> double {
        if (ci < 0) return 0.0;
        const ConstellationConfig &c = constellations[(size_t)ci];
        const int ti = (constMitigation && c.typeIdxMitigated >= 0) ? c.typeIdxMitigated : c.typeIdx;
        if (ti < 0 || ti >= (int)satTypes.size()) return 0.0;
        const SatelliteType &t = satTypes[(size_t)ti];
        for (const AttitudeGroup &g : t.groups)
            if (g.jointMode == JointMode::FlareMitigationTilt)
                return glm::degrees(attFlareTiltRad(g, glm::radians((double)flareMitigationTiltDeg)));
        return 0.0;
    };
    const double tiltSso = effTiltDegFor(ciSso);
    const double tilt30 = effTiltDegFor(ci30);

    // What fits on one row of this window (desktop; a phone has its own stacking). Decided from fixed labels and the
    // window's width only: a number that changes every frame never moves a row.
    const float rowW = msChrome.w - 44.0f;
    const bool desk = !phone::active();
    const auto btnW = [&](const char *s) { return ui.textAdvance(s, (int)strlen(s), (float)fs(11), false) + 16.0f; };
    const auto fourInRow = [&](const char *const (&l)[4]) { // four equal buttons, 4 px apart
        float widest = 0.0f;
        for (const char *s : l) widest = std::max(widest, btnW(s));
        return !desk || widest * 4.0f + 12.0f <= rowW;
    };
    // Four readouts with their second numbers, else 2 x 2: the longest of the tab as a sample, in uiMetricStrip's own sizes.
    const char *sampleVal = mitLabFocus == 0 ? "11375" : "985";
    const char *sampleSub = mitLabFocus == 0 ? "SSO 11375 / 30d 0" : "19.7% of 5000";
    const float statW = ui.textAdvance(sampleVal, (int)strlen(sampleVal), (float)fs(15), false) +
                        ui.textAdvance(sampleSub, (int)strlen(sampleSub), (float)fs(10), false) + 5.0f + 14.0f;
    const bool statsInRow = !desk || statW * 4.0f + 7.0f <= rowW; // (+ the strip's padding and dividers)

    // ── Two fixed, unstretched, annotated views: Left = live vector Side Profile, Right = aspect-matched 3D view ──
    {
        const float viewH = std::clamp((msChrome.w - 44.0f) * 0.32f, 152.0f, 186.0f);
        const Clay_ElementData diagBox = Clay_GetElementData(CLAY_ID("MitLabDiagram"));
        const float dw = (diagBox.found && diagBox.boundingBox.width > 40.0f) ? diagBox.boundingBox.width : std::max(210.0f, (msChrome.w - 48.0f) * 0.5f);
        const float dh = (diagBox.found && diagBox.boundingBox.height > 40.0f) ? diagBox.boundingBox.height : viewH;

        for (int i = 0; i < kMitLabLineLayers; ++i) mitLabSegs[i].clear();
        mitLabDiagRuns.clear();
        mitLabDiagQuads.clear();
        mitLabViewRuns.clear();
        mitLabViewQuads.clear();
        mitLabLabelStrs.clear();
        mitLabLabelStrs.reserve(24);

        const float labelFs = (float)fs(10);
        auto addLabel = [&](std::vector<UITextRun> &runs, std::vector<UITextQuad> &quads,
                            float x, float y, const char *s, bool pill = false,
                            glm::vec4 pillCol = glm::vec4(0.06f, 0.08f, 0.11f, 0.78f)) {
            mitLabLabelStrs.emplace_back(s);
            const std::string &stored = mitLabLabelStrs.back();
            if (pill)
            {
                const float adv = ui.textAdvance(stored.c_str(), (int)stored.size(), labelFs, false);
                quads.push_back({x - 3.0f, y - 1.0f, adv + 6.0f, labelFs + 3.0f, pillCol});
            }
            runs.push_back({stored.c_str(), (int)stored.size(), x, y});
        };
        const auto wide = [&](const char *s) { return ui.textAdvance(s, (int)strlen(s), labelFs, false); };
        const float labelRow = std::max(15.0f, labelFs + 3.0f); // stacked labels

        // Layer palette: 0 = Earth/Nadir/Grid, 1 = Sun, 2 = Bus/Mirror, 3 = Solar Wing/Beam, 4 = Glint/Cutoff, 5 = Arcs
        const glm::vec4 cEarth(0.36f, 0.56f, 0.78f, 0.85f);
        const glm::vec4 cSun(0.98f, 0.80f, 0.30f, 0.95f);
        const glm::vec4 cBus(0.90f, 0.93f, 0.97f, 0.95f);
        const glm::vec4 cArray(0.38f, 0.76f, 0.98f, 0.95f);
        const glm::vec4 cArc(0.68f, 0.74f, 0.82f, 0.72f);
        glm::vec4 cGlint(0.32f, 0.90f, 0.58f, 0.95f);

        const float cx = dw * 0.50f;
        const float cy = dh * 0.44f;

        // Curved Earth limb cleanly contained inside the bottom of the diagram
        const float earthY = dh - 16.0f;
        const float limbR = dw * 1.95f;
        const float limbHalfAng = std::asin(std::clamp((dw * 0.46f) / std::max(limbR, 1.0f), 0.05f, 0.45f));
        pushArc(mitLabSegs[0], cx, earthY + limbR, limbR, -0.5f * kPiF - limbHalfAng, -0.5f * kPiF + limbHalfAng, 22);

        if (mitLabFocus == 0)
        {
            const bool is30 = (mitLabStarmindShell == 1);
            const float pitchDeg = constMitigation ? (is30 ? starmindBusPitch30Deg : starmindBusPitchDeg) : 0.0f;
            const float tiltDeg = (float)(is30 ? tilt30 : tiltSso);
            const float floorDeg = is30 ? 45.0f : 20.0f;
            const bool glintClear = constMitigation && pitchDeg >= 10.0f;
            cGlint = glintClear ? glm::vec4(0.32f, 0.90f, 0.58f, 0.95f) : glm::vec4(0.96f, 0.42f, 0.28f, 0.95f);

            // Dashed Nadir vector (straight down from spacecraft to Earth) & horizontal reference
            pushDashed(mitLabSegs[0], cx, cy, cx, earthY - 2.0f, 4.0f, 3.0f);
            pushDashed(mitLabSegs[5], cx - 64.0f, cy, cx + 64.0f, cy, 3.0f, 4.0f);

            // Incoming low twilight Sun ray from left-below limb (+12 deg above horizon)
            const float sunInAng = 12.0f * kRadF;
            const float sx0 = cx - 82.0f * std::cos(sunInAng), sy0 = cy + 82.0f * std::sin(sunInAng);
            pushArrow(mitLabSegs[1], sx0, sy0, cx - 10.0f * std::cos(sunInAng), cy + 10.0f * std::sin(sunInAng), 6.0f);

            // Bus body pitched by `pitchDeg` so its nadir mirror face tilts away from the Sun
            const float pRad = pitchDeg * kRadF;
            const float bx = std::cos(pRad), by = -std::sin(pRad); // bus long axis (tilted up on sunward left side)
            const float nx = -by, ny = bx;                         // bus nadir normal (downward, rotated right away from Sun)
            const float busHalf = 22.0f, busThick = 4.5f;
            // Top & bottom faces of flat PEZ bus
            pushSeg(mitLabSegs[2], cx - bx * busHalf - nx * busThick, cy - by * busHalf - ny * busThick,
                    cx + bx * busHalf - nx * busThick, cy + by * busHalf - ny * busThick);
            pushSeg(mitLabSegs[2], cx - bx * busHalf + nx * busThick, cy - by * busHalf + ny * busThick,
                    cx + bx * busHalf + nx * busThick, cy + by * busHalf + ny * busThick);
            pushSeg(mitLabSegs[2], cx - bx * busHalf - nx * busThick, cy - by * busHalf - ny * busThick,
                    cx - bx * busHalf + nx * busThick, cy - by * busHalf + ny * busThick);
            pushSeg(mitLabSegs[2], cx + bx * busHalf - nx * busThick, cy + by * busHalf - ny * busThick,
                    cx + bx * busHalf + nx * busThick, cy + by * busHalf + ny * busThick);
            // Bus pitch angle arc from nadir (+Y) to bus nadir normal
            if (pitchDeg > 1.0f)
                pushArc(mitLabSegs[5], cx, cy, 24.0f, 0.5f * kPiF - pRad, 0.5f * kPiF, 10);

            // Specular mirror reflection of the twilight Sun off the nadir mirror film
            // Incident unit vector toward bus: (cos(sunInAng), -sin(sunInAng))
            const float ix = std::cos(sunInAng), iy = -std::sin(sunInAng);
            const float dn = ix * nx + iy * ny;
            const float rx = ix - 2.0f * dn * nx, ry = iy - 2.0f * dn * ny;
            pushArrow(mitLabSegs[4], cx + nx * busThick, cy + ny * busThick,
                      cx + nx * busThick + rx * 62.0f, cy + ny * busThick + ry * 62.0f, 6.0f);

            // Solar array wing tilted upward from sun-tracking toward zenith by `tiltDeg`
            // Drawn on the upper-left / zenith side so the angle vs horizon floor is unmistakable
            const float arrElevRad = (floorDeg + tiltDeg * 0.7f) * kRadF;
            const float wx = std::cos(arrElevRad), wy = -std::sin(arrElevRad);
            // Wing mast & panel
            pushSeg(mitLabSegs[3], cx - wx * 40.0f, cy - wy * 18.0f - 18.0f, cx + wx * 40.0f, cy + wy * 18.0f - 18.0f);
            pushSeg(mitLabSegs[3], cx - wx * 40.0f, cy - wy * 18.0f - 16.0f, cx + wx * 40.0f, cy + wy * 18.0f - 16.0f);
            // Array normal arrow showing tilt away from Earth
            const float anx = -std::sin(tiltDeg * kRadF), any = -std::cos(tiltDeg * kRadF);
            pushArrow(mitLabSegs[3], cx, cy - 17.0f, cx + anx * 26.0f, cy - 17.0f + any * 26.0f, 5.0f);
            if (tiltDeg > 1.0f)
                pushArc(mitLabSegs[5], cx, cy - 17.0f, 18.0f, -0.5f * kPiF - tiltDeg * kRadF, -0.5f * kPiF, 10);

            // Annotations
            addLabel(mitLabDiagRuns, mitLabDiagQuads, 6.0f, 5.0f,
                     is30 ? "SIDE PROFILE | 30 DEG SHELL" : "SIDE PROFILE | SSO X-RING", true);
            addLabel(mitLabDiagRuns, mitLabDiagQuads, 6.0f, cy + 16.0f, "SUN");
            const glm::vec4 glintCol = glintClear ? glm::vec4(0.06f, 0.22f, 0.14f, 0.85f) : glm::vec4(0.32f, 0.10f, 0.08f, 0.85f);
            if (dw < std::max(230.0f, 18.0f * labelFs))
            {
                // A phone upright or a narrow window: half the width, larger type. The numbers go beside the nadir line, under the satellite, the
                // verdict on its other side, NADIR under the limb.
                const char *rows[3] = {msStr("Pitch %.0f deg", pitchDeg), msStr("Tilt %.0f deg", tiltDeg), msStr("Floor %.0f deg", floorDeg)};
                for (int i = 0; i < 3; ++i)
                    addLabel(mitLabDiagRuns, mitLabDiagQuads, std::max(cx + 6.0f, dw - 6.0f - wide(rows[i])), cy + 17.0f + 16.0f * i, rows[i], true);
                addLabel(mitLabDiagRuns, mitLabDiagQuads, 6.0f, cy + 33.0f, "GLINT", true, glintCol);
                addLabel(mitLabDiagRuns, mitLabDiagQuads, 6.0f, cy + 49.0f, glintClear ? "LIMB CLEAR" : "TO EARTH", true, glintCol);
                addLabel(mitLabDiagRuns, mitLabDiagQuads, cx - 0.5f * wide("NADIR"), earthY + 1.0f, "NADIR");
            }
            else
            {
            const char *rows[3] = {msStr("Pitch %.0f deg", pitchDeg), msStr("Tilt %.0f deg", tiltDeg), msStr("Floor %.0f deg", floorDeg)};
            for (int i = 0; i < 3; ++i)
                addLabel(mitLabDiagRuns, mitLabDiagQuads, dw - 6.0f - wide(rows[i]), 22.0f + labelRow * i, rows[i], true);
            const char *verdict = glintClear ? "GLINT: LIMB CLEAR" : "GLINT -> EARTH";
            addLabel(mitLabDiagRuns, mitLabDiagQuads, cx - 5.0f - wide("NADIR"), earthY - 14.0f, "NADIR"); // left of its line, the verdict right
            addLabel(mitLabDiagRuns, mitLabDiagQuads, dw - 6.0f - wide(verdict), dh - 26.0f, verdict, true, glintCol);
            }
        }
        else
        {
            // Reflect Orbital: grazing Sun -> tilted 55 m mirror -> ground target + Min Elev cutoff wedge
            cGlint = glm::vec4(0.98f, 0.54f, 0.24f, 0.90f);
            const float tgtX = cx + dw * 0.16f, tgtY = earthY - 2.0f;
            const float satX = cx - dw * 0.04f, satY = dh * 0.34f;

            // Ground target marker + local horizontal at target
            pushSeg(mitLabSegs[0], tgtX - 5.0f, tgtY, tgtX + 5.0f, tgtY);
            pushSeg(mitLabSegs[0], tgtX, tgtY - 5.0f, tgtX, tgtY + 5.0f);
            pushDashed(mitLabSegs[5], tgtX - 88.0f, tgtY, tgtX + 26.0f, tgtY, 3.0f, 3.0f);

            // Min Elevation cutoff ray from target site
            const float minElRad = std::clamp(reflectorMinElevDeg, 1.0f, 65.0f) * kRadF;
            const float cLen = 78.0f;
            pushDashed(mitLabSegs[4], tgtX, tgtY, tgtX - cLen * std::cos(minElRad), tgtY - cLen * std::sin(minElRad), 4.0f, 3.0f);
            pushArc(mitLabSegs[5], tgtX, tgtY, 30.0f, kPiF, kPiF + minElRad, 10);

            // Incoming grazing Sun ray from left
            pushArrow(mitLabSegs[1], 14.0f, satY + 12.0f, satX - 10.0f, satY + 1.0f, 6.0f);
            // Reflected sunlight beam from mirror down to target site
            pushArrow(mitLabSegs[3], satX, satY, tgtX - 3.0f, tgtY - 4.0f, 6.0f);

            // Mirror sail aligned to exact half-angle bisector between Sun and target beam
            const glm::vec2 toSun = glm::normalize(glm::vec2(14.0f - satX, 12.0f));
            const glm::vec2 toTgt = glm::normalize(glm::vec2(tgtX - satX, tgtY - satY));
            const glm::vec2 mNorm = glm::normalize(toSun + toTgt);
            const glm::vec2 mTang(-mNorm.y, mNorm.x);
            pushSeg(mitLabSegs[2], satX - mTang.x * 24.0f, satY - mTang.y * 24.0f,
                    satX + mTang.x * 24.0f, satY + mTang.y * 24.0f);
            pushSeg(mitLabSegs[2], satX - mTang.x * 24.0f - mNorm.x * 2.0f, satY - mTang.y * 24.0f - mNorm.y * 2.0f,
                    satX + mTang.x * 24.0f - mNorm.x * 2.0f, satY + mTang.y * 24.0f - mNorm.y * 2.0f);
            pushArrow(mitLabSegs[5], satX, satY, satX + mNorm.x * 20.0f, satY + mNorm.y * 20.0f, 4.5f);

            addLabel(mitLabDiagRuns, mitLabDiagQuads, 6.0f, 5.0f, "ORBITAL BEAM PROFILE", true);
            addLabel(mitLabDiagRuns, mitLabDiagQuads, 8.0f, satY + 18.0f, "SUN");
            // The sail's name stands left of it (its other side holds the numbers), TARGET under the limb.
            addLabel(mitLabDiagRuns, mitLabDiagQuads, std::max(6.0f, satX - 28.0f - wide("55m SAIL")), satY - 26.0f, "55m SAIL");
            const char *rows[3] = {msStr("Min El %.0f deg", reflectorMinElevDeg), msStr("Lock %.0f s", reflectorLockWindowS),
                                   msStr("Slew %.2f d/s", mirrorMaxRateDegPerSec)};
            for (int i = 0; i < 3; ++i)
                addLabel(mitLabDiagRuns, mitLabDiagQuads, dw - 6.0f - wide(rows[i]), 22.0f + labelRow * i, rows[i], true);
            addLabel(mitLabDiagRuns, mitLabDiagQuads, tgtX - 0.5f * wide("TARGET"), std::min(earthY + 2.0f, dh - labelFs - 1.0f), "TARGET");
        }

        const glm::vec4 layerCol[kMitLabLineLayers] = {cEarth, cSun, cBus, cArray, cGlint, cArc};
        const float layerThick[kMitLabLineLayers] = {1.5f, 1.8f, 2.2f, 2.0f, 2.0f, 1.1f};
        for (int i = 0; i < kMitLabLineLayers; ++i)
        {
            mitLabLines[i].segs = mitLabSegs[i].data();
            mitLabLines[i].count = (int)mitLabSegs[i].size();
            mitLabLines[i].color = layerCol[i];
            mitLabLines[i].thickness = layerThick[i];
        }
        mitLabDiagText.runs = mitLabDiagRuns.data();
        mitLabDiagText.runCount = (int)mitLabDiagRuns.size();
        mitLabDiagText.quads = mitLabDiagQuads.data();
        mitLabDiagText.quadCount = (int)mitLabDiagQuads.size();
        mitLabDiagText.fontSize = labelFs;
        mitLabDiagText.color = glm::vec4(0.92f, 0.94f, 0.97f, 0.96f);

        // Right 3D view corner annotation badge
        static const char *kViewNames[3] = {"3D | 3/4 VIEW", "3D | SIDE VIEW", "3D | NADIR VIEW"};
        addLabel(mitLabViewRuns, mitLabViewQuads, 6.0f, 5.0f, kViewNames[std::clamp(mitLabViewPreset, 0, 2)], true);
        if (mitLabFocus == 0)
            addLabel(mitLabViewRuns, mitLabViewQuads, 6.0f, viewH - 18.0f,
                     mitLabStarmindShell == 0 ? "SSO X-Ring (drag to orbit)" : "30 deg Shell (drag to orbit)", true);
        else
            addLabel(mitLabViewRuns, mitLabViewQuads, 6.0f, viewH - 18.0f, "55m Quad-Sail (drag to orbit)", true);
        mitLabViewText.runs = mitLabViewRuns.data();
        mitLabViewText.runCount = (int)mitLabViewRuns.size();
        mitLabViewText.quads = mitLabViewQuads.data();
        mitLabViewText.quadCount = (int)mitLabViewQuads.size();
        mitLabViewText.fontSize = labelFs;
        mitLabViewText.color = glm::vec4(0.90f, 0.93f, 0.97f, 0.92f);

        // Two equal side-by-side panels
        const Clay_ElementData viewBox = Clay_GetElementData(CLAY_ID("MitLabViewer"));
        const float vw = (viewBox.found && viewBox.boundingBox.width > 40.0f) ? viewBox.boundingBox.width : dw;
        const float vh = (viewBox.found && viewBox.boundingBox.height > 40.0f) ? viewBox.boundingBox.height : viewH;
        CLAY(CLAY_ID("MitDualViews"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(viewH)},
                                                  .childGap = 6,
                                                  .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            // Left: live annotated engineering schematic (linear Clay_Color {2,3,5} = sleek dark slate on sRGB swapchain)
            CLAY(CLAY_ID("MitLabDiagram"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                            .backgroundColor = {2, 3, 5, 255},
                                            .cornerRadius = CLAY_CORNER_RADIUS(4),
                                            .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
            {
                for (int i = 0; i < kMitLabLineLayers; ++i)
                {
                    if (mitLabLines[i].count <= 0) continue;
                    CLAY(CLAY_IDI("MitDiagL", i),
                         {.layout = {.sizing = {CLAY_SIZING_FIXED(dw), CLAY_SIZING_FIXED(dh)}},
                          .floating = {.zIndex = 11,
                                       .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                        .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                       .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                       .attachTo = CLAY_ATTACH_TO_PARENT,
                                       .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT}, // (the list scrolls: cut at its edge)
                          .custom = {.customData = &mitLabLines[i]}}) {}
                }
                CLAY(CLAY_ID("MitDiagTxt"),
                     {.layout = {.sizing = {CLAY_SIZING_FIXED(dw), CLAY_SIZING_FIXED(dh)}},
                      .floating = {.zIndex = 12,
                                   .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                    .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                   .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                   .attachTo = CLAY_ATTACH_TO_PARENT,
                                   .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT},
                      .custom = {.customData = &mitLabDiagText}}) {}
            }

            // Right: fixed, aspect-matched 3D model render (zero stretch!)
            CLAY(CLAY_ID("MitLabViewerBox"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                              .backgroundColor = {0, 0, 0, 255},
                                              .cornerRadius = CLAY_CORNER_RADIUS(4),
                                              .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
            {
                UIImage *imgPtr = meshRenderer.viewerRendered()
                                      ? (mitLabViewerImg.imageId ? &mitLabViewerImg : &viewerImageMini)
                                      : nullptr;
                CLAY(CLAY_ID("MitLabViewer"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                               .custom = {.customData = imgPtr}})
                {
                    CLAY(CLAY_ID("MitViewTxt"),
                         {.layout = {.sizing = {CLAY_SIZING_FIXED(vw), CLAY_SIZING_FIXED(vh)}},
                          .floating = {.zIndex = 12,
                                       .attachPoints = {.element = CLAY_ATTACH_POINT_LEFT_TOP,
                                                        .parent = CLAY_ATTACH_POINT_LEFT_TOP},
                                       .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
                                       .attachTo = CLAY_ATTACH_TO_PARENT,
                                       .clipTo = CLAY_CLIP_TO_ATTACHED_PARENT},
                          .custom = {.customData = &mitLabViewText}}) {}
                }
            }
        }

        // Fixed camera angle chips + actions bar
        static const char *kAngleBtn[3] = {"3/4", "Side", "Nadir"};
        float barW = btnW("Lobe Map") + (mitLabFocus == 1 ? btnW("Refresh Mirror") + btnW("Watch Lit Site") + 4.0f : btnW("Go To")) + 5.0f * 4.0f;
        for (const char *s : kAngleBtn) barW += btnW(s);
        const bool barInRow = !desk || barW <= rowW;
        const auto actions = [&]() {
            const bool haveSat = viewerSatIndex >= 0 && viewerSatIndex < (int)satOrbits.size();
            if (!phone::active() && uiButton(inp, ui, "MitActBtn", 0, "Lobe Map", "Open the Lobe Explorer brightness map for the previewed spacecraft",
                         lexChrome.open && lex_ && selectedSatIndex == viewerSatIndex, haveSat))
            {
                selectSatellite(viewerSatIndex);
                lobeExplorerOpen(viewerSatIndex);
            }
            if (mitLabFocus == 0)
            {
                if (uiButton(inp, ui, "MitActBtn", 1, "Go To", "Fly the camera alongside the previewed Starmind",
                             followActive && followSatIndex == viewerSatIndex, haveSat))
                {
                    selectSatellite(viewerSatIndex);
                    startFollow(viewerSatIndex, true);
                }
            }
            else
            {
                const bool haveSite = !rsRows.empty();
                if (uiButton(inp, ui, "MitActBtn", 2, "Watch Lit Site", "Stand near the brightest currently lit Reflect Orbital site",
                             false, haveSite))
                    rsWatchPending = rsRows.front().site;
            }
        };
        const Clay_ElementDeclaration barRow = {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                           .childGap = 4,
                                                           .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                           .layoutDirection = CLAY_LEFT_TO_RIGHT}};
        CLAY(CLAY_ID("MitViewBar"), barRow)
        {
            for (int v = 0; v < 3; ++v)
            {
                if (uiButton(inp, ui, "MitViewAng", v, kAngleBtn[v], "Snap 3D preview to a fixed engineering angle (no auto-spin)",
                             mitLabViewPreset == v))
                {
                    mitLabViewPreset = v;
                    applyFixed3dAngle(v);
                }
            }
            if (mitLabFocus == 1)
            {
                if (uiButton(inp, ui, "MitRefPick", 0, "Refresh Mirror", "Pick the highest overhead Reflect Orbital mirror"))
                    pickLabSatellite(true);
            }
            CLAY(CLAY_ID("MitViewGap"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}}) {}
            if (barInRow)
                actions();
        }
        if (!barInRow)
            CLAY(CLAY_ID("MitActBar"), barRow) { actions(); }
    }

    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    // PANEL 0: SPACEX STARMIND (Option B: independent SSO X-Ring & 30 deg shell profiles)
    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    if (mitLabFocus == 0)
    {
        const uint64_t nSso = (ciSso >= 0 && constellations[(size_t)ciSso].enabled) ? (uint64_t)constellations[(size_t)ciSso].orbitCount : 0ull;
        const uint64_t n30 = (ci30 >= 0 && constellations[(size_t)ci30].enabled) ? (uint64_t)constellations[(size_t)ci30].orbitCount : 0ull;
        const double effSso = std::cos(glm::radians(tiltSso));
        const double eff30 = std::cos(glm::radians(tilt30));
        const double maxGw = (double)(nSso + n30) * kStarmindPeakKw * 1e-6;
        const double netGw = ((double)nSso * effSso + (double)n30 * eff30) * kStarmindPeakKw * 1e-6;
        const double lostGw = std::max(0.0, maxGw - netGw);
        const double fleetEffPct = (nSso + n30) > 0 ? (netGw / std::max(maxGw, 1e-9)) * 100.0 : 100.0;

        SatStatsConstLive sSso{}, s30{};
        const bool hasSky = satStatsLiveConst(ciSso, sSso) | satStatsLiveConst(ci30, s30);
        const uint32_t vis6 = sSso.visMag6Above20 + s30.visMag6Above20;
        const uint32_t vis7 = sSso.visMag7Above20 + s30.visMag7Above20;
        const uint32_t sunlit = sSso.sunlit + s30.sunlit;
        const float peakV = std::min(sSso.peakMag, s30.peakMag);

        // Live sky & power strip
        {
            UIMetricItem skyItems[4] = {
                {"Naked-Eye (<6)", hasSky ? msStr("%u", vis6) : "...",
                 hasSky ? msStr("SSO %u / 30d %u", sSso.visMag6Above20, s30.visMag6Above20) : nullptr,
                 "Starminds brighter than magnitude 6.0 above 20 deg elevation from your current location",
                 vis6 > 500 ? Pal::textWarn : Pal::textBright, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"IAU Limit (<7)", hasSky ? msStr("%u", vis7) : "...",
                 hasSky ? msStr("Sunlit %u", sunlit) : nullptr,
                 "Starminds exceeding the IAU dark-sky threshold (V < 7.0) above 20 deg elevation",
                 Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"Brightest", (hasSky && peakV < 50.0f) ? msStr("V %.1f", peakV) : "-",
                 (hasSky && sSso.medianMagAbove20 < 50.0f) ? msStr("SSO med %.1f", sSso.medianMagAbove20) : nullptr,
                 "Peak V magnitude of the brightest Starmind currently above the horizon",
                 (peakV < 3.0f) ? Pal::textWarn : Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"Fleet Power", msStr("%.1f%%", fleetEffPct),
                 msStr("%.1f GW (-%.1f)", netGw, lostGw),
                 "Weighted cosine solar array efficiency across active Starmind shells (630.5 m^2 arrays @ 30% PV)",
                 fleetEffPct < 90.0 ? Pal::textWarn : Pal::textBright, Pal::textDim, {0, 0, 0, 0}, false, true},
            };
            uiMetricStrip(inp, ui, "MitSmStrip", skyItems, statsInRow ? 4 : 2);
            if (!statsInRow)
                uiMetricStrip(inp, ui, "MitSmStrip2", skyItems + 2, 2);
        }

        // Presets (sets both SSO & 30 deg shells together)
        uiSection("MitSec", 0, "FLEET SCENARIO PRESETS");
        const bool smInRow = fourInRow({kStarmindPresets[0].label, kStarmindPresets[1].label, kStarmindPresets[2].label, kStarmindPresets[3].label});
        static_assert(sizeof(kStarmindPresets) / sizeof(kStarmindPresets[0]) == 4);
        for (int row = 0; row < (smInRow ? 1 : 2); ++row)
        CLAY(CLAY_IDI("MitPreRow", row), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                    .childGap = 4,
                                                    .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
        {
            for (int i = smInRow ? 0 : row * 2, n = smInRow ? 4 : row * 2 + 2; i < n; ++i)
            {
                const auto &pr = kStarmindPresets[i];
                const bool match = (constMitigation == pr.mitigate) &&
                                   (!pr.mitigate || (std::abs(starmindBusPitchDeg - pr.pitchSsoDeg) < 0.5f &&
                                                     std::abs(starmindBusPitch30Deg - pr.pitch30Deg) < 0.5f &&
                                                     std::abs(starmindArrayTiltSsoDeg - pr.tiltSsoDeg) < 0.5f &&
                                                     std::abs(starmindArrayTilt30Deg - pr.tilt30Deg) < 0.5f));
                if (uiButton(inp, ui, "MitSmPre", i, pr.label, pr.tip, match, true, true))
                {
                    constMitigation = pr.mitigate;
                    flareMitigationTiltDeg = 0.0f; // let independent shell tilts drive each shell cleanly
                    if (pr.mitigate)
                    {
                        starmindBusPitchDeg = pr.pitchSsoDeg;
                        starmindBusPitch30Deg = pr.pitch30Deg;
                        starmindArrayTiltSsoDeg = pr.tiltSsoDeg;
                        starmindArrayTilt30Deg = pr.tilt30Deg;
                    }
                }
            }
        }

        // Global hardware coating toggle + explicit per-shell profile switcher
        uiSection("MitSec", 1, "SHELL PROFILE & ATTITUDE LEVERS");
        {
            bool mit = constMitigation;
            if (uiToggleRow(inp, ui, "MitSmOn", 0, "Brightness Mitigation (V3 film + dark backsheet, both shells)", mit,
                            "Switch between the unmitigated AI1 baseline and the mitigated V3 dielectric nadir-film + tilted-array design"))
                constMitigation = mit;
        }

        // Explicit shell profile selector — controls BOTH the Profile/3D views AND the independent sliders below!
        CLAY(CLAY_ID("MitShellEditRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                     .childGap = 4,
                                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                     .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
        {
            if (uiButton(inp, ui, "MitShellBtn", 0, "Editing: SSO X-Ring",
                         "Adjust Bus Pitch & Array Tilt independently for the sun-synchronous X-Ring shells (20 deg array floor)",
                         mitLabStarmindShell == 0, true, true))
                mitLabStarmindShell = 0;
            if (uiButton(inp, ui, "MitShellBtn", 1, "Editing: 30 deg Shells",
                         "Adjust Bus Pitch & Array Tilt independently for the 30 deg inclination shells (45 deg array floor)",
                         mitLabStarmindShell == 1, true, true))
                mitLabStarmindShell = 1;
            if (uiButton(inp, ui, "MitSyncShells", 0, "Sync Both",
                         "Copy this shell's Bus Pitch and Array Tilt (clamped to each shell's geometric limit) to both shells",
                         false, constMitigation, phoneNarrow()))
            {
                if (mitLabStarmindShell == 0)
                {
                    starmindBusPitch30Deg = starmindBusPitchDeg;
                    starmindArrayTilt30Deg = std::min(starmindArrayTiltSsoDeg, 15.0f);
                }
                else
                {
                    starmindBusPitchDeg = starmindBusPitch30Deg;
                    starmindArrayTiltSsoDeg = starmindArrayTilt30Deg;
                }
            }
        }

        // Independent sliders for the currently selected shell
        if (mitLabStarmindShell == 0)
        {
            labSlider(0, "SSO Bus Pitch", starmindBusPitchDeg, 0.0f, 40.0f, 1.0f, "%.0f deg",
                      "Independent SSO X-Ring bus pitch (0-40 deg): leans the nadir mirror film away from the Sun to shade it.",
                      constMitigation);
            labSlider(1, "SSO Array Tilt", starmindArrayTiltSsoDeg, 0.0f, 40.0f, 1.0f, "%.0f deg",
                      "Independent SSO X-Ring solar array tilt (0-40 deg above 20 deg floor): cuts array glints at cos(tilt) power cost.",
                      constMitigation);
        }
        else
        {
            labSlider(2, "30d Bus Pitch", starmindBusPitch30Deg, 0.0f, 40.0f, 1.0f, "%.0f deg",
                      "Independent 30 deg shell bus pitch (0-40 deg): leans the nadir mirror film away from the Sun.",
                      constMitigation);
            labSlider(3, "30d Array Tilt (max 15)", starmindArrayTilt30Deg, 0.0f, 15.0f, 1.0f, "%.0f deg",
                      "Independent 30 deg shell array tilt (0-15 deg above 45 deg floor): capped at 15 deg so dark array backs never catch sunlight.",
                      constMitigation);
        }

        // Quick shell enable toggles
        CLAY(CLAY_ID("MitSmShells"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                 .childGap = 6,
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (ciSso >= 0)
            {
                if (uiButton(inp, ui, "MitSmEn", 0,
                             constellations[(size_t)ciSso].enabled ? "SSO X-Ring: ON" : "SSO X-Ring: OFF",
                             "Toggle the sun-synchronous X-ring Starmind shells", constellations[(size_t)ciSso].enabled, true, true))
                    constellations[(size_t)ciSso].enabled = !constellations[(size_t)ciSso].enabled;
            }
            if (ci30 >= 0)
            {
                if (uiButton(inp, ui, "MitSmEn", 1,
                             constellations[(size_t)ci30].enabled ? "30 deg Shells: ON" : "30 deg Shells: OFF",
                             "Toggle the 30 deg inclination Starmind shells", constellations[(size_t)ci30].enabled, true, true))
                    constellations[(size_t)ci30].enabled = !constellations[(size_t)ci30].enabled;
            }
        }

        // Full two-shell power & attitude breakdown
        uiSection("MitSec", 3, "FLEET POWER & ATTITUDE BREAKDOWN");
        {
            const UIDataRow rows[5] = {
                {"Active Fleet", msStr("%llu sats (SSO %llu / 30d %llu)", (unsigned long long)(nSso + n30),
                                       (unsigned long long)nSso, (unsigned long long)n30),
                 Pal::textPrimary},
                {"SSO X-Ring Profile", constMitigation
                                           ? msStr("Pitch %.0f deg | Tilt %.0f deg | Floor 20 deg (%.1f%%)",
                                                   starmindBusPitchDeg, tiltSso, effSso * 100.0)
                                           : "Unmitigated base AI1 (100%)",
                 constMitigation ? Pal::volValue : Pal::textDim},
                {"30 deg Shell Profile", constMitigation
                                             ? msStr("Pitch %.0f deg | Tilt %.0f deg | Floor 45 deg (%.1f%%)",
                                                     starmindBusPitch30Deg, tilt30, eff30 * 100.0)
                                             : "Unmitigated base AI1 (100%)",
                 constMitigation ? Pal::volValue : Pal::textDim},
                {"Global Floor Override", flareMitigationTiltDeg > 0.5f
                                              ? msStr("%.0f deg (Settings > Photometry)", flareMitigationTiltDeg)
                                              : "0 deg (per-shell tilts active)",
                 Pal::textDim},
                {"Tilt Power Cost", msStr("-%.1f GW  (%.1f of %.1f GW peak)", lostGw, netGw, maxGw),
                 lostGw > 15.0 ? Pal::textWarn : Pal::textDim},
            };
            uiDataList("MitSmList", 0, rows, 5, false);
        }
    }
    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    // PANEL 1: REFLECT ORBITAL
    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    else
    {
        SatStatsConstLive sRef{};
        const bool hasSky = satStatsLiveReflect(sRef);
        const double dutyPct = rsMirrors > 0 ? 100.0 * (double)rsLit / (double)rsMirrors : 0.0;
        const double globalMw = (double)rsLit * kReflectMeanPowerMw;

        {
            UIMetricItem refItems[4] = {
                {"Beaming Now", rsMirrors > 0 ? msStr("%d", rsLit) : "...",
                 rsMirrors > 0 ? msStr("%.1f%% of %d", dutyPct, rsMirrors) : nullptr,
                 "Mirrors worldwide currently sunlit and actively beaming onto a night-side target site",
                 Pal::textBright, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"Sites Lit", rsMirrors > 0 ? msStr("%zu", rsRows.size()) : "...",
                 msStr("Est %.0f MW", globalMw),
                 "Active target sites receiving sunlight globally (~2.54 MW reflected optical power per active mirror)",
                 Pal::volValue, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"Overhead (<6)", hasSky ? msStr("%u", sRef.visMag6Above20) : "...",
                 hasSky ? msStr("Glints %u", sRef.glintsAbove20) : nullptr,
                 "Reflect mirrors brighter than mag 6.0 (>20 deg alt) and bright specular glints (V < 0) here",
                 sRef.glintsAbove20 > 0 ? Pal::textWarn : Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
                {"Brightest", (hasSky && sRef.peakMag < 50.0f) ? msStr("V %.1f", sRef.peakMag) : "-",
                 msStr("%d beams", lastActiveBeamCount),
                 "Peak V magnitude of the brightest Reflect mirror in your sky and active nearby beam columns",
                 (sRef.peakMag < 0.0f) ? Pal::textWarn : Pal::textPrimary, Pal::textDim, {0, 0, 0, 0}, false, true},
            };
            uiMetricStrip(inp, ui, "MitRefStrip", refItems, statsInRow ? 4 : 2);
            if (!statsInRow)
                uiMetricStrip(inp, ui, "MitRefStrip2", refItems + 2, 2);
        }

        // Presets
        uiSection("MitSec", 10, "OPERATIONAL PRESETS");
        const bool refInRow = fourInRow({kReflectPresets[0].label, kReflectPresets[1].label, kReflectPresets[2].label, kReflectPresets[3].label});
        static_assert(sizeof(kReflectPresets) / sizeof(kReflectPresets[0]) == 4);
        for (int row = 0; row < (refInRow ? 1 : 2); ++row)
        CLAY(CLAY_IDI("MitRefPreRow", row), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                    .childGap = 4,
                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            for (int i = refInRow ? 0 : row * 2, n = refInRow ? 4 : row * 2 + 2; i < n; ++i)
            {
                const auto &pr = kReflectPresets[i];
                const bool match = std::abs(reflectorMinElevDeg - pr.minElevDeg) < 0.5f &&
                                   std::abs(reflectorLockWindowS - pr.lockWindowS) < 1.0f &&
                                   std::abs(mirrorMaxRateDegPerSec - pr.slewDegS) < 0.03f;
                if (uiButton(inp, ui, "MitRefPre", i, pr.label, pr.tip, match, true, true))
                {
                    reflectorMinElevDeg = pr.minElevDeg;
                    reflectorLockWindowS = pr.lockWindowS;
                    mirrorMaxRateDegPerSec = pr.slewDegS;
                }
            }
        }

        // Controls
        uiSection("MitSec", 11, "MIRROR & BEAM LEVERS");
        if (ciRef >= 0)
        {
            bool en = constellations[(size_t)ciRef].enabled;
            if (uiToggleRow(inp, ui, "MitRefOn", 0, "Reflect Orbital Constellation", en,
                            "Enable or disable the Reflect Orbital 55 m mirror shells"))
                for (ConstellationConfig &c : constellations)
                    if (isReflectOrbital(c.name))
                        c.enabled = en;
        }
        {
            bool beamsOn = showBeamDebugRays;
            if (uiToggleRow(inp, ui, "MitRefBeams", 1, "Volumetric Beam Shafts", beamsOn,
                            "Toggle ground-directed volumetric sunlight shafts in the atmosphere"))
                showBeamDebugRays = beamsOn;
        }
        {
            bool matte = reflectMatteBooms;
            if (uiToggleRow(inp, ui, "MitRefBooms", 2, tx(Txt::LblReflectMatteBooms), matte, tx(Txt::TipReflectMatteBooms)))
                reflectMatteBooms = matte; // applied by recordCompute (applyReflectBoomFinish)
        }
        labSlider(10, "Min Beam Elevation", reflectorMinElevDeg, 0.0f, 60.0f, 1.0f, "%.0f deg",
                  "Minimum local elevation at a target site to acquire a beam. Higher cutoffs reduce grazing horizon glare but shorten passes.");
        labSlider(11, "Target Lock Window", reflectorLockWindowS, 10.0f, 300.0f, 5.0f, "%.0f s",
                  "Time-reversible window duration a mirror commits to a target before evaluating a handover.");
        labSlider(12, "Mirror Max Slew Rate", mirrorMaxRateDegPerSec, 0.05f, 3.00f, 0.05f, "%.2f deg/s",
                  "Physical CMG slew rate cap for a 55 m tensioned film mirror during target handovers.");

        uiSection("MitSec", 13, "MIRROR & SITE DETAILS");
        {
            const char *topSite = rsRows.empty() ? "None lit right now" : reflectorName[rsRows.front().site].c_str();
            const int topMirrors = rsRows.empty() ? 0 : rsRows.front().mirrors;
            const UIDataRow rows[5] = {
                {"Mirror Geometry", "55 m quad-sail (2,819 m^2 aluminised film)", Pal::textPrimary},
                {"Brightest Global Site", rsRows.empty() ? topSite : msStr("%s (%d mirrors)", topSite, topMirrors), Pal::volValue},
                {"Local Active Beams", msStr("%d beams / %d ground spots", lastActiveBeamCount, lastGroundBeamCount), Pal::textPrimary},
                {"Elevation / Slew", msStr(">= %.0f deg  |  %.2f deg/s  |  %.0f s window",
                                           reflectorMinElevDeg, mirrorMaxRateDegPerSec, reflectorLockWindowS),
                 Pal::volValue},
                {"Global Optical Yield", msStr("%.0f MW reflected (%.1f%% fleet duty)", globalMw, dutyPct), Pal::textDim},
            };
            uiDataList("MitRefList", 0, rows, 5, false);
        }
    }
}
