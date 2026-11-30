// TexBakeTool: offline multithreaded BC7 / BC4 texture baker for SatLightSim.
// Converts uncompressed JPG / raw RGBA8 static textures in assets/textures/ into
// pre-mipped .bc7 / .bc4 (.slbc) files with optional embedded CPU downsampled previews.
//
// Usage (from repo root):
//   build/Release/TexBakeTool.exe [--force] [--assets assets/textures]

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include "bc7enc.h"
#include "rgbcx.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "BcTexFormat.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

static float srgbToLinLUT[256];
static void initSrgbLUT() {
    for (int i = 0; i < 256; ++i) {
        float c = i / 255.0f;
        srgbToLinLUT[i] = (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
}
static inline uint8_t linToSrgbU8(float c) {
    c = std::clamp(c, 0.0f, 1.0f);
    float s = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
    return (uint8_t)std::clamp((int)std::lround(s * 255.0f), 0, 255);
}

static std::vector<uint8_t> downsampleRgba(const uint8_t *src, uint32_t sw, uint32_t sh,
                                           uint32_t dw, uint32_t dh, bool srgb) {
    std::vector<uint8_t> dst((size_t)dw * dh * 4);
    for (uint32_t y = 0; y < dh; ++y) {
        const uint32_t y0 = std::min(2u * y, sh - 1u);
        const uint32_t y1 = std::min(2u * y + 1u, sh - 1u);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t x0 = std::min(2u * x, sw - 1u);
            const uint32_t x1 = std::min(2u * x + 1u, sw - 1u);
            const uint8_t *p00 = &src[((size_t)y0 * sw + x0) * 4];
            const uint8_t *p10 = &src[((size_t)y0 * sw + x1) * 4];
            const uint8_t *p01 = &src[((size_t)y1 * sw + x0) * 4];
            const uint8_t *p11 = &src[((size_t)y1 * sw + x1) * 4];
            uint8_t *out = &dst[((size_t)y * dw + x) * 4];
            if (srgb) {
                for (int c = 0; c < 3; ++c) {
                    float avg = 0.25f * (srgbToLinLUT[p00[c]] + srgbToLinLUT[p10[c]] +
                                         srgbToLinLUT[p01[c]] + srgbToLinLUT[p11[c]]);
                    out[c] = linToSrgbU8(avg);
                }
                out[3] = (uint8_t)((p00[3] + p10[3] + p01[3] + p11[3] + 2u) / 4u);
            } else {
                for (int c = 0; c < 4; ++c)
                    out[c] = (uint8_t)((p00[c] + p10[c] + p01[c] + p11[c] + 2u) / 4u);
            }
        }
    }
    return dst;
}

static std::vector<uint8_t> downsampleR8(const uint8_t *src, uint32_t sw, uint32_t sh,
                                         uint32_t dw, uint32_t dh) {
    std::vector<uint8_t> dst((size_t)dw * dh);
    for (uint32_t y = 0; y < dh; ++y) {
        const uint32_t y0 = std::min(2u * y, sh - 1u);
        const uint32_t y1 = std::min(2u * y + 1u, sh - 1u);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t x0 = std::min(2u * x, sw - 1u);
            const uint32_t x1 = std::min(2u * x + 1u, sw - 1u);
            uint32_t s = src[(size_t)y0 * sw + x0] + src[(size_t)y0 * sw + x1] +
                         src[(size_t)y1 * sw + x0] + src[(size_t)y1 * sw + x1];
            dst[(size_t)y * dw + x] = (uint8_t)((s + 2u) / 4u);
        }
    }
    return dst;
}

static void encodeMipBC7(const uint8_t *rgba, uint32_t w, uint32_t h, uint8_t *dstBlocks,
                         const bc7enc_compress_block_params &params, unsigned nThreads) {
    const uint32_t bx = (w + 3u) / 4u;
    const uint32_t by = (h + 3u) / 4u;
    std::atomic<uint32_t> nextRow{0};
    auto worker = [&]() {
        uint8_t block[64];
        for (;;) {
            uint32_t ty = nextRow.fetch_add(1, std::memory_order_relaxed);
            if (ty >= by)
                break;
            for (uint32_t tx = 0; tx < bx; ++tx) {
                for (uint32_t py = 0; py < 4; ++py) {
                    const uint32_t sy = std::min(ty * 4u + py, h - 1u);
                    for (uint32_t px = 0; px < 4; ++px) {
                        const uint32_t sx = std::min(tx * 4u + px, w - 1u);
                        std::memcpy(&block[(py * 4u + px) * 4u], &rgba[((size_t)sy * w + sx) * 4u], 4);
                    }
                }
                bc7enc_compress_block(dstBlocks + ((size_t)ty * bx + tx) * 16u, block, &params);
            }
        }
    };
    const unsigned useThreads = std::min<unsigned>(nThreads, std::max(1u, by));
    if (useThreads <= 1) {
        worker();
        return;
    }
    std::vector<std::thread> threads;
    threads.reserve(useThreads);
    for (unsigned t = 0; t < useThreads; ++t)
        threads.emplace_back(worker);
    for (auto &th : threads)
        th.join();
}

