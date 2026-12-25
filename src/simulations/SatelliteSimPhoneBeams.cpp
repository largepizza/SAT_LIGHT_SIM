// The Reflect Orbital beams' lines on a phone: quads onto the half-size composite (beam_lines.vert), made the first time a
// beam stands in the view. cloud_march.comp draws the same lines in its loop everywhere else (web/MOBILE.md "The picture").
#include "SatelliteSim.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
struct BeamLinesPC // beam_lines.glsl
{
    glm::mat4 view;
    float tanHalf, aspect, width, height;
    float obsEffH, extinction, rangeM, shafts;
    float lineGain, pad[7];
};
static_assert(sizeof(BeamLinesPC) == 128, "BeamLinesPC must be 128 bytes");
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
} // namespace

bool SatelliteSim::phoneBeamsShown() const
{
    return phoneBeamSeen_ && showBeamDebugRays && (cv2BeamShafts <= 0.0f || cv2BeamLines > 0.0f) && (debugDisableMask & 8192u) == 0u;
}

void SatelliteSim::createPhoneBeams(VulkanContext &ctx)
{
    PhoneBeams &p = phoneBeams_;
    VkDescriptorSetLayoutBinding lb[2]{};
    lb[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    lb[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 2, dl.pBindings = lb;
    vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &p.setLayout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1, dp.poolSizeCount = 2, dp.pPoolSizes = ps;
    vkCreateDescriptorPool(ctx.device, &dp, nullptr, &p.pool);
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = p.pool, da.descriptorSetCount = 1, da.pSetLayouts = &p.setLayout;
    vkAllocateDescriptorSets(ctx.device, &da, &p.set);

    VkAttachmentDescription c{};
    c.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    c.samples = VK_SAMPLE_COUNT_1_BIT;
    c.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    c.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    c.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    c.initialLayout = c.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1, sub.pColorAttachments = &ref;
    const VkPipelineStageFlags readers = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkSubpassDependency dep[2]{};
    dep[0] = {VK_SUBPASS_EXTERNAL, 0, readers | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
    dep[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, readers,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1, rp.pAttachments = &c, rp.subpassCount = 1, rp.pSubpasses = &sub, rp.dependencyCount = 2, rp.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rp, nullptr, &p.pass) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the beam lines' render pass");

    const VkPushConstantRange pcr{kStages, 0, sizeof(BeamLinesPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pSetLayouts = &p.setLayout, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.layout);

    VkShaderModule vert = ctx.loadShader("shaders/beam_lines.vert.spv"), frag = ctx.loadShader("shaders/beam_lines.frag.spv");
    const VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = 1;
    const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba{}; // light added, the alpha (the cloud's distance) kept
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &ba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
    ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pColorBlendState = &cb, ci.pDynamicState = &ds;
    ci.layout = p.layout, ci.renderPass = p.pass;
    const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p.pipe);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (ok != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the beam lines' pipeline");
}

void SatelliteSim::recordPhoneBeams(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneBeams &p = phoneBeams_;
    if (!cloudParamsMapped || !cv2ParamsMapped)
        return;
    if (!p.pipe)
        createPhoneBeams(ctx);
    const VkExtent2D e = computeCloudExtent(ctx);
    if (!p.fb || p.fbGen != cloudTargetsGen_ || p.depthOf != sceneDepthView)
    {
        ctx.drainFrames();
        vkDestroyFramebuffer(ctx.device, p.fb, nullptr);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = p.pass, fi.attachmentCount = 1, fi.pAttachments = &cloudMarchTargetAView;
        fi.width = e.width, fi.height = e.height, fi.layers = 1;
        vkCreateFramebuffer(ctx.device, &fi, nullptr, &p.fb);
        const VkDescriptorBufferInfo bi{reflectBeamsBuf, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo ii{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet w[2] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr}};
        vkUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
        p.fbGen = cloudTargetsGen_, p.depthOf = sceneDepthView;
    }
    const GpuCloudParams &cp = *static_cast<const GpuCloudParams *>((const void *)cloudParamsMapped);
    const GpuCloudV2Params &v2 = *static_cast<const GpuCloudV2Params *>((const void *)cv2ParamsMapped);
    BeamLinesPC pc{};
    pc.view = camera.viewMatrix();
    pc.tanHalf = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    pc.aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    pc.width = (float)e.width, pc.height = (float)e.height;
    pc.obsEffH = std::max(obsTerrainH, obsHeightOffset);
    pc.extinction = cp.extinctionCoeff, pc.rangeM = cp.beamMaxRangeM;
    pc.shafts = v2.beam.x, pc.lineGain = v2.atmo.w;

    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = p.pass, bi.framebuffer = p.fb, bi.renderArea = {{0, 0}, e};
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, (float)e.width, (float)e.height, 0.0f, 1.0f};
    const VkRect2D sc{{0, 0}, e};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &p.set, 0, nullptr);
    vkCmdPushConstants(cmd, p.layout, kStages, 0, sizeof pc, &pc);
    vkCmdDraw(cmd, 6, (uint32_t)kMaxActiveBeams, 0, 0);
    vkCmdEndRenderPass(cmd);
}

void SatelliteSim::destroyPhoneBeams(VkDevice device)
{
    PhoneBeams &p = phoneBeams_;
    vkDestroyFramebuffer(device, p.fb, nullptr);
    vkDestroyPipeline(device, p.pipe, nullptr);
    vkDestroyPipelineLayout(device, p.layout, nullptr);
    vkDestroyRenderPass(device, p.pass, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, p.setLayout, nullptr);
    p = {};
}
