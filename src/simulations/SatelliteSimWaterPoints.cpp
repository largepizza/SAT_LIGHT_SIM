// Satellites, stars, planets and city lights mirrored in water, the eye's view (2026-12-21): docs/subsystems/terrain.md "Points
// mirrored in water".
//
// water_points.comp turns each source bright enough to show into a few images of itself on the water (the glints of the
// waves' facets) and writes them, with the draw's own indirect arguments, into waterPointsBuf; one point draw adds them to
// the glare sprites' float sum (a faint image is below one step of the 8-bit frame). Night only, and only while water can
// show them: the pass is off by day and from 40 km up (fading from 20 km).
#include "SatelliteSim.h"
#include "SatPhotometry.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace
{
struct WaterPointsPC // water_points.comp's
{
    glm::mat4 skyView;
    float fovYRad, aspect, waveTime, landK;
    glm::vec4 obsECEFDir;
    float s2, gain, extK, s2Lake;
    glm::vec2 screenPx;
    uint32_t nStars, nPlanets;
};
static_assert(sizeof(WaterPointsPC) == 128, "WaterPointsPC layout (water_points.comp)");
struct SeaMapPC // sea_map.comp's
{
    float ease, moonGain, pad0, suns;
};
constexpr VkShaderStageFlags kSeaLightsStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkDeviceSize kSeaPathsAt = 16 + 2048 * 4; // in seaBitsBuf: the paths' VkDrawIndirectCommand, then the paths (water_points.comp)
constexpr uint32_t kSeaPathVerts = 12 * 6;          // (sea_path.glsl kPathSteps)
} // namespace

