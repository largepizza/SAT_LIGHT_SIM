// The rasterized terrain depth (render rework Phase 3, 2026-11-29): shaders/terrain_raster.vert has the design.
//
// A polar grid round the observer (kTrRings sinh-spaced distances x kTrCols bearings, no vertex buffer), displaced in
// the vertex shader by the terrain the marches see and LIFTED above it (the bound on what its LOD leaves out), drawn
// into an R32F distance + reverse-Z depth target at the sky pass's own resolution, projection and TAA jitter. The
// distance is a conservative SEED: scene_depth.comp's half-res march starts from it instead of from the quarter-res
// march (which this replaces), and sat_sky.frag's full-res march starts from the larger of it and the half-res depth,
// and skips pixels whose own ray misses the mesh. Both marches still finish on the true surface, so the image and the
// shared depth are the marched ones; what the raster buys is the march steps it removes.
//
// This file owns the pass, its target, the grid's index buffer (sector-major, so a run of visible wedges is one draw)
// and the CPU frustum culling of the wedges. Off (the marched reference) with "clouds.terrain_raster" 0,
// SATLIGHTSIM_NO_TERRAIN_RASTER=1, the terrain debug views, the depth or terrain knockouts, the procedural (non-clipmap)
// terrain, and above kTrMaxEyeM.
#include "SatelliteSim.h"
#include "Log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace
{
constexpr float kTrNoSurfaceT = 1e30f;   // common.glsl kNoSurfaceT
constexpr float kTrNearM = 0.25f;
constexpr VkFormat kTrFormat = VK_FORMAT_R32_SFLOAT;

VkImageView trMakeView(VkDevice dev, VkImage img, VkFormat fmt, VkImageAspectFlags aspect)
{
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = {aspect, 0, 1, 0, 1};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(dev, &vi, nullptr, &v) != VK_SUCCESS)
        throw std::runtime_error("terrain raster: image view");
    return v;
}
} // namespace

