// A phone's aurora and red airglow: the noises their march asks for at every step (cloud_march.comp -DAURORA_TAB), made
// once as a small picture (aurora_tab.comp) and read from it (web/MOBILE.md "Where a frame's time goes").
#include "SatelliteSim.h"

#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

static constexpr float kEarthR = 6371000.0f;

namespace
{
struct AuroraTabPC // aurora_tab.comp
{
    float t, azFreq, colatFreq, driftRate;
    glm::vec4 airOfs;
    int32_t row0;
    float shimmerRate, pad[2];
};
struct AuroraFillPC // aurora_fill.comp
{
    glm::vec4 q[4], tanOld, err2, vel, up;
};
static_assert(sizeof(AuroraFillPC) <= 128);
constexpr uint32_t kTabW = 512, kTabAuroraH = 256, kTabAirH = 128, kTabShimH = 32; // include/aurora_tab.glsl
} // namespace

int SatelliteSim::phoneAuroraWay()
{
    static const int way = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_AURORA"); return e && *e ? std::atoi(e) : phone::active() ? 2 : 0; }();
    return way;
}

void SatelliteSim::createPhoneAurora(VulkanContext &ctx)
{
    PhoneAuroraTab &a = auroraTab_;
    ctx.createImage(kTabW, kTabAuroraH + kTabAirH + kTabShimH, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, a.img, a.mem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = a.img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCreateImageView(ctx.device, &vci, nullptr, &a.view);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, a.img, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);

    const VkDescriptorSetLayoutBinding lb[3] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 3, dl.pBindings = lb;
    vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &a.setLayout);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1, dp.poolSizeCount = 2, dp.pPoolSizes = ps;
    vkCreateDescriptorPool(ctx.device, &dp, nullptr, &a.pool);
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    da.descriptorPool = a.pool, da.descriptorSetCount = 1, da.pSetLayouts = &a.setLayout;
    vkAllocateDescriptorSets(ctx.device, &da, &a.set);

    const VkDescriptorImageInfo out{VK_NULL_HANDLE, a.view, VK_IMAGE_LAYOUT_GENERAL}, in{cloudMarchSampler, a.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[3]{};
    for (int i = 0; i < 3; ++i)
    {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = i == 0 ? a.set : i == 1 ? cloudMarchDescSet : cloudMarchDescSetAlt;
        w[i].dstBinding = i == 0 ? 0 : 31;
        w[i].descriptorCount = 1;
        w[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = i == 0 ? &out : &in;
    }
    vkUpdateDescriptorSets(ctx.device, 3, w, 0, nullptr);

    if (!phoneAuroraWay())
        return;
    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(AuroraFillPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pSetLayouts = &a.setLayout, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &a.layout);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader("shaders/aurora_tab.comp.spv"), "main", nullptr};
    ci.layout = a.layout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &a.pipe) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the aurora table's pipeline");
    vkDestroyShaderModule(ctx.device, ci.stage.module, nullptr);
    if (phoneAuroraWay() < 2)
        return;
    ci.stage.module = ctx.loadShader("shaders/aurora_fill.comp.spv");
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &a.fill) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the aurora fill's pipeline");
    vkDestroyShaderModule(ctx.device, ci.stage.module, nullptr);
}

void SatelliteSim::destroyPhoneAurora(VkDevice device)
{
    PhoneAuroraTab &a = auroraTab_;
    vkDestroyPipeline(device, a.pipe, nullptr);
    vkDestroyPipeline(device, a.fill, nullptr);
    vkDestroyPipelineLayout(device, a.layout, nullptr);
    vkDestroyDescriptorPool(device, a.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, a.setLayout, nullptr);
    vkDestroyImageView(device, a.view, nullptr);
    if (a.img)
    {
        vkDestroyImage(device, a.img, nullptr);
        vmaFreeMem(device, a.mem, nullptr);
    }
    a = {};
}

