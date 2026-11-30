// ── The rasterized terrain depth (render backend phase 3) ───────────────────────────────────────────────────────────
// The ground drawn as a GPU-displaced mesh into a hardware depth buffer (shaders/terrain_raster.vert: D32, reverse-Z,
// vertex stage only), in place of scene_depth.comp's quarter-resolution march from the eye. The half-resolution depth
// pass (scene_depth.comp -DSD_RASTER) takes the nearest mesh depth over each of its texels as the start of its own
// march, which is then a step or two long. docs/subsystems/terrain.md "The rasterized terrain depth".
//
// This file owns the depth target, its render pass and pipeline, the index buffer, the third scene-depth descriptor
// set (the half-res pass's, with the raster depth at binding 7) and the per-frame draw. The mesh has no vertex
// buffer: terrain_raster.vert places a vertex from its index (ring, column) and the instance (sector).

#include "SatelliteSim.h"
#include "Log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <stdexcept>
#include <vector>

namespace
{
const VkFormat kTrFormat = VK_FORMAT_D32_SFLOAT;
}

bool SatelliteSim::terrainRasterActive() const
{
    // The vertex shader reads the detail from the height clipmap: with the detail on and the clipmap off there is
    // nothing baked to read, and the quarter-res march runs as before.
    return terrainRaster > 0.5f && tcSupported && trPipeline != VK_NULL_HANDLE && sceneDepthRastPipeline != VK_NULL_HANDLE &&
           trDepthImg != VK_NULL_HANDLE && sceneDepthRDescSet != VK_NULL_HANDLE &&
           (terrainClipActive() || terrainDetailStrength <= 0.0f);
}

