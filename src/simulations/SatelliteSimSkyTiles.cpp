// ── Phase 2: Stencil-masked fullscreen sat_sky.frag decomposition ──────────────────────────────
// Classifies each 32x32 target-pixel screen tile from the half-res sceneDepthTex into 3 disjoint
// buckets (SKY_ONLY=0, OCEAN_ONLY=1, MIXED_FULL=2). Inside skyTaaRenderPass:
//   1. Stencil attachment (S8_UINT / D24_S8) fast-clears to 2 (MIXED_FULL).
//   2. A vertex-only double-rate stencil pass stamps 0 on SKY_ONLY tiles and 1 on OCEAN_ONLY tiles.
//   3. Each non-empty bucket draws ONE fullscreen triangle (sat_sky.vert) with stencil EQUAL and
//      early_fragment_tests: hardware Coarse Stencil (ZCULL/Hi-S) rejects non-matching tiles before
//      launching fragment warps, eliminating all 32x32 diagonal quad overdraw and preserving native
//      Morton scanline texture-cache locality across all 3 buckets.

#include "SatelliteSim.h"
#include "../Phone.h"
#include "FrameProfile.h"
#include "Log.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp: made? starts it when nobody has
#endif

// The buckets this device draws: a phone's coast, sea and land are one, the mixed one (SATLIGHTSIM_SKY_TILES_ALL=1: all
// four there too, each 5 to 20 s more to compile; to measure on a phone, against the default and SATLIGHTSIM_NO_SKY_TILES=1).
static bool skyBucketUsed(uint32_t i)
{
#ifdef __EMSCRIPTEN__
    static const bool all = std::getenv("SATLIGHTSIM_SKY_TILES_ALL") != nullptr;
    return !phone::active() || i == 0u || i == 3u || all;
#else
    (void)i;
    return true;
#endif
}

static std::string skyTilePipeStats(VulkanContext &ctx, VkPipeline p)
{
    if (!ctx.pipelineStatsSupported || !p)
        return "";
    auto getProps = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(
        ctx.device, "vkGetPipelineExecutablePropertiesKHR");
    auto getStats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(
        ctx.device, "vkGetPipelineExecutableStatisticsKHR");
    if (!getProps || !getStats)
        return "";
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
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: std::snprintf(buf, sizeof(buf), "%s=%d", s.name, (int)s.value.b32); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: std::snprintf(buf, sizeof(buf), "%s=%lld", s.name, (long long)s.value.i64); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: std::snprintf(buf, sizeof(buf), "%s=%llu", s.name, (unsigned long long)s.value.u64); break;
            default: std::snprintf(buf, sizeof(buf), "%s=%.3g", s.name, s.value.f64); break;
            }
            out += std::string(out.empty() ? "" : ", ") + buf;
        }
    }
    return out;
}

bool SatelliteSim::skyTilesEnabled() const
{
    if (phoneSkyOn())
        return false; // (one small shader for every pixel)
    static const bool envDisabled = []() {
        const char *e = std::getenv("SATLIGHTSIM_NO_SKY_TILES");
        return e && e[0] != '\0' && e[0] != '0';
    }();
#ifdef __EMSCRIPTEN__
    // A phone has two of them: the open sky's shader, a third of the big one, joins once the browser has made it (its
    // compiler takes 25 s for the big one). A desktop's card gains nothing from it at that scale (RTX 3070 Ti); a phone's
    // may: the registers a shader needs decide how many pixels run at once.
    if (phone::active())
    {
        if (envDisabled || !skyNc_)
            return false;
        for (uint32_t i = kSkyTileBuckets; i-- > 0;) // (one after the other, the big one first)
            if (skyBucketUsed(i) && !vkwReady(skyTaaTilePipes[i]))
                return false;
        if (!vkwReady(skyTaaStampPipe) || !vkwReady(skyTileClassifyPipeline))
            return false;
    }
#endif
    if (envDisabled || fullSkyDeferred || skyTileClassifyPipeline == VK_NULL_HANDLE ||
        skyTaaStencilView == VK_NULL_HANDLE)
        return false;
    // Phase 4: Stencil-masked TAA buckets compile out the 430-line N_VIEW loop (-DSKY_AP_ONLY) and read
    // the 3D RGBA16F AP+Limb LUT from tcSet binding 4, so fall back to skyTaaPipeline when AP/limb is off
    // (e.g. >1000 km deep space, clouds_v2.sky_ap 0, or !tcSupported).
    if (!tcSupported || !terrainClipActive() || !skyApRanThisFrame || !skyApLimbRanThisFrame)
        return false;
    // Bypass for Potato/Planetarium/no-depth knockouts, terrain debug views, or live shader reload overrides.
    if ((debugDisableMask & (1024u | 262144u | 524288u)) != 0u)
        return false;
    if (terrainDebugView > 0.5f)
        return false;
    if (!skyFragSpvOverride.empty() || !skyTaaFragSpvOverride.empty())
        return false;
    return true;
}