void SatelliteSim::createWaterPoints(VulkanContext &ctx)
{
    ctx.createBuffer(32 + (VkDeviceSize)kMaxWaterPoints * 32,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, waterPointsBuf, waterPointsMem);
    // The city lights as the water sees them: city_sprites.comp writes it (createCitySprites binds it).
    ctx.createBuffer(16 + (VkDeviceSize)kMaxCityMirror * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cityMirrorBuf, cityMirrorMem);

    // The desktop's: the map of the lights, and what sea_lights.frag reads besides.
    const bool map = !phone::active() && cv2MarchDescLayout && cv2FlashBuf && cv2ParamsBuf && earthCloudsView;
    if (map)
        createSeaMap(ctx);
    const VkShaderStageFlags both = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding b[18] = {};
    b[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr};
    b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    b[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, both, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    b[6] = {6, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, both, nullptr};
    b[7] = {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[8] = {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}; // (a phone's waves: phone_sea.glsl)
    if (!phone::active())
    {
        b[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; // the mirrors whose beams lie on the eye (seaBeamBits_), the lamps' paths
        b[8].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
        b[9] = {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr};
        b[10] = {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr};
        b[11] = {11, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, nullptr};
        b[12] = {12, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        b[13] = {13, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        for (uint32_t k = 0; k < 2; ++k) // sea_slopes.comp's two images: written, then read
        {
            b[14 + k] = {15 + k, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            b[16 + k] = {17 + k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        }
        ctx.createBuffer(kSeaPathsAt + 16 + kMaxSeaPaths * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, seaBitsBuf, seaBitsMem);
    }
    li.bindingCount = phone::active() ? 9 : map ? 18 : 9;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &waterPointsLayout);
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 7}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 4;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &waterPointsPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = waterPointsPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &waterPointsLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &waterPointsSet);

    const VkDescriptorBufferInfo bi[4] = {{starBuf, 0, VK_WHOLE_SIZE}, {planetBuf, 0, VK_WHOLE_SIZE}, {waterPointsBuf, 0, VK_WHOLE_SIZE}, {terrainFrameBuf, 0, VK_WHOLE_SIZE}};
    const VkDescriptorImageInfo ii[2] = {{earthSpecSampler, earthSpecView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                         {earthElevSampler, earthElevView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    const VkDescriptorBufferInfo cm{cityMirrorBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[7] = {};
    for (uint32_t k = 0; k < 6; ++k)
    {
        const bool img = k == 2 || k == 3;
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, k, 0, 1,
                img ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                img ? &ii[k - 2] : nullptr, img ? nullptr : &bi[k >= 4 ? k - 2 : k], nullptr};
    }
    w[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &cm, nullptr};
    if (!earthSpecView || !earthElevView || !earthSpecSampler || !earthElevSampler)
        return; // no water map: no pass
    frameSafeUpdateDescriptorSets(ctx.device, 7, w, 0, nullptr);
    writeWaterPointsLandImage(ctx.device);
    if (phone::active())
    {
        const VkDescriptorImageInfo sea = phoneSeaImage(ctx);
        const VkWriteDescriptorSet ws{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 8, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sea, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 1, &ws, 0, nullptr);
    }

    // Set 0 = descSet (the satellite list, the clouds, the scene depth, the point style), which follows resizes by itself.
    const VkDescriptorSetLayout sl[2] = {descLayout, waterPointsLayout};
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(WaterPointsPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &waterPointsPipeLayout);
    if (!phone::active()) // (nothing in them yet: sea_lights.frag and the list run from the first frame that fills them)
    {
        const VkDescriptorBufferInfo bits{seaBitsBuf, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet wb{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bits, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 1, &wb, 0, nullptr);
    }
    if (map)
    {
        const VkDescriptorImageInfo mi{seaMapSampler, seaMapView, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorBufferInfo ub[3] = {{cloudParamsBuf, 0, VK_WHOLE_SIZE}, {cv2FlashBuf, 0, VK_WHOLE_SIZE}, {cv2ParamsBuf, 0, VK_WHOLE_SIZE}};
        const VkWriteDescriptorSet wf[4] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 9, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &mi, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 11, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ub[0], nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 12, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ub[1], nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 13, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ub[2], nullptr}};
        frameSafeUpdateDescriptorSets(ctx.device, 4, wf, 0, nullptr);
        createSeaSlopes(ctx);
        // sea_slopes.comp, sea_lights.frag, sea_lamps.*: these two sets, their own constants.
        pcr = {kSeaLightsStages, 0, sizeof(SeaLightsPC)};
        vkCreatePipelineLayout(ctx.device, &pli, nullptr, &seaLightsPipeLayout);
        // sea_glitter.comp: the cloud march's set (the beams and their clouds), then the flares' list and the sums.
        const VkDescriptorSetLayoutBinding gb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        li.bindingCount = 2;
        li.pBindings = gb;
        vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &seaGlitterLayout);
        // sea_map.comp: a set per level of the map: the sums, the level above, the level.
        const VkDescriptorSetLayoutBinding mb[3] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        li.bindingCount = 3;
        li.pBindings = mb;
        vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &seaMapLayout);
        ps[0].descriptorCount = 2 + kSeaMapMips;
        ps[1].descriptorCount = ps[2].descriptorCount = kSeaMapMips;
        pi.poolSizeCount = 3;
        pi.maxSets = 1 + kSeaMapMips;
        vkCreateDescriptorPool(ctx.device, &pi, nullptr, &seaGlitterPool);
        ai.descriptorPool = seaGlitterPool;
        ai.pSetLayouts = &seaGlitterLayout;
        vkAllocateDescriptorSets(ctx.device, &ai, &seaGlitterSet);
        const VkDescriptorBufferInfo sums{seaSumsBuf, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet gw[2] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaGlitterSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[2], nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaGlitterSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sums, nullptr}};
        frameSafeUpdateDescriptorSets(ctx.device, 2, gw, 0, nullptr);
        ai.pSetLayouts = &seaMapLayout;
        for (uint32_t m = 0; m < kSeaMapMips; ++m)
        {
            vkAllocateDescriptorSets(ctx.device, &ai, &seaMapSets[m]);
            const VkDescriptorImageInfo src{seaMapFlatSampler, seaMapLevel[m == 0 ? 1 : m - 1], VK_IMAGE_LAYOUT_GENERAL}; // (level 0 reads none)
            const VkDescriptorImageInfo dst{VK_NULL_HANDLE, seaMapLevel[m], VK_IMAGE_LAYOUT_GENERAL};
            const VkWriteDescriptorSet mw[3] = {
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaMapSets[m], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sums, nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaMapSets[m], 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &src, nullptr, nullptr},
                {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaMapSets[m], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dst, nullptr, nullptr}};
            frameSafeUpdateDescriptorSets(ctx.device, 3, mw, 0, nullptr);
        }
        const VkDescriptorSetLayout gl[2] = {cv2MarchDescLayout, seaGlitterLayout};
        pli.pSetLayouts = gl;
        pli.pushConstantRangeCount = 0;
        vkCreatePipelineLayout(ctx.device, &pli, nullptr, &seaGlitterPipeLayout);
        pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SeaMapPC)};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &seaMapLayout;
        pli.pushConstantRangeCount = 1;
        vkCreatePipelineLayout(ctx.device, &pli, nullptr, &seaMapPipeLayout);
    }
    const std::string err = buildWaterPointsPipelines(ctx);
    if (!err.empty())
        throw std::runtime_error("SatelliteSim: " + err);
}

// The map of the lights that water mirrors (sea_glitter.comp, sea_map.comp): its levels, the sums it is made from.
void SatelliteSim::createSeaMap(VulkanContext &ctx)
{
    ctx.createImage(kSeaMapSide, kSeaMapSide, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, seaMapImg, seaMapMem, kSeaMapMips);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = seaMapImg;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kSeaMapMips, 0, 1};
    vkCreateImageView(ctx.device, &vi, nullptr, &seaMapView);
    for (uint32_t m = 0; m < kSeaMapMips; ++m)
    {
        vi.subresourceRange.baseMipLevel = m;
        vi.subresourceRange.levelCount = 1;
        vkCreateImageView(ctx.device, &vi, nullptr, &seaMapLevel[m]);
    }
    VkPhysicalDeviceFeatures pf{};
    vkGetPhysicalDeviceFeatures(ctx.physicalDevice, &pf);
    VkPhysicalDeviceProperties pp{};
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &pp);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = (float)kSeaMapMips;
    si.anisotropyEnable = pf.samplerAnisotropy; // (sea_lights.frag reads long thin ellipses; without it they are round)
    si.maxAnisotropy = std::min(16.0f, pp.limits.maxSamplerAnisotropy);
    vkCreateSampler(ctx.device, &si, nullptr, &seaMapSampler);
    si.anisotropyEnable = VK_FALSE;
    si.maxAnisotropy = 1.0f;
    si.maxLod = 0.0f;
    vkCreateSampler(ctx.device, &si, nullptr, &seaMapFlatSampler);
    ctx.createBuffer(16 + (VkDeviceSize)kSeaMapSide * kSeaMapSide * 24, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, seaSumsBuf, seaSumsMem);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = seaMapImg;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kSeaMapMips, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    ctx.endOneTimeCommands(cmd);
}

