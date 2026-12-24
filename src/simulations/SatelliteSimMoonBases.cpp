// SatelliteSimMoonBases.cpp — the lunar south-pole bases' solar-array glints in the sky (2026-10-27; CLAUDE.md
// "Moon-base glints"; the model in LunarBases.h/.cpp, the bases in data/lunar_bases.json).
//
// Each frame (kesslerFillDust's finish, after the other kFireBuf users) every built base whose Sun is up is evaluated
// from the observer: a cheap aggregate first, the rows only where it can be seen at all (aggregate brighter than
// mag 14). A visible glint is a point source at the base's place on the DRAWN Moon (x "Moon size", the disc's own
// sphere: moonDir + moonAngR x the base's body vector), refracted like the stars, dimmed by the air along the line of
// sight, appended to kFireBuf as a city light (meshPx -1: no trail, the manual terrain test) so it gets the point,
// bloom and glare. Nothing per pixel; with the Moon below the horizon, or no glint, it costs a few geometry calls.
#include "../FrameProfile.h"
#include "../Harness.h"
#include "../Log.h"
#include "../Paths.h"
#include "../AudioSystem.h"
#include "SatelliteSim.h"
#include "SatPhotometry.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

std::string fmtUtcReadable(double tJ2000); // SatelliteSimLaunches.cpp

namespace
{
constexpr double kPi = 3.14159265358979323846;
double rad(double d) { return d * (kPi / 180.0); }
double deg(double r) { return r * (180.0 / kPi); }
glm::dvec3 eciToEcefMb(const glm::dvec3 &v, double t)
{
    const double th = earthRotationAngle(t), c = std::cos(th), s = std::sin(th);
    return glm::dvec3(c * v.x + s * v.y, -s * v.x + c * v.y, v.z);
}
} // namespace

void SatelliteSim::moonBasesLoad()
{
    const std::string path = (std::filesystem::path(Paths::exeDir()) / "lunar_bases.json").string();
    std::string err;
    if (!lunar::loadBases(path, lunarBases_, err))
    {
        Log::line("moon bases: none (" + err + ")");
        lunarBases_.clear();
    }
    else
        Log::line("moon bases: " + std::to_string(lunarBases_.size()) + " loaded from " + path);
    moonBaseNow_.assign(lunarBases_.size(), MoonBaseNow());
}

bool SatelliteSim::moonBaseDrawnEnu(int i, glm::vec3 &enu) const
{
    if (i < 0 || i >= (int)lunarBases_.size()) return false;
    const lunar::Base &B = lunarBases_[(size_t)i];
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    glm::dvec3 P, X, Y;
    lunar::moonBodyFrame(t, P, X, Y);
    const glm::dvec3 n = lunar::bodyDir(B, P, X, Y) * (1.0 + B.elevM / lunar::kMoonRadiusM);
    const glm::dvec3 M = moonGeoEciAt(t);
    const glm::dvec3 tDir = glm::normalize(M - glm::dvec3(obsECI));
    // The drawn disc is a sphere of angular radius moonAngR about the Moon's direction (sat_sky.frag): the base's
    // place on it is moonDir + moonAngR x its body vector.
    // A base just past the smooth limb (it sees the Earth over its elevated rim: the glints come exactly then) is drawn
    // on the limb, 2% inside the drawn edge: the disc's own pixels are refracted and jittered per pixel, and a point a
    // hair outside it read as floating beside the Moon.
    glm::dvec3 off = (double)moonAngR * (n - tDir * glm::dot(n, tDir));
    const double ol = glm::length(off), lim = 0.98 * (double)moonAngR;
    if (ol > lim) off *= lim / ol;
    const glm::dvec3 d = glm::normalize(tDir + off);
    const glm::dvec3 ex(eci2enuX), ey(eci2enuY), ez(eci2enuZ);
    enu = glm::normalize(glm::vec3((float)glm::dot(d, ex), (float)glm::dot(d, ey), (float)glm::dot(d, ez)));
    if (refrEnabled && refrTable.valid)
    {
        glm::vec3 a = enu;
        float aoa, sc;
        if (refractEnu(a, aoa, sc)) enu = a;
    }
    return true;
}

