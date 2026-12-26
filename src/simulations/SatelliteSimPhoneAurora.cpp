// A phone's aurora and red airglow: the noises their march asks for at every step (cloud_march.comp -DAURORA_TAB), made
// once as a small picture (aurora_tab.comp) and read from it (web/MOBILE.md "Where a frame's time goes").
#include "SatelliteSim.h"

#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace
{
struct AuroraTabPC // aurora_tab.comp
{
    float t, azFreq, colatFreq, driftRate;
    glm::vec4 airOfs;
    int32_t row0, pad[3];
};
constexpr uint32_t kTabW = 512, kTabAuroraH = 256, kTabAirH = 128; // include/aurora_tab.glsl
} // namespace

int SatelliteSim::phoneAuroraWay()
{
    static const int way = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_AURORA"); return e && *e ? std::atoi(e) : 1; }();
    return way;
}

void SatelliteSim::createPhoneAurora(VulkanContext &ctx)
{
    PhoneAuroraTab &a = auroraTab_;
    ctx.createImage(kTabW, kTabAuroraH + kTabAirH, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, a.img, a.mem);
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

    const VkDescriptorSetLayoutBinding lb{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1, dl.pBindings = &lb;
    vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &a.setLayout);
    const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 1, dp.poolSizeCount = 1, dp.pPoolSizes = &ps;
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
    const VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(AuroraTabPC)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1, pl.pSetLayouts = &a.setLayout, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pl, nullptr, &a.layout);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader("shaders/aurora_tab.comp.spv"), "main", nullptr};
    ci.layout = a.layout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &a.pipe) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the aurora table's pipeline");
    vkDestroyShaderModule(ctx.device, ci.stage.module, nullptr);
}

void SatelliteSim::destroyPhoneAurora(VkDevice device)
{
    PhoneAuroraTab &a = auroraTab_;
    vkDestroyPipeline(device, a.pipe, nullptr);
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

// The aurora's edge ripple drifts 0.003 of a noise cell a second, the airglow's patches 4e-5: made again every second and
// every 40 s of the sky's time (or when a setting moves), each a 200th of a cell.
void SatelliteSim::recordAuroraTab(VkCommandBuffer cmd, float waveTime)
{
    PhoneAuroraTab &a = auroraTab_;
    if (!a.pipe)
        return;
    const glm::vec3 freq(auroraCoverageAzFreq, auroraCoverageFreq, auroraCoverageDriftRate);
    if (freq != a.freq)
        a.freq = freq, a.madeAt[0] = -1e30;
    bool any = false;
    for (int k = 0; k < 2; ++k)
    {
        if (std::abs((double)waveTime - a.madeAt[k]) < (k == 0 ? 1.0 : 40.0))
            continue;
        a.madeAt[k] = waveTime;
        const float th = waveTime * (6.28318531f / 86400.0f); // (cloud_march.comp airglowTimeOfs)
        const AuroraTabPC pc{waveTime, freq.x, freq.y, freq.z, 0.6f * glm::vec4(std::cos(th), std::sin(th), 0.5f * std::sin(2.0f * th), 0.0f), k == 0 ? 0 : (int32_t)kTabAuroraH, {}};
        if (!any)
        {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, a.layout, 0, 1, &a.set, 0, nullptr);
        }
        any = true;
        vkCmdPushConstants(cmd, a.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, kTabW / 8, (k == 0 ? kTabAuroraH : kTabAirH) / 8, 1);
    }
    if (any)
    {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
}
