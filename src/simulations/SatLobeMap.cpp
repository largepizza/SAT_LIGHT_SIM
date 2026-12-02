// SatLobeMap.cpp — see SatLobeMap.h.
#include "SatLobeMap.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

namespace
{
constexpr double kPiD = 3.14159265358979323846;

// Each lobe's unoccluded Sun and earthshine parts toward body direction o (the toggles applied).
void lobeParts(const SatLobeMapScene &s, const glm::dvec3 &o, double *sun, double *earth)
{
    const bool earthOn = s.useEarth && s.earth.E > 0.0;
    const bool sunOn = s.useSun && s.litFactor > 0.0;
    for (int li = 0; li < s.nLobes; ++li)
    {
        const GpuSatLobe &L = s.lobes[(size_t)li];
        const glm::dvec3 &n = s.nBody[(size_t)li];
        const double w = s.weight[(size_t)li];
        double Is = 0.0, Ie = 0.0;
        if (w > 0.0) // (as evalSatLobesPosed: the shared functions decide facing and transmission)
        {
            if (sunOn)
                Is = satLobeIntensitySun(n, L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, satLobeBeckmann(L),
                                         s.sunBody, o, L.transmission, satLobeMinnaert(L)) *
                     s.litFactor * w;
            if (earthOn)
                Ie = satLobeEarthIntensity(n, L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, satLobeBeckmann(L),
                                           s.earth, o, L.transmission, satLobeMinnaert(L)) *
                     w;
        }
        sun[li] = Is;
        earth[li] = Ie;
    }
}
} // namespace

SatLobeMapScene satLobeMapScene(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in)
{
    SatLobeMapScene s;
    if (lobes.empty() || groups.empty())
        return s;
    SatPhotGeometry g = satPhotGeometry(groups, orbit, tJ2000, in);
    if (!g.r.supported || g.poses.empty())
        return s;
    s.ok = true;
    s.nLobes = (int)lobes.size();
    s.lobes = lobes;
    s.R0 = g.poses[0].R; // group 0 is a root (parents precede children)
    const glm::dmat3 Rt = glm::transpose(s.R0);
    s.nBody.resize(lobes.size());
    s.weight.resize(lobes.size());
    for (size_t li = 0; li < lobes.size(); ++li)
    {
        s.nBody[li] = glm::normalize(Rt * satLobeNormalPosed(lobes, groups, g.poses, (int)li));
        s.weight[li] = satLobePresence(lobes[li], g.unfold, g.buildDays) * orbit.areaScale;
    }
    s.poses = std::move(g.poses);
    s.sunBody = glm::normalize(Rt * g.sun);
    s.sunEci = g.sun;
    s.satEci = g.r.orbit.posEci;
    s.nadirBody = glm::normalize(Rt * g.r.orbit.nadir);
    s.obsBody = glm::normalize(Rt * g.o);
    const double vl = glm::length(g.r.orbit.velocity);
    s.velBody = vl > 0.0 ? Rt * (g.r.orbit.velocity / vl) : glm::dvec3(1.0, 0.0, 0.0);
    s.litFactor = g.r.litFactor;
    s.earthWorld = g.r.earth;
    s.earth = g.r.earth;
    s.earth.dir = Rt * s.earth.dir;
    s.earth.ez = Rt * s.earth.ez;
    s.earth.ex = Rt * s.earth.ex;
    s.rangeM = g.r.rangeM;
    s.earthAngRadius = std::asin(std::clamp(g.rOverD, 0.0, 1.0));
    return s;
}

