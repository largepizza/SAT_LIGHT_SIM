// The storms' cells round a place at a time, as the app's updateStorms lists them (both storm models), without the app: for cover.py.
//   cells <repo root> <day> <second> <lat> <lon> <radius km> <cloud drift phase then> [frequency life complexes] > cells.json
// Compile with src/simulations/Weather.cpp, StormClimatology.cpp, SatPhotometry.cpp and SatModel.cpp. Checked against `state` weather.volumes.near.
#include "BcTexFormat.h"
#include "SatPhotometry.h"
#include "StormClimatology.h"
#include "Weather.h"
#include <nlohmann/json.hpp>

#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using nlohmann::json;
constexpr double kPi = 3.14159265358979323846, kRe = 6371000.0;

// SatelliteSim::stormCellRain: its place and radius (recorded m), how hard.
static std::array<float, 4> rainOf(const json &fr, const wx::Tower &T)
{
    size_t k = 0;
    while (k + 2 < fr.size() && fr[k + 1]["t"].get<float>() <= T.recT) ++k;
    const json &A = fr[k], &B = fr[k + 1];
    const float s = std::clamp((T.recT - A["t"].get<float>()) / std::max(B["t"].get<float>() - A["t"].get<float>(), 1.0f), 0.0f, 1.0f);
    const bool hA = A.contains("rain") && A["rain"].is_array(), hB = B.contains("rain") && B["rain"].is_array();
    if (hA || hB)
    {
        const json &Q = (hA ? A : B)["rain"], &W = (hB ? B : A)["rain"];
        float r[4];
        for (int q = 0; q < 4; ++q) r[q] = Q[q].get<float>() + (W[q].get<float>() - Q[q].get<float>()) * s;
        return {r[0], r[1], std::max(r[2], 800.0f), std::clamp(r[3] * (!hA ? s : !hB ? 1.0f - s : 1.0f) / 1.5e-3f, 0.0f, 1.0f) * T.share};
    }
    const auto low = [&](int q) { return A["low"][q].get<float>() + (B["low"][q].get<float>() - A["low"][q].get<float>()) * s; };
    const float v = A["vig"].get<float>() + (B["vig"].get<float>() - A["vig"].get<float>()) * s;
    return {low(0), low(1), std::max(0.8f * std::max(low(2), 1200.0f), 800.0f), glm::smoothstep(0.35f, 0.8f, v) * T.share};
}

// SatelliteSim::stormCellState: how much of its strength a cell has at its moment.
static float vigOf(const json &fr, const wx::Tower &T)
{
    size_t k = 0;
    while (k + 2 < fr.size() && fr[k + 1]["t"].get<float>() <= T.recT) ++k;
    const float a = fr[k]["t"], b = fr[k + 1]["t"], v = fr[k]["vig"], w = fr[k + 1]["vig"];
    return v + (w - v) * std::clamp((T.recT - a) / std::max(b - a, 1.0f), 0.0f, 1.0f);
}
static float actOf(float s) { return glm::smoothstep(0.35f, 0.75f, s); }

