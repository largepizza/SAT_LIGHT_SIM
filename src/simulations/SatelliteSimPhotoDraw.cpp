// Photo mode, the GPU side: the target and its pipelines, the splat / background / compute-accumulate passes, the
// viewfinder and the readback. docs/subsystems/photo-mode.md.

#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"
#include "SatelliteSimPhotoVideo.h"

using namespace satphoto;

bool SatelliteSim::PhotoState::checkFormat(VulkanContext &ctx)
{
    if (!formatChecked)
    {
        formatChecked = true;
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, kSensorFormat, &fp);
        blendOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0 &&
                  (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0;
        linearOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        storageOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        Log::line(std::string("photo: R32G32B32A32_SFLOAT additive blend ") + (blendOk ? "supported" : "NOT supported") +
                  ", linear filter " + (linearOk ? "supported" : "not supported") + ", storage image " +
                  (storageOk ? "supported" : "NOT supported") +
                  (blendOk ? "" : storageOk ? ": the exposure accumulates in compute (sensor_accum.comp)" : ": no photo mode"));
    }
    return useCompute() ? storageOk : blendOk;
}

void SatelliteSim::PhotoState::freeCpu(VkDevice device)
{
    if (cpuBuf)
    {
        vmaUnmapMem(device, cpuMem);
        vkDestroyBuffer(device, cpuBuf, nullptr);
        vmaFreeMem(device, cpuMem, nullptr);
    }
    cpuBuf = VK_NULL_HANDLE;
    cpuMem = VK_NULL_HANDLE;
    cpuPx = nullptr;
    cpuSerial = 0;
}

void SatelliteSim::PhotoState::destroyTarget(VulkanContext &ctx)
{
    if (!parked) freeCpu(ctx.device); // (parked: the CPU copy is the frame ensureGpu restores)
    if (fb) vkDestroyFramebuffer(ctx.device, fb, nullptr);
    if (view) vkDestroyImageView(ctx.device, view, nullptr);
    if (img) vkDestroyImage(ctx.device, img, nullptr);
    if (imgMem) vmaFreeMem(ctx.device, imgMem, nullptr);
    fb = VK_NULL_HANDLE;
    view = VK_NULL_HANDLE;
    img = VK_NULL_HANDLE;
    imgMem = VK_NULL_HANDLE;
    imgW = imgH = 0;
}

// Photo mode closed, nothing running (photoWindowTick): its VRAM back to the eye. The finished frame is read back first
// (its CPU copy is host memory) and kept for ensureGpu to restore; an unfinished one is dropped.
void SatelliteSim::PhotoState::parkGpu(VulkanContext &ctx)
{
    if (parked || exposing || img == VK_NULL_HANDLE) return;
    const bool keep = done && readTarget(ctx);
    ctx.drainFrames();
    layersReset();
    livePark(ctx.device, &ctx);
    destroyEyeHold(ctx.device);
    VkBuffer kb = cpuBuf;
    VmaAllocation km = cpuMem;
    const float *kp = cpuPx;
    cpuBuf = VK_NULL_HANDLE, cpuMem = VK_NULL_HANDLE, cpuPx = nullptr; // (destroyTarget would free them)
    parkedW = imgW, parkedH = imgH;
    destroyTarget(ctx);
    if (keep)
        cpuBuf = kb, cpuMem = km, cpuPx = kp, cpuSerial = drawSerial;
    else if (kb)
    {
        vmaUnmapMem(ctx.device, km);
        vkDestroyBuffer(ctx.device, kb, nullptr);
        vmaFreeMem(ctx.device, km, nullptr);
    }
    parkedDone = keep;
    parked = true;
    viewOn = false;
}

