// SatelliteSimWildfire.cpp — the wildfires drawn (2026-10-23, Wildfire.h, .plans/WEATHER_HAZARDS_PLAN.md section 1;
// reworked 2026-10-23 b from the user's issue 20261023_225322).
//
// SMOKE: plume Gaussians appended to the dust list after the haboobs, one contiguous range with them whose bounds go in
// the list header's word 1 (bits 8-17 first, 18-27 count; smoke.glsl). Each fire's smoke is a STREAK: parcels emitted
// over the last hours, each risen to its layer and carried by the wind of its height at the moment it travelled
// (Wildfire.h windAt: coherent in space, turning with height and changing over hours), so the column bends over, a
// lower and an upper layer go different ways, older smoke follows older winds, and every plume wiggles and widens as it
// goes. The mass of a stretch follows the fire's activity when it was emitted (the afternoon's smoke is thicker). Older
// smoke is one broad, flat, mass-conserving PALL per fire (the regional haze of a fire season). Lit by the Sun's colour
// at each Gaussian (its path through the air), Earth-shadowed per pixel (cloud_march.comp), grey: fresh smoke with
// black carbon darker, aged paler; the Sun seen THROUGH it is dimmed and reddened spectrally (cloud_march.comp,
// sat_sky.frag smokeSunTransmit).
//
// FIRE: the burning front as a field of point sprites (kFireBuf, like the city lights' sprites): the burnt ellipse with
// fingers (Wildfire.h fireFrontAt), its runs of flame and gaps (fireFrontHeat), embers glowing behind it and spot fires
// ahead. Points sit on a nested hierarchy along the front (finest 2^14 round), each point's level chosen by its own
// range so they stay ~kFirePointPx apart on screen at any distance, the next level's points cross-fading in carrying
// half their parents' light (no pops, the light kept); a frame budget widens the spacing smoothly when many fires are in
// view. Brightness from a flame's luminance x its area (L ~2e4 cd/m^2, the flame height and the flaming zone's depth by
// the view), compressed like a sensor's shoulder to the city sprites' range (no glare spikes), flickering (less as a
// point stands for more front), dimmed against a sunlit ground by day. Close up, the flames are emissive Gaussians along
// the front (the dust list, after the smoke's range). The nearest fires' glow lights the smoke, the cloud and the ground
// (engine lights, eye-adapted), fading out with range.
#include "SatelliteSim.h"
#include "SmokeLayerCpu.h"
#include "FrameProfile.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <cmath>

namespace launchsim { double demElevCpu(double latDeg, double lonDeg); }

namespace {
constexpr double kReF = 6371000.0;
constexpr double kPiF = 3.14159265358979323846;
constexpr int kFireFineLevels = 14;         // the finest level of the front's points: 2^14 round
constexpr double kFirePointPx = 3.5;        // the points' spacing on screen (full-res px; 2 from afar)
constexpr uint32_t kFirePointBudget = 3500; // points a frame (kFireBuf holds 8192 for everything)
constexpr int kSmokeMaxPieces = 64;
constexpr double kFlamePx = 12.0;           // the close-up flame band's tongues apart on screen (full-res px)         // pieces a smoke-trail segment may be cut into
constexpr double kFlameLum = 2.0e4;         // cd/m^2: a wildfire flame's bright parts (soot at ~1300-1400 K)
constexpr double kLuxMag0 = 2.54e-6;        // lux of magnitude 0
constexpr double kSunLux = 1.27e5;
uint64_t fwMix(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
double fwU(uint64_t h) { return (double)(h >> 11) * (1.0 / 9007199254740992.0); }
glm::dvec3 fwEcefToEci(const glm::dvec3 &v, double ang)
{
    const double c = std::cos(ang), sn = std::sin(ang);
    return {v.x * c - v.y * sn, v.x * sn + v.y * c, v.z};
}
glm::dvec3 llDir(double latDeg, double lonDeg)
{
    const double la = latDeg * kPiF / 180.0, lo = lonDeg * kPiF / 180.0;
    return {std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)};
}
int fineLevelOf(uint32_t J)
{
    if (J == 0) return 0;
    int tz = 0;
    while (((J >> tz) & 1u) == 0u) ++tz;
    return kFireFineLevels - tz;
}
// A physical flare (the satellites' effectFlare scale) compressed like a sensor's shoulder toward kFireFlareMax.
// Physically a fire's points span ~6 decades (a 6-m stretch of flame 1 km off to a km of a grass fire's back from
// orbit), and the brightest are -10 mag: no display holds that. Compressed so a big fire's head from LEO (raw ~3e3) is
// ~0.4 (a dot of about mag 2.3), one 5 km off at night (~8e4) ~0.8, the faint back and embers from orbit (~30) ~0.06;
// a flare of 0.5 is the point style's white peak (pointRefMag 1.5), so no point is wider than a star's core. Until
// 2026-10-24 it approached 8 (16x that white, each point a swollen disc) with the head from LEO at ~5.5: the user's "way
// too bright, overwhelming even from space".
constexpr double kFireFlareMax = 0.9;
// the close-up flames' largest tongues this frame (harness `fires` -> flame_band_top: range, ds, sA, sV, res, K, lv, rad)
std::vector<std::array<double, 10>> gFlameDbg;
double fireShoulder(double x)
{
    if (!(x > 0.0)) return 0.0;
    return kFireFlareMax * (1.0 - std::exp(-std::pow(x / 1.0e4, 0.45)));
}
} // namespace