// The aurora's edge ripple drifts 0.003 of a noise cell a second, the airglow's patches 4e-5, the curtains' shimmer 0.04: made
// again every second, every 40 s and four times a second of the sky's time (or when a setting moves), each at most a 100th of a cell.
void SatelliteSim::recordAuroraTab(VkCommandBuffer cmd, float waveTime)
{
    PhoneAuroraTab &a = auroraTab_;
    if (!a.pipe)
        return;
    const glm::vec3 freq(auroraCoverageAzFreq, auroraCoverageFreq, auroraCoverageDriftRate);
    if (freq != a.freq)
        a.freq = freq, a.madeAt[0] = a.madeAt[2] = -1e30;
    bool any = false;
    constexpr double every[3] = {1.0, 40.0, 0.25};
    constexpr uint32_t row[3] = {0, kTabAuroraH, kTabAuroraH + kTabAirH}, rows[3] = {kTabAuroraH, kTabAirH, kTabShimH};
    for (int k = 0; k < 3; ++k)
    {
        if (std::abs((double)waveTime - a.madeAt[k]) < every[k])
            continue;
        a.madeAt[k] = waveTime;
        const float th = waveTime * (6.28318531f / 86400.0f); // (cloud_march.comp airglowTimeOfs)
        const AuroraTabPC pc{waveTime, freq.x, freq.y, freq.z, 0.6f * glm::vec4(std::cos(th), std::sin(th), 0.5f * std::sin(2.0f * th), 0.0f), (int32_t)row[k], auroraShimmerRate, {}};
        if (!any)
        {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.layout, 0, 1, &a.set, 0, nullptr);
        }
        any = true;
        vkCmdPushConstants(cmd, a.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, kTabW / 8, rows[k] / 8, 1);
    }
    if (any)
    {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
}

// The next layer to march and where from. The layers go round corner by corner (0, 1, 2, 3: ofs() sets them diagonally).
glm::vec4 SatelliteSim::auroraLayerNext(VulkanContext &ctx)
{
    PhoneAuroraTab &a = auroraTab_;
    if (a.layersOf != cmHalfView[2] || a.targetOf != cloudMarchTargetAView || a.setGen != cloudTargetsGen_)
    {
        const VkDescriptorImageInfo in{cloudMarchSampler, cmHalfView[2], VK_IMAGE_LAYOUT_GENERAL}, out{VK_NULL_HANDLE, cloudMarchTargetAView, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr[2]{};
        for (int i = 0; i < 2; ++i)
            wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, a.set, 1u + i, 0, 1, i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                     i ? &out : &in, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 2, wr, 0, nullptr);
        a.layersOf = cmHalfView[2], a.targetOf = cloudMarchTargetAView, a.setGen = cloudTargetsGen_;
    }
    if (a.gen != cloudTargetsGen_)
    {
        for (auto &e : a.eye)
            e.ok = false;
        a.gen = cloudTargetsGen_;
    }
    ++a.frame;
    a.rested = false;
    a.eye[a.frame & 3u] = auroraEye();
    return {(float)(a.frame & 3u), (float)(a.frame >> 2u & 1023u), 1.0f, 0.0f};
}

SatelliteSim::PhoneAuroraTab::Eye SatelliteSim::auroraEye() const
{
    PhoneAuroraTab::Eye e;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir)), east = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up));
    e.cam = glm::dmat3(east, glm::cross(up, east), up) * glm::dmat3(glm::transpose(glm::mat3(camera.viewMatrix())));
    e.at = up * ((double)kEarthR + std::max(obsTerrainH, obsHeightOffset));
    e.simS = (double)simDayJ2000 * 86400.0 + simSecInDay;
    e.tanY = std::tan(0.5f * glm::radians(camera.fovYDeg));
    e.frame = auroraTab_.frame;
    e.ok = true;
    return e;
}