void SatelliteSim::createSkyTileResources(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    // Buffer layout: stampCmds[3] (48 B) + fsCmds[4] (64 B) + uvec4 info (16 B) + uint tiles[3 * kSkyTileStride]
    const VkDeviceSize bufBytes = 128 + (VkDeviceSize)3u * kSkyTileStride * sizeof(uint32_t);
    ctx.createBuffer(bufBytes,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, skyTileBuf, skyTileMem);

    // Classify compute set layout: binding 0 = sceneDepthTex, binding 1 = SkyTileOut SSBO
    {
        VkDescriptorSetLayoutBinding b[2] = {};
        b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 2;
        ci.pBindings = b;
        if (vkCreateDescriptorSetLayout(dev, &ci, nullptr, &skyTileClassifyLayout) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTileClassifyLayout");
    }
    // Stencil-stamp vertex read set layout (set 0): binding 0 = SkyTileRead SSBO
    {
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 1;
        ci.pBindings = &b;
        if (vkCreateDescriptorSetLayout(dev, &ci, nullptr, &skyTileReadLayout) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTileReadLayout");
    }

    // Pool + 2 sets
    {
        VkDescriptorPoolSize ps[2] = {
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
        };
        VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pci.maxSets = 2;
        pci.poolSizeCount = 2;
        pci.pPoolSizes = ps;
        if (vkCreateDescriptorPool(dev, &pci, nullptr, &skyTilePool) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTilePool");

        VkDescriptorSetLayout layouts[2] = {skyTileClassifyLayout, skyTileReadLayout};
        VkDescriptorSet sets[2] = {};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = skyTilePool;
        ai.descriptorSetCount = 2;
        ai.pSetLayouts = layouts;
        if (vkAllocateDescriptorSets(dev, &ai, sets) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to allocate sky tile descriptor sets");
        skyTileClassifySet = sets[0];
        skyTileReadSet = sets[1];
    }

    // Write static SSBO descriptors
    {
        VkDescriptorBufferInfo bi{skyTileBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[2] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, skyTileClassifySet, 1, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, skyTileReadSet, 0, 0, 1,
                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        frameSafeUpdateDescriptorSets(dev, 2, w, 0, nullptr);
    }
    writeSkyTileDepthDescriptor(ctx);

    // Classify compute pipeline
    {
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &skyTileClassifyLayout;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(dev, &li, nullptr, &skyTileClassifyPipeLayout) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTileClassifyPipeLayout");

        VkShaderModule mod = ctx.loadShader("shaders/sky_tile_classify.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                    VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
        ci.layout = skyTileClassifyPipeLayout;
        if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &skyTileClassifyPipeline) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTileClassifyPipeline");
        vkDestroyShaderModule(dev, mod, nullptr);
    }

    // Stencil-stamp graphics pipeline layout (set 0 = SkyTileRead SSBO, no push constants)
    {
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &skyTileReadLayout;
        if (vkCreatePipelineLayout(dev, &li, nullptr, &skyTileStampPipeLayout) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create skyTileStampPipeLayout");
    }
}

void SatelliteSim::writeSkyTileDepthDescriptor(VulkanContext &ctx)
{
    if (!skyTileClassifySet || !sceneDepthView || !sceneDepthSampler)
        return;
    VkDescriptorImageInfo ii{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, skyTileClassifySet, 0, 0, 1,
                           VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
}

void SatelliteSim::destroySkyTaaTilePipelines(VkDevice device)
{
    if (skyTaaStampPipe != VK_NULL_HANDLE)
    {
        vkDestroyPipeline(device, skyTaaStampPipe, nullptr);
        skyTaaStampPipe = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < kSkyTileBuckets; ++i)
    {
        if (skyTaaTilePipes[i] != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(device, skyTaaTilePipes[i], nullptr);
            skyTaaTilePipes[i] = VK_NULL_HANDLE;
        }
    }
}

void SatelliteSim::createSkyTaaTilePipelines(VulkanContext &ctx)
{
    FPROF_SCOPE("skyTaa.tilePipelines");
    destroySkyTaaTilePipelines(ctx.device);
    if (fullSkyDeferred || !skyTileStampPipeLayout || !skyBgPipeLayout ||
        !skyTaaRenderPass || !skyTaaStencilView)
        return;

    const std::array<const char *, kSkyTileBuckets> fragPaths = {
        skyNc_ ? "shaders/sat_sky_taa_nc_only.frag.spv" : "shaders/sat_sky_taa_only.frag.spv",
        skyNc_ ? "shaders/sat_sky_taa_nc_ocean.frag.spv" : "shaders/sat_sky_taa_ocean.frag.spv",
        skyNc_ ? "shaders/sat_sky_taa_nc_terrain_clip.frag.spv" : "shaders/sat_sky_taa_terrain_clip.frag.spv",
#ifdef __EMSCRIPTEN__
        // The browser compiles each of the two for 40 s: the one that can also do without the aerial-perspective volume
        // draws the mixed tiles, and whole frames where there is none (recordSkyTaa).
        skyNc_ ? "shaders/sat_sky_taa_nc_clip.frag.spv" : "shaders/sat_sky_taa_clip.frag.spv",
#else
        skyNc_ ? "shaders/sat_sky_taa_nc_mixed_clip.frag.spv" : "shaders/sat_sky_taa_mixed_clip.frag.spv",
#endif
    };

    VkShaderModule stampVert = ctx.loadShader("shaders/sky_tile.vert.spv");
    VkShaderModule fsVert = ctx.loadShader("shaders/sat_sky.vert.spv");
    std::array<VkShaderModule, kSkyTileBuckets> frags{};
    for (uint32_t i = 0; i < kSkyTileBuckets; ++i)
        if (skyBucketUsed(i))
            frags[i] = ctx.loadShader(fragPaths[i]);

    const bool wantStats = ctx.pipelineStatsSupported &&
                           (ctx.capturePipelineStats ||
                            (std::getenv("SATLIGHTSIM_SKY_TILE_STATS") && std::getenv("SATLIGHTSIM_SKY_TILE_STATS")[0] != '0'));
    const auto t0 = std::chrono::steady_clock::now();

    // 1. Stencil-stamp pipeline (vertex-only, double-rate stencil write, dynamic stencil ref)
    VkResult stampRes = VK_SUCCESS;
    {
        VkPipelineShaderStageCreateInfo st{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        st.stage = VK_SHADER_STAGE_VERTEX_BIT;
        st.module = stampVert;
        st.pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        VkPipelineDynamicStateCreateInfo dsi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dsi.dynamicStateCount = 3;
        dsi.pDynamicStates = dyn;

        VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rast.polygonMode = VK_POLYGON_MODE_FILL;
        rast.cullMode = VK_CULL_MODE_NONE;
        rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rast.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkStencilOpState sop{};
        sop.failOp = VK_STENCIL_OP_KEEP;
        sop.passOp = VK_STENCIL_OP_REPLACE;
        sop.depthFailOp = VK_STENCIL_OP_KEEP;
        sop.compareOp = VK_COMPARE_OP_ALWAYS;
        sop.compareMask = 0xFFu;
        sop.writeMask = 0xFFu;
        sop.reference = 0u;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.stencilTestEnable = VK_TRUE;
        ds.front = sop;
        ds.back = sop;

        VkPipelineColorBlendAttachmentState cba[2] = {}; // colorWriteMask = 0 on both attachments
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 2;
        cb.pAttachments = cba;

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
        ci.layout = skyTileStampPipeLayout;
        ci.renderPass = skyTaaRenderPass;
        ci.subpass = 0;
        stampRes = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &skyTaaStampPipe);
    }

    // 2. Compile the 3 fullscreen stencil-tested sky bucket pipelines concurrently
    std::array<VkResult, kSkyTileBuckets> results{};
    results.fill(VK_SUCCESS);
    std::array<std::thread, kSkyTileBuckets> workers;
    for (uint32_t i = 0; i < kSkyTileBuckets; ++i)
    {
        if (!skyBucketUsed(i))
            continue;
        workers[i] = std::thread([&, i]() {
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                         VK_SHADER_STAGE_VERTEX_BIT, fsVert, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                         VK_SHADER_STAGE_FRAGMENT_BIT, frags[i], "main", nullptr};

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
            rast.cullMode = VK_CULL_MODE_NONE;
            rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rast.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkStencilOpState sop{};
            sop.failOp = VK_STENCIL_OP_KEEP;
            sop.passOp = VK_STENCIL_OP_KEEP;
            sop.depthFailOp = VK_STENCIL_OP_KEEP;
            sop.compareOp = VK_COMPARE_OP_EQUAL;
            sop.compareMask = 0xFFu;
            sop.writeMask = 0x00u;
            sop.reference = i;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.stencilTestEnable = VK_TRUE;
            ds.front = sop;
            ds.back = sop;

            VkPipelineColorBlendAttachmentState cba[2] = {};
            for (auto &a : cba)
            {
                a.blendEnable = VK_FALSE;
                a.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                   VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            }
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 2;
            cb.pAttachments = cba;

            VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            ci.stageCount = 2;
            ci.pStages = stages;
            ci.pVertexInputState = &vi;
            ci.pInputAssemblyState = &ia;
            ci.pViewportState = &vps;
            ci.pRasterizationState = &rast;
            ci.pMultisampleState = &ms;
            ci.pDepthStencilState = &ds;
            ci.pColorBlendState = &cb;
            ci.pDynamicState = &dsi;
            ci.layout = skyBgPipeLayout;
            ci.renderPass = skyTaaRenderPass;
            ci.subpass = 0;
            if (wantStats)
                ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;

            results[i] = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &skyTaaTilePipes[i]);
        });
    }
    for (auto &w : workers)
        if (w.joinable())
            w.join();

    vkDestroyShaderModule(ctx.device, stampVert, nullptr);
    vkDestroyShaderModule(ctx.device, fsVert, nullptr);
    for (VkShaderModule f : frags)
        if (f)
            vkDestroyShaderModule(ctx.device, f, nullptr);

    if (stampRes != VK_SUCCESS)
    {
        destroySkyTaaTilePipelines(ctx.device);
        throw std::runtime_error("SatelliteSim: failed to create skyTaaStampPipe");
    }
    for (uint32_t i = 0; i < kSkyTileBuckets; ++i)
    {
        if (results[i] != VK_SUCCESS)
        {
            destroySkyTaaTilePipelines(ctx.device);
            throw std::runtime_error("SatelliteSim: failed to create skyTaaTilePipes[" + std::to_string(i) + "]");
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    Log::line("sky tiles (TAA stencil-fs): 4 bucket pipelines ready in " + std::to_string((int)ms) + " ms");
    if (wantStats)
    {
        static const char *kBNames[kSkyTileBuckets] = {"SKY_ONLY", "OCEAN_ONLY", "TERRAIN_ONLY", "MIXED_FULL"};
        for (uint32_t i = 0; i < kSkyTileBuckets; ++i)
            Log::line("  sky tile[" + std::string(kBNames[i]) + "]: " + skyTilePipeStats(ctx, skyTaaTilePipes[i]));
    }
}

void SatelliteSim::destroySkyTileResources(VkDevice device)
{
    destroySkyTaaTilePipelines(device);
    if (skyTileClassifyPipeline) vkDestroyPipeline(device, skyTileClassifyPipeline, nullptr);
    if (skyTileClassifyPipeLayout) vkDestroyPipelineLayout(device, skyTileClassifyPipeLayout, nullptr);
    if (skyTileStampPipeLayout) vkDestroyPipelineLayout(device, skyTileStampPipeLayout, nullptr);
    if (skyTilePool) vkDestroyDescriptorPool(device, skyTilePool, nullptr);
    if (skyTileClassifyLayout) vkDestroyDescriptorSetLayout(device, skyTileClassifyLayout, nullptr);
    if (skyTileReadLayout) vkDestroyDescriptorSetLayout(device, skyTileReadLayout, nullptr);
    if (skyTileBuf) vkDestroyBuffer(device, skyTileBuf, nullptr);
    if (skyTileMem) vmaFreeMem(device, skyTileMem, nullptr);
    skyTileClassifyPipeline = VK_NULL_HANDLE;
    skyTileClassifyPipeLayout = VK_NULL_HANDLE;
    skyTileStampPipeLayout = VK_NULL_HANDLE;
    skyTilePool = VK_NULL_HANDLE;
    skyTileClassifyLayout = VK_NULL_HANDLE;
    skyTileReadLayout = VK_NULL_HANDLE;
    skyTileClassifySet = VK_NULL_HANDLE;
    skyTileReadSet = VK_NULL_HANDLE;
    skyTileBuf = VK_NULL_HANDLE;
    skyTileMem = VK_NULL_HANDLE;
    skyTilesClassified = false;
}

void SatelliteSim::recordSkyTileClassify(VkCommandBuffer cmd, VulkanContext & /*ctx*/, VkExtent2D targetExt)
{
    skyTilesClassified = false;
    if (!skyTilesEnabled() || targetExt.width == 0 || targetExt.height == 0)
        return;

    const uint32_t tilesX = (targetExt.width + 31u) / 32u;
    const uint32_t tilesY = (targetExt.height + 31u) / 32u;
    if ((uint64_t)tilesX * tilesY > kSkyTileStride)
        return;

    struct DrawCmd { uint32_t vertexCount, instanceCount, firstVertex, firstInstance; };
    const DrawCmd initCmds[7] = {
        {6u, 0u, 0u, 0u * kSkyTileStride}, // stampCmds[0]: SKY_ONLY quads
        {6u, 0u, 0u, 1u * kSkyTileStride}, // stampCmds[1]: OCEAN_ONLY quads
        {6u, 0u, 0u, 2u * kSkyTileStride}, // stampCmds[2]: TERRAIN_ONLY quads
        {3u, 0u, 0u, 0u},                  // fsCmds[0]: SKY_ONLY fullscreen triangle
        {3u, 0u, 0u, 0u},                  // fsCmds[1]: OCEAN_ONLY fullscreen triangle
        {3u, 0u, 0u, 0u},                  // fsCmds[2]: TERRAIN_ONLY fullscreen triangle
        {3u, 0u, 0u, 0u},                  // fsCmds[3]: MIXED_FULL fullscreen triangle
    };
    vkCmdUpdateBuffer(cmd, skyTileBuf, 0, sizeof(initCmds), initCmds);

    VkBufferMemoryBarrier b0{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    b0.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b0.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b0.srcQueueFamilyIndex = b0.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b0.buffer = skyTileBuf;
    b0.offset = 0;
    b0.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 1, &b0, 0, nullptr);

    struct ClassifyPC {
        uint32_t targetW, targetH, tilesX, tilesY, tileStride, skyOrMixed, pad1, pad2;
    } cpc = {targetExt.width, targetExt.height, tilesX, tilesY, kSkyTileStride, skyBucketUsed(1u) ? 0u : 1u, 0u, 0u};

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skyTileClassifyPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skyTileClassifyPipeLayout,
                            0, 1, &skyTileClassifySet, 0, nullptr);
    vkCmdPushConstants(cmd, skyTileClassifyPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    vkCmdDispatch(cmd, tilesX, tilesY, 1);

    VkBufferMemoryBarrier b1{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    b1.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b1.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    b1.srcQueueFamilyIndex = b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b1.buffer = skyTileBuf;
    b1.offset = 0;
    b1.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 0, nullptr, 1, &b1, 0, nullptr);

    skyTilesClassified = true;
}

void SatelliteSim::recordSkyTaaTiledDraw(VkCommandBuffer cmd, const SatDrawPC &pc)
{
    // 1. Double-rate stencil-only stamp of SKY_ONLY (0), OCEAN_ONLY (1), and TERRAIN_ONLY (2); MIXED_FULL (3) came from LOAD_OP_CLEAR.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyTaaStampPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyTileStampPipeLayout,
                            0, 1, &skyTileReadSet, 0, nullptr);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0u);
    vkCmdDrawIndirect(cmd, skyTileBuf, 0u, 1u, 16u);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 1u);
    vkCmdDrawIndirect(cmd, skyTileBuf, 16u, 1u, 16u);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 2u);
    vkCmdDrawIndirect(cmd, skyTileBuf, 32u, 1u, 16u);

    // 2. Fullscreen-triangle draws for each non-empty bucket with hardware Early/Coarse Stencil EQUAL.
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyBgPipeLayout, 0, 1, &skyDescSet, 0, nullptr);
    if (tcSupported)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyBgPipeLayout, 1, 1, &tcSet, 0, nullptr);
    vkCmdPushConstants(cmd, skyBgPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(pc), &pc);
    for (uint32_t b = 0; b < kSkyTileBuckets; ++b)
    {
        if (!skyBucketUsed(b))
            continue;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyTaaTilePipes[b]);
        vkCmdDrawIndirect(cmd, skyTileBuf, (VkDeviceSize)(48u + b * 16u), 1u, 16u);
    }
}
