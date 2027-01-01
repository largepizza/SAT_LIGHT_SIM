// Streamed ground colour (docs/subsystems/terrain.md "Streamed ground colour"; shaders/include/ground_imagery.glsl):
// Sentinel-2 cloudless (EOX, 2016, CC BY 4.0, 10 m) round the observer over the 5-km day map. This file owns the tiles'
// windows, the tone each tile is given, its compression and the texture; the fetching and the decoder thread are
// SatelliteSimTerrainStream.cpp's.
//
// kGiZooms zoom levels, 14 down to 6, each a window of kGiTiles x kGiTiles tiles centred on the observer in one layer of
// giImg, a tile at its number mod kGiTiles. BC7 with five mips made per tile (a tile's texels never mix with its
// neighbours' in a mip: 256 px halve evenly down to 16): 50 MB for all of it, a tile is ~20 KB of JPEG.
//
// The pictures are made for a screen: steep and saturated against the day map everything else is lit with. A tile's colour c
// (linear) becomes c^kGiGamma x tone(place): kGiGamma from the two maps' own contrast at 20 - 80 km (their standard
// deviations of log colour, land, 2026-12-22), tone = assets/textures/imagery_tone.png, the ratio of the two maps smoothed over
// ~40 km of land (tools/imagery_tone.py). Its brightness is taken whole; its tint whole at zoom 6 (where the day map takes
// over) and half from zoom 11 on: the day map's deserts are pinker than any desert.
//
// The mosaic has no picture, only white, in two places: a strip about 180 E/W through Chukotka, Wrangel Island and Fiji, and a column of 1.9 km in
// pieces at 177.21 E (issue_20261230_134324). giFillHole gives both a colour before the tile's mips are made. By place, not by whiteness: ice
// caps are as white and as flat, and a hole known by its outline is filled alike at every zoom, with no pale rim where it was averaged.
#include "SatelliteSim.h"
#include "Log.h"

#include "stb_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#if SAT_TERRAIN_STREAM

extern "C" void web_tile_request(int kind, int id, int z, int x, int y);

