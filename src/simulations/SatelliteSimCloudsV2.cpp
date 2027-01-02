// SatelliteSimCloudsV2.cpp — clouds v2 (.plans/CLOUDS_V2_PLAN.md, phases 1 + 2).
//
// Owns everything v2 adds: the init-time bakes (three 3D noise volumes and the weather cube built
// from the real-Earth map), the CloudV2Params UBO, and the two per-frame passes that run just before
// cloud_march.comp:
//   cloud_v2_march.comp    one pixel of each 2x2 half-res block per frame (quarter the rays)
//   cloud_v2_resolve.comp  every half-res pixel: new sample over reprojected history, or history
// then a copy of the result into the history image for the next frame.
//
// cloud_march.comp composites the resolved result in place of its own cloudMarchCS whenever
// GpuCloudParams::cloudsV2 is set (bindings 15-20 of its set, written by
// writeCloudsV2ConsumerDescriptors); beam_self_march.comp occludes beams with the same field
// (its bindings 5-8). v1 is untouched and remains the default until phase 7.
//
// All screen-sized v2 images live permanently in VK_IMAGE_LAYOUT_GENERAL: they are written as
// storage images, read as sampled images and copied, and GENERAL serves all three, so the passes
// need memory barriers only — no layout bookkeeping to get out of step.

#include "../FrameProfile.h"
#include "SatelliteSim.h"

#include "Log.h"
#include "../Phone.h"

#include <atomic>
#include <bitset>
#include <bit>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace
{
constexpr uint32_t kCv2NoiseRes = 128;
constexpr uint32_t kCv2NoiseMips = 8;     // 128 .. 1: the field reads them at the pixel footprint
// 2048 (2026-10-25): the finest level matches the 8K source map (~5 km); every other level keeps the scale it had at
// 1024 one index up (the shaders read them through CV2_WX_LOD, logical mip + 1). From orbit the 10-km texels showed as
// square cells and stair-stepped cloud edges round a hurricane.
// (A phone, whose tiers have no clouds, keeps 512: 8 MB for 128, and vkwgpu holds each twice. Its own clouds read a cube of 1024, made with them: phoneWx_.)
const uint32_t kCv2WeatherFace = phone::active() ? 512u : 2048u;
uint32_t gWxFace = kCv2WeatherFace;       // the cube the bakes write: phoneWxSwap
int gWxLod = 0;                           // which of the desktop's levels its level 0 is
constexpr uint32_t kCv2WeatherMips = 9;   // 2048 .. 8

VkImageView makeView(VkDevice dev, VkImage img, VkImageViewType type, VkFormat fmt,
                     uint32_t baseMip, uint32_t mips, uint32_t layers)
{
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = img;
    vci.viewType = type;
    vci.format = fmt;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, baseMip, mips, 0, layers};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(dev, &vci, nullptr, &v) != VK_SUCCESS)
        throw std::runtime_error("clouds v2: vkCreateImageView failed");
    return v;
}

// Whole-image layout transition (all mips/layers) — ctx.imageBarrier only does mip 0 / layer 0.
void transitionAll(VkCommandBuffer cmd, VkImage img, uint32_t mips, uint32_t layers,
                   VkImageLayout from, VkImageLayout to,
                   VkAccessFlags srcA, VkAccessFlags dstA,
                   VkPipelineStageFlags srcS, VkPipelineStageFlags dstS)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = srcA;
    b.dstAccessMask = dstA;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, layers};
    vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
}

void memoryBarrier(VkCommandBuffer cmd, VkAccessFlags srcA, VkAccessFlags dstA,
                   VkPipelineStageFlags srcS, VkPipelineStageFlags dstS)
{
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = srcA;
    mb.dstAccessMask = dstA;
    vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// wg: the workgroup size as specialization constants 0/1 (a shader declaring local_size_x_id /
// local_size_y_id); null = the shader's own.
// Specialization constant 4 on every pipeline (shaders without it ignore the entry): storms through the cumulus field
// (clouds_v2.storm_unified; the march's kCv2StormSpec), so the march carries only the storm path in use: both behind a
// uniform cost the march ~0.6 ms in views without storms (code size). Set before the pipelines are (re)built.
static uint32_t gCv2StormSpec = 1u;
// The lightning pass: one pipeline, or in the browser one for each of its jobs (cloud_v2_lightning.comp CV2_LT_PART).
#ifdef __EMSCRIPTEN__
static constexpr const char *kCv2LtSpv[5] = {
    "shaders/cloud_v2_lightning_0.comp.spv", "shaders/cloud_v2_lightning_1.comp.spv", "shaders/cloud_v2_lightning_2.comp.spv",
    "shaders/cloud_v2_lightning_3.comp.spv", "shaders/cloud_v2_lightning_4.comp.spv"};
#else
static constexpr const char *kCv2LtSpv[1] = {"shaders/cloud_v2_lightning.comp.spv"};
#endif
VkPipeline makeComputePipeline(VulkanContext &ctx, const char *spv, VkPipelineLayout layout,
                               const uint32_t *wg = nullptr, uint32_t nSpec = 2)
{
    VkShaderModule mod = ctx.loadShader(spv);
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = mod;
    stage.pName = "main";
    if (!wg) nSpec = 0;
    VkSpecializationMapEntry wgMap[5] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}, {4, 16, 4}};
    uint32_t specData[5] = {0u, 0u, 0u, 0u, 0u};
    for (uint32_t i = 0; i < nSpec && i < 4; ++i) specData[i] = wg[i];
    specData[4] = gCv2StormSpec;
    VkSpecializationMapEntry entries[5];
    for (uint32_t i = 0; i < nSpec && i < 4; ++i) entries[i] = wgMap[i];
    entries[std::min(nSpec, 4u)] = wgMap[4];
    VkSpecializationInfo wgSpec{std::min(nSpec, 4u) + 1u, entries, sizeof(specData), specData};
    stage.pSpecializationInfo = &wgSpec;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = layout;
    if (ctx.pipelineStatsSupported && ctx.capturePipelineStats)
        ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p) != VK_SUCCESS)
        throw std::runtime_error(std::string("clouds v2: failed to create pipeline ") + spv);
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    return p;
}

struct ComputePipeJob
{
    VkPipeline *out = nullptr;
    const char *spv = nullptr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    uint32_t spec[4] = {};
    uint32_t nSpec = 0;
};

// Compile independent compute pipelines across CPU threads sharing ctx.pipelineCache.
// Vulkan guarantees thread-safe concurrent vkCreateComputePipelines calls against a shared VkPipelineCache.
void makeComputePipelinesBatch(VulkanContext &ctx, const std::vector<ComputePipeJob> &jobs)
{
    if (jobs.empty())
        return;
    const size_t nThreads = std::min<size_t>(jobs.size(), std::clamp<size_t>(std::thread::hardware_concurrency(), 1u, 8u));
    if (nThreads <= 1)
    {
        for (const ComputePipeJob &j : jobs)
            *j.out = makeComputePipeline(ctx, j.spv, j.layout, j.nSpec ? j.spec : nullptr, j.nSpec);
        return;
    }
    std::atomic<size_t> next{0};
    std::mutex errMtx;
    std::string firstErr;
    auto worker = [&]()
    {
        for (size_t i = next.fetch_add(1); i < jobs.size(); i = next.fetch_add(1))
        {
            const ComputePipeJob &j = jobs[i];
            try
            {
                VkPipeline p = makeComputePipeline(ctx, j.spv, j.layout, j.nSpec ? j.spec : nullptr, j.nSpec);
                *j.out = p;
            }
            catch (const std::exception &e)
            {
                std::lock_guard<std::mutex> lk(errMtx);
                if (firstErr.empty())
                    firstErr = e.what();
            }
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(nThreads - 1);
    for (size_t t = 0; t + 1 < nThreads; ++t)
        threads.emplace_back(worker);
    worker();
    for (std::thread &t : threads)
        t.join();
    if (!firstErr.empty())
        throw std::runtime_error(firstErr);
}

VkDescriptorSetLayout makeSetLayout(VkDevice dev, const std::vector<VkDescriptorType> &types)
{
    std::vector<VkDescriptorSetLayoutBinding> b(types.size());
    for (size_t i = 0; i < types.size(); ++i)
        b[i] = {(uint32_t)i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = (uint32_t)b.size();
    li.pBindings = b.data();
    VkDescriptorSetLayout l = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(dev, &li, nullptr, &l);
    return l;
}

VkWriteDescriptorSet imageWrite(VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
                                const VkDescriptorImageInfo *info)
{
    return {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, binding, 0, 1, type, info, nullptr, nullptr};
}
VkWriteDescriptorSet bufferWrite(VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
                                 const VkDescriptorBufferInfo *info)
{
    return {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, binding, 0, 1, type, nullptr, info, nullptr};
}

double fracPos(double x) { return x - std::floor(x); }

// Box-filtered 3D mip chain by blits. Mip 0 in GENERAL on entry (just baked); every mip in
// SHADER_READ_ONLY_OPTIMAL on return.
void genMips3D(VkCommandBuffer cmd, VkImage img, uint32_t size, uint32_t mips)
{
    auto barrier = [&](uint32_t mip, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
                       VkPipelineStageFlags ss, VkPipelineStageFlags ds)
    {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = sa;
        b.dstAccessMask = da;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    barrier(0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    for (uint32_t m = 1; m < mips; ++m)
    {
        int32_t s0 = (int32_t)std::max(1u, size >> (m - 1)), s1 = (int32_t)std::max(1u, size >> m);
        barrier(m, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
        blit.srcOffsets[1] = {s0, s0, s0};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
        blit.dstOffsets[1] = {s1, s1, s1};
        vkCmdBlitImage(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_LINEAR);
        barrier(m, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);
}
} // namespace

// ─── createCloudsV2 ───────────────────────────────────────────────────────────────────────────────
// After createGlowResources (needs the Earth textures, beamCloudLightBuf, terrainFrameBuf and the
// scene depth image). Bakes run once here with one-shot command buffers.

// A 64x64 tileable blue-noise tile by void and cluster (Ulichney 1993): 8-bit ranks, row-major. The
// march's ray jitter in fast flight: its error sits at high spatial frequencies, which the resolve's 3x3
// motion filter removes (white noise leaves clumps; IGN's smooth diagonals lined the steps up into bands).
static std::vector<uint8_t> makeBlueNoise64()
{
    const int N = 64, NN = N * N;
    std::vector<float> ker(NN);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x)
        {
            const int dx = std::min(x, N - x), dy = std::min(y, N - y);
            ker[y * N + x] = std::exp(-(float)(dx * dx + dy * dy) / (2.0f * 1.5f * 1.5f));
        }
    auto splat = [&](std::vector<float> &E, int p, float s) {
        const int px = p % N, py = p / N;
        for (int y = 0; y < N; ++y)
        {
            const float *kr = &ker[((y - py + N) & (N - 1)) * N];
            float *er = &E[y * N];
            for (int x = 0; x < N; ++x)
                er[x] += s * kr[(x - px + N) & (N - 1)];
        }
    };
    auto extreme = [&](const std::vector<float> &E, const std::vector<uint8_t> &b, uint8_t want, bool mx) {
        int best = -1;
        for (int i = 0; i < NN; ++i)
            if (b[i] == want && (best < 0 || (mx ? E[i] > E[best] : E[i] < E[best])))
                best = i;
        return best;
    };
    // The initial pattern: a tenth of the cells, then relaxed until the tightest cluster IS the largest void.
    std::vector<uint8_t> bits(NN, 0);
    std::vector<float> E(NN, 0.0f);
    uint32_t rng = 0x9E3779B9u;
    int ones = 0;
    while (ones < NN / 10)
    {
        rng = rng * 1664525u + 1013904223u;
        const int p = (int)((rng >> 8) % (uint32_t)NN);
        if (bits[p]) continue;
        bits[p] = 1; splat(E, p, 1.0f); ++ones;
    }
    for (int it = 0; it < NN; ++it)
    {
        const int c = extreme(E, bits, 1, true);
        bits[c] = 0; splat(E, c, -1.0f);
        const int v = extreme(E, bits, 0, false);
        bits[v] = 1; splat(E, v, 1.0f);
        if (v == c) break;
    }
    std::vector<int> rank(NN, 0);
    {   // Ranks below the initial count: remove the tightest cluster, one at a time.
        std::vector<uint8_t> b = bits;
        std::vector<float> e = E;
        for (int r = ones - 1; r >= 0; --r)
        {
            const int c = extreme(e, b, 1, true);
            rank[c] = r; b[c] = 0; splat(e, c, -1.0f);
        }
    }
    // Ranks above it: fill the largest void, one at a time.
    for (int r = ones; r < NN; ++r)
    {
        const int v = extreme(E, bits, 0, false);
        rank[v] = r; bits[v] = 1; splat(E, v, 1.0f);
    }
    std::vector<uint8_t> out(NN);
    for (int i = 0; i < NN; ++i)
        out[i] = (uint8_t)((rank[i] * 256) / NN);
    return out;
}

void cv2NoiseMips(VkCommandBuffer cmd, VkImage img) { genMips3D(cmd, img, kCv2NoiseRes, kCv2NoiseMips); } // (SatelliteSimPhoneClouds.cpp)

void SatelliteSim::bakeCv2NoiseMode(VulkanContext &ctx, int mode)
{
    VkDevice dev = ctx.device;
    constexpr int kBakes = 6;
    if (mode < 0 || mode >= kBakes)
        return;
    VkImage *imgs[kBakes] = {&cv2ShapeImg, &cv2DetailImg, &cv2MesoImg, &cv2ShapeCapsImg, &cv2ShapeBillowImg,
                             &cv2DetailBillowImg};
    VmaAllocation *mems[kBakes] = {&cv2ShapeMem, &cv2DetailMem, &cv2MesoMem, &cv2ShapeCapsMem, &cv2ShapeBillowMem,
                                    &cv2DetailBillowMem};
    VkImageView *views[kBakes] = {&cv2ShapeView, &cv2DetailView, &cv2MesoView, &cv2ShapeCapsView, &cv2ShapeBillowView,
                                  &cv2DetailBillowView};
    if (*imgs[mode] != VK_NULL_HANDLE)
        return;
    ctx.createImage(kCv2NoiseRes, kCv2NoiseRes, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    *imgs[mode], *mems[mode], kCv2NoiseMips, kCv2NoiseRes);
    *views[mode] = makeView(dev, *imgs[mode], VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, 0, kCv2NoiseMips, 1);

    VkDescriptorSetLayout bl = makeSetLayout(dev, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE});
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &bl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &pli, nullptr, &pl);
    VkPipeline pipe = makeComputePipeline(ctx, "shaders/cloud_v2_noise.comp.spv", pl);

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(dev, &pi, nullptr, &pool);
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &bl;
    vkAllocateDescriptorSets(dev, &ai, &set);

    VkImageView bakeView = makeView(dev, *imgs[mode], VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, 0, 1, 1);
    VkDescriptorImageInfo ii{VK_NULL_HANDLE, bakeView, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = imageWrite(set, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii);
    vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr); // temporary single-use set

    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    ctx.imageBarrier(cmd, *imgs[mode], 0, VK_ACCESS_SHADER_WRITE_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, nullptr);
    int32_t pcv[2] = {mode, mode == 5 ? 17 + 31 : mode >= 3 ? 17 : 17 + mode * 31};
    vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pcv);
    vkCmdDispatch(cmd, kCv2NoiseRes / 8, kCv2NoiseRes / 8, kCv2NoiseRes / 8);
    genMips3D(cmd, *imgs[mode], kCv2NoiseRes, kCv2NoiseMips);
    ctx.endOneTimeCommands(cmd);

    vkDestroyImageView(dev, bakeView, nullptr);
    vkDestroyPipeline(dev, pipe, nullptr);
    vkDestroyPipelineLayout(dev, pl, nullptr);
    vkDestroyDescriptorPool(dev, pool, nullptr);
    vkDestroyDescriptorSetLayout(dev, bl, nullptr);
}

void SatelliteSim::ensureCv2ActiveNoiseVolumes(VulkanContext &ctx)
{
    bakeCv2NoiseMode(ctx, 2); // meso (always needed for volumetric clouds)
    if (cv2ShapeCaps > 1.5f)
    {
        bakeCv2NoiseMode(ctx, 4); // billow shape
        bakeCv2NoiseMode(ctx, 5); // billow detail
    }
    else if (cv2ShapeCaps > 0.5f)
    {
        bakeCv2NoiseMode(ctx, 3); // cap shape
        bakeCv2NoiseMode(ctx, 1); // base detail
    }
    else
    {
        bakeCv2NoiseMode(ctx, 0); // cone shape
        bakeCv2NoiseMode(ctx, 1); // base detail
    }
}

void SatelliteSim::createCloudsV2(VulkanContext &ctx)
{
    createStormVol(ctx);      // the recorded storms (SatelliteSimStormVol.cpp): march set bindings 35, 36
    createStormBuffer(ctx);   // the storm objects' towers (SatelliteSimWeather.cpp): march set binding 26
    VkDevice dev = ctx.device;

    // ── Samplers ──
    {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.maxLod = (float)kCv2WeatherMips;
        vkCreateSampler(dev, &sci, nullptr, &cv2RepeatSampler);
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.maxLod = 0.0f;
        vkCreateSampler(dev, &sci, nullptr, &cv2ClampSampler);
    }

    createCloudMorph(ctx);
    createCloudMie(ctx);
    createCloudIceOptics(ctx);

    // ── Weather cube (cloud_v2_weather.comp, one dispatch per mip) ──
    {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent = {kCv2WeatherFace, kCv2WeatherFace, 1};
        ci.mipLevels = kCv2WeatherMips;
        ci.arrayLayers = 6;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ci, cv2WeatherImg, cv2WeatherMem);
        cv2WeatherView = makeView(dev, cv2WeatherImg, VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM,
                                  0, kCv2WeatherMips, 6);

        VkDescriptorSetLayout bl = makeSetLayout(dev, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                       VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                       VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,     // 4: the storms
                                                       VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER});   // 5: level 1 (for level 0)
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(GpuWeatherPC)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &bl;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        VkPipelineLayout pl = VK_NULL_HANDLE;
        vkCreatePipelineLayout(dev, &pli, nullptr, &pl);
        VkPipeline pipe = makeComputePipeline(ctx, "shaders/cloud_v2_weather.comp.spv", pl);

        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * kCv2WeatherMips},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kCv2WeatherMips},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kCv2WeatherMips}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = kCv2WeatherMips;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = ps;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        vkCreateDescriptorPool(dev, &pi, nullptr, &pool);

        // A missing map falls back to the always-valid noise texture, as the other sets do.
        VkDescriptorImageInfo cloudsInfo{earthCloudsSampler ? earthCloudsSampler : noiseSampler,
                                         earthCloudsView ? earthCloudsView : noiseTexView,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo specInfo{earthSpecSampler ? earthSpecSampler : noiseSampler,
                                       earthSpecView ? earthSpecView : noiseTexView,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        // The DEM (ground height in the alpha: cloud bases follow the terrain). Without it the noise
        // texture stands in, which reads as low hills — acceptable for a missing-asset fallback.
        VkDescriptorImageInfo elevInfo{earthElevSampler ? earthElevSampler : noiseSampler,
                                       earthElevView ? earthElevView : noiseTexView,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};

        std::vector<VkImageView> mipViews(kCv2WeatherMips);
        // The 2048 level takes its type, rain and ground from level 1 (10 km): level 1 read through this, in GENERAL.
        cv2WxL1View = makeView(dev, cv2WeatherImg, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 6);
        VkDescriptorImageInfo l1Info{cv2ClampSampler, cv2WxL1View, VK_IMAGE_LAYOUT_GENERAL};
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        transitionAll(cmd, cv2WeatherImg, kCv2WeatherMips, 6, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                      0, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        // The source map is 8192 wide: ~0.044 deg/texel, a 2048 face texel at its centre; each weather mip is one more
        // (weatherEvoPC's srcLod).
        const float srcLod0 = 1.0f;
        for (uint32_t m = 0; m < kCv2WeatherMips; ++m)
        {
            mipViews[m] = makeView(dev, cv2WeatherImg, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, m, 1, 6);
            VkDescriptorSet set;
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &bl;
            vkAllocateDescriptorSets(dev, &ai, &set);
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, mipViews[m], VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorBufferInfo stormInfo{stormBuf, 0, VK_WHOLE_SIZE};   // created at the top of createCloudsV2
            VkWriteDescriptorSet w[6] = {
                imageWrite(set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &cloudsInfo),
                imageWrite(set, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &specInfo),
                imageWrite(set, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo),
                imageWrite(set, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &elevInfo),
                bufferWrite(set, 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &stormInfo),
                imageWrite(set, 5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &l1Info)};
            frameSafeUpdateDescriptorSets(dev, 6, w, 0, nullptr);
            cv2WxSets.push_back(set);
        }
        cv2WxPipeline = pipe;
        cv2WxPipeLayout = pl;
        recordWeatherBakeDispatches(cmd, -1, 0u);
        (void)srcLod0;
        transitionAll(cmd, cv2WeatherImg, kCv2WeatherMips, 6, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
        // Kept for the evolution's re-bakes (recordWeatherEvolution); destroyed with the rest.
        cv2WxMipViews = mipViews;
        cv2WxPool = pool;
        cv2WxSetLayout = bl;
        const double t0 = (double)simDayJ2000 * 86400.0 + simSecInDay;
        for (int f = 0; f < 6; ++f)
        {
            cv2WxBakedT[f] = t0;
            cv2WxRectT[f] = t0;
            cv2WxRect[f] = glm::ivec4(0, 0, (int)kCv2WeatherFace, (int)kCv2WeatherFace);
        }
        cv2WxHash = weatherBakeHash();
    }

    // ── UBO ──
    cv2ParamsMapped = createMirrored(ctx, sizeof(GpuCloudV2Params), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, cv2ParamsBuf,
                                     cv2ParamsMem, true, "cloudsV2Params");
    // The flash buffer holds the Sun shadow lattices (fine grid, cascade, both shaft rings: ~5.5 MB) that every lit
    // cloud sample and every sky pixel's god rays read. As plain HOST_VISIBLE memory it is the first such type, which on
    // NVIDIA is system RAM: each of those reads crossed PCIe behind the L2. Device-local + host-visible (the BAR heap, or
    // all of VRAM with Resizable BAR) keeps the mapping. SATLIGHTSIM_FLASH_HOSTMEM=1 forces the old placement (A/B).
    // NO SUCH TYPE (2026-11-25, issues 20261125_171559 / _172129, GTX 970M on driver 441, Vulkan 1.1): it fell back to
    // plain host memory, and Low ran at 1-2 fps with the cloud passes 76x the 3070 Ti's against 5-9x for everything
    // else. Nothing needs the mapping (the host's writes are patches / fills, its reads the per-slot head copy below),
    // so the fallback is plain device-local memory, zeroed by a fill; only the harness's `state sun_volume=1` readout
    // (cv2FlashRealMapped) goes without. SATLIGHTSIM_FLASH_DEVONLY=1 forces that placement (to test it on a GPU that
    // has the BAR type).
    {
        // TRANSFER: the CPU's few writes arrive as patches / fills, and the host reads a per-slot copy of its head.
        const VkBufferUsageFlags kFlashUsage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        const char *evHost = std::getenv("SATLIGHTSIM_FLASH_HOSTMEM");
        const char *evDev  = std::getenv("SATLIGHTSIM_FLASH_DEVONLY");
        const bool forceHost = evHost && evHost[0] == '1';
        const bool forceDev  = evDev && evDev[0] == '1';
        auto tryCreate = [&](VkMemoryPropertyFlags props) -> bool
        {
            try
            {
                ctx.createBuffer(kCv2FlashBufBytes, kFlashUsage, props, cv2FlashBuf, cv2FlashMem);
                return true;
            }
            catch (const std::exception &)
            {
                if (cv2FlashBuf) vkDestroyBuffer(dev, cv2FlashBuf, nullptr);
                cv2FlashBuf = VK_NULL_HANDLE;
                cv2FlashMem = VK_NULL_HANDLE;
                return false;
            }
        };
        const char *where = nullptr;
        bool mappable = true;
        if (!forceHost && !forceDev
            && tryCreate(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            where = "device-local host-visible memory";
        else if (!forceHost && tryCreate(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        {
            where = "device-local memory (not mapped)";
            mappable = false;
        }
        else
        {
            ctx.createBuffer(kCv2FlashBufBytes, kFlashUsage,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                             cv2FlashBuf, cv2FlashMem);
            where = "host memory";
        }
        Log::line(std::string("clouds v2: flash buffer in ") + where);
        if (mappable)
        {
            vmaMapMem(dev, cv2FlashMem, 0, kCv2FlashBufBytes, 0, &cv2FlashRealMapped);
            std::memset(cv2FlashRealMapped, 0, kCv2FlashBufBytes);
        }
        else
        {
            cv2FlashRealMapped = nullptr;
            VkCommandBuffer cmd = ctx.beginOneTimeCommands();
            vkCmdFillBuffer(cmd, cv2FlashBuf, 0, VK_WHOLE_SIZE, 0);
            ctx.endOneTimeCommands(cmd);
        }
    }
    // Frames in flight (2026-10-25): what the host reads (the flash list, the rain map and light at the eye, the
    // tornado columns, the eval counters) is a per-slot copy of the buffer's head, made at the end of each frame
    // (recordFrameReadbacks): cv2FlashMapped is the slot's, the values of ctx.completedFrame(). The host writes go
    // through ctx.uploadPatch / uploadFill.
    ctx.slotted(&cv2FlashHeadBuf, &cv2FlashHeadMem, &cv2FlashMapped, kCv2FlashHeadBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VulkanContext::kHostReadProps, "cloudsV2FlashHead");
    ctx.createBuffer(kCv2CdcHeadBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2CdcBuf, cv2CdcMem);   // grown on first use
    cv2CdcBufFull = false;
    {   // Stamp 0 everywhere: every cell reads unknown until baked.
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        vkCmdFillBuffer(cmd, cv2CdcBuf, 0, VK_WHOLE_SIZE, 0);
        ctx.endOneTimeCommands(cmd);
    }
    ctx.createBuffer(16 + 8 * kCv2MaxTiles, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                                                 | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2TileBuf, cv2TileMem);
    {
        const std::vector<uint8_t> bn = makeBlueNoise64();
        ctx.createBuffer(bn.size(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         cv2BlueNoiseBuf, cv2BlueNoiseMem);
        void *m = nullptr;
        vmaMapMem(dev, cv2BlueNoiseMem, 0, bn.size(), 0, &m);
        std::memcpy(m, bn.data(), bn.size());
        vmaUnmapMem(dev, cv2BlueNoiseMem);
    }
    {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        // The Sun / sky colour table (cloud_v2_sunlut.comp): layer 0 the Sun's colour, 1 the zenith sky's, 2 / 3 the upper /
        // lower hemisphere's mean radiance with multiple scattering, 4 the multiple-scattering function (its corner).
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        ci.extent = {kCv2SunLutW, kCv2SunLutH, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = kCv2SunLutLayers;   // (5..: the sky by direction, cv2_sunlut.glsl)
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ci, cv2SunLutImg, cv2SunLutMem);
        cv2SunLutView = makeView(dev, cv2SunLutImg, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, kCv2SunLutLayers);
        // GENERAL for good (written by the bake, sampled by the march); cleared, and baked on the first frame
        // the clouds are recorded (cv2SunLutKey).
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = cv2SunLutImg;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kCv2SunLutLayers};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        VkClearColorValue one{};
        vkCmdClearColorImage(cmd, cv2SunLutImg, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &b.subresourceRange);
        b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        ctx.endOneTimeCommands(cmd);
    }

    // ── Lazy beam light volume placeholders (1x1x2 3D image + 64B buffer; depth=2 forces VK_IMAGE_TYPE_3D in
    // createImage; real 96 MB volumes + 5 pipelines are created on demand in ensureCv2BeamVol when cv2BvSites > 0) ──
    {
        ctx.createImage(1, 1, VK_FORMAT_R16G16B16A16_SFLOAT,
                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        cv2BvDummyImg, cv2BvDummyMem, 1, 2);
        cv2BvDummyView = makeView(dev, cv2BvDummyImg, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 1);
        ctx.createBuffer(64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2BvDummyBuf, cv2BvDummyBufMem);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = cv2BvDummyImg;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        VkClearColorValue zero{};
        vkCmdClearColorImage(cmd, cv2BvDummyImg, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &b.subresourceRange);
        vkCmdFillBuffer(cmd, cv2BvDummyBuf, 0, VK_WHOLE_SIZE, 0);
        b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        ctx.endOneTimeCommands(cmd);
        cv2BvAllocated = false;
    }

    // ── Pass layouts, sets, pipelines ──
    using T = VkDescriptorType;
    const T UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    // cloud_v2_march.comp: 0 CloudParams, 1 CloudV2Params, 2 weather, 3 shape, 4 detail, 5 meso,
    // 6 sceneDepth, 7 earthNight, 8 terrainFrame, 9 beamCloudLights, 10 outColor, 11 outDepth,
    // 12 the lightning flash list (cloud_v2_lightning.comp, same set), 13 the Sun / sky colour table (storage:
    // the bake, cloud_v2_sunlut.comp), 14 the same table (sampled: the march), 15 the blue-noise
    // tile (the ray jitter in fast flight); the adaptive rate: 16 last frame's resolved depth, 17/18 pass B's full-rate
    // targets, 19 the tile list
    // 20 the cloud morphology texture (review 17), 21 the far cloud layer (review 18, cloud_v2_far.comp)
    // 22 unused (was the layer shadow map, deleted 2026-10-22; bound to the blue-noise tile)
    // 23 the cloud density clipmap (2026-10-21, EXPERIMENT, cv2_cdc.glsl; cloud_v2_cdc.comp writes it)
    // 24 the droplets' Mie phase table (2026-10-22)
    // 25 the elevation map (2026-10-22: the terrain Sun-horizon map's bake, cloud_v2_terrsun.comp, alone reads it)
    // 26 the storm objects' towers + their bins (cv2_storms.glsl, SatelliteSimWeather.cpp)
    // 27 last frame's resolved clouds (the history copy: the smooth tiles' classification, cloud_v2_tiles.comp)
    // 28 the ice crystals' traced halo table (2026-11-10, cv2_optics.glsl cv2IceOptics, tools/make_ice_optics.py)
    cv2MarchDescLayout = makeSetLayout(dev, {UBO, UBO, TEX, TEX, TEX, TEX, TEX, TEX, SSBO, SSBO, IMG, IMG, SSBO, IMG, TEX, SSBO,
                                             TEX, IMG, IMG, SSBO, TEX, IMG, SSBO, SSBO, TEX, TEX, SSBO, TEX, TEX,
                                             IMG, TEX, SSBO, IMG, TEX,     // 29-33: the beam light volume (2026-11-24)
                                             SSBO, TEX, TEX, TEX, TEX});             // 34: the staged march's rays (2026-12-22); 35, 36: the recorded storms (cv2_stormvol.glsl)
    // cloud_v2_resolve.comp: 0 CloudV2Params, 1 new color, 2 new depth, 3 history, 4 out color, 5 out depth,
    // 6/7 the full-rate tiles' color/depth, 8 the tile list
    // 9 / 10 the sample ages (out, history)
    // 11 the scene depth (the march's binding 6: where terrain bounds what a pixel can show, issue_20261115_133245)
    cv2ResolveDescLayout = makeSetLayout(dev, {UBO, TEX, TEX, TEX, IMG, IMG, TEX, TEX, SSBO, IMG, TEX, TEX});
    {
        // Two sets each for march and resolve (parity 0 / 1 ping-pong: zero per-frame history copies).
        VkDescriptorPoolSize ps[4] = {{UBO, 6}, {TEX, 54}, {SSBO, 22}, {IMG, 24}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 4;
        pi.poolSizeCount = 4;
        pi.pPoolSizes = ps;
        vkCreateDescriptorPool(dev, &pi, nullptr, &cv2DescPool);
        VkDescriptorSetLayout lays[4] = {cv2MarchDescLayout, cv2MarchDescLayout, cv2ResolveDescLayout, cv2ResolveDescLayout};
        VkDescriptorSet sets[4];
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = cv2DescPool;
        ai.descriptorSetCount = 4;
        ai.pSetLayouts = lays;
        vkAllocateDescriptorSets(dev, &ai, sets);
        cv2MarchDescSet = sets[0];
        cv2MarchDescSetAlt = sets[1];
        cv2ResolveDescSet = sets[2];
        cv2ResolveDescSetAlt = sets[3];
    }
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudMarchPC)};
    for (int i = 0; i < 2; ++i)
    {
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = i == 0 ? &cv2MarchDescLayout : &cv2ResolveDescLayout;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &pli, nullptr, i == 0 ? &cv2MarchPipeLayout : &cv2ResolvePipeLayout);
    }
    {   // Phase 4: Hardware 3D RGBA16F aerial-perspective + limb LUT (writeonly storage image in sky_ap.comp).
        skyApSetLayout = makeSetLayout(dev, {IMG});
        VkDescriptorSetLayout lays[2] = {cv2MarchDescLayout, skyApSetLayout};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = lays;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &pli, nullptr, &skyApPipeLayout);
    }
    initCloudReflLayout(ctx);
    gCv2StormSpec = cloudSpecWanted();
    cv2StormSpecBuilt = gCv2StormSpec;
    // Always build Sun LUT pipeline (small; Planetarium's sky needs it without the clouds).
    cv2SunLutPipeline = makeComputePipeline(ctx, "shaders/cloud_v2_sunlut.comp.spv", cv2MarchPipeLayout);

    cv2FullDeferred = fullSkyDeferred || cloudsDeferred;
    if (!cv2FullDeferred)
        initCloudsV2FullResources(ctx);
    else
        Log::line("clouds v2: light tier — volumetric cloud pipelines and 3D noise bakes deferred");
    // (the sky's aerial perspective, not the clouds': recordSkyAp)
    if (cv2FullDeferred && !fullSkyDeferred)
        skyApPipeline = makeComputePipeline(ctx, "shaders/sky_ap.comp.spv", skyApPipeLayout);

    // Static descriptors of both march sets and both resolve sets (screen-sized ones written by createCloudsV2Targets).
    {
        VkDescriptorBufferInfo cpInfo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
        VkDescriptorBufferInfo v2Info{cv2ParamsBuf, 0, sizeof(GpuCloudV2Params)};
        VkDescriptorImageInfo weather{cv2RepeatSampler, cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkImageView shV = cv2ShapeActiveView();
        VkImageView dtV = cv2DetailActiveView();
        VkDescriptorImageInfo shape{cv2RepeatSampler, shV,
                                    shV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo detail{cv2RepeatSampler, dtV,
                                     dtV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo meso{cv2RepeatSampler, cv2MesoView ? cv2MesoView : cv2BvDummyView,
                                   cv2MesoView ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo morph{cv2RepeatSampler, cv2MorphView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo night{earthNightSampler ? earthNightSampler : noiseSampler,
                                    earthNightView ? earthNightView : noiseTexView,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo terr{terrainFrameBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo beams{beamCloudLightBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo flashes{cv2FlashBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo blueNoise{cv2BlueNoiseBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo tiles{cv2TileBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo cdc{cv2CdcBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo storms{stormBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo mieI{cv2ClampSampler, cv2MieView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo iceI{cv2ClampSampler, cv2IceOpticsView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo lvOut{VK_NULL_HANDLE, cv2SunLutView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo lvIn{cv2ClampSampler, cv2SunLutView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo elevI{earthElevSampler ? earthElevSampler : noiseSampler,
                                    earthElevView ? earthElevView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo bvLW{VK_NULL_HANDLE, cv2BvDummyView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo bvLR{cv2ClampSampler, cv2BvDummyView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo bvMap{cv2BvDummyBuf, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo bvSW{VK_NULL_HANDLE, cv2BvDummyView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo bvSR{cv2ClampSampler, cv2BvDummyView, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo rays{cv2RayBuf ? cv2RayBuf : cv2BvDummyBuf, 0, VK_WHOLE_SIZE};
        std::vector<VkWriteDescriptorSet> w;
        w.reserve(66);
        VkDescriptorImageInfo volM = stormVolInfo(0), volV = stormVolInfo(1), cgM = stormVolInfo(2), cgV = stormVolInfo(3);
        for (VkDescriptorSet ms : {cv2MarchDescSet, cv2MarchDescSetAlt})
        {
            w.push_back(imageWrite(ms, 32, IMG, &bvSW));
            w.push_back(imageWrite(ms, 33, TEX, &bvSR));
            w.push_back(imageWrite(ms, 29, IMG, &bvLW));
            w.push_back(imageWrite(ms, 30, TEX, &bvLR));
            w.push_back(bufferWrite(ms, 31, SSBO, &bvMap));
            w.push_back(bufferWrite(ms, 34, SSBO, &rays));
            w.push_back(imageWrite(ms, 25, TEX, &elevI));
            w.push_back(bufferWrite(ms, 15, SSBO, &blueNoise));
            w.push_back(bufferWrite(ms, 19, SSBO, &tiles));
            w.push_back(bufferWrite(ms, 23, SSBO, &cdc));
            w.push_back(bufferWrite(ms, 26, SSBO, &storms));
            w.push_back(imageWrite(ms, 35, TEX, &volM));
            w.push_back(imageWrite(ms, 36, TEX, &volV));
            w.push_back(imageWrite(ms, 37, TEX, &cgM));
            w.push_back(imageWrite(ms, 38, TEX, &cgV));
            w.push_back(imageWrite(ms, 24, TEX, &mieI));
            w.push_back(imageWrite(ms, 28, TEX, &iceI));
            w.push_back(imageWrite(ms, 13, IMG, &lvOut));
            w.push_back(imageWrite(ms, 14, TEX, &lvIn));
            w.push_back(bufferWrite(ms, 0, UBO, &cpInfo));
            w.push_back(bufferWrite(ms, 1, UBO, &v2Info));
            w.push_back(imageWrite(ms, 2, TEX, &weather));
            w.push_back(imageWrite(ms, 3, TEX, &shape));
            w.push_back(imageWrite(ms, 4, TEX, &detail));
            w.push_back(imageWrite(ms, 5, TEX, &meso));
            w.push_back(imageWrite(ms, 20, TEX, &morph));
            w.push_back(imageWrite(ms, 7, TEX, &night));
            w.push_back(bufferWrite(ms, 8, SSBO, &terr));
            w.push_back(bufferWrite(ms, 9, SSBO, &beams));
            w.push_back(bufferWrite(ms, 12, SSBO, &flashes));
        }
        for (VkDescriptorSet rs : {cv2ResolveDescSet, cv2ResolveDescSetAlt})
        {
            w.push_back(bufferWrite(rs, 8, SSBO, &tiles));
            w.push_back(bufferWrite(rs, 0, UBO, &v2Info));
        }
        frameSafeUpdateDescriptorSets(dev, (uint32_t)w.size(), w.data(), 0, nullptr);
    }
    cv2ShapeCapsUsed = cv2FullDeferred ? -1.0f : cv2ShapeCaps;

    createCloudsV2Targets(ctx);
    Log::line("clouds v2: resources ready");
}

void SatelliteSim::initCloudsV2FullResources(VulkanContext &ctx)
{
    const auto t0 = std::chrono::steady_clock::now();
    // Only bake the 3 active 128^3 volumes (meso + active shape + active detail); other lobe variants bake lazily on change.
    ensureCv2ActiveNoiseVolumes(ctx);
    // Compile volumetric pipelines in parallel across CPU threads.
    // The march with the haboob code and the beam-volume pipelines (cv2BvPipelines[0..4]) are deferred until dustGpuOn /
    // cv2BvSites > 0 respectively. (What needs clouds v2 up tests cv2ResolvePipeline. Until 2026-12-22 the sea's cloud
    // reflection, the smooth tiles and the adaptive rate tested the dust march's pipelines, deferred here since v1.2.6: all
    // three were off in every session until a haboob formed.)
    std::vector<ComputePipeJob> jobs;
    auto addJ = [&](VkPipeline *out, const char *spv, VkPipelineLayout layout,
                    uint32_t s0 = 0, uint32_t s1 = 0, uint32_t s2 = 0, uint32_t s3 = 0, uint32_t nSpec = 0)
    {
        ComputePipeJob j;
        j.out = out;
        j.spv = spv;
        j.layout = layout;
        j.spec[0] = s0; j.spec[1] = s1; j.spec[2] = s2; j.spec[3] = s3;
        j.nSpec = nSpec;
        jobs.push_back(j);
    };
    if (cv2MarchStages > 0.5f)
    {
        // The staged march (passes A / B in one; the smooth tiles' F with the full-res grid). The one-shader march is built when
        // something runs it (cv2EnsureOneMarch).
        addJ(&cv2WalkPipelines[0][0], "shaders/cloud_v2_walk.comp.spv", cv2MarchPipeLayout, 16u, 16u, 0u, 0u, 4);
        addJ(&cv2LightPipelines[0], "shaders/cloud_v2_light.comp.spv", cv2MarchPipeLayout, 16u, 16u, 0u, 0u, 4);
        addJ(&cv2ShadePipelines[0][0], "shaders/cloud_v2_shade.comp.spv", cv2MarchPipeLayout, 16u, 16u, 0u, 0u, 4);
        if (cv2FullRes > 0.5f)
        {
            addJ(&cv2WalkPipelines[0][1], "shaders/cloud_v2_walk.comp.spv", cv2MarchPipeLayout, 16u, 16u, 2u, 0u, 4);
            addJ(&cv2ShadePipelines[0][1], "shaders/cloud_v2_shade.comp.spv", cv2MarchPipeLayout, 16u, 16u, 2u, 0u, 4);
        }
    }
    else
    {
        addJ(&cv2MarchNoDustPipeline, "shaders/cloud_v2_march.comp.spv", cv2MarchPipeLayout, cv2MarchWg[0], cv2MarchWg[1], 0u, 0u, 4);
        addJ(&cv2MarchPassBNoDustPipeline, "shaders/cloud_v2_march.comp.spv", cv2MarchPipeLayout, cv2MarchWg[0], cv2MarchWg[1], 1u, 0u, 4);
        addJ(&cv2MarchPassFNoDustPipeline, "shaders/cloud_v2_march.comp.spv", cv2MarchPipeLayout, cv2MarchWg[0], cv2MarchWg[1], 2u, 0u, 4);
    }
    addJ(&cv2TilesPipeline, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout);
    addJ(&cv2TilesSmoothPipeline, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout, 1u, 0u, 0u, 0u, 1);
    addJ(&cv2TilesFillPipeline, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout, 2u, 0u, 0u, 0u, 1);
    addJ(&cv2ResolvePipeline, "shaders/cloud_v2_resolve.comp.spv", cv2ResolvePipeLayout);
    for (int i = 0; i < kCv2LtParts; ++i)
        addJ(&cv2LightningPipelines[i], kCv2LtSpv[i], cv2MarchPipeLayout);
    addJ(&cv2FroxPipeline, "shaders/cloud_v2_froxel.comp.spv", cv2MarchPipeLayout);
    if (!skyApPipeline)
        addJ(&skyApPipeline, "shaders/sky_ap.comp.spv", skyApPipeLayout);
    addJ(&cv2TshPipeline, "shaders/cloud_v2_terrsun.comp.spv", cv2MarchPipeLayout);
    addJ(&cv2FarPipeline, "shaders/cloud_v2_far.comp.spv", cv2MarchPipeLayout);
    addJ(&cv2SeaReflPipeline, "shaders/cloud_v2_searefl.comp.spv", cv2MarchPipeLayout);
    addJ(&cv2SeaReflMipPipeline, "shaders/cloud_v2_searefl.comp.spv", cv2MarchPipeLayout, 0u, 0u, 1u, 0u, 3);
    addJ(&cv2CdcPipeline, "shaders/cloud_v2_cdc.comp.spv", cv2MarchPipeLayout, 0u, 0u, 0u, 0u, 3);
    addJ(&cv2CdcBakePipeline, "shaders/cloud_v2_cdc.comp.spv", cv2MarchPipeLayout, 0u, 0u, 1u, 0u, 3);
    if (cloudReflPipeLayout)
        addJ(&cloudReflPipeline, "shaders/cloud_refl.comp.spv", cloudReflPipeLayout);
    makeComputePipelinesBatch(ctx, jobs);
    char msg[128];
    snprintf(msg, sizeof(msg), "clouds v2: %zu volumetric pipelines + 3 noise volumes ready in %.0f ms",
             jobs.size(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    Log::line(msg);
}

void SatelliteSim::ensureCloudsV2Full(VulkanContext &ctx)
{
    if (!cv2FullDeferred || cloudsV2Off())
        return;
    cv2FullDeferred = false;
    ctx.drainFrames();
    initCloudsV2FullResources(ctx);
    VkDescriptorImageInfo shape{cv2RepeatSampler, cv2ShapeActiveView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo detail{cv2RepeatSampler, cv2DetailActiveView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo meso{cv2RepeatSampler, cv2MesoView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[6] = {
        imageWrite(cv2MarchDescSet, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shape),
        imageWrite(cv2MarchDescSet, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &detail),
        imageWrite(cv2MarchDescSet, 5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &meso),
        imageWrite(cv2MarchDescSetAlt, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shape),
        imageWrite(cv2MarchDescSetAlt, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &detail),
        imageWrite(cv2MarchDescSetAlt, 5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &meso)};
    frameSafeUpdateDescriptorSets(ctx.device, 6, w, 0, nullptr);
    cv2ShapeCapsUsed = cv2ShapeCaps;
    destroyCloudsV2Targets(ctx.device);
    createCloudsV2Targets(ctx);
    writeCloudsV2ConsumerDescriptors(ctx);
    destroyCloudCombineTargets(ctx.device);
    createCloudCombineTargets(ctx);
    writeNlcDescriptors(ctx);
    writePlumeShellDescriptors(ctx);
    writePlumeBrickDescriptors(ctx);
}

void SatelliteSim::ensureCv2BeamVol(VulkanContext &ctx)
{
    if (cv2BvAllocated)
        return;
    VkDevice dev = ctx.device;
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t nz = (uint32_t)(kBvNZ * kBvSites);
    ctx.createImage(2 * kBvNX, kBvNY, VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    cv2BvLightImg, cv2BvLightMem, 1, nz);
    cv2BvLightView = makeView(dev, cv2BvLightImg, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 1);
    ctx.createImage(kBvShX, kBvShY, VK_FORMAT_R16G16B16A16_SFLOAT,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    cv2BvShaftImg, cv2BvShaftMem, 1, kBvShZ);
    cv2BvShaftView = makeView(dev, cv2BvShaftImg, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 1);
    ctx.createBuffer((VkDeviceSize)kBvMaxBeams * kBvRays * kBvRays * (kBvNZ / 2) * 4,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2BvMapBuf, cv2BvMapMem);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    const VkImage bvImgs[2] = {cv2BvLightImg, cv2BvShaftImg};
    for (VkImage im : bvImgs)
    {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = im;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        VkClearColorValue zero{};
        vkCmdClearColorImage(cmd, im, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &b.subresourceRange);
        b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
    }
    ctx.endOneTimeCommands(cmd);

    std::vector<ComputePipeJob> jobs(5);
    for (uint32_t m = 0; m < 5; ++m)
    {
        jobs[m].out = &cv2BvPipelines[m];
        jobs[m].spv = "shaders/cloud_v2_beamvol.comp.spv";
        jobs[m].layout = cv2MarchPipeLayout;
        jobs[m].spec[2] = m;
        jobs[m].nSpec = 3;
    }
    makeComputePipelinesBatch(ctx, jobs);

    VkDescriptorImageInfo bvLW{VK_NULL_HANDLE, cv2BvLightView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo bvLR{cv2ClampSampler, cv2BvLightView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bvMap{cv2BvMapBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo bvSW{VK_NULL_HANDLE, cv2BvShaftView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo bvSR{cv2ClampSampler, cv2BvShaftView, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorType TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    std::vector<VkWriteDescriptorSet> w;
    for (VkDescriptorSet ms : {cv2MarchDescSet, cv2MarchDescSetAlt})
    {
        w.push_back(imageWrite(ms, 29, IMG, &bvLW));
        w.push_back(imageWrite(ms, 30, TEX, &bvLR));
        w.push_back(bufferWrite(ms, 31, SSBO, &bvMap));
        w.push_back(imageWrite(ms, 32, IMG, &bvSW));
        w.push_back(imageWrite(ms, 33, TEX, &bvSR));
    }
    if (cloudReflDescSet)
        w.push_back(imageWrite(cloudReflDescSet, 30, TEX, &bvLR));
    frameSafeUpdateDescriptorSets(dev, (uint32_t)w.size(), w.data(), 0, nullptr);
    cv2BvAllocated = true;
    char msg[128];
    snprintf(msg, sizeof(msg), "clouds v2: beam light volumes allocated on demand (96 MB, 5 pipelines, %.0f ms)",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    Log::line(msg);
}

// ─── The staged march (cv2_rays.glsl) ────────────────────────────────────────────────────────────────
void SatelliteSim::cv2EnsureStagePipelines(VulkanContext &ctx, bool dust, bool smooth)
{
    const int d = dust ? 1 : 0;
    static const char *kSpv[3] = {"shaders/cloud_v2_walk.comp.spv", "shaders/cloud_v2_light.comp.spv", "shaders/cloud_v2_shade.comp.spv"};
    std::vector<ComputePipeJob> jobs;
    auto addJ = [&](VkPipeline *out, int stage, uint32_t pass)
    {
        if (*out) return;
        ComputePipeJob j;
        j.out = out; j.layout = cv2MarchPipeLayout;
        j.spv = cv2StageSpv[stage].empty() ? kSpv[stage] : cv2StageSpv[stage].c_str();
        j.spec[0] = 16u; j.spec[1] = 16u; j.spec[2] = pass; j.spec[3] = dust ? 1u : 0u;
        j.nSpec = 4;
        jobs.push_back(j);
    };
    addJ(&cv2WalkPipelines[d][0], 0, 0u);
    addJ(&cv2LightPipelines[d], 1, 0u);
    addJ(&cv2ShadePipelines[d][0], 2, 0u);
    if (smooth)
    {
        addJ(&cv2WalkPipelines[d][1], 0, 2u);
        addJ(&cv2ShadePipelines[d][1], 2, 2u);
    }
    makeComputePipelinesBatch(ctx, jobs);
}

// The one-shader march's pipelines (passes A, B, F), with or without the haboob code: built when something runs it.
void SatelliteSim::cv2EnsureOneMarch(VulkanContext &ctx, bool dust)
{
    const char *ms = cv2LastSpv[0].empty() ? "shaders/cloud_v2_march.comp.spv" : cv2LastSpv[0].c_str();
    std::vector<ComputePipeJob> jobs;
    auto addJ = [&](VkPipeline *out, uint32_t pass)
    {
        if (*out) return;
        ComputePipeJob j;
        j.out = out; j.spv = ms; j.layout = cv2MarchPipeLayout;
        j.spec[0] = cv2MarchWg[0]; j.spec[1] = cv2MarchWg[1]; j.spec[2] = pass; j.spec[3] = dust ? 1u : 0u;
        j.nSpec = 4;
        jobs.push_back(j);
    };
    addJ(dust ? &cv2MarchPipeline : &cv2MarchNoDustPipeline, 0u);
    addJ(dust ? &cv2MarchPassBPipeline : &cv2MarchPassBNoDustPipeline, 1u);
    addJ(dust ? &cv2MarchPassFPipeline : &cv2MarchPassFNoDustPipeline, 2u);
    makeComputePipelinesBatch(ctx, jobs);
}

// How a round of `rays` rays splits a buffer of `have` bytes: a chunk for every ray, the pools at per[] (further chunks,
// light and probe entries a ray) x share x 1.25, and what is left over spread over the pools. Returns the bytes that
// asks for (the header is good if have is).
// per[] is an EARLIER frame's, so what is left over goes out by a cut's own proportions (kCv2RayCutPer), never by per[]'s
// (2026-12-28, issue_20261228_211152): split by per[], a frame of thin ice alone (samples, no light marches) gave the light
// list 2% of a buffer half empty, and the next frame, 1.2 km lower at 19.7 km/s, had cloud to light. The samples without an
// entry are drawn in their own shadow, and they are the last ones dispatched: the frame's bottom rows and the smooth
// tiles (pass F), as dark 32-px squares. For the frames where nothing is left over the list keeps half an entry a chunk.
// Nor can any split hold the most a frame can ask for: from inside a thin veil whole bands of rows keep more than 30
// samples a ray, where the frame from above it kept 4. So a ray owns its first chunk, and past a full pool the walk folds its further samples into it.
VkDeviceSize SatelliteSim::cv2RayLayout(uint32_t rays, const float per[3], float share, VkDeviceSize have, GpuCv2RayHeader &h) const
{
    // (words: kCv2RayW, kCv2SmpW, kCv2LitW of cv2_rays.glsl; a chunk is a link + 4 samples, an entry 6 + its group's 1/64)
    constexpr double kRay = 12.0, kChunk = 1.0 + 4.0 * 8.0, kLit = 6.0 + 1.0 / 64.0, kHead = 16.0 + 4.0 * 64.0 * 7.0;
    const double more = std::max(1.25 * per[0] * share, 0.05);   // (chunks past the rays' own)
    const double need[3] = {more * rays, std::max(1.25 * per[1] * share, 0.5 * (1.0 + more)) * rays,
                            std::max(1.25 * per[2] * share, 0.1 * (1.0 + more)) * rays};
    const double pools = need[0] * kChunk + (need[1] + need[2]) * kLit, fixed = (kRay + kChunk) * rays + kHead;
    const double left = (double)have * 0.25 - fixed - pools;   // (words; below 0: `have` does not hold this round)
    const double cut = kCv2RayCutPer[0] * kChunk + (kCv2RayCutPer[1] + kCv2RayCutPer[2]) * kLit;
    auto cap = [&](int i) { return (uint32_t)std::max(need[i] + left / cut * kCv2RayCutPer[i], 0.0) & ~63u; };
    h = {};
    h.argY = h.argZ = 1;
    h.capChunk = rays + cap(0);
    h.capLit   = cap(1);
    h.capProbe = cap(2);
    h.oNext = rays * 12u;
    h.oSmp  = h.oNext + h.capChunk;
    h.oLit  = h.oSmp + h.capChunk * 32u;
    h.oGrp  = h.oLit + (h.capLit + h.capProbe) * 6u;
    return (VkDeviceSize)((fixed + pools) * 4.0);
}

// The rays' buffer, before the frame records anything that binds the march's sets (top of recordCompute): made for one round
// of the last frame's grid, up to the budget, and grown when that needs more. A ray keeps from none to ~10 samples with the
// view (docs/subsystems/clouds.md "The staged march").
void SatelliteSim::cv2EnsureRayBuffer(VulkanContext &ctx)
{
    if (cv2FullDeferred || cloudsV2Off() || cv2MarchStages <= 0.5f || !cv2MarchDescSet || cv2QuarterW <= 1)
        return;
    if (cv2RbRay < 0)
        cv2RbRay = ctx.readbackCreate(sizeof(GpuCv2RayHeader) * (kCv2RayMaxRounds + 1), &cv2RayMapped, "cv2Rays");
    Cv2RayRun &run = cv2RayRunS[ctx.frameSlot];
    if (run.rounds > 0 && cv2RayMapped)
    {   // What the last completed frame's rounds took.
        GpuCv2RayHeader h[kCv2RayMaxRounds + 1];
        std::memcpy(h, cv2RayMapped, sizeof h);
        uint32_t sum[3] = {}, top[3] = {};
        bool full = false;
        for (uint32_t r = 0; r < run.rounds; ++r)
        {
            const uint32_t u[3] = {h[r].chunks, h[r].lit, h[r].probe}, c[3] = {h[r].capChunk - h[r].oNext / 12u, h[r].capLit, h[r].capProbe};
            for (int i = 0; i < 3; ++i)
            {
                sum[i] += u[i]; top[i] = std::max(top[i], u[i]);
                if (u[i] > c[i]) { cv2RayShort[i] += u[i] - c[i]; full = true; }
            }
        }
        cv2RayShortFrames += full ? 1u : 0u;
        for (int i = 0; i < 3; ++i) { cv2RayPer[0][i] = (float)sum[i] / (float)std::max(run.rays, 1u); cv2RayUsed[i] = sum[i]; }
        if (run.rounds > 1 && sum[0] > 0)
        {   // (each kind by its own fullest round: a photo's rows of lit cloud base take many more light entries than chunks)
            float un = 1.0f;
            for (int i = 0; i < 3; ++i)
                if (sum[i] > run.rays / 50) un = std::max(un, (float)top[i] * (float)run.rounds / (float)sum[i]);
            cv2RayUneven = std::min(un, 4.0f);
        }
        if (run.raysB > 0)
        {
            const GpuCv2RayHeader &b = h[kCv2RayMaxRounds];
            const uint32_t u[3] = {b.chunks, b.lit, b.probe};
            for (int i = 0; i < 3; ++i) cv2RayPer[1][i] = (float)u[i] / (float)run.raysB;
        }
    }
    // (At least this frame's quarter grid: the last run's may have been a smaller one, before a preset or a resize. Whatever
    // rate the frame then takes, that is 4 rounds at most of kCv2RayMaxRounds.)
    const uint32_t gridRays = std::max(run.rays, cv2QuarterW * cv2QuarterH);
    run = {};
    GpuCv2RayHeader h;
    // (kCv2RayCutPer: under any view, a cut from a clear sky to a storm finds room for most of it)
    const VkDeviceSize want = std::max(cv2RayWantBytes, cv2RayLayout(gridRays, kCv2RayCutPer, 1.0f, 0, h));
    if (cv2RayLimit_ == 0)
    {
        VkPhysicalDeviceProperties dp;
        vkGetPhysicalDeviceProperties(ctx.physicalDevice, &dp);
        cv2RayLimit_ = std::min<VkDeviceSize>(kCv2RayMaxBytes, dp.limits.maxStorageBufferRange) & ~(VkDeviceSize)255;
    }
    const VkDeviceSize budget = cv2MarchMb > 0.0f ? std::min((VkDeviceSize)(std::max(cv2MarchMb, 4.0f) * 1048576.0f) & ~(VkDeviceSize)255, cv2RayLimit_)
                                                  : cv2RayLimit_;
    VkDeviceSize bytes = std::min<VkDeviceSize>((want + want / 4 + 255) & ~(VkDeviceSize)255, budget);
    cv2RayPeakBytes = std::max(cv2RayPeakBytes, bytes);
    bool shrink = cv2RayBytes > budget;
    if (++cv2RayPeakAge >= kCv2RayPeakFrames)
    {   // One full-screen storm, or the full rate, long past: its memory goes back (twice the need is kept without a change).
        if (cv2RayBytes > 2 * cv2RayPeakBytes)
        {
            shrink = true;
            bytes = std::min(cv2RayPeakBytes, budget);
        }
        cv2RayPeakAge = 0;
        cv2RayPeakBytes = 0;
    }
    if (cv2RayBuf && !shrink && (cv2RayBytes >= want || cv2RayBytes >= budget))
        return;
    ctx.drainFrames();
    if (cv2RayBuf) vkDestroyBuffer(ctx.device, cv2RayBuf, nullptr);
    if (cv2RayMem) vmaFreeMem(ctx.device, cv2RayMem, nullptr);
    ctx.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2RayBuf, cv2RayMem);
    cv2RayBytes = bytes;
    VkDescriptorBufferInfo bi{cv2RayBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2] = {bufferWrite(cv2MarchDescSet, 34, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi),
                                 bufferWrite(cv2MarchDescSetAlt, 34, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi)};
    frameSafeUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
    char msg[160];
    snprintf(msg, sizeof msg, "clouds v2: staged march's rays and samples %.0f MB (%.1f chunks, %.1f light marches a ray)",
             (double)bytes / 1048576.0, cv2RayPer[0][0], cv2RayPer[0][1]);
    Log::line(msg);
}

// Walk -> light -> shade over the sparse grid gw x gh (passes A and F), in as many rounds as the buffer asks for, then the
// adaptive rate's pass B in one of its own. The march's sets and push constants are bound. False: the grid does not fit.
// beside(0..2): other passes to run at the same time as the first round's walk, light and shade (recordCloudsV2).
bool SatelliteSim::recordCv2StagedMarch(VkCommandBuffer cmd, VulkanContext &ctx, uint32_t gw, uint32_t gh, bool dust,
                                        const std::function<void(int)> &beside)
{
    const uint32_t mgx = (gw + 15) / 16, mgy = (gh + 15) / 16;
    GpuCv2RayHeader hd;
    cv2RayWantBytes = cv2RayLayout(gw * mgy * 16u, cv2RayPer[0], 1.0f, 0, hd);
    uint32_t rounds = 1, rowsG = mgy;
    for (;; ++rounds)
    {
        rowsG = (mgy + rounds - 1) / rounds;
        const uint32_t rays = gw * rowsG * 16u;
        if (cv2RayLayout(rays, cv2RayPer[0], rounds == 1 ? 1.0f : cv2RayUneven, cv2RayBytes, hd) <= cv2RayBytes)
            break;
        if (rounds == kCv2RayMaxRounds)
            return false;
    }
    cv2EnsureStagePipelines(ctx, dust, cv2SmoothNow);
    const int d = dust ? 1 : 0;
    const VkBuffer back = ctx.readbackBuffer(cv2RbRay);
    const VkAccessFlags RW = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    const VkPipelineStageFlags CS = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    // (pass F, four smooth tiles a workgroup: other rays than pass A's, so no barrier between them)
    auto grid = [&](VkPipeline (&p)[2], uint32_t gy)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p[0]);
        vkCmdDispatch(cmd, mgx, gy, 1);
        if (cv2SmoothNow)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p[1]);
            vkCmdDispatchIndirect(cmd, cv2TileBuf, 4);
        }
    };
    auto tiles = [&](VkPipeline (&p)[2])   // pass B: 4 workgroups per listed 32 x 32 tile
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p[0]);
        vkCmdDispatchIndirect(cmd, cv2TileBuf, 4);
    };
    auto round = [&](const GpuCv2RayHeader &h, uint32_t slot, auto &&dispatch, bool stamp)
    {
        const bool more = beside && slot == 0;
        const VkPipelineStageFlags gfx = more ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0;
        vkCmdUpdateBuffer(cmd, cv2RayBuf, 0, sizeof h, &h);
        memoryBarrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, RW, VK_PIPELINE_STAGE_TRANSFER_BIT, CS);
        dispatch(cv2WalkPipelines[d]);
        if (more) beside(0);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, RW | VK_ACCESS_INDIRECT_COMMAND_READ_BIT, CS, CS | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | gfx);
        if (stamp) cv2PassStampTo(cmd, 8);   // the walk (and, in several rounds, all of the ones before the last)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2LightPipelines[d]);
        vkCmdDispatchIndirect(cmd, cv2RayBuf, 0);
        if (more) beside(1);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, RW, CS, CS | gfx);
        if (stamp) cv2PassStampTo(cmd, 9);   // the light marches
        dispatch(cv2ShadePipelines[d]);
        if (more) beside(2);
        // How full the pools got, for the next frames' split; and the buffer is free again.
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                      CS, VK_PIPELINE_STAGE_TRANSFER_BIT);
        if (back)
        {
            const VkBufferCopy c{0, slot * sizeof(GpuCv2RayHeader), sizeof(GpuCv2RayHeader)};
            vkCmdCopyBuffer(cmd, cv2RayBuf, back, 1, &c);
            memoryBarrier(cmd, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
    };
    for (uint32_t r = 0; r < rounds; ++r)
    {
        const uint32_t g0 = r * rowsG, g1 = std::min(g0 + rowsG, mgy);
        if (g0 >= g1) { rounds = r; break; }
        hd.row0 = g0 * 16u;
        hd.row1 = g1 * 16u;
        round(hd, r, [&](VkPipeline (&p)[2]) { grid(p, g1 - g0); }, g1 == mgy);
    }
    Cv2RayRun run;
    run.rounds = rounds;
    run.rays = gw * mgy * 16u;
    cv2PassStampTo(cmd, 10);   // the shading
    if (cv2AdaptiveNow)
    {
        // Its rays are the listed tiles', at most the whole cloud grid; what does not fit thins the light (cv2_rays.glsl).
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, RW | VK_ACCESS_INDIRECT_COMMAND_READ_BIT, CS, CS | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
        run.raysB = ((cv2HalfW + 31) / 32) * ((cv2HalfH + 31) / 32) * 1024u;
        cv2RayWantBytes = std::max(cv2RayWantBytes, cv2RayLayout(run.raysB, cv2RayPer[1], 1.0f, cv2RayBytes, hd));
        hd.kind = 1;
        hd.row1 = 0xFFFFFFFFu;
        round(hd, kCv2RayMaxRounds, tiles, false);
    }
    cv2RayRoundsNow = rounds;
    cv2RayRunS[ctx.frameSlot] = run;
    return true;
}

// ─── Swapchain-sized targets ──────────────────────────────────────────────────────────────────────
void SatelliteSim::createCloudsV2Targets(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    const VkExtent2D halfE = cv2FullDeferred ? VkExtent2D{1u, 1u} : computeCloudExtent(ctx);   // 1x1 placeholder on light tiers
    cv2HalfW = halfE.width;
    cv2HalfH = halfE.height;
    cv2QuarterW = (cv2HalfW + 1) / 2;
    cv2QuarterH = (cv2HalfH + 1) / 2;
    const uint32_t farW = cv2FullDeferred ? 1u : ctx.swapExtent.width;
    const uint32_t farH = cv2FullDeferred ? 1u : ctx.swapExtent.height;

    auto make = [&](uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags extra,
                    VkImage &img, VmaAllocation &mem, VkImageView &view)
    {
        ctx.createImage(w, h, fmt, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | extra, img, mem);
        view = makeView(dev, img, VK_IMAGE_VIEW_TYPE_2D, fmt, 0, 1, 1);
    };
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R16G16B16A16_SFLOAT, 0, cv2NewImg, cv2NewMem, cv2NewView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R32G32_SFLOAT, 0, cv2NewDepthImg, cv2NewDepthMem, cv2NewDepthView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R16G16B16A16_SFLOAT,
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         cv2ResolvedImg, cv2ResolvedMem, cv2ResolvedView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         cv2ResolvedDepthImg, cv2ResolvedDepthMem, cv2ResolvedDepthView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         cv2HistoryImg, cv2HistoryMem, cv2HistoryView);
    const uint32_t fbW = (cv2FullDeferred || cv2FullResActive()) ? 1u : cv2HalfW;
    const uint32_t fbH = (cv2FullDeferred || cv2FullResActive()) ? 1u : cv2HalfH;
    make(fbW, fbH, VK_FORMAT_R16G16B16A16_SFLOAT, 0, cv2FullImg, cv2FullMem, cv2FullView);
    make(fbW, fbH, VK_FORMAT_R32G32_SFLOAT, 0, cv2FullDepthImg, cv2FullDepthMem, cv2FullDepthView);
    make(farW, farH, VK_FORMAT_R16G16B16A16_SFLOAT, 0, cv2FarImg, cv2FarMem, cv2FarView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         cv2AgeImg, cv2AgeMem, cv2AgeView);
    make(cv2HalfW, cv2HalfH, VK_FORMAT_R32G32_SFLOAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         cv2AgeHistImg, cv2AgeHistMem, cv2AgeHistView);
    ctx.createBuffer((VkDeviceSize)cv2QuarterW * cv2QuarterH * 8u + 16u,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                     cv2ProfileBuf, cv2ProfileMem);

    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    for (VkImage img : {cv2NewImg, cv2NewDepthImg, cv2ResolvedImg, cv2ResolvedDepthImg, cv2HistoryImg, cv2FullImg, cv2FullDepthImg,
                        cv2FarImg, cv2AgeImg, cv2AgeHistImg})
        ctx.imageBarrier(cmd, img, 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    VkClearColorValue clr{};
    clr.float32[3] = 1.0f;
    VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, cv2ResolvedImg, VK_IMAGE_LAYOUT_GENERAL, &clr, 1, &rng);
    vkCmdClearColorImage(cmd, cv2HistoryImg, VK_IMAGE_LAYOUT_GENERAL, &clr, 1, &rng);
    VkClearColorValue zero{};
    vkCmdClearColorImage(cmd, cv2ResolvedDepthImg, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
    VkClearColorValue old{};
    old.float32[0] = 64.0f;
    vkCmdClearColorImage(cmd, cv2AgeImg, VK_IMAGE_LAYOUT_GENERAL, &old, 1, &rng);
    vkCmdClearColorImage(cmd, cv2AgeHistImg, VK_IMAGE_LAYOUT_GENERAL, &old, 1, &rng);
    vkCmdFillBuffer(cmd, cv2ProfileBuf, 0, VK_WHOLE_SIZE, 0xFFFFFFFFu);   // "no profile"
    ctx.endOneTimeCommands(cmd);

    VkDescriptorImageInfo depthInfo{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo profInfo{cv2ProfileBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo newOut{VK_NULL_HANDLE, cv2NewView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo newDepthOut{VK_NULL_HANDLE, cv2NewDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo newIn{cv2ClampSampler, cv2NewView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo newDepthIn{cv2ClampSampler, cv2NewDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo histIn0{cv2ClampSampler, cv2HistoryView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo histIn1{cv2ClampSampler, cv2ResolvedView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resOut0{VK_NULL_HANDLE, cv2ResolvedView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resOut1{VK_NULL_HANDLE, cv2HistoryView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resDepthOut{VK_NULL_HANDLE, cv2ResolvedDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resDepthIn{cv2ClampSampler, cv2ResolvedDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo fullOut{VK_NULL_HANDLE, cv2FullView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo fullDepthOut{VK_NULL_HANDLE, cv2FullDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo fullIn{cv2ClampSampler, cv2FullView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo fullDepthIn{cv2ClampSampler, cv2FullDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo farOut{VK_NULL_HANDLE, cv2FarView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo ageOut0{VK_NULL_HANDLE, cv2AgeView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo ageOut1{VK_NULL_HANDLE, cv2AgeHistView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo ageIn0{cv2ClampSampler, cv2AgeHistView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo ageIn1{cv2ClampSampler, cv2AgeView, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorType TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    std::vector<VkWriteDescriptorSet> w;
    w.reserve(38);
    for (int p = 0; p < 2; ++p)
    {
        VkDescriptorSet ms = p == 0 ? cv2MarchDescSet : cv2MarchDescSetAlt;
        VkDescriptorSet rs = p == 0 ? cv2ResolveDescSet : cv2ResolveDescSetAlt;
        w.push_back(imageWrite(ms, 6, TEX, &depthInfo));
        w.push_back(bufferWrite(ms, 22, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &profInfo));
        w.push_back(imageWrite(ms, 10, IMG, &newOut));
        w.push_back(imageWrite(ms, 11, IMG, &newDepthOut));
        w.push_back(imageWrite(ms, 16, TEX, &resDepthIn));
        w.push_back(imageWrite(ms, 27, TEX, p == 0 ? &histIn0 : &histIn1));
        w.push_back(imageWrite(ms, 17, IMG, &fullOut));
        w.push_back(imageWrite(ms, 18, IMG, &fullDepthOut));
        w.push_back(imageWrite(ms, 21, IMG, &farOut));

        w.push_back(imageWrite(rs, 11, TEX, &depthInfo));
        w.push_back(imageWrite(rs, 1, TEX, &newIn));
        w.push_back(imageWrite(rs, 2, TEX, &newDepthIn));
        w.push_back(imageWrite(rs, 3, TEX, p == 0 ? &histIn0 : &histIn1));
        w.push_back(imageWrite(rs, 4, IMG, p == 0 ? &resOut0 : &resOut1));
        w.push_back(imageWrite(rs, 5, IMG, &resDepthOut));
        w.push_back(imageWrite(rs, 6, TEX, &fullIn));
        w.push_back(imageWrite(rs, 7, TEX, &fullDepthIn));
        w.push_back(imageWrite(rs, 9, IMG, p == 0 ? &ageOut0 : &ageOut1));
        w.push_back(imageWrite(rs, 10, TEX, p == 0 ? &ageIn0 : &ageIn1));
    }
    frameSafeUpdateDescriptorSets(dev, (uint32_t)w.size(), w.data(), 0, nullptr);
    cv2HistParity = 0;
    cv2ScreenResetOnly = cv2ScreenResetOnly || cv2HistoryValid;   // the Sun shadow grids keep (recordCloudsV2 params)
    cv2HistoryValid = false;
    cv2SeaReflRanLast = false;   // (the far layer's image is new: no reflection history in it)
    if (meshRendererInit) // the deferred mesh lighting reads the opacity profile (the cloud in front of a mesh)
        meshRenderer.setCloudProfile(cv2ProfileBuf);
}

void SatelliteSim::destroyCloudsV2Targets(VkDevice device)
{
    VkImageView *views[] = {&cv2NewView, &cv2NewDepthView, &cv2ResolvedView, &cv2ResolvedDepthView, &cv2HistoryView,
                            &cv2FullView, &cv2FullDepthView, &cv2FarView, &cv2AgeView, &cv2AgeHistView};
    VkImage *imgs[] = {&cv2NewImg, &cv2NewDepthImg, &cv2ResolvedImg, &cv2ResolvedDepthImg, &cv2HistoryImg,
                       &cv2FullImg, &cv2FullDepthImg, &cv2FarImg, &cv2AgeImg, &cv2AgeHistImg};
    VmaAllocation *mems[] = {&cv2NewMem, &cv2NewDepthMem, &cv2ResolvedMem, &cv2ResolvedDepthMem, &cv2HistoryMem,
                              &cv2FullMem, &cv2FullDepthMem, &cv2FarMem, &cv2AgeMem, &cv2AgeHistMem};
    if (cv2ProfileBuf) vkDestroyBuffer(device, cv2ProfileBuf, nullptr);
    if (cv2ProfileMem) vmaFreeMem(device, cv2ProfileMem, nullptr);
    cv2ProfileBuf = VK_NULL_HANDLE;
    cv2ProfileMem = VK_NULL_HANDLE;
    if (cv2RayBuf) vkDestroyBuffer(device, cv2RayBuf, nullptr);
    if (cv2RayMem) vmaFreeMem(device, cv2RayMem, nullptr);
    cv2RayBuf = VK_NULL_HANDLE;   // (made again for the new grid: cv2EnsureRayBuffer)
    cv2RayMem = VK_NULL_HANDLE;
    cv2RayBytes = cv2RayWantBytes = 0;
    for (int i = 0; i < 10; ++i)
    {
        if (*views[i]) vkDestroyImageView(device, *views[i], nullptr);
        if (*imgs[i]) vkDestroyImage(device, *imgs[i], nullptr);
        if (*mems[i]) vmaFreeMem(device, *mems[i], nullptr);
        *views[i] = VK_NULL_HANDLE;
        *imgs[i] = VK_NULL_HANDLE;
        *mems[i] = VK_NULL_HANDLE;
    }
}

// The driver's statistics for a compute pipeline ("Register Count 128, ..."), or "" when the device
// has no VK_KHR_pipeline_executable_properties.
static std::string pipelineStatsLine(VulkanContext &ctx, VkPipeline p)
{
    if (!ctx.pipelineStatsSupported || !p) return "";
    auto getProps = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(
        ctx.device, "vkGetPipelineExecutablePropertiesKHR");
    auto getStats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(
        ctx.device, "vkGetPipelineExecutableStatisticsKHR");
    if (!getProps || !getStats) return "";
    VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    pi.pipeline = p;
    uint32_t ne = 0;
    getProps(ctx.device, &pi, &ne, nullptr);
    std::string out;
    for (uint32_t e = 0; e < ne; ++e)
    {
        VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        ei.pipeline = p;
        ei.executableIndex = e;
        uint32_t ns = 0;
        getStats(ctx.device, &ei, &ns, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> st(ns, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        getStats(ctx.device, &ei, &ns, st.data());
        for (auto &s : st)
        {
            char buf[160];
            switch (s.format)
            {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: snprintf(buf, sizeof(buf), "%s %d", s.name, (int)s.value.b32); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: snprintf(buf, sizeof(buf), "%s %lld", s.name, (long long)s.value.i64); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: snprintf(buf, sizeof(buf), "%s %llu", s.name, (unsigned long long)s.value.u64); break;
            default: snprintf(buf, sizeof(buf), "%s %.3g", s.name, s.value.f64); break;
            }
            out += std::string(out.empty() ? "" : ", ") + buf;
        }
    }
    return out;
}

// Harness `shaders reload`: rebuild the march and resolve pipelines from the SPVs now on disk, so a
// shader iteration costs a rebuild instead of an app launch (launches are what freeze this machine,
// docs/FREEZES.md). Same layouts, so descriptors and push constants carry over. Returns what failed.
// marchSpv overrides the march's file (an A/B against another build in one batch); stats receives the
// driver's statistics for the new march pipeline.
// Smooth tiles (cloud_v2_tiles.comp): the classification (kMode 1) and the fill (kMode 2); their rays are the march's pass F.
// Replaces the pipelines; throws on failure.
void SatelliteSim::makeSmoothTilePipelines(VulkanContext &ctx)
{
    const uint32_t m1[1] = {1u}, m2[1] = {2u};
    VkPipeline np[2] = {makeComputePipeline(ctx, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout, m1, 1),
                        makeComputePipeline(ctx, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout, m2, 1)};
    VkPipeline *dst[2] = {&cv2TilesSmoothPipeline, &cv2TilesFillPipeline};
    for (int i = 0; i < 2; ++i)
    {
        if (*dst[i]) vkDestroyPipeline(ctx.device, *dst[i], nullptr);
        *dst[i] = np[i];
    }
}

std::string SatelliteSim::reloadCloudsV2Shaders(VulkanContext &ctx, const std::string &marchSpv, std::string &stats,
                                                uint32_t wgX, uint32_t wgY, const std::string &resolveSpv,
                                                const std::string &lightningSpv, const std::string &compositeSpv,
                                                const std::string &cdcSpv, const std::string &farSpv)
{
    // Each override (harness `shaders reload march= resolve= lightning= composite=`) loads another SPV, so several
    // experiments can share one live app without overwriting the shipped SPVs; an empty one loads the shipped file.
    auto pick = [](const std::string &o, const char *def) { return o.empty() ? def : o.c_str(); };
    if (wgX && wgY) { cv2MarchWg[0] = wgX; cv2MarchWg[1] = wgY; }
    gCv2StormSpec = cloudSpecWanted();
    cv2StormSpecBuilt = gCv2StormSpec;
    cv2LastSpv[0] = marchSpv; cv2LastSpv[1] = resolveSpv; cv2LastSpv[2] = lightningSpv; cv2LastSpv[3] = compositeSpv; cv2LastSpv[4] = cdcSpv;
    cv2LastSpv[5] = farSpv;
    vkDeviceWaitIdle(ctx.device);
    std::string err = reloadStormMapShader(ctx, "shaders/cloud_v2_stormmap.comp.spv");
    writeStormVolDescriptors(ctx);   // (the recordings' atlases or the storm map: storm_model may be what changed)
    auto swap = [&](VkPipeline &p, const char *spv, VkPipelineLayout layout, const uint32_t *wg) {
        try
        {
            VkPipeline np = makeComputePipeline(ctx, spv, layout, wg);
            if (p) vkDestroyPipeline(ctx.device, p, nullptr);
            p = np;
        }
        catch (const std::exception &e)
        {
            err += std::string(e.what()) + "; ";
        }
    };
    // The march: the staged one's passes, or the one shader (march=, march_stages 0).
    for (VkPipeline *pp : {&cv2MarchPipeline, &cv2MarchPassBPipeline, &cv2MarchPassFPipeline, &cv2MarchNoDustPipeline,
                           &cv2MarchPassBNoDustPipeline, &cv2MarchPassFNoDustPipeline})
    {
        if (*pp) vkDestroyPipeline(ctx.device, *pp, nullptr);
        *pp = VK_NULL_HANDLE;
    }
    const bool oneMarch = cv2MarchStages <= 0.5f || !marchSpv.empty();
    if (oneMarch)
    {
        try { cv2EnsureOneMarch(ctx, dustGpuOn); }
        catch (const std::exception &e) { err += std::string(e.what()) + "; "; }
    }
    destroyCv2StagePipelines(ctx.device);
    if (!oneMarch)
    {
        try { cv2EnsureStagePipelines(ctx, dustGpuOn, cv2FullRes > 0.5f); }
        catch (const std::exception &e) { err += std::string(e.what()) + "; "; }
    }
    swap(cv2ResolvePipeline, pick(resolveSpv, "shaders/cloud_v2_resolve.comp.spv"), cv2ResolvePipeLayout, nullptr);
    swap(cv2TilesPipeline, "shaders/cloud_v2_tiles.comp.spv", cv2MarchPipeLayout, nullptr);
    try
    {
        makeSmoothTilePipelines(ctx);
    }
    catch (const std::exception &e)
    {
        err += std::string(e.what()) + "; ";
    }
    for (int i = 0; i < kCv2LtParts; ++i)
        swap(cv2LightningPipelines[i], kCv2LtParts == 1 ? pick(lightningSpv, kCv2LtSpv[i]) : kCv2LtSpv[i], cv2MarchPipeLayout, nullptr);
    swap(cv2SunLutPipeline, "shaders/cloud_v2_sunlut.comp.spv", cv2MarchPipeLayout, nullptr);
    swap(cv2FroxPipeline, "shaders/cloud_v2_froxel.comp.spv", cv2MarchPipeLayout, nullptr);
    if (skyApPipeLayout)
        swap(skyApPipeline, "shaders/sky_ap.comp.spv", skyApPipeLayout, nullptr);
    if (potatoSkyPipeline)
        swap(potatoSkyPipeline, "shaders/potato_sky.comp.spv", skyApPipeLayout, nullptr);
    potatoSkyKey[0].clear();
    potatoSkyKey[1].clear();
    swap(cv2TshPipeline, "shaders/cloud_v2_terrsun.comp.spv", cv2MarchPipeLayout, nullptr);
    if (cv2BvAllocated)
    {
        for (uint32_t m = 0; m < 5; ++m)
        {
            try
            {
                const uint32_t spec[3] = {0u, 0u, m};
                VkPipeline np = makeComputePipeline(ctx, "shaders/cloud_v2_beamvol.comp.spv", cv2MarchPipeLayout, spec, 3);
                if (cv2BvPipelines[m]) vkDestroyPipeline(ctx.device, cv2BvPipelines[m], nullptr);
                cv2BvPipelines[m] = np;
            }
            catch (const std::exception &e)
            {
                err += std::string(e.what()) + "; ";
            }
        }
    }
    cv2SunLutKey[0] = -1.0f;   // bake it again with the new shader
    swap(cv2FarPipeline, pick(farSpv, "shaders/cloud_v2_far.comp.spv"), cv2MarchPipeLayout, nullptr);   // (far=, 2026-12-08)
    swap(cv2SeaReflPipeline, "shaders/cloud_v2_searefl.comp.spv", cv2MarchPipeLayout, nullptr);
    try
    {
        const uint32_t specM[3] = {0u, 0u, 1u};
        VkPipeline np = makeComputePipeline(ctx, "shaders/cloud_v2_searefl.comp.spv", cv2MarchPipeLayout, specM, 3);
        if (cv2SeaReflMipPipeline) vkDestroyPipeline(ctx.device, cv2SeaReflMipPipeline, nullptr);
        cv2SeaReflMipPipeline = np;
    }
    catch (const std::exception &e)
    {
        err += std::string(e.what()) + "; ";
    }
    if (cv2CombinePipeline)
        swap(cv2CombinePipeline, "shaders/cloud_v2_combine.comp.spv", cv2CombinePipeLayout, nullptr);
    for (int m = 0; m < 2; ++m)
    {
        const uint32_t spec[3] = {0u, 0u, (uint32_t)m};
        VkPipeline &cp = m == 0 ? cv2CdcPipeline : cv2CdcBakePipeline;
        try
        {
            VkPipeline np = makeComputePipeline(ctx, pick(cdcSpv, "shaders/cloud_v2_cdc.comp.spv"), cv2MarchPipeLayout, spec, 3);
            if (cp) vkDestroyPipeline(ctx.device, cp, nullptr);
            cp = np;
        }
        catch (const std::exception &e)
        {
            err += std::string(e.what()) + "; ";
        }
    }
    ++cv2CdcEpoch;      // and the clipmap
    swap(cloudMarchPipeline, pick(compositeSpv, cloudMarchShader()), cloudMarchPipeLayout, nullptr);   // the composite
    cv2HistoryValid = false;
    stats = "march: " + pipelineStatsLine(ctx, dustGpuOn ? cv2MarchPipeline : cv2MarchNoDustPipeline);
    // The composite's too (2026-10-21: its plume / dust pass is timed with composite= variants).
    if (const std::string cs = pipelineStatsLine(ctx, cloudMarchPipeline); !cs.empty())
        stats += "; composite: " + cs;
    if (const std::string rs = pipelineStatsLine(ctx, cv2ResolvePipeline); !rs.empty())
        stats += "; resolve: " + rs;
    static const char *kStage[3] = {"walk", "light", "shade"};
    const int sd = dustGpuOn ? 1 : 0;
    const VkPipeline sp[3] = {cv2WalkPipelines[sd][0], cv2LightPipelines[sd], cv2ShadePipelines[sd][0]};
    for (int i = 0; i < 3; ++i)
        if (const std::string ns = pipelineStatsLine(ctx, sp[i]); !ns.empty())
            stats += std::string("; ") + kStage[i] + ": " + ns;
    return err;
}

// Harness `shaders reload sky=<spv> sky_taa=<spv>` (2026-10-24): the full sky pass from other fragment SPVs, so sky
// variants interleave in one live app like the cloud passes'. Same layouts and descriptor sets; the TAA images are
// recreated (history dropped). Not on a light tier (the full sky pipelines are deferred there).
std::string SatelliteSim::reloadSkyShaders(VulkanContext &ctx, const std::string &skySpv, const std::string &skyTaaSpv,
                                           std::string &stats)
{
    skyFragSpvOverride = skySpv;
    skyTaaFragSpvOverride = skyTaaSpv;
    if (fullSkyDeferred)
        return "the full sky pipelines are deferred (light tier)";
    vkDeviceWaitIdle(ctx.device);
    try
    {
        vkDestroyPipeline(ctx.device, skyBgPipeline, nullptr);
        skyBgPipeline = VK_NULL_HANDLE;
        vkDestroyPipeline(ctx.device, skyBgMinimalPipeline, nullptr);
        skyBgMinimalPipeline = VK_NULL_HANDLE;
        vkDestroyPipeline(ctx.device, skyBgLitePipeline, nullptr);
        skyBgLitePipeline = VK_NULL_HANDLE;
        createSkyBgPipeline(ctx);
        destroySkyLowResResources(ctx.device);
        createSkyLowResResources(ctx);
        destroySkyTaaResources(ctx.device);
        createSkyTaaResources(ctx);
    }
    catch (const std::exception &e)
    {
        return std::string(e.what());
    }
    stats = pipelineStatsLine(ctx, skyTaaPipeline ? skyTaaPipeline : skyBgPipeline);
    // The SKY_LITE pipeline too (2026-11-22: `sky_lite=` variants are timed against each other).
    if (const std::string ls = pipelineStatsLine(ctx, skyBgLitePipeline); !ls.empty())
        stats += "; lite: " + ls;
    return "";
}

void SatelliteSim::destroyCv2StagePipelines(VkDevice device)
{
    for (int d = 0; d < 2; ++d)
        for (VkPipeline *p : {&cv2WalkPipelines[d][0], &cv2WalkPipelines[d][1], &cv2LightPipelines[d], &cv2ShadePipelines[d][0], &cv2ShadePipelines[d][1]})
        {
            if (*p) vkDestroyPipeline(device, *p, nullptr);
            *p = VK_NULL_HANDLE;
        }
}

void SatelliteSim::destroyCloudsV2(VkDevice device)
{
    destroyCloudsV2Targets(device);
    if (cv2MarchPipeline) vkDestroyPipeline(device, cv2MarchPipeline, nullptr);
    if (cv2ResolvePipeline) vkDestroyPipeline(device, cv2ResolvePipeline, nullptr);
    for (VkPipeline p : cv2LightningPipelines)
        if (p) vkDestroyPipeline(device, p, nullptr);
    destroyCv2StagePipelines(device);
    if (cv2MarchPassBPipeline) vkDestroyPipeline(device, cv2MarchPassBPipeline, nullptr);
    cv2MarchPassBPipeline = VK_NULL_HANDLE;
    if (cv2MarchNoDustPipeline) vkDestroyPipeline(device, cv2MarchNoDustPipeline, nullptr);
    if (cv2MarchPassBNoDustPipeline) vkDestroyPipeline(device, cv2MarchPassBNoDustPipeline, nullptr);
    cv2MarchNoDustPipeline = cv2MarchPassBNoDustPipeline = VK_NULL_HANDLE;
    if (cv2TilesPipeline) vkDestroyPipeline(device, cv2TilesPipeline, nullptr);
    cv2TilesPipeline = VK_NULL_HANDLE;
    for (VkPipeline *pp : {&cv2MarchPassFPipeline, &cv2MarchPassFNoDustPipeline, &cv2TilesSmoothPipeline, &cv2TilesFillPipeline})
    {
        if (*pp) vkDestroyPipeline(device, *pp, nullptr);
        *pp = VK_NULL_HANDLE;
    }
    if (cv2TileBuf) vkDestroyBuffer(device, cv2TileBuf, nullptr);
    if (cv2TileMem) vmaFreeMem(device, cv2TileMem, nullptr);
    cv2TileBuf = VK_NULL_HANDLE; cv2TileMem = VK_NULL_HANDLE;
    if (cv2SunLutPipeline) vkDestroyPipeline(device, cv2SunLutPipeline, nullptr);
    cv2SunLutPipeline = VK_NULL_HANDLE;
    if (cv2FroxPipeline) vkDestroyPipeline(device, cv2FroxPipeline, nullptr);
    cv2FroxPipeline = VK_NULL_HANDLE;
    if (potatoSkyPipeline) vkDestroyPipeline(device, potatoSkyPipeline, nullptr);
    if (potatoSkyPool) vkDestroyDescriptorPool(device, potatoSkyPool, nullptr);
    if (potatoSkySampler) vkDestroySampler(device, potatoSkySampler, nullptr);
    if (potatoSkyView) vkDestroyImageView(device, potatoSkyView, nullptr);
    if (potatoSkyImg) vkDestroyImage(device, potatoSkyImg, nullptr);
    if (potatoSkyMem) vmaFreeMem(device, potatoSkyMem, nullptr);
    potatoSkyPipeline = VK_NULL_HANDLE; potatoSkyPool = VK_NULL_HANDLE; potatoSkySet = VK_NULL_HANDLE;
    potatoSkySampler = VK_NULL_HANDLE; potatoSkyView = VK_NULL_HANDLE; potatoSkyImg = VK_NULL_HANDLE; potatoSkyMem = VK_NULL_HANDLE;
    potatoSkyBound = potatoMesoBound = false;
    if (skyApPipeline) vkDestroyPipeline(device, skyApPipeline, nullptr);
    if (skyApNcPipeline) vkDestroyPipeline(device, skyApNcPipeline, nullptr);
    skyApNcPipeline = VK_NULL_HANDLE;
    if (skyApPipeLayout) vkDestroyPipelineLayout(device, skyApPipeLayout, nullptr);
    if (skyApPool) vkDestroyDescriptorPool(device, skyApPool, nullptr);
    if (skyApSetLayout) vkDestroyDescriptorSetLayout(device, skyApSetLayout, nullptr);
    if (skyApSampler) vkDestroySampler(device, skyApSampler, nullptr);
    if (skyApView) vkDestroyImageView(device, skyApView, nullptr);
    if (skyApImg) vkDestroyImage(device, skyApImg, nullptr);
    if (skyApMem) vmaFreeMem(device, skyApMem, nullptr);
    skyApPipeline = VK_NULL_HANDLE; skyApPipeLayout = VK_NULL_HANDLE; skyApPool = VK_NULL_HANDLE;
    skyApSetLayout = VK_NULL_HANDLE; skyApSet = VK_NULL_HANDLE;
    skyApSampler = VK_NULL_HANDLE; skyApView = VK_NULL_HANDLE; skyApImg = VK_NULL_HANDLE; skyApMem = VK_NULL_HANDLE;
    if (cv2TshPipeline) vkDestroyPipeline(device, cv2TshPipeline, nullptr);
    cv2TshPipeline = VK_NULL_HANDLE;
    if (cv2FarPipeline) vkDestroyPipeline(device, cv2FarPipeline, nullptr);
    cv2FarPipeline = VK_NULL_HANDLE;
    if (cv2SeaReflPipeline) vkDestroyPipeline(device, cv2SeaReflPipeline, nullptr);
    cv2SeaReflPipeline = VK_NULL_HANDLE;
    if (cv2SeaReflMipPipeline) vkDestroyPipeline(device, cv2SeaReflMipPipeline, nullptr);
    cv2SeaReflMipPipeline = VK_NULL_HANDLE;
    if (cloudReflPipeline) vkDestroyPipeline(device, cloudReflPipeline, nullptr);
    if (cloudReflPipeLayout) vkDestroyPipelineLayout(device, cloudReflPipeLayout, nullptr);
    if (cloudReflDescPool) vkDestroyDescriptorPool(device, cloudReflDescPool, nullptr);
    if (cloudReflDescLayout) vkDestroyDescriptorSetLayout(device, cloudReflDescLayout, nullptr);
    cloudReflPipeline = VK_NULL_HANDLE; cloudReflPipeLayout = VK_NULL_HANDLE;
    cloudReflDescPool = VK_NULL_HANDLE; cloudReflDescLayout = VK_NULL_HANDLE; cloudReflDescSet = VK_NULL_HANDLE;
    if (cv2CdcPipeline) vkDestroyPipeline(device, cv2CdcPipeline, nullptr);
    if (cv2CdcBakePipeline) vkDestroyPipeline(device, cv2CdcBakePipeline, nullptr);
    cv2CdcPipeline = cv2CdcBakePipeline = VK_NULL_HANDLE;
    if (cv2CdcBuf) vkDestroyBuffer(device, cv2CdcBuf, nullptr);
    if (cv2CdcMem) vmaFreeMem(device, cv2CdcMem, nullptr);
    cv2CdcBuf = VK_NULL_HANDLE; cv2CdcMem = VK_NULL_HANDLE;
    if (cv2SunLutView) vkDestroyImageView(device, cv2SunLutView, nullptr);
    for (VkPipeline &bp : cv2BvPipelines)
    {
        if (bp) vkDestroyPipeline(device, bp, nullptr);
        bp = VK_NULL_HANDLE;
    }
    if (cv2BvShaftView) vkDestroyImageView(device, cv2BvShaftView, nullptr);
    if (cv2BvShaftImg) vkDestroyImage(device, cv2BvShaftImg, nullptr);
    if (cv2BvShaftMem) vmaFreeMem(device, cv2BvShaftMem, nullptr);
    cv2BvShaftView = VK_NULL_HANDLE; cv2BvShaftImg = VK_NULL_HANDLE; cv2BvShaftMem = VK_NULL_HANDLE;
    if (cv2BvLightView) vkDestroyImageView(device, cv2BvLightView, nullptr);
    if (cv2BvDensView) vkDestroyImageView(device, cv2BvDensView, nullptr);
    if (cv2BvLightImg) vkDestroyImage(device, cv2BvLightImg, nullptr);
    if (cv2BvDensImg) vkDestroyImage(device, cv2BvDensImg, nullptr);
    if (cv2BvLightMem) vmaFreeMem(device, cv2BvLightMem, nullptr);
    if (cv2BvDensMem) vmaFreeMem(device, cv2BvDensMem, nullptr);
    if (cv2BvMapBuf) vkDestroyBuffer(device, cv2BvMapBuf, nullptr);
    if (cv2BvMapMem) vmaFreeMem(device, cv2BvMapMem, nullptr);
    if (cv2BvDummyView) vkDestroyImageView(device, cv2BvDummyView, nullptr);
    if (cv2BvDummyImg) vkDestroyImage(device, cv2BvDummyImg, nullptr);
    if (cv2BvDummyMem) vmaFreeMem(device, cv2BvDummyMem, nullptr);
    if (cv2BvDummyBuf) vkDestroyBuffer(device, cv2BvDummyBuf, nullptr);
    if (cv2BvDummyBufMem) vmaFreeMem(device, cv2BvDummyBufMem, nullptr);
    cv2BvDummyView = VK_NULL_HANDLE; cv2BvDummyImg = VK_NULL_HANDLE; cv2BvDummyMem = VK_NULL_HANDLE;
    cv2BvDummyBuf = VK_NULL_HANDLE; cv2BvDummyBufMem = VK_NULL_HANDLE;
    cv2BvAllocated = false;
    cv2BvLightView = cv2BvDensView = VK_NULL_HANDLE;
    cv2BvLightImg = cv2BvDensImg = VK_NULL_HANDLE;
    cv2BvLightMem = cv2BvDensMem = cv2BvMapMem = VK_NULL_HANDLE;
    cv2BvMapBuf = VK_NULL_HANDLE;
    if (cv2SunLutImg) vkDestroyImage(device, cv2SunLutImg, nullptr);
    if (cv2SunLutMem) vmaFreeMem(device, cv2SunLutMem, nullptr);
    cv2SunLutView = VK_NULL_HANDLE; cv2SunLutImg = VK_NULL_HANDLE; cv2SunLutMem = VK_NULL_HANDLE;
    if (cv2WxL1View) vkDestroyImageView(device, cv2WxL1View, nullptr);
    cv2WxL1View = VK_NULL_HANDLE;
    for (VkImageView v : cv2WxMipViews)
        vkDestroyImageView(device, v, nullptr);
    cv2WxMipViews.clear();
    cv2WxSets.clear();
    if (cv2WxPipeline) vkDestroyPipeline(device, cv2WxPipeline, nullptr);
    if (cv2WxPipeLayout) vkDestroyPipelineLayout(device, cv2WxPipeLayout, nullptr);
    if (cv2WxPool) vkDestroyDescriptorPool(device, cv2WxPool, nullptr);
    if (cv2WxSetLayout) vkDestroyDescriptorSetLayout(device, cv2WxSetLayout, nullptr);
    cv2WxPipeline = VK_NULL_HANDLE; cv2WxPipeLayout = VK_NULL_HANDLE; cv2WxPool = VK_NULL_HANDLE;
    cv2WxSetLayout = VK_NULL_HANDLE;
    cv2LightningPipelines = {};
    if (cv2PassQuery) vkDestroyQueryPool(device, cv2PassQuery, nullptr);
    cv2PassQuery = VK_NULL_HANDLE;
    if (cv2WxQuery) vkDestroyQueryPool(device, cv2WxQuery, nullptr);
    cv2WxQuery = VK_NULL_HANDLE;
    if (cv2FlashMem && cv2FlashRealMapped) vmaUnmapMem(device, cv2FlashMem);
    cv2FlashRealMapped = nullptr;
    if (ctx_)
        ctx_->slottedDestroy(&cv2FlashHeadBuf);
    cv2FlashMapped = nullptr;
    if (cv2FlashBuf) vkDestroyBuffer(device, cv2FlashBuf, nullptr);
    if (cv2FlashMem) vmaFreeMem(device, cv2FlashMem, nullptr);
    cv2FlashBuf = VK_NULL_HANDLE; cv2FlashMem = VK_NULL_HANDLE;
    if (cv2BlueNoiseBuf) vkDestroyBuffer(device, cv2BlueNoiseBuf, nullptr);
    if (cv2BlueNoiseMem) vmaFreeMem(device, cv2BlueNoiseMem, nullptr);
    cv2BlueNoiseBuf = VK_NULL_HANDLE; cv2BlueNoiseMem = VK_NULL_HANDLE;
    destroyStormVol(device);
    destroyStormMap(device);
    destroyStormBuffer(device);
    if (cv2MarchPipeLayout) vkDestroyPipelineLayout(device, cv2MarchPipeLayout, nullptr);
    if (cv2ResolvePipeLayout) vkDestroyPipelineLayout(device, cv2ResolvePipeLayout, nullptr);
    if (cv2DescPool) vkDestroyDescriptorPool(device, cv2DescPool, nullptr);
    if (cv2MarchDescLayout) vkDestroyDescriptorSetLayout(device, cv2MarchDescLayout, nullptr);
    if (cv2ResolveDescLayout) vkDestroyDescriptorSetLayout(device, cv2ResolveDescLayout, nullptr);
    cv2MarchPipeline = cv2ResolvePipeline = VK_NULL_HANDLE;
    cv2MarchPipeLayout = cv2ResolvePipeLayout = VK_NULL_HANDLE;
    cv2DescPool = VK_NULL_HANDLE;
    cv2MarchDescLayout = cv2ResolveDescLayout = VK_NULL_HANDLE;
    if (ctx_ && cv2ParamsMapped)
        ctx_->mirrorForget(cv2ParamsMapped);
    if (cv2ParamsBuf) vkDestroyBuffer(device, cv2ParamsBuf, nullptr);
    if (cv2ParamsMem) vmaFreeMem(device, cv2ParamsMem, nullptr);
    cv2ParamsBuf = VK_NULL_HANDLE;
    cv2ParamsMem = VK_NULL_HANDLE;
    cv2ParamsMapped = nullptr;
    VkImageView *views[] = {&cv2WeatherView, &cv2ShapeView, &cv2DetailView, &cv2MesoView, &cv2MorphView, &cv2MieView,
                            &cv2ShapeCapsView, &cv2ShapeBillowView, &cv2DetailBillowView, &cv2IceOpticsView, &plumeMieView};
    VkImage *imgs[] = {&cv2WeatherImg, &cv2ShapeImg, &cv2DetailImg, &cv2MesoImg, &cv2MorphImg, &cv2MieImg, &cv2ShapeCapsImg,
                       &cv2ShapeBillowImg, &cv2DetailBillowImg, &cv2IceOpticsImg, &plumeMieImg};
    VmaAllocation *mems[] = {&cv2WeatherMem, &cv2ShapeMem, &cv2DetailMem, &cv2MesoMem, &cv2MorphMem, &cv2MieMem,
                              &cv2ShapeCapsMem, &cv2ShapeBillowMem, &cv2DetailBillowMem, &cv2IceOpticsMem, &plumeMieMem};
    for (int i = 0; i < (int)(sizeof(views) / sizeof(views[0])); ++i)
    {
        if (*views[i]) vkDestroyImageView(device, *views[i], nullptr);
        if (*imgs[i]) vkDestroyImage(device, *imgs[i], nullptr);
        if (*mems[i]) vmaFreeMem(device, *mems[i], nullptr);
        *views[i] = VK_NULL_HANDLE;
        *imgs[i] = VK_NULL_HANDLE;
        *mems[i] = VK_NULL_HANDLE;
    }
    if (cv2RepeatSampler) vkDestroySampler(device, cv2RepeatSampler, nullptr);
    if (cv2ClampSampler) vkDestroySampler(device, cv2ClampSampler, nullptr);
    cv2RepeatSampler = cv2ClampSampler = VK_NULL_HANDLE;
}

// The clipmap's full buffer, on the first frame it is switched on (top of recordCompute: the last frame's fence has been
// waited on and nothing this frame has recorded the set yet). Stamp 0 everywhere: every cell reads unknown until baked.
void SatelliteSim::cv2EnsureCdcBuffer(VulkanContext &ctx)
{
    if (cv2FullDeferred || cloudsV2Off() || cv2CdcBufFull || cv2CdcSkip <= 0.5f || !cv2MarchDescSet)
        return;
    ctx.drainFrames();
    if (cv2CdcBuf) vkDestroyBuffer(ctx.device, cv2CdcBuf, nullptr);
    if (cv2CdcMem) vmaFreeMem(ctx.device, cv2CdcMem, nullptr);
    ctx.createBuffer(kCv2CdcBufBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cv2CdcBuf, cv2CdcMem);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    vkCmdFillBuffer(cmd, cv2CdcBuf, 0, VK_WHOLE_SIZE, 0);
    ctx.endOneTimeCommands(cmd);
    VkDescriptorBufferInfo cdc{cv2CdcBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2] = {
        bufferWrite(cv2MarchDescSet, 23, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &cdc),
        bufferWrite(cv2MarchDescSetAlt, 23, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &cdc)};
    frameSafeUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
    cv2CdcBufFull = true;
    ++cv2CdcEpoch;
    Log::line("clouds v2: cloud density clipmap allocated (" + std::to_string(kCv2CdcBufBytes >> 20) + " MB)");
}

// "shape_lobes" (was "shape_caps", 2026-10-22): when it changes, point every set that reads the shape volume at that bake. Called at
// the top of recordCompute, before this frame records anything that binds these sets.
void SatelliteSim::cv2SyncShapeVolume(VulkanContext &ctx)
{
    if (cv2FullDeferred || cv2ShapeCaps == cv2ShapeCapsUsed || !cv2MarchDescSet)
        return;
    ensureCv2ActiveNoiseVolumes(ctx);
    cv2ShapeCapsUsed = cv2ShapeCaps;
    VkDescriptorImageInfo shape{cv2RepeatSampler, cv2ShapeActiveView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo detail{cv2RepeatSampler, cv2DetailActiveView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[4] = {
        imageWrite(cv2MarchDescSet, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shape),
        imageWrite(cv2MarchDescSet, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &detail),
        imageWrite(cv2MarchDescSetAlt, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shape),
        imageWrite(cv2MarchDescSetAlt, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &detail)};
    frameSafeUpdateDescriptorSets(ctx.device, 4, w, 0, nullptr);
    writeCloudsV2ConsumerDescriptors(ctx);
    cv2HistoryValid = false;
}

// cloud_march.comp bindings 15-20 + 22 and beam_self_march.comp bindings 5-9. Called once both sets
// exist (init) and again after a resize (19/20 point at the recreated resolved images).
void SatelliteSim::writeCloudsV2ConsumerDescriptors(VulkanContext &ctx)
{
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    VkDescriptorBufferInfo v2Info{cv2ParamsBuf, 0, sizeof(GpuCloudV2Params)};
    VkDescriptorImageInfo weather{cv2RepeatSampler, cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkImageView shV = cv2ShapeActiveView();
    VkDescriptorImageInfo shape{cv2RepeatSampler, shV,
                                shV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo meso{cv2RepeatSampler, cv2MesoView ? cv2MesoView : cv2BvDummyView,
                               cv2MesoView ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo morph{cv2RepeatSampler, cv2MorphView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo res0{cv2ClampSampler, cv2ResolvedView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo res1{cv2ClampSampler, cv2HistoryView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resDepth{cv2ClampSampler, cv2ResolvedDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo flashes{cv2FlashBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo storms{stormBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo profile{cv2ProfileBuf, 0, VK_WHOLE_SIZE};   // the march's opacity profile (composite 26)
    VkDescriptorImageInfo weatherCube{cv2RepeatSampler, cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo farLayer{VK_NULL_HANDLE, cv2FarView, VK_IMAGE_LAYOUT_GENERAL};   // review 18
    writeWaterPointsLandImage(ctx.device);
    VkDescriptorBufferInfo engineLights{kDustBuf, 0, VK_WHOLE_SIZE};   // the dust list's tail: the sea's light glints
    VkDescriptorBufferInfo skyAp{cv2FlashBuf, 0, VK_WHOLE_SIZE}; // binding 33 kept as placeholder; Phase 4 AP uses tcSet binding 4 (sampler3D)
    std::vector<VkWriteDescriptorSet> w;
    w.reserve(32);
    w.push_back(imageWrite(skyDescSet, 7, TEX, &weatherCube));
    w.push_back(imageWrite(skyDescSet, 29, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &farLayer));
    w.push_back(bufferWrite(skyDescSet, 30, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &flashes));
    w.push_back(bufferWrite(skyDescSet, 31, UBO, &v2Info));
    w.push_back(bufferWrite(skyDescSet, 32, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &engineLights));
    w.push_back(bufferWrite(skyDescSet, 33, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &skyAp));
    for (int p = 0; p < 2; ++p)
    {
        VkDescriptorSet cs = p == 0 ? cloudMarchDescSet : cloudMarchDescSetAlt;
        if (!cs) continue;
        w.push_back(bufferWrite(cs, 21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &flashes));
        w.push_back(bufferWrite(cs, 26, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &profile));
        w.push_back(bufferWrite(cs, 15, UBO, &v2Info));
        w.push_back(imageWrite(cs, 16, TEX, &weather));
        w.push_back(imageWrite(cs, 17, TEX, &shape));
        w.push_back(imageWrite(cs, 18, TEX, &meso));
        w.push_back(imageWrite(cs, 19, TEX, p == 0 ? &res0 : &res1));
        w.push_back(imageWrite(cs, 20, TEX, &resDepth));
        w.push_back(imageWrite(cs, 22, TEX, &morph));
    }
    w.push_back(bufferWrite(beamSelfMarchDescSet, 5, UBO, &v2Info));
    w.push_back(imageWrite(beamSelfMarchDescSet, 6, TEX, &weather));
    w.push_back(imageWrite(beamSelfMarchDescSet, 7, TEX, &shape));
    w.push_back(imageWrite(beamSelfMarchDescSet, 8, TEX, &meso));
    w.push_back(imageWrite(beamSelfMarchDescSet, 9, TEX, &morph));
    w.push_back(bufferWrite(beamSelfMarchDescSet, 10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storms));
    VkDescriptorImageInfo volM = stormVolInfo(0), volV = stormVolInfo(1), cgM = stormVolInfo(2), cgV = stormVolInfo(3);
    w.push_back(imageWrite(beamSelfMarchDescSet, 11, TEX, &volM));
    w.push_back(imageWrite(beamSelfMarchDescSet, 12, TEX, &volV));
    w.push_back(imageWrite(beamSelfMarchDescSet, 13, TEX, &cgM));
    w.push_back(imageWrite(beamSelfMarchDescSet, 14, TEX, &cgV));
    frameSafeUpdateDescriptorSets(ctx.device, (uint32_t)w.size(), w.data(), 0, nullptr);
    writeCloudReflDescriptors(ctx);
}

void SatelliteSim::initCloudReflLayout(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                           TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const std::pair<uint32_t, VkDescriptorType> spec[] = {
        {0, UBO}, {1, UBO}, {2, TEX}, {3, TEX}, {4, TEX}, {5, TEX}, {7, TEX}, {8, SSBO},
        {9, SSBO}, {10, IMG}, {11, IMG}, {12, SSBO}, {14, TEX}, {20, TEX}, {22, SSBO},
        {23, SSBO}, {24, TEX}, {25, TEX}, {26, SSBO}, {29, TEX}, {30, TEX}, {35, TEX}, {36, TEX}, {37, TEX}, {38, TEX}};   // (24: the droplets' Mie table, cv2_far_lit.glsl)
    std::vector<VkDescriptorSetLayoutBinding> b;
    b.reserve(std::size(spec));
    for (auto [idx, ty] : spec)
        b.push_back({idx, ty, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = (uint32_t)b.size();
    li.pBindings = b.data();
    vkCreateDescriptorSetLayout(dev, &li, nullptr, &cloudReflDescLayout);

    VkDescriptorPoolSize ps[4] = {{UBO, 2}, {TEX, 15}, {SSBO, 6}, {IMG, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 4;
    pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &cloudReflDescPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = cloudReflDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &cloudReflDescLayout;
    vkAllocateDescriptorSets(dev, &ai, &cloudReflDescSet);

    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudReflPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &cloudReflDescLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(dev, &pli, nullptr, &cloudReflPipeLayout);
}

void SatelliteSim::writeCloudReflDescriptors(VulkanContext &ctx)
{
    if (!cloudReflDescSet || !cv2ParamsBuf || !cv2WeatherView)
        return;
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                           TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    VkDescriptorBufferInfo cpInfo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
    VkDescriptorBufferInfo v2Info{cv2ParamsBuf, 0, sizeof(GpuCloudV2Params)};
    VkDescriptorImageInfo weather{cv2RepeatSampler, cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkImageView shV = cv2ShapeActiveView();
    VkImageView dtV = cv2DetailActiveView();
    VkDescriptorImageInfo shape{cv2RepeatSampler, shV,
                                shV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo detail{cv2RepeatSampler, dtV,
                                 dtV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo meso{cv2RepeatSampler, cv2MesoView ? cv2MesoView : cv2BvDummyView,
                               cv2MesoView ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo night{earthNightSampler ? earthNightSampler : noiseSampler,
                                earthNightView ? earthNightView : noiseTexView,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo terr{terrainFrameBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo beams{beamCloudLightBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo flashes{cv2FlashBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo sunLut{cv2ClampSampler, cv2SunLutView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo morph{cv2RepeatSampler, cv2MorphView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo dustInfo{kDustBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo cdc{cv2CdcBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo elev{earthElevSampler ? earthElevSampler : noiseSampler,
                               earthElevView ? earthElevView : noiseTexView,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo storms{stormBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo pMie{cv2ClampSampler, plumeMieView ? plumeMieView : (cv2MieView ? cv2MieView : noiseTexView),
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkImageView bvV = (cv2BvAllocated && cv2BvLightView) ? cv2BvLightView : cv2BvDummyView;
    VkDescriptorImageInfo bvLight{cv2ClampSampler, bvV, VK_IMAGE_LAYOUT_GENERAL};
    std::vector<VkWriteDescriptorSet> w;
    w.reserve(24);
    w.push_back(bufferWrite(cloudReflDescSet, 0, UBO, &cpInfo));
    w.push_back(bufferWrite(cloudReflDescSet, 1, UBO, &v2Info));
    w.push_back(imageWrite(cloudReflDescSet, 2, TEX, &weather));
    w.push_back(imageWrite(cloudReflDescSet, 3, TEX, &shape));
    w.push_back(imageWrite(cloudReflDescSet, 4, TEX, &detail));
    w.push_back(imageWrite(cloudReflDescSet, 5, TEX, &meso));
    w.push_back(imageWrite(cloudReflDescSet, 7, TEX, &night));
    w.push_back(bufferWrite(cloudReflDescSet, 8, SSBO, &terr));
    if (beamCloudLightBuf) w.push_back(bufferWrite(cloudReflDescSet, 9, SSBO, &beams));
    w.push_back(bufferWrite(cloudReflDescSet, 12, SSBO, &flashes));
    w.push_back(imageWrite(cloudReflDescSet, 14, TEX, &sunLut));
    w.push_back(imageWrite(cloudReflDescSet, 20, TEX, &morph));
    if (kDustBuf) w.push_back(bufferWrite(cloudReflDescSet, 22, SSBO, &dustInfo));
    w.push_back(bufferWrite(cloudReflDescSet, 23, SSBO, &cdc));
    VkDescriptorImageInfo dropMie{cv2ClampSampler, cv2MieView ? cv2MieView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    w.push_back(imageWrite(cloudReflDescSet, 24, TEX, &dropMie));
    w.push_back(imageWrite(cloudReflDescSet, 25, TEX, &elev));
    w.push_back(bufferWrite(cloudReflDescSet, 26, SSBO, &storms));
    VkDescriptorImageInfo volM = stormVolInfo(0), volV = stormVolInfo(1), cgM = stormVolInfo(2), cgV = stormVolInfo(3);
    w.push_back(imageWrite(cloudReflDescSet, 35, TEX, &volM));
    w.push_back(imageWrite(cloudReflDescSet, 36, TEX, &volV));
    w.push_back(imageWrite(cloudReflDescSet, 37, TEX, &cgM));
    w.push_back(imageWrite(cloudReflDescSet, 38, TEX, &cgV));
    w.push_back(imageWrite(cloudReflDescSet, 29, TEX, &pMie));
    w.push_back(imageWrite(cloudReflDescSet, 30, TEX, &bvLight));
    VkDescriptorImageInfo reflGInfo{}, reflCloudInfo{};
    if (meshRendererInit && meshRenderer.sceneReflGView() && meshRenderer.reflCloudView())
    {
        reflGInfo = {VK_NULL_HANDLE, meshRenderer.sceneReflGView(), VK_IMAGE_LAYOUT_GENERAL};
        reflCloudInfo = {VK_NULL_HANDLE, meshRenderer.reflCloudView(), VK_IMAGE_LAYOUT_GENERAL};
        w.push_back(imageWrite(cloudReflDescSet, 10, IMG, &reflGInfo));
        w.push_back(imageWrite(cloudReflDescSet, 11, IMG, &reflCloudInfo));
    }
    frameSafeUpdateDescriptorSets(ctx.device, (uint32_t)w.size(), w.data(), 0, nullptr);
}

// Phase 4: Hardware-filtered 3D RGBA16F aerial-perspective + limb LUT (160x154x96 = 18.05 MiB,
// replacing the 97 MiB SSBO). Created lazily the first frame it runs; bound to skyApSet (storage)
// and tcSet binding 4 (hardware trilinear sampler3D).
bool SatelliteSim::ensureSkyAp(VulkanContext &ctx)
{
    // A start in Potato leaves the pipeline to the clouds' resources, which Planetarium never makes: without it every pixel
    // of the sky marched its own air there (the S22: 1.7 s a frame after Potato -> Planetarium).
    if (!skyApPipeline && skyApPipeLayout)
        skyApPipeline = makeComputePipeline(ctx, "shaders/sky_ap.comp.spv", skyApPipeLayout);
    if (skyApSet)
        return true;
    if (!skyApSetLayout || !tcSupported || !tcSet)
        return false;
    VkDevice dev = ctx.device;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_3D;
    ici.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ici.extent = {kSkyApX, kSkyApH, kSkyApD};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ici, skyApImg, skyApMem);
    if (!skyApImg)
        return false;
    {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = skyApImg;
        vci.viewType = VK_IMAGE_VIEW_TYPE_3D;
        vci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev, &vci, nullptr, &skyApView) != VK_SUCCESS)
            return false;
    }
    {
        // U = REPEAT for seamless 360-degree orbital limb wrap (Main AP & non-wrap limb clamp U inside [0.5, W-0.5]/W).
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 0.0f;
        vkCreateSampler(dev, &si, nullptr, &skyApSampler);
    }
    {
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        ctx.imageBarrier(cmd, skyApImg, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue zero{};
        const VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, skyApImg, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
        ctx.imageBarrier(cmd, skyApImg, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
    }
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &skyApPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = skyApPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &skyApSetLayout;
    vkAllocateDescriptorSets(dev, &ai, &skyApSet);
    VkDescriptorImageInfo stor{VK_NULL_HANDLE, skyApView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo samp{skyApSampler, skyApView, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {imageWrite(skyApSet, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &stor),
                                 imageWrite(tcSet, 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &samp)};
    frameSafeUpdateDescriptorSets(dev, 2, w, 0, nullptr);
    if (meshRendererInit) // the meshes' lighting reads it too (the air in front of a mesh)
        meshRenderer.setSkyAp(skyApView, skyApSampler, VK_IMAGE_LAYOUT_GENERAL);
    Log::line("sky: 3D aerial-perspective + limb LUT created (" + std::to_string(kSkyApX) + "x" +
              std::to_string(kSkyApH) + "x" + std::to_string(kSkyApD) + " RGBA16F, " +
              std::to_string(kSkyApBytes >> 20) + " MB)");
    return true;
}

// ─── Potato's sky tables (potato_sky.comp, 2026-12-24) ───────────────────────
// 64 x 166 RGBA16F (84 KB): the full sky's colours for every direction, the air in front of every distance of ground, the
// light on land, sea and the flat cloud deck. sat_sky_minimal.frag reads it at binding 15 of the sky's set.
bool SatelliteSim::ensurePotatoSky(VulkanContext &ctx)
{
    if (potatoSkySet && potatoSkyPipeline)
        return true;
    if (!skyApSetLayout || !skyApPipeLayout)
        return false;
    VkDevice dev = ctx.device;
    if (!potatoSkySet)
    {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        ici.extent = {kPotatoSkyW, kPotatoSkyH, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ici, potatoSkyImg, potatoSkyMem);
        if (!potatoSkyImg)
            return false;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = potatoSkyImg;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev, &vci, nullptr, &potatoSkyView) != VK_SUCCESS)
            return false;
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;   // the azimuth
        si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &si, nullptr, &potatoSkySampler);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        ctx.imageBarrier(cmd, potatoSkyImg, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 1;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        vkCreateDescriptorPool(dev, &pi, nullptr, &potatoSkyPool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = potatoSkyPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &skyApSetLayout;
        vkAllocateDescriptorSets(dev, &ai, &potatoSkySet);
        VkDescriptorImageInfo stor{VK_NULL_HANDLE, potatoSkyView, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w = imageWrite(potatoSkySet, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &stor);
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    }
    if (!potatoSkyPipeline)
        potatoSkyPipeline = makeComputePipeline(ctx, "shaders/potato_sky.comp.spv", skyApPipeLayout);
    return potatoSkyPipeline != VK_NULL_HANDLE;
}

// Binding 15 of the sky's set: the table while Potato's own sky is drawn, the city detail map for every other sky.
void SatelliteSim::updatePotatoDescriptor(VulkanContext &ctx, bool potato)
{
    if (potato && !ensurePotatoSky(ctx))
        return;
    // Binding 8: the clouds' cells, for the deck of Potato's own shader (a phone's Planetarium has the table but no deck).
    // An app that started on a light tier has no cloud volume yet: this one is made here, the other two are not needed.
    // No other sky shader reads the binding but a debug view, so it stays.
    if (!potatoMesoBound && skyDescSet && (debugDisableMask & 262144u) != 0u && renderScaleNow >= 0.999f)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const bool made = !cv2MesoView;
        bakeCv2NoiseMode(ctx, 2);
        if (made)
            Log::line("Potato: the clouds' cells made in " + std::to_string((int)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()) + " ms");
        const VkDescriptorImageInfo mi{cv2RepeatSampler, cv2MesoView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet mw = imageWrite(skyDescSet, 8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &mi);
        frameSafeUpdateDescriptorSets(ctx.device, 1, &mw, 0, nullptr);
        potatoMesoBound = true;
    }
    if (potato == potatoSkyBound || !skyDescSet)
        return;
    potatoSkyBound = potato;
    VkDescriptorImageInfo ii{potato ? potatoSkySampler : cityNightDetailSampler, potato ? potatoSkyView : cityNightDetailView,
                             potato ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet w = imageWrite(skyDescSet, 15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii);
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
}

bool SatelliteSim::cv2SunLutStale() const
{
    return cv2SunLutPipeline &&
        (cv2SunLutKey[0] != cv2CloudSunRayleigh || cv2SunLutKey[1] != atmosRayleighGain || cv2SunLutKey[2] != airMieGain()
         || cv2SunLutKey[3] != cv2SkyGroundAlbedo || cv2SunLutKey[4] != photoSceneLutGain() || cv2SunLutKey[5] != sunsetColour);
}
// The Sun / sky colour table's bake (the march's set 0 and push constants are bound).
void SatelliteSim::recordSunLut(VkCommandBuffer cmd)
{
    // Five passes (the dispatch's z count is the pass, cloud_v2_sunlut.comp): the multiple-scattering function, then
    // the Sun, the zenith and the upper hemisphere (which read it), then the lower hemisphere (which reads the upper), then
    // the sky by direction (reads both) and its blur by a cloud's phase (reads that).
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2SunLutPipeline);
    vkCmdDispatch(cmd, 32, 32, 1);   // pass 1: a workgroup a Psi texel (its 32 threads the azimuths, 2026-12-12)
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vkCmdDispatch(cmd, (kCv2SunLutW + 7) / 8, (kCv2SunLutH + 3) / 4, 2);
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    for (uint32_t pass = 3; pass <= 5; ++pass)
    {
        vkCmdDispatch(cmd, (kCv2SunLutW + 7) / 8, (kCv2SunLutH + 3) / 4, pass);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    cv2SunLutKey[3] = cv2SkyGroundAlbedo;
    cv2SunLutKey[0] = cv2CloudSunRayleigh;
    cv2SunLutKey[1] = atmosRayleighGain;
    cv2SunLutKey[5] = sunsetColour;
    cv2SunLutKey[2] = airMieGain();
    cv2SunLutKey[4] = photoSceneLutGain();   // photo mode's pre-gain on the Sun's light (cloud.cityGlowTint.w)
}

// Bakes the table when what it shows changed by a visible amount: a still view costs nothing here. The sky's rows and the
// ground's are two halves, each with its own key; a phone bakes one of them a frame at most, but for a jump.
void SatelliteSim::recordPotatoSky(VkCommandBuffer cmd, VulkanContext &ctx, CloudMarchPC cpc)
{
    if (!cloudParamsMapped || !cv2ParamsMapped || !cv2MarchDescSet)
        return;
    fillCloudsV2Params(ctx, cpc);   // (the tonemap, the haze; the full sky shader draws Potato below 100% and reads it too)
    // The multiple scattering's table: a function of the scattering gains alone.
    if (cv2SunLutStale())
    {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &cv2MarchDescSet, 0, nullptr);
        vkCmdPushConstants(cmd, cv2MarchPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
        recordSunLut(cmd);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        potatoSkyKey[0].clear();
        potatoSkyKey[1].clear();
    }
    recordPotatoTable(cmd, cpc);
}

void SatelliteSim::recordPotatoTable(VkCommandBuffer cmd, CloudMarchPC cpc)
{
    if (!potatoSkyBound || !cloudParamsMapped || !cv2ParamsMapped || !cv2MarchDescSet)
        return;
    const GpuCloudParams &c = *static_cast<const GpuCloudParams *>(cloudParamsMapped);
    const GpuCloudV2Params &v = *static_cast<const GpuCloudV2Params *>(cv2ParamsMapped);
    const glm::vec3 sun = glm::normalize(glm::vec3(cpc.sunDirENU));
    const glm::vec4 key = c.nightKeyENU.w > 0.0f ? c.nightKeyENU : cpc.moonDirENU;
    const bool night = sun.z < 0.1f;
    const glm::vec3 place = glm::normalize(glm::vec3(cpc.obsECEFDir));
    // Each value over the step of it that shows (~0.2% of light): the bake runs when one moved by more than 1.
    std::vector<float> k;
    const auto add = [&](float x, float step) { k.push_back(x / step); };
    const auto add4 = [&](const glm::vec4 &q, float step) { for (int i = 0; i < 4; ++i) add(q[i], step); };
    // (the Sun: 0.01 deg near the horizon, where twilight falls 2x a degree; 0.03 deg by day)
    const float sunStep = std::abs(sun.z) < 0.35f ? 1.7e-4f : 5e-4f;
    // (a phone: the automatic exposure is never quite still, and at 0.2% every frame of it paid for a bake, 4 ms on a Galaxy S22)
    const float expoStep = phone::active() ? 0.008f : 0.002f;
    for (int i = 0; i < 3; ++i) add(sun[i], sunStep);
    add(std::log(cpc.obsEffH + 20.0f), 0.004f);
    for (int i = 0; i < 3; ++i) add(place[i], night ? 3e-4f : 3e-3f);      // the cities' glow, the haze: 2 km, 20 km
    if (sun.z < 0.05f)
    {
        for (int i = 0; i < 3; ++i) { add(key[i], 1e-3f); add(cpc.moonDirENU[i], 1e-3f); }
        add(key.w, 0.005f); add(cpc.moonDirENU.w, 0.005f);
        add(skyglowZEased * skyglowGain, 0.02f);
        add4(c.nightSkyTint, 0.01f); add4(c.cityGlowTint, 0.01f); add4(c.moonTint, 0.01f); add4(c.zenithSkyTint, 0.01f);
        add(c.mwLook.x, 0.01f); add(c.mwLook2.y, 0.01f); add(c.mwStar2.y, 0.02f);
        add(c.skyGlareVisibility, 0.01f);
    }
    add4(c.airLook, 0.002f);
    add(c.atmosRayleighGain, 0.002f); add(c.atmosMieGain, 0.002f); add(std::log(std::max(c.exposureScale, 1e-6f)), expoStep);
    add(c.whiteBalance, 0.005f); add4(c.wbRef, 0.002f); add4(c.moonMisc, 0.002f); add(c.taaJitter.z, 0.005f);
    add(c.airglowGain * c.airglowGreenGain, 1e-4f); add(c.airglowGain * c.airglowSodiumGain, 2e-4f); add(c.airglowGain * c.airglowRedGain, 1e-5f); add(c.airglowCoverageGain, 0.01f);
    add(c.atmosTermStrength, 0.005f); add(c.atmosTermWidth, 0.002f); add(c.terrainErosion.z, 0.0005f); add(c.terrainErosion.w, 0.005f);
    add(c.moonGain, 0.0005f); add(c.terrainMaterialStrength, 0.01f); add(c.oceanState.z, 0.01f); add(c.extinctionCoeff, 0.01f);
    add4(v.tone, 0.002f); add(v.mid3.w, 0.01f); add4(v.amb, 0.005f); add(v.look2.y, 0.005f); add(v.shade.x, 0.01f); add(v.grain.w, 0.01f); add(v.optics.w, 0.01f); add(v.micro.w, 0.01f);

    float moved[2] = {1e9f, 1e9f};
    for (int h = 0; h < 2; ++h)
        if (potatoSkyKey[h].size() == k.size())
        {
            moved[h] = 0.0f;
            for (size_t i = 0; i < k.size(); ++i)
                if (const float d = std::abs(k[i] - potatoSkyKey[h][i]); d > moved[h])
                    moved[h] = d, potatoSkyCause = (uint32_t)i;
        }
    bool bake[2] = {moved[0] > 1.0f, moved[1] > 1.0f};
    if (phone::active() && bake[0] && bake[1] && std::max(moved[0], moved[1]) < 40.0f)
        bake[moved[0] >= moved[1] ? 1 : 0] = false;   // (the staler half first)
    if (!bake[0] && !bake[1])
        return;
    cpc.skyView = glm::mat4(0.0f);
    cpc.skyView[0].x = skyglowZEased * skyglowGain;
    cpc.skyView[1].x = bake[0] ? 0.0f : (float)kPotatoSkyRowA;
    cpc.skyView[1].y = bake[1] ? (float)kPotatoSkyH : (float)kPotatoSkyRowA;
    const uint32_t rows = (uint32_t)(cpc.skyView[1].y - cpc.skyView[1].x);
    for (int h = 0; h < 2; ++h)
        if (bake[h]) potatoSkyKey[h] = k;
    ++potatoSkyBakes;
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, potatoSkyPipeline);
    const VkDescriptorSet sets[2] = {cv2MarchDescSet, potatoSkySet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skyApPipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, skyApPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    vkCmdDispatch(cmd, (kPotatoSkyW + 7) / 8, (rows + 7) / 8, 1);
    phoneSkyCut(cmd);
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

// ─── Per frame ────────────────────────────────────────────────────────────────────────────────────
// Filled every frame, v2 on or off: beam_self_march.comp reads cv2.shell while cloudsV2 is set,
// and the harness can switch v2 on between any two frames.
void SatelliteSim::fillCloudsV2Params(VulkanContext &ctx, const CloudMarchPC &cpc)
{
    if (!cv2ParamsMapped)
        return;
    GpuCloudV2Params p{};

    const double R = 6371000.0;
    const glm::dvec3 up = glm::normalize(glm::dvec3(cpc.obsECEFDir));
    // The GPU's own ground under the observer (terrainFrameBuf, one frame old) when it has one —
    // the eye every v2 pass builds its rays from is terrainFrame.x + 2.
    double groundGpu = terrainFrameMapped ? (double)terrainFrameMapped[0] : 0.0;
    // 2026-10-22 (r1022 orbit, "eye_height_now"): terrainFrame.x is max(ground, height offset) of LAST frame, while every
    // v2 pass builds its rays from THIS frame's (scene_depth.comp writes it before them). Climbing with Q from orbit
    // (4-15 km a frame) the CPU's eye, and everything integrated from it (the resolve's obsDelta, the Sun volume's lattice
    // and window centre), lagged the GPU's by one frame's climb. Last frame's GROUND (.y, no offset: it moves only with
    // the ground under the observer) with this frame's offset is the GPU's value up to the ground's own change.
    if (cv2EyeHeightNow > 0.5f && terrainFrameMapped)   // (over the sea the ground reads 0: the offset alone)
        groundGpu = std::max((double)terrainFrameMapped[1], std::max(0.0, (double)obsHeightOffset));
    const double eyeH = (groundGpu > 0.0 ? groundGpu : (double)cpc.obsEffH) + 2.0;
    const glm::dvec3 eye = up * (R + eyeH);
    const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const float tanHalf = std::tan(cpc.fovYRad * 0.5f);

    // Settings that change what a pixel shows invalidate the history.
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](float v)
    {
        uint32_t b;
        std::memcpy(&b, &v, 4);
        h = (h ^ b) * 1099511628211ull;
    };
    for (float v : {cv2Coverage, cv2CoverClear, cv2CoverFull, cv2Density, cv2Detail, cv2Wobble, cv2Lean,
                    cv2InteriorErosion, cv2ColumnEdge, cv2AmbientGain, cv2SunGain, cv2MoonGain, cv2BounceGain,
                    cv2Powder, cv2MsExtinction, cv2MsStrength, cv2PhaseG, cv2LightLenM, cv2LightSteps,
                    cv2StepBaseM, cv2StepGrowth, cv2StepMaxM, cv2MaxIters, cv2MaxDistKm, cv2ShapePeriodM,
                    cv2DetailPeriodM, cv2CellPeriodM, cv2ClusterPeriodM, (float)cv2DebugView, cv2EdgeSharpness,
                    cv2WeatherWarpKm, cv2MidAmount, cv2StormScale, cv2StormDetail,
                    cv2Anvil, cv2BaseRoughness, cv2HighAmount, cv2HighDensity, cv2CirrusStretch,
                    cv2RainAmount, cv2OpticsGain, cv2IceOpticsTable, cv2IceOpticsColumns, cv2IceOpticsParry, cv2CirrusPeriodM, cv2MidPeriodM, cv2MidDensity,
                    cv2CloudSunRayleigh, cv2TwilightSky, cv2FlowWarp, cv2FlowPeriodKm, cv2LayerSpread,
                    cv2TopHeavy, cv2TowerTop, cv2CirrusFieldKm, cv2CirrusFlow, cv2BaseFlatness, cv2CuLobesBottom, cv2CuLobesTop,
                    cv2CbColumns, cv2CbSpacingKm, cv2CbRadiusKm, cv2CbCumulusTopKm, cv2CbWaist, cv2CbFlare,
                    cv2CbHeadDriftKm, cv2CbLobes, cv2CbHeadLobes, cv2AnvilPuff, cv2AnvilLiftM, cv2CbSparsity, cv2CbOvershootKm, cv2AnvilThickKm, cv2AnvilHangKm, cv2CbCumulusReachKm, cv2LightLodFootprintM, cv2LightningRate, cv2CbFill, cv2CbCumulusVar, cv2FogAmount, cv2FogDepthM, cv2FogDensity, cv2DustAmount,
                    cv2DustHeightM, cv2DustDensity, (float)(debugDisableMask & 2048u),
                    cv2LightFootprint, cv2SmallCumulus, cv2ErosionVar, cv2LobeVar, cv2CirrusDirWarp, cv2AsDensity, cv2MidThick, cv2MidShadow,
                    cv2MidFieldKm, cv2MidCover, cv2MsOctaves, cv2LobeOcclusion, cv2MsModel, cv2MsDiffG, cv2MsDiffGain, cv2MsBackM, cv2SkyLightModel, cv2SkyLightGain, cv2SkyGroundAlbedo,
                    cv2CuHeightVar, cv2CuBreakup, cv2CuHeadroom, cv2CuFineLobes, cv2CbFineLobes, cv2CuWisps,
                    cv2CuTurrets, cv2CuTurretStretch, cv2CuTurretLean, cv2CuTurretSkew,
                    cv2CuBody, cv2CuEdge, cv2CuShowerCells, cv2CuShowerCores, cv2CuBubbles, cv2CuBubbleGain, cv2CuBubbleFine, cv2CuBubbleSize, cv2CuBubbleBase, cv2CuEnvTowers, cv2CuCore, cv2CuBubbleWarp, cv2CuHeadWidth, cv2CuHeaps, cv2CuHeapDepth, cv2HurrSheetSwirl, cv2HurrEyewall, cv2StormMass, stormMoat, stormMoatWidthKm, stormMoatFeather, stormMoatFrequency, stormTowerHeight, stormFullness, stormOverhang, stormPuffiness, cv2ZeroCoverFade,
                    cv2HurrRotation, cv2HurrFlowTurns, cv2HurrFlowBlend,
                    cv2HurrFill, cv2HurrSmooth, cv2HurrEyeCloud, cv2CuShreds, cv2CuCluster, cv2AsVeil, cv2NatBases,
                    cv2CirrusFibres, cv2CirrusHooks,
                    cv2AnvilFibres, cv2AnvilFibreAlongKm, cv2AnvilFibreAcrossM, cv2StormBubbles, cv2AnvilErosion,
                    cv2AnvilLidLobes, cv2AnvilUnderLobes,
                    cv2BaseLcl, cv2BaseCellM, cv2BaseRegional, cv2MidWisps, cv2OroAmount, cv2OroWindMps,
                    cv2OroWindDirDeg, cv2OroMoist})
        mix(v);
    for (const GpuCloudV2Type &t : cv2Types)
        for (int k = 0; k < 4; ++k)
        {
            mix(t.alt[k]);
            mix(t.shape[k]);
            mix(t.look[k]);
        }

    const uint64_t hField = h;      // what the clouds ARE; the rate below only changes how the screen is marched
    mix(cv2FullRateAboveKm);
    mix(cv2CdcSkip);

    // A step of the eye past 20 km drops the history (a jump). From altitude a step is a jump only past a share of the
    // eye's height ("history_jump_frac", EXPERIMENT 2026-11-10, 0 = 20 km at any height): boosted flight at 850 km
    // moves 20-60 km a frame, a fraction of the view, and lost its history every frame.
    const double jumpM = std::max(20000.0, (double)cv2HistoryJumpFrac * eyeH);
    const bool nearPrev = glm::length(eye - cv2PrevEye) < jumpM && std::abs(simT - cv2PrevSimT) < 600.0;
    // A JUMP OF THE CLOCK (2026-11-10, issue_20261107_163510; "history_time_jump_s" 30): the part of this frame's sim-time
    // step that the time warp did not run (a time set, a scrub, a report's or bookmark's time; not a hitch under warp,
    // which the clock ran). The clouds evolve between the two times, which no reprojection follows; the frame of the step
    // took the moving weight, and the still frames after it the still weight (a ~50-frame memory) with the still view's
    // wide 7 x 7 box: the clouds of before the jump stayed in the history, clamped block by block, as a field of square
    // tiles over the anvil still there 2 s later (a 519-s step, under the 600-s rule). The SCREEN history only: the Sun
    // grids and the clipmap re-bake with the field as they did.
    const double clockJumpS = std::abs((simT - cv2PrevSimT) - cv2SimAdvanceAcc);
    cv2SimAdvanceAcc = 0.0;
    const bool clockJump = cv2HistoryTimeJumpS > 0.0f && clockJumpS > (double)cv2HistoryTimeJumpS;
    bool valid = cv2HistoryValid && h == cv2SettingsHash && nearPrev && !clockJump;
    // The Sun shadow grids (below) survive what only drops the SCREEN history: the HQ photo recreates the screen
    // images and switches the march to full rate, and with the grids reset by that the photo's first ~40 frames
    // had no far cloud shadows and no god rays (user report, 2026-10-10).
    const bool lightValid = (cv2HistoryValid || cv2ScreenResetOnly) && hField == cv2FieldHash && nearPrev;
    cv2ScreenResetOnly = false;

    // The map's longitude drift: the same angle v1's flat layer (layer 0, driftMult 1) and the
    // ambience's cloud driver read, so the volumetric clouds sit where the map puts them. EVERY part
    // of the field is read in the drifted frame (the weather cube and the noise volumes alike), so
    // the clouds move with the map as one body, and the resolve can reproject that motion exactly:
    // a point p now shows what Rz(drift - prevDrift) p showed last frame. Until 2026-09-28 only the
    // camera was reprojected; under time warp the one-in-four refreshed pixel of each 2x2 block
    // disagreed with its three stale neighbours and far clouds broke into 2x2 squares.
    const double drift = cloudDriftPhase();
    const double cD = std::cos(drift), sD = std::sin(drift);
    auto rotD = [&](const glm::dvec3 &v, double c, double s)
    { return glm::dvec3(v.x * c - v.y * s, v.x * s + v.y * c, v.z); };
    const double dDrift = drift - cv2PrevDrift;
    const double cDD = std::cos(dDrift), sDD = std::sin(dDrift);
    const glm::dvec3 windDir = glm::normalize(glm::dvec3(0.83, 0.52, 0.19));
    const double dSimT = simT - cv2PrevSimT;

    p.prevSkyView = cv2PrevSkyView;
    p.prevObs = glm::vec4(cv2PrevObsDir, cv2PrevTanHalf);
    // The eye's displacement relative to the moving clouds. A cloud point p now showed its content
    // at Rz(dDrift) p + Rz(-prevDrift) w dt last frame (the noise is read at Rz(drift) p + w t), so
    // the resolve turns the eye-relative point by dDrift and adds this: Rz(dDrift) eye - prevEye
    // plus the wind's shift, taken at 0.9 of the shape wind (the cells, which place the clouds, move
    // at 0.85 of it, the lobes at 1.0).
    // Its HORIZONTAL part only (2026-11-08, issue_20261108_171948; clouds_v2.reproj_wind_vertical, SatelliteSim.h): windDir
    // is fixed in ECEF, so by place up to ~45% of the slide is vertical, but the layers' height profile stands still -- a
    // deck's top and its billows stay at their height while the noise boils down or up through them. Reprojected along the
    // full 3D slide, a deck seen at a grazing angle had its history walked up or down the screen (at 29.6 S 145.7 E, 2.3 km
    // up, 1 min/s: ~0.4 half-res px a frame 5 km out) and the billows blurred into a flat sheet; the vertical part also
    // counted as the eye's parallax (eyePx below obsDelta) and clamped the history to the sparse grid's grain.
    glm::dvec3 windShift = rotD(windDir * ((double)cv2WindMps * 0.9 * dSimT),
                                std::cos(-cv2PrevDrift), std::sin(-cv2PrevDrift));
    windShift -= up * (glm::dot(windShift, up) * (1.0 - (double)std::clamp(cv2ReprojWindVertical, 0.0f, 1.0f)));
    p.obsDelta = glm::vec4(glm::vec3(rotD(eye, cDD, sDD) - cv2PrevEye + windShift), cv2PrevAspect);
    std::copy(std::begin(bvSweep), std::end(bvSweep), std::begin(p.sweep));
    // What is left unreprojected: the volumes' relative slide (detail 1.6, cluster 0.6 of the wind).
    p.motion = glm::vec4((float)std::abs((double)cv2WindMps * 0.7 * dSimT), std::clamp(cv2HistoryWeightMoving, 0.05f, 0.5f),
                         std::clamp(cv2CbHeadLobes, 0.0f, 1.5f),
                         // w: the noise LOD's pixel = the 100%-scale one (computeHalfExtent follows the render
                         // scale): at 50% the coarser pixel filtered the cumulus texture away.
                         // S9: full-res clouds keep the HALF-res pixel's LOD (w = 2): at the full-res pixel the sub-pixel
                         // noise flickered in motion from orbit (edge-flicker share 0.23% vs 0.065%) for +2 ms at 58 km;
                         // the cloud edges stay full-res sharp either way (harness_runs/s0/lod_crops.png).
                         (float)cv2HalfH / (float)std::max(1u, (ctx.swapExtent.height + 1) / 2));

    // Noise anchors: the observer's SEA-LEVEL point (what the shaders measure from), turned into
    // the drifted frame, plus a small wind, in periods, reduced in double. Each volume moves at its
    // own rate, so the shape moves through the cells and the detail through the shape: the clouds
    // evolve on top of the drift instead of sliding as one.
    const glm::dvec3 sea = rotD(up * R, cD, sD);
    auto anchor = [&](double periodM, double windMul)
    {
        const glm::dvec3 a = (sea + windDir * ((double)cv2WindMps * windMul * simT)) / periodM;
        return glm::vec4((float)fracPos(a.x), (float)fracPos(a.y), (float)fracPos(a.z), (float)(1.0 / periodM));
    };
    p.anchorShape = anchor(cv2ShapePeriodM, 1.0);
    p.anchorDetail = anchor(cv2DetailPeriodM, 1.6);
    p.anchorCluster = anchor(cv2ClusterPeriodM, 0.6);
    p.anchorMorph = anchor((double)std::clamp(cv2MorphPeriodKm, 40.0f, 2000.0f) * 1000.0, 0.6);   // review 17
    p.morph = glm::vec4(std::clamp(cv2MorphOrbit, 0.0f, 1.0f), std::clamp(cv2ImageryShare, 0.0f, 1.0f),
                        std::clamp(cv2FoveaRadius, 0.0f, 2.0f),   // review 22 (was "Morphology from (m/px)")
                        std::exp2(-std::clamp(cv2MorphBreakup, 0.0f, 3.0f)));
    p.farLight = glm::vec4(cv2FarKeyGain, cv2FarSkyGain, std::clamp(cv2CuLobesBottom, 0.0f, 1.0f),
                           std::clamp(cv2CuLobesTop, 0.0f, 1.0f));   // zw: review 22's cumulus lobes
    p.farTune = glm::vec4(std::clamp(cv2FarSlant, 0.0f, 4.0f), std::clamp(cv2FarCoverBias, -0.5f, 0.5f),
                          std::clamp(cv2FarDensity, 0.0f, 8.0f), std::clamp(cv2FarSoftness, 0.1f, 8.0f));
    {
        // The mid layer reads the morphology at 1.7x its frequency (clouds_v2.glsl). Scaling the shader's
        // frac(anchor) by 1.7 jumped the pattern by 0.7 of a period whenever the observer crossed a period
        // plane (an instant change of the Ac/As texture on moving ~1 km): reduce the scaled anchor here.
        const double mp = (double)std::clamp(cv2MorphPeriodKm, 40.0f, 2000.0f) * 1000.0 / 1.7;
        const glm::dvec3 a = (sea + windDir * ((double)cv2WindMps * 0.6 * simT)) / mp;
        p.farTune2 = glm::vec4(std::clamp(cv2FarLowSun, 0.0f, 4.0f),
                               (float)fracPos(a.x), (float)fracPos(a.y), (float)fracPos(a.z));
    }
    p.anchorCell = anchor(cv2CellPeriodM, 0.85);
    const double stormScale = std::clamp((double)cv2StormScale, 0.25, 16.0);
    p.anchorStorm = anchor(cv2ShapePeriodM * stormScale, 1.0);
    p.anchorStormDetail = anchor(cv2DetailPeriodM * stormScale, 1.6);
    // The low shape volume's frame (2026-10-04): the volume tiles, and where the local horizontal plane holds a short
    // lattice direction of the tile the clouds repeat in rows (clouds_v2.glsl). Four fixed rotations (the identity and
    // three chosen offline so that one of them is always clear): the identity where it is clear enough at the
    // observer's (drifted) up (so most places look as before), else the clearest. A pure function of position and
    // time; a switch reshapes the lobes (the history eases it), never where the clouds are.
    {
        static const double kFrames[4][3][3] = {
            {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
            {{0.45358556, -0.17302729, 0.87425494}, {0.71791067, 0.65220034, -0.24339062}, {-0.52807615, 0.73803541, 0.42004679}},
            {{0.24436528, -0.52796272, 0.81335169}, {-0.93912632, -0.33776453, 0.06290365}, {0.24151057, -0.77921145, -0.57836161}},
            {{-0.68377617, -0.54298685, -0.48745814}, {0.66749276, -0.73533171, -0.11722071}, {-0.29479412, -0.40552751, 0.86524209}}};
        auto mulF = [&](int f, const glm::dvec3 &v)
        {
            const auto &R = kFrames[f];
            return glm::dvec3(R[0][0] * v.x + R[0][1] * v.y + R[0][2] * v.z, R[1][0] * v.x + R[1][1] * v.y + R[1][2] * v.z,
                              R[2][0] * v.x + R[2][1] * v.y + R[2][2] * v.z);
        };
        // How far the tile's short lattice directions are from the horizontal plane: min |u . v| over the axes, face
        // and body diagonals, the longer (longer-period, less visible) ones counted a little less.
        auto clearance = [](const glm::dvec3 &u)
        {
            double m = 1.0;
            for (int x = -1; x <= 1; ++x)
                for (int y = -1; y <= 1; ++y)
                    for (int z = 0; z <= 1; ++z)
                    {
                        if (z == 0 && (y < 0 || (y == 0 && x <= 0))) continue;   // one of each +-v pair
                        const glm::dvec3 v(x, y, z);
                        const double n = glm::length(v);
                        m = std::min(m, std::abs(glm::dot(u, v)) / n * (n > 1.5 ? 1.6 : n > 1.2 ? 1.3 : 1.0));
                    }
            return m;
        };
        const glm::dvec3 u = glm::normalize(sea);
        double m[4];
        for (int f = 0; f < 4; ++f) m[f] = clearance(mulF(f, u));
        int f1 = 0;
        if (m[0] < 0.05)
            for (int f = 1; f < 4; ++f) if (m[f] > m[f1]) f1 = f;
        // Hysteresis (2026-11-06): a frame in use is kept while it is still clear enough (the identity down to 0.035; another
        // while it holds 0.05 and the identity has not passed 0.065), so a flight along the line where the choice changes
        // does not switch back and forth. Not across a jump: a teleport takes the place's own choice.
        if (nearPrev && f1 != cv2ShapeFrame &&
            (cv2ShapeFrame == 0 ? m[0] >= 0.035 : (m[cv2ShapeFrame] >= 0.05 && m[0] < 0.065)))
            f1 = cv2ShapeFrame;
        for (int c = 0; c < 3; ++c)
            p.shapeRotA[c] = glm::vec4((float)kFrames[f1][0][c], (float)kFrames[f1][1][c], (float)kFrames[f1][2][c], 0.0f);
        auto anchorF = [&](int f, double periodM, double windMul)
        {
            const glm::dvec3 a = mulF(f, sea + windDir * ((double)cv2WindMps * windMul * simT)) / periodM;
            return glm::vec4((float)fracPos(a.x), (float)fracPos(a.y), (float)fracPos(a.z), (float)(1.0 / periodM));
        };
        // The storm lobes FLOW up (storms through the cumulus field, 2026-11-04): the storm-scale volume (towers, heads,
        // anvil plates, deep convection; read at 2x this anchor) rises at 1.5 x the wind, as cv2ColumnSigma's lobes rose up
        // its columns. Along L, the short lattice vector of the tile nearest the observer's up in this frame, by
        // fract(phase) of it: the volume tiles, so the wrap is seamless, and no shader work (a flow-map cross-fade there,
        // two reads, put the march over the 128-register cliff). A pure function of position and time; L changes (the
        // lobes jump once) only when the observer's up turns past another lattice vector, hundreds of km away.
        auto stormAnchorF = [&](int f)
        {
            glm::vec4 aS = anchorF(f, cv2ShapePeriodM * stormScale, 1.0);
            const glm::dvec3 upR = mulF(f, glm::normalize(sea));
            glm::dvec3 L(0.0, 0.0, 1.0);
            double bestC = -2.0;
            for (int x = -2; x <= 2; ++x)
                for (int y = -2; y <= 2; ++y)
                    for (int z = -2; z <= 2; ++z)
                    {
                        const glm::dvec3 v(x, y, z);
                        if (x == 0 && y == 0 && z == 0) continue;
                        const double c = glm::dot(v, upR) / glm::length(v);
                        if (c > bestC + 1e-9) { bestC = c; L = v; }
                    }
            const double periodS = cv2ShapePeriodM * stormScale;
            const double ph = fracPos(1.5 * (double)cv2WindMps * simT / (glm::length(L) * periodS));
            const glm::dvec3 a = glm::dvec3(aS.x, aS.y, aS.z) - L * ph;
            return glm::vec4((float)fracPos(a.x), (float)fracPos(a.y), (float)fracPos(a.z), aS.w);
        };
        p.anchorShapeA = anchorF(f1, cv2ShapePeriodM, 1.0);
        p.cellA = anchorF(f1, cv2CellPeriodM, 0.85);   // (the cell volume in the same frame: clouds_v2.glsl cv2CellUV)
        p.anchorStormA = stormAnchorF(f1);
        // A change of frame CROSS-FADES (2026-11-06, issue_20261105_202810 shot 3 "Sudden shape change"): the frame is
        // chosen at the observer, so flying across a place where the choice changes reshaped every lobe in view at once
        // (31.47 N 118.63 E at 5.9 km: frame 1 -> 0 within 200 m of travel). For kCv2ShapeFadeFrames frames a falling
        // share of the field's reads (a hash of the sample's position and the frame, cv2Field) still take the old frame
        // and its anchors (shapeB), and the history blends the two shapes. Not across a jump (a teleport, a report
        // load: the new place shows at once), and the clipmap is off meanwhile (its cells hold one frame's field).
        if (f1 != cv2ShapeFrame)
        {
            cv2ShapeFadeFrom = cv2ShapeFrame;
            cv2ShapeFadeLeft = nearPrev ? kCv2ShapeFadeFrames : 0;
        }
        else if (cv2ShapeFadeLeft > 0)
            --cv2ShapeFadeLeft;
        if (cv2ShapeFadeLeft > 0)
        {
            const glm::vec4 bS = anchorF(cv2ShapeFadeFrom, cv2ShapePeriodM, 1.0), bT = stormAnchorF(cv2ShapeFadeFrom);
            const float share = (float)cv2ShapeFadeLeft / (float)kCv2ShapeFadeFrames;
            const int fB = cv2ShapeFadeFrom;
            for (int c = 0; c < 3; ++c)
                p.shapeB[c] = glm::vec4((float)kFrames[fB][0][c], (float)kFrames[fB][1][c], (float)kFrames[fB][2][c], 0.0f);
            p.shapeB[0].w = share * share * (3.0f - 2.0f * share);
            p.shapeB[3] = bS;
            p.shapeB[4] = bT;
            p.cellB = anchorF(cv2ShapeFadeFrom, cv2CellPeriodM, 0.85);
        }
        else
        {
            for (auto &v : p.shapeB) v = glm::vec4(0.0f);
            p.cellB = glm::vec4(0.0f);
        }
        cv2ShapeFrame = f1;
    }
    p.storm = glm::vec4((float)stormScale, cv2StormDetail, cv2Anvil, cv2BaseRoughness);
    // The high layer's streak coordinates: along the wind = the drifted longitude x R, with a period
    // that divides the equator an integer number of times (no seam at the antimeridian), stretched;
    // across it = latitude x R at the shape period. The jet moves the fibres east over the map.
    {
        const double twoPiR = glm::two_pi<double>() * R;
        // Its own period (cv2CirrusPeriodM): it used to be the cumulus shape period, so enlarging the
        // cumulus lobes turned the fibres into blobs.
        const double cirrusP = std::clamp((double)cv2CirrusPeriodM, 500.0, 60000.0);
        const double along = cirrusP * std::clamp((double)cv2CirrusStretch, 1.0, 40.0);
        // A multiple of 4: the bundle read (clouds_v2.glsl) is 4x coarser and must not seam either.
        const double n = std::max(4.0, std::round(twoPiR / along / 4.0) * 4.0);
        const double pu = twoPiR / n;
        p.high = glm::vec4(cv2HighAmount, (float)(1.0 / pu), (float)fracPos(-(double)cv2CirrusWindMps * simT / pu),
                           (float)(1.0 / cirrusP));
        p.high2 = glm::vec4(cv2HighDensity,
                            (float)(1.0 / (std::clamp((double)cv2CirrusFieldKm, 50.0, 8000.0) * 1000.0)),
                            std::clamp(cv2CirrusFlow, 0.0f, 4.0f), std::clamp(cv2BaseFlatness, 0.0f, 1.0f));
    }
    // The cirrus fibres' flow map (2026-11-08, weather salvage; clouds_v2.glsl cv2HighSigma, wind_field.glsl). The wind's
    // clock wraps at its 30-day period (every frequency in it is a whole multiple: exact in float); the declination from
    // the day of the year is close enough for the zonal belts' seasonal shift.
    {
        constexpr double kWfPeriodS = 2592000.0;
        const double doy = std::fmod(simT / 86400.0 + 365.25 * 64.0, 365.2422);
        const double decl = -0.40910518 * std::cos(glm::two_pi<double>() * (doy + 10.0) / 365.2422);
        p.wind0 = glm::vec4((float)(fracPos(simT / kWfPeriodS) * kWfPeriodS), (float)decl, 1.0f, 1.0f);
        const double P = cv2CirrusFlowWindowH > 0.0f ? std::clamp((double)cv2CirrusFlowWindowH, 0.25, 12.0) * 3600.0 : 0.0;
        // w: the fibres' slide over the Earth before the flow map (cv2Drift turns the map WEST at +cloudDriftRate).
        p.wind1 = glm::vec4(P > 0.0 ? (float)(fracPos(simT / P) * P) : 0.0f, (float)P,
                            P > 0.0 ? (float)std::fmod(std::floor(simT / P), 1024.0) + std::clamp(cv2CirrusFlowBlend, 0.02f, 0.45f) : 0.0f,
                            (float)((double)cv2CirrusWindMps - (double)cloudDriftRate * R));
    }
    p.rain = glm::vec4(cv2RainAmount, cv2OpticsGain, cv2RainStreaks, cv2WindMps); // w: the streaks' wind
    // w: a beam's intensity (sat_orbit.comp: 1361 x area x F x cos x beamGain) back to its reflecting
    // area, so the shaders can light with the physical irradiance (area / the spot's area, in Suns).
    // In physical Photo Mode (photoSceneBeamGain() > 0), drive shafts & clouds at 0.25 * G (matching
    // photoSceneLutGain() so 4*pi*L/E_sun divides by G cleanly into u) instead of the eye's cv2BeamLight.
    const float photoBeamZ = photoSceneBeamGain();
    p.beam = glm::vec4(photoBeamZ > 0.0f ? 1.0f : std::max(cv2BeamShafts, 0.0f),
                       std::max(cv2BeamHaze, 0.0f),
                       photoBeamZ > 0.0f ? photoBeamZ : std::max(cv2BeamLight, 0.0f),
                       beamGain > 0.0f ? 1.0f / (1361.0f * beamGain) : 0.0f);
    p.anchorMid = anchor(std::clamp((double)cv2MidPeriodM, 500.0, 60000.0), 1.0);
    p.atmo = glm::vec4(std::max(cv2CloudSunRayleigh, 0.0f), std::max(cv2TwilightSky, 0.0f),
                       std::max(cv2MidDensity, 0.0f), (p.beam.x > 0.0f ? std::max(cv2BeamLines, 0.0f) : 1.0f) * (p.beam.x > 0.0f && !cloudlessOn() ? 1.0f : beamLineCrowd()));
    {
        const double flowP = std::clamp((double)cv2FlowPeriodKm, 200.0, 20000.0) * 1000.0;
        // The analytic flow (cv2FlowDisp): x = its slow evolution phase (cycles; the waves move about
        // as fast as 0.3 x the wind over the period), w = 1 / period. Not an observer-anchored frac —
        // the field is evaluated on the drifted sphere directly.
        p.anchorFlow = glm::vec4((float)fracPos((double)cv2WindMps * 0.3 * simT / flowP), 0.0f, 0.0f,
                                 (float)(1.0 / flowP));
        p.flow = glm::vec4((float)(std::clamp((double)cv2FlowWarp, 0.0, 0.1) * flowP),
                           std::clamp(cv2LayerSpread, 0.0f, 1.0f),
                           std::clamp(cv2TopHeavy, 0.0f, 2.0f), std::clamp(cv2TowerTop, 0.3f, 0.95f));
    }

    {
        // The Cb column lattice: 64 cells per period, so a cell's id mod 64 (its hash) is stable as the
        // observer moves; carried with the cells (0.85 of the wind), like the field they rise from.
        const double cellM = std::clamp((double)cv2CbSpacingKm, 8.0, 120.0) * 1000.0;
        // The towers' own lobe noise (2026-10-10; the 3D lattice anchorCol held is gone since pass 16): the storm
        // shape volume WITHOUT the wind's slide, and in w the phase of the towers' flow (clouds_v2.glsl
        // cv2ColumnSigma: the lobes rise up a tower and spread out in its head, over kColFlowSpan of a period per
        // cycle, at 1.5 x "Wind"). The wind is one fixed direction in the drifted ECEF frame, so at a given place
        // the noise slid through the (stationary) towers at whatever angle that makes with the local vertical: at
        // 25 N 134 W, 56% of it straight DOWN -- the user's "clouds falling down their columns".
        const double kColFlowSpan = 0.35;   // = kCv2ColFlowSpan
        const double stormP = cv2ShapePeriodM * stormScale;
        p.anchorCol = anchor(stormP, 0.0);
        p.anchorCol.w = (float)fracPos(1.5 * (double)cv2WindMps * simT / (kColFlowSpan * stormP));
        // (y: "Storm mass", the low field's storm share x this, clouds_v2.glsl sK; 2026-11-08. The old lattice's cell size it
        // held had no reader left.)
        (void)cellM;
        p.column = glm::vec4(std::max(cv2CbColumns, 0.0f), std::clamp(cv2StormMass, 0.0f, 1.0f),
                             stormTowerRadiusKm() * 1000.0f, stormCumulusTopKm() * 1000.0f);
        p.column2 = glm::vec4(std::clamp(cv2CbWaist, 0.2f, 1.5f), std::clamp(cv2CbFlare, 0.5f, 3.0f),
                              std::clamp(cv2CbHeadDriftKm, 0.0f, 30.0f) * 1000.0f, std::clamp(cv2CbLobes, 0.0f, 1.5f));
        p.anvil2 = glm::vec4(std::clamp(cv2AnvilThickKm, 0.3f, 6.0f) * 1000.0f,
                             std::clamp(cv2AnvilHangKm, 0.0f, 6.0f) * 1000.0f,
                             std::clamp(cv2CbSparsity, 0.0f, 1.0f), std::clamp(cv2CbOvershootKm, 0.0f, 3.0f) * 1000.0f);
        // The storm cumulus rises within this distance of a tower's edge (review 5: it was a weather mip,
        // the map's storm REGION, which drew a continent-wide 5-7 km cumulus floor).
        p.column3 = glm::vec4(stormCumulusReachKm() * 1000.0f,
                              0.0f, std::clamp(cv2CbCumulusVar, 0.0f, 0.8f), std::clamp(cv2CbFill, 0.02f, 1.0f));
    }
    // Light LOD (cloud_v2_march.comp), only for a light march up to 3 km: its second step is one sample over the
    // rest of the march, and at 8 km that is a 7.5-km all-or-nothing sample (the grain of 2026-10-11; a saved
    // settings.json still carries the old 16 m).
    p.column3.y = cv2LightLenM <= 3000.0f ? std::max(cv2LightLodFootprintM, 0.0f) : 0.0f;
    // Lightning: its schedule runs on SIM time (deterministic, reversible), wrapped where a float still
    // resolves ~10 ms (a flash in progress at the wrap is cut; once per ~28 h of sim time).
    // The light volume: +-"God ray range" about the eye (a low Sun's shafts come from storms hundreds of
    // km away), sea level to 16 km, four of its 32 levels per frame.
    // (xyz were the light volume's, deleted 2026-10-13; w is read: "God rays".)
    p.lightVol = glm::vec4(0.0f, std::clamp(cv2GodrayRangeKm, 50.0f, 1500.0f) * 1000.0f, 16000.0f, std::max(cv2Godrays, 0.0f));
    // z: the eye moved (over 1 m since the last frame): the march switches its ray jitter from IGN to
    // blue noise (cloud_v2_march.comp). It was over 150 m (fast flight) until review 7: at a walking or
    // hover speed the moving history weight (0.7, the user's 1.0) let IGN's regular structure through as
    // a dotted honeycomb over lit cloud tops (user snapshot 4).
    // (y: "Cloud-to-ground share", 2026-11-22; it was a constant 1 no shader read. Only cloud_v2_lightning.comp reads it.)
    p.misc2 = glm::vec4(std::clamp(cv2LightningSprites, 0.0f, 1.0f), std::clamp(cv2LightningCgShare, 0.0f, 1.0f),
                        glm::length(eye - cv2PrevEye) > 1.0 ? 1.0f : 0.0f, 0.0f);
    p.lightning = glm::vec4(std::max(cv2LightningRate, 0.0f), std::max(cv2LightningGlow, 0.0f),
                            std::max(cv2LightningBolt, 0.0f), (float)std::fmod((double)simDayJ2000 * 86400.0 + simSecInDay, 100000.0));
    {
        // yzw: the storm detail volume without the wind's slide (the towers' erosion; see anchorCol).
        const glm::vec4 ad = anchor(cv2DetailPeriodM * stormScale, 0.0);
        p.lightning2 = glm::vec4(std::max(cv2LightningStormRate, 0.0f), ad.x, ad.y, ad.z);
    }

    static const int kOffsets[4][2] = {{0, 0}, {1, 1}, {1, 0}, {0, 1}};
    const int *o = kOffsets[cv2Frame & 3u];
    p.frame = glm::vec4((float)(cv2Frame & 0xFFFFu), valid ? 1.0f : 0.0f, (float)o[0], (float)o[1]);
    p.march = glm::vec4(cv2StepBaseM, cv2StepGrowth, cv2StepMaxM, cv2MaxDistKm * 1000.0f);
    p.light = glm::vec4(cv2LightLenM, std::round(std::clamp(cv2LightSteps, 1.0f, 12.0f)), cv2MsExtinction,
                        cv2MsStrength);
    p.look = glm::vec4(cv2Coverage, cv2Density, cv2Detail, cv2AmbientGain);
    // Review 18: from high orbit the still weight falls to 40% (from 300 km to 3000 km of altitude). A
    // still orbital view changes slowly, and each visit's ray lands at another point of a 5-20 km texel
    // whose small clouds it hits or misses: at 0.05 the history kept that as flicker on the scattered
    // puffs (MEO, the user's report).
    const float hwAlt = 1.0f - 0.6f * (float)std::clamp((std::log10(std::max(eyeH, 1.0)) - 5.477) / 1.0, 0.0, 1.0);
    p.look2 = glm::vec4(cv2BounceGain, cv2SunGain, cv2Powder,
                        cv2HqHistWeight > 0.0f ? cv2HqHistWeight : cv2HistoryWeight * hwAlt);
    p.phase = glm::vec4(cv2PhaseG, 0.6f, -0.25f, 0.4f);

    float lo = 1e9f, hi = 0.0f;
    for (int i = 0; i < kCloudV2Types; ++i)
    {
        p.types[i] = cv2Types[i];
        // cv2BaseShift lowers a base by up to 1.5 x alt.w x "Cloud base regional spread" + 600 m x "condensation level"
        // (sea + rain; clamped to >= 150 m over the ground).
        lo = std::min(lo, cv2Types[i].alt.x - std::max(cv2Types[i].alt.w * 1.5f * std::clamp(cv2BaseRegional, 0.0f, 2.0f), cv2Types[i].alt.w)
                              - 600.0f * std::clamp(cv2BaseLcl, 0.0f, 2.0f) - 250.0f * std::clamp(cv2NatBases, 0.0f, 1.0f));   // (natural bases: 180 m under rain + the local 68 m)
        hi = std::max(hi, cv2Types[i].alt.x + (cv2Types[i].alt.y - cv2Types[i].alt.x) * 1.35f);
    }
    // (storm-above, 2026-11-05) An overshooting dome stands "Cb overshoot" + 600 m (cv2StormGeom kCv2DomeU) over the anvil's
    // lid, 250 m under the Cb top: in the tropics (cv2Tropo 1.35) that is up to ~0.5 km over the shell's top, which cut
    // every dome flat. Entered from above inside dense cloud, the cut domes drew BLACK BLOTS from overhead (Yun-yeung's
    // eyewall from 160 km, storm B at midday from 30 km). +200 m of margin.
    hi = std::max(hi, cv2Types[4].alt.x + (cv2Types[4].alt.y - cv2Types[4].alt.x) * 1.35f - 250.0f
                          + std::clamp(cv2CbOvershootKm, 0.0f, 3.0f) * 1000.0f + 600.0f + 200.0f
                          + (stormModelNow() >= 2u ? 1400.0f : 0.0f));   // (a recorded storm's own overshoot, cv2StormGeom)
    // Rain falls to the ground: with it on, the shell reaches sea level.
    // Fog and dust (cv2FogDust); knockout bit 2048 (the old "fog layer" bit, which the Low / Planetarium /
    // Potato presets set) switches them off.
    const bool fogOff = (debugDisableMask & 2048u) != 0u;
    p.fog  = glm::vec4(fogOff ? 0.0f : std::max(cv2FogAmount, 0.0f), std::max(cv2FogDepthM, 20.0f),
                       std::max(cv2FogDensity, 0.0f), fogOff ? 0.0f : std::max(cv2DustAmount, 0.0f));
    p.fog2 = glm::vec4(std::max(cv2DustHeightM, 100.0f), std::max(cv2DustDensity, 0.0f), cv2DebugView == 11 ? 1.0f : 0.0f,
                       fogOff ? 0.0f : std::max(cv2IceFogAmount, 0.0f));
    {   // The Sun, Earth-fixed (the Earth rotation angle, as the weather bake uses).
        const double g = earthRotationAngle(simT);
        const glm::dvec3 si = glm::dvec3(sunDirECI);
        p.sunE = glm::vec4(glm::vec3(glm::normalize(glm::dvec3(si.x * std::cos(g) + si.y * std::sin(g),
                                                               -si.x * std::sin(g) + si.y * std::cos(g), si.z))),
                           std::max(cv2IceFogDensity, 0.0f));   // w: the ice fog's extinction
    }
    {
        // The Sun's axes across its direction: a (horizontal) and b (cloud_lightning.glsl cv2SunGridAxes).
        const glm::dvec3 s = glm::normalize(glm::dvec3(p.sunE));
        const double sinE = glm::dot(s, up);
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up));
        // The transmittance volume's LIGHT (2026-11-23, nightvol): the Sun while it is up at the eye (as before), else the
        // night key: the brighter of the Moon and the 2041 supernova, each by its light x its horizon gate (as
        // nightKeyLightENU weighs them). NOT their merged direction: a volume baked between the two shadows along neither.
        // Below 1% of the full Moon (a new Moon, the Moon down) there is no night volume.
        int    stvKeyNow = 0;
        glm::dvec3 kd = s;
        {
            auto gate = [](double z) { const double x = std::clamp((z + 0.10) / 0.15, 0.0, 1.0); return x * x * (3.0 - 2.0 * x); };
            const glm::dvec3 north = glm::cross(up, east);
            const glm::dvec3 dm = glm::normalize(glm::dvec3(moonDirENU));
            const double am = std::max((double)moonDirENU.w, 0.0) * gate(dm.z);
            const glm::dvec3 ds = glm::normalize(glm::dvec3(snEnu));
            const double as = snLightK > 0.0f ? (double)snLightK * gate(ds.z) : 0.0;
            if (!(sinE > -0.1) && cv2NightVolumeOn > 0.5f && std::max(am, as) > 0.01)
            {
                const glm::dvec3 n = (as > am) ? ds : dm;
                stvKeyNow = (as > am) ? 2 : 1;
                kd = glm::normalize(east * n.x + north * n.y + up * n.z);
            }
        }
        const double sinK = glm::dot(kd, up);
        const glm::dvec3 ga = glm::normalize(glm::cross(kd, std::abs(sinK) > 0.99 ? east : up));   // = cv2SunGridAxes
        const glm::dvec3 gb = glm::cross(kd, ga);
        auto modP = [](double v, double m) { v = std::fmod(v, m); return (float)(v < 0.0 ? v + m : v); };
        // From orbit the sky's air keeps no cloud shadow (the god rays: not measured above 60 km).
        if (eyeH >= 60000.0) p.lightVol.w = 0.0f;
        const double cell1 = std::clamp((double)cv2ShadowRing1CellM, 50.0, 2000.0);   // "Sun shadow cell (m)"
        p.tune = glm::vec4(std::clamp(cv2SmallCumulus, 0.0f, 0.5f), std::max(cv2ErosionVar, 0.0f), std::max(cv2LobeVar, 0.0f),
                           std::clamp(cv2CirrusDirWarp, 0.0f, 1.3f));
        p.mid2 = glm::vec4(std::max(cv2AsDensity, 0.0f), std::clamp(cv2MidThick, 0.1f, 4.0f),
                           1.0f - std::clamp(cv2MidShadow, 0.0f, 1.0f), 0.057f * cv2MidCover);
        p.cu  = glm::vec4(std::clamp(cv2CuHeightVar, 0.0f, 1.0f), std::clamp(cv2CuBreakup, 0.0f, 1.0f),
                          std::clamp(cv2CuHeadroom, 0.0f, 2.0f), std::clamp(cv2CuFineLobes, 0.0f, 2.0f));
        // An HQ export's running mean must not be floored at 1 / (the accumulation cap): the cap goes to 256 there.
        p.samp = glm::vec4(cv2HqHistWeight > 0.0f && cv2SampAccum > 0.0f ? 256.0f : std::clamp(cv2SampAccum, 0.0f, 256.0f),
                           std::clamp(cv2SampNewSmooth, 0.0f, 1.0f),
                           std::clamp(cv2SampClampSd, 0.25f, 8.0f), std::clamp(cv2LightFootprint, 0.0f, 0.5f));

        // The Sun transmittance VOLUME (S3, 2026-10-22; cloud_lightning.glsl cv2Stv): the clouds' one Sun shadow. 4 levels
        // of 128 x 128 rays across the Sun (cells "Sun shadow cell" x 1, 4, 16, 64), knots by HEIGHT (0 .. the shell top +
        // 1 km). Each level's lattice coordinate is INTEGRATED from the eye's motion relative to the clouds (the drift turned
        // out, as the resolve's obsDelta), so a ray baked rounds ago still stands where its clouds are while the eye flies
        // and under time warp. A level starting to fill (or a new cell / knot range) is cleared first, so its slots read
        // invalid until baked and the next level out stands in. On while the march draws clouds.
        // A JUMP of the clock restarts it (cv2SunVolumeMaxStepS: its rays stand for the clouds and the Sun of before the step);
        // time RUNNING does not, at any rate (2026-11-21, issue_20261121_162947 "the sun can pierce through huge storm
        // clouds"). From 2026-11-08 the volume was off while ANY frame advanced sim time by more than that second: at
        // 1 min/s at 30 fps (2 s a frame) the ground, the god rays and every cloud beyond its own light march lost the
        // Sun's shadow, and the underside of a storm and the ground under it lit up orange. A jump = what drops the screen
        // history too (clockJump: the part of the step the time scale did not run -- a time set, a scrub, a bookmark's or a
        // report's time -- past history_time_jump_s, 30 s), past the limit AND past 4 x the frame before's: a camera
        // path's or a cinematic's sim channel steps the clock every frame without the time scale, which is time running
        // (at 1 min/s or 5 min/s no restart at all; faster, one where it starts). Off past 600 s of sim a frame (1 day/s
        // and up: the history rule, nearPrev -- every level would restart each frame and hold nothing).
        {
            const bool stvJump = clockJump && clockJumpS > std::max((double)cv2SunVolumeMaxStepS, 4.0 * cv2StvPrevJumpS);
            cv2StvPrevJumpS = clockJumpS;
            // (sun_volume_timelapse 0: the cut-off of 2026-11-08 .. 11-21, for an A/B in one app)
            const bool stvCut = cv2SunVolumeTimelapse < 0.5f && std::fabs(dSimT) > (double)cv2SunVolumeMaxStepS;
            const bool volOk = cloudsV2MarchRuns() && cv2SunVolumeOn > 0.5f   // (sun_volume 0: a diagnostic)
                               && !stvJump && !stvCut && std::fabs(dSimT) < 600.0;
            const bool stvOn   = volOk && sinE > -0.1;                         // the Sun's (stvH.z: every Sun consumer)
            const bool nightOn = volOk && stvKeyNow > 0 && sinK > -0.1;        // the night key's (stvKey.w)
            const bool volOn   = stvOn || nightOn;
            // A change of light restarts the volume (its rays stand for another direction).
            if (!volOn || stvKeyNow != cv2StvKeyUsed)
                for (int lv = 0; lv < 4; ++lv) cv2StvFrames[lv] = 0;
            cv2StvKeyUsed = volOn ? stvKeyNow : -1;
            const double hHi = (double)hi + 1000.0;
            const glm::dvec3 dEye = rotD(eye, cDD, sDD) - cv2PrevEye;
            glm::vec4 lat[4];
            cv2StvHop = std::max(cv2StvHop - 1, 0);
            ++cv2StvSinceHop;
            // KNOTS ALONG THE RAY at a low light (2026-12-30, cloud_lightning.glsl cv2StvAlong): level 0 below ~22 deg, 1 below
            // 5.5, 2 below 1.4: where the knots by height lie as far apart along the ray as these (1 / 4 / 16 km), so both
            // store the same shadow and the change does not show. On and off half a degree apart; a level that changes over starts anew and the next one out
            // stands in, so no two change at once.
            const double onS = hHi / 47.0 / (cv2StvAlongKnot * cell1);
            const double onDeg[3] = {glm::degrees(std::asin(std::min(onS, 1.0))), glm::degrees(std::asin(std::min(onS * 0.25, 1.0))),
                                     glm::degrees(std::asin(std::min(onS * 0.0625, 1.0)))};
            const double hMid = 0.5 * hHi - eyeH;
            for (int lv = 0; lv < 4; ++lv)
            {
                const double cellL = cell1 * std::pow(4.0, lv);
                const bool along = lv < 3 && cv2SunFarShadow > 0.5f && sinK < std::sin(glm::radians(onDeg[lv] + (cv2StvAlong[lv] ? 0.5 : 0.0)));
                if (along != cv2StvAlong[lv])
                    cv2StvFrames[lv] = 0;
                cv2StvAlong[lv] = along;
                const double cellB = along ? (double)cv2StvAlongB[lv] : cellL, knotL = cv2StvAlongKnot * cellL;
                if (cv2StvCellUsed[lv] != (float)cellL || std::abs(hHi - cv2StvHUsed) > 0.01 * hHi)
                    cv2StvFrames[lv] = 0;
                if (!volOn || !lightValid)
                    cv2StvFrames[lv] = 0;
                else
                {
                    if (cv2StvFrames[lv] == 0)
                    {
                        ctx_->uploadFill(cv2FlashBuf, kCv2StvOffset + (VkDeviceSize)lv * kCv2StvLevelBytes,
                                         kCv2StvLevelBytes, 0); // at the start of this frame's GPU work
                        cv2StvCellUsed[lv] = (float)cellL;
                        // A level that starts over stands on an ABSOLUTE lattice (the Earth's centre at a node): its coordinate was
                        // the sum of all the eye's motion since the app started, so the same view, time and weather had its rays at
                        // another fraction of a cell in every run and after every trip, and at a grazing Sun orange patches came and
                        // went with it (2026-12-29, issue_20261228_181758). Running on from here it is integrated as before.
                        if (cv2GridSnap > 0.5f)
                        {
                            cv2StvLatA[lv] = std::fmod((glm::dot(eye, ga) - glm::dot(dEye, ga)) / cellL, 128.0 * 1024.0);
                            cv2StvLatB[lv] = std::fmod((glm::dot(eye, gb) - glm::dot(dEye, gb)) / cellB, 128.0 * 1024.0);
                            cv2StvLatS[lv] = std::fmod((glm::dot(eye, kd) - glm::dot(dEye, kd)) / knotL, 192.0 * 1024.0);
                        }
                    }
                    cv2StvLatA[lv] = std::fmod(cv2StvLatA[lv] + glm::dot(dEye, ga) / cellL, 128.0 * 1024.0);
                    cv2StvLatB[lv] = std::fmod(cv2StvLatB[lv] + glm::dot(dEye, gb) / cellB, 128.0 * 1024.0);
                    cv2StvLatS[lv] = std::fmod(cv2StvLatS[lv] + glm::dot(dEye, kd) / knotL, 192.0 * 1024.0);
                    ++cv2StvFrames[lv];
                }
                // In over its first round (level 0: 32 frames, the others 64).
                float fill = volOn ? std::clamp((float)cv2StvFrames[lv] / (lv == 0 ? 16.0f : 32.0f), 0.0f, 1.0f) : 0.0f;
                // After a HOP or a start (levels 0 and 2 begin on one frame) at a low Sun level 2 is baked whole over two frames
                // (stvV.z's integer part 3, 2; lightning workgroups past the zones') and counts at once: it stands in for the finer ones.
                if (lv == 2 && along && cv2StvFrames[0] == 1 && cv2StvFrames[2] == 1 && cv2StvSinceHop > 8)
                {
                    cv2StvHop = 2;
                    cv2StvSinceHop = 0;
                }
                if (lv == 2 && cv2StvFrames[2] > 0 && cv2StvFrames[2] == cv2StvSinceHop + 1) fill = 1.0f;
                lat[lv] = glm::vec4(modP(cv2StvLatA[lv], 1024.0), modP(cv2StvLatB[lv], 1024.0), (float)cellL, fill);
            }
            if (volOn) cv2StvHUsed = hHi;
            p.stvL0 = lat[0]; p.stvL1 = lat[1]; p.stvL2 = lat[2]; p.stvL3 = lat[3];
            auto latS = [&](int lv) { return cv2StvAlong[lv] ? modP(cv2StvLatS[lv], 192.0) : -1.0f; };
            p.stvS = glm::vec4(latS(0), latS(1), latS(2), (float)hMid);
            p.stvB = glm::vec4(cv2StvAlongB[0], cv2StvAlongB[1], cv2StvAlongB[2], (cv2LowSunHaze > 0.5f ? 1.0f : 0.0f) + (cv2LowSunIce > 0.5f ? 2.0f : 0.0f) + 4.0f * cv2StvAlongKnot);
            // The windows' centre (m across the Sun from the eye): the eye, or from above mid-shell the point under it there.
            const double hC = std::min(eyeH, 0.5 * hHi);
            const float wcA = (float)((hC - eyeH) * glm::dot(up, ga)), wcB = (float)((hC - eyeH) * glm::dot(up, gb));
            p.stvH = glm::vec4(0.0f, (float)hHi, stvOn ? 1.0f : 0.0f, wcA);
            p.stvKey = glm::vec4(glm::vec3(kd), nightOn ? 1.0f : 0.0f);
            // z: levels 0-1 baked twice (lightning workgroups 10-17) while they catch up: moving over half a level-0 cell a
            // frame, the 128 frames after, and the first 64 frames of a fill.
            // Phase 5A: skip the 64 extra catch-up workgroups on Low preset to halve lightning/STV cost.
            const glm::vec2 v0((float)(glm::dot(dEye, ga) / cell1), (float)(glm::dot(dEye, gb) / (cv2StvAlong[0] ? (double)cv2StvAlongB[0] : cell1)));
            const bool allowStvBoost = (graphicsPreset != GraphicsPreset::Low);
            cv2StvBoost = (volOn && allowStvBoost && (glm::length(v0) > 0.5f || cv2StvFrames[0] < 64 || cv2StvFrames[1] < 64))
                              ? 128 : std::max(cv2StvBoost - 1, 0);
            // z's fraction: the smallest weight a ray's running mean gives a new bake once it has three. The bakes are
            // jittered, and at a fixed 1/4 the stored shadow kept swinging by a bake's noise forever: with time PAUSED the
            // ground under an overcast wandered +-2-3 levels over tens of frames, cumulus shadows' edges shimmered
            // (harness_runs/suite/ovc_trace). It falls to 1/32 as far as the clouds stand still: their change over one
            // level-0 round (32 frames) taken as ~20 m/s of wind and evolution x the sim time, against the cell.
            const double roundShift = 20.0 * std::abs(dSimT) * 32.0;
            // The clouds CHANGED IN PLACE (the weather cube baked again after a jump, a storm's finer volume while the clock stands):
            // the bakes of a round (64 frames) replace what was there, the next ones average with it, 1, 1/2, 1/3 ... A mean at 1/32
            // held on to the light of the old clouds for a thousand frames (the first view after the start: a gold sea under a
            // storm, dark on the next visit; 2026-12-30, issue_20261229_194728).
            const double wAge = std::min(1.0 / (1.0 + cv2StvMeanAge / 64), 0.99);
            cv2StvMeanAge = std::min(cv2StvMeanAge + 1, 1 << 20);
            const float wMin = (float)std::max(std::clamp(1.0 / 32.0 + 2.0 * roundShift / cell1, 1.0 / 32.0, 0.25), wAge);
            p.stvV = glm::vec4(v0.x, v0.y, (cv2StvHop > 0 ? 1.0f + (float)cv2StvHop : cv2StvBoost > 0 ? 1.0f : 0.0f) + wMin, wcB);
            cv2StvOnNow = volOn;
        }
        {
            // The terrain Sun-horizon map (cloud_v2_terrsun.comp, cloud_lightning.glsl cv2TerrSunT): 4 levels of 128 x 128
            // lines toward the Sun at the volume's cells, snapped to whole cells of the eye's ECEF position across the Sun
            // (so a line stays on the same ground while the eye moves; rebaked whole every frame). Only while the bake is
            // dispatched (recordCloudsV2: not with the clouds off or at full far-layer blend), the Sun is up at the eye,
            // below 60 km, and the terrain is drawn.
            // Nor over open ocean (2026-10-23, perf): with no terrain in the lines' reach (+-1024 km across the Sun, from
            // 450 km past the eye to where a line toward the Sun rises above the terrain's ceiling) every line meets only
            // the sea, i.e. the Earth's own shadow, which the sky and the clouds already take: the bake (~0.3 ms) changed
            // nothing there. "Terrain" = 100 m or more in the CPU DEM in that box (+ 60 km), or any land within 60 km (the
            // user's tropical storm views had atolls of a few metres in reach). Re-checked every 25 km or 1 deg of Sun.
            // A jump or fast flight (> 200 km since last frame): baked, and searched again on the first slow frame after it.
            const double tshStep = glm::length(up - tshPrevUp_) * 6371000.0;
            tshPrevUp_ = up;
            if (tshStep > 200000.0)
            {
                tshLandNear_ = true;
                tshLandCheckUp_ = glm::dvec3(0.0);
            }
            else if (glm::length(up - tshLandCheckUp_) * 6371000.0 > 25000.0 || glm::dot(s, tshLandCheckSun_) < 0.99985)
            {
                tshLandCheckUp_ = up;
                tshLandCheckSun_ = s;
                const double ceilM = 9400.0, R = 6371000.0, se = std::max(sinE, 0.0);
                const double ahead = std::min(R * (-se + std::sqrt(se * se + 2.0 * ceilM / R)), 2500000.0);
                tshLandNear_ = terrainInSunBox(up, s, ga, 1024000.0 + 60000.0, 450000.0 + 60000.0, ahead + 60000.0, 100.0f) ||
                               landWithin(std::asin(std::clamp(up.z, -1.0, 1.0)), std::atan2(up.y, up.x), 60000.0);
            }
            const bool tshOn = cv2TerrainGodrays > 0.5f && cv2TshPipeline && !cloudsV2Off() && cloudFarBlend() < 0.999f
                               && sinE > -0.05 && eyeH < 60000.0 && (debugDisableMask & 1u) == 0u && tshLandNear_;
            // The lines' phase follows the eye's own motion alone. Taken from the eye's place itself, measured from the Earth's centre,
            // they turned with the Sun about that centre: at a clock of 10x they slid over the ground at 45 m a frame, and what they
            // draw at one cell's size flickered (2026-12-30, issue_20261230_135350).
            const glm::dvec3 dTsh = eye - tshPrevEye_;
            tshPrevEye_ = eye;
            if (glm::length(dTsh) > 200000.0)
            {
                tshLatA_ = glm::dot(eye, ga);
                tshLatB_ = glm::dot(eye, gb);
            }
            else
            {
                tshLatA_ += glm::dot(dTsh, ga);
                tshLatB_ += glm::dot(dTsh, gb);
            }
            const double eA = tshLatA_, eB = tshLatB_;
            glm::vec4 t[4];
            for (int lv = 0; lv < 4; ++lv)
            {
                const double cellL = cell1 * std::pow(4.0, lv);
                const double fa = eA / cellL - std::floor(eA / cellL), fb = eB / cellL - std::floor(eB / cellL);
                t[lv] = glm::vec4((float)fa, (float)fb, (float)cellL, tshOn ? 1.0f : 0.0f);
            }
            p.tsh0 = t[0]; p.tsh1 = t[1]; p.tsh2 = t[2]; p.tsh3 = t[3];
            cv2TshOnNow = tshOn;
        }
        // mid3.w: "Haze near clouds" (the sky pass). cu2.w: how far the resolve may take a still view's history unclamped
        // (cloud_v2_resolve.comp `uK`): not while the Sun shadow fills after a reset, its shadows arriving over ~40 frames
        // darkened the clouds over seconds at the still weight (load: 18% of pixels past 16 levels at frame 20, was 0.7%).
        // (S3: level 1's round is 64 frames.)
        const int lightFill = cv2StvOnNow ? cv2StvFrames[1] * 2 : 1000;
        p.mid3 = glm::vec4(cv2MidFieldKm > 1.0f ? 1.0f / (1000.0f * cv2MidFieldKm) : 0.0f,
                           std::round(std::clamp(cv2MsOctaves, 1.0f, 8.0f)), std::clamp(cv2LobeOcclusion, 0.0f, 1.0f),
                           std::max(cv2HazeAloft, 0.0f));
        p.cu2 = glm::vec4(std::clamp(cv2CbFineLobes, 0.0f, 2.0f), std::clamp(cv2CuWisps, 0.0f, 1.0f),
                          std::clamp(cv2SilverLining, 0.0f, 4.0f),
                          std::clamp(((float)lightFill - 64.0f) / 32.0f, 0.0f, 1.0f));

        // The cloud density clipmap's plane (cv2_cdc.glsl): a gnomonic plane tangent at an anchor fixed in the DRIFTED
        // frame (the clouds stand still in it), so nothing is integrated: the eye's coordinate is a projection. A new
        // anchor (> 1500 km away) starts a new epoch. (It was the layer shadow map's plane, deleted 2026-10-22.)
        const glm::dvec3 eyeD = rotD(up, cD, sD);
        bool cdcNewAnchor = false;
        // (Where everything starts over anyway -- a time set, a report's or a bookmark's view -- the plane is that of the eye's
        // 5-degree cell, not of wherever the eye was when the last one was made: the same view gives the same cells.)
        glm::dvec3 cdcSnap = eyeD;
        if (cv2GridSnap > 0.5f)
        {
            const double q = glm::radians(5.0), la = std::round(std::asin(std::clamp(eyeD.z, -1.0, 1.0)) / q) * q;
            const double qo = glm::radians(360.0) / std::max(std::round(72.0 * std::cos(la)), 1.0);
            const double lo = std::round(std::atan2(eyeD.y, eyeD.x) / qo) * qo;
            cdcSnap = glm::dvec3(std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la));
        }
        if (!cv2CdcAnchorSet || glm::dot(eyeD, cv2CdcAnchor) < std::cos(1500000.0 / R)
            || (cv2GridSnap > 0.5f && !lightValid && glm::dot(cdcSnap, cv2CdcAnchor) < 1.0 - 1e-12))
        {
            cv2CdcAnchor = cdcSnap;
            cv2CdcAnchorSet = true;
            cdcNewAnchor = true;
        }
        {
            const glm::dvec3 A = cv2CdcAnchor;
            const glm::dvec3 Ed = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), std::abs(A.z) > 0.999 ? glm::dvec3(1.0, 0.0, 0.0) : A));
            const glm::dvec3 Nd = glm::cross(A, Ed);
            // ... into the observer's ENU frame: undrift (Earth-fixed ECEF), then onto east / north / up.
            const glm::dvec3 ex = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), ey = glm::cross(up, ex);
            auto toEnu = [&](const glm::dvec3 &vd)
            {
                const glm::dvec3 v = rotD(vd, cD, -sD);
                return glm::vec3((float)glm::dot(v, ex), (float)glm::dot(v, ey), (float)glm::dot(v, up));
            };
            const double ue = R * glm::dot(eyeD, Ed) / glm::dot(eyeD, A), ve = R * glm::dot(eyeD, Nd) / glm::dot(eyeD, A);
            p.layA = glm::vec4(toEnu(A), 0.0f);
            p.layE = glm::vec4(toEnu(Ed), 0.0f);
            p.layN = glm::vec4(toEnu(Nd), 0.0f);
            // The cloud density clipmap (EXPERIMENT, cv2_cdc.glsl), on the same plane. A new epoch (the anchor, the field,
            // a time jump or a reset) invalidates every cell. Each level's cells expire after half a cell of wind slide at
            // 40 m/s of sim time (staggered per cell); paused, nothing expires.
            const uint32_t cdcEpoch0 = cv2CdcEpoch;
            // A haboob's dust and its clear air are in the field the cells are baked from: when a wall appears or leaves
            // (the march swaps its dust specialisation) or the haboob settings change, the cells baked empty under the clear
            // air would skip the cloud now there (with time paused never expiring): cloud missing in clipmap-cell rectangles
            // that popped in as they expired (2026-10-26, issue 20261026_204749, the "lighting snaps near haboobs" of 191842).
            const float cdcDustKey = dustGpuOn ? haboobGain * (haboobField ? 1.0f : -1.0f) + 2.0f : 0.0f;
            if (cdcDustKey != cv2CdcDustKeyUsed)
                ++cv2CdcEpoch;
            cv2CdcDustKeyUsed = cdcDustKey;
            // Storms through the cumulus field (clouds_v2.storm_unified and its shape) change the field the cells hold.
            {
                static float stormUKeyUsed = -1.0f;
                const float stormUKey = stormModelU() * 1.37f + cv2StormUnifiedScaleM * 3.1f
                                      + cv2StormUnifiedRampM * 17.3f + cv2StormUnifiedLobes * 1013.0f
                                      + stormMoat * 7.7f + stormMoatWidthKm * 51.1f + stormMoatFeather * 97.3f + stormMoatFrequency * 211.9f
                                      + stormTowerHeight * 401.7f + stormFullness * 811.3f + stormOverhang * 1601.9f + stormPuffiness * 3203.3f;
                if (stormUKey != stormUKeyUsed) ++cv2CdcEpoch;
                stormUKeyUsed = stormUKey;
            }
            // The bake's footprint bracket (cloud_v2_cdc.comp, cdcC.w) goes with the looser motion guard inside the shell.
            const float cdcBracket = (cv2CdcMotionGuard > 0.5f && cv2CdcMotionLowFrac > 0.0f && cv2CdcFp < 0.0f) ? 1.0f : 0.0f;
            if (!lightValid || cdcNewAnchor || cv2CdcFpUsed != cv2CdcFp || cv2CdcSkipUsed != cv2CdcSkip || cv2CdcBaseBandUsed != cv2CdcBaseBand
                || cv2CdcLightUsed != cv2CdcLight || cv2CdcLightLevelsUsed != cv2CdcLightLevels || cv2CdcMaxLevelUsed != cv2CdcMaxLevel
                || cv2CdcBracketUsed != cdcBracket || cv2CdcShapeFrameUsed != cv2ShapeFrame)
                ++cv2CdcEpoch;
            // (The low shape volume's frame, cv2ShapeFrame above, is chosen at the observer: crossing a line where the choice
            // changes reshapes every lobe, and the cells baked under the old frame read empty where the new lobes are. Until
            // 2026-11-04 it was not in the epoch: that, not the bake's footprint, was the cloud the clipmap lost while the eye
            // moved -- on the storm trail of issue 20261027_183909 the frame switches ~1.3 km before the pose at t = 6 s.)
            cv2CdcShapeFrameUsed = cv2ShapeFrame;
            cv2CdcBracketUsed = cdcBracket;
            cv2CdcFpUsed = cv2CdcFp;
            cv2CdcBaseBandUsed = cv2CdcBaseBand;
            cv2CdcLightUsed = cv2CdcLight;
            cv2CdcLightLevelsUsed = cv2CdcLightLevels;
            cv2CdcSkipUsed = cv2CdcSkip;
            cv2CdcMaxLevelUsed = cv2CdcMaxLevel;
            const double cdcCell0 = 100.0, cdcWind = 40.0;
            const int    kCdcSlowFramesOn = 16;   // still frames before the clipmap returns after a fast one (the motion guard, below)
            // Only up to cdc_max_rate x real time: at 10x the cells expire ~10x as fast as a frame's budget bakes them, most
            // read unknown, and the bake + lookups cost more than they save (+2 ms at 58 km, harness_runs/s0/run13).
            const float rate = timePaused ? 0.0f : kTimeScales[std::clamp(timeScaleIdx, 0, (int)(sizeof(kTimeScales) / sizeof(kTimeScales[0])) - 1)];
            cv2CdcActive = cv2CdcSkip > 0.5f && rate <= cv2CdcMaxRate && cv2CdcBufFull && cv2ShapeFadeLeft == 0;   // (and not while the shape frame cross-fades)
            // The motion guard (SatelliteSim.h cv2CdcMotionGuard): a cell's bake read the field at the footprint seen from
            // where the eye WAS, and paused it never expires. Its distance scale: the nearest cloud is at least this far
            // (from orbit the height above the shell; near the ground 20 km, so normal and boosted low flight keep it).
            // Off while the eye moves > 0.4% of it a frame (back after 60 slow frames, in a new epoch), and a new epoch
            // once it has moved a quarter of it (>= ~60 frames apart, so the 3-bit epoch never wraps onto unbaked cells).
            // Matrix run 1 (r1022): climbing 500 -> 1745 km the march skipped every cloud mass the 500-km bake had seen as
            // gaps between puffs (mx_alt500km-rise, -1.0 signed, 2.5% px past 16 levels).
            // A CLOCK STEP (2026-11-10, issue_20261107_163510 "Cloud trails": square tiles over the anvil after the trail's
            // sim-time jumps). A cell's sim-time quantum is 4 bits (cv2_cdc.glsl: floor(ph) & 15), so a step of a whole
            // multiple of 16 quanta matches the stamp of a cell baked BEFORE it: at level 0 (1.25-s quanta) every 20 s of
            // sim time, at level 1 every 40 s. Under the 600-s jump (the epoch below, via lightValid) such a step kept the
            // cells baked from the old clouds, and the ones baked empty skipped the cloud now there: cloud missing in
            // clipmap-cell blocks, paused never expiring (time add +-320 s at the report's shot 4: blocks in every frame,
            // still there 200 frames on; +330 s: none; cdc_skip 0: none). A step of 8 level-0 quanta or more (10 s; time
            // warp keeps the clipmap only up to cdc_max_rate, a frame there is well under it) is a new epoch. Steps in a
            // burst (a scrub) switch the clipmap off until 64 frames after the last one instead, then one more epoch: the
            // 3-bit epoch must not wrap onto cells baked a few steps back.
            {
                cv2CdcClockFrames = std::min(cv2CdcClockFrames + 1, 1000);
                if (std::abs(dSimT) >= 8.0 * (0.5 * cdcCell0 / cdcWind))
                {
                    if (cv2CdcClockFrames > 64 && !cv2CdcClockHold)
                        ++cv2CdcEpoch;
                    else
                        cv2CdcClockHold = true;
                    cv2CdcClockFrames = 0;
                }
                // Storms that came in as the eye travelled or as their volumes loaded (stormVolCells): off until they have stood
                // still for 24 frames, then one new epoch.
                if (stormVolMoved_)
                {
                    stormVolMoved_ = false;
                    if (dSimT == 0.0) cv2StvMeanAge = 0;   // (running, the mean follows by itself)
                    cv2CdcClockHold = true;
                    cv2CdcClockFrames = std::min(cv2CdcClockFrames, 40);
                }
                if (cv2CdcClockHold)
                {
                    if (cv2CdcClockFrames >= 64)
                    {
                        cv2CdcClockHold = false;
                        ++cv2CdcEpoch;
                    }
                    else
                        cv2CdcActive = false;
                }
            }
            if (cv2CdcMotionGuard > 0.5f)
            {
                const double cdcS = std::max(eyeH - (double)hi, 0.0) + 20000.0;
                const double cdcStep = glm::length(eye - cv2PrevEye);
                // Low in the cloud shell (cv2CdcMotionLowFrac / LowMaxM, 2026-11-04): a looser step limit and a long epoch. There a
                // cell is read only from eyes within its level's ring of it at about this height, and the bake reads the
                // field at that ring's nearest AND farthest footprints (the bracket, cloud_v2_cdc.comp), so it stays
                // conservative while the eye flies over it (on the report's own low trail the images went from 0.4% of the
                // pixels > 16 levels off the march without the clipmap to the floor). Not above cv2CdcMotionLowMaxM (30 km
                // since 2026-11-04: the shell top + 2 km decides; at 12 km over storm tops the loss blamed on the footprint
                // was the shape frame missing from the epoch, above).
                const bool   cdcLow   = cdcBracket > 0.5f && eyeH < std::min((double)hi + 2000.0, (double)cv2CdcMotionLowMaxM);
                const double cdcFrac  = cdcLow ? std::max((double)cv2CdcMotionLowFrac, 0.004) : 0.004;
                const double cdcEpoch = cdcLow ? std::max((double)cv2CdcMotionLowEpoch, 0.25) : 0.25;
                // Any step counts, history or not (2026-10-22, issue 20261022_210358): past 20 km a frame the cloud history
                // is invalid (nearPrev), and gated on it the fastest flight counted as SLOW: after 60 such frames the
                // clipmap came back on mid-flight with cells baked from far behind, and skipped the distant cloud masses
                // (far band -30% of cloud while moving at ~700 km/s from 1278 km, harness_runs/fl1022c).
                cv2CdcSlowFrames = (cdcStep > cdcFrac * cdcS) ? 0 : std::min(cv2CdcSlowFrames + 1, 1000);
                // Back after kCdcSlowFramesOn still frames (2026-11-11, perfrec: 60 -> 16). A view change (a report, a bookmark,
                // an event's Watch, the harness) is a teleport: one fast frame, then still. The guard then held the clipmap
                // off for 60 frames -- the march with no skips (the fill view 23-37 ms against 11 settled, orbit +2) -- and
                // only then began the ~70-frame re-bake, so the view converged ~2.2 s after the change (traced in
                // harness_runs/perfrec/trace2.satcmd: `observer` and `report load` trip the guard, `time set` does not). At
                // 16 the bake starts 0.25 s after the eye stops; a flight that pauses that long and resumes pays one wasted
                // bake burst (2-8 ms a frame while it lasts), which is what every stop paid at 60 as well.
                if (cv2CdcSlowFrames < kCdcSlowFramesOn)
                    cv2CdcActive = false;
                // (Inside the shell also when the eye's HEIGHT has changed by a quarter of the scale: the bracket's
                // distances are measured from the bake's eye height.)
                if (cv2CdcActive && (!cv2CdcWasActive || glm::length(eye - cv2CdcRefEye) > cdcEpoch * cv2CdcRefS
                                                          || (cdcLow && std::abs(glm::length(eye) - glm::length(cv2CdcRefEye)) > 0.25 * cv2CdcRefS)))
                    ++cv2CdcEpoch;
                if (cv2CdcEpoch != cdcEpoch0 || !cv2CdcActive)
                {
                    cv2CdcRefEye = eye;
                    cv2CdcRefS = cdcS;
                }
            }
            cv2CdcWasActive = cv2CdcActive;
            p.cdcA = glm::vec4((float)ue, (float)ve, (float)cdcCell0, cv2CdcActive ? std::round(cv2CdcSkip) : 0.0f);
            p.cdcB = glm::vec4((float)(cv2CdcEpoch & 7u), (cv2CdcFp < 0.0f ? std::clamp(cv2CdcFp, -8.0f, -0.05f) : std::clamp(cv2CdcFp, 0.05f, 8.0f)), std::max(cv2CdcBudget, 0.0f),
                               std::clamp(cv2CdcMaxLevel, 0.0f, 8.0f));
            // THE EXPIRY FROM AFAR (2026-11-22, c17 perfpass): a level's cells expire after half a cell of 40-m/s wind slide OR
            // half a pixel's footprint at the nearest cloud (cdcS as the motion guard's), whichever is longer, in powers of two.
            // From 1037 km (issue_20261122_114811 shot 1, time at 1x) the fine levels re-baked every 1.25-5 s cost 0.8 ms of
            // bake for no march saving (march_a 17.23 ms with the clipmap, 17.27 without): a 100-m cell there is a tenth of a
            // pixel. Exponent with 0.25 of hysteresis (a change re-stamps that level's cells once: a refill, like an epoch).
            {
                const double cdcSx  = std::max(eyeH - (double)hi, 0.0) + 20000.0;
                const double halfPx = 0.5 * cdcSx * 2.0 * (double)tanHalf / (double)std::max(1u, ctx.swapExtent.height);
                const double eRaw   = std::log2(std::max(halfPx / (0.5 * cdcCell0), 1.0));
                if (eRaw > cv2CdcStretchExp + 1.25 || eRaw < cv2CdcStretchExp - 0.25)
                    cv2CdcStretchExp = std::clamp((int)std::floor(eRaw), 0, 12);
                if (cv2CdcFarExpiry < 0.5f)
                    cv2CdcStretchExp = 0;
            }
            float ph[8];
            for (int k = 0; k < 8; ++k)
                ph[k] = (float)std::fmod(simT / (0.5 * cdcCell0 * std::ldexp(1.0, std::max(k, cv2CdcStretchExp)) / cdcWind), 4096.0);
            p.cdcP0 = glm::vec4(ph[0], ph[1], ph[2], ph[3]);
            p.cdcC = glm::vec4(cv2CdcActive && cv2CdcLight > 0.5f ? 1.0f : 0.0f, std::clamp(cv2CdcLightLevels, 0.0f, 8.0f),
                               std::max(cv2CdcNearM, 0.0f), cdcBracket);
            // The god rays' froxel volume: 64 slices from 50 m to 400 km.
            // Phase 5A + Phase 6: gate froxels on eyeH < 60 km, active shadow volume, AND sky_ap NOT covering
            // the full screen (-DSKY_AP_ONLY stencil buckets never read cv2GodFrox; sky_ap.comp samples
            // cv2StvTFine directly at 160x90 tiles, saving ~0.35-0.45 ms across Low/Medium/High with higher fidelity).
            const bool skyApCoversGodrays = skyApPipeline != VK_NULL_HANDLE && skyApSet != VK_NULL_HANDLE &&
                                            tcSupported && cv2SkyAp > 0.5f && cv2SkyApLimb > 0.5f &&
                                            (debugDisableMask & (262144u | 524288u)) == 0u && eyeH < 1.0e6;
            cv2FroxActiveNow = cv2GodrayFroxels > 0.5f && cv2FroxPipeline != VK_NULL_HANDLE && !skyApCoversGodrays
                               && !cloudsV2Off() && cloudFarBlend() < 0.999f
                               && eyeH < 60000.0 && (p.stvH.z > 0.5f || cv2TshOnNow);
            p.frox = glm::vec4(cv2FroxActiveNow ? 1.0f : 0.0f, 50.0f, (float)(std::log(400000.0 / 50.0) / kCv2FroxZ),
                               skyTaaWanted() ? (float)(cv2FroxFrame++ % 4096u) : -1.0f);
            {   // The Mie table's row for the droplets' effective radius, between the tabulated radii.
                float row = 0.0f;
                const int nr = (int)cv2MieReff.size();
                if (nr > 1)
                {
                    const float r = std::clamp(cv2DropletReffUm, cv2MieReff.front(), cv2MieReff.back());
                    int i = 0;
                    while (i + 2 < nr && cv2MieReff[i + 1] < r) ++i;
                    row = (float)i + (r - cv2MieReff[i]) / std::max(cv2MieReff[i + 1] - cv2MieReff[i], 1e-3f);
                }
                // y: the phase row, w: the same radius's structure row (the second half of the texture), z "Mie optics".
                const float nrows = 2.0f * (float)std::max(nr, 1);
                p.mie = glm::vec4(nr > 0 ? std::clamp(cv2MiePhase, 0.0f, 1.0f) : 0.0f, (row + 0.5f) / nrows,
                                  nr > 0 ? std::clamp(cv2MieOptics, 0.0f, 2.0f) : 0.0f, (row + 0.5f + (float)nr) / nrows);
            }
            p.cdcP1 = glm::vec4(ph[4], ph[5], ph[6], ph[7]);
        }
    }
    {   // Rain / snow at the eye: a local frame fixed to the nearest 0.25-degree point (so the drops are
        // world-fixed: walking moves through them), the eye's position in it in double, wrapped to 1024 m
        // (every lattice cell divides it); and the air temperature at the eye — sea-level climate by
        // latitude (-18 + 45 cos^1.5, ~27 C at the equator, ~9 at 45, ~-12 at 75), a season swing of
        // 0.25 x |lat| (at most 15 C) following the Sun's declination in that hemisphere, 6.5 C per km of altitude.
        const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
        const double lat = std::asin(std::clamp(up.z, -1.0, 1.0)), lon = std::atan2(up.y, up.x);
        const double q = glm::radians(0.25);
        const double latR = std::round(lat / q) * q, lonR = std::round(lon / q) * q;
        const glm::dvec3 U0(std::cos(latR) * std::cos(lonR), std::cos(latR) * std::sin(lonR), std::sin(latR));
        const glm::dvec3 E0 = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), U0));
        const glm::dvec3 N0 = glm::cross(U0, E0);
        const float ground = (terrainFrameMapped && (debugDisableMask & 1024u) == 0) ? terrainFrameMapped[1] : obsTerrainH;
        const double eyeAsl = std::max((double)ground + 2.0, (double)obsHeightOffset);
        const glm::dvec3 eye = up * (6371000.0 + eyeAsl);
        auto wrap = [](double v) { v = std::fmod(v, 1024.0); return (float)(v < 0.0 ? v + 1024.0 : v); };
        p.rainE = glm::vec4(glm::vec3(E0), wrap(glm::dot(eye, E0)));
        p.rainN = glm::vec4(glm::vec3(N0), wrap(glm::dot(eye, N0)));
        p.rainU = glm::vec4(glm::vec3(U0), wrap(glm::dot(eye, U0)));
        const double latD = glm::degrees(lat);
        const double sunDec = std::asin(std::clamp((double)glm::normalize(sunDirECI).z, -1.0, 1.0));
        const double season = (sunDec / glm::radians(23.44)) * (latD >= 0.0 ? 1.0 : -1.0);   // +1 local midsummer
        // The season swing is 0.25 x |lat|, at most 15 C: 0.35 x |lat| (+-27 C at 77 deg) made the
        // Antarctic coast +13 C in its summer, rain under snow clouds and a rainbow (review 6).
        const double tC = -18.0 + 45.0 * std::pow(std::cos(lat), 1.5) + std::min(0.25 * std::abs(latD), 15.0) * season
                        - 0.0065 * eyeAsl;
        // y: sim time wrapped to 600 s in double (the drops' fall; a float time of day steps every 8 ms).
        // z "Snow wind" (x the flakes' drift: blizzards), w "Drop distance" (m: the lattice's last layer).
        // w (2026-10-06; was the old drop lattice's distance, unread): the precipitation SHAFTS' liquid share, from the
        // air 500 m over the ground under the eye (the march's liqR for the Sun and Moon). The beams' light on a shaft
        // (beamFinish) took the rain phase whatever the temperature: a "satbow" in Antarctic snow.
        const double tShaft = tC + 0.0065 * (eyeAsl - (double)ground - 500.0);
        const double xl = std::clamp((tShaft + 1.0) / 4.0, 0.0, 1.0);
        p.precip = glm::vec4((float)tC, (float)std::fmod(simSecInDay, 600.0), std::clamp(cv2SnowWind, 0.0f, 8.0f),
                             (float)(xl * xl * (3.0 - 2.0 * xl)));
        cv2EyeTempC = (float)tC;
        cv2SeaTempC = (float)(tC + 0.0065 * eyeAsl);
        cv2ShaftTempC = (float)tShaft;
        // The beams' light at the eye (SatelliteSim.cpp, from the cloud-light list) for the rain / snow particles.
        const float sunUpE = glm::dot(glm::vec3(p.sunE), glm::vec3(up));
        // The eye's display mapping of the beams' light, as beam_vol_warp.glsl bvDisplayE() (bvSiteScaleCpu).
        const float bEyeGain = std::max(cv2BeamLight, 0.0f);
        const float bEyeDisp = cv2BeamEyeIrr > 0.0f ? bEyeGain * cv2BeamEyeIrr * bvSiteScaleCpu(cv2BeamEyeIrr) : 0.0f;
        p.beamEye = glm::vec4(bEyeDisp,
                              1.0f - std::clamp((sunUpE + 0.2f) / 0.5f, 0.0f, 1.0f), 0.0f, 0.0f);
        p.beamEyeDir = glm::vec4(cv2BeamEyeDir, 0.0f);
        updateRainMotion(p);   // the rain particles' fall and wind (SatelliteSimRain.cpp)
    }
    const bool lowFloor = cv2RainAmount > 0.0f || p.fog.x > 0.0f || p.fog.w > 0.0f || p.fog2.w > 0.0f;   // they reach the ground
    p.shell = glm::vec4(lowFloor ? 0.0f : std::max(lo, 0.0f), hi, cv2DebugView == 11 ? 0.0f : (float)cv2DebugView,
                        cv2DetailLodStartM);
    // zw: cos/sin of the drift since last frame (the resolve turns a cloud point by it).
    p.extra = glm::vec4(cv2EdgeSharpness, cv2WeatherWarpKm * 1000.0f / (float)R, (float)cDD, (float)sDD);
    p.cover = glm::vec4(cv2CoverClear, std::max(cv2CoverFull, cv2CoverClear + 0.01f), (float)cD, (float)sD);
    p.form = glm::vec4(cv2Wobble, cv2Lean, cv2InteriorErosion, std::max(cv2ColumnEdge, 0.5f));
    // Full rate: from altitude every half-res pixel is marched every frame. The sparse 1-in-4
    // march relies on history, which a moving orbital camera keeps invalidating; the fallback was a
    // 1/8-resolution upsample (the "pixelated mess" from space). Up there a ray crosses only a thin
    // shell, so marching all of them is cheap.
    // ...but only while the view MOVES (pass 19): a still view's sparse march converges on the same
    // image through the history, at ~1/3 of the cost (storm views: 14 FPS overlooking anvils). Any
    // camera turn past a third of a half-res pixel, eye motion, zoom, time warp or history loss
    // switches back at once; sparse resumes after 8 still frames.
    {
        float dRot = 0.0f;
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r)
                dRot = std::max(dRot, std::abs(cpc.skyView[c][r] - cv2PrevSkyView[c][r]));
        const float pixAng = 2.0f * tanHalf / (float)std::max(cv2HalfH, 1u);
        const bool moving = !valid || dRot > 0.3f * pixAng || glm::length(eye - cv2PrevEye) > 1.0 ||
                            std::abs(simT - cv2PrevSimT) > 0.5 || std::abs(tanHalf - cv2PrevTanHalf) > 1e-5f;
        cv2StillFrames = moving ? 0 : std::min(cv2StillFrames + 1, 1000);
        // The eye's own motion as PARALLAX (full-res moving mode 2): its step over the nearest a cloud can be (from orbit
        // the height above the shell, else 20 km) in half-res pixels, + history loss and time warp. A turn or a zoom
        // reprojects exactly and keeps the sparse grid's history (full rate there blurred a 165 deg/s pan at 455 km,
        // issue 20261022_220214 shot 3).
        const double nearM = std::max(eyeH - (double)hi, 0.0) + 20000.0;
        const bool eyeMoving = !valid || glm::length(eye - cv2PrevEye) / nearM > 0.25 * pixAng ||
                               std::abs(simT - cv2PrevSimT) > 0.5;
        cv2EyeStillFrames = eyeMoving ? 0 : std::min(cv2EyeStillFrames + 1, 1000);
    }
    cv2FullRateNow = eyeH > (double)cv2FullRateAboveKm * 1000.0 &&
                     !(cv2SparseWhenStill > 0.5f && cv2StillFrames >= 8);
    // S9: full-res clouds march sparse always: 1 pixel in 4 of the full-res grid is the ray count of the half-res full
    // rate, which is what the rates below exist to buy. full_res_moving_mode 2 (an A/B, not the default) marches every
    // pixel where the half-res path would march at full rate (the EYE moving from altitude).
    if (cv2FullResActive())
        cv2FullRateNow = cv2FullResMovingMode > 1.5f && eyeH > (double)cv2FullRateAboveKm * 1000.0 && cv2EyeStillFrames < 8;
    // THE HQ PHOTO MARCHES EVERY PIXEL (2026-12-16, issue_20261215_192512). requestPhoto asks for the full rate by zeroing
    // full_rate_above_km and sparse_when_still, which the full-res grid's line above ignores (and with full_rate_above_km
    // at 0 the eye counts as "in orbit": after 8 quiet frames the grid went to sparse_block_orbit, one ray per 4 x 4
    // pixels at the reporter's settings). 48 photo frames were 3-12 rays a pixel, not 48. Up to kPhotoFullRatePixels of
    // cloud grid (1920x1009 at photo scale 2 is 7.7M); past it the photo keeps the 2 x 2 grid (a frame's march in one
    // dispatch must stay well under the driver's 2 s watchdog), never the larger blocks (stillBlock / orbitBlock below).
    constexpr uint64_t kPhotoFullRatePixels = 9000000ull;
    const bool photoNow = photoState != 0;
    if (photoNow && cv2FullResActive() && (uint64_t)cv2HalfW * (uint64_t)cv2HalfH <= kPhotoFullRatePixels)
        cv2FullRateNow = true;
    // "Half rate while moving": where it would run at full rate the march takes a checkerboard of the
    // half-res pixels, alternating each frame (every stale pixel's four neighbours are fresh: the
    // resolve's estimate for it), at about half the cost.
    // (Never on the full-res grid: neither the checkerboard nor the adaptive tiles were built for it — the tiles' full-rate
    // targets are half-res sized, and a pan at 455 km drew a stair-stepped frame of misplaced cloud, issue 20261022_220214
    // shot 3, once full_res_moving_mode 2 let the full-res grid reach full rate.)
    cv2HalfRateNow = cv2FullRateNow && cv2HalfRateMoving > 0.5f && !cv2FullResActive();
    // The adaptive rate ("dynamic sampling"): where the march would run at full rate because the view
    // moves, it runs the sparse grid (pass A) and only the tiles whose clouds show parallax, or whose
    // history comes from off screen, at full rate (pass B). A pan reprojects exactly: only the uncovered
    // edge goes full. Not with no history or in fast flight (> 150 m a frame: everything has parallax).
    {
        const uint32_t tiles = ((cv2HalfW + 31) / 32) * ((cv2HalfH + 31) / 32);
        cv2AdaptiveNow = cv2FullRateNow && !cv2HalfRateNow && cv2AdaptiveRate > 0.5f && valid && !cv2FullResActive() &&
                         glm::length(eye - cv2PrevEye) <= 150.0 && cv2MarchWg[0] == 16 && cv2MarchWg[1] == 16 &&
                         tiles <= kCv2MaxTiles && cv2TilesPipeline != VK_NULL_HANDLE;
        if (cv2AdaptiveNow)
            cv2FullRateNow = false;
    }
    // The sparse grid's block (2026-11-04, "sparse_block"): the full-res grid's sparse march takes one ray per K x K block a
    // frame (K 3: 1/9 of the pixels, 4: 1/16), the offsets rotating over K*K frames; the resolve rebuilds the rest from the
    // reprojected history. Every other rate, and the half-res grid, keep 2x2 (their tile passes are laid out for it).
    // A STILL view (2026-11-08, issue_20261108_172846 "Big laggy formation", "sparse_block_still" 3): once nothing has moved
    // for kStillBlockFrames (camera, eye, time warp; cv2StillFrames), 3x3. The history integrates the same pixels, 9 frames a
    // round instead of 4: the settled image is the 2x2 grid's within the A-vs-A floor at the report's shots (a little less
    // grain in a speckled deck). What 3x3 costs is motion error, so any turn or step goes back to 2x2 on that frame. It also turns the smooth tiles off (they are laid out for 2x2): a textured deck filling the
    // view (the report's sunset anvil: 82% of the 2x2 slots marched) takes 1/9 of the pixels instead of ~1/5.
    // The resolve then gives the pixels without a ray this frame 3 / (K^2 - 1) of their usual weight (gnd.z's fraction 0.25
    // marks the mode): a pixel's own rays keep the 2x2 grid's share of its mean against the interpolated estimate. At the
    // full weight the eight in-between frames blended that estimate in 2.7x as much and the settled image came out softer
    // (lobes' outlines, the deck's grain; from orbit every cumulus edge). Not from above full_rate_above_km (30 km): from
    // orbit a pixel spans a cumulus' edge and the settled 3x3 image lost the small puffs whatever the weight (900 km: 0.97-1.24
    // levels from 2x2 against an A-vs-A 0.53).
    constexpr int kStillBlockFrames = 64;
    bool stillBlock = false;
    {
        int blk = std::clamp((int)std::lround(cv2SparseBlock), 2, 4);
        const int blkStill = std::clamp((int)std::lround(cv2SparseBlockStill), 2, 4);
        if (cv2StillFrames >= kStillBlockFrames && cv2HistoryValid && blkStill > blk && eyeH < (double)cv2FullRateAboveKm * 1000.0)
        {
            blk = blkStill;
            stillBlock = true;
        }
        // FROM ORBIT (2026-11-09, issue_20261109_184851; "sparse_block_orbit" 3, 2 = off): above full_rate_above_km the
        // clouds are hundreds of km away, and what the history cannot reproject is small: the eye's step as parallax over
        // the nearest a cloud can be, and the noise volumes' slide under time warp (cv2.motion.x), each under a tenth of a
        // cloud-grid pixel a frame for kOrbitQuietFrames frames (real orbital speed and 1 min/s both pass, boosted flight
        // and 1 h/s do not). Then one ray per 3 x 3 block. The gate that kept the
        // still block below this height -- the settled 3 x 3 image lost its small puffs -- was the share of the
        // interpolated estimate: a pixel without a ray takes 1 / (K^2 - 1) of its 2 x 2 weight here (the resolve, gnd.z's
        // fraction 0.375), not the still block's 3 / (K^2 - 1), and the settled image is the 2 x 2's (issue shot 1: 0.6% of
        // the pixels past the A-vs-A floor's 0.02%, mean 1.6 levels against 0.6; at the full weight 8%, 2.4 levels).
        // NOT WHILE THE VIEW TURNS OR ZOOMS, and only 64 quiet frames after it last did (the matrix, 2026-11-10,
        // harness_runs/cloudsky/mx: with the block on through a 90 deg/s pan, 8 frames after a jump, every orbit cell's pan
        // read 0.3-0.7 levels further from its settled frame, signed +, i.e. softer -- the strip a pan uncovers takes nine
        // frames to fill instead of four, and each pixel's resampled history waits nine for a fresh ray -- and 60 frames
        // after a jump to 850 km the image was 1.9 levels from settled where the 2 x 2 grid is at 0.7). A turn keeps the
        // 2 x 2 grid's held pixel, as before.
        constexpr int kOrbitQuietFrames = 64;
        bool orbitBlock = false;
        bool orbitTurnCap = false;   // the turn budget's block: the accumulation cap follows the turn (below)
        {
            const int    blkOrbit = std::clamp((int)std::lround(cv2SparseBlockOrbit), 2, 4);
            const float  pixAngC  = 2.0f * tanHalf / (float)std::max(cv2HalfH, 1u);
            const double nearO    = std::max(eyeH - (double)hi, 0.0) + 20000.0;
            const double dSimO    = std::abs(simT - cv2PrevSimT);
            const double quietPx  = (glm::length(eye - cv2PrevEye) + std::abs((double)cv2WindMps * 0.7 * dSimO)) / (nearO * (double)pixAngC);
            float dRotO = 0.0f;
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r)
                    dRotO = std::max(dRotO, std::abs(cpc.skyView[c][r] - cv2PrevSkyView[c][r]));
            const bool   turning  = dRotO > 0.3f * pixAngC || std::abs(tanHalf - cv2PrevTanHalf) > 1e-5f;
            const bool   quiet    = valid && cv2HistoryValid && eyeH > (double)cv2FullRateAboveKm * 1000.0 && quietPx < 0.1 && !turning;
            // "sparse_block_orbit_moving" 1 (2026-11-10, the user's to judge from clips; default 0): the block also while the view
            // moves, turns or zooms, 8 frames after the history became valid. Softer in motion (above), ~-10 ms in boosted flight.
            const bool   moving   = cv2SparseBlockOrbitMoving > 0.5f && valid && cv2HistoryValid
                                    && eyeH > (double)cv2FullRateAboveKm * 1000.0;
            // THE TURN BUDGET (2026-11-22, issue_20261122_114811; "orbit_gate" 1, 0 = the gate above exactly). The gate above
            // counts FRAMES and any turn past 0.3 pixel a frame zeroes the count: in the first-person camera one mouse pixel
            // (1.9 cloud-grid pixels at a 46 deg field) cost the 2 x 2 grid for 64 frames, 3.7 s at the 17 fps it then ran
            // at (+13 ms a frame). Three kinds of motion, by what the history loses to them (measured at the issue's view,
            // qa/waves/20261122/evidence/c13, clouds.md "THE ORBIT BLOCK"):
            //  A TURN reprojects exactly. Up to orbit_turn_px_s cloud-grid pixels a second and orbit_turn_px_frame a frame
            //   the block stays on (the strip a turn uncovers takes nine frames to fill: its width is nine frames' turn).
            //   What a turn above that owes is counted in pixels and drains at the limit; past orbit_burst_px the block is
            //   off (the 2 x 2 grid's held pixel, as before) until the view has not turned for orbit_wait_frames frames
            //   and orbit_wait_s seconds. A nudge or a flick under the burst costs nothing.
            //  While it turns with the block on, the resolve's accumulation cap (cv2.samp.x) comes down to
            //   orbit_turn_accum: a pixel's own ray comes every ninth frame, and at the still cap (32: 3% of a ray) the
            //   eight Catmull-Rom resamples between them compounded over ~300 frames -- 0.6 levels softer than the 2 x 2
            //   grid after 2 s of a 2 deg/s turn at 60 fps; at 8 it is +0.04. One nudge does not bring it down (the load
            //   below: turning frames, forgotten over 32), and a still frame has the still cap: a pixel's age grows back by itself.
            //  A JUMP (no history), an eye step or a time-warp slide past the old tenth of a pixel a frame: the history is
            //   not this view's, and the Sun volume and the clipmap refill under it. orbit_jump_frames frames (64, the old
            //   count: frames after identical jumps are 1.4 to 3.2 levels from settled at +60, in two modes, whatever the
            //   block does; no shorter wait could be shown to be as good).
            //  A ZOOM resamples the history at another scale: orbit_zoom_frames frames and orbit_wait_s seconds (after a
            //   1.5x zoom in, 120 frames on: 16 frames' wait +0.11 levels against 48, 32 +0.04).
            if (cv2OrbitGate > 0.5f)
            {
                const bool   high  = eyeH > (double)cv2FullRateAboveKm * 1000.0;
                const bool   hist  = valid && cv2HistoryValid;
                double fro2 = 0.0;   // |R - R'|_F = 2 sqrt(2) sin(angle / 2)
                for (int c = 0; c < 3; ++c)
                    for (int r = 0; r < 3; ++r)
                    {
                        const double d = (double)cpc.skyView[c][r] - (double)cv2PrevSkyView[c][r];
                        fro2 += d * d;
                    }
                const double turnPx   = 2.0 * std::asin(std::min(1.0, std::sqrt(fro2 / 8.0))) / (double)pixAngC;
                const bool   turnNow  = turnPx > 0.3;   // (the old gate's "turning": under it the history resamples nearly in place)
                const bool   zoom     = std::abs(tanHalf - cv2PrevTanHalf) > 1e-5f;
                const double dtG      = std::clamp((double)skyTaaFrameDt, 0.0, 0.1);   // (a hitch is not a second of settling)
                const double waitS    = std::max((double)cv2OrbitWaitS, 0.0);
                const double lim      = std::min((double)cv2OrbitTurnPxS * dtG, (double)cv2OrbitTurnPxFrame);
                if (!hist || !high || quietPx >= 0.1)
                {
                    cv2OrbitSinceJumpFrames = 0;
                    cv2OrbitSinceJumpS = 0.0f;
                    cv2OrbitSinceZoomFrames = 100000;
                    cv2OrbitSinceZoomS = 1000.0f;
                    cv2OrbitDebtPx = 0.0f;
                    cv2OrbitOver = false;
                    cv2OrbitStillFrames = 0;
                    cv2OrbitStillS = 0.0f;
                    cv2OrbitTurnLoad = 0.0f;
                }
                else
                {
                    cv2OrbitSinceJumpFrames = std::min(cv2OrbitSinceJumpFrames + 1, 100000);
                    cv2OrbitSinceJumpS = std::min(cv2OrbitSinceJumpS + (float)dtG, 1000.0f);
                    cv2OrbitSinceZoomFrames = zoom ? 0 : std::min(cv2OrbitSinceZoomFrames + 1, 100000);
                    cv2OrbitSinceZoomS = zoom ? 0.0f : std::min(cv2OrbitSinceZoomS + (float)dtG, 1000.0f);
                    cv2OrbitDebtPx = (float)std::max((double)cv2OrbitDebtPx + turnPx - lim, 0.0);
                    if ((double)cv2OrbitDebtPx > (double)cv2OrbitBurstPx)
                        cv2OrbitOver = true;
                    cv2OrbitStillFrames = turnNow ? 0 : std::min(cv2OrbitStillFrames + 1, 100000);
                    cv2OrbitStillS = turnNow ? 0.0f : std::min(cv2OrbitStillS + (float)dtG, 1000.0f);
                    if (cv2OrbitOver && cv2OrbitStillFrames >= (int)std::lround(cv2OrbitWaitFrames) && (double)cv2OrbitStillS >= waitS)
                    {
                        cv2OrbitOver = false;
                        cv2OrbitDebtPx = 0.0f;
                    }
                    cv2OrbitTurnLoad = cv2OrbitTurnLoad * (1.0f - 1.0f / 32.0f) + (turnNow ? 1.0f : 0.0f);
                }
                cv2OrbitTurnPxNow = (float)turnPx;
                // The jump's wait in SECONDS too (2026-11-22, issues 20261122_213304 / _190752, "orbit_jump_s" 1): 64 frames
                // are 1.1 s at 60 fps but 3.8 s at the 17 fps the 2 x 2 grid then runs at, and a player climbing from orbit
                // (Q / E: 35-190 km a frame, each frame a jump) stops, looks, climbs again: the report's views were taken 17
                // and 40 frames after the last climb step, both on the 2 x 2 grid (58 / 66 ms; 41-44 / 49 on the block). Now
                // the block is back after orbit_jump_frames frames, or orbit_wait_frames frames and orbit_jump_s seconds if
                // that comes first: unchanged at 60 fps, 17 frames instead of 64 at 17 fps. The cost is the 3 x 3 grid's
                // slower convergence over the first seconds after the stop (clouds.md "THE ORBIT BLOCK'S GATE").
                const bool jumpWaited = cv2OrbitSinceJumpFrames >= (int)std::lround(cv2OrbitJumpFrames) ||
                                        (cv2OrbitJumpS > 0.0f && cv2OrbitSinceJumpS >= cv2OrbitJumpS &&
                                         cv2OrbitSinceJumpFrames >= (int)std::lround(cv2OrbitWaitFrames));
                const bool settled = hist && high && quietPx < 0.1 && !zoom && !cv2OrbitOver && jumpWaited &&
                                     cv2OrbitSinceZoomFrames >= (int)std::lround(cv2OrbitZoomFrames) &&
                                     (double)cv2OrbitSinceZoomS >= waitS;
                cv2OrbitQuietFrames = (hist && high) ? std::min(cv2OrbitQuietFrames + 1, 1000) : 0;
                if (blkOrbit > blk && (settled || (moving && cv2OrbitQuietFrames >= 8))) { blk = blkOrbit; orbitBlock = true; stillBlock = false; }
                orbitTurnCap = settled && turnNow;   // (only on a turning frame: once still, a pixel's age grows back by itself)
            }
            else
            {
            cv2OrbitQuietFrames = (quiet || moving) ? std::min(cv2OrbitQuietFrames + 1, 1000) : 0;
            if (blkOrbit > blk && cv2OrbitQuietFrames >= (moving ? 8 : kOrbitQuietFrames)) { blk = blkOrbit; orbitBlock = true; stillBlock = false; }
            }
        }
        if (photoNow) blk = 2;   // (an HQ photo past the full-rate size: the 2 x 2 grid, see kPhotoFullRatePixels)
        cv2SparseBlockNow = (cv2FullResActive() && !cv2FullRateNow && !cv2HalfRateNow && !cv2AdaptiveNow) ? (uint32_t)blk : 2u;
        stillBlock = stillBlock && cv2SparseBlockNow > 2;
        orbitBlock = orbitBlock && cv2SparseBlockNow > 2;
        cv2OrbitBlockNow = orbitBlock;
        // The turning block's accumulation cap (above): from the still cap at a load of 2 turning frames to
        // orbit_turn_accum at 8, in octaves; on turning frames only.
        cv2OrbitAccumNow = p.samp.x;
        if (orbitBlock && orbitTurnCap && cv2OrbitTurnAccum > 0.0f && p.samp.x > cv2OrbitTurnAccum)
        {
            const float k = std::clamp((cv2OrbitTurnLoad - 2.0f) / 6.0f, 0.0f, 1.0f);
            p.samp.x = p.samp.x * std::pow(cv2OrbitTurnAccum / p.samp.x, k);
            cv2OrbitAccumNow = p.samp.x;
        }
    }
    // Smooth tiles (2026-10-25): with full-res clouds on the sparse grid, the tiles whose last resolved frame is smooth are
    // marched at a quarter of its density (cloud_v2_tiles.comp). Needs a history (it is classified from it), the 16x16
    // workgroups (a tile is one), and the tile list's capacity (4096 tiles: 2048x2048 of cloud grid).
    {
        // ...and only once the history has settled after the eye last moved (2026-10-27, issue 20261027_004019): a fast
        // flight replaces the history with the quarter grid's tent, which reads SMOOTH everywhere, and those tiles were then
        // marched at a quarter of the density from a history without their detail: 64-px squares of the quarter lattice's
        // dots, greyer than their neighbours and missing the cirrus streaks, for ~1.5 s after the eye stopped. At the still
        // history weight (~0.05) 64 frames leave ~4% of the old history.
        // While the eye moves (smooth_moving > 0, 2026-11-04): on, at the threshold x smooth_moving (0.5 = 15 levels), and
        // in fast flight too. Without it a moving view marched every slot of the sparse grid: 360k rays a frame instead of
        // ~220k at the anvil of issue 20261104_111947 (1600x900), the whole "moving costs more rays" of perf.md. The
        // 004019 squares do not come back (its trail end and the 100 frames after it: 0.12-0.14 levels off settled).
        constexpr int kSmoothSettleFrames = 64;
        const uint32_t qTiles = ((cv2QuarterW + 15) / 16) * ((cv2QuarterH + 15) / 16);
        const bool smoothMoving = cv2SmoothMoving > 0.0f;
        cv2SmoothNow = cv2SmoothTiles > 0.5f && cv2SparseBlockNow == 2 && cv2FullResActive() && !cv2FullRateNow && !cv2AdaptiveNow && !cv2HalfRateNow &&
                       (cv2EyeStillFrames >= kSmoothSettleFrames || smoothMoving) &&
                       valid && cv2HistoryValid && (glm::length(eye - cv2PrevEye) <= 150.0 || smoothMoving) && cv2MarchWg[0] == 16 &&
                       cv2MarchWg[1] == 16 && qTiles <= kCv2MaxTiles && cv2TilesSmoothPipeline != VK_NULL_HANDLE &&
                       cv2TilesFillPipeline != VK_NULL_HANDLE;
    }
    p.misc2.w = std::max(cv2AdaptiveParallaxPx, 0.05f);
    {
        const double move = glm::length(eye - cv2PrevEye);
        // 2 = whenever the eye moves (> 2 m a frame), boost or not (and how the harness, which holds no keys, tests it).
        cv2FastLodNow = cv2FastFlightLod > 0.5f && valid &&
                        (((boostHeldNow || cv2FastFlightLod > 1.5f) && move > 2.0) || move > 150.0);
        if (cv2FastLodNow)
        {
            p.light.y = std::min(p.light.y, 2.0f);
            p.march.x *= 1.5f;
        }
    }
    p.misc = glm::vec4(std::round(std::clamp(cv2MaxIters * (cv2FastLodNow ? 0.6f : 1.0f), 32.0f, 1024.0f)), cv2MoonGain,
                       cv2AdaptiveNow ? 3.0f : cv2HalfRateNow ? 2.0f : (cv2FullRateNow ? 1.0f : 0.0f), cv2MidAmount);
    // S9: the cloud grid (the march no longer takes it from the scene depth's size, which stays half res).
    // anvil3.zw (2026-10-23, the perf pass): an upper bound of the low field's top (cv2FieldLow's topMax, before the
    // storm cumulus target and the ground's lift) over every weather type, at the tropopause factor's two ends (0.8 at
    // the poles, 1.35 in the tropics; cv2Tropo). The bound per type mix is linear in the factor (the cumulus cap
    // min(T, cuT) taken as cuT), so the maximum over types is convex in it and lies under the chord between the ends:
    // the shader interpolates. + 100 m for the sampling of the type axis. Lets samples in the cirrus / anvil band skip
    // the low field's reads (an early out), with the same result.
    float lowTopB[2] = {0.0f, 0.0f};
    {
        const float trE[2] = {0.8f, 1.35f};
        auto sstep = [](float a, float b, float x) { float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
        for (int e = 0; e < 2; ++e)
        {
            const float tr = trE[e];
            const GpuCloudV2Type &cu = cv2Types[2];
            const float cuT = cu.alt.x + (cu.alt.y - cu.alt.x) * tr;
            float m = 0.0f;
            for (int k = 0; k <= 4096; ++k)
            {
                const float g = (float)k / 4096.0f;
                const float fi = g * (float)(kCloudV2Types - 1);
                const int i0 = std::min((int)fi, kCloudV2Types - 2);
                const float fr = fi - (float)i0;
                const glm::vec4 alt = glm::mix(cv2Types[i0].alt, cv2Types[i0 + 1].alt, fr);
                const float lookZ = glm::mix(cv2Types[i0].look.z, cv2Types[i0 + 1].look.z, fr);
                // (+ "Natural cloud bases": what cv2NatLevel lifts a cloud by, at most.)
                const float nat = std::clamp(cv2NatBases, 0.0f, 1.0f) * 68.0f * lookZ;
                const float T = alt.x + (alt.y - alt.x) * tr + std::max(1.0f - lookZ, 0.0f) * 3500.0f + nat;
                const float wMap = sstep(0.8f, 0.95f, g);
                m = std::max(m, T * (1.0f - wMap) + wMap * std::max(cuT, 0.0f));
            }
            float altWMax = 0.0f;
            for (int i = 0; i < kCloudV2Types; ++i) altWMax = std::max(altWMax, cv2Types[i].alt.w);
            // + cv2BaseTopShift's rise: half the condensation level's (<= 1800 m x "LCL") + 0.7 x the regional spread's
            lowTopB[e] = m + 100.0f + 900.0f * std::clamp(cv2BaseLcl, 0.0f, 2.0f) + 0.7f * 1.5f * altWMax * std::clamp(cv2BaseRegional, 0.0f, 2.0f);
        }
    }
    p.anvil3 = glm::vec4(std::clamp(cv2AnvilPuff, 0.0f, 2.0f), std::clamp(cv2AnvilLiftM, 0.0f, 3000.0f), lowTopB[0], lowTopB[1]);
    p.perf = glm::vec4(std::clamp(std::round(cv2NearCirrusStride), 1.0f, 4.0f), 12.0f,
                       std::clamp(std::round(cv2GodrayReads), 2.0f, 8.0f),
                       cv2SmoothNow ? std::clamp(cv2SmoothTileThresh * (cv2EyeStillFrames >= 64 ? 1.0f : std::clamp(cv2SmoothMoving, 0.05f, 2.0f)), 0.5f, 64.0f) / 255.0f : 0.0f);   // (moving: x smooth_moving)   // "Near cirrus stride", "God ray reads", smooth tiles
    // The aerial-perspective volume: x is set to 1 in the mirrored copy by recordCloudsV2 once it is dispatched this frame.
    p.skyAp = glm::vec4(0.0f, 200.0f, std::sin(glm::radians(std::clamp(cv2SkyApBandDeg, 0.0f, 20.0f))),
                        std::clamp(cv2SkyApBandSteps, 1.0f, 16.0f));
    p.ms = glm::vec4(cv2MsModel > 0.5f ? 1.0f : 0.0f, std::clamp(cv2MsDiffG, 0.0f, 0.95f),
                     std::clamp(cv2MsDiffGain, 0.0f, 4.0f), std::clamp(cv2MsBackM, 50.0f, 4000.0f));
    p.amb = glm::vec4(cv2SkyLightModel > 0.5f ? 1.0f : 0.0f, std::clamp(cv2SkyLightGain, 0.0f, 4.0f),
                      std::clamp(cv2SkyGroundAlbedo, 0.0f, 1.0f), cv2SkyMs > 0.5f ? 1.0f : 0.0f);
    p.tone = glm::vec4(cv2Tonemap > 0.5f ? 1.0f : 0.0f, std::clamp(cv2ToneSat, 0.0f, 2.0f),
                       std::clamp(cv2ToneContrast, 0.5f, 2.0f), std::clamp(cv2ToneRange, 0.5f, 2.0f));
    p.gnd = glm::vec4((cv2GroundOvercast > 0.5f && cv2SkyMs > 0.5f) ? 1.0f : 0.0f, std::clamp(wildfireSmokeSpectral, 0.0f, 2.0f),
                      0.0f, 0.0f);   // (y: the wildfire smoke's Angstrom scale, smoke.glsl smokeSpecK)
    // The droplet phase: x the droplet size (0 = off; needs the Mie table and the diffuse field), y the sea-level air
    // temperature under the eye (the rain block's climate), z 1 / the table's rows (both halves), w the field's gain.
    p.micro = glm::vec4((cv2DropletPhase > 0.5f && cv2MsModel > 0.5f && cv2MieReff.size() > 1) ? std::clamp(cv2DropletSize, 0.5f, 2.0f) : 0.0f,
                        cv2SeaTempC, 0.5f / (float)std::max<size_t>(cv2MieReff.size(), 1),
                        std::clamp(cv2DropletMsGain, 0.0f, 4.0f) * std::clamp(cv2MsDiffGain, 0.0f, 4.0f));
    // (z: "Cumulus tower spread", 2026-11-05: packed into shade's spare components, not a new member; a new vec4 once killed
    // the boot at rain_particles.vert's pipeline. clouds.md "Cumulus envelope".)
    // (2026-11-23, step 4 of the lighting audit; written to grain.y below): the city light from below's scale (cloud_v2_march.comp "CITY LIGHT FROM
    // BELOW"): 3 / its value at a thick deck's base seen from below (e^0 + ms.z x cv2DiffuseField(0, 20, 1, -1, ms.y, 1):
    // keep in step). x 3: at issue_20261123_192207 (cumulus seen side-on from the ground) the clouds' mean level matches the
    // old flat term's (12.1 display levels; x 1 gave 7.2, x 2 11.1, x 3 13.9, x 4 16.4).
    float cityK = 1.0f;
    {
        const double g = p.ms.y, f = g * g, gp = g / (1.0 + g), ts = (1.0 - f) * 20.0;
        const double C1 = (5.0 - std::exp(-ts)) / ((1.0 - gp) * ts + 4.0 / 3.0);
        const double I1 = C1 - 3.0, I0 = 5.0 - (2.0 / 3.0) * C1 - 3.0;
        const double D = 1.6 * std::max(I0 - 0.3 * g * I1, 0.0);
        cityK = (float)(3.0 / (1.0 + (double)p.ms.z * D));
    }
    p.shade = glm::vec4(std::clamp(cv2SkyLightHue, 0.0f, 1.0f), std::clamp(cv2MsSideEscape, 0.0f, 0.4f),
                        std::clamp(cv2CuEnvTowers, 0.0f, 0.9f), 0.0f);
    {   // w: the sea's cloud reflection (cloud_v2_searefl.comp), 0 = not run this frame, else 1 + 2 x the region it writes
        // + 4 x its history valid (it ran last frame into the other region). Not with the far layer (it owns the image
        // then), from above 30 km (the reflected clouds are the ones under the eye), or with clouds v2 off.
        const bool on = cv2SeaReflMarch > 0.5f && cv2SeaReflPipeline && cv2ResolvePipeline && !cloudsV2Off()
                        && cloudFarBlend() <= 0.0f && eyeH < 30000.0;
        if (on) cv2SeaReflRegion ^= 1u;
        cv2SeaReflMode = on ? 1.0f + 2.0f * (float)cv2SeaReflRegion + (cv2SeaReflRanLast ? 4.0f : 0.0f) : 0.0f;
        cv2SeaReflRanLast = on;
        p.shade.w = cv2SeaReflMode;
    }
    // Fibrous cirrus (cirrus-hurr, 2026-11-05). (z / w and ciHu2.x: the hurricane CDO plate's top, retired 2026-11-08 with the plate.)
    // z / w: the land mirrored in water (water_land.comp): its strength this frame (0 = not run), the highest land about (m).
    waterLandNow_ = waterLandStrengthNow(eyeH);
    if (waterLandNow_ > 0.0f && !ensureWaterLand(ctx))
        waterLandNow_ = 0.0f;
    p.ciHu  = glm::vec4(std::clamp(cv2CirrusFibres, 0.0f, 2.0f), std::clamp(cv2CirrusHooks, 0.0f, 2.0f), waterLandNow_,
                        waterLandNow_ > 0.0f ? waterLandTopM() : 0.0f);
    p.ciHu2 = glm::vec4((float)skyApCols(), std::clamp(cv2CuCore, 0.0f, 1.0f), std::clamp(cv2CuBubbleWarp, 0.0f, 400.0f), std::clamp(cv2CuHeadWidth, 0.0f, 1.0f));
    // Shallow cumulus heaps (2026-11-08, pucks; clouds_v2.glsl cv2LowA).
    p.pucks = glm::vec4(std::clamp(cv2CuHeaps, 0.0f, 1.0f), std::clamp(cv2CuHeapDepth, 0.0f, 2.0f),
                        std::clamp(cv2CuCluster, 0.0f, 1.0f), std::clamp(cv2NatBases, 0.0f, 1.0f));   // z (2026-12-29): clustering, w: natural bases
    // A hurricane's CDO sheet and eyewall (2026-11-08, hurricane; clouds_v2.glsl cv2CdoShare, cv2LowA "THE EYEWALL").
    p.hurricane = glm::vec4(std::clamp(cv2HurrSheetSwirl, 0.0f, 1.0f), std::clamp(cv2HurrEyewall, 0.0f, 1.0f),
                            std::clamp(cv2HurrFill, 0.0f, 1.0f), std::clamp(cv2HurrSmooth, 0.0f, 1.0f));
    // The ice crystals' traced halo table (2026-11-10, optics; cv2_optics.glsl cv2IceOptics): off without the asset.
    p.optics = glm::vec4((cv2IceOpticsLoaded && cv2IceOpticsTable > 0.5f) ? 1.0f : 0.0f, std::clamp(cv2IceOpticsParry, 0.0f, 1.0f),
                         std::clamp(cv2IceOpticsColumns, 0.0f, 1.0f), std::clamp(cv2SkyLightDepth, 0.0f, 1.0f));   // w: the sky's light by the cloud's depth
    // x: cdcBaseBand, y: city light scale, z: Phase 6 Low-tier fast-cadence flag for cloud_v2_lightning (STV/cv2Vt), w: spare
    p.grain = glm::vec4(cv2CdcBaseBand > 0.5f ? 1.0f : 0.0f, cityK, (graphicsPreset == GraphicsPreset::Low) ? 1.0f : 0.0f, std::clamp(cv2SkyLightThrough, 0.0f, 1.0f));
    // THE CYCLONE FLOW MAP (2026-11-10, flowmaps; clouds_v2.glsl cv2CycFlowAt, cloud_v2_resolve.comp): its parameters, and
    // for the resolve's reprojection the cyclone the eye is deepest in (its axis, Earth-fixed; the read turn per frame at
    // the RMW, the shader scales it by the profile; the storm lock's shift per frame in Earth axes, as windShift above).
    p.flowA = glm::vec4(0.0f);
    p.flowB = glm::vec4(0.0f);
    p.flowC = glm::vec4(0.0f);
    // w: the cyclones whose reach meets the view's cap (the eye's horizon + 6 deg): the march's early-out when none.
    // THE TIME-LAPSE FADE: a turn the frame rate cannot resolve is not shown -- past ~2 deg of turn a frame at the RMW
    // (1 h/s gives ~10) the rate fades toward 0 (the storm lock stays), smoothed over ~10 frames so the texture unwinds
    // gently once at a time-scale change instead of strobing at every frame.
    int inView = 0;
    double rateMax = 0.0;
    if (cv2HurrRotation > 0.0f && stormObjects)
    {
        const double capR = std::acos(std::clamp(R / (R + std::max(eyeH, 0.0)), -1.0, 1.0)) + glm::radians(6.0);
        for (const FlowVortex &c : cv2FlowVortices)   // (cyclones and the supercells' mesocyclones, updateStorms)
        {
            const double dist = std::acos(std::clamp(glm::dot(c.earth, up), -1.0, 1.0));
            if (dist < capR + (double)std::max(c.outer, 1000.0f) / R)
            {
                ++inView;
                rateMax = std::max(rateMax, (double)cv2HurrRotation * (double)std::max(c.vmax, 5.0f) / std::max((double)c.rmw, 1000.0));
            }
        }
    }
    {
        const double turnDeg = glm::degrees(rateMax * std::abs(dSimT));
        const float target = 1.0f - (float)glm::smoothstep(2.0, 8.0, turnDeg);
        cv2FlowFadeS = glm::mix(cv2FlowFadeS, target, 0.1f);
    }
    const float rotK = std::clamp(cv2HurrRotation, 0.0f, 2.0f) * cv2FlowFadeS;
    p.flowP = glm::vec4(rotK, 6.2831853f * std::clamp(cv2HurrFlowTurns, 0.05f, 3.0f),
                        std::clamp(cv2HurrFlowBlend, 0.02f, 0.45f), (float)inView);
    if (inView > 0)
    {
        const FlowVortex *pick = nullptr;
        double bestIn = 0.0;
        for (const FlowVortex &c : cv2FlowVortices)
        {
            const double dist = std::acos(std::clamp(glm::dot(c.earth, up), -1.0, 1.0)) * R;
            const double in = (double)c.outer - dist;
            if (in > bestIn) { bestIn = in; pick = &c; }
        }
        if (pick)
        {
            const FlowVortex &c = *pick;
            const double rmw  = std::max((double)c.rmw, 1000.0);
            const double rate = (double)rotK * (double)std::max(c.vmax, 5.0f) / rmw;   // (faded: the turn shown)
            const double rateU = (double)cv2HurrRotation * (double)std::max(c.vmax, 5.0f) / rmw;   // (the window's, as uploaded)
            const double P    = std::clamp(6.2831853 * (double)std::max(cv2HurrFlowTurns, 0.05f) / std::max(rateU, 1e-9), 300.0, 7200.0);
            const glm::dvec3 a = c.map;
            const double cl = std::max(std::hypot(a.x, a.y), 1e-3);
            const glm::dvec3 vM = rotD(c.vEarth, cD, sD);
            const glm::dvec3 vMap = vM + (double)cloudDriftRate * glm::dvec3(-a.y, a.x, 0.0) * R;   // (as SatelliteSimWeather.cpp's e.zw)
            const double lockK = std::min(1.0, 0.25 * (double)std::max(c.outer, 1000.0f) / std::max(glm::length(vMap) * P, 1.0));
            const glm::dvec3 shiftE = rotD(vMap * (lockK * dSimT), std::cos(-cv2PrevDrift), std::sin(-cv2PrevDrift));
            p.flowA = glm::vec4(glm::vec3(c.earth), (float)(-(double)c.hemi * rate * dSimT));
            p.flowB = glm::vec4(glm::vec3(shiftE), (float)rmw);
            p.flowC = glm::vec4(glm::vec3(eye), std::max(c.outer, 1000.0f));
        }
    }
    // (2026-11-10, storms) the moat round a storm and the cumulus inside one (clouds_v2.glsl cv2StormGeom / cv2LowA / cv2Field).
    p.stormsA = glm::vec4(stormObjects ? std::max(stormMoat, 0.0f) : 0.0f, std::clamp(stormMoatWidthKm, 0.0f, 60.0f) * 1000.0f,
                          std::clamp(stormMoatFeather, 0.0f, 1.0f), std::clamp(stormMoatFrequency, 0.0f, 1.0f));
    p.stormsB = glm::vec4(std::clamp(stormTowerHeight, 0.2f, 1.0f), std::clamp(stormFullness, 0.0f, 1.0f),
                          std::clamp(stormOverhang, 0.0f, 1.0f), std::clamp(stormPuffiness, 0.0f, 2.0f));
    p.hurrperf = glm::vec4(std::clamp(cv2DeepLightT, 0.0f, 0.5f), std::clamp(cv2OpacityStopT, 0.0f, 0.2f), 0.0f, 0.0f);
    // (2026-11-11, hurrlook) "Hurricane eye cloud" (clouds_v2.glsl cv2LowA "THE EYE AS A BOWL").
    p.hurrlook = glm::vec4(std::clamp(cv2HurrEyeCloud, 0.0f, 1.0f), std::clamp(cv2CuShreds, 0.0f, 2.0f),
                           0.3f + 0.5f * std::clamp(cv2CuShreds - 1.0f, 0.0f, 1.0f),
                           std::clamp(cv2AsVeil, 0.0f, 1.0f));   // y: cumulus shreds (cv2FieldLow), z: the strength e under which a cell is weak (wispE); w: altostratus veil (cv2MidSigma)
    // (2026-11-12, storms) "Storm billow lobes" (clouds_v2.glsl cv2FieldLow).
    // y (2026-11-23, wave c31) "Lightning rate: heavy rain" (cloud_v2_lightning.comp lattice 2; only that pass reads it).
    p.storms2 = glm::vec4(std::clamp(stormBillowLobes, 0.0f, 4.0f), std::max(cv2LightningRainRate, 0.0f), 0.0f, 0.0f);
    p.cloudflip = glm::vec4(std::clamp(cv2ZeroCoverFade, 0.0f, 0.5f), 0.75f, 2.7f, 0.0f);   // (clouds_v2.glsl cv2ZeroCoverLift)
    // Vertical variation (vertical, 2026-11-05): cv2BaseShift's strengths, mid-level wisps (w spare: "Fractus" removed 2026-11-18).
    p.vert  = glm::vec4(std::clamp(cv2BaseLcl, 0.0f, 2.0f), std::clamp(cv2BaseCellM, 0.0f, 400.0f),
                        std::clamp(cv2BaseRegional, 0.0f, 2.0f), 0.0f);
    {
        // yzw: the wisps' own anchor, on anchorMid's period with the drifted frame's z squeezed x0.4 (cv2MidSigma). The squeeze
        // is a fixed linear map of the WORLD position (z is the Earth's axis, which the drift turns about), so it is reduced here
        // in double like every anchor; squeezing the eye-relative offset in the shader centred it on the eye, and the wisps
        // slid as the eye moved (issue 20261105_084815).
        const double mp = std::clamp((double)cv2MidPeriodM, 500.0, 60000.0);
        glm::dvec3 a = (sea + windDir * ((double)cv2WindMps * simT)) / mp;
        a.z *= 0.4;
        p.vert2 = glm::vec4(std::clamp(cv2MidWisps, 0.0f, 2.0f), (float)fracPos(a.x), (float)fracPos(a.y), (float)fracPos(a.z));
    }
    // Orographic clouds: the lee-wave lenses in the mid layer and the low cloud parting round massifs (clouds_v2.glsl
    // cv2OroField, 2026-11-06; until then a lens object, cv2OroSigma). The ridge wind: "Ridge wind (m/s)" (0 = 20) from "Ridge wind
    // from" (deg; -1 = by the eye's latitude: the trades (from the east) within 25 deg, the westerlies outside). Lenses are
    // local, so one wind for the view. Its lee wavelength 2 pi U / N (N = 0.01 /s); faster wind lifts a parcel further
    // (the dryness x 1.25 .. 0.85 over 8-25 m/s). The regional moisture phase turns over every ~3 sim days.
    {
        const glm::dvec3 eyeDir = up;
        const float latDeg = (float)glm::degrees(std::asin(std::clamp(eyeDir.z, -1.0, 1.0)));
        const float spd = cv2OroWindMps > 0.0f ? std::clamp(cv2OroWindMps, 1.0f, 40.0f) : 20.0f;
        const float fromDeg = cv2OroWindDirDeg >= 0.0f ? cv2OroWindDirDeg : (std::fabs(latDeg) < 25.0f ? 90.0f : 270.0f);
        const float fr = glm::radians(fromDeg);
        const float lam = 6.2832f * spd / 0.01f;
        const float sx = std::clamp((spd - 8.0f) / 17.0f, 0.0f, 1.0f);
        const float dryK = 1.25f + (0.85f - 1.25f) * sx * sx * (3.0f - 2.0f * sx);
        const double days = (double)simDayJ2000 + simSecInDay / 86400.0;
        p.oro0 = glm::vec4(std::clamp(cv2OroAmount, 0.0f, 2.0f), lam, -std::sin(fr), -std::cos(fr));
        p.oro1 = glm::vec4(std::clamp(cv2OroMoist, 0.0f, 1.0f), dryK, (float)std::fmod(days * 2.1, 6.2832), (float)std::fmod(days * 1.7, 6.2832));
    }
    // Storms through the cumulus field (cv2StormGeom / cv2FieldLow, clouds_v2.glsl).
    p.stormU = glm::vec4(stormModelU(), std::max(cv2StormUnifiedScaleM, 200.0f),
                         std::max(cv2StormUnifiedRampM, 20.0f), std::max(cv2StormUnifiedLobes, 0.0f));
    p.cu3 = glm::vec4(std::clamp(cv2CuTurrets, 0.0f, 2.0f), std::clamp(cv2CuTurretStretch, 0.0f, 0.8f),
                      std::clamp(cv2CuTurretLean, 0.0f, 6.0f), std::clamp(cv2CuTurretSkew, 0.0f, 3.0f));
    p.cu4 = glm::vec4(std::clamp(cv2CuBody, 0.0f, 4.0f), std::clamp(cv2CuEdge, 0.5f, 8.0f),
                      std::clamp(cv2CuShowerCells, 0.0f, 1.0f), std::clamp(cv2CuShowerCores, 0.0f, 1.0f));
    p.cu5 = glm::vec4(std::clamp(cv2CuBubbles, 0.0f, 4.0f), std::clamp(cv2CuBubbleGain, 0.1f, 3.0f),
                      std::clamp(cv2CuBubbleFine, 0.0f, 3.0f),
                      std::round(std::clamp(cv2CuBubbleSize, 0.0f, 1.0f) * 1000.0f) + std::clamp(cv2CuBubbleBase, 0.0f, 0.999f));
    {   // Storms in the cumulus look (storm3): the anvil fibres' along-wind period divides the equator (no seam).
        const float nAlong = std::max(1.0f, std::round(2.0f * 3.14159265f * 6371.0f / std::max(cv2AnvilFibreAlongKm, 2.0f)));
        p.storm3a = glm::vec4(std::clamp(cv2AnvilFibres, 0.0f, 2.0f), nAlong / (2.0f * 3.14159265f),
                              1.0f / std::max(cv2AnvilFibreAcrossM, 100.0f), std::clamp(cv2StormBubbles, 0.0f, 2.0f));
        p.storm3b = glm::vec4(std::clamp(cv2AnvilErosion, 0.0f, 1.0f), std::clamp(cv2AnvilLidLobes, 0.0f, 1.0f),
                              std::clamp(cv2AnvilUnderLobes, 0.0f, 1.5f), 0.0f);
    }
    skyApRanThisFrame = false;
    skyApLimbRanThisFrame = false;
    p.grid = glm::vec4((float)cv2HalfW, (float)cv2HalfH, cv2FullResActive() ? 1.0f : 0.0f, cv2FullResActive() ? 1.0f : 0.0f);
    // Full-res clouds in motion from altitude (full_res_moving_mode; 2026-10-22, issues 20261022_210358 / _220214): 0 the
    // sparse rotation (default), 1 the sample held at one pixel of each 2x2 block, 2 full rate (above). Modes 1-2 were the
    // workaround for flicker and lost far cloud masses in motion whose cause was the march's half-res scene depth (one row
    // parity of rays clipped short near the limb, fixed in cloud_v2_march.comp); since that fix mode 0 matches mode 2
    // (flicker 0.79 vs 0.93%, far band within ~1 level of settled) at 1-6 ms less (harness_runs/rc1022g).
    // MODE 1 IS THE DEFAULT, at any height (2026-11-07, tools/harness/artifacts.py on the reports' own flights at 30 fps): in
    // motion the history is replaced within a few frames, and the 2x2 rotation -- each frame's fresh ray at another pixel of
    // its block -- crawled over every cloud as flicker and 2-px blocks (the ITCZ flight: pixels reversing by > 12 levels
    // 0.95 -> 0.23 %, block excess 0.22 -> 0.13 levels, lag equal; the 650-km flight unchanged: no far masses lost; the
    // march's cost the same, 33.1 vs 33.3 ms). Held, a moving view is the half-res grid's, steady.
    // (Not the orbit block: it runs only while the history holds -- a turn or 1 min/s from orbit counts as "moving" for
    // cv2StillFrames but replaces nothing -- and held at one pixel of each 3x3 it would be a third-resolution image.)
    cv2FullResHeldNow = cv2FullResActive() && cv2FullResMovingMode > 0.5f && cv2FullResMovingMode < 1.5f && !cv2FullRateNow &&
                        cv2StillFrames < 8 && !cv2OrbitBlockNow;
    {
        // The block's offsets, one per frame over K*K frames: for 2x2 the ordered (diagonal first) cycle of before; for 3x3 a
        // Latin-square order (each run of three covers every row and column); for 4x4 the Bayer matrix's order.
        static const int kOff3[9][2] = {{0, 0}, {1, 2}, {2, 1}, {0, 1}, {1, 0}, {2, 2}, {0, 2}, {1, 1}, {2, 0}};
        static const int kOff4[16][2] = {{0, 0}, {2, 2}, {2, 0}, {0, 2}, {1, 1}, {3, 3}, {3, 1}, {1, 3},
                                         {1, 0}, {3, 2}, {3, 0}, {1, 2}, {0, 1}, {2, 3}, {2, 1}, {0, 3}};
        if (cv2SparseBlockNow == 3) { const int *o3 = kOff3[cv2Frame % 9u]; p.frame.z = (float)o3[0]; p.frame.w = (float)o3[1]; }
        if (cv2SparseBlockNow == 4) { const int *o4 = kOff4[cv2Frame % 16u]; p.frame.z = (float)o4[0]; p.frame.w = (float)o4[1]; }
        // (the resolve rounds K; the fraction = the mode: 0.25 the still block, 0.375 the orbit block)
        p.gnd.z = (float)cv2SparseBlockNow + (cv2OrbitBlockNow ? 0.375f : stillBlock ? 0.25f : 0.0f);
        p.gnd.w = std::clamp(cv2HistDepthTest, 0.0f, 1.0f);   // the resolve's depth-consistent history (0 = off)
    }
    if (cv2FullResHeldNow)
        p.frame.z = p.frame.w = 0.0f;
    std::memcpy(cv2ParamsMapped, &p, sizeof(p));

    // This frame becomes the next frame's "previous".
    {
        cv2PrevSkyView = cpc.skyView;
        cv2PrevObsDir = glm::vec3(up);
        cv2PrevEye = eye;
        cv2PrevTanHalf = tanHalf;
        cv2PrevAspect = cpc.aspect;
        cv2PrevSimT = simT;
        cv2PrevDrift = drift;
        cv2SettingsHash = h;
        cv2FieldHash = hField;
        cv2HistoryValid = true;
        ++cv2Frame;
    }
    (void)ctx;
}

// The weather bake's push constants for one face (-1: all six) at one mip, at the current sim time.
// Two copies of the map advected over windows of P, offset by P/2, each weighted sin^2 of its own
// phase (0 at its reset, the two summing to 1): the flow-map double-phase trick (decision A).
SatelliteSim::GpuWeatherPC SatelliteSim::weatherEvoPC(int face, uint32_t mip) const
{
    GpuWeatherPC pc{};
    pc.faceSize = (int32_t)(gWxFace >> mip);
    // The 8192-wide source's texel is ~a 2048 face texel. A phone's page has the source without its largest levels (web/tools/phone_maps.py): its level 0 is a
    // later one of the full map. Read as if it were the full one, broken cloud had no variance left and became closed decks. Below 0 the sampler takes level 0.
    pc.srcLod = (float)((int)mip + gWxLod - std::max(14 - (int)earthCloudsMips, 0));
    pc.face = face;
    pc.pad = mip == 0 && gWxLod == 0 ? 2.0f : 1.0f;   // the convective-variance ring's radius in texels x this: the 1024 scale it was tuned at
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double P = std::max((double)cv2EvoWindowH, 0.1) * 3600.0;
    const double ph0 = t / P - std::floor(t / P), ph1 = ph0 + 0.5 - std::floor(ph0 + 0.5);
    const float w0 = (float)(std::sin(3.14159265358979 * ph0) * std::sin(3.14159265358979 * ph0));
    if (cv2EvoWindMps > 0.0f)
        pc.evo0 = glm::vec4((float)(ph0 * P), (float)(ph1 * P), w0, 1.0f - w0);
    else
        pc.evo0 = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);   // the static map
    pc.evo1 = glm::vec4(std::max(cv2EvoWindMps, 0.0f), std::max(cv2EvoGrowth, 0.0f),
                        (float)std::fmod(t, 1.0e6), 0.0f);
    // The Sun three hours ago, Earth-fixed (the Earth rotation angle;
    // 3 h back it stood 45 deg further east), then into the map's (drifted) frame as cv2Drift turns it.
    const double g = earthRotationAngle(t) - 3.0 * 3600.0 * satphot::kOmegaEarth;
    const glm::dvec3 si = glm::dvec3(sunDirECI);
    const glm::dvec3 se(si.x * std::cos(g) + si.y * std::sin(g), -si.x * std::sin(g) + si.y * std::cos(g), si.z);
    const double dr = cloudDriftPhase();
    const glm::dvec3 sm(se.x * std::cos(dr) - se.y * std::sin(dr), se.x * std::sin(dr) + se.y * std::cos(dr), se.z);
    pc.evo2 = glm::vec4(glm::vec3(glm::normalize(sm)), std::max(cv2EvoDiurnal, 0.0f));
    // The drift itself: the land / sea mask is Earth-fixed, the map is not (cloud_v2_weather.comp).
    pc.wx = glm::vec4((float)std::cos(dr), (float)std::sin(dr), 0.0f, 0.0f);
    // w = the LOGICAL mip (the coarse levels' true mean coverage; levels 0 and 1, 5 and 10 km, are untouched).
    pc.remap = glm::vec4(cv2Coverage, cv2CoverClear, std::max(cv2CoverFull, cv2CoverClear + 0.01f),
                         (float)(mip > 0 ? mip - 1 : 0));
    // The storms' own cloud (cloud_v2_weather.comp stormStamp): the tower geometry cv2ColumnSigma draws with.
    // (2026-11-10, storms: the push constants are full (128 bytes), so the moat's width, feathering and frequency ride in the
    // high parts: y + 65536 x the width in 250-m units, w + 4 x the feathering in thousandths, storm2.y + 4 x the
    // frequency in thousandths. Exact in a float: y < 2^24, w and storm2.y < 4004.)
    const float moatW = std::round(std::clamp(stormMoatWidthKm, 0.0f, 60.0f) * 4.0f);
    pc.storm = glm::vec4(stormTowerRadiusKm() * 1000.0f,
                         stormCumulusReachKm() * 1000.0f + 65536.0f * moatW,
                         std::clamp(cv2CbHeadDriftKm, 0.0f, 30.0f) * 1000.0f,
                         std::clamp(cv2CbFlare, 0.5f, 3.0f) + 4.0f * std::round(std::clamp(stormMoatFeather, 0.0f, 1.0f) * 1000.0f));
    pc.storm2 = glm::vec4(stormObjects && cv2CbColumns > 0.0f ? std::max(stormCloudField, 0.0f) : 0.0f,
                          std::clamp(stormMoat, 0.0f, 3.0f) + 4.0f * std::round(std::clamp(stormMoatFrequency, 0.0f, 1.0f) * 1000.0f),
                          std::clamp(stormCycMinorSwirls, 0.0f, 2.0f),
                          stormCycSpiralAB ? std::clamp(stormCycDeckSpiral, 0.0f, 1.0f) : 0.0f);
    return pc;
}

// The bake's dispatches for one face (face >= 0), all six (face -1, mask 0) or the faces in mask (face -1): levels 1..8,
// then level 0 (2048), which reads level 1 (cloud_v2_weather.comp). The cube is in GENERAL throughout.
bool SatelliteSim::weatherViewRect(int f, const glm::dvec3 &m, double capR, glm::ivec4 &rect) const
{
    // The cap of radius capR about m projected onto face f (gnomonic: a convex region, bounded by its boundary's
    // projection), in level-0 texels. False = bake the whole face (the cap reaches round the face's side, or covers most).
    if (capR >= glm::radians(70.0))
        return false;
    auto proj = [f](const glm::dvec3 &p, double &a, double &b) -> bool {
        double c;
        switch (f)
        {
        case 0: c = p.x; if (c <= 0.05) return false; a = -p.z / c; b = -p.y / c; break;
        case 1: c = -p.x; if (c <= 0.05) return false; a = p.z / c; b = -p.y / c; break;
        case 2: c = p.y; if (c <= 0.05) return false; a = p.x / c; b = p.z / c; break;
        case 3: c = -p.y; if (c <= 0.05) return false; a = p.x / c; b = -p.z / c; break;
        case 4: c = p.z; if (c <= 0.05) return false; a = p.x / c; b = -p.y / c; break;
        default: c = -p.z; if (c <= 0.05) return false; a = -p.x / c; b = -p.y / c; break;
        }
        return true;
    };
    const glm::dvec3 ref = std::fabs(m.z) < 0.9 ? glm::dvec3(0, 0, 1) : glm::dvec3(1, 0, 0);
    const glm::dvec3 u = glm::normalize(glm::cross(m, ref)), v = glm::cross(m, u);
    const double cr = std::cos(capR), sr = std::sin(capR);
    double a0 = 1e9, a1 = -1e9, b0 = 1e9, b1 = -1e9;
    const int nS = 128;
    for (int i = 0; i < nS; ++i)
    {
        const double th = glm::two_pi<double>() * (double)i / nS;
        const glm::dvec3 p = m * cr + (u * std::cos(th) + v * std::sin(th)) * sr;
        double a, b;
        if (!proj(p, a, b))
            return false;
        a0 = std::min(a0, a); a1 = std::max(a1, a);
        b0 = std::min(b0, b); b1 = std::max(b1, b);
    }
    // (the boundary's samples miss the region's extremes by at most (1 - cos(pi / nS)) of the extent: padded)
    const double N = (double)gWxFace;
    const double pad = 16.0 + N / 64.0;
    auto tx = [N](double a) { return (a + 1.0) * 0.5 * N; };
    const int x0 = (int)std::clamp(std::floor(tx(a0) - pad), 0.0, N), x1 = (int)std::clamp(std::ceil(tx(a1) + pad), 0.0, N);
    const int y0 = (int)std::clamp(std::floor(tx(b0) - pad), 0.0, N), y1 = (int)std::clamp(std::ceil(tx(b1) + pad), 0.0, N);
    if (x1 <= x0 || y1 <= y0)
    {
        rect = glm::ivec4(0);   // the cap misses this face: nothing in it to bake
        return true;
    }
    if ((double)(x1 - x0) * (double)(y1 - y0) > (double)std::clamp(cv2WxRectMaxShare, 0.0f, 1.0f) * N * N)
        return false;
    rect = glm::ivec4(x0, y0, x1, y1);
    return true;
}

void SatelliteSim::recordWeatherBakeDispatches(VkCommandBuffer cmd, int face, uint32_t faceMask, int slice, uint32_t rectMask)
{
    uint32_t nFaces = face >= 0 ? 1u : 0u;
    if (face < 0)
        for (int f = 0; f < 6; ++f)
            nFaces += (faceMask == 0u || (faceMask >> f) & 1u) ? 1u : 0u;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2WxPipeline);
    for (uint32_t k = 1; k <= kCv2WeatherMips; ++k)
    {
        const uint32_t m = k % kCv2WeatherMips;
        if (m == 0)
        {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                                 nullptr, 0, nullptr);
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2WxPipeLayout, 0, 1, &cv2WxSets[m], 0, nullptr);
        if ((int)m < cv2WxRectLevels && (gWxFace >> m) >= 128u && face < 0 && rectMask != 0u)
        {
            // The fine levels of the faces baked as a rectangle (the coarser ones two texels wider: level 0 reads level 1
            // filtered, and every level is read filtered); levels under 128 texels a side bake whole.
            const uint32_t size = gWxFace >> m;
            const uint32_t all = faceMask == 0u ? 63u : faceMask;
            const uint32_t fullM = all & ~rectMask;
            if (fullM != 0u)
            {
                GpuWeatherPC pcv = weatherEvoPC(-1, m);
                pcv.evo1.w = (float)fullM;
                const uint32_t g = std::max(1u, (size + 7) / 8);
                vkCmdPushConstants(cmd, cv2WxPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pcv), &pcv);
                vkCmdDispatch(cmd, g, g, (uint32_t)std::popcount(fullM));
            }
            for (int f = 0; f < 6; ++f)
            {
                if (!((rectMask >> f) & 1u))
                    continue;
                const glm::ivec4 &r = cv2WxRect[f];
                const int sh = (int)m, padL = m >= 1u ? 2 : 0;
                const int x0 = std::max(0, (r.x >> sh) - padL), y0 = std::max(0, (r.y >> sh) - padL);
                const int x1 = std::min((int)size, ((r.z + (1 << sh) - 1) >> sh) + padL);
                const int y1 = std::min((int)size, ((r.w + (1 << sh) - 1) >> sh) + padL);
                if (x1 <= x0 || y1 <= y0)
                    continue;
                GpuWeatherPC pcv = weatherEvoPC(f, m);
                pcv.evo1.w = 0.0f;
                pcv.wx.z = (float)y0;
                pcv.wx.w = (float)x0;
                vkCmdPushConstants(cmd, cv2WxPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pcv), &pcv);
                vkCmdDispatch(cmd, (uint32_t)(x1 - x0 + 7) / 8, (uint32_t)(y1 - y0 + 7) / 8, 1);
            }
            continue;
        }
        GpuWeatherPC pcv = weatherEvoPC(face, m);
        pcv.evo1.w = (float)(face < 0 ? faceMask : 0u);
        const uint32_t size = gWxFace >> m;
        uint32_t g = std::max(1u, (size + 7) / 8), gy = g;
        if (slice >= 0)
        {
            // Rows [slice, slice + 1) / kCv2WxSlices of this level (levels under 64 rows: all of them with slice 0).
            if (size < 64u)
            {
                if (slice != 0)
                    continue;
            }
            else
            {
                gy = g / kCv2WxSlices;
                pcv.wx.z = (float)(slice * gy * 8u);
            }
        }
        vkCmdPushConstants(cmd, cv2WxPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pcv), &pcv);
        vkCmdDispatch(cmd, g, gy, nFaces);
    }
}

// ── A phone's clouds' weather map: 1024 a face, level by level the desktop's one index up (10 km). At 512 a deck of the desktop's was
// scattered cumulus and the kinds of cloud were others: the bake looks round every texel at a distance of texels. ──
void SatelliteSim::createPhoneWeather(VulkanContext &ctx)
{
    PhoneWeather &k = phoneWx_;
    if (k.img || !cv2WxPipeline)
        return;
    VkDevice dev = ctx.device;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {PhoneWeather::kFace, PhoneWeather::kFace, 1};
    ci.mipLevels = kCv2WeatherMips;
    ci.arrayLayers = 6;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ctx.createImageEx(ci, k.img, k.mem);
    k.view = makeView(dev, k.img, VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM, 0, kCv2WeatherMips, 6);
    const VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * kCv2WeatherMips},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kCv2WeatherMips},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kCv2WeatherMips}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kCv2WeatherMips, pi.poolSizeCount = 3, pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &k.pool);
    const auto tex = [&](VkSampler s, VkImageView v) {
        return VkDescriptorImageInfo{v ? s : noiseSampler, v ? v : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    };
    const VkDescriptorImageInfo cloudsInfo = tex(earthCloudsSampler, earthCloudsView), specInfo = tex(earthSpecSampler, earthSpecView),
                                elevInfo = tex(earthElevSampler, earthElevView),
                                l1Info{cv2ClampSampler, cv2WxL1View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}; // (bound, never read: no level here is the desktop's finest)
    const VkDescriptorBufferInfo stormInfo{stormBuf, 0, VK_WHOLE_SIZE};
    for (uint32_t m = 0; m < kCv2WeatherMips; ++m)
    {
        k.mips.push_back(makeView(dev, k.img, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8G8B8A8_UNORM, m, 1, 6));
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = k.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &cv2WxSetLayout;
        vkAllocateDescriptorSets(dev, &ai, &set);
        const VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, k.mips[m], VK_IMAGE_LAYOUT_GENERAL};
        const VkWriteDescriptorSet w[6] = {imageWrite(set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &cloudsInfo),
                                           imageWrite(set, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &specInfo),
                                           imageWrite(set, 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo),
                                           imageWrite(set, 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &elevInfo),
                                           bufferWrite(set, 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &stormInfo),
                                           imageWrite(set, 5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &l1Info)};
        vkUpdateDescriptorSets(dev, 6, w, 0, nullptr);
        k.sets.push_back(set);
    }
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    transitionAll(cmd, k.img, kCv2WeatherMips, 6, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
}

void SatelliteSim::destroyPhoneWeather(VkDevice device)
{
    PhoneWeather &k = phoneWx_;
    if (!k.img)
        return;
    vkDestroyDescriptorPool(device, k.pool, nullptr);
    for (VkImageView v : k.mips)
        vkDestroyImageView(device, v, nullptr);
    vkDestroyImageView(device, k.view, nullptr);
    vkDestroyImage(device, k.img, nullptr);
    vmaFreeMem(device, k.mem, nullptr);
    k = {};
}

void SatelliteSim::phoneWxSwap()
{
    std::swap(cv2WeatherImg, phoneWx_.img);
    std::swap(cv2WxSets, phoneWx_.sets);
    const bool own = gWxFace == kCv2WeatherFace;
    gWxFace = own ? PhoneWeather::kFace : kCv2WeatherFace;
    gWxLod = own ? 1 : 0;
}

std::string SatelliteSim::reloadWeatherBake(VulkanContext &ctx, const std::string &spv)
{
    if (!cv2WxPipeLayout)
        return "no weather bake";
    VkPipeline pipe = makeComputePipeline(ctx, spv.empty() ? "shaders/cloud_v2_weather.comp.spv" : spv.c_str(), cv2WxPipeLayout);
    if (!pipe)
        return "could not build the weather bake from " + spv;
    vkDeviceWaitIdle(ctx.device);
    if (cv2WxPipeline)
        vkDestroyPipeline(ctx.device, cv2WxPipeline, nullptr);
    cv2WxPipeline = pipe;
    for (double &b : cv2WxBakedT)
        b = -1e30;   // every face re-baked with it
    return "";
}

uint64_t SatelliteSim::weatherBakeHash() const
{
    uint64_t h = 1469598103934665603ull;
    for (float v : {cv2EvoWindMps, cv2EvoGrowth, cv2EvoWindowH, cv2EvoDiurnal,
                    cv2Coverage, cv2CoverClear, cv2CoverFull,   // the coarse levels' coverage (review 18)
                    stormObjects ? 1.0f : 0.0f, stormCloudField, stormMoat, stormMoatWidthKm, stormMoatFeather, stormMoatFrequency, cv2CbColumns,   // the storms' stamp
                    cv2CbRadiusKm, cv2CbCumulusReachKm, cv2CbHeadDriftKm, cv2CbFlare,
                    // (a cyclone's shape: its arms are stamped; 2026-11-03)
                    stormCycArms, stormCycTightness, stormCycArmSpeed, stormCycMinorSwirls, stormCycDeckSpiral,
                    stormCycSpiralAB ? 1.0f : 0.0f})
        h = (h ^ std::hash<float>{}(v)) * 1099511628211ull;
    return h;
}

// A phone without clouds: the air is still hazier where the weather is moist, and sky_ap.comp takes that from level 3 of
// the cube (alone). That level, all six faces in one small dispatch: after a jump or a change, else every 2 min of sim time.
void SatelliteSim::recordHazeWeather(VkCommandBuffer cmd)
{
    constexpr uint32_t kLevel = 3; // (sky_ap.comp's textureLod)
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay, dt = std::abs(t - phoneWxPrevT_);
    phoneWxPrevT_ = t;
    const uint64_t h = weatherBakeHash();
    // (paused: the storms of a jump's moment arrive some frames after it)
    const uint64_t sig = stormEnvSig();
    if (h == phoneWxHash_ && std::abs(t - phoneWxT_) < std::max(120.0, 8.0 * dt) && !(dt == 0.0 && sig != phoneWxSig_))
        return;
    phoneWxHash_ = h, phoneWxT_ = t, phoneWxSig_ = sig;
    if (stormObjects && cv2CbColumns > 0.0f && stormCloudField > 0.0f)
        buildStormEnvIndex();
    const auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, sa, da, from, to, VK_QUEUE_FAMILY_IGNORED,
                               VK_QUEUE_FAMILY_IGNORED, cv2WeatherImg, {VK_IMAGE_ASPECT_COLOR_BIT, 0, kCv2WeatherMips, 0, 6}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
    };
    barrier(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    GpuWeatherPC pc = weatherEvoPC(-1, kLevel);
    pc.evo1.w = 0.0f; // (all six)
    const uint32_t g = ((gWxFace >> kLevel) + 7) / 8;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2WxPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2WxPipeLayout, 0, 1, &cv2WxSets[kLevel], 0, nullptr);
    vkCmdPushConstants(cmd, cv2WxPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, g, g, 6);
    barrier(VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
}

// One face of the weather cube per frame, all its mips, re-baked when sim time has moved on enough to
// show (the evolution at 1x is metres per frame; in time warp every frame) or the settings changed.
// The face is taken out of SHADER_READ_ONLY for the writes and returned before the passes read it.
void SatelliteSim::recordWeatherEvolution(VkCommandBuffer cmd)
{
    FPROF_SCOPE("recordWeatherEvolution");
    if (!cv2WxPipeline || cv2WxSets.size() != kCv2WeatherMips)
        return;
    if (phoneSet() && cloudsNotDrawn() && !phoneCullsOff() && !(phoneClouds_.made && phoneCloudsWanted()))
    {
        cv2WxHash = 0; // (every face and level is baked again when the clouds return)
        recordHazeWeather(cmd);
        return;
    }
    struct Swap // (a phone's clouds: their own cube is the one baked here; the haze keeps its level of the small one)
    {
        SatelliteSim &s;
        bool on;
        Swap(SatelliteSim &s_, bool on_) : s(s_), on(on_) { if (on) s.phoneWxSwap(); }
        ~Swap() { if (on) s.phoneWxSwap(); }
    };
    if (phoneWx_.img)
        recordHazeWeather(cmd);
    const Swap swap(*this, phoneWx_.img != VK_NULL_HANDLE);
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const uint64_t h = weatherBakeHash();
    const bool evolving = cv2EvoWindMps > 0.0f || cv2EvoGrowth > 0.0f || cv2EvoDiurnal > 0.0f;
    // The storms' stamp (stormStamp) moves with them (a hurricane ~45 m/s through the map's frame): a face at most
    // "Weather cube tick" (10 s: <= ~0.5 km of a hurricane's motion, a tenth of a texel) behind.
    const bool stormsStamped = stormObjects && cv2CbColumns > 0.0f && stormCloudField > 0.0f;
    if (h != cv2WxHash)
    {
        for (double &b : cv2WxBakedT)
            b = -1e30;   // every face stale: re-bake with the new settings (off: back to the static map)
        cv2WxHash = h;
    }
    // With time held (paused, `wait settle`), nothing comes due: a cube baked on the frame of a jump, before the storm
    // catalog had that moment's storms up, kept a hurricane without its arms until time ran again. Re-bake every face when
    // the storms uploaded change while sim time stands still.
    const uint64_t sig = stormEnvSig();
    if (t == cv2WxPrevT && sig != cv2WxStormSig)
        for (double &b : cv2WxBakedT)
            b = -1e30;
    cv2WxStormSig = sig;
    // A face is due once it is this much sim time behind (a few km of wind drift at most).
    double due = evolving ? std::clamp(300.0 / std::max((double)cv2EvoWindMps, 1.0), 5.0, 120.0) : 1e30;
    if (stormsStamped)
        due = std::min(due, (double)std::clamp(cv2WxTickS, 0.5f, 120.0f));
    // A phone's clouds stand in maps of their own that look here every half minute at the soonest: a quarter of a face a frame and no more,
    // whatever the clock's speed (phoneClouds_). After a jump all six, four pieces a frame, and the clouds wait for them.
    const bool rare = phone::active() || phoneWx_.img;
    if (rare)
        due = std::max(due, 60.0);
    // The faces the eye can see (2026-10-25): a face's directions lie within 54.7 deg of its axis; the eye sees a cap of
    // acos(R / (R + h)) about it, + 6 deg for the flow's and the evolution's displacements. Faces out of view are due at
    // a quarter of the rate (a 2048 face is ~1 ms to bake), and are caught up the frame they come into view.
    uint32_t viewMask = 0u;
    glm::dvec3 mapEye(0.0, 0.0, 1.0);
    double eyeH = 0.0;
    {
        const double dr = cloudDriftPhase();
        const glm::dvec3 e = glm::normalize(glm::dvec3(obsDir));
        const glm::dvec3 m(e.x * std::cos(dr) - e.y * std::sin(dr), e.x * std::sin(dr) + e.y * std::cos(dr), e.z);
        const double h = std::max((double)obsHeightOffset, 0.0);
        mapEye = m;
        eyeH = h;
        const double cap = std::acos(std::clamp(satphot::kEarthRadiusM / (satphot::kEarthRadiusM + h), -1.0, 1.0)) + glm::radians(6.0 + 54.74);
        const double ax[6] = {m.x, -m.x, m.y, -m.y, m.z, -m.z};
        for (int f = 0; f < 6; ++f)
            if (std::acos(std::clamp(ax[f], -1.0, 1.0)) < cap)
                viewMask |= 1u << f;
    }
    // Every face after a settings change or a jump the cube must follow everywhere: cv2WxBakedT < -1e29.
    const double frameDt = std::fabs(t - cv2WxPrevT);
    cv2WxPrevT = t;
    // (the storms of another moment arrive some frames after it, also while the clock runs: the clouds of the old ones stood for a minute)
    phoneWx_.young = std::max(phoneWx_.young - 1, 0);
    const bool late = rare && phoneWx_.young > 0 && sig != phoneWx_.sig && std::abs((double)(sig >> 40) - (double)(phoneWx_.sig >> 40)) > 0.1 * (double)(sig >> 40);
    if (rare && (late || phoneCloudsJump(frameDt)))
    {
        phoneWx_.young = late ? 0 : 200;
        for (double &b : cv2WxBakedT)
            b = -1e30;
    }
    // THE INDEX CAME LATE (2026-12-30): a bake whose storm index was still being built (stormEnvLate) read the one before, an empty
    // one after the start: storms without the cloud round them. While the clock runs the next bake follows; paused there was none, and
    // the first view of a report stood in shreds. So once more when the GPU has the index of this moment, paused or after a jump, and
    // only then (it is not built again: no second late one). Not for an index of the same storms under 30 s off (every tick at 1x), nor
    // the plain ticks of a running clock, however fast.
    bool envAgain = false;
    if (!rare && stormsStamped && cv2WxEnvWantT > -1e299)
    {
        if (frameDt != 0.0 && !cv2WxEnvInvalid)
            cv2WxEnvWantT = -1e300;
        else if (stormEnvGpuIs(t, sig))
        {
            envAgain = true, cv2WxEnvWantT = -1e300;
            for (double &f : cv2WxBakedT)
                f = -1e30;
        }
        else if (frameDt == 0.0 && !stormEnvJob.valid() && !stormEnvHoldFrame)
            startStormEnvJob();   // (the bake fell on the frame that uploaded the late index: none was built for it)
    }
    bool anyInvalid = false;
    for (double b : cv2WxBakedT)
        anyInvalid = anyInvalid || b < -1e29;
    if (rare && anyInvalid && stormsStamped && stormEnvAsync && stormEnvHoldFrame)
        return; // (the last index only gets to the GPU now: the next frame starts this moment's)
    if (rare && anyInvalid)
    {
        phoneWx_.at = 0, cv2WxSliceFace = -1;
        for (double &b : cv2WxBakedT)
            b = t;
        cv2WxRebakes += 6, ++cv2WxAllSixBakes;
        phoneWx_.sig = sig;
        if (stormsStamped)
        {
            buildStormEnvIndex();
            return; // (a worker's: this frame's pieces go to the GPU before it is there)
        }
    }
    if (rare && phoneWx_.at < PhoneWeather::kPieces)
    {
        const int many = phoneClouds_.share > 0.0f ? PhoneWeather::kPiecesAFrame : std::clamp((int)(80.0 * phoneClouds_.sec), PhoneWeather::kPiecesAFrame, 12); // (no clouds yet: two fifths of a slow frame)
        const auto all = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
            const VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, sa, da, from, to, VK_QUEUE_FAMILY_IGNORED,
                                         VK_QUEUE_FAMILY_IGNORED, cv2WeatherImg, {VK_IMAGE_ASPECT_COLOR_BIT, 0, kCv2WeatherMips, 0, 6}};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        };
        all(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        phoneSkyCut(cmd);
        for (int k = 0; k < many && phoneWx_.at < PhoneWeather::kPieces; ++k, ++phoneWx_.at)
        {
            recordWeatherBakeDispatches(cmd, phoneWx_.at / kCv2WxSlices, 0u, phoneWx_.at % kCv2WxSlices, 0u);
            phoneSkyCut(cmd);
        }
        all(VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        phoneWx_.rev += phoneWx_.at == PhoneWeather::kPieces;
        return;
    }

    // Continuous visible-rect weather evolution (2026-12-07, issue_20261207_124735 "Cloud steps"):
    // When the eye sees only a small cap of the cube (ground / flight / low altitude, weatherViewRect true),
    // baking the visible patch costs ~0.10-0.25 ms, so update all visible patches together continuously
    // (~0.15 s sim time: every frame at 10x and faster, every ~9 frames at 1x, sub-LSB of 8-bit coverage)
    // instead of freezing the cube for `due` (10 s) and jumping in chunky steps / 4-frame row slices.
    // As the visible share grows toward orbit, `rectDue` ramps smoothly back up to `due` so orbital perf
    // stays unchanged. Background faces and outside-rect areas keep their 4 * due maintenance cadence.
    glm::ivec4 rc[6]{};
    bool rok[6]{}, rempty[6]{};
    double fullLag[6]{}, visLag[6]{};
    double totalRectShare = 0.0;
    const double faceArea = (double)gWxFace * (double)gWxFace;
    const bool rectAllowed = !anyInvalid && !rare && cv2WxRectBake && !cv2WxOneFace && (evolving || stormsStamped);
    if (rectAllowed)
    {
        const double capR = std::acos(std::clamp(satphot::kEarthRadiusM / (satphot::kEarthRadiusM + eyeH), -1.0, 1.0)) +
                            glm::radians((double)std::clamp(cv2WxRectMarginDeg, 4.0f, 60.0f));
        for (int f = 0; f < 6; ++f)
        {
            const bool inView = (viewMask >> f) & 1u;
            fullLag[f] = std::fabs(t - cv2WxBakedT[f]);
            rok[f] = inView && weatherViewRect(f, mapEye, capR, rc[f]);
            rempty[f] = rok[f] && (rc[f].z <= rc[f].x || rc[f].w <= rc[f].y);
            visLag[f] = fullLag[f];
            if (rok[f])
            {
                const glm::ivec4 &o = cv2WxRect[f];
                const bool inside = rempty[f] || (rc[f].x >= o.x && rc[f].y >= o.y && rc[f].z <= o.z && rc[f].w <= o.w);
                // cv2WxRectT[f] tracks the last write time of cv2WxRect[f] (updated by both rect and full bakes),
                // so fabs(t - cv2WxRectT[f]) stays accurate in both forward and reverse time.
                visLag[f] = inside ? std::fabs(t - cv2WxRectT[f]) : fullLag[f];
                if (!rempty[f])
                    totalRectShare += (double)(rc[f].z - rc[f].x) * (double)(rc[f].w - rc[f].y) / faceArea;
            }
        }
    }
    else
    {
        for (int f = 0; f < 6; ++f)
            fullLag[f] = visLag[f] = std::fabs(t - cv2WxBakedT[f]);
    }
    constexpr double kRectBaseDueS = 0.15;
    const double shareK = std::clamp((totalRectShare - 0.25) / 0.75, 0.0, 1.0);
    const double rectDue = std::min(due, kRectBaseDueS + shareK * (due - kRectBaseDueS));

    int face = -1;
    double worst = 0.0;
    int nDue = 0;
    uint32_t dueMask = 0u;
    uint32_t contRectMask = 0u;
    bool anyRectDue = false;
    for (int f = 0; f < 6; ++f)
    {
        const bool inView = (viewMask >> f) & 1u;
        if (rok[f] && !rempty[f])
        {
            contRectMask |= 1u << f;
            if (visLag[f] >= rectDue)
                anyRectDue = true;
        }
        // Full-face due check: a face whose visible cap is maintained by rect bakes only needs full-face
        // refreshes at the background (4 * due) cadence; non-rect in-view faces keep `due`.
        const double fullThreshold = (inView && !rok[f]) ? due : 4.0 * due;
        const bool isDue = cv2WxBakedT[f] < -1e29 || fullLag[f] > fullThreshold;
        if (!isDue)
            continue;
        ++nDue;
        dueMask |= 1u << f;
        if (fullLag[f] > worst)
        {
            worst = fullLag[f];
            face = f;
        }
    }

    // Time warp (2026-10-23, issue 20261023_224032 "Weather system updates choppy"): one face a frame covers the cube in
    // six frames, and once six frames of sim time pass `due` each face's storms jumped by six frames at a time, every face
    // at its own moment (from orbit: storm clouds stepping, a face at a time). Past a 15-min jump updateStorms makes every
    // face stale each frame, and the worst-first pick then took face 0 every frame: the other five froze until the warp
    // stopped. Then ALL SIX faces are baked together, every frame they are due, at one sim time (z = the faces).
    const bool warpMode = 6.0 * frameDt > due && !cv2WxOneFace && !rare;
    const bool allSix = (anyInvalid || ((face >= 0 || anyRectDue) && ((nDue == 6 && !rare) || warpMode))) && !cv2WxOneFace;
    uint32_t faceMask = 0u;
    uint32_t rectMask = 0u;
    if (allSix && !anyInvalid)
    {
        if (cv2WxRectBake)
        {
            int nVis = 0;
            for (int f = 0; f < 6; ++f)
                nVis += ((viewMask >> f) & 1u) && !rok[f] ? 1 : 0;
            int quota = std::clamp((int)std::ceil((double)std::max(nVis, 1) * frameDt / due), 1, 6);
            uint32_t rectSel = anyRectDue ? contRectMask : 0u;
            uint32_t fullSel = 0u;
            // Non-rect in-view faces (e.g. orbit), most behind first, up to the quota.
            for (; quota > 0; --quota)
            {
                int best = -1;
                double bl = due;
                for (int f = 0; f < 6; ++f)
                    if (((viewMask >> f) & 1u) && !rok[f] && !((fullSel >> f) & 1u) && fullLag[f] > bl)
                    {
                        bl = fullLag[f];
                        best = f;
                    }
                if (best < 0)
                    break;
                fullSel |= 1u << best;
            }
            // One full bake a frame: the most behind of the faces out of view and the rest of the faces in view.
            if (quota > 0 || rectSel != 0u)
            {
                int best = -1;
                double bl = 4.0 * due;
                for (int f = 0; f < 6; ++f)
                    if (!((fullSel >> f) & 1u) && fullLag[f] > bl)
                    {
                        bl = fullLag[f];
                        best = f;
                    }
                if (best >= 0)
                {
                    fullSel |= 1u << best;
                    rectSel &= ~(1u << best);
                }
            }
            for (int f = 0; f < 6; ++f)
                if ((rectSel >> f) & 1u)
                    cv2WxRect[f] = rc[f];
            faceMask = rectSel | fullSel;
            rectMask = rectSel;
            if (faceMask == 0u)
                face = -1;   // nothing due this frame
            else if (faceMask == 63u && rectMask == 0u)
                faceMask = 0u;
        }
        else
        {
            int nVis = 0;
            for (int f = 0; f < 6; ++f)
                nVis += (viewMask >> f) & 1u ? 1 : 0;
            int quota = std::clamp((int)std::ceil((double)std::max(nVis, 1) * frameDt / due), 1, 6);
            for (int pass = 0; pass < 2 && quota > 0; ++pass)
                for (int take = (pass == 0 ? quota : std::min(quota, 1)); take > 0; --take)
                {
                    int best = -1;
                    double bl = -1.0;
                    for (int f = 0; f < 6; ++f)
                    {
                        const bool inView = (viewMask >> f) & 1u;
                        if (((dueMask >> f) & 1u) == 0u || ((faceMask >> f) & 1u) || inView != (pass == 0))
                            continue;
                        if (fullLag[f] > bl)
                        {
                            bl = fullLag[f];
                            best = f;
                        }
                    }
                    if (best < 0)
                        break;
                    faceMask |= 1u << best;
                    --quota;
                }
            if (faceMask == 63u || faceMask == 0u)
                faceMask = 0u;   // (0: all six)
        }
    }

    // Outside time warp:
    //  - Any visible-cap rects due (`anyRectDue`) bake together at the same sim time `t` (~0.15 ms total on ground).
    //  - Background full faces (and non-rect in-view faces from orbit) keep baking in kCv2WxSlices row slices so
    //    there are no full-face frame-time spikes.
    const uint32_t contRectSel = (!allSix && anyRectDue) ? contRectMask : 0u;
    int slice = -1;
    if (allSix)
        cv2WxSliceFace = -1;
    else if (cv2WxSliceFace >= 0)
    {
        face = cv2WxSliceFace;
        slice = cv2WxSliceNext++;
        if (cv2WxSliceNext >= kCv2WxSlices)
            cv2WxSliceFace = -1;
    }
    else if (face >= 0)
    {
        cv2WxSliceFace = face;
        cv2WxSliceNext = 1;
        slice = 0;
    }

    const bool doAllSix = allSix && (anyInvalid || face >= 0 || faceMask != 0u);
    const bool doSlice = !allSix && face >= 0 && slice >= 0;
    const bool doContRect = contRectSel != 0u;
    if (!doAllSix && !doSlice && !doContRect)
    {
        cv2WxLastAllSix = false;
        return;
    }
    if (stormsStamped && (doAllSix || doContRect || slice == 0) && !envAgain)
    {
        buildStormEnvIndex();   // the storms' cloud field: the towers as they are now, where the cube is read for them
        cv2WxEnvWantT = rare ? -1e300 : t;
        cv2WxEnvInvalid = anyInvalid, cv2WxEnvCheck = true;
    }
    if (doAllSix && anyInvalid && !rare && (envAgain || frameDt == 0.0))
        cv2CloudsChanged();   // (a jump of the clock starts the Sun volume over by itself; a fast warp gets here every frame)
    // Pre-start the async storm envelope job at the top of next frame's recordCompute whenever bakes are running
    // every 1-2 frames (fast time warp, or continuous rect updates at 10x+), avoiding main-thread CPU stalls.
    cv2WxLastAllSix = (doAllSix && warpMode) || (doContRect && frameDt >= 0.5 * rectDue);

    const glm::ivec4 fullRect(0, 0, (int)gWxFace, (int)gWxFace);
    if (doAllSix)
    {
        for (int f = 0; f < 6; ++f)
            if (faceMask == 0u || (faceMask >> f) & 1u)
            {
                if ((rectMask >> f) & 1u)
                {
                    cv2WxRectT[f] = t;
                    ++cv2WxRectBakes;
                }
                else
                {
                    cv2WxBakedT[f] = t;
                    cv2WxRectT[f] = t;
                    cv2WxRect[f] = fullRect;
                }
                ++cv2WxRebakes;
            }
        ++cv2WxAllSixBakes;
        face = -1;
    }
    else
    {
        if (doSlice)
        {
            if (slice == 0)
            {
                cv2WxBakedT[face] = t;
                ++cv2WxRebakes;
            }
            if (slice == kCv2WxSlices - 1 && !((contRectSel >> face) & 1u))
            {
                cv2WxRectT[face] = t;
                cv2WxRect[face] = fullRect;
            }
        }
        if (doContRect)
        {
            for (int f = 0; f < 6; ++f)
                if ((contRectSel >> f) & 1u)
                {
                    cv2WxRect[f] = rc[f];
                    cv2WxRectT[f] = t;
                    ++cv2WxRectBakes;
                    ++cv2WxRebakes;
                }
        }
    }

    auto faceBarrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from;
        b.newLayout = to;
        b.srcAccessMask = sa;
        b.dstAccessMask = da;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = cv2WeatherImg;
        // ALL six faces: the storage views (cv2WxSets) span the whole cube, and a descriptor's layout must
        // hold for every subresource it can reach — with only the baked face in GENERAL the validation layer
        // flagged every rebake (2026-09-30). The other faces are not written; the transition is ~free.
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kCv2WeatherMips, 0, 6};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &b);
    };
    if (cv2WxQuery)
    {
        vkCmdResetQueryPool(cmd, cv2WxQuery, 2 * cv2WxSlot, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, cv2WxQuery, 2 * cv2WxSlot);
    }
    faceBarrier(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_SHADER_WRITE_BIT);
    if (doAllSix)
    {
        recordWeatherBakeDispatches(cmd, -1, faceMask, -1, rectMask);
    }
    else
    {
        if (doSlice)
            recordWeatherBakeDispatches(cmd, face, 0u, slice, 0u);
        if (doSlice && doContRect)
        {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                                 nullptr, 0, nullptr);
        }
        if (doContRect)
            recordWeatherBakeDispatches(cmd, -1, contRectSel, -1, contRectSel);
    }
    faceBarrier(VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT);
    if (cv2WxQuery)
    {
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, cv2WxQuery, 2 * cv2WxSlot + 1);
        cv2WxStamped[cv2WxSlot] = true;
        float facesDone = 0.0f;
        if (doAllSix)
        {
            for (int f = 0; f < 6; ++f)
                if (faceMask == 0u || (faceMask >> f) & 1u)
                    facesDone += ((rectMask >> f) & 1u) ? (float)((double)(cv2WxRect[f].z - cv2WxRect[f].x) * (double)(cv2WxRect[f].w - cv2WxRect[f].y) / faceArea) : 1.0f;
        }
        else
        {
            if (doSlice)
                facesDone += 1.0f / (float)kCv2WxSlices;
            if (doContRect)
                facesDone += (float)totalRectShare;
        }
        cv2WxStampedFaces[cv2WxSlot] = facesDone;
    }
}

// The aerial-perspective volume (sky_ap.comp). Its own function since 2026-12-23: Planetarium draws the full sky without the
// clouds, and without the volume that sky marched every pixel itself and lost its tile variants (skyTilesActive).
void SatelliteSim::recordSkyAp(VkCommandBuffer cmd, const CloudMarchPC &cpc, bool beside)
{
    // The sky pass's atmosphere loop once per froxel tile, for the full sky
    // shader (not SKY_LITE / Potato; the HQ photo keeps it, issue_20261104_020521). It reads the froxels when they ran. Not from
    // above 1000 km: the loop starts at the top of the atmosphere there and is cheap, and the volume's pass (~0.4 ms) cost
    // more than it saved (5000 km: +0.3 ms a frame; 420-500 km about even; 2026-10-25, harness_runs/ap/pt1).
    if (skyApPipeline && skyApSet && tcSupported && cv2SkyAp > 0.5f && !(debugDisableMask & (262144u | 524288u)) && cpc.obsEffH < 1.0e6f
        && !phoneSkyOn()) // (sat_sky_phone.frag has its own table; the meshes' light their closed form)
    {
        if (phoneSkyApKeeps(cpc)) // (the volume of a frame ago is this one's)
        {
            ((GpuCloudV2Params *)cv2ParamsMapped)->skyAp.x = cv2SkyApLimb > 0.5f ? 2.0f : 1.0f;
            skyApRanThisFrame = true;
            skyApLimbRanThisFrame = cv2SkyApLimb > 0.5f;
            return;
        }
        if (!beside)
            memoryBarrier(cmd, 0, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        const bool narrow = skyApCols() != kSkyApX;
        if (narrow && !skyApNcPipeline)
            skyApNcPipeline = makeComputePipeline(*ctx_, "shaders/sky_ap_nc.comp.spv", skyApPipeLayout);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, narrow ? skyApNcPipeline : skyApPipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skyApPipeLayout, 1, 1, &skyApSet, 0, nullptr);
        // (The second layer of workgroups marches the limb volume's rays: 160 x 64 of them fit the tiles' 20 x 12 groups.)
        static_assert(kSkyApLimbA <= kSkyApX && kSkyApLimbE <= kSkyApY, "the limb grid rides in the tiles' dispatch");
        const bool apLimb = cv2SkyApLimb > 0.5f;
        bool dispatchLimb = apLimb;
        if (apLimb)
        {
            // Phase 5A: skip the z=1 limb grid dispatch when the horizon/limb sin(el) band is completely outside
            // the camera frustum (e.g. looking up at the sky or nadir from orbit). skyApLimbRanThisFrame stays true
            // so the -DSKY_AP_ONLY stencil buckets remain active; no on-screen pixel can sample the limb region.
            constexpr double kR_E = 6371000.0, kR_A = 6471000.0;
            const double effH = std::max((double)cpc.obsEffH, terrainFrameMapped ? (double)terrainFrameMapped[0] : 0.0);
            const double obsR = kR_E + std::max(0.0, effH) + 2.0;
            const double hE = obsR - kR_E;
            const double limbZ = (hE > 0.0) ? -std::sqrt(hE * (obsR + kR_E)) / obsR : 0.0;
            const double hA = obsR - kR_A;
            const double limbAtm = (hA > 0.0) ? -std::sqrt(hA * (obsR + kR_A)) / obsR : limbZ;
            const double fovY = (double)cpc.fovYRad;
            // == include/sky_ap.glsl skyApBand (a tile's height at the view's centre; issue_20261216_224002).
            const double tile = 2.0 * std::tan(0.5 * std::min(fovY, 3.0)) / (double)kSkyApY;
            const double inner = 2.5 * tile;
            const double bandZ = std::sin(glm::radians((double)std::clamp(cv2SkyApBandDeg, 0.0f, 20.0f)));
            const double band = std::max(std::min(bandZ, 6.0 * tile), inner + tile);
            const double z0 = limbZ - band - 0.035;
            const double z1 = std::max(limbZ, limbAtm) + band + 0.035;
            const glm::mat3 camToEnu = glm::transpose(glm::mat3(cpc.skyView));
            const float th = std::tan(0.5f * cpc.fovYRad);
            double minZ = 1.0, maxZ = -1.0;
            for (int iy = -1; iy <= 1; ++iy)
                for (int ix = -1; ix <= 1; ++ix)
                {
                    const glm::vec3 d = glm::normalize(camToEnu * glm::vec3((float)ix * th * cpc.aspect, -(float)iy * th, -1.0f));
                    minZ = std::min(minZ, (double)d.z);
                    maxZ = std::max(maxZ, (double)d.z);
                }
            const glm::vec3 upCam = glm::mat3(cpc.skyView) * glm::vec3(0.0f, 0.0f, 1.0f);
            if (upCam.z < 0.0f && std::abs(upCam.x) <= -upCam.z * th * cpc.aspect && std::abs(upCam.y) <= -upCam.z * th)
                maxZ = 1.0;
            if (upCam.z > 0.0f && std::abs(upCam.x) <= upCam.z * th * cpc.aspect && std::abs(upCam.y) <= upCam.z * th)
                minZ = -1.0;
            if (maxZ < z0 || minZ > z1)
                dispatchLimb = false;
        }
        vkCmdDispatch(cmd, (kSkyApX + 7) / 8, (kSkyApY + 7) / 8, dispatchLimb ? 2 : 1);
        // (the sky pass and the meshes' lighting, mesh_deferred_light.comp, read it)
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        ((GpuCloudV2Params *)cv2ParamsMapped)->skyAp.x = apLimb ? 2.0f : 1.0f;   // the mirror is copied up after the frame is recorded
        skyApRanThisFrame = true;
        skyApLimbRanThisFrame = apLimb;
    }
}

void SatelliteSim::recordCloudsV2(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc)
{
    FPROF_SCOPE("recordCloudsV2");
    // The field-evaluation counters (cv2EvalCount, -DCV2_EVAL_COUNT shader variants): last frame's totals were read by
    // the harness in buildUI; this frame's passes (lightning, march, cloud_march.comp) add from zero.
    ctx.uploadFill(cv2FlashBuf, kCv2EvalCountOffset, 32 * 4, 0); // (at the start of this frame's GPU work)
    // The pass times of the frame this slot last held (its fence has been waited on; one range of stamps per frame
    // slot), then this frame's stamps.
    const uint32_t passBase = ctx.frameSlot * kCv2PassStamps;
    if (cv2PassQuery && cv2PassStampsWrittenS[ctx.frameSlot])
    {
        uint64_t ts[kCv2PassStamps];
        if (vkGetQueryPoolResults(ctx.device, cv2PassQuery, passBase, kCv2PassStamps, sizeof(ts), ts, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            for (uint32_t i = 0; i + 1 < kCv2PassStamps; ++i) {
                cv2PassMsRaw[i] = (float)((double)(ts[i + 1] - ts[i]) * ctx.timestampPeriodNs * 1e-6);
                cv2PassMsEased[i] += (cv2PassMsRaw[i] - cv2PassMsEased[i]) * 0.033f;
            }
    }
    cv2PassStampsWrittenS[ctx.frameSlot] = false;
    cv2PassStampNext = kCv2PassStamps;   // nothing is stamped unless the volumetric path runs (below)
    if (!cv2PassQuery && ctx.timestampPeriodNs > 0.0)
    {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kCv2PassStamps * VulkanContext::kMaxFramesInFlight;
        if (vkCreateQueryPool(ctx.device, &qi, nullptr, &cv2PassQuery) != VK_SUCCESS)
            cv2PassQuery = VK_NULL_HANDLE;
    }
    // The weather bake's own GPU time: the stamps of the frame this slot last held (its fence has been waited on).
    cv2WxSlot = ctx.frameSlot;
    if (cv2WxQuery && cv2WxStamped[cv2WxSlot])
    {
        uint64_t ts[2];
        if (vkGetQueryPoolResults(ctx.device, cv2WxQuery, 2 * cv2WxSlot, 2, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) ==
            VK_SUCCESS)
        {
            cv2WxBakeMs = (float)((double)(ts[1] - ts[0]) * ctx.timestampPeriodNs * 1e-6);
            cv2WxLastBakeFaces = cv2WxStampedFaces[cv2WxSlot];
            const float per = cv2WxBakeMs / std::max(cv2WxLastBakeFaces, 0.25f);
            cv2WxBakeMsPerFace += (per - cv2WxBakeMsPerFace) * 0.1f;
        }
    }
    cv2WxStamped[cv2WxSlot] = false;
    if (!cv2WxQuery && ctx.timestampPeriodNs > 0.0)
    {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2 * VulkanContext::kMaxFramesInFlight;
        if (vkCreateQueryPool(ctx.device, &qi, nullptr, &cv2WxQuery) != VK_SUCCESS)
            cv2WxQuery = VK_NULL_HANDLE;
    }
    fillCloudsV2Params(ctx, cpc);   // cloud_march.comp reads the v2 UBO (beams, debug views) either way
    // (A picture being taken waits for the storms' volumes; a frame on the screen takes what has come.)
    const bool volWait = cv2HqHistWeight > 0.0f;
    if (!stormsUpdatedEarly)        // (in time warp: already, at the top of recordCompute)
    {
        if (!volWait) stormVolStream(ctx, cmd, false);
        updateStorms();             // the storm objects' towers at this sim time (march, lightning, beams, clipmap)
    }
    if (volWait) stormVolWait(ctx);
    stormsUpdatedEarly = false;
    stormsMainPathLast = true;
    weatherFillDustGrid();          // the haboobs' dust walls round the observer (the march draws them as cloud)
    // The weather cube keeps evolving with the clouds off: the flat stand-ins (sat_sky.frag's flat layers,
    // SKY_LITE, Potato's deck, reflections and probes) read it.
    recordWeatherEvolution(cmd);
    // The Sun / sky colour table: a function of the scattering gains alone, baked when one changes (and on the
    // first frame). The march samples it; the sky pass reads its multiple-scattering function and ground sky light
    // out of the flash buffer (cv2SkyPsi, cv2GroundSky), the SKY_LITE variant too (2026-11-21: Planetarium's twilight).
    // Evaluated BEFORE the cv2FullDeferred return so Planetarium booted directly on a light tier still bakes its LUT.
    const bool sunLutStale = cv2SunLutStale();
    auto bakeSunLut = [&]() { recordSunLut(cmd); };
    // Knockout 32768 (Planetarium, Potato): nothing else of clouds v2 is recorded but the sky's aerial-perspective volume
    // (not on Potato) — no march, resolve, far layer,
    // lightning (so no bolts, rain particles, thunder or rain sound: they key on cv2LightningRanThisFrame /
    // cloudsV2LightningActive()), no tiles, and no barriers (each one restarts the compute encoder on MoltenVK).
    // cloud_march.comp ignores the stale resolved images under the same bit, and the history restarts after.
    if (cloudsV2Off() || cv2FullDeferred || !cv2ResolvePipeline)
    {
        // ... but for the Sun table's bake, on the frames a scattering gain changed (the first one): Planetarium's sky
        // reads its multiple scattering and ground sky light (SKY_LITE; an app started on that tier never ran the bake,
        // and the tables would be zeros: no twilight). (Potato's own bake: recordPotatoSky.)
        if (sunLutStale)
        {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &cv2MarchDescSet, 0, nullptr);
            vkCmdPushConstants(cmd, cv2MarchPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
            bakeSunLut();
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
        if (cloudsV2Off() && !lightSkyOn())
        {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &cv2MarchDescSet, 0, nullptr);
            vkCmdPushConstants(cmd, cv2MarchPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
            if (cv2BvSites == 0 && cv2BvHdrLive && cv2BvPipelines[4])
            {   // the beam sites' light on the ground, left from before the clouds went off (as below)
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[4]);
                vkCmdDispatch(cmd, kBvSites * kBvNX * kBvNY / 64, 1, 1);
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                cv2BvHdrLive = false;
            }
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,   // (the Sun table, the eye's height)
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            recordSkyAp(cmd, cpc, false);
        }
        cv2HistoryValid = false;
        cv2ScreenResetOnly = false;   // the Sun shadow grids are not baked meanwhile
        return;
    }
    if (cv2PassQuery)
    {
        vkCmdResetQueryPool(cmd, cv2PassQuery, passBase, kCv2PassStamps);
        cv2PassStampNext = 0;
        cv2PassStampTo(cmd, 0);   // start
    }

    // Lazy beam light volumes: allocate 96 MB + compile 5 beamvol pipelines only when a beam site is active.
    if (cv2BvSites > 0 && !cv2BvAllocated)
        ensureCv2BeamVol(ctx);

    // scene_depth.comp wrote terrainFrameBuf (the eye height) this frame.
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    VkDescriptorSet marchSetCur = (cv2HistParity == 0u) ? cv2MarchDescSet : cv2MarchDescSetAlt;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &marchSetCur, 0, nullptr);
    vkCmdPushConstants(cmd, cv2MarchPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    recordStormMap(cmd);   // the congestus storms (storm_model 2), before anything reads them
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &marchSetCur, 0, nullptr);
    // The Sun / sky colour table (bakeSunLut above). The march, below, samples it.
    if (sunLutStale)
        bakeSunLut();
    // THE SMALL PASSES RUN BESIDE THE MARCH (2026-12-22, clouds.md "The staged march"). None of them fills the GPU, and one
    // after another each waited for the last one's slowest thread. The walk and the light march read nothing they write
    // (the shading reads the flash buffer: the lightning, the Sun volume and the Sun-horizon map), so with the staged march
    // they go into its three slots, where only the slot's own barrier follows. pass_ms then has their time in the march's
    // three. clouds_v2.pass_overlap 0 = one after another, as before (the A/B, and a pass's own time).
    const bool staged = cv2MarchStages > 0.5f && cv2LastSpv[0].empty() && cv2RayBuf && (cv2DebugView == 0 || cv2DebugView == 11);
    const bool beside = staged && cv2PassOverlap > 0.5f && cloudsV2MarchRuns();
    // (the frame + 25% past each edge at quarter resolution: (3 x size + 7) / 8, == the shader's)
    const uint32_t qw = (3 * ctx.swapExtent.width + 7) / 8, qh = (3 * ctx.swapExtent.height + 7) / 8;
    const bool seaRefl = cv2SeaReflPipeline && cv2SeaReflMode > 0.5f;
    auto recordSeaMips = [&]()
    {
        // The sea reflection's mips 4-6 from level 3 (the first dispatch wrote levels 0-3 per 16x16 tile): one 8x8 workgroup per 64x64 texels.
        if (seaRefl && cv2SeaReflMipPipeline)
        {
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2SeaReflMipPipeline);
            vkCmdDispatch(cmd, (qw + 63) / 64, (qh + 63) / 64, 1);
        }
    };
    auto recordFar = [&]()
    {
        // The far cloud layer (review 18): full resolution, read by sat_sky.frag (imageLoad) this frame, after
        // the previous frame's fragment reads of it.
        const float farBlend = cloudFarBlend();
        if (cv2FarPipeline && farBlend > 0.0f)
        {
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2FarPipeline);
            vkCmdDispatch(cmd, (ctx.swapExtent.width + 15) / 16, (ctx.swapExtent.height + 15) / 16, 1);
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    };
    auto recordSea = [&]()
    {
        // The sea's cloud reflection (2026-11-15): quarter-res, into two regions of the far layer's image (it never runs with
        // the far layer: cv2SeaReflMode), read by sat_sky.frag (imageLoad) this frame. After the beam light volume's bake, which
        // lights the clouds it mirrors.
        if (seaRefl)
        {
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2SeaReflPipeline);
            vkCmdDispatch(cmd, (qw + 15) / 16, (qh + 15) / 16, 1);   // (a thread a 2x2 block)
            if (!beside)
                recordSeaMips();
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    };
    auto recordLight = [&]()
    {
        // This frame's lightning flashes (one workgroup): cloud_march.comp draws them after the resolve.
        if (cv2LightningPipelines[0])
        {
            // 0 the flash list, 1-4 the rain map, then the Sun transmittance volume (S3: logical workgroups 5-6 level 0, 7-9
            // levels 1-3, 10-17 catch-up), each split over kCv2StvG = 8 physical workgroups of 32 rays x 8 threads
            // (cloud_v2_lightning.comp, 2026-10-23: keep the two in step).
            constexpr uint32_t kCv2StvG = 8;
            // + 4: the cloud over the ground (cv2Vt, one of its 5 levels a frame: 1024 columns); + kCv2RzG (24): the heavy
            // rain's lightning zones, a 64th of the globe's storm bins a frame (cv2RainZone, Phase 5A).
            constexpr uint32_t kCv2RzG = 24;
            // One dispatch, or in the browser its parts (kCv2LtSpv): the same workgroups, the flashes last.
            constexpr uint32_t kWgs[5] = {4, 13 * kCv2StvG, 4, kCv2RzG, 1};
            for (int i = 0; i < kCv2LtParts; ++i)
            {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2LightningPipelines[(i + 1) % kCv2LtParts]);
                // (+ after a hop level 2 of the volume, half of it a frame: cv2StvHop)
                const uint32_t hopWgs = cv2StvHop > 0 ? 32 * kCv2StvG : 0;
                vkCmdDispatch(cmd, kCv2LtParts == 1 ? kWgs[0] + kWgs[1] + kWgs[2] + kWgs[3] + kWgs[4] + hopWgs : kWgs[i] + (i == 1 ? hopWgs : 0), 1, 1);
            }
            // The rain particles (main pass, vertex stage) read the rain map and the light at the eye it just wrote.
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT);
            cv2LightningRanThisFrame = true;
            // Per frame slot (frames in flight): the host reads this frame's answers from the slot's copy of the head.
            tornadoProbeRanS[ctx.frameSlot] = true;   // (threads 2-5 answered the tornado columns: weatherFillTornadoes)
            cv2LightningObsDirS[ctx.frameSlot] = glm::dvec3(cpc.obsECEFDir); // the frame its flash list is in
            cv2LightningObsDirValidS[ctx.frameSlot] = true;
        }
    };
    auto recordHorizon = [&]()
    {
        // The terrain Sun-horizon map (2026-10-22): one thread per line, 4 x 128 x 128; after the lightning pass (it reads the
        // volume's axes, cv2SunProf), before the froxels, the sky pass and the fog march, which read it.
        if (cv2TshPipeline && cv2TshOnNow)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2TshPipeline);
            vkCmdDispatch(cmd, 4 * 128 * 128 / 64, 1, 1);
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    };
    auto recordLand = [&]() { recordWaterLand(cmd, ctx, cpc, marchSetCur, beside); };   // the land the water mirrors, into the far layer's image (water_land.comp)
    auto recordFroxels = [&]()
    {
        // The god rays' froxel volume (EXPERIMENT): from this frame's Sun shadow bakes, for the sky pass (fragment).
        if (cv2FroxPipeline && cv2FroxActiveNow)
        {
            if (!beside)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2FroxPipeline);
            vkCmdDispatch(cmd, (kCv2FroxX + 7) / 8, (kCv2FroxY + 7) / 8, kCv2FroxZ / 4);
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    };
    auto recordAp = [&]() { recordSkyAp(cmd, cpc, beside); };
    if (!beside)
    {
        recordFar();
        recordLand();
    }
    cv2PassStampTo(cmd, 1);   // Sun LUT + far layer + the sea's land reflection
    // At full blend the layer is the clouds: no march, no resolve (cloud_march.comp fades their output out by
    // farBlend, so the stale resolved image is never seen). The history restarts on the way back down.
    // (Unless the march keeps the storms, cloudFarKeep: then it runs for the towers and shields alone.)
    if (!cloudsV2MarchRuns())
    {
        recordSea();   // (beside is false without the march)
        cv2PassStampTo(cmd, 12);
        cv2HistoryValid = false;
        cv2ScreenResetOnly = false;   // the Sun shadow grids are not baked meanwhile
        return;
    }
    // Ping-pong cloud history: flip parity so this frame reads last frame's resolved image as history
    // and writes directly into the opposite slot — zero per-frame vkCmdCopyImage copies.
    cv2HistParity ^= 1u;
    marchSetCur = (cv2HistParity == 0u) ? cv2MarchDescSet : cv2MarchDescSetAlt;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &marchSetCur, 0, nullptr);
    if (!beside)
    {
        recordLight();
        recordFlashVolumes(cmd, ctx);   // the cloud around this frame's new flash emitters (cloud_v2_flashvol.comp)
    }
    cv2PassStampTo(cmd, 2);   // lightning: flashes, rain map, the Sun transmittance volume
    // The beam light volume (2026-11-24, cloud_v2_beamvol.comp): density (a quarter of each box's z levels), the beams' ray
    // maps, the gather. Timed with the terrain Sun-horizon map's stamp (pass "sun_horizon").
    if (cv2BvSites == 0 && cv2BvHdrLive && cv2BvPipelines[4])
    {   // the sites are gone: write the ground's headers off once (the sky pass lights the ground from them)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[4]);
        vkCmdDispatch(cmd, kBvSites * kBvNX * kBvNY / 64, 1, 1);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        cv2BvHdrLive = false;
    }
    if (cv2BvSites > 0 && cv2BvPipelines[0] && cv2BvPipelines[1] && cv2BvPipelines[2] && cv2BvPipelines[3] && cv2BvPipelines[4])
    {
        cv2BvHdrLive = true;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[0]);
        vkCmdDispatch(cmd, kBvNX / 4, kBvNY / 4, (cv2BvFullBakeNow ? (uint32_t)kBvNZ : 16u) / 4u * cv2BvSites);
        // (READ | WRITE: the gather rewrites plane 1's texels the density pass just wrote, keeping their density)
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        if (cv2BvBeams > 0)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[1]);
            vkCmdDispatch(cmd, (cv2BvBeams * kBvRays * kBvRays + 63) / 64, 1, 1);
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[2]);
        vkCmdDispatch(cmd, kBvNX / 4, kBvNY / 4, ((cv2BvFullBakeNow || cv2BvGainFlipNow) ? (uint32_t)kBvNZ / 4u : (uint32_t)kBvNZ / 8u) * cv2BvSites);   // half the z blocks a frame (all on slot handover and when the gain set changed)
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[4]);
        vkCmdDispatch(cmd, kBvSites * kBvNX * kBvNY / 64, 1, 1);   // (every slot: an empty one writes its header off)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2BvPipelines[3]);
        vkCmdDispatch(cmd, (kBvShX * kBvShY + 63) / 64, 1, 1);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (!beside)
    {
        recordSea();
        recordHorizon();
    }
    cv2PassStampTo(cmd, 3);   // the beam light volume, the sea's cloud reflection, the terrain Sun-horizon map
    if (!beside)
        recordFroxels();
    cv2PassStampTo(cmd, 4);   // the god rays' froxels
    if (!beside)
        recordAp();
    cv2PassStampTo(cmd, 5);   // the aerial-perspective volume
    // The cloud density clipmap (EXPERIMENT, cv2_cdc.glsl): stale cells re-baked within the budget; the march reads it.
    if (cv2CdcPipeline && cv2CdcBakePipeline && cv2CdcActive)
    {
        vkCmdFillBuffer(cmd, cv2CdcBuf, 0, 4, 0);   // the list's count
        memoryBarrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2CdcPipeline);
        // Only the levels the march reads (cdcB.w, "cdc max level", 6 by default; cv2_cdc.glsl returns "unknown" past it):
        // the check walked all 8 (8.4M cells a frame, ~0.5-1 ms whatever the view) and baked stale cells of levels no
        // lookup ever reads (2026-10-24, perf). A slot's index is level-major, so the first levels' workgroups are theirs.
        const uint32_t cdcLevels = (uint32_t)std::clamp((int)cv2CdcMaxLevel, 0, 8);
        if (cdcLevels > 0)
            vkCmdDispatch(cmd, kCv2CdcCells / 8u * cdcLevels / 256u, 1, 1);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2CdcBakePipeline);
        vkCmdDispatch(cmd, kCv2CdcListCap * 4 / 256, 1, 1);   // 4 lanes a listed cell; past the count they return
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    cv2PassStampTo(cmd, 6);   // layer shadow map + clipmap bake
    if (cv2AdaptiveNow)
    {
        // Pass A lists its full-rate tiles: clear the flags and the indirect args {pad, 0, 1, 1}.
        vkCmdFillBuffer(cmd, cv2TileBuf, 16, 8 * kCv2MaxTiles, 0);
        const uint32_t hdr[4] = {0u, 0u, 1u, 1u};
        vkCmdUpdateBuffer(cmd, cv2TileBuf, 0, sizeof(hdr), hdr);
        memoryBarrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        // The tile classification: one 16x16 workgroup per 32x32 tile (the sparse grid's dispatch).
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2TilesPipeline);
        vkCmdDispatch(cmd, (cv2QuarterW + 15) / 16, (cv2QuarterH + 15) / 16, 1);
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    if (cv2SmoothNow)
    {
        // Smooth tiles: clear the flags and the list's header {count, dispatch x = 0, 1, 1}, then classify (one 16x16
        // workgroup per 32x32 tile, the sparse grid's dispatch).
        vkCmdFillBuffer(cmd, cv2TileBuf, 16, 8 * kCv2MaxTiles, 0);
        const uint32_t hdr[4] = {0u, 0u, 1u, 1u};
        vkCmdUpdateBuffer(cmd, cv2TileBuf, 0, sizeof(hdr), hdr);
        memoryBarrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2TilesSmoothPipeline);
        vkCmdDispatch(cmd, (cv2QuarterW + 15) / 16, (cv2QuarterH + 15) / 16, 1);
        // (pass A reads the flags, pass F the list and its indirect args)
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
    }
    cv2PassStampTo(cmd, 7);   // adaptive-rate tiles
    const uint32_t kBk = std::max(cv2SparseBlockNow, 2u);
    const uint32_t gw = cv2HalfRateNow ? (cv2HalfW + 1) / 2 : cv2FullRateNow ? cv2HalfW : (cv2HalfW + kBk - 1) / kBk;
    const uint32_t gh = cv2FullRateNow ? cv2HalfH : (cv2HalfH + kBk - 1) / kBk;
    const uint32_t mgx = (gw + cv2MarchWg[0] - 1) / cv2MarchWg[0], mgy = (gh + cv2MarchWg[1] - 1) / cv2MarchWg[1];
    auto besideSlot = [&](int slot)
    {
        if (slot == 0) { recordFar(); recordSea(); recordLight(); }
        else if (slot == 1) { recordSeaMips(); recordHorizon(); recordFlashVolumes(cmd, ctx); }
        else
        {
            recordLand();
            recordFroxels();
            recordAp();
            if (waterLandNow_ > 0.0f)   // (the sky pass and the points in the water read it)
                memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    };
    if (beside)   // (their targets are free of the last frame's draws; the slots' barriers end them)
        memoryBarrier(cmd, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    cv2StagedNow = staged && recordCv2StagedMarch(cmd, ctx, gw, gh, dustGpuOn, beside ? std::function<void(int)>(besideSlot) : nullptr);
    if (!cv2StagedNow && beside)   // (the grid did not fit the rays' buffer: nothing was recorded)
        for (int slot = 0; slot < 3; ++slot)
        {
            besideSlot(slot);
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }
    if (!cv2StagedNow)
    {
        // (perf pass 4) the march without the haboob code while no dust wall is in the grid: its code alone cost 0.5-1 ms
        cv2EnsureOneMarch(ctx, dustGpuOn);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, dustGpuOn ? cv2MarchPipeline : cv2MarchNoDustPipeline);
        vkCmdDispatch(cmd, mgx, mgy, 1);
        if (cv2SmoothNow)
        {
            // Pass F (four smooth tiles a workgroup, args from the classification), with no barrier after pass A: they write
            // different slots of the sparse grid, so the GPU runs both together (with one between them, each dispatch's tail
            // idled the GPU: pass F cost twice its share of rays).
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, dustGpuOn ? cv2MarchPassFPipeline : cv2MarchPassFNoDustPipeline);
            vkCmdDispatchIndirect(cmd, cv2TileBuf, 4);
        }
        cv2PassStampTo(cmd, 10);   // march (pass A, and the smooth tiles' pass F)
        if (cv2AdaptiveNow)
        {
            // Pass B: 4 workgroups (16x16) per listed 32x32 tile, dispatched from the args pass A counted.
            memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, dustGpuOn ? cv2MarchPassBPipeline : cv2MarchPassBNoDustPipeline);
            vkCmdDispatchIndirect(cmd, cv2TileBuf, 4);
        }
    }
    if (cv2SmoothNow)
    {
        // The fill of the smooth tiles' other slots, from what pass F and pass A wrote.
        memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2TilesFillPipeline);
        vkCmdDispatch(cmd, (cv2QuarterW + 15) / 16, (cv2QuarterH + 15) / 16, 1);
    }
    cv2PassStampTo(cmd, 11);   // march pass B / the smooth tiles' fill

    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2ResolvePipeline);
    VkDescriptorSet resolveSetCur = (cv2HistParity == 0u) ? cv2ResolveDescSet : cv2ResolveDescSetAlt;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2ResolvePipeLayout, 0, 1, &resolveSetCur, 0, nullptr);
    vkCmdPushConstants(cmd, cv2ResolvePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    vkCmdDispatch(cmd, (cv2HalfW + 11) / 12, (cv2HalfH + 11) / 12, 1);   // (12 x 12: whole blocks at every spacing)

    // Resolved -> cloud_march (compute read). History ping-pong requires no vkCmdCopyImage!
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    cv2PassStampTo(cmd, 12);   // resolve
}

void SatelliteSim::cv2PassStampTo(VkCommandBuffer cmd, uint32_t id)
{
    if (!cv2PassQuery)
        return;
    const uint32_t slot = ctx_ ? ctx_->frameSlot : 0u;
    for (; cv2PassStampNext <= id && cv2PassStampNext < kCv2PassStamps; ++cv2PassStampNext)
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, cv2PassQuery, slot * kCv2PassStamps + cv2PassStampNext);
    if (cv2PassStampNext == kCv2PassStamps)
        cv2PassStampsWrittenS[slot] = true;
}

// ─── The droplets' Mie phase (2026-10-22, tools/make_mie_lut.py) ───────────────────────────────────────────────────
// assets/textures/cloud_mie.rgba16f: 'SLMI', NA, NR, r_eff[NR], g[NR][3], then NR rows of NA RGBA16F texels (4 pi p / 8).
// Missing: a 1x1 texel and no rows (the share is then forced to 0: Henyey-Greenstein as before).
void SatelliteSim::createCloudMie(VulkanContext &ctx)
{
    loadMieTable(ctx, "assets/textures/cloud_mie.rgba16f", cv2MieImg, cv2MieMem, cv2MieView, cv2MieReff);
    if (cv2MieReff.empty())
        Log::line("init: cloud Mie table missing (tools/make_mie_lut.py): Henyey-Greenstein only");
    else
    {   // The droplet phase finds a radius's row by a fit to the table's radii (cloud_v2_march.comp cv2MicroRowV): say
        // when the table no longer matches it (rows mis-picked: the phases stay plausible, the sizes do not).
        float err = 0.0f;
        for (size_t i = 0; i < cv2MieReff.size(); ++i)
        {
            const float L = std::log(std::max(cv2MieReff[i], 0.1f));
            err = std::max(err, std::abs((-0.12333f * L + 6.15259f) * L - 8.45660f - (float)i));
        }
        if (err > 0.3f)
            Log::line("init: WARNING cloud Mie table radii no longer match the droplet phase's row fit (off by "
                      + std::to_string(err) + " rows): refit cv2MicroRowV");
    }
    // (2026-11-15) the rocket exhaust's ice (make_mie_lut.py --ice): plume_mie.glsl maps a radius to its row as
    // 11 ln(r / 0.05) / ln 60, so the table must be those 12 radii
    loadMieTable(ctx, "assets/textures/plume_mie.rgba16f", plumeMieImg, plumeMieMem, plumeMieView, plumeMieReff);
    if (plumeMieReff.size() != 12 || std::abs(plumeMieReff.front() - 0.05f) > 1e-3f || std::abs(plumeMieReff.back() - 3.0f) > 1e-2f)
    {
        if (!plumeMieReff.empty())
            Log::line("init: WARNING plume Mie table radii are not plume_mie.glsl's (0.05-3 um, 12 rows): Mie plumes off");
        else
            Log::line("init: plume Mie table missing (tools/make_mie_lut.py --ice): plumes keep their Henyey-Greenstein phase");
        plumeMieReff.clear();
    }
}

void SatelliteSim::loadMieTable(VulkanContext &ctx, const char *path, VkImage &img, VmaAllocation &mem, VkImageView &view,
                                std::vector<float> &reffOut)
{
    uint32_t na = 1, nr = 1;
    std::vector<uint16_t> data(4, 0);
    reffOut.clear();
    {
        Log::line(std::string("init: texture: ") + path);
        if (FILE *f = std::fopen(path, "rb"))
        {
            char magic[4] = {};
            uint32_t hdr[2] = {};
            if (std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "SLMI", 4) == 0 && std::fread(hdr, 4, 2, f) == 2
                && hdr[0] >= 2 && hdr[0] <= 16384 && hdr[1] >= 1 && hdr[1] <= 256)
            {
                std::vector<float> reff(hdr[1]), g((size_t)hdr[1] * 3);
                std::vector<uint16_t> d((size_t)hdr[0] * hdr[1] * 2 * 4);   // the phase rows, then the structure rows
                if (std::fread(reff.data(), 4, reff.size(), f) == reff.size() && std::fread(g.data(), 4, g.size(), f) == g.size()
                    && std::fread(d.data(), 2, d.size(), f) == d.size())
                {
                    na = hdr[0];
                    nr = hdr[1] * 2;
                    data.swap(d);
                    reffOut = reff;
                }
            }
            std::fclose(f);
        }
    }
    const VkDeviceSize total = (VkDeviceSize)data.size() * 2;
    VkBuffer stageBuf;
    VmaAllocation stageMem;
    ctx.createBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stageBuf, stageMem);
    {
        void *mapped;
        vmaMapMem(ctx.device, stageMem, 0, total, 0, &mapped);
        std::memcpy(mapped, data.data(), (size_t)total);
        vmaUnmapMem(ctx.device, stageMem);
    }
    ctx.createImage(na, nr, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    img, mem, 1);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {na, nr, 1};
    vkCmdCopyBufferToImage(cmd, stageBuf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, stageBuf, nullptr);
    vmaFreeMem(ctx.device, stageMem, nullptr);
    view = makeView(ctx.device, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 1);
}

// ─── The ice crystals' traced halo table (2026-11-10, optics, tools/make_ice_optics.py) ──────────────────────────────
// assets/textures/ice_optics.rgba8: 'SLIO', NT, H, NE, NP, PMAX, NRAND, NPOP, then NE layers x H rows x NT texels of RGBA8
// (the layout cv2_optics.glsl spells out: theta from the light x phi about it per crystal population x the light's
// elevation). Missing, or of another layout than the shader's constants: a 1x1x1 texel and cv2IceOpticsLoaded false, so
// cv2.optics.x is 0 and the march draws the analytic lobes as before.
void SatelliteSim::createCloudIceOptics(VulkanContext &ctx)
{
    uint32_t nt = 1, h = 1, ne = 1;
    std::vector<uint8_t> data(4, 0);
    cv2IceOpticsLoaded = false;
    if (!phone::active()) // (11 MB; read by the volumetric clouds and the rain particles alone: a phone has neither)
    {
        const char *path = "assets/textures/ice_optics.rgba8";
        Log::line(std::string("init: texture: ") + path);
        if (FILE *f = std::fopen(path, "rb"))
        {
            char magic[4] = {};
            uint32_t hdr[4] = {}, tail[2] = {};
            float pmax = 0.0f;
            if (std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "SLIO", 4) == 0 && std::fread(hdr, 4, 4, f) == 4
                && std::fread(&pmax, 4, 1, f) == 1 && std::fread(tail, 4, 2, f) == 2
                && hdr[0] == 244 && hdr[1] == 277 && hdr[2] == 43 && hdr[3] == 91 && std::fabs(pmax - 512.0f) < 1e-3f)
            {
                std::vector<uint8_t> d((size_t)hdr[0] * hdr[1] * hdr[2] * 4);
                if (std::fread(d.data(), 1, d.size(), f) == d.size())
                {
                    nt = hdr[0];
                    h = hdr[1];
                    ne = hdr[2];
                    data.swap(d);
                    cv2IceOpticsLoaded = true;
                }
            }
            std::fclose(f);
        }
        if (!cv2IceOpticsLoaded)
            Log::line("init: ice optics table missing or of another layout (tools/make_ice_optics.py): analytic halos");
        else
            Log::line("init: ice optics table " + std::to_string(nt) + "x" + std::to_string(h) + "x" + std::to_string(ne)
                      + " RGBA8, " + std::to_string(data.size() / 1024) + " KB");
    }
    const VkDeviceSize total = (VkDeviceSize)data.size();
    VkBuffer stageBuf;
    VmaAllocation stageMem;
    ctx.createBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stageBuf, stageMem);
    {
        void *mapped;
        vmaMapMem(ctx.device, stageMem, 0, total, 0, &mapped);
        std::memcpy(mapped, data.data(), (size_t)total);
        vmaUnmapMem(ctx.device, stageMem);
    }
    ctx.createImage(nt, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    cv2IceOpticsImg, cv2IceOpticsMem, 1, ne);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = cv2IceOpticsImg;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {nt, h, ne};
    vkCmdCopyBufferToImage(cmd, stageBuf, cv2IceOpticsImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, stageBuf, nullptr);
    vmaFreeMem(ctx.device, stageMem, nullptr);
    cv2IceOpticsView = makeView(ctx.device, cv2IceOpticsImg, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, 0, 1, 1);
}

// ─── Cloud morphology (review 17) ─────────────────────────────────────────────────────────────────
// assets/textures/cloud_morph.rgba8 (tools/make_cloud_morph.py): raw square RGBA8, its size from the file's
// length (no decoding at launch, docs/FREEZES.md); mips box-filtered here. Without the file a 1x1 mid-grey
// texel: every morphology is then 0 (no structure), so the far field falls back to the Perlin's share.
void SatelliteSim::createCloudMorph(VulkanContext &ctx)
{
    uint32_t n = 1;
    std::vector<unsigned char> data(4, 128);
    {
        const char *path = "assets/textures/cloud_morph.rgba8";
        Log::line(std::string("init: texture: ") + path);
        if (FILE *f = std::fopen(path, "rb"))
        {
            std::fseek(f, 0, SEEK_END);
            const long bytes = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            const uint32_t side = (uint32_t)std::lround(std::sqrt((double)std::max(bytes, 0L) / 4.0));
            if (side >= 16 && side <= 8192 && (long)side * side * 4 == bytes)
            {
                std::vector<unsigned char> d((size_t)bytes);
                if (std::fread(d.data(), 1, d.size(), f) == d.size())
                {
                    data.swap(d);
                    n = side;
                }
            }
            std::fclose(f);
        }
        if (n == 1)
            Log::line("init: cloud morphology missing (tools/make_cloud_morph.py): neutral texel");
    }
    uint32_t mips = 1;
    while ((n >> mips) > 0)
        ++mips;
    std::vector<std::vector<unsigned char>> levels(mips);
    levels[0] = std::move(data);
    for (uint32_t m = 1; m < mips; ++m)
    {
        const uint32_t pn = n >> (m - 1), cn = std::max(1u, n >> m);
        levels[m].resize((size_t)cn * cn * 4);
        const unsigned char *src = levels[m - 1].data();
        for (uint32_t y = 0; y < cn; ++y)
            for (uint32_t x = 0; x < cn; ++x)
                for (uint32_t c = 0; c < 4; ++c)
                {
                    const uint32_t x0 = 2 * x, y0 = 2 * y, x1 = std::min(x0 + 1, pn - 1), y1 = std::min(y0 + 1, pn - 1);
                    const uint32_t s = src[(y0 * pn + x0) * 4 + c] + src[(y0 * pn + x1) * 4 + c] +
                                       src[(y1 * pn + x0) * 4 + c] + src[(y1 * pn + x1) * 4 + c];
                    levels[m][(y * cn + x) * 4 + c] = (unsigned char)((s + 2) / 4);
                }
    }
    VkDeviceSize total = 0;
    for (auto &lv : levels)
        total += lv.size();
    VkBuffer stageBuf;
    VmaAllocation stageMem;
    ctx.createBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stageBuf, stageMem);
    std::vector<VkBufferImageCopy> regions(mips);
    {
        void *mapped;
        vmaMapMem(ctx.device, stageMem, 0, total, 0, &mapped);
        VkDeviceSize off = 0;
        for (uint32_t m = 0; m < mips; ++m)
        {
            std::memcpy((unsigned char *)mapped + off, levels[m].data(), levels[m].size());
            regions[m] = {};
            regions[m].bufferOffset = off;
            regions[m].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
            regions[m].imageExtent = {std::max(1u, n >> m), std::max(1u, n >> m), 1};
            off += levels[m].size();
        }
        vmaUnmapMem(ctx.device, stageMem);
    }
    ctx.createImage(n, n, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    cv2MorphImg, cv2MorphMem, mips);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = cv2MorphImg;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkCmdCopyBufferToImage(cmd, stageBuf, cv2MorphImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips, regions.data());
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, stageBuf, nullptr);
    vmaFreeMem(ctx.device, stageMem, nullptr);
    cv2MorphView = makeView(ctx.device, cv2MorphImg, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 0, mips, 1);
}

// ─── S9: the full-resolution combine (2026-10-22, .plans/CLOUD_REBUILD_PLAN.md 4e) ─────────────────────────────────
// "Full-resolution clouds" (clouds_v2.full_res): the v2 march and resolve run on the full render grid
// (computeCloudExtent), cloud_march.comp composites at half res into cmHalf* (A, B and the composite's derivatives
// with respect to the cloud), and cloud_v2_combine.comp writes the final cloud targets A/B at full res. Off, the four
// half images are 1x1 and nothing here runs.
// Set: 0 CloudParams, 1-4 the half images (A, B, dB, dA), 5/6 the resolved colour / depth, 7/8 the final targets.
void SatelliteSim::createCloudCombine(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    const VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    cv2CombineDescLayout = makeSetLayout(dev, {UBO, TEX, TEX, TEX, TEX, TEX, TEX, IMG, IMG});
    VkDescriptorPoolSize ps[3] = {{UBO, 2}, {TEX, 12}, {IMG, 4}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 2;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &cv2CombineDescPool);
    VkDescriptorSetLayout lays[2] = {cv2CombineDescLayout, cv2CombineDescLayout};
    VkDescriptorSet sets[2];
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = cv2CombineDescPool;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = lays;
    vkAllocateDescriptorSets(dev, &ai, sets);
    cv2CombineDescSet = sets[0];
    cv2CombineDescSetAlt = sets[1];
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &cv2CombineDescLayout;
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudMarchPC)};   // the camera (smoke air split)
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(dev, &pli, nullptr, &cv2CombinePipeLayout);
    cv2CombinePipeline = makeComputePipeline(ctx, "shaders/cloud_v2_combine.comp.spv", cv2CombinePipeLayout);
    VkDescriptorBufferInfo cp{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
    VkWriteDescriptorSet w[2] = {
        bufferWrite(cv2CombineDescSet, 0, UBO, &cp),
        bufferWrite(cv2CombineDescSetAlt, 0, UBO, &cp)};
    frameSafeUpdateDescriptorSets(dev, 2, w, 0, nullptr);
}

void SatelliteSim::createCloudCombineTargets(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    const bool on = !cv2FullDeferred && cv2FullResActive();
    const VkExtent2D he = on ? computeHalfExtent(ctx) : VkExtent2D{1, 1};
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    for (int i = 0; i < 4; ++i)
    {
        VkExtent2D e = he;
        if (i == 2 && phone::active() && !on) // (a phone's aurora in four layers: SatelliteSimPhoneAurora.cpp)
            e = computeHalfExtent(ctx), e.width = (e.width + 1) / 2 * 2, e.height = (e.height + 1) / 2 * 2, ++cloudTargetsGen_;
        ctx.createImage(e.width, e.height, VK_FORMAT_R16G16B16A16_SFLOAT,
                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, cmHalfImg[i], cmHalfMem[i]);
        cmHalfView[i] = makeView(dev, cmHalfImg[i], VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 1);
        ctx.imageBarrier(cmd, cmHalfImg[i], 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    ctx.endOneTimeCommands(cmd);

    const VkDescriptorType TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    VkDescriptorImageInfo halfIn[4], halfOut[4];
    for (int i = 0; i < 4; ++i)
    {
        halfIn[i] = {cloudMarchSampler, cmHalfView[i], VK_IMAGE_LAYOUT_GENERAL};
        halfOut[i] = {VK_NULL_HANDLE, cmHalfView[i], VK_IMAGE_LAYOUT_GENERAL};
    }
    VkDescriptorImageInfo res0{cv2ClampSampler, cv2ResolvedView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo res1{cv2ClampSampler, cv2HistoryView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo resDepth{cv2ClampSampler, cv2ResolvedDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo finalA{VK_NULL_HANDLE, cloudMarchTargetAView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo finalB{VK_NULL_HANDLE, cloudMarchTargetBView, VK_IMAGE_LAYOUT_GENERAL};
    std::vector<VkWriteDescriptorSet> w;
    w.reserve(24);
    for (int p = 0; p < 2; ++p)
    {
        VkDescriptorSet cb = p == 0 ? cv2CombineDescSet : cv2CombineDescSetAlt;
        VkDescriptorSet cm = p == 0 ? cloudMarchDescSet : cloudMarchDescSetAlt;
        w.push_back(imageWrite(cb, 1, TEX, &halfIn[0]));
        w.push_back(imageWrite(cb, 2, TEX, &halfIn[1]));
        w.push_back(imageWrite(cb, 3, TEX, &halfIn[2]));
        w.push_back(imageWrite(cb, 4, TEX, &halfIn[3]));
        w.push_back(imageWrite(cb, 5, TEX, p == 0 ? &res0 : &res1));
        w.push_back(imageWrite(cb, 6, TEX, &resDepth));
        w.push_back(imageWrite(cb, 7, IMG, &finalA));
        w.push_back(imageWrite(cb, 8, IMG, &finalB));
        if (cm)
        {
            w.push_back(imageWrite(cm, 5, IMG, on ? &halfOut[0] : &finalA));
            w.push_back(imageWrite(cm, 6, IMG, on ? &halfOut[1] : &finalB));
            w.push_back(imageWrite(cm, 24, IMG, &halfOut[2]));
            w.push_back(imageWrite(cm, 25, IMG, &halfOut[3]));
        }
    }
    frameSafeUpdateDescriptorSets(dev, (uint32_t)w.size(), w.data(), 0, nullptr);
}

void SatelliteSim::destroyCloudCombineTargets(VkDevice device)
{
    for (int i = 0; i < 4; ++i)
    {
        if (cmHalfView[i]) vkDestroyImageView(device, cmHalfView[i], nullptr);
        if (cmHalfImg[i]) vkDestroyImage(device, cmHalfImg[i], nullptr);
        if (cmHalfMem[i]) vmaFreeMem(device, cmHalfMem[i], nullptr);
        cmHalfView[i] = VK_NULL_HANDLE;
        cmHalfImg[i] = VK_NULL_HANDLE;
        cmHalfMem[i] = VK_NULL_HANDLE;
    }
}

void SatelliteSim::destroyCloudCombine(VkDevice device)
{
    if (cv2CombinePipeline) vkDestroyPipeline(device, cv2CombinePipeline, nullptr);
    if (cv2CombinePipeLayout) vkDestroyPipelineLayout(device, cv2CombinePipeLayout, nullptr);
    if (cv2CombineDescPool) vkDestroyDescriptorPool(device, cv2CombineDescPool, nullptr);
    if (cv2CombineDescLayout) vkDestroyDescriptorSetLayout(device, cv2CombineDescLayout, nullptr);
    cv2CombinePipeline = VK_NULL_HANDLE;
    cv2CombinePipeLayout = VK_NULL_HANDLE;
    cv2CombineDescPool = VK_NULL_HANDLE;
    cv2CombineDescLayout = VK_NULL_HANDLE;
    cv2CombineDescSet = VK_NULL_HANDLE;
    cv2CombineDescSetAlt = VK_NULL_HANDLE;
}

// After cloud_march.comp, with the final targets in GENERAL (recordCompute's barriers around it).
void SatelliteSim::recordCloudCombine(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc)
{
    if (cv2FullDeferred || !cv2FullResActive() || !cv2CombinePipeline || computeCloudExtentBuilt.width != computeHalfExtentBuilt.width * 2)
        return;
    FPROF_SCOPE("cv2.combine");
    memoryBarrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2CombinePipeline);
    VkDescriptorSet combSetCur = (cv2HistParity == 0u) ? cv2CombineDescSet : cv2CombineDescSetAlt;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2CombinePipeLayout, 0, 1, &combSetCur, 0, nullptr);
    vkCmdPushConstants(cmd, cv2CombinePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    vkCmdDispatch(cmd, (computeCloudExtentBuilt.width + 15) / 16, (computeCloudExtentBuilt.height + 15) / 16, 1);
    (void)ctx;
}

bool SatelliteSim::landWithin(double latRad, double lonRad, double radiusM) const
{
    if (oceanMaskCpu.empty() || oceanMaskW <= 0 || oceanMaskH <= 0)
        return true;
    const double pi = glm::pi<double>();
    const double dLat = radiusM / 6371000.0;
    const double lat0 = std::max(latRad - dLat, -0.5 * pi), lat1 = std::min(latRad + dLat, 0.5 * pi);
    const int y0 = std::clamp((int)std::floor((0.5 * pi - lat1) / pi * oceanMaskH), 0, oceanMaskH - 1);
    const int y1 = std::clamp((int)std::floor((0.5 * pi - lat0) / pi * oceanMaskH), 0, oceanMaskH - 1);
    // The longitude half-span at the box's most poleward latitude (the whole circle if it reaches a pole).
    const double cMin = std::cos(std::max(std::abs(lat0), std::abs(lat1)));
    const double dLon = (cMin * 6371000.0 > radiusM) ? std::asin(std::min(1.0, radiusM / (cMin * 6371000.0))) * 1.2 : pi;
    const int span = (dLon >= pi) ? oceanMaskW : std::min(oceanMaskW, (int)std::ceil(2.0 * dLon / (2.0 * pi) * oceanMaskW) + 2);
    const int xc = (int)std::floor((lonRad + pi) / (2.0 * pi) * oceanMaskW);
    const int xs = (span >= oceanMaskW) ? 0 : xc - span / 2;
    // Every texel of [i0, i1) an ocean bit (1)?
    auto allOcean = [&](size_t i0, size_t i1) {
        while (i0 < i1 && (i0 & 63))
        {
            if (!((oceanMaskCpu[i0 >> 6] >> (i0 & 63)) & 1ull))
                return false;
            ++i0;
        }
        for (; i0 + 64 <= i1; i0 += 64)
            if (oceanMaskCpu[i0 >> 6] != ~0ull)
                return false;
        for (; i0 < i1; ++i0)
            if (!((oceanMaskCpu[i0 >> 6] >> (i0 & 63)) & 1ull))
                return false;
        return true;
    };
    for (int y = y0; y <= y1; ++y)
    {
        const size_t row = (size_t)y * (size_t)oceanMaskW;
        int a = ((xs % oceanMaskW) + oceanMaskW) % oceanMaskW;
        int n = std::min(span, oceanMaskW);
        while (n > 0)
        {
            const int run = std::min(n, oceanMaskW - a);
            if (!allOcean(row + (size_t)a, row + (size_t)(a + run)))
                return true;
            n -= run;
            a = 0;
        }
    }
    return false;
}

bool SatelliteSim::terrainInSunBox(const glm::dvec3 &up, const glm::dvec3 &s, const glm::dvec3 &ga, double acrossM,
                                   double backM, double aheadM, float minM) const
{
    if (earthElevCpu.empty() || earthElevCpuW <= 0 || earthElevCpuH <= 0)
        return true;
    const double pi = glm::pi<double>(), R = 6371000.0;
    // The texel value at or above which the CPU DEM reads minM (cpuTerrainHeightM's decode).
    const int vMin = (int)std::ceil((15.0 / 255.0 + minM / 8848.0) * 255.0);
    const double radiusM = std::sqrt(acrossM * acrossM + std::max(backM, aheadM) * std::max(backM, aheadM));
    const double latRad = std::asin(std::clamp(up.z, -1.0, 1.0)), lonRad = std::atan2(up.y, up.x);
    const double dLat = radiusM / R;
    const double lat0 = std::max(latRad - dLat, -0.5 * pi), lat1 = std::min(latRad + dLat, 0.5 * pi);
    const int y0 = std::clamp((int)std::floor((0.5 * pi - lat1) / pi * earthElevCpuH), 0, earthElevCpuH - 1);
    const int y1 = std::clamp((int)std::floor((0.5 * pi - lat0) / pi * earthElevCpuH), 0, earthElevCpuH - 1);
    const double cMin = std::cos(std::max(std::abs(lat0), std::abs(lat1)));
    const double dLon = (cMin * R > radiusM) ? std::asin(std::min(1.0, radiusM / (cMin * R))) * 1.2 : pi;
    const int span = (dLon >= pi) ? earthElevCpuW
                                  : std::min(earthElevCpuW, (int)std::ceil(2.0 * dLon / (2.0 * pi) * earthElevCpuW) + 2);
    const int xc = (int)std::floor((lonRad + pi) / (2.0 * pi) * earthElevCpuW);
    const int xs = (span >= earthElevCpuW) ? 0 : xc - span / 2;
    for (int y = y0; y <= y1; ++y)
    {
        const double lat = 0.5 * pi - (y + 0.5) / earthElevCpuH * pi;
        for (int k = 0; k < span; ++k)
        {
            const int x = (((xs + k) % earthElevCpuW) + earthElevCpuW) % earthElevCpuW;
            if ((int)earthElevCpu[(size_t)y * earthElevCpuW + x] < vMin)
                continue;
            const double lon = (x + 0.5) / earthElevCpuW * 2.0 * pi - pi;
            const glm::dvec3 d(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat));
            // Chord offsets (the texel's own size, ~18 km, is inside the 60-km margins the caller adds).
            const glm::dvec3 rel = (d - up) * R;
            const double a = glm::dot(rel, ga), al = glm::dot(rel, s);
            if (std::abs(a) <= acrossM && al >= -backM && al <= aheadM && glm::dot(d, up) > 0.0)
                return true;
        }
    }
    return false;
}