// Every second frame of a warm phone (phoneCool_): with four layers that fit this view well enough to be turned to it.
int SatelliteSim::phoneAuroraRest(VulkanContext &)
{
    PhoneAuroraTab &a = auroraTab_;
    if (phoneCool_.step < 1 || a.rested || skyRested_ || // (after a frame that kept its sky the march has rested)
        a.gen != cloudTargetsGen_ || a.setGen != a.gen || a.layersOf != cmHalfView[2] || a.targetOf != cloudMarchTargetAView)
        return 0;
    const PhoneAuroraTab::Eye now = auroraEye();
    for (uint32_t j = 0; j < 4u; ++j)
    {
        const PhoneAuroraTab::Eye &e = a.eye[(a.frame - j) & 3u];
        if (!e.ok || e.frame != a.frame - j || std::abs(e.tanY - now.tanY) > 1e-5f * now.tanY || std::abs(e.simS - now.simS) > 1.0 || glm::length(e.at - now.at) > 5000.0)
            return 0;
    }
    a.rested = true, ++a.restedN;
    const PhoneAuroraTab::Eye &e = a.eye[a.frame & 3u];
    return e.at == now.at && e.cam == now.cam && phoneFlames_.groups.empty() ? 2 : 1;
}

// `rest`: no layer is this frame's, the newest is the last frame's and the way to it half of that between two layers.
void SatelliteSim::recordAuroraFill(VkCommandBuffer cmd, const VulkanContext &ctx, uint32_t w, uint32_t h, bool rest)
{
    PhoneAuroraTab &a = auroraTab_;
    const PhoneAuroraTab::Eye now = rest ? auroraEye() : a.eye[a.frame & 3u];
    const uint32_t newest = rest ? a.frame : a.frame - 1u;
    const double lead = rest ? 0.5 : 1.0;
    AuroraFillPC pc{};
    pc.tanOld.w = now.tanY;
    pc.err2 = glm::vec4(glm::vec3(1e8f), (float)ctx.swapExtent.width / (float)ctx.swapExtent.height);
    const double pxAngle = 2.0 * now.tanY / h;
    const glm::dmat3 toCam = glm::transpose(now.cam);
    glm::dvec3 vel(0.0);
    const auto old = [&](int j) -> const PhoneAuroraTab::Eye * {
        const PhoneAuroraTab::Eye &e = a.eye[(newest - j) & 3u];
        return e.ok && e.frame == newest - j ? &e : nullptr;
    };
    for (int j = 0; j < 3; ++j)
        if (const auto *e = old(j))
            vel = toCam * (now.at - e->at) * (0.001 / (j + lead)); // (over the longest time known)
    pc.q[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    for (int j = 0; j < (rest ? 4 : 3); ++j)
    {
        const auto *e = old(j);
        pc.q[j] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        if (j < 3)
            pc.tanOld[j] = now.tanY;
        if (!e)
            continue;
        const glm::dquat q = glm::normalize(glm::quat_cast(glm::transpose(e->cam) * now.cam));
        pc.q[j] = glm::vec4((float)q.x, (float)q.y, (float)q.z, (float)q.w);
        if (j == 3) // (phoneAuroraRest has seen that it is there and its zoom the same; its age: aurora_fill.comp)
            continue;
        pc.tanOld[j] = e->tanY;
        // What the way worked out for one height leaves over: a third of it (the light stands between 100 and 400 km), all of
        // what the even speed misses, and the rays' own drift (a texel in 10 s).
        const glm::dvec3 went = toCam * (now.at - e->at) * 0.001;
        const double off = (0.3 * glm::length(went) + glm::length(went - vel * (j + lead))) / 200.0 / pxAngle;
        const double aged = 0.1 * std::abs(now.simS - e->simS);
        pc.err2[j] = (float)std::min(off * off + aged * aged, 1e8);
    }
    pc.vel = glm::vec4(glm::vec3(vel), (float)(glm::length(now.at) * 0.001));
    pc.up = glm::vec4(glm::vec3(toCam * glm::normalize(now.at)), (float)((newest + 1u) & 3u) + (rest ? 4.0f : 0.0f));

    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.fill);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.layout, 0, 1, &a.set, 0, nullptr);
    vkCmdPushConstants(cmd, a.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
}
