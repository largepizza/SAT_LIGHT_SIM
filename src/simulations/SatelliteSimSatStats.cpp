// SatelliteSimSatStats.cpp — Satellite light statistics & megaconstellation profiling panel (2026-12-07).
//
// GPU pass: sat_orbit.comp compiled with -DSAT_STATS (sat_orbit_stats.comp.spv), reusing orbitDescSet (set 0)
// read-only so live frame rendering buffers are never mutated, and writing into set 1 (5 slots: slot 0 = live
// frame telemetry, slots 1..4 = fast headless GPU time-window sweeps). Zero GPU cost when the window is closed,
// not recording, and no sweep is active.
//
// Metrics (instantaneously re-sliced on CPU whenever mag threshold, Physical/Sky-Gated mode, elevation cutoff,
// grouping, or instrument preset changes):
//   - Visible count above mag threshold, sunlit count, active glints (<= mag 0), peak/median/P90 mag
//   - Per-constellation & per-category breakdown with click-to-highlight (constHighlight) and A/B baseline delta
//   - Integrated diffuse sky brightening (NSB): mag/arcsec^2, % over 22.0 mag/arcsec^2 natural dark sky,
//     delta mag/arcsec^2, ucd/m^2, plus unresolved faint-satellite fog (mag >= 6)
//   - Survey / astrophotography trail crossing rate (Bassa/Tyson geometric formula from exact GPU angular speeds)
//     and frame contamination probability 1 - exp(-lambda) across 4 instrument presets
//   - Sky-zone elevation breakdown (0-20 deg Horizon, 20-45 deg Mid, 45-90 deg Zenith)
//   - Time-window curves: Live rolling tape, Fast Night sweep (sunset -> sunrise), 24h sweep, and
//     Seasonal Solstice comparison (June 21 vs December 21 at current observer latitude) with twilight shading
//     and optional Solar Depression X-axis
//   - Self-describing CSV time-series and full JSON snapshot+sweep export into <user_data>/exports/

#include "../FrameProfile.h"
#include "../Log.h"
#include "../UIRenderer.h"
#include "../VulkanContext.h"
#include "SatPhotometry.h"
#include "SatelliteSim.h"
#include "UIPalette.h"
#include "UIKitTypes.h"
#include "clay.h"
#include "version.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace
{
constexpr double kPiS = 3.14159265358979323846;
constexpr double kDegPerRad = 180.0 / kPiS;
constexpr double kRadPerDeg = kPiS / 180.0;
constexpr double kJ2000UnixS = 946728000.0; // 2000-01-01 12:00:00 UTC
constexpr float  kMagBinMin  = -3.5f;       // bin 0: <= -3.5, bin b: (-3.5+0.5*(b-1), -3.5+0.5*b], bin 31: > 11.5
constexpr float  kMagBinStep = 0.5f;
constexpr uint32_t kMaxConst = 64u;
constexpr uint32_t kElBands  = 5u;
constexpr uint32_t kMagBins  = 32u;

// Disjoint GPU elevation bands: 0-10, 10-20, 20-30, 30-45, 45-90 deg.
constexpr float kElevCutoffDeg[4] = {0.0f, 10.0f, 20.0f, 30.0f};
constexpr int   kElevCutoffBand[4] = {0, 1, 2, 3}; // starting band index in 0..4
constexpr const char *kElevCutoffLabels[4] = {">0d", ">10d", ">20d", ">30d"};

// Instrument presets for expected satellite trail crossings per exposure.
struct InstrumentPreset
{
    const char *name;
    const char *shortName;
    float       fovDeg;     // circular equivalent FOV diameter (deg)
    float       exposureS;  // single frame exposure duration (s)
};
constexpr InstrumentPreset kInstruments[4] = {
    {"Rubin / LSST", "Rubin 3.5d/30s", 3.5f, 30.0f},
    {"Wide-field Astro", "Wide 3d/60s", 3.0f, 60.0f},
    {"Deep-sky Scope", "Deep 0.5d/300s", 0.5f, 300.0f},
    {"All-sky Camera", "All-sky 180d/30s", 180.0f, 30.0f},
};

// Category colors (readable on dark plot backgrounds, distinct from each other).
glm::vec3 categoryColor(const std::string &cat)
{
    if (cat == "Broadband")            return {0.35f, 0.82f, 1.00f};
    if (cat == "Orbital data centers") return {1.00f, 0.72f, 0.22f};
    if (cat == "Reflectors")           return {1.00f, 0.35f, 0.32f};
    if (cat == "Stations")             return {0.45f, 0.92f, 0.55f};
    if (cat == "Debris")               return {0.95f, 0.45f, 0.85f};
    if (cat == "GEO")                  return {0.72f, 0.62f, 1.00f};
    if (cat == "Science")              return {0.55f, 0.95f, 0.90f};
    if (cat == "Benchmarks")           return {0.82f, 0.82f, 0.86f};
    return {0.75f, 0.75f, 0.80f};
}

Clay_String csS(const char *s) { return Clay_String{false, (int32_t)std::strlen(s), s}; }

float flareToMagF(uint32_t flareBits)
{
    if (flareBits == 0u)
        return std::numeric_limits<float>::infinity();
    float fl = 0.0f;
    std::memcpy(&fl, &flareBits, sizeof(fl));
    if (fl <= 1e-20f)
        return std::numeric_limits<float>::infinity();
    return 6.0f - 2.5f * std::log10(fl / 0.008f);
}

int magThresholdMaxBin(float magThresh)
{
    int b = (int)std::floor((magThresh - kMagBinMin) / kMagBinStep + 0.001f);
    return std::clamp(b, 0, (int)kMagBins - 1);
}

// Howard Hinnant's civil date from days since 1970-01-01.
void civilFromDays(int64_t z, int &y, int &m, int &d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)((int64_t)yoe + era * 400);
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += (m <= 2);
}

int64_t daysFromCivil(int y, int m, int d)
{
    y -= (m <= 2);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned um = (unsigned)m;
    const unsigned doy = (153 * (um + (um > 2 ? -3u : 9u)) + 2) / 5 + (unsigned)d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void formatUtcStamp(double tJ2000, char *buf, size_t n, bool withDate, bool forFile = false)
{
    const double unixS = tJ2000 + kJ2000UnixS;
    const int64_t whole = (int64_t)std::floor(unixS + 0.5);
    int64_t day = whole >= 0 ? whole / 86400 : (whole - 86399) / 86400;
    int sec = (int)(whole - day * 86400);
    int y = 2000, mo = 1, d = 1;
    civilFromDays(day, y, mo, d);
    const int hh = sec / 3600;
    const int mm = (sec % 3600) / 60;
    const int ss = sec % 60;
    if (forFile)
        std::snprintf(buf, n, "%04d%02d%02d_%02d%02d%02dZ", y, mo, d, hh, mm, ss);
    else if (withDate)
        std::snprintf(buf, n, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, hh, mm, ss);
    else
        std::snprintf(buf, n, "%02d:%02d", hh, mm);
}

void formatLocalSolarOffset(double dtSecFromMidnight, char *buf, size_t n)
{
    // Local solar time centered on midnight (0h = 00:00, -6h = 18:00, +6h = 06:00).
    double hrs = std::fmod(dtSecFromMidnight / 3600.0 + 24.0, 24.0);
    int hh = (int)std::floor(hrs + 1e-4) % 24;
    int mm = (int)std::floor((hrs - std::floor(hrs)) * 60.0 + 0.5) % 60;
    std::snprintf(buf, n, "%02d:%02d", hh, mm);
}

// Observer ECI basis & Sun/Moon elevation at arbitrary sim time tJ2000.
void observerFrameAt(const glm::dvec3 &obsDirEcef, double obsRadiusM, double tJ2000,
                     glm::dvec3 &obsEci, glm::dvec3 &enuX, glm::dvec3 &enuY, glm::dvec3 &enuZ,
                     glm::dvec3 &sunEci, glm::dvec3 &moonEci, float &moonLight, float &sunElDeg, float &moonElDeg)
{
    const double gmst = earthRotationAngle(tJ2000);
    const double c = std::cos(gmst), s = std::sin(gmst);
    auto rot = [&](const glm::dvec3 &v) { return glm::dvec3(c * v.x - s * v.y, s * v.x + c * v.y, v.z); };

    const glm::dvec3 upEcef = glm::normalize(obsDirEcef);
    glm::dvec3 eastEcef = glm::cross(glm::dvec3(0.0, 0.0, 1.0), upEcef);
    eastEcef = (glm::length(eastEcef) > 1e-9) ? glm::normalize(eastEcef) : glm::dvec3(0.0, 1.0, 0.0);
    const glm::dvec3 northEcef = glm::cross(upEcef, eastEcef);

    enuX = rot(eastEcef);
    enuY = rot(northEcef);
    enuZ = rot(upEcef);
    obsEci = enuZ * obsRadiusM;

    sunEci = glm::normalize(sunDirEciAt(tJ2000));
    const glm::dvec3 moonPos = moonGeoEciAt(tJ2000);
    moonEci = (glm::length(moonPos) > 1.0) ? glm::normalize(moonPos) : glm::dvec3(1.0, 0.0, 0.0);

    // Krisciunas & Schaefer (1991) lunar phase law (light relative to full moon).
    const double cosPhase = std::clamp(glm::dot(moonEci, -sunEci), -1.0, 1.0);
    const double alphaDeg = std::acos(cosPhase) * kDegPerRad;
    moonLight = (float)std::pow(10.0, -0.4 * (0.026 * alphaDeg + 4.0e-9 * std::pow(alphaDeg, 4.0)));

    sunElDeg = (float)(std::asin(std::clamp(glm::dot(sunEci, enuZ), -1.0, 1.0)) * kDegPerRad);
    moonElDeg = (float)(std::asin(std::clamp(glm::dot(moonEci, enuZ), -1.0, 1.0)) * kDegPerRad);
}

// Compute derived sky-cap summary (NSB + trail rate + counts) directly from a GpuSatStatsSlot.
struct SliceMetrics
{
    uint32_t visibleCount = 0;
    uint32_t aboveHorizon = 0;
    uint32_t sunlitCount = 0;
    uint32_t glintCount = 0;      // mag <= 0.0 above elev cutoff
    float    peakMag = std::numeric_limits<float>::infinity();
    double   nsbPct = 0.0;        // % over 22.0 mag/arcsec^2 natural dark sky
    double   nsbFaintPct = 0.0;   // unresolved mag >= 6.0 fog % over 22.0
    double   nsbDeltaMag = 0.0;   // negative = brighter (mag/arcsec^2)
    double   nsbMagArcsec2 = 99.0;
    double   nsbUcdM2 = 0.0;      // added sky luminance in ucd/m^2
    double   trailsPerExp[4] = {};
    double   contamProb[4] = {};  // 1 - exp(-lambda)
    uint32_t zoneCounts[3] = {};  // 0-20, 20-45, 45-90 deg (above mag threshold)
    uint32_t magHist[kMagBins] = {};
    uint32_t magCdf[kMagBins] = {};
    uint32_t perConstVisible[kMaxConst] = {};
};

// Compute percentile magnitude from a 32-bin histogram of one group.
float histPercentileMag(const uint32_t bins[kMagBins], int maxBin, float frac)
{
    uint32_t total = 0;
    for (int b = 0; b <= maxBin; ++b)
        total += bins[b];
    if (total == 0u)
        return std::numeric_limits<float>::infinity();
    const double target = std::max(1.0, (double)total * (double)frac);
    uint32_t acc = 0;
    for (int b = 0; b <= maxBin; ++b)
    {
        acc += bins[b];
        if ((double)acc >= target)
            return kMagBinMin + (float)b * kMagBinStep - 0.25f;
    }
    return kMagBinMin + (float)maxBin * kMagBinStep;
}

struct TableRow
{
    std::string name;
    int         constIdx = -1; // >=0 in Constellation mode, -1 in Category mode
    uint32_t    visible = 0;
    uint32_t    sunlit = 0;
    uint32_t    aboveHoriz = 0;
    int         deltaVisible = 0;
    float       peakMag = std::numeric_limits<float>::infinity();
    float       medianMag = std::numeric_limits<float>::infinity();
    float       p90Mag = std::numeric_limits<float>::infinity();
    double      fluxSharePct = 0.0;
    glm::vec3   color{0.7f, 0.8f, 1.0f};
    bool        highlighted = false;
};

struct SweepJobItem
{
    double simT = 0.0;
    double xLocalSolarS = 0.0;
    int    series = 0; // 0 = primary, 1 = winter solstice
    int    index = 0;
};

std::string shortLegendName(const std::string &name)
{
    if (name.find("Starmind") != std::string::npos)
    {
        if (name.find("X-ring") != std::string::npos || name.find("sun-sync") != std::string::npos)
            return "Starmind SSO";
        if (name.find("30 deg") != std::string::npos)
            return "Starmind 30d";
    }
    if (name.find("Starlink Gen3 Direct") != std::string::npos) return "Starlink D2C";
    if (name.find("Starlink Gen3 Broad") != std::string::npos)  return "Starlink G3";
    if (name.find("Guowang-2 Mid") != std::string::npos)        return "Guowang Mid";
    if (name.find("Guowang-2 Polar") != std::string::npos)      return "Guowang Pol";
    if (name.find("Qianfan") != std::string::npos)              return "Qianfan";
    if (name.size() > 15) return name.substr(0, 14) + ".";
    return name;
}

std::string csvEscape(const std::string &s)
{
    bool need = false;
    for (char ch : s)
        if (ch == ',' || ch == '"' || ch == '\n') { need = true; break; }
    if (!need) return s;
    std::string out = "\"";
    for (char ch : s) { if (ch == '"') out += "\"\""; else out += ch; }
    out += '"';
    return out;
}
} // namespace

// ── Pimpl state (defined privately here so SatelliteSim.h stays light) ───────────────────────
struct SatelliteSim::SatStatsState
{
    struct StoredSample
    {
        double simT = 0.0;
        float  sunElevDeg = 0.0f;
        float  moonElevDeg = 0.0f;
        double xLocalSolarS = 0.0; // offset from local solar midnight (s), used by Solstice compare
        GpuSatStatsSlot slot{};
    };

