// The land mirrored in water (2026-12-22): docs/subsystems/terrain.md "Land mirrored in water".
//
// water_land.comp marches the drawn terrain along each water texel's mirrored ray at half resolution and stores the
// skyline's elevation and the land's light in the far cloud layer's image, beside the sea's cloud reflection
// (cloud_v2_searefl.comp); sat_sky.frag resolves it per pixel. CloudV2Params.ciHu.z is its strength (0 = not run), .w the
// height no land about stands over.
#include "../Log.h"
#include "SatelliteSim.h"
#include <algorithm>
#include <cmath>

// This frame's strength: the setting x the fade over the eye's height. From 25 km up a lake's mirror image is a few pixels
// at 2% Fresnel, or a far grazing sliver; it is gone by 60 km.
float SatelliteSim::waterLandStrengthNow(double eyeH) const
{
    if (waterLandRefl <= 0.0f || waterLandFailed_ || cloudsV2Off() || cv2FullDeferred || !terrainClipActive() || !tcSet ||
        cloudFarBlend() > 0.0f || !earthSpecView || !earthDayView || (debugDisableMask & (1u | 8u | 1024u)))
        return 0.0f; // (terrain, sea reflections or the scene depth knocked out)
    return std::min(waterLandRefl, 1.0f) * (1.0f - glm::smoothstep(25000.0f, 60000.0f, (float)eyeH));
}

// A height (m) no land the pass can meet stands over: it ends the march's skyline search early. The DEM's own maximum
// (earthElevMaxCpu, 43-km blocks) within the eye's horizon + the march's reach, + 15 % and 300 m for the detail and erosion octaves.
float SatelliteSim::waterLandTopM()
{
    if (earthElevMaxCpu.empty())
        return 9000.0f;
    const double eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0;
    const double reach = std::min(std::sqrt(2.0 * 6371.0 * (eyeH * 1e-3 + 0.1)), 180.0) + 60.0; // km
    if (std::abs(obsLatDeg - waterLandTopLat_) + std::abs(obsLonDeg - waterLandTopLon_) < 0.1f && std::abs(reach - waterLandTopReach_) < 2.0)
        return waterLandTop_;
    waterLandTopLat_ = obsLatDeg;
    waterLandTopLon_ = obsLonDeg;
    waterLandTopReach_ = (float)reach;
    const int W = earthElevMaxW, H = earthElevMaxH;
    const double kmPerRow = 20015.0 / H, cosLat = std::max(std::cos(glm::radians((double)obsLatDeg)), 0.05);
    const int ry = (int)std::ceil((reach + 15.0) / kmPerRow), rx = std::min((int)std::ceil((reach + 15.0) / (40030.0 / W * cosLat)), W / 2);
    const int cx = (int)((obsLonDeg + 180.0f) / 360.0f * W), cy = (int)((90.0f - obsLatDeg) / 180.0f * H);
    int top = 0;
    for (int y = std::max(cy - ry, 0); y <= std::min(cy + ry, H - 1); ++y)
        for (int x = cx - rx; x <= cx + rx; ++x)
            top = std::max(top, (int)earthElevMaxCpu[(size_t)y * W + ((x % W) + W) % W]);
    waterLandTop_ = std::max((top - 15) / 255.0f, 0.0f) * 9000.0f * 1.15f + 300.0f;
    return waterLandTop_;
}

// On first use (and again on `shaders reload`).
std::string SatelliteSim::buildWaterLandPipeline(VulkanContext &ctx)
{
    if (!waterLandPipeLayout)
        return "";
    VkShaderModule mod = ctx.loadShader("shaders/water_land.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = waterLandPipeLayout;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p);
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    if (r != VK_SUCCESS)
        return "failed to create the mirrored land's pipeline";
    if (waterLandPipeline)
        vkDestroyPipeline(ctx.device, waterLandPipeline, nullptr);
    waterLandPipeline = p;
    return "";
}

bool SatelliteSim::ensureWaterLand(VulkanContext &ctx)
{
    if (waterLandPipeline)
        return true;
    if (waterLandFailed_)
        return false;
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &waterLandLayout);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &waterLandPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = waterLandPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &waterLandLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &waterLandSet);
    const VkDescriptorImageInfo ii[2] = {{earthSpecSampler, earthSpecView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                         {earthDaySampler, earthDayView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[2] = {};
    for (uint32_t k = 0; k < 2; ++k)
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterLandSet, k, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii[k], nullptr, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
    // Set 0 the cloud march's (its tables, the scene depth, the far layer's image), set 1 the terrain clipmap's.
    const VkDescriptorSetLayout sl[3] = {cv2MarchDescLayout, tcSetLayout, waterLandLayout};
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudMarchPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 3;
    pli.pSetLayouts = sl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &waterLandPipeLayout);
    const std::string err = buildWaterLandPipeline(ctx);
    if (!err.empty())
    {
        waterLandFailed_ = true;
        Log::line("water: " + err);
    }
    return waterLandPipeline != VK_NULL_HANDLE;
}

// Inside recordCloudsV2, after the sea's cloud reflection (marchSet: the march's descriptor set this frame). beside: with the
// staged march's shading, whose slot has the barriers.
void SatelliteSim::recordWaterLand(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &pc, VkDescriptorSet marchSet, bool beside)
{
    if (waterLandNow_ <= 0.0f || !waterLandPipeline)
        return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    if (!beside)
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkDescriptorSet sets[3] = {marchSet, tcSet, waterLandSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, waterLandPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, waterLandPipeLayout, 0, 3, sets, 0, nullptr);
    vkCmdPushConstants(cmd, waterLandPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    const VkExtent2D e = computeHalfExtent(ctx); // the scene depth's
    vkCmdDispatch(cmd, (e.width + 7) / 8, (e.height + 7) / 8, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    if (!beside)
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    // (The march layout's set 0 stands for the passes after this one: sets 1 and 2 are not theirs.)
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cv2MarchPipeLayout, 0, 1, &marchSet, 0, nullptr);
    vkCmdPushConstants(cmd, cv2MarchPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
}

void SatelliteSim::destroyWaterLand(VkDevice device)
{
    vkDestroyPipeline(device, waterLandPipeline, nullptr);
    vkDestroyPipelineLayout(device, waterLandPipeLayout, nullptr);
    vkDestroyDescriptorPool(device, waterLandPool, nullptr);
    vkDestroyDescriptorSetLayout(device, waterLandLayout, nullptr);
    waterLandPipeline = VK_NULL_HANDLE;
    waterLandPipeLayout = VK_NULL_HANDLE;
    waterLandPool = VK_NULL_HANDLE;
    waterLandLayout = VK_NULL_HANDLE;
    waterLandSet = VK_NULL_HANDLE;
}
