// The sea's real shore north of 59.5 N (docs/subsystems/terrain.md "Streamed elevation"; issue_20261229_190028). The elevation tiles do not
// know the sea there: zoom 11 and up are ArcticDEM, stereo pairs that match nothing over water (Nuuk's harbour: half of it over 55 m, spikes of
// 600), and heights over the ellipsoid, so real land ends in a cliff of the geoid's height (28 m at Nuuk, 66 at Reykjavik, -11 at Iqaluit, 0
// in Norway, whose tiles are another survey's). OpenStreetMap's water, in the vector tiles the streets come from, agrees with the pictures on
// 98 % of Nuuk's pixels. So an elevation tile is put right here, on the CPU, before it is drawn: under OSM's ocean it is below
// zero, elsewhere above it, and the cliff is let down to the shore (wmFix). The bake, the marches, the mesh and cpuTerrainHeightM read
// the result like any tile; GpuTerrainClip::mk tells the bake which tiles have it, for there it makes no guess of its own about sea or land.
//
// Zoom 9 and coarser too: their sea floor is kilometres coarse, and Nuuk's fjords were ground from 12 km up (they are drawn from there on).
//
// The masks are vector tiles of zoom 12 (for the elevation's 13 and 12), 10 (for 11 and 10), 8 (for 9 and 8) and 7, in the elevation's windows of those zooms,
// asked for whether the streets are drawn or not. The decoder's thread draws them (wmDecode, SatelliteSimStreets.cpp). A tile waits for its
// mask kWaitS at most and is then drawn as it came (terrain_stream.glsl's tsBadShare); the mask puts it right when it arrives.
#include "SatelliteSim.h"
#include "../FrameProfile.h"

#include <algorithm>
#include <array>
#include <cmath>

#if SAT_TERRAIN_STREAM

extern "C" void web_tile_request(int kind, int id, int z, int x, int y);