void SatelliteSim::weatherFillWildfires(GpuDustCloud *out, uint32_t &n, double pixFull)
{
    FPROF_SCOPE("weatherFillWildfires");
    smokeHdrBits = 0;
    smokeDemandLast = 0;
    smokePalls.clear();
    firesNow.clear();
    firePointsLast = 0;
    fireFlamesLast = 0;
    fireEmbersLast = 0;
    flameOverflow = flameTight = false;
    flameMaxSubLast = 4;
    fireLightsLast = 0;
    fireGlowDbg.clear();
    firePtCount = 0;
    flameCount = 0;
    if (!out) return;
    // No smoke on the light tiers (wildfireSmokeDrawn): this fill sees both gains as 0 there, exactly the fires of
    // "Smoke" 0 (no streak plans, no smoke at the flames, no palls, so the smoke layer's map is empty and its pass is
    // not recorded; the fires' light takes no layer). The members keep the user's values.
    const float wildfireSmoke = wildfireSmokeDrawn() ? this->wildfireSmoke : 0.0f;
    const float wildfireSmokeLayer = wildfireSmokeDrawn() ? this->wildfireSmokeLayer : 0.0f;
    if (wildfireRate <= 0.0f || !biomeMap.ready())
    {
        if (n > aerosolFirst) smokeHdrBits = (aerosolFirst << 8u) | ((n - aerosolFirst) << 19u);
        return;
    }
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const double eyeR = (double)obsEyeRadiusM();
    const glm::dvec3 eye = up * eyeR;
    const double alt = std::max(eyeR - kReF, 0.0);
    const glm::dvec3 E = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 N = glm::cross(up, E);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, E), glm::dot(v, N), glm::dot(v, up)); };
    const double eyeLat = glm::degrees(std::asin(std::clamp(up.z, -1.0, 1.0)));
    const double eyeLon = glm::degrees(std::atan2(up.y, up.x));
    pixFull = std::max(pixFull, 1e-6);

    // The fires in reach: from the ground ~600 km (the smoke on the horizon), from orbit to ~3000 km.
    const double reachKm = std::clamp(600.0 + 3.0 * alt / 1000.0, 600.0, 3000.0);
    {
        FPROF_SCOPE("fire.born");
        const int64_t b1 = (int64_t)std::floor(t / 86400.0), b0 = (int64_t)std::floor((t - wx::kFireMaxLifeS) / 86400.0);
        const double moved = std::acos(std::clamp(glm::dot(up, llDir(fireCacheLat, fireCacheLon)), -1.0, 1.0)) * 6371.0;
        const bool rescan = fireCacheRate != wildfireRate || moved > 0.15 * fireCacheR || reachKm > fireCacheR * 0.9 ||
                            reachKm < fireCacheR * 0.5 || b0 > fireCacheB1 || b1 < fireCacheB0;
        if (rescan)
        {
            fireCache.clear();
            fireCacheLat = eyeLat;
            fireCacheLon = eyeLon;
            fireCacheR = reachKm * 1.3;
            fireCacheRate = wildfireRate;
            // The rows split over the storm catalog's thread pool, appended in row order: the same fires in the same
            // order as one firesBorn (~4 ms on the main thread after every jump; perf4-cpu 2026-10-24).
            const double dLat = fireCacheR / 111.2 + 1.0;
            const int r0 = (int)std::floor(fireCacheLat - dLat), r1 = (int)std::floor(fireCacheLat + dLat);
            const int nRows = r1 - r0 + 1;
            if (stormCatalog && nRows >= 8)
            {
                const int parts = std::min(nRows, 16);
                std::vector<std::vector<wx::Fire>> part((size_t)parts);
                stormCatalog->parallelFor((size_t)parts, [&](size_t k) {
                    const int a = r0 + (int)((int64_t)nRows * (int64_t)k / parts);
                    const int b = r0 + (int)((int64_t)nRows * (int64_t)(k + 1) / parts) - 1;
                    wx::firesBornRows(b0, b1, a, b, fireCacheLat, fireCacheLon, fireCacheR, biomeMap, wildfireRate, part[k]);
                });
                for (auto &v : part)
                    fireCache.insert(fireCache.end(), v.begin(), v.end());
            }
            else
                wx::firesBorn(b0, b1, fireCacheLat, fireCacheLon, fireCacheR, biomeMap, wildfireRate, fireCache);
            fireCacheB0 = b0;
            fireCacheB1 = b1;
        }
        else
        {
            // Time moved: add the new days' fires (forward) or the older days' (backward); the window's other end is
            // dropped by the alive test below, and the cache is bounded by a rescan when it slides past.
            if (b1 > fireCacheB1)
            {
                wx::firesBorn(fireCacheB1 + 1, b1, fireCacheLat, fireCacheLon, fireCacheR, biomeMap, wildfireRate, fireCache);
                fireCacheB1 = b1;
            }
            if (b0 < fireCacheB0)
            {
                wx::firesBorn(b0, fireCacheB0 - 1, fireCacheLat, fireCacheLon, fireCacheR, biomeMap, wildfireRate, fireCache);
                fireCacheB0 = b0;
            }
            if (fireCacheB1 - fireCacheB0 > 45)   // bounded: rebuild for the window
            {
                fireCache.clear();
                wx::firesBorn(b0, b1, fireCacheLat, fireCacheLon, fireCacheR, biomeMap, wildfireRate, fireCache);
                fireCacheB0 = b0;
                fireCacheB1 = b1;
            }
        }
    }
    if (fireGroundCache.size() > 8192) fireGroundCache.clear();
    int groundLookups = 0;
    fprof::Scope fireStateScope("fire.state");
    for (const wx::Fire &f : fireCache)
    {
        if (t < f.t0 || t > f.t0 + f.life) continue;
        const glm::dvec3 g = llDir(f.latDeg, f.lonDeg);
        const double dKm = std::acos(std::clamp(glm::dot(g, up), -1.0, 1.0)) * 6371.0;
        if (dKm > reachKm) continue;
        FireNow fn;
        fn.f = f;
        fn.s = wx::fireStateAt(f, t);
        fn.rangeKm = std::sqrt(dKm * dKm + (alt / 1000.0) * (alt / 1000.0));
        fn.reachK = 1.0 - glm::smoothstep(0.8 * reachKm, reachKm, dKm);   // (no pop at the edge of reach)
        // The ground under it: the full DEM (~2.7 km) once per fire (a file read: a few a frame), the coarse copy until then.
        auto it = fireGroundCache.find(f.id);
        if (it != fireGroundCache.end())
            fn.groundM = it->second;
        else if (groundLookups < 12)
        {
            ++groundLookups;
            fn.groundM = (float)std::max(0.0, launchsim::demElevCpu(f.latDeg, f.lonDeg));
            fireGroundCache[f.id] = fn.groundM;
        }
        else
            fn.groundM = std::max(0.0f, cpuTerrainHeightM((float)f.latDeg, (float)f.lonDeg));
        firesNow.push_back(fn);
    }
    std::sort(firesNow.begin(), firesNow.end(), [](const FireNow &a, const FireNow &b) { return a.rangeKm < b.rangeKm; });

    // The ground under the front (2026-10-28, issue 20261028_191813 "panning disappearance"): the points and flames were
    // placed over the full DEM at the IGNITION point + the 18-km copy's change across the fire. 47 km from its ignition
    // that put the front by the eye ~130 m above the drawn ground: the GPU snap (wildfire_ground.comp) moved each one down
    // onto it, but the CPU's view cull had already tested the raised position, so looking down at the front beside you
    // every flame and point there was culled as "up in the sky". Now the 18-km copy at the point itself, shifted near the
    // eye to the GPU's own ground under it (the drawn ground), and the culls allow for what the snap still moves.
    const double eyeGroundGpu = (double)obsGroundM();
    const double eyeCoarse = (double)cpuTerrainHeightM((float)eyeLat, (float)eyeLon);
    auto groundAbsAt = [&](double latP, double lonP) {
        const double c = (double)cpuTerrainHeightM((float)latP, (float)lonP);
        const double dk = std::acos(std::clamp(glm::dot(llDir(latP, lonP), up), -1.0, 1.0)) * 6371.0;
        return std::max(0.0, c + (eyeGroundGpu - eyeCoarse) * (1.0 - glm::smoothstep(3.0, 25.0, dk)));
    };
    // The front's ragged edge (2026-10-28): the fingers' point at edge angle a moved outward by the small-scale wiggle
    // (wx::fireFrontWiggleM, by arc length from the back); nOut = the outward direction there; cxy the burnt ellipse's
    // centre, Rm its mean radius (the perimeter / 2 pi).
    auto edgeOf = [&](const wx::Fire &f, const wx::FireState &s, const glm::dvec2 &cxy, double Rm, double a, double *dsda,
                      glm::dvec2 *nOut) {
        glm::dvec2 q = wx::fireFrontAt(f, s, a, dsda);
        const glm::dvec2 o = q - cxy;
        const double l = glm::length(o);
        const glm::dvec2 no = l > 1.0 ? o / l : glm::dvec2(std::sin(s.windAz), std::cos(s.windAz));
        q += no * wx::fireFrontWiggleM(f, std::fmod(a + 3.0 * kPiF, 2.0 * kPiF) * Rm, t);
        if (nOut) *nOut = no;
        return q;
    };
    auto perimOf = [&](const wx::Fire &f, const wx::FireState &s) {
        double perim = 0.0;
        glm::dvec2 prev = wx::fireFrontAt(f, s, 0.0);
        for (int k = 1; k <= 32; ++k)
        {
            const glm::dvec2 q = wx::fireFrontAt(f, s, 2.0 * kPiF * k / 32.0);
            perim += glm::length(q - prev);
            prev = q;
        }
        return perim;
    };
    // The nearest part of each fire's front (km; the near smoke's reserve and gate).
    std::vector<double> nearKmOf(firesNow.size(), 1e9);
    uint32_t nearReserve = 0;
    for (size_t fi = 0; fi < firesNow.size(); ++fi)
    {
        const FireNow &fn = firesNow[fi];
        if (fn.rangeKm > 300.0 || fn.s.activity <= 0.0) continue;
        const glm::dvec3 G = llDir(fn.f.latDeg, fn.f.lonDeg);
        const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 nE = glm::cross(G, eE);
        double nm = 1e30;
        for (int k = 0; k < 64; ++k)
        {
            const glm::dvec2 qn = wx::fireFrontAt(fn.f, fn.s, 2.0 * kPiF * (k + 0.5) / 64.0);
            nm = std::min(nm, glm::length(glm::normalize(G + (eE * qn.x + nE * qn.y) / kReF) * (kReF + fn.groundM) - eye));
        }
        nearKmOf[fi] = std::min(nm * 1e-3, fn.rangeKm);
        if (nearKmOf[fi] < 8.0) nearReserve = 80;
    }

    // The Sun (Earth-fixed).
    const glm::dvec3 si = sunDirEciAt(t);
    const double gr = earthRotationAngle(t);
    const glm::dvec3 sunE = glm::normalize(glm::dvec3(si.x * std::cos(gr) + si.y * std::sin(gr),
                                                      -si.x * std::sin(gr) + si.y * std::cos(gr), si.z));
    // The Sun's light at a point (its colour through the air; the per-pixel Earth shadow is cloud_march.comp's) and the
    // blue sky's on it (relative, 1 = a clear day), as the rocket plumes'.
    // (skyTintAt: the colour of the sky's light there, set by sunLightAt: the clear sky's blue, or under the smoke layer
    // the haze's own light, the Sun's colour through it)
    glm::dvec3 skyTintAt(0.66, 0.82, 1.08);
    auto sunLightAt = [&](const glm::dvec3 &C, glm::dvec3 &sunC, double &amb) {
        const double r = glm::length(C), h = r - kReF;
        const double sinE = glm::dot(C / r, sunE);
        const double dip = -std::sqrt(2.0 * std::max(h, 0.0) / kReF);
        const double dayK = glm::smoothstep(dip - 0.03, dip + 0.02, sinE);
        sunC = glm::dvec3(0.0);
        skyTintAt = glm::dvec3(0.66, 0.82, 1.08);
        if (dayK > 0.0)
        {
            const double ext1 = atmExtinctionMag(C, sunE, 0.0, 1.0);
            const double kc[3] = {0.11, 0.2, 0.42};
            for (int ch = 0; ch < 3; ++ch)
                sunC[ch] = dayK * std::pow(10.0, -0.4 * std::min(kc[ch] * ext1, 30.0));
            // and through the smoke layer above it (2026-11-17, issue_20261117_195951 "Lighting effect should be
            // redder here": the column at a sunset fire lit white-yellow inside a haze that reddens everything else;
            // last frame's map, the layer's own Angstrom exponent, SatelliteSimSmokeLayer.cpp). Its sky light is then
            // the haze's (the Sun's colour through it, the clear sky's luminance) by the haze's share above: the blue
            // sky's alone lit the dimmed column lavender.
            if (wildfireSmokeLayer > 0.0f)
            {
                double colA = 0.0;
                sunC *= smokeLayerSunTransmitCpu(C, sunE, std::max((double)wildfireSmokeSpectral, 0.0) / 0.6, &colA);
                const double lS = 0.2126 * sunC.x + 0.7152 * sunC.y + 0.0722 * sunC.z;
                if (colA > 1e-4 && lS > 1e-6)
                    skyTintAt = glm::mix(skyTintAt, sunC * (0.8 / lS), 1.0 - std::exp(-2.0 * colA));
            }
        }
        amb = glm::smoothstep(-0.1, 0.25, sinE) * std::exp(-std::max(h, 0.0) / 15000.0);
    };

    const double kTwoPi15 = 15.749609945722419;
    const uint32_t first = n;
    // The smoke's room: up to 576 past what is already listed, less a FLOOR kept for the flames after it (they take what
    // is left, up to kFlameBudget). It was the list's first 1024 - 512 entries with the flame band, an absolute index:
    // since the launches' coverage budget (2026-11-16) the plumes alone reach ~730 entries with a launch in view, and the
    // smoke then had NO room at all, its range empty (issue_20261117_195951 "Smoke trails or bust": smoke popping in and
    // out between near-identical views as the plumes' eased room crossed 512 - n; harness `fires` ->
    // smoke_segments_in_view_lost, `state` -> launches.plume_room). The launches now also leave what the weather asked
    // for last frame (weatherDustWant, launchFillVisuals).
    const uint32_t kFlameBudget = wildfireFlameBand != 0 ? 512u : 96u;
    const uint32_t kFlameFloor = wildfireDustShare == 0 ? kFlameBudget : (wildfireFlameBand != 0 ? kWildfireFlameFloor : 96u);
    const uint32_t capAll = std::max<uint32_t>(n, std::min<uint32_t>(kMaxDustClouds - kFlameFloor, n + 576u));
    // (the streaks leave room for the smoke at the flames, near the eye)
    const uint32_t cap = std::max<uint32_t>(n, capAll > nearReserve ? capAll - nearReserve : n);
    // A smoke Gaussian's curved-sheet data (2026-10-29, issue 20261029_084627; cloud_march.comp smokeCurvedInt), from its
    // covariance in the eye's ENU frame Ce and its centre re (relative to the eye, ENU): the shader integrates it on the
    // curved Earth where its flat tangent-plane form is wrong. All of it depends on the Gaussian and the eye only, so it is
    // done here once, in double; the shader's flat case is then one load and a branch uniform across every pixel.
    glm::vec4 *smokeSide = reinterpret_cast<glm::vec4 *>(reinterpret_cast<char *>(out) +
                                                         sizeof(GpuDustCloud) * (kMaxDustClouds + kMaxEngineLights));
    const double eyeRad = glm::length(eye);
    auto writeSmokeSide = [&](uint32_t idx, const glm::dmat3 &Ce, const glm::dvec3 &re) {
        const glm::dvec3 Ec = glm::dvec3(0.0, 0.0, eyeRad) + re;   // the centre, Earth-centred in the eye's ENU
        const double rC = glm::length(Ec);
        const glm::dvec3 U = Ec / rC;
        const glm::dmat3 M = glm::inverse(Ce);
        const double kU = glm::dot(U, M * U);
        if (!(kU > 0.0)) return;
        const double sc1 = 1.0 / std::sqrt(kU);                       // conditional vertical sigma
        const double sr2 = std::max(glm::dot(U, Ce * U), 0.0);        // marginal vertical variance
        const double hExt2 = 9.0 * std::max(Ce[0][0] + Ce[1][1] + Ce[2][2] - sr2, 0.0);
        // flat where the drop over 3 horizontal sigma is under 0.15 of the thickness, or for a strongly tilted Gaussian
        if (hExt2 * (0.5 / rC) < 0.15 * sc1 || sr2 > 9.0 * sc1 * sc1) return;
        const double sr = std::sqrt(sr2);
        const glm::dvec3 b0 = re - U * glm::dot(re, U);
        const double drE = glm::dot(b0, b0) * (0.5 / rC);             // the flat plane above the curved sheet at the eye
        const double zE = std::fabs(eyeRad - rC);                     // the eye's height off the curved sheet's centre
        const double wE = glm::smoothstep(0.15 * sc1, 0.3 * sc1, drE) * (1.0 - glm::smoothstep(1.0, 2.0, zE / (4.5 * sr + drE)));
        smokeSide[idx] = glm::vec4((float)sr, (float)(std::sqrt(hExt2) / rC), (float)wE, 0.0f);
    };
    // One Gaussian: centre C (ECEF), orthonormal axes a, b, c with sigmas, Sigma = cross-section, its light.
    auto emit = [&](const glm::dvec3 &C, const glm::dvec3 &a, const glm::dvec3 &b, const glm::dvec3 &c, double sA,
                    double sB, double sC, double Sigma, const glm::dvec3 &sunL, const glm::dvec3 &skyL, double albedo,
                    uint64_t seed, uint32_t capN, double colW) -> bool {
        if (n >= capN || Sigma < 1.0) return false;
        const glm::dvec3 rel = C - eye;
        const double range = std::max(glm::length(rel), 1.0);
        if (colW < 0.0)
        {
            // smoke: no sigma under ~1.5 full-res pixels as seen (the column kept): thinner, the half-res composite
            // draws its edges as stairs (2026-10-27, issue 20261027_003452)
            // (at the Gaussian's NEAREST range, not its centre's, 2026-10-29: a pall centred 528 km off but reaching the eye
            // was thickened 0.9 -> 3.3 km for the pixels at its centre, and the eye 11.7 km up stood inside its tail)
            const double rNear = std::max(range - 2.5 * std::max(sA, std::max(sB, sC)), 0.0);
            const double sMin = 1.5 * rNear * pixFull;
            sA = std::max(sA, sMin);
            sB = std::max(sB, sMin);
            sC = std::max(sC, sMin);
        }
        const glm::dvec3 ae = toEnu(a), be = toEnu(b), ce = toEnu(c);
        const double iA = 1.0 / (sA * sA), iB = 1.0 / (sB * sB), iC = 1.0 / (sC * sC);
        auto Mx = [&](int p, int q) { return iA * ae[p] * ae[q] + iB * be[p] * be[q] + iC * ce[p] * ce[q]; };
        const glm::dvec3 re = toEnu(rel);
        if (colW < 0.0)
            writeSmokeSide(n, sA * sA * glm::outerProduct(ae, ae) + sB * sB * glm::outerProduct(be, be) +
                                  sC * sC * glm::outerProduct(ce, ce), re);
        GpuDustCloud &d = out[n++];
        d.c = glm::vec4(glm::vec3(re), (float)Sigma);
        d.ia = glm::vec4((float)Mx(0, 0), (float)Mx(1, 1), (float)Mx(2, 2), (float)(1.0 / (kTwoPi15 * sA * sB * sC)));
        const double lS = sunL.x + sunL.y + sunL.z, lI = skyL.x + skyL.y + skyL.z;
        const double share = std::min(lI / std::max(lI + lS, 1e-9), 0.999);
        const double seedK = 128.0 + (double)(fwMix(seed) & 127u);   // (smoke: seeds 128-255; < 128 = haboob walls)
        d.ib = glm::vec4((float)Mx(0, 1), (float)Mx(0, 2), (float)Mx(1, 2), (float)(4.0 * seedK + 2.0 + share));
        d.col = glm::vec4(glm::vec3(sunL + skyL), (float)(colW >= 0.0 ? colW : 2.0 + albedo));
        const double R = 5.5 * std::max(sA, std::max(sB, sC));
        d.cone = R >= 0.95 * range ? glm::vec4(0.0f, 0.0f, 0.0f, -2.0f)
                                   : glm::vec4(glm::vec3(re / range), (float)std::sqrt(1.0 - (R / range) * (R / range)));
        return true;
    };

    // One smoke Gaussian from its COVARIANCE (ECEF, m^2): the shape follows the smoke's spread (a section of front is a
    // curtain along it, the trail's length along the trail, its thickness), whatever the segment's direction (2026-10-28).
    auto emitCov = [&](const glm::dvec3 &C, glm::dmat3 Cv, double Sigma, const glm::dvec3 &sunL, const glm::dvec3 &skyL,
                       double albedo, uint64_t seed, uint32_t capN) -> bool {
        if (n >= capN || Sigma < 1.0) return false;
        const glm::dvec3 rel = C - eye;
        const double range = std::max(glm::length(rel), 1.0);
        // (at the Gaussian's nearest range, as in emit)
        const double sMin = 1.5 * std::max(range - 2.5 * std::sqrt(std::max(Cv[0][0] + Cv[1][1] + Cv[2][2], 0.0)), 0.0) * pixFull;
        // in the observer's ENU frame
        const glm::dmat3 R = glm::transpose(glm::dmat3(E, N, up));   // rows E, N, up
        glm::dmat3 Ce = R * Cv * glm::transpose(R);
        for (int i = 0; i < 3; ++i) Ce[i][i] += sMin * sMin;
        const double det = glm::determinant(Ce);
        if (!(det > 0.0)) return false;
        const glm::dmat3 M = glm::inverse(Ce);
        const glm::dvec3 re = toEnu(rel);
        writeSmokeSide(n, Ce, re);
        GpuDustCloud &d = out[n++];
        d.c = glm::vec4(glm::vec3(re), (float)Sigma);
        d.ia = glm::vec4((float)M[0][0], (float)M[1][1], (float)M[2][2], (float)(1.0 / (kTwoPi15 * std::sqrt(det))));
        const double lS = sunL.x + sunL.y + sunL.z, lI = skyL.x + skyL.y + skyL.z;
        const double share = std::min(lI / std::max(lI + lS, 1e-9), 0.999);
        const double seedK = 128.0 + (double)(fwMix(seed) & 127u);
        d.ib = glm::vec4((float)M[1][0], (float)M[2][0], (float)M[2][1], (float)(4.0 * seedK + 2.0 + share));
        d.col = glm::vec4(glm::vec3(sunL + skyL), (float)(2.0 + albedo));
        const double Rr = 5.5 * std::sqrt(Ce[0][0] + Ce[1][1] + Ce[2][2]);
        d.cone = Rr >= 0.95 * range ? glm::vec4(0.0f, 0.0f, 0.0f, -2.0f)
                                    : glm::vec4(glm::vec3(re / range), (float)std::sqrt(1.0 - (Rr / range) * (Rr / range)));
        return true;
    };

    const double night = 1.0 - glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0);
    // The view: the points and flames off screen are not made (the camera's ENU look direction and a generous cone).
    const glm::dvec3 fwd(std::sin(glm::radians((double)camera.azDeg)) * std::cos(glm::radians((double)camera.elDeg)),
                         std::cos(glm::radians((double)camera.azDeg)) * std::cos(glm::radians((double)camera.elDeg)),
                         std::sin(glm::radians((double)camera.elDeg)));
    const double halfDiag = std::atan(std::tan(0.5 * glm::radians((double)camera.fovYDeg)) * std::sqrt(1.0 + 2.4 * 2.4));
    const double cosView = std::cos(std::min(halfDiag + glm::radians(4.0), glm::radians(89.0)));
    auto inView = [&](const glm::dvec3 &relEnu, double range, double radius) {
        const double c = glm::dot(relEnu, fwd) / std::max(range, 1.0);
        if (c >= cosView) return true;
        if (radius >= range) return true;
        // within the cone widened by the object's angular radius
        const double a = std::acos(std::clamp(c, -1.0, 1.0)) - std::asin(std::min(radius / range, 1.0));
        return a <= std::acos(cosView);
    };
    auto overHorizon = [&](const glm::dvec3 &P, const glm::dvec3 &rel, double range) {
        const glm::dvec3 uu = rel / range;
        const double tc = -glm::dot(eye, uu);
        return tc > 0.0 && tc < range && glm::length(eye + tc * uu) < kReF - 20.0;
    };

    // ── Smoke ──────────────────────────────────────────────────────────────────────────────────────────────────────
    // From the whole ACTIVE front (2026-10-24, the user: "smoke trails only generate from singular points, and not the full
    // fire circle / arc"): the front's heat is sampled round it and cut into S sections of equal heat; each section is a
    // source at its heat-weighted centre, as wide as the section, carrying its share of the smoke, and rises to its own
    // layer (a weaker section injects lower). Each source's streak walks the same wind field, so they leave the front as a
    // curtain along it and merge downwind into one plume. It was one streak from a point 250 m downwind of the head.
    fireStateScope.end();
    fireSmokeSources = 0;
    fprof::Scope fireSmokeScope("fire.smoke");
    // ── Smoke: TRAJECTORIES (2026-10-26, issue 20261026_204239: "smoke kind of just wavers around randomly and sometimes
    // just changes direction entirely. Wind flow needs to be localized: changing wind direction at the fire's source
    // should have no effect on smoke farther down the trail") ──────────────────────────────────────────────────────────
    // Each source's streak is a chain of PARCELS emitted at fixed times on a nested grid (spacing d x 2^l for the ages in
    // band l, m knots a band: fine near the fire, geometric down the trail; a parcel whose emission time is not on the
    // next band's grid merges into its neighbours over the last 35% of its band, no pop). A parcel leaves the column's
    // source as the fire was then (its sections, its injection height and activity at that moment) and is advected step
    // by step through wx::windAt at ITS OWN position, height and time (fireSmokeAdvect, the schedule fireSmokeStepS): a
    // trajectory, cached (smokeTrajs) and only ever extended, so a turn of the wind at the fire bends only the smoke
    // emitted after it. The streak until then was re-walked every frame from the fire with each stretch's wind taken at
    // the moment that stretch's AGE ago: the whole trail rode on the source's newest wind and swung as one body.
    // The pall (the smoke older than the streak) is the mass-weighted mean of a few long trajectories (4-h grid) the same way.
    const uint32_t sFrame = ++smokeFrame;
    smokeSegDbg.clear();
    smokeTrajSteps = 0;
    const float spread = std::max(wildfireSmokeSpread, 0.05f);
    // The fire's sections now or at an emission time: its active front's heat cut into S sections of equal heat (each a
    // source at its heat-weighted centre, as wide as the section, carrying its share), its injection height, activity,
    // smoke production and the ground wind (the smoke leaves the flames downwind).
    auto sources = [&](const wx::Fire &f, double tq, int S, SmokeEmit &em) {
        const wx::FireState s = wx::fireStateAt(f, tq);
        const double sz = (double)f.size;
        const double tau0 = (2.5 + 5.5 * sz) * (0.6 + 0.4 * f.fuel);
        const double wSrc = std::max(150.0, 0.3 * s.halfWidthM) + 300.0 * sz;
        em.Q = tau0 * std::sqrt(2.0 * kPiF) * wSrc * 5.0;
        em.H = wx::fireInjectionHeightM(f, s, tq);
        em.act = s.activity;
        // 192 samples (was 48): a section is drawn as 4 sub-pieces along the front (2026-10-29), each needs several. Each
        // sample stands for its own stretch of front (ds along the local tangent): its variance ds^2 / 12 there is counted
        // in the moments, so a sub-piece of one or two samples still has the length of the front it covers.
        constexpr int kHs = 192;
        glm::dvec2 hq[kHs];
        double hw[kHs], hds[kHs], hTot = 0.0, hRaw = 0.0;
        for (int k = 0; k < kHs; ++k)
        {
            const double a = 2.0 * kPiF * (k + 0.5) / kHs;
            double dsda = 0.0;
            hq[k] = wx::fireFrontAt(f, s, a, &dsda);
            hds[k] = std::fabs(dsda) * 2.0 * kPiF / kHs;
            double la, lo;
            wx::fireOffsetLatLon(f, hq[k], la, lo);
            const double h0 = wx::fireFrontHeat(f, s, a, tq) * dsda;
            hw[k] = h0 * glm::smoothstep(0.08, 0.3, (double)biomeMap.burnableAt(la, lo));
            hTot += hw[k];
            hRaw += h0;
        }
        // a sample's own covariance: its stretch of front along the local tangent
        auto selfCov = [&](int k) {
            glm::dvec2 tg = hq[(k + 1) % kHs] - hq[(k + kHs - 1) % kHs];
            const double lt = glm::length(tg);
            tg = lt > 1e-9 ? tg / lt : glm::dvec2(1.0, 0.0);
            const double v = hds[k] * hds[k] / 12.0;
            return glm::dvec3(v * tg.x * tg.x, v * tg.x * tg.y, v * tg.y * tg.y);
        };
        // The smoke made is the share of the front still on burnable ground (2026-10-27, issue 20261027_000126: a fire
        // whose front had all run into the sea or onto bare rock kept its full smoke, from a stand-in source at the head).
        em.Q *= hRaw > 1e-9 ? std::clamp(hTot / hRaw, 0.0, 1.0) : 0.0;
        int k0 = 0;
        {
            double best = 1e300;
            for (int k = 0; k < kHs; ++k)
                if (hw[k] < best) { best = hw[k]; k0 = k; }
        }
        glm::dvec2 c[5]{};
        double m[5]{}, ext[5]{}, cxx[5]{}, cxy[5]{}, cyy[5]{};
        int secOfSample[kHs];
        em.nS = 0;
        if (hTot > 1e-6)
        {
            double acc = 0.0;
            int si = 0;
            for (int j = 0; j < kHs; ++j)
            {
                const int k = (k0 + j) % kHs;
                secOfSample[j] = si;
                c[si] += hw[k] * hq[k];
                m[si] += hw[k];
                acc += hw[k];
                if (acc >= hTot * (si + 1) / S - 1e-9 && si < S - 1) ++si;
            }
            for (int i = 0; i < S; ++i)
                if (m[i] > 0.0) c[i] /= m[i];
            for (int j = 0; j < kHs; ++j)
            {
                const int k = (k0 + j) % kHs, i = secOfSample[j];
                if (m[i] <= 0.0) continue;
                const glm::dvec2 dd = hq[k] - c[i];
                const glm::dvec3 sc = selfCov(k);
                ext[i] += hw[k] * (glm::dot(dd, dd) + sc.x + sc.z);
                cxx[i] += hw[k] * (dd.x * dd.x + sc.x);
                cxy[i] += hw[k] * (dd.x * dd.y + sc.y);
                cyy[i] += hw[k] * (dd.y * dd.y + sc.z);
            }
            for (int i = 0; i < S; ++i)
                if (m[i] > 0.0)
                {
                    const int o = em.nS;
                    em.c[o] = c[i];
                    em.ext[o] = std::sqrt(ext[i] / m[i]);
                    // (its principal axis and spreads along / across it: a section of front is a curtain along the
                    // front, not a round source; 2026-10-28)
                    const double a11 = cxx[i] / m[i], a12 = cxy[i] / m[i], a22 = cyy[i] / m[i];
                    const double tr = 0.5 * (a11 + a22), dt = std::sqrt(std::max(0.25 * (a11 - a22) * (a11 - a22) + a12 * a12, 0.0));
                    const double l1 = tr + dt, l2 = std::max(tr - dt, 0.0);
                    glm::dvec2 ev = std::fabs(a12) > 1e-9 ? glm::dvec2(l1 - a22, a12) : (a11 >= a22 ? glm::dvec2(1, 0) : glm::dvec2(0, 1));
                    ev = glm::length(ev) > 1e-12 ? glm::normalize(ev) : glm::dvec2(1, 0);
                    em.ax[o] = ev;
                    em.extL[o] = std::sqrt(l1);
                    em.extW[o] = std::sqrt(l2);
                    em.w[o] = m[i] / hTot;
                    // its 4 sub-pieces: the section's samples in order along the front, cut at equal heat
                    double sm[4]{};
                    glm::dvec2 scn[4]{};
                    glm::dvec3 scv[4]{};
                    double accS = 0.0;
                    int sub = 0;
                    int sj[kHs], ns = 0;
                    for (int j = 0; j < kHs; ++j)
                        if (secOfSample[j] == i) sj[ns++] = j;
                    int subOf[kHs];
                    for (int q = 0; q < ns; ++q)
                    {
                        const int k = (k0 + sj[q]) % kHs;
                        // (the sample's heat centred in the section's cumulative heat decides its sub-piece)
                        const double mid = accS + 0.5 * hw[k];
                        sub = std::clamp((int)std::floor(4.0 * mid / m[i]), 0, 3);
                        subOf[q] = sub;
                        sm[sub] += hw[k];
                        scn[sub] += hw[k] * hq[k];
                        accS += hw[k];
                    }
                    for (int g = 0; g < 4; ++g)
                        if (sm[g] > 0.0) scn[g] /= sm[g];
                    for (int q = 0; q < ns; ++q)
                    {
                        const int k = (k0 + sj[q]) % kHs, g = subOf[q];
                        const glm::dvec2 dd = hq[k] - scn[g];
                        const glm::dvec3 sc = selfCov(k);
                        scv[g] += hw[k] * glm::dvec3(dd.x * dd.x + sc.x, dd.x * dd.y + sc.y, dd.y * dd.y + sc.z);
                    }
                    for (int g = 0; g < 4; ++g)
                    {
                        if (sm[g] > 0.0)
                        {
                            em.subOff[o][g] = scn[g] - c[i];
                            em.subW[o][g] = sm[g] / m[i];
                            em.subC[o][g] = scv[g] / sm[g];
                        }
                        else
                        {
                            em.subOff[o][g] = glm::dvec2(0.0);
                            em.subW[o][g] = 0.0;
                            em.subC[o][g] = glm::dvec3(0.0);
                        }
                    }
                    ++em.nS;
                }
        }
        // Labelled by their bearing round the burnt ellipse's centre from its (fixed) spread axis, not by the order the
        // cut found them in: the cut starts at the arc's coldest point, which jumps, and a parcel's source index then named
        // another stretch of the front at another emission time (the streak zig-zagged across the fire between knots).
        if (em.nS > 1)
        {
            const glm::dvec2 ctr = 0.5 * (wx::fireFrontAt(f, s, 0.0) + wx::fireFrontAt(f, s, kPiF));
            const glm::dvec2 ax(std::sin(s.windAz), std::cos(s.windAz)), px(ax.y, -ax.x);
            int ord[5] = {0, 1, 2, 3, 4};
            double th[5];
            for (int i = 0; i < em.nS; ++i)
            {
                const glm::dvec2 r = em.c[i] - ctr;
                th[i] = std::atan2(glm::dot(r, px), glm::dot(r, ax));
            }
            std::sort(ord, ord + em.nS, [&](int a, int b) { return th[a] < th[b]; });
            SmokeEmit o = em;
            for (int i = 0; i < em.nS; ++i)
            {
                em.c[i] = o.c[ord[i]];
                em.w[i] = o.w[ord[i]];
                em.ext[i] = o.ext[ord[i]];
                em.ax[i] = o.ax[ord[i]];
                em.extL[i] = o.extL[ord[i]];
                em.extW[i] = o.extW[ord[i]];
                for (int g = 0; g < 4; ++g)
                {
                    em.subOff[i][g] = o.subOff[ord[i]][g];
                    em.subW[i][g] = o.subW[ord[i]][g];
                    em.subC[i][g] = o.subC[ord[i]][g];
                }
            }
        }
        if (em.nS == 0)
        {
            em.c[0] = wx::fireFrontAt(f, s, 0.0);
            em.w[0] = 1.0;
            em.ext[0] = 0.3 * s.halfWidthM;
            em.ax[0] = glm::dvec2(std::cos(s.windAz), -std::sin(s.windAz));
            em.extL[0] = em.ext[0];
            em.extW[0] = 0.0;
            for (int g = 0; g < 4; ++g)
            {
                em.subOff[0][g] = glm::dvec2(0.0);
                em.subW[0][g] = 0.25;
                em.subC[0][g] = glm::dvec3(em.ext[0] * em.ext[0] * 0.5, 0.0, em.ext[0] * em.ext[0] * 0.5);
            }
            em.nS = 1;
        }
        em.mainSrc = 0;
        for (int i = 1; i < em.nS; ++i)
            if (em.w[i] > em.w[em.mainSrc]) em.mainSrc = i;
        const glm::dvec2 u = wx::windAt(llDir(f.latDeg, f.lonDeg), 10.0, tq);
        em.wDir = glm::length(u) > 0.05 ? u / glm::length(u) : glm::dvec2(std::sin(s.windAz), std::cos(s.windAz));
        em.ready = true;
    };
    // Source si of S: the section at its rank (an emission whose front cut into fewer sections shares them out), and
    // the share of the smoke it carries.
    auto secOf = [](const SmokeEmit &em, int si, int S) {
        // the low layer and the pall go with the MIDDLE rank (2026-10-27, issue 20261027_212509, below)
        if (si >= 5) si = S / 2;
        if (em.nS == S) return si;
        return std::clamp((int)std::floor((si + 0.5) * em.nS / S), 0, em.nS - 1);
    };
    auto shareOf = [&](const SmokeEmit &em, int si, int S) {
        return em.w[secOf(em, si, S)] * (si >= 5 || em.nS == S ? 1.0 : (double)em.nS / S);
    };
    // A parcel's layer and its start (the section's centre, 120 m + 0.4 x the flaming depth downwind).
    auto parcelHb = [&](const SmokeEmit &em, int si, int S) {
        if (si == 5) return 0.4 * em.H;
        if (si == 6) return 0.8 * em.H + 200.0;
        return em.H * std::clamp(0.7 + 0.3 * std::sqrt(shareOf(em, si, S) * S), 0.55, 1.1);
    };
    // The low layer and the pall go with the MIDDLE-rank section (2026-10-27, issue 20261027_212509 "Smoke trails":
    // "ultra stretched particles"). They left from the STRONGEST section, and over a long front (126 km, five sections of
    // nearly equal heat) that changed from one emission to the next: consecutive parcels of the low layer left from
    // sections ~25 km apart, its streak zig-zagged across the fire between knots minutes apart, drawn as needles ~20 km
    // long and a few hundred metres thick crossing in a star, a new star every frame in time warp. The same flip moved
    // which streak had the fine knot grid (the main one) and the low layer's mass. The sections are labelled by bearing
    // (above), so a rank is the same stretch of front at every emission. (The heat-weighted centre was tried: on a long,
    // curved front it lies inside the burnt area, and the low layer rose from burnt ground as one round puff.)
    auto parcelStart = [&](const wx::Fire &f, const SmokeEmit &em, int si, int S) {
        return em.c[secOf(em, si, S)] + em.wDir * (120.0 + 0.4 * wx::fireFlameDepthM(f));
    };
    auto keyOf = [](uint64_t fid, int S, int si, int64_t tEi) {
        return fwMix(fid ^ fwMix(((uint64_t)S << 56) ^ ((uint64_t)(si + 1) << 48) ^ (uint64_t)(tEi & 0xFFFFFFFFFFFFull)));
    };

    // Phase 1: each fire's knots (which parcels exist now), creating the cache entries they need.
    struct Knot
    {
        SmokeTraj *tr = nullptr;
        double age = 0.0, fade = 0.0;   // fade: merging into its neighbours (0..1)
    };
    struct SrcPlan
    {
        int si = 0;
        std::vector<Knot> k;   // by age, youngest first
    };
    struct FirePlan
    {
        bool on = false;
        int S = 1;
        double tauMax = 0.0, aHead = 0.0;
        SmokeEmit cur;
        std::vector<SrcPlan> src;
        std::vector<Knot> pall;
        bool lowLayer = false;
    };
    std::vector<FirePlan> plans(firesNow.size());
    std::vector<SmokeEmit *> emitJobs;
    std::vector<const wx::Fire *> emitFire;
    std::vector<double> emitT;
    std::vector<int> emitS;
    std::vector<SmokeTraj *> trajJobs;
    auto getTraj = [&](const wx::Fire &f, int S, int si, double tE) -> SmokeTraj * {
        const int64_t tEi = (int64_t)std::llround(tE / 60.0);
        const uint64_t ek = keyOf(f.id, S, -1, tEi);
        auto ei = smokeEmits.try_emplace(ek);
        SmokeEmit &em = ei.first->second;
        em.frame = sFrame;
        if (ei.second)
        {
            emitJobs.push_back(&em);
            emitFire.push_back(&f);
            emitT.push_back(tE);
            emitS.push_back(S);
        }
        auto ti = smokeTrajs.try_emplace(keyOf(f.id, S, si, tEi));
        SmokeTraj &tr = ti.first->second;
        tr.frame = sFrame;
        tr.f = &f;
        if (ti.second)
        {
            tr.em = &em;
            tr.si = si;
            tr.tE = tE;
            tr.w0 = wx::fireUpdraftMps(f);
        }
        return &tr;
    };
    for (size_t fi = 0; fi < firesNow.size(); ++fi)
    {
        FireNow &fn = firesNow[fi];
        FirePlan &pl = plans[fi];
        const wx::Fire &f = fn.f;
        const wx::FireState &s = fn.s;
        fn.gauss = 0;
        if (s.ageS <= 0.0) continue;
        const double sz = (double)f.size;
        if (!((2.5 + 5.5 * sz) * (0.6 + 0.4 * f.fuel) * wildfireSmoke > 0.02) || fn.rangeKm >= 2500.0) continue;
        if (wildfireDebug & 4) continue;
        pl.on = true;
        pl.S = fn.rangeKm < 150.0 ? 5 : fn.rangeKm < 500.0 ? 3 : fn.rangeKm < 1200.0 ? 2 : 1;
        // (fixed per fire: a length that followed the activity stretched every knot of the streak as the day went on)
        pl.tauMax = std::clamp((3.0 + 9.0 * sz) * 3600.0 * 0.8, 2.0 * 3600.0, 14.0 * 3600.0);
        sources(f, t, pl.S, pl.cur);
        pl.lowLayer = fn.rangeKm < 800.0 && pl.cur.H > 1200.0;
        pl.aHead = 0.12 * pl.cur.H / wx::fireUpdraftMps(f);   // (the smoke starts above the flames: the hot gas is clear)
        const double ageCap = std::min(pl.tauMax, s.ageS);
        for (int si = 0; si < pl.S + (pl.lowLayer ? 1 : 0); ++si)
        {
            SrcPlan sp;
            sp.si = si < pl.S ? si : 5;
            const bool isMain = sp.si == pl.S / 2 && fn.rangeKm < 150.0;   // (a fixed rank: see parcelStart)
            const double d = fn.rangeKm < 150.0 ? (isMain ? 60.0 : 120.0) : fn.rangeKm < 500.0 ? 120.0 : fn.rangeKm < 1200.0 ? 240.0 : 480.0;
            const double mK = isMain ? 2.0 : 1.0;
            for (int l = 0; l < 16; ++l)
            {
                const double D = d * std::ldexp(1.0, l);
                const double bA = mK * d * (std::ldexp(1.0, l) - 1.0), bB = mK * d * (std::ldexp(1.0, l + 1) - 1.0);
                if (bA >= ageCap) break;
                const int64_t kHi = (int64_t)std::floor((t - bA) / D), kLo = (int64_t)std::floor((t - bB) / D) + 1;
                for (int64_t kk = kHi; kk >= kLo; --kk)
                {
                    const double tE = (double)kk * D, age = t - tE;
                    if (age < bA || age >= bB || age > ageCap || age <= pl.aHead + 1.0) continue;
                    Knot kn;
                    kn.age = age;
                    if ((kk & 1) != 0) kn.fade = glm::smoothstep(0.65, 1.0, (age - bA) / (bB - bA));
                    kn.tr = getTraj(f, pl.S, sp.si, tE);
                    sp.k.push_back(kn);
                }
            }
            std::sort(sp.k.begin(), sp.k.end(), [](const Knot &a, const Knot &b) { return a.age < b.age; });
            pl.src.push_back(std::move(sp));
        }
        // the pall's parcels: a 4-h grid over [tauMax, tauMax + 36 h]
        {
            const double D = 4.0 * 3600.0;
            const int64_t kHi = (int64_t)std::floor((t - pl.tauMax) / D), kLo = (int64_t)std::floor((t - pl.tauMax - 36.0 * 3600.0) / D) + 1;
            for (int64_t kk = kHi; kk >= kLo; --kk)
            {
                const double tE = (double)kk * D, age = t - tE;
                if (age > s.ageS || age < pl.tauMax) continue;
                Knot kn;
                kn.age = age;
                kn.fade = std::pow(std::sin(kPiF * (age - pl.tauMax) / (36.0 * 3600.0)), 2.0);   // (its weight in the pall)
                kn.tr = getTraj(f, pl.S, 6, tE);
                pl.pall.push_back(kn);
            }
        }
    }
    // Phase 2: the new emissions' sections (parallel), then the trajectories extended to their ages now (parallel).
    auto par = [&](size_t n, const std::function<void(size_t)> &fn) {
        if (stormCatalog && n >= 4)
            stormCatalog->parallelFor(n, fn);
        else
            for (size_t i = 0; i < n; ++i) fn(i);
    };
    par(emitJobs.size(), [&](size_t i) { sources(*emitFire[i], emitT[i], emitS[i], *emitJobs[i]); });
    for (size_t fi = 0; fi < firesNow.size(); ++fi)
    {
        auto need = [&](Knot &kn) {
            SmokeTraj &tr = *kn.tr;
            if (tr.a.empty())
            {
                tr.Hb = parcelHb(*tr.em, tr.si, plans[fi].S);
                tr.p.push_back(parcelStart(*tr.f, *tr.em, tr.si, plans[fi].S));
                tr.a.push_back(0.0);
            }
            tr.need = std::max(tr.need, kn.age);
            if (tr.Hb > 0.0 && tr.a.back() < kn.age && (trajJobs.empty() || trajJobs.back() != &tr)) trajJobs.push_back(&tr);
        };
        for (SrcPlan &sp : plans[fi].src)
            for (Knot &kn : sp.k) need(kn);
        for (Knot &kn : plans[fi].pall) need(kn);
    }
    std::sort(trajJobs.begin(), trajJobs.end());
    trajJobs.erase(std::unique(trajJobs.begin(), trajJobs.end()), trajJobs.end());
    std::atomic<uint32_t> steps{0};
    par(trajJobs.size(), [&](size_t i) {
        SmokeTraj &tr = *trajJobs[i];
        uint32_t n = 0;
        while (tr.a.back() < tr.need)
        {
            const double a = tr.a.back(), h = wx::fireSmokeStepS(a);
            tr.p.push_back(wx::fireSmokeAdvect(*tr.f, tr.p.back(), a, h, tr.tE, std::max(tr.Hb, 30.0), tr.w0));
            tr.a.push_back(a + h);
            ++n;
        }
        steps += n;
    });
    smokeTrajSteps = steps.load();
    auto trajAt = [](const SmokeTraj &tr, double age) {
        if (tr.a.size() < 2) return tr.p[0];
        auto it = std::upper_bound(tr.a.begin(), tr.a.end(), age);
        const size_t j = (size_t)std::clamp<ptrdiff_t>(it - tr.a.begin(), 1, (ptrdiff_t)tr.a.size() - 1);
        const double u = std::clamp((age - tr.a[j - 1]) / std::max(tr.a[j] - tr.a[j - 1], 1e-6), 0.0, 1.0);
        return glm::mix(tr.p[j - 1], tr.p[j], u);
    };
    // the cache: entries not used for ~10 s of frames go
    if ((sFrame & 255u) == 0u)
    {
        for (auto it = smokeTrajs.begin(); it != smokeTrajs.end();)
            it = (sFrame - it->second.frame > 600u) ? smokeTrajs.erase(it) : std::next(it);
        for (auto it = smokeEmits.begin(); it != smokeEmits.end();)
            it = (sFrame - it->second.frame > 600u) ? smokeEmits.erase(it) : std::next(it);
    }

    // Phase 3: the Gaussians. The smoke's colour (2026-10-26, "it appears so beige"): grey — fresh smoke a little darker
    // (black carbon), aged paler and a touch cooler; the sky's light on it BLUE (it was a warm grey (0.80, 0.79, 0.76)); the
    // tint setting leans it brown or blue-grey. cloud_march.comp gives thin smoke the blue of its own scattering (Angstrom).
    const double tintK = (double)std::clamp(wildfireSmokeTint, -1.0f, 1.0f);
    const glm::dvec3 tintMul(1.0 + 0.10 * tintK, 1.0 + 0.01 * tintK, 1.0 - 0.14 * tintK);
    const glm::dvec3 kSkyBlue(0.66, 0.82, 1.08);
    const double bright = std::max((double)wildfireSmokeBright, 0.0);
    // the smoke layer (SatelliteSimSmokeLayer.cpp): the palls and the aged trail go to it
    const bool layerOn = wildfireSmokeLayer > 0.0f;
    // (the trail's age at which half its mass has gone to the layer: 1 h; the hand-over runs 0.5-1.5 h)
    constexpr double kSmokeLayerHandS = 3600.0;
    // The layer's optical depth per unit of the streaks' cross-section: x 3. Aged smoke extinguishes more per unit of
    // what was emitted: secondary organic aerosol adds ~1.5-2x the primary mass within hours and the grown particles'
    // mass extinction efficiency rises from ~3 to ~4.5 m^2/g (fresh -> aged smoke, field campaigns); at x 1 the haze of
    // the report's fire was a column of ~0.15 at most, invisible but for a faint brown smear (the user's "visible haze").
    constexpr double kSmokeLayerOpticalK = 3.0;
    // Segments still to emit (each takes at least one Gaussian; the trail pieces share what is left of the cap).
    int64_t segLeft = 0;
    for (const FirePlan &pl : plans)
        if (pl.on)
        {
            for (const SrcPlan &sp : pl.src) segLeft += (int64_t)sp.k.size() + 1;
            segLeft += 1;
        }
    // Two passes over the streaks (2026-10-27, issue 20261027_212509 "Smoke trails": from 43 km over a dry-season Thailand,
    // "ultra stretched particles"). Pass 0 only measures every segment (its length on screen, whether it is in view, the
    // pieces it wants); the pieces are then shared out over what is ON SCREEN, the longest-on-screen first; pass 1 emits.
    // The old share (cap - n - every segment left) went to 0 as soon as the fires in reach had more segments than the cap
    // (~30 fires round Thailand in January): every segment of every fire was then ONE Gaussian of sigma 0.5 x its length,
    // hundreds of km long down the trail, and segments off screen took the budget.
    struct SegPlan
    {
        bool vis = false, alive = false;
        int want = 1, m = 1;
    };
    std::vector<SegPlan> segPlans;
    uint32_t pallsPlanned = 0;
    smokeSegsLast = smokePiecesLast = smokeSinglesLast = smokeOffViewLast = smokeLostLast = 0;
    for (int pass = 0; pass < 2; ++pass)
    {
        size_t segCounter = 0;
        if (pass == 1)
        {
            // What the smoke asks of the list (the launches leave it next frame: weatherDustWant): every segment in view
            // with the pieces it wants, a quarter of those off screen, the palls, the smoke at the flames
            int64_t want = (int64_t)pallsPlanned + nearReserve, off = 0;
            for (const SegPlan &q : segPlans)
                if (q.alive) (q.vis ? want += q.want : ++off);
            smokeDemandLast = (uint32_t)std::min<int64_t>(want + off / 4, 576);
        }
        if (pass == 1 && wildfireSmokeAlloc != 0)
        {
            // The budget: what is left of the cap less one Gaussian for each pall.
            int64_t B = (int64_t)cap - (int64_t)n - (int64_t)pallsPlanned;
            int64_t O = 0;
            for (const SegPlan &q : segPlans)
                if (q.alive && !q.vis) ++O;
            // Every segment in view first (one Gaussian each, nearest fires first: the order they are emitted in)...
            int64_t left = B;
            for (SegPlan &q : segPlans)
            {
                q.m = 0;
                if (q.alive && q.vis && left > 0) { q.m = 1; --left; }
            }
            // ... then those off screen (their smoke still shades the ground in view: smokeSunTransmit), at most a quarter
            // of what is left, so the pieces keep the rest ...
            int64_t offQ = std::min<int64_t>(O, left / 4);
            for (SegPlan &q : segPlans)
                if (q.alive && !q.vis && offQ > 0) { q.m = 1; --offQ; --left; }
            // ... then the pieces: the largest per-segment count M whose extra pieces fit (a water fill: a segment short on
            // screen keeps what it wants, the longest are cut to M).
            auto extraAt = [&](int M) {
                int64_t e = 0;
                for (const SegPlan &q : segPlans)
                    if (q.m == 1 && q.vis) e += std::min(q.want, M) - 1;
                return e;
            };
            int M = 1;
            for (int c = 2; c <= kSmokeMaxPieces; ++c)
                if (extraAt(c) <= left) M = c; else break;
            for (SegPlan &q : segPlans)
                if (q.m == 1 && q.vis) q.m = std::min(q.want, M);
        }
        for (size_t fi = 0; fi < firesNow.size(); ++fi)
        {
            FireNow &fn = firesNow[fi];
            FirePlan &pl = plans[fi];
            if (!pl.on) continue;
            const wx::Fire &f = fn.f;
            const wx::FireState &s = fn.s;
            const glm::dvec3 G = llDir(f.latDeg, f.lonDeg);
            const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G) + glm::dvec3(1e-12, 0, 0));
            const glm::dvec3 nE = glm::cross(G, eE);
            const double ground = fn.groundM;
            auto dirAt = [&](double x, double y) { return glm::normalize(G + (eE * x + nE * y) / kReF); };
            auto at = [&](double x, double y, double z) { return dirAt(x, y) * (kReF + ground + z); };
            const double sz = (double)f.size;
            const double w0 = wx::fireUpdraftMps(f);
            int emitted = 0;
            glm::dvec2 lastXY = pl.cur.c[secOf(pl.cur, pl.S / 2, pl.S)];
            double lastZ = pl.cur.H;
            for (SrcPlan &sp : pl.src)
            {
                const bool low = sp.si == 5;
                // A knot: its place, its widths and the smoke rate it carries (cross-section a second).
                struct KP
                {
                    glm::dvec3 q{0.0};
                    double sb = 0.0, sz = 0.0, thin = 0.0, rate = 0.0, age = 0.0;
                    // (the curtain model, 2026-10-28) horizontal spread: iso round + sec along the section's axis ax;
                    // its vertical thickness sv
                    double iso = 0.0, sec = 0.0, sv = 0.0;
                    glm::dvec2 ax{1.0, 0.0};
                    // (2026-10-29) the section as 4 sub-pieces along the front: offsets from the section's centre, heat
                    // shares and 2x2 covariances (m, m^2, x spread); hasSub false = one piece at the centre (the low layer)
                    glm::dvec2 so[4]{};
                    double sw[4]{};
                    glm::dvec3 sc[4]{};
                    bool hasSub = false;
                };
                auto knotOf = [&](const SmokeEmit &em, int si, double age, const glm::dvec2 &xy, double Hb) {
                    KP k;
                    const double z = wx::fireSmokeRiseM(age, Hb, w0);
                    k.q = glm::dvec3(xy, z);
                    const int sc = secOf(em, si, pl.S);
                    const double sB0 = std::max(120.0, 1.2 * em.ext[sc] / std::sqrt((double)em.nS)) + 100.0 * sz;
                    const double ap = std::pow(age, 0.85);
                    k.sb = spread * (sB0 + 0.25 * z + 1.1 * ap);
                    k.sz = std::min(k.sb, spread * (120.0 + 0.22 * Hb + 0.12 * ap));
                    k.thin = std::min(k.sb, spread * (200.0 + 0.15 * z + 0.6 * ap));
                    k.iso = spread * (150.0 + 100.0 * sz + 0.25 * z + 1.1 * ap);
                    // the section's own extent: the curtain is the section's length (a uniform stretch L ~ 3.5 x its
                    // rms: sigma 0.5 L so neighbouring sections join); the low layer leaves from one place
                    k.sec = (low || (wildfireDebug & 64)) ? 0.0 : spread * 1.7 * em.extL[sc];
                    k.ax = em.ax[sc];
                    if (!low && !(wildfireDebug & 64))
                    {
                        k.hasSub = true;
                        for (int g = 0; g < 4; ++g)
                        {
                            k.so[g] = (double)spread * em.subOff[sc][g];
                            k.sw[g] = em.subW[sc][g];
                            k.sc[g] = (double)spread * spread * em.subC[sc][g];
                        }
                    }
                    k.sv = std::min(k.iso, spread * (120.0 + 0.22 * Hb + 0.12 * ap));
                    const double wq = shareOf(em, si, pl.S);
                    const double massK = low ? 0.2 * wq : (si == pl.S / 2 && pl.lowLayer ? 0.8 * wq : wq);
                    k.rate = massK * em.Q * wildfireSmoke * std::max(em.act, 0.05);
                    k.age = age;
                    return k;
                };
                std::vector<KP> ks;
                ks.reserve(sp.k.size() + 1);
                {   // the head: emitted aHead ago from the sources as they are now (only the head segment rides on the wind now)
                    const int si = sp.si;
                    const double Hb = parcelHb(pl.cur, si, pl.S);
                    glm::dvec2 xy = parcelStart(f, pl.cur, si, pl.S);
                    double a = 0.0;
                    while (a < pl.aHead)
                    {
                        const double h = std::min(wx::fireSmokeStepS(a), pl.aHead - a);
                        xy = wx::fireSmokeAdvect(f, xy, a, h, t - pl.aHead, Hb, w0);
                        a += h;
                    }
                    ks.push_back(knotOf(pl.cur, si, pl.aHead, xy, Hb));
                }
                for (const Knot &kn : sp.k)
                {
                    if (kn.tr->Hb <= 0.0) continue;
                    ks.push_back(knotOf(*kn.tr->em, kn.tr->si, kn.age, trajAt(*kn.tr, kn.age), kn.tr->Hb));
                }
                // the merging parcels move toward their neighbours' mean as their band ends (no pop when they go)
                {
                    std::vector<KP> raw = ks;
                    size_t j = 1;
                    for (const Knot &kn : sp.k)
                    {
                        if (kn.tr->Hb <= 0.0) continue;
                        if (kn.fade > 0.0 && j + 1 < raw.size())
                        {
                            const KP &a = raw[j - 1], &b = raw[j + 1];
                            KP &k = ks[j];
                            const double u = kn.fade;
                            k.q = glm::mix(k.q, 0.5 * (a.q + b.q), u);
                            k.sb = glm::mix(k.sb, 0.5 * (a.sb + b.sb), u);
                            k.sz = glm::mix(k.sz, 0.5 * (a.sz + b.sz), u);
                            k.thin = glm::mix(k.thin, 0.5 * (a.thin + b.thin), u);
                            k.iso = glm::mix(k.iso, 0.5 * (a.iso + b.iso), u);
                            k.sec = glm::mix(k.sec, 0.5 * (a.sec + b.sec), u);
                            k.sv = glm::mix(k.sv, 0.5 * (a.sv + b.sv), u);
                            if (k.hasSub && a.hasSub && b.hasSub)
                                for (int g = 0; g < 4; ++g)
                                {
                                    k.so[g] = glm::mix(k.so[g], 0.5 * (a.so[g] + b.so[g]), u);
                                    k.sw[g] = glm::mix(k.sw[g], 0.5 * (a.sw[g] + b.sw[g]), u);
                                    k.sc[g] = glm::mix(k.sc[g], 0.5 * (a.sc[g] + b.sc[g]), u);
                                }
                        }
                        ++j;
                    }
                }
                // (2026-10-29) The front section across the curtain as GROUPS of its 4 sub-pieces: level 0 = the whole section
                // (one group), 1 = two halves, 2 = the four quarters. A section of a long curved front is a chain along it,
                // never one straight Gaussian whose tails run past the front's ends (issue 20261029_084627: from 79 km a
                // 22-day fire's front was five straight 50-60 km bars, a white arc with tangent tails). The level follows
                // how long the section is against the smoke's own spread and on screen; cross-faded, the mass shared.
                struct SubSet
                {
                    glm::dvec2 so[4]{};
                    double sw[4]{};
                    glm::dvec3 sc[4]{};
                };
                auto subAt = [](const KP &A, const KP &B, double u) {
                    SubSet r;
                    for (int g = 0; g < 4; ++g)
                    {
                        r.so[g] = glm::mix(A.so[g], B.so[g], u);
                        r.sw[g] = glm::mix(A.sw[g], B.sw[g], u);
                        r.sc[g] = glm::mix(A.sc[g], B.sc[g], u);
                    }
                    return r;
                };
                // the merged moments of sub-pieces [g0, g1): weight, centre offset, covariance
                auto subGroup = [](const SubSet &ss, int g0, int g1, double &w, glm::dvec2 &off, glm::dvec3 &cv) {
                    w = 0.0;
                    off = glm::dvec2(0.0);
                    for (int g = g0; g < g1; ++g) { w += ss.sw[g]; off += ss.sw[g] * ss.so[g]; }
                    if (w <= 1e-12) { cv = glm::dvec3(0.0); return; }
                    off /= w;
                    cv = glm::dvec3(0.0);
                    for (int g = g0; g < g1; ++g)
                    {
                        const glm::dvec2 d = ss.so[g] - off;
                        cv += ss.sw[g] * (ss.sc[g] + glm::dvec3(d.x * d.x, d.x * d.y, d.y * d.y));
                    }
                    cv /= w;
                };
                // the group level (continuous, 0..2) of a segment: the section's length (1.7 x its rms along, as a
                // section's Gaussian was) over 3 x the smoke's round spread (each group's own spread joins them up to there), and over
                // 12 px on screen
                auto groupLevel = [&](const KP &A, const KP &B, double rngC) {
                    if (!A.hasSub || !B.hasSub) return 0.0;
                    const SubSet ss = subAt(A, B, 0.5);
                    double w;
                    glm::dvec2 off;
                    glm::dvec3 cv;
                    subGroup(ss, 0, 4, w, off, cv);
                    const double tr = 0.5 * (cv.x + cv.z), dt = std::sqrt(std::max(0.25 * (cv.x - cv.z) * (cv.x - cv.z) + cv.y * cv.y, 0.0));
                    const double secL = 1.7 * std::sqrt(std::max(tr + dt, 0.0));
                    const double iso = std::max(0.5 * (A.iso + B.iso), 1.0);
                    const double r = std::min(secL / (3.0 * iso), secL / (std::max(rngC, 1.0) * pixFull) / 12.0);
                    return r > 1.0 ? std::min(std::log2(r), 2.0) : 0.0;
                };
                auto groupCount = [](double gl) {
                    const int l = (int)std::floor(gl);
                    const double fr = gl - l;
                    return (fr > 0.02 && l < 2) ? (1 << l) + (1 << (l + 1)) : (1 << l);
                };
                for (size_t k = 0; k + 1 < ks.size(); ++k)
                {
                    const KP &A = ks[k], &B = ks[k + 1];
                    const glm::dvec3 P0 = at(A.q.x, A.q.y, A.q.z), P1 = at(B.q.x, B.q.y, B.q.z);
                    const double tm = 0.5 * (A.age + B.age);
                    const glm::dvec3 seg = P1 - P0;
                    const double len = std::max(glm::length(seg), 1.0);
                    const glm::dvec3 a = seg / len;
                    glm::dvec3 b = glm::cross(a, glm::normalize(P0));
                    b = glm::length(b) > 1e-6 ? glm::normalize(b) : eE;
                    const glm::dvec3 c = glm::cross(a, b);
                    const double sb = 0.5 * (A.sb + B.sb), szv = 0.5 * (A.sz + B.sz);
                    // c is near vertical for a flat stretch (its thickness) and near horizontal along the wind for the
                    // rising column: a curtain along the front, thin in the wind's direction.
                    const double cUp = std::fabs(glm::dot(c, glm::normalize(P0)));
                    const double sC = glm::mix(0.5 * (A.thin + B.thin), szv, cUp);
                    const double endK = 1.0 - glm::smoothstep(0.8 * pl.tauMax, pl.tauMax, B.age);
                    const double SigmaAll = 0.5 * (A.rate + B.rate) * (B.age - A.age) * std::exp(-tm / (2.0 * 86400.0)) * endK;
                    const glm::dvec3 Cc = 0.5 * (P0 + P1);
                    // THE LAYER takes the trail as it ages (2026-11-17, issue_20261117_195951: "more broad diffusion in a
                    // layer"): a segment's mass moves from its Gaussians to the smoke layer over kSmokeLayerHandH x
                    // (0.5 .. 1.5) of age (the fresh column stays particles), spread there by its age (~25 km x sqrt(h),
                    // at most the layer's spread): the trail diffuses into the regional haze instead of riding as a chain
                    // of puffs for 2-14 h.
                    const double kL = layerOn ? glm::smoothstep(0.5 * kSmokeLayerHandS, 1.5 * kSmokeLayerHandS, tm) : 0.0;
                    const double Sigma = SigmaAll * (1.0 - kL);
                    if (pass == 1 && kL > 0.0 && SigmaAll * kL > 1.0 && !(wildfireDebug & 32))
                    {
                        const double Ls = std::min(25e3 * std::sqrt(tm / 3600.0), 1e3 * std::max((double)wildfireSmokeLayerSpreadKm, 0.0));
                        const glm::dvec3 upC = glm::normalize(Cc);
                        glm::dvec3 ah = a - upC * glm::dot(a, upC);
                        ah = glm::length(ah) > 1e-6 ? glm::normalize(ah) : eE;
                        SmokePall P;
                        P.c = upC;
                        P.a = ah;
                        P.b = glm::cross(upC, ah);
                        P.sA = std::sqrt(len * len / 12.0 + sb * sb + Ls * Ls);
                        P.sB = std::sqrt(sb * sb + Ls * Ls);
                        P.Sigma = SigmaAll * kL * kSmokeLayerOpticalK * (double)wildfireSmokeLayer * fn.reachK;
                        P.zM = glm::length(Cc) - kReF;
                        P.sZ = std::max(szv, 300.0);
                        smokePalls.push_back(P);
                    }
                    const size_t segId = segCounter++;
                    if (pass == 0)
                    {
                        // its pieces wanted: spaced at most ~2.2 x its width and never closer than 6 px on screen
                        SegPlan q;
                        q.alive = Sigma >= 1.0;
                        const double wSeg = std::max(std::max(sb, sC), 1.0);
                        const glm::dvec3 relC = Cc - eye;
                        const double rng = std::max(glm::length(relC), 1.0);
                        q.vis = inView(toEnu(relC), rng, 0.5 * len + 4.0 * wSeg);
                        const double lenPx = len / (rng * pixFull);
                        q.want = k > 0 ? std::max(1, (int)std::ceil(std::min(len / (2.2 * wSeg), lenPx / 6.0))) : 1;
                        if (wildfireSmokeCurtain != 0)
                        {
                            // nested node levels (below): a level s with a fade to s+1 takes 2^(s+1)+1 nodes, each a
                            // chain of the section's groups
                            int nodes = 1;
                            if (k > 0)
                            {
                                const double wC = std::max(0.5 * (A.iso + B.iso), 1.0);
                                const double wantF = std::clamp(std::min(len / (2.2 * wC), lenPx / 6.0), 1.0, 32.0);
                                const double L = std::log2(wantF);
                                const int sL = (int)std::floor(L);
                                nodes = (L - sL > 0.02) ? (1 << (sL + 1)) + 1 : (sL > 0 ? (1 << sL) + 1 : 1);
                            }
                            // (the groups SHARE the segment's pieces with the nodes: a section split across the front takes
                            // fewer nodes along the trail. Wanted as nodes x groups the plan filled the budget: +25%
                            // Gaussians and ~3 ms over a big fire from 26 km)
                            q.want = std::max(nodes, groupCount(groupLevel(A, B, rng)));
                        }
                        segPlans.push_back(q);
                        continue;
                    }
                    if (smokeSegDbg.size() < 256)
                        smokeSegDbg.push_back({(float)(fi * 10 + sp.si), (float)A.age, (float)B.age, (float)len, (float)sb, (float)sC,
                                               (float)Sigma, (float)(Sigma / (2.0 * kPiF * sb * sC)), (float)B.q.z});
                    const double age01 = glm::smoothstep(0.0, 3.0 * 3600.0, tm);
                    const glm::dvec3 tint = tintMul * glm::mix(glm::dvec3(0.62, 0.62, 0.62), glm::dvec3(0.75, 0.76, 0.78), age01);
                    const double alb = glm::mix(0.45, 0.6, age01);
                    glm::dvec3 sunC;
                    double amb;
                    sunLightAt(Cc, sunC, amb);
                    const glm::dvec3 sunL = bright * 4.0 * kPiF * alb * tint * sunC;
                    const glm::dvec3 skyL = bright * 4.0 * kPiF * alb * tint * (0.18 * amb) * skyTintAt;
                    // Pieces (2026-10-27, issue 20261027_000414 "Smoke trail geometry": from 165 km the trail was a chain of
                    // huge stretched ovals whose ends swung as the knots moved). The knots stand on a nested time grid whose
                    // spacing doubles down the trail, so a segment was 15-30x as long as the smoke is wide at every age: ONE
                    // Gaussian of sigma 0.5 x its length, straight, kinked at each knot. A segment is now cut into m round-ish
                    // pieces along a Catmull-Rom curve through its neighbours' knots (the trail bends smoothly), spaced at
                    // most ~2.2 x its width and never closer than 6 px on screen; each carries its share of the mass.
                    // Since the two passes (above) the count is the plan's; clouds_v2.wildfire_smoke_alloc 0 = the old share.
                    int m = 1;
                    static const bool kPiecesOff = [] { const char *e = std::getenv("SATLIGHTSIM_SMOKE_PIECES"); return e && e[0] == '0'; }();
                    if (k > 0 && segLeft > 0 && !kPiecesOff)
                    {
                        const double wSeg = std::max(std::max(sb, sC), 1.0);
                        const double rng = std::max(glm::length(Cc - eye), 1.0);
                        const double lenPx = len / (rng * pixFull);
                        const int mWant = (int)std::ceil(std::min(len / (2.2 * wSeg), lenPx / 6.0));
                        const int fair = (int)std::max<int64_t>(0, (int64_t)(cap - n) - (int64_t)segLeft);
                        m = std::clamp(mWant, 1, std::min(12, 1 + fair));
                    }
                    --segLeft;
                    if (wildfireSmokeAlloc != 0)
                    {
                        const SegPlan &q = segPlans[segId];
                        m = kPiecesOff ? std::min(q.m, 1) : q.m;
                        if (!q.alive) {}
                        else if (m == 0) (q.vis ? ++smokeLostLast : ++smokeOffViewLast);
                        else if (m == 1) ++smokeSinglesLast;
                        else smokePiecesLast += (uint32_t)m;
                        if (q.alive) ++smokeSegsLast;
                    }
                    if (wildfireSmokeCurtain != 0 && m >= 1)
                    {
                        // THE CURTAIN (2026-10-28, issue 20261028_192133 "Smoke effects still spawn oversized oval
                        // particles": "odd stretching when initialised and when changing direction"). Each Gaussian's
                        // covariance is the smoke's own spread: its share of the trail's length along the trail's tangent +
                        // the section's extent along the section's axis (a curtain along the front: a flank's section lies
                        // ALONG the wind, not across it) + the round spread + the thickness. It was a frame built on the
                        // segment (width always across it): every turn of the trail swung the km-wide ovals with it, and the
                        // head was a short, dense ellipse (the young column seen from above: a bright round dot leading
                        // every streak).
                        // The segment's Gaussians stand on NESTED NODES in u (fixed emission times between its two knots,
                        // which age together: u does not slide): level s = the nodes j / 2^s (0 = the midpoint alone),
                        // the next level's nodes fading in with the mass shared out, so a count that changes with the
                        // segment's length is a cross-fade, not a jump (the pieces were len / m apart, re-cut at every m).
                        const KP &Am = ks[k > 0 ? k - 1 : 0], &Bp = (k + 2 < ks.size()) ? ks[k + 2] : B;
                        auto crq = [&](double u) {
                            if (k == 0) return glm::mix(A.q, B.q, u);
                            const double u2 = u * u, u3 = u2 * u;
                            return 0.5 * ((2.0 * A.q) + (-Am.q + B.q) * u + (2.0 * Am.q - 5.0 * A.q + 4.0 * B.q - Bp.q) * u2 +
                                          (-Am.q + 3.0 * A.q - 3.0 * B.q + Bp.q) * u3);
                        };
                        int sLev = 0;
                        double frL = 0.0;
                        // the section's groups first (they fit the budget), then the nodes along the trail with what is left
                        double gLev = groupLevel(A, B, std::max(glm::length(Cc - eye), 1.0));
                        if (groupCount(gLev) > m) gLev = m >= 4 ? 2.0 : (m >= 2 ? 1.0 : 0.0);
                        const int gCnt = groupCount(gLev);
                        const int mNodes = std::max(1, m / gCnt);
                        if (k > 0)
                        {
                            const double wC = std::max(0.5 * (A.iso + B.iso), 1.0);
                            const double rngC = std::max(glm::length(Cc - eye), 1.0);
                            const double wantF = std::clamp(std::min(len / (2.2 * wC), len / (rngC * pixFull) / 6.0), 1.0, 32.0);
                            const double L = std::log2(wantF);
                            sLev = (int)std::floor(L);
                            frL = L - sLev;
                            auto cnt = [](int sl, double f) { return f > 0.02 ? (1 << (sl + 1)) + 1 : (sl > 0 ? (1 << sl) + 1 : 1); };
                            if (cnt(sLev, frL) > mNodes)
                            {
                                frL = 0.0;
                                sLev = 0;
                                while (sLev < 5 && (1 << (sLev + 1)) + 1 <= mNodes) ++sLev;
                            }
                        }
                        const int sTop = frL > 0.02 ? sLev + 1 : sLev;
                        const int Nn = 1 << std::max(sTop, 1);   // nodes j / Nn, j = 0 .. Nn
                        auto nodeMass = [&](int sl, int j) -> double {   // the mass share of node j / Nn at level sl
                            if (sl == 0) return (2 * j == Nn) ? 1.0 : 0.0;
                            const int stp = Nn >> sl;
                            if (j % stp != 0) return 0.0;
                            const double w = 1.0 / (1 << sl);
                            return (j == 0 || j == Nn) ? 0.5 * w : w;
                        };
                        auto nodeAl = [&](int sl) { return sl == 0 ? 0.5 * len : 0.62 * len / (1 << sl); };
                        for (int j = 0; j <= Nn; ++j)
                        {
                            const double m0 = nodeMass(sLev, j), m1 = sTop > sLev ? nodeMass(sTop, j) : m0;
                            const double ms = (1.0 - frL) * m0 + frL * m1;
                            if (ms <= 1e-6) continue;
                            const double al = m0 > 0.0 ? (1.0 - frL) * nodeAl(sLev) + frL * nodeAl(sTop) : nodeAl(sTop);
                            const double u = (double)j / Nn;
                            const glm::dvec3 qc = crq(u);
                            const double du = 0.5 / Nn;
                            const glm::dvec3 qa = crq(std::max(u - du, 0.0)), qb = crq(std::min(u + du, 1.0));
                            const glm::dvec3 Pc = at(qc.x, qc.y, qc.z);
                            glm::dvec3 tgv = at(qb.x, qb.y, qb.z) - at(qa.x, qa.y, qa.z);
                            const double lt = glm::length(tgv);
                            const glm::dvec3 aj = lt > 1e-6 ? tgv / lt : glm::normalize(P1 - P0 + glm::dvec3(1e-9, 0, 0));
                            const glm::dvec3 upc = glm::normalize(Pc);
                            const double iso = glm::mix(A.iso, B.iso, u), sv = glm::mix(A.sv, B.sv, u);
                            const double sAl = std::max(al, 0.3 * iso);
                            const glm::dmat3 Cv0 = sAl * sAl * glm::outerProduct(aj, aj) +
                                                   iso * iso * (glm::dmat3(1.0) - glm::outerProduct(upc, upc)) +
                                                   sv * sv * glm::outerProduct(upc, upc);
                            if (!A.hasSub || !B.hasSub)
                            {
                                if (emitCov(Pc, Cv0, Sigma * ms, sunL, skyL, alb,
                                            f.id ^ (uint64_t)(k + 1 + 64 * sp.si) ^ ((uint64_t)(j + 1) << 40), cap))
                                    ++emitted;
                                continue;
                            }
                            // the section across the curtain: each group at its own place along the front (the shape
                            // carried with the parcel), its spread along the front from its covariance (2x2, interpolated
                            // between the knots as a matrix: no axis to flip or spin), 1.7 x its rms as a section's was
                            const SubSet ss = subAt(A, B, u);
                            const int gl0 = (int)std::floor(gLev);
                            const double gfr = gLev - gl0;
                            for (int lv = gl0; lv <= std::min(gl0 + 1, 2); ++lv)
                            {
                                const double lw = lv == gl0 ? (gfr > 0.02 && gl0 < 2 ? 1.0 - gfr : 1.0) : (gfr > 0.02 ? gfr : 0.0);
                                if (lw <= 1e-6) continue;
                                const int ng = 1 << lv;
                                for (int g = 0; g < ng; ++g)
                                {
                                    double wg;
                                    glm::dvec2 og;
                                    glm::dvec3 cg;
                                    subGroup(ss, g * 4 / ng, (g + 1) * 4 / ng, wg, og, cg);
                                    if (wg <= 1e-6) continue;
                                    const glm::dvec3 Pg = at(qc.x + og.x, qc.y + og.y, qc.z);
                                    const glm::dvec3 upg = glm::normalize(Pg);
                                    const glm::dmat3 Pgh = glm::dmat3(1.0) - glm::outerProduct(upg, upg);
                                    const glm::dmat3 H2 = 1.7 * 1.7 * (cg.x * glm::outerProduct(eE, eE) + cg.z * glm::outerProduct(nE, nE) +
                                                                      cg.y * (glm::outerProduct(eE, nE) + glm::outerProduct(nE, eE)));
                                    const glm::dmat3 Cv = Cv0 + Pgh * H2 * Pgh;
                                    if (emitCov(Pg, Cv, Sigma * ms * wg * lw, sunL, skyL, alb,
                                                f.id ^ (uint64_t)(k + 1 + 64 * sp.si) ^ ((uint64_t)(j + 1) << 40) ^
                                                    ((uint64_t)(lv * 4 + g + 1) << 52),
                                                cap))
                                        ++emitted;
                                }
                            }
                        }
                    }
                    else if (m == 1)
                    {
                        if (emit(Cc, a, b, c, std::max((k == 0 ? 0.3 : 0.5) * len, (k == 0 ? 0.25 : 0.6) * sC), (k == 0 ? 0.6 : 1.0) * sb, sC,
                                 Sigma, sunL, skyL, alb, f.id ^ (uint64_t)(k + 1 + 64 * sp.si), cap, -1.0))
                            ++emitted;
                    }
                    else if (m > 1)
                    {
                        const KP &Am = ks[k - 1], &Bp = (k + 2 < ks.size()) ? ks[k + 2] : B;
                        auto crq = [&](double u) {   // Catmull-Rom (uniform) through Am, A, B, Bp; u in [0, 1]
                            const double u2 = u * u, u3 = u2 * u;
                            return 0.5 * ((2.0 * A.q) + (-Am.q + B.q) * u + (2.0 * Am.q - 5.0 * A.q + 4.0 * B.q - Bp.q) * u2 +
                                          (-Am.q + 3.0 * A.q - 3.0 * B.q + Bp.q) * u3);
                        };
                        for (int j = 0; j < m; ++j)
                        {
                            const double u0 = (double)j / m, u1 = (double)(j + 1) / m, uc = 0.5 * (u0 + u1);
                            const glm::dvec3 qc = crq(uc), qa = crq(u0), qb = crq(u1);
                            const glm::dvec3 Pc = at(qc.x, qc.y, qc.z);
                            glm::dvec3 tg = at(qb.x, qb.y, qb.z) - at(qa.x, qa.y, qa.z);
                            const double lp = std::max(glm::length(tg), 1.0);
                            const glm::dvec3 aj = tg / lp;
                            glm::dvec3 bj = glm::cross(aj, glm::normalize(Pc));
                            bj = glm::length(bj) > 1e-6 ? glm::normalize(bj) : eE;
                            const glm::dvec3 cj = glm::cross(aj, bj);
                            const double sbj = glm::mix(A.sb, B.sb, uc), szj = glm::mix(A.sz, B.sz, uc);
                            const double cUpj = std::fabs(glm::dot(cj, glm::normalize(Pc)));
                            const double sCj = glm::mix(glm::mix(A.thin, B.thin, uc), szj, cUpj);
                            if (emit(Pc, aj, bj, cj, std::max(0.62 * lp, 0.6 * sCj), sbj, sCj, Sigma / m, sunL, skyL, alb,
                                     f.id ^ (uint64_t)(k + 1 + 64 * sp.si) ^ ((uint64_t)(j + 1) << 40), cap, -1.0))
                                ++emitted;
                        }
                    }
                    if (!low && sp.si == pl.S / 2)
                    {
                        lastXY = glm::dvec2(B.q);
                        lastZ = B.q.z;
                        if (fn.knots.size() < 24) fn.knots.push_back(glm::vec4((float)B.q.x, (float)B.q.y, (float)B.q.z, (float)B.age));
                    }
                }
                if (pass == 1) ++fireSmokeSources;
            }
            if (pass == 0)
            {
                if (!(wildfireSmokeLayer > 0.0f)) ++pallsPlanned;   // (the layer's palls are not in the list)
                continue;
            }
            // The pall: the smoke older than the streaks, spread wide and flat, at the mass-weighted mean of its parcels'
            // trajectories (each carried by the winds it met); MASS-CONSERVING: what the fire made (at its mean activity)
            // over its life past the streak, less ~4 days of removal; ~0.01-0.05 from above for one big fire, so a fire
            // season's palls overlap into the regional haze.
            {
                const double kRem = 4.0 * 86400.0;
                const double older = std::max(s.ageS - pl.tauMax, 0.0);
                glm::dvec2 m(0.0);
                double ws = 0.05;
                m += ws * lastXY;
                std::vector<glm::dvec2> ps;
                for (const Knot &kn : pl.pall)
                {
                    const glm::dvec2 q = trajAt(*kn.tr, kn.age);
                    ps.push_back(q);
                    m += kn.fade * q;
                    ws += kn.fade;
                }
                m /= ws;
                double rms = 0.0;
                {
                    double w2 = 0.05;
                    rms += 0.05 * glm::dot(lastXY - m, lastXY - m);
                    for (size_t i = 0; i < ps.size(); ++i)
                    {
                        rms += pl.pall[i].fade * glm::dot(ps[i] - m, ps[i] - m);
                        w2 += pl.pall[i].fade;
                    }
                    rms = std::sqrt(rms / w2);
                }
                const double sh = std::min(spread * (20e3 + 0.7 * rms + 1.1 * std::pow(pl.tauMax, 0.85)), 350e3);
                const double zP = 0.8 * pl.cur.H + 200.0;
                const double Sigma = pl.cur.Q * wildfireSmoke * 0.6 * kRem * (1.0 - std::exp(-older / kRem));
                const double sAlong = 1.4 * sh;
                const double tauTop = Sigma / (2.0 * kPiF * sAlong * sh);
                const glm::dvec3 Cp = at(m.x, m.y, zP);
                // Its thickness at least ~3 full-res pixels as seen (the column kept: Sigma is unchanged): a pall ~1 km thick
                // seen edge-on from orbit, ~1000 km off, is under a pixel thick, and the half-res composite drew its top edge
                // along the limb as a hard 2-px staircase (2026-10-27, issue 20261027_003452).
                const double sPz = std::max(0.35 * pl.cur.H + 400.0,
                                            3.0 * std::max(glm::length(Cp - eye) - 2.5 * sAlong, 0.0) * pixFull);
                const glm::dvec3 upP = glm::normalize(Cp);
                glm::dvec2 dv = lastXY - m;
                glm::dvec3 wv = eE * dv.x + nE * dv.y;
                wv = glm::length(wv) > 1.0 ? wv / glm::length(wv) : nE;
                const glm::dvec3 ap = glm::normalize(wv - upP * glm::dot(wv, upP));
                const glm::dvec3 bp = glm::cross(upP, ap);
                const glm::dvec3 tintP = tintMul * glm::dvec3(0.75, 0.76, 0.78);
                const double albP = 0.6;
                glm::dvec3 sunC;
                double amb;
                sunLightAt(Cp, sunC, amb);
                if (smokeSegDbg.size() < 256)
                    smokeSegDbg.push_back({(float)(fi * 10 + 9), (float)older, (float)ps.size(), (float)sAlong, (float)sh,
                                           (float)sPz, (float)Sigma, (float)tauTop, (float)zP});
                if (wildfireSmokeLayer > 0.0f)
                {
                    // THE LAYER (2026-11-17, issue_20261117_195951: "a greyer effect with more broad diffusion in a layer"):
                    // the pall goes to the smoke layer's map (SatelliteSimSmokeLayer.cpp, smoke_layer.comp), spread a
                    // further wildfire_smoke_layer_spread_km (its mass kept), at its mid height above sea level with its
                    // own thickness (not the pixel floor: the layer is integrated per ray in curved coordinates)
                    if (!(wildfireDebug & 32) && Sigma > 1.0)
                    {
                        const double Ls = 1e3 * std::max((double)wildfireSmokeLayerSpreadKm, 0.0);
                        SmokePall P;
                        P.c = upP;
                        P.a = ap;
                        P.b = bp;
                        P.sA = std::sqrt(sAlong * sAlong + Ls * Ls);
                        P.sB = std::sqrt(sh * sh + Ls * Ls);
                        P.Sigma = Sigma * kSmokeLayerOpticalK * (double)wildfireSmokeLayer * fn.reachK;
                        P.zM = ground + zP;
                        P.sZ = 0.35 * pl.cur.H + 400.0;
                        smokePalls.push_back(P);
                    }
                }
                else if (tauTop > 0.002 && !(wildfireDebug & 32) && emit(Cp, ap, bp, upP, sAlong, sh, sPz, Sigma,
                                          bright * 4.0 * kPiF * albP * tintP * sunC,
                                          bright * 4.0 * kPiF * albP * tintP * (0.18 * amb) * kSkyBlue, albP,
                                          f.id ^ 0xFA11ull, cap, -1.0))
                    ++emitted;
            }
            fn.gauss = emitted;
        }
    }
    // ── The smoke AT the flames (2026-10-28, issue 20261028_191813: the smoke should start dark and thick at the flames) ──
    // The streaks start ~0.1 of the injection height up (the hot gas right over the flames is clear) from a few sources,
    // each as wide as a stretch of front: close up nothing stood between the flames and that. Now columns of dark, sooty
    // puffs stand over the active front near the eye (~40 px apart on screen, at least 6 flame heights), each a few puffs
    // born just over the flames on a cycle of 10-25 s, rising at a few m/s, widening and thinning as they go, drifting
    // downwind and fading out ~10-25 flame heights up, below the streaks. In the smoke's range (lit and shadowed as smoke,
    // its own billows); a pure function of sim time.
    nearSmokeLast = 0;
    if (!(wildfireDebug & 12) && nearReserve > 0)
    {
        const uint32_t capN = std::min<uint32_t>(capAll, n + nearReserve);
        const double tintK2 = (double)std::clamp(wildfireSmokeTint, -1.0f, 1.0f);
        const glm::dvec3 tintM(1.0 + 0.10 * tintK2, 1.0 + 0.01 * tintK2, 1.0 - 0.14 * tintK2);
        const double bright2 = std::max((double)wildfireSmokeBright, 0.0);
        for (size_t fi = 0; fi < firesNow.size() && n < capN; ++fi)
        {
            const FireNow &fn = firesNow[fi];
            if (nearKmOf[fi] > 8.0) continue;
            const wx::Fire &f = fn.f;
            const wx::FireState &s = fn.s;
            const double hFl = wx::fireFlameHeightM(f, s), dFl = wx::fireFlameDepthM(f);
            if (hFl <= 0.5) continue;
            const glm::dvec3 G = llDir(f.latDeg, f.lonDeg);
            const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G) + glm::dvec3(1e-12, 0, 0));
            const glm::dvec3 nE = glm::cross(G, eE);
            const double ground = fn.groundM;
            auto at = [&](double x, double y, double z) { return glm::normalize(G + (eE * x + nE * y) / kReF) * (kReF + ground + z); };
            auto dzOf = [&](const glm::dvec2 &q) {
                double la, lo;
                wx::fireOffsetLatLon(f, q, la, lo);
                return groundAbsAt(la, lo) - (double)ground;
            };
            auto burnK = [&](const glm::dvec2 &q) {
                double la, lo;
                wx::fireOffsetLatLon(f, q, la, lo);
                return glm::smoothstep(0.08, 0.3, (double)biomeMap.burnableAt(la, lo));
            };
            const double perim = perimOf(f, s);
            const glm::dvec2 cxy(0.5 * (s.headM - s.backM) * std::sin(s.windAz), 0.5 * (s.headM - s.backM) * std::cos(s.windAz));
            const double Rm = std::max(perim, 1.0) / (2.0 * kPiF);
            const glm::dvec2 w60 = wx::windAt(G, 60.0, t);
            const glm::dvec3 w3 = eE * w60.x + nE * w60.y;
            const double fade8 = 1.0 - glm::smoothstep(5.0, 8.0, nearKmOf[fi]);
            constexpr int kFL = 16, kBaseF = 6;
            const double spPx = 55.0 * pixFull;
            const double minSp = 8.0 * hFl;
            uint32_t sgOrd[1u << kBaseF];
            double sgR[1u << kBaseF];
            for (uint32_t sg = 0; sg < (1u << kBaseF); ++sg)
            {
                const glm::dvec2 qa = wx::fireFrontAt(f, s, 2.0 * kPiF * sg / (1u << kBaseF));
                const glm::dvec2 qb = wx::fireFrontAt(f, s, 2.0 * kPiF * (sg + 1) / (1u << kBaseF));
                const glm::dvec3 Pa = at(qa.x, qa.y, 0.0), Pb = at(qb.x, qb.y, 0.0);
                sgR[sg] = std::max(std::min(glm::length(Pa - eye), glm::length(Pb - eye)) - 0.6 * glm::length(Pb - Pa) -
                                       250.0 * (0.6 + 0.8 * (double)f.size), 30.0);
                sgOrd[sg] = sg;
            }
            std::sort(sgOrd, sgOrd + (1u << kBaseF), [&](uint32_t x, uint32_t y) { return sgR[x] < sgR[y]; });
            for (uint32_t oi = 0; oi < (1u << kBaseF) && n < capN; ++oi)
            {
                const uint32_t sg = sgOrd[oi];
                if (sgR[sg] > 9000.0) break;
                const int Ks = std::clamp((int)std::ceil(std::log2(std::max(perim, 1.0) / std::max(spPx * sgR[sg], minSp))), 0, kFL);
                const uint32_t stepJ = 1u << (kFL - Ks), segN = 1u << (kFL - kBaseF);
                const uint32_t J0 = ((sg * segN + stepJ - 1u) / stepJ) * stepJ;
                for (uint32_t J = J0; J < (sg + 1u) * segN && n < capN; J += stepJ)
                {
                    int lv = 0;
                    if (J != 0)
                    {
                        int tz = 0;
                        while (((J >> tz) & 1u) == 0u) ++tz;
                        lv = kFL - tz;
                    }
                    const uint64_t h = fwMix(f.id ^ 0x5307E000ull ^ (uint64_t)J * 0x9E3779B97F4A7C15ull);
                    const double a = 2.0 * kPiF * ((double)J + (fwU(h) - 0.5) * 0.5 * (double)(1u << (kFL - lv))) / (double)(1u << kFL);
                    double dsda = 0.0;
                    glm::dvec2 nOut;
                    const glm::dvec2 qE = edgeOf(f, s, cxy, Rm, a, &dsda, &nOut);
                    const double range0 = std::max(glm::length(at(qE.x, qE.y, dzOf(qE)) - eye), 1.0);
                    if (range0 > 9000.0) continue;
                    const double kHere = std::clamp(std::log2(std::max(perim, 1.0) / std::max(spPx * range0, minSp)), 0.0, (double)kFL);
                    const int K = (int)std::floor(kHere);
                    const double fr = K >= kFL ? 0.0 : kHere - K;
                    double wa;
                    if (lv <= K) wa = 1.0 - 0.5 * fr;
                    else if (lv == K + 1) wa = 0.5 * fr;
                    else continue;
                    if (wa <= 0.01) continue;
                    const double heat = wx::fireFrontHeat(f, s, a, t) * burnK(qE) * (0.4 + 1.2 * fwU(h ^ 9));
                    if (heat < 0.15) continue;
                    const double colSp = dsda * 2.0 * kPiF / std::ldexp(1.0, K);
                    const glm::dvec2 q0 = qE - nOut * (0.5 * dFl);
                    const double dz = dzOf(q0);
                    const glm::dvec3 B0 = at(q0.x, q0.y, dz);
                    const glm::dvec3 upP = glm::normalize(B0);
                    const glm::dvec2 tg(-nOut.y, nOut.x);
                    glm::dvec3 T = eE * tg.x + nE * tg.y;
                    T = glm::normalize(T - upP * glm::dot(T, upP) + glm::dvec3(1e-9, 0, 0));
                    const glm::dvec3 Nh = glm::cross(upP, T);
                    const double vz = (1.5 + 2.5 * fwU(h ^ 3)) * std::sqrt(hFl) * (0.6 + 0.4 * std::sqrt(std::min(heat, 1.0)));
                    for (int k = 0; k < 2 && n < capN; ++k)
                    {
                        const uint64_t hk = fwMix(h ^ (0x5E00ull + (uint64_t)k * 0x632BE59BD9B4E019ull));
                        const double Ps = 10.0 + 15.0 * fwU(hk ^ 1);
                        const double tt = t + Ps * (fwU(hk ^ 2) + 0.5 * k);
                        const double cyc = std::floor(tt / Ps);
                        const double age = tt - cyc * Ps, p = age / Ps;
                        const uint64_t hc = fwMix(hk ^ (uint64_t)(int64_t)cyc);
                        const double z = 0.8 * hFl + vz * age * (1.0 - 0.3 * p);
                        const double sH = 0.45 * hFl + 0.22 * (z - 0.8 * hFl), sV = 0.35 * hFl + 0.18 * (z - 0.8 * hFl);
                        const double sA = std::max(sH, 0.3 * colSp * (0.7 + 0.3 * p));
                        const glm::dvec3 C = B0 + upP * z + T * ((fwU(hc ^ 3) - 0.5) * 0.5 * colSp) + w3 * (0.85 * age) +
                                             Nh * ((fwU(hc ^ 4) - 0.5) * dFl);
                        const glm::dvec3 rel = C - eye;
                        const double rng = std::max(glm::length(rel), 1.0);
                        if (!inView(toEnu(rel), rng, 3.0 * std::max(sA, sV) + 30.0)) continue;
                        const double fade = glm::smoothstep(0.0, 0.12, p) * (1.0 - glm::smoothstep(0.5, 1.0, p));
                        const double tau0 = 0.6 * std::sqrt(std::min(heat, 1.2)) * (0.4 + 0.6 * s.activity) * fade * wa * fade8 *
                                            (double)wildfireSmoke;
                        const double Sigma = tau0 * 2.0 * kPiF * sA * sV;
                        if (Sigma < 1.0) continue;
                        // dark, sooty (fresh black carbon); paler as it rises
                        const double alb = 0.14 + 0.12 * p;
                        const glm::dvec3 tint = tintM * glm::dvec3(0.5, 0.48, 0.46);
                        glm::dvec3 sunC;
                        double amb;
                        sunLightAt(C, sunC, amb);
                        if (emit(C, T, upP, Nh, sA, sV, sH, Sigma, bright2 * 4.0 * kPiF * alb * tint * sunC,
                                 bright2 * 4.0 * kPiF * alb * tint * (0.18 * amb) * skyTintAt, alb, hc, capN, -1.0))
                            ++nearSmokeLast;
                    }
                }
            }
        }
    }
    // (one range with the haboobs drawn just before: weatherFillHaboobs sets aerosolFirst)
    {
        const uint32_t f0 = std::min(first, aerosolFirst);
        const uint32_t cnt = n - f0;
        if (cnt > 0) smokeHdrBits = (f0 << 8u) | (cnt << 19u);
    }

    // ── The front: points (kFireBuf), the flames close up (emissive Gaussians AFTER the smoke's range: they must not
    // shadow the ground as smoke, smokeSunTransmit), and the glow (engine lights) ─────────────────────────────────────
    GpuFireball *fo = kFireMapped ? reinterpret_cast<GpuFireball *>(static_cast<char *>(kFireMapped) + 16) : nullptr;
    const uint32_t ptBudget = std::min<uint32_t>(kFirePointBudget, kFireballMax - std::min(kFireCount, kFireballMax));
    const uint32_t ptStart = kFireCount;
    const uint32_t flameCap = std::min<uint32_t>(kMaxDustClouds, n + kFlameBudget);
    flamesWantedLast = 0;
    gFlameDbg.clear();
    flameFirst = n;
    firePeakFlare = 0.0;
    fireFlareSum = 0.0;
    fireGlowSum = 0.0;
    int lightsAdded = 0;
    const double lodScale = std::max((double)fireLodScale, 1.0);
    // The display's exposure: the flames' Gaussians are capped in DISPLAYED light (they are emissive in the sky's units,
    // and the night exposure is ~5x the day's: at a physical 0.5 of a sunlit white they were white blobs at night).
    const double expo = std::max((double)skyExposure(), 1e-3);
    fireSmokeScope.end();
    fprof::Scope fireFrontScope("fire.front");
    for (FireNow &fn : firesNow)
    {
        const wx::Fire &f = fn.f;
        const wx::FireState &s = fn.s;
        if (s.activity <= 0.0 || fn.reachK <= 0.0) continue;
        const glm::dvec3 G = llDir(f.latDeg, f.lonDeg);
        const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 nE = glm::cross(G, eE);
        const double ground = fn.groundM;
        auto at = [&](double x, double y, double z) {
            const glm::dvec3 d = glm::normalize(G + (eE * x + nE * y) / kReF);
            return d * (kReF + ground + z);
        };
        // What can burn at a point of the front (the biome map's fuel less its built-up mask: lakes, towns, bare ground).
        auto burnK = [&](const glm::dvec2 &q) {
            double la, lo;
            wx::fireOffsetLatLon(f, q, la, lo);
            return glm::smoothstep(0.08, 0.3, (double)biomeMap.burnableAt(la, lo));
        };
        // The ground at a point of the fire, relative to `ground` (at()'s z).
        auto dzOf = [&](const glm::dvec2 &q) {
            double la, lo;
            wx::fireOffsetLatLon(f, q, la, lo);
            return groundAbsAt(la, lo) - (double)ground;
        };
        // The flames, and how bright their light is per metre of front (cd/m) at heat 1, by the view's elevation (from
        // the side the flame's height shows, from above the flaming zone's depth).
        const double hFl = wx::fireFlameHeightM(f, s), dFl = wx::fireFlameDepthM(f);
        const glm::dvec3 rel0 = at(0, 0, 0) - eye;
        const double r0 = std::max(glm::length(rel0), 1.0);
        const double sinV = std::clamp(glm::dot(-rel0 / r0, G), 0.0, 1.0);
        const double Ipm = kFlameLum * (hFl * std::sqrt(1.0 - sinV * sinV) + dFl * sinV) * s.activity;
        // The fire on the ground by day: against a sunlit ground the points stand out ~3.7 magnitudes less (a flame's
        // luminance is only ~5-10x a sunlit forest's).
        const double sinSun = glm::dot(G, sunE);
        const double dayFire = glm::smoothstep(-0.05, 0.12, sinSun);
        const double daySupp = 1.0 + 30.0 * dayFire;
        // The perimeter (for the points' levels) and the fire's extent (for the view test).
        double perim = 0.0;
        {
            glm::dvec2 prev = wx::fireFrontAt(f, s, 0.0);
            for (int k = 1; k <= 32; ++k)
            {
                const glm::dvec2 q = wx::fireFrontAt(f, s, 2.0 * kPiF * k / 32.0);
                perim += glm::length(q - prev);
                prev = q;
            }
        }
        // The range to the NEAREST part of the front (2026-10-27, issue 20261027_212337): the close-up flames, their share
        // of the points' light and the glow were gated on the range to the IGNITION point, and a fire burning for weeks
        // has a front ~100 km from it: 44 m over that front, 125 km from its ignition, no flame was drawn at all.
        double nearM = 1e30;
        for (int k = 0; k < 64; ++k)
        {
            const glm::dvec2 qn = wx::fireFrontAt(f, s, 2.0 * kPiF * (k + 0.5) / 64.0);
            nearM = std::min(nearM, glm::length(at(qn.x, qn.y, 0.0) - eye));
        }
        const double nearKm = std::min(nearM * 1e-3, fn.rangeKm);
        const double radiusM = 0.5 * (s.headM + s.backM) * 1.3 + 500.0;
        const glm::dvec2 cxy(0.5 * (s.headM - s.backM) * std::sin(s.windAz), 0.5 * (s.headM - s.backM) * std::cos(s.windAz));
        const double Rm = std::max(perim, 1.0) / (2.0 * kPiF);
        const double wigMaxM = 250.0 * (0.6 + 0.8 * (double)f.size);
        auto edgeAt = [&](double a, double *dsda, glm::dvec2 *nOut) { return edgeOf(f, s, cxy, Rm, a, dsda, nOut); };
        const glm::dvec3 Cf = at(cxy.x, cxy.y, 0.0);
        const glm::dvec3 relF = Cf - eye;
        const double rangeF = std::max(glm::length(relF), 1.0);
        const bool fireVisible = inView(toEnu(relF), rangeF, radiusM);
        const double lightK = (double)wildfireLight * fn.reachK;
        // (the burnt area's smouldering spots glow whatever the fire's activity now: logs, stumps, roots)
        const double Ismoulder = kFlameLum * 0.6 * (0.3 + 0.7 * (double)f.fuel);
        const double spread = std::max(f.spreadMps, 0.02);
        // (the flames' share the band carries close up: the points keep the rest)
        const double bandKeep = wildfireFlameBand != 0 && hFl > 0.5 ? 1.0 - 0.5 * (1.0 - glm::smoothstep(25.0, 40.0, nearKm)) : 1.0;

        // ── Points ──
        if (fo && fireVisible && lightK > 0.0 && !(wildfireDebug & 2))
        {
            // radians between points on screen: 3.5 px near, 2 px from afar (a front under ~100 m a pixel is a line of
            // light, not a string of beads; the light per point is in proportion: the total kept)
            const double pxs = kFirePointPx * pixFull * lodScale * (1.0 - 0.43 * glm::smoothstep(50.0e3, 300.0e3, rangeF));
            // The front's base segments (2^6 round); each subdivided as finely as its nearest point's range asks.
            constexpr int kBaseLv = 6;
            constexpr uint32_t kSeg = 1u << kBaseLv, kPerSeg = 1u << (kFireFineLevels - kBaseLv);
            glm::dvec2 segP[kSeg + 1];
            for (uint32_t sg = 0; sg <= kSeg; ++sg)
                segP[sg] = wx::fireFrontAt(f, s, 2.0 * kPiF * sg / kSeg);
            // The segments in parallel (perf4-cpu 2026-10-24: ~1.7 ms a frame close to a big fire on the main thread),
            // each into its own list, appended in segment order and cut at the budget: the same points in the same order.
            if (firePtSeg.size() < kSeg) firePtSeg.resize(kSeg);
            auto runSeg = [&](size_t sgi) {
                const uint32_t sg = (uint32_t)sgi;
                FirePtSeg &so = firePtSeg[sg];
                so.pts.clear();
                so.fl.clear();
                // (per segment: the coarse DEM's slope from the ignition point at its ends, the air along the view; the
                // GPU puts each point on the drawn ground, wildfire_ground.comp)
                const double dzA = dzOf(segP[sg]), dzB = dzOf(segP[sg + 1]);
                const glm::dvec3 A = at(segP[sg].x, segP[sg].y, 15.0 + dzA), B = at(segP[sg + 1].x, segP[sg + 1].y, 15.0 + dzB);
                const double segLen = glm::length(B - A);
                const glm::dvec3 Cm = 0.5 * (A + B);
                const glm::dvec3 relM = Cm - eye;
                const double rM = std::max(glm::length(relM), 1.0);
                // (a segment reaches inward too: the smouldering spots stand inside the burnt area)
                if (!inView(toEnu(relM), rM, 0.6 * segLen + 0.5 * radiusM)) return;
                const double rMin = std::max(rM - 0.6 * segLen - 300.0, 5.0);
                const double kMax = std::log2(std::max(perim, 1.0) / (pxs * rMin)) + 1.0;
                const int lvMax = std::clamp((int)std::ceil(kMax), 0, kFireFineLevels);
                const uint32_t step = 1u << (kFireFineLevels - lvMax);
                const double ext = atmExtinctionMag(eye, relM / rM, rM, (double)extinctionCoeff);
                for (uint32_t J = sg * kPerSeg; J < (sg + 1) * kPerSeg && so.pts.size() < ptBudget; J += step)
                {
                    const int lv = fineLevelOf(J);
                    const uint64_t h = fwMix(f.id ^ ((uint64_t)J * 0x9E3779B97F4A7C15ull));
                    // Its place on the front: its fine index jittered by a quarter of its own level's spacing.
                    const double jit = (fwU(h) - 0.5) * 0.5 * (double)(1u << (kFireFineLevels - lv));
                    const double a = 2.0 * kPiF * ((double)J + jit) / (double)(1u << kFireFineLevels);
                    double dsda = 0.0;
                    glm::dvec2 q = edgeAt(a, &dsda, nullptr);
                    const double dz = dzA + (dzB - dzA) * std::clamp(((double)J + jit) / kPerSeg - sg, 0.0, 1.0);
                    // Its level now: from the front point's range (continuous), the next level's points fading in.
                    const double range0 = std::max(glm::length(at(q.x, q.y, 15.0 + dz) - eye), 5.0);
                    const double kHere = std::clamp(std::log2(std::max(perim, 1.0) / (pxs * range0)), 0.0, (double)kFireFineLevels);
                    const int K = (int)std::floor(kHere);
                    const double fr = (K >= kFireFineLevels) ? 0.0 : kHere - K;
                    double wa;
                    if (lv <= K) wa = 1.0 - 0.5 * fr;
                    else if (lv == K + 1) wa = 0.5 * fr;
                    else continue;
                    if (wa <= 0.0) continue;
                    const double dA = 2.0 * kPiF / std::ldexp(1.0, K) * wa;   // the front angle it stands for
                    const double ds = dsda * dA;                               // ... in metres
                    const glm::dvec2 inw = glm::length(cxy - q) > 1.0 ? (cxy - q) / glm::length(cxy - q) : glm::dvec2(0.0);
                    const double bk = burnK(q);
                    const double heat = wx::fireFrontHeat(f, s, a, t) * bk;
                    // Flicker: many flames in one point average out (amplitude ~1/sqrt of the front it stands for).
                    const double amp = std::clamp(0.55 * std::sqrt(25.0 / std::max(ds, 1.0)), 0.07, 0.55);
                    auto flick = [&](uint64_t hh, double slow) {
                        const double w1 = (5.0 + 6.0 * fwU(hh ^ 11)) * slow, w2 = (13.0 + 10.0 * fwU(hh ^ 12)) * slow;
                        const double w3 = 1.5 + 1.5 * fwU(hh ^ 13);
                        return 1.0 + amp * (0.6 * std::sin(t * w1 + 6.2832 * fwU(hh ^ 14)) +
                                            0.4 * std::sin(t * w2 + 6.2832 * fwU(hh ^ 15)) * std::sin(t * w3 + 1.3));
                    };
                    // A point: its light (cd) at Pp, hAb metres over the ground. The range stored NEGATIVE marks it for
                    // wildfire_ground.comp, which moves it hAb over the drawn ground under it (hAb rides in the
                    // direction's length: 1 + hAb / 1000; kessler_fireballs.comp normalises it) and writes the range.
                    auto put = [&](const glm::dvec3 &Pp, double I, const glm::vec3 &col, double fl, double hAb) {
                        if (so.pts.size() >= ptBudget) return;
                        const glm::dvec3 rp = Pp - eye;
                        const double rr = std::max(glm::length(rp), 5.0);
                        if (!inView(toEnu(rp), rr, 25.0) || overHorizon(Pp, rp, rr)) return;
                        const double E = I / (rr * rr);
                        if (!(E > 0.0)) return;
                        const double mag = -2.5 * std::log10(E / kLuxMag0) + ext;
                        const double phys = 0.008 * std::pow(10.0, 0.4 * (6.0 - mag)) / daySupp * lightK;
                        const double flare = fireShoulder(phys) * fl;
                        if (flare < 2e-4) return;
                        so.pts.push_back({glm::vec4(glm::vec3(toEnu(rp) / rr * (1.0 + hAb / 1000.0)), (float)flare),
                                          glm::vec4(col, (float)-rr)});
                        so.fl.push_back(flare);
                    };
                    // The flames on the active arc (a little in front of or behind the mean front: it is a ragged band
                    // tens of metres deep), yellower where hotter.
                    if (heat > 0.02)
                    {
                        const glm::dvec2 qf = q - inw * ((fwU(h ^ 41) - 0.35) * (0.6 * dFl + 10.0));
                        const float hc = (float)std::clamp(heat, 0.0, 1.0);
                        put(at(qf.x, qf.y, 15.0 + dz), Ipm * heat * ds * bandKeep,
                            glm::mix(glm::vec3(1.0f, 0.36f, 0.08f), glm::vec3(1.0f, 0.62f, 0.25f), hc), flick(h, 1.0),
                            0.5 * hFl * (0.6 + 0.6 * std::min(heat, 1.0)) + 1.0);
                    }
                    // Behind a burning stretch: the burning-out zone (logs, stumps) a few hundred metres deep, redder,
                    // dimmer, slower, fading with how long ago it burned.
                    if (heat > 0.05 && fwU(h ^ 21) < 0.45)
                    {
                        const double ago = (0.25 + 2.5 * fwU(h ^ 22) * fwU(h ^ 22)) * 3600.0;   // s since the front passed
                        const glm::dvec2 qe = q + inw * (dFl + spread * ago);
                        const double eI = Ipm * ds * 0.07 * std::sqrt(heat) * std::exp(-ago / 4000.0) * (dFl / std::max(hFl + dFl, 1.0));
                        put(at(qe.x, qe.y, 4.0 + dz), eI, glm::vec3(1.0f, 0.22f, 0.04f), 1.0 + 0.4 * (flick(h ^ 0xE3, 0.12) - 1.0), 1.5);
                    }
                    // The burn scar: a sparse field of smouldering spots over the whole burnt area (not a ring: each at
                    // a random depth toward the fire's centre), dimmer toward the old, burnt-out middle.
                    if (fwU(h ^ 24) < 0.06 && bk > 0.0)
                    {
                        const double u = 0.06 + 0.86 * fwU(h ^ 25);
                        const glm::dvec2 qs = q + (cxy - q) * u;
                        if (burnK(qs) > 0.0)
                        {
                            const double sI = Ismoulder * ds * 0.03 * std::pow(1.0 - 0.8 * u, 2.0) * (0.3 + 0.7 * fwU(h ^ 26)) *
                                              (0.5 + 0.5 * s.activity);
                            put(at(qs.x, qs.y, 2.0 + dz), sI, glm::vec3(1.0f, 0.18f, 0.03f), 1.0 + 0.5 * (flick(h ^ 0x5C, 0.05) - 1.0), 1.0);
                        }
                    }
                    // Spot fires ahead of the head (embers carried by the wind), in small clusters.
                    if (std::cos(a) > 0.55 && heat > 0.1 && fwU(h ^ 31) < 0.08)
                    {
                        const glm::dvec2 w2(std::sin(s.windAz), std::cos(s.windAz));
                        const glm::dvec2 qs = q + w2 * (80.0 + 600.0 * fwU(h ^ 32) * fwU(h ^ 32)) +
                                              glm::dvec2(w2.y, -w2.x) * (fwU(h ^ 33) - 0.5) * 250.0;
                        if (burnK(qs) > 0.0)
                            put(at(qs.x, qs.y, 10.0 + dz), Ipm * heat * ds * 0.35, glm::vec3(1.0f, 0.48f, 0.13f), flick(h ^ 0x5F, 1.3), 0.3 * hFl + 1.0);
                    }
                }
            };
            if (stormCatalog)
                stormCatalog->parallelFor((size_t)kSeg, runSeg);
            else
                for (uint32_t sg = 0; sg < kSeg; ++sg) runSeg(sg);
            for (uint32_t sg = 0; sg < kSeg; ++sg)
            {
                const FirePtSeg &so = firePtSeg[sg];
                for (size_t i = 0; i < so.pts.size(); ++i)
                {
                    if (kFireCount >= kFireballMax || kFireCount - ptStart >= ptBudget) break;
                    firePeakFlare = std::max(firePeakFlare, so.fl[i]);
                    fireFlareSum += so.fl[i];
                    fo[kFireCount++] = so.pts[i];
                }
            }
        }

        // ── Flames close up: emissive Gaussians standing on the front (by day too: the points are dimmed there) ──
        if (wildfireDebug & 1) {}
        else if (wildfireFlameBand != 0 && fireVisible && nearKm < 40.0 && n < flameCap && hFl > 0.5)
        {
            // THE BAND (2026-10-27, issue 20261027_212337): tongues ~kFlamePx apart ON SCREEN, each at the level its own
            // range asks (nested like the points': a level's new tongues fade in), so the whole active front is a band of
            // flame at any distance. An unresolved tongue is its stretch of front (a ribbon segment along it, at least a
            // pixel tall) carrying that stretch's flame light; the points keep half their flame light here (glare, bloom).
            // REWORKED 2026-10-28 (issue 20261028_191813: "Fountains of Bellagio. Rhythmic pillars always spawning in
            // pairs ... more fluttering shape, maybe embers ... the flame front needs to be less of a line"):
            //  - the front is RAGGED (wx::fireFrontWiggleM, ~35 m .. 2 km) and a BAND: each tongue at a hashed depth into
            //    the flaming zone, a third of them with a smaller flame burning out behind it, spot flames ahead of the head;
            //  - a resolved tongue is a CLUSTER of 1-4 flames of their own heights and widths at hashed places along it
            //    (no pairs, no symmetry), each a body + a tip leaning with the wind and swaying, its height pulsing with
            //    smooth value noise at the puffing frequency of its width (~1.5 / sqrt(D) Hz: not a fixed sine), the bigger
            //    ones shedding a puff of flame that rises and fades;
            //  - EMBERS: kFireBuf sparks born at the flames, rising on the plume's updraft, drifting downwind, cooling;
            //  - the smoke starts dark and thick over the flames (the near-smoke columns in the smoke's range, above).
            // Positions are pure functions of sim time (hashes, value noise in t): deterministic, reversible.
            const double fadeR = 1.0 - glm::smoothstep(25.0, 40.0, nearKm);
            // (the flame height at full activity: constant over the fire's life, unlike hFl)
            wx::FireState sFull = s;
            sFull.activity = 1.0;
            const double hFlRef = wx::fireFlameHeightM(f, sFull);
            constexpr int kFL = 16, kBaseF = 6;
            const double spPx = kFlamePx * pixFull * std::max((double)flameLodScale, 1.0);   // radians between tongues
            const glm::dvec2 w10 = wx::windAt(G, 10.0, t);
            const double wSp = glm::length(w10);
            const glm::dvec2 wDir = wSp > 0.05 ? w10 / wSp : glm::dvec2(std::sin(s.windAz), std::cos(s.windAz));
            const double leanK = wSp / (wSp + 3.0);
            const glm::dvec3 wDir3 = eE * wDir.x + nE * wDir.y;
            // smooth value noise in time (0..1): a flame's height, sway
            auto tnoise = [](double x, uint64_t seed) {
                const double fx = std::floor(x), u = x - fx, su = u * u * (3.0 - 2.0 * u);
                const int64_t i = (int64_t)fx;
                const double a0 = fwU(fwMix(seed ^ (uint64_t)i * 0x9E3779B97F4A7C15ull));
                const double a1 = fwU(fwMix(seed ^ (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ull));
                return a0 + (a1 - a0) * su;
            };
            const uint32_t emberCap = std::min<uint32_t>(kFireballMax, ptStart + std::min<uint32_t>(ptBudget, kFirePointBudget) + 900u);
            // (nearest segments first: the budget, when it binds, drops the far ones)
            uint32_t sgOrd[1u << kBaseF];
            double sgR[1u << kBaseF];
            for (uint32_t sg = 0; sg < (1u << kBaseF); ++sg)
            {
                const glm::dvec2 qa = wx::fireFrontAt(f, s, 2.0 * kPiF * sg / (1u << kBaseF));
                const glm::dvec2 qb = wx::fireFrontAt(f, s, 2.0 * kPiF * (sg + 1) / (1u << kBaseF));
                const glm::dvec3 Pa = at(qa.x, qa.y, dzOf(qa)), Pb = at(qb.x, qb.y, dzOf(qb));
                sgR[sg] = std::max(std::min(glm::length(Pa - eye), glm::length(Pb - eye)) - 0.6 * glm::length(Pb - Pa) - wigMaxM, 30.0);
                sgOrd[sg] = sg;
            }
            std::sort(sgOrd, sgOrd + (1u << kBaseF), [&](uint32_t x, uint32_t y) { return sgR[x] < sgR[y]; });
            // One emissive flame Gaussian (its height over the ground in ib.w: wildfire_ground.comp puts it on the drawn ground).
            auto flameG = [&](const glm::dvec3 &P, const glm::dvec3 &T, const glm::dvec3 &U, const glm::dvec3 &Cx, double sA,
                              double sV, double sC, const glm::dvec3 &col, double hAbove, uint64_t seed) {
                if (n >= flameCap) return;
                if (emit(P, T, U, Cx, sA, sV, sC, 2.0 * kPiF * sA * sV, col, glm::dvec3(0.0), 0.0, seed, flameCap, 1.0))
                {
                    out[n - 1].ib.w = (float)hAbove;
                    ++fireFlamesLast;
                }
            };
            // Pass 1: the tongues in view (nearest segments first), measured but not drawn.
            struct FlameCand
            {
                glm::dvec3 P, T, Cx, Nout, upP, rel;
                glm::dvec2 q, nOut;
                double a, heat, hh0, hhRef, ds, dep, range, px, res, overlap, kCommon, spread;
                glm::vec3 colHot;
                uint64_t h;
                int K, lv;
                bool back, spot;
            };
            std::vector<FlameCand> cands;
            cands.clear();
            for (uint32_t oi = 0; oi < (1u << kBaseF) && cands.size() < 1500; ++oi)
            {
            const uint32_t sg = sgOrd[oi];
            const double rMinS = sgR[sg];
            const double minSp = 1.4 * hFl * std::max((double)flameNearScale, 1.0);
            const int Ks = std::clamp((int)std::ceil(std::log2(std::max(perim, 1.0) / std::max(spPx * rMinS, minSp))), 0, kFL);
            const uint32_t stepJ = 1u << (kFL - Ks), segN = 1u << (kFL - kBaseF);
            const uint32_t J0 = ((sg * segN + stepJ - 1u) / stepJ) * stepJ;
            for (uint32_t J = J0; J < (sg + 1u) * segN && cands.size() < 1500; J += stepJ)
            {
                int lv = 0;
                if (J != 0)
                {
                    int tz = 0;
                    while (((J >> tz) & 1u) == 0u) ++tz;
                    lv = kFL - tz;
                }
                const uint64_t h = fwMix(f.id ^ 0xF1A3E000ull ^ (uint64_t)J * 0x9E3779B97F4A7C15ull);
                const double jit = (fwU(h) - 0.5) * 0.5 * (double)(1u << (kFL - lv));
                const double a = 2.0 * kPiF * ((double)J + jit) / (double)(1u << kFL);
                double dsda = 0.0;
                glm::dvec2 nOut;
                const glm::dvec2 qE = edgeAt(a, &dsda, &nOut);
                // its level from its own range (continuous: the next level's tongues fade in), before anything costly
                const double range0 = std::max(glm::length(at(qE.x, qE.y, dzOf(qE)) - eye), 1.0);
                const double kHere = std::clamp(std::log2(std::max(perim, 1.0) / std::max(spPx * range0, minSp)), 0.0, (double)kFL);
                const int K = (int)std::floor(kHere);
                const double fr = K >= kFL ? 0.0 : kHere - K;
                double wa;
                if (lv <= K) wa = 1.0 - 0.5 * fr;
                else if (lv == K + 1) wa = 0.5 * fr;
                else continue;
                if (wa <= 0.01) continue;
                const double heat0 = wx::fireFrontHeat(f, s, a, t) * burnK(qE);
                if (heat0 < 0.08) continue;
                FlameCand c;
                c.a = a;
                c.h = h;
                c.K = K;
                c.lv = lv;
                c.nOut = nOut;
                c.ds = dsda * 2.0 * kPiF / std::ldexp(1.0, K);
                // a band, not a line: its depth into the flaming zone (most near the leading edge), a little hotter there
                c.dep = dFl * (1.25 * std::pow(fwU(h ^ 41), 1.6) - 0.12);
                const glm::dvec2 tg(-nOut.y, nOut.x);
                c.q = qE - nOut * c.dep + tg * ((fwU(h ^ 42) - 0.5) * 0.35 * std::min(c.ds, 4.0 * hFl));
                c.heat = heat0 * (1.05 - 0.35 * std::clamp(c.dep / dFl, 0.0, 1.0));
                // its size: the front's heat x a hashed spread (some tongues tall, most smaller)
                c.hh0 = hFl * (0.55 + 0.6 * std::min(c.heat, 1.2)) * (0.55 + 0.9 * std::pow(fwU(h ^ 7), 1.4));
                // (its size at full activity and heat 1, constant in time: what its flames' puffing rate follows)
                c.hhRef = hFlRef * 1.15 * (0.55 + 0.9 * std::pow(fwU(h ^ 7), 1.4));
                c.P = at(c.q.x, c.q.y, 0.45 * c.hh0 + dzOf(c.q));
                c.rel = c.P - eye;
                c.range = std::max(glm::length(c.rel), 1.0);
                // (the GPU snap still moves it to the drawn ground: a margin for that)
                if (!inView(toEnu(c.rel), c.range, c.ds + c.hh0 + 30.0)) continue;
                if (overHorizon(c.P, c.rel, c.range)) continue;
                c.upP = glm::normalize(c.P);
                glm::dvec3 T = eE * tg.x + nE * tg.y;
                c.T = glm::normalize(T - c.upP * glm::dot(T, c.upP) + glm::dvec3(1e-9, 0, 0));
                c.Cx = glm::cross(c.T, c.upP);
                c.Nout = glm::cross(c.upP, c.T);
                c.px = c.hh0 / (c.range * pixFull);
                c.res = glm::smoothstep(2.0, 6.0, c.px);
                // Flames are near opaque: where the front runs along the line of sight its tongues overlap on screen, and
                // an additive sum of them was a glowing tube many times one flame's radiance (divided by the overlap).
                const double sinV = glm::length(glm::cross(c.T, c.rel / c.range));
                const double sAt = 0.35 * c.hh0 + 0.05 * std::min(c.ds, 6.0 * c.hh0);
                c.overlap = std::max(1.0, 2.5 * sAt / std::max(c.ds * sinV, 0.25 * sAt));
                c.kCommon = wa * fadeR * lightK;
                c.spread = std::min(c.ds, 3.0 * c.hh0);
                c.colHot = glm::mix(glm::vec3(1.0f, 0.36f, 0.07f), glm::vec3(1.0f, 0.58f, 0.18f), (float)std::clamp(c.heat, 0.0, 1.0));
                c.back = fwU(h ^ 51) < 0.33;
                c.spot = std::cos(a) > 0.6 && fwU(h ^ 56) < 0.08;
                cands.push_back(c);
            }
            }
            flamesWantedLast += (uint32_t)cands.size();
            // The budget: the most flames a resolved tongue may have (4 .. 1) such that all fit; past that the farthest
            // tongues go (they are in nearest-first order) and the spacing on screen widens (flameLodScale), near the
            // eye the spacing floor too (flameNearScale).
            auto subsOf = [&](const FlameCand &c, int maxSub) {
                return std::min(maxSub, (c.px < 12.0 ? 1 : c.px < 30.0 ? 2 : 3) + (fwU(c.h ^ 8) < 0.4 ? 1 : 0));
            };
            auto costOf = [&](const FlameCand &c, int maxSub) {
                int k = c.res < 1.0 ? 1 : 0;
                if (c.res > 0.0)
                {
                    const int ns = subsOf(c, maxSub);
                    k += (c.px > 10.0 ? 2 : 1) * ns + (c.px > 16.0 && maxSub > 1 ? std::min(ns, 2) : 0) + (c.back && maxSub > 1 ? 1 : 0) +
                         (c.spot ? 1 : 0);
                }
                return k;
            };
            // Greedy, nearest first (the candidates come in nearest-segment order): each tongue takes the most flames
            // (4 .. 1) that still leave the rest room for one each.
            const int64_t B = (int64_t)flameCap - (int64_t)n;
            std::vector<int64_t> minSuffix(cands.size() + 1, 0);
            for (size_t i = cands.size(); i-- > 0;) minSuffix[i] = minSuffix[i + 1] + costOf(cands[i], 1);
            if (minSuffix[0] > B) flameOverflow = true;
            std::vector<int> subAllow(cands.size(), 1);
            {
                int64_t used = 0;
                for (size_t i = 0; i < cands.size(); ++i)
                {
                    int ms = 4;
                    while (ms > 1 && used + costOf(cands[i], ms) + minSuffix[i + 1] > B) --ms;
                    subAllow[i] = ms;
                    used += costOf(cands[i], ms);
                    if (ms < 3 && cands[i].res > 0.0) flameTight = true;
                    flameMaxSubLast = std::min(flameMaxSubLast, cands[i].res > 0.0 ? ms : 4);
                }
            }
            // Pass 2: draw them.
            for (size_t ci = 0; ci < cands.size(); ++ci)
            {
                const FlameCand &c = cands[ci];
                const int maxSub = subAllow[ci];
                if (n >= flameCap) break;
                const glm::dvec3 &P = c.P, &T = c.T, &Cx = c.Cx, &Nout = c.Nout, &upP = c.upP;
                const double hh0 = c.hh0, range = c.range, ds = c.ds, px = c.px, res = c.res, pix = range * pixFull;
                const uint64_t h = c.h;
                const double radPhys = kPiF * kFlameLum / kSunLux * std::pow(std::min(c.heat, 1.2), 1.5);
                const glm::vec3 colHot = c.colHot;
                const double sAt = 0.35 * hh0 + 0.05 * std::min(ds, 6.0 * hh0);
                if (gFlameDbg.size() < 4096)
                {
                    const glm::dvec3 re = toEnu(c.rel) / range;
                    gFlameDbg.push_back({range, ds, sAt, hh0, res, (double)c.K, (double)c.lv, (double)subAllow[ci],
                                         glm::degrees(std::atan2(re.x, re.y)), glm::degrees(std::asin(std::clamp(re.z, -1.0, 1.0)))});
                }
                if (res < 1.0)
                {
                    // unresolved: its stretch of front, a ribbon segment (overlapping its neighbours: a ragged band of
                    // light, not a string of dashes), carrying that stretch's flames' light
                    const double sAr = std::max(0.45 * ds, sAt), sVr = std::max(0.33 * hh0, 0.9 * pix);
                    const double sC = std::max(std::min(0.3 * dFl, 0.5 * hh0 + 1.0), std::max(1.0, 0.5 * pix));
                    const double fillR = std::min(0.6 * hh0 * ds / (2.0 * kPiF * sAr * sVr), 1.0);
                    const double rad = std::min(radPhys * fillR * 0.5, 0.45 / expo) * c.kCommon * (1.0 - res) / c.overlap;
                    flameG(P, T, upP, Cx, sAr, sVr, sC, glm::dvec3(colHot) * rad, 0.45 * hh0, h);
                }
                if (res <= 0.0) continue;
                // ── resolved: a cluster of flames ──
                const double radR = std::min(radPhys * 0.5, 0.3 / expo) * c.kCommon * res / std::sqrt(c.overlap);
                const int nSub = subsOf(c, maxSub);
                const double spread = c.spread;
                for (int i = 0; i < nSub && n < flameCap; ++i)
                {
                    const uint64_t hs = fwMix(h ^ (0xC1A5ull + (uint64_t)i * 0x9E3779B97F4A7C15ull));
                    const double along = (fwU(hs ^ 1) - 0.5) * 0.95 * spread;
                    const double dep2 = (fwU(hs ^ 2) - 0.5) * 0.5 * dFl;
                    const double hf = i == 0 ? 0.9 + 0.3 * fwU(hs ^ 3) : 0.45 + 0.7 * fwU(hs ^ 3);
                    const double bK = hf * (0.11 + 0.1 * fwU(hs ^ 4));
                    const double b = hh0 * bK;            // its base half width
                    // Puffing (Hz) at the width of the flame at full activity and heat 1 (hhRef): a CONSTANT. The
                    // phases below are t x fP with t ~1.2e9 s since J2000, so a frequency that follows the heat or
                    // the activity (both drift with t) turned a drift of 4e-8 into ~25 cycles per millisecond: every
                    // frame a new random height, sway and flicker (2026-11-15, issue 20261115_133156).
                    const double fP = 1.5 / std::sqrt(std::max(4.0 * c.hhRef * bK, 0.5)) * (0.75 + 0.5 * fwU(hs ^ 5));
                    const double ph = 1000.0 * fwU(hs ^ 6);
                    const double n1 = tnoise(t * fP + ph, hs ^ 0x11), n2 = tnoise(t * fP * 1.7 + 2.3 * ph, hs ^ 0x22);
                    const double n3 = tnoise(t * fP * 0.6 + 0.7 * ph, hs ^ 0x33);
                    const double hi = hh0 * hf * (0.5 + 0.9 * n1);
                    const double sway = (n2 - 0.5) * 0.7 * hi, swayX = (n3 - 0.5) * 0.45 * hi;
                    const double lean = leanK * 0.4 * hi;
                    const glm::dvec3 Q0 = P - upP * (0.45 * hh0) + T * along - Nout * dep2;   // its base on the ground
                    const double flk = 0.8 + 0.4 * tnoise(t * fP * 3.1 + ph, hs ^ 0x44);
                    // body: the wide, bright, yellow lower part
                    const glm::vec3 colBody = glm::mix(colHot, glm::vec3(1.0f, 0.66f, 0.26f), 0.4f);
                    flameG(Q0 + upP * (0.26 * hi) + T * (0.12 * sway), T, upP, Cx, b, 0.24 * hi, std::min(b, 0.35 * dFl + 0.5),
                           glm::dvec3(colBody) * (radR * flk), 0.26 * hi, hs ^ 0xB0);
                    // tip: narrower, higher, swaying and leaning downwind, redder (a tongue a few pixels tall is its body alone)
                    if (px <= 10.0) continue;
                    const glm::dvec3 tipOff = T * sway + Nout * swayX + wDir3 * lean;
                    const glm::dvec3 Tt = glm::normalize(upP * (0.75 * hi) + tipOff * 1.2);
                    const glm::dvec3 Tside = glm::normalize(glm::cross(Tt, Cx) + glm::dvec3(1e-9, 0, 0));
                    flameG(Q0 + upP * (0.66 * hi) + tipOff * 0.8, Tside, Tt, glm::normalize(glm::cross(Tside, Tt)), 0.4 * b, 0.24 * hi,
                           std::max(0.4 * b, 0.3), glm::dvec3(glm::mix(colHot, glm::vec3(1.0f, 0.28f, 0.05f), 0.5f)) * (radR * 0.85 * flk),
                           0.66 * hi, hs ^ 0xB1);
                    // a puff of flame shed from the top of a bigger one, rising and fading (every puffing period)
                    if (px > 16.0 && i < 2 && maxSub > 1)
                    {
                        const double pz = (t * fP * 0.9 + ph) - std::floor(t * fP * 0.9 + ph);
                        if (pz < 0.8)
                        {
                            const double sp = 0.11 * hi * (1.0 - 0.45 * pz);
                            flameG(Q0 + upP * (hi * (0.85 + 0.65 * pz)) + tipOff * (1.0 + pz), T, upP, Cx, sp, 1.4 * sp, sp,
                                   glm::dvec3(1.0, 0.3, 0.06) * (radR * 0.7 * std::pow(1.0 - pz / 0.8, 1.5)), hi * (0.85 + 0.65 * pz),
                                   hs ^ 0xB2);
                        }
                    }
                }
                // a smaller flame burning out behind the front (a third of the tongues), and spot flames ahead of the head
                if (c.back && maxSub > 1 && n < flameCap)
                {
                    const double back = dFl * (0.8 + 2.5 * fwU(h ^ 52));
                    const glm::dvec3 Pb = P - upP * (0.45 * hh0) - Nout * back + T * ((fwU(h ^ 53) - 0.5) * spread);
                    const double hb = hh0 * (0.25 + 0.3 * fwU(h ^ 54)) * (0.6 + 0.8 * tnoise(t * 0.9 + 50.0 * fwU(h ^ 55), h ^ 0x55));
                    flameG(Pb + upP * (0.4 * hb), T, upP, Cx, 0.22 * hb, 0.35 * hb, 0.22 * hb,
                           glm::dvec3(1.0, 0.3, 0.05) * (radR * 0.7), 0.4 * hb, h ^ 0xB3);
                }
                if (c.spot && n < flameCap)
                {
                    const double ahead = 15.0 + 120.0 * fwU(h ^ 57) * fwU(h ^ 57);
                    const glm::dvec2 qs = c.q + c.nOut * (c.dep + ahead);
                    if (burnK(qs) > 0.0)
                    {
                        const glm::dvec3 Ps = P - upP * (0.45 * hh0) + Nout * (c.dep + ahead);
                        const double hsF = hh0 * (0.2 + 0.35 * fwU(h ^ 58)) * (0.6 + 0.8 * tnoise(t * 1.1 + 30.0 * fwU(h ^ 59), h ^ 0x56));
                        flameG(Ps + upP * (0.4 * hsF), T, upP, Cx, 0.22 * hsF, 0.35 * hsF, 0.22 * hsF,
                               glm::dvec3(colHot) * (radR * 0.75), 0.4 * hsF, h ^ 0xB4);
                    }
                }
                // ── embers: sparks born at the flames, rising on the plume's updraft, drifting downwind, cooling ──
                if (fo && range < 2500.0 && res > 0.3 && kFireCount < emberCap && !(wildfireDebug & 16))
                {
                    const int nEm = 1 + (fwU(h ^ 61) < 0.6 ? 1 : 0) + (px > 25.0 ? 1 : 0) + (px > 60.0 ? 1 : 0);
                    for (int e = 0; e < nEm && kFireCount < emberCap; ++e)
                    {
                        const uint64_t he = fwMix(h ^ (0xE3B0ull + (uint64_t)e * 0x2545F4914F6CDD1Dull));
                        const double Pp = 2.5 + 4.5 * fwU(he ^ 1);
                        const double tt = t + Pp * fwU(he ^ 2);
                        const double cyc = std::floor(tt / Pp);
                        const double age = tt - cyc * Pp;
                        if (age > 0.92 * Pp) continue;
                        const uint64_t hc = fwMix(he ^ (uint64_t)(int64_t)cyc);
                        const double tau = 1.2 + 2.2 * fwU(hc ^ 3);
                        const double vz0 = 3.0 + 7.0 * fwU(hc ^ 2) * std::sqrt(std::min(c.heat, 1.0));
                        const double z = hh0 * (0.4 + 0.5 * fwU(hc ^ 5)) + vz0 * tau * (1.0 - std::exp(-age / tau));
                        const double sw = 1.2 * std::sqrt(age) * std::sin(age * (2.0 + 3.0 * fwU(hc ^ 7)) + 6.28 * fwU(hc ^ 8));
                        const glm::dvec3 Pe = P - upP * (0.45 * hh0) + T * ((fwU(hc ^ 1) - 0.5) * spread + sw) +
                                              wDir3 * (wSp * age * (0.55 + 0.5 * fwU(hc ^ 4)) + 0.1 * leanK * hh0) + Nout * (0.6 * sw);
                        const glm::dvec3 rp = Pe + upP * z - eye;
                        const double rr = std::max(glm::length(rp), 2.0);
                        if (!inView(toEnu(rp), rr, 25.0)) continue;
                        const double cool = std::exp(-age / (1.0 + 1.6 * fwU(hc ^ 6)));
                        const double I = 8.0 * (0.4 + 0.9 * fwU(hc ^ 9)) * cool *
                                         (0.75 + 0.25 * std::sin(age * (13.0 + 9.0 * fwU(hc ^ 10)) + 6.28 * fwU(hc ^ 11)));
                        const double E = I / (rr * rr);
                        const double mag = -2.5 * std::log10(E / kLuxMag0);
                        const double phys = 0.008 * std::pow(10.0, 0.4 * (6.0 - mag)) / daySupp * lightK * fadeR;
                        const double fl = fireShoulder(phys);
                        if (fl < 2e-4) continue;
                        const glm::vec3 col = glm::mix(glm::vec3(1.0f, 0.22f, 0.04f), glm::vec3(1.0f, 0.62f, 0.2f), (float)cool);
                        fo[kFireCount++] = {glm::vec4(glm::vec3(toEnu(rp) / rr * (1.0 + std::min(z, 199.0) / 1000.0)), (float)fl),
                                            glm::vec4(col, (float)-rr)};
                        ++fireEmbersLast;
                    }
                }
            }
        }
        else if (fireVisible && fn.rangeKm < 40.0 && n < flameCap && hFl > 0.5)
        {
            const double fadeR = 1.0 - glm::smoothstep(25.0, 40.0, fn.rangeKm);
            // Spacing: at least twice the flame height, and ~40 px; the level cross-faded like the points'.
            const double sp = std::max(2.0 * hFl, rangeF * pixFull * 40.0);
            const double kF = std::clamp(std::log2(std::max(perim, 1.0) / sp), 0.0, 9.0);
            const int K = (int)std::floor(kF);
            const double fr = kF - K;
            const uint32_t nAt = 1u << (K + 1);
            for (uint32_t j = 0; j < nAt && n < flameCap; ++j)
            {
                const bool isNew = (j & 1u) != 0u;
                const double wa = isNew ? 0.5 * fr : 1.0 - 0.5 * fr;
                if (wa <= 0.01) continue;
                const uint64_t h = fwMix(f.id ^ 0xF1A3E000ull ^ (uint64_t)j * 0x9E3779B97F4A7C15ull);
                const double a = 2.0 * kPiF * ((double)j + (fwU(h) - 0.5) * 0.5) / (double)nAt;
                double dsda = 0.0;
                const glm::dvec2 q = wx::fireFrontAt(f, s, a, &dsda);
                const double heat = wx::fireFrontHeat(f, s, a, t) * burnK(q);
                if (heat < 0.08) continue;
                const double ds = dsda * 2.0 * kPiF / std::ldexp(1.0, K);
                const double hh = hFl * (0.6 + 0.6 * heat) * (0.8 + 0.4 * std::sin(t * (2.0 + 2.0 * fwU(h ^ 3)) + 6.28 * fwU(h ^ 4)));
                double latP, lonP;
                wx::fireOffsetLatLon(f, q, latP, lonP);
                const double dz = dzOf(q);
                const glm::dvec3 P = at(q.x, q.y, 0.45 * hh + dz);
                const glm::dvec3 rel = P - eye;
                const double range = std::max(glm::length(rel), 1.0);
                if (!inView(toEnu(rel), range, ds)) continue;
                const glm::dvec3 upP = glm::normalize(P);
                double dsda2 = 0.0;
                const glm::dvec2 q2 = wx::fireFrontAt(f, s, a + 0.01, &dsda2);
                glm::dvec3 T = at(q2.x, q2.y, 0.45 * hh + dz) - P;
                T = glm::normalize(T - upP * glm::dot(T, upP) + glm::dvec3(1e-9, 0, 0));
                const glm::dvec3 Cx = glm::cross(T, upP);
                // (a tongue, not a tube: narrower than the spacing, so the front shows its gaps)
                // (the spacing's share is capped at a few flame heights, 2026-10-27, issue 20261027_002954: the spacing
                // follows the range to the fire's CENTRE, ~1 km for a big fire 20 km off, so a flame on the front right
                // under the eye was a glowing pancake ~50 m wide and 2 m tall: seen from 150 m up, an oval spotlight of
                // orange light filling half the view)
                // (its depth across the front no more than its width: seen from above, a 24-m-deep flaming zone made a
                // flat glowing slab)
                const double sA = 0.35 * hh + 0.05 * std::min(ds, 6.0 * hh), sV = 0.33 * hh,
                             sC = std::max(std::min(0.25 * dFl, 0.5 * hh + 1.0), 1.0);
                const double Sigma = 2.0 * kPiF * sA * sV;   // the side-on peak optical depth 1: the radiance is its colour
                // The flame's radiance in the sky's units (pi L / the Sun's illuminance ~0.5 of a sunlit white), CAPPED in
                // displayed light at 0.6 (an orange flame, not a white blob at the night exposure; a few overlap along a flank).
                const double radPhys = kPiF * kFlameLum / kSunLux * std::pow(std::min(heat, 1.2), 1.5);
                const double rad = std::min(radPhys, 0.6 / expo) * wa * fadeR * lightK;
                const glm::vec3 col = glm::mix(glm::vec3(1.0f, 0.36f, 0.08f), glm::vec3(1.0f, 0.62f, 0.22f), (float)std::clamp(heat, 0.0, 1.0));
                if (emit(P, T, upP, Cx, sA, sV, sC, Sigma, glm::dvec3(col) * rad, glm::dvec3(0.0), 0.0, h, flameCap, 1.0))
                {
                    out[n - 1].ib.w = (float)(0.45 * hh);   // (its height over the ground: wildfire_ground.comp)
                    ++fireFlamesLast;
                }
            }
        }

        // ── The glow: the nearest fires' light on their smoke, the cloud and the ground (engine lights, eye-adapted by
        // engineLightsFlush), from up to three points along the active arc (the heat's thirds), each with its share.
        // Its intensity is the front's light x the share that escapes the trees, the terrain and the smoke round the
        // flames, CAPPED: the night's lift (~2600x, the moonlight's) made a big fire's 0.06 of its front (~2000 suns m^2,
        // 40x a Super Heavy's flame) light the haze and the ground orange over a whole view from 5-100 km (2026-10-24,
        // the user: "light is overwhelming"). A fire's glow now reaches a few km: its own smoke column's base, the
        // ground round it. Faded out by 120 km (from orbit the points carry the fire).
        if (lightsAdded < 6 && night > 0.05 && nearKm < 120.0)
        {
            double Itot = 0.0;
            glm::dvec2 lq[24];
            double lw[24];
            for (int k = 0; k < 24; ++k)
            {
                const double a = 2.0 * kPiF * (k + 0.5) / 24.0;
                double dsda = 0.0;
                lq[k] = wx::fireFrontAt(f, s, a, &dsda);
                lw[k] = kFlameLum * hFl * s.activity * wx::fireFrontHeat(f, s, a, t) * burnK(lq[k]) * dsda * (2.0 * kPiF / 24.0);
                Itot += lw[k];
            }
            const double fadeL = 1.0 - glm::smoothstep(40.0, 120.0, nearKm);
            const double Il = std::min(0.004 * Itot / kSunLux, 3.0) * lightK * night * fadeL;   // suns x m^2
            fireGlowSum += Il;
            if (Il > 0.02 && Itot > 0.0)
            {
                // the heat's thirds round the arc
                double acc = 0.0;
                int part = 0;
                glm::dvec2 c3[3] = {glm::dvec2(0.0), glm::dvec2(0.0), glm::dvec2(0.0)};
                double w3[3] = {0.0, 0.0, 0.0};
                for (int k = 0; k < 24; ++k)
                {
                    c3[part] += lw[k] * lq[k];
                    w3[part] += lw[k];
                    acc += lw[k];
                    if (acc >= Itot * (part + 1) / 3.0 && part < 2) ++part;
                }
                for (int p = 0; p < 3 && lightsAdded < 6; ++p)
                {
                    if (w3[p] <= 0.0) continue;
                    const glm::dvec2 c = c3[p] / w3[p];
                    const double r0L = std::max(250.0, 0.25 * std::max(s.halfWidthM, 200.0));
                    const glm::dvec3 Pl = at(c.x, c.y, 30.0 + 0.5 * hFl);
                    if (fireGlowDbg.size() < 12)
                        fireGlowDbg.push_back(glm::vec4(glm::vec3(toEnu(Pl - eye)), (float)r0L));
                    engineLightAdd(fwEcefToEci(Pl, gr), Il * w3[p] / Itot, glm::vec3(1.0f, 0.42f, 0.12f),
                                   r0L, glm::dvec3(0.0), 0.0, 0.0, false, 0.0);
                    ++lightsAdded;
                    ++fireLightsLast;
                }
            }
        }
        fn.points = 0;
    }
    firePtFirst = ptStart;
    firePtCount = kFireCount - ptStart;
    flameCount = n - flameFirst;
    firePointsLast = kFireCount - ptStart;
    if (kFireMapped) static_cast<uint32_t *>(kFireMapped)[0] = kFireCount;   // (the fireball pass reads this count)
    // The points' budget: when a crowd of fires asks for more, their spacing widens (continuously: the levels
    // cross-fade); it relaxes back slowly.
    // the band's spacing likewise (the tongues in view a frame asks for against its budget)
    // (2026-10-28: by the cluster budget: a frame whose tongues did not fit even as single flames widens the spacing on
    // screen and near the eye; one that fitted with room relaxes them)
    if (wildfireFlameBand == 0)
    {
        if (flamesWantedLast > (uint32_t)(0.95 * kFlameBudget))
            flameLodScale = std::min(flameLodScale * 1.08f, 16.0f);
        else if (flamesWantedLast < (uint32_t)(0.6 * kFlameBudget) && flameLodScale > 1.0f)
            flameLodScale = std::max(flameLodScale / 1.03f, 1.0f);
    }
    else if (flameOverflow)
    {
        if (flameLodScale >= 15.9f) flameNearScale = std::min(flameNearScale * 1.06f, 4.0f);
        flameLodScale = std::min(flameLodScale * 1.08f, 16.0f);
    }
    else if (!flameTight)
    {
        flameLodScale = std::max(flameLodScale / 1.03f, 1.0f);
        flameNearScale = std::max(flameNearScale / 1.03f, 1.0f);
    }
    if (firePointsLast >= (uint32_t)(0.95 * ptBudget))
        fireLodScale = std::min(fireLodScale * 1.12f, 64.0f);
    else if (firePointsLast < (uint32_t)(0.6 * ptBudget) && fireLodScale > 1.0f)
        fireLodScale = std::max(fireLodScale / 1.03f, 1.0f);
}