namespace
{
constexpr double kTwoPi = 6.283185307179586;
constexpr int kTile = 256, kMips = 5;
constexpr int kInFlight = 12;
constexpr int kUploadsPerFrame = 6;
constexpr float kGiGamma[3] = {0.73f, 0.78f, 1.0f};
constexpr int kGiIdBase = 1 << 30, kGiSerials = 1 << 19;
int wrap(int a, int n) { return ((a % n) + n) % n; }

// The line through a block's 16 colours: mean + ax * t, t from lo to hi.
struct BlockLine
{
    float mean[3], ax[3], lo, hi;
};
BlockLine blockLine(const uint8_t *px)   // 16 x RGB
{
    float mean[3] = {}, cov[6] = {};
    for (int i = 0; i < 16; ++i)
        for (int c = 0; c < 3; ++c)
            mean[c] += px[3 * i + c] * (1.0f / 16.0f);
    for (int i = 0; i < 16; ++i)
    {
        const float r = px[3 * i] - mean[0], g = px[3 * i + 1] - mean[1], b = px[3 * i + 2] - mean[2];
        cov[0] += r * r, cov[1] += r * g, cov[2] += r * b, cov[3] += g * g, cov[4] += g * b, cov[5] += b * b;
    }
    float ax[3] = {0.5f, 0.7f, 0.5f};
    for (int it = 0; it < 4; ++it)
    {
        const float x = cov[0] * ax[0] + cov[1] * ax[1] + cov[2] * ax[2], y = cov[1] * ax[0] + cov[3] * ax[1] + cov[4] * ax[2],
                    z = cov[2] * ax[0] + cov[4] * ax[1] + cov[5] * ax[2];
        const float m = std::max(std::max(std::abs(x), std::abs(y)), std::abs(z));
        if (m < 1e-6f)
            break;
        ax[0] = x / m, ax[1] = y / m, ax[2] = z / m;
    }
    const float il = 1.0f / std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
    float lo = 1e9f, hi = -1e9f, pr[16];
    for (int i = 0; i < 16; ++i)
    {
        pr[i] = ((px[3 * i] - mean[0]) * ax[0] + (px[3 * i + 1] - mean[1]) * ax[1] + (px[3 * i + 2] - mean[2]) * ax[2]) * il;
        lo = std::min(lo, pr[i]), hi = std::max(hi, pr[i]);
    }
    return {{mean[0], mean[1], mean[2]}, {ax[0] * il, ax[1] * il, ax[2] * il}, lo, hi};
}

// BC7 mode 6 (one line through the block's colours, 16 steps, 7 + 1 bit ends), opaque.
void bc7Block(const uint8_t *px, uint8_t *out)   // 16 x RGB
{
    const BlockLine l = blockLine(px);
    int e0[3], e1[3];   // 7 bits; the shared low bit of both ends is 1 (alpha 255 needs it)
    for (int c = 0; c < 3; ++c)
    {
        e0[c] = std::clamp((int)std::lround((l.mean[c] + l.ax[c] * l.lo - 1.0f) * 0.5f), 0, 127);
        e1[c] = std::clamp((int)std::lround((l.mean[c] + l.ax[c] * l.hi - 1.0f) * 0.5f), 0, 127);
    }
    int idx[16];
    float d[3], dd = 0.0f;
    for (int c = 0; c < 3; ++c)
        d[c] = 2.0f * (e1[c] - e0[c]), dd += d[c] * d[c];
    for (int i = 0; i < 16; ++i)
    {
        float t = 0.0f;
        for (int c = 0; c < 3; ++c)
            t += (px[3 * i + c] - (2.0f * e0[c] + 1.0f)) * d[c];
        idx[i] = dd > 0.0f ? std::clamp((int)(t / dd * 15.0f + 0.5f), 0, 15) : 0;
    }
    if (idx[0] >= 8)
    {
        std::swap(e0, e1);
        for (int &v : idx)
            v = 15 - v;
    }
    uint64_t w[2] = {1ull << 6, 0};
    int at = 7;
    auto put = [&](uint32_t v, int n)
    {
        w[at >> 6] |= (uint64_t)v << (at & 63);
        if ((at & 63) + n > 64)
            w[1] |= (uint64_t)v >> (64 - (at & 63));
        at += n;
    };
    for (int c = 0; c < 3; ++c)
        put((uint32_t)e0[c], 7), put((uint32_t)e1[c], 7);
    put(127, 7), put(127, 7), put(1, 1), put(1, 1);
    put((uint32_t)idx[0], 3);
    for (int i = 1; i < 16; ++i)
        put((uint32_t)idx[i], 4);
    std::memcpy(out, w, 16);
}

// ASTC 4x4: one line, 8 steps, 8 bit ends (block mode 0x53, the RGB direct ends), opaque: a phone without BC.
void astcBlock(const uint8_t *px, uint8_t *out)   // 16 x RGB
{
    const BlockLine l = blockLine(px);
    int e0[3], e1[3];
    for (int c = 0; c < 3; ++c)
    {
        e0[c] = std::clamp((int)std::lround(l.mean[c] + l.ax[c] * l.lo), 0, 255);
        e1[c] = std::clamp((int)std::lround(l.mean[c] + l.ax[c] * l.hi), 0, 255);
    }
    if (e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2])   // (the other order means another kind of ends)
        std::swap(e0, e1);
    float d[3], dd = 0.0f;
    for (int c = 0; c < 3; ++c)
        d[c] = (float)(e1[c] - e0[c]), dd += d[c] * d[c];
    uint64_t w[2] = {0x53ull | (8ull << 13), 0};   // mode, one partition, ends of kind 8
    for (int c = 0, at = 17; c < 3; ++c)
        for (int v : {e0[c], e1[c]})
        {
            w[at >> 6] |= (uint64_t)v << (at & 63);
            if ((at & 63) > 56)
                w[1] |= (uint64_t)v >> (64 - (at & 63));
            at += 8;
        }
    for (int i = 0; i < 16; ++i)   // the steps, 3 bits each, from the block's last bit down
    {
        float t = 0.0f;
        for (int c = 0; c < 3; ++c)
            t += ((float)px[3 * i + c] - (float)e0[c]) * d[c];
        const int s = dd > 0.0f ? std::clamp((int)(t / dd * 7.0f + 0.5f), 0, 7) : 0;
        for (int b = 0; b < 3; ++b)
            if (s >> b & 1)
                w[1] |= 1ull << (63 - (3 * i + b));
    }
    std::memcpy(out, w, 16);
}
}

