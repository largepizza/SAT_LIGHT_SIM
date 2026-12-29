// Cars on the real streets by night (docs/subsystems/terrain.md "Cars"; shaders/road_cars.vert). Where a car is follows from the simulated
// time alone: every run of road has its own endless timetable a direction, one car a slot, some of them left out. Nothing is kept from
// frame to frame, so a pause stops them, time runs either way, and the same time and place give the same picture.
#include "SatelliteSim.h"
#include "../Phone.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp
#else
static int vkwReady(VkPipeline p) { return p != VK_NULL_HANDLE; }
#endif

namespace
{
uint32_t mix32(uint32_t k)
{
    k ^= k >> 16, k *= 0x85ebca6bu, k ^= k >> 13, k *= 0xc2b2ae35u;
    return k ^ (k >> 16);
}
float unit(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }
float ss(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// By class (kRoads): cars a metre and direction at the evening's busiest, their speed (m/s), how much it differs, lanes a direction
// where the road is one way and where it is not, the middle of the first one from the road's middle (m).
struct Flow { float dens, v, spread; int lanes, both; float off; };
constexpr Flow kFlow[cars::kClasses] = {{14e-3f, 29.0f, 0.16f, 3, 2, 1.9f}, {11e-3f, 25.0f, 0.14f, 2, 2, 1.9f}, {7e-3f, 16.5f, 0.05f, 2, 1, 2.6f},
                                        {4.5e-3f, 14.5f, 0.05f, 2, 1, 2.4f}, {2e-3f, 12.5f, 0.04f, 1, 1, 2.0f}, {0.15e-3f, 8.5f, 0.03f, 1, 1, 1.6f}};
constexpr float kLaneM = 3.4f, kEndM = 35.0f;
constexpr int kGroup = 5;            // slots that share their density: groups and gaps
// The traffic by the hour of the Sun's day, of the evening's busiest.
float hourly(double h)
{
    static constexpr float k[25] = {0.16f, 0.10f, 0.07f, 0.05f, 0.08f, 0.22f, 0.55f, 0.95f, 0.95f, 0.75f, 0.70f, 0.72f, 0.78f, 0.78f, 0.82f, 0.92f, 1.0f, 1.0f, 0.85f, 0.62f, 0.48f, 0.40f, 0.32f, 0.23f, 0.16f};
    const int i = std::clamp((int)h, 0, 23);
    return k[i] + (k[i + 1] - k[i]) * (float)(h - i);
}
} // namespace

// Where they drive on the left: boxes, the first that holds the place decides. Coarse at some land borders.
bool cars::leftHand(double lat, double lon)
{
    struct Box { float s, n, w, e; bool left; };
    static constexpr Box k[] = {
        {49.8f, 61.0f, -11.0f, 1.9f, true},                                         // Britain, Ireland
        {35.7f, 36.2f, 14.1f, 14.7f, true}, {34.5f, 35.8f, 32.2f, 34.7f, true},     // Malta, Cyprus
        {30.5f, 46.0f, 129.4f, 146.5f, true}, {24.0f, 30.5f, 122.9f, 131.5f, true}, // Japan
        {22.1f, 22.57f, 113.5f, 114.5f, true},                                      // Hong Kong
        {30.6f, 38.0f, 60.0f, 70.4f, false}, {30.5f, 36.0f, 80.5f, 98.0f, false}, {28.2f, 30.5f, 86.0f, 98.0f, false}, {9.0f, 24.0f, 93.5f, 97.4f, false}, // Afghanistan, Tibet, Myanmar
        {5.0f, 37.0f, 61.0f, 97.4f, true},                                          // Pakistan to Bangladesh, Sri Lanka
        {5.6f, 20.4f, 97.4f, 102.4f, true}, {14.4f, 17.6f, 102.4f, 105.3f, true},   // Thailand
        {-11.5f, 7.4f, 95.0f, 119.4f, true}, {-12.0f, 4.6f, 119.4f, 156.0f, true},  // Malaysia, Singapore, Indonesia, New Guinea
        {-44.5f, -10.0f, 112.0f, 155.0f, true}, {-48.0f, -34.0f, 166.0f, 179.0f, true}, // Australia, New Zealand
        {-4.6f, -1.0f, 28.8f, 30.8f, false}, {-8.3f, 4.3f, 29.6f, 41.9f, true}, {-17.5f, -8.3f, 24.0f, 41.0f, true}, {-35.5f, -17.4f, 11.7f, 41.0f, true}, // Rwanda, Burundi; Africa's east and south
        {-21.0f, -19.8f, 57.0f, 58.0f, true},                                       // Mauritius
        {17.6f, 18.6f, -78.5f, -76.1f, true}, {10.0f, 11.4f, -62.0f, -60.4f, true}, {13.0f, 13.4f, -59.7f, -59.4f, true}, {1.8f, 8.6f, -61.4f, -54.0f, true}, {23.4f, 27.3f, -79.0f, -72.7f, true}, // Jamaica, Trinidad, Barbados, Guyana, Suriname, the Bahamas
    };
    for (const Box &b : k)
        if (lat >= b.s && lat <= b.n && lon >= b.w && lon <= b.e) return b.left;
    return false;
}

// The lines are cut at every crossing and bridge. Where two of one class meet end to end within 35 degrees they are one run.
void cars::build(Tile &out, const std::vector<Line> &lines, float tileM, int tx, int ty, const std::function<float(float, float)> &town)
{
    out.pt.clear(), out.path.clear();
    struct End { uint64_t key; int id; float dx, dy; };     // id = line x 2 + 1 at its end; the way into it from there
    static thread_local std::vector<End> ends;
    static thread_local std::vector<int> link;
    static thread_local std::vector<uint8_t> done;
    const int N = (int)lines.size();
    ends.clear(), link.assign((size_t)N * 2, -1), done.assign((size_t)N, 0);
    const auto q = [](float v) { return (uint64_t)(std::lround(v * 4096.0f) + 1024) & 0x3FFF; };
    for (int i = 0; i < N; ++i)
        for (int e = 0; e < 2; ++e)
        {
            const Line &l = lines[(size_t)i];
            const float *a = l.xy + (e ? 2 * (l.n - 1) : 0);
            float dx = 0.0f, dy = 0.0f;
            for (int k = 1; k < l.n && dx * dx + dy * dy < 1e-6f; ++k)      // (~2 m)
            {
                const float *b = l.xy + 2 * (e ? l.n - 1 - k : k);
                dx = b[0] - a[0], dy = b[1] - a[1];
            }
            const float d = std::max(std::sqrt(dx * dx + dy * dy), 1e-9f);
            ends.push_back({q(a[0]) << 24 | q(a[1]) << 8 | (uint64_t)(l.cls * 4 + (l.ramp ? 2 : 0) + (l.way ? 1 : 0)), i * 2 + e, dx / d, dy / d});
        }
    std::sort(ends.begin(), ends.end(), [](const End &a, const End &b) { return a.key != b.key ? a.key < b.key : a.id < b.id; });
    // (which end of a one-way line its cars come out of)
    const auto leaves = [&](int id) { return ((id & 1) != 0) == (lines[(size_t)id / 2].way > 0); };
    for (size_t i = 0; i < ends.size();)
    {
        size_t j = i + 1;
        while (j < ends.size() && ends[j].key == ends[i].key) ++j;
        while (j - i > 1)
        {
            float best = 0.82f;
            size_t A = 0, B = 0;
            for (size_t a = i; a < j; ++a)
                for (size_t b = a + 1; b < j; ++b)
                {
                    if (link[(size_t)ends[a].id] >= 0 || link[(size_t)ends[b].id] >= 0 || ends[a].id / 2 == ends[b].id / 2) continue;
                    if (lines[(size_t)ends[a].id / 2].way && leaves(ends[a].id) == leaves(ends[b].id)) continue;
                    const float c = -(ends[a].dx * ends[b].dx + ends[a].dy * ends[b].dy);
                    if (c > best) best = c, A = a, B = b;
                }
            if (A == B) break;
            link[(size_t)ends[A].id] = ends[B].id, link[(size_t)ends[B].id] = ends[A].id;
        }
        i = j;
    }
    const auto run = [&](int from) {         // from = the end it starts at
        Path p;
        const Line &l0 = lines[(size_t)from / 2];
        p.first = (uint32_t)out.pt.size();
        p.cls = (uint8_t)l0.cls, p.ramp = (uint8_t)(l0.ramp != 0), p.oneWay = l0.way != 0;
        p.x0 = p.y0 = 1e9f, p.x1 = p.y1 = -1e9f;
        for (int id = from; id >= 0 && !done[(size_t)id / 2];)
        {
            const Line &l = lines[(size_t)id / 2];
            done[(size_t)id / 2] = 1;
            const bool back = (id & 1) != 0;
            const size_t in = out.pt.size();
            for (int k = 0; k < l.n; ++k)
            {
                const float *a = l.xy + 2 * (back ? l.n - 1 - k : k);
                float s = 0.0f;
                if (out.pt.size() > p.first)
                {
                    const float dx = a[0] - out.pt.back().x, dy = a[1] - out.pt.back().y, d = std::sqrt(dx * dx + dy * dy) * tileM;
                    if (d < 0.3f) continue;
                    s = out.pt.back().s + d;
                }
                out.pt.push_back({a[0], a[1], s, l.under ? 1.0f : 0.0f});
                p.x0 = std::min(p.x0, a[0]), p.x1 = std::max(p.x1, a[0]), p.y0 = std::min(p.y0, a[1]), p.y1 = std::max(p.y1, a[1]);
            }
            if (l.under && out.pt.size() > in)               // (its mouths: they go in and come out over 8 m)
            {
                const auto part = [](Pt a, const Pt &b) {
                    const float u = std::min(8.0f / std::max(std::abs(b.s - a.s), 1e-3f), 0.45f);
                    return Pt{a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u, a.s + (b.s - a.s) * u, 1.0f};
                };
                if (const size_t z = out.pt.size() - 1; z > p.first)
                {
                    const Pt mouth = out.pt[z];
                    out.pt[z] = part(mouth, out.pt[z - 1]);
                    out.pt.push_back({mouth.x, mouth.y, mouth.s, 0.0f});
                }
                const size_t f = in > p.first ? in - 1 : in; // (the point it shares with the line before it, or its own first)
                out.pt[f].under = 0.0f;
                if (f + 1 < out.pt.size()) out.pt.insert(out.pt.begin() + (long)f + 1, part(out.pt[f], out.pt[f + 1]));
            }
            id = link[(size_t)(id ^ 1)];
        }
        p.n = (uint32_t)out.pt.size() - p.first;
        const Pt a = out.pt[p.first], b = out.pt.back(), m = out.pt[p.first + p.n / 2];
        p.len = b.s;
        const auto out01 = [](const Pt &v) { return v.x < 0.0f || v.y < 0.0f || v.x > 1.0f || v.y > 1.0f; };
        p.open = (uint8_t)((out01(a) ? 1 : 0) | (out01(b) ? 2 : 0));
        // (a run of a few metres, a dead end: nobody drives there)
        if (p.n < 2 || p.len < (p.open ? 40.0f : p.cls == kClasses - 1 ? 150.0f : 60.0f))
        {
            out.pt.resize(p.first);
            return;
        }
        p.town = town(std::clamp(m.x, 0.0f, 1.0f), std::clamp(m.y, 0.0f, 1.0f));
        p.seed = mix32((uint32_t)tx * 0x9E3779B1u ^ mix32((uint32_t)ty * 0x85EBCA6Bu ^ (uint32_t)(q(a.x) << 14 | q(a.y)) ^ (uint32_t)p.cls << 28));
        out.path.push_back(p);
    };
    for (int i = 0; i < 2 * N; ++i)
        if (!done[(size_t)i / 2] && link[(size_t)i] < 0 && (!lines[(size_t)i / 2].way || !leaves(i))) run(i);
    for (int i = 0; i < N; ++i)              // (rings)
        if (!done[(size_t)i]) run(2 * i + (lines[(size_t)i].way < 0 ? 1 : 0));
    out.pt.shrink_to_fit(), out.path.shrink_to_fit();
}

// The place S metres along a run and the way it goes there (dx east, dy north), in units of the tile: the mean over kTurnM to both sides, so
// a car goes round the map's corners. On the line itself it turned at once at each point, and its lane jumped sideways with it.
void cars::at(const Pt *pt, uint32_t n, float S, float &x, float &y, float &dx, float &dy, float &under)
{
    constexpr float kTurnM = 12.0f;
    const float R = std::clamp(std::min(S, pt[n - 1].s - S), 0.5f, kTurnM), s0 = S - R, s1 = S + R;
    const Pt *b = std::upper_bound(pt + 1, pt + n - 1, s0, [](float v, const Pt &q) { return v < q.s; });
    const auto on = [&](float s) {
        const Pt &a = b[-1];
        const float u = (s - a.s) / std::max(b->s - a.s, 1e-3f);
        return Pt{a.x + (b->x - a.x) * u, a.y + (b->y - a.y) * u, s, a.under + (b->under - a.under) * u};
    };
    Pt a = on(s0);
    const Pt first = a;
    x = y = under = 0.0f;
    for (;;)
    {
        const bool last = b->s >= s1 || b == pt + n - 1;
        const Pt e = last ? on(s1) : *b;
        const float w = (e.s - a.s) / (4.0f * R);
        x += (a.x + e.x) * w, y += (a.y + e.y) * w;
        if (S >= a.s && S <= e.s) under = a.under + (e.under - a.under) * (S - a.s) / std::max(e.s - a.s, 1e-3f);
        a = e;
        if (last) break;
        ++b;
    }
    dx = a.x - first.x, dy = first.y - a.y;
    const float l = std::max(std::sqrt(dx * dx + dy * dy), 1e-9f);
    dx /= l, dy /= l;
}

#if SAT_TERRAIN_STREAM

// The cars in the picture. After the streets have their tiles.
void SatelliteSim::recordRoadCars(VkCommandBuffer cmd, VulkanContext &ctx)
{
    (void)cmd;
    RoadCars &c = roadCars_;
    c.n = c.drawn = 0;
    const float night = 1.0f - ss(-0.10f, -0.01f, sunDirENU.w);
    const float agl = std::max(groundSpot_.height - groundSpot_.terrain, 2.0f), topM = phone::active() ? 1200.0f : 2500.0f;
    if (!roadCars || !streetsActive() || groundFlight_ != GroundFlight::None || stTileM <= 0.0 || night <= 0.0f || agl > topM || (debugDisableMask & (1u | 262144u)) != 0u)
        return;
    const auto clock0 = std::chrono::steady_clock::now();
    if (!c.mapped)
        createRoadCars(ctx);
    c.list.clear();
    const size_t most = phone::active() ? RoadCars::kPhone : RoadCars::kMost;
    // The near window reaches one tile and a half to every side.
    const float reach = std::min(phone::active() ? 1500.0f : 3000.0f, 1.45f * (float)stTileM), rT = reach / (float)stTileM;
    const float low = (1.0f - ss(0.6f * topM, topM, agl)) * night;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay, lon = std::atan2((double)obsDir.y, (double)obsDir.x);
    double hour = std::fmod(t / 3600.0 + 12.0 + lon * (12.0 / glm::pi<double>()), 24.0);
    if (hour < 0.0) hour += 24.0;
    // At a high rate a car would be somewhere else every frame: from 10x to 60x they give way to the even light of all that pass.
    const float rate = kTimeScales[std::clamp(timeScaleIdx, 0, kNumTimeScales - 1)], glow = ss(std::log(10.0f), std::log(60.0f), std::log(std::max(rate, 1.0f)));
    const float now = (float)glfwGetTime();
    const glm::mat3 V(camera.viewMatrix());
    const float tX = std::tan(glm::radians(camera.fovYDeg) * 0.5f) * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const auto shows = [&](float e, float n, float slack) {          // (left and right only: the ground may be higher than here)
        const glm::vec3 v = V * glm::vec3(e, n, -agl);
        const float up = std::abs(V[2][0]) + std::abs(V[2][2]) * tX; // (it moves by this for each metre the ground is off)
        return std::abs(v.x) < std::max(-v.z, 0.0f) * tX * 1.05f + slack + up * 0.1f * (std::abs(e) + std::abs(n));
    };
    const auto add = [&](float e, float n, float dx, float dy, float len, float bright, float kind) {
        if (c.list.size() < most) c.list.push_back({glm::vec4(e, n, dx, dy), glm::vec4(len, bright, kind, 0.0f)});
        else ++c.over;
    };
    c.over = 0;
    for (const StSlot &s : stSlots[kStLayers])
    {
        if (!s.ready || s.cars.path.empty()) continue;
        const float ox = (float)((double)s.x - stObsX), oy = (float)((double)s.y - stObsY);      // the tile's corner from here (tiles)
        if (ox > rT || oy > rT || ox + 1.0f < -rT || oy + 1.0f < -rT) continue;
        const float born = std::clamp((now - s.born) / 1.5f, 0.0f, 1.0f), M = (float)stTileM;
        // The tiles overlap by some 30 m: there a tile's cars fade out as the next one's fade in.
        const auto rim = [](float v) { return ss(-0.0125f, 0.0125f, std::min(v, 1.0f - v)); };
        for (const cars::Path &p : s.cars.path)
        {
            if (ox + p.x0 > rT || oy + p.y0 > rT || ox + p.x1 < -rT || oy + p.y1 < -rT) continue;
            const Flow &f = kFlow[p.cls];
            const bool side = p.cls >= cars::kClasses - 2;
            const float v0 = p.ramp ? 14.0f : f.v, dens = f.dens * (p.ramp ? 0.3f : 1.0f) * (0.4f + 0.6f * p.town), late = side ? 1.0f - 0.5f * (hour > 12.0 ? ss(21.5f, 22.5f, (float)hour) : 1.0f - ss(5.0f, 6.0f, (float)hour)) : 1.0f;
            const cars::Pt *pt = s.cars.pt.data() + p.first;
            const auto end = [&](float at) {
                return ((p.open & 1) ? 1.0f : ss(0.0f, kEndM, at)) * ((p.open & 2) ? 1.0f : ss(0.0f, kEndM, p.len - at));
            };
            for (int dir = 0; dir < (p.oneWay ? 1 : 2); ++dir)
            {
                const int lanes = p.ramp ? 1 : p.oneWay ? f.lanes : f.both;
                const float hand = s.cars.left ? -1.0f : 1.0f;
                const auto laneOff = [&](int i) { return p.oneWay ? ((float)i - 0.5f * (float)(lanes - 1)) * kLaneM : hand * (f.off + (float)i * kLaneM); };
                if (glow < 1.0f)
                {
                    const double Ts = 1.0 / ((double)dens * v0), tk0 = t - p.len / (v0 * (1.0 - 0.5 * f.spread));
                    const uint32_t seed = mix32(p.seed + (uint32_t)dir * 7919u);
                    const double phase = unit(seed) * kGroup;
                    const int64_t g0 = (int64_t)std::floor((tk0 / Ts + phase) / kGroup) - 1, g1 = (int64_t)std::floor((t / Ts + phase) / kGroup) + 1;
                    for (int64_t g = g0; g <= g1; ++g)
                    {
                        const uint32_t hg = mix32(seed ^ mix32((uint32_t)g));
                        const float pres = hourly(hour) * late * (0.3f + 1.4f * unit(hg));
                        for (int i = 0; i < kGroup; ++i)
                        {
                            const uint32_t h = mix32(hg + (uint32_t)i * 0x9E3779B9u), h1 = mix32(h ^ 0xA5A5u), h2 = mix32(h ^ 0x5A5A5u);
                            const float with = std::clamp((pres - unit(h)) * 12.0f, 0.0f, 1.0f);     // (the hour changes: they fade, too)
                            if (with <= 0.0f) continue;
                            const double in = 0.5 + 0.7 * (((double)i + 0.15 + 0.7 * unit(h1)) / kGroup - 0.5);
                            const float v = v0 * (1.0f + f.spread * (unit(h2) - 0.5f));
                            const double at = (t - (((double)g + in) * kGroup - phase) * Ts) * v;
                            if (at < 0.0 || at > p.len) continue;
                            const float S = dir ? p.len - (float)at : (float)at;
                            float X, Y, dx, dy, under;
                            cars::at(pt, p.n, S, X, Y, dx, dy, under);
                            if (dir) dx = -dx, dy = -dy;
                            const float o = laneOff((int)(unit(mix32(h ^ 0x77u)) * (float)lanes));
                            const float e = (ox + X) * M + dy * o, n = -(oy + Y) * M - dx * o, r = std::sqrt(e * e + n * n);
                            const float w = with * end(S) * (1.0f - under) * rim(X) * rim(Y) * (1.0f - ss(0.7f * reach, reach, r)) * born * low * (1.0f - glow);
                            if (w > 0.004f && shows(e, n, 40.0f)) add(e, n, dx, dy, v * rate / 45.0f, w, 0.0f);
                        }
                    }
                }
                if (glow > 0.0f && !side)            // (a side street's one car an hour is no light)
                    for (uint32_t i = 0; i + 1 < p.n;)
                    {
                        uint32_t j = i + 1;
                        while (j + 1 < p.n && pt[j + 1].s - pt[i].s < 60.0f) ++j;
                        const cars::Pt &a = pt[i], &b = pt[j];
                        i = j;
                        const float L = b.s - a.s;
                        float dx = b.x - a.x, dy = a.y - b.y;
                        const float l = std::max(std::sqrt(dx * dx + dy * dy), 1e-9f) * (dir ? -1.0f : 1.0f);
                        dx /= l, dy /= l;
                        const float X = 0.5f * (a.x + b.x), Y = 0.5f * (a.y + b.y), o = p.oneWay ? 0.0f : laneOff(0);
                        const float e = (ox + X) * M + dy * o, n = -(oy + Y) * M - dx * o, r = std::sqrt(e * e + n * n);
                        const float w = hourly(hour) * dens * L * end(0.5f * (a.s + b.s)) * (1.0f - std::max(a.under, b.under)) * rim(X) * rim(Y) * (1.0f - ss(0.7f * reach, reach, r)) * born * low * glow;
                        if (w > 1e-4f && shows(e, n, 0.5f * L + 40.0f)) add(e, n, dx, dy, L, w, 1.0f);
                    }
            }
        }
    }
    c.n = (uint32_t)c.list.size();
    if (c.n)
    {
        std::memcpy(c.mapped, c.list.data(), sizeof(RoadCars::Car) * c.n);
        ctx.mirrorDirty(c.mapped, 0, sizeof(RoadCars::Car) * c.n);
    }
    c.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clock0).count();
}