// The burn scars (2026-10-24, sat_sky.frag fireScarAt): the nearest kMaxFiresGpu fires' burnt ellipses (last frame's
// firesNow: the UBO is filled before the dust list) in the observer's ENU frame from its sea-level point.
void SatelliteSim::weatherFillFireParams(GpuCloudParams &cp)
{
    cp.fireInfo = glm::vec4(0.0f);
    if (wildfireRate <= 0.0f || firesNow.empty() || !wildfireScars)
        return;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 ex = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up));
    const glm::dvec3 ey = glm::cross(up, ex);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, ex), glm::dot(v, ey), glm::dot(v, up)); };
    int k = 0;
    for (const FireNow &fn : firesNow)
    {
        if (k >= kMaxFiresGpu) break;
        const wx::Fire &f = fn.f;
        const wx::FireState &s = fn.s;
        if (s.ageS <= 0.0 || fn.rangeKm > 2500.0 || s.headM < 60.0) continue;
        const glm::dvec3 G = llDir(f.latDeg, f.lonDeg);
        const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 nE = glm::cross(G, eE);
        const double semi = 0.5 * (s.headM + s.backM), off = 0.5 * (s.headM - s.backM);
        const glm::dvec3 W = eE * std::sin(s.windAz) + nE * std::cos(s.windAz);   // the spread axis (fireFrontAt's w)
        const glm::dvec3 Cx = eE * std::cos(s.windAz) - nE * std::sin(s.windAz);  // across (fireFrontAt's c)
        const glm::dvec3 Gc = glm::normalize(G + W * (off / kReF));
        const glm::dvec3 c = toEnu(Gc) * kReF - glm::dvec3(0.0, 0.0, kReF);
        // (the axes at the scar's centre: horizontal there)
        const glm::dvec3 Wc = glm::normalize(W - Gc * glm::dot(W, Gc)), Cc = glm::normalize(Cx - Gc * glm::dot(Cx, Gc));
        cp.fireC[k] = glm::vec4(glm::vec3(c), (float)semi);
        cp.fireU[k] = glm::vec4(glm::vec3(toEnu(Wc)), (float)s.halfWidthM);
        cp.fireV[k] = glm::vec4(glm::vec3(toEnu(Cc)), (float)(fwU(fwMix(f.id ^ 0x5CA4ull)) * 97.0));
        const double fresh = 1.0 - glm::smoothstep(0.85, 1.0, s.ageS / std::max(f.life, 1.0));
        cp.fireAux[k] = glm::vec4((float)fresh, (float)(1.0 / (20.0 + 0.01 * s.halfWidthM)), 0.0f, 0.0f);
        for (int q = 0; q < 4; ++q)
            cp.fireK[k * 4 + q] = glm::uvec4(0u);
        for (int j = 0; j < 64; ++j)
        {
            const double kk = wx::fireFrontRadiusK(f, s, 2.0 * kPiF * j / 64.0);
            const uint32_t b = (uint32_t)std::clamp(std::lround((kk - 0.6) / 0.8 * 255.0), 0l, 255l);
            cp.fireK[k * 4 + (j >> 4)][(j >> 2) & 3] |= b << (8 * (j & 3));
        }
        ++k;
    }
    cp.fireInfo = glm::vec4((float)k, 0.0f, 0.0f, 0.0f);
}