// The water under each pixel of the glare's sum (sea_slopes.comp): slopes and what is lost of them, the distance.
void SatelliteSim::createSeaSlopes(VulkanContext &ctx)
{
    if (!seaMapView || !waterPointsSet)
        return;
    destroySeaSlopes(ctx.device);
    const VkFormat fmt[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_SFLOAT};
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkDescriptorImageInfo si[2], ti[2];
    VkWriteDescriptorSet w[4];
    for (uint32_t k = 0; k < 2; ++k)
    {
        ctx.createImage(glareExtent.width, glareExtent.height, fmt[k], VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, seaSlopeImg[k], seaSlopeMem[k]);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = seaSlopeImg[k];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = fmt[k];
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx.device, &vi, nullptr, &seaSlopeView[k]);
        ctx.imageBarrier(cmd, seaSlopeImg[k], 0, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        si[k] = {VK_NULL_HANDLE, seaSlopeView[k], VK_IMAGE_LAYOUT_GENERAL};
        ti[k] = {seaMapFlatSampler, seaSlopeView[k], VK_IMAGE_LAYOUT_GENERAL};
        w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 15 + k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &si[k], nullptr, nullptr};
        w[2 + k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 17 + k, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ti[k], nullptr, nullptr};
    }
    ctx.endOneTimeCommands(cmd);
    frameSafeUpdateDescriptorSets(ctx.device, 4, w, 0, nullptr);
}

void SatelliteSim::destroySeaSlopes(VkDevice device)
{
    for (uint32_t k = 0; k < 2; ++k)
    {
        if (!seaSlopeImg[k])
            continue;
        vkDestroyImageView(device, seaSlopeView[k], nullptr);
        vkDestroyImage(device, seaSlopeImg[k], nullptr);
        vmaFreeMem(device, seaSlopeMem[k], nullptr);
        seaSlopeView[k] = VK_NULL_HANDLE;
        seaSlopeImg[k] = VK_NULL_HANDLE;
    }
}

