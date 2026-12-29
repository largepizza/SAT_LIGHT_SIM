// A phone's volumetric clouds (web/MOBILE.md "The clouds"): the maps round the eye, baked a piece a frame, the march over them at a
// fifth of the screen, its frames joined, and the draw onto the picture. Off: nothing here exists.
#include "SatelliteSim.h"
#include "../Phone.h"
#include "../Log.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp: made? starts it when nobody has
#else
static int vkwReady(VkPipeline p) { return p != VK_NULL_HANDLE; }
#endif
void cv2NoiseMips(VkCommandBuffer cmd, VkImage img); // SatelliteSimCloudsV2.cpp

namespace
{
constexpr double kR = 6371000.0;
constexpr uint32_t kN = 512, kLevels = 6, kLayers = kLevels + 1; // include/phone_cloud_map.glsl
constexpr uint32_t kNoiseN = 128, kNoiseMips = 8;                // == kCv2NoiseRes, kCv2NoiseMips
constexpr int kNoisePieces = 128;                                // (some 0.7 ms each on an S22 by estimate, four a submit)
constexpr uint32_t kRough = 2;                                   // the noises' level that is made first, by itself (32^3)
constexpr int mapRows(int l) { return l < 3 ? 32 : 8; } // of a level in one submit: the two coarsest read four places a texel
constexpr int mapPieces(int l) { return (int)kN / mapRows(l); }
constexpr double kMarchRays = 54000.0; // a frame
constexpr double kFarTexels = 660000.0; // of the flat layer
constexpr uint32_t kMarchBands = 5;
constexpr VkFormat kHalf = VK_FORMAT_R16G16B16A16_SFLOAT, kByte = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkShaderStageFlags CS = VK_SHADER_STAGE_COMPUTE_BIT;
constexpr VkDescriptorType UBO = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, SSBO = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           TEX = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, IMG = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;

struct CloudUbo // include/phone_cloud_map.glsl PhoneClouds
{
    glm::vec4 lx[6], ly[6], lz[6];
    glm::vec4 eye, camX, camY, camZ, prevX, prevY, prevZ, key, sun, moon, shp[3], size, jit, beta, lay[6], fx, fy, fz, fade, look;
};
struct MapPC { glm::vec4 ax, ay, az, up, at; };
struct ShadePC { glm::vec4 key, at, mid; };
struct NoisePC { int32_t mode, seed, pad[2]; glm::ivec4 at; };
static_assert(sizeof(MapPC) <= 128 && offsetof(GpuCloudV2Params, tone) == 1776); // (phone_cloud_march.comp reads that one alone)

double fractD(double x) { return x - std::floor(x); }
glm::dmat3 rotZ(double a) { return glm::dmat3(std::cos(a), std::sin(a), 0.0, -std::sin(a), std::cos(a), 0.0, 0.0, 0.0, 1.0); }
constexpr int kWhole = (int)kLevels - 1; // the last level holds the whole globe: there is a cloud wherever the eye gets to before the others follow
double texelOf(int l) { return l == kWhole ? 50000.0 : 128.0 * (double)(1u << (2 * l)); }

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags to = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
{
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT};
    if (!(to & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT))
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
}
} // namespace

bool SatelliteSim::phoneCloudsWanted() const { return phoneSet() && phoneProtoClouds && cloudsNotDrawn() && !photoSceneBusy(); }
bool SatelliteSim::phoneCloudsOn() const { return phoneClouds_.shown && phoneCloudsWanted(); }

// ─── Made when switched on, given back when switched off ─────────────────────

void SatelliteSim::phoneCloudImage(VulkanContext &ctx, int slot, uint32_t w, uint32_t h, uint32_t layers, VkFormat fmt)
{
    PhoneClouds::Image &i = phoneClouds_.img[slot];
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1, ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = (slot == PhoneClouds::FarA ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0u) | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ctx.createImageEx(ci, i.img, i.mem);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = i.img;
    vi.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    if (vkCreateImageView(ctx.device, &vi, nullptr, &i.view) != VK_SUCCESS)
        throw std::runtime_error("phone clouds: vkCreateImageView failed");
    i.bytes = (uint64_t)w * h * layers * (fmt == kByte ? 4 : 8);
    // (they stay in GENERAL; cleared: a history that says "nothing")
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                           VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, i.img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkClearColorValue v{};
    v.float32[3] = 1.0f;
    vkCmdClearColorImage(cmd, i.img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &b.subresourceRange);
    barrier(cmd);
    ctx.endOneTimeCommands(cmd);
}

void SatelliteSim::createPhoneClouds(VulkanContext &ctx)
{
    using P = PhoneClouds;
    PhoneClouds &c = phoneClouds_;
    VkDevice dev = ctx.device;
    const auto layout = [&](std::initializer_list<std::pair<uint32_t, VkDescriptorType>> bs, VkShaderStageFlags st) {
        std::vector<VkDescriptorSetLayoutBinding> b;
        for (const auto &[at, type] : bs)
            b.push_back({at, type, 1, st, nullptr});
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)b.size(), li.pBindings = b.data();
        VkDescriptorSetLayout l = VK_NULL_HANDLE;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &l);
        return l;
    };
    c.mapLayout = layout({{0, UBO}, {1, TEX}, {2, TEX}, {3, TEX}}, CS | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    c.sl[P::Noise] = layout({{0, IMG}}, CS);
    c.sl[P::Map] = layout({{0, IMG}, {1, IMG}}, CS);
    c.sl[P::Shade] = layout({{0, UBO}, {1, TEX}, {4, IMG}}, CS);
    c.sl[P::Lut] = layout({{0, IMG}}, CS);
    c.sl[P::March] = layout({{0, UBO}, {1, TEX}, {2, TEX}, {3, TEX}, {4, TEX}, {5, TEX}, {6, TEX}, {7, TEX}, {8, SSBO}, {9, IMG}, {10, IMG}, {11, UBO}, {12, TEX}, {16, TEX}}, CS);
    c.sl[P::Resolve] = layout({{0, UBO}, {3, TEX}, {4, TEX}, {5, TEX}, {6, TEX}, {7, IMG}, {8, IMG}}, CS);
    c.sl[P::Occl] = layout({{0, TEX}, {1, TEX}, {2, TEX}, {3, IMG}, {4, IMG}}, CS);
    c.sl[P::Draw] = layout({{0, TEX}, {1, TEX}}, VK_SHADER_STAGE_FRAGMENT_BIT);
    c.sl[P::Far] = layout({{0, IMG}, {2, TEX}, {3, TEX}, {4, TEX}, {5, TEX}, {6, TEX}, {8, UBO}}, CS);
    c.sl[P::FarDraw] = layout({{0, TEX}, {1, TEX}, {2, TEX}, {3, TEX}, {4, TEX}, {8, UBO}}, VK_SHADER_STAGE_FRAGMENT_BIT);

    const VkDescriptorPoolSize ps[4] = {{UBO, 12}, {SSBO, 1}, {TEX, 60}, {IMG, 22}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 20, pi.poolSizeCount = 4, pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &c.pool);
    const auto set = [&](VkDescriptorSetLayout l) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = c.pool, ai.descriptorSetCount = 1, ai.pSetLayouts = &l;
        VkDescriptorSet s = VK_NULL_HANDLE;
        if (vkAllocateDescriptorSets(dev, &ai, &s) != VK_SUCCESS)
            throw std::runtime_error("phone clouds: no descriptor set");
        return s;
    };
    c.mapSet = set(c.mapLayout);
    for (int p = 0; p < P::kPasses; ++p)
        for (int k = 0; k < 2; ++k)
            if ((k == 0 && p != P::Noise) || p >= P::Resolve)
                c.set[p][k] = set(c.sl[p]);

    // ── Pipelines ──
    const VkDescriptorSetLayout sets[P::kPasses][2] = {{c.sl[P::Noise]}, {cv2MarchDescLayout, c.sl[P::Map]}, {c.sl[P::Shade]}, {cv2MarchDescLayout, c.sl[P::Lut]},
                                                       {c.sl[P::March]}, {c.sl[P::Resolve]}, {c.sl[P::Occl]}, {c.sl[P::Far], c.mapLayout}, {c.sl[P::Draw], skyTaaRestoreLayout}, {c.sl[P::FarDraw]}};
    const uint32_t bytes[P::kPasses] = {sizeof(NoisePC), sizeof(MapPC), sizeof(ShadePC), sizeof(CloudMarchPC), 16, 0, 12, 16, 16, 20};
    static const char *const kSpv[P::kPasses] = {"cloud_v2_noise_phone.comp", "phone_cloud_map.comp", "phone_cloud_shade.comp", "phone_cloud_lut.comp",
                                                 "phone_cloud_march.comp", "phone_cloud_resolve.comp", "phone_cloud_occl.comp", "phone_cloud_far.comp"};
    for (int p = 0; p < P::kPasses; ++p)
    {
        const VkPushConstantRange pr{p >= P::Draw ? (VkShaderStageFlags)VK_SHADER_STAGE_FRAGMENT_BIT : CS, 0, bytes[p]};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = sets[p][1] ? 2u : 1u, pl.pSetLayouts = sets[p];
        pl.pushConstantRangeCount = bytes[p] ? 1u : 0u, pl.pPushConstantRanges = &pr;
        vkCreatePipelineLayout(dev, &pl, nullptr, &c.pl[p]);
        if (p >= P::Draw)
            continue;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, ctx.loadShader("shaders/" + std::string(kSpv[p]) + ".spv"), "main", nullptr};
        ci.layout = c.pl[p];
        if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &c.pipe[p]) != VK_SUCCESS)
            throw std::runtime_error(std::string("phone clouds: no pipeline ") + kSpv[p]);
        vkDestroyShaderModule(dev, ci.stage.module, nullptr);
    }

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(dev, &si, nullptr, &c.sampler);
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.minLod = (float)kRough, si.maxLod = VK_LOD_CLAMP_NONE;
    vkCreateSampler(dev, &si, nullptr, &c.rough);

    ctx.createBuffer(sizeof(CloudUbo), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, c.ubo, c.uboMem);
    phoneCloudImage(ctx, P::Col, kN, kN, kLayers, kHalf);
    phoneCloudImage(ctx, P::Light, kN, kN, kLayers, kByte);
    phoneCloudImage(ctx, P::Up, kN, kN, kLayers, kByte);
    phoneCloudImage(ctx, P::LutImg, 64, 32, 1, kHalf);

    // The noises the desktop bakes in one go (cells and lobes, 128^3): here in pieces, over the first seconds.
    const auto volume = [&](int k, VkImage &img, VmaAllocation &mem, VkImageView &view) {
        c.ownNoise[k] = !img;
        if (img)
            return;
        ctx.createImage(kNoiseN, kNoiseN, kByte, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        img, mem, kNoiseMips, kNoiseN);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img, vi.viewType = VK_IMAGE_VIEW_TYPE_3D, vi.format = kByte;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kNoiseMips, 0, 1};
        vkCreateImageView(dev, &vi, nullptr, &view);
        vi.subresourceRange.levelCount = 1;
        vkCreateImageView(dev, &vi, nullptr, &c.bakeView[k]);
        vi.subresourceRange.baseMipLevel = kRough;
        vkCreateImageView(dev, &vi, nullptr, &c.bakeView[2 + k]);
        for (int i : {k, 2 + k})
        {
            const VkDescriptorImageInfo ii{VK_NULL_HANDLE, c.bakeView[i], VK_IMAGE_LAYOUT_GENERAL};
            const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c.noiseSet[i], 0, 0, 1, IMG, &ii, nullptr, nullptr};
            vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        }
    };
    for (VkDescriptorSet &s : c.noiseSet)
        s = set(c.sl[P::Noise]);
    volume(0, cv2MesoImg, cv2MesoMem, cv2MesoView);
    volume(1, cv2ShapeBillowImg, cv2ShapeBillowMem, cv2ShapeBillowView);
    c.noiseAt = c.ownNoise[0] ? 0 : c.ownNoise[1] ? kNoisePieces : 2 * kNoisePieces;
    cv2WxHash = 0; // (the weather map, which needs none of these, meanwhile: every face and level, for the time and the place)
    c.made = true;
    Log::line("phone clouds: on");
}