nlohmann::json SatelliteSim::wildfiresJson(bool world)
{
    nlohmann::json o;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    o["rate"] = wildfireRate;
    o["smoke_gain"] = wildfireSmoke;
    o["light_gain"] = wildfireLight;
    o["smoke_brightness"] = wildfireSmokeBright;
    o["smoke_tint"] = wildfireSmokeTint;
    o["smoke_spread"] = wildfireSmokeSpread;
    o["smoke_spectral"] = wildfireSmokeSpectral;
    o["smoke_trajectories"] = smokeTrajs.size();
    o["smoke_emissions"] = smokeEmits.size();
    o["smoke_traj_steps_frame"] = smokeTrajSteps;
    {
        nlohmann::json sg = nlohmann::json::array();
        for (const auto &a : smokeSegDbg) sg.push_back(std::vector<float>(a.begin(), a.end()));
        o["smoke_segments_si_a0_a1_len_sb_sc_sigma_tau_z"] = sg;
    }
    // Every smoke Gaussian as the GPU gets it (the dust list's smoke range): principal sigmas (largest first, km), the
    // largest axis's elevation in the eye's ENU (deg), the centre's range (km) and height (km), the eye's Mahalanobis
    // distance (sigma) and the optical depth through the centre along the view.
    if (kDustMapped)
    {
        const uint32_t cnt = std::min<uint32_t>(*static_cast<const uint32_t *>(kDustMapped), kMaxDustClouds);
        const GpuDustCloud *dl = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
        const uint32_t s0 = smokeHdrBits >> 8u & 2047u, sn = smokeHdrBits >> 19u & 1023u;
        nlohmann::json ga = nlohmann::json::array();
        const double eyeR = glm::length(glm::dvec3(obsECI));
        for (uint32_t i = s0; i < std::min(cnt, s0 + sn); ++i)
        {
            const GpuDustCloud &g = dl[i];
            glm::dmat3 M(g.ia.x, g.ib.x, g.ib.y, g.ib.x, g.ia.y, g.ib.z, g.ib.y, g.ib.z, g.ia.z);
            if (!(glm::determinant(M) > 0.0)) { ga.push_back({{"bad", true}}); continue; }
            glm::dmat3 C = glm::inverse(M), V(1.0);
            for (int sweep = 0; sweep < 30; ++sweep)   // Jacobi
                for (int p = 0; p < 3; ++p)
                    for (int qq = p + 1; qq < 3; ++qq)
                    {
                        if (std::fabs(C[qq][p]) < 1e-12 * (std::fabs(C[p][p]) + std::fabs(C[qq][qq]))) continue;
                        const double th = 0.5 * std::atan2(2.0 * C[qq][p], C[qq][qq] - C[p][p]);
                        const double c = std::cos(th), s = std::sin(th);
                        glm::dmat3 J(1.0);
                        J[p][p] = c; J[qq][qq] = c; J[qq][p] = s; J[p][qq] = -s;
                        C = glm::transpose(J) * C * J;
                        V = V * J;
                    }
            int o3[3] = {0, 1, 2};
            std::sort(o3, o3 + 3, [&](int a, int b) { return C[a][a] > C[b][b]; });
            const glm::dvec3 ax = V[o3[0]];
            const glm::dvec3 c(g.c);
            const double rng = glm::length(c);
            const glm::dvec3 v = c / std::max(rng, 1.0);
            const double qv = glm::dot(v, M * v);
            ga.push_back({{"sig_km", {std::sqrt(std::max(C[o3[0]][o3[0]], 0.0)) / 1e3, std::sqrt(std::max(C[o3[1]][o3[1]], 0.0)) / 1e3,
                                      std::sqrt(std::max(C[o3[2]][o3[2]], 0.0)) / 1e3}},
                          {"ax_el_deg", glm::degrees(std::asin(std::clamp(std::fabs(ax.z), 0.0, 1.0)))},
                          {"range_km", rng / 1e3},
                          {"h_km", (glm::length(glm::dvec3(0, 0, eyeR) + c) - kReF) / 1e3},
                          {"eye_sigma", std::sqrt(glm::dot(c, M * c))},
                          {"tau_c", (double)g.c.w * g.ia.w * std::sqrt(2.0 * glm::pi<double>() / std::max(qv, 1e-30))},
                          {"col", {g.col.x, g.col.y, g.col.z}}});
        }
        o["smoke_gaussians"] = ga;
    }
    o["near_count"] = firesNow.size();
    o["smoke_range"] = {smokeHdrBits >> 8u & 2047u, smokeHdrBits >> 19u & 1023u};
    o["points"] = firePointsLast;
    o["flames"] = fireFlamesLast;
    o["embers"] = fireEmbersLast;
    o["near_smoke"] = nearSmokeLast;
    o["flame_near_scale"] = flameNearScale;
    o["flame_max_sub"] = flameMaxSubLast;
    o["flame_band"] = wildfireFlameBand;
    o["flames_wanted"] = flamesWantedLast;
    o["flame_lod_scale"] = flameLodScale;
    {
        std::vector<std::array<double, 10>> v = gFlameDbg;
        std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a[2] > b[2]; });
        nlohmann::json fa = nlohmann::json::array();
        for (size_t i = 0; i < v.size() && i < 12; ++i) fa.push_back(std::vector<double>(v[i].begin(), v[i].end()));
        o["flame_band_top_range_ds_sA_sV_res_K_lv_rad"] = fa;
        std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a[0] < b[0]; });
        nlohmann::json fn = nlohmann::json::array();
        for (size_t i = 0; i < v.size() && i < 6; ++i) fn.push_back(std::vector<double>(v[i].begin(), v[i].end()));
        o["flame_band_nearest"] = fn;
    }
    {
        // the wildfire points' nearest ranges (kFireBuf: before the ground snap the range is stored negative)
        std::vector<double> rr;
        if (kFireMapped)
        {
            const GpuFireball *fo = reinterpret_cast<const GpuFireball *>(static_cast<const char *>(kFireMapped) + 16);
            for (uint32_t i = firePtFirst; i < firePtFirst + firePtCount && i < kFireballMax; ++i)
                rr.push_back(std::fabs((double)fo[i].colRange.w));
        }
        std::sort(rr.begin(), rr.end());
        nlohmann::json pr = nlohmann::json::array();
        for (size_t i = 0; i < rr.size() && i < 6; ++i) pr.push_back(rr[i]);
        o["points_nearest_m"] = pr;
    }
    o["lights"] = fireLightsLast;
    {
        nlohmann::json gl = nlohmann::json::array();
        for (const glm::vec4 &g : fireGlowDbg) gl.push_back({std::round(g.x), std::round(g.y), std::round(g.z), std::round(g.w)});
        o["glow_lights_enu_m_r0"] = gl;
    }
    o["point_lod_scale"] = fireLodScale;
    o["point_peak_flare"] = firePeakFlare;
    o["point_flare_sum"] = fireFlareSum;
    o["glow_suns_m2"] = fireGlowSum;
    o["smoke_sources"] = fireSmokeSources;
    o["smoke_alloc"] = wildfireSmokeAlloc;
    o["smoke_segments_drawn"] = smokeSegsLast;            // (alive segments, the plan's mode)
    o["smoke_segments_single"] = smokeSinglesLast;         // one Gaussian each (the head, short ones, off screen)
    o["smoke_piece_gaussians"] = smokePiecesLast;          // Gaussians of segments cut into pieces
    o["smoke_segments_off_view_dropped"] = smokeOffViewLast;
    o["smoke_segments_in_view_lost"] = smokeLostLast;      // in view but past the budget (should be 0)
    o["smoke_demand"] = smokeDemandLast;                   // Gaussians the smoke asked for this frame
    o["weather_dust_want"] = weatherDustWant;              // what the launches leave the weather next frame (eased)
    // the smoke layer (SatelliteSimSmokeLayer.cpp): its palls, the map's largest column, its top, half-size, build time
    o["smoke_layer"] = {{"gain", wildfireSmokeLayer},        {"spread_km", wildfireSmokeLayerSpreadKm},
                        {"palls", smokePalls.size()},       {"on", smokeLayerAny},
                        {"max_tau", smokeLayerMaxTau},      {"top_m", smokeLayerTopM},
                        {"half_km", smokeLayerHalfM / 1e3}, {"build_ms", smokeLayerBuildMs}};
    {
        // the layer over the eye: its column (550 nm), the part above the eye, its mid height and sigma (m), and the Sun's
        // transmittance to the eye through it (direct + scattered on, as the streaks are lit)
        const glm::dvec3 eyeE = glm::normalize(glm::dvec3(obsDir)) * (double)obsEyeRadiusM();
        const glm::dvec3 lay = smokeLayerColumnCpu(eyeE);
        const glm::dvec3 si = sunDirEciAt(t);
        const double gr = earthRotationAngle(t);
        const glm::dvec3 sunE = glm::normalize(glm::dvec3(si.x * std::cos(gr) + si.y * std::sin(gr),
                                                          -si.x * std::sin(gr) + si.y * std::cos(gr), si.z));
        double colA = 0.0;
        const glm::dvec3 Ts = smokeLayerSunTransmitCpu(eyeE, sunE, std::max((double)wildfireSmokeSpectral, 0.0) / 0.6, &colA);
        o["smoke_layer"]["eye"] = {{"column", lay.x}, {"above", colA}, {"mid_m", lay.y}, {"sigma_m", lay.z},
                                   {"sun_elev_deg", glm::degrees(std::asin(std::clamp(glm::dot(glm::normalize(eyeE), sunE), -1.0, 1.0)))},
                                   {"sun_T_rgb", {Ts.x, Ts.y, Ts.z}}};
    }
    o["ground_snap"] = fireGroundPipe != VK_NULL_HANDLE;
    nlohmann::json a = nlohmann::json::array();
    for (size_t i = 0; i < firesNow.size() && i < 12; ++i)
    {
        const FireNow &f = firesNow[i];
        nlohmann::json r;
        r["id"] = f.f.id;
        r["lat"] = f.f.latDeg;
        r["lon"] = f.f.lonDeg;
        r["biome"] = wx::biomeName(biomeMap.at(f.f.latDeg, f.f.lonDeg));
        r["range_km"] = f.rangeKm;
        r["age_h"] = f.s.ageS / 3600.0;
        r["life_d"] = f.f.life / 86400.0;
        r["size"] = f.f.size;
        r["pyro"] = f.f.pyro > 0.5f;
        r["activity"] = f.s.activity;
        r["head_km"] = f.s.headM / 1000.0;
        r["plume_top_m"] = f.s.plumeTopM;
        r["flame_h_m"] = wx::fireFlameHeightM(f.f, f.s);
        r["gaussians"] = f.gauss;
        // (the share of the front's heat on ground that can burn: the smoke and flames are x it; < 0.4 = not an event)
        r["front_burnable_share"] = wx::fireBurningShare(f.f, f.s, t, biomeMap);
        if (i == 0)
        {
            nlohmann::json kn = nlohmann::json::array();
            for (const glm::vec4 &k : f.knots)
                kn.push_back({std::round(k.x), std::round(k.y), std::round(k.z), std::round(k.w)});
            r["smoke_knots_xyz_age"] = kn;
            const glm::dvec3 sm = wx::fireSmokeAt(f.f, f.s, t, 5400.0, wx::fireInjectionHeightM(f.f, f.s, t));
            r["smoke_at_1p5h"] = {std::round(sm.x), std::round(sm.y), std::round(sm.z)};
        }
        r["ground_m"] = f.groundM;
        {
            const glm::dvec3 G = llDir(f.f.latDeg, f.f.lonDeg);
            const glm::dvec2 w10 = wx::windAt(G, 10.0, t), w3 = wx::windAt(G, 3000.0, t);
            r["wind10_en"] = {w10.x, w10.y};
            r["wind3km_en"] = {w3.x, w3.y};
        }
        a.push_back(r);
    }
    o["near"] = a;
    if (world)
    {
        std::vector<wx::Fire> all;
        wx::firesWorld(t, biomeMap, wildfireRate, all);
        o["world_count"] = all.size();
        int big = 0;
        std::array<int, (int)wx::Biome::Count> byBiome{};
        for (const wx::Fire &f : all)
        {
            big += f.size > 0.5f;
            byBiome[(int)biomeMap.at(f.latDeg, f.lonDeg)]++;
        }
        o["world_big"] = big;
        // Fires on built-up land: at the ignition point, and the burning front's samples over lit land (the night
        // map's ~18-km luminance past 30 / 60; the land's base ~14).
        int ign30 = 0, ign60 = 0, frontSamples = 0, front30 = 0, front60 = 0;
        for (const wx::Fire &f : all)
        {
            const float L = nightLumCpu((float)f.latDeg, (float)f.lonDeg);
            ign30 += L >= 30.0f;
            ign60 += L >= 60.0f;
            const wx::FireState s = wx::fireStateAt(f, t);
            for (int k = 0; k < 32; ++k)
            {
                const double a = 2.0 * kPiF * (k + 0.5) / 32.0;
                if (wx::fireFrontHeat(f, s, a, t, &biomeMap) < 0.02) continue;
                double la, lo;
                wx::fireOffsetLatLon(f, wx::fireFrontAt(f, s, a), la, lo);
                const float Lf = nightLumCpu((float)la, (float)lo);
                ++frontSamples;
                front30 += Lf >= 30.0f;
                front60 += Lf >= 60.0f;
            }
        }
        o["world_ignition_on_lights"] = {{"lum30", ign30}, {"lum60", ign60}};
        o["world_front_samples"] = frontSamples;
        o["world_front_on_lights"] = {{"lum30", front30}, {"lum60", front60}};
        nlohmann::json b;
        for (int k = 0; k < (int)wx::Biome::Count; ++k)
            if (byBiome[k]) b[wx::biomeName((wx::Biome)k)] = byBiome[k];
        o["world_by_biome"] = b;
    }
    return o;
}