// Binding 6, the far cloud layer's image (water_land.comp's skylines): again whenever it is recreated
// (writeCloudsV2ConsumerDescriptors).
void SatelliteSim::writeWaterPointsLandImage(VkDevice device)
{
    if (!waterPointsSet || !cv2FarView)
        return;
    const VkDescriptorImageInfo ii{VK_NULL_HANDLE, cv2FarView, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 6, 0, 1,
                                 VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(device, 1, &w, 0, nullptr);
    if (!seaMapView) // (the desktop's sea_lights.frag: the weather cube, for the sea's state)
        return;
    const VkDescriptorImageInfo cube{cv2RepeatSampler, cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet wc{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, waterPointsSet, 10, 0, 1,
                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &cube, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(device, 1, &wc, 0, nullptr);
}

// (Again on `shaders reload`.)
std::string SatelliteSim::buildWaterPointsPipelines(VulkanContext &ctx)
{
    if (waterPointsPipeLayout == VK_NULL_HANDLE)
        return "";
    VkShaderModule comp = ctx.loadShader(phone::active() ? "shaders/water_points_phone.comp.spv" : "shaders/water_points.comp.spv");
    VkShaderModule vert = ctx.loadShader(phone::active() ? "shaders/water_points_phone.vert.spv" : "shaders/water_points.vert.spv");
    VkShaderModule frag = ctx.loadShader("shaders/water_points.frag.spv");
    VkPipeline nc = VK_NULL_HANDLE, nd = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo cc{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cc.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, comp, "main", nullptr};
    cc.layout = waterPointsPipeLayout;
    VkResult r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &cc, nullptr, &nc);

    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.srcAlphaBlendFactor = cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.colorBlendOp = cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vps;
    ci.pRasterizationState = &rast;
    ci.pMultisampleState = &ms;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &ds;
    ci.layout = waterPointsPipeLayout;
    ci.renderPass = glareAccumRenderPass; // (a resize makes a compatible one)
    if (r == VK_SUCCESS)
        r = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &nd);
    vkDestroyShaderModule(ctx.device, comp, nullptr);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (r != VK_SUCCESS)
    {
        vkDestroyPipeline(ctx.device, nc, nullptr);
        return "failed to create the mirrored points' pipelines";
    }
    vkDestroyPipeline(ctx.device, waterPointsComp, nullptr);
    vkDestroyPipeline(ctx.device, waterPointsDraw, nullptr);
    waterPointsComp = nc;
    waterPointsDraw = nd;
    if (seaGlitterPipeLayout != VK_NULL_HANDLE)
    {
        VkShaderModule gm = ctx.loadShader("shaders/sea_glitter.comp.spv"), mm = ctx.loadShader("shaders/sea_map.comp.spv");
        for (uint32_t k = 0; k < 3 && r == VK_SUCCESS; ++k) // the sums; the map (sea_map.comp kPass 0) and its levels (1)
        {
            const uint32_t pass = k == 2 ? 1u : 0u;
            const VkSpecializationMapEntry me{0, 0, sizeof(uint32_t)};
            const VkSpecializationInfo si{1, &me, sizeof(pass), &pass};
            cc.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, k == 0 ? gm : mm, "main", k == 0 ? nullptr : &si};
            cc.layout = k == 0 ? seaGlitterPipeLayout : seaMapPipeLayout;
            VkPipeline np = VK_NULL_HANDLE;
            r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &cc, nullptr, &np);
            vkDestroyPipeline(ctx.device, seaGlitterPipes[k], nullptr);
            seaGlitterPipes[k] = np;
        }
        vkDestroyShaderModule(ctx.device, gm, nullptr);
        vkDestroyShaderModule(ctx.device, mm, nullptr);
        if (r == VK_SUCCESS)
        {
            VkShaderModule lv = ctx.loadShader("shaders/flare_composite.vert.spv"), lf = ctx.loadShader("shaders/sea_lights.frag.spv");
            st[0].module = lv;
            st[1].module = lf;
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            ci.layout = seaLightsPipeLayout;
            VkPipeline np = VK_NULL_HANDLE;
            r = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &np);
            vkDestroyPipeline(ctx.device, seaLightsPipe, nullptr);
            seaLightsPipe = np;
            vkDestroyShaderModule(ctx.device, lv, nullptr);
            vkDestroyShaderModule(ctx.device, lf, nullptr);
        }
        if (r == VK_SUCCESS) // the lamps' paths, and the water both draws read
        {
            VkShaderModule lv = ctx.loadShader("shaders/sea_lamps.vert.spv"), lf = ctx.loadShader("shaders/sea_lamps.frag.spv"), sm = ctx.loadShader("shaders/sea_slopes.comp.spv");
            st[0].module = lv;
            st[1].module = lf;
            VkPipeline np = VK_NULL_HANDLE, ns = VK_NULL_HANDLE;
            r = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &np);
            vkDestroyPipeline(ctx.device, seaLampsPipe, nullptr);
            seaLampsPipe = np;
            cc.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
            cc.layout = seaLightsPipeLayout;
            if (r == VK_SUCCESS)
                r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &cc, nullptr, &ns);
            vkDestroyPipeline(ctx.device, seaSlopesPipe, nullptr);
            seaSlopesPipe = ns;
            vkDestroyShaderModule(ctx.device, lv, nullptr);
            vkDestroyShaderModule(ctx.device, lf, nullptr);
            vkDestroyShaderModule(ctx.device, sm, nullptr);
        }
        if (r != VK_SUCCESS)
            return "failed to create the sea glitter's pipelines";
    }
    return "";
}

