// Streamed elevation (docs/subsystems/terrain.md "Streamed elevation"; shaders/include/terrain_stream.glsl): real ground
// round the observer from public elevation tiles, baked into the terrain clipmap in place of the DEM and its procedural
// detail. This file owns the tiles: which are wanted, their arrival, decoding, the texture they live in, and which part
// of the clipmap each one changes. The browser build fetches them (web/vkwgpu/platform.cpp); without a source
// (SAT_TERRAIN_STREAM 0) every function here does nothing.
//
// kTsZooms zoom levels, 13 down to 7, each a window of kTsTiles x kTsTiles tiles centred on the observer in one layer of
// tsImg, a tile at its number mod kTsTiles: a moving observer replaces the rows that left. A full set is 252 tiles, ~30 MB
// in mountains and a few over the sea.
#include "Harness.h"
#include "SatelliteSim.h"
#include "../PhoneWork.h"
#include "../Phone.h"
#include "../TerrainNeedles.h"
#include "Log.h"

#include "stb_image.h"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <cstring>

#if SAT_TERRAIN_STREAM

namespace launchsim { double shoreDistNearCpu(double latDeg, double lonDeg, bool &lake); double shoreCoveM(const glm::dvec3 &u); }   // (SatelliteSimLaunches.cpp)
extern "C" void web_tile_request(int kind, int id, int z, int x, int y);   // kind 0 elevation, 1 ground colour, 2 streets (SatelliteSimGroundImagery.cpp)
extern "C" int web_tile_id();                       // the oldest arrival's id, -1 = none
extern "C" int web_tile_size();                     // its size, 0 = it failed
extern "C" int web_tile_wait();                     // a failed one: the seconds its server asks us to wait (Retry-After), 0 = not said
extern "C" void web_tile_take(unsigned char *to);   // its bytes, and on to the next

namespace
{
constexpr double kTwoPi = 6.283185307179586;
constexpr int kTile = 256;
// From 60 S on (this share of the web-mercator square's height) the tiles hold a coarse sea-floor model: no Hut Point, the
// ice shelves under the sea. The global map stands in there.
constexpr double kTsSouth = 0.7096;
constexpr int kInFlight = 16;
constexpr int kUploadsPerFrame = 12;
int wrap(int a, int n) { return ((a % n) + n) % n; }
// The zoom a clipmap level reads (terrain_stream.glsl tsSample's k0): m0 = zoom 13's metres a pixel at the observer.
int tsZoomFor(double texel, double m0) { return std::clamp((int)std::ceil(std::log2(0.9 * texel / m0)), 0, 6); }
}

double SatelliteSim::tsPixelsPerRad(int k) const { return (double)kTile * std::exp2((double)(kTsZoomMax - k)) / kTwoPi; }

void SatelliteSim::createTerrainStream(VulkanContext &ctx)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R32_SFLOAT;
    const uint32_t side = tcGroundHeld_ ? kTsTiles * kTile : 1;
    ci.extent = {side, side, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = kTsZooms;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, tsImg, tsMem);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = tsImg;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = VK_FORMAT_R32_SFLOAT;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, (uint32_t)kTsZooms};
    vkCreateImageView(ctx.device, &vi, nullptr, &tsView);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    tsBarrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    ctx.endOneTimeCommands(cmd);
    for (auto &z : tsSlots)
        for (TsSlot &s : z)
            s = TsSlot{};
    for (auto &z : wmSlots)
        for (WmSlot &s : z)
            s = WmSlot{};
    createGroundImagery(ctx);
    createStreets(ctx);
}

void SatelliteSim::destroyTerrainStream(VulkanContext &ctx)
{
    if (tsView) vkDestroyImageView(ctx.device, tsView, nullptr);
    if (tsImg) vkDestroyImage(ctx.device, tsImg, nullptr);
    if (tsMem) vmaFreeMem(ctx.device, tsMem, nullptr);
    tsView = VK_NULL_HANDLE;
    tsImg = VK_NULL_HANDLE;
    tsMem = VK_NULL_HANDLE;
    destroyGroundImagery(ctx);
    destroyRoadCars(ctx);
    destroyStreets(ctx);
}

void SatelliteSim::tsBarrier(VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = tsImg;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, (uint32_t)kTsZooms};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

