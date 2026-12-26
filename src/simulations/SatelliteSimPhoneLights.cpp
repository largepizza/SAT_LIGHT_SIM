// A phone's engine lights: ground, haze and smoke lit by burning engines, entry glows and the pads' floods, worked out at
// the scene depth's texels (phone_lights.comp) and laid over the picture in one read a pixel (phone_lights.frag), where
// lightning.frag does it at every pixel of the screen (web/MOBILE.md "Where a frame's time goes").
#include "SatelliteSim.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace
{
struct PhoneLightsPC // phone_lights.comp
{
    glm::vec4 right, up, fwd;
    glm::ivec4 org;
};
struct PhoneLightsDrawPC // phone_lights.frag
{
    glm::vec4 light;
    glm::vec2 tanHalf;
    float rolloff, meshes;
};
constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
} // namespace

bool SatelliteSim::phoneLightsWanted()
{
    static const bool on = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_LIGHTS"); return phone::active() && !(e && *e == '0'); }();
    return on;
}

// The pipelines once, the image and the sets whenever the images they read are made anew (writeLightningDescriptors: frames drained).
void SatelliteSim::createPhoneLights(VulkanContext &ctx)
{
    PhoneLights &p = phoneLights_;
    if (!p.pool)
    {
        const VkDescriptorType img = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sto = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        const VkShaderStageFlags cs = VK_SHADER_STAGE_COMPUTE_BIT, fs = VK_SHADER_STAGE_FRAGMENT_BIT;
        const VkDescriptorSetLayoutBinding work[5] = {{0, img, 1, cs, nullptr}, {1, img, 1, cs, nullptr}, {2, img, 1, cs, nullptr},
                                                      {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, cs, nullptr}, {4, sto, 1, cs, nullptr}};
        const VkDescriptorSetLayoutBinding draw[3] = {{0, img, 1, fs, nullptr}, {1, img, 1, fs, nullptr}, {2, sto, 1, fs, nullptr}};
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dl.bindingCount = 5, dl.pBindings = work;
        vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &p.setLayout[0]);
        dl.bindingCount = 3, dl.pBindings = draw;
        vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &p.setLayout[1]);
        const VkDescriptorPoolSize ps[3] = {{img, 5}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {sto, 2}};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 2, dp.poolSizeCount = 3, dp.pPoolSizes = ps;
        vkCreateDescriptorPool(ctx.device, &dp, nullptr, &p.pool);
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool = p.pool, da.descriptorSetCount = 2, da.pSetLayouts = p.setLayout;
        vkAllocateDescriptorSets(ctx.device, &da, p.set);

        VkPushConstantRange pcr{cs, 0, sizeof(PhoneLightsPC)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1, pl.pSetLayouts = &p.setLayout[0], pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.layout[0]);
        pcr.stageFlags = fs, pcr.size = sizeof(PhoneLightsDrawPC);
        pl.pSetLayouts = &p.setLayout[1];
        vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.layout[1]);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader("shaders/phone_lights.comp.spv"), "main", nullptr};
        ci.layout = p.layout[0];
        const VkResult ok = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p.work);
        vkDestroyShaderModule(ctx.device, ci.stage.module, nullptr);
        if (ok != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the engine lights' compute pipeline");
        createPhoneLightsDraw(ctx);
    }
    const VkExtent2D e = computeHalfExtent(ctx);
    if (!p.img || p.size.width != e.width || p.size.height != e.height)
    {
        vkDestroyImageView(ctx.device, p.view, nullptr);
        if (p.img)
        {
            vkDestroyImage(ctx.device, p.img, nullptr);
            vmaFreeMem(ctx.device, p.mem, nullptr);
        }
        ctx.createImage(e.width, e.height, kFormat, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, p.img, p.mem);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = p.img, vci.viewType = VK_IMAGE_VIEW_TYPE_2D, vci.format = kFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx.device, &vci, nullptr, &p.view);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        ctx.imageBarrier(cmd, p.img, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
        p.size = e;
    }
    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, gen = VK_IMAGE_LAYOUT_GENERAL;
    const VkDescriptorImageInfo depth{sceneDepthSampler, sceneDepthView, read}, a{cloudMarchSampler, cloudMarchTargetAView, read},
        b{cloudMarchSampler, cloudMarchTargetBView, read}, out{VK_NULL_HANDLE, p.view, gen}, in{cloudMarchSampler, p.view, gen};
    const VkDescriptorBufferInfo lights{kDustBuf, 0, VK_WHOLE_SIZE};
    const VkDescriptorType img = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkStructureType ty = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    const VkWriteDescriptorSet w[7] = {{ty, nullptr, p.set[0], 0, 0, 1, img, &depth, nullptr, nullptr}, {ty, nullptr, p.set[0], 1, 0, 1, img, &a, nullptr, nullptr},
                                       {ty, nullptr, p.set[0], 2, 0, 1, img, &b, nullptr, nullptr},
                                       {ty, nullptr, p.set[0], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &lights, nullptr},
                                       {ty, nullptr, p.set[0], 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out, nullptr, nullptr},
                                       {ty, nullptr, p.set[1], 0, 0, 1, img, &in, nullptr, nullptr}, {ty, nullptr, p.set[1], 1, 0, 1, img, &depth, nullptr, nullptr}};
    frameSafeUpdateDescriptorSets(ctx.device, 7, w, 0, nullptr);
}