void SatelliteSim::createTerrainRaster(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    if (!tcSupported)
        return;
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, kTrFormat, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((fp.optimalTilingFeatures & need) != need)
        {
            Log::line("terrain raster: D32_SFLOAT is not an attachment + sampled format here; the quarter-res march runs");
            return;
        }
    }

    // The render pass: one depth attachment, cleared to 0 (reverse-Z: nothing), left readable by the depth pass.
    {
        VkAttachmentDescription att{};
        att.format = kTrFormat;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.pDepthStencilAttachment = &ref;
        const VkPipelineStageFlags dsStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        VkSubpassDependency deps[2] = {};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;   // last frame's read by the depth pass
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        deps[0].dstStageMask = dsStages;
        deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps[1].srcSubpass = 0;                     // this frame's read by the depth pass
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = dsStages;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        ci.attachmentCount = 1;
        ci.pAttachments = &att;
        ci.subpassCount = 1;
        ci.pSubpasses = &sub;
        ci.dependencyCount = 2;
        ci.pDependencies = deps;
        if (vkCreateRenderPass(dev, &ci, nullptr, &trRenderPass) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the terrain raster render pass");
    }

    // Layout: set 0 = a scene-depth set (the vertex stage reads the DEM, the water map, CloudParams and the frame
    // buffer from it), set 1 = the height clipmap's readers' set.
    {
        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SceneDepthPC)};
        const VkDescriptorSetLayout lays[2] = {sceneDepthDescLayout, tcSetLayout};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 2;
        li.pSetLayouts = lays;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(dev, &li, nullptr, &trPipeLayout) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the terrain raster pipeline layout");
    }
    {
        VkShaderModule vert = ctx.loadShader("shaders/terrain_raster.vert.spv");
        VkPipelineShaderStageCreateInfo st{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        st.stage = VK_SHADER_STAGE_VERTEX_BIT;
        st.module = vert;
        st.pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dsi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dsi.dynamicStateCount = 2;
        dsi.pDynamicStates = dyn;
        VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rast.polygonMode = VK_POLYGON_MODE_FILL;
        rast.cullMode = VK_CULL_MODE_NONE;   // a start distance, not a picture: the nearest face either way
        rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rast.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_GREATER;   // reverse-Z
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 1;
        ci.pStages = &st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rast;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dsi;
        ci.layout = trPipeLayout;
        ci.renderPass = trRenderPass;
        const VkResult r = vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &trPipeline);
        vkDestroyShaderModule(dev, vert, nullptr);
        if (r != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the terrain raster pipeline");
    }
    // The half-res depth pass that starts from the raster depth.
    {
        VkShaderModule mod = ctx.loadShader("shaders/scene_depth_rast.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
        ci.layout = sceneDepthPipeLayout;
        const VkResult r = vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &sceneDepthRastPipeline);
        vkDestroyShaderModule(dev, mod, nullptr);
        if (r != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the scene_depth (raster) compute pipeline");
    }

    // One sector's indices: ring pairs x kTrSectorCols quads. A vertex is ring * (kTrSectorCols + 1) + column.
    {
        const uint32_t stride = kTrSectorCols + 1;
        std::vector<uint32_t> idx;
        idx.reserve((size_t)(kTrRings - 1) * kTrSectorCols * 6);
        for (uint32_t k = 0; k + 1 < (uint32_t)kTrRings; ++k)
            for (uint32_t c = 0; c < (uint32_t)kTrSectorCols; ++c)
            {
                const uint32_t a = k * stride + c, b = a + 1, d = a + stride, e = d + 1;
                idx.insert(idx.end(), {a, d, b, b, d, e});
            }
        const VkDeviceSize bytes = idx.size() * sizeof(uint32_t);
        VkBuffer stg = VK_NULL_HANDLE;
        VmaAllocation stgMem = VK_NULL_HANDLE;
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stg, stgMem);
        void *p = nullptr;
        vmaMapMem(dev, stgMem, 0, bytes, 0, &p);
        std::memcpy(p, idx.data(), (size_t)bytes);
        vmaUnmapMem(dev, stgMem);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, trIndexBuf, trIndexMem);
        VkCommandBuffer c = ctx.beginOneTimeCommands();
        const VkBufferCopy cp{0, 0, bytes};
        vkCmdCopyBuffer(c, stg, trIndexBuf, 1, &cp);
        ctx.endOneTimeCommands(c);
        vkDestroyBuffer(dev, stg, nullptr);
        vmaFreeMem(dev, stgMem, nullptr);
    }

    // The third scene-depth set (the pool was sized for it).
    {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = sceneDepthDescPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &sceneDepthDescLayout;
        if (vkAllocateDescriptorSets(dev, &ai, &sceneDepthRDescSet) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to allocate the scene_depth (raster) descriptor set");
        VkSampler elevS = earthElevSampler ? earthElevSampler : noiseSampler;
        VkImageView elevV = earthElevView ? earthElevView : noiseTexView;
        VkSampler specS = earthSpecSampler ? earthSpecSampler : noiseSampler;
        VkImageView specV = earthSpecView ? earthSpecView : noiseTexView;
        VkDescriptorImageInfo elevInfo{elevS, elevV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo specInfo{specS, specV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo uboInfo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
        VkDescriptorBufferInfo frameInfo{terrainFrameBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[4] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 0, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &elevInfo, nullptr, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 1, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &specInfo, nullptr, nullptr};
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 4, 0, 1,
                VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uboInfo, nullptr};
        w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 5, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &frameInfo, nullptr};
        frameSafeUpdateDescriptorSets(dev, 4, w, 0, nullptr);
    }
    createTerrainRasterTarget(ctx);
    Log::line("terrain raster: on (" + std::to_string(kTrRings) + " rings x " + std::to_string(kTrAzCols) + " columns)");
}

