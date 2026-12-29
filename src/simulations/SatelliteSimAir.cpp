// The haze (aerosol) of the air by place, season and day (2026-12-29, issue_20261228_181758: vivid red sunsets everywhere, "we
// need to be more aware of the conditions that form them").
//
// The renderer's Mie extinction (BETA_M_BASE, scale height 1.2 km) has a vertical optical depth of 0.028 at "Mie gain" 1: less than
// the cleanest places on Earth have. airMieGain() is what the sky, the clouds' sunlight, the land and the sea read instead: the
// gain at which the column holds the optical depth usual for where the eye stands. One value for the view, the mean of a disc
// around the point under the eye (300 km from the ground, wider from orbit), eased over about a second: no seam to see.
// Photometry (star and satellite magnitudes) keeps the plain setting: its extinction is a fitted one of its own.
//
// Aerosol optical depths at ~550 nm: sun photometers and satellites.
//   open Pacific 0.07, Atlantic 0.14 (Smirnov et al. 2002); southern Arizona 0.03 winter .. 0.11 summer; coastal Spain 0.18;
//   Delhi 0.82 +- 0.39 (AERONET Greater Noida 2010-12); the hot spots below: MODIS' multi-year means.
// The value is the column's over the sea; high ground stands above part of it (scale height 1.2 km), as real plateaus do.
#include "SatelliteSim.h"
#include "../FrameProfile.h"
#include <algorithm>
#include <cmath>

namespace
{
constexpr double kAodBase = 2.1e-5 * 1.1 * 1200.0;   // the renderer's own column at gain 1
// The share of an aerosol's optical depth the renderer takes (delta scaling, Joseph et al. 1976: 1 - w g^2, w ~ 0.95, g ~ 0.72):
// half of what haze scatters goes on nearly straight, and for a sky, a glow or a horizon it never left the beam. At the full
// depth a twilight under Delhi's air was black: the renderer's extinction loses that light for good.
constexpr double kForwardShare = 0.5;
constexpr double kMaxDepth = 0.2;
constexpr double kDeg = 3.14159265358979323846 / 180.0;

// Smooth value noise in [-1, 1] over the unit sphere x time.
double airNoise(double x, double y, double z)
{
    auto h = [](int64_t a, int64_t b, int64_t c) {
        uint64_t v = (uint64_t)a * 0x9E3779B97F4A7C15ull ^ (uint64_t)b * 0xC2B2AE3D27D4EB4Full ^ (uint64_t)c * 0x165667B19E3779F9ull;
        v ^= v >> 33; v *= 0xFF51AFD7ED558CCDull; v ^= v >> 33;
        return (double)(v >> 11) * (2.0 / 9007199254740992.0) - 1.0;
    };
    const double fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
    double u = x - fx, v = y - fy, w = z - fz, s = 0.0;
    u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v); w = w * w * (3 - 2 * w);
    for (int k = 0; k < 8; ++k)
        s += ((k & 1) ? u : 1 - u) * ((k & 2) ? v : 1 - v) * ((k & 4) ? w : 1 - w)
             * h((int64_t)fx + (k & 1), (int64_t)fy + ((k >> 1) & 1), (int64_t)fz + ((k >> 2) & 1));
    return s;
}

// The regions whose haze their land cover alone does not tell: centre (deg), reach (km), mean optical depth added.
struct AirHotSpot { double lat, lon, reachKm, aod; };
constexpr AirHotSpot kAirHotSpots[] = {
    {27.0, 80.0, 650.0, 0.50},    // the Ganges plain
    {24.0, 89.0, 450.0, 0.35},    // Bengal
    {33.0, 115.0, 750.0, 0.40},   // eastern China
    {30.0, 105.0, 350.0, 0.35},   // Sichuan
    {16.0, 0.0, 1300.0, 0.28},    // Sahel, western Sahara: dust
    {17.0, 17.0, 800.0, 0.32},    // the Bodele
    {15.0, -25.0, 900.0, 0.18},   // the dust's way over the Atlantic
    {22.0, 48.0, 900.0, 0.27},    // Arabia, the Gulf
    {39.0, 82.0, 450.0, 0.30},    // Taklamakan
    {5.0, 8.0, 600.0, 0.25},      // the Gulf of Guinea
    {-6.0, 18.0, 800.0, 0.18},    // Congo basin: smoke
};
} // namespace

double SatelliteSim::aerosolOpticalDepthAt(double latDeg, double lonDeg, double doy) const
{
    const double dry = wx::BiomeMap::seasonalDryness(latDeg, doy);
    double a = 0.08;
    switch (biomeMap.at(latDeg, lonDeg))
    {
    case wx::Biome::Water:           a = 0.07; break;
    case wx::Biome::Ice:             a = 0.035; break;
    case wx::Biome::Tundra:          a = 0.06; break;
    case wx::Biome::Boreal:          a = 0.07 + 0.05 * dry; break;
    case wx::Biome::TemperateForest: a = 0.13; break;
    case wx::Biome::TropicalForest:  a = 0.11 + 0.30 * dry; break;   // (its dry season burns)
    case wx::Biome::Grassland:       a = 0.10; break;
    case wx::Biome::Savanna:         a = 0.12 + 0.18 * dry; break;
    case wx::Biome::Shrubland:       a = 0.07; break;
    case wx::Biome::Desert:          a = 0.07; break;
    default: break;
    }
    return a + 0.20 * biomeMap.urbanAt(latDeg, lonDeg);
}

