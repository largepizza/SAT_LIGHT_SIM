// The real streets round the observer (docs/subsystems/terrain.md "Real streets"; shaders/include/ground_streets.glsl):
// OpenStreetMap's, as vector tiles (OpenFreeMap, OpenMapTiles schema). At night they are where a city's light is, in place of
// the night map's 5-km texels; by day the asphalt over the 10-m pictures. This file owns the tiles' windows, their drawing on
// the decoder's thread (tsDecodeLoop), the light's calibration to the night map, and the textures.
//
// stLightImg: kStLayers zoom levels (14, 12, 10, 8: SatelliteSimGroundImagery.cpp's windows of every other zoom, one layer each,
// a tile at its number mod kGiTiles), 100 x the metres of lit street per m^2 of ground (a street weighted by its class; from
// zoom 10 on, where the small streets are left out of the tiles, the built-up areas stand for them).
// stGainImg: the same windows at 16 px a tile: x = the light a unit of that stands for here (stSolveGain), y = the mean light.
// stNearImg: 4 x 4 tiles of zoom 14 at 512 px (~4 m), RGBA8: xy = the offset to the nearest street lamp in 1/16 texel + 128
// (0: none near), z = the distance to the edge of the asphalt, 4 a metre + 128, w = the lamps' light x 100.
#include "SatelliteSim.h"
#include "Log.h"
#include "../FrameProfile.h"

#include "stb_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <mutex>
#include <cstring>
#include <glm/gtc/packing.hpp>
#include <string_view>

#if SAT_TERRAIN_STREAM

extern "C" void web_tile_request(int kind, int id, int z, int x, int y);

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kTile = 256, kMips = 5, kNear = 512;      // a tile's texels in the light and in the near texture
constexpr int kCell = 16, kGrid = 128;                  // the gain's: per tile, per window
constexpr int kInFlight = 8, kUploadsPerFrame = 4;
constexpr int kStIdBase = 3 << 29, kStSerials = 1 << 18;
constexpr double kEarthRound = 40030174.0;              // 2 pi R_EARTH
constexpr float kLampStepM = 35.0f;                     // ground_streets.glsl kStLampM
constexpr float kPoolM = 9.0f, kPoolMax = 4.0f;         // a lamp's pool (sigma, ground_streets.glsl kStPoolM), and the most a texel holds
int wrap(int a, int n) { return ((a % n) + n) % n; }
uint32_t hash2(int a, int b)
{
    uint32_t h = (uint32_t)a * 0x9E3779B1u ^ (uint32_t)b * 0x85EBCA77u;
    h = (h ^ h >> 15) * 0x2C1B3C6Du;
    return h ^ h >> 13;
}

// ── A vector tile (Mapbox Vector Tile 2.1: protobuf) ──
struct Pb
{
    const uint8_t *p, *e;
    bool bad = false;
    uint64_t num()
    {
        uint64_t v = 0;
        for (int s = 0; s < 64; s += 7)
        {
            if (p >= e) return bad = true, 0;
            const uint8_t c = *p++;
            v |= (uint64_t)(c & 127) << s;
            if (c < 128) return v;
        }
        return bad = true, 0;
    }
    // The next field: its number, and its bytes (length-delimited) or its value.
    bool next(int &field, Pb &sub, uint64_t &val)
    {
        if (bad || p >= e) return false;
        const uint64_t k = num();
        field = (int)(k >> 3);
        val = 0;
        size_t n = 0;
        switch (k & 7)
        {
        case 0: val = num(); return !bad;
        case 1: n = 8; break;
        case 2: n = (size_t)num(); break;
        case 5: n = 4; break;
        default: bad = true;
        }
        if (bad || n > (size_t)(e - p)) return bad = true, false;
        sub = {p, p + n};
        p += n;
        return true;
    }
    std::string_view text() const { return {(const char *)p, (size_t)(e - p)}; }
};
struct Pt { float x, y; };
// Light a metre (a side street under its lamps ~0.6), half its width, whether it is one a town has (Draw::lit).
struct RoadClass { std::string_view name; float light, halfM; bool town, fast = false; };
constexpr RoadClass kRoads[] = {{"motorway", 1.2f, 6.0f, false, true}, {"trunk", 1.2f, 5.5f, false, true}, {"primary", 1.5f, 6.0f, false},
                                {"secondary", 1.3f, 5.5f, false}, {"tertiary", 1.0f, 4.5f, false}, {"minor", 0.6f, 3.6f, true},
                                {"service", 0.25f, 2.4f, true}, {"busway", 0.5f, 3.5f, true}, {"pedestrian", 0.5f, 0.0f, true}};
struct AreaClass { std::string_view name; float light; };           // 100 x lit street metres a m^2, as zoom 12 has them there
constexpr AreaClass kAreas[] = {{"residential", 1.0f}, {"neighbourhood", 0.9f}, {"quarter", 0.9f}, {"suburb", 0.6f}, {"retail", 1.5f},
                                {"commercial", 1.4f}, {"industrial", 0.7f}, {"university", 0.7f}, {"hospital", 1.0f}, {"stadium", 1.0f}};

// The geometry's paths, in units of the tile (0 .. 1).
template <class F> void paths(Pb g, float scale, F &&path)
{
    static thread_local std::vector<Pt> pts;
    pts.clear();
    int x = 0, y = 0;
    auto step = [&] {
        const uint32_t a = (uint32_t)g.num(), b = (uint32_t)g.num();
        x += (int)(a >> 1) ^ -(int)(a & 1);
        y += (int)(b >> 1) ^ -(int)(b & 1);
        pts.push_back({(float)x * scale, (float)y * scale});
    };
    while (g.p < g.e && !g.bad)
    {
        const uint32_t c = (uint32_t)g.num();
        const int op = c & 7;
        uint32_t n = c >> 3;
        if (op == 7) { if (!pts.empty()) pts.push_back(pts.front()); continue; }
        if (op != 1 && op != 2) break;
        for (; n && !g.bad; --n)
        {
            if (op == 1) { if (pts.size() > 1) path(pts); pts.clear(); }
            step();
        }
    }
    if (pts.size() > 1 && !g.bad) path(pts);
}

struct Draw
{
    bool runs = false;                      // the roads for the cars (SatelliteSim::roadCars)
    bool left = false;                      // they drive on the left: a one-way road's lamps stand there
    bool rows = false;                      // the lamps in rows (SatelliteSim::cityRoadLamps)
    int z = 0, x = 0, y = 0;
    float mpp = 1.0f, lpp = 1.0f;           // metres a texel of what is drawn, and of the light
    std::vector<float> light;               // kTile^2: 100 x lit metres a m^2
    std::vector<float> area, cover;
    std::vector<float> town, lit;           // the part of it that says "a town"; the share of the lamps that stand (kLit^2)
    std::vector<float> edge, lampD, pool;   // kNear^2
    std::vector<uint8_t> near;
    // The near tile's roads. (rows, runs)
    struct Road { std::vector<Pt> p; int c, way, ramp; bool under; };     // (under: a tunnel, for the cars' runs only)
    std::vector<Road> roads;
    std::vector<uint8_t> amber;             // kBlk^2: a block with sodium lamps