namespace
{
constexpr int kTile = 256, kSide = 512, kInFlight = 6, kSerials = 1 << 18;
// How long a tile waits for its mask and its neighbours before it is drawn as it came, unless the mask's request fails. Until then the next
// coarser ground stands there: a tile shown early would be a second, wrong ground before the right one.
constexpr double kWaitS = 10.0;
// Zoom 9, 8, 7: a pixel is land from this share of land on. By its middle a skerry coast lost its islands (Bergen 10 % of the land at zoom 7),
// which are narrower than a pixel; with these the land keeps its area within ~1 % of the tile.
constexpr float kLandShare[3] = {0.3f, 0.25f, 0.18f};
constexpr double kNorth = 0.2931;       // 59.5 N, as a share of the web-mercator square's height from its top
constexpr int kZoomOf[4] = {1, 3, 5, 6};        // the elevation's zoom index whose window mask layer j has
int layerOf(int k) { return k == 6 ? 3 : k / 2; }
int finer(int k) { return k == 6 ? 2 : 1 + k % 2; }     // mask pixels a pixel of zoom index k
constexpr int kMargin[7] = {64, 32, 16, 8, 8, 8, 8}, kCell[7] = {4, 4, 2, 1, 2, 2, 2};   // per zoom index: pixels read round the tile, pixels a cell
constexpr float kSeaM = 0.7f, kLandM = 1.3f;    // the least depth and height beside a shore: even about the bake's threshold (0.3 m)
int wrap(int a, int n) { return ((a % n) + n) % n; }

// The geoid over the ellipsoid (m; EGM96, NGA), 55 .. 90 N by 180 W .. 175 E in steps of 5 degrees: within 2 m (9 at the most).
constexpr int8_t kGeoid[8][72] = {
    {-1, 5, 9, 16, 17, 10, 11, 6, 0, -7, -7, -10, -15, -19, -25, -29, -33, -40, -45, -46, -44, -37, -26, -16, -8, 13, 25, 39, 50, 60, 60, 61, 61, 58, 58, 55, 46, 41, 40, 34, 27, 24, 19, 16, 11, 6, 2, -6, -10, -20, -26, -33, -36, -37, -38, -38, -40, -34, -30, -18, -9, 0, 9, 15, 16, 16, 19, 21, 22, 1, 5, -2},
    {0, 6, 9, 12, 15, 15, 13, 12, 11, 7, 0, -7, -16, -24, -31, -36, -42, -48, -47, -45, -42, -30, -23, -8, 5, 17, 29, 41, 49, 56, 64, 63, 61, 60, 55, 54, 48, 45, 40, 29, 19, 18, 16, 16, 11, 10, 6, 0, -4, -15, -21, -26, -31, -32, -34, -33, -34, -31, -28, -26, -17, -6, 1, 5, 12, 14, 16, 16, 14, 13, 9, -2},
    {5, 5, 4, 7, 9, 10, 11, 12, 11, 8, 2, -11, -16, -22, -28, -34, -40, -40, -37, -35, -32, -25, -13, -2, 16, 26, 33, 48, 44, 56, 59, 64, 67, 66, 60, 53, 51, 44, 40, 32, 25, 18, 18, 17, 13, 8, 6, 0, -1, -10, -14, -18, -20, -21, -23, -25, -24, -22, -19, -18, -17, -16, -4, 0, 4, 9, 7, 8, 10, 11, 9, 6},
    {3, 0, 1, 0, -1, 0, -1, -2, -3, -4, -8, -11, -15, -18, -25, -28, -28, -26, -26, -22, -18, -8, 3, 10, 23, 28, 30, 39, 46, 54, 57, 58, 60, 59, 56, 51, 49, 45, 42, 38, 30, 24, 20, 15, 11, 7, 3, -1, -3, -7, -9, -10, -13, -14, -13, -14, -15, -13, -9, -11, -9, -10, -6, -3, -1, 0, 2, 2, 3, 4, 4, 4},
    {2, 2, 3, 0, -2, -5, -4, -4, -7, -9, -4, -10, -12, -11, -13, -14, -11, -7, -4, 2, 6, 14, 18, 18, 19, 25, 32, 35, 37, 41, 45, 46, 44, 46, 46, 45, 44, 44, 41, 40, 31, 26, 21, 17, 12, 8, 4, 2, 1, -3, -5, -6, -7, -7, -7, -9, -9, -9, -6, -5, -4, -2, -2, -1, 0, 1, 1, 1, 2, 2, 3, 2},
    {4, 4, 3, 2, 1, 0, 0, -1, -2, -2, -3, -2, -1, 3, 4, 2, 3, 8, 11, 8, 15, 13, 7, 11, 18, 24, 28, 31, 34, 37, 36, 33, 32, 31, 32, 34, 34, 35, 35, 33, 30, 27, 24, 22, 18, 16, 13, 11, 9, 7, 4, 4, 2, 1, 2, 2, 2, 2, 0, -1, -1, 0, -1, -1, 0, 2, 3, 2, 1, 1, 2, 2},
    {8, 9, 9, 10, 10, 10, 10, 10, 11, 11, 11, 12, 13, 13, 14, 14, 15, 16, 16, 17, 18, 19, 20, 21, 22, 22, 21, 21, 22, 24, 24, 25, 26, 26, 25, 25, 25, 25, 25, 25, 24, 24, 23, 21, 20, 19, 18, 17, 16, 15, 14, 14, 13, 13, 12, 12, 12, 11, 11, 10, 9, 9, 8, 7, 9, 9, 7, 7, 6, 6, 7, 7},
    {14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14}
};
float geoidM(double latDeg, double lonDeg)
{
    const double y = std::clamp((latDeg - 55.0) / 5.0, 0.0, 6.999), x = std::fmod(lonDeg + 540.0, 360.0) / 5.0;
    const int j = (int)y, i = (int)x % 72, i1 = (i + 1) % 72;
    const double fy = y - j, fx = x - std::floor(x);
    return (float)((kGeoid[j][i] * (1 - fx) + kGeoid[j][i1] * fx) * (1 - fy) + (kGeoid[j + 1][i] * (1 - fx) + kGeoid[j + 1][i1] * fx) * fy);
}
// The mean of (2 r + 1)^2 cells, the border's repeated (plain sums, not running ones: the weights span ten orders of magnitude).
void box(std::vector<float> &a, std::vector<float> &t, int g, int r)
{
    t.assign(a.size(), 0.0f);
    const float w = 1.0f / (float)(2 * r + 1);
    std::array<float, kTile + 2 * 16 + 16> row{};
    for (int y = 0; y < g; ++y)
    {
        const float *p = &a[(size_t)y * g];
        float *q = &t[(size_t)y * g];
        for (int x = -r; x < g + r; ++x) row[(size_t)(x + r)] = p[std::clamp(x, 0, g - 1)] * w;
        for (int d = 0; d <= 2 * r; ++d)
            for (int x = 0; x < g; ++x) q[x] += row[(size_t)(x + d)];
    }
    std::fill(a.begin(), a.end(), 0.0f);
    for (int y = 0; y < g; ++y)
        for (int d = -r; d <= r; ++d)
        {
            const float *p = &t[(size_t)std::clamp(y + d, 0, g - 1) * g];
            float *q = &a[(size_t)y * g];
            for (int x = 0; x < g; ++x) q[x] += p[x] * w;
        }
}
}