// The decoder: PNG bytes in, heights out (terrarium: red x 256 + green + blue / 256 - 32768 m).
void SatelliteSim::tsDecodeLoop()
{
    for (;;)
    {
        TsBytes in;
        {
            std::unique_lock<std::mutex> lk(tsMutex);
            tsCv.wait(lk, [&] { return tsQuit || !tsIn.empty(); });
            if (tsQuit)
                return;
            in = tsIn.front();
            tsIn.pop_front();
        }
        phone::Working work(phone::Work::Tiles);
        if (in.id >= kWmIdBase)
        {
            WmTile w;
            w.wait = in.len > 0 ? -1 : in.wait;
            wmDecode(in, w);
            std::free(in.data);
            std::lock_guard<std::mutex> lk(tsMutex);
            wmOut.push_back(std::move(w));
            continue;
        }
        if (stIsStreets(in.id))
        {
            StTile t;
            t.wait = in.len > 0 ? -1 : in.wait;
            const double t0 = glfwGetTime();
            stDecode(in, t);
            std::free(in.data);
            std::lock_guard<std::mutex> lk(tsMutex);
            stDecodeMs = 1000.0 * (glfwGetTime() - t0);
            stOut.push_back(std::move(t));
            continue;
        }
        if (giIsImagery(in.id))
        {
            GiTile g;
            g.z = in.z, g.x = in.x, g.y = in.y, g.wait = in.len > 0 ? -1 : in.wait;
            const double t0 = glfwGetTime();
            giDecode(in, g);
            std::free(in.data);
            std::lock_guard<std::mutex> lk(tsMutex);
            giDecodeMs = 1000.0 * (glfwGetTime() - t0);
            giOut.push_back(std::move(g));
            continue;
        }
        TsTile out;
        out.id = in.id;
        int w = 0, h = 0, ch = 0;
        unsigned char *px = in.data ? stbi_load_from_memory(in.data, in.len, &w, &h, &ch, 3) : nullptr;
        if (px && w == kTile && h == kTile)
        {
            out.h.resize((size_t)kTile * kTile);
            for (int i = 0; i < kTile * kTile; ++i)
                out.h[i] = (float)px[3 * i] * 256.0f + (float)px[3 * i + 1] + (float)px[3 * i + 2] / 256.0f - 32768.0f;
            if (terrainDropNeedles(out.h.data(), kTile, in.z, in.y) > 0)
                ++tsNeedles_;
        }
        if (px)
            stbi_image_free(px);
        std::free(in.data);
        std::lock_guard<std::mutex> lk(tsMutex);
        tsOut.push_back(std::move(out));
    }
}

// The slot that holds tile (x, y) of zoom index k, or null when it is not held.
const SatelliteSim::TsSlot *SatelliteSim::tsHeld(int k, int x, int y) const
{
    const TsSlot &s = tsSlots[k][wrap(y, kTsTiles) * kTsTiles + wrap(x, kTsTiles)];
    return s.ready && s.x == x && s.y == y ? &s : nullptr;
}