    void street(const std::vector<Pt> &p, float w, std::vector<float> &light)
    {
        const float N = (float)kTile;
        for (size_t i = 0; i + 1 < p.size(); ++i)
        {
            const float ax = p[i].x * N, ay = p[i].y * N, dx = p[i + 1].x * N - ax, dy = p[i + 1].y * N - ay;
            const float len = std::sqrt(dx * dx + dy * dy);
            const int n = std::max((int)(len * 2.0f), 1);
            const float v = 100.0f * w * len / ((float)n * lpp);
            for (int s = 0; s < n; ++s)     // (a tent two texels wide: a line without steps)
            {
                const float t = ((float)s + 0.5f) / (float)n, X = ax + dx * t - 0.5f, Y = ay + dy * t - 0.5f;
                const int x0 = (int)std::floor(X), y0 = (int)std::floor(Y);
                const float fx = X - (float)x0, fy = Y - (float)y0;
                for (int k = 0; k < 4; ++k)
                {
                    const int px = x0 + (k & 1), py = y0 + (k >> 1);
                    if ((unsigned)px < (unsigned)kTile && (unsigned)py < (unsigned)kTile)
                        light[(size_t)py * kTile + px] += v * ((k & 1) ? fx : 1.0f - fx) * ((k >> 1) ? fy : 1.0f - fy);
                }
            }
        }
    }
    void lamp(float X, float Y, float w)
    {
        X = std::round(X * 16.0f) / 16.0f, Y = std::round(Y * 16.0f) / 16.0f;     // (every texel near it finds the same place)
        const int R = 7, Rp = (int)std::ceil(3.0f * kPoolM / mpp);
        const float g = -0.5f * mpp * mpp / (kPoolM * kPoolM);
        for (int py = std::max((int)std::floor(Y) - Rp, 0); py <= std::min((int)std::floor(Y) + Rp, kNear - 1); ++py)
            for (int px = std::max((int)std::floor(X) - Rp, 0); px <= std::min((int)std::floor(X) + Rp, kNear - 1); ++px)
            {
                const float ox = X - ((float)px + 0.5f), oy = Y - ((float)py + 0.5f);
                pool[(size_t)py * kNear + px] += w * std::max(std::exp(g * (ox * ox + oy * oy)) - 0.011f, 0.0f);
            }
        for (int py = std::max((int)std::floor(Y) - R, 0); py <= std::min((int)std::floor(Y) + R, kNear - 1); ++py)
            for (int px = std::max((int)std::floor(X) - R, 0); px <= std::min((int)std::floor(X) + R, kNear - 1); ++px)
            {
                const float ox = X - ((float)px + 0.5f), oy = Y - ((float)py + 0.5f), d = ox * ox + oy * oy;
                const size_t i = (size_t)py * kNear + px;
                if (d >= lampD[i]) continue;
                const int qx = (int)std::lround(ox * 16.0f) + 128, qy = (int)std::lround(oy * 16.0f) + 128;
                if (qx < 1 || qx > 255 || qy < 1 || qy > 255) continue;
                lampD[i] = d;
                near[4 * i] = (uint8_t)qx, near[4 * i + 1] = (uint8_t)qy;
            }
    }
    // way: 1 = one way, along the line, -1 = against it, 0 = both
    void asphalt(const std::vector<Pt> &p, const RoadClass &c, int way)
    {
        const float N = (float)kNear;
        const float reach = c.halfM > 0.0f ? (c.halfM + 16.0f) / mpp + 1.0f : 0.0f;
        const float step = std::round(kLampStepM / mpp * 2.0f) * 0.5f;            // (texels; the same in the neighbouring tiles)
        for (size_t i = 0; i + 1 < p.size(); ++i)
        {
            const float ax = p[i].x * N, ay = p[i].y * N, bx = p[i + 1].x * N, by = p[i + 1].y * N, dx = bx - ax, dy = by - ay;
            const float l2 = std::max(dx * dx + dy * dy, 1e-6f), len = std::sqrt(l2);
            if (reach > 0.0f)
                for (int py = std::max((int)(std::min(ay, by) - reach), 0); py <= std::min((int)(std::max(ay, by) + reach), kNear - 1); ++py)
                    for (int px = std::max((int)(std::min(ax, bx) - reach), 0); px <= std::min((int)(std::max(ax, bx) + reach), kNear - 1); ++px)
                    {
                        const float rx = (float)px + 0.5f - ax, ry = (float)py + 0.5f - ay;
                        const float t = std::clamp((rx * dx + ry * dy) / l2, 0.0f, 1.0f), ex = rx - t * dx, ey = ry - t * dy;
                        float &e = edge[(size_t)py * kNear + px];
                        e = std::min(e, std::sqrt(ex * ex + ey * ey) * mpp - c.halfM);
                    }
            // The lamps where the street crosses the lines u = k step of the world's grid, u its steeper axis: the same places
            // whichever tile draws them and wherever that tile cuts the street.
            const bool ax0 = std::abs(dx) >= std::abs(dy);
            const float u0 = ax0 ? ax : ay, du = ax0 ? dx : dy, lo = std::min(u0, u0 + du), hi = std::max(u0, u0 + du);
            const double org = (double)(ax0 ? x : y) * kNear;
            const float sg = du < 0.0f ? -1.0f : 1.0f, nx = -dy * sg / len, ny = dx * sg / len;   // (to its right, going east / south)
            for (double k = std::ceil((org + lo) / step); k * step < org + hi; k += 1.0)
            {
                const float t = du != 0.0f ? (float)((k * step - org) - u0) / du : 0.0f;
                const float X = ax + dx * t, Y = ay + dy * t;
                const int kk = (int)((int64_t)k & 0xffffff);
                const int cross = (int)std::floor((((ax0 ? y : x) * (double)kNear) + (ax0 ? Y : X)) * mpp / 24.0);
                const uint32_t h = hash2(kk * 2 + (ax0 ? 1 : 0), cross);
                const float side = ((kk ^ cross) & 1) ? 1.0f : -1.0f, off = side * (c.halfM + 0.8f) / mpp;
                const float al = ((float)(h & 255) / 255.0f - 0.5f) * 0.35f * step;       // (not in rows across parallel streets)
                const uint32_t own = h >> 8 & 255;
                if (rows)
                {
                    // In rows: evenly spaced, the sides in turn (one way: all at its outer edge), each nearly as bright as the next. A side
                    // street has every second one, weaker; a motorway's carriageway too, stronger. Parallel streets are out of step by a wave across them, slow enough that a slanting street keeps its spacing.
                    if (own < 8) continue;
                    const bool few = c.town || (way && c.fast);
                    if (few && (kk & 1)) continue;
                    const int n = few ? kk >> 1 : kk;
                    const float turn = (float)((ax0 ? y : x) & 255) * (float)kNear + (ax0 ? Y : X), wave = 0.3f * step * std::sin(turn * (6.2831853f / 128.0f));
                    const float o = (way ? (left ? -sg : sg) * (float)way : n & 1 ? 1.0f : -1.0f) * (c.halfM + 0.8f) / mpp, l = std::max(std::abs(du), 1e-3f);
                    lamp(X + nx * o + dx * wave / l, Y + ny * o + dy * wave / l,
                         c.light * len / l * step * mpp / kLampStepM * (c.town ? 1.5f : few ? 1.6f : 1.0f) * (0.85f + 0.3f * (float)own / 255.0f));
                    continue;
                }
                if (own < 26) continue;                                                   // (one in ten is dark, the others each their own)
                lamp(X + nx * off + dx / len * al, Y + ny * off + dy / len * al,
                     c.light * len / std::max(std::abs(du), 1e-3f) * step * mpp / kLampStepM * (0.55f + 1.13f * (float)own / 255.0f));
            }
        }
    }
    // One area of a built-up class: its share of every texel (the rings' winding; 4 rows a texel, exact along them).
    void fill(Pb geom, float scale, float v)
    {
        struct Edge { float x, y0, y1, dxdy; int dir; };
        static thread_local std::vector<Edge> es;
        es.clear();
        const float N = (float)kTile;
        float y0 = 1e9f, y1 = -1e9f, x0 = 1e9f, x1 = -1e9f;
        paths(geom, scale, [&](const std::vector<Pt> &p) {
            for (size_t i = 0; i < p.size(); ++i)
            {
                const Pt a = p[i], b = p[(i + 1) % p.size()];
                const float ax = a.x * N, ay = a.y * N, bx = b.x * N, by = b.y * N;
                x0 = std::min(x0, ax), x1 = std::max(x1, ax), y0 = std::min(y0, ay), y1 = std::max(y1, ay);
                if (ay == by) continue;
                const bool down = by > ay;
                es.push_back({down ? ax : bx, down ? ay : by, down ? by : ay, (bx - ax) / (by - ay), down ? 1 : -1});
            }
        });
        const int iy0 = std::clamp((int)std::floor(y0), 0, kTile), iy1 = std::clamp((int)std::ceil(y1), 0, kTile);
        const int ix0 = std::clamp((int)std::floor(x0), 0, kTile), ix1 = std::clamp((int)std::ceil(x1), 0, kTile);
        if (iy0 >= iy1 || ix0 >= ix1) return;
        static thread_local std::vector<std::pair<float, int>> xs;
        for (int y = iy0; y < iy1; ++y)
        {
            std::fill(cover.begin() + ix0, cover.begin() + ix1, 0.0f);
            for (int s = 0; s < 4; ++s)
            {
                const float Y = (float)y + ((float)s + 0.5f) * 0.25f;
                xs.clear();
                for (const Edge &e : es)
                    if (Y >= e.y0 && Y < e.y1) xs.push_back({e.x + (Y - e.y0) * e.dxdy, e.dir});
                std::sort(xs.begin(), xs.end());
                int w = 0;
                for (size_t i = 0; i + 1 < xs.size(); ++i)
                {
                    w += xs[i].second;
                    if (!w) continue;
                    const float a = std::clamp(xs[i].first, 0.0f, N), b = std::clamp(xs[i + 1].first, 0.0f, N);
                    for (int px = (int)a; px < kTile && (float)px < b; ++px)
                        cover[(size_t)px] += 0.25f * (std::min(b, (float)px + 1.0f) - std::max(a, (float)px));
                }
            }
            for (int px = ix0; px < ix1; ++px)
            {
                float &o = area[(size_t)y * kTile + px];
                o = std::max(o, v * std::min(cover[(size_t)px], 1.0f));
            }
        }
    }
    // Which blocks still have sodium lamps (2040: few). A block is what the main roads enclose, their own strip left out, so no road changes
    // colour on its way; one that reaches over the tile's edge would be seen by two tiles and has none.
    static constexpr int kBlk = 128;
    void solveAmber()
    {
        amber.assign((size_t)kBlk * kBlk, 0);
        static thread_local std::vector<uint8_t> wall;
        static thread_local std::vector<int> run;
        wall.assign((size_t)kBlk * kBlk, 0);
        const float r = std::max(20.0f / (mpp * (float)(kNear / kBlk)), 0.75f);
        for (const Road &q : roads)
        {
            if (kRoads[q.c].town || q.under) continue;
            for (size_t i = 0; i + 1 < q.p.size(); ++i)
            {
                const float ax = q.p[i].x * kBlk, ay = q.p[i].y * kBlk, dx = q.p[i + 1].x * kBlk - ax, dy = q.p[i + 1].y * kBlk - ay;
                const int n = std::max((int)(std::max(std::abs(dx), std::abs(dy)) * 2.0f), 1);
                for (int s = 0; s <= n; ++s)
                {
                    const float X = ax + dx * (float)s / (float)n, Y = ay + dy * (float)s / (float)n;
                    for (int y = std::max((int)std::floor(Y - r), 0); y <= std::min((int)std::floor(Y + r), kBlk - 1); ++y)
                        for (int x = std::max((int)std::floor(X - r), 0); x <= std::min((int)std::floor(X + r), kBlk - 1); ++x)
                            wall[(size_t)y * kBlk + x] = 1;
                }
            }
        }
        for (int i = 0; i < kBlk * kBlk; ++i)
        {
            if (wall[(size_t)i]) continue;
            run.clear(), run.push_back(i), wall[(size_t)i] = 1;
            bool edge = false;
            int64_t sx = 0, sy = 0;
            for (size_t k = 0; k < run.size(); ++k)
            {
                const int px = run[k] % kBlk, py = run[k] / kBlk;
                sx += px, sy += py;
                edge = edge || px == 0 || py == 0 || px == kBlk - 1 || py == kBlk - 1;
                const int at[4] = {px > 0 ? run[k] - 1 : -1, px < kBlk - 1 ? run[k] + 1 : -1, py > 0 ? run[k] - kBlk : -1, py < kBlk - 1 ? run[k] + kBlk : -1};
                for (int a : at)
                    if (a >= 0 && !wall[(size_t)a]) wall[(size_t)a] = 1, run.push_back(a);
            }
            const int64_t n = (int64_t)run.size();
            if (edge || (hash2(x * 2 + (int)(2 * sx / (n * kBlk)), y * 2 + (int)(2 * sy / (n * kBlk))) >> 16 & 255) > 100) continue;
            for (int a : run) amber[(size_t)a] = 1;
        }
    }
    // Which roads have lamps: those among side streets and built-up land. A highway between towns has none (the map does not
    // tag it, and lit ones drew strings of beads across the deserts, seen from orbit).
    static constexpr int kLit = 32;
    void solveLit(float reachM, const std::function<float(float, float)> &also)
    {
        const int q = kTile / kLit;
        float in[kLit][kLit], mid[kLit][kLit];
        for (int y = 0; y < kLit; ++y)
            for (int x = 0; x < kLit; ++x)
            {
                float sum = 0.0f;
                for (int j = 0; j < q; ++j)
                    for (int i = 0; i < q; ++i) sum += std::min(std::max(town[(size_t)(y * q + j) * kTile + x * q + i], area[(size_t)(y * q + j) * kTile + x * q + i]), 3.0f);
                in[y][x] = sum / (float)(q * q);
            }
        const float sig = std::clamp(reachM / (lpp * (float)q), 0.3f, 6.0f);
        const int r = (int)std::ceil(2.5f * sig);
        auto pass = [&](const float (&a)[kLit][kLit], float (&b)[kLit][kLit]) {      // (turned on its side: twice is once each way)
            for (int y = 0; y < kLit; ++y)
                for (int x = 0; x < kLit; ++x)
                {
                    float v = 0.0f, w = 0.0f;
                    for (int i = std::max(-r, -x); i <= std::min(r, kLit - 1 - x); ++i)
                    {
                        const float k = std::exp(-0.5f * (float)(i * i) / (sig * sig));
                        v += k * a[y][x + i], w += k;
                    }
                    b[x][y] = v / w;
                }
        };
        pass(in, mid), pass(mid, in);
        lit.resize((size_t)kLit * kLit);
        for (int y = 0; y < kLit; ++y)
            for (int x = 0; x < kLit; ++x)
            {
                const float t = std::clamp((in[y][x] - 0.07f) / 0.2f, 0.0f, 1.0f);
                const float f = std::max(t * t * (3.0f - 2.0f * t), also(((float)x + 0.5f) / kLit, ((float)y + 0.5f) / kLit));
                lit[(size_t)y * kLit + x] = 0.015f + 0.985f * f;
            }
    }
    float litAt(float u, float v) const                       // (0 .. 1 of the tile)
    {
        const float X = std::clamp(u * kLit - 0.5f, 0.0f, kLit - 1.001f), Y = std::clamp(v * kLit - 0.5f, 0.0f, kLit - 1.001f);
        const int x = (int)X, y = (int)Y;
        const float fx = X - (float)x, fy = Y - (float)y;
        const float *a = &lit[(size_t)y * kLit + x];
        return (a[0] * (1 - fx) + a[1] * fx) * (1 - fy) + (a[kLit] * (1 - fx) + a[kLit + 1] * fx) * fy;
    }
    bool layer(Pb L, bool nearTile)
    {
        std::vector<Pb> feat, keys, vals;
        Pb sub{nullptr, nullptr};
        std::string_view name;
        uint64_t v = 0, extent = 4096;
        int f = 0;
        for (Pb q = L; q.next(f, sub, v);)
        {
            if (f == 1) name = sub.text();
            else if (f == 2) feat.push_back(sub);
            else if (f == 3) keys.push_back(sub);
            else if (f == 4) vals.push_back(sub);
            else if (f == 5) extent = v;
        }
        const bool roads = name == "transportation";
        if (!roads && name != "landuse") return true;
        if (!extent) return false;
        int kClass = -1, kBrunnel = -1, kWay = -1, kRamp = -1;
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i].text() == "class") kClass = (int)i;
            else if (keys[i].text() == "brunnel") kBrunnel = (int)i;
            else if (keys[i].text() == "oneway") kWay = (int)i;
            else if (keys[i].text() == "ramp") kRamp = (int)i;
        std::vector<int> num(vals.size(), 0);       // per value: the number it is, -1 / 0 / 1
        std::vector<int> cls(vals.size(), -1);      // per value: which class it names (-2: a tunnel)
        for (size_t i = 0; i < vals.size(); ++i)
        {
            Pb s{nullptr, nullptr};
            Pb q = vals[i];
            if (!q.next(f, s, v)) continue;
            if (f == 6) v = v >> 1 ^ (0 - (v & 1));                 // (zigzag)
            if (f >= 4 && f <= 7) num[i] = std::clamp((int)(int64_t)v, -1, 1);
            if (f != 1) continue;
            const std::string_view t = s.text();
            if (t == "tunnel") cls[i] = -2;
            if (roads) { for (size_t c = 0; c < std::size(kRoads); ++c) if (kRoads[c].name == t) cls[i] = (int)c; }
            else for (size_t c = 0; c < std::size(kAreas); ++c) if (kAreas[c].name == t) cls[i] = (int)c;
        }
        const float scale = 1.0f / (float)extent;
        for (const Pb &ft : feat)
        {
            Pb tags{nullptr, nullptr}, geom{nullptr, nullptr};
            uint64_t type = 0;
            for (Pb q = ft; q.next(f, sub, v);)
            {
                if (f == 2) tags = sub;
                else if (f == 3) type = v;
                else if (f == 4) geom = sub;
            }
            int c = -1, way = 0, ramp = 0;
            bool under = false;
            while (tags.p < tags.e && !tags.bad)
            {
                const uint64_t k = tags.num(), w = tags.num();
                if (w >= cls.size()) continue;
                if ((int)k == kWay) way = num[(size_t)w];
                if ((int)k == kRamp) ramp = num[(size_t)w];
                if ((int)k == kClass) c = cls[(size_t)w];
                else if ((int)k == kBrunnel && cls[(size_t)w] == -2) under = true;
            }
            if (c < 0 || type != (roads ? 2u : 3u) || (under && !(nearTile && runs))) continue;
            if (!roads) fill(geom, scale, kAreas[c].light);
            else
                paths(geom, scale, [&](const std::vector<Pt> &p) {
                    if (nearTile && (rows || runs)) this->roads.push_back({p, c, way, ramp, under});
                    if (under) return;
                    if (!nearTile) street(p, kRoads[c].light, light);
                    else if (!rows) asphalt(p, kRoads[c], way);
                    if (kRoads[c].town) street(p, kRoads[c].light, town);
                });
        }
        return true;
    }
};

