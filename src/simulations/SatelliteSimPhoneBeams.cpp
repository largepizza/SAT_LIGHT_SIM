// The Reflect Orbital beams' lines on a phone: quads onto the half-size composite (beam_lines.vert), made the first time a
// beam stands in the view. cloud_march.comp draws the same lines in its loop everywhere else (web/MOBILE.md "The picture").
#include "SatelliteSim.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
struct BeamLinesPC // beam_lines.glsl
{
    glm::mat4 view;
    float tanHalf, aspect, width, height;
    float obsEffH, extinction, rangeM, shafts;
    float lineGain, crowd, pad[6];
};
static_assert(sizeof(BeamLinesPC) == 128, "BeamLinesPC must be 128 bytes");
constexpr double kEarthR = 6371000.0;
struct ShaftsPC // phone_shafts.glsl
{
    glm::mat4 view;
    float tanHalf, aspect, width, height;
    float eyeH, rayleigh, mie, haze;
    float gain, pixA, pad[2];
    glm::vec4 sun;
};
static_assert(sizeof(ShaftsPC) == 128, "ShaftsPC must be 128 bytes");
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
} // namespace

bool SatelliteSim::phoneBeamsShown() const
{
    return phoneBeamSeen_ && showBeamDebugRays && (cv2BeamShafts <= 0.0f || cv2BeamLines > 0.0f) && (debugDisableMask & 8192u) == 0u;
}