void SatelliteSim::createPhoneLightsDraw(VulkanContext &ctx)
{
    VkShaderModule vert = ctx.loadShader("shaders/flare_composite.vert.spv"), frag = ctx.loadShader("shaders/phone_lights.frag.spv");
    const VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport vp{0, 0, (float)ctx.swapExtent.width, (float)ctx.swapExtent.height, 0, 1};
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = 1, vps.pViewports = &vp;
    const VkDynamicState dyn = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 1, ds.pDynamicStates = &dyn;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo de{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba{}; // the screen blend of createLightningPipeline
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &ba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
    ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pDepthStencilState = &de, ci.pColorBlendState = &cb, ci.pDynamicState = &ds;
    ci.layout = phoneLights_.layout[1], ci.renderPass = ctx.renderPass;
    vkDestroyPipeline(ctx.device, phoneLights_.draw, nullptr);
    const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &phoneLights_.draw);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (ok != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the engine lights' pipeline");
}

void SatelliteSim::writePhoneLightsMeshes(VulkanContext &ctx, const VkDescriptorImageInfo &dist)
{
    if (!phoneLights_.pool)
        return;
    const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, phoneLights_.set[1], 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dist, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
}

// After the composite (its transmittance dims the ground), before the render pass.
void SatelliteSim::recordPhoneLights(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneLights &p = phoneLights_;
    p.ready = false;
    p.share = 0.0f;
    VkRect2D r{{0, 0}, ctx.swapExtent};
    if (!phone::active() || engineLightCount == 0 || !kDustMapped || !(phoneCullsOff() || phoneLightRect(ctx, r)))
        return;
    p.share = (float)((double)r.extent.width * r.extent.height / ((double)ctx.swapExtent.width * ctx.swapExtent.height));
    if (!phoneLightsWanted() || !p.work || !(skyNc_ || potatoSkyOn()) || engineVolDebug.x != 0.0f)
        return;
    const float sx = (float)p.size.width / (float)ctx.swapExtent.width, sy = (float)p.size.height / (float)ctx.swapExtent.height;
    const int x0 = std::max((int)std::floor(r.offset.x * sx) - 1, 0), y0 = std::max((int)std::floor(r.offset.y * sy) - 1, 0);
    const int x1 = std::min((int)std::ceil((r.offset.x + r.extent.width) * sx) + 1, (int)p.size.width);
    const int y1 = std::min((int)std::ceil((r.offset.y + r.extent.height) * sy) + 1, (int)p.size.height);
    const glm::mat3 toWorld = glm::transpose(glm::mat3(camera.viewMatrix()));
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const float ground = (terrainFrameMapped && (debugDisableMask & 1024u) == 0) ? terrainFrameMapped[1] : obsTerrainH; // (recordLightning)
    PhoneLightsPC pc{};
    pc.right = glm::vec4(toWorld[0] * tX, skyExposure());
    pc.up = glm::vec4(toWorld[1] * tY, std::max(std::max(ground + 2.0f, obsHeightOffset), 0.0f));
    pc.fwd = glm::vec4(-toWorld[2], 0.0f);
    pc.org = glm::ivec4(x0, y0, (int)engineLightCount, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.work);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout[0], 0, 1, &p.set[0], 0, nullptr);
    vkCmdPushConstants(cmd, p.layout[0], VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (uint32_t)(x1 - x0 + 7) / 8, (uint32_t)(y1 - y0 + 7) / 8, 1);
    ctx.imageBarrier(cmd, p.img, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    p.rect = r;
    const GpuDustCloud *l = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16) + kMaxDustClouds;
    float most = -1.0f;
    for (uint32_t i = 0; i < engineLightCount; ++i)
    {
        const glm::vec3 c(l[i].c);
        const float e = l[i].c.w / std::max(glm::dot(c, c), 1.0f);
        if (e > most)
            most = e, p.strongest = glm::vec4(glm::transpose(toWorld) * c, 0.34641f * l[i].ia.w);
    }
    p.tanHalf = {tX, tY};
    p.ready = true;
}

// In recordLightning's place in the render pass. False: nothing worked out this frame (the old shader's turn).
bool SatelliteSim::drawPhoneLights(VkCommandBuffer cmd)
{
    const PhoneLights &p = phoneLights_;
    if (!p.ready)
        return false;
    const PhoneLightsDrawPC pc{p.strongest, p.tanHalf, cv2HighlightRolloff, meshRendererInit && meshesDrawnThisFrame ? 1.0f : 0.0f};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.draw);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout[1], 0, 1, &p.set[1], 0, nullptr);
    vkCmdSetScissor(cmd, 0, 1, &p.rect);
    vkCmdPushConstants(cmd, p.layout[1], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    return true;
}

void SatelliteSim::destroyPhoneLights(VkDevice device)
{
    PhoneLights &p = phoneLights_;
    vkDestroyPipeline(device, p.work, nullptr);
    vkDestroyPipeline(device, p.draw, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    for (int i = 0; i < 2; ++i)
    {
        vkDestroyPipelineLayout(device, p.layout[i], nullptr);
        vkDestroyDescriptorSetLayout(device, p.setLayout[i], nullptr);
    }
    vkDestroyImageView(device, p.view, nullptr);
    if (p.img)
    {
        vkDestroyImage(device, p.img, nullptr);
        vmaFreeMem(device, p.mem, nullptr);
    }
    p = {};
}