// A separable blur of a kGrid^2 field with weights: out = the sums (the caller divides).
void blur(const std::vector<float> &in, float sigma, std::vector<float> &out)
{
    static thread_local std::vector<float> tmp, k;
    const int r = std::max((int)std::ceil(2.5f * sigma), 1);
    k.resize((size_t)(2 * r + 1));
    for (int i = -r; i <= r; ++i) k[(size_t)(i + r)] = std::exp(-0.5f * (float)(i * i) / (sigma * sigma));
    tmp.assign(in.size(), 0.0f);
    out.assign(in.size(), 0.0f);
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x)
        {
            const float v = in[(size_t)y * kGrid + x];
            if (v == 0.0f) continue;
            for (int i = std::max(-r, -x); i <= std::min(r, kGrid - 1 - x); ++i) tmp[(size_t)y * kGrid + x + i] += v * k[(size_t)(i + r)];
        }
    for (int y = 0; y < kGrid; ++y)
        for (int i = std::max(-r, -y); i <= std::min(r, kGrid - 1 - y); ++i)
        {
            const float w = k[(size_t)(i + r)];
            const float *a = &tmp[(size_t)y * kGrid];
            float *o = &out[(size_t)(y + i) * kGrid];
            for (int x = 0; x < kGrid; ++x) o[x] += w * a[x];
        }
}
}