int main(int argc, char **argv)
{
    if (argc < 8) return std::fprintf(stderr, "cells <repo root> <day> <second> <lat> <lon> <radius km> <cloud drift phase then> [frequency life complexes]\n"), 1;
    const std::string root = std::string(argv[1]) + "/assets/";
    const double t = std::atof(argv[2]) * 86400.0 + std::atof(argv[3]), lat = std::atof(argv[4]) * kPi / 180, lon = std::atof(argv[5]) * kPi / 180, rad = std::atof(argv[6]) * 1000;
    const float freq = argc > 8 ? (float)std::atof(argv[8]) : 0.2f, lifeK = argc > 9 ? (float)std::atof(argv[9]) : 5.0f, lines = argc > 10 ? (float)std::atof(argv[10]) : 0.9049773812294006f;
    const float cov = 0.7511312365531921f, clear = 0.0f, full = 0.5398190021514893f;   // (the user's cover settings)
    // The cloud map's small copy and the sea mask.
    std::vector<unsigned char> cl, el, q;
    int cw = 0, ch = 0, ew = 0, eh = 0;
    if (FILE *f = std::fopen((root + "textures/8k_earth_clouds.bc4").c_str(), "rb"))
    {
        slbc::Header h{};
        if (std::fread(&h, sizeof h, 1, f) != 1) return 2;
        cw = (int)h.cpuPreviewW; ch = (int)h.cpuPreviewH;
        cl.resize((size_t)cw * ch);
        if (std::fread(cl.data(), 1, cl.size(), f) != cl.size()) return 2;
        std::fclose(f);
    }
    for (const char *n : {"textures/earth_elevation_0.r8", "textures/earth_elevation_1.r8"})
        if (FILE *f = std::fopen((root + n).c_str(), "rb"))
        {
            uint32_t h[4];   // "SLR8", width, height, first row
            if (std::fread(h, 4, 4, f) != 4) return 2;
            std::fseek(f, 0, SEEK_END);
            const size_t bytes = (size_t)std::ftell(f) - 16;
            std::fseek(f, 16, SEEK_SET);
            ew = (int)h[1]; eh = (int)h[2];
            q.resize(bytes);
            if (std::fread(q.data(), 1, bytes, f) != bytes) return 2;
            el.insert(el.end(), q.begin(), q.end());
            std::fclose(f);
        }
    if (cl.empty() || el.size() < (size_t)ew * eh) return std::fprintf(stderr, "map %d x %d, elevation %d x %d in %zu bytes\n", cw, ch, ew, eh, el.size()), 2;
    // The recordings.
    std::vector<wx::Recording> kinds;
    std::vector<json> frames;
    if (FILE *f = std::fopen((root + "storms/storms.slib").c_str(), "rb"))
    {
        uint32_t h[3];
        if (std::fread(h, 4, 3, f) != 3) return 2;
        std::string s(h[2], ' ');
        if (std::fread(s.data(), 1, s.size(), f) != s.size()) return 2;
        std::fclose(f);
        const json lib = json::parse(s);
        for (const json &r : lib["storms"])
        {
            if (r["frames"].size() < 2) continue;
            const std::string c = r["cls"];
            wx::Recording K;
            K.cls = c == "congestus" ? wx::RecClass::Congestus : c == "multicell" ? wx::RecClass::Multicell : c == "supercell" ? wx::RecClass::Supercell : c == "cap" ? wx::RecClass::Cap : wx::RecClass::Ordinary;
            K.life = r["life"];
            float top = 0;
            for (const json &g : r["frames"]) top = std::max(top, g["top"].get<float>());
            for (const json &g : r["frames"]) if (g["top"].get<float>() >= 0.93f * top) { K.grown = g["t"]; break; }
            kinds.push_back(K);
            frames.push_back(r["frames"]);
        }
    }
    wx::Env env;
    env.moisture = [&](const glm::dvec3 &d) -> float {
        const int cx = (int)std::floor((std::atan2(d.y, d.x) + kPi) / (2 * kPi) * cw), cy = (int)std::floor((0.5 * kPi - std::asin(std::clamp(d.z, -1.0, 1.0))) / kPi * ch);
        float a = 0;
        for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i)
            a += std::clamp((cl[(size_t)std::clamp(cy + j, 0, ch - 1) * cw + ((cx + i) % cw + cw) % cw] / 255.0f * cov - clear) / (full - clear), 0.0f, 1.0f);
        return a / 9.0f;
    };
    const double rate = (double)6.5e-06f, epoch = 1150891200.0, off = std::fmod(std::atof(argv[7]) - rate * (t - epoch), 2 * kPi);   // (as `report load` sets it)
    const auto phase = [&](double tt) { return rate * (tt - epoch) + off; };
    env.mapToEarth = [&](const glm::dvec3 &d, double tt) { const double c = std::cos(phase(tt)), s = std::sin(phase(tt)); return glm::dvec3(d.x * c + d.y * s, -d.x * s + d.y * c, d.z); };
    const auto sea = [&](double la, double lo) {
        const int x = ((int)std::floor((lo + kPi) / (2 * kPi) * ew) % ew + ew) % ew, y = std::clamp((int)((0.5 * kPi - la) / kPi * eh), 0, eh - 1);
        return el[(size_t)y * ew + x] <= 15;
    };
    env.landAt = [&](double la, double lo) -> float {
        int hits = sea(la, lo);
        const double d = 30000.0 / kRe, cL = std::max(0.05, std::cos(la));
        for (int k = 0; k < 8; ++k) { const double b = (k + 0.5) * (kPi / 4.0); hits += sea(la + d * std::cos(b), lo + d * std::sin(b) / cL); }
        return 1.0f - (float)hits / 9.0f;
    };
    env.land = [&](const glm::dvec3 &e) { return env.landAt(std::asin(std::clamp(e.z, -1.0, 1.0)), std::atan2(e.y, e.x)); };
    env.sunEarth = [](double tt) { const glm::dvec3 s = sunDirEciAt(tt); const double g = earthRotationAngle(tt); return glm::normalize(glm::dvec3(s.x * std::cos(g) + s.y * std::sin(g), -s.x * std::sin(g) + s.y * std::cos(g), s.z)); };
    wx::StormClimatology clim;
    if (!clim.load((root + "textures/storm_climatology.bin").c_str())) std::fprintf(stderr, "no climatology table\n");
    const double ph = phase(t), le = lon + ph;
    wx::CellRules cr;
    cr.recs = kinds; cr.cellR = 6000; cr.pace = std::clamp(std::pow(lifeK, 0.3f), 0.7f, 1.6f); cr.nearM = cr.farM = 1e9;
    cr.eye = {std::cos(lat) * std::cos(le), std::cos(lat) * std::sin(le), std::sin(lat)};
    wx::Settings s;
    s.frequency = freq; s.towerRadiusM = 6000; s.lifeScale = lifeK; s.anvilFormS = 240 * 60.0f; s.anvilLingerS = 240 * 60.0f; s.singleAnvils = 2; s.lineGapBins = 2; s.towerRiseS = 120 * 60.0f; s.lineFrequency = lines;
    for (const wx::Recording &r : kinds) s.cellLifeS = std::max(s.cellLifeS, 1.12f * cr.pace * r.life);
    wx::Catalog cat;
    cat.setBuildThreads(4);
    cat.configure(env, s, &clim, 1);
    std::vector<const wx::Storm *> st;
    std::vector<wx::Tower> tw;
    cat.stormsAt(t, st);
    cat.cellsAt(t, st, cr, tw);
    // How often a cell flashes, x its kind's rate (updateStorms: the cells of a storm share what its towers would make).
    std::map<uint64_t, glm::vec2> fl;
    for (const wx::Tower &T : tw)
        if (T.role >= 1.0f) fl[T.stormId].y += actOf(T.strength * vigOf(frames[T.rec], T) * T.share);
    for (const wx::Storm *S : st)
        for (int k = 0; k < (int)S->towerCount; ++k)
        {
            float a = 0, age = 0, life = 0, shift = 0;
            uint32_t sd = 0;
            if (S->towers[k].role >= 1.0f && fl.count(S->id) && wx::Catalog::towerCycleAt(S->towers[k], t - S->t0, a, age, life, sd, shift)) fl[S->id].x += actOf(a);
        }
    json out = {{"eye", {cr.eye.x, cr.eye.y, cr.eye.z}}, {"day", std::atoi(argv[2])}, {"sec", std::atof(argv[3])}, {"storms", st.size()}, {"cells", json::array()}};
    for (const wx::Tower &T : tw)
        if (std::acos(std::clamp(glm::dot(T.dir, cr.eye), -1.0, 1.0)) * kRe < rad)
        {
            const std::array<float, 4> r = rainOf(frames[T.rec], T);
            out["cells"].push_back({{"rain", r}, {"vig", vigOf(frames[T.rec], T)}, {"flash", std::clamp(fl[T.stormId].x / std::max(fl[T.stormId].y, 0.05f), 0.0f, 4.0f)}, {"dir", {T.dir.x, T.dir.y, T.dir.z}}, {"shear", {T.shear.x, T.shear.y, T.shear.z}}, {"peak", T.strength}, {"role", T.role}, {"size", T.size}, {"rec", T.rec}, {"t", T.recT},
                                    {"across", T.across}, {"up", T.up}, {"mirror", T.mirror}, {"share", T.share}, {"grown", kinds[T.rec].grown}, {"life", kinds[T.rec].life}, {"storm", std::to_string(T.stormId)}, {"kind", (int)T.kind}});
        }
    std::printf("%s\n", out.dump().c_str());
}