void SatelliteSim::destroyWaterPoints(VkDevice device)
{
    vkDestroyPipeline(device, waterPointsComp, nullptr);
    vkDestroyPipeline(device, waterPointsDraw, nullptr);
    for (VkPipeline &p : seaGlitterPipes)
    {
        vkDestroyPipeline(device, p, nullptr);
        p = VK_NULL_HANDLE;
    }
    destroySeaSlopes(device);
    vkDestroyPipeline(device, seaSlopesPipe, nullptr);
    vkDestroyPipeline(device, seaLampsPipe, nullptr);
    vkDestroyPipeline(device, seaLightsPipe, nullptr);
    vkDestroyPipelineLayout(device, seaLightsPipeLayout, nullptr);
    vkDestroyPipelineLayout(device, seaMapPipeLayout, nullptr);
    vkDestroyDescriptorSetLayout(device, seaMapLayout, nullptr);
    vkDestroySampler(device, seaMapSampler, nullptr);
    vkDestroySampler(device, seaMapFlatSampler, nullptr);
    vkDestroyImageView(device, seaMapView, nullptr);
    for (VkImageView &v : seaMapLevel)
    {
        vkDestroyImageView(device, v, nullptr);
        v = VK_NULL_HANDLE;
    }
    if (seaMapImg)
    {
        vkDestroyImage(device, seaMapImg, nullptr);
        vmaFreeMem(device, seaMapMem, nullptr);
    }
    if (seaSumsBuf)
    {
        vkDestroyBuffer(device, seaSumsBuf, nullptr);
        vmaFreeMem(device, seaSumsMem, nullptr);
    }
    if (seaBitsBuf)
    {
        vkDestroyBuffer(device, seaBitsBuf, nullptr);
        vmaFreeMem(device, seaBitsMem, nullptr);
    }
    seaSlopesPipe = seaLampsPipe = seaLightsPipe = VK_NULL_HANDLE;
    seaLightsPipeLayout = seaMapPipeLayout = VK_NULL_HANDLE;
    seaMapLayout = VK_NULL_HANDLE;
    seaMapSampler = seaMapFlatSampler = VK_NULL_HANDLE;
    seaMapView = VK_NULL_HANDLE;
    seaMapImg = VK_NULL_HANDLE;
    seaSumsBuf = seaBitsBuf = VK_NULL_HANDLE;
    vkDestroyPipelineLayout(device, seaGlitterPipeLayout, nullptr);
    vkDestroyDescriptorPool(device, seaGlitterPool, nullptr);
    vkDestroyDescriptorSetLayout(device, seaGlitterLayout, nullptr);
    seaGlitterPipeLayout = VK_NULL_HANDLE;
    seaGlitterPool = VK_NULL_HANDLE;
    seaGlitterLayout = VK_NULL_HANDLE;
    seaGlitterSet = VK_NULL_HANDLE;
    vkDestroyPipelineLayout(device, waterPointsPipeLayout, nullptr);
    vkDestroyDescriptorPool(device, waterPointsPool, nullptr);
    vkDestroyDescriptorSetLayout(device, waterPointsLayout, nullptr);
    if (waterPointsBuf)
    {
        vkDestroyBuffer(device, waterPointsBuf, nullptr);
        vmaFreeMem(device, waterPointsMem, nullptr);
    }
    if (cityMirrorBuf)
    {
        vkDestroyBuffer(device, cityMirrorBuf, nullptr);
        vmaFreeMem(device, cityMirrorMem, nullptr);
    }
    cityMirrorBuf = VK_NULL_HANDLE;
    waterPointsComp = waterPointsDraw = VK_NULL_HANDLE;
    waterPointsPipeLayout = VK_NULL_HANDLE;
    waterPointsPool = VK_NULL_HANDLE;
    waterPointsLayout = VK_NULL_HANDLE;
    waterPointsBuf = VK_NULL_HANDLE;
    waterPointsSet = VK_NULL_HANDLE;
}

// The city's lights go into the water with the land they stand on (its slider), at night, where the mirrored points run.
bool SatelliteSim::cityMirrorWanted() const
{
    return waterPointsOn && waterPointsComp != VK_NULL_HANDLE && waterLandNow_ > 0.0f && cityMirrorBuf != VK_NULL_HANDLE &&
           sunDirENU.w < 0.0f && std::max(obsTerrainH, obsHeightOffset) < 6500.0f; // (1 km over the highest lakes; the fade by
    // the height over the water itself is water_points.comp's, kLampFade: neither of these two heights is that)
}

float SatelliteSim::waterSlopeVar(float breeze) const
{
    const double sea = shipSeaState(glm::normalize(glm::dvec3(obsDir)));
    const float amp = (float)sea * glm::mix(0.005f, 1.0f, breeze);
    return (0.003f + 0.00512f * 7.0f * std::clamp((float)sea, 0.2f, 2.5f)) * glm::mix(0.00015f, 1.0f, breeze * breeze) + 0.12f * amp * amp;
}