// The tiles' height at a point, from the finest zoom held there, as terrain_stream.glsl's tsSample has it for the clipmap; false =
// none. North of 59.5 N a fine height that zoom 10 cannot hold is zoom 10's (ArcticDEM over water), and so is a lake's.
bool SatelliteSim::terrainStreamHeightM(double latDeg, double lonDeg, float &out) const
{
    if (!terrainStreamActive() || std::abs(latDeg) > 85.0)
        return false;
    TsGround g, r;
    if (!tsHeightFrom(0, latDeg, lonDeg, g))
        return false;
    out = g.h;
    constexpr int kRef = 3; // zoom 10 (kTsRefK)
    if (g.masked) g.h = std::max(g.h, -5.0f), out = g.h;    // (as deep as the bake has the sea)
    if (g.k >= kRef || !tsHeightFrom(kRef, latDeg, lonDeg, r) || r.k != kRef)
        return true;
    bool lake = false;
    const float seaM = (float)launchsim::shoreDistNearCpu(latDeg, lonDeg, lake);
    if (phone::active())
        lake = r.lo > 5.0f;     // (its water map here has no levels: what lies well over the sea)
    float shoreM = seaM;
    if (lake && std::abs(seaM) < 1120.0f && terrainDetailStrength > 0.0f)
    {
        const double la = glm::radians(latDeg), lo = glm::radians(lonDeg);
        shoreM += (float)launchsim::shoreCoveM({std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)});
    }
    float share = !lake ? 0.0f : glm::smoothstep(-300.0f, 0.0f, shoreM) * (1.0f - glm::smoothstep(0.0225f, 0.03f, r.slope));
    const bool alaska = std::remainder(lonDeg, 360.0) < -130.0;
    if (latDeg >= 59.5 && (!g.masked || (alaska && r.hi >= 1.5f && g.h > 0.3f)))
    {
        const float judge = alaska ? 1.0f : r.hi < 1.5f ? glm::smoothstep(0.0f, 500.0f, seaM) : 0.0f;
        const float lim = (r.hi < 1.5f ? 2.0f : 10.0f) + 0.5f * (r.hi - r.lo);
        share = std::max(share, judge * glm::smoothstep(lim, 2.0f * lim, std::max(g.h - r.hi, r.lo - g.h)));
    }
    out = glm::mix(g.h, r.h, share);
    if (g.masked && g.h > 0.3f) out = std::max(out, 0.6f);
    return true;
}
// The same from zoom index k0 on as the tiles have it (tsCubic: the B-spline of 16 pixels).
bool SatelliteSim::tsHeightFrom(int k0, double latDeg, double lonDeg, TsGround &out) const
{
    const double lon = glm::radians(lonDeg) + glm::pi<double>(), psi = std::asinh(std::tan(glm::radians(latDeg)));
    for (int k = k0; k < kTsZooms; ++k)
    {
        const double K = tsPixelsPerRad(k), n = K * kTwoPi;
        double X = lon * K - 0.5;
        const double Y = (glm::pi<double>() - psi) * K - 0.5;
        // The copy of the point nearest the window (its tiles run on across the date line).
        const double mid = ((double)tsWinX[k] + 0.5 * kTsTiles) * kTile;
        X -= std::round((X - mid) / n) * n;
        const int x = (int)std::floor(X), y = (int)std::floor(Y);
        float wx[4], wy[4], dx[4], dy[4];
        const auto weights = [](float f, float *w, float *d) {
            const float o = 1.0f - f, f2 = f * f, f3 = f2 * f;
            w[0] = o * o * o / 6.0f, w[1] = (3.0f * f3 - 6.0f * f2 + 4.0f) / 6.0f, w[2] = (-3.0f * f3 + 3.0f * f2 + 3.0f * f + 1.0f) / 6.0f, w[3] = f3 / 6.0f;
            d[0] = -0.5f * o * o, d[1] = 1.5f * f2 - 2.0f * f, d[2] = -1.5f * f2 + f + 0.5f, d[3] = 0.5f * f2;
        };
        weights((float)(X - x), wx, dx);
        weights((float)(Y - y), wy, dy);
        TsGround g;
        g.lo = 1e9f, g.hi = -1e9f;
        g.k = k;
        float gx = 0.0f, gy = 0.0f;
        bool ok = true;
        for (int i = 0; i < 16 && ok; ++i)
        {
            const int px = x - 1 + (i & 3), py = y - 1 + (i >> 2);
            const int tx = (int)std::floor((double)px / kTile), ty = (int)std::floor((double)py / kTile);
            const TsSlot *s = tsHeld(k, tx, ty);
            ok = s != nullptr && s->sent;
            if (!ok)
                break;
            const float v = s->at((size_t)(py - ty * kTile) * kTile + (size_t)(px - tx * kTile));
            if (i == 5)
                g.masked = s->masked;
            g.h += v * wx[i & 3] * wy[i >> 2];
            gx += v * dx[i & 3] * wy[i >> 2];
            gy += v * wx[i & 3] * dy[i >> 2];
            g.lo = std::min(g.lo, v), g.hi = std::max(g.hi, v);
        }
        if (!ok)
            continue;
        g.slope = std::sqrt(gx * gx + gy * gy) * (float)(K / (6371000.0 * std::max(std::cos(glm::radians(latDeg)), 0.02)));
        out = g;
        return true;
    }
    return false;
}

// The tile of zoom index k under the eye, as a real number (whole part = the tile, as the slots count them).
glm::dvec2 SatelliteSim::tsEyeTile(int k) const
{
    const double lon = glm::radians((double)obsLonDeg) + glm::pi<double>();
    const double psi = std::asinh(std::tan(glm::radians(std::clamp((double)obsLatDeg, -85.0, 85.0))));
    return glm::dvec2(lon, glm::pi<double>() - psi) * (tsPixelsPerRad(k) / kTile);
}

