// A phone's exhaust, at a cost that knows no screen (web/MOBILE.md "Launch plumes", "The ceiling"). The engines' flames and wisps
// (orbital_fx, on a desktop drawn into the screen itself) go into a small picture first, as many texels as kFlameWork leaves them; the launches' trails
// (phone_plume_lay.frag) into another. Each picture is a submit of its own, then laid over the screen with two or three reads a pixel (phone_flames_over.frag, phone_over.frag).
#include "SatelliteSim.h"
#include "../VulkanContext.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp: made? starts it when nobody has
#endif

namespace
{
// What the flames may cost, in pixels of a jet's cone (32 steps along the ray). Beyond it their picture gets coarser.
constexpr double kFlameWork = 75000.0;
constexpr double kSprite = 0.04;         // a wisp's pixel beside one of the cone's
constexpr uint32_t kLong = 768, kShort = 512; // the flames' picture
struct OverPC // phone_over.frag (map), phone_flames_over.frag
{
    glm::vec4 map;
    glm::vec2 last{1.0f};
    float ref = 1.0f, meshes = 0.0f;
};
} // namespace

// The flames in the view: the part of the screen they can be on, and how fine their picture may be.
bool SatelliteSim::phoneFxPlan(const VulkanContext &ctx)
{
    PhoneFx &f = phoneFx_;
    const float W = (float)ctx.swapExtent.width, H = (float)ctx.swapExtent.height;
    const glm::mat3 V(camera.viewMatrix());
    const float tY = std::tan(0.5f * glm::radians(camera.fovYDeg)), tX = tY * W / std::max(H, 1.0f);
    glm::vec2 lo(1e9f), hi(-1e9f); // of all, px
    double work = 0.0;
    float nearest = 1e9f;
    // The box round a cone from c0 to c1, b0 and b1 wide, on the screen (as orbital_fx.vert's projectConeQuad).
    const auto box = [&](const glm::vec3 &c0, const glm::vec3 &c1, const glm::vec3 &ax, float b0, float b1, glm::vec2 &mn, glm::vec2 &mx) {
        const glm::vec3 u = glm::normalize(glm::cross(ax, std::abs(ax.z) < 0.9f ? glm::vec3(0, 0, 1) : glm::vec3(1, 0, 0))), v = glm::cross(ax, u);
        mn = glm::vec2(1e9f), mx = glm::vec2(-1e9f);
        int behind = 0;
        for (int k = 0; k < 8; ++k)
        {
            const glm::vec3 p = V * ((k & 4 ? c1 : c0) + ((k & 1 ? 1.0f : -1.0f) * u + (k & 2 ? 1.0f : -1.0f) * v) * (k & 4 ? b1 : b0));
            if (-p.z <= 0.05f)
            {
                ++behind;
                continue;
            }
            const glm::vec2 n((p.x / (-p.z * tX) * 0.5f + 0.5f) * W, (-p.y / (-p.z * tY) * 0.5f + 0.5f) * H);
            mn = glm::min(mn, n), mx = glm::max(mx, n);
        }
        if (behind == 8)
            return false;
        if (behind)
            mn = glm::vec2(0.0f), mx = glm::vec2(W, H);
        mn = glm::clamp(mn - 4.0f, glm::vec2(0.0f), glm::vec2(W, H)), mx = glm::clamp(mx + 4.0f, glm::vec2(0.0f), glm::vec2(W, H));
        return mx.x > mn.x && mx.y > mn.y;
    };
    // n of them about c, each so long and so wide (m), at most so many px
    const auto sprites = [&](const glm::vec3 &c, float around, double n, float len, float wid, float most) {
        const float d = std::max(glm::length(c) - around, 4.0f), px = 0.5f * H / (d * tY);
        const glm::vec3 q = V * c;
        const float z = std::max(-q.z, 0.0f) + around;
        if (std::abs(q.x) > z * tX + around || std::abs(q.y) > z * tY + around)
            return;
        work += kSprite * n * std::clamp(len * px, 3.0f, most) * std::clamp(wid * px, 3.0f, most);
    };
    glm::vec2 mn, mx;
    for (const GpuOrbitalVent &v : orbitalVents_)
    {
        const glm::vec3 p(v.posR0), ax = glm::normalize(glm::vec3(v.dirLen));
        const float len = v.dirLen.w;
        if (len > 0.1f && v.colLit.a > 1e-4f && box(p - ax * 0.5f, p + ax * len, ax, std::max(2.6f * v.posR0.w, 2.5f), std::max(2.6f * (v.posR0.w + v.opt.x * len), 12.0f), mn, mx))
            work += (double)(mx.x - mn.x) * (mx.y - mn.y), lo = glm::min(lo, mn), hi = glm::max(hi, mx), nearest = std::min(nearest, glm::length(p));
    }
    for (const GpuOrbitalPlume &q : orbitalPlumes_)
    {
        const glm::vec3 p(q.posR0), ax = glm::normalize(glm::vec3(q.dirLen));
        const float r0 = q.posR0.w, len = q.dirLen.w, tan = q.atm.z;
        if (!(len > 0.5f) || !(q.coreCol.a > 1e-4f))
            continue;
        nearest = std::min(nearest, glm::length(p));
        if (box(p - ax * 1.2f, p + ax * len, ax, std::max(2.4f * r0, 5.0f), std::max(2.6f * (r0 + tan * len * 1.28f), 14.0f), mn, mx))
            work += (double)(mx.x - mn.x) * (mx.y - mn.y), lo = glm::min(lo, mn), hi = glm::max(hi, mx);
        // The wisps along its skirt reach half as far again; the pad's jets lie on the ground.
        const float wid = std::max(r0 * 0.34f, 0.75f) * 1.6f, end = len * 1.45f, rEnd = 1.4f * (r0 + tan * end * 1.2f) + 6.0f * wid;
        if (box(p - ax * (2.0f + wid), p + ax * end, ax, 1.4f * r0 + 4.0f * wid, rEnd, mn, mx))
            lo = glm::min(lo, mn), hi = glm::max(hi, mx);
        for (const float t : {0.05f, 0.25f, 0.6f, 1.1f})
        {
            const float w = wid * (0.55f + 1.45f * std::pow(t / 1.45f, 0.65f)) * 1.5f;
            sprites(p + ax * (t * len), r0 + tan * t * len, 80.0, 2.1f * w, w, 280.0f);
        }
        if (q.padUpDiv.w > 0.01f)
        {
            const glm::vec3 up = glm::normalize(glm::vec3(q.padUpDiv)), pad(q.padPosH);
            if (box(pad - up * 5.0f, pad + up * 100.0f, up, 230.0f, 230.0f, mn, mx))
                lo = glm::min(lo, mn), hi = glm::max(hi, mx);
            sprites(pad, 60.0f, 160.0, 22.0f, 12.0f, 280.0f);
        }
    }
    f.work = work;
    f.ref = std::max(nearest, 1.0f);
    if (!(hi.x > lo.x && hi.y > lo.y))
        return false;
    const glm::ivec2 a(glm::floor(lo)), b = glm::min(glm::ivec2(glm::ceil(hi)), glm::ivec2((int)W, (int)H));
    const glm::vec2 size(b - a), room((float)f.flames.size.width - 1.0f, (float)f.flames.size.height - 1.0f);
    f.rect = {{a.x, a.y}, {(uint32_t)(b.x - a.x), (uint32_t)(b.y - a.y)}};
    f.scale = std::min({1.0f, (float)std::sqrt(kFlameWork / std::max(work, 1.0)), room.x / size.x, room.y / size.y});
    return std::isfinite(f.scale) && f.scale > 0.0f;
}

