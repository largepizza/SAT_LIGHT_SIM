// A phone's thunderstorms (web/MOBILE.md "The storms"): the simulation's own towers and anvils (updateStorms), the largest in view, as
// solids in a pass of their own before the clouds' march (phone_cloud_storm.comp), which lays them into its picture (PHONE_STORMS).
// Off: nothing here exists, and the clouds take their own march.
#include "SatelliteSim.h"
#include "../Phone.h"
#include "../Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp
#else
static int vkwReady(VkPipeline p) { return p != VK_NULL_HANDLE; }
#endif

namespace
{
constexpr double kR = 6371000.0;
constexpr int kMax = 16, kFlashes = 4; // include/phone_storms.glsl
constexpr uint32_t kRaysASubmit = 7000; // (all of the picture in four: some 3 ms each on an S22)
constexpr VkShaderStageFlags CS = VK_SHADER_STAGE_COMPUTE_BIT;
constexpr VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
struct StormUbo // include/phone_storms.glsl PhoneStorms
{
    glm::ivec4 n;
    glm::vec4 rect, k, light, ta[kMax], tb[kMax], tc[kMax], td[kMax], te[kMax], sa[kMax], sb[kMax], sc[kMax], sd[kMax], fl[kFlashes];
};
double unit(uint32_t h) { return (double)(h & 0xFFFFFFu) / 16777216.0; }
uint32_t mix32(uint32_t k)
{
    k ^= k >> 16, k *= 0x85ebca6bu, k ^= k >> 13, k *= 0xc2b2ae35u;
    return k ^ (k >> 16);
}
double wall() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
} // namespace

bool SatelliteSim::phoneStormsWanted() const { return phoneProtoWeather && phoneCloudsWanted(); }

