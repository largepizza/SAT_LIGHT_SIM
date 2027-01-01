// The terrain height clipmap (2026-11-10): shaders/include/terrain_clip.glsl has the design.
//
// The procedural terrain detail (terrain_detail.glsl: eight value octaves + the erosion octaves) is baked into
// kTcLevels nested, toroidal, observer-centred textures (terrain_clip_bake.comp), and the terrain marches of
// scene_depth.comp and sat_sky.frag (their TD_CLIPMAP variants) read it instead of evaluating it at every step.
// This file owns the textures, the bake pass and the window bookkeeping; the readers bind tcSet as set 1.
#include "SatelliteSim.h"
#include "../Phone.h"
#include "Log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace
{
VkImageView tcMakeArrayView(VkDevice dev, VkImage img, VkFormat fmt, uint32_t layers)
{
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(dev, &vi, nullptr, &v) != VK_SUCCESS)
        throw std::runtime_error("terrain clipmap: image view");
    return v;
}

void tcMakeArrayImage(VulkanContext &ctx, VkFormat fmt, uint32_t n, uint32_t layers, VkImage &img, VmaAllocation &mem)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {n, n, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, img, mem);
}

void tcArrayBarrier(VkCommandBuffer cmd, VkImage img, uint32_t layers, VkAccessFlags src, VkAccessFlags dst,
                    VkImageLayout from, VkImageLayout to, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

VkWriteDescriptorSet tcWrite(VkDescriptorSet s, uint32_t b, VkDescriptorType t, const VkDescriptorImageInfo *ii,
                             const VkDescriptorBufferInfo *bi)
{
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = s;
    w.dstBinding = b;
    w.descriptorCount = 1;
    w.descriptorType = t;
    w.pImageInfo = ii;
    w.pBufferInfo = bi;
    return w;
}

uint64_t tcMix(uint64_t h, float v)
{
    uint32_t u;
    std::memcpy(&u, &v, 4);
    h ^= (uint64_t)u + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}
} // namespace