// (A tile of zoom 9 and coarser that reaches south of the line stays as it is: at zoom 7 that is a degree.)
bool SatelliteSim::wmNorth(int k, int y) const { return (double)(k > 3 ? y + 1 : y) < kNorth * (double)(1 << (kTsZoomMax - k)); }

const SatelliteSim::WmSlot *SatelliteSim::wmHeld(int j, int x, int y) const
{
    const WmSlot &s = wmSlots[j][wrap(y, kTsTiles) * kTsTiles + wrap(x, kTsTiles)];
    return s.ready && !s.none && s.x == x && s.y == y ? &s : nullptr;
}

// Elevation tile (x, y) of zoom index k with the real shore, from what is held of it, its neighbours and their masks. False: no sea near it.
bool SatelliteSim::wmFix(int k, int x, int y, std::vector<float> &out) const
{
    const int M = kMargin[k], c = kCell[k], n = kTile + 2 * M, g = n / c, j = layerOf(k), f = finer(k);
    static thread_local std::vector<float> h, a, b, t, d, off;
    static thread_local std::vector<uint8_t> cl, sea;   // cl: 0 land, 1 sea, 3 river, 255 not known
    cl.assign((size_t)n * n, 255);
    const int X0 = x * kTile - M, Y0 = y * kTile - M;
    bool any = false;
    // The masks: a raster pixel is one of zoom 13's (11's), or 2 x 2 are one of zoom 12's (10's).
    for (int my = (int)std::floor((double)Y0 * f / kSide); my * kSide < (Y0 + n) * f; ++my)
        for (int mx = (int)std::floor((double)X0 * f / kSide); mx * kSide < (X0 + n) * f; ++mx)
        {
            const WmSlot *s = wmHeld(j, mx, my);
            if (!s) continue;
            const int ax = std::max(mx * kSide / f, X0), ay = std::max(my * kSide / f, Y0), ex = std::min((mx + 1) * kSide / f, X0 + n), ey = std::min((my + 1) * kSide / f, Y0 + n);
            for (int py = ay; py < ey; ++py)
                for (int px = ax; px < ex; ++px)
                {
                    uint8_t v = s->all;
                    if (j > 1)
                    {
                        int sea = (v & 127) * f * f;
                        if (!s->px.empty())
                        {
                            const uint8_t *p = &s->px[(size_t)(py * f - my * kSide) * kSide + (px * f - mx * kSide)];
                            v = p[0];
                            sea = f == 1 ? p[0] & 127 : (p[0] & 127) + (p[1] & 127) + (p[kSide] & 127) + (p[kSide + 1] & 127);
                        }
                        v = (float)sea > (1.0f - kLandShare[k - 4]) * (float)(16 * f * f) ? 1 : (v & 128) ? 3 : 0;
                    }
                    else if (!s->px.empty())
                    {
                        const uint8_t *p = &s->px[(size_t)(py * f - my * kSide) * kSide + (px * f - mx * kSide)];
                        v = f == 1 ? p[0] : (p[0] == 1) + (p[1] == 1) + (p[kSide] == 1) + (p[kSide + 1] == 1) >= 2 ? 1 : p[0] == 3 ? 3 : 0;
                    }
                    cl[(size_t)(py - Y0) * n + (px - X0)] = v;
                    any = any || v == 1;
                }
        }
    if (!any) return false;
    if (k == 0)
    {
        // Near the eye the land is a pixel wider (8 m at Nuuk): the quays and the roads along them stand on OSM's shoreline and past it.
        sea.assign((size_t)n * n, 0);       // (land within a pixel along the row)
        for (int py = 0; py < n; ++py)
            for (int px = 1; px < n - 1; ++px)
            {
                const uint8_t *c3 = &cl[(size_t)py * n + px];
                sea[(size_t)py * n + px] = (uint8_t)((c3[-1] == 0) | (c3[0] == 0) | (c3[1] == 0));
            }
        for (int py = 1; py < n - 1; ++py)
            for (int px = 1; px < n - 1; ++px)
            {
                const uint8_t *l = &sea[(size_t)py * n + px];
                uint8_t &v = cl[(size_t)py * n + px];
                v = (uint8_t)(v == 1 && (l[-n] | l[0] | l[n]) ? 0 : v);
            }
    }
    h.assign((size_t)n * n, 0.0f);
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const TsSlot &s = tsSlots[k][wrap(y + dy, kTsTiles) * kTsTiles + wrap(x + dx, kTsTiles)];
            const bool here = s.ready && s.x == x + dx && s.y == y + dy;
            const int ax = std::max(M + dx * kTile, 0), ay = std::max(M + dy * kTile, 0), ex = std::min(M + (dx + 1) * kTile, n), ey = std::min(M + (dy + 1) * kTile, n);
            for (int py = ay; py < ey; ++py)
                for (int px = ax; px < ex; ++px)
                    if (here) h[(size_t)py * n + px] = s.raw((size_t)(py - M - dy * kTile) * kTile + (px - M - dx * kTile));
                    else if (cl[(size_t)py * n + px] != 1) cl[(size_t)py * n + px] = 255;
        }
    // How far the land at the shore stands off the sea: the low end of its heights there, no further than the geoid is off the ellipsoid.
    const double tiles = (double)(1 << (kTsZoomMax - k));
    const auto geo = [&](int px, int py) {
        return geoidM(glm::degrees(std::atan(std::sinh(glm::pi<double>() * (1.0 - 2.0 * ((double)Y0 + py) / kTile / tiles)))), ((double)X0 + px) / kTile / tiles * 360.0 - 180.0);
    };
    const float g00 = geo(0, 0), g10 = geo(n, 0), g01 = geo(0, n), g11 = geo(n, n);
    sea.assign((size_t)g * g, 0);
    for (int py = 0; py < n; ++py)
        for (int px = 0; px < n; ++px)
            if (cl[(size_t)py * n + px] == 1) sea[(size_t)(py / c) * g + px / c] = 1;
    a.assign((size_t)g * g, 0.0f), b.assign((size_t)g * g, 0.0f), d.assign((size_t)g * g, 1e9f), off.resize((size_t)g * g);
    for (int cy = 0; cy < g; ++cy)
        for (int cx = 0; cx < g; ++cx)
        {
            if (sea[(size_t)cy * g + cx]) d[(size_t)cy * g + cx] = 0.0f;
            bool near = false;
            for (int q = 0; q < 9 && !near; ++q)
                near = sea[(size_t)std::clamp(cy + q / 3 - 1, 0, g - 1) * g + std::clamp(cx + q % 3 - 1, 0, g - 1)] != 0;
            if (!near) continue;
            const float u = ((float)cx + 0.5f) / (float)g, v = ((float)cy + 0.5f) / (float)g;
            const float N = (g00 * (1 - u) + g10 * u) * (1 - v) + (g01 * (1 - u) + g11 * u) * v;
            for (int q = 0; q < c * c; ++q)
            {
                const size_t i = (size_t)(cy * c + q / c) * n + (size_t)(cx * c + q % c);
                if (cl[i] == 1 || cl[i] == 255) continue;
                const float hc = std::clamp(h[i], std::min(N, 0.0f), std::max(N, 0.0f)), w = std::exp(-hc / 12.0f);
                a[(size_t)cy * g + cx] += w * hc, b[(size_t)cy * g + cx] += w;
            }
        }
    const int r = k == 0 ? 4 : k < 4 ? 2 : 1;
    for (int pass = 0; pass < 3; ++pass) box(a, t, g, r), box(b, t, g, r);
    // The distance to the sea, in cells (two sweeps).
    const auto reach = [&](int cx, int cy, int dx, int dy, float w) {
        if (cx + dx >= 0 && cx + dx < g && cy + dy >= 0 && cy + dy < g) d[(size_t)cy * g + cx] = std::min(d[(size_t)cy * g + cx], d[(size_t)(cy + dy) * g + cx + dx] + w);
    };
    for (int cy = 0; cy < g; ++cy)
        for (int cx = 0; cx < g; ++cx) reach(cx, cy, -1, 0, 1.0f), reach(cx, cy, 0, -1, 1.0f), reach(cx, cy, -1, -1, 1.414f), reach(cx, cy, 1, -1, 1.414f);
    for (int cy = g - 1; cy >= 0; --cy)
        for (int cx = g - 1; cx >= 0; --cx) reach(cx, cy, 1, 0, 1.0f), reach(cx, cy, 0, 1, 1.0f), reach(cx, cy, 1, 1, 1.414f), reach(cx, cy, -1, 1, 1.414f);
    const double lat = std::atan(std::sinh(glm::pi<double>() * (1.0 - 2.0 * (y + 0.5) / tiles)));
    const float cellM = (float)(glm::two_pi<double>() * 6371000.0 * std::cos(lat) / tiles / kTile) * (float)c;
    const float over = cellM * (float)(3 * r);      // it gives way over as far as `box` carried it (400 m at Nuuk), which is inside the margin: no seams
    for (size_t i = 0; i < off.size(); ++i)
        off[i] = b[i] > 1e-20f ? a[i] / b[i] * (1.0f - glm::smoothstep(0.0f, over, d[i] * cellM)) : 0.0f;
    // The land, on the tile and two pixels round it.
    const int P = kTile + 4;
    a.assign((size_t)P * P, 0.0f), b.assign((size_t)P * P, 0.0f);       // (its height where it is land, and whether it is)
    for (int py = 0; py < P; ++py)
        for (int px = 0; px < P; ++px)
        {
            const size_t i = (size_t)(py + M - 2) * n + (size_t)(px + M - 2);
            if (cl[i] == 1 || (cl[i] == 255 && (px < 2 || py < 2 || px >= P - 2 || py >= P - 2))) continue;
            const float u = std::clamp(((float)(px + M - 2) + 0.5f) / (float)c - 0.5f, 0.0f, (float)g - 1.001f), v = std::clamp(((float)(py + M - 2) + 0.5f) / (float)c - 0.5f, 0.0f, (float)g - 1.001f);
            const int cx = (int)u, cy = (int)v;
            const float fx = u - (float)cx, fy = v - (float)cy;
            const float *o = &off[(size_t)cy * g + cx];
            const float e = (o[0] * (1 - fx) + o[1] * fx) * (1 - fy) + (o[g] * (1 - fx) + o[g + 1] * fx) * fy;
            // (A river that the tiles have at the sea's level is the sea's.)
            a[(size_t)py * P + px] = cl[i] == 3 && h[i] < 0.3f ? -kSeaM : std::max(h[i] - e, kLandM);
            b[(size_t)py * P + px] = 1.0f;
        }
    // The sea as deep as the land beside it is high: whatever is interpolated between them, the zero stays on the shore.
    out.resize((size_t)kTile * kTile);
    for (int py = 0; py < kTile; ++py)
        for (int px = 0; px < kTile; ++px)
        {
            const size_t i = (size_t)(py + 2) * P + (size_t)(px + 2);
            float v = a[i];
            if (b[i] == 0.0f)
            {
                float s = 0.0f, m = 0.0f;
                for (int qy = -2; qy <= 2; ++qy)
                    for (int qx = -2; qx <= 2; ++qx)
                        s += std::min(a[i + (ptrdiff_t)qy * P + qx], 300.0f), m += b[i + (ptrdiff_t)qy * P + qx];
                v = -std::max(m > 0.0f ? s / m : 0.0f, kSeaM);
            }
            out[(size_t)py * kTile + px] = v;
        }
    return true;
}