void SatelliteSim::moonBasesFill()
{
    FPROF_SCOPE("moonBasesFill");
    const auto c0 = std::chrono::steady_clock::now();
    struct Clock
    {
        std::chrono::steady_clock::time_point c0;
        double &out;
        ~Clock() { out = 0.9 * out + 0.1 * std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count(); }
    } clock{c0, moonBaseCpuMs};
    if (moonBaseNow_.size() != lunarBases_.size()) moonBaseNow_.assign(lunarBases_.size(), MoonBaseNow());
    for (MoonBaseNow &m : moonBaseNow_) m = MoonBaseNow();
    if (!moonBaseGlints || lunarBases_.empty() || !kFireMapped) return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    glm::dvec3 P, X, Y;
    lunar::moonBodyFrame(t, P, X, Y);
    const glm::dvec3 M = moonGeoEciAt(t);
    const glm::dvec3 eye(obsECI);
    const double dayness = glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0);
    GpuFireball *fo = reinterpret_cast<GpuFireball *>(static_cast<char *>(kFireMapped) + 16);
    for (size_t i = 0; i < lunarBases_.size(); ++i)
    {
        const lunar::Base &B = lunarBases_[i];
        MoonBaseNow &now = moonBaseNow_[i];
        now.built = lunar::builtShare(B, t) > 0.0;
        if (!now.built) continue;
        const lunar::Geometry g = lunar::geometryAt(B, t, M, P, X, Y);
        now.sunElevDeg = g.sunElevDeg;
        now.sunVisible = g.sunVisible;
        now.sunUp = g.sunVisible > 0.0;
        if (!now.sunUp) continue;
        // The aggregate first: the rows only when the glint can be seen at all.
        const lunar::Glint ga = lunar::glintAggregate(B, g, t, eye, moonBaseJitter);
        now.obsElevDeg = ga.obsElevDeg;
        now.phaseDeg = ga.phaseDeg;
        now.beamOffDeg = ga.beamOffDeg;
        if (ga.mag > 14.0) continue;
        const lunar::Glint gr = lunar::glintRows(B, g, t, eye, moonBaseJitter);
        now.magTop = gr.mag;
        now.rowsLit = gr.rowsLit;
        if (gr.mag > 20.0) continue;
        glm::vec3 enu;
        if (!moonBaseDrawnEnu((int)i, enu)) continue;
        now.enu = enu;
        const glm::dvec3 de = glm::normalize(M - eye); // (the line of sight through the air)
        now.extinction = atmExtinctionMag(eye, de, 0.0, (double)extinctionCoeff);
        now.magSeen = gr.mag + now.extinction;
        // effectFlare (the 0.008 <-> mag 6 anchor), dimmed by day like the pads' lights; below the apparent horizon
        // the manual terrain test hides it.
        now.flare = std::min(0.008 * std::pow(10.0, 0.4 * (6.0 - now.magSeen)) * (1.0 - 0.9 * dayness), 60.0);
        if (now.flare < 2e-4 || kFireCount >= kFireballMax) continue;
        fo[kFireCount++] = {glm::vec4(enu, (float)now.flare), glm::vec4(B.tint, (float)(0.97 * moonDistM))};
        now.drawn = true;
    }
    static_cast<uint32_t *>(kFireMapped)[0] = kFireCount;
}

