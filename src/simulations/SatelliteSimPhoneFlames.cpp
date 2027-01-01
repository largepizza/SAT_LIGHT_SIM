// A phone's flames, re-entry streaks and dust on the half-size picture: a rectangle round each group of them (phone_flame.frag),
// where cloud_march.comp's whole composite went over every texel for as long as one stood in the view (web/MOBILE.md "The picture").
#include "SatelliteSim.h"
#include "../Phone.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace
{
struct FlamePC // phone_flame.frag
{
    glm::vec4 right, up, fwd, sun;
    glm::vec2 size;
};
constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr double kSigmas = 6.5;   // at most: 7e-10 of the middle
constexpr double kUnseen = 5e-5;  // under a third of what skyAgX shows as black, at the frame's exposure
constexpr size_t kMost = 64; // (every texel of a rectangle walks its group's list: a cascade's hundreds take the composite's tiles)
} // namespace

// The part of the view a sphere covers (c from the eye in the camera's axes: x right, y up, z back), in -1..1 (x0, y0, x1, y1), y up:
// between the two planes through the eye that touch it, across and up. False: none of it.
bool SatelliteSim::phoneSphereNdc(const glm::vec3 &c, float r, float tX, float tY, glm::vec4 &ndc)
{
    const float d = -c.z;
    const auto span = [&](float a, float t, float &lo, float &hi) {
        const float q = std::sqrt(a * a + d * d);
        lo = -1.0f, hi = 1.0f;
        if (q <= r)
            return true;
        const float m = std::atan2(a, d), w = std::asin(r / q), e = std::atan(t);
        if (m + w < -e || m - w > e)
            return false;
        lo = m - w > -e ? std::tan(m - w) / t : -1.0f;
        hi = m + w < e ? std::tan(m + w) / t : 1.0f;
        return true;
    };
    return d > -r && span(c.x, tX, ndc.x, ndc.z) && span(c.y, tY, ndc.y, ndc.w);
}

// The same for a Gaussian, as far out as it shows: planes through the eye that touch its ellipsoid. A flame is long and thin, and from beside
// it the sphere its cone is made for covers a view the flame crosses in a strip. at: from the eye, m; M: the inverse of its covariance;
// light: phone_flame.frag's factor before the integral, by the exposure; V: the camera's axes. Narrows ndc; does nothing where the
// ellipsoid reaches the eye's own plane.
static void ellipsoidNdc(const glm::dvec3 &at, const glm::dmat3 &M, double light, const glm::dmat3 &V, double tX, double tY, glm::vec4 &ndc)
{
    glm::dmat3 S = V * glm::inverse(M) * glm::transpose(V);
    const double most = light * std::sqrt(6.2832 * std::max(S[0][0] + S[1][1] + S[2][2], 0.0)); // (along its longest axis)
    const double k = std::min(std::sqrt(2.0 * std::log(std::max(most / kUnseen, 1.65))), kSigmas);
    S *= k * k;
    const glm::dvec3 c = V * at;
    const double A = c.z * c.z - S[2][2];
    if (!(A > 1e-4 * c.z * c.z) || c.z >= 0.0)
        return;
    const auto span = [&](int k, double t, float &lo, float &hi) { // (the plane x = s d touches: a square equation in s)
        const double B = c[k] * c.z - S[2][k], C = c[k] * c[k] - S[k][k], D = B * B - A * C;
        if (!(D >= 0.0))
            return;
        const double w = std::sqrt(D);
        lo = std::max(lo, (float)((-B - w) / A / t) - 1e-4f), hi = std::min(hi, (float)((-B + w) / A / t) + 1e-4f);
    };
    span(0, tX, ndc.x, ndc.z), span(1, tY, ndc.y, ndc.w);
}