bool SatelliteSim::stIsStreets(int id) { return id >= kStIdBase; }

// On the decoder's thread: a vector tile to the light it draws (k < kStLayers) or to the near texture's (k = kStLayers).
void SatelliteSim::stDecode(const TsBytes &in, StTile &out)
{
    out.id = in.id;
    out.ok = false;
    if (!in.data || in.len < 1) return;
    static Draw d;                          // (this thread's only)
    const bool near = (in.id & 1023) / 64 == kStLayers;
    d.rows = stRows.load(), d.runs = stRuns.load();
    d.roads.clear();
    const int side = near ? kNear : kTile;
    d.z = in.z, d.x = in.x, d.y = in.y;
    const double lat = std::atan(std::sinh(kPi * (1.0 - 2.0 * (in.y + 0.5) / std::exp2((double)in.z))));
    d.mpp = (float)(kEarthRound * std::cos(lat) / std::exp2((double)in.z) / side);
    d.lpp = d.mpp * (float)side / kTile;
    d.left = near && cars::leftHand(glm::degrees(lat), (in.x + 0.5) / std::exp2((double)in.z) * 360.0 - 180.0);
    const bool areas = !near && in.z <= 10;
    if (near)
    {
        d.edge.assign((size_t)side * side, 1e6f);
        d.lampD.assign((size_t)side * side, 1e12f);
        d.near.assign((size_t)side * side * 4, 0);
        d.pool.assign((size_t)side * side, 0.0f);
    }
    else
        d.light.assign((size_t)side * side, 0.0f);
    d.area.assign((size_t)kTile * kTile, 0.0f), d.town.assign((size_t)kTile * kTile, 0.0f), d.cover.resize((size_t)kTile);
    bool good = true;
    if (in.len > 1)                         // (one byte: the server has no such tile, nothing is there)
    {
        Pb q{in.data, in.data + in.len}, sub{nullptr, nullptr};
        int f = 0;
        uint64_t v = 0;
        while (q.next(f, sub, v))
            if (f == 3) good = d.layer(sub, near) && good;
        good = good && !q.bad;
    }
    if (!good) return;
    out.ok = true;
    // (Where the map has a town and OpenStreetMap no side streets or built-up land yet at this zoom, its roads are lit.)
    d.solveLit(areas ? 500.0f : 300.0f, [&](float u, float v) {
        if (!areas) return 0.0f;
        const double n = std::exp2((double)in.z);
        return 0.35f * std::clamp((stNightLight((in.x + u) / n, (in.y + v) / n) - 0.1f) / 0.4f, 0.0f, 1.0f);
    });
    if (near)
    {
        if (d.runs)
        {
            static thread_local std::vector<cars::Line> lines;
            lines.clear();
            static_assert(sizeof(Pt) == 2 * sizeof(float));
            for (const Draw::Road &r : d.roads)
                if (r.c < cars::kClasses) lines.push_back({&r.p[0].x, (int)r.p.size(), r.c, r.way, r.ramp, r.under});
            cars::build(out.cars, lines, d.mpp * (float)side, in.x, in.y, [&](float u, float v) { return d.litAt(u, v); });
            out.cars.left = d.left;
        }
        if (d.rows)
        {
            d.solveAmber();
            for (const Draw::Road &r : d.roads)
                if (!r.under) d.asphalt(r.p, kRoads[r.c], r.way);
        }
        for (size_t i = 0; i < d.edge.size(); ++i)
        {
            d.near[4 * i + 2] = (uint8_t)std::clamp((int)std::lround(d.edge[i] * 4.0f) + 128, 0, 255);
            d.near[4 * i + 3] = (uint8_t)std::lround(std::sqrt(std::min(d.pool[i] * d.litAt(((float)(i % kNear) + 0.5f) / kNear, ((float)(i / kNear) + 0.5f) / kNear) / kPoolMax, 1.0f)) * 255.0f);
            if (d.rows)     // (its last bit: sodium lamps here)
                d.near[4 * i + 3] = (uint8_t)((d.near[4 * i + 3] & 254) | d.amber[(i / kNear) / (kNear / Draw::kBlk) * Draw::kBlk + (i % kNear) / (kNear / Draw::kBlk)]);
        }
        out.near = d.near;
        return;
    }
    for (size_t i = 0; i < d.light.size(); ++i)
        d.light[i] = d.light[i] * d.litAt(((float)(i % kTile) + 0.5f) / kTile, ((float)(i / kTile) + 0.5f) / kTile) + (areas ? d.area[i] : 0.0f);
    out.light.clear();
    std::vector<float> &a = d.light;
    for (int m = 0, N = kTile; m < kMips; ++m, N /= 2)
    {
        for (size_t i = 0; i < (size_t)N * N; ++i) out.light.push_back(glm::packHalf1x16(a[i]));
        if (m == kMips - 1) out.mean.assign(a.begin(), a.begin() + (size_t)N * N);
        for (int y = 0; y < N / 2; ++y)     // (in place: a texel's four sources are never before it)
            for (int x = 0; x < N / 2; ++x)
                a[(size_t)y * (N / 2) + x] = 0.25f * (a[(size_t)(2 * y) * N + 2 * x] + a[(size_t)(2 * y) * N + 2 * x + 1] + a[(size_t)(2 * y + 1) * N + 2 * x] + a[(size_t)(2 * y + 1) * N + 2 * x + 1]);
    }
}