    static SliceMetrics evaluateSlot(const GpuSatStatsSlot &slot, float magThresh, int elevIdx, bool skyGated)
    {
        SliceMetrics m{};
        const int elStart = kElevCutoffBand[std::clamp(elevIdx, 0, 3)];
        const int maxBin = magThresholdMaxBin(magThresh);
        const int glintMaxBin = magThresholdMaxBin(0.0f);
        const uint32_t *hist = skyGated ? slot.skyHist : slot.physHist;
        const uint32_t *omega = skyGated ? slot.skyOmegaSum : slot.physOmegaSum;
        const uint32_t *peaks = skyGated ? slot.skyPeakFlare : slot.physPeakFlare;

        for (uint32_t c = 0; c < kSatStatsMaxConst; ++c)
        {
            m.aboveHorizon += slot.totalAboveHoriz[c];
            m.sunlitCount += slot.totalSunlit[c];
            const float pm = flareToMagF(peaks[c]);
            if (pm < m.peakMag)
                m.peakMag = pm;

            uint32_t cVis = 0;
            for (int eb = 0; eb < (int)kSatStatsElBands; ++eb)
            {
                const uint32_t base = (c * kSatStatsElBands + (uint32_t)eb) * kSatStatsMagBins;
                const int zone = (eb <= 1) ? 0 : (eb <= 3 ? 1 : 2);
                for (int b = 0; b < (int)kSatStatsMagBins; ++b)
                {
                    const uint32_t cnt = hist[base + (uint32_t)b];
                    if (cnt == 0u)
                        continue;
                    if (b <= maxBin)
                        m.zoneCounts[zone] += cnt;
                    if (eb >= elStart)
                    {
                        m.magHist[b] += cnt;
                        if (b <= maxBin)
                            cVis += cnt;
                        if (b <= glintMaxBin)
                            m.glintCount += cnt;
                    }
                }
            }
            m.perConstVisible[c] = cVis;
            m.visibleCount += cVis;
        }

        uint32_t run = 0;
        for (int b = 0; b < (int)kSatStatsMagBins; ++b)
        {
            run += m.magHist[b];
            m.magCdf[b] = run;
        }

        const double sinElMin = std::sin((double)kElevCutoffDeg[std::clamp(elevIdx, 0, 3)] * kRadPerDeg);
        const double omegaCapSr = std::max(1e-6, 2.0 * kPiS * (1.0 - sinElMin));
        const double arcsecPerRad = 180.0 * 3600.0 / kPiS;
        const double omegaCapArcsec2 = omegaCapSr * arcsecPerRad * arcsecPerRad;

        double fluxMag0 = 0.0;
        double fluxFaintMag0 = 0.0;
        for (int eb = elStart; eb < (int)kSatStatsElBands; ++eb)
        {
            fluxMag0 += (double)slot.physFluxBand[eb] * 1.0e-5;
            fluxFaintMag0 += (double)slot.physFluxFaintBand[eb] * 1.0e-5;
        }
        const double fNatArcsec2 = std::pow(10.0, -0.4 * 22.0);
        const double fSatArcsec2 = fluxMag0 / omegaCapArcsec2;
        const double fFaintArcsec2 = fluxFaintMag0 / omegaCapArcsec2;
        m.nsbPct = 100.0 * (fSatArcsec2 / fNatArcsec2);
        m.nsbFaintPct = 100.0 * (fFaintArcsec2 / fNatArcsec2);
        m.nsbDeltaMag = -2.5 * std::log10(1.0 + fSatArcsec2 / fNatArcsec2);
        m.nsbMagArcsec2 = (fSatArcsec2 > 1e-30) ? (-2.5 * std::log10(fSatArcsec2)) : 99.0;
        m.nsbUcdM2 = 171.2 * (fSatArcsec2 / fNatArcsec2);

        double omegaSumRadS = 0.0;
        for (int eb = elStart; eb < (int)kSatStatsElBands; ++eb)
            for (int b = 0; b <= maxBin; ++b)
                omegaSumRadS += (double)omega[(uint32_t)eb * kSatStatsMagBins + (uint32_t)b] * 1.0e-5;

        for (int k = 0; k < 4; ++k)
        {
            const double theta = (double)kInstruments[k].fovDeg * kRadPerDeg;
            const double T = (double)kInstruments[k].exposureS;
            const double areaFov = (kInstruments[k].fovDeg >= 179.0f) ? omegaCapSr : (0.25 * kPiS * theta * theta);
            const double expected = (kInstruments[k].fovDeg >= 179.0f)
                                        ? (double)m.visibleCount + (omegaSumRadS * T / (2.0 * kPiS))
                                        : (theta * T * omegaSumRadS + areaFov * (double)m.visibleCount) / omegaCapSr;
            m.trailsPerExp[k] = expected;
            m.contamProb[k] = 1.0 - std::exp(-std::max(0.0, expected));
        }

        return m;
    }

    static std::vector<TableRow> buildBreakdownRows(const SatelliteSim &sim, const GpuSatStatsSlot &slot,
                                                    const GpuSatStatsSlot *baseline, float magThresh, int elevIdx,
                                                    bool skyGated, bool byCategory)
    {
        const int elStart = kElevCutoffBand[std::clamp(elevIdx, 0, 3)];
        const int maxBin = magThresholdMaxBin(magThresh);
        const uint32_t *hist = skyGated ? slot.skyHist : slot.physHist;
        const uint32_t *peaks = skyGated ? slot.skyPeakFlare : slot.physPeakFlare;
        const uint32_t *bHist = baseline ? (skyGated ? baseline->skyHist : baseline->physHist) : nullptr;

        double totalFlux = 0.0;
        for (uint32_t c = 0; c < kSatStatsMaxConst; ++c)
            totalFlux += (double)slot.physFluxSum[c];

        const size_t nConst = sim.constellations.size();
        std::vector<TableRow> rows;

        if (!byCategory)
        {
            for (uint32_t c = 0; c < kSatStatsMaxConst; ++c)
            {
                const bool validC = (c < nConst);
                uint32_t cBins[kSatStatsMagBins]{};
                uint32_t vis = 0, bVis = 0;
                for (int eb = elStart; eb < (int)kSatStatsElBands; ++eb)
                {
                    const uint32_t base = (c * kSatStatsElBands + (uint32_t)eb) * kSatStatsMagBins;
                    for (int b = 0; b <= maxBin; ++b)
                    {
                        const uint32_t v = hist[base + (uint32_t)b];
                        cBins[b] += v;
                        vis += v;
                        if (bHist)
                            bVis += bHist[base + (uint32_t)b];
                    }
                }
                if (slot.totalAboveHoriz[c] == 0u && vis == 0u && bVis == 0u)
                    continue;
                TableRow r;
                r.name = validC ? sim.constellations[c].name : "Other";
                r.constIdx = validC ? (int)c : -1;
                r.visible = vis;
                r.sunlit = slot.totalSunlit[c];
                r.aboveHoriz = slot.totalAboveHoriz[c];
                r.deltaVisible = (int)vis - (int)bVis;
                r.peakMag = flareToMagF(peaks[c]);
                r.medianMag = histPercentileMag(cBins, maxBin, 0.50f);
                r.p90Mag = histPercentileMag(cBins, maxBin, 0.10f);
                r.fluxSharePct = (totalFlux > 0.0) ? (100.0 * (double)slot.physFluxSum[c] / totalFlux) : 0.0;
                r.color = validC ? sim.orbitLineColor(sim.constellations[c]) : glm::vec3(0.75f);
                r.highlighted = validC ? sim.constellations[c].highlight : false;
                rows.push_back(std::move(r));
            }
        }
        else
        {
            struct CatAcc
            {
                std::string name;
                uint32_t    vis = 0, sunlit = 0, above = 0, bVis = 0;
                float       peakMag = std::numeric_limits<float>::infinity();
                double      flux = 0.0;
                uint32_t    bins[kSatStatsMagBins]{};
                bool        anyHl = false;
            };
            std::vector<CatAcc> cats;
            auto findCat = [&](const std::string &name) -> CatAcc & {
                for (auto &ca : cats)
                    if (ca.name == name)
                        return ca;
                cats.push_back(CatAcc{name});
                return cats.back();
            };
            for (uint32_t c = 0; c < kSatStatsMaxConst; ++c)
            {
                const bool validC = (c < nConst);
                uint32_t vis = 0, bVis = 0;
                uint32_t cBins[kSatStatsMagBins]{};
                for (int eb = elStart; eb < (int)kSatStatsElBands; ++eb)
                {
                    const uint32_t base = (c * kSatStatsElBands + (uint32_t)eb) * kSatStatsMagBins;
                    for (int b = 0; b <= maxBin; ++b)
                    {
                        const uint32_t v = hist[base + (uint32_t)b];
                        cBins[b] += v;
                        vis += v;
                        if (bHist)
                            bVis += bHist[base + (uint32_t)b];
                    }
                }
                if (slot.totalAboveHoriz[c] == 0u && vis == 0u && bVis == 0u)
                    continue;
                const std::string cat = validC ? sim.constCategoryOf(sim.constellations[c]) : "Other";
                CatAcc &ca = findCat(cat);
                ca.vis += vis;
                ca.bVis += bVis;
                ca.sunlit += slot.totalSunlit[c];
                ca.above += slot.totalAboveHoriz[c];
                ca.flux += (double)slot.physFluxSum[c];
                ca.peakMag = std::min(ca.peakMag, flareToMagF(peaks[c]));
                if (validC && sim.constellations[c].highlight)
                    ca.anyHl = true;
                for (int b = 0; b <= maxBin; ++b)
                    ca.bins[b] += cBins[b];
            }
            for (const auto &ca : cats)
            {
                TableRow r;
                r.name = ca.name;
                r.constIdx = -1;
                r.visible = ca.vis;
                r.sunlit = ca.sunlit;
                r.aboveHoriz = ca.above;
                r.deltaVisible = (int)ca.vis - (int)ca.bVis;
                r.peakMag = ca.peakMag;
                r.medianMag = histPercentileMag(ca.bins, maxBin, 0.50f);
                r.p90Mag = histPercentileMag(ca.bins, maxBin, 0.10f);
                r.fluxSharePct = (totalFlux > 0.0) ? (100.0 * ca.flux / totalFlux) : 0.0;
                r.color = categoryColor(ca.name);
                r.highlighted = ca.anyHl;
                rows.push_back(std::move(r));
            }
        }

        std::sort(rows.begin(), rows.end(), [](const TableRow &a, const TableRow &b) {
            if (a.visible != b.visible) return a.visible > b.visible;
            if (a.sunlit != b.sunlit)   return a.sunlit > b.sunlit;
            return a.aboveHoriz > b.aboveHoriz;
        });
        return rows;
    }
    // Filter & UI state
    int   tab = 0;            // 0 = Counts, 1 = Over Time, 2 = Distribution
    int   magMode = 0;        // 0 = Physical V, 1 = Sky-Gated
    int   elevIdx = 2;        // 0 = >0d, 1 = >10d, 2 = >20d, 3 = >30d
    float magThresh = 7.0f;   // IAU / Rubin default
    int   groupMode = 0;      // 0 = Constellation, 1 = Category
    int   instIdx = 0;        // 0 = Rubin, 1 = Wide, 2 = Deep, 3 = All-sky
    int   curveMode = 0;      // 0 = Live, 1 = Night, 2 = 24h, 3 = Solstices
    int   curveMetric = 0;    // 0 = Counts, 1 = Trails/Exp, 2 = Sky NSB %
    int   xAxisMode = 0;      // 0 = Time, 1 = Sun Elev (deg)
    int   distMode = 0;       // 0 = Cumulative (CDF), 1 = Histogram
    bool  liveRecording = true;

    // Latest live snapshot
    bool            hasLive = false;
    double          liveSimT = 0.0;
    float           liveSunElevDeg = 0.0f;
    float           liveMoonElevDeg = 0.0f;
    uint64_t        liveGen = 0;
    GpuSatStatsSlot liveSlot{};

    // Rolling live tape
    std::vector<StoredSample> liveTape;
    double lastTapeSimT = -1e300;
    glm::dvec3 lastTapeObsDir{0.0};

    // Fast GPU sweep state
    int                       sweepGen = 0;
    int                       sweepMode = 0; // 1 = Night, 2 = 24h, 3 = Solstices
    bool                      sweepRunning = false;
    int                       sweepNextDispatch = 0;
    int                       sweepCompleted = 0;
    int                       sweepTotal = 0;
    std::vector<SweepJobItem> sweepQueue;
    std::vector<StoredSample> sweepPrimary;
    std::vector<StoredSample> sweepSecondary; // Winter solstice in mode 3
    std::vector<uint8_t>      sweepPrimaryDone;
    std::vector<uint8_t>      sweepSecondaryDone;
    std::string               sweepLabel;

    // Pinned A/B baseline
    bool                      hasBaseline = false;
    std::string               baselineLabel;
    GpuSatStatsSlot           baselineSlot{};
    std::vector<StoredSample> baselineCurve;

    // A phone's round: one moment's numbers in short dispatches over several frames (recordSatStatsRound). Everything the
    // shader is told stays that of the frame it began in; the window gets it when the last piece has run.
    struct Round
    {
        uint32_t mask = 0;            // its slots; 0: none under way
        uint32_t at = 0, groups = 0;  // pieces done, groups a slot
        SatOrbitPC pc[kSatStatsSlots]{};
        GpuSatStatsParams params[kSatStatsSlots]{};
        SatStatsDispatchedSlot meta[kSatStatsSlots]{};
        double epochT0 = 0.0;         // the orbit epoch pc.deltaT counts from
        int sweepGen = 0, taken = 0;  // samples of the sweep's queue in it
        // What it can not go on without: the same satellites, shown and lit the same way.
        uint32_t rosterGen = 0;
        std::vector<bool> shown;
        float bright = 0.0f, mirror = 0.0f;
        uint32_t pieces() const { return (groups + SatelliteSim::kOrbitPiece - 1) / SatelliteSim::kOrbitPiece; }
    } round;

    // Export status toast
    std::string exportMsg;
    bool        exportOk = true;

    // Persistent UI plot & table interaction state (Clay keeps pointers until record())
    static constexpr int kMaxPlotSeries = 12;
    std::vector<double>       plotX[kMaxPlotSeries];
    std::vector<float>        plotY[kMaxPlotSeries];
    std::string               plotNames[kMaxPlotSeries];
    PlotViewState             curvePlotState;

    std::vector<double>       distX[4];
    std::vector<float>        distY[4];
    PlotViewState             distPlotState;

    int   countsSortCol = 1; // 0=Name, 1=Vis, 2=Delta, 3=Lit, 4=Peak, 5=Med
    bool  countsSortAsc = false;
    bool  magScrubbing = false;
    float magScrubStartX = 0.0f;
    float magScrubStartVal = 6.0f;
    char  threshTagBuf[24]{};
};

// ── GPU pipeline creation / teardown ─────────────────────────────────────────────────────────
void SatelliteSim::createSatStats(VulkanContext &ctx)
{
    if (!satStats_)
        satStats_ = std::make_shared<SatStatsState>();

    ctx.createBuffer(sizeof(GpuSatStatsParams) * kSatStatsSlots,
                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satStatsParamsBuf, satStatsParamsMem);
    ctx.createBuffer(sizeof(GpuSatStatsSlot) * kSatStatsSlots,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satStatsBuf, satStatsMem);
    rbSatStats = ctx.readbackCreate(sizeof(GpuSatStatsSlot) * kSatStatsSlots, &satStatsMapped, "satStats");

    VkDescriptorSetLayoutBinding bindings[2] = {};
    bindings[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    bindings[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = bindings;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &satStatsDescLayout);

    VkDescriptorPoolSize ps[2] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
    };
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &satStatsDescPool);

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = satStatsDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &satStatsDescLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &satStatsDescSet);

    VkDescriptorBufferInfo pInfo{satStatsParamsBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo sInfo{satStatsBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[2] = {};
    writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satStatsDescSet, 0, 0, 1,
                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &pInfo, nullptr};
    writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satStatsDescSet, 1, 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sInfo, nullptr};
    vkUpdateDescriptorSets(ctx.device, 2, writes, 0, nullptr);

    const VkDescriptorSetLayout sets[2] = {orbitDescLayout, satStatsDescLayout};
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &satStatsPipeLayout);

    VkShaderModule mod = ctx.loadShader(phone::active() ? "shaders/sat_orbit_stats_phone.comp.spv" : "shaders/sat_orbit_stats.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod,
                "main", nullptr};
    ci.layout = satStatsPipeLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &satStatsPipeline) != VK_SUCCESS)
        satStatsPipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(ctx.device, mod, nullptr);
}