float SatelliteSim::airMieGain() const { return atmosMieGain * airMieMul_; }

void SatelliteSim::updateAirByPlace(double dtReal)
{
    if (hazeByPlace <= 0.0f || !biomeMap.ready())
    {
        airMieMul_ = 1.0f;
        airAodLog_ = 1e9;
        return;
    }
    FPROF_SCOPE("updateAirByPlace");
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const double eyeH = std::max((followActive ? followRadiusM : (double)obsEyeRadiusM()) - satphot::kEarthRadiusM, 0.0);
    const double tD = (double)simDayJ2000 + simSecInDay / 86400.0;
    const bool jump = airAodLog_ > 1e8 || glm::dot(up, airAt_) < std::cos(200.0 / 6371.0) || std::fabs(tD - airDay_) > 0.25;
    // The disc: 300 km, from orbit a third of the way to the horizon.
    const double reach = std::clamp(0.35 * std::sqrt(eyeH * (2.0 * satphot::kEarthRadiusM + eyeH)) / 1000.0, 300.0, 3000.0) / 6371.0;
    const glm::dvec3 east = glm::normalize(glm::cross(std::fabs(up.z) < 0.99 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0), up));
    const glm::dvec3 north = glm::cross(up, east);
    const double doy = std::fmod(tD, 365.2425) + 1.0;   // (J2000 is 1 January)
    double sA = 0.0, sW = 0.0;
    constexpr int kN = 96;                              // a sunflower under a Gaussian: 20-km texels never step
    for (int i = 0; i < kN; ++i)
    {
        const double r = std::sqrt((i + 0.5) / kN), th = 2.39996323 * i, w = std::exp(-2.5 * r * r);
        const glm::dvec3 q = glm::normalize(up + (east * std::cos(th) + north * std::sin(th)) * std::tan(std::min(r * reach, 1.2)));
        const double la = std::asin(std::clamp(q.z, -1.0, 1.0)) / kDeg, lo = std::atan2(q.y, q.x) / kDeg;
        double a = aerosolOpticalDepthAt(la, lo, doy);
        for (const AirHotSpot &h : kAirHotSpots)
        {
            const double ch = std::sin(la * kDeg) * std::sin(h.lat * kDeg)
                              + std::cos(la * kDeg) * std::cos(h.lat * kDeg) * std::cos((lo - h.lon) * kDeg);
            const double x = std::acos(std::clamp(ch, -1.0, 1.0)) * 6371.0 / h.reachKm;
            if (x < 3.0) a += h.aod * std::exp(-x * x);
        }
        // Humid air swells the haze, a cleared, dry one has less: by the cloud map.
        a *= 0.8 + 0.6 * cloudCoverAtEcef(q);
        sA += w * a; sW += w;
    }
    // The day's weather: a spell of a few days over ~1500 km, x / 1.7 at its ends (AERONET's daily spread is about half the mean).
    const glm::dvec3 g = up * 4.2;
    const double day = 0.65 * airNoise(g.x + 11.0, g.y + 0.37 * tD / 3.0, g.z + tD / 3.0) + 0.35 * airNoise(g.x * 2.3, g.y * 2.3 + tD / 1.3, g.z * 2.3 + 57.0);
    double lg = std::log(sA / sW) + 0.55 * std::clamp(1.8 * day, -1.0, 1.0);
    if (hazeFixedAod >= 0.0f) lg = std::log(std::max((double)hazeFixedAod, 1e-3));
    // Levels off towards kMaxDepth: at 0.4 (Delhi in full) the clouds, lit by the sky with its multiple scattering, stood brighter
    // than the clear sky behind them, whose own march has less of it.
    lg = std::log(kMaxDepth * (1.0 - std::exp(-kForwardShare * std::exp(lg) / kMaxDepth)));
    airAodLog_ = jump ? lg : airAodLog_ + (lg - airAodLog_) * (1.0 - std::exp(-std::max(dtReal, 0.0) / 1.0));
    airAt_ = up; airDay_ = tD;
    // The low Sun's hours only: the daytime sky (and the night's) is the look chosen by eye, and stays. Full from Sun +8 deg to -6,
    // none above +25 and below -14 ("clouds.haze_by_place_day": its share there; 1 = physical at every hour). From orbit the view
    // holds many places and hours at once: gone by 600 km up.
    auto ss = [](double a, double b, double x) { const double t = std::clamp((x - a) / (b - a), 0.0, 1.0); return t * t * (3.0 - 2.0 * t); };
    const double sunEl = std::asin(std::clamp((double)sunDirENU.w, -1.0, 1.0)) / kDeg;
    const double low = (1.0 - ss(8.0, 25.0, sunEl)) * ss(-14.0, -6.0, sunEl);
    const double share = (double)hazeByPlace * glm::mix((double)hazeByPlaceDay, 1.0, low) * (1.0 - ss(60e3, 600e3, eyeH));
    const float mul = (float)std::exp(share * (airAodLog_ - std::log(kAodBase)));
    // In steps of 0.7 %: the Sun's colour table is baked for the value, and a still view must not bake.
    if (jump || std::fabs(mul / airMieMul_ - 1.0f) > 0.007f) airMieMul_ = std::max(mul, 0.05f);
}