// The view's Gaussians in groups whose rectangles do not meet. False: something of them needs the composite (exhaust or smoke, which
// dims what is behind it, a plume's bricks, more than kMost).
bool SatelliteSim::phoneFlamesPlan(const VulkanContext &ctx)
{
    PhoneFlames &p = phoneFlames_;
    p.groups.clear(), p.order.clear(), p.share = 0.0f;
    static const bool on = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_FLAMES"); return !(e && *e == '0'); }();
    const uint32_t *hdr = static_cast<const uint32_t *>(kDustMapped);
    if (!on || !hdr || phoneCullsOff() || (hdr[1] & 0x80000000u) != 0u)
        return false;
    const GpuDustCloud *l = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
    const glm::mat3 V(camera.viewMatrix());
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const VkExtent2D e = computeHalfExtent(ctx);
    const uint32_t n = std::min(hdr[0], (uint32_t)kMaxDustClouds);
    struct Box
    {
        glm::ivec4 at; // x0, y0, x1, y1 (texels)
        std::vector<uint32_t> of;
    };
    std::vector<Box> boxes;
    const double expo = skyExposure();
    size_t all = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        if (l[i].c.w == 0.0f)
            continue; // (the exhaust a flame lights is gone from near by, but still in the list)
        const glm::vec3 c(l[i].cone);
        glm::vec4 b(-1.0f, -1.0f, 1.0f, 1.0f);
        if (l[i].cone.w > 0.01f && glm::dot(c, c) > 0.5f &&
            !phoneSphereNdc(V * c, std::sqrt(std::max(1.0f - l[i].cone.w * l[i].cone.w, 0.0f)) + 1e-4f, tX, tY, b))
            continue;
        if (l[i].col.w > 1.5f || ++all > kMost)
            return false;
        const glm::dvec4 ia(l[i].ia), ib(l[i].ib);
        ellipsoidNdc(glm::dvec3(l[i].c), glm::dmat3(ia.x, ib.x, ib.y, ib.x, ia.y, ib.z, ib.y, ib.z, ia.z),
                     (double)l[i].c.w * ia.w * std::max({l[i].col.x, l[i].col.y, l[i].col.z}) * expo * std::min(n, 64u), glm::dmat3(V), tX, tY, b);
        if (b.x >= b.z || b.y >= b.w)
            continue;
        Box q{{std::max((int)std::floor((b.x * 0.5f + 0.5f) * e.width) - 1, 0), std::max((int)std::floor((0.5f - b.w * 0.5f) * e.height) - 1, 0),
               std::min((int)std::ceil((b.z * 0.5f + 0.5f) * e.width) + 1, (int)e.width), std::min((int)std::ceil((0.5f - b.y * 0.5f) * e.height) + 1, (int)e.height)},
              {i}};
        if (q.at.x >= q.at.z || q.at.y >= q.at.w)
            continue;
        for (size_t k = 0; k < boxes.size();) // (a rectangle that has grown may meet one it did not before)
        {
            Box &o = boxes[k];
            if (q.at.x >= o.at.z || o.at.x >= q.at.z || q.at.y >= o.at.w || o.at.y >= q.at.w)
            {
                ++k;
                continue;
            }
            q.at = {std::min(q.at.x, o.at.x), std::min(q.at.y, o.at.y), std::max(q.at.z, o.at.z), std::max(q.at.w, o.at.w)};
            q.of.insert(q.of.end(), o.of.begin(), o.of.end());
            o = std::move(boxes.back());
            boxes.pop_back();
            k = 0;
        }
        boxes.push_back(std::move(q));
    }
    for (Box &b : boxes)
    {
        std::sort(b.of.begin(), b.of.end()); // (the sums in the composite's order)
        p.groups.push_back({{{b.at.x, b.at.y}, {(uint32_t)(b.at.z - b.at.x), (uint32_t)(b.at.w - b.at.y)}}, (uint32_t)p.order.size(), (uint32_t)b.of.size()});
        p.order.insert(p.order.end(), b.of.begin(), b.of.end());
        p.share += (float)(b.at.z - b.at.x) * (float)(b.at.w - b.at.y) / ((float)e.width * (float)e.height);
    }
    return true;
}