// The depth target: twice the half-res depth pass's grid in each axis, so each of its texels covers 2 x 2 raster
// pixels exactly. Recreated with the scene depth (a resize, a render-scale change); writes the set's bindings 2
// (the half-res image the pass writes) and 7 (this depth).
void SatelliteSim::createTerrainRasterTarget(VulkanContext &ctx)
{
    if (!trRenderPass || !sceneDepthRDescSet)
        return;
    destroyTerrainRasterTarget(ctx.device);
    const VkExtent2D half = computeHalfExtent(ctx);
    trExtent = {half.width * 2u, half.height * 2u};
    ctx.createImage(trExtent.width, trExtent.height, kTrFormat,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    trDepthImg, trDepthMem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = trDepthImg;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kTrFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCreateImageView(ctx.device, &vci, nullptr, &trDepthView);
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = trRenderPass;
    fci.attachmentCount = 1;
    fci.pAttachments = &trDepthView;
    fci.width = trExtent.width;
    fci.height = trExtent.height;
    fci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &trFramebuffer) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the terrain raster framebuffer");
    // The layout the set names, before the first pass has drawn into it (the set is bound, the pass not run, while
    // the raster is switched off).
    {
        VkCommandBuffer c = ctx.beginOneTimeCommands();
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = trDepthImg;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        VkClearDepthStencilValue zero{0.0f, 0};
        const VkImageSubresourceRange rng{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        b.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        vkCmdClearDepthStencilImage(c, trDepthImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        ctx.endOneTimeCommands(c);
    }
    VkDescriptorImageInfo store{VK_NULL_HANDLE, sceneDepthView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo seed{sceneDepthSampler, trDepthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[2] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            &store, nullptr, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 7, 0, 1,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &seed, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
}

void SatelliteSim::destroyTerrainRasterTarget(VkDevice device)
{
    if (trFramebuffer) vkDestroyFramebuffer(device, trFramebuffer, nullptr);
    if (trDepthView) vkDestroyImageView(device, trDepthView, nullptr);
    if (trDepthImg)
    {
        vkDestroyImage(device, trDepthImg, nullptr);
        vmaFreeMem(device, trDepthMem, nullptr);
    }
    trFramebuffer = VK_NULL_HANDLE;
    trDepthView = VK_NULL_HANDLE;
    trDepthImg = VK_NULL_HANDLE;
    trDepthMem = VK_NULL_HANDLE;
    trExtent = {0, 0};
}

void SatelliteSim::destroyTerrainRaster(VkDevice device)
{
    destroyTerrainRasterTarget(device);
    if (trPipeline) vkDestroyPipeline(device, trPipeline, nullptr);
    if (sceneDepthRastPipeline) vkDestroyPipeline(device, sceneDepthRastPipeline, nullptr);
    if (trPipeLayout) vkDestroyPipelineLayout(device, trPipeLayout, nullptr);
    if (trRenderPass) vkDestroyRenderPass(device, trRenderPass, nullptr);
    if (trIndexBuf)
    {
        vkDestroyBuffer(device, trIndexBuf, nullptr);
        vmaFreeMem(device, trIndexMem, nullptr);
    }
    trPipeline = sceneDepthRastPipeline = VK_NULL_HANDLE;
    trPipeLayout = VK_NULL_HANDLE;
    trRenderPass = VK_NULL_HANDLE;
    trIndexBuf = VK_NULL_HANDLE;
    trIndexMem = VK_NULL_HANDLE;
    sceneDepthRDescSet = VK_NULL_HANDLE;   // (freed with its pool)
}

// The draw: this frame's grid (a, c, the rings in reach) and the sectors the frustum holds. dpc is the depth
// passes' push block (the same view, fov and aspect: the depth lands on the rays those passes build).
void SatelliteSim::recordTerrainRaster(VkCommandBuffer cmd, VulkanContext &, const SceneDepthPC &dpc)
{
    const double R = 6371000.0;   // common.glsl R_EARTH
    // a: the eye's distance to the nearest ground (recordTerrainClip's estimate from the CPU's DEM, which counts the
    // detail's relief as ground, so it errs small: rings spent under the eye, never a coarse mesh on a near wall).
    const double a = std::clamp(0.7 * tcNearGroundM, 1.5, 2.0e6);
    // The reach: the march's own cap, and no farther than the limb of the terrain shell.
    const double obsEffH = (double)std::max(obsTerrainH, obsHeightOffset);
    const double tCap = glm::mix(250000.0, 3600000.0, std::clamp(obsEffH / 400000.0, 0.0, 1.0));
    const double limb = R * (std::acos(R / (R + obsEffH + 2.0)) + std::acos(R / (R + 9600.0)));
    const double rhoMax = 1.03 * std::min(tCap, limb);
    const double span = std::asinh(rhoMax / a);
    // c: the rings' spacing as a fraction of the distance. All the rings where that is coarser than kCMin, else as
    // many as reach rhoMax at kCMin (from altitude the range is a few decades, not twelve).
    const double kCMin = 0.006;
    double c = span / (double)(kTrRings - 1);
    int rings = kTrRings;
    if (c < kCMin)
    {
        c = kCMin;
        rings = std::clamp((int)std::ceil(span / c) + 1, 2, (int)kTrRings);
    }

    // The sectors: a ray keeps its ground track's azimuth, so the frustum's azimuth range is that of its perimeter,
    // unless the vertical through the eye runs inside it (looking down past the nadir, or up past the zenith).
    const int kSectors = kTrAzCols / kTrSectorCols;
    const glm::mat3 V(dpc.skyView);
    const float tanH = std::tan(0.5f * dpc.fovYRad), tanW = tanH * dpc.aspect;
    int first = 0, count = kSectors;
    {
        const glm::vec3 dn = V * glm::vec3(0.0f, 0.0f, -1.0f);   // the nadir, then the zenith, in camera space
        auto inside = [&](const glm::vec3 &v) {
            return v.z < 0.0f && std::abs(v.x) <= -v.z * tanW * 1.05f && std::abs(v.y) <= -v.z * tanH * 1.05f;
        };
        const glm::vec3 fwd = glm::transpose(V) * glm::vec3(0.0f, 0.0f, -1.0f);
        if (!inside(dn) && !inside(-dn) && std::abs(fwd.z) < 0.999f)
        {
            const double az0 = std::atan2((double)fwd.x, (double)fwd.y);
            double lo = 0.0, hi = 0.0;
            bool all = false;
            const int kN = 8;   // samples a side
            for (int s = 0; s < 4 * kN && !all; ++s)
            {
                const float u = -1.0f + 2.0f * (float)(s % kN) / (float)kN;
                glm::vec2 n;
                switch (s / kN)
                {
                case 0: n = {u, -1.0f}; break;
                case 1: n = {1.0f, u}; break;
                case 2: n = {-u, 1.0f}; break;
                default: n = {-1.0f, -u}; break;
                }
                const glm::vec3 d = glm::transpose(V) * glm::vec3(n.x * tanW, -n.y * tanH, -1.0f);
                if (std::hypot(d.x, d.y) < 0.02f * glm::length(d))
                {
                    all = true;   // a perimeter ray all but vertical: its azimuth means nothing
                    break;
                }
                double dAz = std::atan2((double)d.x, (double)d.y) - az0;
                dAz -= 2.0 * glm::pi<double>() * std::round(dAz / (2.0 * glm::pi<double>()));
                lo = std::min(lo, dAz);
                hi = std::max(hi, dAz);
            }
            const double secW = 2.0 * glm::pi<double>() / (double)kSectors;
            if (!all && hi - lo < 2.0 * glm::pi<double>() - 3.0 * secW)
            {
                const int s0 = (int)std::floor((az0 + lo) / secW) - 1, s1 = (int)std::floor((az0 + hi) / secW) + 1;
                count = std::min(s1 - s0 + 1, kSectors);
                first = ((s0 % kSectors) + kSectors) % kSectors;
            }
        }
    }
    trRingsDrawn = rings;
    trSectorsDrawn = count;

    SceneDepthPC pc = dpc;
    pc.quarterPass = 0.0f;
    pc.sunDirENU = glm::vec4((float)a, (float)c, dpc.fovYRad / (float)std::max(trExtent.height / 2u, 1u), terrainRasterLift);

    VkClearValue clear{};
    clear.depthStencil = {0.0f, 0};
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = trRenderPass;
    bi.framebuffer = trFramebuffer;
    bi.renderArea = {{0, 0}, trExtent};
    bi.clearValueCount = 1;
    bi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, (float)trExtent.width, (float)trExtent.height, 0.0f, 1.0f};
    const VkRect2D sc{{0, 0}, trExtent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, trPipeline);
    const VkDescriptorSet sets[2] = {sceneDepthQDescSet, tcSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, trPipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, trPipeLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
    vkCmdBindIndexBuffer(cmd, trIndexBuf, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, (uint32_t)(rings - 1) * kTrSectorCols * 6u, (uint32_t)count, 0, 0, (uint32_t)first);
    vkCmdEndRenderPass(cmd);
}