// The screen's: made again when its size changes.
void SatelliteSim::phoneCloudTargets(VulkanContext &ctx)
{
    using P = PhoneClouds;
    PhoneClouds &c = phoneClouds_;
    if (c.screen.width == ctx.swapExtent.width && c.screen.height == ctx.swapExtent.height && c.targetsGen == cloudTargetsGen_ && c.depthOf == sceneDepthView && c.pipe[P::Draw])
        return;
    ctx.drainFrames();
    VkDevice dev = ctx.device;
    if (c.screen.width != ctx.swapExtent.width || c.screen.height != ctx.swapExtent.height)
    {
        for (int i = P::NewA; i < P::kImages; ++i)
            phoneCloudDrop(dev, i);
        c.screen = ctx.swapExtent;
        // (a quarter of the texels a frame of two fifths of the screen, and no more rays than kMarchRays whatever the screen: the bands' length)
        const double k = std::min(0.2, std::sqrt(kMarchRays / ((double)ctx.swapExtent.width * ctx.swapExtent.height)));
        c.w = std::max(8u, (uint32_t)std::lround(ctx.swapExtent.width * k)), c.h = std::max(8u, (uint32_t)std::lround(ctx.swapExtent.height * k));
        phoneCloudImage(ctx, P::NewA, c.w, c.h, 1, kHalf);
        phoneCloudImage(ctx, P::NewB, c.w, c.h, 1, kHalf);
        for (int i = P::HistA0; i <= P::HistB1; ++i)
            phoneCloudImage(ctx, i, 2 * c.w, 2 * c.h, 1, kHalf);
        c.noHistory = true;
        const double f = std::min(0.5, std::sqrt(kFarTexels / ((double)ctx.swapExtent.width * ctx.swapExtent.height)));
        c.fw = std::max(8u, (uint32_t)std::lround(ctx.swapExtent.width * f)), c.fh = std::max(8u, (uint32_t)std::lround(ctx.swapExtent.height * f));
        phoneCloudImage(ctx, P::FarA, c.fw, c.fh, 1, kHalf);
        c.farAge = 1000;
        if (!c.farPass)
        {
            VkAttachmentDescription a{0, kHalf, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                      VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
            const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_GENERAL};
            VkSubpassDescription sub{};
            sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, sub.colorAttachmentCount = 1, sub.pColorAttachments = &ref;
            const VkSubpassDependency dep[2] = {
                {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
                {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0}};
            VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            rp.attachmentCount = 1, rp.pAttachments = &a, rp.subpassCount = 1, rp.pSubpasses = &sub, rp.dependencyCount = 2, rp.pDependencies = dep;
            if (vkCreateRenderPass(dev, &rp, nullptr, &c.farPass) != VK_SUCCESS)
                throw std::runtime_error("phone clouds: no render pass");
        }
        vkDestroyFramebuffer(dev, c.farFb, nullptr);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = c.farPass, fi.attachmentCount = 1, fi.pAttachments = &c.img[P::FarA].view, fi.width = c.fw, fi.height = c.fh, fi.layers = 1;
        if (vkCreateFramebuffer(dev, &fi, nullptr, &c.farFb) != VK_SUCCESS)
            throw std::runtime_error("phone clouds: no framebuffer");
        for (int p : {P::Draw, P::FarDraw})
            vkDestroyPipeline(dev, c.pipe[p], nullptr), c.pipe[p] = VK_NULL_HANDLE;
    }
    phoneCloudDrop(dev, P::Glow);
    const VkExtent2D half = computeHalfExtentBuilt;
    phoneCloudImage(ctx, P::Glow, half.width, half.height, 1, kHalf);
    c.half = half, c.targetsGen = cloudTargetsGen_, c.depthOf = sceneDepthView;

    std::vector<VkWriteDescriptorSet> w;
    std::vector<VkDescriptorImageInfo> ii;
    std::vector<VkDescriptorBufferInfo> bi;
    w.reserve(96), ii.reserve(96), bi.reserve(32); // (the writes point into them)
    const auto image = [&](VkDescriptorSet s, uint32_t b, VkDescriptorType t, VkImageView v, VkSampler smp = VK_NULL_HANDLE, VkImageLayout l = VK_IMAGE_LAYOUT_GENERAL) {
        ii.push_back({t == IMG ? VK_NULL_HANDLE : smp ? smp : c.sampler, v, l});
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, b, 0, 1, t, &ii.back(), nullptr, nullptr});
    };
    const auto buffer = [&](VkDescriptorSet s, uint32_t b, VkDescriptorType t, VkBuffer buf, VkDeviceSize n) {
        bi.push_back({buf, 0, n});
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, b, 0, 1, t, nullptr, &bi.back(), nullptr});
    };
    const auto noise = [&](VkDescriptorSet s, uint32_t b, int k) { // (rough at first, on their way to whole)
        const bool whole = c.noiseWhole || !c.ownNoise[k];
        image(s, b, TEX, k ? cv2ShapeBillowView : cv2MesoView, whole ? cv2RepeatSampler : c.rough, whole ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL);
    };
    const auto view = [&](int i) { return c.img[i].view; };
    for (VkDescriptorSet s : {c.mapSet, c.set[P::March][0]})
    {
        buffer(s, 0, UBO, c.ubo, sizeof(CloudUbo));
        image(s, 1, TEX, view(P::Col)), image(s, 2, TEX, view(P::Light)), image(s, 3, TEX, view(P::Up));
    }
    image(c.set[P::Map][0], 0, IMG, view(P::Col)), image(c.set[P::Map][0], 1, IMG, view(P::Up));
    buffer(c.set[P::Shade][0], 0, UBO, c.ubo, sizeof(CloudUbo));
    image(c.set[P::Shade][0], 1, TEX, view(P::Col)), image(c.set[P::Shade][0], 4, IMG, view(P::Light));
    image(c.set[P::Lut][0], 0, IMG, view(P::LutImg));
    {
        const VkDescriptorSet s = c.set[P::March][0];
        noise(s, 4, 1);
        image(s, 5, TEX, view(P::LutImg));
        noise(s, 12, 0);
        image(s, 16, TEX, phoneWx_.view ? phoneWx_.view : cv2WeatherView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        image(s, 6, TEX, potatoSkyView, potatoSkySampler);
        image(s, 7, TEX, sceneDepthView, sceneDepthSampler);
        buffer(s, 8, SSBO, cv2BlueNoiseBuf, VK_WHOLE_SIZE);
        image(s, 9, IMG, view(P::NewA)), image(s, 10, IMG, view(P::NewB));
        buffer(s, 11, UBO, cv2ParamsBuf, sizeof(GpuCloudV2Params));
    }
    for (int k = 0; k < 2; ++k) // (k: the pair written)
    {
        const VkDescriptorSet r = c.set[P::Resolve][k], o = c.set[P::Occl][k], d = c.set[P::Draw][k], f = c.set[P::Far][k], e = c.set[P::FarDraw][k];
        buffer(r, 0, UBO, c.ubo, sizeof(CloudUbo));
        image(r, 3, TEX, view(P::NewA)), image(r, 4, TEX, view(P::NewB));
        image(r, 5, TEX, view(P::HistA0 + 1 - k)), image(r, 6, TEX, view(P::HistB0 + 1 - k));
        image(r, 7, IMG, view(P::HistA0 + k)), image(r, 8, IMG, view(P::HistB0 + k));
        image(o, 0, TEX, view(P::HistA0 + k)), image(o, 1, TEX, view(P::HistB0 + k));
        image(o, 2, TEX, cloudMarchTargetAView, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        image(o, 3, IMG, view(P::Glow)), image(o, 4, IMG, cloudMarchTargetBView);
        image(d, 0, TEX, view(P::HistA0 + k)), image(d, 1, TEX, view(P::HistB0 + k));
        image(f, 0, IMG, view(P::FarA)), image(f, 2, TEX, view(P::LutImg)), image(f, 3, TEX, potatoSkyView, potatoSkySampler);
        noise(f, 4, 0), noise(f, 5, 1);
        image(f, 6, TEX, cv2MorphView, cv2RepeatSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        buffer(f, 8, UBO, cv2ParamsBuf, sizeof(GpuCloudV2Params));
        image(e, 0, TEX, view(P::HistA0 + k)), image(e, 1, TEX, view(P::HistB0 + k)), image(e, 2, TEX, view(P::FarA)), image(e, 3, TEX, potatoSkyView, potatoSkySampler);
        buffer(e, 8, UBO, cv2ParamsBuf, sizeof(GpuCloudV2Params));
        image(e, 4, TEX, cloudMarchTargetAView, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    vkUpdateDescriptorSets(dev, (uint32_t)w.size(), w.data(), 0, nullptr); // (the frames in flight are over)
    ++c.targets;
    if (!c.pipe[P::Draw])
        createPhoneCloudsDraw(ctx);
}

// Over the background, in the main pass: colour + what the clouds let through x what is there.
void SatelliteSim::createPhoneCloudsDraw(VulkanContext &ctx)
{
    using P = PhoneClouds;
    P &c = phoneClouds_;
    c.pipe[P::Draw] = phoneOverlay(ctx, "shaders/phone_cloud_draw.frag.spv", c.pl[P::Draw], VK_BLEND_FACTOR_SRC_ALPHA);
    c.pipe[P::FarDraw] = phoneOverlay(ctx, "shaders/phone_cloud_far.frag.spv", c.pl[P::FarDraw], VK_BLEND_FACTOR_SRC_ALPHA);
}
VkPipeline SatelliteSim::phoneOverlay(VulkanContext &ctx, const char *spv, VkPipelineLayout layout, VkBlendFactor dst, const char *vertex, VkRenderPass own, VkExtent2D size, bool strips)
{
    VkShaderModule vert = ctx.loadShader(vertex), frag = ctx.loadShader(spv);
    const VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
                                                   {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = strips ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    if (!own)
        size = ctx.swapExtent;
    const VkViewport vp{0, 0, (float)size.width, (float)size.height, 0, 1};
    const VkRect2D sc{{0, 0}, size};
    VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vs.viewportCount = vs.scissorCount = 1, vs.pViewports = &vp, vs.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState a{};
    a.blendEnable = VK_TRUE;
    a.srcColorBlendFactor = VK_BLEND_FACTOR_ONE, a.dstColorBlendFactor = dst;
    a.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, a.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    a.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    if (own)
        a.dstAlphaBlendFactor = dst, a.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &a;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vs, ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms, ci.pDepthStencilState = &ds, ci.pColorBlendState = &cb;
    ci.layout = layout, ci.renderPass = own ? own : ctx.renderPass;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p) != VK_SUCCESS)
        throw std::runtime_error(std::string("phone clouds: no pipeline ") + spv);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    return p;
}

void SatelliteSim::phoneCloudDrop(VkDevice device, int slot)
{
    PhoneClouds::Image &i = phoneClouds_.img[slot];
    if (!i.img)
        return;
    vkDestroyImageView(device, i.view, nullptr);
    vkDestroyImage(device, i.img, nullptr);
    vmaFreeMem(device, i.mem, nullptr);
    i = {};
}

void SatelliteSim::destroyPhoneClouds(VkDevice device)
{
    destroyPhoneRain(device);
    destroyPhoneStorms(device);
    destroyPhoneWeather(device);
    PhoneClouds &c = phoneClouds_;
    if (!c.made)
        return;
    for (int i = 0; i < PhoneClouds::kImages; ++i)
        phoneCloudDrop(device, i);
    for (int p = 0; p < PhoneClouds::kPasses; ++p)
    {
        vkDestroyPipeline(device, c.pipe[p], nullptr);
        vkDestroyPipelineLayout(device, c.pl[p], nullptr);
        vkDestroyDescriptorSetLayout(device, c.sl[p], nullptr);
    }
    vkDestroyDescriptorPool(device, c.pool, nullptr);
    vkDestroyDescriptorSetLayout(device, c.mapLayout, nullptr);
    vkDestroySampler(device, c.sampler, nullptr), vkDestroySampler(device, c.rough, nullptr);
    vkDestroyFramebuffer(device, c.farFb, nullptr);
    vkDestroyRenderPass(device, c.farPass, nullptr);
    vkDestroyBuffer(device, c.ubo, nullptr);
    vmaFreeMem(device, c.uboMem, nullptr);
    for (VkImageView v : c.bakeView)
        if (v)
            vkDestroyImageView(device, v, nullptr);
    if (c.query)
        vkDestroyQueryPool(device, c.query, nullptr);
    c = PhoneClouds{};
}

// Bindings 3 and 5 of the cloud sets: the finished volumes; off, the desktop's own where its clouds are made (another mode comes next), else the
// stand-in.
void SatelliteSim::phoneCloudNoiseBind(VulkanContext &ctx, bool on)
{
    const PhoneClouds &c = phoneClouds_;
    const auto info = [&](VkImageView v, int k) {
        const bool rough = v && c.ownNoise[k] && !c.noiseWhole;
        return VkDescriptorImageInfo{rough ? c.rough : cv2RepeatSampler, v ? v : cv2BvDummyView, v && !rough ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    };
    const VkDescriptorImageInfo own{cv2RepeatSampler, cv2FullDeferred ? VK_NULL_HANDLE : cv2ShapeActiveView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo ii[2] = {!on && own.imageView ? own : info(on ? cv2ShapeBillowView : VK_NULL_HANDLE, 1), info(on || !c.ownNoise[0] ? cv2MesoView : VK_NULL_HANDLE, 0)};
    const VkDescriptorImageInfo wx{cv2RepeatSampler, on && phoneWx_.view ? phoneWx_.view : cv2WeatherView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[6]{};
    for (int i = 0; i < 2; ++i)
        w[4 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, i ? cv2MarchDescSetAlt : cv2MarchDescSet, 2u, 0, 1, TEX, &wx, nullptr, nullptr};
    for (int i = 0; i < 4; ++i)
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, i < 2 ? cv2MarchDescSet : cv2MarchDescSetAlt, (i & 1) ? 5u : 3u, 0, 1, TEX, &ii[i & 1], nullptr, nullptr};
    vkUpdateDescriptorSets(ctx.device, 6, w, 0, nullptr);
}

// At the start of a frame, before anything binds a set.
void SatelliteSim::phoneCloudsTick(VulkanContext &ctx)
{
    PhoneClouds &c = phoneClouds_;
    const bool want = phoneCloudsWanted() && cv2MarchDescSet && skyTaaRestoreLayout && potatoSkyView && sceneDepthView && cloudMarchTargetAView;
    if (!want && !c.made)
        return;
    if (!want)
    {
        if (phoneProtoClouds && cloudsNotDrawn())
            return; // (an HQ picture or a frame without its images: they wait)
        ctx.drainFrames();
        const bool noise[2] = {c.ownNoise[0] && !potatoMesoBound, c.ownNoise[1]};
        phoneCloudNoiseBind(ctx, false);
        destroyPhoneClouds(ctx.device);
        cv2WxHash = 0; // (the desktop's cube stood still while the clouds' own was baked: every face of it anew)
        const auto drop = [&](VkImage &img, VmaAllocation &mem, VkImageView &view) {
            vkDestroyImageView(ctx.device, view, nullptr);
            vkDestroyImage(ctx.device, img, nullptr);
            vmaFreeMem(ctx.device, mem, nullptr);
            img = VK_NULL_HANDLE, mem = VK_NULL_HANDLE, view = VK_NULL_HANDLE;
        };
        if (noise[0])
            drop(cv2MesoImg, cv2MesoMem, cv2MesoView);
        if (noise[1])
            drop(cv2ShapeBillowImg, cv2ShapeBillowMem, cv2ShapeBillowView);
        cloudMarchTargetsClear = false, auroraTab_.plainB = false, phoneFlames_.plainB = false; // (the points' cloud is wiped)
        Log::line("phone clouds: off");
        return;
    }
    if (!c.made)
    {
        if (!phoneOpen(kPhClouds))
            return;
        createPhoneClouds(ctx), createPhoneWeather(ctx);
    }
}

// After the images that follow the picture's scale (recreateComputeScaledTargets): the sets below name them, and written before, the frame
// in which a mode or a slider moved the scale drew with the old ones, destroyed.
void SatelliteSim::phoneCloudsSets(VulkanContext &ctx)
{
    PhoneClouds &c = phoneClouds_;
    if (!c.made || !phoneCloudsWanted())
        return;
    phoneCloudTargets(ctx);
    phoneStormsTick(ctx);
    phoneRainTick(ctx);
    if (!c.noiseWhole && c.noiseAt >= 2 * kNoisePieces)
    {
        ctx.drainFrames();
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        if (c.ownNoise[0])
            cv2NoiseMips(cmd, cv2MesoImg);
        if (c.ownNoise[1])
            cv2NoiseMips(cmd, cv2ShapeBillowImg);
        ctx.endOneTimeCommands(cmd);
        c.noiseWhole = c.noiseBound = true;
        phoneCloudNoiseBind(ctx, true);
        c.depthOf = VK_NULL_HANDLE; // (the other sets that hold them: phoneCloudTargets)
        ++phoneWx_.rev;             // (a map made with the rough ones is made anew)
    }
    else if (!c.noiseBound && c.noiseRough)
    {
        ctx.drainFrames();
        phoneCloudNoiseBind(ctx, true);
        c.noiseBound = true;
    }
}

// ─── A frame ─────────────────────────────────────────────────────────────────

void SatelliteSim::phoneCloudStamp(VkCommandBuffer cmd, const VulkanContext &ctx, int i)
{
    if (phoneClouds_.query)
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, phoneClouds_.query, ctx.frameSlot * PhoneClouds::kStamps + (uint32_t)i);
}

void SatelliteSim::recordPhoneClouds(VkCommandBuffer cmd, VulkanContext &ctx, const CloudMarchPC &cpc, float dt)
{
    using P = PhoneClouds;
    PhoneClouds &c = phoneClouds_;
    c.drawn = false, phoneRain_.shown = false;
    if (!c.made || !phoneCloudsWanted() || !cv2ParamsMapped || !cloudParamsMapped)
        return;
    c.sec = std::clamp((double)dt, 1.0 / 120.0, 0.25);
    c.left = 0; // (a browser compiles in the background)
    for (VkPipeline p : c.pipe)
        c.left += !p || !vkwReady(p);
    if (c.left)
        return;
    if (!c.query && ctx.timestampPeriodNs > 0.0)
    {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP, qi.queryCount = P::kStamps * VulkanContext::kMaxFramesInFlight;
        if (vkCreateQueryPool(ctx.device, &qi, nullptr, &c.query) != VK_SUCCESS)
            c.query = VK_NULL_HANDLE;
    }
    if (c.query)
    {
        const uint32_t base = ctx.frameSlot * P::kStamps;
        uint64_t ts[P::kStamps];
        if (c.stamped[ctx.frameSlot] && vkGetQueryPoolResults(ctx.device, c.query, base, P::kStamps, sizeof(ts), ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            for (int i = 0; i + 1 < P::kStamps; ++i)
            {
                const float ms = (float)((double)(ts[i + 1] - ts[i]) * ctx.timestampPeriodNs * 1e-6);
                c.msMean[i] += (ms - c.msMean[i]) * 0.03f, c.msMost[i] = std::max(c.msMost[i], ms);
            }
        c.stamped[ctx.frameSlot] = false;
        vkCmdResetQueryPool(cmd, c.query, base, P::kStamps);
    }
    phoneCloudStamp(cmd, ctx, 0);

    // ── The noises: first one rough level of each, enough for the map of the whole globe; then the rest in pieces, by the frame's time ──
    if (c.noiseAt < 2 * kNoisePieces)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Noise]);
        const auto pieces = [&](int k, int view, const glm::ivec4 &at, uint32_t x, uint32_t y, uint32_t z) {
            const NoisePC pc{k ? 4 : 2, k ? 17 : 17 + 62, {}, at};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Noise], 0, 1, &c.noiseSet[view], 0, nullptr);
            vkCmdPushConstants(cmd, c.pl[P::Noise], CS, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, x, y, z);
        };
        phoneSkyCut(cmd);
        if (!c.noiseRough)
        {
            for (int k = 0; k < 2; ++k)
            {
                if (!c.ownNoise[k])
                    continue;
                const VkImage img = k ? cv2ShapeBillowImg : cv2MesoImg;
                const VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                                             VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, kNoiseMips, 0, 1}};
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                pieces(k, 2 + k, glm::ivec4(0), 4, 4, 4); // (32^3: as much as two pieces)
                phoneSkyCut(cmd);
                for (uint32_t m = kRough + 1; m < kNoiseMips; ++m)
                {
                    const VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                    const int32_t s0 = (int32_t)(kNoiseN >> (m - 1)), s1 = (int32_t)(kNoiseN >> m);
                    const VkImageBlit bl{{VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1}, {{}, {s0, s0, s0}}, {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1}, {{}, {s1, s1, s1}}};
                    vkCmdBlitImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
                }
                phoneSkyCut(cmd);
            }
            barrier(cmd);
            c.noiseRough = true;
            return;
        }
        // (from high up the globe's map goes first; near the ground no map is of use before they are whole)
        const bool globe = !c.shown && obsHeightOffset > 1000.0 * std::clamp((double)phoneCloudsFarKm, 20.0, 1e6);
        for (int n = globe ? 4 : std::clamp((int)((c.shown ? 0.15 : 0.35) * c.sec / 0.0007) & ~3, 4, 96); n > 0 && c.noiseAt < 2 * kNoisePieces; ++c.noiseAt)
        {
            const int at = c.noiseAt % kNoisePieces, k = c.noiseAt >= kNoisePieces; // (64 x 32 x 8 texels)
            pieces(k, k, {64 * (at & 1), 32 * ((at >> 1) & 3), 8 * (at >> 3), 0}, kNoiseN / 16, 4, 1);
            if ((--n & 3) == 0)
                phoneSkyCut(cmd);
        }
        barrier(cmd);
        if (!c.ownNoise[1] && c.noiseAt >= kNoisePieces)
            c.noiseAt = 2 * kNoisePieces;
    }
    if (!c.noiseBound)
        return;

    // ── Where the eye and the clouds are ──
    const GpuCloudV2Params &v = *static_cast<const GpuCloudV2Params *>(cv2ParamsMapped);
    const GpuCloudParams &g = *static_cast<const GpuCloudParams *>(cloudParamsMapped);
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir)), east = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up));
    const glm::dmat3 E(east, glm::cross(up, east), up); // ENU -> the Earth's frame
    const double ground = terrainFrameMapped ? std::max((double)terrainFrameMapped[1], std::max(0.0, (double)obsHeightOffset)) : 0.0;
    const double eyeH = (ground > 0.0 ? ground : (double)cpc.obsEffH) + 2.0;
    const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dmat3 DE = rotZ(cloudDriftPhase()) * E; // ENU -> the clouds' frame (the weather map's, which drifts)
    const glm::dvec3 upD = DE[2], eyeD = upD * (kR + eyeH), windDir = glm::normalize(glm::dvec3(0.83, 0.52, 0.19)); // (fillCloudsV2Params)
    const double wind = (double)cv2WindMps * 0.85;
    const glm::dvec3 sun = glm::normalize(glm::dvec3(cpc.sunDirENU)), moon = glm::normalize(glm::dvec3(cpc.moonDirENU));
    const bool day = sun.z > -0.14;
    const glm::dvec3 key = day ? sun : moon, keyD = DE * key;
    c.night = !day;
    const float tanY = std::tan(0.5f * glm::radians(camera.fovYDeg)), tanX = tanY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    const double pix = 2.0 * tanY / (2.0 * c.h);
    // From high up a flat layer takes the march's place, and gives it back a little lower: over 20 frames each way, going down after the march
    // has had ten to itself. At a jump at once.
    const double farH = 1000.0 * std::clamp((double)phoneCloudsFarKm, 20.0, 1e6);
    // (a flight speeds up from one frame to the next; what comes out of nothing is a jump. The fades go by time: a slow phone has five frames a second)
    const double sec = c.sec, went = glm::length(eyeD - c.prevEye);
    const bool jumped = went > std::max(20000.0, 0.3 * eyeH) && went > 12.0 * c.went + 20000.0;
    c.vel = jumped ? glm::dvec3(0.0) : glm::mix(c.vel, (upD - glm::normalize(c.prevEye + 1e-3 * upD)) / sec, 0.5);
    c.went = jumped ? 0.0 : went;
    const auto over = [&](double s, double least) { return (float)std::clamp(sec / s, least, 0.5); }; // a fade's step: s seconds, over 1 / least frames at most
    const bool leapt = jumped && std::abs(eyeH + kR - glm::length(c.prevEye)) > std::max(20000.0, 0.3 * eyeH);
    const float swap = went > 0.08 * eyeH ? over(0.15, 0.12) : over(0.4, 0.05); // (in a fast climb the march's picture is all smear)
    c.farOn = !(phoneCloudsMotion & 8) && eyeH > farH * (c.farOn ? 0.85 : 1.0);
    if (c.farOn)
        c.far = leapt || c.share <= 0.0f ? 1.0f : std::min(c.far + swap, 1.0f), c.marched = 0;
    else if (++c.marched > 10 || (c.marched > 3 && c.marched * sec > 0.5) || leapt)
        c.far = leapt ? 0.0f : std::max(c.far - swap, 0.0f);
    const bool flat = c.far >= 1.0f && c.farOn; // no march at all
    const double pixS = 2.0 * tanY / c.fh;
    const int finest = c.far > 0.0f ? std::clamp((int)std::floor(0.5 * std::log2(std::max(pixS * (eyeH - 4000.0), 1.0) / 128.0) + 0.35), 0, 3)
                                    : std::clamp((int)std::floor(0.5 * std::log2(std::max(pix * (eyeH - 4000.0), 1.0) / 128.0)), 0, 3);

    const double simWas = c.prevT, dtSim = std::abs(simT - simWas);
    if (phoneCloudsJump(dtSim)) // (another moment: another weather everywhere)
    {
        for (P::Level &l : c.level)
            l.ok = false;
        c.job = -1, c.fade = -1.0f, c.share = 0.0f;
    }
    c.prevT = simT, c.prevDt = dtSim;

    // ── The light's table: after the sky's own bake, and now and then for what that does not follow ──
    if (c.lutAt != potatoSkyBakes || ++c.lutAge > 40)
    {
        c.lutAt = potatoSkyBakes, c.lutAge = 0;
        const VkDescriptorSet s[2] = {cv2MarchDescSet, c.set[P::Lut][0]};
        barrier(cmd);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Lut]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Lut], 0, 2, s, 0, nullptr);
        vkCmdPushConstants(cmd, c.pl[P::Lut], CS, 0, sizeof(cpc), &cpc);
        vkCmdDispatch(cmd, 8, 4, 1);
    }

    // ── The numbers of the frame ──
    const auto place = [&](const P::Level &l, const glm::dvec3 &dir) { // (Lambert: metres on the level's plane)
        const glm::dvec3 q = glm::transpose(l.axes) * dir;
        return glm::dvec2(q) * (kR * std::sqrt(2.0 / std::max(1.0 + q.z, 0.05)));
    };
    const auto slide = [&](const P::Level &l) { // (the wind since it was baked, for as long as that says something)
        const double dt = simT - l.simT;
        return std::abs(dt) < 1800.0 ? glm::dvec2(glm::transpose(l.axes) * windDir) * (wind * dt) : glm::dvec2(0.0);
    };
    const auto frameRows = [&](const P::Level &L, int l, glm::vec4 &x, glm::vec4 &y, glm::vec4 &z) {
        const glm::dmat3 M = glm::transpose(L.axes) * DE; // ENU -> the level's frame
        const glm::dvec2 mid = L.mid - slide(L);
        x = glm::vec4((float)M[0][0], (float)M[1][0], (float)M[2][0], (float)mid.x);
        y = glm::vec4((float)M[0][1], (float)M[1][1], (float)M[2][1], (float)mid.y);
        z = glm::vec4((float)M[0][2], (float)M[1][2], (float)M[2][2], L.ok ? (float)(1.0 / (kN * texelOf(l))) : 1e3f); // (not there: every point is outside)
    };
    // A finished map takes the old one's place over a dozen frames; then the layer it leaves is the spare one.
    if (c.fade >= 0.0f)
    {
        P::Level &old = c.level[c.job];
        c.fade += c.share > 0.0f ? over(0.2, 1.0 / 12.0) : 2.0f; // (where there was none the coarser ones stand till then)
        if (c.fade >= 1.0f)
        {
            if (c.next.layer != old.layer)
                c.spare = old.layer;
            old = c.next, c.job = -1, c.fade = -1.0f;
            ++c.bakes;
        }
    }
    CloudUbo u{};
    u.fade = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
    if (c.fade >= 0.0f)
    {
        frameRows(c.next, c.job, u.fx, u.fy, u.fz);
        u.fade = glm::vec4((float)c.job, (float)c.next.layer, c.fade, 0.0f);
    }
    // (what the eye can see needs no coarser level than this at first; far off at the horizon the rest follows)
    const double sight = std::sqrt(2.0 * kR * eyeH) + std::sqrt(2.0 * kR * 12000.0);
    int need = kWhole - 1;
    while (need > finest && 0.42 * kN * texelOf(need - 1) > 0.75 * sight)
        --need;
    // Is the eye (or where it will be) on a level's map? By how much of its width beside the middle.
    const auto beside = [&](const P::Level &L, int l, const glm::dvec3 &at) {
        const glm::dvec2 off = glm::abs(place(L, at) - (L.mid - slide(L)));
        return l == kWhole ? 0.0 : glm::dot(L.axes[2], at) < -0.5 ? 9.0 : std::max(off.x, off.y) / (kN * texelOf(l));
    };
    const auto holds = [&](int l) { return c.level[l].ok && beside(c.level[l], l, upD) < 0.4; };
    if (jumped && !c.farOn && !holds(need)) // (to another place near the ground: a sky with none, not one of 50-km blocks, till its own are there)
        c.share = 0.0f, c.job = c.fade < 0.0f ? -1 : c.job;
    bool ready = true;
    for (int l = 0; l < (int)kLevels; ++l)
    {
        const P::Level &L = c.level[l];
        frameRows(L, l, u.lx[l], u.ly[l], u.lz[l]);
        u.lay[l].x = (float)L.layer;
        ready = ready && (l < finest || l > need || holds(l));
        c.has = (c.has & ~(1u << l)) | (holds(l) ? 1u << l : 0u);
    }
    ready = ready || (c.farOn && c.level[kWhole].ok); // (from high up the whole globe's is a picture)
    c.levelsReady = ready || c.share > 0.0f; // (once in the picture they stay: a level that is missing after a climb or a dive has the others in its place)
    c.shown = c.shown || c.levelsReady;
    c.noHistory = c.noHistory || !c.levelsReady || flat;
    u.eye = glm::vec4((float)eyeH, (float)finest, (float)pix, cpc.obsEffH + 2.0f);
    const glm::mat4 V = camera.viewMatrix();
    const glm::dvec3 right(V[0][0], V[1][0], V[2][0]), upC(V[0][1], V[1][1], V[2][1]), fwd(-V[0][2], -V[1][2], -V[2][2]);
    ++c.frame;
    // Does the view move? In texels of the march between two frames: a slow device sees a turn as larger steps, a fast one has no need of this.
    {
        const glm::dvec3 f0 = -glm::dvec3(c.prevView[0][2], c.prevView[1][2], c.prevView[2][2]), u0(c.prevView[0][1], c.prevView[1][1], c.prevView[2][1]);
        const double turned = std::max(glm::length(DE * fwd - f0), glm::length(DE * upC - u0) * 0.5 * (double)tanY),
                     went = glm::length(eyeD - c.prevEye) / std::max(1000.0, eyeH - 9000.0), m = (turned + went) / (2.0 * pix);
        c.calm = m > 60.0 ? 99 : m > (c.moving ? 0.4 : 0.9) ? 0 : std::min(c.calm + 1, 99); // (a jump of the view has no past to live on: every ray)
        c.moving = !c.noHistory && c.calm < 6 && (c.moving || c.calm == 0);
        // Does it stand? The eye in its place, the view by less than a texel a frame (a phone in a hand, its gyroscope on, is never quite still), the clock at 1x
        // at most, the exposure settled: after some frames with every ray a part of them does.
        if (std::abs(std::log2(std::max(g.exposureScale, 1e-9f) / std::max(c.expo, 1e-9f))) > 0.1f)
            c.expo = g.exposureScale, c.still = 0, c.stillWhy = 1;
        const bool wx = phoneStormsWanted();
        // (over the ground: the clouds' frame drifts across it)
        const glm::dvec3 fE = E * glm::dvec3(fwd), uE = E * glm::dvec3(upC);
        const double tE = (glm::length(fE - c.stillView[0]) + glm::length(uE - c.stillView[1]) * 0.5 * (double)tanY) / (2.0 * pix),
                     mE = glm::length(up * (kR + eyeH) - c.stillView[2]) / std::max(1000.0, eyeH - 9000.0) / (2.0 * pix);
        c.stillView = glm::dmat3(fE, uE, up * (kR + eyeH));
        c.sway = tE > 0.002 || mE > 0.0005 ? (float)(2.0 * tE) : 0.0f; // (in texels of the joined picture)
        const int why = mE > 0.005 || tE > ((phoneCloudsMotion & 16) ? 0.005 : 0.9) || c.moving ? 2 : c.noHistory || c.share < 1.0f ? 3 : dtSim > 2.0 || (!timePaused && timeScaleIdx > 0) ? 4 : wx != c.stillWx || (wx && phoneStorms_.share < 1.0f) ? 5 : (phoneCloudsMotion & 4) ? 6 : 0;
        if (why)
            c.still = 0, c.stillWhy = why, c.stillBy = (float)(tE + mE);
        else
            c.still = std::min(c.still + 1, 1000);
        c.stillWx = wx;
    }
    const bool stands = c.still > 16;
    const uint32_t part = stands || (c.moving && (phoneCloudsMotion & 1)) ? 4u : 1u; // of the march's texels one in so many
    const bool fewCuts = (phoneCloudsMotion & 2) != 0;
    static const glm::vec2 kCell[4] = {{0, 0}, {1, 1}, {1, 0}, {0, 1}};
    if (c.levelsReady)
        c.share = std::min(c.share + over(flat ? 0.14 : 0.28, flat ? 0.12 : 0.06), 1.0f);
    const bool cut = c.noHistory || glm::length(eyeD - c.prevEye) > std::max(20000.0, 0.3 * eyeH);
    // (the blue noise's step: a texel's own from one of its rays to the next, once in 16 frames where the view stands)
    u.camX = glm::vec4(glm::vec3(right) * tanX, (float)((stands ? c.frame >> 4 : c.frame) & 1023u));
    u.camY = glm::vec4(glm::vec3(upC) * tanY, cut ? 1.0f : 0.0f);
    u.camZ = glm::vec4(glm::vec3(fwd), simT != simWas ? 1.0f : 0.0f);
    {
        // A cloud's point p from the eye, a frame ago, in the clouds' frame; there the wind carries them (as slide() and the noises' anchors do), level.
        const glm::dmat3 M = c.prevView * DE;
        const glm::dvec3 blown = dtSim < 600.0 ? (windDir - upD * glm::dot(windDir, upD)) * (wind * (simT - simWas)) : glm::dvec3(0.0);
        const glm::dvec3 t = c.prevView * (eyeD - c.prevEye + blown), s(1.0 / c.prevTan.x, 1.0 / c.prevTan.y, 1.0);
        glm::vec4 *const row[3] = {&u.prevX, &u.prevY, &u.prevZ};
        for (int k = 0; k < 3; ++k)
            *row[k] = glm::vec4((float)(M[0][k] * s[k]), (float)(M[1][k] * s[k]), (float)(M[2][k] * s[k]), (float)(t[k] * s[k]));
        c.prevView = glm::transpose(DE * glm::dmat3(right, upC, -fwd)), c.prevEye = eyeD, c.prevTan = {tanX, tanY};
    }
    u.key = glm::vec4(glm::vec3(key), day ? 1.0f : 0.0f);
    u.sun = glm::vec4(glm::vec3(sun), cpc.sunDirENU.w), u.moon = glm::vec4(glm::vec3(moon), cpc.moonDirENU.w);
    for (int k = 0; k < 3; ++k)
        u.shp[k] = glm::vec4((float)DE[0][k], (float)DE[1][k], (float)DE[2][k], 0.0f);
    u.size = glm::vec4((float)c.w, (float)c.h, 2.0f * c.w, 2.0f * c.h);
    u.jit = glm::vec4(kCell[c.frame & 3u], c.shadow * (1.0f - 0.6f * glm::smoothstep(20000.0f, 200000.0f, (float)eyeH)), c.share * c.share * (3.0f - 2.0f * c.share));
    u.beta = glm::vec4(glm::vec3(5.8e-6f, 13.5e-6f, 33.1e-6f) * g.atmosRayleighGain, 2.1e-5f * g.atmosMieGain); // (common.glsl)
    u.look = glm::vec4(0.036f * cv2Density, 0.05f * cv2Density, 0.0f, 0.0f);
    static const float kPart[4] = {1.0f, 3.0f, 2.0f, 4.0f};
    if (part > 1) // (pclMarchedX: each cell of each texel once in 16 frames)
        u.look.w = kPart[(c.frame + (c.frame >> 2)) & 3u], u.look.z = stands ? std::clamp(g.exposureScale / std::max(c.expoWas, 1e-9f), 0.9f, 1.1f) : 0.0f;
    u.fade.w = c.sway;
    c.expoWas = g.exposureScale;
    vkCmdUpdateBuffer(cmd, c.ubo, 0, sizeof(u), &u);
    barrier(cmd);

    // ── One piece of one level: into the spare layer, so that a level is never half old and half new ──
    const bool wait = phoneWx_.at < PhoneWeather::kPieces && c.share <= 0.0f; // (after a jump: first the weather map)
    // How many pieces a frame, a submit each: more on a phone whose frames are long anyway (5 ms a piece on an S22: a fifth of the frame).
    // While there is no cloud at all, two fifths of it: the first ones are there after so many seconds, not so many frames.
    const int slow = std::min((int)(sec / 0.022), 7), many = !c.levelsReady ? std::clamp((int)(0.4 * sec / 0.005), flat ? 5 : 3, 20)
                                                                            : std::max(c.behind || flat ? 2 : 1, c.behind ? slow : 1);
    // Where the eye will be when a level is ready, if it flies on; and is that still on the map it would get now?
    const auto ahead = [&](int l) { return glm::normalize(upD + c.vel * (sec * ((double)mapPieces(l) / many + 4.0))); };
    const auto outrun = [&](int l) { return l != kWhole && glm::length(ahead(l) - upD) * kR > 0.45 * kN * texelOf(l); };
    if (c.job >= 0 && c.fade < 0.0f && c.piece > 0 && c.piece < mapPieces(c.job) && (c.job != kWhole || c.level[kWhole].ok))
    {
        // One begun for where the eye no longer goes, or that keeps those in view waiting after a dive.
        bool stop = beside(c.next, c.job, ahead(c.job)) > 0.45;
        for (int l = finest; c.job > need && l <= need; ++l)
            stop = stop || (!holds(l) && !outrun(l));
        if (stop)
            c.job = -1;
    }
    if (c.job < 0 && !wait)
    {
        double worst = 1.0;
        for (int l = kWhole; l >= finest; --l)
        {
            const P::Level &L = c.level[l];
            const double tx = texelOf(l);
            if (outrun(l) || (l != kWhole && !c.noiseWhole) || (l == kWhole && !c.noiseWhole && !c.farOn)) // (rough noises do for the globe's alone)
                continue;
            double s = l == kWhole && c.farOn && !L.ok ? 2e6 : l > need ? 1e5 : 1e6; // (none here yet: from high up the whole globe, then the coarsest of those in view first)
            if (l == kWhole - 1 && c.level[kWhole].ok)
                s *= 0.5; // (that one is nearly as fine as it)
            if (l == kWhole && L.ok) // (nothing waits for it but its own age)
                s = std::max({L.wx != phoneWx_.rev ? 1.3 : 0.0, glm::dot(L.axes[2], upD) < 0.6 ? 1.2 : 0.0, std::min(std::abs(simT - L.simT) / 1800.0, 1.1)});
            else if (holds(l))
            {
                const double moved = beside(L, l, upD) / 0.075, aged = std::abs(simT - L.simT) / std::min(0.2 * tx, 900.0);
                s = std::max({moved, aged, L.wx != phoneWx_.rev ? 1.5 : 0.0});
                s = std::min(s, 2.0 + l); // (over the ground with a fast clock: the coarse ones first, or none is there under the eye)
            }
            if (s > worst)
                worst = s, c.job = l;
        }
        c.behind = worst > 2.5;
        if (c.job >= 0)
        {
            P::Level &n = c.next;
            n = c.level[c.job];
            const glm::dvec3 at = c.job == kWhole ? upD : ahead(c.job);
            if (!n.ok || c.job == kWhole || glm::dot(n.axes[2], at) < std::cos(0.15))
            {
                const glm::dvec3 e = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), at));
                n.axes = glm::dmat3(e, glm::cross(at, e), at);
            }
            const double tx = texelOf(c.job);
            n.mid = c.job == kWhole ? glm::dvec2(0.0) : glm::floor(place(n, at) / tx + 0.5) * tx;
            n.wx = phoneWx_.rev, n.simT = simT, n.layer = c.spare, n.ok = true;
            c.piece = 0;
        }
        else // (nothing to bake: the light that has moved on most)
        {
            double far = 0.005;
            for (int l = finest; l < (int)kLevels; ++l)
                if (const double d = glm::length(c.level[l].key - keyD); c.level[l].ok && d > far)
                    far = d, c.job = l;
            if (c.job >= 0)
                c.next = c.level[c.job], c.piece = mapPieces(c.job);
        }
    }
    if (c.job >= 0 && c.fade < 0.0f && !wait)
    {
        P::Level &n = c.next;
        const float tx = (float)texelOf(c.job);
        const int rows = mapRows(c.job), pieces = mapPieces(c.job);
        phoneSkyCut(cmd);
        const bool lightToo = c.piece >= pieces || many > 3; // (a slow phone does not wait a frame for the last pass)
        if (c.piece < pieces)
        {
            const VkDescriptorSet s[2] = {cv2MarchDescSet, c.set[P::Map][0]};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Map]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Map], 0, 2, s, 0, nullptr);
            for (int k = 0; k < many && c.piece < pieces; ++k, ++c.piece)
            {
                const MapPC pc{glm::vec4(glm::vec3(n.axes[0]), (float)n.mid.x), glm::vec4(glm::vec3(n.axes[1]), (float)n.mid.y), glm::vec4(glm::vec3(n.axes[2]), tx),
                               glm::vec4(glm::vec3(up), (float)n.layer), glm::vec4(0.0f, (float)(c.piece * rows), 0.0f, 0.0f)};
                vkCmdPushConstants(cmd, c.pl[P::Map], CS, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, kN / 8, (uint32_t)rows / 8, 1);
                phoneSkyCut(cmd);
            }
        }
        if (c.piece >= pieces && lightToo)
        {
            barrier(cmd);
            n.key = keyD;
            const ShadePC pc{glm::vec4(glm::vec3(glm::transpose(n.axes) * keyD), (float)n.layer), glm::vec4(0.0f, 0.0f, tx, 0.0f), glm::vec4((float)n.mid.x, (float)n.mid.y, 0.0f, 0.0f)};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Shade]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Shade], 0, 1, &c.set[P::Shade][0], 0, nullptr);
            vkCmdPushConstants(cmd, c.pl[P::Shade], CS, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, kN / 8, kN / 8, 1);
            phoneSkyCut(cmd);
            // (in use from the next frame on; new light alone, on the same layer, is there at once)
            c.fade = n.layer == c.level[c.job].layer ? 1.0f : 0.0f;
        }
        barrier(cmd);
    }
    phoneCloudStamp(cmd, ctx, 1);
    if (!c.shown)
        return; // (after a jump the passes go on without a cloud, or the points of light keep the old ones before them)

    // ── The march, its frames joined, and what hides the points ──
    // (after a jump one picture without a cloud, then none until the new maps are there)
    const bool storms = c.share > 0.0f && recordPhoneStormsPlan(cmd, DE, eyeH, glm::dmat3(right, upC, fwd), {tanX, tanY}, sun.z);
    if (!storms)
        phoneStorms_.n = glm::ivec3(0);
    else
    {
        barrier(cmd);
        if (!flat)
            recordPhoneStorms(cmd, ctx, part);
        barrier(cmd);
    }
    if (c.share > 0.0f)
        recordPhoneRain(cmd, ctx, storms, eyeH);
    phoneCloudStamp(cmd, ctx, 2);
    if (c.far > 0.0f)
    {
        // The flat layer's picture. A view that stands keeps it: made again for what would move it by a tenth of a texel, change its light or show another map.
        const glm::dmat4 is(glm::dvec4(c.stillView[0] * (1.0 / pixS), std::log2(std::max(g.exposureScale, 1e-9f)) * 40.0), glm::dvec4(c.stillView[1] * (0.5 / pixS), tanY * 1e3),
                            glm::dvec4(c.stillView[2] / (pixS * std::max(1000.0, eyeH - 9000.0)), simT / std::max(0.1 * pixS * eyeH, 5.0)), glm::dvec4(4.0 * c.share, c.shadow + (storms ? 4.0 * phoneStorms_.share + 1.0 : 0.0), 4.0 * c.fade, (double)c.bakes));
        double off = 0.0;
        for (int k = 0; k < 4; ++k)
            off = std::max(off, glm::length(is[k] - c.farFor[k]));
        if (off > 0.1 || ++c.farAge > 30 || (phoneCloudsMotion & 4))
        {
            c.farFor = is, c.farAge = 0;
            const struct { glm::ivec2 size; float pix, pad; } pc{{(int)c.fw, (int)c.fh}, (float)pixS, 0.0f};
            const VkDescriptorSet s[2] = {c.set[P::Far][0], c.mapSet};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Far]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Far], 0, 2, s, 0, nullptr);
            vkCmdPushConstants(cmd, c.pl[P::Far], CS, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (c.fw + 7) / 8, (c.fh + 7) / 8, 1);
            phoneSkyCut(cmd);
            // The storms over it: their shadows, towers and anvils, 64 rectangles whatever there is (phone_storm_far.vert; the lightning is drawn on the screen).
            const PhoneStorms &w = phoneStorms_;
            if (storms && w.n.x + w.n.y > 0 && vkwReady(w.pipe[PhoneStorms::Far]))
            {
                const float spc[4] = {1.0f / (float)c.fw, 1.0f / (float)c.fh, 1.0f, (float)pixS};
                const VkDescriptorSet t[2] = {w.set[4], c.mapSet};
                VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
                bi.renderPass = c.farPass, bi.framebuffer = c.farFb, bi.renderArea = {{0, 0}, {c.fw, c.fh}};
                vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w.pipe[PhoneStorms::Far]);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w.pl[PhoneStorms::Far], 0, 2, t, 0, nullptr);
                vkCmdPushConstants(cmd, w.pl[PhoneStorms::Far], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(spc), spc);
                vkCmdDraw(cmd, 6, 64, 0, 0);
                vkCmdEndRenderPass(cmd);
                phoneSkyCut(cmd);
            }
        }
    }
    else
        c.farAge = 1000;
    if (!flat && (c.share > 0.0f || !c.blank))
    {
        const VkPipelineLayout pl = storms ? phoneStorms_.pl[1] : c.pl[P::March];
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, storms ? phoneStorms_.pipe[1] : c.pipe[P::March]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, storms ? &phoneStorms_.set[1] : &c.set[P::March][0], 0, nullptr);
        const uint32_t rows = (c.h + 7) / 8, all = storms ? 2 * kMarchBands : kMarchBands, bands = fewCuts ? (all + part - 1) / part : all, band = (rows + bands - 1) / bands,
                       across = ((c.w + part - 1) / part + 7) / 8;
        for (uint32_t y = 0; y < rows; y += band)
        {
            const glm::ivec4 at(0, (int)(y * 8), 0, 0);
            vkCmdPushConstants(cmd, pl, CS, 0, 16, &at);
            vkCmdDispatch(cmd, across, std::min(band, rows - y), 1);
            phoneSkyCut(cmd);
        }
        barrier(cmd);
        phoneCloudStamp(cmd, ctx, 3);
        c.cur ^= 1u;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Resolve]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Resolve], 0, 1, &c.set[P::Resolve][c.cur], 0, nullptr);
        vkCmdDispatch(cmd, (2 * c.w + 7) / 8, (2 * c.h + 7) / 8, 1);
        if (!fewCuts)
            phoneSkyCut(cmd);
    }
    else
        phoneCloudStamp(cmd, ctx, 3);
    c.blank = !flat && c.share <= 0.0f;
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    phoneCloudStamp(cmd, ctx, 4);
    if (!flat || c.blankOf != cloudTargetsGen_) // (over the flat layer nothing is hidden by a cloud: the two images are wiped once)
    {
        constexpr VkPipelineStageFlags kReads = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        ctx.imageBarrier(cmd, cloudMarchTargetBImg, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                         kReads, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        const glm::ivec4 size((int)c.half.width, (int)c.half.height, flat, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe[P::Occl]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c.pl[P::Occl], 0, 1, &c.set[P::Occl][c.cur], 0, nullptr);
        vkCmdPushConstants(cmd, c.pl[P::Occl], CS, 0, 12, &size);
        vkCmdDispatch(cmd, (c.half.width + 7) / 8, (c.half.height + 7) / 8, 1);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        ctx.imageBarrier(cmd, cloudMarchTargetAImg, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kReads, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {c.half.width, c.half.height, 1};
        vkCmdCopyImage(cmd, c.img[P::Glow].img, VK_IMAGE_LAYOUT_GENERAL, cloudMarchTargetAImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        ctx.imageBarrier(cmd, cloudMarchTargetAImg, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, kReads);
        ctx.imageBarrier(cmd, cloudMarchTargetBImg, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, kReads);
    }
    c.blankOf = flat ? cloudTargetsGen_ : ~0ull;
    phoneSkyCut(cmd);
    phoneCloudStamp(cmd, ctx, 5);
    c.stamped[ctx.frameSlot] = c.query != VK_NULL_HANDLE;
    c.noHistory = flat;
    c.drawn = true;
}

// In the main pass, right after the background.
void SatelliteSim::drawPhoneClouds(VkCommandBuffer cmd, const VulkanContext &ctx)
{
    PhoneClouds &c = phoneClouds_;
    if (!c.drawn)
        return;
    if (c.far > 0.0f)
        return drawPhoneCloudsFar(cmd, ctx);
    const VkDescriptorSet s[2] = {c.set[PhoneClouds::Draw][c.cur], skyTaaRestoreSet[1 - skyTaaHist]};
    const float pc[4] = {1.0f / (float)ctx.swapExtent.width, 1.0f / (float)ctx.swapExtent.height, skyTaaOutScale_, 0.0f};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipe[PhoneClouds::Draw]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pl[PhoneClouds::Draw], 0, 2, s, 0, nullptr);
    vkCmdPushConstants(cmd, c.pl[PhoneClouds::Draw], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    drawPhoneStorms(cmd, ctx);
}
void SatelliteSim::drawPhoneCloudsFar(VkCommandBuffer cmd, const VulkanContext &ctx)
{
    using P = PhoneClouds;
    const P &c = phoneClouds_;
    const float h = (float)ctx.swapExtent.height, pc[5] = {1.0f / (float)ctx.swapExtent.width, 1.0f / h, c.far * c.far * (3.0f - 2.0f * c.far), 2.0f * std::tan(0.5f * glm::radians(camera.fovYDeg)) / h, c.night ? 1.0f : 0.0f};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipe[P::FarDraw]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pl[P::FarDraw], 0, 1, &c.set[P::FarDraw][c.cur], 0, nullptr);
    vkCmdPushConstants(cmd, c.pl[P::FarDraw], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    // The storms are in it but for their lightning.
    const PhoneStorms &w = phoneStorms_;
    if (!w.made || w.n.z == 0 || !vkwReady(w.pipe[PhoneStorms::FarFlash]))
        return;
    const VkDescriptorSet t[2] = {w.set[4], c.mapSet};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w.pipe[PhoneStorms::FarFlash]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, w.pl[PhoneStorms::Far], 0, 2, t, 0, nullptr);
    vkCmdPushConstants(cmd, w.pl[PhoneStorms::Far], VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
    vkCmdDraw(cmd, 6, 4, 0, 64);
}

// From one frame to the next over an hour, and not as part of a fast clock.
bool SatelliteSim::phoneCloudsJump(double dt) const { return dt > 3600.0 && dt > 30.0 * phoneClouds_.prevDt; }

// How far they are, 0..1 (1: nothing to wait for).
float SatelliteSim::phoneCloudsProgress() const
{
    const PhoneClouds &c = phoneClouds_;
    if (!phoneCloudsWanted() || phoneCloudsOn())
        return 1.0f;
    if (!c.made || c.left)
        return 0.01f + 0.09f * phoneFullShare(kPhClouds);
    const float wx = (float)phoneWx_.at / (float)PhoneWeather::kPieces, piece = c.job >= 0 ? (float)c.piece / (float)mapPieces(c.job) : 0.0f;
    if (c.farOn)
        return 0.1f + 0.3f * wx * (float)c.noiseBound + 0.6f * piece;
    int ok = 0;
    for (const auto &l : c.level)
        ok += l.ok;
    return 0.1f + 0.1f * wx + 0.5f * (float)c.noiseAt / (float)(2 * kNoisePieces) + 0.3f * std::min(((float)ok + piece) / (float)kLevels, 1.0f);
}

nlohmann::json SatelliteSim::phoneCloudsJson()
{
    using P = PhoneClouds;
    P &c = phoneClouds_;
    uint64_t bytes = (uint64_t)(c.ownNoise[0] + c.ownNoise[1]) * kNoiseN * kNoiseN * kNoiseN * 4 * 8 / 7;
    for (const auto &i : c.img)
        bytes += i.bytes;
    bytes += phoneWx_.img ? (uint64_t)PhoneWeather::kFace * PhoneWeather::kFace * 6 * 4 * 4 / 3 : 0;
    nlohmann::json j{{"wanted", phoneCloudsWanted()}, {"on", phoneCloudsOn()}, {"progress", phoneCloudsProgress()}, {"share", c.share}, {"mb", (double)bytes / 1048576.0},
                     {"march", {c.w, c.h}}, {"flat", {c.fw, c.fh, c.farAge}}, {"bakes", c.bakes}, {"job", c.job}, {"moving", c.moving}, {"far", c.far}, {"stands", c.still > 16}, {"stands_not", {c.stillWhy, c.stillBy}}, {"behind", c.behind}};
    static const char *const kName[P::kStamps - 1] = {"maps", "storms", "march", "resolve", "points"};
    for (int i = 0; i < P::kStamps - 1; ++i)
        j["ms"][kName[i]] = {{"mean", c.msMean[i]}, {"most", c.msMost[i]}}, c.msMost[i] = 0.0f;
    for (int l = 0; l < (int)kLevels; ++l) // which are there, and which of them hold the place under the eye
        j["levels"].push_back(!c.level[l].ok ? 0 : (c.has >> l) & 1 ? 2 : 1);
    j["rain"] = phoneRainJson();
    if (phoneProtoWeather)
        j["storms"] = phoneStormsJson();
    return j;
}