// The fire's points and flames onto the drawn ground (wildfire_ground.comp; see the members in SatelliteSim.h). Run
// right after the dust list and kFireBuf are filled, before the cloud composite and the points read them.
// Made during the load (setAudio's prewarm): on first use it was a ~340-ms hitch the first time a fire came near.
void SatelliteSim::createWildfireGround(VulkanContext &ctx)
{
    if (fireGroundPipe || fireGroundFailed)
        return;
    {
        VkDescriptorSetLayoutBinding b[5] = {};
        b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 5;
        li.pBindings = b;
        vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &fireGroundDescLayout);
        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 3;
        pi.pPoolSizes = ps;
        pi.maxSets = 1;
        vkCreateDescriptorPool(ctx.device, &pi, nullptr, &fireGroundDescPool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = fireGroundDescPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &fireGroundDescLayout;
        vkAllocateDescriptorSets(ctx.device, &ai, &fireGroundDescSet);
        VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 48};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        const VkDescriptorSetLayout lays[2] = {fireGroundDescLayout, tcSetLayout};   // (set 1: the streamed ground)
        const bool onClip = SAT_TERRAIN_STREAM && tcSupported;
        pli.setLayoutCount = onClip ? 2 : 1;
        pli.pSetLayouts = lays;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        vkCreatePipelineLayout(ctx.device, &pli, nullptr, &fireGroundPipeLayout);
        VkShaderModule mod = ctx.loadShader(onClip ? "shaders/wildfire_ground_clip.comp.spv" : "shaders/wildfire_ground.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main",
                    nullptr};
        ci.layout = fireGroundPipeLayout;
        if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &fireGroundPipe) != VK_SUCCESS)
        {
            fireGroundPipe = VK_NULL_HANDLE;
            fireGroundFailed = true;
        }
        vkDestroyShaderModule(ctx.device, mod, nullptr);
    }
}

