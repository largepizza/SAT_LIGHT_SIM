#include "SatTrace.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>

namespace
{
constexpr const char *kTraceFormat = "sat-light-sim-trace/1";
constexpr const char *kTraceColumns = "t_j2000,sun_alt_deg,elevation_deg,azimuth_deg,range_m,phase_deg,"
                                      "off_specular_deg,lit_factor,mag,m1000,extinction_mag,mag_apparent,"
                                      "dominant_lobe";

double sinElevationAt(const SatTraceSetup &s, double t)
{
    const glm::dvec3 sat = satOrbitStateAt(s.orbit, t).posEci;
    const glm::dvec3 obs = observerEciAt(s.obsDirEcef, s.obsRadiusM, t);
    return glm::dot(glm::normalize(sat - obs), glm::normalize(obs));
}

// Bisects a horizon crossing between a (below) and b (above), or the reverse, to 0.1 s.
double refineCrossing(const SatTraceSetup &s, double a, double b)
{
    const bool aUp = sinElevationAt(s, a) > 0.0;
    for (int i = 0; i < 40 && std::abs(b - a) > 0.1; ++i)
    {
        const double m = 0.5 * (a + b);
        ((sinElevationAt(s, m) > 0.0) == aUp ? a : b) = m;
    }
    return 0.5 * (a + b);
}

std::string fmtG(double v)
{
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    return buf;
}

std::string fmtVec(glm::dvec3 v) { return fmtG(v.x) + " " + fmtG(v.y) + " " + fmtG(v.z); }

bool parseVec(const std::string &s, glm::dvec3 &v)
{
    std::istringstream is(s);
    return (bool)(is >> v.x >> v.y >> v.z);
}

// A magnitude-like field: empty when dark (non-finite).
std::string fmtMag(double v)
{
    if (!std::isfinite(v))
        return "";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return buf;
}

double parseMag(const std::string &s) { return s.empty() ? INFINITY : std::strtod(s.c_str(), nullptr); }
} // namespace

SatTraceRow evalSatTraceRow(const SatTraceSetup &setup, const std::vector<AttitudeGroup> &groups,
                            const std::vector<GpuSatLobe> &lobes, const SatOcclusion *occ, double t)
{
    SatPhotInputs in;
    in.sunDirEci = sunDirEciAt(t);
    in.obsEci = observerEciAt(setup.obsDirEcef, setup.obsRadiusM, t);
    in.flareTiltRad = setup.flareTiltRad;
    if (setup.groundSite)
    {
        in.hasSiteIdeal = true;
        in.siteIdeal =
            satGroundSiteIdeal(setup.groundAim, setup.orbit, (uint32_t)std::max(0, setup.satelliteIndex), t, in.sunDirEci)
                .ideal;
    }
    const SatPhotResult r =
        evalSatPhotometry(groups, lobes, setup.orbit, t, in, nullptr, setup.occlusion ? occ : nullptr);

    SatTraceRow row;
    row.tJ2000 = t;
    const glm::dvec3 up = glm::normalize(in.obsEci);
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
    east = glm::length(east) > 1e-12 ? glm::normalize(east) : glm::dvec3(1.0, 0.0, 0.0);
    const glm::dvec3 north = glm::cross(up, east);
    const glm::dvec3 toSat = r.orbit.posEci - in.obsEci;
    row.sunAltDeg = glm::degrees(std::asin(glm::clamp(glm::dot(in.sunDirEci, up), -1.0, 1.0)));
    row.elevationDeg = glm::degrees(std::asin(glm::clamp(r.sinElevation, -1.0, 1.0)));
    double az = glm::degrees(std::atan2(glm::dot(toSat, east), glm::dot(toSat, north)));
    row.azimuthDeg = az < 0.0 ? az + 360.0 : az;
    row.rangeM = r.rangeM;
    row.phaseDeg = glm::degrees(r.phaseAngleRad);
    row.offSpecularDeg = glm::degrees(r.offSpecularRad);
    row.litFactor = r.litFactor;
    row.mag = r.supported ? r.magnitude : INFINITY;
    row.m1000 = r.supported ? r.magnitude1000 : INFINITY;
    row.extinctionMag = r.sinElevation > 0.0
                            ? atmExtinctionMag(in.obsEci, glm::normalize(toSat), r.rangeM, setup.extinctionK)
                            : INFINITY; // below the horizon: behind the Earth
    row.magApparent = row.mag + row.extinctionMag;
    row.dominantLobe = r.dominantLobe;
    return row;
}