// ── Harness: moonbase [state] | windows [days=] [limit=] [jitter=] | check ─────────────────────────────────────────
harness::Status SatelliteSim::harnessMoonBase(harness::Active &a)
{
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    const std::string sub = c.pos.empty() ? std::string("state") : c.pos[0];
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    auto siteJson = [](const glm::dvec3 &e) {
        return nlohmann::json{{"lat", deg(std::asin(std::clamp(e.z, -1.0, 1.0)))}, {"lon", deg(std::atan2(e.y, e.x))}};
    };
    auto windowJson = [&](const lunar::Window &w) {
        nlohmann::json o = {{"base", lunarBases_[(size_t)w.base].shortName},
                            {"peak_utc", fmtUtcReadable(w.tPeak)},
                            {"start_utc", fmtUtcReadable(w.t0)},
                            {"end_utc", fmtUtcReadable(w.t1)},
                            {"hours", (w.t1 - w.t0) / 3600.0},
                            {"in_days", (w.tPeak - t) / 86400.0},
                            {"peak_mag", w.peakMag},
                            {"moon_phase_angle_deg", w.moonPhaseDeg},
                            {"moon_alt_deg", w.site.moonAltDeg},
                            {"sun_alt_deg", w.site.sunAltDeg}};
        o["site"] = siteJson(w.site.ecef);
        return o;
    };
    if (sub == "state")
    {
        // (the values of the last frame drawn: `wait 2` after a jump)
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < lunarBases_.size(); ++i)
        {
            const lunar::Base &B = lunarBases_[i];
            const MoonBaseNow &m = moonBaseNow_[i];
            nlohmann::json o = {{"name", B.name},
                                {"lat_deg", B.latDeg},
                                {"lon_deg", B.lonDeg},
                                {"built_share", lunar::builtShare(B, t)},
                                {"area_km2", B.areaM2 * 1e-6},
                                {"rows", B.rows},
                                {"sun_elev_deg", m.sunElevDeg},
                                {"sun_visible", m.sunVisible},
                                {"observer_elev_deg_at_base", m.obsElevDeg},
                                {"phase_angle_deg", m.phaseDeg},
                                {"beam_off_deg", m.beamOffDeg},
                                {"mag_above_air", m.magTop},
                                {"mag_seen", m.magSeen},
                                {"extinction_mag", m.extinction},
                                {"rows_lit", m.rowsLit},
                                {"flare", m.flare},
                                {"drawn", m.drawn}};
            glm::vec3 enu;
            if (moonBaseDrawnEnu((int)i, enu))
            {
                o["az_deg"] = deg(std::atan2((double)enu.x, (double)enu.y));
                o["el_deg"] = deg(std::asin(std::clamp((double)enu.z, -1.0, 1.0)));
                const glm::vec3 md = glm::normalize(glm::vec3(moonDirENU));
                o["from_moon_centre_deg"] = deg(std::acos(std::clamp((double)glm::dot(md, enu), -1.0, 1.0)));
            }
            lunar::Site s;
            if (lunar::bestSite(B, t, moonBaseJitter, 0.0, s, 10.0, -6.0, true))
            {
                o["best_site_now"] = siteJson(s.ecef);
                o["best_site_now"]["mag"] = s.mag;
                o["best_site_now"]["moon_alt_deg"] = s.moonAltDeg;
                o["best_site_now"]["sun_alt_deg"] = s.sunAltDeg;
            }
            else
                o["best_site_now"] = nullptr;
            std::vector<lunar::Window> w;
            const std::vector<lunar::Base> one(1, B);
            lunar::findWindows(one, t - 6.0 * 3600.0, t + 90.0 * 86400.0, moonBaseMagLimit, moonBaseJitter, 0.0, nullptr,
                               nullptr, w);
            o["next_window"] = nullptr;
            for (lunar::Window &x : w)
                if (x.t1 > t)
                {
                    x.base = (int)i;
                    o["next_window"] = windowJson(x);
                    break;
                }
            arr.push_back(o);
        }
        r["bases"] = arr;
        r["enabled"] = moonBaseGlints;
        r["jitter_scale"] = moonBaseJitter;
        r["event_mag_limit"] = moonBaseMagLimit;
        r["moon_drawn_radius_deg"] = deg((double)moonAngR);
        r["cpu_ms"] = moonBaseCpuMs; // the fill's time a frame (eased)
        r["message"] = std::to_string(lunarBases_.size()) + " moon bases";
        return harness::Status::Done;
    }
    if (sub == "windows")
    {
        const double days = c.num("days", 730.0), lim = c.num("limit", (double)moonBaseMagLimit),
                     jit = c.num("jitter", (double)moonBaseJitter);
        std::vector<lunar::Window> w;
        lunar::findWindows(lunarBases_, t, t + days * 86400.0, lim, jit, 0.0, nullptr, nullptr, w);
        nlohmann::json arr = nlohmann::json::array();
        for (const lunar::Window &x : w) arr.push_back(windowJson(x));
        r["windows"] = arr;
        r["message"] = std::to_string(w.size()) + " windows in " + std::to_string((int)days) + " days";
        return harness::Status::Done;
    }
    if (sub == "check")
    {
        // One flat panel aimed at a point 384,400 km away vs the hand formula (as tools/lunar_glint_tool).
        lunar::Base b;
        b.rows = 1;
        b.areaM2 = 1000.0;
        b.rowTiltSigmaDeg = b.rowAzSigmaDeg = 0.0;
        b.panelFlatnessDeg = 1e-4;
        b.horizonDipDeg = 5.0;
        b.onlineT = -1e12;
        b.fullT = -1e11;
        lunar::Geometry g;
        g.sunDistM = 1.495978707e11;
        g.sunAngR = std::asin(6.96e8 / g.sunDistM);
        g.sunDir = glm::dvec3(std::cos(rad(0.8)), 0.0, std::sin(rad(0.8)));
        const glm::dvec3 rb = lunar::meanBeam(b, g);
        const double D = 3.844e8;
        const lunar::Glint gl = lunar::glintRows(b, g, 0.0, rb * D);
        const double ci = glm::dot(glm::normalize(rb + g.sunDir), g.sunDir);
        const double F = 0.04 + 0.96 * std::pow(1.0 - ci, 5.0);
        const double hand = -26.74 - 2.5 * std::log10(F * b.areaM2 * ci / (kPi * g.sunAngR * g.sunAngR * D * D));
        r["model_mag"] = gl.mag;
        r["hand_mag"] = hand;
        r["diff"] = gl.mag - hand;
        r["message"] = std::string("panel check ") + (std::abs(gl.mag - hand) < 0.01 ? "ok" : "FAIL");
        return harness::Status::Done;
    }
    throw std::runtime_error("moonbase: state | windows [days=] [limit=] [jitter=] | check");
}