void SatelliteSim::recordWildfireGround(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if ((firePtCount == 0 && flameCount == 0) || fireGroundFailed || !kFireBuf || !kDustBuf || !tcGroundHeld_)
        return;   // (without the drawn ground they keep the CPU's heights)
    createWildfireGround(ctx);
    if (!fireGroundPipe)
        return;
    // Descriptors when what they point at changed (the buffers can be recreated). Rewriting them every frame was
    // safe with one frame in flight; with two it would wait for the previous frame every frame.
    VkSampler elevS = earthElevSampler ? earthElevSampler : noiseSampler;
    VkImageView elevV = earthElevView ? earthElevView : noiseTexView;
    VkSampler specS = earthSpecSampler ? earthSpecSampler : noiseSampler;
    VkImageView specV = earthSpecView ? earthSpecView : noiseTexView;
    VkDescriptorImageInfo elev{elevS, elevV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo spec{specS, specV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo ubo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
    VkDescriptorBufferInfo fb{kFireBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo db{kDustBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[5] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fireGroundDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &elev, nullptr, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fireGroundDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &spec, nullptr, nullptr};
    w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fireGroundDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo, nullptr};
    w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fireGroundDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &fb, nullptr};
    w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fireGroundDescSet, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &db, nullptr};
    const std::array<uint64_t, 6> bound = {(uint64_t)elevV, (uint64_t)specV, (uint64_t)cloudParamsBuf, (uint64_t)kFireBuf,
                                           (uint64_t)kDustBuf, (uint64_t)fireGroundDescSet};
    if (bound != fireGroundBound_)
    {
        frameSafeUpdateDescriptorSets(ctx.device, 5, w, 0, nullptr);
        fireGroundBound_ = bound;
    }
    struct
    {
        glm::vec4 obs, eye;
        glm::uvec4 rng;
    } pc;
    pc.obs = glm::vec4(glm::normalize(obsDir), obsHeightOffset);
    pc.eye = glm::vec4((float)((double)obsEyeRadiusM() - kReF), glm::radians(camera.fovYDeg) / (float)std::max<uint32_t>(ctx.swapExtent.height, 1u),
                       3.0e6f, 0.0f);
    pc.rng = glm::uvec4(firePtFirst, firePtCount, flameFirst, flameCount);
    static_assert(sizeof(pc) == 48);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fireGroundPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fireGroundPipeLayout, 0, 1, &fireGroundDescSet, 0, nullptr);
    if (SAT_TERRAIN_STREAM && tcSupported)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fireGroundPipeLayout, 1, 1, &tcSet, 0, nullptr);
    vkCmdPushConstants(cmd, fireGroundPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (firePtCount + flameCount + 63) / 64, 1, 1);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
}

void SatelliteSim::destroyWildfireGround(VkDevice device)
{
    if (fireGroundPipe) vkDestroyPipeline(device, fireGroundPipe, nullptr);
    if (fireGroundPipeLayout) vkDestroyPipelineLayout(device, fireGroundPipeLayout, nullptr);
    if (fireGroundDescPool) vkDestroyDescriptorPool(device, fireGroundDescPool, nullptr);
    if (fireGroundDescLayout) vkDestroyDescriptorSetLayout(device, fireGroundDescLayout, nullptr);
    fireGroundPipe = VK_NULL_HANDLE;
    fireGroundPipeLayout = VK_NULL_HANDLE;
    fireGroundDescPool = VK_NULL_HANDLE;
    fireGroundDescLayout = VK_NULL_HANDLE;
    fireGroundDescSet = VK_NULL_HANDLE;
}