int refineSatTraceTurns(const SatTraceSetup &setup, const std::vector<AttitudeGroup> &groups,
                        const std::vector<GpuSatLobe> &lobes, const SatOcclusion *occ, double t0, double t1,
                        std::vector<SatTraceRow> &rows)
{
    const SatGroundSiteAim &aim = setup.groundAim;
    if (!setup.groundSite || !(t1 > t0))
        return 0;
    constexpr double kScanDeg = 0.25; // reflected ray per scan step, at the turn's fastest
    constexpr double kNearDeg = 4.0;  // a close approach within this gets rows
    // Along-track offsets (deg of reflected ray) of the rows about the closest approach: dense across the Sun's
    // image (0.27 deg radius), sparse in the lobe's wings.
    static constexpr double kOffsetsDeg[] = {0.0,  0.03, 0.06, 0.09, 0.12, 0.16, 0.2, 0.24, 0.28, 0.32, 0.38,
                                             0.45, 0.55, 0.7,  0.9,  1.2,  1.6,  2.2, 3.0,  4.0};
    const uint32_t idx = (uint32_t)std::max(0, setup.satelliteIndex);
    const double rate = std::max(0.01, aim.maxRateDegPerSec);
    const double dt = std::clamp(kScanDeg / (3.0 * rate), 0.01, 1.0);
    auto angleDeg = [](const glm::dvec3 &a, const glm::dvec3 &b)
    { return glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b))); };
    // The mirror's reflected Sun ray and the direction to the observer, at t within the gap w describes.
    auto rays = [&](const SatGroundSiteResult &w, double t, glm::dvec3 &ray, glm::dvec3 &toObs)
    {
        const glm::dvec3 sun = sunDirEciAt(t);
        ray = glm::reflect(-sun, satGroundSiteIdealOn(aim, setup.orbit, w, t, sun));
        toObs = observerEciAt(setup.obsDirEcef, setup.obsRadiusM, t) - satOrbitStateAt(setup.orbit, t).posEci;
    };
    auto offSpec = [&](const SatGroundSiteResult &w, double t)
    {
        glm::dvec3 ray, toObs;
        rays(w, t, ray, toObs);
        return angleDeg(ray, toObs);
    };
    const size_t before = rows.size();
    std::vector<double> ts, gs;
    auto scanTurn = [&](const SatGroundSiteResult &w, double a, double b)
    {
        const int n = std::max(2, (int)std::ceil((b - a) / dt));
        ts.resize(n + 1);
        gs.resize(n + 1);
        for (int i = 0; i <= n; ++i)
        {
            ts[i] = a + (b - a) * i / n;
            gs[i] = offSpec(w, ts[i]);
        }
        for (int i = 0; i <= n; ++i)
        {
            if ((i > 0 && gs[i] > gs[i - 1]) || (i < n && gs[i] >= gs[i + 1]) || gs[i] > kNearDeg + 3.0 * kScanDeg)
                continue;
            double lo = ts[std::max(0, i - 1)], hi = ts[std::min(n, i + 1)];
            constexpr double kG = 0.6180339887498949;
            double x1 = hi - kG * (hi - lo), x2 = lo + kG * (hi - lo);
            double f1 = offSpec(w, x1), f2 = offSpec(w, x2);
            for (int it = 0; it < 40 && hi - lo > 1e-4; ++it)
                if (f1 < f2)
                {
                    hi = x2, x2 = x1, f2 = f1;
                    x1 = hi - kG * (hi - lo);
                    f1 = offSpec(w, x1);
                }
                else
                {
                    lo = x1, x1 = x2, f1 = f2;
                    x2 = lo + kG * (hi - lo);
                    f2 = offSpec(w, x2);
                }
            const double tm = 0.5 * (lo + hi);
            if (offSpec(w, tm) > kNearDeg)
                continue;
            // The ray's angular speed there (deg/s): time per degree of offset.
            constexpr double e = 0.01;
            glm::dvec3 rA, rB, o;
            rays(w, tm - e, rA, o);
            rays(w, tm + e, rB, o);
            const double v = std::max(angleDeg(rA, rB) / (2.0 * e), 1e-3);
            for (double off : kOffsetsDeg)
                for (double sgn : {-1.0, 1.0})
                {
                    if (off == 0.0 && sgn > 0.0)
                        continue;
                    const double t = tm + sgn * off / v;
                    if (t > t0 && t < t1)
                        rows.push_back(evalSatTraceRow(setup, groups, lobes, occ, t));
                }
        }
    };
    double t = t0;
    for (int guard = 0; t <= t1 && guard < 100000; ++guard)
    {
        const SatGroundSiteResult w = satGroundSiteIdeal(aim, setup.orbit, idx, t, sunDirEciAt(t));
        if (w.target >= 0)
        {
            t = std::max(w.targetEndT + 1e-3, t + 1e-3);
            continue;
        }
        // Between two sites: the turn off the last one, then the turn onto the next (at most the gap's half each).
        const double mid = 0.5 * (std::max(w.prevEndT, t0 - 2000.0) + std::min(w.nextStartT, t1 + 2000.0));
        auto turn = [&](double at, double sgn) // at: the site's end or start; sgn: where its turn lies
        {
            double s = 0.0;
            satGroundSiteIdealOn(aim, setup.orbit, w, at + sgn * 1e-3, sunDirEciAt(at), &s);
            const double a = std::max(t0, sgn > 0.0 ? at : std::max(at - 1.5 * s, mid)), b = std::min(t1, sgn > 0.0 ? std::min(at + 1.5 * s, mid) : at);
            if (b > a + 1e-6)
                scanTurn(w, a, b);
        };
        if (w.prevTarget >= 0)
            turn(w.prevEndT, 1.0);
        if (w.nextTarget >= 0)
            turn(w.nextStartT, -1.0);
        t = w.nextTarget >= 0 ? std::max(w.nextStartT, t) + 1e-3 : t + 300.0;
    }
    return (int)(rows.size() - before);
}