static void encodeMipBC4(const uint8_t *r8, uint32_t w, uint32_t h, uint8_t *dstBlocks, unsigned nThreads) {
    const uint32_t bx = (w + 3u) / 4u;
    const uint32_t by = (h + 3u) / 4u;
    std::atomic<uint32_t> nextRow{0};
    auto worker = [&]() {
        uint8_t block[16];
        for (;;) {
            uint32_t ty = nextRow.fetch_add(1, std::memory_order_relaxed);
            if (ty >= by)
                break;
            for (uint32_t tx = 0; tx < bx; ++tx) {
                for (uint32_t py = 0; py < 4; ++py) {
                    const uint32_t sy = std::min(ty * 4u + py, h - 1u);
                    for (uint32_t px = 0; px < 4; ++px) {
                        const uint32_t sx = std::min(tx * 4u + px, w - 1u);
                        block[py * 4u + px] = r8[(size_t)sy * w + sx];
                    }
                }
                rgbcx::encode_bc4(dstBlocks + ((size_t)ty * bx + tx) * 8u, block, 1);
            }
        }
    };
    const unsigned useThreads = std::min<unsigned>(nThreads, std::max(1u, by));
    if (useThreads <= 1) {
        worker();
        return;
    }
    std::vector<std::thread> threads;
    threads.reserve(useThreads);
    for (unsigned t = 0; t < useThreads; ++t)
        threads.emplace_back(worker);
    for (auto &th : threads)
        th.join();
}

static bool isUpToDate(const fs::path &src, const fs::path &dst, bool force) {
    if (force || !fs::exists(dst))
        return false;
    std::error_code ec;
    return fs::last_write_time(dst, ec) >= fs::last_write_time(src, ec) && !ec;
}

static bool writeSlbc(const fs::path &dst, const slbc::Header &hdr,
                      const std::vector<uint8_t> &preview, const std::vector<uint8_t> &bcData) {
    FILE *f = std::fopen(dst.string().c_str(), "wb");
    if (!f) {
        std::cerr << "ERROR: cannot write " << dst << "\n";
        return false;
    }
    bool ok = std::fwrite(&hdr, sizeof(hdr), 1, f) == 1;
    if (ok && !preview.empty())
        ok = std::fwrite(preview.data(), 1, preview.size(), f) == preview.size();
    if (ok && !bcData.empty())
        ok = std::fwrite(bcData.data(), 1, bcData.size(), f) == bcData.size();
    std::fclose(f);
    return ok;
}

enum PreviewKind { kNoPreview = 0, kEarthDayRgb, kEarthNightLuma, kEarthCloudsR8 };