// ── Selecting a base's glint (2026-10-28, issue 20261028_192740 "should be a selectable object") ──────────────────────
// A click within ~8 px of a glint drawn this frame. The panel reads like a star's (buildSelectedSatPanel), with Track.
int SatelliteSim::pickMoonBaseAt(float clickX, float clickY, float screenW, float screenH) const
{
    constexpr float kHitPx = 8.0f;
    int best = -1;
    float bestD = 0.0f;
    for (size_t i = 0; i < moonBaseNow_.size() && i < lunarBases_.size(); ++i)
    {
        if (!moonBaseNow_[i].drawn) continue;
        float sx, sy;
        if (!projectSkyDirToScreen(moonBaseNow_[i].enu, screenW, screenH, sx, sy)) continue;
        const float d = std::hypot(sx - clickX, sy - clickY);
        if (d <= kHitPx && (best < 0 || d < bestD))
        {
            best = (int)i;
            bestD = d;
        }
    }
    return best;
}

void SatelliteSim::formatSelectedMoonBaseInfo()
{
    for (auto &l : moonBaseInfoLine) l[0] = '\0';
    const int i = selectedMoonBase;
    if (i < 0 || i >= (int)lunarBases_.size()) return;
    const lunar::Base &B = lunarBases_[(size_t)i];
    const MoonBaseNow m = (i < (int)moonBaseNow_.size()) ? moonBaseNow_[(size_t)i] : MoonBaseNow();
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double built = lunar::builtShare(B, t);
    const double lonE = B.lonDeg > 180.0 ? B.lonDeg - 360.0 : B.lonDeg;
    snprintf(moonBaseInfoLine[0], kSelInfoLineLen, tx(Txt::FmtSolarArrays), B.name.c_str());
    snprintf(moonBaseInfoLine[1], kSelInfoLineLen, tx(Txt::FmtMoonBaseGlint), std::abs(B.latDeg),
             B.latDeg < 0.0 ? 'S' : 'N', std::abs(lonE), lonE < 0.0 ? 'W' : 'E');
    if (m.drawn)
        snprintf(moonBaseInfoLine[2], kSelInfoLineLen, tx(Txt::FmtMagAboveTheAir), m.magSeen, m.magTop);
    else if (built <= 0.0)
        snprintf(moonBaseInfoLine[2], kSelInfoLineLen, tx(Txt::FmtNotBuiltYet));
    else if (!m.sunUp)
        snprintf(moonBaseInfoLine[2], kSelInfoLineLen, tx(Txt::FmtNoGlintTheSunIsDown));
    else
        snprintf(moonBaseInfoLine[2], kSelInfoLineLen, tx(Txt::FmtNoGlintFromHereBeamDeg), m.beamOffDeg);
    snprintf(moonBaseInfoLine[3], kSelInfoLineLen, tx(Txt::FmtArraysKm2RowsBuilt), B.areaM2 * 1e-6, B.rows,
             100.0 * built);
    // The Moon's phase angle (Sun - Moon - observer: 0 = full; the glints come within a few degrees of it).
    const glm::vec3 md = glm::normalize(glm::vec3(moonDirENU));
    const double ph = deg(std::acos(std::clamp(-(double)glm::dot(glm::normalize(glm::vec3(sunDirENU)), md), -1.0, 1.0)));
    snprintf(moonBaseInfoLine[4], kSelInfoLineLen, tx(Txt::FmtMoonPhaseAngleDeg), ph);
    // The glint window (the sky event's: brighter than the event limit from the best place on Earth), cached over
    // [-1 d, +3 d] round the time it was built; rebuilt when time leaves it or another base is picked.
    if (moonBaseWinFor != i || t < moonBaseWinT0 + 6.0 * 3600.0 || t > moonBaseWinT1 - 86400.0)
    {
        moonBaseWinFor = i;
        moonBaseWinT0 = t - 86400.0;
        moonBaseWinT1 = t + 3.0 * 86400.0;
        moonBaseWin_.clear();
        const std::vector<lunar::Base> one(1, B);
        lunar::findWindows(one, moonBaseWinT0, moonBaseWinT1, moonBaseMagLimit, moonBaseJitter, 0.0, nullptr, nullptr,
                           moonBaseWin_);
    }
    const lunar::Window *cur = nullptr, *next = nullptr;
    for (const lunar::Window &w : moonBaseWin_)
    {
        if (w.t0 <= t && t <= w.t1)
            cur = &w;
        else if (w.t0 > t && !next)
            next = &w;
    }
    if (cur)
        snprintf(moonBaseInfoLine[5], kSelInfoLineLen, tx(Txt::FmtGlintWindowNowEndsPeak),
                 fmtUtcReadable(cur->t1).c_str(), cur->peakMag);
    else if (next)
        snprintf(moonBaseInfoLine[5], kSelInfoLineLen, tx(Txt::FmtNextGlintWindowPeak),
                 fmtUtcReadable(next->t0).c_str(), next->peakMag);
    else
        snprintf(moonBaseInfoLine[5], kSelInfoLineLen, tx(Txt::FmtNoGlintWindowBrighterThanWithin),
                 (double)moonBaseMagLimit);
    if (m.drawn)
        snprintf(moonBaseInfoLine[6], kSelInfoLineLen, tx(Txt::FmtRowsLitOfTheSunDeg), m.rowsLit,
                 B.rows, m.sunElevDeg);
}