namespace
{
double ease(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
// How much of a point (d = degrees east of 180, px = degrees a pixel) is without a picture, 0 .. 1 (== tools/imagery_tone.py no_picture).
// The sides are straight lines on the ground, fitted to zoom 9 (within 0.02 degrees); the ~5 km beside them are the blend.
double giNoPicture(double lat, double d, double px)
{
    if (lat < 0.0)  // Fiji: Taveuni and the islands round it
        return (1.0 - ease(0.0, 0.04, std::max(-0.104 - 0.0107 * (lat + 15.65) - d, d - 0.201 - 0.0122 * (lat + 15.65)) - 0.005 - 1.5 * px)) *
               ease(-19.35, -19.3, lat) * (1.0 - ease(-15.75, -15.7, lat));
    const double x = lat - 67.0;
    const bool wrangel = lat > 70.2;
    const double w = wrangel ? -1.42 : (0.00465 * x + 0.10402) * x - 0.48219;
    const double e = wrangel ? (-0.00222 * x - 0.12404) * x + 0.7761 : (-0.00463 * x - 0.0943) * x + 0.70181;
    return (1.0 - ease(0.0, 0.12, std::max(w - d, d - e) - 0.015 - 1.5 * px)) *
           (ease(64.56, 64.62, lat) * (1.0 - ease(69.1, 69.15, lat)) + ease(70.72, 70.76, lat) * (1.0 - ease(71.6, 71.65, lat)));
}
// Tile (z, x, y) as it came (sRGB), before its tone. False: nothing in it can be used, the coarser zoom stands there.
bool giFillHole(int z, int x, int y, uint8_t *px)
{
    static std::vector<uint8_t> fill[5];    // the strip's pictures and their mips (the decoder's thread only; 82 MB, freed after 200 tiles elsewhere)
    static int idle = 0;
    const double n = std::exp2((double)z), deg = 360.0 / (n * kTile);
    const double d0 = (double)(2 * x >= (1 << z) ? x - (1 << z) : x) * deg * kTile;     // the tile's west side
    const auto latAt = [&](double py) { return glm::degrees(std::atan(std::sinh(glm::pi<double>() * (1.0 - 2.0 * ((double)y + py / kTile) / n)))); };
    const bool fiji = d0 < 0.4 && d0 + deg * kTile > -0.3 && latAt(0.0) > -19.4 && latAt(kTile) < -15.6;
    if (!fiji && (d0 > 1.4 || d0 + deg * kTile < -2.9 || latAt(0.0) < 63.8 || latAt(kTile) > 72.0))
    {
        if (!fill[0].empty() && ++idle > 200)
            for (std::vector<uint8_t> &f : fill)
                std::vector<uint8_t>().swap(f);
        return true;
    }
    idle = 0;
    // The column: 1/32 of a tile of zoom 9 from its west side. The ground east of it stands in.
    const int wide = z >= 5 ? 1 << (z - 5) : 0, west = (int)std::lround((-2.8125 - d0) / deg);
    if (wide > 1 && west > -wide && west < kTile && !fiji && latAt(kTile) < 69.7)
    {
        std::vector<uint8_t> gone((size_t)kTile, 0);
        const int mid = std::clamp(west + wide / 2, 0, kTile - 1);
        bool any = false;
        for (int r = 0; r < kTile; ++r)
        {
            const uint8_t *p = px + ((size_t)r * kTile + mid) * 3;
            if (std::min({p[0], p[1], p[2]}) < 244)
                continue;
            any = true;
            for (int q = std::max(r - 8, 0); q <= std::min(r + 8, kTile - 1); ++q)
                gone[q] = 1;
        }
        if (any && wide >= kTile)
            return false;
        for (int r = 0; any && r < kTile; ++r)
            for (int c = std::max(west - 1, 0); gone[r] && c < std::min(west + wide + 1, kTile); ++c)
                std::memcpy(px + ((size_t)r * kTile + c) * 3, px + ((size_t)r * kTile + std::min(c + wide + 2, kTile - 1)) * 3, 3);
    }
    // The strip: assets/textures/imagery_fill.jpg, Landsat pictures in the colours of the mosaic (sRGB), zoom 10's own pixels in three pieces
    // one above the other (== tools/imagery_tone.py FILL): Chukotka, Wrangel Island, Fiji. A coarser zoom reads the same pixels averaged.
    struct Piece { int col, row, rows, at; };
    static constexpr int kW = 1504, kH = 8576 + 2160 + 2816;
    static constexpr Piece kPiece[3] = {{-656, 60416, 8576, 0}, {-1168, 54976, 2160, 8576}, {-656, 142592, 2816, 10736}};
    static bool missing = false;
    const int level = std::clamp(10 - z, 0, 4);
    const double scale = std::exp2((double)(10 - z - level));   // a pixel of the tile in pixels of the level
    for (int r = 0; r < kTile && !missing; ++r)
    {
        const double lat = latAt(r + 0.5);
        const Piece &pc = kPiece[lat < 0.0 ? 2 : lat > 70.2 ? 1 : 0];
        const int W = kW >> level, H = pc.rows >> level;
        const float Y = std::clamp((float)(((double)y * kTile + r + 0.5) * scale - (pc.row >> level) - 0.5), 0.0f, (float)(H - 1));
        const int y0 = std::min((int)Y, H - 2);
        for (int c = 0; c < kTile; ++c)
        {
            const double d = d0 + (c + 0.5) * deg;
            const float w = (float)giNoPicture(lat, d, deg);
            if (w <= 0.0f)
                continue;
            if (fill[0].empty())
            {
                int fw = 0, fh = 0, n3 = 0;
                unsigned char *t = stbi_load("assets/textures/imagery_fill.jpg", &fw, &fh, &n3, 3);
                missing = !t || fw != kW || fh != kH;
                if (!missing)
                    fill[0].assign(t, t + (size_t)kW * kH * 3);
                stbi_image_free(t);
                if (missing)
                {
                    Log::line("ground imagery: assets/textures/imagery_fill.jpg is missing or of another size");
                    break;
                }
                for (int m = 1; m < 5; ++m)
                {
                    const int mw = kW >> m, mh = kH >> m;
                    fill[m].resize((size_t)mw * mh * 3);
                    const size_t up = (size_t)mw * 6;
                    for (int v = 0; v < mh; ++v)
                        for (int u = 0; u < mw * 3; ++u)
                        {
                            const uint8_t *a = &fill[m - 1][(size_t)v * 2 * up + (size_t)(u / 3) * 6 + u % 3];
                            fill[m][((size_t)v * mw) * 3 + u] = (uint8_t)((a[0] + a[3] + a[up] + a[up + 3] + 2) / 4);
                        }
                }
            }
            const float X = std::clamp((float)(d / deg * scale - (pc.col >> level) - 0.5), 0.0f, (float)(W - 1));
            const int x0 = std::min((int)X, W - 2);
            const float fx = X - x0, fy = Y - y0;
            const uint8_t *a = &fill[level][((size_t)((pc.at >> level) + y0) * W + x0) * 3], *b = a + (size_t)W * 3;
            uint8_t *o = px + ((size_t)r * kTile + c) * 3;
            for (int q = 0; q < 3; ++q)
            {
                const float s = (a[q] * (1 - fx) + a[q + 3] * fx) * (1 - fy) + (b[q] * (1 - fx) + b[q + 3] * fx) * fy;
                o[q] = (uint8_t)((float)o[q] + (s - (float)o[q]) * w + 0.5f);
            }
        }
    }
    return true;
}
}

double SatelliteSim::giPixelsPerRad(int k) const { return (double)kTile * std::exp2((double)(kGiZoomMax - k)) / kTwoPi; }

void SatelliteSim::createGroundImagery(VulkanContext &ctx)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = ctx.bcCompressionSupported ? VK_FORMAT_BC7_SRGB_BLOCK : ctx.astcCompressionSupported ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB;
    const uint32_t side = tcGroundHeld_ ? kGiTiles * kTile : 4;   // (a block)
    ci.extent = {side, side, 1};
    ci.mipLevels = tcGroundHeld_ ? kMips : 1;
    ci.arrayLayers = kGiZooms;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, giImg, giMem);
    giAstc = !ctx.bcCompressionSupported && ctx.astcCompressionSupported;
    giBlocks = ctx.bcCompressionSupported || giAstc;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = giImg;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, ci.mipLevels, 0, (uint32_t)kGiZooms};
    vkCreateImageView(ctx.device, &vi, nullptr, &giView);
    VkPhysicalDeviceProperties pp{};
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &pp);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = (float)(kMips - 1);
    VkPhysicalDeviceFeatures pf{};
    vkGetPhysicalDeviceFeatures(ctx.physicalDevice, &pf);
    si.anisotropyEnable = pf.samplerAnisotropy;
    si.maxAnisotropy = std::min(8.0f, pp.limits.maxSamplerAnisotropy);   // (ground_imagery.glsl kGiAniso)
    vkCreateSampler(ctx.device, &si, nullptr, &giSampler);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    giBarrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    ctx.endOneTimeCommands(cmd);
    for (auto &z : giSlots)
        for (GiSlot &s : z)
            s = GiSlot{};
}