static bool bakeImage2D(const fs::path &src, const fs::path &dst, uint32_t slbcFmt,
                        PreviewKind previewKind, bool force, unsigned nThreads) {
    if (!fs::exists(src)) {
        std::cout << "  skip (missing): " << src.filename().string() << "\n";
        return true;
    }
    if (isUpToDate(src, dst, force)) {
        std::cout << "  up-to-date: " << dst.filename().string() << "\n";
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const bool isBC4 = (slbcFmt == slbc::kBC4_UNORM);
    const bool isSrgb = (slbcFmt == slbc::kBC7_SRGB);

    int w = 0, h = 0, ch = 0;
    stbi_uc *pixels = stbi_load(src.string().c_str(), &w, &h, &ch, isBC4 ? 1 : 4);
    if (!pixels) {
        std::cerr << "ERROR: stbi_load failed for " << src << "\n";
        return false;
    }

    uint32_t prevW = 0, prevH = 0, prevCh = 0;
    std::vector<uint8_t> preview;
    if (previewKind == kEarthDayRgb) {
        prevW = 2048; prevH = 1024; prevCh = 3;
        preview.assign((size_t)prevW * prevH * 3, 0);
        for (uint32_t cy = 0; cy < prevH; ++cy) {
            const int y0 = (int)(cy * (uint32_t)h / prevH);
            const int y1 = std::max(y0 + 1, (int)((cy + 1u) * (uint32_t)h / prevH));
            for (uint32_t cx = 0; cx < prevW; ++cx) {
                const int x0 = (int)(cx * (uint32_t)w / prevW);
                const int x1 = std::max(x0 + 1, (int)((cx + 1u) * (uint32_t)w / prevW));
                uint32_t sum[3] = {0, 0, 0}, n = 0;
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x, ++n)
                        for (int k = 0; k < 3; ++k)
                            sum[k] += pixels[((size_t)y * w + x) * 4 + k];
                for (int k = 0; k < 3; ++k)
                    preview[((size_t)cy * prevW + cx) * 3 + k] = (uint8_t)(sum[k] / std::max(1u, n));
            }
        }
    } else if (previewKind == kEarthNightLuma) {
        prevW = 2160; prevH = 1080; prevCh = 1;
        preview.assign((size_t)prevW * prevH, 0);
        for (uint32_t cy = 0; cy < prevH; ++cy) {
            const int sy0 = (int)(cy * (uint32_t)h / prevH);
            const int sy1 = std::max(sy0 + 1, (int)((cy + 1u) * (uint32_t)h / prevH));
            for (uint32_t cx = 0; cx < prevW; ++cx) {
                const int sx0 = (int)(cx * (uint32_t)w / prevW);
                const int sx1 = std::max(sx0 + 1, (int)((cx + 1u) * (uint32_t)w / prevW));
                float sum = 0.0f;
                int count = 0;
                for (int sy = sy0; sy < sy1; ++sy)
                    for (int sx = sx0; sx < sx1; ++sx, ++count) {
                        const uint8_t *px = &pixels[((size_t)sy * w + sx) * 4];
                        sum += 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
                    }
                preview[(size_t)cy * prevW + cx] = (uint8_t)std::clamp(sum / (float)std::max(1, count), 0.0f, 255.0f);
            }
        }
    } else if (previewKind == kEarthCloudsR8) {
        prevW = 1024; prevH = 512; prevCh = 1;
        preview.assign((size_t)prevW * prevH, 0);
        for (uint32_t cy = 0; cy < prevH; ++cy) {
            const int y0 = (int)(cy * (uint32_t)h / prevH);
            const int y1 = std::max(y0 + 1, (int)((cy + 1u) * (uint32_t)h / prevH));
            for (uint32_t cx = 0; cx < prevW; ++cx) {
                const int x0 = (int)(cx * (uint32_t)w / prevW);
                const int x1 = std::max(x0 + 1, (int)((cx + 1u) * (uint32_t)w / prevW));
                uint32_t sum = 0, n = 0;
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x, ++n)
                        sum += pixels[(size_t)y * w + x];
                preview[(size_t)cy * prevW + cx] = (uint8_t)(sum / std::max(1u, n));
            }
        }
    }

    const uint32_t uw = (uint32_t)w, uh = (uint32_t)h;
    const uint32_t mips = (uint32_t)std::floor(std::log2((float)std::max(uw, uh))) + 1u;
    const uint64_t totalBytes = slbc::totalBcBytes(slbcFmt, uw, uh, 1, mips);
    std::vector<uint8_t> bcData((size_t)totalBytes);

    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    params.m_max_partitions = 16;
    params.m_uber_level = 0;
    if (!isSrgb)
        bc7enc_compress_block_params_init_linear_weights(&params);

    std::vector<uint8_t> cur(pixels, pixels + (size_t)uw * uh * (isBC4 ? 1u : 4u));
    stbi_image_free(pixels);

    uint64_t off = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        const uint32_t mw = std::max(1u, uw >> m);
        const uint32_t mh = std::max(1u, uh >> m);
        const uint64_t mBytes = slbc::mipLayerBytes(slbcFmt, uw, uh, m);
        if (isBC4)
            encodeMipBC4(cur.data(), mw, mh, bcData.data() + off, nThreads);
        else
            encodeMipBC7(cur.data(), mw, mh, bcData.data() + off, params, nThreads);
        off += mBytes;
        if (m + 1 < mips) {
            const uint32_t nw = std::max(1u, uw >> (m + 1));
            const uint32_t nh = std::max(1u, uh >> (m + 1));
            cur = isBC4 ? downsampleR8(cur.data(), mw, mh, nw, nh)
                        : downsampleRgba(cur.data(), mw, mh, nw, nh, isSrgb);
        }
    }

    slbc::Header hdr{};
    std::memcpy(hdr.magic, slbc::kMagic, 4);
    hdr.version = slbc::kVersion;
    hdr.format = slbcFmt;
    hdr.width = uw;
    hdr.height = uh;
    hdr.layers = 1;
    hdr.mips = mips;
    hdr.cpuPreviewW = prevW;
    hdr.cpuPreviewH = prevH;
    hdr.cpuPreviewCh = prevCh;
    hdr.bcDataBytes = totalBytes;

    if (!writeSlbc(dst, hdr, preview, bcData))
        return false;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  baked %-28s %ux%u, %u mips, %.2f MB (%.0f ms)\n",
                dst.filename().string().c_str(), uw, uh, mips,
                (double)(sizeof(hdr) + preview.size() + bcData.size()) / (1024.0 * 1024.0), ms);
    return true;
}

