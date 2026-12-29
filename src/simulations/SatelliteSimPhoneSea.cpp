// A phone's sea: the picture of one octave of the desktop's waves that shaders/include/phone_sea.glsl reads (docs/subsystems/terrain.md,
// "The sea on a phone"). Made once, on the CPU: 512 x 512 with its mips, 1.4 MB.
#include "SatelliteSim.h"
#include "../Log.h"
#include "../VulkanContext.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace
{
constexpr int kN = 512, kCells = 30;   // (30: the ridges stand 6 cells apart and the desktop's field repeats every 1200)
constexpr float kSlope = 4.0f;         // (kSeaTileG)

float fract(float x) { return x - std::floor(x); }
// sat_sky.frag's seaHash and seaNoise, repeating over kCells
float hash(float x, float y)
{
    x -= kCells * std::floor(x / kCells), y -= kCells * std::floor(y / kCells);
    float a = fract(x * 0.01031f), b = fract(y * 0.01030f), c = fract(x * 0.00973f);
    const float d = a * (b + 33.33f) + b * (c + 33.33f) + c * (a + 33.33f);
    a += d, b += d, c += d;
    return fract((a + b) * c);
}
float noise(float x, float y)
{
    const float i = std::floor(x), j = std::floor(y), f = x - i, g = y - j;
    const float u = f * f * (3.0f - 2.0f * f), v = g * g * (3.0f - 2.0f * g);
    return -1.0f + 2.0f * glm::mix(glm::mix(hash(i, j), hash(i + 1, j), u), glm::mix(hash(i, j + 1), hash(i + 1, j + 1), u), v);
}
// seaOctave before its last power
float shape(float x, float y)
{
    const float w = noise(x, y), k = glm::two_pi<float>() / 6.0f;
    const float ax = (x + w) * k, ay = (y + w) * k;
    const float sx = 1.0f - std::abs(std::sin(ax)), sy = 1.0f - std::abs(std::sin(ay));
    const float wx = glm::mix(sx, std::abs(std::cos(ax)), sx), wy = glm::mix(sy, std::abs(std::cos(ay)), sy);
    return 1.0f - std::pow(std::max(wx * wy, 0.0f), 0.65f);
}
}

// The picture, made at the first call.
VkDescriptorImageInfo SatelliteSim::phoneSeaImage(VulkanContext &ctx)
{
    if (!phoneSea_.view)
    {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<glm::vec4> top((size_t)kN * kN);
        std::vector<float> s((size_t)kN * kN);
        const float cell = (float)kCells / kN;
        for (int y = 0; y < kN; ++y)
            for (int x = 0; x < kN; ++x)
                s[(size_t)y * kN + x] = shape((x + 0.5f) * cell, (y + 0.5f) * cell);
        for (int y = 0; y < kN; ++y)
            for (int x = 0; x < kN; ++x)
            {
                auto at = [&](int i, int j) { return s[(size_t)((j + kN) % kN) * kN + (i + kN) % kN]; };
                top[(size_t)y * kN + x] = {at(x, y), (at(x + 1, y) - at(x - 1, y)) / (2.0f * cell * 2.0f * kSlope) + 0.5f,
                                           (at(x, y + 1) - at(x, y - 1)) / (2.0f * cell * 2.0f * kSlope) + 0.5f, 0.5f + 0.5f * noise((x + 0.5f) * cell, (y + 0.5f) * cell)};
            }
        uint32_t mips = 1;
        while ((kN >> mips) > 0)
            ++mips;
        std::vector<uint8_t> bytes;
        std::vector<VkBufferImageCopy> copies;
        for (uint32_t m = 0; m < mips; ++m)
        {
            const int n = kN >> m;
            VkBufferImageCopy c{};
            c.bufferOffset = bytes.size();
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
            c.imageExtent = {(uint32_t)n, (uint32_t)n, 1};
            copies.push_back(c);
            for (const glm::vec4 &p : top)
                for (int k = 0; k < 4; ++k)
                    bytes.push_back((uint8_t)std::lround(std::clamp(p[k], 0.0f, 1.0f) * 255.0f));
            std::vector<glm::vec4> half((size_t)(n / 2) * (n / 2));
            for (int y = 0; y < n / 2; ++y)
                for (int x = 0; x < n / 2; ++x)
                    half[(size_t)y * (n / 2) + x] = 0.25f * (top[(size_t)2 * y * n + 2 * x] + top[(size_t)2 * y * n + 2 * x + 1] +
                                                             top[(size_t)(2 * y + 1) * n + 2 * x] + top[(size_t)(2 * y + 1) * n + 2 * x + 1]);
            top.swap(half);
        }
        VkBuffer stage;
        VmaAllocation stageMem;
        ctx.createBuffer(bytes.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stage, stageMem);
        void *to;
        vmaMapMem(ctx.device, stageMem, 0, bytes.size(), 0, &to);
        memcpy(to, bytes.data(), bytes.size());
        vmaUnmapMem(ctx.device, stageMem);
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8G8B8A8_UNORM;
        ici.extent = {(uint32_t)kN, (uint32_t)kN, 1};
        ici.mipLevels = mips;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ctx.createImageEx(ici, phoneSea_.img, phoneSea_.mem);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image = phoneSea_.img;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkCmdCopyBufferToImage(cmd, stage, phoneSea_.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)copies.size(), copies.data());
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        ctx.endOneTimeCommands(cmd);
        vkDestroyBuffer(ctx.device, stage, nullptr);
        vmaFreeMem(ctx.device, stageMem, nullptr);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = phoneSea_.img;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = ici.format;
        vci.subresourceRange = b.subresourceRange;
        vkCreateImageView(ctx.device, &vci, nullptr, &phoneSea_.view);
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.maxLod = VK_LOD_CLAMP_NONE;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        vkCreateSampler(ctx.device, &sci, nullptr, &phoneSea_.sampler);
        Log::line("phone: the waves' picture made in " + std::to_string((int)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count()) + " ms");
    }
    return {phoneSea_.sampler, phoneSea_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
}

// Binding 14 of the sky's set: the waves' picture for the small sky, the cities' pattern for the big one.
void SatelliteSim::phoneSeaBind(VulkanContext &ctx, bool waves)
{
    if (phoneSea_.bound == waves || !skyDescSet || (!waves && !cityDayDetailView))
        return;
    const VkDescriptorImageInfo ii = waves ? phoneSeaImage(ctx)
                                           : VkDescriptorImageInfo{cityDayDetailSampler, cityDayDetailView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = skyDescSet;
    w.dstBinding = 14;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
    phoneSea_.bound = waves;
}

void SatelliteSim::phoneSeaDestroy(VkDevice device)
{
    if (phoneSea_.sampler) vkDestroySampler(device, phoneSea_.sampler, nullptr);
    if (phoneSea_.view) vkDestroyImageView(device, phoneSea_.view, nullptr);
    if (phoneSea_.img) vkDestroyImage(device, phoneSea_.img, nullptr);
    if (phoneSea_.mem) vmaFreeMem(device, phoneSea_.mem, nullptr);
    phoneSea_ = {};
}