double satLobeMapEval(const SatLobeMapScene &s, const glm::dvec3 &o, double *perLobe, double *sunPart,
                      double *earthPart)
{
    std::vector<double> sun((size_t)s.nLobes), earth((size_t)s.nLobes);
    lobeParts(s, o, sun.data(), earth.data());
    const bool occOn = s.useOcc && s.occ && !s.occ->lobes.empty();
    const glm::dvec3 ow = s.R0 * o;
    double sum = 0.0, sumSun = 0.0, sumEarth = 0.0;
    for (int li = 0; li < s.nLobes; ++li)
    {
        double Is = sun[(size_t)li], Ie = earth[(size_t)li];
        // Part occlusion exactly as evalSatPhotometry: the Sun needs both rays, earthshine the observer ray.
        if (occOn && li < (int)s.occ->lobes.size())
        {
            const int grp = (int)s.lobes[(size_t)li].group;
            if (Is > 0.0)
                Is *= satLobeVisibility(*s.occ, li, grp, s.poses, s.sunEci, true, ow);
            if (Ie > 0.0)
                Ie *= satLobeVisibility(*s.occ, li, grp, s.poses, s.earthWorld.dir, false, ow);
        }
        if (perLobe)
            perLobe[li] = Is + Ie;
        sumSun += Is;
        sumEarth += Ie;
        sum += Is + Ie;
    }
    if (sunPart)
        *sunPart = sumSun;
    if (earthPart)
        *earthPart = sumEarth;
    return sum;
}

glm::dvec3 satLobeMapDir(double u, double v)
{
    const double lon = (u - 0.5) * 2.0 * kPiD, lat = (0.5 - v) * kPiD;
    const double cl = std::cos(lat);
    return glm::dvec3(cl * std::cos(lon), cl * std::sin(lon), -std::sin(lat));
}

glm::dvec2 satLobeMapUV(const glm::dvec3 &d)
{
    const glm::dvec3 n = glm::normalize(d);
    const double lat = std::asin(std::clamp(-n.z, -1.0, 1.0)), lon = std::atan2(n.y, n.x);
    return glm::dvec2(lon / (2.0 * kPiD) + 0.5, 0.5 - lat / kPiD);
}

double satLobeMapMag1000(double intensity)
{
    return satMagnitudeFromIntensity(intensity, 1.0e6);
}

bool satLobeMapGroundDark(const SatLobeMapScene &s, const glm::dvec3 &dBody, double sunElDeg)
{
    const double R = satphot::kEarthRadiusM;
    const glm::dvec3 d = glm::normalize(s.R0 * dBody), S = s.satEci;
    const double b = glm::dot(S, d), c = glm::dot(S, S) - R * R, disc = b * b - c;
    if (disc < 0.0 || -b - std::sqrt(disc) <= 0.0)
        return false;
    const glm::dvec3 G = glm::normalize(S + (-b - std::sqrt(disc)) * d);
    return glm::dot(G, s.sunEci) < std::sin(glm::radians(sunElDeg));
}

namespace
{
template <class F> void parallelRows(int nRows, int threads, F &&fn)
{
    if (threads <= 0)
    {
        const unsigned hw = std::thread::hardware_concurrency();
        threads = (int)std::max(1u, std::min(8u, hw > 2 ? hw - 2 : 1u));
    }
    threads = std::max(1, std::min(threads, nRows));
    if (threads == 1)
    {
        fn(0, nRows);
        return;
    }
    std::vector<std::thread> pool;
    const int per = (nRows + threads - 1) / threads;
    for (int k = 0; k < threads; ++k)
    {
        const int r0 = k * per, r1 = std::min(nRows, r0 + per);
        if (r0 < r1)
            pool.emplace_back([&fn, r0, r1] { fn(r0, r1); });
    }
    for (std::thread &t : pool)
        t.join();
}
} // namespace