bool satTracePassWindow(const SatTraceSetup &s, double t0, double &tStart, double &tEnd)
{
    constexpr double kStep = 10.0;
    const double period = 2.0 * satphot::kPi *
                          std::sqrt(s.orbit.rSatM * s.orbit.rSatM * s.orbit.rSatM / satphot::kGM);
    const double maxPass = 0.5 * period; // no LEO pass is above the horizon for half an orbit
    double tUp = t0;
    if (sinElevationAt(s, t0) <= 0.0)
    {
        bool found = false;
        for (double t = t0 + kStep; t <= t0 + 2.0 * period; t += kStep)
            if (sinElevationAt(s, t) > 0.0)
            {
                tUp = refineCrossing(s, t - kStep, t);
                found = true;
                break;
            }
        if (!found)
        {
            tStart = t0 - 600.0;
            tEnd = t0 + 600.0;
            return false;
        }
        tUp += 0.1; // just inside the pass
    }
    tStart = tUp - maxPass;
    for (double t = tUp - kStep; t >= tUp - maxPass; t -= kStep)
        if (sinElevationAt(s, t) <= 0.0)
        {
            tStart = refineCrossing(s, t, t + kStep);
            break;
        }
    tEnd = tUp + maxPass;
    for (double t = tUp + kStep; t <= tUp + maxPass; t += kStep)
        if (sinElevationAt(s, t) <= 0.0)
        {
            tEnd = refineCrossing(s, t - kStep, t);
            break;
        }
    return true;
}

std::string satTraceFileHash(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return "unreadable";
    uint64_t h = 1469598103934665603ull;
    for (std::istreambuf_iterator<char> it(f), end; it != end; ++it)
    {
        h ^= (unsigned char)*it;
        h *= 1099511628211ull;
    }
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
    return buf;
}

std::string formatSatTraceRow(const SatTraceRow &r)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%.6f,%.6f,%.6f,%.3f,%.6f,%.6f,%.6f,", r.sunAltDeg, r.elevationDeg,
                  r.azimuthDeg, r.rangeM, r.phaseDeg, r.offSpecularDeg, r.litFactor);
    return std::string(buf) + fmtMag(r.mag) + "," + fmtMag(r.m1000) + "," + fmtMag(r.extinctionMag) + "," +
           fmtMag(r.magApparent) + "," + std::to_string(r.dominantLobe);
}