void SatelliteSim::createTerrainRaster(VulkanContext &ctx)
{
    static_assert(sizeof(TerrainRasterPC) == 128, "TerrainRasterPC must be exactly 128 bytes");
    if (const char *e = std::getenv("SATLIGHTSIM_NO_TERRAIN_RASTER"))
        trEnvOff = e[0] != '\0' && e[0] != '0';
    if (!trSupported)
    {
        Log::line("terrain raster: not supported (needs the terrain clipmap and 5 fragment storage images)");
        return;
    }
    VkDevice dev = ctx.device;

    // The pass: 0 the distance (R32F, cleared to kNoSurfaceT, left GENERAL for the samplers and imageLoad of the
    // depth and sky passes), 1 the depth (reverse-Z, cleared to 0, not kept).
    {
        VkAttachmentDescription att[2] = {};
        att[0].format = kTrFormat;
        att[0].samples = VK_SAMPLE_COUNT_1_BIT;
        att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        att[1] = att[0];
        att[1].format = ctx.depthFormat;
        att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference cref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference dref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &cref;
        sub.pDepthStencilAttachment = &dref;
        // In: last frame's compute / fragment reads of the distance (write-after-read). Out: this frame's
        // scene_depth.comp (sampled) and sat_sky.frag (imageLoad).
        VkSubpassDependency dep[2] = {};
        dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        dep[0].dstSubpass = 0;
        dep[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dep[0].srcAccessMask = 0;
        dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dep[1].srcSubpass = 0;
        dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = 2;
        rp.pAttachments = att;
        rp.subpassCount = 1;
        rp.pSubpasses = &sub;
        rp.dependencyCount = 2;
        rp.pDependencies = dep;
        if (vkCreateRenderPass(dev, &rp, nullptr, &trPass) != VK_SUCCESS)
            throw std::runtime_error("terrain raster: render pass");
    }

    // Set 0: the elevation and water-class maps, CloudParams, terrainFrameBuf (the eye's ground). Set 1: tcSet.
    {
        const VkShaderStageFlags st = VK_SHADER_STAGE_VERTEX_BIT;
        VkDescriptorSetLayoutBinding b[4] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},
                                             {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st, nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 4;
        li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &trSetLayout);
        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 1;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = ps;
        vkCreateDescriptorPool(dev, &pi, nullptr, &trPool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = trPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &trSetLayout;
        vkAllocateDescriptorSets(dev, &ai, &trSet);

        VkDescriptorImageInfo elev{earthElevSampler ? earthElevSampler : noiseSampler,
                                   earthElevView ? earthElevView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo spec{earthSpecSampler ? earthSpecSampler : noiseSampler,
                                   earthSpecView ? earthSpecView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo ubo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
        VkDescriptorBufferInfo frame{terrainFrameBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[4] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, trSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                &elev, nullptr, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, trSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                &spec, nullptr, nullptr};
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, trSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr,
                &ubo, nullptr};
        w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, trSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr,
                &frame, nullptr};
        frameSafeUpdateDescriptorSets(dev, 4, w, 0, nullptr);
    }

    // The pipeline: no vertex input (gl_VertexIndex), no culling (a ridge's back is a surface too), reverse-Z GREATER.
    {
        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(TerrainRasterPC)};
        const VkDescriptorSetLayout lays[2] = {trSetLayout, tcSetLayout};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 2;
        li.pSetLayouts = lays;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &li, nullptr, &trPipeLayout);

        VkShaderModule vs = ctx.loadShader("shaders/terrain_raster.vert.spv");
        VkShaderModule fs = ctx.loadShader("shaders/terrain_raster.frag.spv");
        VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                     {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "main";
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fs;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_TRUE;
        ds.depthCompareOp = VK_COMPARE_OP_GREATER;
        VkPipelineColorBlendAttachmentState cb{};
        cb.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cbs.attachmentCount = 1;
        cbs.pAttachments = &cb;
        const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gp.stageCount = 2;
        gp.pStages = stages;
        gp.pVertexInputState = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds;
        gp.pColorBlendState = &cbs;
        gp.pDynamicState = &dy;
        gp.layout = trPipeLayout;
        gp.renderPass = trPass;
        const VkResult r = vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &gp, nullptr, &trPipeline);
        vkDestroyShaderModule(dev, vs, nullptr);
        vkDestroyShaderModule(dev, fs, nullptr);
        if (r != VK_SUCCESS)
            throw std::runtime_error("terrain raster: pipeline");
    }

    // The grid's triangles, sector-major: sector s holds columns [s C, (s + 1) C) of every ring pair, so the visible
    // wedges [s0, s1] are indices [s0 n, (s1 + 1) n). The last column wraps to column 0.
    {
        const uint32_t C = kTrCols / kTrSectors;
        std::vector<uint32_t> idx;
        idx.reserve((size_t)(kTrRings - 1) * kTrCols * 6);
        for (int s = 0; s < kTrSectors; ++s)
            for (int i = 0; i + 1 < kTrRings; ++i)
                for (uint32_t c = s * C; c < (uint32_t)(s + 1) * C; ++c)
                {
                    const uint32_t c1 = (c + 1) % kTrCols;
                    const uint32_t a = i * kTrCols + c, b = i * kTrCols + c1;
                    const uint32_t d = (i + 1) * kTrCols + c, e = (i + 1) * kTrCols + c1;
                    idx.insert(idx.end(), {a, b, d, b, e, d});
                }
        const VkDeviceSize bytes = idx.size() * sizeof(uint32_t);
        VkBuffer stage = VK_NULL_HANDLE;
        VmaAllocation stageMem = VK_NULL_HANDLE;
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stage, stageMem);
        void *p = nullptr;
        vmaMapMem(dev, stageMem, 0, bytes, 0, &p);
        std::memcpy(p, idx.data(), (size_t)bytes);
        vmaUnmapMem(dev, stageMem);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, trIndexBuf, trIndexMem);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        const VkBufferCopy cp{0, 0, bytes};
        vkCmdCopyBuffer(cmd, stage, trIndexBuf, 1, &cp);
        ctx.endOneTimeCommands(cmd);
        vkDestroyBuffer(dev, stage, nullptr);
        vmaFreeMem(dev, stageMem, nullptr);
        Log::line("terrain raster: " + std::to_string(kTrRings) + " x " + std::to_string(kTrCols) + " grid, " +
                  std::to_string(idx.size() / 3) + " triangles, " + std::to_string((int)(bytes >> 10)) + " KB of indices" +
                  (trEnvOff ? " (SATLIGHTSIM_NO_TERRAIN_RASTER: off)" : ""));
    }
    // A 1x1 target until the first frame sizes it: tcSet binding 3 and the depth's seed binding must be valid.
    ensureTerrainRasterTarget(ctx, 1, 1);
}