static bool bakeTerrainMaterials(const fs::path &src, const fs::path &dst, bool force, unsigned nThreads) {
    if (!fs::exists(src)) {
        std::cout << "  skip (missing): " << src.filename().string() << "\n";
        return true;
    }
    if (isUpToDate(src, dst, force)) {
        std::cout << "  up-to-date: " << dst.filename().string() << "\n";
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    FILE *f = std::fopen(src.string().c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint32_t hdrIn[3];
    bool ok = std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "SLTA", 4) == 0 &&
              std::fread(hdrIn, 4, 3, f) == 3;
    const uint32_t w = hdrIn[0], h = hdrIn[1], layers = hdrIn[2];
    std::vector<uint8_t> base;
    if (ok) {
        base.resize((size_t)w * h * layers * 4);
        ok = std::fread(base.data(), 1, base.size(), f) == base.size();
    }
    std::fclose(f);
    if (!ok) {
        std::cerr << "ERROR: failed reading " << src << "\n";
        return false;
    }
    uint32_t mips = 1;
    while ((w >> mips) > 0 || (h >> mips) > 0)
        ++mips;

    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    bc7enc_compress_block_params_init_linear_weights(&params);
    params.m_max_partitions = 32;
    params.m_uber_level = 0;

    const uint64_t totalBytes = slbc::totalBcBytes(slbc::kBC7_UNORM, w, h, layers, mips);
    std::vector<uint8_t> bcData((size_t)totalBytes);

    std::vector<uint8_t> cur = std::move(base);
    uint64_t off = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        const uint32_t mw = std::max(1u, w >> m);
        const uint32_t mh = std::max(1u, h >> m);
        const uint64_t layerBcBytes = slbc::mipLayerBytes(slbc::kBC7_UNORM, w, h, m);
        for (uint32_t l = 0; l < layers; ++l) {
            const uint8_t *layerPtr = &cur[(size_t)l * mw * mh * 4];
            encodeMipBC7(layerPtr, mw, mh, bcData.data() + off, params, nThreads);
            off += layerBcBytes;
        }
        if (m + 1 < mips) {
            const uint32_t nw = std::max(1u, w >> (m + 1));
            const uint32_t nh = std::max(1u, h >> (m + 1));
            std::vector<uint8_t> next((size_t)nw * nh * layers * 4);
            for (uint32_t l = 0; l < layers; ++l) {
                auto dn = downsampleRgba(&cur[(size_t)l * mw * mh * 4], mw, mh, nw, nh, false);
                std::memcpy(&next[(size_t)l * nw * nh * 4], dn.data(), dn.size());
            }
            cur = std::move(next);
        }
    }

    slbc::Header hdr{};
    std::memcpy(hdr.magic, slbc::kMagic, 4);
    hdr.version = slbc::kVersion;
    hdr.format = slbc::kBC7_UNORM;
    hdr.width = w;
    hdr.height = h;
    hdr.layers = layers;
    hdr.mips = mips;
    hdr.bcDataBytes = totalBytes;
    if (!writeSlbc(dst, hdr, {}, bcData))
        return false;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  baked %-28s %ux%ux%u, %u mips, %.2f MB (%.0f ms)\n",
                dst.filename().string().c_str(), w, h, layers, mips,
                (double)(sizeof(hdr) + bcData.size()) / (1024.0 * 1024.0), ms);
    return true;
}