// On the decoder's thread: a vector tile to the sea and the rivers in it, a value a pixel at its centre (WmSlot::px).
void SatelliteSim::wmDecode(const TsBytes &in, WmTile &out)
{
    out.id = in.id;
    out.ok = false;
    if (!in.data || in.len < 1) return;
    out.none = in.len == 1;
    // Zoom 8 and 7 (mask layers 2 and 3): drawn 4 x finer, and a pixel says how much of it is sea.
    const bool share = (in.id & 1023) / 64 >= 2;
    const int side = share ? kWmSide * 4 : kWmSide;
    static thread_local std::vector<uint8_t> px;
    px.assign(out.none ? 0 : (size_t)side * side, 0);
    static thread_local std::vector<std::vector<float>> cross;
    cross.resize((size_t)side);
    Pb q{in.data, in.data + in.len}, L{nullptr, nullptr}, sub{nullptr, nullptr};
    int f = 0;
    uint64_t v = 0;
    while (!out.none && q.next(f, L, v))
    {
        if (f != 3) continue;
        std::vector<Pb> feat, keys, vals;
        std::string_view name;
        uint64_t extent = 4096;
        for (Pb p = L; p.next(f, sub, v);)
        {
            if (f == 1) name = sub.text();
            else if (f == 2) feat.push_back(sub);
            else if (f == 3) keys.push_back(sub);
            else if (f == 4) vals.push_back(sub);
            else if (f == 5) extent = v;
        }
        if (name != "water" || !extent) continue;
        const auto value = [&](size_t i) {
            Pb p = i < vals.size() ? vals[i] : Pb{nullptr, nullptr}, s{nullptr, nullptr};
            return p.p && p.next(f, s, v) && f == 1 ? s.text() : std::string_view();
        };
        for (const Pb &ft : feat)
        {
            Pb tags{nullptr, nullptr}, geom{nullptr, nullptr};
            for (Pb p = ft; p.next(f, sub, v);)
                if (f == 2) tags = sub;
                else if (f == 4) geom = sub;
            uint8_t c = 0;
            while (tags.p < tags.e && !tags.bad)
            {
                const uint64_t k = tags.num(), w = tags.num();
                if (k >= keys.size() || keys[(size_t)k].text() != "class") continue;
                const std::string_view t = value((size_t)w);
                c = t == "ocean" || t == "dock" ? 1 : t == "river" ? 3 : 0;
            }
            if (!c || !geom.p) continue;        // (lakes and ponds: the ground's business)
            for (auto &r : cross) r.clear();
            paths(geom, (float)side / (float)extent, [&](const std::vector<Pt> &p) {
                for (size_t i = 0; i + 1 < p.size(); ++i)
                {
                    Pt a = p[i], b = p[i + 1];
                    if (a.y == b.y) continue;
                    if (a.y > b.y) std::swap(a, b);
                    const int y0 = std::max((int)std::ceil(a.y - 0.5f), 0), y1 = std::min((int)std::ceil(b.y - 0.5f), side);
                    for (int y = y0; y < y1; ++y) cross[(size_t)y].push_back(a.x + (b.x - a.x) * (((float)y + 0.5f - a.y) / (b.y - a.y)));
                }
            });
            for (int y = 0; y < side; ++y)
            {
                std::vector<float> &r = cross[(size_t)y];
                std::sort(r.begin(), r.end());
                for (size_t i = 0; i + 1 < r.size(); i += 2)
                    for (int x = std::max((int)std::ceil(r[i] - 0.5f), 0), e = std::min((int)std::ceil(r[i + 1] - 0.5f), side); x < e; ++x)
                        if (uint8_t &p = px[(size_t)y * side + x]; p != 1) p = c;
            }
        }
    }
    if (q.bad) return;
    out.ok = true;
    if (!share || px.empty())
        out.px = px;
    else
    {
        out.px.assign((size_t)kWmSide * kWmSide, 0);
        for (int y = 0; y < kWmSide; ++y)
            for (int x = 0; x < kWmSide; ++x)
            {
                int sea = 0, river = 0;
                for (int j = 0; j < 4; ++j)
                {
                    const uint8_t *p = &px[(size_t)(4 * y + j) * side + 4 * x];
                    for (int i = 0; i < 4; ++i) sea += p[i] == 1, river += p[i] == 3;
                }
                out.px[(size_t)y * kWmSide + x] = (uint8_t)(sea | (river > 8 ? 128 : 0));
            }
    }
    if (!out.px.empty() && std::all_of(out.px.begin(), out.px.end(), [&](uint8_t p) { return p == out.px[0]; }))
        out.all = out.px[0], out.px = {};
}