// The waves' clock of the lights in water: the simulation's, but no faster than real time x 4 (warped, they would be noise).
void SatelliteSim::advanceWaterClock()
{
    const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double dSim = std::abs(now - waterPointsLast_);
    waterPointsLast_ = now;
    const double most = 4.0 * std::clamp((double)skyTaaFrameDt, 0.0, 0.1);
    waterPointsFast_ = dSim > most;
    waterPointsClock_ = std::fmod(waterPointsClock_ + std::min(dSim, most), 4096.0); // (== sea_ripples.glsl kRipClock)
    waterPointsStep_ = dSim;
}

// The mirrors' light on water this frame (before the uniforms are filled): x the side of the map of the lights (0 = the pass does
// not run), y its share of the light (the night, the eye's height, the setting), z its brightness.
void SatelliteSim::updateSeaGlitter(const VulkanContext &)
{
    advanceWaterClock();
    seaGlitter_ = glm::vec3(0.0f);
    const float eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0f;
    const float share = std::min(oceanSeaGlitter, 1.0f) * std::clamp(-sunDirENU.w * 10.0f, 0.0f, 1.0f) * (1.0f - glm::smoothstep(20000.0f, 40000.0f, eyeH));
    if (!(share > 0.0f) || !seaLightsPipe || !seaLampsPipe || !seaSlopesPipe || !seaGlitterPipes[2] || !cv2FarView || !cv2ResolvePipeline || cloudsV2Off())
        return;
    seaGlitter_ = glm::vec3((float)kSeaMapSide, share, std::max(oceanSeaGlitter, 1.0f));
}

// A mirror whose beam covers the eye's foot is one of the beams in the map, not a flare as well (water_points.comp beamOnEye).
// g, d: its beam's place on the ground and the direction to it (Earth-fixed), R the beam's radius, power its light (Suns x m^2).
void SatelliteSim::seaBeamAdd(uint32_t sat, const glm::dvec3 &g, const glm::dvec3 &d, double R, double power)
{
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 rel = up * (6371000.0 + (double)obsTerrainH) - g;
    R = std::max(R, 100.0);
    if (glm::length(rel - d * glm::dot(rel, d)) > 1.06 * R)
        return;
    seaBeamSats_.push_back(sat);
    seaBeamSuns_ += (float)(power / (3.14159265358979 * R * R));
}