void SatelliteSim::createPhoneStorms(VulkanContext &ctx)
{
    using S = PhoneStorms;
    PhoneStorms &s = phoneStorms_;
    VkDevice dev = ctx.device;
    const std::pair<uint32_t, VkDescriptorType> kBind[2][17] = {
        {{0, UBO}, {4, TEX}, {5, TEX}, {7, TEX}, {8, SSBO}, {9, IMG}, {10, IMG}, {11, UBO}, {13, UBO}},
        {{0, UBO}, {1, TEX}, {2, TEX}, {3, TEX}, {4, TEX}, {5, TEX}, {6, TEX}, {7, TEX}, {8, SSBO}, {9, IMG}, {10, IMG}, {11, UBO}, {12, TEX}, {13, UBO}, {14, TEX}, {15, TEX}, {16, TEX}}};
    const uint32_t kCount[2] = {9, 17};
    const VkDescriptorPoolSize ps[4] = {{UBO, 12}, {SSBO, 2}, {TEX, 24}, {IMG, 4}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 5, pi.poolSizeCount = 4, pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &s.pool);
    static const char *const kSpv[2] = {"shaders/phone_cloud_storm.comp.spv", "shaders/phone_cloud_march_storms.comp.spv"};
    const auto newSet = [&](int p, VkDescriptorSet &out) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = s.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &s.sl[p];
        if (vkAllocateDescriptorSets(dev, &ai, &out) != VK_SUCCESS)
            throw std::runtime_error("phone storms: no descriptor set");
    };
    for (int p = 0; p < 2; ++p)
    {
        VkDescriptorSetLayoutBinding b[17];
        for (uint32_t i = 0; i < kCount[p]; ++i)
            b[i] = {kBind[p][i].first, kBind[p][i].second, 1, CS, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = kCount[p], li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &s.sl[p]);
        newSet(p, s.set[p]);
        const VkPushConstantRange pr{CS, 0, 16};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1, pl.pSetLayouts = &s.sl[p], pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
        vkCreatePipelineLayout(dev, &pl, nullptr, &s.pl[p]);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader(kSpv[p]), "main", nullptr};
        ci.layout = s.pl[p];
        if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &s.pipe[p]) != VK_SUCCESS)
            throw std::runtime_error(std::string("phone storms: no pipeline ") + kSpv[p]);
        vkDestroyShaderModule(dev, ci.stage.module, nullptr);
    }
    // The lightning's draw: the joined clouds, where they are, the flashes.
    {
        const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
        const VkDescriptorSetLayoutBinding b[4] = {{0, TEX, 1, fs, nullptr}, {1, TEX, 1, fs, nullptr}, {2, UBO, 1, fs, nullptr}, {3, UBO, 1, fs, nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 4, li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &s.sl[S::Flash]);
        const VkPushConstantRange pr{fs, 0, 8};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1, pl.pSetLayouts = &s.sl[S::Flash], pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
        vkCreatePipelineLayout(dev, &pl, nullptr, &s.pl[S::Flash]);
        newSet(S::Flash, s.set[2]), newSet(S::Flash, s.set[3]);
    }
    // All of it from high up, over the clouds' own flat layer.
    {
        const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
        const VkDescriptorSetLayoutBinding b[5] = {{0, UBO, 1, fs | VK_SHADER_STAGE_VERTEX_BIT, nullptr}, {1, TEX, 1, fs, nullptr}, {2, TEX, 1, fs, nullptr}, {3, TEX, 1, fs, nullptr}, {4, UBO, 1, fs, nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 5, li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &s.sl[S::Far]);
        const VkPushConstantRange pr{fs, 0, 16};
        const VkDescriptorSetLayout sets[2] = {s.sl[S::Far], phoneClouds_.mapLayout};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 2, pl.pSetLayouts = sets, pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pr;
        vkCreatePipelineLayout(dev, &pl, nullptr, &s.pl[S::Far]);
        newSet(S::Far, s.set[4]);
    }
    ctx.createBuffer(sizeof(StormUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, s.ubo, s.uboMem);
    s.made = true;
    Log::line("phone storms: on");
}

void SatelliteSim::destroyPhoneStorms(VkDevice device)
{
    PhoneStorms &s = phoneStorms_;
    if (!s.made)
        return;
    for (int i = 0; i < 2; ++i)
    {
        vkDestroyImageView(device, s.view[i], nullptr);
        vkDestroyImage(device, s.img[i], nullptr);
        vmaFreeMem(device, s.mem[i], nullptr);
    }
    for (int i = 0; i < PhoneStorms::kPasses; ++i)
    {
        vkDestroyPipeline(device, s.pipe[i], nullptr);
        vkDestroyPipelineLayout(device, s.pl[i], nullptr);
        vkDestroyDescriptorSetLayout(device, s.sl[i], nullptr);
    }
    vkDestroyDescriptorPool(device, s.pool, nullptr);
    vkDestroyBuffer(device, s.ubo, nullptr);
    vmaFreeMem(device, s.uboMem, nullptr);
    s = PhoneStorms{};
    Log::line("phone storms: off");
}

// At the start of a frame, after the clouds' own (phoneCloudsTick).
void SatelliteSim::phoneStormsTick(VulkanContext &ctx)
{
    PhoneStorms &s = phoneStorms_;
    const PhoneClouds &c = phoneClouds_;
    if (!phoneStormsWanted() || !c.made)
    {
        if (s.made && !(phoneProtoWeather && c.made)) // (an HQ picture: they wait with the clouds)
            ctx.drainFrames(), destroyPhoneStorms(ctx.device);
        return;
    }
    if (!s.made)
    {
        if (!phoneOpen(kPhWeather))
            return;
        ctx.drainFrames();
        createPhoneStorms(ctx);
    }
    if (s.targets == c.targets)
        return;
    ctx.drainFrames();
    s.targets = c.targets;
    if (s.w != c.w || s.h != c.h)
    {
        s.w = c.w, s.h = c.h;
        for (int i = 0; i < 2; ++i)
        {
            vkDestroyImageView(ctx.device, s.view[i], nullptr);
            vkDestroyImage(ctx.device, s.img[i], nullptr);
            vmaFreeMem(ctx.device, s.mem[i], nullptr);
            ctx.createImage(s.w, s.h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, s.img[i], s.mem[i]);
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = s.img[i], vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView(ctx.device, &vi, nullptr, &s.view[i]);
        }
        s.fresh = true;
    }
    if (s.screen.width != c.screen.width || s.screen.height != c.screen.height || !s.pipe[PhoneStorms::Flash])
    {
        s.screen = c.screen;
        for (int p : {PhoneStorms::Flash, PhoneStorms::Far, PhoneStorms::FarFlash})
            vkDestroyPipeline(ctx.device, s.pipe[p], nullptr), s.pipe[p] = VK_NULL_HANDLE;
        s.pipe[PhoneStorms::Flash] = phoneOverlay(ctx, "shaders/phone_storm_flash.frag.spv", s.pl[PhoneStorms::Flash], VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR);
        s.pipe[PhoneStorms::Far] = phoneOverlay(ctx, "shaders/phone_storm_far.frag.spv", s.pl[PhoneStorms::Far], VK_BLEND_FACTOR_SRC_ALPHA, "shaders/phone_storm_far.vert.spv", c.farPass, {c.fw, c.fh});
        s.pipe[PhoneStorms::FarFlash] = phoneOverlay(ctx, "shaders/phone_storm_far.frag.spv", s.pl[PhoneStorms::Far], VK_BLEND_FACTOR_SRC_ALPHA, "shaders/phone_storm_far.vert.spv");
    }
    using P = PhoneClouds;
    std::vector<VkWriteDescriptorSet> w;
    std::vector<VkDescriptorImageInfo> ii;
    std::vector<VkDescriptorBufferInfo> bi;
    w.reserve(48), ii.reserve(48), bi.reserve(24); // (the writes point into them)
    const auto image = [&](int p, uint32_t b, VkDescriptorType t, VkImageView v, VkSampler smp = VK_NULL_HANDLE, VkImageLayout l = VK_IMAGE_LAYOUT_GENERAL) {
        ii.push_back({t == IMG ? VK_NULL_HANDLE : smp ? smp : c.sampler, v, l});
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.set[p], b, 0, 1, t, &ii.back(), nullptr, nullptr});
    };
    const auto buffer = [&](int p, uint32_t b, VkDescriptorType t, VkBuffer buf, VkDeviceSize n) {
        bi.push_back({buf, 0, n});
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s.set[p], b, 0, 1, t, nullptr, &bi.back(), nullptr});
    };
    for (int p = 0; p < 2; ++p)
    {
        buffer(p, 0, UBO, c.ubo, VK_WHOLE_SIZE);
        image(p, 4, TEX, cv2ShapeBillowView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        image(p, 5, TEX, c.img[P::LutImg].view);
        image(p, 7, TEX, sceneDepthView, sceneDepthSampler);
        buffer(p, 8, SSBO, cv2BlueNoiseBuf, VK_WHOLE_SIZE);
        image(p, 9, IMG, p ? c.img[P::NewA].view : s.view[0]), image(p, 10, IMG, p ? c.img[P::NewB].view : s.view[1]);
        buffer(p, 11, UBO, cv2ParamsBuf, sizeof(GpuCloudV2Params));
        buffer(p, 13, UBO, s.ubo, sizeof(StormUbo));
    }
    image(1, 1, TEX, c.img[P::Col].view), image(1, 2, TEX, c.img[P::Light].view), image(1, 3, TEX, c.img[P::Up].view);
    image(1, 6, TEX, potatoSkyView, potatoSkySampler);
    image(1, 12, TEX, cv2MesoView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image(1, 16, TEX, phoneWx_.view ? phoneWx_.view : cv2WeatherView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image(1, 14, TEX, s.view[0]), image(1, 15, TEX, s.view[1]);
    buffer(4, 0, UBO, s.ubo, sizeof(StormUbo)), image(4, 1, TEX, c.img[P::LutImg].view), image(4, 2, TEX, potatoSkyView, potatoSkySampler);
    image(4, 3, TEX, cv2ShapeBillowView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), buffer(4, 4, UBO, cv2ParamsBuf, sizeof(GpuCloudV2Params));
    for (int k = 0; k < 2; ++k)
    {
        image(2 + k, 0, TEX, c.img[P::HistA0 + k].view), image(2 + k, 1, TEX, c.img[P::HistB0 + k].view);
        buffer(2 + k, 2, UBO, c.ubo, VK_WHOLE_SIZE), buffer(2 + k, 3, UBO, s.ubo, sizeof(StormUbo));
    }
    vkUpdateDescriptorSets(ctx.device, (uint32_t)w.size(), w.data(), 0, nullptr);
}

// The storms of this frame: which, where, how large in the picture, and their lightning. True: the march takes them in. DE: ENU at the eye -> the
// frame the storms live in; eyeH the eye over the sea; view: right, up, forward (ENU); tan its half angles; sunUp the sine of the Sun's elevation.
bool SatelliteSim::recordPhoneStormsPlan(VkCommandBuffer cmd, const glm::dmat3 &DE, double eyeH, const glm::dmat3 &view, const glm::dvec2 &tan, double sunUp)
{
    PhoneStorms &s = phoneStorms_;
    s.rect = glm::ivec4(0), s.n = glm::ivec3(0);
    if (!phoneStormsWanted() || !s.made || !s.view[0] || !vkwReady(s.pipe[0]) || !vkwReady(s.pipe[1]))
    {
        s.share = 0.0f;
        return false;
    }
    const glm::dmat3 toE = glm::transpose(DE);
    const glm::dvec3 eye(0.0, 0.0, eyeH);
    const double topMax = (cv2Types[4].alt.x + (cv2Types[4].alt.y - cv2Types[4].alt.x) * 1.35), sight = std::sqrt(2.0 * kR * eyeH) + std::sqrt(2.0 * kR * topMax);
    const auto place = [&](const glm::dvec3 &d, glm::dvec3 &up) { // (the point of the sea below it)
        up = toE * glm::normalize(d);
        return up * kR - glm::dvec3(0.0, 0.0, kR);
    };
    const auto tropo = [&](const glm::dvec3 &d) { return 1.35 + (0.8 - 1.35) * glm::smoothstep(15.0, 65.0, glm::degrees(std::abs(std::asin(std::clamp(d.z, -1.0, 1.0))))); };
    struct Pick { float score; uint32_t i; };
    // What the eye looks at first: a cyclone's twenty towers behind it took every place. By how far a sphere lies beside or over the picture, over some 15 degrees: turning fades them, none jumps.
    const auto seen = [&](const glm::dvec3 &c, double r) {
        const glm::dvec3 q = glm::transpose(view) * (c - eye);
        const double l = glm::length(q);
        if (l < 2.0 * r)
            return 1.0;
        const double out = std::max(std::atan2(std::abs(q.x), q.z) - std::atan(tan.x), std::atan2(std::abs(q.y), q.z) - std::atan(tan.y));
        return 1.0 - 0.8 * glm::smoothstep(0.0, 0.25, out - std::asin(r / l));
    };
    // The largest from here; the last few hundredths of the scale fade, so that none comes or goes at once (a quarter of it hid a whole line of equal ones).
    const auto best = [&](std::vector<Pick> &v) {
        const size_t n = std::min(v.size(), (size_t)kMax + 1);
        std::partial_sort(v.begin(), v.begin() + (ptrdiff_t)n, v.end(), [](const Pick &a, const Pick &b) { return a.score > b.score; });
        const float cut = v.size() > (size_t)kMax ? v[kMax].score : 0.0f;
        v.resize(std::min(v.size(), (size_t)kMax));
        for (Pick &p : v)
            p.score = cut > 0.0f ? std::clamp((p.score / cut - 1.0f) / 0.06f, 0.0f, 1.0f) : 1.0f;
    };
    StormUbo u{};
    s.share = std::min(s.share + 0.05f, 1.0f), s.rainKm = 1e4f;

    std::vector<Pick> v;
    const uint32_t nT = (uint32_t)std::min(stormTowers.size(), stormGpuTowers.size());
    const double Rb = std::clamp((double)cv2CbRadiusKm, 1.0, 20.0) * 1000.0, flare = std::clamp((double)cv2CbFlare, 0.5, 3.0);
    for (uint32_t i = 0; i < nT; ++i)
    {
        const wx::Tower &t = stormTowers[i];
        if (t.strength < 0.12f)
            break; // (the strongest first)
        glm::dvec3 up;
        const glm::dvec3 at = place(t.dir, up);
        const double d = glm::length(at - eye), R = Rb * (0.7 + 0.6 * t.size) * (0.75 + 0.25 * t.role);
        if (d < sight + R)
            v.push_back({(float)(R * glm::smoothstep(0.1f, 0.5f, t.strength) * (0.4 + 0.6 * t.role) / std::max(d, R) * seen(at, R + 10000.0)), i});
    }
    best(v);
    // The furthest first: from high up they are drawn over one another in this order.
    const auto away = [&](const Pick &p) { glm::dvec3 up; return glm::length(place(stormTowers[p.i].dir, up) - eye); };
    std::sort(v.begin(), v.end(), [&](const Pick &a, const Pick &b) { return away(a) > away(b); });
    struct Box { double lo[2] = {1e9, 1e9}, hi[2] = {-1e9, -1e9}; } box;
    const auto see = [&](const glm::dvec3 &c, double r) { // the part of the picture a sphere can be in
        const glm::dvec3 q = glm::transpose(view) * (c - eye);
        if (q.z < -r || glm::length(q) > sight + r + 200000.0)
            return;
        for (int a = 0; a < 2; ++a)
        {
            double lo = -1.0, hi = 1.0;
            if (q.z - r > 0.05 * r)
            {
                lo = std::min((q[a] - r) / (q.z - r), (q[a] - r) / (q.z + r)) / tan[a], hi = std::max((q[a] + r) / (q.z - r), (q[a] + r) / (q.z + r)) / tan[a];
                if (hi < -1.0 || lo > 1.0)
                    return;
            }
            box.lo[a] = std::min(box.lo[a], lo), box.hi[a] = std::max(box.hi[a], hi); // (one axis of a sphere beside the picture: a little too large, no harm)
        }
    };
    struct Spark { double i; glm::vec4 at; };
    std::vector<Spark> sparks;
    const double now = wall();
    s.clock += timePaused ? 0.0 : std::clamp(now - s.last, 0.0, 0.25), s.last = now;
    double topNow = 0.0;
    for (const Pick &p : v)
    {
        const wx::Tower &t = stormTowers[p.i];
        const GpuStormTower &g = stormGpuTowers[p.i];
        const double anvilK = g.c.z - 8.0 * std::floor(g.c.z * 0.125), driftK = g.c.w - 4.0 * std::floor(g.c.w * 0.25), cap = 1.0 - std::floor(g.c.w * 0.25) * 0.001; // cv2_storms.glsl
        const double hK = std::min((double)glm::smoothstep(0.02f, 0.6f, t.strength), cap) * t.role;
        if (hK < 0.2)
            continue;
        glm::dvec3 up;
        const glm::dvec3 foot = place(t.dir, up), wind = glm::normalize(toE * glm::dvec3(t.shear));
        const double lid = cv2Types[4].alt.x + (cv2Types[4].alt.y - cv2Types[4].alt.x) * tropo(t.dir) - 250.0;
        const double a = cloudDriftPhase(), ex = t.dir.x * std::cos(a) + t.dir.y * std::sin(a), ey = -t.dir.x * std::sin(a) + t.dir.y * std::cos(a);
        const double ground = std::max(0.0f, cpuTerrainHeightM((float)glm::degrees(std::asin(std::clamp(t.dir.z, -1.0, 1.0))), (float)glm::degrees(std::atan2(ey, ex))));
        const double base = cv2Types[4].alt.x + 0.9 * std::min(ground, 3500.0), top = base + std::max(lid - 300.0 - base, 1500.0) * hK, full = glm::smoothstep(0.8, 1.0, hK);
        const double Rc = Rb * (0.7 + 0.6 * t.size) * (0.8 + 0.2 * glm::smoothstep(0.1f, 0.6f, t.strength)) * (0.75 + 0.25 * t.role), fl = glm::smoothstep(0.1f, 0.35f, t.strength) * full;
        const double head = Rc * std::clamp(flare * anvilK, 0.7, 1.15), drift = cv2CbHeadDriftKm * 1000.0 * driftK;
        const double w = p.score * s.share, rain = glm::smoothstep(0.8, 1.0, (double)glm::smoothstep(0.02f, 0.6f, t.strength) * t.role) * glm::smoothstep(0.1f, 0.5f, t.strength);
        const double r = std::sqrt(std::pow(1.3 * std::max(Rc, head * fl) + 2800.0 + 0.5 * drift * fl, 2.0) + 0.25 * top * top) + 300.0;
        const int k = u.n.x++;
        u.ta[k] = glm::vec4(glm::vec3(foot), (float)Rc), u.tb[k] = glm::vec4(glm::vec3(up), (float)base), u.tc[k] = glm::vec4(glm::vec3(wind), (float)top);
        u.td[k] = glm::vec4((float)fl, (float)head, (float)drift, (float)r), u.te[k] = glm::vec4((float)(rain * w), (float)(w * w), (float)(0.5 * top), (float)(t.seed % 1021u) / 510.0f - 1.0f);
        if (const double away = glm::length(foot - glm::dvec3(eye.x, eye.y, 0.0)); rain * w > 0.05 && away < s.rainKm * 1000.0)
            s.rainKm = (float)(away * 0.001), s.rainAt = {(float)glm::degrees(std::asin(std::clamp(t.dir.z, -1.0, 1.0))), (float)glm::degrees(std::atan2(ey, ex)), (float)(rain * w)};
        topNow = std::max(topNow, top);
        see(foot + up * (0.5 * top) + wind * (0.5 * drift * fl), r);
        // Its lightning, on a clock of its own: as often a real minute as the desktop's a minute of sim time (cloud_v2_lightning.comp kCv2KindRate), a few strokes each.
        static const double kRate[8] = {1.0, 2.0, 12.0, 3.0, 3.0, 0.35, 1.0, 1.0};
        const double rate = (double)cv2LightningRate * kRate[(int)t.kind & 7] * rain;
        if (timePaused || rate < 0.05)
            continue;
        const double slot = 60.0 / rate, x = s.clock / slot + unit(mix32(t.seed));
        const uint32_t h = mix32(t.seed ^ (uint32_t)(int64_t)std::floor(x) * 0x9E3779B9u);
        const double at = (x - std::floor(x)) * slot - unit(mix32(h ^ 1u)) * std::max(slot - 0.8, 0.0);
        double lit = 0.0;
        for (int j = 0, n = 1 + (int)(h % 3u); j < n; ++j)
            if (const double q = at - 0.14 * j - 0.06 * unit(mix32(h ^ (uint32_t)(16 + j))) * j; q >= 0.0)
                lit = std::max(lit, std::exp(-q / 0.11) * (j ? 0.4 + 0.6 * unit(mix32(h ^ (uint32_t)(32 + j))) : 1.0));
        if (lit < 0.02)
            continue;
        // (on the side the eye is on: what flashes behind twenty kilometres of cloud is not seen)
        const double az = 2.6 * (unit(mix32(h ^ 2u)) - 0.5), out = Rc * (0.5 + 0.4 * unit(mix32(h ^ 3u))), z = base + (top - base) * (0.15 + 0.6 * unit(mix32(h ^ 4u)));
        const glm::dvec3 side = glm::normalize(glm::cross(up, eye - foot)), toUs = glm::cross(side, up), where = foot + up * z + (toUs * std::cos(az) + side * std::sin(az)) * out;
        {
            const double a0 = cloudDriftPhase(); // (the storms' frame drifts over the Earth's)
            const glm::dvec3 q = DE * (where + glm::dvec3(0.0, 0.0, kR));
            phoneThunder(h, glm::dvec3(q.x * std::cos(a0) + q.y * std::sin(a0), -q.x * std::sin(a0) + q.y * std::cos(a0), q.z), kR + ground);
        }
        sparks.push_back({lit * w / std::max(glm::length(where - eye), 5000.0), glm::vec4(glm::vec3(where), (float)(lit * w))});
    }
    std::sort(sparks.begin(), sparks.end(), [](const Spark &a, const Spark &b) { return a.i > b.i; });
    for (size_t i = 0; i < std::min(sparks.size(), (size_t)kFlashes); ++i)
        u.fl[u.n.z++] = sparks[i].at;

    u.k = glm::vec4(cv2Types[4].shape.x * cv2Density * std::max(cv2CbColumns, 0.2f), 0.01f * std::max(cv2Anvil, 0.05f), 2.0e-3f * std::max(cv2RainAmount, 0.0f), 0.0f);
    s.deepest = 0.0f;
    v.clear();
    for (uint32_t i = 0; i < (uint32_t)stormShields.size(); ++i)
    {
        const wx::Shield &t = stormShields[i];
        if (t.strength < 0.05f)
            continue;
        glm::dvec3 up;
        const glm::dvec3 at = place(glm::normalize(t.a + t.b), up);
        const double R = std::max(t.rA, t.rB), d = glm::length(at - eye);
        if (d < sight + R)
            v.push_back({(float)(R * t.strength / std::max(d, R) * seen(at, R + 0.5 * glm::length(t.a - t.b) * kR)), i});
    }
    best(v);
    for (const Pick &p : v)
    {
        const wx::Shield &t = stormShields[p.i];
        glm::dvec3 up, upB;
        const glm::dvec3 a = place(t.a, up), b0 = place(t.b, upB) - a, b = b0 - up * glm::dot(b0, up);
        const double top = cv2Types[4].alt.x + (cv2Types[4].alt.y - cv2Types[4].alt.x) * tropo(t.a) - 250.0, R = std::max(t.rA, t.rB);
        const double thick = std::clamp((double)cv2AnvilThickKm * 1000.0 + (double)cv2AnvilHangKm * 600.0, 600.0, 2500.0) * std::max((double)t.thick, 0.2);
        // As the desktop's (cv2AnvilSigmaP): thin ice of "Anvil thickness" over the whole of it, the low clouds seen through it. (The sheet drawn is thicker than
        // that, for its rays' steps, and as much thinner in its substance.) The desktop's plate of the storm's own cloud inside it hardly shows from over it: as a second sheet it was a white slab.
        const double depth = 0.0085 * std::max((double)cv2Anvil, 0.05) * std::pow(glm::smoothstep(0.05, 0.6, (double)t.strength), 2.0) * 1000.0 * (double)cv2AnvilThickKm * t.strength * t.thick * (1.0 - 0.5 * t.age01);
        if (cv2Anvil <= 0.0f || depth < 0.03)
            continue;
        s.deepest = std::max(s.deepest, (float)depth);
        const int k = u.n.y++;
        u.sa[k] = glm::vec4(glm::vec3(a), (float)t.rA), u.sb[k] = glm::vec4(glm::vec3(b), (float)t.rB), u.sc[k] = glm::vec4(glm::vec3(up), (float)top);
        u.sd[k] = glm::vec4((float)thick, (float)(depth / (thick * u.k.y)) * p.score * s.share, t.age01, t.eyeR);
        topNow = std::max(topNow, top);
        see(a + 0.5 * b + up * top, 0.5 * glm::length(b) + 1.55 * R);
    }
    s.n = glm::ivec3(u.n);
    if (u.n.x + u.n.y == 0)
        return false;
    u.k.w = (float)topNow;
    u.light.x = 1.5f * (1.0f - 0.92f * (float)glm::smoothstep(-0.17, 0.05, sunUp));
    if (box.lo[0] < 1.0 && box.lo[1] < 1.0 && box.hi[0] > -1.0 && box.hi[1] > -1.0)
    {
        const auto px = [](double x, uint32_t n, int up) { return std::clamp((int)std::floor((x * 0.5 + 0.5) * n) + up, 0, (int)n); };
        s.rect = glm::ivec4(px(box.lo[0], s.w, -1) & ~31, px(-box.hi[1], s.h, -1) & ~7, px(box.hi[0], s.w, 2), px(-box.lo[1], s.h, 2));
    }
    u.rect = glm::vec4(s.rect);
    vkCmdUpdateBuffer(cmd, s.ubo, 0, sizeof(u), &u);
    return true;
}

// Their rays, a few rows a submit. part: the march's (one texel in so many).
void SatelliteSim::recordPhoneStorms(VkCommandBuffer cmd, VulkanContext &ctx, uint32_t part)
{
    PhoneStorms &s = phoneStorms_;
    s.submits = 0;
    if (s.fresh)
        for (int i = 0; i < 2; ++i)
            ctx.imageBarrier(cmd, s.img[i], 0, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    s.fresh = false;
    const glm::ivec4 r = s.rect;
    if (r.z <= r.x || r.w <= r.y)
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipe[0]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pl[0], 0, 1, &s.set[0], 0, nullptr);
    const uint32_t across = ((uint32_t)(r.z - r.x) / part + 8) / 8, down = (uint32_t)(r.w - r.y + 7) / 8, band = std::max(1u, kRaysASubmit / (across * 64));
    for (uint32_t y = 0; y < down; y += band, ++s.submits)
    {
        const glm::ivec4 at(r.x / (int)part, r.y + (int)(y * 8), 0, 0);
        vkCmdPushConstants(cmd, s.pl[0], CS, 0, 16, &at);
        vkCmdDispatch(cmd, across, std::min(band, down - y), 1);
        phoneSkyCut(cmd);
    }
}

// In the main pass, after the clouds' draw.
void SatelliteSim::drawPhoneStorms(VkCommandBuffer cmd, const VulkanContext &ctx)
{
    PhoneStorms &s = phoneStorms_;
    if (!s.made || s.n.z == 0 || !vkwReady(s.pipe[PhoneStorms::Flash]))
        return;
    const float pc[2] = {1.0f / (float)ctx.swapExtent.width, 1.0f / (float)ctx.swapExtent.height};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pipe[PhoneStorms::Flash]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pl[PhoneStorms::Flash], 0, 1, &s.set[2 + phoneClouds_.cur], 0, nullptr);
    vkCmdPushConstants(cmd, s.pl[PhoneStorms::Flash], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

nlohmann::json SatelliteSim::phoneStormsJson() const
{
    const PhoneStorms &s = phoneStorms_;
    return {{"wanted", phoneStormsWanted()}, {"made", s.made}, {"towers", s.n.x}, {"anvils", s.n.y}, {"anvil_depth", s.deepest}, {"flashes", s.n.z}, {"submits", s.submits}, {"rain_nearest", s.rainKm < 1e4f ? nlohmann::json{{"lat", s.rainAt.x}, {"lon", s.rainAt.y}, {"rate", s.rainAt.z}, {"km", s.rainKm}} : nlohmann::json{}},
            {"rect", {s.rect.x, s.rect.y, s.rect.z, s.rect.w}}, {"mb", s.made ? 2.0 * s.w * s.h * 8.0 / 1048576.0 : 0.0}};
}