// While the ground is not held (groundWanted: Potato on a phone), once a frame: the heights under the eye alone, on the CPU, so that
// it stands on the real ground and not on the 18-km map's (173 m at San Francisco's shore). One tile of zoom 10 and a finer one,
// their neighbours when the eye is near an edge (up to 4 each): 0.1-0.8 MB, 128 KB of memory a tile. No image, nothing drawn.
void SatelliteSim::updateEyeGround(const glm::dvec3 &up)
{
    // What was asked for while the ground was held still arrives, and goes.
    auto gone = [&](int id) { --(id >= kWmIdBase ? wmLoading : stIsStreets(id) ? stLoading : giIsImagery(id) ? giLoading : tsLoading); };
    for (TsBytes b; (b.id = web_tile_id()) >= 0;)
    {
        b.len = web_tile_size();
        b.data = b.len > 0 ? static_cast<unsigned char *>(std::malloc((size_t)b.len)) : nullptr;
        web_tile_take(b.data);
        if (giIsImagery(b.id) || stIsStreets(b.id))
        {
            std::free(b.data);
            gone(b.id);
            continue;
        }
        tsPlace(b);
        tsBytesGot += (size_t)b.len;
        if (!tsThread.joinable())
            tsThread = std::thread([this] { tsDecodeLoop(); });
        {
            std::lock_guard<std::mutex> lk(tsMutex);
            tsIn.push_back(b);
        }
        tsCv.notify_one();
    }
    std::deque<TsTile> got;
    {
        std::lock_guard<std::mutex> lk(tsMutex);
        got.swap(tsOut);
        for (const GiTile &t : giOut) gone(t.id);
        for (const StTile &t : stOut) gone(t.id);
        for (const WmTile &t : wmOut) gone(t.id);
        giOut.clear(), stOut.clear(), wmOut.clear();
    }

    glm::dvec2 at[kTsZooms];
    for (int k = 0; k < kTsZooms; ++k)
    {
        at[k] = tsEyeTile(k);
        tsWinX[k] = (int)std::lround(at[k].x) - kTsTiles / 2;
        tsWinY[k] = (int)std::lround(at[k].y) - kTsTiles / 2;
    }
    const double nowT = glfwGetTime();
    const float was = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
    for (TsTile &t : got)
    {
        --tsLoading;
        TsSlot &s = tsSlots[t.id / 1000 % 10][t.id % 100];
        if (s.want != t.id)
            continue;
        s.want = -1;
        if (t.h.empty())
        {
            ++tsFailed;
            s.retryAt = nowT + 3.0;      // (two or three small requests: the ground is right soon after the connection is back)
            continue;
        }
        tsTake(s, t);
    }
    if (!got.empty())
    {
        // Nothing but what is round the eye is kept.
        for (int k = 0; k < kTsZooms; ++k)
            for (TsSlot &s : tsSlots[k])
                if (s.ready && s.want < 0 && (std::abs(s.x + 0.5 - at[k].x) > 1.5 || std::abs(s.y + 0.5 - at[k].y) > 1.5))
                    s = TsSlot{};
        keepEyeOverGround(was, cpuTerrainHeightM(obsLatDeg, obsLonDeg));
    }

    tsMissing = 0;
    const float agl = obsHeightOffset - was;
    // (Asked for only where the height above the ground is felt, and nothing on a flight that leaves it before it could arrive.)
    const double tilesAs = tsLastValid ? glm::length(up - tsLastUp) * tsPixelsPerRad(2) / kTile / std::clamp(nowT - tsLastT, 1e-3, 1.0) : 0.0;
    tsLastT = nowT, tsLastUp = up, tsLastValid = true;
    if (!terrainStreamActive() || std::abs(obsLatDeg) >= 85.0f || followActive || agl > 8000.0f || tilesAs > 1.0)
        return;
    for (const int q : {3, agl < 500.0f ? 0 : 2})        // zoom 10, then 13 (15 m a pixel at 37 degrees), or 11 from 500 m up
    {
        const int k = tsBroken(q, (int)std::floor(at[q].x)) ? 4 : q;
        const int n = 1 << (kTsZoomMax - k);
        for (int j = (int)std::floor(at[k].y - 0.15); j <= (int)std::floor(at[k].y + 0.15); ++j)
            for (int i = (int)std::floor(at[k].x - 0.15); i <= (int)std::floor(at[k].x + 0.15); ++i)
            {
                if (j < 0 || j >= n * kTsSouth || tsBroken(k, i) || tsHeld(k, i, j))
                    continue;
                ++tsMissing;
                const int si = wrap(j, kTsTiles) * kTsTiles + wrap(i, kTsTiles);
                TsSlot &s = tsSlots[k][si];
                if ((s.want >= 0 && s.wantX == i && s.wantY == j) || nowT < s.retryAt || tsLoading >= 8)
                    continue;
                tsAsk(k, si, i, j);
            }
    }
}