void satLobeMapCompute(const SatLobeMapScene &s, int nLat, int nLon, SatLobeMapGrid &out, int threads)
{
    const auto t0 = std::chrono::steady_clock::now();
    out.nLat = nLat;
    out.nLon = nLon;
    out.nLobes = s.nLobes;
    out.occStepDeg = 0;
    const size_t cells = (size_t)nLat * (size_t)nLon;
    out.I.assign(cells * (size_t)std::max(1, s.nLobes), 0.0f);
    out.total.assign(cells, 0.0f);
    out.totalNoOcc.clear();
    out.top.assign(cells, (int16_t)-1);
    if (!s.ok || s.nLobes <= 0 || nLat <= 0 || nLon <= 0)
        return;
    const int nL = s.nLobes;

    // ── Part occlusion: visibility on a coarse grid, both rays (Sun) and the observer ray (earthshine) ──
    const bool occOn = s.useOcc && s.occ && !s.occ->lobes.empty();
    int nLatC = 0, nLonC = 0;
    std::vector<float> visB, visO; // [lobe * coarse cells + cell]
    if (occOn)
    {
        const SatOcclusionPosed posed = satPoseOcclusion(*s.occ, s.lobes, s.poses, s.sunEci);
        // Ray tests per direction (about half the lobes face it): the grid is as fine as ~2.5e8 tests allow.
        double perDir = 0.0;
        for (int li = 0; li < nL && li < (int)posed.count.size(); ++li)
            perDir += 0.5 * posed.count[(size_t)li] * std::popcount(posed.mask[(size_t)li]);
        const double allowed = 2.5e8 / std::max(1.0, perDir);
        static const int kSteps[] = {1, 2, 3, 4, 5, 6, 9, 10, 12, 15, 18, 20, 30};
        int step = 30;
        for (int k : kSteps)
            if ((double)(nLat / k) * (double)(nLon / k) <= allowed)
            {
                step = k;
                break;
            }
        nLatC = std::max(1, nLat / step);
        nLonC = std::max(1, nLon / step);
        out.occStepDeg = step;
        const size_t cc = (size_t)nLatC * nLonC;
        visB.assign(cc * (size_t)nL, 1.0f);
        visO.assign(cc * (size_t)nL, 1.0f);
        parallelRows(nLatC, threads, [&](int r0, int r1) {
            for (int r = r0; r < r1; ++r)
                for (int c = 0; c < nLonC; ++c)
                {
                    const glm::dvec3 o = satLobeMapDir((c + 0.5) / nLonC, (r + 0.5) / nLatC);
                    const glm::dvec3 ow = s.R0 * o;
                    const size_t cell = (size_t)r * nLonC + c;
                    for (int li = 0; li < nL && li < (int)s.occ->lobes.size(); ++li)
                    {
                        const GpuSatLobe &L = s.lobes[(size_t)li];
                        if (s.weight[(size_t)li] <= 0.0 || (glm::dot(s.nBody[(size_t)li], o) <= 0.0 && L.transmission <= 0.0f))
                            continue; // (no light toward o, so no visibility needed)
                        const glm::dvec2 v = satLobeVisibilityPosed(posed, *s.occ, li, ow);
                        visB[(size_t)li * cc + cell] = (float)v.x;
                        visO[(size_t)li * cc + cell] = (float)v.y;
                    }
                }
        });
        out.totalNoOcc.assign(cells, 0.0f);
    }
    const size_t ccTot = (size_t)nLatC * nLonC;
    auto visAt = [&](const std::vector<float> &v, int li, double x, double y) {
        // Bilinear on the coarse grid at fractional cell coordinates (x wraps in longitude).
        y = std::clamp(y, 0.0, (double)nLatC - 1.0);
        const int y0 = (int)std::floor(y), y1 = std::min(nLatC - 1, y0 + 1);
        const double fy = y - y0;
        const double xf = std::floor(x);
        const int x0 = ((int)xf % nLonC + nLonC) % nLonC, x1 = (x0 + 1) % nLonC;
        const double fx = x - xf;
        const float *b = &v[(size_t)li * ccTot];
        return (1.0 - fy) * ((1.0 - fx) * b[(size_t)y0 * nLonC + x0] + fx * b[(size_t)y0 * nLonC + x1]) +
               fy * ((1.0 - fx) * b[(size_t)y1 * nLonC + x0] + fx * b[(size_t)y1 * nLonC + x1]);
    };

    // ── The light, per 1-degree cell ──
    parallelRows(nLat, threads, [&](int r0, int r1) {
        std::vector<double> sun((size_t)nL), earth((size_t)nL);
        for (int r = r0; r < r1; ++r)
            for (int c = 0; c < nLon; ++c)
            {
                const glm::dvec3 o = satLobeMapDir((c + 0.5) / nLon, (r + 0.5) / nLat);
                lobeParts(s, o, sun.data(), earth.data());
                const size_t cell = (size_t)r * nLon + c;
                const double xc = (c + 0.5) / nLon * nLonC - 0.5, yc = (r + 0.5) / nLat * nLatC - 0.5;
                double tot = 0.0, totNo = 0.0, best = 0.0;
                int bi = -1;
                for (int li = 0; li < nL; ++li)
                {
                    double Is = sun[(size_t)li], Ie = earth[(size_t)li];
                    totNo += Is + Ie;
                    if (occOn && li < (int)s.occ->lobes.size() && (Is > 0.0 || Ie > 0.0))
                    {
                        Is *= visAt(visB, li, xc, yc);
                        Ie *= visAt(visO, li, xc, yc);
                    }
                    const double I = Is + Ie;
                    out.I[(size_t)li * cells + cell] = (float)I;
                    tot += I;
                    if (I > best)
                    {
                        best = I;
                        bi = li;
                    }
                }
                out.total[cell] = (float)tot;
                if (occOn)
                    out.totalNoOcc[cell] = (float)totNo;
                out.top[cell] = (int16_t)bi;
            }
    });
    out.computeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

SatLobeInfo satLobeInfo(const SatModel &m, int budget, size_t nLobes)
{
    SatLobeInfo info;
    const std::vector<SatTri> tris = tessellateSatModel(m);
    SatLobeBakeStats stats;
    std::vector<std::vector<int>> lobeTris;
    const std::vector<GpuSatLobe> lobes = bakeSatLobes(m, tris, budget, stats, &lobeTris);
    if (lobes.size() != nLobes || lobeTris.size() != nLobes)
        return info;
    info.labels.resize(nLobes);
    // Per (component, lobe): the area-weighted rest-pose normal of the lobe's triangles on that component.
    const size_t nComp = m.components.size();
    std::vector<std::vector<std::pair<int, glm::dvec3>>> perComp(nComp);
    for (size_t li = 0; li < nLobes; ++li)
    {
        std::vector<double> matArea(m.materials.size(), 0.0), compArea(nComp, 0.0);
        std::vector<glm::dvec3> compN(nComp, glm::dvec3(0.0));
        for (int ti : lobeTris[li])
        {
            if (ti < 0 || ti >= (int)tris.size())
                continue;
            const SatTri &tr = tris[(size_t)ti];
            if (tr.material >= 0 && tr.material < (int)matArea.size())
                matArea[(size_t)tr.material] += tr.area;
            if (tr.component >= 0 && tr.component < (int)nComp)
            {
                compArea[(size_t)tr.component] += tr.area;
                compN[(size_t)tr.component] += tr.area * tr.n;
            }
        }
        std::string lab = "?";
        if (!matArea.empty())
            lab = m.materials[(size_t)(std::max_element(matArea.begin(), matArea.end()) - matArea.begin())].name;
        std::vector<int> comps;
        for (size_t ci = 0; ci < nComp; ++ci)
            if (compArea[ci] > 0.0)
            {
                comps.push_back((int)ci);
                const double l = glm::length(compN[ci]);
                // A hazy material's second lobe has the same triangles: the core (the first) keeps the colour.
                const bool haze = li > 0 && lobeTris[li] == lobeTris[li - 1];
                if (l > 0.0 && !haze)
                    perComp[ci].push_back({(int)li, compN[ci] / l});
            }
        std::sort(comps.begin(), comps.end(), [&](int a, int b) { return compArea[(size_t)a] > compArea[(size_t)b]; });
        for (size_t k = 0; k < comps.size() && k < 2; ++k)
            lab += (k == 0 ? ": " : ", ") + m.components[(size_t)comps[k]].name;
        if (comps.size() > 2)
            lab += " +" + std::to_string(comps.size() - 2);
        if (li > 0 && lobeTris[li] == lobeTris[li - 1])
            lab += " (haze)";
        info.labels[li] = lab;
    }
    // The colour-by-lobe table: a header per component, then the entries.
    info.components = (int)nComp;
    info.tint.assign(nComp, glm::vec4(0.0f));
    for (size_t ci = 0; ci < nComp; ++ci)
    {
        info.tint[ci] = glm::vec4((float)info.tint.size(), (float)perComp[ci].size(), 0.0f, 0.0f);
        for (const auto &e : perComp[ci])
            info.tint.push_back(glm::vec4(glm::vec3(e.second), (float)e.first));
    }
    return info;
}