// ── Selecting the Moon itself (2026-12-15, issue_20261215_203855 "An in-sim way to select the moon") ────────────────
// The drawn disc's centre: the topocentric direction (updatePositions' moonDirENU), refracted as the disc and the point
// draws are (buildPointDrawPC). False when the Earth's limb hides the whole disc (the eye's horizon dip at its height).
bool SatelliteSim::moonDrawnEnu(glm::vec3 &enu) const
{
    enu = glm::normalize(glm::vec3(moonDirENU));
    const double rEye = (double)obsEyeRadiusM();
    const double sinDip = std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / rEye, 2.0)));
    if ((double)enu.z < -sinDip - (double)moonAngR)
        return false;
    if (refrEnabled && refrTable.valid)
    {
        glm::vec3 a = enu;
        float aoa, sc;
        if (refractEnu(a, aoa, sc)) enu = a;
    }
    return true;
}

// The drawn disc's radius in pixels (moonAngR: x "Moon size" away from the Sun), on projectSkyDirToScreen's scale.
float SatelliteSim::moonDiscPx(float screenH) const
{
    const float tanHalfFov = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    return tanHalfFov > 0.0f ? std::tan(moonAngR) / tanHalfFov * 0.5f * screenH : 0.0f;
}

// A click on the disc, or within a few pixels of it when it is small (3 px across a 70 deg field): the margin is the
// pick chain's last resort (pickAndSelectAt), the disc itself comes before planets, stars and satellites behind it.
bool SatelliteSim::pickMoonAt(float clickX, float clickY, float screenW, float screenH, float *distPx, float *discPx) const
{
    constexpr float kMarginPx = 6.0f, kMinHitPx = 12.0f;
    glm::vec3 d;
    if (!moonDrawnEnu(d)) return false;
    float sx, sy;
    if (!projectSkyDirToScreen(d, screenW, screenH, sx, sy)) return false;
    const float r = moonDiscPx(screenH);
    const float dist = std::hypot(sx - clickX, sy - clickY);
    if (dist > std::max(r + kMarginPx, kMinHitPx)) return false;
    if (distPx) *distPx = dist;
    if (discPx) *discPx = r;
    return true;
}