// An elevation arrival's zoom and row, for its pixels' size. (A slot that has asked for another tile since drops this one.)
void SatelliteSim::tsPlace(TsBytes &b) const
{
    const int k = b.id / 1000 % 10, si = b.id % 1000 % 100;
    if (b.id >= kWmIdBase || k >= kTsZooms || si >= kTsTiles * kTsTiles)
        return;
    b.z = kTsZoomMax - k;
    b.y = tsSlots[k][si].wantY;
}

void SatelliteSim::tsAsk(int k, int si, int x, int y)
{
    const int z = kTsZoomMax - k;
    TsSlot &s = tsSlots[k][si];
    tsSerial = (tsSerial + 1) % 100000;     // (below the imagery's ids)
    s.want = tsSerial * 10000 + k * 1000 + si;
    s.wantX = x;
    s.wantY = y;
    web_tile_request(0, s.want, z, wrap(x, 1 << z), y);
    ++tsLoading;
}

void SatelliteSim::tsTake(TsSlot &s, const TsTile &t)
{
    s.x = s.wantX;
    s.y = s.wantY;
    s.ready = true;
    ++tsLoaded;
    TsSlot::pack(t.h.data(), t.h.size(), s.h, s.base, s.step);
    s.f.clear();
    s.sent = true, s.masked = false;
    s.key = 0;
    s.born = glfwGetTime();
}

// The ground under the observer changed with a tile (the DEM is tens of metres off in mountains), or the tiles went: a low
// eye keeps its height above it.
void SatelliteSim::keepEyeOverGround(float was, float now)
{
    const float agl = obsHeightOffset - was;
    // (A script's eye moves only when the script gave its height above the ground: an altitude is the altitude asked for.)
    const bool held = harnessHoldsAgl();
#ifdef __EMSCRIPTEN__
    const bool back = webBackH_ > 0.0f && glm::distance(obsDir, webBackDir_) < 3e-7f && obsHeightOffset == webBackSet_; // (webReturn, and not moved since)
#endif
    if (now != was && !followActive && phone::active() && lookupOnGround(now))
        ;
    else if (obsHeightOffset > 0.0f && now != was && agl < 5000.0f && !followActive && (held || !harness::active()))
        obsHeightOffset = std::max(0.0f, obsHeightOffset + (now - was) * (1.0f - glm::smoothstep(1000.0f, 5000.0f, agl)));
#ifdef __EMSCRIPTEN__
    if (back && now != was)
        obsHeightOffset = webBackSet_ = webBackH_;
#endif
    if (held)
        harnessEyeOff_ = obsHeightOffset;
    obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
}

void SatelliteSim::tsDirty(int k, const TsSlot &s, double m0)
{
    const double R = 6371000.0;
    // What a tile changes in the clipmap: its footprint and the 24-pixel blend round it, in the anchor's plane, for every
    // level that reads this zoom or falls back to it.
    glm::dvec2 lo(1e30), hi(-1e30);
    const double K = tsPixelsPerRad(k);
    for (int i = 0; i <= 4; ++i)
        for (int j = 0; j <= 4; ++j)
        {
            const double X = ((double)s.x * kTile - 24.0 + (kTile + 48.0) * i / 4.0) / K - glm::pi<double>();
            const double P = glm::pi<double>() - ((double)s.y * kTile - 24.0 + (kTile + 48.0) * j / 4.0) / K;
            const double sl = std::tanh(P), cl = 1.0 / std::cosh(P);
            const glm::dvec3 d(cl * std::cos(X), cl * std::sin(X), sl);
            const glm::dvec2 q(R * glm::dot(d, tcAxE), R * glm::dot(d, tcAxN));
            lo = glm::min(lo, q);
            hi = glm::max(hi, q);
        }
    for (int l = 0; l < kTcLevels; ++l)
    {
        const double texel = kTcLod0 * std::exp2((double)l) / 3.0;
        if (tsZoomFor(texel, m0) > k)
            continue;
        TcDirty &dr = tcDirty[l];
        const int64_t x0 = (int64_t)std::floor(lo.x / texel) - 2, y0 = (int64_t)std::floor(lo.y / texel) - 2;
        const int64_t x1 = (int64_t)std::ceil(hi.x / texel) + 2, y1 = (int64_t)std::ceil(hi.y / texel) + 2;
        dr = dr.any ? TcDirty{true, std::min(dr.x0, x0), std::min(dr.y0, y0), std::max(dr.x1, x1), std::max(dr.y1, y1)}
                    : TcDirty{true, x0, y0, x1, y1};
    }
}

