// SatelliteSimMitigationLab.cpp — Missions > Mitigation Lab tab (2026-12-13).
//
// Dedicated engineering & sky-impact laboratory for the two speculative mega-constellations:
//   1. SpaceX Starmind (SSO X-ring + 30 deg shells): brightness mitigation toggle, live bus pitch (0-40 deg),
//      flare mitigation array tilt (0-45 deg, clamped per shell), named presets with rationale, live GPU sky
//      visibility counts (>20 deg alt, mag < 6 & IAU mag < 7), fleet GW power efficiency & power cost, and an
//      embedded interactive 3D attitude preview reusing SatMeshRenderer.
//   2. Reflect Orbital (55 m quad-sail mirrors): min beam elevation (0-60 deg), target lock window (10-300 s),
//      max mirror slew rate (0.05-3.00 deg/s), beam intensity scale, named operational presets, live global
//      mirror census (lit mirrors / duty cycle / lit sites / reflected optical MW), local sky glint/beam stats,
//      and an embedded interactive 3D mirror preview.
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
    float busPitchDeg;
    float flareTiltDeg;
};
constexpr StarmindPreset kStarmindPresets[] = {
    {"unmitigated", "Unmitigated",
     "Filed base AI1 geometry: bright metal bus, sun-tracking arrays, 100% power, worst-case naked-eye sky.",
     false, 0.0f, 0.0f},
    {"balanced", "Balanced (Default)",
     "Recommended default: V3 dielectric nadir film + dark backsheet + 12 deg bus pitch + 15 deg array tilt (~96.6% power, ~70% fewer mag<6 vs 4 deg).",
     true, 12.0f, 0.0f},
    {"aggressive", "Aggressive Dark",
     "Steep 22 deg bus pitch + 30 deg SSO array tilt (30 deg shells capped at 15 deg): near-minimum brightness for ~91.6% fleet power.",
     true, 22.0f, 30.0f},
    {"max_tilt", "Max Tilt (40 deg)",
     "Upper envelope: 30 deg bus pitch + 40 deg SSO array tilt (76.6% SSO power). Shows diminishing sky returns vs Aggressive Dark.",
     true, 30.0f, 40.0f},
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
} // namespace