void SatelliteSim::destroyGroundImagery(VulkanContext &ctx)
{
    if (giSampler) vkDestroySampler(ctx.device, giSampler, nullptr);
    if (giView) vkDestroyImageView(ctx.device, giView, nullptr);
    if (giImg) vkDestroyImage(ctx.device, giImg, nullptr);
    if (giMem) vmaFreeMem(ctx.device, giMem, nullptr);
    giSampler = VK_NULL_HANDLE;
    giView = VK_NULL_HANDLE;
    giImg = VK_NULL_HANDLE;
    giMem = VK_NULL_HANDLE;
}

void SatelliteSim::giBarrier(VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_GENERAL ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = giImg;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, (uint32_t)kGiZooms};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

bool SatelliteSim::giIsImagery(int id) { return id >= kGiIdBase && !stIsStreets(id); }

// On the decoder's thread: the JPEG's bytes to the tile's mips, toned and compressed (empty: it failed).
void SatelliteSim::giDecode(const TsBytes &in, GiTile &out)
{
    out.id = in.id;
    out.px.clear();
    int w = 0, h = 0, ch = 0;
    unsigned char *px = in.data ? stbi_load_from_memory(in.data, in.len, &w, &h, &ch, 3) : nullptr;
    if (!px || w != kTile || h != kTile)
    {
        if (px)
            stbi_image_free(px);
        return;
    }
    static std::vector<uint8_t> tone;   // (this thread's only)
    static int toneW = 0, toneH = 0;
    static std::array<std::array<float, 256>, 3> from;
    static std::vector<uint8_t> to;
    if (to.empty())
    {
        int c = 0;
        if (unsigned char *t = stbi_load("assets/textures/imagery_tone.png", &toneW, &toneH, &c, 3))
        {
            tone.assign(t, t + (size_t)toneW * toneH * 3);
            stbi_image_free(t);
        }
        for (int i = 0; i < 256; ++i)
        {
            const float s = (float)i / 255.0f, l = s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
            for (int q = 0; q < 3; ++q)
                from[q][i] = std::pow(std::max(l, 1e-4f), kGiGamma[q]);
        }
        to.resize(4097);
        for (int i = 0; i <= 4096; ++i)   // (by the square root: the dark end's steps are fine there)
        {
            const float l = (float)i / 4096.0f * (float)i / 4096.0f;
            to[i] = (uint8_t)std::lround(255.0f * (l <= 0.0031308f ? 12.92f * l : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f));
        }
    }
    // The tone on a grid of 17 x 17 points (the finest it varies is zoom 6's 16 px): the whole of it, and its part for the tint.
    const float hue = std::clamp(1.0f - 0.1f * (float)(out.z - 6), 0.5f, 1.0f);
    constexpr int kG = 17;
    float gA[kG][kG][3], gB[kG][kG][3];
    const double n = std::exp2((double)out.z);
    for (int j = 0; j < kG; ++j)
    {
        const double lat = std::atan(std::sinh(glm::pi<double>() * (1.0 - 2.0 * ((double)out.y + j / 16.0) / n)));
        for (int i = 0; i < kG; ++i)
            for (int c = 0; c < 3; ++c)
            {
                float l2 = 0.0f;
                if (!tone.empty())
                {
                    const double X = ((double)out.x + i / 16.0) / n * toneW - 0.5, Y = (0.5 - lat / glm::pi<double>()) * toneH - 0.5;
                    const int x0 = (int)std::floor(X), y0 = (int)std::floor(Y);
                    const float fx = (float)(X - x0), fy = (float)(Y - y0);
                    auto at = [&](int x, int y) { return (float)tone[((size_t)std::clamp(y, 0, toneH - 1) * toneW + wrap(x, toneW)) * 3 + c]; };
                    const float v = (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
                    l2 = v / 255.0f * 8.0f - 4.0f;
                }
                gA[j][i][c] = std::exp2(l2);
                gB[j][i][c] = std::exp2(l2 * hue);
            }
    }
    if (!giFillHole(out.z, out.x, out.y, px))
    {
        stbi_image_free(px);
        return;
    }
    std::vector<float> lin((size_t)kTile * kTile * 3);
    for (int y = 0; y < kTile; ++y)
    {
        const float gy = (y + 0.5f) / 16.0f;
        const int j = (int)gy;
        const float fy = gy - j;
        for (int x = 0; x < kTile; ++x)
        {
            const float gx = (x + 0.5f) / 16.0f;
            const int i = (int)gx;
            const float fx = gx - i;
            const float w00 = (1 - fx) * (1 - fy), w01 = fx * (1 - fy), w10 = (1 - fx) * fy, w11 = fx * fy;
            const unsigned char *s = px + ((size_t)y * kTile + x) * 3;
            float a[3], b[3];
            for (int c = 0; c < 3; ++c)
            {
                const float v = from[c][s[c]];
                a[c] = v * (gA[j][i][c] * w00 + gA[j][i + 1][c] * w01 + gA[j + 1][i][c] * w10 + gA[j + 1][i + 1][c] * w11);
                b[c] = v * (gB[j][i][c] * w00 + gB[j][i + 1][c] * w01 + gB[j + 1][i][c] * w10 + gB[j + 1][i + 1][c] * w11);
            }
            const float k = (0.2126f * a[0] + 0.7152f * a[1] + 0.0722f * a[2]) / std::max(0.2126f * b[0] + 0.7152f * b[1] + 0.0722f * b[2], 1e-6f);
            float *o = &lin[((size_t)y * kTile + x) * 3];
            for (int c = 0; c < 3; ++c)
                o[c] = std::min(b[c] * k, 0.95f);
        }
    }
    stbi_image_free(px);
    std::vector<uint8_t> enc((size_t)kTile * kTile * 3);
    for (int m = 0, N = kTile; m < kMips; ++m, N /= 2)
    {
        for (size_t i = 0; i < (size_t)N * N * 3; ++i)
            enc[i] = to[(int)(std::sqrt(lin[i]) * 4096.0f + 0.5f)];
        const size_t o = out.px.size();
        if (giBlocks)
        {
            out.px.resize(o + (size_t)(N / 4) * (N / 4) * 16);
            uint8_t blk[48];
            for (int y = 0; y < N; y += 4)
                for (int x = 0; x < N; x += 4)
                {
                    for (int r = 0; r < 4; ++r)
                        std::memcpy(blk + 12 * r, &enc[((size_t)(y + r) * N + x) * 3], 12);
                    (giAstc ? astcBlock : bc7Block)(blk, &out.px[o + ((size_t)(y / 4) * (N / 4) + x / 4) * 16]);
                }
        }
        else
        {
            out.px.resize(o + (size_t)N * N * 4);
            for (size_t i = 0; i < (size_t)N * N; ++i)
            {
                std::memcpy(&out.px[o + 4 * i], &enc[3 * i], 3);
                out.px[o + 4 * i + 3] = 255;
            }
        }
        for (int y = 0; y < N / 2; ++y)     // (in place: a texel's four sources are never before it)
            for (int x = 0; x < N / 2; ++x)
                for (int c = 0; c < 3; ++c)
                    lin[((size_t)y * (N / 2) + x) * 3 + c] = 0.25f * (lin[((size_t)(2 * y) * N + 2 * x) * 3 + c] + lin[((size_t)(2 * y) * N + 2 * x + 1) * 3 + c] +
                                                                    lin[((size_t)(2 * y + 1) * N + 2 * x) * 3 + c] + lin[((size_t)(2 * y + 1) * N + 2 * x + 1) * 3 + c]);
    }
}

// Once a frame after updateTerrainStream: the windows, the tiles the decoder has finished, the requests.
void SatelliteSim::updateGroundImagery(VkCommandBuffer cmd, VulkanContext &ctx, const glm::dvec3 &up, double speed, GpuTerrainClip &u)
{
    const double R = 6371000.0;
    const double lat = std::asin(std::clamp(up.z, -1.0, 1.0)), lon = std::atan2(up.y, up.x) + glm::pi<double>();
    const double cosLat = std::max(std::cos(lat), 0.02), psi = std::asinh(std::tan(std::clamp(lat, -1.4835, 1.4835)));
    const bool on = groundImageryActive() && std::abs(lat) < 1.4835;
    u.obs.w = on ? 1.0f : 0.0f;
    double px[kGiZooms], py[kGiZooms];
    for (int k = 0; k < kGiZooms; ++k)
    {
        const double K = giPixelsPerRad(k);
        px[k] = lon * K;
        py[k] = (glm::pi<double>() - psi) * K;
        giWinX[k] = (int)std::lround(px[k] / kTile) - kGiTiles / 2;
        giWinY[k] = (int)std::lround(py[k] / kTile) - kGiTiles / 2;
        u.giPx[k] = glm::vec4((float)(px[k] - (double)giWinX[k] * kTile), (float)(py[k] - (double)giWinY[k] * kTile), (float)K,
                              (float)(R * cosLat / K));
    }
    const double nowT = glfwGetTime();
    const int more = giLastT > 0.0 && nowT - giLastT > 0.2 && !phoneGround() ? 4 : 1;
    giLastT = nowT;
    const auto late = [&](const GiTile &t) {     // (as updateTerrainStream's)
        const int k = (t.id & 1023) / 64;
        const GiSlot &s = giSlots[k][(t.id & 1023) % 64];
        return groundFlight_ == GroundFlight::Ahead && (s.want != t.id || t.px.empty() || s.wantX < giWinX[k] || s.wantX >= giWinX[k] + kGiTiles || s.wantY < giWinY[k] || s.wantY >= giWinY[k] + kGiTiles);
    };
    const bool ups = groundTiles(1, true) > 0;
    int most = groundTiles(kUploadsPerFrame * more, true);
    std::vector<GiTile> got;
    {
        std::lock_guard<std::mutex> lk(tsMutex);
        while (!giOut.empty() && most > 0)
        {
            got.push_back(std::move(giOut.front()));
            giOut.pop_front();
            most -= late(got.back()) ? 0 : 1;
        }
    }
    bool open = false;
    for (GiTile &t : got)
    {
        --giLoading;
        const int si = (t.id & 1023) % 64, k = (t.id & 1023) / 64;
        GiSlot &s = giSlots[k][si];
        if (t.px.empty())
        {
            ++giFailed;
            if (t.wait >= 0)
                giPatience.failed(t.id, kGiSerials, giSerial, nowT, t.wait);
        }
        if (t.wait < 0)
            giPatience.came(t.id, kGiSerials);
        if (s.want != t.id)
            continue;   // the window moved on, and this slot asked for another tile since
        const bool gone = late(t);
        s.want = -1;
        if (t.px.empty())
        {
            s.failed(nowT, t.wait >= 0 ? giPatience.until : nowT + 20.0, giPatience.answers);
            continue;
        }
        if (gone)
            continue;
        s.fails = 0;
        s.x = s.wantX;
        s.y = s.wantY;
        s.ready = true;
        ++giLoaded;
        if (!open)
            giBarrier(cmd, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        open = true;
        const VulkanContext::StagingAlloc a = ctx.stagingAlloc(t.px.size());
        std::memcpy(a.ptr, t.px.data(), t.px.size());
        VkBufferImageCopy c[kMips] = {};
        VkDeviceSize off = 0;
        for (int m = 0, N = kTile; m < kMips; ++m, N /= 2)
        {
            c[m].bufferOffset = a.off + off;
            c[m].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)m, (uint32_t)k, 1};
            c[m].imageOffset = {(si % kGiTiles) * N, (si / kGiTiles) * N, 0};
            c[m].imageExtent = {(uint32_t)N, (uint32_t)N, 1};
            off += (VkDeviceSize)N * N * (giBlocks ? 1 : 4);
        }
        vkCmdCopyBufferToImage(cmd, a.buf, giImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kMips, c);
        if (++phoneShort_.groundUploads % 6 == 0)
            phoneGroundCut(cmd);
    }
    if (open)
        giBarrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);

    // What to ask for: the zooms a pixel can resolve from here (the nearest ground is under the eye or beside it), near before
    // far, what is ahead before what is behind, coarse a little before fine, nothing whose window is crossed faster than
    // it could load.
    const double agl = std::max((double)groundSpot_.height - (double)groundSpot_.terrain, 2.0);
    const double pixA = glm::radians((double)camera.fovYDeg) / std::max(1u, ctx.swapExtent.height);
    const int kMin = std::clamp((int)std::floor(std::log2(std::max(0.7 * agl * pixA / (double)u.giPx[0].w, 1.0))), 0, kGiZooms - 1);
    const double az = glm::radians((double)camera.azDeg), el = glm::radians((double)camera.elDeg);
    const double fx = std::sin(az) * std::cos(el), fy = -std::cos(az) * std::cos(el);   // (map axes: x east, y south)
    giMissing = 0;
    struct Cand { double key; int k, x, y; };
    std::vector<Cand> want;
    for (int k = 0; k < kGiZooms; ++k)
    {
        uint64_t mask = 0;
        const int n = 1 << (kGiZoomMax - k);
        const bool ask = on && ups && k >= kMin && speed < 1.5 * kTile * (double)u.giPx[k].w;
        for (int j = 0; j < kGiTiles; ++j)
            for (int i = 0; i < kGiTiles; ++i)
            {
                const int x = giWinX[k] + i, y = giWinY[k] + j;
                if (y < 0 || y >= n)
                    continue;
                GiSlot &s = giSlots[k][wrap(y, kGiTiles) * kGiTiles + wrap(x, kGiTiles)];
                if (on && s.ready && s.x == x && s.y == y)
                {
                    mask |= 1ull << (j * kGiTiles + i);
                    continue;
                }
                if (!ask)
                    continue;
                ++giMissing;
                if ((s.want >= 0 && s.wantX == x && s.wantY == y) || s.waits(x, y, nowT))
                    continue;
                const double dx = (double)x + 0.5 - px[k] / kTile, dy = (double)y + 0.5 - py[k] / kTile, d = std::sqrt(dx * dx + dy * dy);
                want.push_back({d - 1.2 * (dx * fx + dy * fy) / std::max(d, 1.0) + 0.8 * (kGiZooms - 1 - k), k, x, y});
            }
        u.giWin[k] = glm::ivec4(wrap(giWinX[k], kGiTiles), wrap(giWinY[k], kGiTiles), (int)(uint32_t)mask, (int)(uint32_t)(mask >> 32));
    }
    const int room = giPatience.room(nowT, kInFlight * more - giLoading);
    if (room > 0 && !want.empty())
    {
        const size_t take = std::min(want.size(), (size_t)room);
        std::partial_sort(want.begin(), want.begin() + (long)take, want.end(), [](const Cand &a, const Cand &b) { return a.key < b.key; });
        for (size_t i = 0; i < take; ++i)
        {
            const Cand &c = want[i];
            const int si = wrap(c.y, kGiTiles) * kGiTiles + wrap(c.x, kGiTiles), z = kGiZoomMax - c.k;
            GiSlot &s = giSlots[c.k][si];
            giSerial = (giSerial + 1) & (kGiSerials - 1);
            s.want = kGiIdBase | giSerial << 10 | (c.k * 64 + si);
            s.wantX = c.x;
            s.wantY = c.y;
            web_tile_request(1, s.want, z, wrap(c.x, 1 << z), c.y);
            giPatience.ask(nowT);
            ++giLoading;
        }
    }
}

nlohmann::json SatelliteSim::groundImageryState() const
{
    return {{"active", groundImageryActive()}, {"loaded", giLoaded}, {"loading", giLoading}, {"missing", giMissing}, {"failed", giFailed}, {"asked", giPatience.asked}, {"patience_s", giPatience.step}, {"waits_s", std::max(giPatience.until - glfwGetTime(), 0.0)},
            {"mb", (double)giBytesGot / 1048576.0}, {"decode_ms", giDecodeMs}};
}

#endif