void SatelliteSim::createRoadCars(VulkanContext &ctx)
{
    RoadCars &c = roadCars_;
    const VkDescriptorType T = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, U = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkShaderStageFlags vs = VK_SHADER_STAGE_VERTEX_BIT;
    const VkDescriptorSetLayoutBinding b[8] = {{0, T, 1, vs, nullptr}, {1, T, 1, vs, nullptr}, {2, U, 1, vs, nullptr}, {3, B, 1, vs, nullptr},
                                               {4, B, 1, vs, nullptr}, {5, T, 1, vs, nullptr}, {6, T, 1, vs, nullptr}, {7, T, 1, vs, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 8, li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &c.setLayout);
    const VkDescriptorPoolSize ps[3] = {{T, 5}, {U, 1}, {B, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1, pi.poolSizeCount = 3, pi.pPoolSizes = ps;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &c.pool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = c.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &c.setLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &c.set);
    const VkPushConstantRange pr{vs | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(RoadCars::Push)};
    const VkDescriptorSetLayout lays[2] = {c.setLayout, tcSetLayout};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2, pl.pSetLayouts = lays, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &c.layout);
    c.list.reserve(RoadCars::kMost);
    c.mapped = createMirrored(ctx, sizeof(RoadCars::Car) * (phone::active() ? RoadCars::kPhone : RoadCars::kMost), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, c.buf, c.mem, false, "roadCars");
}

// In the main pass, over the ground and under a phone's clouds.
void SatelliteSim::drawRoadCars(VkCommandBuffer cmd, VulkanContext &ctx)
{
    RoadCars &c = roadCars_;
    if (!c.n || !sceneDepthView || !tcSet)
        return;
    const VkExtent2D e = ctx.swapExtent;
    if (!c.pipe || c.size.width != e.width || c.size.height != e.height)
    {
        if (c.pipe)
            ctx.drainFrames(), vkDestroyPipeline(ctx.device, c.pipe, nullptr);
        c.pipe = phoneOverlay(ctx, "shaders/road_cars.frag.spv", c.layout, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, "shaders/road_cars.vert.spv");
        c.size = e;
    }
    if (!vkwReady(c.pipe))
        return;
    if (c.depthOf != sceneDepthView || c.cloudOf != cloudMarchTargetAView || c.elevOf != earthElevView)
    {
        if (c.depthOf)
            ctx.drainFrames();
        const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const VkDescriptorImageInfo ii[5] = {{earthElevSampler ? earthElevSampler : noiseSampler, earthElevView ? earthElevView : noiseTexView, read},
                                             {earthSpecSampler ? earthSpecSampler : noiseSampler, earthSpecView ? earthSpecView : noiseTexView, read},
                                             {sceneDepthSampler, sceneDepthView, read},
                                             {cloudMarchSampler, cloudMarchTargetAView, read},
                                             {cloudMarchSampler, cloudMarchTargetBView, read}};
        const VkDescriptorBufferInfo bi[3] = {{cloudParamsBuf, 0, sizeof(GpuCloudParams)}, {terrainFrameBuf, 0, VK_WHOLE_SIZE}, {c.buf, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[8];
        const uint32_t at[5] = {0, 1, 5, 6, 7};
        for (uint32_t i = 0; i < 5; ++i)
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c.set, at[i], 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii[i], nullptr, nullptr};
        for (uint32_t i = 0; i < 3; ++i)
            w[5 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c.set, 2 + i, 0, 1, i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi[i], nullptr};
        vkUpdateDescriptorSets(ctx.device, 8, w, 0, nullptr);
        c.depthOf = sceneDepthView, c.cloudOf = cloudMarchTargetAView, c.elevOf = earthElevView;
    }
    RoadCars::Push pc{};
    const float tanH = std::tan(0.5f * glm::radians(camera.fovYDeg));
    pc.skyView = camera.viewMatrix();
    pc.proj = glm::vec4((float)e.height / ((float)e.width * tanH), 1.0f / tanH, (float)e.width, (float)e.height);
    pc.obs = glm::vec4(obsDir, skyExposure());
    pc.tone = static_cast<const GpuCloudV2Params *>(cv2ParamsMapped)->tone;
    pc.look = glm::vec4(roadCarGain, phone::active() ? 0.0f : 1.0f, std::max((float)e.height / 1000.0f, 1.0f), 0.0f);
    const VkDescriptorSet sets[2] = {c.set, tcSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.layout, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, c.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    vkCmdDraw(cmd, 18, c.n, 0, 0);
    c.drawn = c.n;
}

void SatelliteSim::destroyRoadCars(VulkanContext &ctx)
{
    RoadCars &c = roadCars_;
    if (!c.setLayout)
        return;
    vkDestroyPipeline(ctx.device, c.pipe, nullptr);
    vkDestroyPipelineLayout(ctx.device, c.layout, nullptr);
    vkDestroyDescriptorPool(ctx.device, c.pool, nullptr);
    vkDestroyDescriptorSetLayout(ctx.device, c.setLayout, nullptr);
    if (c.mapped)
        destroyMirrored(ctx, c.buf, c.mem, c.mapped);
    c = {};
}

nlohmann::json SatelliteSim::roadCarsState() const
{
    size_t bytes = 0, runs = 0;
    for (const StSlot &s : stSlots[kStLayers]) bytes += s.cars.bytes(), runs += s.cars.path.size();
    return {{"on", roadCars}, {"listed", roadCars_.n}, {"drawn", roadCars_.drawn}, {"over_cap", roadCars_.over}, {"plan_ms", roadCars_.ms}, {"runs", runs}, {"runs_mb", (double)bytes / 1048576.0}};
}
#endif
