// SatLobeMap.cpp — see SatLobeMap.h.
#include "SatLobeMap.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

namespace
{
constexpr double kPiD = 3.14159265358979323846;
}

SatLobeMapScene satLobeMapScene(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in)
{
    SatLobeMapScene s;
    if (lobes.empty() || groups.empty())
        return s;
    const SatPhotGeometry g = satPhotGeometry(groups, orbit, tJ2000, in);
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
    s.sunBody = glm::normalize(Rt * g.sun);
    s.nadirBody = glm::normalize(Rt * g.r.orbit.nadir);
    s.obsBody = glm::normalize(Rt * g.o);
    const double vl = glm::length(g.r.orbit.velocity);
    s.velBody = vl > 0.0 ? Rt * (g.r.orbit.velocity / vl) : glm::dvec3(1.0, 0.0, 0.0);
    s.litFactor = g.r.litFactor;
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
    double sum = 0.0, sumSun = 0.0, sumEarth = 0.0;
    const bool earthOn = s.useEarth && s.earth.E > 0.0;
    const bool sunOn = s.useSun && s.litFactor > 0.0;
    for (int li = 0; li < s.nLobes; ++li)
    {
        const GpuSatLobe &L = s.lobes[li];
        const glm::dvec3 &n = s.nBody[li];
        const double w = s.weight[li];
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

std::vector<std::string> satLobeLabels(const SatModel &m, int budget, size_t nLobes)
{
    const std::vector<SatTri> tris = tessellateSatModel(m);
    SatLobeBakeStats stats;
    std::vector<std::vector<int>> lobeTris;
    const std::vector<GpuSatLobe> lobes = bakeSatLobes(m, tris, budget, stats, &lobeTris);
    if (lobes.size() != nLobes || lobeTris.size() != nLobes)
        return {};
    std::vector<std::string> out(nLobes);
    for (size_t li = 0; li < nLobes; ++li)
    {
        std::vector<double> matArea(m.materials.size(), 0.0), compArea(m.components.size(), 0.0);
        for (int ti : lobeTris[li])
        {
            if (ti < 0 || ti >= (int)tris.size())
                continue;
            const SatTri &tr = tris[(size_t)ti];
            if (tr.material >= 0 && tr.material < (int)matArea.size())
                matArea[(size_t)tr.material] += tr.area;
            if (tr.component >= 0 && tr.component < (int)compArea.size())
                compArea[(size_t)tr.component] += tr.area;
        }
        std::string lab = "?";
        if (!matArea.empty())
            lab = m.materials[(size_t)(std::max_element(matArea.begin(), matArea.end()) - matArea.begin())].name;
        std::vector<int> comps;
        for (size_t ci = 0; ci < compArea.size(); ++ci)
            if (compArea[ci] > 0.0)
                comps.push_back((int)ci);
        std::sort(comps.begin(), comps.end(), [&](int a, int b) { return compArea[(size_t)a] > compArea[(size_t)b]; });
        for (size_t k = 0; k < comps.size() && k < 2; ++k)
            lab += (k == 0 ? ": " : ", ") + m.components[(size_t)comps[k]].name;
        if (comps.size() > 2)
            lab += " +" + std::to_string(comps.size() - 2);
        if (li > 0 && lobeTris[li] == lobeTris[li - 1])
            lab += " (haze)";
        out[li] = lab;
    }
    return out;
}

void satLobeMapCompute(const SatLobeMapScene &s, int nLat, int nLon, SatLobeMapGrid &out, int threads)
{
    const auto t0 = std::chrono::steady_clock::now();
    out.nLat = nLat;
    out.nLon = nLon;
    out.nLobes = s.nLobes;
    const size_t cells = (size_t)nLat * (size_t)nLon;
    out.I.assign(cells * (size_t)std::max(1, s.nLobes), 0.0f);
    out.total.assign(cells, 0.0f);
    out.top.assign(cells, (int16_t)-1);
    if (!s.ok || s.nLobes <= 0 || nLat <= 0 || nLon <= 0)
        return;
    if (threads <= 0)
        threads = (int)std::max(1u, std::min(8u, std::thread::hardware_concurrency() > 2 ? std::thread::hardware_concurrency() - 2 : 1u));
    threads = std::min(threads, nLat);
    auto rows = [&](int r0, int r1) {
        std::vector<double> per((size_t)s.nLobes);
        for (int r = r0; r < r1; ++r)
            for (int c = 0; c < nLon; ++c)
            {
                const glm::dvec3 o = satLobeMapDir((c + 0.5) / nLon, (r + 0.5) / nLat);
                const double tot = satLobeMapEval(s, o, per.data());
                const size_t cell = (size_t)r * nLon + c;
                out.total[cell] = (float)tot;
                double best = 0.0;
                int bi = -1;
                for (int li = 0; li < s.nLobes; ++li)
                {
                    out.I[(size_t)li * cells + cell] = (float)per[li];
                    if (per[li] > best)
                    {
                        best = per[li];
                        bi = li;
                    }
                }
                out.top[cell] = (int16_t)bi;
            }
    };
    if (threads <= 1)
        rows(0, nLat);
    else
    {
        std::vector<std::thread> pool;
        const int per = (nLat + threads - 1) / threads;
        for (int k = 0; k < threads; ++k)
        {
            const int r0 = k * per, r1 = std::min(nLat, r0 + per);
            if (r0 < r1)
                pool.emplace_back(rows, r0, r1);
        }
        for (std::thread &t : pool)
            t.join();
    }
    out.computeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