void SatelliteSim::selectMoon()
{
    selectedMoon = true;
    selectedSatIndex = -1;
    selectedPlanetIndex = -1;
    selectedCometIndex = -1;
    selectedStarIndex = -1;
    selectedMoonBase = -1;
    formatSelectedMoonInfo();
}

// The Moon's apparent V magnitude for an observer: Allen's phase law, V = -12.73 + 0.026 |a| + 4e-9 a^4 (a = the phase
// angle in degrees, 0 = full), at the observer's own phase angle (between the Moon and the Sun as the observer sees
// them) and distance (the law's zero point is the mean distance, 384,400 km). ONE function for the selection panel
// (formatSelectedMoonInfo) and photo mode's Target lookup (SatelliteSimPhotoTargets.cpp, which declares it too; d05,
// follows issue_20261215_203855): the lookup took moonDirENU.w for the lit fraction, but that is the Moon's LIGHT
// relative to full (the phase law itself), and read -4.8 for a 7 % crescent whose magnitude is -6.9.
double moonApparentMagnitude(const glm::vec3 &moonDirEnu, const glm::vec3 &sunDirEnu, double moonDistM, double *phaseAngleDeg)
{
    const glm::vec3 m = glm::normalize(moonDirEnu), s = glm::normalize(sunDirEnu);
    const double a = deg(std::acos(std::clamp(-(double)glm::dot(s, m), -1.0, 1.0))); // phase angle (0 = full)
    if (phaseAngleDeg) *phaseAngleDeg = a;
    return -12.73 + 0.026 * a + 4e-9 * a * a * a * a + 5.0 * std::log10(std::max(moonDistM, 1.0) / 3.844e8);
}

