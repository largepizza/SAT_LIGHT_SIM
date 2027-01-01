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

    VkDescriptorSetLayoutBinding b[9] = {};
    b[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    b[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    b[6] = {6, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[7] = {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[8] = {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}; // (a phone's waves: phone_sea.glsl)
    li.bindingCount = phone::active() ? 9 : 8;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &waterPointsLayout);
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 3;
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
    if (!phone::active() && cv2MarchDescLayout) // the satellites' glitter: the cloud march's set, and the points' buffer
    {
        const VkDescriptorSetLayoutBinding gb{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        li.bindingCount = 1;
        li.pBindings = &gb;
        vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &seaGlitterLayout);
        ps[0].descriptorCount = 1;
        pi.poolSizeCount = 1;
        vkCreateDescriptorPool(ctx.device, &pi, nullptr, &seaGlitterPool);
        ai.descriptorPool = seaGlitterPool;
        ai.pSetLayouts = &seaGlitterLayout;
        vkAllocateDescriptorSets(ctx.device, &ai, &seaGlitterSet);
        const VkWriteDescriptorSet gw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, seaGlitterSet, 0, 0, 1,
                                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[2], nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 1, &gw, 0, nullptr);
        const VkDescriptorSetLayout gl[2] = {cv2MarchDescLayout, seaGlitterLayout};
        pli.pSetLayouts = gl;
        pli.pushConstantRangeCount = 0;
        vkCreatePipelineLayout(ctx.device, &pli, nullptr, &seaGlitterPipeLayout);
    }
    const std::string err = buildWaterPointsPipelines(ctx);
    if (!err.empty())
        throw std::runtime_error("SatelliteSim: " + err);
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
        VkShaderModule gm = ctx.loadShader("shaders/sea_glitter.comp.spv");
        for (uint32_t pass = 0; pass < 2 && r == VK_SUCCESS; ++pass) // (specialization constant 2: kPass)
        {
            const VkSpecializationMapEntry me{2, 0, sizeof(uint32_t)};
            const VkSpecializationInfo si{1, &me, sizeof(pass), &pass};
            cc.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, gm, "main", &si};
            cc.layout = seaGlitterPipeLayout;
            VkPipeline np = VK_NULL_HANDLE;
            r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &cc, nullptr, &np);
            vkDestroyPipeline(ctx.device, seaGlitterPipes[pass], nullptr);
            seaGlitterPipes[pass] = np;
        }
        vkDestroyShaderModule(ctx.device, gm, nullptr);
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

// The satellites' glitter this frame (before the uniforms are filled): the side of the map of the sources (it lies in the far
// cloud layer's image, right of the sea's cloud reflection and above the mirrored land: a small window has no room and keeps
// the points), its share against the round images, its brightness.
void SatelliteSim::updateSeaGlitter(const VulkanContext &ctx)
{
    seaGlitter_ = glm::vec3(0.0f);
    const uint32_t W = ctx.swapExtent.width, H = ctx.swapExtent.height;
    const float eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0f;
    const float share = std::min(oceanSeaGlitter, 1.0f) * std::clamp(-sunDirENU.w * 10.0f, 0.0f, 1.0f) * (1.0f - glm::smoothstep(20000.0f, 40000.0f, eyeH));
    if (phone::active() || !(share > 0.0f) || !seaGlitterPipes[0] || !seaGlitterPipes[1] || !cv2FarView || !cv2ResolvePipeline || cloudsV2Off() || cloudFarBlend() > 0.0f)
        return;
    seaGlitter_ = glm::vec3(W >= 1088 && H >= 456 ? 256.0f : W >= 576 && H >= 230 ? 128.0f : 0.0f, share, std::max(oceanSeaGlitter, 1.0f));
}

// The map of the sources (sea_glitter.comp), after water_points.comp has listed the flares (listed) and the beam light volume
// is baked; sat_sky.frag reads it in this frame's draw.
void SatelliteSim::recordSeaGlitter(VkCommandBuffer cmd, bool listed)
{
    if (seaGlitter_.x < 0.5f || seaGlitterSet == VK_NULL_HANDLE)
        return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    if (!listed) // (no flares: the buffer's counts are an old frame's)
    {
        const uint32_t none[4] = {};
        mb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdUpdateBuffer(cmd, waterPointsBuf, 16, sizeof(none), none);
    }
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    const VkDescriptorSet sets[2] = {cv2HistParity == 0u ? cv2MarchDescSet : cv2MarchDescSetAlt, seaGlitterSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipes[0]);
    vkCmdDispatch(cmd, 1, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seaGlitterPipes[1]);
    const uint32_t g = (uint32_t)seaGlitter_.x / 8u;
    vkCmdDispatch(cmd, g, g, 1);
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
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
    // The waves' clock: the simulation's, but no faster than real time x 4 (warped, the facets would be noise).
    {
        const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const double dSim = std::abs(now - waterPointsLast_);
        waterPointsLast_ = now;
        const double most = 4.0 * std::clamp((double)skyTaaFrameDt, 0.0, 0.1);
        waterPointsClock_ = std::fmod(waterPointsClock_ + std::min(dSim, most), 4096.0);
        pc.waveTime = phone::active() && dSim <= most ? (float)simSecInDay : (float)waterPointsClock_; // (a phone's: the clock of the waves it draws, SatelliteSim.cpp pc.pad)
    }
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