void SatelliteSim::PhotoState::destroyAll(VkDevice device, VulkanContext *ctx)
{
    if (ctx) destroyTarget(*ctx);
    liveDestroy(device, ctx);
    layersDestroy(device);
    for (VkPipeline *p : {&splatPipe, &bgPipe, &viewPipe, &satPipe, &accPipe})
    {
        if (*p) vkDestroyPipeline(device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    for (VkPipelineLayout *l : {&splatLayout, &bgLayout, &viewLayout, &satLayout, &accLayout})
    {
        if (*l) vkDestroyPipelineLayout(device, *l, nullptr);
        *l = VK_NULL_HANDLE;
    }
    if (descPool) vkDestroyDescriptorPool(device, descPool, nullptr);
    if (viewDescLayout) vkDestroyDescriptorSetLayout(device, viewDescLayout, nullptr);
    if (satDescLayout) vkDestroyDescriptorSetLayout(device, satDescLayout, nullptr);
    if (accDescLayout) vkDestroyDescriptorSetLayout(device, accDescLayout, nullptr);
    if (rp) vkDestroyRenderPass(device, rp, nullptr);
    destroyEyeHold(device); // (its set's layout and sampler are the view's)
    if (sampler) vkDestroySampler(device, sampler, nullptr);
    destroyPsfGpu(device);
    cityDestroy(device, ctx);
    descPool = VK_NULL_HANDLE;
    viewDescLayout = satDescLayout = accDescLayout = VK_NULL_HANDLE;
    viewDescSet = satDescSet = accDescSet = VK_NULL_HANDLE;
    viewPipeRp = VK_NULL_HANDLE;
    rp = VK_NULL_HANDLE;
    sampler = VK_NULL_HANDLE;
    gpuInit = false;
    if (ctx && refBuf) ctx->slottedDestroy(&refBuf);
    refBuf = VK_NULL_HANDLE;
    refMap = nullptr;
    for (auto bm : {std::pair<VkBuffer *, VmaAllocation *>{&satParamsBuf, &satParamsMem}, {&satSensorBuf, &satSensorMem},
                    {&satOutBuf, &satOutMem}, {&instDev, &instDevMem}, {&refDev, &refDevMem}, {&bgDev, &bgDevMem}})
    {
        if (*bm.first) vkDestroyBuffer(device, *bm.first, nullptr);
        if (*bm.second) vmaFreeMem(device, *bm.second, nullptr);
        *bm.first = VK_NULL_HANDLE;
        *bm.second = VK_NULL_HANDLE;
    }
    if (ctx)
    {
        if (instBuf) ctx->slottedDestroy(&instBuf);
        if (bgBuf) ctx->slottedDestroy(&bgBuf);
        if (rbSat >= 0) ctx->readbackDestroy(rbSat);
    }
    instBuf = bgBuf = VK_NULL_HANDLE;
    rbSat = -1;
}

// Everything the GPU side needs, made on first use (photo mode costs nothing until then), and the target again
// whenever its size changes.
void SatelliteSim::PhotoState::ensureGpu(SatelliteSim &sim, VulkanContext &ctx)
{
    if (!checkFormat(ctx)) return;
    vk = &ctx;
    const VkDevice dev = ctx.device;
    ensurePsfGpu(ctx); // the PSF's textures + set (set 0 of the splat pipeline, set 1 of the compute accumulation)
    auto blendAdd = [] {
        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        return cba;
    };
    // One graphics pipeline: dynamic viewport / scissor, no depth, a triangle list.
    auto makePipe = [&](const char *vs, const char *fs, const VkPipelineVertexInputStateCreateInfo &vi,
                        const VkPipelineColorBlendAttachmentState &cba, VkPipelineLayout layout, VkRenderPass pass) {
        VkShaderModule vert = ctx.loadShader(vs), frag = ctx.loadShader(fs);
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rast.polygonMode = VK_POLYGON_MODE_FILL;
        rast.cullMode = VK_CULL_MODE_NONE;
        rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rast.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_FALSE;
        dss.depthWriteEnable = VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rast;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &dss;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &ds;
        ci.layout = layout;
        ci.renderPass = pass;
        ci.subpass = 0;
        VkPipeline p = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &p) != VK_SUCCESS)
            p = VK_NULL_HANDLE;
        vkDestroyShaderModule(dev, vert, nullptr);
        vkDestroyShaderModule(dev, frag, nullptr);
        return p;
    };

    if (!gpuInit)
    {
        gpuInit = true;
        gpuCompute = useCompute();
    }
    if (!gpuCompute && rp == VK_NULL_HANDLE)
    {
        // ── The render pass: LOAD (the exposure accumulates), GENERAL throughout (the view samples it there) ──
        VkAttachmentDescription color{};
        color.format = kSensorFormat;
        color.samples = VK_SAMPLE_COUNT_1_BIT;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &color;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        if (vkCreateRenderPass(dev, &rpci, nullptr, &rp) != VK_SUCCESS)
            throw std::runtime_error("photo: failed to create the sensor render pass");
    }
    if (sampler == VK_NULL_HANDLE)
    {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = linearOk ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &sci, nullptr, &sampler);

        // ── Buffers: the splat instances and the background grid (one copy per frame slot) ──
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        ctx.slotted(&instBuf, &instMem, &instMap, (VkDeviceSize)kInstCap * sizeof(GpuSensorInst),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorInst");
        ctx.slotted(&bgBuf, &bgMem, &bgMap, (VkDeviceSize)kBgGx * kBgGy * 6 * sizeof(GpuSensorInst),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorBg");
        const VkDeviceSize refBytes = ((VkDeviceSize)kTileMax + 1 + kRefCap) * sizeof(uint32_t);
        const VkDeviceSize bgGridBytes = (VkDeviceSize)(kBgGx + 1) * (kBgGy + 1) * sizeof(glm::vec4);
        if (gpuCompute)
        {
            // The compute accumulation reads device-local copies: this frame's commands copy the slot's staging in.
            const VkBufferUsageFlags dst = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            ctx.slotted(&refBuf, &refMem, &refMap, refBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, "sensorTiles");
            ctx.createBuffer((VkDeviceSize)kInstCap * sizeof(GpuSensorInst), dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, instDev, instDevMem);
            ctx.createBuffer(refBytes, dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, refDev, refDevMem);
            ctx.createBuffer(bgGridBytes, dst, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, bgDev, bgDevMem);
        }

        // ── The satellite pass: set 0 = the orbit set (read-only), set 1 = its own ──
        ctx.createBuffer(sizeof(GpuSatStatsParams) * kSensorSlots,
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satParamsBuf, satParamsMem);
        ctx.createBuffer(sizeof(GpuSensorParams) * kSensorSlots,
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satSensorBuf, satSensorMem);
        ctx.createBuffer(kSensorOutBytes,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, satOutBuf, satOutMem);
        rbSat = ctx.readbackCreate(kSensorOutBytes, &rbSatMap, "sensorSats");

        VkDescriptorSetLayoutBinding sb[3] = {};
        sb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        sb[1] = {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        sb[2] = {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sli.bindingCount = 3;
        sli.pBindings = sb;
        vkCreateDescriptorSetLayout(dev, &sli, nullptr, &satDescLayout);
        VkDescriptorSetLayoutBinding vb{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo vli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        vli.bindingCount = 1;
        vli.pBindings = &vb;
        vkCreateDescriptorSetLayout(dev, &vli, nullptr, &viewDescLayout);

        VkDescriptorSetLayoutBinding ab[4] = {};
        ab[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        for (uint32_t i = 1; i < 4; ++i) ab[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo ali{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ali.bindingCount = 4;
        ali.pBindings = ab;
        vkCreateDescriptorSetLayout(dev, &ali, nullptr, &accDescLayout);

        VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
                                      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 4;
        pi.pPoolSizes = ps;
        pi.maxSets = 3;
        vkCreateDescriptorPool(dev, &pi, nullptr, &descPool);
        const VkDescriptorSetLayout all[3] = {satDescLayout, viewDescLayout, accDescLayout};
        VkDescriptorSet sets[3] = {};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPool;
        ai.descriptorSetCount = 3;
        ai.pSetLayouts = all;
        vkAllocateDescriptorSets(dev, &ai, sets);
        satDescSet = sets[0];
        viewDescSet = sets[1];
        accDescSet = sets[2];
        if (gpuCompute)
        {
            VkDescriptorBufferInfo a1{instDev, 0, VK_WHOLE_SIZE}, a2{refDev, 0, VK_WHOLE_SIZE}, a3{bgDev, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet aw[3] = {};
            aw[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a1, nullptr};
            aw[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a2, nullptr};
            aw[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &a3, nullptr};
            vkUpdateDescriptorSets(dev, 3, aw, 0, nullptr);
            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SensorAccumPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            const VkDescriptorSetLayout accSets[2] = {accDescLayout, psfSetLayout()};
            pli.setLayoutCount = 2;
            pli.pSetLayouts = accSets;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &accLayout);
            VkShaderModule mod = ctx.loadShader("shaders/sensor_accum.comp.spv");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
            ci.layout = accLayout;
            if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &accPipe) != VK_SUCCESS)
                accPipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, mod, nullptr);
        }
        VkDescriptorBufferInfo b0{satParamsBuf, 0, VK_WHOLE_SIZE}, b2{satSensorBuf, 0, VK_WHOLE_SIZE}, b3{satOutBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[3] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b0, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b2, nullptr};
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, satDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b3, nullptr};
        vkUpdateDescriptorSets(dev, 3, w, 0, nullptr);

        {
            const VkDescriptorSetLayout sl[2] = {sim.orbitDescLayout, satDescLayout};
            VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SatOrbitPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 2;
            pli.pSetLayouts = sl;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &satLayout);
            VkShaderModule mod = ctx.loadShader("shaders/sat_orbit_sensor.comp.spv");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
            ci.layout = satLayout;
            if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &satPipe) != VK_SUCCESS)
                satPipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, mod, nullptr);
        }

        // ── The splat and background pipelines (additive into the target) ──
        if (!gpuCompute)
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(SensorSplatPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            const VkDescriptorSetLayout psfLayout = psfSetLayout();
            pli.setLayoutCount = 1;
            pli.pSetLayouts = &psfLayout;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &splatLayout);
            VkPipelineLayoutCreateInfo bli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            vkCreatePipelineLayout(dev, &bli, nullptr, &bgLayout);
            VkVertexInputAttributeDescription attrs[2] = {
                {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuSensorInst, seg)},
                {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuSensorInst, flux)},
            };
            VkVertexInputBindingDescription bindI{0, sizeof(GpuSensorInst), VK_VERTEX_INPUT_RATE_INSTANCE};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bindI;
            vi.vertexAttributeDescriptionCount = 2;
            vi.pVertexAttributeDescriptions = attrs;
            splatPipe = makePipe("shaders/sensor_splat.vert.spv", "shaders/sensor_splat.frag.spv", vi, blendAdd(), splatLayout, rp);
            VkVertexInputBindingDescription bindV{0, sizeof(GpuSensorInst), VK_VERTEX_INPUT_RATE_VERTEX};
            vi.pVertexBindingDescriptions = &bindV;
            bgPipe = makePipe("shaders/sensor_bg.vert.spv", "shaders/sensor_bg.frag.spv", vi, blendAdd(), bgLayout, rp);
        }
        {
            VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SensorViewPC)};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 1;
            pli.pSetLayouts = &viewDescLayout;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &pcr;
            vkCreatePipelineLayout(dev, &pli, nullptr, &viewLayout);
        }
    }
    if (viewPipe == VK_NULL_HANDLE || viewPipeRp != ctx.renderPass)
    {
        if (viewPipe)
        {
            ctx.drainFrames();
            vkDestroyPipeline(dev, viewPipe, nullptr);
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_FALSE;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        viewPipe = makePipe("shaders/sensor_view.vert.spv", "shaders/sensor_view.frag.spv", vi, cba, viewLayout, ctx.renderPass);
        viewPipeRp = ctx.renderPass;
    }

    if (img == VK_NULL_HANDLE || imgW != tw || imgH != th)
    {
        ctx.drainFrames();
        layersReset(); // their rectangles are the old target's
        destroyTarget(ctx);
        imgW = tw;
        imgH = th;
        ctx.createImage(imgW, imgH, kSensorFormat,
                        (gpuCompute ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        img, imgMem);
        ctx.setAllocationPriority(imgMem, kPhotoVramPriority); // (paged out before the eye view's memory)
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = kSensorFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vci.image = img;
        vkCreateImageView(dev, &vci, nullptr, &view);
        {
            auto cmd = ctx.beginOneTimeCommands();
            ctx.imageBarrier(cmd, img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue zero{};
            VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            ctx.imageBarrier(cmd, img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            ctx.endOneTimeCommands(cmd);
        }
        if (!gpuCompute)
        {
            VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fci.renderPass = rp;
            fci.attachmentCount = 1;
            fci.pAttachments = &view;
            fci.width = imgW;
            fci.height = imgH;
            fci.layers = 1;
            if (vkCreateFramebuffer(dev, &fci, nullptr, &fb) != VK_SUCCESS)
                throw std::runtime_error("photo: failed to create the sensor framebuffer");
        }
        else
        {
            VkDescriptorImageInfo si{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet sw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, accDescSet, 0, 0, 1,
                                    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &si, nullptr, nullptr};
            frameSafeUpdateDescriptorSets(dev, 1, &sw, 0, nullptr);
        }
        VkDescriptorImageInfo ii{sampler, view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, viewDescSet, 0, 0, 1,
                               VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        ++drawSerial;
        done = false;
        // Back from parkGpu with the same size: the finished frame's electrons into the new target, its CPU copy kept.
        if (parked)
        {
            parked = false;
            if (parkedDone && cpuBuf && imgW == parkedW && imgH == parkedH)
            {
                auto cmd = ctx.beginOneTimeCommands();
                ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                                 VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy region{};
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {imgW, imgH, 1};
                vkCmdCopyBufferToImage(cmd, cpuBuf, img, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
                ctx.imageBarrier(cmd, img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                                 VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                ctx.endOneTimeCommands(cmd);
                done = true;
                cpuSerial = drawSerial;
            }
            else
                freeCpu(dev);
        }
        Log::line("photo: sensor target " + std::to_string(imgW) + " x " + std::to_string(imgH) + " RGBA32F (" +
                  std::to_string((size_t)imgW * imgH * 16 / (1024 * 1024)) + " MB)");
    }
}

// The target copied to host memory (stats, dump, png). Waits for the frames in flight: a harness-time operation.
bool SatelliteSim::PhotoState::readTarget(VulkanContext &ctx)
{
    if (!img) return parked && parkedDone && cpuPx; // parked: the frame's CPU copy
    if (cpuPx && cpuSerial == drawSerial) return true;
    ctx.drainFrames();
    const VkDeviceSize bytes = (VkDeviceSize)imgW * imgH * 16;
    if (!cpuBuf)
    {
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VulkanContext::kHostReadProps, cpuBuf,
                         cpuMem); // (SRC: parkGpu's frame goes back into the target from here)
        void *p = nullptr;
        if (vmaMapMem(ctx.device, cpuMem, 0, bytes, 0, &p) != VK_SUCCESS)
        {
            vkDestroyBuffer(ctx.device, cpuBuf, nullptr);
            vmaFreeMem(ctx.device, cpuMem, nullptr);
            cpuBuf = VK_NULL_HANDLE;
            cpuMem = VK_NULL_HANDLE;
            return false;
        }
        cpuPx = static_cast<const float *>(p);
    }
    auto cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, img, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {imgW, imgH, 1};
    vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_GENERAL, cpuBuf, 1, &region);
    ctx.endOneTimeCommands(cmd);
    vmaInvalidateMem(ctx.device, cpuMem);
    cpuSerial = drawSerial;
    return true;
}

// The compute path's bins: which of this frame's instances can touch each 32-px tile. Writes the slot's staging
// (starts per tile, then the references) and returns how many instances were taken (fewer than asked when the
// reference list is full: the rest wait a frame).
uint32_t SatelliteSim::PhotoState::binTiles(const GpuSensorInst *src, uint32_t maxN)
{
    const int tx = (int)((imgW + kTilePx - 1) / kTilePx), ty = (int)((imgH + kTilePx - 1) / kTilePx);
    const uint32_t nT = (uint32_t)(tx * ty);
    const float T = (float)kTilePx, half = 0.5f * T * 1.41421357f;
    tileCount.assign((size_t)nT + 1, 0u);
    refTmp.clear();
    uint32_t taken = 0;
    for (; taken < maxN; ++taken)
    {
        const GpuSensorInst &g = src[taken];
        const float R = instReach(g); // sensor_psf.glsl psfReach: by the instance's tier
        const glm::vec2 p0(g.seg.x, g.seg.y), p1(g.seg.z, g.seg.w);
        const float minx = std::min(p0.x, p1.x) - R, maxx = std::max(p0.x, p1.x) + R;
        const float miny = std::min(p0.y, p1.y) - R, maxy = std::max(p0.y, p1.y) + R;
        if (!(maxx >= 0.0f && maxy >= 0.0f && minx < (float)imgW && miny < (float)imgH)) continue; // off the target (or NaN)
        const auto tileOf = [T](float v, int n) { return (int)std::floor(std::clamp(v / T, 0.0f, (float)(n - 1))); };
        const int ax = tileOf(minx, tx), bx = tileOf(maxx, tx);
        const int ay = tileOf(miny, ty), by = tileOf(maxy, ty);
        const glm::vec2 d = p1 - p0;
        const float L2 = glm::dot(d, d);
        const bool sweep = L2 > 1e-6f && (bx > ax + 1 || by > ay + 1);
        const size_t before = refTmp.size();
        for (int y = ay; y <= by; ++y)
            for (int x = ax; x <= bx; ++x)
            {
                if (sweep)
                {
                    // The quad's farthest corner is R sqrt(2) from the segment: a tile farther than that plus its
                    // own half diagonal cannot hold a pixel of it.
                    const glm::vec2 c((x + 0.5f) * T, (y + 0.5f) * T);
                    const float t = std::clamp(glm::dot(c - p0, d) / L2, 0.0f, 1.0f);
                    if (glm::length(c - (p0 + d * t)) > R * 1.41421357f + half) continue;
                }
                refTmp.emplace_back((uint32_t)(y * tx + x), taken);
            }
        if (refTmp.size() > kRefCap)
        {
            refTmp.resize(before);
            break;
        }
    }
    for (const auto &tr : refTmp) ++tileCount[tr.first + 1];
    for (uint32_t i = 0; i < nT; ++i) tileCount[i + 1] += tileCount[i];
    uint32_t *out = static_cast<uint32_t *>(refMap);
    std::memcpy(out, tileCount.data(), ((size_t)nT + 1) * sizeof(uint32_t));
    uint32_t *refs = out + nT + 1;
    for (const auto &tr : refTmp) refs[tileCount[tr.first]++] = tr.second; // tileCount is spent as the cursors
    refCount = (uint32_t)refTmp.size();
    return taken;
}

void SatelliteSim::PhotoState::draw(VkCommandBuffer cmd, VulkanContext &ctx)
{
    const size_t pending = queue.size() - queueHead;
    endPsfBatch(); // the wide tier's threshold for the next batch, from what this one's candidates cost
    const bool layerAdds = layersPrepare(cmd, ctx); // image layers: uploads now, the adds below
    if (!clearPending && !bgDirty && pending == 0 && !layerAdds) return;
    if (gpuCompute)
    {
        // ── Without float32 blending: one compute pass gathers this frame's instances and background per pixel ──
        if (!accPipe || !refMap || !instMap || !bgMap) return;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (clearPending)
        {
            ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue zero{};
            vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            clearPending = false;
        }
        uint32_t nInst = 0;
        if (pending > 0)
        {
            nInst = binTiles(queue.data() + queueHead, (uint32_t)std::min<size_t>(pending, kInstCap));
            std::memcpy(instMap, queue.data() + queueHead, (size_t)nInst * sizeof(GpuSensorInst));
            queueHead += nInst;
            if (queueHead == queue.size())
            {
                queue.clear();
                queueHead = 0;
            }
        }
        const bool bgNow = bgDirty;
        if (bgNow)
        {
            glm::vec4 *g = static_cast<glm::vec4 *>(bgMap);
            for (size_t i = 0; i < (size_t)(kBgGx + 1) * (kBgGy + 1); ++i)
                g[i] = glm::vec4(bgPending[i * 3], bgPending[i * 3 + 1], bgPending[i * 3 + 2], 0.0f);
            std::fill(bgPending.begin(), bgPending.end(), 0.0f);
            bgDirty = false;
        }
        if (nInst > 0 || bgNow)
        {
            const uint32_t tx = (imgW + kTilePx - 1) / kTilePx, ty = (imgH + kTilePx - 1) / kTilePx;
            if (nInst > 0)
            {
                VkBufferCopy ci{0, 0, (VkDeviceSize)nInst * sizeof(GpuSensorInst)};
                vkCmdCopyBuffer(cmd, instBuf, instDev, 1, &ci);
                VkBufferCopy cr{0, 0, ((VkDeviceSize)tx * ty + 1 + refCount) * sizeof(uint32_t)};
                vkCmdCopyBuffer(cmd, refBuf, refDev, 1, &cr);
            }
            if (bgNow)
            {
                VkBufferCopy cb{0, 0, (VkDeviceSize)(kBgGx + 1) * (kBgGy + 1) * sizeof(glm::vec4)};
                vkCmdCopyBuffer(cmd, bgBuf, bgDev, 1, &cb);
            }
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            SensorAccumPC pc{};
            pc.dims[0] = (int32_t)imgW;
            pc.dims[1] = (int32_t)imgH;
            pc.dims[2] = (int32_t)tx;
            pc.dims[3] = (int32_t)(tx * ty + 1);
            pc.grid[0] = kBgGx;
            pc.grid[1] = kBgGy;
            pc.grid[2] = bgNow ? 1 : 0;
            pc.grid[3] = nInst > 0 ? 1 : 0;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, accPipe);
            const VkDescriptorSet accSets[2] = {accDescSet, psfSet()};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, accLayout, 0, 2, accSets, 0, nullptr);
            vkCmdPushConstants(cmd, accLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (imgW + 7) / 8, (imgH + 7) / 8, 1);
        }
        if (layerAdds) layersDraw(cmd, ctx);
        // ... -> the view's sampled read in this frame's main pass.
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ++drawSerial;
        return;
    }
    if (clearPending)
    {
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue zero{};
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        clearPending = false;
        ctx.imageBarrier(cmd, img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    }
    else
        ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const uint32_t nInst = (uint32_t)std::min<size_t>(pending, kInstCap);
    if (nInst > 0 && instMap)
    {
        std::memcpy(instMap, queue.data() + queueHead, (size_t)nInst * sizeof(GpuSensorInst));
        queueHead += nInst;
        if (queueHead == queue.size())
        {
            queue.clear();
            queueHead = 0;
        }
    }
    uint32_t bgVerts = 0;
    if (bgDirty && bgMap)
    {
        GpuSensorInst *v = static_cast<GpuSensorInst *>(bgMap);
        auto vert = [&](int gx, int gy) {
            const float *e = &bgPending[((size_t)gy * (kBgGx + 1) + gx) * 3];
            GpuSensorInst g;
            g.seg = glm::vec4((float)gx / kBgGx * 2.0f - 1.0f, (float)gy / kBgGy * 2.0f - 1.0f, 0.0f, 1.0f);
            g.flux = glm::vec4(e[0], e[1], e[2], 0.0f);
            return g;
        };
        for (int gy = 0; gy < kBgGy; ++gy)
            for (int gx = 0; gx < kBgGx; ++gx)
            {
                v[bgVerts++] = vert(gx, gy);
                v[bgVerts++] = vert(gx + 1, gy);
                v[bgVerts++] = vert(gx + 1, gy + 1);
                v[bgVerts++] = vert(gx, gy);
                v[bgVerts++] = vert(gx + 1, gy + 1);
                v[bgVerts++] = vert(gx, gy + 1);
            }
        std::fill(bgPending.begin(), bgPending.end(), 0.0f);
        bgDirty = false;
    }

    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = rp;
    rbi.framebuffer = fb;
    rbi.renderArea = {{0, 0}, {imgW, imgH}};
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0, 0, (float)imgW, (float)imgH, 0, 1};
    VkRect2D sc{{0, 0}, {imgW, imgH}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    VkDeviceSize off = 0;
    if (bgVerts > 0 && bgPipe)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bgPipe);
        vkCmdBindVertexBuffers(cmd, 0, 1, &bgBuf, &off);
        vkCmdDraw(cmd, bgVerts, 1, 0, 0);
    }
    if (nInst > 0 && splatPipe)
    {
        SensorSplatPC pc{glm::vec4((float)imgW, (float)imgH, 0.0f, 0.0f)};
        const VkDescriptorSet psfDesc = psfSet();
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, splatPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, splatLayout, 0, 1, &psfDesc, 0, nullptr);
        vkCmdPushConstants(cmd, splatLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
        vkCmdBindVertexBuffers(cmd, 0, 1, &instBuf, &off);
        vkCmdDraw(cmd, 6, nInst, 0, 0);
    }
    if (layerAdds) layersDraw(cmd, ctx);
    vkCmdEndRenderPass(cmd);
    // ... -> the view's sampled read in this frame's main pass.
    ctx.imageBarrier(cmd, img, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                     VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ++drawSerial;
}

// ── The eye's picture held over a scene render ────────────────────────────────────────────────────────────────────
// scenePoll asks before a render takes the camera. True: this frame's picture is copied before the UI
// (recordPhotoEyeHoldGrab) and the render begins on the next frame. False: nothing to wait for (not wanted, the
// viewfinder covers the frame anyway, the copy is held already, or the swapchain cannot be read).
bool SatelliteSim::PhotoState::eyeHoldRequest(VulkanContext &ctx)
{
    if (!sceneHoldEye || (viewOn && !viewBoxed()) || !ctx.screenshotSupported || ctx.photoActive || !viewPipe || !viewDescLayout || !sampler)
    {
        if (holdState == 1) holdState = 0;
        return false;
    }
    if (holdState == 2) return false;
    if (holdState == 1)
    {
        holdState = 0; // no frame was drawn since the request: go on without the copy
        return false;
    }
    const VkDevice dev = ctx.device;
    if (holdImg && (holdW != ctx.swapExtent.width || holdH != ctx.swapExtent.height || holdFormat != ctx.swapFormat))
    {
        ctx.drainFrames();
        vkDestroyImageView(dev, holdView, nullptr);
        vkDestroyImage(dev, holdImg, nullptr);
        vmaFreeMem(dev, holdMem, nullptr);
        holdImg = VK_NULL_HANDLE, holdView = VK_NULL_HANDLE, holdMem = VK_NULL_HANDLE;
    }
    if (!holdImg)
    {
        holdW = ctx.swapExtent.width, holdH = ctx.swapExtent.height, holdFormat = ctx.swapFormat;
        ctx.createImage(holdW, holdH, holdFormat, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, holdImg, holdMem);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = holdImg;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = holdFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(dev, &vci, nullptr, &holdView);
        // Into SHADER_READ_ONLY once, so every copy starts from a known layout.
        VkCommandBuffer c = ctx.beginOneTimeCommands();
        ctx.imageBarrier(c, holdImg, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ctx.endOneTimeCommands(c);
        if (!holdPool)
        {
            VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.poolSizeCount = 1;
            pi.pPoolSizes = &ps;
            pi.maxSets = 1;
            vkCreateDescriptorPool(dev, &pi, nullptr, &holdPool);
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = holdPool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &viewDescLayout;
            vkAllocateDescriptorSets(dev, &ai, &holdSet);
        }
        VkDescriptorImageInfo ii{sampler, holdView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, holdSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
    }
    if (!holdImg || !holdSet) return false;
    holdState = 1;
    return true;
}

// Once nothing waits for a render the copy is let go (after sceneHoldTail more frames).
void SatelliteSim::PhotoState::eyeHoldTick(bool pending)
{
    if (pending)
    {
        holdTailLeft = sceneHoldTail;
        return;
    }
    if (holdState == 0) return;
    if (holdState == 2 && holdTailLeft > 0)
    {
        --holdTailLeft;
        return;
    }
    holdState = 0;
}

void SatelliteSim::PhotoState::destroyEyeHold(VkDevice device)
{
    if (holdView) vkDestroyImageView(device, holdView, nullptr);
    if (holdImg) vkDestroyImage(device, holdImg, nullptr);
    if (holdMem) vmaFreeMem(device, holdMem, nullptr);
    if (holdPool) vkDestroyDescriptorPool(device, holdPool, nullptr);
    holdView = VK_NULL_HANDLE, holdImg = VK_NULL_HANDLE, holdMem = VK_NULL_HANDLE, holdPool = VK_NULL_HANDLE, holdSet = VK_NULL_HANDLE;
    holdW = holdH = 0;
    holdState = 0;
}

bool SatelliteSim::photoEyeHoldGrabWanted() const
{
    return photo_ && photo_->holdState == 1 && ctx_ && !ctx_->photoActive;
}

// From recordPreUiCopy, the frame's image in TRANSFER_SRC_OPTIMAL (the main pass is over, the UI is not drawn yet).
void SatelliteSim::recordPhotoEyeHoldGrab(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image)
{
    if (!photo_ || photo_->holdState != 1 || ctx.photoActive) return;
    PhotoState &P = *photo_;
    if (!P.holdImg || P.holdW != ctx.swapExtent.width || P.holdH != ctx.swapExtent.height || P.holdFormat != ctx.swapFormat)
    {
        P.holdState = 0; // the window was resized between the request and this frame
        return;
    }
    ctx.imageBarrier(cmd, P.holdImg, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy rg{};
    rg.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.extent = {P.holdW, P.holdH, 1};
    vkCmdCopyImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, P.holdImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    ctx.imageBarrier(cmd, P.holdImg, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    P.holdState = 2;
}

// The viewfinder: the stretched target, letterboxed over the frame or into the photo window's frame panel
// (PhotoState::viewBox; recordDraw's last draw, under the UI). With the viewfinder off or in its panel, and a copy of
// the eye's picture held over a scene render: that copy, texel for texel (the panel then drawn over it).
void SatelliteSim::recordPhotoView(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (photoVideoEyeRun()) return; // (a video of the eye's view films this frame)
    if (!photo_ || !photo_->viewPipe || ctx.photoActive || photo_->viewPipeRp != ctx.renderPass) return;
    const bool boxed = photo_->viewBoxed();
    if ((!photo_->viewOn || boxed) && photo_->holdState == 2 && photo_->holdSet && photo_->holdW == ctx.swapExtent.width &&
        photo_->holdH == ctx.swapExtent.height)
    {
        PhotoState &P = *photo_;
        const float W = (float)ctx.swapExtent.width, H = (float)ctx.swapExtent.height;
        SensorViewPC pc{};
        pc.rect = glm::vec4(0.0f, 0.0f, W, H);
        pc.black = glm::vec4(0.0f, 0.0f, 0.0f, 3.0f);
        pc.scale = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
        pc.tex = glm::vec4(W, H, -1.0f, -1.0f); // (sensor_view.frag: z < 0 = the texel as it is, no stretch)
        VkViewport vp{0, 0, W, H, 0, 1};
        VkRect2D sc{{0, 0}, ctx.swapExtent};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewLayout, 0, 1, &P.holdSet, 0, nullptr);
        vkCmdPushConstants(cmd, P.viewLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        if (!photo_->viewOn || !boxed) return;
    }
    if (!photo_->viewOn || (!photo_->img && !photo_->liveActive(*this))) return;
    PhotoState &P = *photo_;
    // (here, after this frame's sub-steps were drawn: levels set before recordPhoto lag a stepped exposure by a
    // whole batch, a sky twice as bright as the levels say)
    if (P.liveLevelsWanted && !P.liveActive(*this)) P.liveLevels();
    const float FW = (float)ctx.swapExtent.width, FH = (float)ctx.swapExtent.height;
    // The box the image is letterboxed into, framebuffer pixels: the whole frame, or the window's panel (UI pixels
    // scaled to the framebuffer, clipped to it).
    float bx = 0.0f, by = 0.0f, W = FW, H = FH;
    if (boxed)
    {
        const float sx = FW / P.viewBoxScreen[0], sy = FH / P.viewBoxScreen[1];
        const float x1 = std::clamp(std::floor((P.viewBox[0] + P.viewBox[2]) * sx), 0.0f, FW);
        const float y1 = std::clamp(std::floor((P.viewBox[1] + P.viewBox[3]) * sy), 0.0f, FH);
        bx = std::clamp(std::ceil(P.viewBox[0] * sx), 0.0f, FW);
        by = std::clamp(std::ceil(P.viewBox[1] * sy), 0.0f, FH);
        W = x1 - bx, H = y1 - by;
        if (W < 2.0f || H < 2.0f) return;
    }
    {
        SensorViewPC livePc{};
        VkDescriptorSet liveSet = VK_NULL_HANDLE;
        float liveClipE = 0.0f;
        if (P.liveViewOverride(*this, livePc, liveSet, bx, by, W, H, liveClipE))
        {
            VkViewport vp{0, 0, FW, FH, 0, 1};
            VkRect2D sc{{(int32_t)bx, (int32_t)by}, {(uint32_t)W, (uint32_t)H}};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewLayout, 0, 1, &liveSet, 0, nullptr);
            vkCmdPushConstants(cmd, P.viewLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(livePc), &livePc);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            return;
        }
    }
    if (!P.img) return;
    const float k = std::min(W / (float)P.imgW, H / (float)P.imgH);
    const float w = std::max(1.0f, std::floor(P.imgW * k)), h = std::max(1.0f, std::floor(P.imgH * k));
    const float x0 = bx + std::floor(0.5f * (W - w)), y0 = by + std::floor(0.5f * (H - h));
    SensorViewPC pc{};
    pc.rect = glm::vec4(x0, y0, x0 + w, y0 + h);
    pc.black = glm::vec4(P.black[0], P.black[1], P.black[2], (float)P.bands());
    for (int b = 0; b < 3; ++b) pc.scale[b] = 1.0f / std::max(P.white[b] - P.black[b], 1e-12f);
    pc.scale.a = P.beta;
    pc.tex = glm::vec4((float)P.imgW, (float)P.imgH, (float)P.imgW / w, (float)P.imgH / h);
    pc.clip = glm::vec4(0.0f, 0.0f, P.stretchLinked ? 1.0f : 0.0f, 0.0f); // (the camera's views set the clip)
    VkViewport vp{0, 0, FW, FH, 0, 1};
    VkRect2D sc{{(int32_t)bx, (int32_t)by}, {(uint32_t)W, (uint32_t)H}}; // (the shader is black outside the rect)
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewPipe);
    VkDescriptorSet viewSet = P.viewDescSet;
    satphoto::cameraViewOverride(pc, viewSet, P.autoStretch); // the camera's raw frame / stack / rejected light instead
    {
        // The rendering (as shot / auto / manual) and the levels over what the two above wrote (photo-mode.md "Display").
        satphoto::DisplayInputs di;
        di.bands = P.bands();
        if (di.bands == 3) photo::daylightBalance(P.cur(), di.wb);
        di.idealClipE = satphoto::Camera::clipLevelFor(P.cur(), P.bin, P.exposureS, satphoto::camera().settings.gainScale,
                                                       satphoto::camera().settings.biasAdu);
        di.defaultCamera = P.cur().baseIso > 0;
        di.beta = P.beta, di.linked = P.stretchLinked;
        di.serial = P.serial;
        if (P.cpuPx && P.cpuSerial == P.drawSerial && !P.exposing)
            di.idealRgba = P.cpuPx, di.idealW = P.imgW, di.idealH = P.imgH;
        satphoto::displayResolve(pc, di);
    }
    satphoto::photoVideoViewOverride(pc, viewSet, bx, by, W, H); // while a video is made: its last frame
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, P.viewLayout, 0, 1, &viewSet, 0, nullptr);
    vkCmdPushConstants(cmd, P.viewLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
