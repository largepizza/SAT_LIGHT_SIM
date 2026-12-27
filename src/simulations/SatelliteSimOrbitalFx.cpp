// Near-field orbital micro-effects (2026-12-15, wave 20261215 c09: issue_20261215_194025 & issue_20261215_200902).
//
// Full-resolution, hardware-depth-tested graphics pass drawn inside the main render pass right after
// meshRenderer.recordComposite() (post-sky-TAA, exact D32F logarithmic mesh depth):
//   - Mode 0: Sharp analytical Starship orbital vent cone anchored cleanly to the aft skirt, depth-clipped
//             against Starship's 4x MSAA hull, crossfading smoothly into cloud_march.comp's volumetric fan.
//   - Mode 1: Procedural instanced ballistic tumbling & glittering collision micro-debris shards expanding
//             monotonically from parent scale at t=0, crossfading smoothly into kesslerFillDust's volumetric cloud.
#include "../FrameProfile.h"
#include "SatelliteSim.h"
#include "../VulkanContext.h"
#include "../Log.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

void SatelliteSim::createOrbitalFx(VulkanContext &ctx)
{
    // The vents, collisions and plumes, eye-relative, rewritten every frame. Mirrored (2026-12-16, issue_20261216_204809):
    // one host-visible buffer written in place was read by the frame still on the GPU (two in flight), which drew its
    // own camera with the NEXT frame's positions: the plume slid off the rocket whenever the eye moved round it.
    orbitalFxMapped = createMirrored(ctx, sizeof(GpuOrbitalFxBuf), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, orbitalFxBuf,
                                     orbitalFxMem, true, "orbitalFx");

    const VkShaderStageFlags st = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding b[7] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},         // CloudParams
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},         // CloudV2Params
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st, nullptr},         // OrbitalFxSSBO (vents + colls)
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr}, // plumeMieTex
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr}, // sceneDepthTex (manual depth fallback)
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr}, // brickLTex (a = the plume bricks' optical depth)
        {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr}, // brickTTex (r = its mean distance)
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 7;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &orbitalFxDescLayout) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: orbitalFx descriptor layout");

    VkDescriptorPoolSize ps[3] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4},
    };
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = ps;
    if (vkCreateDescriptorPool(ctx.device, &pi, nullptr, &orbitalFxDescPool) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: orbitalFx descriptor pool");

    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool = orbitalFxDescPool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &orbitalFxDescLayout;
    if (vkAllocateDescriptorSets(ctx.device, &dsai, &orbitalFxDescSet) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: orbitalFx descriptor set");

    VkPushConstantRange pcr{st, 0, sizeof(OrbitalFxPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &orbitalFxDescLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(ctx.device, &pl, nullptr, &orbitalFxPipeLayout) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: orbitalFx pipeline layout");

    createOrbitalFxPipeline(ctx);
    writeOrbitalFxDescriptors(ctx);
}

void SatelliteSim::createOrbitalFxPipeline(VulkanContext &ctx)
{
    if (orbitalFxPipeline)
    {
        vkDestroyPipeline(ctx.device, orbitalFxPipeline, nullptr);
        orbitalFxPipeline = VK_NULL_HANDLE;
    }
    VkShaderModule vert = ctx.loadShader("shaders/orbital_fx.vert.spv");
    VkShaderModule frag = ctx.loadShader("shaders/orbital_fx.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkViewport vp{0, 0, (float)ctx.swapExtent.width, (float)ctx.swapExtent.height, 0, 1};
    VkRect2D sc{{0, 0}, ctx.swapExtent};
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;

    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // Hardware depth-tested against exact D32F logarithmic scene + 4x MSAA resolved mesh depth (no write).
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_FALSE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;

    // Premultiplied over (ONE / ONE_MINUS_SRC_ALPHA)
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                         VK_COLOR_COMPONENT_A_BIT;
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
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.layout = orbitalFxPipeLayout;
    ci.renderPass = ctx.renderPass;
    ci.subpass = 0;
    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &orbitalFxPipeline) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: orbitalFx pipeline");
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
}

void SatelliteSim::writeOrbitalFxDescriptors(VulkanContext &ctx)
{
    if (!orbitalFxDescSet || !cloudParamsBuf || !cv2ParamsBuf || !orbitalFxBuf || !sceneDepthView)
        return;
    VkImageView mieV = plumeMieView ? plumeMieView : (cv2MieView ? cv2MieView : noiseTexView);
    if (!mieV || !cv2ClampSampler)
        return;

    VkDescriptorBufferInfo cp{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
    VkDescriptorBufferInfo v2{cv2ParamsBuf, 0, sizeof(GpuCloudV2Params)};
    VkDescriptorBufferInfo sb{orbitalFxBuf, 0, sizeof(GpuOrbitalFxBuf)};
    VkDescriptorImageInfo mie{cv2ClampSampler, mieV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo dp{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};

    // No brick targets: the scene depth stands in (pc.aux.z = 0 then, the shader never reads them)
    VkDescriptorImageInfo bl = brickLView ? VkDescriptorImageInfo{cloudMarchSampler, brickLView, VK_IMAGE_LAYOUT_GENERAL} : dp;
    VkDescriptorImageInfo bt = brickTView ? VkDescriptorImageInfo{cloudMarchSampler, brickTView, VK_IMAGE_LAYOUT_GENERAL} : dp;

    VkWriteDescriptorSet w[7] = {};
    for (int i = 0; i < 7; ++i)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = orbitalFxDescSet;
        w[i].dstBinding = (uint32_t)i;
        w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &cp;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[1].pBufferInfo = &v2;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w[2].pBufferInfo = &sb;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[3].pImageInfo = &mie;
    w[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[4].pImageInfo = &dp;
    w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[5].pImageInfo = &bl;
    w[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[6].pImageInfo = &bt;
    frameSafeUpdateDescriptorSets(ctx.device, 7, w, 0, nullptr);
}

void SatelliteSim::destroyOrbitalFx(VkDevice device)
{
    if (orbitalFxPipeline) vkDestroyPipeline(device, orbitalFxPipeline, nullptr);
    if (orbitalFxPipeLayout) vkDestroyPipelineLayout(device, orbitalFxPipeLayout, nullptr);
    if (orbitalFxDescPool) vkDestroyDescriptorPool(device, orbitalFxDescPool, nullptr);
    if (orbitalFxDescLayout) vkDestroyDescriptorSetLayout(device, orbitalFxDescLayout, nullptr);
    if (orbitalFxBuf) vkDestroyBuffer(device, orbitalFxBuf, nullptr);
    if (orbitalFxMem) vmaFreeMem(device, orbitalFxMem, nullptr);
    orbitalFxPipeline = VK_NULL_HANDLE;
    orbitalFxPipeLayout = VK_NULL_HANDLE;
    orbitalFxDescPool = VK_NULL_HANDLE;
    orbitalFxDescSet = VK_NULL_HANDLE;
    orbitalFxDescLayout = VK_NULL_HANDLE;
    orbitalFxBuf = VK_NULL_HANDLE;
    orbitalFxMem = VK_NULL_HANDLE;
    orbitalFxMapped = nullptr;
}

GpuOrbitalFxBuf *SatelliteSim::orbitalFxFill()
{
    const uint32_t nVents  = std::min((uint32_t)orbitalVents_.size(), kMaxOrbitalVents);
    const uint32_t nColls  = std::min((uint32_t)orbitalColls_.size(), kMaxOrbitalColls);
    const uint32_t nPlumes = std::min((uint32_t)orbitalPlumes_.size(), kMaxOrbitalPlumes);
    auto *buf = static_cast<GpuOrbitalFxBuf *>(orbitalFxMapped);
    if (nVents > 0)
        std::memcpy(buf->vents, orbitalVents_.data(), nVents * sizeof(GpuOrbitalVent));
    if (nColls > 0)
        std::memcpy(buf->colls, orbitalColls_.data(), nColls * sizeof(GpuOrbitalColl));
    if (nPlumes > 0)
        std::memcpy(buf->plumes, orbitalPlumes_.data(), nPlumes * sizeof(GpuOrbitalPlume));
    return buf;
}

OrbitalFxPC SatelliteSim::orbitalFxPush(const VulkanContext &ctx) const
{
    const bool manualDepth = renderScaleNow < 0.999f && (debugDisableMask & 1024u) == 0u && !skyTaaUsedThisFrame;
    const float animTimeSec = (float)std::fmod(std::max(simSecInDay, 0.0), 3600.0);
    const float dayness = glm::clamp((sunDirENU.w + 0.1f) / 0.3f, 0.0f, 1.0f);

    OrbitalFxPC pc{};
    pc.skyView = camera.viewMatrix();
    pc.fovYRad = glm::radians(camera.fovYDeg);
    pc.aspect = (float)ctx.swapExtent.width / std::max((float)ctx.swapExtent.height, 1.0f);
    pc.screenW = (float)ctx.swapExtent.width;
    pc.screenH = (float)ctx.swapExtent.height;
    pc.sunDirExp = glm::vec4(glm::vec3(sunDirENU), skyExposure());
    pc.aux = glm::vec4(plumeMieActive() ? 1.0f : 0.0f, dayness, !bricks_.empty() && brickMarchPipe && brickLView ? 1.0f : 0.0f, 0.0f);
    pc.params = glm::vec4(0.0f, 0.0f, manualDepth ? 1.0f : 0.0f, animTimeSec);
    return pc;
}

void SatelliteSim::recordOrbitalFx(VkCommandBuffer cmd, VulkanContext &ctx)
{
    const bool viaSmall = phone::active() && (phonePlumeCap & 1); // (a phone's flames: through a small picture, SatelliteSimPhoneFx.cpp)
    if (viaSmall)
        drawPhoneFx(cmd, ctx);
    const uint32_t nVents  = viaSmall ? 0u : std::min((uint32_t)orbitalVents_.size(), kMaxOrbitalVents);
    const uint32_t nColls  = std::min((uint32_t)orbitalColls_.size(), kMaxOrbitalColls);
    const uint32_t nPlumes = viaSmall ? 0u : std::min((uint32_t)orbitalPlumes_.size(), kMaxOrbitalPlumes);
    if (!orbitalFxPipeline || !orbitalFxDescSet || !orbitalFxMapped || (nVents == 0 && nColls == 0 && nPlumes == 0))
        return;
    orbitalFxFill();
    OrbitalFxPC pc = orbitalFxPush(ctx);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, orbitalFxPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, orbitalFxPipeLayout, 0, 1, &orbitalFxDescSet, 0, nullptr);

    if (nVents > 0)
    {
        pc.params.x = 0.0f, pc.params.y = (float)nVents;
        vkCmdPushConstants(cmd, orbitalFxPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 4, nVents, 0, 0);
    }
    if (nColls > 0)
    {
        pc.params.x = 1.0f, pc.params.y = (float)nColls;
        vkCmdPushConstants(cmd, orbitalFxPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 4, nColls * kOrbitalShardsPerColl, 0, 0);
    }
    if (nPlumes > 0)
    {
        // Mode 2: Analytical pressure-responsive rocket plume cones + Mach shock diamonds / barrel shock / vacuum fan
        pc.params.x = 2.0f, pc.params.y = (float)nPlumes;
        vkCmdPushConstants(cmd, orbitalFxPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 4, nPlumes, 0, 0);

        // Mode 3: Shear-layer / skirt transition particles + pad flame-diverter flame + sparks
        pc.params.x = 3.0f, pc.params.y = (float)nPlumes;
        vkCmdPushConstants(cmd, orbitalFxPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 4, nPlumes * kPlumeParticlesPerStage, 0, 0);
    }
}