// The images of the ground near the eye: the clipmap's two and the streamed tiles' (elevation, pictures, streets). Not held
// (tcGroundHeld_, setGroundHeld): placeholders of a few texels, so that every set and pipeline stays as it is.
void SatelliteSim::createTerrainGround(VulkanContext &ctx)
{
    const uint32_t n = tcGroundHeld_ ? kTcN : 1;
    tcMakeArrayImage(ctx, VK_FORMAT_R32_SFLOAT, n, kTcLevels, tcImgA, tcMemA);
    tcMakeArrayImage(ctx, VK_FORMAT_R16G16B16A16_SFLOAT, n, kTcLevels - kTcBFirst, tcImgB, tcMemB);
    tcViewA = tcMakeArrayView(ctx.device, tcImgA, VK_FORMAT_R32_SFLOAT, kTcLevels);
    tcViewB = tcMakeArrayView(ctx.device, tcImgB, VK_FORMAT_R16G16B16A16_SFLOAT, kTcLevels - kTcBFirst);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkClearColorValue zero{};
    for (VkImage img : {tcImgA, tcImgB})
    {
        const uint32_t layers = (uint32_t)(img == tcImgA ? kTcLevels : kTcLevels - kTcBFirst);
        VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        tcArrayBarrier(cmd, img, layers, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
    }
    ctx.endOneTimeCommands(cmd);
#if SAT_TERRAIN_STREAM
    createTerrainStream(ctx);
#endif
}

void SatelliteSim::destroyTerrainGround(VulkanContext &ctx)
{
#if SAT_TERRAIN_STREAM
    destroyTerrainStream(ctx);
#endif
    if (tcViewA) vkDestroyImageView(ctx.device, tcViewA, nullptr);
    if (tcViewB) vkDestroyImageView(ctx.device, tcViewB, nullptr);
    if (tcImgA) vkDestroyImage(ctx.device, tcImgA, nullptr);
    if (tcImgB) vkDestroyImage(ctx.device, tcImgB, nullptr);
    if (tcMemA) vmaFreeMem(ctx.device, tcMemA, nullptr);
    if (tcMemB) vmaFreeMem(ctx.device, tcMemB, nullptr);
    tcViewA = tcViewB = VK_NULL_HANDLE;
    tcImgA = tcImgB = VK_NULL_HANDLE;
    tcMemA = tcMemB = VK_NULL_HANDLE;
}

void SatelliteSim::writeTerrainGroundSets(VkDevice dev)
{
    const VkDescriptorType T = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    VkDescriptorImageInfo aS{tcSamplerA, tcViewA, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo bS{tcSamplerB, tcViewB, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo aI{VK_NULL_HANDLE, tcViewA, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo bI{VK_NULL_HANDLE, tcViewB, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet w[4] = {tcWrite(tcSet, 1, T, &aS, nullptr), tcWrite(tcSet, 2, T, &bS, nullptr),
                                       tcWrite(tcBakeSet, 3, I, &aI, nullptr), tcWrite(tcBakeSet, 4, I, &bI, nullptr)};
    frameSafeUpdateDescriptorSets(dev, 4, w, 0, nullptr);
    if (tcBakeSetAhead)
    {
        const VkWriteDescriptorSet wa[2] = {tcWrite(tcBakeSetAhead, 3, I, &aI, nullptr), tcWrite(tcBakeSetAhead, 4, I, &bI, nullptr)};
        frameSafeUpdateDescriptorSets(dev, 2, wa, 0, nullptr);
    }
#if SAT_TERRAIN_STREAM
    VkDescriptorImageInfo tiles{tcSamplerA, tsView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo colour{giSampler, giView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo stLight{stSampler, stLightView, VK_IMAGE_LAYOUT_GENERAL}, stNear{stFlatSampler, stNearView, VK_IMAGE_LAYOUT_GENERAL},
        stGainI{stFlatSampler, stGainView, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet wt[5] = {tcWrite(tcBakeSet, 6, T, &tiles, nullptr), tcWrite(tcSet, 5, T, &colour, nullptr),
                                        tcWrite(tcSet, 6, T, &stLight, nullptr), tcWrite(tcSet, 7, T, &stNear, nullptr),
                                        tcWrite(tcSet, 8, T, &stGainI, nullptr)};
    frameSafeUpdateDescriptorSets(dev, 5, wt, 0, nullptr);
    if (tcBakeSetAhead)
    {
        const VkWriteDescriptorSet wa = tcWrite(tcBakeSetAhead, 6, T, &tiles, nullptr);
        frameSafeUpdateDescriptorSets(dev, 1, &wa, 0, nullptr);
    }
#endif
}

// Phones only: Potato's sky (sat_sky_minimal.frag) draws the smooth Earth from the global maps and reads none of the ground
// near the eye, which is 317 MB of images and up to 30 MB of tiles a place. It is held only while something draws it; without
// it the CPU alone has the heights under the eye (updateEyeGround).
bool SatelliteSim::groundWanted() const
{
    return !phone::active() || !potatoSkyOn() || renderScaleNow < 0.999f;   // (below the full scale Potato draws the full sky)
}

void SatelliteSim::setGroundHeld(VulkanContext &ctx, bool held)
{
    ctx.drainFrames();
    const float was = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
#if SAT_TERRAIN_STREAM
    // The heights under the eye stay when the ground goes (updateEyeGround goes on with them): it does not move.
    std::vector<std::pair<TsSlot *, TsSlot>> stay;
    for (int k = 0; !held && k < kTsZooms; ++k)
        for (TsSlot &s : tsSlots[k])
            if (const glm::dvec2 at = tsEyeTile(k); s.ready && std::abs(s.x + 0.5 - at.x) < 1.0 && std::abs(s.y + 0.5 - at.y) < 1.0)
                stay.emplace_back(&s, std::move(s)), stay.back().second.want = -1;
#endif
    destroyTerrainGround(ctx);
    tcGroundHeld_ = held;
    createTerrainGround(ctx);   // (every tile slot empty)
#if SAT_TERRAIN_STREAM
    for (auto &[to, s] : stay) *to = std::move(s);
#endif
    writeTerrainGroundSets(ctx.device);
    tcAnchorValid = false;      // (every level baked anew)
    if (!held)
    {
        // For what still binds the set: no level, no tile.
        GpuTerrainClip u{};
        u.axU.w = (float)kTcLevels;
        std::memcpy(tcUboMapped, &u, sizeof(u));
        tcFinest = kTcLevels;
    }
#if SAT_TERRAIN_STREAM
    tsLastValid = false;
    tsMissing = giMissing = stMissing = 0;
    keepEyeOverGround(was, cpuTerrainHeightM(obsLatDeg, obsLonDeg));
    tsGroundNew_ = held;
#endif
    Log::line(std::string("ground near the eye: ") + (held ? "in" : "released"));
}

void SatelliteSim::createTerrainClip(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
    // The readers' set adds 7 samplers (clipmap A/B, the 3D sky_ap LUT, the pictures of the ground, the streets' three) to
    // sat_sky.frag's 16, keeping set 0 at the guaranteed Vulkan floor (build.md): on a 16-sampler device, tcSupported is false and the procedural/N_VIEW fallback runs.
    VkPhysicalDeviceProperties pp{};
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &pp);
    tcSupported = pp.limits.maxPerStageDescriptorSamplers >= 23 && pp.limits.maxPerStageDescriptorSampledImages >= 23;
    Log::line(std::string("terrain clipmap + 3D sky_ap: ") + (tcSupported ? "supported" : "not supported (<23 samplers a stage)"));
    if (!tcSupported)
        return;
    // The rasterized terrain depth (SatelliteSimTerrainRaster.cpp) adds binding 3, a storage image: sat_sky.frag's fifth
    // (22, 23, 25, 29 in its set 0), one past the guaranteed four. The clipmap variants of sat_sky.frag declare it, so a
    // device without it runs the procedural shaders (no real device with 18 samplers a stage has fewer than 8).
    trSupported = pp.limits.maxPerStageDescriptorStorageImages >= 5;
    if (!trSupported)
    {
        tcSupported = false;
        Log::line("terrain clipmap: not supported (4 storage images a stage)");
        return;
    }

    tcGroundHeld_ = !phone::active();   // (a phone: from the first frame that draws it)
    createTerrainGround(ctx);
    {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.addressModeU = si.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.maxLod = 0.0f;
        si.magFilter = si.minFilter = VK_FILTER_NEAREST;   // A: gathered, the weights are the shader's
        vkCreateSampler(dev, &si, nullptr, &tcSamplerA);
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        vkCreateSampler(dev, &si, nullptr, &tcSamplerB);
    }
    void *m = createMirrored(ctx, sizeof(GpuTerrainClip), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, tcUboBuf, tcUboMem, true,
                             "terrainClip");
    tcUboMapped = m;
    if (!tcGroundHeld_) static_cast<GpuTerrainClip *>(m)->axU.w = (float)kTcLevels; // (no level to read)
    const bool aheadToo = SAT_TERRAIN_STREAM && phone::active();   // (the bakes for a flight's end)
    if (aheadToo)
    {
        tcAheadMapped[0] = createMirrored(ctx, sizeof(GpuTerrainClip), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, tcAheadBuf[0], tcAheadMem[0], false, "terrainClipAhead");
        tcAheadMapped[1] = createMirrored(ctx, sizeof(GpuCloudParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, tcAheadBuf[1], tcAheadMem[1], false, "cloudParamsAhead");
    }

    // The readers' set (set 1 of the scene-depth, sky and terrain-raster pipeline layouts): 0 the UBO, 1 A, 2 B,
    // 3 the rasterized terrain's distance (sat_sky.frag's imageLoad), and 4 the Phase 4 3D sky_ap RGBA16F LUT.
    {
        const VkShaderStageFlags st = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;
        const VkShaderStageFlags fc = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutBinding b[9] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},
                                             {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                             {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                             {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fc, nullptr},    // the ground's colour tiles (the sky pass, water_land.comp)
                                             {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fc, nullptr},    // the streets: light, near, gain
                                             {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fc, nullptr},
                                             {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, fc, nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = SAT_TERRAIN_STREAM ? 9 : 5;
        li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &tcSetLayout);
    }
    // The bake's set: 0 / 1 the elevation and water-class maps, 2 CloudParams, 3 / 4 A and B (storage), 5 the UBO.
    {
        const VkShaderStageFlags st = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutBinding b[7] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr},
                                             {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},
                                             {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, st, nullptr},
                                             {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, st, nullptr},
                                             {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st, nullptr},
                                             {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, st, nullptr}};   // the elevation tiles
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = SAT_TERRAIN_STREAM ? 7 : 6;
        li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &tcBakeLayout);
    }
    {
        const uint32_t two = aheadToo ? 1u : 0u;
        VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3 + 2 * two},
                                      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 10 + 3 * two},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 + 2 * two}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 2 + two;
        pi.poolSizeCount = 3;
        pi.pPoolSizes = ps;
        vkCreateDescriptorPool(dev, &pi, nullptr, &tcPool);
        VkDescriptorSetLayout lays[3] = {tcSetLayout, tcBakeLayout, tcBakeLayout};
        VkDescriptorSet sets[3] = {};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = tcPool;
        ai.descriptorSetCount = 2 + two;
        ai.pSetLayouts = lays;
        vkAllocateDescriptorSets(dev, &ai, sets);
        tcSet = sets[0];
        tcBakeSet = sets[1];
        tcBakeSetAhead = sets[2];
    }
    {
        VkDescriptorBufferInfo ubo{tcUboBuf, 0, sizeof(GpuTerrainClip)};
        VkDescriptorBufferInfo cpUbo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
        VkDescriptorImageInfo elev{earthElevSampler ? earthElevSampler : noiseSampler,
                                   earthElevView ? earthElevView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo spec{earthSpecSampler ? earthSpecSampler : noiseSampler,
                                   earthSpecView ? earthSpecView : noiseTexView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        // Placeholder 3D texture for tcSet binding 4 (skyApTex) until ensureSkyAp() creates the real 160x154x96 volume.
        VkDescriptorImageInfo apDummy{skyApSampler ? skyApSampler : (cv2ClampSampler ? cv2ClampSampler : tcSamplerB),
                                      skyApView ? skyApView : (cv2BvDummyView ? cv2BvDummyView : auroraNoiseView),
                                      (skyApView || cv2BvDummyView) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorType U = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, T = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        VkWriteDescriptorSet w[] = {tcWrite(tcSet, 0, U, nullptr, &ubo),      tcWrite(tcSet, 4, T, &apDummy, nullptr),
                                    tcWrite(tcBakeSet, 0, T, &elev, nullptr), tcWrite(tcBakeSet, 1, T, &spec, nullptr),
                                    tcWrite(tcBakeSet, 2, U, nullptr, &cpUbo), tcWrite(tcBakeSet, 5, U, nullptr, &ubo)};
        frameSafeUpdateDescriptorSets(dev, (uint32_t)(sizeof(w) / sizeof(w[0])), w, 0, nullptr);
        if (tcBakeSetAhead)
        {
            const VkDescriptorBufferInfo uboA{tcAheadBuf[0], 0, sizeof(GpuTerrainClip)}, cpA{tcAheadBuf[1], 0, sizeof(GpuCloudParams)};
            const VkWriteDescriptorSet wa[4] = {tcWrite(tcBakeSetAhead, 0, T, &elev, nullptr), tcWrite(tcBakeSetAhead, 1, T, &spec, nullptr),
                                                tcWrite(tcBakeSetAhead, 2, U, nullptr, &cpA), tcWrite(tcBakeSetAhead, 5, U, nullptr, &uboA)};
            frameSafeUpdateDescriptorSets(dev, 4, wa, 0, nullptr);
        }
        writeTerrainGroundSets(dev);
    }
    {
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TerrainClipBakePC)};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &tcBakeLayout;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &li, nullptr, &tcBakePipeLayout);
        VkShaderModule mod = ctx.loadShader("shaders/terrain_clip_bake.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = mod;
        ci.stage.pName = "main";
        ci.layout = tcBakePipeLayout;
        const VkResult r = vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &tcBakePipeline);
        vkDestroyShaderModule(dev, mod, nullptr);
        if (r != VK_SUCCESS)
            throw std::runtime_error("terrain clipmap: bake pipeline");
    }
    tcAnchorValid = false;
}

void SatelliteSim::destroyTerrainClip(VulkanContext &ctx)
{
    VkDevice dev = ctx.device;
#if SAT_TERRAIN_STREAM
    if (tsThread.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(tsMutex);
            tsQuit = true;
        }
        tsCv.notify_all();
        tsThread.join();
    }
#endif
    destroyTerrainGround(ctx);
    if (tcBakePipeline) vkDestroyPipeline(dev, tcBakePipeline, nullptr);
    if (tcBakePipeLayout) vkDestroyPipelineLayout(dev, tcBakePipeLayout, nullptr);
    if (tcPool) vkDestroyDescriptorPool(dev, tcPool, nullptr);
    if (tcSetLayout) vkDestroyDescriptorSetLayout(dev, tcSetLayout, nullptr);
    if (tcBakeLayout) vkDestroyDescriptorSetLayout(dev, tcBakeLayout, nullptr);
    if (tcSamplerA) vkDestroySampler(dev, tcSamplerA, nullptr);
    if (tcSamplerB) vkDestroySampler(dev, tcSamplerB, nullptr);
    if (tcUboBuf) destroyMirrored(ctx, tcUboBuf, tcUboMem, tcUboMapped);
    for (int k = 0; k < 2; ++k)
        if (tcAheadBuf[k]) destroyMirrored(ctx, tcAheadBuf[k], tcAheadMem[k], tcAheadMapped[k]);
    tcBakePipeline = VK_NULL_HANDLE;
    tcBakePipeLayout = VK_NULL_HANDLE;
    tcPool = VK_NULL_HANDLE;
    tcSetLayout = tcBakeLayout = VK_NULL_HANDLE;
    tcSamplerA = tcSamplerB = VK_NULL_HANDLE;
    tcSet = tcBakeSet = tcBakeSetAhead = VK_NULL_HANDLE;
}

// The detail's noise lattice at a place on the sea-level sphere, and that place as a DEM texel (GpuCloudParams; the shaders' obsECEFDir must be `at`).
void SatelliteSim::fillTerrainAnchor(GpuCloudParams &cp, const glm::vec3 &at) const
{
    const double kCell = 2048.0;
    const glm::dvec3 d = glm::normalize(glm::dvec3(at));
    const glm::dvec3 sea = d * 6371000.0; // common.glsl R_EARTH
    const glm::dvec3 cell = glm::floor(sea / kCell);
    const glm::dvec3 rel = sea - cell * kCell;
    cp.terrainAnchorRel = glm::vec4(glm::vec3(rel), 0.0f);
    cp.terrainAnchorCell = glm::vec4(glm::vec3(cell), 0.0f);
    // The same point as a DEM texel coordinate, in double (texel centres at +0.5).
    const double lon = std::atan2(d.y, d.x), lat = std::asin(std::clamp(d.z, -1.0, 1.0));
    const double W = (double)std::max(1, earthElevW), Hh = (double)std::max(1, earthElevH);
    const double tx = (lon + glm::pi<double>()) / (2.0 * glm::pi<double>()) * W - 0.5;
    const double ty = (0.5 * glm::pi<double>() - lat) / glm::pi<double>() * Hh - 0.5;
    cp.terrainObsTexel = glm::vec4((float)std::floor(tx), (float)std::floor(ty),
                                   (float)(tx - std::floor(tx)), (float)(ty - std::floor(ty)));
}

// A phone's flight (Go to, a hop, home again) takes 0.8 - 2.5 s and passes over ground at up to 1500 km/s: what was baked and uploaded for the
// place just left, and one whole level a frame for each place on the way (every 300 km a new anchor), were half of its frames' work, and none of
// it was ever seen. So until the eye is 300 km from the anchor it sees what is there, and from then on all work is for the flight's end, spread
// over the time that is left; the readers have the global maps until they are over ground that is there.
SatelliteSim::GroundFlight SatelliteSim::groundInFlight(const glm::dvec3 &eye)
{
    groundSpot_ = {eye, obsHeightOffset, obsTerrainH, obsLatDeg, obsLonDeg};
    if (!phoneGround() || !groundFlightOn_ || !tcBakeSetAhead || !followActive || followFlight == 0 || !tcAnchorValid || glm::length(followFlightTo) < 1.0)
        return GroundFlight::None;
    const double far = std::cos(300000.0 / 6371000.0);
    const glm::dvec3 end = glm::normalize(followFlightTo);
    // (Home from near by: the ground there is the ground here.)
    const bool ahead = groundFlight_ == GroundFlight::Ahead || glm::dot(followFlight == 1 ? eye : end, tcAxU) < far;
    if (!ahead)
        return followFlight == 1 ? GroundFlight::Leaving : GroundFlight::None;
    GroundSpot &s = groundSpot_;
    s.up = end;
    s.lat = (float)glm::degrees(std::asin(std::clamp(end.z, -1.0, 1.0)));
    s.lon = (float)glm::degrees(std::atan2(end.y, end.x));
    s.terrain = cpuTerrainHeightM(s.lat, s.lon);
    s.height = (float)(glm::length(followFlightTo) - 6371000.0);
    return GroundFlight::Ahead;
}

// Once a frame, before the scene-depth passes: the UBO for this frame's observer, and the bake of every texel that
// entered a level's window.
//
// A level's window is the kTcN x kTcN texels centred on the observer's cell; what was baked last frame and is still
// inside stays (a texel's content is a function of its absolute cell), so a moving observer bakes the two strips that
// came in. A level whose window moved by half its width or more in one frame is left unbaked (it would be rebaked
// whole every frame) and the readers start at the next level (tcAxU.w): fast flight near the ground.
// The finest level worth keeping comes from the eye's height above the ground: the geometry LOD is at least 1.2% of
// the distance, so from 5 km up nothing reads the 8-m level.
// Everything is rebaked when what the detail is made of changes (the terrain sliders, the launch pads' graded ground)
// and when the observer is 300 km from the anchor (the plane's foreshortening there is 0.1%).
void SatelliteSim::recordTerrainClip(VkCommandBuffer cmd, VulkanContext &ctx, const glm::vec3 &obsDirF, const GpuCloudParams &eyeCp)
{
    tcBakedTexels = 0;
    phoneShort_.groundPieces = phoneShort_.groundGroups = phoneShort_.groundUploads = phoneShort_.groundDraws = 0;
    if (!tcSupported || !tcUboMapped)
        return;
    if (const bool want = groundWanted(); want != tcGroundHeld_)
        setGroundHeld(ctx, want);
    if (!tcGroundHeld_)
    {
#if SAT_TERRAIN_STREAM
        updateEyeGround(glm::normalize(glm::dvec3(obsDirF)));
#endif
        return;
    }
    const double R = 6371000.0;   // common.glsl R_EARTH
    const glm::dvec3 eyeUp = glm::normalize(glm::dvec3(obsDirF));
    groundFlight_ = groundInFlight(eyeUp);
    const bool ahead = groundFlight_ == GroundFlight::Ahead, leaving = groundFlight_ == GroundFlight::Leaving;
    const double flightDt = std::max(followFlightT - tcFlightT_, 1e-3);
    tcFlightT_ = followFlightT;
    const glm::dvec3 up = groundSpot_.up;   // (the eye's place, but for a phone's flight)
    if (ahead)
    {
        GpuCloudParams &c = *static_cast<GpuCloudParams *>(tcAheadMapped[1]);
        std::memcpy((void *)&c, (const void *)&eyeCp, sizeof(c));
        fillTerrainAnchor(c, glm::vec3(up));
        launchFillPadParams(c, glm::vec3(up));
        weatherFillSeaParams(c, glm::vec3(up));
        ctx.mirrorDirty(&c, 0, sizeof(c));
    }
    const GpuCloudParams &cp = ahead ? *static_cast<const GpuCloudParams *>(tcAheadMapped[1]) : eyeCp;

    uint64_t ep = 0x1234ull;
    for (float v : {cp.terrainDetailStrength, cp.terrainDetailAmpM, cp.terrainDetailGain, cp.terrainDetailErode,
                    cp.terrainErosion.x, cp.terrainErosion.y, cp.envMainObsDir.w, cp.padInfo.w})
        ep = tcMix(ep, v);
    ep = tcMix(ep, terrainStreamActive() ? 1.0f : 0.0f);
    for (int k = 0; k < (int)(cp.padInfo.w + 0.5f) && k < (int)(sizeof(cp.padAux) / sizeof(cp.padAux[0])); ++k)
    {
        ep = tcMix(ep, cp.padAux[k].x);
        ep = tcMix(ep, cp.padAux[k].y);
        ep = tcMix(ep, cp.padAux[k].z);
    }
    if (leaving)
        ep = tcEpoch;   // (the pads near the eye come and go on the way)
    const bool away = !tcAnchorValid || glm::dot(up, tcAxU) < std::cos(300000.0 / R);
    const bool reset = away || (ep != tcEpoch && !(SAT_TERRAIN_STREAM && phone::active()));
#if SAT_TERRAIN_STREAM
    if (!reset && ep != tcEpoch)
    {
        // (all levels in one frame are half a second of a phone's GPU, two when it is warm: they stay as they are and
        // are made anew in turn, below)
        tcEpoch = ep;
        for (int j = 0; j < kTcLevels; ++j)
            if (tcWinValid[j])
                tcDirty[j] = {true, tcWinX[j], tcWinY[j], tcWinX[j] + kTcN, tcWinY[j] + kTcN};
        tcPhoneBake_ = TcDirty{};
        tcBuild_ = -1;
    }
#endif
    if (reset)
    {
        tcAxU = up;
        glm::dvec3 e = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
        if (glm::length(e) < 1e-6)
            e = glm::dvec3(1.0, 0.0, 0.0);
        tcAxE = glm::normalize(e);
        tcAxN = glm::cross(tcAxU, tcAxE);
        tcAnchorValid = true;
        tcEpoch = ep;
        for (int j = 0; j < kTcLevels; ++j)
            tcWinValid[j] = false;
        tcPrevValid = false;
#if SAT_TERRAIN_STREAM
        for (TcDirty &d : tcDirty)
            d = TcDirty{};
        tcPhoneBake_ = TcDirty{};
        tcBuild_ = -1;
#endif
    }
    const double ox = R * glm::dot(up, tcAxE), oy = R * glm::dot(up, tcAxN), oz = R * glm::dot(up, tcAxU);
    const double moved = tcPrevValid ? std::max(std::abs(ox - tcPrevOx), std::abs(oy - tcPrevOy)) : 0.0;
    tcPrevOx = ox;
    tcPrevOy = oy;
    tcPrevValid = true;

    // The finest level worth baking: the geometry LOD is at least 1.2% of the distance, so nothing nearer than the
    // nearest ground reads a finer level. The nearest ground from the CPU's DEM: under the eye, and on five rings round
    // it (a quarter to four times the eye's height above the ground, eight bearings each): an eye 900 m over an Alpine
    // valley floor has the valley's wall 300 m away, and half the height under it (the first cut) left that wall on a
    // level without its finest octaves for the first frames of a climb. The detail's own relief (its octave-0
    // amplitude x 2) counts as ground, and 0.7 of the distance is taken.
    int finest = 0;
    {
        const double relief = 2.0 * (double)cp.terrainDetailAmpM * (double)cp.terrainDetailStrength;
        const GroundSpot &at = groundSpot_;
        const double eyeH   = (double)std::max(at.terrain, at.height) + 2.0;
        const double agl    = std::max(eyeH - ((double)at.terrain + relief), 0.0);
        double dMin = agl;
        if (agl > 0.0)
        {
            const double latR = glm::radians((double)at.lat), cosLat = std::max(std::cos(latR), 0.02);
            const double base = std::max(agl, 100.0);
            for (int ring = 0; ring < 5 && dMin > 0.0; ++ring)
            {
                const double r = base * 0.25 * std::exp2((double)ring);
                for (int b8 = 0; b8 < 8; ++b8)
                {
                    const double az = (b8 + 0.5 * (ring & 1)) * (glm::pi<double>() / 4.0);
                    const double dLat = glm::degrees(r * std::cos(az) / R), dLon = glm::degrees(r * std::sin(az) / (R * cosLat));
                    const double h = (double)cpuTerrainHeightM((float)((double)at.lat + dLat), (float)((double)at.lon + dLon)) + relief;
                    dMin = std::min(dMin, h >= eyeH ? r : std::sqrt(r * r + (eyeH - h) * (eyeH - h)));
                }
            }
        }
        finest = std::clamp((int)std::floor(std::log2(std::max(0.012 * 0.7 * dMin / kTcLod0, 1.0))), 0, kTcLevels - 1);
    }

    GpuTerrainClip u{};
    int64_t cellX[kTcLevels], cellY[kTcLevels];
    for (int j = 0; j < kTcLevels; ++j)
    {
        const double texel = kTcLod0 * std::exp2((double)j) / 3.0;
        const double fx = std::floor(ox / texel), fy = std::floor(oy / texel);
        cellX[j] = (int64_t)fx;
        cellY[j] = (int64_t)fy;
        u.level[j] = glm::vec4((float)(((cellX[j] % kTcN) + kTcN) % kTcN), (float)(((cellY[j] % kTcN) + kTcN) % kTcN),
                               (float)(ox / texel - fx), (float)(oy / texel - fy));
        u.cell[j] = glm::ivec4((int)cellX[j], (int)cellY[j], 0, 0);
        // (A level the observer crosses half of in a frame is not kept. In short pieces, a sixteenth of one, and none is begun
        // at more than half of that: what comes into all levels in a frame is then a quarter of a level at most.)
        const double crossed = !phoneGround() || j == kTcLevels - 1 ? 0.5 * kTcN : tcWinValid[j] || j == tcBuild_ ? kTcN / 16.0 : kTcN / 32.0;
        if (moved / texel >= crossed)
        {
            tcWinValid[j] = false;
            finest = std::max(finest, std::min(j + 1, kTcLevels - 1));
        }
    }
    // (No bake without the detail: the readers do not look, and switching it on changes the epoch.)
    // (With streamed elevation the clipmap holds the ground itself: baked whatever the detail.)
    const bool active = terrainClipActive() && (SAT_TERRAIN_STREAM || cp.terrainDetailStrength > 0.0f);
    tcFinest = finest;
    u.axE = glm::vec4(glm::vec3(tcAxE), 0.0f);
    u.axN = glm::vec4(glm::vec3(tcAxN), 0.0f);
    u.axU = glm::vec4(glm::vec3(tcAxU), (float)finest);
    u.obs = glm::vec4((float)ox, (float)oy, (float)oz, 0.0f);
#if SAT_TERRAIN_STREAM
    updateTerrainStream(cmd, ctx, up, finest, u);
#endif
    // Ahead: the readers' numbers are the eye's, and a level follows the eye instead of the spot once the two are within a strip of each other.
    GpuTerrainClip r = u;
    int64_t eyeX[kTcLevels], eyeY[kTcLevels];
    std::copy(cellX, cellX + kTcLevels, eyeX);
    std::copy(cellY, cellY + kTcLevels, eyeY);
    if (ahead)
    {
        const double ex = R * glm::dot(eyeUp, tcAxE), ey = R * glm::dot(eyeUp, tcAxN);
        r.obs = glm::vec4((float)ex, (float)ey, (float)(R * glm::dot(eyeUp, tcAxU)), u.obs.w);
        for (int j = 0; j < kTcLevels; ++j)
        {
            const double texel = kTcLod0 * std::exp2((double)j) / 3.0, fx = std::floor(ex / texel), fy = std::floor(ey / texel);
            eyeX[j] = (int64_t)fx;
            eyeY[j] = (int64_t)fy;
            r.level[j] = glm::vec4((float)(((eyeX[j] % kTcN) + kTcN) % kTcN), (float)(((eyeY[j] % kTcN) + kTcN) % kTcN), (float)(ex / texel - fx), (float)(ey / texel - fy));
            r.cell[j] = glm::ivec4((int)eyeX[j], (int)eyeY[j], 0, 0);
            if (std::abs(eyeX[j] - cellX[j]) < kTcN / 16 && std::abs(eyeY[j] - cellY[j]) < kTcN / 16)
                cellX[j] = eyeX[j], cellY[j] = eyeY[j];
        }
#if SAT_TERRAIN_STREAM
        const auto psi = [](double z) { return std::asinh(std::tan(std::clamp(std::asin(std::clamp(z, -1.0, 1.0)), -1.4835, 1.4835))); };
        const double dLon = std::remainder(std::atan2(eyeUp.y, eyeUp.x) - std::atan2(up.y, up.x), glm::two_pi<double>()), dPsi = psi(eyeUp.z) - psi(up.z);
        const double cosE = std::max(std::sqrt(std::max(1.0 - eyeUp.z * eyeUp.z, 0.0)), 0.02);
        for (glm::vec4 &g : r.giPx)
            g = glm::vec4(g.x + (float)(dLon * g.z), g.y - (float)(dPsi * g.z), g.z, (float)(R * cosE / g.z));
#endif
    }
    // A phone bakes one whole level a frame, the coarsest that is missing first; until the last one is there the ground is
    // read from the levels that are.
    // In short pieces (phoneGround) it takes some frames: tcBuild_, whose window stays where it was begun until it is whole.
    int whole = -1, ready = finest;
    const bool pieces = phoneGround();
    bool none = pieces;     // nothing to stand on yet: the coarsest in one frame
    if (pieces && !leaving)
    {
        for (int j = kTcLevels - 1; j >= finest && whole < 0; --j)
            if (const bool lies = std::abs(cellX[j] - kTcN / 2 - tcWinX[j]) < kTcN / 2 && std::abs(cellY[j] - kTcN / 2 - tcWinY[j]) < kTcN / 2; !tcWinValid[j] || !lies)
            {
                whole = j;
                if (tcBuild_ != j || !lies)
                {
                    tcBuild_ = j, tcBuildRows_ = 0;
                    tcWinX[j] = cellX[j] - kTcN / 2, tcWinY[j] = cellY[j] - kTcN / 2;
#if SAT_TERRAIN_STREAM
                    tcDirty[j] = TcDirty{};     // (the tiles that come while it is baked count again)
                    if (tcPhoneLevel_ == j)
                        tcPhoneBake_ = TcDirty{};
#endif
                }
                tcWinValid[j] = false;
            }
            else
                none = false;
        if (whole < 0)
            tcBuild_ = -1;
        ready = whole < 0 ? finest : std::min(whole + 1, kTcLevels - 1);     // (whole itself once its last rows are in, below)
        u.axU.w = (float)ready;
    }
    else if (phone::active() && !leaving)
    {
        for (int j = kTcLevels - 1; j >= finest && whole < 0; --j)
            if (!tcWinValid[j] || std::abs(cellX[j] - kTcN / 2 - tcWinX[j]) >= kTcN || std::abs(cellY[j] - kTcN / 2 - tcWinY[j]) >= kTcN)
                whole = j;
        for (int j = finest; j < whole; ++j)
            if (!tcWinValid[j])
                ready = whole;
        if (whole >= 0)
            ready = std::max(ready, whole);
        u.axU.w = (float)ready;
    }
    r.axU.w = u.axU.w;
    std::memcpy(tcUboMapped, &r, sizeof(r));
    if (ahead)
    {
        std::memcpy(tcAheadMapped[0], &u, sizeof(u));
        ctx.mirrorDirty(tcAheadMapped[0], 0, sizeof(u));
    }
    if (!active)
    {
        for (int j = 0; j < kTcLevels; ++j)
            tcWinValid[j] = false;
        return;
    }

    bool bound = false;
    const bool together = pieces && phoneShort_.ground == 2;
    uint32_t held = 0;      // together: groups in the submit so far
    TerrainClipBakePC pc{};
    pc.obsECEFDir = glm::vec4(glm::vec3(up), 0.0f);
    auto bake = [&](int j, int64_t x0, int64_t y0, int64_t w, int64_t h)
    {
        if (w <= 0 || h <= 0)
            return;
        if (!bound)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tcBakePipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tcBakePipeLayout, 0, 1, ahead ? &tcBakeSetAhead : &tcBakeSet, 0, nullptr);
            bound = true;
        }
        pc.lvl = glm::ivec4(j, 0, 0, 0);
        tcBakedTexels += (uint32_t)(w * h);
        const int64_t across = (w + 7) / 8, rows = pieces ? std::max<int64_t>((int64_t)kGroundPiece / across, 1) * 8 : h;
        if (!together)
            phoneApart(cmd, true);
        for (; h > 0; y0 += rows, h -= rows)
        {
            const int64_t now = std::min(h, rows);
            const uint32_t groups = (uint32_t)(across * ((now + 7) / 8));
            if (together && held != 0 && held + groups > kGroundPiece)
                phoneDrawCut(cmd), held = 0;
            held += groups;
            pc.rect = glm::ivec4((int)x0, (int)y0, (int)w, (int)now);
            vkCmdPushConstants(cmd, tcBakePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (uint32_t)across, (uint32_t)((now + 7) / 8), 1);
            ++phoneShort_.groundPieces;
            phoneShort_.groundGroups += groups;
        }
        if (!together)
            phoneApart(cmd, false);
    };
    // What came into a level's window since it was baked: the columns over the whole height, then the rows over the columns kept.
    const auto strips = [&](int j)
    {
        const int64_t N = kTcN, x0 = cellX[j] - N / 2, y0 = cellY[j] - N / 2;
        const int64_t dx = x0 - tcWinX[j], dy = y0 - tcWinY[j];
        if (dx > 0) bake(j, tcWinX[j] + N, y0, dx, N);
        if (dx < 0) bake(j, x0, y0, -dx, N);
        const int64_t kx0 = std::max(x0, tcWinX[j]), kw = N - std::abs(dx);
        if (dy > 0) bake(j, kx0, tcWinY[j] + N, kw, dy);
        if (dy < 0) bake(j, kx0, y0, kw, -dy);
        tcWinX[j] = x0;
        tcWinY[j] = y0;
    };
    if (pieces)
    {
        phoneGroundCut(cmd);    // (the tiles just uploaded)
        for (int j = finest; j < kTcLevels; ++j)
            if (tcWinValid[j])
                strips(j);
        if (whole >= 0)
        {
            const int left = (int)kGroundMost - (int)phoneShort_.groundGroups;
            // (The ground much coarser than it should be, after a jump: a level a frame, in as many pieces.)
            int rows = none || whole - finest >= 4 ? kTcN : std::max(left, (int)kGroundPiece) / (kTcN / 8) * 8;
            if (ahead)
            {
                // (Nobody stands on it yet: as many pieces a frame as end with the flight, half a level at most.)
                const double due = std::max(followFlightDur * 0.85 - followFlightT, 1e-3);
                const double open = (double)(whole - finest + 1) * (kTcN / 128) - tcBuildRows_ / 128;
                rows = std::clamp((int)std::ceil(open * flightDt / due), 1, 4) * 128;
            }
            bake(whole, tcWinX[whole], tcWinY[whole] + tcBuildRows_, kTcN, std::min(rows, kTcN - tcBuildRows_));
            tcBuildRows_ += rows;
            if (tcBuildRows_ >= kTcN)
            {
                tcWinValid[whole] = true;
                tcBuild_ = -1;
                strips(whole);
                static_cast<GpuTerrainClip *>(tcUboMapped)->axU.w = (float)whole;
            }
        }
        if (ahead || leaving)
        {
            // What the eye may read: the levels that lie round it, from the coarsest on.
            int from = kTcLevels;
            while (from > finest && tcWinValid[from - 1] && tcWinX[from - 1] == eyeX[from - 1] - kTcN / 2 && tcWinY[from - 1] == eyeY[from - 1] - kTcN / 2)
                --from;
            GpuTerrainClip &g = *static_cast<GpuTerrainClip *>(tcUboMapped);
            g.axU.w = (float)from;
#if SAT_TERRAIN_STREAM
            if (ahead && from == kTcLevels)
                g.obs.w = g.stPar.x = 0.0f;     // (the pictures and the streets of a place far away)
#endif
        }
    }
    else
    for (int j = finest; j < kTcLevels; ++j)
    {
        const int64_t N = kTcN, x0 = cellX[j] - N / 2, y0 = cellY[j] - N / 2;
        const int64_t dx = x0 - tcWinX[j], dy = y0 - tcWinY[j];
        if (!tcWinValid[j] || std::abs(dx) >= N || std::abs(dy) >= N)
        {
            if (whole >= 0 && j != whole)
            {
                tcWinValid[j] = false;
                continue;
            }
            bake(j, x0, y0, N, N);
#if SAT_TERRAIN_STREAM
            tcDirty[j] = TcDirty{};   // (just baked from the tiles as they are)
            if (tcPhoneLevel_ == j)
                tcPhoneBake_ = TcDirty{};
#endif
        }
        else
        {
            strips(j);
        }
        tcWinValid[j] = true;
        tcWinX[j] = x0;
        tcWinY[j] = y0;
    }
#if SAT_TERRAIN_STREAM
    // What the tiles that arrived changed, a few million texels a frame, the levels in turn. A phone (tiles come in for a
    // minute, and a level is 30-57 ms on an S22): one level at a time, a sixth of it a frame; what arrives for it meanwhile
    // waits for its next turn. The scene depth is made anew when a level is done (tcBakesDone_).
    const int first = tcDirtyNext;
    const uint32_t most = phone::active() ? 0u : 3u * kTcN * kTcN;
    if (bound)
        ++tcBakesDone_;
    if (phone::active() && !leaving && (pieces ? phoneShort_.groundGroups + kTcN * kTcN / 6 / 64 <= kGroundMost : tcBakedTexels < kTcN * kTcN / 12))
    {
        TcDirty &b = tcPhoneBake_;
        for (int n = 0; n < kTcLevels && !b.any; ++n)
        {
            const int j = (first + n) % kTcLevels;
            if (pieces && j >= finest && !tcWinValid[j])
                continue;       // (being baked whole: what came meanwhile is for afterwards)
            if (tcDirty[j].any && j >= finest)
                b = tcDirty[j], tcPhoneLevel_ = j, tcDirtyNext = j + 1;
            else if (tcDirty[j].any)
                tcWinValid[j] = false;   // (a level not in use is baked whole when it comes back)
            tcDirty[j] = TcDirty{};
        }
        if (pieces && b.any && !tcWinValid[tcPhoneLevel_])
            b = TcDirty{};      // (crossed too fast since: it is baked whole)
        if (b.any && tcPhoneLevel_ >= finest)
        {
            const int j = tcPhoneLevel_;
            const int64_t x0 = std::max(b.x0, tcWinX[j]), x1 = std::min(b.x1, tcWinX[j] + kTcN);
            const int64_t y0 = std::max(b.y0, tcWinY[j]), y1 = std::min(b.y1, tcWinY[j] + kTcN);
            const int64_t rows = x1 > x0 ? std::max<int64_t>((int64_t)kTcN * kTcN / 6 / (x1 - x0) & ~7ll, 8) : 0;
            bake(j, x0, y0, x1 - x0, std::min(y1 - y0, rows));
            b.y0 = y0 + rows;
            if (rows == 0 || b.y0 >= y1)
                b = TcDirty{}, ++tcBakesDone_;
        }
        else if (b.any)
            tcWinValid[tcPhoneLevel_] = false, b = TcDirty{};
    }
    for (int n = 0; n < kTcLevels && tcBakedTexels < most; ++n)
    {
        const int j = (first + n) % kTcLevels;
        TcDirty &d = tcDirty[j];
        if (!d.any)
            continue;
        if (j >= finest)
        {
            const int64_t x0 = std::max(d.x0, tcWinX[j]), y0 = std::max(d.y0, tcWinY[j]);
            bake(j, x0, y0, std::min(d.x1, tcWinX[j] + kTcN) - x0, std::min(d.y1, tcWinY[j] + kTcN) - y0);
            tcDirtyNext = j + 1;
        }
        d = TcDirty{};   // (a level not in use is baked whole when it comes back)
        if (j < finest)
            tcWinValid[j] = false;
    }
#endif
    phoneShort_.groundMost = std::max(phoneShort_.groundMost, phoneShort_.groundGroups);
    if (together && held != 0)
        phoneDrawCut(cmd);
    if (followFlight != 0)
    {
        ++groundFlightDone_[0];
        groundFlightDone_[1] += phoneShort_.groundPieces;
        groundFlightDone_[2] += phoneShort_.groundUploads;
    }
    if (bound)
        ++tcBakes;
    if (bound)
        for (VkImage img : {tcImgA, tcImgB})
            tcArrayBarrier(cmd, img, (uint32_t)(img == tcImgA ? kTcLevels : kTcLevels - kTcBFirst), VK_ACCESS_SHADER_WRITE_BIT,
                           VK_ACCESS_SHADER_READ_BIT,
                           VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT);   // (+ the terrain raster's vertices)
}
