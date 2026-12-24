#pragma once
// Shared header for SatLightSim pre-baked BCn texture files (.bc7 / .bc4).
// Generated offline by TexBakeTool and loaded directly into Vulkan compressed textures
// with zero CPU JPEG/PNG decoding and zero GPU mipmap blits.

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace slbc {

constexpr char kMagic[4] = {'S', 'L', 'B', 'C'};
constexpr uint32_t kVersion = 1u;

enum Format : uint32_t {
    kBC7_UNORM = 1u, // VK_FORMAT_BC7_UNORM_BLOCK (16 bytes / 4x4 block)
    kBC7_SRGB  = 2u, // VK_FORMAT_BC7_SRGB_BLOCK  (16 bytes / 4x4 block)
    kBC4_UNORM = 3u, // VK_FORMAT_BC4_UNORM_BLOCK ( 8 bytes / 4x4 block)
    kASTC_UNORM = 4u, // VK_FORMAT_ASTC_4x4_UNORM_BLOCK (16 bytes): a phone's files (web/tools/phone_maps.py)
    kASTC_SRGB  = 5u, // VK_FORMAT_ASTC_4x4_SRGB_BLOCK
};

#pragma pack(push, 1)
struct Header {
    char     magic[4];
    uint32_t version;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
    uint32_t mips;
    uint32_t cpuPreviewW;
    uint32_t cpuPreviewH;
    uint32_t cpuPreviewCh; // 0 = none, 1 = R8, 3 = RGB8
    uint64_t bcDataBytes;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 48, "slbc::Header must be 48 bytes");

inline uint32_t blockBytes(uint32_t fmt) {
    return (fmt == kBC4_UNORM) ? 8u : 16u;
}

inline uint64_t mipLayerBytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t mip) {
    const uint32_t mw = std::max(1u, w >> mip);
    const uint32_t mh = std::max(1u, h >> mip);
    const uint64_t bx = (mw + 3u) / 4u;
    const uint64_t by = (mh + 3u) / 4u;
    return bx * by * (uint64_t)blockBytes(fmt);
}

inline uint64_t totalBcBytes(uint32_t fmt, uint32_t w, uint32_t h, uint32_t layers, uint32_t mips) {
    uint64_t sum = 0;
    for (uint32_t m = 0; m < mips; ++m)
        sum += mipLayerBytes(fmt, w, h, m) * (uint64_t)layers;
    return sum;
}

inline bool validHeader(const Header &h) {
    if (std::memcmp(h.magic, kMagic, 4) != 0 || h.version != kVersion)
        return false;
    if (h.format < kBC7_UNORM || h.format > kASTC_SRGB)
        return false;
    if (h.width == 0 || h.width > 16384 || h.height == 0 || h.height > 16384)
        return false;
    if (h.layers == 0 || h.layers > 64 || h.mips == 0 || h.mips > 16)
        return false;
    if (h.cpuPreviewCh != 0 && h.cpuPreviewCh != 1 && h.cpuPreviewCh != 3)
        return false;
    return h.bcDataBytes == totalBcBytes(h.format, h.width, h.height, h.layers, h.mips);
}

} // namespace slbc