// ("Light beams") The beams as shafts of air, kMaxPhoneShafts at most: the brightest for the eye singly, and what is left of the
// nearest two sites' gathered by its direction, 8 and 4 of them round the compass. Nothing steps: a single beam's share runs over into the
// gathered ones towards the first beam left out, and a gathered one shares each beam with its neighbour. Against every beam of its own the
// light in the air is 1 - 7% off at four views (E, at the site: 0.5 - 1%); the 16 brightest with the whole site's light were 4 - 29%.
//
// Every site's beams as one pool of light: the beams that land on it together (their forms averaged by their light: the bright
// common middle is exact, the long far ends of the low ones run together), a beam still on its way there by itself. The brightest
// for the eye first, twelve of them.
void SatelliteSim::fillPhonePools(GpuGroundBeams &gb, const int *target) const
{
    struct Beam { int target; glm::dvec3 at; glm::vec3 s, tint; float R, e, top, reach, glint, w; double score; bool many = false; };
    std::vector<Beam> beams;
    struct Pool { int target; glm::dvec3 c; glm::mat3 m; glm::vec3 dir, light; float e, r2, glint; glm::vec3 gdir; float e2; bool many; };
    std::vector<Pool> pools;
    gb.phonePoolCount = 0, gb.phoneShaftCount = 0;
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
        if (!(E > 0.0f))
            continue;
        const float top = b.eTop * b.dispK * std::max(cv2BeamLight, 0.0f) * glm::smoothstep(0.0f, 0.08716f, s.z);
        beams.push_back({key, at, s, tint, 1.0f / std::sqrt(b.invFootprintSq), E, top, reach, glint, 0.0f, 0.0});
    }
    const double eyeH = followActive ? followRadiusM - kEarthR : (double)obsEyeRadiusM() - kEarthR;
    const glm::dvec3 eyeQ(0.0, 0.0, eyeH);
    std::vector<Beam> own;       // the shafts' beams of the nearest two sites: pools of their own
    int near2[2] = {-2, -2};
    if (phoneProtoBeams && !potatoSkyOn() && !beams.empty())
    {
        std::vector<std::pair<int, double>> site;
        for (Beam &b : beams)
        {
            const glm::dvec3 d = b.at - eyeQ;
            b.top *= 1.0f - glm::smoothstep(beamMaxRangeM - 200000.0f, beamMaxRangeM, (float)glm::length(d));
            b.score = b.target >= 0 ? (double)b.top / (glm::dot(d, d) + 1e8) : 0.0;
            if (b.score <= 0.0)
                continue;
            auto it = std::find_if(site.begin(), site.end(), [&](const auto &x) { return x.first == b.target; });
            if (it == site.end())
                site.push_back({b.target, b.score});
            else
                it->second += b.score;
        }
        std::sort(beams.begin(), beams.end(), [](const Beam &a, const Beam &b) { return a.score > b.score; });
        std::sort(site.begin(), site.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        const double cut = beams.size() > (size_t)kPhoneShaftsWhole ? beams[kPhoneShaftsWhole].score : 0.0;
        auto put = [&](const Beam &b, float air) {
            if (air > 0.0f && b.top > 0.0f)
                gb.phoneShafts[gb.phoneShaftCount++] = {glm::vec4(glm::vec3(b.at - eyeQ), b.many ? -b.R : b.R), glm::vec4(b.s, b.top * air)};
        };
        for (int i = 0; i < 2 && i < (int)site.size(); ++i)
            near2[i] = site[i].first;
        for (size_t i = 0; i < beams.size() && i < (size_t)kPhoneShaftsWhole; ++i)
        {
            Beam &b = beams[i];
            b.w = b.score <= 0.0 ? 0.0f : cut > 0.0 ? glm::smoothstep(0.0f, 0.5f, (float)((b.score - cut) / cut)) : 1.0f;
            put(b, b.w);
            if (b.w > 0.0f && (b.target == near2[0] || b.target == near2[1]))
            {
                own.push_back(b);
                own.back().e *= b.w;
            }
        }
        for (int i = 0; i < 2 && near2[i] >= 0; ++i)
        {
            const int n = i == 0 ? kPhoneShaftsRest : kPhoneShaftsRest2;
            // (the second site's come and go with its rank)
            const float air = i == 1 && site.size() > 2 ? glm::smoothstep(0.0f, 0.5f, (float)((site[1].second - site[2].second) / site[2].second)) : 1.0f;
            struct Sum { glm::vec3 s{0.0f}; float e = 0.0f, top = 0.0f, r = 0.0f, best = 0.0f, reach = 0.0f; Beam b{}; } sum[kPhoneShaftsRest];
            for (const Beam &b : beams)
            {
                if (b.target != near2[i] || b.w >= 1.0f || b.top <= 0.0f)
                    continue;
                const float az = (std::atan2(b.s.x, b.s.y) / 6.2831853f + 1.0f) * n, f = az - std::floor(az);
                for (int j = 0; j < 2; ++j)
                {
                    const float k = (1.0f - b.w) * (j ? f : 1.0f - f), g = k * b.top;
                    if (g <= 0.0f)
                        continue;
                    Sum &t = sum[((int)std::floor(az) + j) % n];
                    t.s += g * b.s, t.e += k * b.e, t.top += g, t.r += g / (b.R * b.R), t.reach = std::max(t.reach, b.reach);
                    if (g > t.best)
                        t.best = g, t.b = b;
                }
            }
            for (int j = 0; j < n; ++j)
            {
                Sum &t = sum[j];
                if (t.top <= 0.0f)
                    continue;
                t.b.s = glm::normalize(t.s), t.b.R = std::sqrt(t.top / t.r), t.b.e = t.e, t.b.top = t.top, t.b.reach = t.reach, t.b.many = true;
                put(t.b, air);
                own.push_back(t.b);
            }
        }
    }
    const size_t nOwn = own.size();
    own.insert(own.end(), beams.begin(), beams.end());
    for (size_t i = 0; i < own.size(); ++i)
    {
        const Beam &b = own[i];
        if (i >= nOwn && b.target >= 0 && (b.target == near2[0] || b.target == near2[1]))
            continue;                           // (its light is in the first nOwn)
        const glm::vec3 s = b.s, tint = b.tint;
        const glm::dvec3 at = b.at;
        const float reach = b.reach, glint = b.glint;
        const int key = i < nOwn ? -1 : b.target;
        const float E = b.e;
        const glm::mat3 m = (glm::mat3(1.0f) - glm::outerProduct(s, s)) * (1.0f / (b.R * b.R));
        Pool *p = nullptr;
        for (Pool &o : pools)
            if (key >= 0 && o.target == key)
                p = &o;
        if (!p)
            pools.push_back({key, at, glm::mat3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f), 0.0f, 0.0f, 0.0f, s, 0.0f, b.many}), p = &pools.back();
        p->m += m * E, p->dir += s * E, p->light += tint * E, p->e += E, p->e2 += E * E, p->r2 = std::max(p->r2, reach);
        if (glint > p->glint)
            p->glint = glint, p->gdir = s;
    }
    auto score = [&](const Pool &p) { const glm::dvec3 d = p.c - eyeQ; return (double)p.e / (glm::dot(d, d) + 1e8); };
    std::sort(pools.begin(), pools.end(), [&](const Pool &a, const Pool &b) { return score(a) > score(b); });
    for (const Pool &p : pools)
    {
        if (gb.phonePoolCount >= (uint32_t)(nOwn ? kMaxPhonePools : kMaxPhoneSites))
            break;
        const glm::mat3 m = p.m * (1.0f / p.e);
        const glm::vec3 d = glm::normalize(p.dir);
        const float many = p.many ? 1.0f : glm::clamp(2.0f - 2.0f * p.e2 / (p.e * p.e), 0.0f, 1.0f);
        gb.phonePools[gb.phonePoolCount++] = {glm::vec4(glm::vec3(p.c), (1.0f + 0.6f * many) * p.r2), glm::vec4(m[0][0], m[1][1], m[2][2], 0.0f),
                                              glm::vec4(m[0][1], m[0][2], m[1][2], 0.0f), glm::vec4(d, 1.0f / std::max(d.z, 0.15f)),
                                              glm::vec4(p.light, p.glint), glm::vec4(p.gdir, many)};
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
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 2, dp.poolSizeCount = 2, dp.pPoolSizes = ps;
    vkCreateDescriptorPool(ctx.device, &dp, nullptr, &p.pool);
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = p.pool, da.descriptorSetCount = 1, da.pSetLayouts = &p.setLayout;
    vkAllocateDescriptorSets(ctx.device, &da, &p.set);
    vkAllocateDescriptorSets(ctx.device, &da, &p.shaftSet);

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

    p.pipe = makePhoneBeamPipe(ctx, "shaders/beam_lines.vert.spv", "shaders/beam_lines.frag.spv");
}