// Once a frame from recordTerrainClip, before the bake: the windows, the tiles that arrived (uploaded, and the clipmap's
// texels they cover marked), the requests. finest = the finest clipmap level in use this frame.
void SatelliteSim::updateTerrainStream(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, int finest, GpuTerrainClip &u)
{
    const double R = 6371000.0;
    const double lat = std::asin(std::clamp(up.z, -1.0, 1.0)), lon = std::atan2(up.y, up.x) + glm::pi<double>();
    const double cosLat = std::max(std::cos(lat), 0.02);
    const double psi = std::asinh(std::tan(std::clamp(lat, -1.4835, 1.4835)));   // 85 degrees: the tiles' edge
    const bool on = terrainStreamActive() && std::abs(lat) < 1.4835;
    double px[kTsZooms], py[kTsZooms];
    for (int k = 0; k < kTsZooms; ++k)
    {
        const double K = tsPixelsPerRad(k);
        px[k] = lon * K;
        py[k] = (glm::pi<double>() - psi) * K;
        tsWinX[k] = (int)std::lround(px[k] / kTile) - kTsTiles / 2;
        tsWinY[k] = (int)std::lround(py[k] / kTile) - kTsTiles / 2;
        u.px[k] = glm::vec4((float)(px[k] - (double)tsWinX[k] * kTile), (float)(py[k] - (double)tsWinY[k] * kTile), (float)K,
                            (float)(R * cosLat / K));
    }

    // (Limits are per frame: at a few frames a second the tiles would take minutes, and a longer frame is not felt.)
    const int more = tsLastValid && glfwGetTime() - tsLastT > 0.2 && !phoneGround() ? 4 : 1;     // (a phone: a slow frame is no reason for a longer one)
    // Arrived bytes to the decoder.
    for (int n = 0; n < 2 * kInFlight * more; ++n)
    {
        TsBytes b;
        b.id = web_tile_id();
        if (b.id < 0)
            break;
        b.len = web_tile_size();
        b.wait = web_tile_wait();
        b.data = b.len > 0 ? static_cast<unsigned char *>(std::malloc((size_t)b.len)) : nullptr;
        web_tile_take(b.data);
        if (giIsImagery(b.id))
        {
            const int k = (b.id & 1023) / 64;
            const GiSlot &s = giSlots[k][(b.id & 1023) % 64];
            b.z = kGiZoomMax - k;
            b.x = wrap(s.wantX, 1 << b.z);
            b.y = s.wantY;   // (a slot that has asked for another tile since drops this one: any tone does)
            giBytesGot += (size_t)b.len;
        }
        else if (b.id >= kWmIdBase)
            stBytesGot += (size_t)b.len;
        else if (stIsStreets(b.id))
        {
            const int j = (b.id & 1023) / 64;
            const StSlot &s = stSlots[j][(b.id & 1023) % 64];
            b.z = j == kStLayers ? kGiZoomMax : kGiZoomMax - 2 * j;
            b.x = wrap(s.wantX, 1 << b.z);
            b.y = s.wantY;
            stBytesGot += (size_t)b.len;
        }
        else
        {
            tsPlace(b);
            tsBytesGot += (size_t)b.len;
        }
        if (!tsThread.joinable())
            tsThread = std::thread([this] { tsDecodeLoop(); });
        {
            std::lock_guard<std::mutex> lk(tsMutex);
            tsIn.push_back(b);
        }
        tsCv.notify_one();
    }
    // Decoded tiles to the texture. (In a flight: groundInFlight. What was asked for on the way and is not of the place of arrival is dropped.)
    const bool ahead = groundFlight_ == GroundFlight::Ahead;
    const auto late = [&](const TsTile &t) {
        const int k = t.id / 1000 % 10;
        const TsSlot &s = tsSlots[k][t.id % 100];
        return ahead && (s.want != t.id || t.h.empty() || s.wantX < tsWinX[k] || s.wantX >= tsWinX[k] + kTsTiles || s.wantY < tsWinY[k] || s.wantY >= tsWinY[k] + kTsTiles);
    };
    int most = groundTiles(kUploadsPerFrame * more, false);
    std::vector<TsTile> got;
    {
        std::lock_guard<std::mutex> lk(tsMutex);
        while (!tsOut.empty() && most > 0)
        {
            got.push_back(std::move(tsOut.front()));
            tsOut.pop_front();
            most -= late(got.back()) ? 0 : 1;
        }
    }
    const double nowT = glfwGetTime();
    float groundWas = 0.0f, groundNow = 0.0f;
    if ((shoreMask > 0.5f) != wmWas_)
    {
        // (switched: the northern tiles anew, as they are to be)
        wmWas_ = !wmWas_;
        for (int k = 0; k < kWmZooms; ++k)
            for (TsSlot &s : tsSlots[k])
                if (s.ready && wmNorth(k, s.y)) s = TsSlot{};
    }
    const bool shore = on && wmWas_ && !ahead && lat > glm::radians(57.0);
    const bool hadGround = (!got.empty() || shore) && on && !ahead;
    // (Before its first tile here, the ground as drawn: the CPU's has no relief below the DEM's texel, 1.7 km off on the
    // Jungfraujoch.)
    if (hadGround && !terrainStreamHeightM(obsLatDeg, obsLonDeg, groundWas))
        groundWas = terrainFrameMapped && !tsGroundNew_ && (debugDisableMask & 1024u) == 0 ? terrainFrameMapped[1] : cpuTerrainHeightM(obsLatDeg, obsLonDeg);
    groundWas = std::max(groundWas, 0.0f);      // (an eye over the sea stands on its surface, not on its floor)
    bool open = false, changed = !got.empty();
    // Slot si of zoom index k to the texture as h has it (null: what is there stays), and its part of the clipmap baked anew.
    const auto send = [&](int k, int si, const float *h) {
        const TsSlot &s = tsSlots[k][si];
        changed = true;
        tsDirty(k, s, u.px[0].w);
        if (!h)
            return;
        if (!open)
            tsBarrier(cmd, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        open = true;
        const size_t bytes = (size_t)kTile * kTile * 4;
        const VulkanContext::StagingAlloc a = ctx.stagingAlloc(bytes);
        std::memcpy(a.ptr, h, bytes);
        VkBufferImageCopy c{};
        c.bufferOffset = a.off;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)k, 1};
        c.imageOffset = {(si % kTsTiles) * kTile, (si / kTsTiles) * kTile, 0};
        c.imageExtent = {(uint32_t)kTile, (uint32_t)kTile, 1};
        vkCmdCopyBufferToImage(cmd, a.buf, tsImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        if (++phoneShort_.groundUploads % 6 == 0)
            phoneGroundCut(cmd);
    };
    for (TsTile &t : got)
    {
        --tsLoading;
        const int k = t.id / 1000 % 10, si = t.id % 1000 % 100;
        TsSlot &s = tsSlots[k][si];
        if (s.want != t.id)
            continue;   // the window moved on, and this slot asked for another tile since
        const bool gone = late(t);
        s.want = -1;
        if (t.h.empty())
        {
            ++tsFailed;
            s.retryAt = nowT + 20.0;
            continue;
        }
        if (gone)
            continue;
        tsTake(s, t);
        if (shore && wmNorth(k, s.y))
            s.sent = false;     // (updateShoreMask sends it, with its shore)
        else
            send(k, si, t.h.data());
    }
    const double finestTexel = kTcLod0 * std::exp2((double)finest) / 3.0;
    const int kMin = tsZoomFor(finestTexel, u.px[0].w);
    const double dt = std::clamp(nowT - tsLastT, 1e-3, 1.0);
    const double speed = groundFlight_ == GroundFlight::Leaving ? 1e9 : tsLastValid ? glm::length(up - tsLastUp) * R / dt : 0.0;   // (a flight away asks for nothing)
    updateShoreMask(shore, kMin, speed, nowT, more, send);     // (2 ms a tile, 5 at zoom 10)
    if (open)
        tsBarrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    if (hadGround && changed)
    {
        const bool under = terrainStreamHeightM(obsLatDeg, obsLonDeg, groundNow);
        groundNow = std::max(groundNow, 0.0f);
        keepEyeOverGround(groundWas, under ? groundNow : groundWas);
        tsGroundNew_ = tsGroundNew_ && !under;
    }

    // The windows' tiles that are here, and the next to ask for: near before far, coarse a little before fine, nothing
    // finer than the clipmap reads at this height, nothing whose window is crossed faster than it could load.
    tsLastT = nowT;
    tsLastUp = up;
    tsLastValid = true;
    tsMissing = 0;
    struct Cand { double key; int k, x, y; };
    std::vector<Cand> want;
    for (int k = 0; k < kTsZooms; ++k)
    {
        uint64_t mask = 0, real = 0;     // (here; with the real shore)
        const int n = 1 << (kTsZoomMax - k);
        const bool ask = on && k >= kMin && speed < 1.5 * kTile * (double)u.px[k].w;
        for (int j = 0; j < kTsTiles; ++j)
            for (int i = 0; i < kTsTiles; ++i)
            {
                const int x = tsWinX[k] + i, y = tsWinY[k] + j;
                if (y < 0 || y >= n * kTsSouth || tsBroken(k, x))
                    continue;
                if (const TsSlot *h = on ? tsHeld(k, x, y) : nullptr)
                {
                    mask |= (uint64_t)h->sent << (j * kTsTiles + i);
                    real |= (uint64_t)(h->sent && h->masked) << (j * kTsTiles + i);
                    tsMissing += h->sent ? 0 : 1;
                    continue;
                }
                const int si = wrap(y, kTsTiles) * kTsTiles + wrap(x, kTsTiles);
                const TsSlot &s = tsSlots[k][si];
                if (!ask)
                    continue;
                ++tsMissing;
                if ((s.want >= 0 && s.wantX == x && s.wantY == y) || nowT < s.retryAt)
                    continue;
                const double dx = (double)x + 0.5 - px[k] / kTile, dy = (double)y + 0.5 - py[k] / kTile;
                want.push_back({std::sqrt(dx * dx + dy * dy) + 0.8 * (kTsZooms - 1 - k), k, x, y});
            }
        u.win[k] = glm::ivec4(wrap(tsWinX[k], kTsTiles), wrap(tsWinY[k], kTsTiles), (int)(mask & 0x3ffff), (int)(mask >> 18));
        u.mk[k] = glm::ivec4(0, 0, (int)(real & 0x3ffff), (int)(real >> 18));
    }
    const int room = kInFlight * more - tsLoading;
    if (room > 0 && !want.empty())
    {
        const size_t take = std::min(want.size(), (size_t)room);
        std::partial_sort(want.begin(), want.begin() + (long)take, want.end(), [](const Cand &a, const Cand &b) { return a.key < b.key; });
        for (size_t i = 0; i < take; ++i)
        {
            const Cand &c = want[i];
            tsAsk(c.k, wrap(c.y, kTsTiles) * kTsTiles + wrap(c.x, kTsTiles), c.x, c.y);
        }
    }
    updateGroundImagery(cmd, ctx, up, speed, u);
    updateStreets(cmd, ctx, up, speed, u);
}

nlohmann::json SatelliteSim::terrainStreamState() const
{
    int dirty = 0;
    for (const TcDirty &d : tcDirty)
        dirty += d.any ? 1 : 0;
    return {{"active", terrainStreamActive()}, {"held", tcGroundHeld_}, {"loaded", tsLoaded}, {"loading", tsLoading + wmLoading}, {"missing", tsMissing + wmMissing}, {"failed", tsFailed}, {"needles", tsNeedles_.load()},
            {"shore", {{"loaded", wmLoaded}, {"failed", wmFailed}, {"missing", wmMissing}, {"fixed", wmFixed}}},
            {"mb", (double)tsBytesGot / 1048576.0}, {"levels_to_bake", dirty}, {"imagery", groundImageryState()}, {"streets", streetsState()}};
}

#else

nlohmann::json SatelliteSim::terrainStreamState() const { return {{"active", false}}; }

#endif