// The panel's readout, refreshed every frame it is selected (recordCompute, beside the planets'): the phase by name and
// the lit share, the magnitude (moonApparentMagnitude) and the true size, the topocentric distance, alt/az.
void SatelliteSim::formatSelectedMoonInfo()
{
    for (auto &l : moonInfoLine) l[0] = '\0';
    if (!selectedMoon) return;
    const glm::vec3 m = glm::normalize(glm::vec3(moonDirENU));
    double a = 0.0; // phase angle (0 = full)
    const double mag = moonApparentMagnitude(glm::vec3(moonDirENU), glm::vec3(sunDirENU), moonDistM, &a);
    const double lit = 0.5 * (1.0 + std::cos(rad(a)));
    // Waxing while the Moon is east of the Sun along the ecliptic (its elongation 0..180 deg), from the geocentric ECI.
    constexpr double kObliquity = 23.439 * (kPi / 180.0);
    const glm::dvec3 eclN(0.0, -std::sin(kObliquity), std::cos(kObliquity));
    const bool waxing = glm::dot(glm::cross(glm::dvec3(sunDirECI), glm::dvec3(moonDirECI)), eclN) > 0.0;
    const char *phase = lit < 0.02   ? tx(Txt::ValMoonNewMoon)
                        : lit > 0.98 ? tx(Txt::ValMoonFullMoon)
                        : std::abs(lit - 0.5) < 0.03 ? (waxing ? tx(Txt::ValMoonFirstQuarter) : tx(Txt::ValMoonLastQuarter))
                        : lit < 0.5  ? (waxing ? tx(Txt::ValMoonWaxingCrescent) : tx(Txt::ValMoonWaningCrescent))
                                     : (waxing ? tx(Txt::ValMoonWaxingGibbous) : tx(Txt::ValMoonWaningGibbous));
    const double distKm = moonDistM * 1e-3;
    const double acrossArcmin = 2.0 * deg(std::asin(std::min(lunar::kMoonRadiusM / moonDistM, 1.0))) * 60.0; // true size
    const double az = std::fmod(deg(std::atan2((double)m.x, (double)m.y)) + 360.0, 360.0);
    const double alt = deg(std::asin(std::clamp((double)m.z, -1.0, 1.0)));
    snprintf(moonInfoLine[0], kSelInfoLineLen, "%s", tx(Txt::ValPhotoTgtMoonName));
    snprintf(moonInfoLine[1], kSelInfoLineLen, tx(Txt::FmtMoonPhaseLit), phase, 100.0 * lit, a);
    snprintf(moonInfoLine[2], kSelInfoLineLen, tx(Txt::FmtMoonMagAcross), mag, acrossArcmin);
    snprintf(moonInfoLine[3], kSelInfoLineLen, tx(Txt::FmtMoonDistanceKm), distKm);
    snprintf(moonInfoLine[4], kSelInfoLineLen, tx(Txt::FmtMoonAltAz), alt, az);
}