void SatelliteSim::createPhoneFlames(VulkanContext &ctx)
{
    PhoneFlames &p = phoneFlames_;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, fs, nullptr}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fs, nullptr}};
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
    p.mapped = createMirrored(ctx, sizeof(GpuDustCloud) * kMost, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p.buf, p.mem, false, "phoneFlames");

    // Onto the aurora's picture, or onto a cleared one (nothing to read back in).
    for (int k = 0; k < 2; ++k)
    {
        VkAttachmentDescription c{};
        c.format = kFormat;
        c.samples = VK_SAMPLE_COUNT_1_BIT;
        c.loadOp = k ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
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
        dep[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, readers | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = 1, rp.pAttachments = &c, rp.subpassCount = 1, rp.pSubpasses = &sub, rp.dependencyCount = 2, rp.pDependencies = dep;
        if (vkCreateRenderPass(ctx.device, &rp, nullptr, &p.pass[k]) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the flames' render pass");
    }

    const VkPushConstantRange pcr{fs, 0, sizeof(FlamePC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pSetLayouts = &p.setLayout, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.layout);
    VkShaderModule vert = ctx.loadShader("shaders/flare_composite.vert.spv"), frag = ctx.loadShader("shaders/phone_flame.frag.spv");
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
    VkPipelineColorBlendAttachmentState ba{}; // light added, the alpha (its distance) written
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = ba.dstColorBlendFactor = ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &ba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
    ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pColorBlendState = &cb, ci.pDynamicState = &ds;
    ci.layout = p.layout, ci.renderPass = p.pass[0];
    const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p.pipe);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (ok != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the flames' pipeline");
}

// phoneFlamesPlan's groups onto cloudMarchTargetA, over what is there or (clear) over nothing.
void SatelliteSim::recordPhoneFlames(VkCommandBuffer cmd, VulkanContext &ctx, bool clear)
{
    PhoneFlames &p = phoneFlames_;
    const VkExtent2D e = computeHalfExtent(ctx);
    if (!p.fb || p.fbGen != cloudTargetsGen_ || p.depthOf != sceneDepthView)
    {
        ctx.drainFrames();
        vkDestroyFramebuffer(ctx.device, p.fb, nullptr);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = p.pass[0], fi.attachmentCount = 1, fi.pAttachments = &cloudMarchTargetAView;
        fi.width = e.width, fi.height = e.height, fi.layers = 1;
        vkCreateFramebuffer(ctx.device, &fi, nullptr, &p.fb);
        const VkDescriptorBufferInfo bi{p.buf, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo ii{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet w[2] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr}};
        vkUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr);
        p.fbGen = cloudTargetsGen_, p.depthOf = sceneDepthView;
    }
    const GpuDustCloud *l = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16);
    GpuDustCloud *out = static_cast<GpuDustCloud *>(p.mapped);
    for (size_t i = 0; i < p.order.size(); ++i)
        out[i] = l[p.order[i]];
    ctx.mirrorDirty(p.mapped, 0, sizeof(GpuDustCloud) * p.order.size());

    const glm::mat3 toWorld = glm::transpose(glm::mat3(camera.viewMatrix()));
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const float ground = (terrainFrameMapped && (debugDisableMask & 1024u) == 0) ? terrainFrameMapped[1] : obsTerrainH; // (recordLightning)
    FlamePC pc{};
    pc.fwd = glm::vec4(-toWorld[2], std::max(std::max(ground + 2.0f, obsHeightOffset), 0.0f));
    pc.sun = glm::vec4(glm::normalize(glm::vec3(sunDirENU)), static_cast<const GpuCloudParams *>(cloudParamsMapped)->extinctionCoeff);
    pc.size = {(float)e.width, (float)e.height};

    VkClearValue none{};
    none.color.float32[3] = -60000.0f; // (noCloudOnce)
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = p.pass[clear ? 1 : 0], bi.framebuffer = p.fb, bi.renderArea = {{0, 0}, e};
    bi.clearValueCount = clear ? 1u : 0u, bi.pClearValues = &none;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, (float)e.width, (float)e.height, 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &p.set, 0, nullptr);
    for (const PhoneFlames::Group &g : p.groups)
    {
        pc.right = glm::vec4(toWorld[0] * tX, (float)g.first), pc.up = glm::vec4(toWorld[1] * tY, (float)g.count);
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdSetScissor(cmd, 0, 1, &g.rect);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    vkCmdEndRenderPass(cmd);
}

void SatelliteSim::destroyPhoneFlames(VkDevice device)
{
    PhoneFlames &p = phoneFlames_;
    vkDestroyFramebuffer(device, p.fb, nullptr);
    vkDestroyPipeline(device, p.pipe, nullptr);
    vkDestroyPipelineLayout(device, p.layout, nullptr);
    for (VkRenderPass r : p.pass)
        vkDestroyRenderPass(device, r, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, p.setLayout, nullptr);
    if (p.buf)
    {
        vkDestroyBuffer(device, p.buf, nullptr);
        vmaFreeMem(device, p.mem, nullptr);
    }
    p = {};
}