// The map of the lights (sea_glitter.comp, sea_map.comp), after water_points.comp has listed the flares (listed) and the beam light
// volume is baked; recordSeaLights draws with it in this frame.
void SatelliteSim::recordSeaGlitter(VkCommandBuffer cmd, VulkanContext &ctx, bool listed)
{
    seaPaths_ = false;
    if (seaGlitter_.x < 0.5f || seaGlitterSet == VK_NULL_HANDLE)
    {
        seaMapEye_ = glm::dvec3(0.0); // (a fresh start when it comes back)
        return;
    }
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    if (!listed) // (no flares: the buffer's counts are an old frame's)
    {
        const uint32_t none[4] = {};
        vkCmdUpdateBuffer(cmd, waterPointsBuf, 16, sizeof(none), none);
    }
    // The map eases toward the frame's lights over 0.1 s (less when time runs fast); after a jump it starts anew.
    const glm::dvec3 eye = glm::normalize(glm::dvec3(obsDir)) * (6371000.0 + (double)std::max(obsTerrainH, obsHeightOffset));
    const double dt = std::clamp((double)skyTaaFrameDt, 1e-4, 0.1), rate = waterPointsStep_ / dt;
    const bool jump = glm::length(eye - seaMapEye_) > 3000.0 || waterPointsStep_ > 30.0;
    const bool first = glm::length(seaMapEye_) < 1.0;
    seaMapEye_ = eye;
    SeaMapPC mpc{};
    mpc.ease = jump || first ? 1.0f : (float)(1.0 - std::exp(-dt / (0.1 / std::max(rate / 4.0, 1.0))));
    mpc.moonGain = moonGain;
    mpc.suns = seaBeamSuns_;
    vkCmdFillBuffer(cmd, seaSumsBuf, 0, first ? VK_WHOLE_SIZE : 16, 0u); // (sea_map.comp empties the rest as it reads it)
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkDescriptorSet sets[2] = {cv2HistParity == 0u ? cv2MarchDescSet : cv2MarchDescSetAlt, seaGlitterSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipes[0]);
    vkCmdDispatch(cmd, 1, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    for (uint32_t m = 0; m < kSeaMapMips; ++m)
    {
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        if (m < 2)
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipes[1 + m]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaMapPipeLayout, 0, 1, &seaMapSets[m], 0, nullptr);
        vkCmdPushConstants(cmd, seaMapPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
        const uint32_t g = ((kSeaMapSide >> m) + 7u) / 8u;
        vkCmdDispatch(cmd, g, g, 1);
    }
    // The water under each pixel, which both draws read.
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    SeaLightsPC lpc{};
    fillSeaLightsPC(lpc, ctx);
    const VkDescriptorSet ws[2] = {descSet, waterPointsSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaSlopesPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaLightsPipeLayout, 0, 2, ws, 0, nullptr);
    vkCmdPushConstants(cmd, seaLightsPipeLayout, kSeaLightsStages, 0, sizeof(lpc), &lpc);
    vkCmdDispatch(cmd, (glareExtent.width + 7u) / 8u, (glareExtent.height + 7u) / 8u, 1);
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    seaPaths_ = listed;
}

// What sea_slopes.comp, sea_lights.frag and sea_lamps.* share.
void SatelliteSim::fillSeaLightsPC(SeaLightsPC &pc, const VulkanContext &ctx) const
{
    const glm::mat4 V = camera.viewMatrix();
    const float th = std::tan(glm::radians(camera.fovYDeg) * 0.5f), aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    pc.camX = glm::vec4(V[0][0], V[1][0], V[2][0], th * aspect);
    pc.camY = glm::vec4(V[0][1], V[1][1], V[2][1], th);
    pc.camZ = glm::vec4(V[0][2], V[1][2], V[2][2], 2.0f * th / (float)glareExtent.height);
    pc.sun = sunDirENU;
    pc.obsECEFDir = glm::vec4(obsDir, skyExposure());
    pc.waveTime = (float)simSecInDay; // (the sky pass's, SatelliteSim.cpp pc.waveTime)
    pc.clock = (float)waterPointsClock_;
    pc.landK = waterLandNow_;
    pc.gain = seaGlitter_.y * seaGlitter_.z;
}

// Inside the glare sum's render pass: every pixel of water mirrors the map in its own waves (sea_lights.frag), then the lamps' paths.
void SatelliteSim::recordSeaLights(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (seaGlitter_.x < 0.5f || seaGlitterSet == VK_NULL_HANDLE)
        return;
    SeaLightsPC pc{};
    fillSeaLightsPC(pc, ctx);
    const VkViewport vp{0, 0, (float)glareExtent.width, (float)glareExtent.height, 0, 1};
    const VkRect2D sc{{0, 0}, glareExtent};
    const VkDescriptorSet sets[2] = {descSet, waterPointsSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, seaLightsPipe);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, seaLightsPipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, seaLightsPipeLayout, kSeaLightsStages, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    if (!seaPaths_ || waterLandNow_ <= 0.0f)
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, seaLampsPipe);
    vkCmdDrawIndirect(cmd, seaBitsBuf, kSeaPathsAt, 1, 16);
}