void SatelliteSim::destroySatStats(VkDevice device)
{
    if (satStatsPipeline)   vkDestroyPipeline(device, satStatsPipeline, nullptr);
    if (satStatsPipeLayout) vkDestroyPipelineLayout(device, satStatsPipeLayout, nullptr);
    if (satStatsDescPool)   vkDestroyDescriptorPool(device, satStatsDescPool, nullptr);
    if (satStatsDescLayout) vkDestroyDescriptorSetLayout(device, satStatsDescLayout, nullptr);
    if (satStatsBuf)        vkDestroyBuffer(device, satStatsBuf, nullptr);
    if (satStatsMem)        vmaFreeMem(device, satStatsMem, nullptr);
    if (satStatsParamsBuf)  vkDestroyBuffer(device, satStatsParamsBuf, nullptr);
    if (satStatsParamsMem)  vmaFreeMem(device, satStatsParamsMem, nullptr);
    if (ctx_ && rbSatStats >= 0) ctx_->readbackDestroy(rbSatStats);
    satStatsPipeline = VK_NULL_HANDLE;
    satStatsPipeLayout = VK_NULL_HANDLE;
    satStatsDescPool = VK_NULL_HANDLE;
    satStatsDescLayout = VK_NULL_HANDLE;
    satStatsBuf = VK_NULL_HANDLE;
    satStatsMem = VK_NULL_HANDLE;
    satStatsParamsBuf = VK_NULL_HANDLE;
    satStatsParamsMem = VK_NULL_HANDLE;
    rbSatStats = -1;
}

void SatelliteSim::satStatsWant(int frames)
{
    const uint64_t f = (ctx_ ? ctx_->frameIndex : 0) + (uint64_t)std::max(frames, 1);
    satStatsWantFrame = std::max(satStatsWantFrame, f);
}

// ── Fast GPU sweep planner (Night / 24h / June vs December Solstice) ─────────────────────────
void SatelliteSim::satStatsStartSweep(int mode)
{
    if (!satStats_)
        satStats_ = std::make_shared<SatStatsState>();
    auto &st = *satStats_;
    st.curveMode = std::clamp(mode, 0, 3);
    if (st.curveMode == 0)
    {
        st.sweepRunning = false;
        return;
    }

    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dvec3 obsU = glm::normalize(glm::dvec3(obsDir));
    const double obsR = (double)obsEyeRadiusM();
    auto sunElAt = [&](double t) -> double {
        glm::dvec3 o, ex, ey, ez, s, m;
        float ml = 0.0f, se = 0.0f, me = 0.0f;
        observerFrameAt(obsU, obsR, t, o, ex, ey, ez, s, m, ml, se, me);
        return (double)se;
    };

    st.sweepQueue.clear();
    st.sweepPrimary.clear();
    st.sweepSecondary.clear();
    st.sweepPrimaryDone.clear();
    st.sweepSecondaryDone.clear();
    st.sweepMode = st.curveMode;
    ++st.sweepGen;
    st.sweepNextDispatch = 0;
    st.sweepCompleted = 0;

    if (st.curveMode == 1)
    {
        // Next Night (Sunset -> Sunrise, with 30-min margin each side).
        const double step = 300.0; // 5 min
        double tStart = tNow, tEnd = tNow + 86400.0;
        const bool nowDark = sunElAt(tNow) <= 0.0;
        bool foundNight = false;
        if (nowDark)
        {
            // Walk back up to 18h to find sunset, forward up to 18h to find sunrise.
            double tSet = tNow, tRise = tNow;
            bool gotSet = false, gotRise = false;
            for (int k = 1; k <= 216; ++k)
            {
                if (sunElAt(tNow - k * step) > 0.0) { tSet = tNow - k * step; gotSet = true; break; }
            }
            for (int k = 1; k <= 216; ++k)
            {
                if (sunElAt(tNow + k * step) > 0.0) { tRise = tNow + k * step; gotRise = true; break; }
            }
            if (gotSet && gotRise && (tRise - tSet) >= 1800.0 && (tRise - tSet) <= 86400.0)
            {
                tStart = tSet - 1800.0;
                tEnd = tRise + 1800.0;
                foundNight = true;
            }
        }
        else
        {
            // Walk forward up to 24h to find next sunset, then onward to sunrise.
            double tSet = tNow, tRise = tNow;
            bool gotSet = false, gotRise = false;
            for (int k = 1; k <= 288; ++k)
            {
                if (sunElAt(tNow + k * step) <= 0.0) { tSet = tNow + (k - 1) * step; gotSet = true; break; }
            }
            if (gotSet)
            {
                for (int k = 1; k <= 288; ++k)
                {
                    if (sunElAt(tSet + k * step) > 0.0) { tRise = tSet + k * step; gotRise = true; break; }
                }
            }
            if (gotSet && gotRise && (tRise - tSet) >= 1800.0 && (tRise - tSet) <= 86400.0)
            {
                tStart = tSet - 1800.0;
                tEnd = tRise + 1800.0;
                foundNight = true;
            }
        }
        if (!foundNight)
        {
            // Polar summer/winter: sweep 24h centered on local solar midnight.
            double bestT = tNow, bestEl = 999.0;
            for (int k = 0; k < 288; ++k)
            {
                const double tk = tNow + k * step;
                const double el = sunElAt(tk);
                if (el < bestEl) { bestEl = el; bestT = tk; }
            }
            tStart = bestT - 43200.0;
            tEnd = bestT + 43200.0;
        }
        const int nPts = std::clamp((int)std::round((tEnd - tStart) / 300.0) + 1, 48, 289);
        st.sweepPrimary.resize((size_t)nPts);
        st.sweepPrimaryDone.assign((size_t)nPts, 0);
        for (int i = 0; i < nPts; ++i)
        {
            const double frac = (nPts > 1) ? (double)i / (double)(nPts - 1) : 0.0;
            st.sweepQueue.push_back({tStart + frac * (tEnd - tStart), 0.0, 0, i});
        }
        char b0[32], b1[32];
        formatUtcStamp(tStart, b0, sizeof(b0), false);
        formatUtcStamp(tEnd, b1, sizeof(b1), false);
        st.sweepLabel = std::string("Night ") + b0 + " - " + b1 + " UTC";
    }
    else if (st.curveMode == 2)
    {
        // Full 24h at 5-min cadence (289 points).
        const int nPts = 289;
        st.sweepPrimary.resize((size_t)nPts);
        st.sweepPrimaryDone.assign((size_t)nPts, 0);
        for (int i = 0; i < nPts; ++i)
            st.sweepQueue.push_back({tNow + (double)i * 300.0, 0.0, 0, i});
        char b0[32];
        formatUtcStamp(tNow, b0, sizeof(b0), false);
        st.sweepLabel = std::string("24h from ") + b0 + " UTC";
    }
    else
    {
        // Seasonal comparison: June 21 vs December 21 of the sim's current year, aligned on local solar midnight.
        const int64_t whole = (int64_t)std::floor(tNow + kJ2000UnixS);
        const int64_t day = whole >= 0 ? whole / 86400 : (whole - 86399) / 86400;
        int y = 2036, mo = 1, d = 1;
        civilFromDays(day, y, mo, d);
        auto midnightOf = [&](int month, int dom) -> double {
            const double t0 = (double)daysFromCivil(y, month, dom) * 86400.0 - kJ2000UnixS;
            double bestT = t0, bestEl = 999.0;
            for (int k = 0; k < 288; ++k)
            {
                const double tk = t0 + (double)k * 300.0;
                const double el = sunElAt(tk);
                if (el < bestEl) { bestEl = el; bestT = tk; }
            }
            return bestT;
        };
        const double tJunMid = midnightOf(6, 21);
        const double tDecMid = midnightOf(12, 21);
        const int nPts = 145; // 10-min cadence over [-12h, +12h]
        st.sweepPrimary.resize((size_t)nPts);
        st.sweepSecondary.resize((size_t)nPts);
        st.sweepPrimaryDone.assign((size_t)nPts, 0);
        st.sweepSecondaryDone.assign((size_t)nPts, 0);
        for (int i = 0; i < nPts; ++i)
        {
            const double off = -43200.0 + (double)i * 600.0;
            st.sweepQueue.push_back({tJunMid + off, off, 0, i});
            st.sweepQueue.push_back({tDecMid + off, off, 1, i});
        }
        st.sweepLabel = "Jun 21 vs Dec 21 (" + std::to_string(y) + ", local solar time)";
    }

    st.sweepTotal = (int)st.sweepQueue.size();
    st.sweepRunning = (st.sweepTotal > 0);
    satStatsWant(st.sweepTotal / 4 + 8);
}

// ── GPU readback collection & dispatch ───────────────────────────────────────────────────────
void SatelliteSim::satStatsCollect(VulkanContext &ctx)
{
    const uint32_t fSlot = ctx.frameSlot;
    const uint32_t mask = satStatsSlotMaskS[fSlot];
    if (mask == 0u)
        return;
    satStatsSlotMaskS[fSlot] = 0u;
    if (!satStatsMapped || !satStats_)
        return;

    const auto *slots = reinterpret_cast<const GpuSatStatsSlot *>(satStatsMapped);
    auto &st = *satStats_;

    for (uint32_t s = 0u; s < kSatStatsSlots; ++s)
    {
        if ((mask & (1u << s)) == 0u)
            continue;
        const SatStatsDispatchedSlot &meta = satStatsDispatchedS[fSlot][s];
        if (meta.sweepId == 0)
        {
            st.liveSlot = slots[s];
            st.liveSimT = meta.simT;
            st.liveSunElevDeg = meta.sunElevDeg;
            st.liveMoonElevDeg = meta.moonElevDeg;
            st.hasLive = true;
            ++st.liveGen;

            // Append to live rolling tape when recording and sim time moved (or first sample).
            if (st.liveRecording)
            {
                const glm::dvec3 curObs = glm::length(meta.obs) > 0.5 ? meta.obs : glm::normalize(glm::dvec3(obsDir));
                const bool movedFar =
                    (st.liveTape.size() > 0) && (glm::length(curObs - st.lastTapeObsDir) > 0.02); // > ~1.1 deg
                if (movedFar)
                {
                    st.liveTape.clear();
                    st.lastTapeSimT = -1e300;
                }
                const double dtSim = std::abs(meta.simT - st.lastTapeSimT);
                const bool timeWentBack = (st.lastTapeSimT > -1e200) && (meta.simT + 0.5 < st.lastTapeSimT);
                if (timeWentBack)
                {
                    st.liveTape.clear();
                    st.lastTapeSimT = -1e300;
                }
                if (st.liveTape.empty() || dtSim >= 10.0)
                {
                    SatStatsState::StoredSample smp;
                    smp.simT = meta.simT;
                    smp.sunElevDeg = meta.sunElevDeg;
                    smp.moonElevDeg = meta.moonElevDeg;
                    smp.slot = slots[s];
                    st.liveTape.push_back(smp);
                    st.lastTapeSimT = meta.simT;
                    st.lastTapeObsDir = curObs;
                    // Keep memory bounded: decimate by 2x when exceeding 360 live samples.
                    if (st.liveTape.size() > 360u)
                    {
                        std::vector<SatStatsState::StoredSample> dec;
                        dec.reserve(200);
                        for (size_t k = 0; k < st.liveTape.size(); k += 2)
                            dec.push_back(st.liveTape[k]);
                        if ((st.liveTape.size() & 1u) == 0u)
                            dec.push_back(st.liveTape.back());
                        st.liveTape.swap(dec);
                    }
                }
            }
        }
        else if (meta.sweepId == st.sweepGen)
        {
            if (meta.sweepSeries == 0 && meta.sweepIndex >= 0 && meta.sweepIndex < (int)st.sweepPrimary.size())
            {
                if (!st.sweepPrimaryDone[(size_t)meta.sweepIndex])
                {
                    auto &dst = st.sweepPrimary[(size_t)meta.sweepIndex];
                    dst.simT = meta.simT;
                    dst.sunElevDeg = meta.sunElevDeg;
                    dst.moonElevDeg = meta.moonElevDeg;
                    if (meta.sweepIndex < (int)st.sweepQueue.size())
                        dst.xLocalSolarS = (st.sweepMode == 3) ? (-43200.0 + (double)meta.sweepIndex * 600.0) : 0.0;
                    dst.slot = slots[s];
                    st.sweepPrimaryDone[(size_t)meta.sweepIndex] = 1;
                    ++st.sweepCompleted;
                }
            }
            else if (meta.sweepSeries == 1 && meta.sweepIndex >= 0 && meta.sweepIndex < (int)st.sweepSecondary.size())
            {
                if (!st.sweepSecondaryDone[(size_t)meta.sweepIndex])
                {
                    auto &dst = st.sweepSecondary[(size_t)meta.sweepIndex];
                    dst.simT = meta.simT;
                    dst.sunElevDeg = meta.sunElevDeg;
                    dst.moonElevDeg = meta.moonElevDeg;
                    dst.xLocalSolarS = -43200.0 + (double)meta.sweepIndex * 600.0;
                    dst.slot = slots[s];
                    st.sweepSecondaryDone[(size_t)meta.sweepIndex] = 1;
                    ++st.sweepCompleted;
                }
            }
            if (st.sweepCompleted >= st.sweepTotal)
                st.sweepRunning = false;
        }
    }
}

