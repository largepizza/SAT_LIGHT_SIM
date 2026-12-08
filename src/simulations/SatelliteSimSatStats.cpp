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

    // Export status toast
    std::string exportMsg;
    bool        exportOk = true;

    // Persistent UI plot & overlay storage (Clay keeps pointers until record())
    static constexpr int kMaxPlotSeries = 12;
    std::vector<float>        plotX[kMaxPlotSeries];
    std::vector<float>        plotY[kMaxPlotSeries];
    UIPlotSeries              plotSeries[kMaxPlotSeries]{};
    UIPlot                    plot{};
    std::vector<UITextQuad>   plotBgQuads;
    UITextBlock               plotBgBlock{};
    std::string               legendNames[kMaxPlotSeries];
    glm::vec3                 legendColors[kMaxPlotSeries]{};
    int                       legendCount = 0;

    std::vector<float>        distX[4];
    std::vector<float>        distY[4];
    UIPlotSeries              distSeries[4]{};
    UIPlot                    distPlot{};
    std::vector<UITextQuad>   distQuads;
    UITextBlock               distBlock{};

    // Persistent string storage for floating plot ticks (Clay keeps pointers until record())
    char yTickBuf[5][24]{};
    char xTickBuf[6][24]{};
    char distYTickBuf[5][24]{};
    char distXTickBuf[6][24]{};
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

    VkShaderModule mod = ctx.loadShader("shaders/sat_orbit_stats.comp.spv");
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
                const glm::dvec3 curObs = glm::normalize(glm::dvec3(obsDir));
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
    j["live"] = {
        {"utc", ubuf},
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
        satStatsChrome.w = winDefault(520.0f, 0.38f, inp.screenW, 430.0f);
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

    const char *title = st.sweepRunning
                            ? uiKitStr("Satellite Light Statistics (Sweeping %d/%d)", st.sweepCompleted, st.sweepTotal)
                            : "Satellite Light Statistics";

    buildResizableWindow(
        inp, ui, satStatsChrome, 15, title, true, hovSatStatsClose, defaultX, defaultY, 430.0f, 380.0f, 960.0f, 920.0f,
        [&]()
        {
            CLAY(CLAY_ID("SatStatsBody"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                             .padding = {8, 8, 6, 8},
                             .childGap = 6,
                             .layoutDirection = CLAY_TOP_TO_BOTTOM}})
            {
            // ── Persistent Filter Strip (Mag Mode + Elev Cutoff + Mag Threshold) ──────────
            CLAY(CLAY_ID("SatStatsFilters"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .padding = {6, 6, 5, 5},
                             .childGap = 4,
                             .layoutDirection = CLAY_TOP_TO_BOTTOM},
                  .backgroundColor = Pal::cardBg,
                  .cornerRadius = CLAY_CORNER_RADIUS(4)})
            {
                // Row 1: Mag mode + Elevation cutoff
                CLAY(CLAY_ID("SatStatsFilterRow1"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (uiButton(inp, ui, "SSModePhys", 0, "Phys V",
                                 "Apparent V magnitude after atmospheric extinction (IAU/observatory standard)",
                                 st.magMode == 0))
                        st.magMode = 0;
                    if (uiButton(inp, ui, "SSModeSky", 0, "Sky-Gated",
                                 "Perceived brightness under current twilight, Moon, and city light pollution",
                                 st.magMode == 1))
                        st.magMode = 1;

                    CLAY(CLAY_ID("SSFiltSp1"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    text("El:", Pal::textDim, 11);
                    for (int e = 0; e < 4; ++e)
                    {
                        if (uiButton(inp, ui, "SSElev", e, kElevCutoffLabels[e],
                                     "Minimum elevation cutoff above local horizon", st.elevIdx == e))
                            st.elevIdx = e;
                    }
                }

                // Row 2: Mag threshold presets + +/- 0.5 mag steppers
                CLAY(CLAY_ID("SatStatsFilterRow2"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    text(uiKitStr("Mag <= %.1f", st.magThresh), Pal::volValue, 11);
                    constexpr float kPresets[5] = {0.0f, 3.0f, 6.0f, 7.0f, 10.0f};
                    constexpr const char *kPresetLbl[5] = {"<=0", "<=3", "<=6", "<=7", "<=10"};
                    constexpr const char *kPresetTip[5] = {
                        "Bright flares / glints (mag <= 0)",
                        "Bright urban / casual naked-eye (mag <= 3)",
                        "Dark-sky naked-eye limit (mag <= 6)",
                        "IAU CPS / Rubin Observatory limit (mag <= 7)",
                        "Deep binoculars / small telescope (mag <= 10)",
                    };
                    for (int p = 0; p < 5; ++p)
                    {
                        const bool on = std::abs(st.magThresh - kPresets[p]) < 0.05f;
                        if (uiButton(inp, ui, "SSMagPre", p, kPresetLbl[p], kPresetTip[p], on))
                            st.magThresh = kPresets[p];
                    }
                    CLAY(CLAY_ID("SSFiltSp2"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (uiButton(inp, ui, "SSMagStep", 0, "-0.5", "Brighter threshold (-0.5 mag)", false,
                                 st.magThresh > -3.4f))
                        st.magThresh = std::max(-3.5f, st.magThresh - 0.5f);
                    if (uiButton(inp, ui, "SSMagStep", 1, "+0.5", "Fainter threshold (+0.5 mag)", false,
                                 st.magThresh < 11.4f))
                        st.magThresh = std::min(11.5f, st.magThresh + 0.5f);
                }
            }

            // ── 4 Compact KPI Tiles ──────────────────────────────────────────────────────
            CLAY(CLAY_ID("SatStatsKpis"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .childGap = 4,
                             .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                const char *visStr = !st.hasLive
                                         ? "-"
                                         : (st.hasBaseline
                                                ? uiKitStr("%u (%+d)", liveM.visibleCount,
                                                           (int)liveM.visibleCount - (int)baseM.visibleCount)
                                                : uiKitStr("%u", liveM.visibleCount));
                uiStatTile("SSKpi", 0,
                           st.hasLive ? uiKitStr("VIS (%u LIT)", liveM.sunlitCount) : "VISIBLE",
                           visStr, Pal::textBright);

                const char *peakStr = (!st.hasLive || !std::isfinite(liveM.peakMag))
                                          ? "Dark"
                                          : uiKitStr("%.2f", liveM.peakMag);
                uiStatTile("SSKpi", 1,
                           st.hasLive ? uiKitStr("PEAK (%u <=0)", liveM.glintCount) : "PEAK MAG",
                           peakStr,
                           (st.hasLive && liveM.glintCount > 0u) ? Pal::textWarn : Pal::volValue);

                const char *nsbStr = !st.hasLive
                                         ? "-"
                                         : (liveM.nsbPct < 0.01 ? "<0.01%" : uiKitStr("+%.1f%%", liveM.nsbPct));
                uiStatTile("SSKpi", 2,
                           st.hasLive ? uiKitStr("NSB (%+.2fm)", liveM.nsbDeltaMag) : "SKY NSB",
                           nsbStr,
                           (st.hasLive && liveM.nsbPct >= 10.0) ? Pal::textWarn : Pal::textOk);

                // Clickable Trail Rate tile (cycles instrument preset).
                const char *trStr = !st.hasLive ? "-" : uiKitStr("%.2f/exp", liveM.trailsPerExp[st.instIdx]);
                CLAY(CLAY_ID("SSKpiTrailWrap"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                    const bool h = Clay_Hovered();
                    uiHovRoll(0x55746174u, h);
                    sndClick(h, inp.lmbPressed);
                    if (h && inp.lmbPressed)
                        st.instIdx = (st.instIdx + 1) % 4;
                    ui.tooltip(inp, h, "Click to cycle instrument preset (Rubin / Wide / Deep / All-sky)", fs(11));
                    uiStatTile("SSKpi", 3, kInstruments[st.instIdx].shortName, trStr,
                               (st.hasLive && liveM.trailsPerExp[st.instIdx] >= 1.0) ? Pal::textWarn : Pal::volValue);
                }
            }

            // ── Tab Strip + Baseline Pin ─────────────────────────────────────────────────
            CLAY(CLAY_ID("SatStatsTabRow"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .childGap = 4,
                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                             .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                constexpr const char *kTabs[3] = {"Counts", "Over Time", "Distribution"};
                for (int t = 0; t < 3; ++t)
                {
                    if (uiButton(inp, ui, "SSTab", t, kTabs[t], nullptr, st.tab == t))
                        st.tab = t;
                }
                CLAY(CLAY_ID("SSTabSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                if (uiButton(inp, ui, "SSPinBtn", 0, st.hasBaseline ? "Unpin Base" : "Pin Baseline",
                             "Pin current snapshot & curve for A/B comparison deltas", st.hasBaseline, st.hasLive))
                    satStatsPinBaseline(st.hasBaseline);
            }

            // ── Tab 0: Per-Constellation / Category Counts Table ─────────────────────────
            if (st.tab == 0)
            {
                CLAY(CLAY_ID("SSCountsBar"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    text("Group:", Pal::textDim, 11);
                    if (uiButton(inp, ui, "SSGrp", 0, "Constellation", nullptr, st.groupMode == 0))
                        st.groupMode = 0;
                    if (uiButton(inp, ui, "SSGrp", 1, "Category", nullptr, st.groupMode == 1))
                        st.groupMode = 1;
                    CLAY(CLAY_ID("SSGrpSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (st.hasLive)
                        text(uiKitStr("Sun %+.1fd | %u horiz", st.liveSunElevDeg, liveM.aboveHorizon), Pal::textDim, 10);
                }

                // Column header
                CLAY(CLAY_ID("SSCountsHdr"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .padding = {6, 6, 2, 2},
                                 .childGap = 6,
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT},
                      .backgroundColor = Pal::sectionHdr})
                {
                    CLAY(CLAY_ID("SSHdrName"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                    { text(st.groupMode == 0 ? "CONSTELLATION (CLICK = HLT)" : "CATEGORY", Pal::textSection, 10); }
                    CLAY(CLAY_ID("SSHdrVis"), {.layout = {.sizing = {CLAY_SIZING_FIXED(48), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                    { text("VIS", Pal::textSection, 10); }
                    if (st.hasBaseline)
                    {
                        CLAY(CLAY_ID("SSHdrDel"), {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                        { text("DELTA", Pal::textSection, 10); }
                    }
                    CLAY(CLAY_ID("SSHdrLit"), {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                    { text("LIT", Pal::textSection, 10); }
                    CLAY(CLAY_ID("SSHdrPeak"), {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                    { text("PEAK", Pal::textSection, 10); }
                    CLAY(CLAY_ID("SSHdrMed"), {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                    { text("MED", Pal::textSection, 10); }
                }

                const auto rows = st.hasLive
                                      ? SatStatsState::buildBreakdownRows(*this, st.liveSlot, st.hasBaseline ? &st.baselineSlot : nullptr,
                                                                          st.magThresh, st.elevIdx, skyGated, st.groupMode == 1)
                                      : std::vector<TableRow>{};
                uint32_t maxVis = 1u;
                for (const auto &r : rows)
                    maxVis = std::max(maxVis, r.visible);

                CLAY(CLAY_ID("SSCountsScroll"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                 .childGap = 2,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM},
                      .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                    if (!st.hasLive)
                    {
                        text("Collecting GPU satellite statistics...", Pal::textDim, 11);
                    }
                    else if (rows.empty())
                    {
                        text("No enabled satellites above horizon.", Pal::textDim, 11);
                    }
                    else
                    {
                        for (int idx = 0; idx < (int)rows.size(); ++idx)
                        {
                            const TableRow &r = rows[(size_t)idx];
                            const Clay_Color swCol{r.color.r * 255.0f, r.color.g * 255.0f, r.color.b * 255.0f, 255.0f};
                            const Clay_Color barCol{r.color.r * 255.0f, r.color.g * 255.0f, r.color.b * 255.0f, 85.0f};
                            const float barFrac = std::clamp((float)r.visible / (float)maxVis, 0.0f, 1.0f);

                            CLAY(CLAY_IDI("SSRow", idx),
                                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                             .padding = {6, 6, 3, 3},
                                             .childGap = 6,
                                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                             .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                  .backgroundColor = r.highlighted ? Pal::rowHighlight
                                                                   : ((idx & 1) ? Pal::rowStripe : Clay_Color{0, 0, 0, 0}),
                                  .cornerRadius = CLAY_CORNER_RADIUS(3)})
                            {
                                const bool h = Clay_Hovered();
                                uiHovRoll(0x55100000u + (uint32_t)idx, h);
                                if (r.constIdx >= 0 && r.constIdx < (int)constellations.size())
                                {
                                    sndClick(h, inp.lmbPressed);
                                    if (h && inp.lmbPressed)
                                        constellations[(size_t)r.constIdx].highlight =
                                            !constellations[(size_t)r.constIdx].highlight;
                                }
                                if (h)
                                {
                                    const char *p90s = std::isfinite(r.p90Mag) ? uiKitStr("%.1f", r.p90Mag) : "-";
                                    ui.tooltip(inp, true,
                                               uiKitStr("%s | Above horiz: %u | Sunlit: %u | P90 brightest: %s | Flux share: %.1f%%",
                                                        r.name.c_str(), r.aboveHoriz, r.sunlit, p90s, r.fluxSharePct),
                                               fs(11));
                                }

                                CLAY(CLAY_IDI("SSSw", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_FIXED(8), CLAY_SIZING_FIXED(8)}},
                                      .backgroundColor = swCol,
                                      .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}

                                // Name + inline proportional bar underneath (truncate long names to avoid overlap/clip)
                                const int maxNameChars = std::max(14, (int)((satStatsChrome.w - (st.hasBaseline ? 290.0f : 245.0f)) / 6.2f));
                                std::string dispName = r.name;
                                if ((int)dispName.size() > maxNameChars)
                                    dispName = dispName.substr(0, (size_t)std::max(4, maxNameChars - 3)) + "...";
                                CLAY(CLAY_IDI("SSNameCol", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                 .childGap = 2,
                                                 .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                                {
                                    text(uiKitStr("%s", dispName.c_str()),
                                         r.visible > 0u ? Pal::textPrimary : Pal::textDim, 11);
                                    CLAY(CLAY_IDI("SSBarBg", idx),
                                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(3)},
                                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                          .backgroundColor = Pal::trackBg})
                                    {
                                        if (barFrac > 0.001f)
                                        {
                                            CLAY(CLAY_IDI("SSBarFg", idx),
                                                 {.layout = {.sizing = {CLAY_SIZING_PERCENT(barFrac), CLAY_SIZING_FIXED(3)}},
                                                  .backgroundColor = barCol}) {}
                                        }
                                    }
                                }

                                CLAY(CLAY_IDI("SSVis", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_FIXED(48), CLAY_SIZING_FIT(0)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                                { text(uiKitStr("%u", r.visible), r.visible > 0u ? Pal::textBright : Pal::textHint, 11); }

                                if (st.hasBaseline)
                                {
                                    CLAY(CLAY_IDI("SSDel", idx),
                                         {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)},
                                                     .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                                    {
                                        Clay_Color dc = (r.deltaVisible > 0) ? Pal::textWarn
                                                                             : (r.deltaVisible < 0 ? Pal::textOk : Pal::textHint);
                                        text(uiKitStr("%+d", r.deltaVisible), dc, 10);
                                    }
                                }

                                CLAY(CLAY_IDI("SSLit", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                                { text(uiKitStr("%u", r.sunlit), Pal::textDim, 10); }

                                CLAY(CLAY_IDI("SSPeak", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                                {
                                    text(std::isfinite(r.peakMag) ? uiKitStr("%.1f", r.peakMag) : "-",
                                         (std::isfinite(r.peakMag) && r.peakMag <= 0.0f) ? Pal::textWarn : Pal::volValue, 10);
                                }

                                CLAY(CLAY_IDI("SSMed", idx),
                                     {.layout = {.sizing = {CLAY_SIZING_FIXED(42), CLAY_SIZING_FIT(0)},
                                                 .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                                { text(std::isfinite(r.medianMag) ? uiKitStr("%.1f", r.medianMag) : "-", Pal::textDim, 10); }
                            }
                        }
                    }
                }
            }

            // ── Tab 1: Over Time Curve (Live Tape / Night / 24h / Solstice Compare) ──────
            else if (st.tab == 1)
            {
                // Row 1: Window mode buttons
                CLAY(CLAY_ID("SSCurveModeRow"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    if (uiButton(inp, ui, "SSCM", 0, "Live", "Passively record counts as sim time advances",
                                 st.curveMode == 0))
                        satStatsStartSweep(0);
                    if (uiButton(inp, ui, "SSCM", 1, "Night", "Fast GPU sweep from sunset to sunrise (5-min cadence)",
                                 st.curveMode == 1))
                        satStatsStartSweep(1);
                    if (uiButton(inp, ui, "SSCM", 2, "24h", "Fast GPU sweep over the next 24 hours (5-min cadence)",
                                 st.curveMode == 2))
                        satStatsStartSweep(2);
                    if (uiButton(inp, ui, "SSCM", 3, "Solstices",
                                 "Compare June 21 vs December 21 over local solar time at current latitude",
                                 st.curveMode == 3))
                        satStatsStartSweep(3);
                    CLAY(CLAY_ID("SSCMSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (st.curveMode == 0)
                    {
                        if (uiButton(inp, ui, "SSRecBtn", 0, st.liveRecording ? "Rec On" : "Paused",
                                     "Pause or resume live tape recording", st.liveRecording))
                            st.liveRecording = !st.liveRecording;
                        if (uiButton(inp, ui, "SSClrBtn", 0, "Clear", "Clear live tape"))
                        {
                            st.liveTape.clear();
                            st.lastTapeSimT = -1e300;
                        }
                    }
                    else
                    {
                        if (uiButton(inp, ui, "SSRunSwp", 0, st.sweepRunning ? "..." : "Re-run",
                                     "Re-run GPU time-window sweep at current observer & roster", false, !st.sweepRunning))
                            satStatsStartSweep(st.curveMode);
                    }
                }

                // Row 2: Metric + X-axis toggles
                CLAY(CLAY_ID("SSCurveOptRow"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    constexpr const char *kMetrics[3] = {"Counts", "Trails/Exp", "NSB %"};
                    for (int m = 0; m < 3; ++m)
                    {
                        if (uiButton(inp, ui, "SSMet", m, kMetrics[m], nullptr, st.curveMetric == m))
                            st.curveMetric = m;
                    }
                    CLAY(CLAY_ID("SSMetSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    if (st.curveMode != 3)
                    {
                        if (uiButton(inp, ui, "SSXAx", 0, "Time", "Plot vs UTC time", st.xAxisMode == 0))
                            st.xAxisMode = 0;
                        if (uiButton(inp, ui, "SSXAx", 1, "Sun El", "Plot vs Solar Elevation (SATCON twilight curve)",
                                     st.xAxisMode == 1))
                            st.xAxisMode = 1;
                    }
                    else
                    {
                        text("Local Solar Time", Pal::textDim, 10);
                    }
                }

                // Progress bar while sweeping
                if (st.sweepRunning && st.sweepTotal > 0)
                {
                    const float pFrac = std::clamp((float)st.sweepCompleted / (float)st.sweepTotal, 0.0f, 1.0f);
                    CLAY(CLAY_ID("SSSwpProg"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(6)},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                          .backgroundColor = Pal::trackBg,
                          .cornerRadius = CLAY_CORNER_RADIUS(2)})
                    {
                        CLAY(CLAY_ID("SSSwpProgFill"),
                             {.layout = {.sizing = {CLAY_SIZING_PERCENT(pFrac), CLAY_SIZING_FIXED(6)}},
                              .backgroundColor = Pal::progressFill,
                              .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
                    }
                }

                // Collect active series points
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

                const Clay_ElementId plotId = CLAY_ID("SSCurvePlot");
                const Clay_ElementData pd = Clay_GetElementData(plotId);
                const float plotW = pd.found ? pd.boundingBox.width : 360.0f;
                const float plotH = pd.found ? pd.boundingBox.height : 180.0f;

                // Evaluate all points to determine Y range and top constellations/categories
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

                // Optional baseline curve Y range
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
                // Nice headroom
                yMax *= 1.12f;

                // X range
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

                // Build twilight shading quads & grid lines
                st.plotBgQuads.clear();
                if (!useSunX && prim.size() >= 2 && plotW > 10.0f && plotH > 10.0f)
                {
                    for (size_t i = 0; i + 1 < prim.size(); ++i)
                    {
                        const double xa = (st.curveMode == 3) ? prim[i]->xLocalSolarS : prim[i]->simT;
                        const double xb = (st.curveMode == 3) ? prim[i + 1]->xLocalSolarS : prim[i + 1]->simT;
                        const float x0 = (float)((xa - xMin) / (xMax - xMin)) * plotW;
                        const float x1 = (float)((xb - xMin) / (xMax - xMin)) * plotW;
                        const float se = 0.5f * (prim[i]->sunElevDeg + prim[i + 1]->sunElevDeg);
                        glm::vec4 col(0.0f);
                        if (se > 0.0f)        col = {0.28f, 0.36f, 0.52f, 0.24f}; // Daylight
                        else if (se > -6.0f)  col = {0.34f, 0.26f, 0.52f, 0.24f}; // Civil twilight
                        else if (se > -12.0f) col = {0.16f, 0.22f, 0.44f, 0.22f}; // Nautical twilight
                        else if (se > -18.0f) col = {0.10f, 0.14f, 0.30f, 0.18f}; // Astronomical twilight
                        if (col.a > 0.0f && x1 > x0)
                            st.plotBgQuads.push_back({x0, 0.0f, x1 - x0 + 0.5f, plotH, col});
                    }
                }
                else if (useSunX && plotW > 10.0f && plotH > 10.0f)
                {
                    auto band = [&](double a, double b, glm::vec4 col) {
                        const double ca = std::clamp(a, xMin, xMax), cb = std::clamp(b, xMin, xMax);
                        if (cb <= ca) return;
                        const float x0 = (float)((ca - xMin) / (xMax - xMin)) * plotW;
                        const float x1 = (float)((cb - xMin) / (xMax - xMin)) * plotW;
                        st.plotBgQuads.push_back({x0, 0.0f, x1 - x0, plotH, col});
                    };
                    band(-18.0, -12.0, {0.10f, 0.14f, 0.30f, 0.18f});
                    band(-12.0, -6.0,  {0.16f, 0.22f, 0.44f, 0.22f});
                    band(-6.0, 0.0,    {0.34f, 0.26f, 0.52f, 0.24f});
                    band(0.0, xMax,    {0.28f, 0.36f, 0.52f, 0.24f});
                }
                // Horizontal gridlines (4 divisions)
                for (int g = 1; g <= 3; ++g)
                {
                    const float gy = plotH * (float)g / 4.0f;
                    st.plotBgQuads.push_back({0.0f, gy, plotW, 1.0f, {1.0f, 1.0f, 1.0f, 0.08f}});
                }
                st.plotBgBlock.quads = st.plotBgQuads.data();
                st.plotBgBlock.quadCount = (int)st.plotBgQuads.size();
                st.plotBgBlock.runs = nullptr;
                st.plotBgBlock.runCount = 0;

                // Populate UIPlot series
                int sCount = 0;
                st.legendCount = 0;
                auto addSeries = [&](const std::string &name, glm::vec3 rgb, float alpha, float thick,
                                     std::vector<float> &&xs, std::vector<float> &&ys) {
                    if (sCount >= SatStatsState::kMaxPlotSeries || xs.size() < 2)
                        return;
                    st.plotX[sCount] = std::move(xs);
                    st.plotY[sCount] = std::move(ys);
                    st.plotSeries[sCount] = {st.plotX[sCount].data(), st.plotY[sCount].data(), (int)st.plotX[sCount].size(),
                                             glm::vec4(rgb, alpha), thick};
                    st.legendNames[st.legendCount] = name;
                    st.legendColors[st.legendCount] = rgb;
                    ++st.legendCount;
                    ++sCount;
                };

                auto makeX = [&](const SatStatsState::StoredSample *s) -> float {
                    const double xv = useSunX ? (double)s->sunElevDeg : (st.curveMode == 3 ? s->xLocalSolarS : s->simT);
                    return (float)std::clamp((xv - xMin) / std::max(xMax - xMin, 1e-6), 0.0, 1.0);
                };

                if (prim.size() >= 2)
                {
                    if (st.curveMode == 3)
                    {
                        // Solstice comparison: June 21 total vs December 21 total.
                        std::vector<float> jx, jy, dx, dy;
                        for (size_t i = 0; i < prim.size(); ++i)
                        {
                            jx.push_back(makeX(prim[i]));
                            jy.push_back(std::clamp(metricOf(primM[i]) / yMax, 0.0f, 1.0f));
                        }
                        addSeries("Jun 21 (Summer)", {1.00f, 0.72f, 0.25f}, 0.96f, 2.2f, std::move(jx), std::move(jy));
                        if (sec.size() >= 2)
                        {
                            for (size_t i = 0; i < sec.size(); ++i)
                            {
                                dx.push_back(makeX(sec[i]));
                                dy.push_back(std::clamp(metricOf(secM[i]) / yMax, 0.0f, 1.0f));
                            }
                            addSeries("Dec 21 (Winter)", {0.38f, 0.80f, 1.00f}, 0.96f, 2.2f, std::move(dx), std::move(dy));
                        }
                    }
                    else
                    {
                        // Total curve (white) + top 5 constellations/categories (in Counts mode).
                        std::vector<float> tx, ty;
                        for (size_t i = 0; i < prim.size(); ++i)
                        {
                            tx.push_back(makeX(prim[i]));
                            ty.push_back(std::clamp(metricOf(primM[i]) / yMax, 0.0f, 1.0f));
                        }
                        addSeries("Total", {0.95f, 0.96f, 1.00f}, 0.95f, 2.2f, std::move(tx), std::move(ty));

                        if (st.curveMetric == 0)
                        {
                            if (st.groupMode == 0)
                            {
                                // Rank constellations by peak visible count across the time window.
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
                                    std::vector<float> cx, cy;
                                    for (size_t i = 0; i < prim.size(); ++i)
                                    {
                                        cx.push_back(makeX(prim[i]));
                                        cy.push_back(std::clamp((float)primM[i].perConstVisible[c] / yMax, 0.0f, 1.0f));
                                    }
                                    addSeries(constellations[c].name, orbitLineColor(constellations[c]), 0.85f, 1.5f,
                                              std::move(cx), std::move(cy));
                                }
                            }
                            else
                            {
                                // Group by category over the window.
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
                                    std::vector<float> cx, cy;
                                    for (size_t i = 0; i < prim.size(); ++i)
                                    {
                                        uint32_t sum = 0;
                                        for (uint32_t c = 0; c < std::min<uint32_t>((uint32_t)constellations.size(), kSatStatsMaxConst); ++c)
                                            if (constCategoryOf(constellations[c]) == cn) sum += primM[i].perConstVisible[c];
                                        cx.push_back(makeX(prim[i]));
                                        cy.push_back(std::clamp((float)sum / yMax, 0.0f, 1.0f));
                                    }
                                    addSeries(cn, categoryColor(cn), 0.88f, 1.6f, std::move(cx), std::move(cy));
                                }
                            }
                        }
                    }

                    // Pinned baseline curve overlay
                    if (st.hasBaseline && baseCurveM.size() >= 2)
                    {
                        std::vector<float> bx, by;
                        const size_t nb = baseCurveM.size();
                        for (size_t i = 0; i < nb; ++i)
                        {
                            const float xf = (nb > 1) ? (float)i / (float)(nb - 1) : 0.0f;
                            bx.push_back(xf);
                            by.push_back(std::clamp(metricOf(baseCurveM[i]) / yMax, 0.0f, 1.0f));
                        }
                        addSeries("Baseline", {0.72f, 0.72f, 0.78f}, 0.55f, 1.3f, std::move(bx), std::move(by));
                    }
                }
                st.plot.series = st.plotSeries;
                st.plot.seriesCount = sCount;

                // Plot container with left Y-axis gutter and bottom X-axis gutter
                CLAY(CLAY_ID("SSCurveWrap"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                 .childGap = 2,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                    CLAY(CLAY_ID("SSCurveMid"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                     .childGap = 4,
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        // Y-axis tick column
                        CLAY(CLAY_ID("SSCurveYCol"),
                             {.layout = {.sizing = {CLAY_SIZING_FIXED(38), CLAY_SIZING_GROW(0)},
                                         .childAlignment = {.x = CLAY_ALIGN_X_RIGHT},
                                         .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                        {
                            for (int k = 0; k < 5; ++k)
                            {
                                const float val = yMax * (float)(4 - k) / 4.0f;
                                if (st.curveMetric == 0)
                                    std::snprintf(st.yTickBuf[k], sizeof(st.yTickBuf[k]), "%.0f", val);
                                else if (st.curveMetric == 1)
                                    std::snprintf(st.yTickBuf[k], sizeof(st.yTickBuf[k]), "%.2f", val);
                                else
                                    std::snprintf(st.yTickBuf[k], sizeof(st.yTickBuf[k]), "%.1f%%", val);
                                text(st.yTickBuf[k], Pal::textDim, 10);
                                if (k < 4)
                                    CLAY(CLAY_IDI("SSYSp", k), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0)}}}) {}
                            }
                        }

                        // Plot canvas: frame bg -> twilight shading & grid (non-floating) -> UIPlot curves (child)
                        CLAY(CLAY_ID("SSCurveFrame"),
                             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                         .padding = {1, 1, 1, 1}},
                              .backgroundColor = Pal::plotBg,
                              .cornerRadius = CLAY_CORNER_RADIUS(4),
                              .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
                        {
                            CLAY(plotId,
                                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                  .custom = {.customData = &st.plotBgBlock}})
                            {
                                if (st.plot.seriesCount > 0)
                                {
                                    CLAY(CLAY_ID("SSCurveLinesOverlay"),
                                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                          .custom = {.customData = &st.plot}}) {}
                                }
                                else
                                {
                                    CLAY(CLAY_ID("SSCurveEmpty"),
                                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                     .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
                                    {
                                        text(st.curveMode == 0
                                                 ? "Advance time or click Night / 24h / Solstices"
                                                 : "Sweeping GPU orbits...",
                                             Pal::textDim, 10);
                                    }
                                }
                            }
                        }
                    }

                    // X-axis ticks
                    CLAY(CLAY_ID("SSCurveXRow"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                     .padding = {42, 0, 0, 0},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        for (int k = 0; k < 5; ++k)
                        {
                            const double xv = xMin + (xMax - xMin) * (double)k / 4.0;
                            if (useSunX)
                                std::snprintf(st.xTickBuf[k], sizeof(st.xTickBuf[k]), "%+.0fd", xv);
                            else if (st.curveMode == 3)
                                formatLocalSolarOffset(xv, st.xTickBuf[k], sizeof(st.xTickBuf[k]));
                            else if (prim.size() >= 2)
                                formatUtcStamp(xv, st.xTickBuf[k], sizeof(st.xTickBuf[k]), false);
                            else
                                std::snprintf(st.xTickBuf[k], sizeof(st.xTickBuf[k]), "-");
                            text(st.xTickBuf[k], Pal::textDim, 10);
                            if (k < 4)
                                CLAY(CLAY_IDI("SSXSp", k), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                        }
                    }
                }

                // Legend + Twilight key
                CLAY(CLAY_ID("SSCurveLegend"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 8,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    for (int k = 0; k < std::min(st.legendCount, 4); ++k)
                    {
                        const Clay_Color lc{st.legendColors[k].r * 255.0f, st.legendColors[k].g * 255.0f,
                                            st.legendColors[k].b * 255.0f, 255.0f};
                        CLAY(CLAY_IDI("SSLegSw", k),
                             {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(3)}},
                              .backgroundColor = lc}) {}
                        const std::string shortN = shortLegendName(st.legendNames[k]);
                        text(uiKitStr("%s", shortN.c_str()), Pal::textDim, 10);
                    }
                }
                if (st.legendCount > 4)
                {
                    CLAY(CLAY_ID("SSCurveLegend2"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                     .childGap = 8,
                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        for (int k = 4; k < st.legendCount; ++k)
                        {
                            const Clay_Color lc{st.legendColors[k].r * 255.0f, st.legendColors[k].g * 255.0f,
                                                st.legendColors[k].b * 255.0f, 255.0f};
                            CLAY(CLAY_IDI("SSLegSw", k),
                                 {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(3)}},
                                  .backgroundColor = lc}) {}
                            const std::string shortN = shortLegendName(st.legendNames[k]);
                            text(uiKitStr("%s", shortN.c_str()), Pal::textDim, 10);
                        }
                    }
                }
                text(st.curveMode == 0
                         ? uiKitStr("Live tape: %d pts | Shading: Day / Civil(-6d) / Naut(-12d) / Astro(-18d)",
                                    (int)st.liveTape.size())
                         : uiKitStr("%s | Shading: Day / Civil / Naut / Astro", st.sweepLabel.c_str()),
                     Pal::textHint, 10);
            }

            // ── Tab 2: Magnitude Distribution, Sky Zones & Instrument Contamination ──────
            else
            {
                CLAY(CLAY_ID("SSDistScroll"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                 .childGap = 5,
                                 .layoutDirection = CLAY_TOP_TO_BOTTOM},
                      .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                {
                CLAY(CLAY_ID("SSDistBar"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .childGap = 4,
                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    text("Mag Curve:", Pal::textDim, 11);
                    if (uiButton(inp, ui, "SSDM", 0, "Cumulative (CDF)", "Total satellites brighter than or equal to mag M",
                                 st.distMode == 0))
                        st.distMode = 0;
                    if (uiButton(inp, ui, "SSDM", 1, "Histogram", "Satellites per 0.5-mag bin", st.distMode == 1))
                        st.distMode = 1;
                    CLAY(CLAY_ID("SSDMSp"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    text("Amber: thresh | Red: IAU 7.0", Pal::textHint, 10);
                }

                // Mag distribution plot (bins 0..30: -3.5 to +11.5)
                const Clay_ElementId dPlotId = CLAY_ID("SSDistPlot");
                const Clay_ElementData dpd = Clay_GetElementData(dPlotId);
                const float dpW = dpd.found ? dpd.boundingBox.width : 360.0f;
                const float dpH = dpd.found ? dpd.boundingBox.height : 108.0f;

                constexpr int kShowBins = 31; // -3.5 .. +11.5
                float dMax = 5.0f;
                for (int b = 0; b < kShowBins; ++b)
                {
                    const float v = (st.distMode == 0) ? (float)liveM.magCdf[b] : (float)liveM.magHist[b];
                    dMax = std::max(dMax, v);
                    if (st.hasBaseline)
                    {
                        const float bv = (st.distMode == 0) ? (float)baseM.magCdf[b] : (float)baseM.magHist[b];
                        dMax = std::max(dMax, bv);
                    }
                }
                dMax *= 1.12f;

                st.distQuads.clear();
                for (int g = 1; g <= 3; ++g)
                    st.distQuads.push_back({0.0f, dpH * (float)g / 4.0f, dpW, 1.0f, {1.0f, 1.0f, 1.0f, 0.08f}});

                // Histogram bars when in histogram mode
                if (st.distMode == 1 && st.hasLive && dpW > 10.0f)
                {
                    const float bw = dpW / (float)kShowBins;
                    const int maxBin = magThresholdMaxBin(st.magThresh);
                    for (int b = 0; b < kShowBins; ++b)
                    {
                        const float frac = std::clamp((float)liveM.magHist[b] / dMax, 0.0f, 1.0f);
                        const float bh = frac * dpH;
                        if (bh >= 0.5f)
                        {
                            glm::vec4 col = (b <= maxBin) ? glm::vec4(0.35f, 0.80f, 1.00f, 0.72f)
                                                          : glm::vec4(0.45f, 0.48f, 0.56f, 0.42f);
                            st.distQuads.push_back({(float)b * bw + 1.0f, dpH - bh, std::max(1.0f, bw - 2.0f), bh, col});
                        }
                    }
                }

                // Vertical markers: active threshold (amber) and IAU mag 7.0 (red)
                auto vMark = [&](float magVal, glm::vec4 col) {
                    const float nx = std::clamp((magVal - kMagBinMin) / (float)(kShowBins - 1) / kMagBinStep, 0.0f, 1.0f);
                    st.distQuads.push_back({nx * dpW, 0.0f, 1.5f, dpH, col});
                };
                vMark(7.0f, {0.95f, 0.28f, 0.25f, 0.75f});
                vMark(st.magThresh, {1.00f, 0.78f, 0.25f, 0.90f});

                st.distBlock.quads = st.distQuads.data();
                st.distBlock.quadCount = (int)st.distQuads.size();
                st.distBlock.runs = nullptr;
                st.distBlock.runCount = 0;

                int dsCount = 0;
                if (st.distMode == 0 && st.hasLive)
                {
                    st.distX[0].clear();
                    st.distY[0].clear();
                    for (int b = 0; b < kShowBins; ++b)
                    {
                        st.distX[0].push_back((float)b / (float)(kShowBins - 1));
                        st.distY[0].push_back(std::clamp((float)liveM.magCdf[b] / dMax, 0.0f, 1.0f));
                    }
                    st.distSeries[0] = {st.distX[0].data(), st.distY[0].data(), (int)st.distX[0].size(),
                                        {0.38f, 0.84f, 1.00f, 0.95f}, 2.2f};
                    dsCount = 1;
                    if (st.hasBaseline)
                    {
                        st.distX[1].clear();
                        st.distY[1].clear();
                        for (int b = 0; b < kShowBins; ++b)
                        {
                            st.distX[1].push_back((float)b / (float)(kShowBins - 1));
                            st.distY[1].push_back(std::clamp((float)baseM.magCdf[b] / dMax, 0.0f, 1.0f));
                        }
                        st.distSeries[1] = {st.distX[1].data(), st.distY[1].data(), (int)st.distX[1].size(),
                                            {0.72f, 0.72f, 0.78f, 0.55f}, 1.4f};
                        dsCount = 2;
                    }
                }
                st.distPlot.series = st.distSeries;
                st.distPlot.seriesCount = dsCount;

                // Plot row
                CLAY(CLAY_ID("SSDistPlotRow"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(112)},
                                 .childGap = 4,
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    CLAY(CLAY_ID("SSDistYCol"),
                         {.layout = {.sizing = {CLAY_SIZING_FIXED(38), CLAY_SIZING_GROW(0)},
                                     .childAlignment = {.x = CLAY_ALIGN_X_RIGHT},
                                     .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                    {
                        for (int k = 0; k < 5; ++k)
                        {
                            std::snprintf(st.distYTickBuf[k], sizeof(st.distYTickBuf[k]), "%.0f",
                                          dMax * (float)(4 - k) / 4.0f);
                            text(st.distYTickBuf[k], Pal::textDim, 10);
                            if (k < 4)
                                CLAY(CLAY_IDI("SSDYSp", k), {.layout = {.sizing = {CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0)}}}) {}
                        }
                    }
                    CLAY(CLAY_ID("SSDistFrame"),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                     .padding = {1, 1, 1, 1}},
                          .backgroundColor = Pal::plotBg,
                          .cornerRadius = CLAY_CORNER_RADIUS(4),
                          .border = {.color = Pal::cardBorder, .width = CLAY_BORDER_ALL(1)}})
                    {
                        CLAY(dPlotId,
                             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                              .custom = {.customData = &st.distBlock}})
                        {
                            if (st.distPlot.seriesCount > 0)
                            {
                                CLAY(CLAY_ID("SSDistLine"),
                                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                      .custom = {.customData = &st.distPlot}}) {}
                            }
                        }
                    }
                }
                CLAY(CLAY_ID("SSDistXRow"),
                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                 .padding = {42, 0, 0, 0},
                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                {
                    constexpr const char *kMagX[6] = {"-3.5", "-0.5", "2.5", "5.5", "8.5", "11.5"};
                    for (int k = 0; k < 6; ++k)
                    {
                        text(kMagX[k], Pal::textDim, 10);
                        if (k < 5)
                            CLAY(CLAY_IDI("SSDXSp", k), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1)}}}) {}
                    }
                }

                // Sky-Zone Elevation Breakdown (0-20 / 20-45 / 45-90 deg)
                uiSection("SSSecZones", 0, "SKY-ZONE ELEVATION BREAKDOWN");
                const uint32_t zTot = std::max(1u, liveM.zoneCounts[0] + liveM.zoneCounts[1] + liveM.zoneCounts[2]);
                constexpr const char *kZoneNames[3] = {"Horizon (0-20d)", "Mid-sky (20-45d)", "Zenith (45-90d)"};
                constexpr Clay_Color kZoneCols[3] = {
                    {235, 145, 70, 220}, {95, 195, 255, 220}, {120, 230, 150, 220}};
                for (int z = 0; z < 3; ++z)
                {
                    const float frac = (float)liveM.zoneCounts[z] / (float)zTot;
                    CLAY(CLAY_IDI("SSZoneRow", z),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                     .childGap = 6,
                                     .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        CLAY(CLAY_IDI("SSZoneLbl", z), {.layout = {.sizing = {CLAY_SIZING_FIXED(112), CLAY_SIZING_FIT(0)}}})
                        { text(kZoneNames[z], Pal::textDim, 10); }
                        CLAY(CLAY_IDI("SSZoneTrack", z),
                             {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(8)},
                                         .layoutDirection = CLAY_LEFT_TO_RIGHT},
                              .backgroundColor = Pal::trackBg,
                              .cornerRadius = CLAY_CORNER_RADIUS(2)})
                        {
                            if (frac > 0.002f)
                            {
                                CLAY(CLAY_IDI("SSZoneFill", z),
                                     {.layout = {.sizing = {CLAY_SIZING_PERCENT(frac), CLAY_SIZING_FIXED(8)}},
                                      .backgroundColor = kZoneCols[z],
                                      .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
                            }
                        }
                        CLAY(CLAY_IDI("SSZoneVal", z),
                             {.layout = {.sizing = {CLAY_SIZING_FIXED(76), CLAY_SIZING_FIT(0)},
                                         .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                        { text(uiKitStr("%u (%.0f%%)", liveM.zoneCounts[z], frac * 100.0f), Pal::volValue, 10); }
                    }
                }

                // Diffuse NSB & Instrument Contamination Summary
                uiSection("SSSecInst", 0, "OBSERVATORY & IMAGING IMPACT");
                text(uiKitStr("Diffuse: +%.1f%% NSB (%.0f ucd/m2) | Fog >=6: +%.2f%%",
                              liveM.nsbPct, liveM.nsbUcdM2, liveM.nsbFaintPct),
                     Pal::textDim, 10);

                for (int k = 0; k < 4; ++k)
                {
                    CLAY(CLAY_IDI("SSInstRow", k),
                         {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                     .padding = {4, 4, 2, 2},
                                     .childGap = 6,
                                     .layoutDirection = CLAY_LEFT_TO_RIGHT},
                          .backgroundColor = (st.instIdx == k) ? Pal::cardBgSel : ((k & 1) ? Pal::rowStripe : Clay_Color{0, 0, 0, 0}),
                          .cornerRadius = CLAY_CORNER_RADIUS(3)})
                    {
                        const bool h = Clay_Hovered();
                        uiHovRoll(0x55300000u + (uint32_t)k, h);
                        sndClick(h, inp.lmbPressed);
                        if (h && inp.lmbPressed)
                            st.instIdx = k;
                        CLAY(CLAY_IDI("SSInstN", k), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)}}})
                        { text(kInstruments[k].name, Pal::textPrimary, 10); }
                        CLAY(CLAY_IDI("SSInstSpec", k), {.layout = {.sizing = {CLAY_SIZING_FIXED(84), CLAY_SIZING_FIT(0)}}})
                        { text(uiKitStr("%.1fd / %.0fs", kInstruments[k].fovDeg, kInstruments[k].exposureS), Pal::textDim, 10); }
                        CLAY(CLAY_IDI("SSInstTr", k), {.layout = {.sizing = {CLAY_SIZING_FIXED(62), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                        { text(uiKitStr("%.2f tr", liveM.trailsPerExp[k]), Pal::volValue, 10); }
                        CLAY(CLAY_IDI("SSInstPr", k), {.layout = {.sizing = {CLAY_SIZING_FIXED(54), CLAY_SIZING_FIT(0)}, .childAlignment = {.x = CLAY_ALIGN_X_RIGHT}}})
                        {
                            const double pct = liveM.contamProb[k] * 100.0;
                            text(uiKitStr("%.0f%% hit", pct), pct >= 50.0 ? Pal::textWarn : Pal::textOk, 10);
                        }
                    }
                }
                } // SSDistScroll
            }

            // ── Footer: CSV / JSON Export Bar ────────────────────────────────────────────
            CLAY(CLAY_ID("SatStatsFooter"),
                 {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                             .padding = {0, 0, 4, 0},
                             .childGap = 6,
                             .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                             .layoutDirection = CLAY_LEFT_TO_RIGHT},
                  .border = {.color = Pal::divider, .width = {.top = 1}}})
            {
                if (uiButton(inp, ui, "SSExpCsv", 0, "Export CSV",
                             "Write time-series / snapshot CSV to user_data/exports/", false, st.hasLive))
                {
                    std::string p, e;
                    st.exportOk = satStatsExportCsv(p, e);
                    st.exportMsg = st.exportOk
                                       ? ("Saved exports/" + std::filesystem::path(p).filename().string())
                                       : e;
                }
                if (uiButton(inp, ui, "SSExpJson", 0, "Export JSON",
                             "Write full provenance snapshot, histograms, and curve JSON to user_data/exports/", false,
                             st.hasLive))
                {
                    std::string p, e;
                    st.exportOk = satStatsExportJson(p, e);
                    st.exportMsg = st.exportOk
                                       ? ("Saved exports/" + std::filesystem::path(p).filename().string())
                                       : e;
                }
                if (!st.exportMsg.empty())
                {
                    std::string em = st.exportMsg;
                    if (em.size() > 32) em = em.substr(0, 29) + "...";
                    text(uiKitStr("%s", em.c_str()), st.exportOk ? Pal::textOk : Pal::textWarn, 10);
                }
                else if (st.hasBaseline)
                {
                    text(uiKitStr("%s", st.baselineLabel.c_str()), Pal::textDim, 10);
                }
            }
            } // SatStatsBody
        });
}