void SatelliteSim::createStreets(VulkanContext &ctx)
{
    auto make = [&](VkFormat f, uint32_t side, uint32_t mips, uint32_t layers, VkImage &img, VmaAllocation &mem, VkImageView &view) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = f;
        ci.extent = {side, side, 1};
        ci.mipLevels = mips;
        ci.arrayLayers = layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ci, img, mem);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img;
        vi.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        vi.format = f;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
        vkCreateImageView(ctx.device, &vi, nullptr, &view);
    };
    const bool full = tcGroundHeld_;
    make(VK_FORMAT_R16_SFLOAT, full ? kGiTiles * kTile : 1, full ? kMips : 1, kStLayers, stLightImg, stLightMem, stLightView);
    make(VK_FORMAT_R16G16_SFLOAT, full ? kGrid : 1, 1, kStLayers, stGainImg, stGainMem, stGainView);
    make(VK_FORMAT_R8G8B8A8_UNORM, full ? kStNearTiles * kNear : 1, 1, 1, stNearImg, stNearMem, stNearView);
    VkPhysicalDeviceFeatures pf{};
    vkGetPhysicalDeviceFeatures(ctx.physicalDevice, &pf);
    VkPhysicalDeviceProperties pp{};
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &pp);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = (float)(kMips - 1);
    si.anisotropyEnable = pf.samplerAnisotropy;
    si.maxAnisotropy = std::min(8.0f, pp.limits.maxSamplerAnisotropy);
    vkCreateSampler(ctx.device, &si, nullptr, &stSampler);
    si.anisotropyEnable = VK_FALSE;
    si.maxAnisotropy = 1.0f;
    si.maxLod = 0.0f;
    vkCreateSampler(ctx.device, &si, nullptr, &stFlatSampler);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    for (VkImage i : {stLightImg, stGainImg, stNearImg})
        stBarrier(cmd, i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    ctx.endOneTimeCommands(cmd);
    for (auto &z : stSlots)
        for (StSlot &s : z) s = StSlot{};
    for (int j = 0; j < kStLayers; ++j) stGainKey[j] = 0, stGain[j].clear();
}

void SatelliteSim::destroyStreets(VulkanContext &ctx)
{
    for (VkSampler *s : {&stSampler, &stFlatSampler})
        if (*s) vkDestroySampler(ctx.device, *s, nullptr), *s = VK_NULL_HANDLE;
    for (VkImageView *v : {&stLightView, &stGainView, &stNearView})
        if (*v) vkDestroyImageView(ctx.device, *v, nullptr), *v = VK_NULL_HANDLE;
    for (VkImage *i : {&stLightImg, &stGainImg, &stNearImg})
        if (*i) vkDestroyImage(ctx.device, *i, nullptr), *i = VK_NULL_HANDLE;
    for (VmaAllocation *m : {&stLightMem, &stGainMem, &stNearMem})
        if (*m) vmaFreeMem(ctx.device, *m, nullptr), *m = VK_NULL_HANDLE;
}

void SatelliteSim::stBarrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

// The night map's light (night_light.png, ~10 km; tools/night_light.py) at a point of the mercator square (0 .. 1).
float SatelliteSim::stNightLight(double X, double Y)
{
    std::call_once(stNightOnce, [&] {       // (the decoder asks too)
        int c = 0;
        unsigned char *t = stbi_load("assets/textures/night_light.png", &stNightW, &stNightH, &c, 1);
        if (!t)
        {
            stNightW = -1;
            Log::line("streets: assets/textures/night_light.png is missing: no city light from the streets");
            return;
        }
        stNight.assign(t, t + (size_t)stNightW * stNightH);
        stbi_image_free(t);
    });
    if (stNight.empty()) return 0.0f;
    const double lat = std::atan(std::sinh(kPi * (1.0 - 2.0 * Y)));
    const double u = X * stNightW - 0.5, v = (0.5 - lat / kPi) * stNightH - 0.5;
    const int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
    const float fx = (float)(u - x0), fy = (float)(v - y0);
    auto at = [&](int x, int y) {
        const float s = (float)stNight[(size_t)std::clamp(y, 0, stNightH - 1) * stNightW + wrap(x, stNightW)] / 255.0f;
        return s * s;
    };
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
}