// Once a frame from updateTerrainStream: the masks that arrived, then the elevation tiles whose turn it is, each sent by `send` as it is to be
// drawn (null: as it was sent, for the bake alone to look again). kMin = the finest zoom index the view reads, speed = the eye's (m/s).
void SatelliteSim::updateShoreMask(bool on, int kMin, double speed, double nowT, int most, const std::function<void(int, int, const float *)> &send)
{
    std::deque<WmTile> got;
    {
        std::lock_guard<std::mutex> lk(tsMutex);
        got.swap(wmOut);
    }
    for (WmTile &t : got)
    {
        --wmLoading;
        WmSlot &s = wmSlots[(t.id & 1023) / 64][(t.id & 1023) % 64];
        if (!t.ok && t.wait >= 0) stPatience.failed(t.id, kSerials, stSerial, nowT, t.wait);
        if (t.wait < 0) stPatience.came(t.id, kSerials);
        if (s.want != t.id) continue;
        s.want = -1;
        if (!t.ok)
        {
            ++wmFailed;
            s.failed(nowT, t.wait >= 0 ? stPatience.until : nowT + 20.0, stPatience.answers);
            continue;
        }
        s.fails = 0;
        s.x = s.wantX, s.y = s.wantY;
        s.ready = true, s.none = t.none, s.all = t.all, s.px = std::move(t.px);
        ++wmLoaded;
    }
    const auto inside = [&](int k, int x, int y) { return x >= tsWinX[k] && x < tsWinX[k] + kTsTiles && y >= tsWinY[k] && y < tsWinY[k] + kTsTiles && y >= 0; };
    // The elevation tiles, the nearest zooms first.
    for (int k = 0; k < kWmZooms; ++k)
        for (int si = 0; si < kTsTiles * kTsTiles; ++si)
        {
            TsSlot &s = tsSlots[k][si];
            if (!s.ready || !inside(k, s.x, s.y) || !wmNorth(k, s.y)) continue;
            const int j = layerOf(k), half = 3 - finer(k), mx = half == 2 ? s.x >> 1 : s.x, my = half == 2 ? s.y >> 1 : s.y;
            const bool mask = on && wmHeld(j, mx, my);
            const WmSlot &ms = wmSlots[j][wrap(my, kTsTiles) * kTsTiles + wrap(mx, kTsTiles)];
            const bool lost = (ms.fails > 0 && ms.failX == mx && ms.failY == my) || (ms.none && ms.x == mx && ms.y == my);     // (no mask to wait for)
            uint32_t key = 0;
            bool wait = false;
            if (mask)
                for (int q = 0; q < 9; ++q)
                {
                    const int x = s.x + q % 3 - 1, y = s.y + q / 3 - 1, qx = half == 2 ? x >> 1 : x, qy = half == 2 ? y >> 1 : y;
                    if (!inside(k, x, y) || tsBroken(k, x)) continue;
                    const TsSlot &e = tsSlots[k][wrap(y, kTsTiles) * kTsTiles + wrap(x, kTsTiles)];
                    if (e.ready && e.x == x && e.y == y) key |= 1u << q;
                    else wait = true;
                    if (wmHeld(j, qx, qy)) key |= 512u << q;
                    else if (inside(kZoomOf[j], qx, qy) && wmNorth(kZoomOf[j], qy)) wait = true;
                }
            if (mask && (key & ~s.key) != 0 && (!wait || nowT - s.born > kWaitS))
            {
                if (most <= 0) continue;
                FPROF_SCOPE("terrain.shore");
                --most;
                s.key = key;
                s.born = nowT;
                static thread_local std::vector<float> h;
                const bool sea = wmFix(k, s.x, s.y, h), first = !s.masked;
                if (!sea)
                {
                    // No sea here: the tile as it came. The bake's own guess ends all the same, where there is ground low enough for one.
                    s.masked = true, s.f.clear();
                    if (!s.sent)
                    {
                        h.resize(s.h.size());
                        for (size_t p = 0; p < h.size(); ++p) h[p] = s.raw(p);
                        s.sent = true;
                        send(k, si, h.data());
                    }
                    else if (first && s.base < 15.0f) send(k, si, nullptr);
                    continue;
                }
                float most_ = first || s.f.empty() ? 1e9f : 0.0f;
                for (size_t p = 0; p < h.size() && most_ < 0.25f; ++p) most_ = std::max(most_, std::abs(h[p] - s.at(p)));
                if (most_ < 0.25f) continue;
                s.pack(h.data(), h.size(), s.f, s.fBase, s.fStep);
                s.masked = s.sent = true;
                ++wmFixed;
                send(k, si, h.data());
            }
            else if (!s.sent && (!on || lost || nowT - s.born > kWaitS))
            {
                static thread_local std::vector<float> h;
                h.resize(s.h.size());
                for (size_t p = 0; p < h.size(); ++p) h[p] = s.raw(p);
                s.sent = true;
                send(k, si, h.data());
            }
        }
    // What to ask for: near before far, zoom 10 first, then 12, then what is only read far off or from high up.
    struct Cand { double key; int j, x, y; };
    std::vector<Cand> want;
    wmMissing = 0;
    for (int j = 0; on && j < 4; ++j)
    {
        const int k = kZoomOf[j];
        if (kMin > k || speed > 1.5 * kTile * (6371000.0 * std::cos(glm::radians(60.0)) / tsPixelsPerRad(k))) continue;    // (crossed faster than they come)
        for (int i = 0; i < kTsTiles * kTsTiles; ++i)
        {
            const int x = tsWinX[k] + i % kTsTiles, y = tsWinY[k] + i / kTsTiles;
            if (y < 0 || !wmNorth(k, y)) continue;
            const WmSlot &s = wmSlots[j][wrap(y, kTsTiles) * kTsTiles + wrap(x, kTsTiles)];
            if (s.ready && s.x == x && s.y == y) continue;
            ++wmMissing;
            if ((s.want >= 0 && s.wantX == x && s.wantY == y) || s.waits(x, y, nowT)) continue;
            const double dx = i % kTsTiles + 0.5 - 0.5 * kTsTiles, dy = i / kTsTiles + 0.5 - 0.5 * kTsTiles;
            want.push_back({std::sqrt(dx * dx + dy * dy) + (j == 1 ? 0.0 : j == 0 ? 1.0 : (double)j), j, x, y});
        }
    }
    const int room = stPatience.room(nowT, kInFlight - wmLoading);
    std::sort(want.begin(), want.end(), [](const Cand &a, const Cand &b) { return a.key < b.key; });
    for (int i = 0; i < room && i < (int)want.size(); ++i)
    {
        const Cand &c = want[i];
        const int si = wrap(c.y, kTsTiles) * kTsTiles + wrap(c.x, kTsTiles), z = kTsZoomMax - kZoomOf[c.j];
        WmSlot &s = wmSlots[c.j][si];
        stSerial = (stSerial + 1) & (kSerials - 1);
        s.want = kWmIdBase + (stSerial << 10 | (c.j * 64 + si));
        s.wantX = c.x, s.wantY = c.y;
        web_tile_request(2, s.want, z, wrap(c.x, 1 << z), c.y);
        stPatience.ask(nowT);
        ++wmLoading;
    }
}

#endif