void SatelliteSim::destroyTerrainRaster(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    if (trFb) vkDestroyFramebuffer(dev, trFb, nullptr);
    if (trDistView) vkDestroyImageView(dev, trDistView, nullptr);
    if (trDepthView) vkDestroyImageView(dev, trDepthView, nullptr);
    if (trDistImg) vkDestroyImage(dev, trDistImg, nullptr);
    if (trDepthImg) vkDestroyImage(dev, trDepthImg, nullptr);
    if (trDistMem) vmaFreeMem(dev, trDistMem, nullptr);
    if (trDepthMem) vmaFreeMem(dev, trDepthMem, nullptr);
    if (trPipeline) vkDestroyPipeline(dev, trPipeline, nullptr);
    if (trPipeLayout) vkDestroyPipelineLayout(dev, trPipeLayout, nullptr);
    if (trPool) vkDestroyDescriptorPool(dev, trPool, nullptr);
    if (trSetLayout) vkDestroyDescriptorSetLayout(dev, trSetLayout, nullptr);
    if (trPass) vkDestroyRenderPass(dev, trPass, nullptr);
    if (trIndexBuf) vkDestroyBuffer(dev, trIndexBuf, nullptr);
    if (trIndexMem) vmaFreeMem(dev, trIndexMem, nullptr);
    trFb = VK_NULL_HANDLE;
    trDistView = trDepthView = VK_NULL_HANDLE;
    trDistImg = trDepthImg = VK_NULL_HANDLE;
    trDistMem = trDepthMem = VK_NULL_HANDLE;
    trPipeline = VK_NULL_HANDLE;
    trPipeLayout = VK_NULL_HANDLE;
    trPool = VK_NULL_HANDLE;
    trSet = VK_NULL_HANDLE;
    trSetLayout = VK_NULL_HANDLE;
    trPass = VK_NULL_HANDLE;
    trIndexBuf = VK_NULL_HANDLE;
    trIndexMem = VK_NULL_HANDLE;
    trW = trH = 0;
}