// How much light a unit of layer j's streets gives, on its grid: the light there should be (the next coarser layer's where it
// has arrived, the night map's else) over the streets there are, both averaged over ~10 km (zoom 8) to ~1 km (zoom 14), so
// that a city keeps its light and has it where its streets are. Never more than a few times what is usual in the window: the
// night map's texels spill onto the hills and the desert round a city, and the one road there does not carry that.
void SatelliteSim::stSolveGain(int j, float cosLat)
{
    static thread_local std::vector<float> D, T, V, bD, bT, bV, wD, wT;
    const size_t n = (size_t)kGrid * kGrid;
    D.assign(n, 0.0f), T.assign(n, 0.0f), V.assign(n, 0.0f);
    const int k = 2 * j;
    const double tiles = std::exp2((double)(kGiZoomMax - k));
    const bool up = j + 1 < kStLayers && !stGain[j + 1].empty();
    double sD = 0.0, sT = 0.0;
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x)
        {
            const int tx = giWinX[k] + x / kCell, ty = giWinY[k] + y / kCell;
            const StSlot &s = stSlots[j][wrap(ty, kGiTiles) * kGiTiles + wrap(tx, kGiTiles)];
            if (!s.ready || s.x != tx || s.y != ty) continue;
            const size_t i = (size_t)y * kGrid + x;
            const double X = (tx + (x % kCell + 0.5) / kCell), Y = (ty + (y % kCell + 0.5) / kCell);   // (tiles)
            float t = -1.0f;
            if (up)
            {
                // Bilinear in the coarser layer's cells (4 of ours); a cell that is not there: the night map.
                const double u = X * 0.25 * kCell - 0.5, v = Y * 0.25 * kCell - 0.5;
                const int64_t u0 = (int64_t)std::floor(u), v0 = (int64_t)std::floor(v);
                float sum = 0.0f;
                bool all = true;
                for (int q = 0; q < 4 && all; ++q)
                {
                    const int64_t cx = u0 + (q & 1), cy = v0 + (q >> 1);
                    const int px = (int)std::floor((double)cx / kCell), py = (int)std::floor((double)cy / kCell);
                    const int wx = (int)(cx - (int64_t)giWinX[k + 2] * kCell), wy = (int)(cy - (int64_t)giWinY[k + 2] * kCell);
                    const StSlot &p = stSlots[j + 1][wrap(py, kGiTiles) * kGiTiles + wrap(px, kGiTiles)];
                    all = p.ready && p.x == px && p.y == py && wx >= 0 && wy >= 0 && wx < kGrid && wy < kGrid;
                    if (!all) break;
                    const float w = ((q & 1) ? (float)(u - (double)u0) : 1.0f - (float)(u - (double)u0)) * ((q >> 1) ? (float)(v - (double)v0) : 1.0f - (float)(v - (double)v0));
                    sum += w * p.mean[(size_t)(cy - (int64_t)py * kCell) * kCell + (size_t)(cx - (int64_t)px * kCell)] * stGain[j + 1][(size_t)wy * kGrid + wx];
                }
                if (all) t = sum;
            }
            if (t < 0.0f) t = stNightLight(X / tiles, Y / tiles);
            D[i] = s.mean[(size_t)(y % kCell) * kCell + x % kCell], T[i] = t, V[i] = 1.0f;
            sD += D[i], sT += t;
        }
    const float sig = j == 3 ? std::clamp(1.0f / cosLat, 1.0f, 4.0f) : j == 2 ? 4.0f : j == 1 ? 6.0f : 10.0f;
    blur(D, sig, bD), blur(T, sig, bT), blur(V, sig, bV);
    const float usual = sD > 0.0 ? (float)(sT / sD) : 1.0f;
    if (j == kStLayers - 1) blur(D, 10.0f, wD), blur(T, 10.0f, wT);     // (zoom 8's window is 1000 km: what is usual varies in it)
    // The brightest there is within a texel or so of the map (or of the coarser layer): a road 20 km out of a town shares the
    // town's blur, and stays dark all the same.
    static thread_local std::vector<float> mT, mR;
    const int R = j == kStLayers - 1 ? std::clamp((int)std::ceil(1.0f / cosLat), 1, 4) : 3;
    mR.assign(n, 0.0f), mT.assign(n, 0.0f);
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x)
            for (int i = std::max(-R, -x); i <= std::min(R, kGrid - 1 - x); ++i) mR[(size_t)y * kGrid + x] = std::max(mR[(size_t)y * kGrid + x], T[(size_t)y * kGrid + x + i]);
    for (int y = 0; y < kGrid; ++y)
        for (int i = std::max(-R, -y); i <= std::min(R, kGrid - 1 - y); ++i)
            for (int x = 0; x < kGrid; ++x) mT[(size_t)y * kGrid + x] = std::max(mT[(size_t)y * kGrid + x], mR[(size_t)(y + i) * kGrid + x]);
    stGain[j].assign(n, 0.0f);
    static thread_local std::vector<uint32_t> px;
    px.assign(n, 0u);
    for (int y = 0; y < kGrid; ++y)
        for (int x = 0; x < kGrid; ++x)
        {
            const size_t i = (size_t)y * kGrid + x;
            if (bV[i] <= 0.0f) continue;
            float here = usual;
            if (j == kStLayers - 1) here = (wT[i] + usual * 0.02f) / (wD[i] + 0.02f);
            const float cap = std::clamp(2.0f * here, 0.4f, 6.0f), q = bT[i] / std::max(bD[i], 1e-5f);
            const float r = q / cap;
            float g = q / std::sqrt(std::sqrt(1.0f + r * r * r * r));
            g = std::min(g, 2.0f * mT[i] / std::max(D[i], 0.02f));
            stGain[j][i] = g;
            const int ax = wrap(giWinX[k], kGiTiles) * kCell + x, ay = wrap(giWinY[k], kGiTiles) * kCell + y;
            px[(size_t)(ay % kGrid) * kGrid + ax % kGrid] = glm::packHalf2x16(glm::vec2(g, bT[i] / bV[i]));
        }
    stGainPx = px;
}