VkPipeline SatelliteSim::makePhoneBeamPipe(VulkanContext &ctx, const char *vertSpv, const char *fragSpv)
{
    const PhoneBeams &p = phoneBeams_;
    VkShaderModule vert = ctx.loadShader(vertSpv), frag = ctx.loadShader(fragSpv);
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
    VkPipeline pipe = VK_NULL_HANDLE;
    const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &pipe);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (ok != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the beam lines' pipeline");
    return pipe;
}

// What both draw with: the pass, the sets, the composite's framebuffer.
void SatelliteSim::phoneBeamsReady(VulkanContext &ctx)
{
    PhoneBeams &p = phoneBeams_;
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
        const VkDescriptorBufferInfo gi{groundBeamsBuf, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet w[4] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.shaftSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &gi, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.shaftSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr}};
        vkUpdateDescriptorSets(ctx.device, 4, w, 0, nullptr);
        p.fbGen = cloudTargetsGen_, p.depthOf = sceneDepthView;
    }
}

void SatelliteSim::recordPhoneBeams(VkCommandBuffer cmd, VulkanContext &ctx)
{
    PhoneBeams &p = phoneBeams_;
    if (!cloudParamsMapped || !cv2ParamsMapped)
        return;
    phoneBeamsReady(ctx);
    const VkExtent2D e = computeCloudExtent(ctx);
    const GpuCloudParams &cp = *static_cast<const GpuCloudParams *>((const void *)cloudParamsMapped);
    const GpuCloudV2Params &v2 = *static_cast<const GpuCloudV2Params *>((const void *)cv2ParamsMapped);
    BeamLinesPC pc{};
    pc.view = camera.viewMatrix();
    pc.tanHalf = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    pc.aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    pc.width = (float)e.width, pc.height = (float)e.height;
    pc.obsEffH = std::max(obsTerrainH, obsHeightOffset);
    pc.extinction = cp.extinctionCoeff, pc.rangeM = cp.beamMaxRangeM;
    pc.shafts = v2.beam.x, pc.lineGain = std::max(cv2BeamLines, 0.0f); // (atmo.w holds the crowd too)
    pc.crowd = beamLineCrowd();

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

// "Light beams" (phoneProtoBeams): the chosen beams (fillPhonePools) as shafts of lit air over the lines, a pass and a submit of
// their own: at most kMaxPhoneShafts quads of the half-size composite. Their pipeline is all there is to make, a word on the screen
// before it, and it goes when the switch does.
void SatelliteSim::phoneShaftsTick(VkCommandBuffer cmd, VulkanContext &ctx, bool draw)
{
    PhoneBeams &p = phoneBeams_;
    if (!phoneProtoBeams || potatoSkyOn())
    {
        p.shaftWait = 0;
        if (p.shaftPipe)
        {
            ctx.drainFrames();
            vkDestroyPipeline(ctx.device, p.shaftPipe, nullptr);
            p.shaftPipe = VK_NULL_HANDLE;
        }
        return;
    }
    const GpuGroundBeams *gb = static_cast<const GpuGroundBeams *>(groundBeamsMapped);
    const uint32_t n = gb ? std::min(gb->phoneShaftCount, (uint32_t)kMaxPhoneShafts) : 0u;
    if (!draw || n == 0u || !phoneBeamSeen_ || cv2BeamShafts <= 0.0f || !cloudParamsMapped)
        return;
    if (!p.shaftPipe)
    {
        if (p.shaftWait++ == 0 && !phoneOpen(kPhBeams) && !phoneCloudsSay_)
            phoneToast(tx(Txt::PhProtoBeamsLoad), false);
        if (!phoneOpen(kPhBeams))
            return;
        phoneBeamsReady(ctx);
        p.shaftPipe = makePhoneBeamPipe(ctx, "shaders/phone_shafts.vert.spv", "shaders/phone_shafts.frag.spv");
    }
    phoneBeamsReady(ctx);
    const VkExtent2D e = computeCloudExtent(ctx);
    ShaftsPC pc{};
    pc.view = camera.viewMatrix();
    pc.tanHalf = std::tan(glm::radians(camera.fovYDeg) * 0.5f);
    pc.aspect = (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    pc.width = (float)e.width, pc.height = (float)e.height;
    pc.eyeH = (float)((followActive ? followRadiusM : (double)obsEyeRadiusM()) - kEarthR);
    pc.rayleigh = atmosRayleighGain, pc.mie = atmosMieGain, pc.haze = std::max(cv2BeamHaze, 0.0f);
    pc.gain = cv2BeamShafts, pc.pixA = 2.0f * pc.tanHalf / pc.height;
    pc.sun = glm::vec4(glm::normalize(glm::vec3(sunDirENU)), 0.0f);

    phoneSkyCut(cmd);
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = p.pass, bi.framebuffer = p.fb, bi.renderArea = {{0, 0}, e};
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp{0.0f, 0.0f, (float)e.width, (float)e.height, 0.0f, 1.0f};
    const VkRect2D sc{{0, 0}, e};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.shaftPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout, 0, 1, &p.shaftSet, 0, nullptr);
    vkCmdPushConstants(cmd, p.layout, kStages, 0, sizeof pc, &pc);
    vkCmdDraw(cmd, 6, n, 0, 0);
    vkCmdEndRenderPass(cmd);
    phoneSkyCut(cmd);
    cloudMarchTargetsClear = false;
}

void SatelliteSim::destroyPhoneBeams(VkDevice device)
{
    PhoneBeams &p = phoneBeams_;
    vkDestroyPipeline(device, p.shaftPipe, nullptr);
    vkDestroyFramebuffer(device, p.fb, nullptr);
    vkDestroyPipeline(device, p.pipe, nullptr);
    vkDestroyPipelineLayout(device, p.layout, nullptr);
    vkDestroyRenderPass(device, p.pass, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, p.setLayout, nullptr);
    p = {};
}
