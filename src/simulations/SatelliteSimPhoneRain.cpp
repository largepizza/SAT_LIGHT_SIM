// A phone's rain at the eye (web/MOBILE.md "The rain"): how hard it rains there (phone_rain_probe.comp: one point, from the storms and the
// cloud map the phone draws), the streaks it draws from that at once (phone_rain.vert) and what the sound, the wind and the thunder take from it.
#include "SatelliteSim.h"
#include "../Phone.h"
#include "../Log.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp
#else
static int vkwReady(VkPipeline p) { return p != VK_NULL_HANDLE; }
#endif

namespace
{
constexpr VkDeviceSize kBytes = 48, kStormBytes = 16 * 1024; // phone_rain_probe.comp RainOut; no storms: their place, empty (no less than PhoneStorms)
constexpr VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
constexpr VkShaderStageFlags CS = VK_SHADER_STAGE_COMPUTE_BIT, VS = VK_SHADER_STAGE_VERTEX_BIT;
constexpr double kTop = 6000.0; // over it nothing falls on the eye (rain_particles too)
constexpr float kDrops = 3500.0f; // in a box
constexpr int kBoxes = 4;         // 16 m
double unit(uint32_t h) { return (double)(h & 0xFFFFFFu) / 16777216.0; }
uint32_t mix32(uint32_t k)
{
    k ^= k >> 16, k *= 0x85ebca6bu, k ^= k >> 13, k *= 0xc2b2ae35u;
    return k ^ (k >> 16);
}
} // namespace

// At the start of a frame, after the clouds and the storms have theirs.
void SatelliteSim::phoneRainTick(VulkanContext &ctx)
{
    PhoneRain &r = phoneRain_;
    if (!phoneClouds_.made)
        return;
    VkDevice dev = ctx.device;
    if (!r.made && phoneProtoWeather && !phoneOpen(kPhWeather)) // (its pipelines come with the storms')
        return;
    if (!r.made)
    {
        VkDescriptorSetLayoutBinding b[7];
        for (uint32_t i = 0; i < 7; ++i)
            b[i] = {i, i == 0 || i == 5 ? UBO : i == 6 ? SSBO : TEX, 1, CS, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 7, li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &r.sl[0]);
        for (uint32_t i = 0; i < 3; ++i)
            b[i] = {i, UBO, 1, VS, nullptr};
        li.bindingCount = 3;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &r.sl[1]);
        const VkDescriptorPoolSize ps[3] = {{UBO, 5}, {SSBO, 1}, {TEX, 4}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 2, pi.poolSizeCount = 3, pi.pPoolSizes = ps;
        vkCreateDescriptorPool(dev, &pi, nullptr, &r.pool);
        for (int p = 0; p < 2; ++p)
        {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = r.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &r.sl[p];
            if (vkAllocateDescriptorSets(dev, &ai, &r.set[p]) != VK_SUCCESS)
                throw std::runtime_error("phone rain: no descriptor set");
            const VkPushConstantRange pr{p ? VS : CS, 0, p ? (uint32_t)sizeof(RainDrawPC) : 16u};
            const VkDescriptorSetLayout sets[2] = {p ? r.sl[1] : cv2MarchDescLayout, r.sl[0]};
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = p ? 1u : 2u, pl.pSetLayouts = sets, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
            vkCreatePipelineLayout(dev, &pl, nullptr, &r.pl[p]);
        }
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader("shaders/phone_rain_probe.comp.spv"), "main", nullptr};
        ci.layout = r.pl[0];
        if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &r.pipe[0]) != VK_SUCCESS)
            throw std::runtime_error("phone rain: no pipeline");
        vkDestroyShaderModule(dev, ci.stage.module, nullptr);
        ctx.createBuffer(kBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, r.buf, r.mem);
        ctx.createBuffer(kStormBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, r.empty, r.emptyMem);
        if (phoneRainRb_ < 0)
            phoneRainRb_ = ctx.readbackCreate(kBytes, (void **)&phoneRainBack_, "phoneRain");
        r.made = true, r.targets = ~0u;
    }
    if (r.screen.width != ctx.swapExtent.width || r.screen.height != ctx.swapExtent.height)
    {
        if (r.pipe[1])
            ctx.drainFrames(), vkDestroyPipeline(dev, r.pipe[1], nullptr);
        r.screen = ctx.swapExtent;
        r.pipe[1] = phoneOverlay(ctx, "shaders/phone_rain.frag.spv", r.pl[1], VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, "shaders/phone_rain.vert.spv", VK_NULL_HANDLE, {}, true);
    }
    const VkBuffer storms = phoneStorms_.made ? phoneStorms_.ubo : r.empty;
    if (r.targets != phoneClouds_.targets || r.storms != storms)
    {
        ctx.drainFrames();
        using P = PhoneClouds;
        const PhoneClouds &c = phoneClouds_;
        const VkDescriptorBufferInfo bi[6] = {{c.ubo, 0, VK_WHOLE_SIZE}, {storms, 0, VK_WHOLE_SIZE}, {r.buf, 0, kBytes}, {cv2ParamsBuf, 0, sizeof(GpuCloudV2Params)}, {r.buf, 0, kBytes}, {c.ubo, 0, VK_WHOLE_SIZE}};
        const int kImg[4] = {P::Col, P::Light, P::Up, P::LutImg};
        VkDescriptorImageInfo ii[4];
        VkWriteDescriptorSet w[10];
        for (uint32_t i = 0; i < 4; ++i)
            ii[i] = {c.sampler, c.img[kImg[i]].view, VK_IMAGE_LAYOUT_GENERAL}, w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, r.set[0], 1 + i, 0, 1, TEX, &ii[i], nullptr, nullptr};
        const uint32_t at[6] = {0, 5, 6, 0, 1, 2};
        for (uint32_t i = 0; i < 6; ++i)
            w[4 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, r.set[i / 3], at[i], 0, 1, i == 2 ? SSBO : UBO, nullptr, &bi[i], nullptr};
        vkUpdateDescriptorSets(dev, 10, w, 0, nullptr);
        r.targets = c.targets, r.storms = storms;
    }
    // What the last frame of this slot found (one or two frames ago); a frame without a probe is a frame without rain.
    const auto ok = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
    const bool ran = r.ran[ctx.frameSlot] && phoneRainBack_;
    r.ran[ctx.frameSlot] = false;
    r.rate = ran ? ok(phoneRainBack_[0]) : 0.0f, r.fromStorm = ran ? ok(phoneRainBack_[1]) : 0.0f, r.fromMap = ran ? ok(phoneRainBack_[2]) : 0.0f;
}

