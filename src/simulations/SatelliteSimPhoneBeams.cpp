// The Reflect Orbital beams' lines on a phone: quads onto the half-size composite (beam_lines.vert), made the first time a
// beam stands in the view. cloud_march.comp draws the same lines in its loop everywhere else (web/MOBILE.md "The picture").
#include "SatelliteSim.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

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
constexpr double kEarthR = 6371000.0;
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
} // namespace

bool SatelliteSim::phoneBeamsShown() const
{
    return phoneBeamSeen_ && showBeamDebugRays && (cv2BeamShafts <= 0.0f || cv2BeamLines > 0.0f) && (debugDisableMask & 8192u) == 0u;
}

// Every site's beams as one pool of light: the beams that land on it together (their forms averaged by their light: the bright
// common middle is exact, the long far ends of the low ones run together), a beam still on its way there by itself. The brightest
// for the eye first, twelve of them.
void SatelliteSim::fillPhonePools(GpuGroundBeams &gb, const int *target) const
{
    struct Pool { int target; glm::dvec3 c; glm::mat3 m; glm::vec3 dir, light; float e, r2, glint; glm::vec3 gdir; };
    std::vector<Pool> pools;
    gb.phonePoolCount = 0;
    if ((debugDisableMask & 128u) != 0u || beamGain <= 0.0f)
        return;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir)), ex = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), ey = glm::cross(up, ex);
    const float skyGlow = beamSkyGlowGain / 0.05f, toSuns = 1.0f / (1361.0f * beamGain * 3.14159265f);
    const uint32_t n = std::min(gb.count, (uint32_t)kMaxGroundBeams);
    for (uint32_t i = 0; i < n; ++i)
    {
        const GpuGroundBeam &b = gb.entries[i];
        if (!(b.weight > 0.0f) || !(b.invFootprintSq > 0.0f))
            continue;
        const int ti = target[i];
        const double R = ti >= 0 && ti < reflectorTargetCount ? std::max((double)reflectorTargetsRadiusM[ti] - 75.0, kEarthR) : kEarthR;
        const double x = b.groundHitX, y = b.groundHitY;
        glm::dvec3 at(x, y, std::sqrt(std::max(R * R - x * x - y * y, 0.0)) - kEarthR);
        const glm::vec2 e(glm::clamp((float)(int16_t)(b.dirOct & 0xFFFFu) / 32767.0f, -1.0f, 1.0f), glm::clamp((float)(int16_t)(b.dirOct >> 16) / 32767.0f, -1.0f, 1.0f));
        glm::vec3 s(e, 1.0f - std::fabs(e.x) - std::fabs(e.y));
        if (s.z < 0.0f)
            s = glm::vec3((1.0f - std::fabs(e.y)) * (e.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::fabs(e.x)) * (e.y >= 0.0f ? 1.0f : -1.0f), s.z);
        s = glm::normalize(s);
        int key = -1;
        if (ti >= 0 && ti < reflectorTargetCount)
        {
            const glm::dvec3 w = glm::dvec3(reflectorTargetsECEF[ti]) * R;
            const glm::dvec3 site = glm::dvec3(glm::dot(w, ex), glm::dot(w, ey), glm::dot(w, up)) - glm::dvec3(0.0, 0.0, kEarthR), off = at - site;
            const double along = glm::dot(off, glm::dvec3(s));
            if (glm::dot(off, off) - along * along < 0.36 / b.invFootprintSq)
                key = ti, at = site;
        }
        const float sinEl = std::max(s.z, 0.15f), ex1 = std::max(1.0f / sinEl - 1.0f, 0.0f) * atmosRayleighGain;
        glm::vec3 tint = glm::exp(glm::vec3(-0.04637f, -0.10792f, -0.26460f) * ex1);     // (bvAirTint)
        tint *= glm::vec3(1.0f, 0.97f, 0.92f) / std::max(glm::dot(tint, glm::vec3(0.2126f, 0.7152f, 0.0722f)), 1e-4f);
        const float E = b.weight * toSuns * b.invFootprintSq * b.dispK * std::max(cv2BeamLight, 0.0f);
        const float reach = b.cutoffSq, glint = 4e-8f * 2.0f * b.weight * skyGlow;
        const glm::mat3 m = (glm::mat3(1.0f) - glm::outerProduct(s, s)) * b.invFootprintSq;
        Pool *p = nullptr;
        for (Pool &o : pools)
            if (key >= 0 && o.target == key)
                p = &o;
        if (!p)
            pools.push_back({key, at, glm::mat3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f), 0.0f, 0.0f, 0.0f, s}), p = &pools.back();
        p->m += m * E, p->dir += s * E, p->light += tint * E, p->e += E, p->r2 = std::max(p->r2, reach);
        if (glint > p->glint)
            p->glint = glint, p->gdir = s;
    }
    const double eyeH = followActive ? followRadiusM - kEarthR : (double)obsEyeRadiusM() - kEarthR;
    auto score = [&](const Pool &p) { const glm::dvec3 d = p.c - glm::dvec3(0.0, 0.0, eyeH); return (double)p.e / (glm::dot(d, d) + 1e8); };
    std::sort(pools.begin(), pools.end(), [&](const Pool &a, const Pool &b) { return score(a) > score(b); });
    for (const Pool &p : pools)
    {
        if (gb.phonePoolCount >= (uint32_t)kMaxPhonePools)
            break;
        const glm::mat3 m = p.m * (1.0f / p.e);
        const glm::vec3 d = glm::normalize(p.dir);
        gb.phonePools[gb.phonePoolCount++] = {glm::vec4(glm::vec3(p.c), p.r2), glm::vec4(m[0][0], m[1][1], m[2][2], 0.0f),
                                              glm::vec4(m[0][1], m[0][2], m[1][2], 0.0f), glm::vec4(d, 1.0f / std::max(d.z, 0.15f)),
                                              glm::vec4(p.light, p.glint), glm::vec4(p.gdir, 0.0f)};
    }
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