void SatelliteSim::recordSatStats(VkCommandBuffer cmd, VulkanContext &ctx, const SatOrbitPC &livePc)
{
    satStatsCollect(ctx);
    if (!satStatsPipeline || !satStatsBuf || !satStatsParamsBuf || !satStats_)
        return;

    auto &st = *satStats_;
    if (st.round.mask)
    {
        if (phoneRest() && !satStatsRoundStale())
        {
            recordSatStatsRound(cmd, ctx);
            return;
        }
        satStatsRoundDrop();
    }
    const int sweepFrom = st.sweepNextDispatch;
    const bool wantLive = satStatsChrome.open || (ctx.frameIndex <= satStatsWantFrame);
    const bool wantSweep = st.sweepRunning && (st.sweepNextDispatch < (int)st.sweepQueue.size());
    if (!wantLive && !wantSweep)
        return;

    const uint32_t dispatchCount = (poolIdx0() + kPoolGpu + 63u) / 64u;
    if (dispatchCount == 0u)
        return;

    GpuSatStatsParams paramsBatch[kSatStatsSlots]{};
    SatOrbitPC        pcBatch[kSatStatsSlots]{};
    uint32_t          activeMask = 0u;
    uint32_t          hiSlot = 0u;

    const double epochT0 = (double)orbitEpochDay * 86400.0 + orbitEpochSec;
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double kEpoch = kesslerEpoch();
    auto scenNowSecAt = [&](double t) -> int32_t {
        return (int32_t)std::clamp(std::floor(t - kEpoch), -2147483000.0, 2147483000.0);
    };
    const int32_t curScenNowSec = scenNowSecAt(tNow);
    const glm::dvec3 obsU = glm::normalize(glm::dvec3(obsDir));
    const double obsR = followActive ? followRadiusM : (double)obsEyeRadiusM();

    auto fillLightDome = [&](GpuSatStatsParams &p) {
        for (int i = 0; i < 4; ++i)
            p.lightDome[i] = glm::vec4(lightDomeAz[i * 4 + 0], lightDomeAz[i * 4 + 1],
                                       lightDomeAz[i * 4 + 2], lightDomeAz[i * 4 + 3]);
    };

    // Slot 0: live frame snapshot.
    if (wantLive)
    {
        activeMask |= 1u;
        hiSlot = 0u;
        pcBatch[0] = livePc;
        pcBatch[0].padMask0 = 0u;
        const double dT = tNow - epochT0;
        const float dTHi = (float)dT;
        const float dTLo = (float)(dT - (double)dTHi);
        pcBatch[0].deltaT = dTHi;

        paramsBatch[0].moonDirECI_light = glm::vec4(moonDirECI, std::max(moonDirENU.w, 0.0f));
        paramsBatch[0].skyTerms = glm::vec4(extinctionCoeff, daySuppression, moonSuppression, dTLo);
        paramsBatch[0].meta = glm::ivec4(curScenNowSec, 1, 0, 0);
        fillLightDome(paramsBatch[0]);

        SatStatsDispatchedSlot &meta = satStatsDispatchedS[ctx.frameSlot][0];
        meta.simT = tNow;
        meta.sunElevDeg = (float)(std::asin(std::clamp(glm::dot(glm::dvec3(sunDirECI), glm::dvec3(eci2enuZ)), -1.0, 1.0)) * kDegPerRad);
        meta.moonElevDeg = (float)(std::asin(std::clamp(glm::dot(glm::dvec3(moonDirECI), glm::dvec3(eci2enuZ)), -1.0, 1.0)) * kDegPerRad);
        meta.sweepId = 0;
        meta.sweepIndex = -1;
        meta.sweepSeries = 0;
    }

    // Slots 1..4: up to 4 sweep samples concurrently in this frame.
    if (wantSweep)
    {
        for (uint32_t s = 1u; s < kSatStatsSlots && st.sweepNextDispatch < (int)st.sweepQueue.size(); ++s)
        {
            const SweepJobItem &item = st.sweepQueue[(size_t)st.sweepNextDispatch++];
            activeMask |= (1u << s);
            hiSlot = s;

            glm::dvec3 obsEciD, ex, ey, ez, sunD, moonD;
            float moonLight = 0.0f, sunElDeg = 0.0f, moonElDeg = 0.0f;
            observerFrameAt(obsU, obsR, item.simT, obsEciD, ex, ey, ez, sunD, moonD, moonLight, sunElDeg, moonElDeg);

            const double dT = item.simT - epochT0;
            const float dTHi = (float)dT;
            const float dTLo = (float)(dT - (double)dTHi);
            const double gmst = earthRotationAngle(item.simT);
            const double lockWin = (double)livePc.reflectorLockWindowS;
            const double winFrac = (lockWin > 0.0) ? std::fmod(std::fmod(item.simT / lockWin, 1.0) + 1.0, 1.0) : 0.0;

            SatOrbitPC &pc = pcBatch[s];
            pc = livePc;
            pc.enuX = glm::vec4(glm::vec3(ex), 0.0f);
            pc.enuY = glm::vec4(glm::vec3(ey), 0.0f);
            pc.enuZ = glm::vec4(glm::vec3(ez), 0.0f);
            pc.sunDirECI = glm::vec3(sunD);
            pc.deltaT = dTHi;
            pc.obsECI = glm::vec3(obsEciD);
            pc.padMask0 = s;
            pc.gmstNow = (float)gmst;
            pc.windowFrac = (float)winFrac;

            GpuSatStatsParams &sp = paramsBatch[s];
            sp.moonDirECI_light = glm::vec4(glm::vec3(moonD), moonLight);
            sp.skyTerms = glm::vec4(extinctionCoeff, daySuppression, moonSuppression, dTLo);
            // Seasonal Solstice comparison evaluates the CURRENT roster/scenario state under Jun vs Dec geometry.
            sp.meta = glm::ivec4(st.sweepMode == 3 ? curScenNowSec : scenNowSecAt(item.simT), 1, 0, 0);
            fillLightDome(sp);

            SatStatsDispatchedSlot &meta = satStatsDispatchedS[ctx.frameSlot][s];
            meta.simT = item.simT;
            meta.sunElevDeg = sunElDeg;
            meta.moonElevDeg = moonElDeg;
            meta.sweepId = st.sweepGen;
            meta.sweepIndex = item.index;
            meta.sweepSeries = item.series;
        }
    }

    if (activeMask == 0u)
        return;

    if (phone::active())
    {
        const float buildDays = launchDeployEra ? (float)(tNow / 86400.0) : 1e9f; // (GpuSatTypeHeader::buildDays)
        for (uint32_t s = 0u; s <= hiSlot; ++s)
            pcBatch[s].enuX.w = 0.0f, paramsBatch[s].meta.z = glm::floatBitsToInt(buildDays);
    }
    if (phoneRest())
    {
        SatStatsState::Round &q = st.round;
        q.mask = activeMask, q.at = 0, q.groups = dispatchCount, q.epochT0 = epochT0;
        q.sweepGen = st.sweepGen, q.taken = st.sweepNextDispatch - sweepFrom;
        q.rosterGen = phoneNear_.gen, q.bright = brightnessScale, q.mirror = mirrorBoost;
        q.shown.clear();
        for (const auto &c : constellations)
            q.shown.push_back(c.enabled);
        for (uint32_t s = 0u; s <= hiSlot; ++s)
        {
            q.pc[s] = pcBatch[s], q.params[s] = paramsBatch[s], q.meta[s] = satStatsDispatchedS[ctx.frameSlot][s];
            q.meta[s].obs = obsU;
        }
        recordSatStatsRound(cmd, ctx);
        return;
    }

    const VkDeviceSize paramsBytes = (VkDeviceSize)(hiSlot + 1u) * sizeof(GpuSatStatsParams);
    const VkDeviceSize statsBytes  = (VkDeviceSize)(hiSlot + 1u) * sizeof(GpuSatStatsSlot);
    vkCmdUpdateBuffer(cmd, satStatsParamsBuf, 0, paramsBytes, paramsBatch);
    vkCmdFillBuffer(cmd, satStatsBuf, 0, statsBytes, 0u);

    VkBufferMemoryBarrier bmb[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        bmb[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        bmb[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bmb[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        bmb[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bmb[i].size = VK_WHOLE_SIZE;
    }
    bmb[0].buffer = satStatsParamsBuf;
    bmb[1].buffer = satStatsBuf;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 2,
                         bmb, 0, nullptr);

    const VkDescriptorSet sets[2] = {orbitDescSet, satStatsDescSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satStatsPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satStatsPipeLayout, 0, 2, sets, 0, nullptr);
    for (uint32_t s = 0u; s <= hiSlot; ++s)
    {
        if ((activeMask & (1u << s)) == 0u)
            continue;
        vkCmdPushConstants(cmd, satStatsPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC), &pcBatch[s]);
        vkCmdDispatch(cmd, dispatchCount, 1, 1);
    }

    satStatsSlotMaskS[ctx.frameSlot] = activeMask;
}

// ── A phone's round: the same numbers in short dispatches, a few a frame ─────────────────────
// (web/MOBILE.md, "Short dispatches".) Each satellite is counted once, by its place in the roster, at the moment the round
// began. The live slot's first pieces hold the launches' records, which are written anew every frame: all in the first frame.
void SatelliteSim::recordSatStatsRound(VkCommandBuffer cmd, VulkanContext &ctx)
{
    SatStatsState::Round &q = satStats_->round;
    uint32_t slot[kSatStatsSlots], n = 0u;
    for (uint32_t s = 0u; s < kSatStatsSlots; ++s)
        if (q.mask & (1u << s))
            slot[n++] = s;

    // The orbits' epoch may move meanwhile (a fast clock): the round's moment stays, counted from the new one.
    const double epochT0 = (double)orbitEpochDay * 86400.0 + orbitEpochSec;
    const bool moved = epochT0 != q.epochT0;
    if (moved)
    {
        q.epochT0 = epochT0;
        for (uint32_t k = 0u; k < n; ++k)
        {
            const double dT = q.meta[slot[k]].simT - epochT0;
            q.pc[slot[k]].deltaT = (float)dT;
            q.params[slot[k]].skyTerms.w = (float)(dT - (double)(float)dT);
        }
    }
    const auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags did) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, did, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT};
        vkCmdPipelineBarrier(cmd, from, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    };
    if (q.at == 0u || moved)
    {
        vkCmdUpdateBuffer(cmd, satStatsParamsBuf, 0, (VkDeviceSize)(slot[n - 1u] + 1u) * sizeof(GpuSatStatsParams), q.params);
        if (q.at == 0u)
            vkCmdFillBuffer(cmd, satStatsBuf, 0, (VkDeviceSize)(slot[n - 1u] + 1u) * sizeof(GpuSatStatsSlot), 0u);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    else
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT); // (the pieces of the frame before)

    const VkDescriptorSet sets[2] = {orbitDescSet, satStatsDescSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satStatsPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, satStatsPipeLayout, 0, 2, sets, 0, nullptr);
    uint32_t some = q.taken > 0 ? kStatsSweepPieces : kStatsPieces;
    if (q.at == 0u && slot[0] == 0u)
        some = std::max(some, (q.groups - activeSatCount / 64u + kOrbitPiece - 1u) / kOrbitPiece);
    phoneShort_.statsPieces = 0;
    for (; some > 0u && q.at < q.pieces() * n; --some, ++q.at)
    {
        SatOrbitPC &pc = q.pc[slot[q.at / q.pieces()]];
        const uint32_t to = q.groups - (q.at % q.pieces()) * kOrbitPiece; // (from the roster's end)
        phonePieces(cmd, satStatsPipeLayout, to, kOrbitPiece, &pc, sizeof(pc), pc.enuX.w, phoneShort_.statsPieces, to > kOrbitPiece ? to - kOrbitPiece : 0u);
    }
    phoneCut(cmd);
    if (q.at < q.pieces() * n)
        return;
    for (uint32_t k = 0u; k < n; ++k)
        satStatsDispatchedS[ctx.frameSlot][slot[k]] = q.meta[slot[k]];
    satStatsSlotMaskS[ctx.frameSlot] = q.mask;
    q.mask = 0u;
    ++phoneShort_.statsRounds;
}

bool SatelliteSim::satStatsRoundStale() const
{
    const SatStatsState::Round &q = satStats_->round;
    bool same = q.groups == (poolIdx0() + kPoolGpu + 63u) / 64u && q.rosterGen == phoneNear_.gen && q.bright == brightnessScale &&
                q.mirror == mirrorBoost && (q.taken == 0 || q.sweepGen == satStats_->sweepGen) && q.shown.size() == constellations.size();
    for (size_t c = 0; same && c < q.shown.size(); ++c)
        same = q.shown[c] == constellations[c].enabled;
    return !same;
}

void SatelliteSim::satStatsRoundDrop()
{
    SatStatsState::Round &q = satStats_->round;
    if (q.sweepGen == satStats_->sweepGen)
        satStats_->sweepNextDispatch -= q.taken; // (its samples are next again)
    q.mask = 0u;
    ++phoneShort_.statsDropped;
}

// ── Per-constellation live sky readout (used by the Mitigation Lab tab) ──────────────────────
bool SatelliteSim::satStatsLiveReflect(SatStatsConstLive &out) const
{
    out = SatStatsConstLive{};
    bool any = false;
    for (int i = 0; i < (int)constellations.size(); ++i)
    {
        SatStatsConstLive s{};
        if (!isReflectOrbital(constellations[(size_t)i].name) || !satStatsLiveConst(i, s))
            continue;
        any = true;
        out.aboveHoriz += s.aboveHoriz;
        out.sunlit += s.sunlit;
        out.visMag6Above20 += s.visMag6Above20;
        out.visMag7Above20 += s.visMag7Above20;
        out.glintsAbove20 += s.glintsAbove20;
        out.peakMag = std::min(out.peakMag, s.peakMag);
    }
    return any; // (no median: it does not add up over entries)
}

bool SatelliteSim::satStatsLiveConst(int constIdx, SatStatsConstLive &out) const
{
    out = SatStatsConstLive{};
    if (!satStats_ || !satStats_->hasLive || constIdx < 0 || constIdx >= (int)kSatStatsMaxConst)
        return false;
    const GpuSatStatsSlot &slot = satStats_->liveSlot;
    const uint32_t c = (uint32_t)constIdx;
    out.aboveHoriz = slot.totalAboveHoriz[c];
    out.sunlit = slot.totalSunlit[c];
    out.peakMag = flareToMagF(slot.physPeakFlare[c]);
    const int maxBin6 = magThresholdMaxBin(6.0f);
    const int maxBin7 = magThresholdMaxBin(7.0f);
    const int maxBinGlint = magThresholdMaxBin(0.0f);
    uint32_t hist20[kSatStatsMagBins] = {};
    // Elevation bands: 0 = 0-10, 1 = 10-20, 2 = 20-30, 3 = 30-45, 4 = 45-90 -> eb >= 2 is >= 20 deg
    for (int eb = 2; eb < (int)kSatStatsElBands; ++eb)
    {
        const uint32_t base = (c * kSatStatsElBands + (uint32_t)eb) * kSatStatsMagBins;
        for (int b = 0; b < (int)kSatStatsMagBins; ++b)
        {
            const uint32_t cnt = slot.physHist[base + (uint32_t)b];
            if (cnt == 0u)
                continue;
            hist20[b] += cnt;
            if (b <= maxBin6)
                out.visMag6Above20 += cnt;
            if (b <= maxBin7)
                out.visMag7Above20 += cnt;
            if (b <= maxBinGlint)
                out.glintsAbove20 += cnt;
        }
    }
    out.medianMagAbove20 = histPercentileMag(hist20, (int)kSatStatsMagBins - 1, 0.5f);
    return true;
}

// ── Pin A/B baseline ─────────────────────────────────────────────────────────────────────────
void SatelliteSim::satStatsPinBaseline(bool clear)
{
    if (!satStats_)
        return;
    auto &st = *satStats_;
    if (clear || !st.hasLive)
    {
        st.hasBaseline = false;
        st.baselineCurve.clear();
        st.baselineLabel.clear();
        return;
    }
    st.hasBaseline = true;
    st.baselineSlot = st.liveSlot;
    char tbuf[32];
    formatUtcStamp(st.liveSimT, tbuf, sizeof(tbuf), false);
    st.baselineLabel = std::string("Baseline @ ") + tbuf + " UTC";
    if (st.curveMode == 0)
        st.baselineCurve = st.liveTape;
    else
        st.baselineCurve = st.sweepPrimary;
}

bool SatelliteSim::satStatsConfigure(float magThresh, int elevIdx, int magMode, int groupMode, int instIdx, int tabIdx,
                                     int curveMetric, int xAxisMode)
{
    if (!satStats_)
        satStats_ = std::make_shared<SatStatsState>();
    auto &st = *satStats_;
    if (std::isfinite(magThresh))
        st.magThresh = std::clamp(std::round(magThresh * 2.0f) * 0.5f, -3.5f, 11.5f);
    if (elevIdx >= 0 && elevIdx < 4)
        st.elevIdx = elevIdx;
    if (magMode >= 0 && magMode <= 1)
        st.magMode = magMode;
    if (groupMode >= 0 && groupMode <= 1)
        st.groupMode = groupMode;
    if (instIdx >= 0 && instIdx < 4)
        st.instIdx = instIdx;
    if (tabIdx >= 0 && tabIdx < 3)
        st.tab = tabIdx;
    if (curveMetric >= 0 && curveMetric < 3)
        st.curveMetric = curveMetric;
    if (xAxisMode >= 0 && xAxisMode <= 1)
        st.xAxisMode = xAxisMode;
    return true;
}