void SatelliteSim::destroyPhoneRain(VkDevice device)
{
    PhoneRain &r = phoneRain_;
    if (!r.made)
        return;
    for (int p = 0; p < 2; ++p)
    {
        vkDestroyPipeline(device, r.pipe[p], nullptr);
        vkDestroyPipelineLayout(device, r.pl[p], nullptr);
        vkDestroyDescriptorSetLayout(device, r.sl[p], nullptr);
    }
    vkDestroyDescriptorPool(device, r.pool, nullptr);
    vkDestroyBuffer(device, r.buf, nullptr), vmaFreeMem(device, r.mem, nullptr);
    vkDestroyBuffer(device, r.empty, nullptr), vmaFreeMem(device, r.emptyMem, nullptr);
    r = PhoneRain{};
}

// The probe, in the clouds' part of the frame (their numbers and the storms' are written). storms: this frame has some.
void SatelliteSim::recordPhoneRain(VkCommandBuffer cmd, VulkanContext &ctx, bool storms, double eyeH)
{
    PhoneRain &r = phoneRain_;
    r.shown = false;
    if (!r.made || cv2RainAmount <= 0.0f || eyeH > kTop || !vkwReady(r.pipe[0]) || !ctx.readbackBuffer(phoneRainRb_))
        return;
    // Dry: a look every few frames; the answer of the last one stands meanwhile.
    const bool look = r.rate > 0.0f || !r.known || ++r.age >= 4;
    if (look)
    {
        r.age = 0, r.known = true;
        const VkDescriptorSet s[2] = {cv2MarchDescSet, r.set[0]};
        const float at[4] = {storms ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, r.pipe[0]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, r.pl[0], 0, 2, s, 0, nullptr);
        vkCmdPushConstants(cmd, r.pl[0], CS, 0, sizeof(at), at);
        vkCmdDispatch(cmd, 1, 1, 1);
        const VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    const VkBufferCopy c{0, 0, kBytes};
    vkCmdCopyBuffer(cmd, r.buf, ctx.readbackBuffer(phoneRainRb_), 1, &c);
    r.ran[ctx.frameSlot] = true;
    r.shown = true;
}

// In the main pass, over everything (recordRainParticles). vel: the eye's (the Earth's frame, m/s); agl: its height over the ground.
void SatelliteSim::drawPhoneRain(VkCommandBuffer cmd, const VulkanContext &ctx, const glm::dvec3 &vel, double agl)
{
    PhoneRain &r = phoneRain_;
    if (!r.made || !r.shown || r.rate <= 0.0f || !precipParticles || cv2RainStreaks <= 0.0f || !vkwReady(r.pipe[1]))
        return;
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir)), E = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), N = glm::cross(up, E);
    glm::dvec3 v(glm::dot(vel, E), glm::dot(vel, N), glm::dot(vel, up));
    if (const double sp = glm::length(v); sp > 30.0)
        v *= 30.0 / sp;
    const float n = std::floor(kDrops * std::clamp(cv2RainParticlesK / 16.0f, 0.1f, 2.0f));
    RainDrawPC pc{};
    pc.skyView = camera.viewMatrix();
    pc.fovYRad = glm::radians(camera.fovYDeg);
    pc.screenW = (float)ctx.swapExtent.width, pc.screenH = (float)ctx.swapExtent.height;
    pc.dropLambda = 4.1f * std::pow(std::max(60.0f * std::pow(std::max(r.rate, 1e-3f), 1.5f), 0.5f), -0.21f);
    pc.eyeVel = glm::vec4(glm::vec3(v), std::clamp(cv2RainShutterMs, 1.0f, 100.0f) * 1e-3f);
    pc.params = glm::vec4(n, (float)kBoxes, cv2RainStreaks, (float)std::max(agl, 1.0));
    pc.obsECEFDir = glm::vec4(obsDir, 0.0f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r.pipe[1]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r.pl[1], 0, 1, &r.set[1], 0, nullptr);
    vkCmdPushConstants(cmd, r.pl[1], VS, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 4, (uint32_t)n * kBoxes, 0, 0);
    rainModeLastFrame = 1, rainInstancesLastFrame = (uint32_t)n * kBoxes, rainLevelsLastFrame = kBoxes;
}