// (Re)creates the target at w x h; true when it changed. The descriptors that name it are rewritten.
bool SatelliteSim::ensureTerrainRasterTarget(VulkanContext &ctx, uint32_t w, uint32_t h)
{
    w = std::max(w, 1u);
    h = std::max(h, 1u);
    if (!trPass || (w == trW && h == trH && trFb))
        return false;
    VkDevice dev = ctx.device;
    if (trFb)
    {
        vkDeviceWaitIdle(dev);
        vkDestroyFramebuffer(dev, trFb, nullptr);
        vkDestroyImageView(dev, trDistView, nullptr);
        vkDestroyImageView(dev, trDepthView, nullptr);
        vkDestroyImage(dev, trDistImg, nullptr);
        vkDestroyImage(dev, trDepthImg, nullptr);
        vmaFreeMem(dev, trDistMem, nullptr);
        vmaFreeMem(dev, trDepthMem, nullptr);
    }
    ctx.createImage(w, h, kTrFormat,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    trDistImg, trDistMem);
    ctx.createImage(w, h, ctx.depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, trDepthImg, trDepthMem);
    trDistView = trMakeView(dev, trDistImg, kTrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
    trDepthView = trMakeView(dev, trDepthImg, ctx.depthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
    const VkImageView views[2] = {trDistView, trDepthView};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = trPass;
    fi.attachmentCount = 2;
    fi.pAttachments = views;
    fi.width = w;
    fi.height = h;
    fi.layers = 1;
    if (vkCreateFramebuffer(dev, &fi, nullptr, &trFb) != VK_SUCCESS)
        throw std::runtime_error("terrain raster: framebuffer");
    trW = w;
    trH = h;
    // Defined ("no surface") and GENERAL before any reader: a frame that does not raster leaves it as it is.
    {
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        ctx.imageBarrier(cmd, trDistImg, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue none{};
        none.float32[0] = kTrNoSurfaceT;
        const VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, trDistImg, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &rng);
        ctx.imageBarrier(cmd, trDistImg, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
    }
    writeTerrainRasterDescriptors(ctx);
    return true;
}

// tcSet binding 3 (sat_sky.frag's imageLoad) and binding 7 of the raster-seeded scene-depth set (sampled).
void SatelliteSim::writeTerrainRasterDescriptors(VulkanContext &ctx)
{
    if (!trDistView)
        return;
    VkDescriptorImageInfo store{VK_NULL_HANDLE, trDistView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo smp{sceneDepthSampler, trDistView, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {};
    uint32_t n = 0;
    if (tcSet)
        w[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, tcSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &store,
                  nullptr, nullptr};
    if (sceneDepthRDescSet && sceneDepthSampler)
        w[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sceneDepthRDescSet, 7, 0, 1,
                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &smp, nullptr, nullptr};
    if (n)
        frameSafeUpdateDescriptorSets(ctx.device, n, w, 0, nullptr);
}

// Whether this frame rasterizes (the CPU's call, before the depth passes; recordTerrainRaster then always draws).
bool SatelliteSim::terrainRasterWanted(const GpuCloudParams &cp) const
{
    if (!trSupported || trEnvOff || terrainRaster < 0.5f || !trPipeline || !sceneDepthRDescSet)
        return false;
    if (!terrainClipActive() || sceneDepthClipPipeline == VK_NULL_HANDLE)
        return false;   // the mesh reads the clipmap: the procedural marches would see another surface
    if ((debugDisableMask & (1u | 1024u)) != 0u || terrainDebugView != 0 || phoneGroundStep_ > 0)
        return false;   // the terrain / depth knockouts and the terrain debug views keep the marched reference
    if (cp.skyScreenW < 1.0f || cp.skyScreenH < 1.0f)
        return false;
    const float eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0f;
    return eyeH < kTrMaxEyeM;
}

void SatelliteSim::recordTerrainRaster(VkCommandBuffer cmd, VulkanContext &ctx, const GpuCloudParams &cp)
{
    trActiveNow = false;
    trSectorsDrawn = 0;
    const uint32_t W = (uint32_t)(cp.skyScreenW + 0.5f), H = (uint32_t)(cp.skyScreenH + 0.5f);
    ensureTerrainRasterTarget(ctx, W, H);

    const float eyeH = std::max(obsTerrainH, obsHeightOffset) + 2.0f;
    const float tanH = std::tan(0.5f * glm::radians(camera.fovYDeg));
    const float aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;   // sat_sky's (buildSkyDrawPC)
    // The reach: the marches' tCap (sat_sky.frag / scene_depth.comp) and the terrain's fade-out distance, + 5% (a ray's
    // length is at least the ground distance to its point).
    const float tCap = glm::mix(250000.0f, 3600000.0f, glm::clamp(eyeH / 400000.0f, 0.0f, 1.0f));
    const float rMax = 1.05f * std::min(tCap, cp.terrainDistFadeEndM);

    const int trMode = (int)(terrainRaster + 0.5f);
    const bool trueSurf = (trMode == 4 || trMode == 5);
    TerrainRasterPC pc{};
    pc.skyView = camera.viewMatrix();
    pc.proj = glm::vec4(1.0f / (tanH * aspect), 1.0f / tanH, kTrNearM, terrainRasterLift);
    pc.jit = glm::vec4(-2.0f * cp.taaJitter.x / (float)W, -2.0f * cp.taaJitter.y / (float)H, rMax, (float)(kTrRings - 1));
    pc.obsECEFDir = glm::vec4(obsDir, obsHeightOffset);
    // grid.w: 0 = un-lifted surface (modes 4/5: 1 sample/vert, no lift), 1 = 1-sample lifted seed, 5 = 5-sample lifted seed.
    pc.grid = glm::vec4((float)kTrCols, 1.0f, 0.5f, trueSurf ? 0.0f : (terrainRasterSamples >= 3.0f ? 5.0f : 1.0f));

    // What is in view, per wedge (kTrCols / kTrSectors columns) and radial band (kTrBands ring ranges): the hull of a
    // band (its inner and outer arcs at both edges and the middle, the middle pushed out to contain the arc; from the
    // lowest ground below the curvature drop to the highest the band can reach) against the four side planes and the
    // eye's plane, 2% wider for the jitter. A band is drawn unless all its hull is outside one plane. The rings' radii
    // are the vertex shader's (a = half the eye's height above the ground, from the CPU's DEM here) with a x0.7 / x1.4
    // margin for the difference; the highest ground a band reaches: the eye's ground + 400 m + 2 x its outer radius
    // (slopes of the DEM and the detail stay well under 2), at most 9.5 km.
    constexpr int kTrBands = 8;
    static const int kBandRing[kTrBands + 1] = {0, 32, 64, 112, 168, 224, 288, 360, kTrRings - 1};
    bool vis[kTrSectors][kTrBands];
    {
        const glm::mat3 V = glm::mat3(pc.skyView);
        const float tw = tanH * aspect * 1.02f, th = tanH * 1.02f;
        const float R = 6371000.0f;
        const float aCpu = std::max(1.0f, 0.5f * std::max(eyeH - obsTerrainH, 0.0f));
        const float kCpu = std::asinh(rMax / aCpu) / (float)(kTrRings - 1);
        const float half = glm::pi<float>() / (float)kTrSectors;
        for (int bnd = 0; bnd < kTrBands; ++bnd)
        {
            const float r0 = bnd == 0 ? 0.0f : 0.7f * aCpu * std::sinh(kCpu * (float)kBandRing[bnd]);
            const float r1 = std::min(1.4f * aCpu * std::sinh(kCpu * (float)kBandRing[bnd + 1]), 1.02f * rMax);
            const float zTop = std::min(9500.0f, obsTerrainH + 400.0f + 2.0f * r1) - eyeH;
            const float zLow0 = -300.0f - R * (1.0f - std::cos(r0 / R)) - eyeH;
            const float zLow1 = -300.0f - R * (1.0f - std::cos(r1 / R)) - eyeH;
            for (int sec = 0; sec < kTrSectors; ++sec)
            {
                const float a0 = 2.0f * half * (float)sec, a1 = a0 + 2.0f * half, am = a0 + half;
                const float az[3] = {a0, a1, am};
                bool outAll[5] = {true, true, true, true, true};
                for (int ri = 0; ri < 2; ++ri)
                    for (int ai = 0; ai < 3; ++ai)
                        for (int zi = 0; zi < 2; ++zi)
                        {
                            const float r = (ri == 0 ? r0 : r1) / (ai == 2 ? std::cos(half) : 1.0f);
                            const glm::vec3 p(r * std::cos(az[ai]), r * std::sin(az[ai]),
                                              zi == 0 ? (ri == 0 ? zLow0 : zLow1) : zTop);
                            const glm::vec3 c = V * p;
                            const float f[5] = {-c.x - c.z * tw, c.x - c.z * tw, -c.y - c.z * th, c.y - c.z * th, -c.z};
                            for (int k = 0; k < 5; ++k)
                                outAll[k] = outAll[k] && f[k] < 0.0f;
                        }
                vis[sec][bnd] = !(outAll[0] || outAll[1] || outAll[2] || outAll[3] || outAll[4]);
            }
        }
    }

    VkClearValue clears[2] = {};
    clears[0].color.float32[0] = kTrNoSurfaceT;
    clears[1].depthStencil = {0.0f, 0};   // reverse-Z
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = trPass;
    rb.framebuffer = trFb;
    rb.renderArea = {{0, 0}, {trW, trH}};
    rb.clearValueCount = 2;
    rb.pClearValues = clears;
    phoneDrawCut(cmd);
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    {
        const VkViewport vp{0.0f, 0.0f, (float)trW, (float)trH, 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {trW, trH}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, trPipeline);
        const VkDescriptorSet sets[2] = {trSet, tcSet};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, trPipeLayout, 0, 2, sets, 0, nullptr);
        vkCmdPushConstants(cmd, trPipeLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
        vkCmdBindIndexBuffer(cmd, trIndexBuf, 0, VK_INDEX_TYPE_UINT32);
        // Draws: a whole run of fully visible wedges is one draw; otherwise each wedge's runs of visible bands.
        const uint32_t perRing = (uint32_t)(kTrCols / kTrSectors) * 6u;
        const uint32_t perSector = (uint32_t)(kTrRings - 1) * perRing;
        // (A phone: no more than six wedges a submit.)
        const uint32_t most = phoneGround() ? 6u * perSector : ~0u;
        uint32_t held = 0;
        phoneShort_.groundDraws = 1;
        const auto draw = [&](uint32_t n, uint32_t from)
        {
            if (held != 0 && n > most - std::min(held, most))
                phoneDrawCut(cmd), held = 0, ++phoneShort_.groundDraws;
            held += n;
            vkCmdDrawIndexed(cmd, n, 1, from, 0, 0);
        };
        auto full = [&](int sec)
        {
            for (int bnd = 0; bnd < kTrBands; ++bnd)
                if (!vis[sec][bnd])
                    return false;
            return true;
        };
        for (int sec = 0; sec < kTrSectors;)
        {
            if (full(sec))
            {
                int e = sec;
                while (e + 1 < kTrSectors && (uint32_t)(e + 2 - sec) <= most / perSector && full(e + 1))
                    ++e;
                draw((uint32_t)(e - sec + 1) * perSector, (uint32_t)sec * perSector);
                trSectorsDrawn += (uint32_t)(e - sec + 1) * kTrBands;
                sec = e + 1;
                continue;
            }
            for (int bnd = 0; bnd < kTrBands;)
            {
                if (!vis[sec][bnd])
                {
                    ++bnd;
                    continue;
                }
                int e = bnd;
                while (e + 1 < kTrBands && vis[sec][e + 1])
                    ++e;
                const uint32_t i0 = (uint32_t)kBandRing[bnd], i1 = (uint32_t)kBandRing[e + 1];
                draw((i1 - i0) * perRing, (uint32_t)sec * perSector + i0 * perRing);
                trSectorsDrawn += (uint32_t)(e - bnd + 1);
                bnd = e + 1;
            }
            ++sec;
        }
    }
    vkCmdEndRenderPass(cmd);
    phoneDrawCut(cmd);

    // The readers' flag (terrain_clip.glsl's tcAxE.w; recordTerrainClip wrote 0 this frame).
    // 1.0 = conservative seed (modes 1/3), 2.0 = true un-lifted surface (mode 4, Low), 3.0 = refined true surface (mode 5, Med/High).
    if (tcUboMapped && trMode != 2)   // (debug mode 2: the half-res depth's seed only)
        static_cast<GpuTerrainClip *>(tcUboMapped)->axE.w = (trMode == 5) ? 3.0f : (trMode == 4) ? 2.0f : 1.0f;
    trActiveNow = true;
}