// ── Exports (CSV time-series + JSON full provenance snapshot/sweep) ──────────────────────────
bool SatelliteSim::satStatsExportCsv(std::string &outPath, std::string &err)
{
    if (!satStats_ || !satStats_->hasLive)
    {
        err = "No statistics collected yet";
        return false;
    }
    const auto &st = *satStats_;
    const bool skyGated = (st.magMode == 1);

    std::vector<SatStatsState::StoredSample> samples;
    std::string seriesKind = "live_snapshot";
    if (st.curveMode == 0 && !st.liveTape.empty())
    {
        samples = st.liveTape;
        seriesKind = "live_tape";
    }
    else if (st.curveMode >= 1 && !st.sweepPrimary.empty())
    {
        for (size_t i = 0; i < st.sweepPrimary.size(); ++i)
            if (i < st.sweepPrimaryDone.size() && st.sweepPrimaryDone[i])
                samples.push_back(st.sweepPrimary[i]);
        seriesKind = (st.curveMode == 1) ? "sweep_night" : (st.curveMode == 2 ? "sweep_24h" : "sweep_solstice_jun");
    }
    if (samples.empty())
    {
        SatStatsState::StoredSample s;
        s.simT = st.liveSimT;
        s.sunElevDeg = st.liveSunElevDeg;
        s.moonElevDeg = st.liveMoonElevDeg;
        s.slot = st.liveSlot;
        samples.push_back(s);
    }

    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(userDataDir_) / "exports";
    std::filesystem::create_directories(dir, ec);
    char stamp[32];
    formatUtcStamp(st.liveSimT, stamp, sizeof(stamp), true, true);
    // The cut goes in the name too: one sweep exported at several thresholds / elevations must not overwrite itself.
    char cut[48];
    snprintf(cut, sizeof(cut), "_m%g_e%g_%s", st.magThresh, kElevCutoffDeg[st.elevIdx], skyGated ? "sky" : "phys");
    const std::filesystem::path path = dir / ("satstats_" + seriesKind + "_" + stamp + cut + ".csv");

    std::ofstream f(path, std::ios::out | std::ios::trunc);
    if (!f)
    {
        err = "Could not open " + path.string();
        return false;
    }

    f << "# format=sat-light-sim-stats-curve/1\n";
    f << "# version=" << APP_VERSION << " commit=" << APP_GIT_COMMIT << "\n";
    f << "# observer_lat_deg=" << obsLatDeg << " observer_lon_deg=" << obsLonDeg
      << " observer_alt_m=" << std::max(obsHeightOffset, obsTerrainH) << "\n";
    f << "# mag_mode=" << (skyGated ? "sky_gated" : "physical_v")
      << " mag_threshold=" << st.magThresh
      << " elev_cutoff_deg=" << kElevCutoffDeg[st.elevIdx]
      << " instrument=" << kInstruments[st.instIdx].name
      << " series=" << seriesKind << "\n";

    // Identify constellations that have any satellite above horizon across the exported samples.
    std::vector<uint32_t> activeConsts;
    for (uint32_t c = 0; c < std::min<uint32_t>((uint32_t)constellations.size(), kSatStatsMaxConst); ++c)
    {
        bool any = false;
        for (const auto &smp : samples)
            if (smp.slot.totalAboveHoriz[c] > 0u) { any = true; break; }
        if (any)
            activeConsts.push_back(c);
    }

    f << "utc,sun_elev_deg,moon_elev_deg,above_horizon,sunlit,total_visible,glints_le_0,peak_mag,"
         "nsb_pct_over_22,nsb_faint_fog_pct,nsb_delta_mag,trails_per_exp,contam_prob";
    for (uint32_t c : activeConsts)
        f << "," << csvEscape(constellations[c].name);
    f << "\n";

    auto writeRows = [&](const std::vector<SatStatsState::StoredSample> &list) {
        char ubuf[32];
        for (const auto &smp : list)
        {
            const SliceMetrics m = SatStatsState::evaluateSlot(smp.slot, st.magThresh, st.elevIdx, skyGated);
            formatUtcStamp(smp.simT, ubuf, sizeof(ubuf), true, false);
            f << ubuf << "," << smp.sunElevDeg << "," << smp.moonElevDeg << ","
              << m.aboveHorizon << "," << m.sunlitCount << "," << m.visibleCount << "," << m.glintCount << ",";
            if (std::isfinite(m.peakMag)) f << m.peakMag;
            f << "," << m.nsbPct << "," << m.nsbFaintPct << "," << m.nsbDeltaMag << ","
              << m.trailsPerExp[st.instIdx] << "," << m.contamProb[st.instIdx];
            for (uint32_t c : activeConsts)
                f << "," << m.perConstVisible[c];
            f << "\n";
        }
    };
    writeRows(samples);
    if (st.curveMode == 3 && !st.sweepSecondary.empty())
    {
        std::vector<SatStatsState::StoredSample> dec;
        for (size_t i = 0; i < st.sweepSecondary.size(); ++i)
            if (i < st.sweepSecondaryDone.size() && st.sweepSecondaryDone[i])
                dec.push_back(st.sweepSecondary[i]);
        if (!dec.empty())
        {
            f << "# series=sweep_solstice_dec\n";
            writeRows(dec);
        }
    }

    f.flush();
    outPath = path.string();
    return true;
}

nlohmann::json SatelliteSim::satStatsJson()
{
    nlohmann::json j;
    j["format"] = "sat-light-sim-stats/1";
    j["version"] = APP_VERSION;
    j["commit"] = APP_GIT_COMMIT;
    j["open"] = satStatsChrome.open;
    j["observer"] = {
        {"lat_deg", obsLatDeg},
        {"lon_deg", obsLonDeg},
        {"alt_msl_m", std::max(obsHeightOffset, obsTerrainH)},
    };
    if (!satStats_)
    {
        j["has_live"] = false;
        return j;
    }
    const auto &st = *satStats_;
    const bool skyGated = (st.magMode == 1);
    j["has_live"] = st.hasLive;
    j["live_gen"] = st.liveGen;
    j["round_under_way"] = st.round.mask != 0u; // (a phone's)
    j["settings"] = {
        {"mag_mode", skyGated ? "sky_gated" : "physical_v"},
        {"mag_threshold", st.magThresh},
        {"elev_cutoff_deg", kElevCutoffDeg[st.elevIdx]},
        {"group_mode", st.groupMode == 0 ? "constellation" : "category"},
        {"instrument", kInstruments[st.instIdx].name},
        {"curve_mode", st.curveMode},
        {"tab", st.tab},
    };
    j["sweep"] = {
        {"running", st.sweepRunning},
        {"completed", st.sweepCompleted},
        {"total", st.sweepTotal},
        {"label", st.sweepLabel},
        {"primary_count", (int)st.sweepPrimary.size()},
        {"secondary_count", (int)st.sweepSecondary.size()},
    };
    j["baseline_pinned"] = st.hasBaseline;

    if (!st.hasLive)
        return j;

    char ubuf[32];
    formatUtcStamp(st.liveSimT, ubuf, sizeof(ubuf), true, false);
    const SliceMetrics m = SatStatsState::evaluateSlot(st.liveSlot, st.magThresh, st.elevIdx, skyGated);
    // Every number of the slot, for a test (two equal sums, two equal tables): without the eye's, and those (the city's glow moves them).
    uint64_t sum[2] = {14695981039346656037ull, 14695981039346656037ull};
    const auto add = [&](int i, const auto &a) {
        for (uint32_t v : a)
            sum[i] = (sum[i] ^ v) * 1099511628211ull;
    };
    const GpuSatStatsSlot &q = st.liveSlot;
    add(0, q.totalAboveHoriz), add(0, q.totalSunlit), add(0, q.physPeakFlare), add(0, q.physFluxSum), add(0, q.physFluxBand);
    add(0, q.physFluxFaintBand), add(0, q.physHist), add(0, q.physOmegaSum);
    add(1, q.skyPeakFlare), add(1, q.skyHist), add(1, q.skyOmegaSum);
    char sumHex[40];
    std::snprintf(sumHex, sizeof(sumHex), "%016llx %016llx", (unsigned long long)sum[0], (unsigned long long)sum[1]);
    j["live"] = {
        {"utc", ubuf},
        {"t", st.liveSimT}, {"sum", sumHex},
        {"sun_elev_deg", st.liveSunElevDeg},
        {"moon_elev_deg", st.liveMoonElevDeg},
        {"above_horizon", m.aboveHorizon},
        {"sunlit", m.sunlitCount},
        {"visible", m.visibleCount},
        {"glints_le_0", m.glintCount},
        {"peak_mag", std::isfinite(m.peakMag) ? nlohmann::json(m.peakMag) : nlohmann::json(nullptr)},
        {"nsb_pct_over_22", m.nsbPct},
        {"nsb_faint_fog_pct", m.nsbFaintPct},
        {"nsb_delta_mag_arcsec2", m.nsbDeltaMag},
        {"nsb_ucd_m2", m.nsbUcdM2},
        {"sky_zones_0_20_45_90", {m.zoneCounts[0], m.zoneCounts[1], m.zoneCounts[2]}},
    };

    nlohmann::json instArr = nlohmann::json::array();
    for (int k = 0; k < 4; ++k)
    {
        instArr.push_back({
            {"name", kInstruments[k].name},
            {"fov_deg", kInstruments[k].fovDeg},
            {"exposure_s", kInstruments[k].exposureS},
            {"trails_per_exp", m.trailsPerExp[k]},
            {"contam_prob", m.contamProb[k]},
        });
    }
    j["instruments"] = instArr;

    nlohmann::json histArr = nlohmann::json::array();
    for (uint32_t b = 0; b < kSatStatsMagBins; ++b)
    {
        histArr.push_back({
            {"bin_max_mag", kMagBinMin + (float)b * kMagBinStep},
            {"count", m.magHist[b]},
            {"cumulative", m.magCdf[b]},
        });
    }
    j["magnitude_histogram"] = histArr;

    const auto rows = SatStatsState::buildBreakdownRows(*this, st.liveSlot, st.hasBaseline ? &st.baselineSlot : nullptr,
                                                        st.magThresh, st.elevIdx, skyGated, false);
    nlohmann::json constArr = nlohmann::json::array();
    for (const auto &r : rows)
    {
        constArr.push_back({
            {"name", r.name},
            {"visible", r.visible},
            {"sunlit", r.sunlit},
            {"above_horizon", r.aboveHoriz},
            {"peak_mag", std::isfinite(r.peakMag) ? nlohmann::json(r.peakMag) : nlohmann::json(nullptr)},
            {"median_mag", std::isfinite(r.medianMag) ? nlohmann::json(r.medianMag) : nlohmann::json(nullptr)},
            {"p90_mag", std::isfinite(r.p90Mag) ? nlohmann::json(r.p90Mag) : nlohmann::json(nullptr)},
            {"flux_share_pct", r.fluxSharePct},
        });
    }
    j["constellations"] = constArr;

    // Active time-series summary
    auto encodeSeries = [&](const std::vector<SatStatsState::StoredSample> &list, const std::vector<uint8_t> *done) {
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (done && (i >= done->size() || !(*done)[i]))
                continue;
            const auto &smp = list[i];
            const SliceMetrics sm = SatStatsState::evaluateSlot(smp.slot, st.magThresh, st.elevIdx, skyGated);
            formatUtcStamp(smp.simT, ubuf, sizeof(ubuf), true, false);
            arr.push_back({
                {"utc", ubuf},
                {"sun_elev_deg", smp.sunElevDeg},
                {"visible", sm.visibleCount},
                {"nsb_pct", sm.nsbPct},
                {"trails_per_exp", sm.trailsPerExp[st.instIdx]},
            });
        }
        return arr;
    };
    if (st.curveMode == 0)
        j["curve"] = encodeSeries(st.liveTape, nullptr);
    else
    {
        j["curve"] = encodeSeries(st.sweepPrimary, &st.sweepPrimaryDone);
        if (st.curveMode == 3)
            j["curve_winter"] = encodeSeries(st.sweepSecondary, &st.sweepSecondaryDone);
    }

    return j;
}