// The thunder of a flash of the phone's own (recordPhoneStormsPlan): a channel from where it shone, to the ground or through the cloud, in
// pieces as the desktop's (addThunderSource); the rest - when it arrives and how it rolls - is the sound's own. Once a flash.
void SatelliteSim::phoneThunder(uint32_t id, const glm::dvec3 &at, double groundR)
{
    if (glm::length(at - thunderPrevEye_) > 45000.0 && thunderPrevValid_)
        return;
    for (const ThunderSource &t : thunderSources_)
        if (t.id == id)
            return;
    ThunderSource s;
    s.id = id;
    s.t0 = (double)simDayJ2000 * 86400.0 + simSecInDay;
    s.origin = at;
    const bool cg = (id >> 9) % 3u == 0u; // (one in three comes down)
    s.energy = cg ? 1.0f : 0.6f;
    const glm::dvec3 up = glm::normalize(at), e = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), n = glm::cross(up, e);
    const double az = 6.283185307 * unit(mix32(id ^ 5u)), far = cg ? glm::length(at) - groundR : 3000.0 + 5000.0 * unit(mix32(id ^ 6u));
    const glm::dvec3 along = cg ? -up + 0.35 * (e * std::cos(az) + n * std::sin(az)) : e * std::cos(az) + n * std::sin(az);
    const int k = std::clamp((int)(far / 60.0), 8, 140);
    glm::dvec3 q(0.0), bend(0.0);
    for (int i = 0; i < k; ++i)
    {
        const uint32_t h = mix32(id ^ (uint32_t)(64 + i));
        bend = 0.8 * bend + 0.9 * (e * (unit(h) - 0.5) + n * (unit(mix32(h ^ 1u)) - 0.5) + up * (cg ? 0.0 : unit(mix32(h ^ 2u)) - 0.5));
        const glm::dvec3 d = glm::normalize(along + bend), step = d * (far / k);
        s.pts.push_back(glm::vec4(glm::vec3(q + 0.5 * step), (float)(far / k)));
        s.dirh.push_back(glm::vec4(glm::vec3(d), (float)(0.5 * far / k)));
        q += step;
        s.extentM = std::max(s.extentM, (float)glm::length(q));
    }
    thunderInsertSource(std::move(s), cg ? 1 : 0);
}

nlohmann::json SatelliteSim::phoneRainJson() const
{
    const PhoneRain &r = phoneRain_;
    return {{"made", r.made}, {"looks", r.shown}, {"rate", r.rate}, {"storm", r.fromStorm}, {"map", r.fromMap}, {"drops", rainInstancesLastFrame}, {"temp_c", cv2EyeTempC},
            {"light", phoneRainBack_ && r.shown ? nlohmann::json{phoneRainBack_[4], phoneRainBack_[5], phoneRainBack_[6]} : nlohmann::json{}}, {"thunder", thunderSources_.size()}};
}