bool writeSatTraceCsv(const std::string &path, const SatTraceSetup &s, const std::vector<SatTraceRow> &rows,
                      std::string &err)
{
    std::ofstream f(path, std::ios::binary);
    if (!f)
    {
        err = "cannot write " + path;
        return false;
    }
    const SatOrbitElems &o = s.orbit;
    f << "# format: " << kTraceFormat << "\n"
      << "# app_version: " << s.appVersion << "\n"
      << "# git_commit: " << s.gitCommit << "\n"
      << "# model: " << s.modelId << "\n"
      << "# model_hash: " << s.modelHash << "\n"
      << "# type: " << s.typeName << "\n"
      << "# satellite_index: " << s.satelliteIndex << "\n"
      << "# lobe_budget: " << s.lobeBudget << "\n"
      << (s.matteBooms ? "# matte_booms: 1\n" : "")
      << "# occlusion: " << (s.occlusion ? 1 : 0) << "\n"
      << "# orbit_raan: " << fmtG(o.raan) << "\n"
      << "# orbit_incl: " << fmtG(o.incl) << "\n"
      << "# orbit_u0: " << fmtG(o.u0) << "\n"
      << "# orbit_r_sat_m: " << fmtG(o.rSatM) << "\n"
      << "# orbit_mean_motion: " << fmtG(o.meanMot) << "\n"
      << "# orbit_sso: " << (o.sso ? 1 : 0) << "\n"
      << "# orbit_raan_anchor_t: " << fmtG(o.raanAnchorT) << "\n"
      << "# orbit_tumble_rate: " << fmtG(o.tumbleRate) << "\n"
      << "# orbit_tumble_phase: " << fmtG(o.tumblePhase) << "\n"
      << "# orbit_tumble_axis: " << fmtVec(o.tumbleAxis) << "\n"
      << "# orbit_formation: " << (o.formation ? 1 : 0) << "\n"
      << "# orbit_formation_pqk: " << fmtVec(glm::dvec3(o.formP, o.formQ, o.formK)) << "\n"
      << "# observer_dir_ecef: " << fmtVec(s.obsDirEcef) << "\n"
      << "# observer_radius_m: " << fmtG(s.obsRadiusM) << "\n"
      << "# flare_tilt_rad: " << fmtG(s.flareTiltRad) << "\n"
      << "# extinction_k: " << fmtG(s.extinctionK) << "\n";
    if (s.groundSite)
    {
        f << "# ground_gap_s: " << fmtG(s.groundAim.gapS) << "\n"
          << "# ground_max_rate_deg_s: " << fmtG(s.groundAim.maxRateDegPerSec) << "\n"
          << "# ground_min_elev_sin: " << fmtG(s.groundAim.minElevSin) << "\n";
        // x y z radius [demand weight]: the weight (siteSchedule's demandW) is optional, 1 when absent (files before
        // 2026-12-11 lack it; a /1 reader that stops after four numbers still reads these).
        for (size_t k = 0; k < s.groundAim.targetsEcef.size(); ++k)
        {
            const glm::dvec4 &tg = s.groundAim.targetsEcef[k];
            f << "# ground_target: " << fmtG(tg.x) << " " << fmtG(tg.y) << " " << fmtG(tg.z) << " " << fmtG(tg.w);
            if (k < s.groundAim.targetWeight.size())
                f << " " << fmtG(s.groundAim.targetWeight[k]);
            f << "\n";
        }
    }
    f << "# note: t_j2000 is sim time (s since J2000, UTC; the Earth rotation angle is GMST). Empty magnitude fields = dark (Earth's shadow) or below the horizon.\n"
      << kTraceColumns << "\n";
    for (const SatTraceRow &r : rows)
        f << fmtG(r.tJ2000) << "," << formatSatTraceRow(r) << "\n";
    if (!f)
    {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

bool readSatTraceCsv(const std::string &path, SatTraceSetup &s, std::vector<SatTraceRow> &rows, std::string &err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        err = "cannot open " + path;
        return false;
    }
    rows.clear();
    std::string line, format;
    bool sawColumns = false;
    int lineNo = 0;
    while (std::getline(f, line))
    {
        ++lineNo;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        if (line[0] == '#')
        {
            const size_t colon = line.find(':');
            if (colon == std::string::npos)
                continue;
            const std::string key = line.substr(2, colon - 2);
            const std::string v = colon + 2 <= line.size() ? line.substr(colon + 2) : "";
            const double d = std::strtod(v.c_str(), nullptr);
            bool ok = true;
            if (key == "format") format = v;
            else if (key == "app_version") s.appVersion = v;
            else if (key == "git_commit") s.gitCommit = v;
            else if (key == "model") s.modelId = v;
            else if (key == "model_hash") s.modelHash = v;
            else if (key == "type") s.typeName = v;
            else if (key == "satellite_index") s.satelliteIndex = (int)d;
            else if (key == "lobe_budget") s.lobeBudget = (int)d;
            else if (key == "matte_booms") s.matteBooms = d != 0.0;
            else if (key == "occlusion") s.occlusion = d != 0.0;
            else if (key == "orbit_raan") s.orbit.raan = d;
            else if (key == "orbit_incl") s.orbit.incl = d;
            else if (key == "orbit_u0") s.orbit.u0 = d;
            else if (key == "orbit_r_sat_m") s.orbit.rSatM = d;
            else if (key == "orbit_mean_motion") s.orbit.meanMot = d;
            else if (key == "orbit_sso") s.orbit.sso = d != 0.0;
            else if (key == "orbit_raan_anchor_t") s.orbit.raanAnchorT = d;
            else if (key == "orbit_tumble_rate") s.orbit.tumbleRate = d;
            else if (key == "orbit_tumble_phase") s.orbit.tumblePhase = d;
            else if (key == "orbit_tumble_axis") ok = parseVec(v, s.orbit.tumbleAxis);
            else if (key == "orbit_formation") s.orbit.formation = d != 0.0;
            else if (key == "orbit_formation_pqk")
            {
                glm::dvec3 f(0.0);
                ok = parseVec(v, f);
                s.orbit.formP = f.x;
                s.orbit.formQ = f.y;
                s.orbit.formK = f.z;
            }
            else if (key == "observer_dir_ecef") ok = parseVec(v, s.obsDirEcef);
            else if (key == "observer_radius_m") s.obsRadiusM = d;
            else if (key == "flare_tilt_rad") s.flareTiltRad = d;
            else if (key == "extinction_k") s.extinctionK = d;
            else if (key == "ground_gap_s") { s.groundSite = true; s.groundAim.gapS = d; }
            else if (key == "ground_max_rate_deg_s") s.groundAim.maxRateDegPerSec = d;
            else if (key == "ground_min_elev_sin") s.groundAim.minElevSin = d;
            else if (key == "ground_target")
            {
                std::istringstream is(v);
                glm::dvec4 tg;
                ok = (bool)(is >> tg.x >> tg.y >> tg.z >> tg.w);
                double wt = 1.0;
                if (!(is >> wt))
                    wt = 1.0; // no weight written (before 2026-12-11): siteSchedule's default
                if (ok)
                {
                    s.groundAim.targetsEcef.push_back(tg);
                    s.groundAim.targetWeight.push_back(wt);
                }
            }
            if (!ok)
            {
                err = path + ":" + std::to_string(lineNo) + ": bad value for " + key;
                return false;
            }
            continue;
        }
        if (!sawColumns)
        {
            if (line != kTraceColumns)
            {
                err = path + ":" + std::to_string(lineNo) + ": unexpected column header";
                return false;
            }
            sawColumns = true;
            continue;
        }
        std::vector<std::string> fld;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ','))
            fld.push_back(cell);
        if (line.back() == ',')
            fld.push_back("");
        if (fld.size() != 13)
        {
            err = path + ":" + std::to_string(lineNo) + ": expected 13 fields, got " + std::to_string(fld.size());
            return false;
        }
        SatTraceRow r;
        r.tJ2000 = std::strtod(fld[0].c_str(), nullptr);
        r.sunAltDeg = std::strtod(fld[1].c_str(), nullptr);
        r.elevationDeg = std::strtod(fld[2].c_str(), nullptr);
        r.azimuthDeg = std::strtod(fld[3].c_str(), nullptr);
        r.rangeM = std::strtod(fld[4].c_str(), nullptr);
        r.phaseDeg = std::strtod(fld[5].c_str(), nullptr);
        r.offSpecularDeg = std::strtod(fld[6].c_str(), nullptr);
        r.litFactor = std::strtod(fld[7].c_str(), nullptr);
        r.mag = parseMag(fld[8]);
        r.m1000 = parseMag(fld[9]);
        r.extinctionMag = parseMag(fld[10]);
        r.magApparent = parseMag(fld[11]);
        r.dominantLobe = std::atoi(fld[12].c_str());
        rows.push_back(r);
    }
    if (format != kTraceFormat)
    {
        err = path + ": format '" + format + "' is not " + kTraceFormat;
        return false;
    }
    if (s.modelId.empty())
    {
        err = path + ": no model";
        return false;
    }
    return true;
}