static bool bakePlanetMaps(const fs::path &src, const fs::path &dst, bool force, unsigned nThreads) {
    if (!fs::exists(src)) {
        std::cout << "  skip (missing): " << src.filename().string() << "\n";
        return true;
    }
    if (isUpToDate(src, dst, force)) {
        std::cout << "  up-to-date: " << dst.filename().string() << "\n";
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    FILE *f = std::fopen(src.string().c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint32_t hdrIn[4];
    bool ok = std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "SLPL", 4) == 0 &&
              std::fread(hdrIn, 4, 4, f) == 4;
    const uint32_t w = hdrIn[0], h = hdrIn[1], layers = hdrIn[2], mips = hdrIn[3];
    size_t rawTotal = 0;
    if (ok) {
        for (uint32_t m = 0; m < mips; ++m)
            rawTotal += (size_t)std::max(1u, w >> m) * std::max(1u, h >> m) * 4 * layers;
    }
    std::vector<uint8_t> raw(rawTotal);
    if (ok)
        ok = std::fread(raw.data(), 1, rawTotal, f) == rawTotal;
    std::fclose(f);
    if (!ok) {
        std::cerr << "ERROR: failed reading " << src << "\n";
        return false;
    }

    bc7enc_compress_block_params params;
    bc7enc_compress_block_params_init(&params);
    bc7enc_compress_block_params_init_linear_weights(&params);
    params.m_max_partitions = 32;
    params.m_uber_level = 0;

    const uint64_t totalBytes = slbc::totalBcBytes(slbc::kBC7_UNORM, w, h, layers, mips);
    std::vector<uint8_t> bcData((size_t)totalBytes);
    size_t inOff = 0;
    uint64_t outOff = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        const uint32_t mw = std::max(1u, w >> m);
        const uint32_t mh = std::max(1u, h >> m);
        const size_t layerRawBytes = (size_t)mw * mh * 4;
        const uint64_t layerBcBytes = slbc::mipLayerBytes(slbc::kBC7_UNORM, w, h, m);
        for (uint32_t l = 0; l < layers; ++l) {
            encodeMipBC7(raw.data() + inOff, mw, mh, bcData.data() + outOff, params, nThreads);
            inOff += layerRawBytes;
            outOff += layerBcBytes;
        }
    }

    slbc::Header hdr{};
    std::memcpy(hdr.magic, slbc::kMagic, 4);
    hdr.version = slbc::kVersion;
    hdr.format = slbc::kBC7_UNORM;
    hdr.width = w;
    hdr.height = h;
    hdr.layers = layers;
    hdr.mips = mips;
    hdr.bcDataBytes = totalBytes;
    if (!writeSlbc(dst, hdr, {}, bcData))
        return false;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  baked %-28s %ux%ux%u, %u mips, %.2f MB (%.0f ms)\n",
                dst.filename().string().c_str(), w, h, layers, mips,
                (double)(sizeof(hdr) + bcData.size()) / (1024.0 * 1024.0), ms);
    return true;
}

int main(int argc, char **argv) {
    bool force = false;
    fs::path dir = "assets/textures";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--force")
            force = true;
        else if (a == "--assets" && i + 1 < argc)
            dir = argv[++i];
    }

    initSrgbLUT();
    bc7enc_compress_block_init();
    rgbcx::init();

    const unsigned nThreads = std::max(1u, std::thread::hardware_concurrency());
    std::cout << "TexBakeTool: baking BC7/BC4 textures in " << dir << " (" << nThreads << " threads)\n";
    const auto tAll = std::chrono::steady_clock::now();

    bool ok = true;
    ok &= bakeImage2D(dir / "8k_earth_daymap.jpg",   dir / "8k_earth_daymap.bc7",   slbc::kBC7_SRGB,  kEarthDayRgb,    force, nThreads);
    ok &= bakeImage2D(dir / "8k_earth_nightmap.jpg", dir / "8k_earth_nightmap.bc7", slbc::kBC7_SRGB,  kEarthNightLuma, force, nThreads);
    ok &= bakeImage2D(dir / "8k_earth_clouds.jpg",   dir / "8k_earth_clouds.bc4",   slbc::kBC4_UNORM, kEarthCloudsR8,  force, nThreads);
    ok &= bakeImage2D(dir / "city_day_detail.jpg",   dir / "city_day_detail.bc7",   slbc::kBC7_SRGB,  kNoPreview,      force, nThreads);
    ok &= bakeImage2D(dir / "city_night_detail.jpg", dir / "city_night_detail.bc7", slbc::kBC7_SRGB,  kNoPreview,      force, nThreads);
    ok &= bakeTerrainMaterials(dir / "terrain_materials.rgba8", dir / "terrain_materials.bc7", force, nThreads);
    ok &= bakePlanetMaps(dir / "planet_maps.rgba8", dir / "planet_maps.bc7", force, nThreads);

    const double totalS = std::chrono::duration<double>(std::chrono::steady_clock::now() - tAll).count();
    std::printf("TexBakeTool: %s in %.2f s\n", ok ? "DONE" : "FAILED", totalS);
    return ok ? 0 : 1;
}