// ── Live JSON summary for harness (`missions mitigation`) ───────────────────────────────────────────────────────────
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
        else if (n.find("Reflect Orbital") != std::string::npos)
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
    const bool hasRef = satStatsLiveConst(ciRef, sRef);

    nlohmann::json j;
    j["focus"] = mitLabFocus == 0 ? "starmind" : "reflect";
    j["starmind"] = {
        {"mitigation_on", constMitigation},
        {"bus_pitch_deg", starmindBusPitchDeg},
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
        CLAY(CLAY_IDI("MitSldRow", id), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                    .padding = {2, 2, 2, 2},
                                                    .childGap = 6,
                                                    .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                    .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (tip)
                ui.tooltip(inp, Clay_Hovered(), tip, fs(11));
            CLAY(CLAY_IDI("MitSldLbl", id), {.layout = {.sizing = {CLAY_SIZING_FIXED(138.0f), CLAY_SIZING_FIT(0)}}})
            {
                text(label, enabled ? Pal::textPrimary : Pal::textDim, 11);
            }
            if (uiButton(inp, ui, "MitSldDec", id, "-", nullptr, false, enabled))
            {
                val = std::clamp(std::round((val - step) / step) * step, lo, hi);
                changed = true;
            }
            // Interactive track
            const Clay_ElementId trkId = CLAY_IDI("MitSldTrk", id);
            const Clay_ElementData trkBox = Clay_GetElementData(trkId);
            const bool overTrk = enabled && trkBox.found && inp.mouseX >= trkBox.boundingBox.x &&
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
            CLAY(CLAY_IDI("MitSldVal", id), {.layout = {.sizing = {CLAY_SIZING_FIXED(54.0f), CLAY_SIZING_FIT(0)},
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
        else if (n.find("Reflect Orbital") != std::string::npos)
            ciRef = i;
    }

    // ── Constellation switcher ──
    {
        static const char *kFocusLabels[] = {"SpaceX Starmind", "Reflect Orbital"};
        static const char *kFocusTips[] = {
            "Orbital data center megaconstellation: speculative brightness mitigation, bus pitch, array tilt & fleet GW trade-offs",
            "Space solar reflector constellation: elevation cutoffs, target lock window, sail slew rate & global power delivery"};
        const int picked = uiSegmented(inp, ui, "MitFocus", kFocusLabels, kFocusTips, 2, mitLabFocus);
        if (picked >= 0)
            mitLabFocus = picked;
    }

    // ── Keep the shared 3D model viewer pointed at the active lab spacecraft (unless Sat Info window owns it) ──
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
            const float altM = 620000.0f;
            openModelViewer(wantType, satTypes[(size_t)wantType].name.c_str(), altM, -1, false, false);
            mitLabLastSat = -1;
        }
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
            text("SPECULATIVE MODEL: SpaceX has not committed to optical mitigations for Starmind. Defaults apply Starlink V3-class nadir film, 12 deg bus pitch, and 15 deg array tilt (-3.4% peak power) as a realistic engineering baseline.",
                 Pal::textDim, 10, true);
        else
            text("SPECULATIVE MODEL: Reflect Orbital's 55 m quad-sail mirror and 600-625 km SSO shells follow published plans; elevation cutoff, lock window, and sail slew rate explore operational trade-offs between ground yield and sky glare.",
                 Pal::textDim, 10, true);
    }

    // ── Embedded live 3D attitude visualizer (reuses SatMeshRenderer / viewerImageMini) ──
    {
        const float previewH = std::clamp((msChrome.w - 40.0f) * 0.31f, 135.0f, 178.0f);
        CLAY(CLAY_ID("MitLabViewerBox"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(previewH)}},
                                          .backgroundColor = {0, 0, 0, 255},
                                          .cornerRadius = CLAY_CORNER_RADIUS(4),
                                          .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
        {
            CLAY(CLAY_ID("MitLabViewer"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                           .custom = {.customData = meshRenderer.viewerRendered() ? &viewerImageMini : nullptr}}) {}
        }
        // Quick 3D viewer action bar
        CLAY(CLAY_ID("MitViewBar"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                .childGap = 4,
                                                .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            if (mitLabFocus == 0)
            {
                if (uiButton(inp, ui, "MitShellBtn", 0, "SSO X-Ring", "Preview a sun-synchronous X-ring Starmind in 3D", mitLabStarmindShell == 0))
                    mitLabStarmindShell = 0;
                if (uiButton(inp, ui, "MitShellBtn", 1, "30 deg Shell", "Preview a 30 deg inclination Starmind in 3D", mitLabStarmindShell == 1))
                    mitLabStarmindShell = 1;
            }
            else
            {
                if (uiButton(inp, ui, "MitRefPick", 0, "Pick Overhead Mirror", "Refresh 3D view with the highest overhead Reflect Orbital mirror"))
                    pickLabSatellite(true);
            }
            CLAY(CLAY_ID("MitViewGap"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}}) {}
            const bool haveSat = viewerSatIndex >= 0 && viewerSatIndex < (int)satOrbits.size();
            if (uiButton(inp, ui, "MitActBtn", 0, "Lobe Map", "Open the Lobe Explorer brightness map for the previewed spacecraft",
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
        }
    }

    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    // PANEL 0: SPACEX STARMIND
    // ══════════════════════════════════════════════════════════════════════════════════════════════════════════════
    if (mitLabFocus == 0)
    {
        // Compute live sky & power numbers first so the metric strip sits right below the 3D preview (above the fold)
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
        const double lostGw = std::max(0.0, maxGw - netGw);
        const double fleetEffPct = (nSso + n30) > 0 ? (netGw / std::max(maxGw, 1e-9)) * 100.0 : 100.0;

        SatStatsConstLive sSso{}, s30{};
        const bool hasSky = satStatsLiveConst(ciSso, sSso) | satStatsLiveConst(ci30, s30);
        const uint32_t vis6 = sSso.visMag6Above20 + s30.visMag6Above20;
        const uint32_t vis7 = sSso.visMag7Above20 + s30.visMag7Above20;
        const uint32_t sunlit = sSso.sunlit + s30.sunlit;
        const float peakV = std::min(sSso.peakMag, s30.peakMag);

        // Live sky & power strip (visible above the fold alongside the 3D preview and levers)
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
            uiMetricStrip(inp, ui, "MitSmStrip", skyItems, 4);
        }

        // Presets
        uiSection("MitSec", 0, "SCENARIO PRESETS");
        CLAY(CLAY_ID("MitPreRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                               .childGap = 4,
                                               .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            for (int i = 0; i < (int)(sizeof(kStarmindPresets) / sizeof(kStarmindPresets[0])); ++i)
            {
                const auto &pr = kStarmindPresets[i];
                const bool match = (constMitigation == pr.mitigate) &&
                                   (!pr.mitigate || (std::abs(starmindBusPitchDeg - pr.busPitchDeg) < 0.5f &&
                                                     std::abs(flareMitigationTiltDeg - pr.flareTiltDeg) < 0.5f));
                if (uiButton(inp, ui, "MitSmPre", i, pr.label, pr.tip, match, true, true))
                {
                    constMitigation = pr.mitigate;
                    if (pr.mitigate)
                    {
                        starmindBusPitchDeg = pr.busPitchDeg;
                        flareMitigationTiltDeg = pr.flareTiltDeg;
                    }
                    else
                    {
                        flareMitigationTiltDeg = 0.0f;
                    }
                }
            }
        }

        // Controls
        uiSection("MitSec", 1, "HARDWARE & ATTITUDE LEVERS");
        {
            bool mit = constMitigation;
            if (uiToggleRow(inp, ui, "MitSmOn", 0, "Brightness Mitigation (V3 film + dark backsheet)", mit,
                            "Switch between the unmitigated AI1 baseline and the mitigated V3 dielectric nadir-film + tilted-array design"))
                constMitigation = mit;
        }
        labSlider(0, "Bus Pitch (deg)", starmindBusPitchDeg, 0.0f, 40.0f, 1.0f, "%.0f deg",
                  "Pitches the mitigated bus underside away from the Sun so the dielectric mirror film is shaded (default 12 deg).",
                  constMitigation);
        labSlider(1, "Flare Mitigation Tilt", flareMitigationTiltDeg, 0.0f, 45.0f, 1.0f, "%.0f deg",
                  "Tilts solar wings away from nadir toward zenith. Mitigated SSO flies max(15, slider) up to 40 deg; 30 deg shells cap at 15 deg so dark array backs never catch the Sun.",
                  true);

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

        // Power & attitude trade-off breakdown
        uiSection("MitSec", 3, "FLEET POWER & ATTITUDE BREAKDOWN");
        {
            const UIDataRow rows[5] = {
                {"Active Fleet", msStr("%llu sats (SSO %llu / 30d %llu)", (unsigned long long)(nSso + n30),
                                       (unsigned long long)nSso, (unsigned long long)n30),
                 Pal::textPrimary},
                {"SSO Array Tilt / Eff", msStr("%.0f deg  (%.1f%%)", tiltSso, effSso * 100.0), Pal::volValue},
                {"30 deg Array Tilt / Eff", msStr("%.0f deg  (%.1f%%)", tilt30, eff30 * 100.0), Pal::volValue},
                {"Bus Pitch (Nadir Shade)", constMitigation ? msStr("%.0f deg  (V3 film)", starmindBusPitchDeg) : "Off (base AI1)",
                 constMitigation ? Pal::volValue : Pal::textDim},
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
        // Live global & local Reflect metrics above the fold
        SatStatsConstLive sRef{};
        const bool hasSky = satStatsLiveConst(ciRef, sRef);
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
            uiMetricStrip(inp, ui, "MitRefStrip", refItems, 4);
        }

        // Presets
        uiSection("MitSec", 10, "OPERATIONAL PRESETS");
        CLAY(CLAY_ID("MitRefPreRow"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                  .childGap = 4,
                                                  .layoutDirection = CLAY_LEFT_TO_RIGHT}})
        {
            for (int i = 0; i < (int)(sizeof(kReflectPresets) / sizeof(kReflectPresets[0])); ++i)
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
                constellations[(size_t)ciRef].enabled = en;
        }
        {
            bool beamsOn = showBeamDebugRays;
            if (uiToggleRow(inp, ui, "MitRefBeams", 1, "Volumetric Beam Shafts", beamsOn,
                            "Toggle ground-directed volumetric sunlight shafts in the atmosphere"))
                showBeamDebugRays = beamsOn;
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