bool SatelliteSim::satStatsExportJson(std::string &outPath, std::string &err)
{
    if (!satStats_ || !satStats_->hasLive)
    {
        err = "No statistics collected yet";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(userDataDir_) / "exports";
    std::filesystem::create_directories(dir, ec);
    char stamp[32];
    formatUtcStamp(satStats_->liveSimT, stamp, sizeof(stamp), true, true);
    char cut[48];
    snprintf(cut, sizeof(cut), "_m%g_e%g_%s", satStats_->magThresh, kElevCutoffDeg[satStats_->elevIdx],
             satStats_->magMode == 1 ? "sky" : "phys");
    const std::filesystem::path path = dir / (std::string("satstats_") + stamp + cut + ".json");
    std::ofstream f(path, std::ios::out | std::ios::trunc);
    if (!f)
    {
        err = "Could not open " + path.string();
        return false;
    }
    f << satStatsJson().dump(2) << "\n";
    f.flush();
    outPath = path.string();
    return true;
}

// ── Compact 3-tab Resizable UI Window (winId = 15) ───────────────────────────────────────────
void SatelliteSim::buildSatStatsWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!satStatsChrome.open)
        return;
    if (!satStats_)
        satStats_ = std::make_shared<SatStatsState>();
    auto &st = *satStats_;

    if (satStatsChrome.w <= 0.0f)
    {
        satStatsChrome.w = winDefault(560.0f, 0.40f, inp.screenW, 440.0f);
        satStatsChrome.h = winDefault(std::min(580.0f, inp.screenH - 130.0f), 0.66f, inp.screenH, 400.0f);
    }

    const float defaultX = std::max(16.0f, inp.screenW - satStatsChrome.w - 24.0f);
    const float defaultY = std::max(40.0f, inp.screenH - satStatsChrome.h - 62.0f);

    const bool skyGated = (st.magMode == 1);
    const SliceMetrics liveM = st.hasLive ? SatStatsState::evaluateSlot(st.liveSlot, st.magThresh, st.elevIdx, skyGated) : SliceMetrics{};
    const SliceMetrics baseM = st.hasBaseline ? SatStatsState::evaluateSlot(st.baselineSlot, st.magThresh, st.elevIdx, skyGated) : SliceMetrics{};

    auto text = [&](const char *s, Clay_Color c, float size) {
        CLAY_TEXT(csS(s), CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    };
    auto triggerExportCsv = [&]() {
        std::string p, e;
        st.exportOk = satStatsExportCsv(p, e);
        st.exportMsg = st.exportOk ? ("Saved exports/" + std::filesystem::path(p).filename().string()) : e;
    };
    auto triggerExportJson = [&]() {
        std::string p, e;
        st.exportOk = satStatsExportJson(p, e);
        st.exportMsg = st.exportOk ? ("Saved exports/" + std::filesystem::path(p).filename().string()) : e;
    };

    const char *title = st.sweepRunning
                            ? uiKitStr("Satellite Light Statistics (Sweeping %d/%d)", st.sweepCompleted, st.sweepTotal)
                            : "Satellite Light Statistics";

    bool doCsv = false, doJson = false;

    buildResizableWindow(
        inp, ui, satStatsChrome, 15, title, true, hovSatStatsClose, defaultX, defaultY, 440.0f, 380.0f, 1020.0f, 920.0f,
        [&]()
        {
            // A phone on its side (300 to 360 high) has no room for a table or a plot under the switches: there the whole page
            // scrolls, and the table is as long as it is. (Distribution scrolls by itself.)
            const bool flat = phone::active() && inp.screenH < 480.0f && st.tab != 2;
            Clay_ElementDeclaration body = {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                       .padding = {10, 10, 6, 8},
                                                       .childGap = 6,
                                                       .layoutDirection = CLAY_TOP_TO_BOTTOM}};
            if (flat)
                body.clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()};
            CLAY(CLAY_ID("SatStatsBody"), body)
            {
            // ── 1. Underline Tab Strip + Pin Baseline (and Export on Counts tab) ─────────
            constexpr const char *kTabs[3] = {"Counts", "Over Time", "Distribution"};
            if (int t = uiTabs(inp, ui, "SSTab", kTabs, 3, st.tab, [&]() {
                    if (st.tab == 0 && !phone::active())
                    {
                        if (uiButton(inp, ui, "SSExpCsv", 0, "CSV",
                                     "Export snapshot CSV to user_data/exports/", false, st.hasLive))
                            doCsv = true;
                        if (uiButton(inp, ui, "SSExpJson", 0, "JSON",
                                     "Export full snapshot JSON to user_data/exports/", false, st.hasLive))
                            doJson = true;
                    }
                    if (!phoneNarrow() && uiButton(inp, ui, "SSPinBtn", 0, st.hasBaseline ? "Unpin" : "Pin Base",
                                 "Pin current snapshot & curve for A/B comparison deltas", st.hasBaseline, st.hasLive))
                        satStatsPinBaseline(st.hasBaseline);
                }); t >= 0)
            {
                st.tab = t;
            }

            // ── 2. Calm Inline Filter Strip (Segmented Phys/Sky, El, Scrubbable Mag) ────
            CLAY(CLAY_ID("SatStatsFilters"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .childGap = 6,
                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                             .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
            {
                constexpr const char *kModes[2] = {"Phys V", "Sky"};
                constexpr const char *kModeTips[2] = {
                    "Apparent V magnitude after atmospheric extinction (IAU/observatory standard)",
                    "Sky-gated perceived brightness under current twilight, Moon, and light pollution"
                };
                if (int m = uiSegmented(inp, ui, "SSModeSeg", kModes, kModeTips, 2, st.magMode); m >= 0)
                    st.magMode = m;

                constexpr const char *kElevTips[4] = {
                    "All satellites above horizon (>= 0 deg)",
                    "Satellites above 10 deg elevation",
                    "Satellites above 20 deg elevation",
                    "Satellites above 30 deg elevation"
                };
                if (int e = uiSegmented(inp, ui, "SSElevSeg", kElevCutoffLabels, kElevTips, 4, st.elevIdx); e >= 0)
                    st.elevIdx = e;

                CLAY(CLAY_ID("SSFiltSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}

                // Compact scrubbable Mag <= threshold pill (drag horizontally, wheel, or click -/+).
                const Clay_ElementId magId = CLAY_ID("SSMagScrub");
                const Clay_ElementData md = Clay_GetElementData(magId);
                if (md.found && md.boundingBox.width > 10.0f)
                {
                    const bool over = inp.mouseX >= md.boundingBox.x && inp.mouseX <= md.boundingBox.x + md.boundingBox.width &&
                                      inp.mouseY >= md.boundingBox.y && inp.mouseY <= md.boundingBox.y + md.boundingBox.height;
                    if (over)
                    {
                        ui.holdWheelScroll();
                        if (std::abs(inp.scrollY) > 1e-4f)
                            st.magThresh = std::clamp(std::round((st.magThresh + (inp.scrollY > 0.0f ? 0.5f : -0.5f)) * 2.0f) * 0.5f, -3.5f, 11.5f);
                        if (inp.lmbPressed)
                        {
                            st.magScrubbing = true;
                            st.magScrubStartX = inp.mouseX;
                            st.magScrubStartVal = st.magThresh;
                        }
                        if (inp.lmbDoubleClicked)
                            st.magThresh = 6.0f;
                    }
                    if (st.magScrubbing)
                    {
                        if (inp.lmbDown)
                        {
                            ui.holdDragScroll();
                            const float dx = inp.mouseX - st.magScrubStartX;
                            const float nv = st.magScrubStartVal + std::round((dx / 12.0f)) * 0.5f;
                            st.magThresh = std::clamp(nv, -3.5f, 11.5f);
                        }
                        else
                            st.magScrubbing = false;
                    }
                }
                const float magFrac = std::clamp((st.magThresh + 3.5f) / 15.0f, 0.0f, 1.0f);
                const float barH = touchMin(std::max(20.0f, (float)fs(20)));
                if (phone::active() && md.found)
                    ui.touchZone(UIRenderer::TouchZone::Slide, md.boundingBox.x, md.boundingBox.y, md.boundingBox.width, md.boundingBox.height);
                CLAY(CLAY_ID("SSMagWrap"),
                     {.layout = {.sizing = {CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(barH)},
                                 .childGap = 2,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (uiButton(inp, ui, "SSMagStep", 0, "-", "Brighter threshold (-0.5 mag)", false, st.magThresh > -3.4f))
                        st.magThresh = std::max(-3.5f, st.magThresh - 0.5f);
                    CLAY(magId,
                         {.layout = {.sizing = {CLAY_SIZING_FIXED((float)fs(10) * 7.6f), CLAY_SIZING_FIXED(barH)},
                                     .padding = {6, 6, 0, 0},
                                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER},
                                     .layoutDirection = CLAY_TOP_TO_BOTTOM},
                          .backgroundColor = st.magScrubbing ? Pal::segActive : Pal::segTrack,
                          .cornerRadius = CLAY_CORNER_RADIUS(4),
                          .border = {.color = st.magScrubbing ? Pal::textWarn : Pal::tableDivider, .width = CLAY_BORDER_ALL(1)}})
                    {
                        const bool h = Clay_Hovered();
                        ui.tooltip(inp, h, "Magnitude cutoff: drag or scroll to adjust (double-click = 6.0; IAU = 7.0)", fs(11));
                        CLAY_TEXT(csS(uiKitStr("Mag <= %.1f", st.magThresh)),
                                  CLAY_TEXT_CONFIG({.textColor = Pal::volValue, .fontId = ui.tabularFontId(),
                                                    .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                        CLAY(CLAY_ID("SSMagTrack"),
                             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(2)},
                                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
                              .backgroundColor = Pal::trackBg})
                        {
                            if (magFrac > 0.01f)
                            {
                                CLAY(CLAY_ID("SSMagFill"),
                                     {.layout = {.sizing = {CLAY_SIZING_PERCENT(magFrac), CLAY_SIZING_FIXED(2)}},
                                      .backgroundColor = Pal::textWarn}) {}
                            }
                        }
                    }
                    if (uiButton(inp, ui, "SSMagStep", 1, "+", "Fainter threshold (+0.5 mag)", false, st.magThresh < 11.4f))
                        st.magThresh = std::min(11.5f, st.magThresh + 0.5f);
                }
            }

            // ── 3. Borderless Metric Strip (explicit chevron on clickable Instrument metric) ─
            {
                const char *visStr = !st.hasLive ? "-" : uiKitStr("%u", liveM.visibleCount);
                const char *visSub = nullptr;
                Clay_Color visSubCol = Pal::textDim;
                if (st.hasLive && st.hasBaseline)
                {
                    const int dv = (int)liveM.visibleCount - (int)baseM.visibleCount;
                    visSub = uiKitStr("%+d", dv);
                    visSubCol = dv > 0 ? Pal::textWarn : (dv < 0 ? Pal::textOk : Pal::textDim);
                }
                else if (st.hasLive)
                {
                    visSub = uiKitStr("%u lit", liveM.sunlitCount);
                }

                const char *peakStr = (!st.hasLive || !std::isfinite(liveM.peakMag)) ? "Dark" : uiKitStr("%.2f", liveM.peakMag);
                const char *peakSub = (st.hasLive && liveM.glintCount > 0u) ? uiKitStr("%u <=0", liveM.glintCount) : nullptr;

                const char *nsbStr = !st.hasLive ? "-" : (liveM.nsbPct < 0.01 ? "<0.01%" : uiKitStr("+%.1f%%", liveM.nsbPct));
                const char *nsbSub = st.hasLive ? uiKitStr("%+.2fm", liveM.nsbDeltaMag) : nullptr;

                const char *trStr = !st.hasLive ? "-" : uiKitStr("%.2f/exp", liveM.trailsPerExp[st.instIdx]);

                UIMetricItem metrics[4] = {
                    {"Visible", visStr, visSub, "Satellites brighter than cutoff and above minimum elevation",
                     Pal::textBright, visSubCol, {0, 0, 0, 0}, false, true},
                    {"Peak mag", peakStr, peakSub, "Brightest satellite above cutoff (amber count = glints <= mag 0)",
                     (st.hasLive && liveM.glintCount > 0u) ? Pal::textWarn : Pal::volValue, Pal::textWarn, {0, 0, 0, 0}, false, true},
                    {"Sky NSB", nsbStr, nsbSub, "Diffuse sky brightening over 22.0 mag/arcsec2 natural dark sky",
                     (st.hasLive && liveM.nsbPct >= 10.0) ? Pal::textWarn : Pal::textOk, Pal::textDim, {0, 0, 0, 0}, false, true},
                    {kInstruments[st.instIdx].shortName, trStr, nullptr,
                     "Click to cycle instrument preset (Rubin / Wide / Deep / All-sky)",
                     (st.hasLive && liveM.trailsPerExp[st.instIdx] >= 1.0) ? Pal::textWarn : Pal::volValue,
                     Pal::textDim, {0, 0, 0, 0}, true, true},
                };
                if (!(phone::active() && inp.screenH < 480.0f) && uiMetricStrip(inp, ui, "SSKpi", metrics, 4) == 3) // (no room on a phone's side)
                    st.instIdx = (st.instIdx + 1) % 4;
            }

            // ── Tab 0: Standardized Per-Constellation / Category Table ───────────────────
            if (st.tab == 0)
            {
                CLAY(CLAY_ID("SSCountsBar"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 8,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
                {
                    constexpr const char *kGrpLbl[2] = {"Constellation", "Category"};
                    if (int g = uiSegmented(inp, ui, "SSGrpSeg", kGrpLbl, nullptr, 2, st.groupMode); g >= 0)
                        st.groupMode = g;
                    CLAY(CLAY_ID("SSGrpSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (st.hasLive)
                    {
                        CLAY_TEXT(csS(uiKitStr("Sun %+.1fd", st.liveSunElevDeg)),
                                  CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontId = ui.tabularFontId(),
                                                    .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                        CLAY_TEXT(csS(uiKitStr("%u above horizon", liveM.aboveHorizon)),
                                  CLAY_TEXT_CONFIG({.textColor = Pal::textHint, .fontId = ui.tabularFontId(),
                                                    .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                    }
                }

                // Standardized sortable column schema
                const float colW = (float)fs(10) * 4.4f;
                UITableColumn cols[6]{};
                int colCount = 0;
                cols[colCount++] = {st.groupMode == 0 ? "Constellation" : "Category", 0.0f, false, false, true};
                cols[colCount++] = {"Vis", colW, true, true, true};
                const int deltaColIdx = st.hasBaseline ? colCount : -1;
                if (st.hasBaseline)
                    cols[colCount++] = {"Delta", colW, true, true, true};
                const int litColIdx = colCount;
                cols[colCount++] = {"Lit", colW, true, true, true};
                const int peakColIdx = colCount;
                cols[colCount++] = {"Peak", colW, true, true, true};
                const int medColIdx = phoneNarrow() ? 99 : colCount;
                if (!phoneNarrow())
                    cols[colCount++] = {"Med", colW, true, true, true};

                CLAY(CLAY_ID("SSCountsHdrWrap"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}, .padding = {0, 8, 0, 0}}})
                {
                    if (int sc = uiTableHeader(inp, ui, "SSCountsHdr", cols, colCount, st.countsSortCol, st.countsSortAsc, true); sc >= 0)
                    {
                        if (st.countsSortCol == sc) st.countsSortAsc = !st.countsSortAsc;
                        else { st.countsSortCol = sc; st.countsSortAsc = (sc == 0 || sc == peakColIdx || sc == medColIdx); }
                    }
                }

                auto rows = st.hasLive
                                ? SatStatsState::buildBreakdownRows(*this, st.liveSlot, st.hasBaseline ? &st.baselineSlot : nullptr,
                                                                    st.magThresh, st.elevIdx, skyGated, st.groupMode == 1)
                                : std::vector<TableRow>{};
                // Apply active column sort.
                std::stable_sort(rows.begin(), rows.end(), [&](const TableRow &a, const TableRow &b) {
                    const int s = st.countsSortCol;
                    auto cmp = [&]() -> int {
                        if (s == 0) return a.name < b.name ? -1 : (a.name > b.name ? 1 : 0);
                        if (s == 1) return a.visible < b.visible ? -1 : (a.visible > b.visible ? 1 : 0);
                        if (s == deltaColIdx) return a.deltaVisible < b.deltaVisible ? -1 : (a.deltaVisible > b.deltaVisible ? 1 : 0);
                        if (s == litColIdx) return a.sunlit < b.sunlit ? -1 : (a.sunlit > b.sunlit ? 1 : 0);
                        if (s == peakColIdx) {
                            const float ap = std::isfinite(a.peakMag) ? a.peakMag : 99.0f;
                            const float bp = std::isfinite(b.peakMag) ? b.peakMag : 99.0f;
                            return ap < bp ? -1 : (ap > bp ? 1 : 0);
                        }
                        if (s == medColIdx) {
                            const float am = std::isfinite(a.medianMag) ? a.medianMag : 99.0f;
                            const float bm = std::isfinite(b.medianMag) ? b.medianMag : 99.0f;
                            return am < bm ? -1 : (am > bm ? 1 : 0);
                        }
                        return 0;
                    }();
                    return st.countsSortAsc ? (cmp < 0) : (cmp > 0);
                });

                uint32_t maxVis = 1u;
                for (const auto &r : rows)
                    maxVis = std::max(maxVis, r.visible);

                Clay_ElementDeclaration list = {.layout = {.sizing = {CLAY_SIZING_GROW(0), flat ? CLAY_SIZING_FIT(0) : CLAY_SIZING_GROW(0)},
                                                           .padding = {0, 8, 0, 0},
                                                           .childGap = 1,
                                                           .layoutDirection = CLAY_TOP_TO_BOTTOM}};
                if (!flat)
                    list.clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()};
                CLAY(CLAY_ID("SSCountsScroll"), list)
                {
                    if (!st.hasLive)
                        text("Collecting GPU satellite statistics...", Pal::textDim, 11);
                    else if (rows.empty())
                        text("No enabled satellites above horizon.", Pal::textDim, 11);
                    else
                    {
                        const int maxNameChars = std::max(14, (int)((satStatsChrome.w - (st.hasBaseline ? 290.0f : phoneNarrow() ? 215.0f : 245.0f)) / std::max(5.5f, (float)fs(11) * 0.56f)));
                        for (int idx = 0; idx < (int)rows.size(); ++idx)
                        {
                            const TableRow &r = rows[(size_t)idx];
                            const Clay_Color swCol{r.color.r * 255.0f, r.color.g * 255.0f, r.color.b * 255.0f, 255.0f};
                            const Clay_Color barCol{r.color.r * 255.0f, r.color.g * 255.0f, r.color.b * 255.0f, 110.0f};
                            const float barFrac = std::clamp((float)r.visible / (float)maxVis, 0.0f, 1.0f);

                            std::string dispName = r.name;
                            // On a phone's width "SpaceX Starmind - sun-..." and "- 30 deg ..." were cut to the same words: the
                            // maker's name goes first.
                            if (const size_t dash = dispName.find(" - "); phoneNarrow() && (int)dispName.size() > maxNameChars && dash != std::string::npos)
                                if (const size_t sp = dispName.rfind(' ', dash - 1); sp != std::string::npos)
                                    dispName.erase(0, sp + 1);
                            if ((int)dispName.size() > maxNameChars)
                                dispName = dispName.substr(0, (size_t)std::max(4, maxNameChars - 3)) + "...";

                            UITableCell cells[6]{};
                            int ci = 0;
                            cells[ci++] = {uiKitStr("%s", dispName.c_str()), r.visible > 0u ? Pal::textPrimary : Pal::textDim, barFrac, barCol, false};
                            cells[ci++] = {uiKitStr("%u", r.visible), r.visible > 0u ? Pal::textBright : Pal::textHint, -1.0f, {}, false};
                            if (st.hasBaseline)
                            {
                                Clay_Color dc = (r.deltaVisible > 0) ? Pal::textWarn : (r.deltaVisible < 0 ? Pal::textOk : Pal::textHint);
                                cells[ci++] = {uiKitStr("%+d", r.deltaVisible), dc, -1.0f, {}, false};
                            }
                            cells[ci++] = {uiKitStr("%u", r.sunlit), Pal::textDim, -1.0f, {}, true};
                            cells[ci++] = {std::isfinite(r.peakMag) ? uiKitStr("%.1f", r.peakMag) : "-",
                                           (std::isfinite(r.peakMag) && r.peakMag <= 0.0f) ? Pal::textWarn : Pal::volValue, -1.0f, {}, false};
                            if (!phoneNarrow())
                                cells[ci++] = {std::isfinite(r.medianMag) ? uiKitStr("%.1f", r.medianMag) : "-", Pal::textDim, -1.0f, {}, true};

                            // Structured multi-line tooltip (zero pipe strings).
                            const char *p90s = std::isfinite(r.p90Mag) ? uiKitStr("%.1f", r.p90Mag) : "-";
                            UITooltipRow tipRows[4] = {
                                {"Above horizon", uiKitStr("%u", r.aboveHoriz), {}, false},
                                {"Sunlit",        uiKitStr("%u", r.sunlit), {}, false},
                                {"P90 brightest", p90s, {}, false},
                                {"Flux share",    uiKitStr("%.1f%%", r.fluxSharePct), {}, false},
                            };
                            UITableRowOpts ro{};
                            ro.highlighted = r.highlighted;
                            ro.clickable = (r.constIdx >= 0 && r.constIdx < (int)constellations.size());
                            ro.hasSwatch = true;
                            ro.swatchColor = swCol;
                            ro.tipTitle = uiKitStr("%s", r.name.c_str());
                            ro.tipRows = tipRows;
                            ro.tipRowCount = 4;

                            if (uiTableRow(inp, ui, "SSRow", idx, cols, cells, colCount, &ro) &&
                                r.constIdx >= 0 && r.constIdx < (int)constellations.size())
                            {
                                constellations[(size_t)r.constIdx].highlight = !constellations[(size_t)r.constIdx].highlight;
                            }
                        }
                    }
                }
                if (!flat)
                    ui.scrollbar(CLAY_ID("SSCountsScroll"));
            }

            // ── Tab 1: Over Time Curve (Generalized Interactive Plot) ───────────────────
            else if (st.tab == 1)
            {
                // Single compact segmented control bar
                CLAY(CLAY_ID("SSCurveOptRow"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 6,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = phoneNarrow() ? CLAY_TOP_TO_BOTTOM : CLAY_LEFT_TO_RIGHT}})
                {
                    constexpr const char *kWinLbl[4] = {"Live", "Night", "24h", "Solstices"};
                    constexpr const char *kWinTip[4] = {
                        "Passively record counts as sim time advances",
                        "Fast GPU sweep from sunset to sunrise (5-min cadence)",
                        "Fast GPU sweep over the next 24 hours (5-min cadence)",
                        "Compare June 21 vs December 21 over local solar time at current latitude"
                    };
                    if (int cm = uiSegmented(inp, ui, "SSCMSeg", kWinLbl, kWinTip, 4, st.curveMode); cm >= 0)
                        satStatsStartSweep(cm);

                    constexpr const char *kMetrics[3] = {"Counts", "Trails", "NSB"};
                    if (int m = uiSegmented(inp, ui, "SSMetSeg", kMetrics, nullptr, 3, st.curveMetric); m >= 0)
                        st.curveMetric = m;

                    CLAY(CLAY_ID("SSMetSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (st.curveMode != 3)
                    {
                        constexpr const char *kXAx[2] = {"Time", "Sun El"};
                        constexpr const char *kXTip[2] = {"Plot vs UTC time", "Plot vs Solar Elevation (SATCON twilight curve)"};
                        if (int xa = uiSegmented(inp, ui, "SSXAxSeg", kXAx, kXTip, 2, st.xAxisMode); xa >= 0)
                            st.xAxisMode = xa;
                    }
                }

                // Thin sweep progress bar while running
                if (st.sweepRunning && st.sweepTotal > 0)
                {
                    const float pFrac = std::clamp((float)st.sweepCompleted / (float)st.sweepTotal, 0.0f, 1.0f);
                    CLAY(CLAY_ID("SSSwpProg"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(4)},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                          .backgroundColor = Pal::trackBg,
                          .cornerRadius = CLAY_CORNER_RADIUS(2)})
                    {
                        CLAY(CLAY_ID("SSSwpProgFill"),
                             {.layout = {.sizing = {CLAY_SIZING_PERCENT(pFrac), CLAY_SIZING_FIXED(4)}},
                              .backgroundColor = Pal::progressFill,
                              .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
                    }
                }

                // Collect active series samples
                std::vector<const SatStatsState::StoredSample *> prim;
                std::vector<const SatStatsState::StoredSample *> sec;
                if (st.curveMode == 0)
                {
                    for (const auto &s : st.liveTape) prim.push_back(&s);
                }
                else
                {
                    for (size_t i = 0; i < st.sweepPrimary.size(); ++i)
                        if (i < st.sweepPrimaryDone.size() && st.sweepPrimaryDone[i])
                            prim.push_back(&st.sweepPrimary[i]);
                    if (st.curveMode == 3)
                        for (size_t i = 0; i < st.sweepSecondary.size(); ++i)
                            if (i < st.sweepSecondaryDone.size() && st.sweepSecondaryDone[i])
                                sec.push_back(&st.sweepSecondary[i]);
                }

                std::vector<SliceMetrics> primM;
                primM.reserve(prim.size());
                for (const auto *s : prim)
                    primM.push_back(SatStatsState::evaluateSlot(s->slot, st.magThresh, st.elevIdx, skyGated));
                std::vector<SliceMetrics> secM;
                secM.reserve(sec.size());
                for (const auto *s : sec)
                    secM.push_back(SatStatsState::evaluateSlot(s->slot, st.magThresh, st.elevIdx, skyGated));

                auto metricOf = [&](const SliceMetrics &m) -> float {
                    if (st.curveMetric == 0) return (float)m.visibleCount;
                    if (st.curveMetric == 1) return (float)m.trailsPerExp[st.instIdx];
                    return (float)m.nsbPct;
                };

                float yMax = (st.curveMetric == 0) ? 10.0f : 0.5f;
                for (const auto &m : primM) yMax = std::max(yMax, metricOf(m));
                for (const auto &m : secM)  yMax = std::max(yMax, metricOf(m));

                std::vector<SliceMetrics> baseCurveM;
                if (st.hasBaseline && !st.baselineCurve.empty())
                {
                    baseCurveM.reserve(st.baselineCurve.size());
                    for (const auto &s : st.baselineCurve)
                    {
                        auto bm = SatStatsState::evaluateSlot(s.slot, st.magThresh, st.elevIdx, skyGated);
                        yMax = std::max(yMax, metricOf(bm));
                        baseCurveM.push_back(bm);
                    }
                }
                yMax *= 1.12f;

                const bool useSunX = (st.curveMode != 3 && st.xAxisMode == 1);
                double xMin = 0.0, xMax = 1.0;
                if (useSunX)
                {
                    xMin = -30.0;
                    xMax = 10.0;
                    for (const auto *s : prim)
                    {
                        xMin = std::min(xMin, (double)s->sunElevDeg);
                        xMax = std::max(xMax, (double)s->sunElevDeg);
                    }
                    if (xMax - xMin < 5.0) { xMin -= 3.0; xMax += 3.0; }
                }
                else if (st.curveMode == 3)
                {
                    xMin = -43200.0;
                    xMax = 43200.0;
                }
                else if (prim.size() >= 2)
                {
                    xMin = prim.front()->simT;
                    xMax = prim.back()->simT;
                    if (xMax - xMin < 1.0) xMax = xMin + 60.0;
                }

                // Populate generalized UIPlotCanvas bands (twilight regimes labeled directly on canvas).
                st.curvePlotState.bands.clear();
                st.curvePlotState.refLines.clear();
                st.curvePlotState.series.clear();

                auto twRegime = [](float se) -> int {
                    if (se > 0.0f) return 0;        // Day
                    if (se > -6.0f) return 1;       // Civil
                    if (se > -12.0f) return 2;      // Nautical
                    if (se > -18.0f) return 3;      // Astronomical
                    return 4;                       // Dark night
                };
                static constexpr glm::vec4 kTwCols[4] = {
                    {0.28f, 0.36f, 0.52f, 0.22f},
                    {0.34f, 0.26f, 0.52f, 0.22f},
                    {0.16f, 0.22f, 0.44f, 0.20f},
                    {0.10f, 0.14f, 0.30f, 0.16f},
                };
                static constexpr const char *kTwLbl[4] = {"Day", "Civil", "Naut", "Astro"};
                if (!useSunX && prim.size() >= 2)
                {
                    // Merge adjacent samples of the same twilight regime into clean labeled bands.
                    auto xOf = [&](size_t idx) { return (st.curveMode == 3) ? prim[idx]->xLocalSolarS : prim[idx]->simT; };
                    int curReg = twRegime(prim[0]->sunElevDeg);
                    double segStart = xOf(0);
                    for (size_t i = 1; i < prim.size(); ++i)
                    {
                        const int r = twRegime(prim[i]->sunElevDeg);
                        if (r != curReg || i + 1 == prim.size())
                        {
                            const double segEnd = xOf(i);
                            if (curReg < 4 && segEnd > segStart)
                                st.curvePlotState.bands.push_back({segStart, segEnd, kTwCols[curReg], kTwLbl[curReg],
                                                                   {0.72f, 0.78f, 0.90f, 0.55f}, false});
                            curReg = r;
                            segStart = segEnd;
                        }
                    }
                }
                else if (useSunX)
                {
                    auto addBand = [&](double a, double b, int r) {
                        const double ca = std::clamp(a, xMin, xMax), cb = std::clamp(b, xMin, xMax);
                        if (cb > ca)
                            st.curvePlotState.bands.push_back({ca, cb, kTwCols[r], kTwLbl[r],
                                                               {0.72f, 0.78f, 0.90f, 0.55f}, false});
                    };
                    addBand(-18.0, -12.0, 3);
                    addBand(-12.0, -6.0, 2);
                    addBand(-6.0, 0.0, 1);
                    addBand(0.0, xMax, 0);
                }

                // Populate raw data-space series
                int sCount = 0;
                auto addSeries = [&](const std::string &name, glm::vec3 rgb, float alpha, float thick,
                                     float fillA, float dashPx, std::vector<double> &&xs, std::vector<float> &&ys) {
                    if (sCount >= SatStatsState::kMaxPlotSeries || xs.size() < 2)
                        return;
                    st.plotX[sCount] = std::move(xs);
                    st.plotY[sCount] = std::move(ys);
                    st.plotNames[sCount] = shortLegendName(name);
                    UIPlotSeriesV2 ser{};
                    ser.x = st.plotX[sCount].data();
                    ser.y = st.plotY[sCount].data();
                    ser.count = (int)st.plotX[sCount].size();
                    ser.name = st.plotNames[sCount].c_str();
                    ser.color = glm::vec4(rgb, alpha);
                    ser.thickness = thick;
                    ser.dashPeriodPx = dashPx;
                    ser.fillAlpha = fillA;
                    st.curvePlotState.series.push_back(ser);
                    ++sCount;
                };

                auto xValOf = [&](const SatStatsState::StoredSample *s) -> double {
                    return useSunX ? (double)s->sunElevDeg : (st.curveMode == 3 ? s->xLocalSolarS : s->simT);
                };

                if (prim.size() >= 2)
                {
                    if (st.curveMode == 3)
                    {
                        std::vector<double> jx, dx;
                        std::vector<float> jy, dy;
                        for (size_t i = 0; i < prim.size(); ++i) { jx.push_back(xValOf(prim[i])); jy.push_back(metricOf(primM[i])); }
                        addSeries("Jun 21", {1.00f, 0.72f, 0.25f}, 0.96f, 2.0f, 0.14f, 0.0f, std::move(jx), std::move(jy));
                        if (sec.size() >= 2)
                        {
                            for (size_t i = 0; i < sec.size(); ++i) { dx.push_back(xValOf(sec[i])); dy.push_back(metricOf(secM[i])); }
                            addSeries("Dec 21", {0.38f, 0.80f, 1.00f}, 0.96f, 2.0f, 0.14f, 0.0f, std::move(dx), std::move(dy));
                        }
                    }
                    else
                    {
                        std::vector<double> tx;
                        std::vector<float> ty;
                        for (size_t i = 0; i < prim.size(); ++i) { tx.push_back(xValOf(prim[i])); ty.push_back(metricOf(primM[i])); }
                        addSeries("Total", {0.95f, 0.96f, 1.00f}, 0.96f, 2.1f, 0.12f, 0.0f, std::move(tx), std::move(ty));

                        if (st.curveMetric == 0)
                        {
                            if (st.groupMode == 0)
                            {
                                std::vector<std::pair<uint32_t, uint32_t>> peakByC;
                                for (uint32_t c = 0; c < std::min<uint32_t>((uint32_t)constellations.size(), kSatStatsMaxConst); ++c)
                                {
                                    uint32_t pk = 0;
                                    for (const auto &m : primM) pk = std::max(pk, m.perConstVisible[c]);
                                    if (pk > 0u) peakByC.push_back({pk, c});
                                }
                                std::sort(peakByC.begin(), peakByC.end(), [](auto a, auto b) { return a.first > b.first; });
                                const int topN = std::min<int>((int)peakByC.size(), 5);
                                for (int k = 0; k < topN; ++k)
                                {
                                    const uint32_t c = peakByC[(size_t)k].second;
                                    std::vector<double> cx;
                                    std::vector<float> cy;
                                    for (size_t i = 0; i < prim.size(); ++i)
                                    {
                                        cx.push_back(xValOf(prim[i]));
                                        cy.push_back((float)primM[i].perConstVisible[c]);
                                    }
                                    addSeries(constellations[c].name, orbitLineColor(constellations[c]), 0.88f, 1.55f,
                                              0.0f, 0.0f, std::move(cx), std::move(cy));
                                }
                            }
                            else
                            {
                                std::vector<std::string> catNames;
                                for (const auto &c : constellations)
                                {
                                    const std::string cn = constCategoryOf(c);
                                    if (std::find(catNames.begin(), catNames.end(), cn) == catNames.end())
                                        catNames.push_back(cn);
                                }
                                std::vector<std::pair<uint32_t, std::string>> peakByCat;
                                for (const auto &cn : catNames)
                                {
                                    uint32_t pk = 0;
                                    for (const auto &m : primM)
                                    {
                                        uint32_t s = 0;
                                        for (uint32_t c = 0; c < std::min<uint32_t>((uint32_t)constellations.size(), kSatStatsMaxConst); ++c)
                                            if (constCategoryOf(constellations[c]) == cn) s += m.perConstVisible[c];
                                        pk = std::max(pk, s);
                                    }
                                    if (pk > 0u) peakByCat.push_back({pk, cn});
                                }
                                std::sort(peakByCat.begin(), peakByCat.end(), [](auto a, auto b) { return a.first > b.first; });
                                const int topN = std::min<int>((int)peakByCat.size(), 5);
                                for (int k = 0; k < topN; ++k)
                                {
                                    const std::string &cn = peakByCat[(size_t)k].second;
                                    std::vector<double> cx;
                                    std::vector<float> cy;
                                    for (size_t i = 0; i < prim.size(); ++i)
                                    {
                                        uint32_t sum = 0;
                                        for (uint32_t c = 0; c < std::min<uint32_t>((uint32_t)constellations.size(), kSatStatsMaxConst); ++c)
                                            if (constCategoryOf(constellations[c]) == cn) sum += primM[i].perConstVisible[c];
                                        cx.push_back(xValOf(prim[i]));
                                        cy.push_back((float)sum);
                                    }
                                    addSeries(cn, categoryColor(cn), 0.90f, 1.6f, 0.0f, 0.0f, std::move(cx), std::move(cy));
                                }
                            }
                        }
                    }

                    // Pinned baseline dashed overlay
                    if (st.hasBaseline && baseCurveM.size() >= 2)
                    {
                        std::vector<double> bx;
                        std::vector<float> by;
                        const size_t nb = baseCurveM.size();
                        for (size_t i = 0; i < nb; ++i)
                        {
                            const double xf = (nb > 1) ? (xMin + (xMax - xMin) * (double)i / (double)(nb - 1)) : xMin;
                            bx.push_back(xf);
                            by.push_back(metricOf(baseCurveM[i]));
                        }
                        addSeries("Baseline", {0.74f, 0.76f, 0.84f}, 0.65f, 1.4f, 0.0f, 7.0f, std::move(bx), std::move(by));
                    }
                }

                // Translucent corner controls: Live Rec/Clear or Re-run + CSV / JSON export.
                PlotCornerAction curveActs[4]{};
                int nCurveActs = 0;
                if (st.curveMode == 0)
                {
                    curveActs[nCurveActs++] = {"Rec", "Pause or resume live tape recording",
                                               st.liveRecording ? "Rec" : "Paused", -1, st.liveRecording, true, false};
                    curveActs[nCurveActs++] = {"Clr", "Clear live tape", "Clear", -1, false, !st.liveTape.empty(), false};
                }
                else
                {
                    curveActs[nCurveActs++] = {"Rerun", "Re-run GPU time-window sweep at current observer & roster",
                                               nullptr, kUiIconRetrace, false, !st.sweepRunning, false};
                }
                const bool exports = !phone::active(); // (files beside the app)
                const int csvActIdx = exports ? nCurveActs : 98;
                if (exports) curveActs[nCurveActs++] = {"Csv", "Export time-series CSV to user_data/exports/", "CSV", kUiIconExport, false, st.hasLive, false};
                const int jsonActIdx = exports ? nCurveActs : 99;
                if (exports) curveActs[nCurveActs++] = {"Json", "Export full snapshot & sweep JSON", "JSON", -1, false, st.hasLive, false};

                PlotWidgetConfig pcfg{};
                pcfg.idKey = "SSCurvePlotV2";
                pcfg.zIndex = 10;
                pcfg.fixedHeight = flat ? 176.0f : 0.0f;
                pcfg.fontSize = (float)fs(10);
                pcfg.padL = std::max(38.0f, (float)fs(10) * 3.8f);
                pcfg.padR = 10.0f;
                pcfg.padT = 8.0f;
                pcfg.padB = std::max(20.0f, (float)fs(10) * 2.1f);
                pcfg.fitXMin = xMin;
                pcfg.fitXMax = xMax;
                pcfg.fitY0Min = 0.0;
                pcfg.fitY0Max = (double)yMax;
                pcfg.domainSignature = (uint64_t)(st.curveMode * 16 + st.xAxisMode * 4 + st.curveMetric + 1);
                pcfg.xFmt = useSunX ? UIPlotTickFmt::Deg : (st.curveMode == 3 ? UIPlotTickFmt::LocalSolar : UIPlotTickFmt::UtcTime);
                pcfg.y0Fmt = (st.curveMetric == 0) ? UIPlotTickFmt::Integer
                                                   : (st.curveMetric == 1 ? UIPlotTickFmt::AutoNumber : UIPlotTickFmt::Percent);
                pcfg.allowZoomX = !st.curvePlotState.series.empty();
                pcfg.allowZoomY = !st.curvePlotState.series.empty();
                pcfg.showZoomControls = !st.curvePlotState.series.empty();
                pcfg.showLegend = !st.curvePlotState.series.empty();
                pcfg.emptyMessage = (st.curveMode == 0)
                                        ? "Advance time or switch to Night / 24h / Solstices"
                                        : "Sweeping GPU orbits...";
                pcfg.icons = plotWidgetIcons();
                pcfg.cornerActions = curveActs;
                pcfg.cornerActionCount = nCurveActs;
                pcfg.onButtonInteract = [this](bool h, bool pressed) { sndClick(h, pressed); };

                buildPlotWidget(inp, ui, st.curvePlotState, pcfg);

                if (st.curveMode == 0)
                {
                    if (curveActs[0].clicked) st.liveRecording = !st.liveRecording;
                    if (curveActs[1].clicked) { st.liveTape.clear(); st.lastTapeSimT = -1e300; }
                }
                else if (curveActs[0].clicked)
                {
                    satStatsStartSweep(st.curveMode);
                }
                if (exports && curveActs[csvActIdx].clicked)  doCsv = true;
                if (exports && curveActs[jsonActIdx].clicked) doJson = true;
            }

            // ── Tab 2: Magnitude Distribution, Sky Zones & Instruments ───────────────────
            else
            {
                CLAY(CLAY_ID("SSDistScroll"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                 .padding = {0, 8, 0, 0},
                                 .childGap = 8,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM},
                      .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                CLAY(CLAY_ID("SSDistBar"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 8,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    constexpr const char *kDistLbl[2] = {"Cumulative", "Histogram"};
                    constexpr const char *kDistTip[2] = {
                        "Total satellites brighter than or equal to mag M",
                        "Satellites per 0.5-mag bin"
                    };
                    if (int dm = uiSegmented(inp, ui, "SSDMSeg", kDistLbl, kDistTip, 2, st.distMode); dm >= 0)
                        st.distMode = dm;
                    CLAY(CLAY_ID("SSDMSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    CLAY_TEXT(csS(uiKitStr("Diffuse +%.1f%% (%.0f ucd/m2)", liveM.nsbPct, liveM.nsbUcdM2)),
                              CLAY_TEXT_CONFIG({.textColor = Pal::textDim, .fontId = ui.tabularFontId(),
                                                .fontSize = fs(10), .wrapMode = CLAY_TEXT_WRAP_NONE}));
                }

                // Build generalized distribution plot with draggable threshold line & IAU 7.0 line.
                constexpr int kShowBins = 31; // -3.5 .. +11.5
                float dMax = 5.0f;
                for (int b = 0; b < kShowBins; ++b)
                {
                    const float v = (st.distMode == 0) ? (float)liveM.magCdf[b] : (float)liveM.magHist[b];
                    dMax = std::max(dMax, v);
                    if (st.hasBaseline)
                        dMax = std::max(dMax, (st.distMode == 0) ? (float)baseM.magCdf[b] : (float)baseM.magHist[b]);
                }
                dMax *= 1.12f;

                st.distPlotState.bands.clear();
                st.distPlotState.refLines.clear();
                st.distPlotState.series.clear();

                if (st.hasLive)
                {
                    st.distX[0].clear();
                    st.distY[0].clear();
                    for (int b = 0; b < kShowBins; ++b)
                    {
                        st.distX[0].push_back((double)kMagBinMin + (double)b * (double)kMagBinStep);
                        st.distY[0].push_back((st.distMode == 0) ? (float)liveM.magCdf[b] : (float)liveM.magHist[b]);
                    }
                    UIPlotSeriesV2 s0{};
                    s0.x = st.distX[0].data();
                    s0.y = st.distY[0].data();
                    s0.count = kShowBins;
                    s0.name = (st.distMode == 0) ? "Cumulative" : "Per 0.5 mag";
                    s0.color = {0.38f, 0.84f, 1.00f, st.distMode == 0 ? 0.96f : 0.78f};
                    s0.barDimColor = {0.45f, 0.48f, 0.56f, 0.38f};
                    s0.barSplitX = (double)st.magThresh + 0.01;
                    s0.barWidthData = kMagBinStep;
                    s0.thickness = 2.0f;
                    s0.fillAlpha = (st.distMode == 0) ? 0.16f : 0.0f;
                    s0.style = (st.distMode == 0) ? UIPlotSeriesStyle::Line : UIPlotSeriesStyle::Bars;
                    st.distPlotState.series.push_back(s0);

                    if (st.hasBaseline && st.distMode == 0)
                    {
                        st.distX[1] = st.distX[0];
                        st.distY[1].clear();
                        for (int b = 0; b < kShowBins; ++b)
                            st.distY[1].push_back((float)baseM.magCdf[b]);
                        UIPlotSeriesV2 sb{};
                        sb.x = st.distX[1].data();
                        sb.y = st.distY[1].data();
                        sb.count = kShowBins;
                        sb.name = "Baseline";
                        sb.color = {0.72f, 0.74f, 0.82f, 0.65f};
                        sb.thickness = 1.4f;
                        sb.dashPeriodPx = 7.0f;
                        st.distPlotState.series.push_back(sb);
                    }
                }

                // Inline-labeled reference lines (amber threshold line is directly draggable!).
                std::snprintf(st.threshTagBuf, sizeof(st.threshTagBuf), "Thresh %.1f", st.magThresh);
                st.distPlotState.refLines.push_back({7.0, {0.95f, 0.30f, 0.28f, 0.80f}, 1.3f, 6.0f, "IAU 7.0", 0, false, false, false});
                st.distPlotState.refLines.push_back({(double)st.magThresh, {1.00f, 0.78f, 0.28f, 0.92f}, 1.6f, 0.0f, st.threshTagBuf, 0, false, true, false});

                PlotCornerAction distActs[2] = {
                    {"Csv",  "Export snapshot CSV",  "CSV",  kUiIconExport, false, st.hasLive, false},
                    {"Json", "Export snapshot JSON", "JSON", -1,            false, st.hasLive, false},
                };
                PlotWidgetConfig dcfg{};
                dcfg.idKey = "SSDistPlotV2";
                dcfg.zIndex = 10;
                dcfg.fontSize = (float)fs(10);
                dcfg.fixedHeight = std::max(140.0f, (float)fs(136));
                dcfg.padL = std::max(38.0f, (float)fs(10) * 3.8f);
                dcfg.padR = 10.0f;
                dcfg.padT = 8.0f;
                dcfg.padB = std::max(20.0f, (float)fs(10) * 2.1f);
                dcfg.fitXMin = (double)kMagBinMin;
                dcfg.fitXMax = (double)(kMagBinMin + (kShowBins - 1) * kMagBinStep);
                dcfg.fitY0Min = 0.0;
                dcfg.fitY0Max = (double)dMax;
                dcfg.domainSignature = (uint64_t)(100 + st.distMode);
                dcfg.xFmt = UIPlotTickFmt::Mag;
                dcfg.y0Fmt = UIPlotTickFmt::Integer;
                dcfg.allowZoomX = st.hasLive;
                dcfg.allowZoomY = st.hasLive;
                dcfg.showZoomControls = st.hasLive;
                dcfg.showLegend = false;
                dcfg.icons = plotWidgetIcons();
                dcfg.cornerActions = distActs;
                dcfg.cornerActionCount = phone::active() ? 0 : 2;
                dcfg.onRefDrag = [&st](int refIdx, double newPos) {
                    if (refIdx == 1)
                        st.magThresh = std::clamp((float)std::round(newPos * 2.0) * 0.5f, -3.5f, 11.5f);
                };
                dcfg.onButtonInteract = [this](bool h, bool pressed) { sndClick(h, pressed); };

                buildPlotWidget(inp, ui, st.distPlotState, dcfg);
                if (distActs[0].clicked) doCsv = true;
                if (distActs[1].clicked) doJson = true;

                // Standardized Sky-Zone Elevation Table (replaces loud ALL-CAPS section + hand-built rows)
                const uint32_t zTot = std::max(1u, liveM.zoneCounts[0] + liveM.zoneCounts[1] + liveM.zoneCounts[2]);
                const UITableColumn zCols[3] = {
                    {"Sky Zone", 0.0f, false, false, false},
                    {"Count", (float)fs(10) * 4.8f, true, true, false},
                    {"Share", (float)fs(10) * 4.4f, true, true, false},
                };
                uiTableHeader(inp, ui, "SSZoneHdr", zCols, 3);
                constexpr const char *kZoneNames[3] = {"Horizon (0-20d)", "Mid-sky (20-45d)", "Zenith (45-90d)"};
                constexpr Clay_Color kZoneCols[3] = {
                    {235, 145, 70, 175}, {95, 195, 255, 175}, {120, 230, 150, 175}};
                for (int z = 0; z < 3; ++z)
                {
                    const float frac = (float)liveM.zoneCounts[z] / (float)zTot;
                    UITableCell zCells[3] = {
                        {kZoneNames[z], Pal::textPrimary, frac, kZoneCols[z], false},
                        {uiKitStr("%u", liveM.zoneCounts[z]), Pal::volValue, -1.0f, {}, false},
                        {uiKitStr("%.0f%%", frac * 100.0f), Pal::textDim, -1.0f, {}, true},
                    };
                    uiTableRow(inp, ui, "SSZoneRow", z, zCols, zCells, 3);
                }

                // Standardized Observatory & Imaging Impact Table (clickable rows select active instrument)
                const UITableColumn iCols[4] = {
                    {"Instrument", 0.0f, false, false, false},
                    {"FOV / Exp", (float)fs(10) * 7.6f, true, true, false},
                    {"Trails",    (float)fs(10) * 5.2f, true, true, false},
                    {"Hit %",     (float)fs(10) * 4.8f, true, true, false},
                };
                uiTableHeader(inp, ui, "SSInstHdr", iCols, 4);
                for (int k = 0; k < 4; ++k)
                {
                    const double pct = liveM.contamProb[k] * 100.0;
                    UITableCell iCells[4] = {
                        {kInstruments[k].name, Pal::textPrimary, -1.0f, {}, false},
                        {uiKitStr("%.1fd / %.0fs", kInstruments[k].fovDeg, kInstruments[k].exposureS), Pal::textDim, -1.0f, {}, true},
                        {uiKitStr("%.2f", liveM.trailsPerExp[k]), Pal::volValue, -1.0f, {}, false},
                        {uiKitStr("%.0f%%", pct), pct >= 50.0 ? Pal::textWarn : Pal::textOk, -1.0f, {}, false},
                    };
                    UITableRowOpts iro{};
                    iro.selected = (st.instIdx == k);
                    iro.clickable = true;
                    iro.tip = "Click to make this the active instrument in the summary strip & curves";
                    if (uiTableRow(inp, ui, "SSInstRow", k, iCols, iCells, 4, &iro))
                        st.instIdx = k;
                }
                } // SSDistScroll
                ui.scrollbar(CLAY_ID("SSDistScroll"));
            }

            // Quiet status line only when an export message or pinned baseline note is present.
            if (!st.exportMsg.empty() || st.hasBaseline)
            {
                CLAY(CLAY_ID("SatStatsNote"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 8,
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (!st.exportMsg.empty())
                    {
                        std::string em = st.exportMsg;
                        if (em.size() > 54) em = em.substr(0, 51) + "...";
                        text(uiKitStr("%s", em.c_str()), st.exportOk ? Pal::textOk : Pal::textWarn, 10);
                    }
                    else if (st.hasBaseline)
                    {
                        text(uiKitStr("%s", st.baselineLabel.c_str()), Pal::textDim, 10);
                    }
                }
            }
            } // SatStatsBody
            if (flat)
                ui.scrollbar(CLAY_ID("SatStatsBody"));
        });

    if (doCsv)  triggerExportCsv();
    if (doJson) triggerExportJson();
}