void SatelliteSim::createPhoneFx(VulkanContext &ctx)
{
    PhoneFx &f = phoneFx_;
    if (f.pool)
        return;
    const VkFormat fmt[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
    const VkDescriptorType img = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, dist = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorSetLayoutBinding b[3] = {{0, img, 1, fs, nullptr}, {1, img, 1, fs, nullptr}, {2, dist, 1, fs, nullptr}};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.pBindings = b;
    for (int i = 0; i < 2; ++i) // (the flames'; the trails', which have no use for the models' distance)
        dl.bindingCount = i ? 2u : 3u, vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &f.setLayout[i]);
    const VkDescriptorPoolSize ps[2] = {{img, 4}, {dist, 1}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 2, dp.poolSizeCount = 2, dp.pPoolSizes = ps;
    vkCreateDescriptorPool(ctx.device, &dp, nullptr, &f.pool);
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = f.pool, da.descriptorSetCount = 2, da.pSetLayouts = f.setLayout;
    vkAllocateDescriptorSets(ctx.device, &da, f.set);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(ctx.device, &si, nullptr, &f.smooth);

    VkAttachmentDescription c[2]{};
    VkAttachmentReference ref[2];
    for (int i = 0; i < 2; ++i)
    {
        c[i].format = fmt[i], c[i].samples = VK_SAMPLE_COUNT_1_BIT;
        c[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, c[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        c[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, c[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        c[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, c[i].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ref[i] = {(uint32_t)i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 2, sub.pColorAttachments = ref;
    VkSubpassDependency dep[2]{};
    dep[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, 0};
    dep[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 2, rp.pAttachments = c, rp.subpassCount = 1, rp.pSubpasses = &sub, rp.dependencyCount = 2, rp.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rp, nullptr, &f.pass) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the flames' render pass");

    const VkPushConstantRange pcr{fs, 0, sizeof(OverPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
    for (int i = 0; i < 2; ++i)
        pl.pSetLayouts = &f.setLayout[i], vkCreatePipelineLayout(ctx.device, &pl, nullptr, &f.layout[i]);
    // The flames, the trails over the screen; the flames into their picture. (A browser builds of them what is drawn.)
    const char *vs[3] = {"shaders/flare_composite.vert.spv", "shaders/flare_composite.vert.spv", "shaders/orbital_fx_tile.vert.spv"};
    const char *fr[3] = {"shaders/phone_flames_over.frag.spv", "shaders/phone_over.frag.spv", "shaders/orbital_fx_tile.frag.spv"};
    for (int k = 0; k < 3; ++k)
    {
        const bool i = k == 2;
        VkShaderModule vert = ctx.loadShader(vs[k]), frag = ctx.loadShader(fr[k]);
        const VkPipelineShaderStageCreateInfo st[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = i ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = vps.scissorCount = 1;
        const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo de{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        de.depthTestEnable = VK_TRUE, de.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // (behind the models and the ground)
        VkPipelineColorBlendAttachmentState ba[2]{};
        ba[0].blendEnable = VK_TRUE;
        ba[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE, ba[0].dstColorBlendFactor = i ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
        ba[0].srcAlphaBlendFactor = i ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO, ba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        ba[0].colorWriteMask = 0xF;
        ba[1] = ba[0];
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = i ? 2u : 1u, cb.pAttachments = ba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
        ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pDepthStencilState = i ? nullptr : &de, ci.pColorBlendState = &cb, ci.pDynamicState = &ds;
        ci.layout = i ? orbitalFxPipeLayout : f.layout[k], ci.renderPass = i ? f.pass : ctx.renderPass;
        const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, i ? &f.flame : &f.over[k]);
        vkDestroyShaderModule(ctx.device, vert, nullptr);
        vkDestroyShaderModule(ctx.device, frag, nullptr);
        if (ok != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the flames' pipelines");
    }
}

// A picture and its depth, cleared, added to, then read: what the flames, the trails and the layer go into.
void SatelliteSim::phonePairMake(VulkanContext &ctx, PhonePair &T, VkRenderPass pass, VkExtent2D size, VkFormat more)
{
    if (T.fb && T.size.width == size.width && T.size.height == size.height)
        return;
    const VkFormat fmt[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, more};
    phonePairFree(ctx.device, T);
    T.size = size;
    for (int k = 0; k < 2; ++k)
    {
        ctx.createImage(size.width, size.height, fmt[k], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, T.img[k], T.mem[k]);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = T.img[k], vci.viewType = VK_IMAGE_VIEW_TYPE_2D, vci.format = fmt[k];
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx.device, &vci, nullptr, &T.view[k]);
    }
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = pass, fi.attachmentCount = 2, fi.pAttachments = T.view, fi.width = size.width, fi.height = size.height, fi.layers = 1;
    vkCreateFramebuffer(ctx.device, &fi, nullptr, &T.fb);
    phoneFx_.of[0] = phoneFx_.of[1] = VK_NULL_HANDLE;
}

void SatelliteSim::phonePairFree(VkDevice device, PhonePair &T)
{
    vkDestroyFramebuffer(device, T.fb, nullptr);
    for (int k = 0; k < 2; ++k)
    {
        vkDestroyImageView(device, T.view[k], nullptr);
        if (T.img[k])
        {
            vkDestroyImage(device, T.img[k], nullptr);
            vmaFreeMem(device, T.mem[k], nullptr);
        }
    }
    T = {};
}

// The flames into their picture: after the scene depth, before the main pass, in a submit of its own.
void SatelliteSim::recordPhoneFx(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneFx &f = phoneFx_;
    f.ready = false;
    if (!phone::active() || !(phonePlumeCap & 1) || !orbitalFxPipeline || !orbitalFxDescSet || !orbitalFxMapped)
        return;
    const uint32_t nVents = std::min((uint32_t)orbitalVents_.size(), kMaxOrbitalVents), nPlumes = std::min((uint32_t)orbitalPlumes_.size(), kMaxOrbitalPlumes);
    if (nVents + nPlumes == 0)
    {
        if (f.flames.fb && ++f.idle > 900) // (none for half a minute: the picture's memory goes)
        {
            ctx.drainFrames();
            phonePairFree(ctx.device, f.flames);
        }
        return;
    }
    f.idle = 0;
    createPhoneFx(ctx);
#ifdef __EMSCRIPTEN__
    const bool a = vkwReady(f.flame), b = vkwReady(f.over[0]);
    if (!a || !b)
        return;
#endif
    const VkExtent2D size = ctx.swapExtent.width >= ctx.swapExtent.height ? VkExtent2D{kLong, kShort} : VkExtent2D{kShort, kLong};
    if (!f.flames.fb || f.flames.size.width != size.width)
    {
        ctx.drainFrames();
        phonePairMake(ctx, f.flames, f.pass, size, VK_FORMAT_R16G16B16A16_SFLOAT);
    }
    if (!meshRenderer.sceneDistView() || !phoneFxPlan(ctx))
        return;
    const uint32_t w = std::min((uint32_t)std::ceil(f.rect.extent.width * f.scale), size.width), h = std::min((uint32_t)std::ceil(f.rect.extent.height * f.scale), size.height);
    GpuOrbitalFxBuf *buf = orbitalFxFill();
    buf->tile[0] = glm::vec4((float)f.rect.offset.x, (float)f.rect.offset.y, f.scale, 0.0f);
    buf->tile[1] = glm::vec4((float)w, (float)h, f.ref, 0.0f);
    OrbitalFxPC pc = orbitalFxPush(ctx);
    phoneSkyCut(cmd);
    VkClearValue none[2]{};
    none[0].color.float32[3] = 1.0f; // (all of what is there stays: flames only add)
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = f.pass, bi.framebuffer = f.flames.fb, bi.renderArea = {{0, 0}, size}, bi.clearValueCount = 2, bi.pClearValues = none;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f};
    const VkRect2D sc{{0, 0}, {w, h}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, f.flame);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, orbitalFxPipeLayout, 0, 1, &orbitalFxDescSet, 0, nullptr);
    pc.params.z = (debugDisableMask & 1024u) ? 0.0f : 1.0f; // (no depth here: what the scene's depth picture says)
    const auto draw = [&](float mode, uint32_t of, uint32_t each) {
        if (!of)
            return;
        pc.params.x = mode, pc.params.y = (float)of;
        vkCmdPushConstants(cmd, orbitalFxPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(cmd, 4, of * each, 0, 0);
    };
    draw(0.0f, nVents, 1);
    draw(2.0f, nPlumes, 1);
    draw(3.0f, nPlumes, kPlumeParticlesPerStage);
    vkCmdEndRenderPass(cmd);
    phoneSkyCut(cmd);
    f.ready = true;
}

// One of the pictures over the screen, in the main pass: at a pixel's place in it, (pixel - xy) x zw, and no further than last.
void SatelliteSim::phoneLayOver(VkCommandBuffer cmd, VulkanContext &ctx, int which, const PhonePair &T, const VkRect2D &rect, const glm::vec4 &map, const glm::vec2 &last)
{
    PhoneFx &f = phoneFx_;
    const VkImageView dist = which ? VK_NULL_HANDLE : meshRenderer.sceneDistView();
    if (f.of[which] != T.view[0] || (!which && f.distOf != dist))
    {
        const VkDescriptorImageInfo ii[2] = {{f.smooth, T.view[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {f.smooth, T.view[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        const VkDescriptorImageInfo md{VK_NULL_HANDLE, dist, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[3];
        for (uint32_t i = 0; i < 3; ++i)
            w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, f.set[which], i, 0, 1, i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, i == 2 ? &md : &ii[i], nullptr, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, which ? 2u : 3u, w, 0, nullptr);
        f.of[which] = T.view[0];
        if (!which)
            f.distOf = dist;
    }
    const OverPC pc{map, last, f.ref, meshRendererInit && meshesDrawnThisFrame ? 1.0f : 0.0f};
    const VkViewport vp{0.0f, 0.0f, (float)ctx.swapExtent.width, (float)ctx.swapExtent.height, 0.0f, 1.0f};
    const VkRect2D whole{{0, 0}, ctx.swapExtent};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, f.over[which]);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &rect);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, f.layout[which], 0, 1, &f.set[which], 0, nullptr);
    vkCmdPushConstants(cmd, f.layout[which], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdSetScissor(cmd, 0, 1, &whole);
}

void SatelliteSim::drawPhoneFx(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneFx &f = phoneFx_;
    if (!f.ready)
        return;
    const glm::vec2 size((float)f.flames.size.width, (float)f.flames.size.height);
    const glm::vec2 whole = glm::max(glm::floor(glm::vec2((float)f.rect.extent.width, (float)f.rect.extent.height) * f.scale), glm::vec2(1.0f));
    phoneLayOver(cmd, ctx, 0, f.flames, f.rect, glm::vec4((float)f.rect.offset.x, (float)f.rect.offset.y, f.scale / size.x, f.scale / size.y), (whole - 0.5f) / size);
}

nlohmann::json SatelliteSim::phoneFxJson() const
{
    const PhoneFx &f = phoneFx_;
    return {{"cap", phonePlumeCap}, {"drawn", f.ready}, {"scale", f.scale}, {"work", f.work}, {"rect", {f.rect.offset.x, f.rect.offset.y, f.rect.extent.width, f.rect.extent.height}}};
}

void SatelliteSim::destroyPhoneFx(VkDevice device)
{
    PhoneFx &f = phoneFx_;
    phonePairFree(device, f.flames);
    vkDestroyPipeline(device, f.flame, nullptr);
    for (int i = 0; i < 2; ++i)
    {
        vkDestroyPipeline(device, f.over[i], nullptr);
        vkDestroyPipelineLayout(device, f.layout[i], nullptr);
        vkDestroyDescriptorSetLayout(device, f.setLayout[i], nullptr);
    }
    vkDestroyRenderPass(device, f.pass, nullptr);
    vkDestroyDescriptorPool(device, f.pool, nullptr);
    vkDestroySampler(device, f.smooth, nullptr);
    f = {};
}