// The whole pick chain at a screen point: a comet, a Moon-base glint, the Moon's disc (a satellite drawn on it is in
// front of it), a planet (or a Galilean moon clear of Jupiter), a bright star right under the point, a satellite, a
// star a little off when no satellite is there, and last the margin round a small Moon when nothing else is there.
std::string SatelliteSim::pickAndSelectAt(float x, float y, float w, float h, bool satellitesOnly)
{
    auto click = [&]() {
        if (audio_)
            audio_->playSfx("assets/sound/ui/buttonclick.wav");
    };
    const int cometHit = satellitesOnly ? -1 : pickCometAt(x, y, w, h);
    if (cometHit >= 0)
    {
        if (cometHit != selectedCometIndex || selectedSatIndex >= 0 || selectedPlanetIndex >= 0)
        {
            selectedCometIndex = cometHit;
            selectedSatIndex = -1;
            selectedPlanetIndex = -1;
            selectedMoon = false;
            formatSelectedCometInfo();
            click();
        }
        return "comet";
    }
    const int mbHit = satellitesOnly ? -1 : pickMoonBaseAt(x, y, w, h);
    if (mbHit >= 0)
    {
        if (mbHit != selectedMoonBase || selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 ||
            selectedStarIndex >= 0)
        {
            selectedMoonBase = mbHit;
            selectedSatIndex = -1;
            selectedPlanetIndex = -1;
            selectedCometIndex = -1;
            selectedStarIndex = -1;
            selectedMoon = false;
            stopTrack();
            formatSelectedMoonBaseInfo();
            click();
        }
        return "moonbase";
    }
    // The Moon (2026-12-15): a click on its disc selects it unless a satellite is drawn there (in front of it: a
    // transit); planets and stars behind the disc are not drawn. A click in the margin round a small disc selects it
    // only when nothing else is there (below).
    auto takeMoon = [&]() {
        if (!selectedMoon || selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 ||
            selectedStarIndex >= 0 || selectedMoonBase >= 0)
        {
            stopTrack();
            selectMoon();
            click();
        }
        return std::string("moon");
    };
    float moonDist = 0.0f, moonR = 0.0f;
    const bool moonHit = !satellitesOnly && pickMoonAt(x, y, w, h, &moonDist, &moonR);
    const bool onDisc = moonHit && moonDist <= moonR + 1.0f;
    int satHit = -2; // (pickSatelliteAt reads the GPU's list back: once a click)
    if (onDisc)
    {
        satHit = pickSatelliteAt(x, y, w, h);
        if (satHit < 0)
            return takeMoon();
    }
    const int planetHit = onDisc || satellitesOnly ? -1 : pickPlanetAt(x, y, w, h);
    if (planetHit >= 0)
    {
        if (planetHit != selectedPlanetIndex || selectedSatIndex >= 0 || selectedMoon)
        {
            selectedPlanetIndex = planetHit;
            selectedSatIndex = -1;
            selectedMoon = false;
            formatSelectedPlanetInfo();
            click();
        }
        return "planet";
    }
    // A bright star (SatelliteSimStars.cpp): one right under the point beats a satellite, one a little off only when no
    // satellite is there.
    float starDist = 1e9f;
    const int starHit = onDisc || satellitesOnly ? -1 : pickStarAt(x, y, w, h, &starDist);
    const int hit = satHit >= -1 ? satHit : pickSatelliteAt(x, y, w, h);
    if (starHit >= 0 && (starDist <= 4.0f || hit < 0))
    {
        if (starHit != selectedStarIndex || selectedSatIndex >= 0 || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 ||
            selectedMoon)
        {
            selectedStarIndex = starHit;
            selectedSatIndex = -1;
            selectedPlanetIndex = -1;
            selectedCometIndex = -1;
            selectedMoon = false;
            formatSelectedStarInfo(starHit);
            click();
        }
        return "star";
    }
    if (hit < 0 && moonHit)
        return takeMoon(); // the margin round the disc, nothing else there
    if (hit != selectedSatIndex || selectedPlanetIndex >= 0 || selectedCometIndex >= 0 || selectedStarIndex >= 0 ||
        selectedMoonBase >= 0 || selectedMoon)
    {
        selectedSatIndex = hit;
        selectedPlanetIndex = -1;
        selectedCometIndex = -1;
        selectedStarIndex = -1;
        selectedMoonBase = -1;
        selectedMoon = false;
        formatSelectedSatInfo();
        if (hit >= 0)
            click();
    }
    return hit >= 0 ? "satellite" : "";
}