// Once a frame after updateGroundImagery (its windows are these).
void SatelliteSim::updateStreets(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, double speed, GpuTerrainClip &u)
{
    const double lat = std::asin(std::clamp(up.z, -1.0, 1.0));
    const bool on = streetsActive() && std::abs(lat) < 1.4835;
    u.stPar = glm::vec4(on ? 1.0f : 0.0f, cityRoadLamps ? 1.0f : 0.0f, 0.0f, 0.0f);
    if (!roadCars && roadCars_.setLayout)
    {
        destroyRoadCars(ctx);
        for (StSlot &s : stSlots[kStLayers]) s.cars = {};
    }
    if (const bool rows = stRows.exchange(cityRoadLamps) != cityRoadLamps, runs = stRuns.exchange(roadCars) != roadCars; rows || (runs && roadCars))
        for (StSlot &s : stSlots[kStLayers]) s.ready = false, s.want = -1;     // (the near tiles are drawn anew)
    stTileM = (double)u.giPx[0].w * kTile;
    stObsX = giWinX[0] + (double)u.giPx[0].x / kTile, stObsY = giWinY[0] + (double)u.giPx[0].y / kTile;
    const double agl = std::max((double)groundSpot_.height - (double)groundSpot_.terrain, 2.0);
    // Dusk or night somewhere in sight: the visible ground reaches acos(R / (R + h)) from here.
    const double sunAlt = std::asin(std::clamp((double)sunDirENU.w, -1.0, 1.0));
    const bool dusk = sunAlt - std::acos(6371000.0 / (6371000.0 + std::max((double)groundSpot_.height, 0.0))) < glm::radians(6.0);
    const double nowT = glfwGetTime();
    const int more = stLastT > 0.0 && nowT - stLastT > 0.2 && !phoneGround() ? 4 : 1;
    stLastT = nowT;
    stNearX = (int)std::lround((double)(giWinX[0] + u.giPx[0].x / (float)kTile)) - kStNearTiles / 2;
    stNearY = (int)std::lround((double)(giWinY[0] + u.giPx[0].y / (float)kTile)) - kStNearTiles / 2;
    const auto late = [&](const StTile &t) {     // (as updateTerrainStream's)
        const int j = (t.id & 1023) / 64;
        const bool near = j == kStLayers;
        const int n = near ? kStNearTiles : kGiTiles, wx = near ? stNearX : giWinX[2 * j], wy = near ? stNearY : giWinY[2 * j];
        const StSlot &s = stSlots[j][(t.id & 1023) % 64];
        return groundFlight_ == GroundFlight::Ahead && (s.want != t.id || !t.ok || s.wantX < wx || s.wantX >= wx + n || s.wantY < wy || s.wantY >= wy + n);
    };
    const bool ups = groundTiles(1, true) > 0;
    int most = groundTiles(kUploadsPerFrame * more, true);
    std::vector<StTile> got;
    {
        std::lock_guard<std::mutex> lk(tsMutex);
        while (!stOut.empty() && most > 0)
        {
            got.push_back(std::move(stOut.front()));
            stOut.pop_front();
            most -= late(got.back()) ? 0 : 1;
        }
    }
    bool openL = false, openN = false;
    auto open = [&](bool &o, VkImage img) {
        if (!o) stBarrier(cmd, img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        o = true;
    };
    for (StTile &t : got)
    {
        --stLoading;
        const int si = (t.id & 1023) % 64, j = (t.id & 1023) / 64;
        StSlot &s = stSlots[j][si];
        if (!t.ok)
        {
            ++stFailed;
            if (t.wait >= 0) stPatience.failed(t.id, kStSerials, stSerial, nowT, t.wait);
        }
        if (t.wait < 0) stPatience.came(t.id, kStSerials);
        if (s.want != t.id) continue;       // the window moved on, and this slot asked for another tile since
        const bool gone = late(t);
        s.want = -1;
        if (!t.ok)
        {
            s.failed(nowT, t.wait >= 0 ? stPatience.until : nowT + 20.0, stPatience.answers);
            continue;
        }
        if (gone) continue;
        s.fails = 0;
        s.x = s.wantX, s.y = s.wantY;
        s.ready = true;
        s.mean = std::move(t.mean);
        s.cars = std::move(t.cars);
        s.born = (float)nowT;
        ++stLoaded, ++stChange[j];
        const bool near = j == kStLayers;
        const size_t bytes = near ? t.near.size() : t.light.size() * 2;
        const VulkanContext::StagingAlloc a = ctx.stagingAlloc(bytes);
        std::memcpy(a.ptr, near ? (const void *)t.near.data() : (const void *)t.light.data(), bytes);
        VkBufferImageCopy c[kMips] = {};
        VkDeviceSize off = 0;
        const int side = near ? kNear : kTile, tiles = near ? kStNearTiles : kGiTiles, mips = near ? 1 : kMips;
        for (int m = 0, N = side; m < mips; ++m, N /= 2)
        {
            c[m].bufferOffset = a.off + off;
            c[m].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)m, near ? 0u : (uint32_t)j, 1};
            c[m].imageOffset = {(si % tiles) * N, (si / tiles) * N, 0};
            c[m].imageExtent = {(uint32_t)N, (uint32_t)N, 1};
            off += (VkDeviceSize)N * N * 2;
        }
        open(near ? openN : openL, near ? stNearImg : stLightImg);
        vkCmdCopyBufferToImage(cmd, a.buf, near ? stNearImg : stLightImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)mips, c);
        if (++phoneShort_.groundUploads % 6 == 0)
            phoneGroundCut(cmd);
    }
    if (openL) stBarrier(cmd, stLightImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    if (openN) stBarrier(cmd, stNearImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);

    // What is there, and what to ask for: the coarse layers first (the finer ones take their light from them), then near before
    // far; the light's only near dusk and at night, the asphalt's only where a pixel is finer than the pictures.
    const double pixA = glm::radians((double)camera.fovYDeg) / std::max(1u, ctx.swapExtent.height);
    struct Cand { double key; int j, x, y; };
    std::vector<Cand> want;
    stMissing = 0;
    for (int j = 0; j <= kStLayers; ++j)
    {
        const bool near = j == kStLayers;
        const int k = near ? 0 : 2 * j, tiles = near ? kStNearTiles : kGiTiles, n = 1 << (kGiZoomMax - k);
        const int wx = near ? stNearX : giWinX[k], wy = near ? stNearY : giWinY[k];
        const double m = (double)u.giPx[k].w;
        const bool ask = on && ups && speed < 1.5 * kTile * m && (near ? agl * pixA < 4.0 : dusk && (j == kStLayers - 1 || agl * pixA < 4.0 * m));
        uint64_t mask = 0;
        for (int b = 0; b < tiles; ++b)
            for (int a = 0; a < tiles; ++a)
            {
                const int x = wx + a, y = wy + b;
                if (y < 0 || y >= n) continue;
                StSlot &s = stSlots[j][wrap(y, tiles) * tiles + wrap(x, tiles)];
                if (on && s.ready && s.x == x && s.y == y)
                {
                    mask |= 1ull << (b * tiles + a);
                    continue;
                }
                if (!ask) continue;
                ++stMissing;
                if ((s.want >= 0 && s.wantX == x && s.wantY == y) || s.waits(x, y, nowT)) continue;
                const double dx = (double)x + 0.5 - giWinX[k] - (double)u.giPx[k].x / kTile, dy = (double)y + 0.5 - giWinY[k] - (double)u.giPx[k].y / kTile;
                want.push_back({std::sqrt(dx * dx + dy * dy) + 1.5 * (near ? 0.0 : kStLayers - 1 - j), j, x, y});
            }
        u.stWin[j] = near ? glm::ivec4(wx - giWinX[0], wy - giWinY[0], (int)(uint32_t)mask, 0)
                          : glm::ivec4(0, 0, (int)(uint32_t)mask, (int)(uint32_t)(mask >> 32));
    }
    const int room = stPatience.room(nowT, kInFlight * more - stLoading);
    if (room > 0 && !want.empty())
    {
        const size_t take = std::min(want.size(), (size_t)room);
        std::partial_sort(want.begin(), want.begin() + (long)take, want.end(), [](const Cand &a, const Cand &b) { return a.key < b.key; });
        for (size_t i = 0; i < take; ++i)
        {
            const Cand &c = want[i];
            const bool near = c.j == kStLayers;
            const int tiles = near ? kStNearTiles : kGiTiles, si = wrap(c.y, tiles) * tiles + wrap(c.x, tiles), z = near ? kGiZoomMax : kGiZoomMax - 2 * c.j;
            StSlot &s = stSlots[c.j][si];
            stSerial = (stSerial + 1) & (kStSerials - 1);
            s.want = kStIdBase | stSerial << 10 | (c.j * 64 + si);
            s.wantX = c.x, s.wantY = c.y;
            web_tile_request(2, s.want, z, wrap(c.x, 1 << z), c.y);
            stPatience.ask(nowT);
            ++stLoading;
        }
    }
    // The gain of one layer a frame, the coarsest whose tiles, window or parent changed.
    if (!on || groundFlight_ != GroundFlight::None) return;     // (a flight's end has them within the next frames)
    for (int j = kStLayers - 1; j >= 0; --j)
    {
        const int k = 2 * j;
        if (!u.stWin[j].z && !u.stWin[j].w) continue;
        uint64_t key = 1469598103934665603ull;
        for (uint64_t v : {(uint64_t)(uint32_t)giWinX[k], (uint64_t)(uint32_t)giWinY[k], (uint64_t)stChange[j], j + 1 < kStLayers ? stGainKey[j + 1] : 0ull})
            key = (key ^ v) * 1099511628211ull;
        if (stGainKey[j] == key) continue;
        // (a phone: every tile that comes in changes a layer and those under it, and a solve is a millisecond and a half of a PC.
        // While they stream in that was one a frame; a second apart it ends at the same light. At a quarter of a second it was still one a frame on an
        // S22 just after a flight down, 17 ms of 230.)
        if (phone::active() && nowT - stSolvedAt < (stLoading > 0 ? 1.0 : 0.25)) break;
        stSolvedAt = nowT;
        FPROF_SCOPE("streets.gain");
        stGainKey[j] = key;
        stSolveGain(j, (float)std::max(std::cos(lat), 0.1));
        const VulkanContext::StagingAlloc a = ctx.stagingAlloc(stGainPx.size() * 4);
        std::memcpy(a.ptr, stGainPx.data(), stGainPx.size() * 4);
        VkBufferImageCopy c{};
        c.bufferOffset = a.off;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)j, 1};
        c.imageExtent = {(uint32_t)kGrid, (uint32_t)kGrid, 1};
        stBarrier(cmd, stGainImg, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(cmd, a.buf, stGainImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        stBarrier(cmd, stGainImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        ++stSolves;
        break;
    }
}

nlohmann::json SatelliteSim::streetsState() const
{
    return {{"active", streetsActive()}, {"loaded", stLoaded}, {"loading", stLoading}, {"missing", stMissing}, {"failed", stFailed}, {"asked", stPatience.asked}, {"patience_s", stPatience.step}, {"waits_s", std::max(stPatience.until - glfwGetTime(), 0.0)},
            {"mb", (double)stBytesGot / 1048576.0}, {"decode_ms", stDecodeMs}, {"solves", stSolves}, {"cars", roadCarsState()}};
}

#endif