// Before the glare pass (recordCompute): the list. true = recordWaterPointsDraw has something to draw.
bool SatelliteSim::recordWaterPoints(VkCommandBuffer cmd, VulkanContext &ctx)
{
    waterPointsS2 = 0.0f;
    phoneShort_.waterPieces = 0;
    if (!waterPointsOn || waterPointsComp == VK_NULL_HANDLE)
        return false;
    const float eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0f; // observerPos(obsEffH)'s eye
    const float night = std::clamp(-sunDirENU.w * 10.0f, 0.0f, 1.0f); // from sunset to 6 deg below
    const float high = 1.0f - glm::smoothstep(20000.0f, 40000.0f, eyeH);
    if (night <= 0.0f || high <= 0.0f)
        return false;
    // The waves: the drawn sea's state at the eye, and a lake's (sat_sky.frag gSeaBreeze); the shader picks by the water map.
    const double sea = shipSeaState(glm::normalize(glm::dvec3(obsDir)));
    const float breeze = std::max(0.15f * glm::smoothstep(-0.1f, 0.2f, sunDirENU.w), glm::smoothstep(1.3f, 2.2f, (float)sea));
    waterPointsS2 = waterSlopeVar(1.0f);

    WaterPointsPC pc{};
    pc.skyView = phoneListView(false); // (it mirrors about where up is now)
    pc.fovYRad = glm::radians(camera.fovYDeg);
    pc.aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    // (a phone's: the clock of the waves it draws, SatelliteSim.cpp pc.pad)
    pc.waveTime = phone::active() && !waterPointsFast_ ? (float)simSecInDay : (float)waterPointsClock_;
    pc.landK = waterLandNow_;
    pc.obsECEFDir = glm::vec4(obsDir, sunDirENU.w);
    pc.s2 = waterPointsS2;
    pc.gain = night * high;
    pc.extK = extinctionCoeff;
    pc.s2Lake = waterSlopeVar(breeze);
    pc.screenPx = glm::vec2((float)ctx.swapExtent.width, (float)ctx.swapExtent.height);
    // The bright prefix of the star catalogue (sorted by V): a fainter star's facets are under the limiting magnitude.
    uint32_t n = 0;
    while (n < starDrawCount && n < 2048u && starInfo_[n].vmag < 4.5f)
        ++n;
    pc.nStars = n;
    if (phone::active()) // (where the eye is in the waves' field: water_points.comp kAspect, kNStars; sat_sky.frag's periods)
    {
        constexpr double kY = 1200.0 / 0.056, kX = kY / 0.75;
        pc.aspect = (float)(cityOffsetEastM - kX * std::floor(cityOffsetEastM / kX));
        pc.nStars |= std::min((uint32_t)((cityOffsetNorthM / kY - std::floor(cityOffsetNorthM / kY)) * 1048576.0), 1048575u) << 12;
    }
    pc.nPlanets = showPlanets ? (uint32_t)kPlanetCount : 0u;

    uint32_t head[8] = {0, 1, 0, 0, 0, 0, 0, 0};
    if (seaGlitter_.x > 0.5f) // (the shader lists the flares for sea_glitter.comp, and its images give way by this share)
        std::memcpy(&head[6], &seaGlitter_.y, sizeof(float));
    if (!phone::active()) // (a phone counts in this place)
        head[7] = oceanLampsStand > 0.5f ? 1u : 0u;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    if (!phone::active()) // (the frame before may still draw from this buffer, and sea_glitter.comp wrote its counts)
    {
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    vkCmdUpdateBuffer(cmd, waterPointsBuf, 0, sizeof(head), head);
    if (seaBitsBuf) // the mirrors whose beams lie on the eye, a bit each from the first one's number
    {
        uint32_t base = UINT32_MAX;
        for (uint32_t sat : seaBeamSats_)
            base = std::min(base, sat);
        const uint32_t bitHead[4] = {seaBeamSats_.empty() ? 0u : base, 0, 0, 0};
        seaBeamBits_.fill(0u);
        for (uint32_t sat : seaBeamSats_)
            if (sat - base < 65536u)
                seaBeamBits_[(sat - base) >> 5] |= 1u << ((sat - base) & 31u);
        vkCmdUpdateBuffer(cmd, seaBitsBuf, 0, sizeof(bitHead), bitHead);
        vkCmdUpdateBuffer(cmd, seaBitsBuf, 16, sizeof(seaBeamBits_), seaBeamBits_.data());
        const uint32_t paths[4] = {kSeaPathVerts, 0, 0, 0};
        vkCmdUpdateBuffer(cmd, seaBitsBuf, kSeaPathsAt, sizeof(paths), paths);
    }
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkDescriptorSet sets[2] = {descSet, waterPointsSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, waterPointsComp);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, waterPointsPipeLayout, 0, 2, sets, 0, nullptr);
    // (a phone's in short pieces by the list's length: the first group is nPlanets' upper half)
    const uint32_t piece = phoneRest() ? phoneListPiece(ctx, 1, kWaterWalk, 8, 128) : 256u;
    for (uint32_t g = 0; g < 256u; g += piece, ++phoneShort_.waterPieces)
    {
        if (g > 0)
            phoneCut(cmd);
        pc.nPlanets = (pc.nPlanets & 0xFFFFu) | g << 16;
        vkCmdPushConstants(cmd, waterPointsPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, std::min(piece, 256u - g), 1, 1); // strides over the lists (the satellites' length is GPU-side)
    }
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    if (phone::active())
        phoneWaterLook(ctx);
    return true;
}

// Inside the glare sum's render pass.
void SatelliteSim::recordWaterPointsDraw(VkCommandBuffer cmd, VulkanContext &ctx)
{
    const VkViewport vp{0, 0, (float)glareExtent.width, (float)glareExtent.height, 0, 1}; // (glareAccumImg)
    const VkRect2D sc{{0, 0}, glareExtent};
    const VkDescriptorSet sets[2] = {descSet, waterPointsSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPointsDraw);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, waterPointsPipeLayout, 0, 2, sets, 0, nullptr);
    PhoneWater &w = phoneWater_;
    if (!phone::active() || w.drawn == 0)
    {
        vkCmdDrawIndirect(cmd, waterPointsBuf, 0, 1, 16);
        return;
    }
    w.ranges = 0;
    for (uint32_t at = 0; at < w.drawn; at += kWaterDraw, ++w.ranges)
    {
        if (at != 0)
            phoneCut(cmd);
        vkCmdDraw(cmd, std::min(kWaterDraw, w.drawn - at), 1, at, 0);
    }
}
