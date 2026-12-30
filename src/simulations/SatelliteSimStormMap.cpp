// CONGESTUS STORMS (clouds_v2.storm_model 2; docs/subsystems/weather.md "Congestus storms"): the map round the eye that holds
// every storm as one surface of growing cumulus towers (shaders/cloud_v2_stormmap.comp makes it, cv2_stormmap.glsl reads it).
//
// Six nested levels of 512 x 512 columns, 150 m a voxel in the finest and twice as wide each time, in seven slots: a level is made
// again in the spare slot, a few rows of tiles a frame, and swapped in when it is whole. Its content depends on the place and the
// sim time alone, so what is drawn does not depend on the way there, but for a surface up to ~2 s old at 1x. After a jump in time
// (and for an exported picture) all six are made in one frame. A level's plane stands on the map frame; when the eye has moved a
// fifth of its half width, its next making is centred on the eye again.
#include "SatelliteSim.h"

#include "../FrameProfile.h"
#include "../Log.h"
#include "../VulkanContext.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>

namespace
{
constexpr double kRe = 6371000.0;
constexpr uint32_t kCgNX = 512, kCgNZ = 64, kCgLevels = 6, kCgSlots = 7;   // = cv2_stormmap.glsl
constexpr uint32_t kTiles = kCgNX / 8;
constexpr double kVox0 = 150.0;                                            // m, the finest level's voxel
struct GpuJobs { glm::vec4 o[kCgLevels], e[kCgLevels]; glm::ivec4 day; glm::vec4 time; };
static_assert(sizeof(GpuJobs) == 224, "GpuJobs == cloud_v2_stormmap.comp StormMapJobs");
struct GpuStat { glm::uvec4 s[kCgLevels]; uint32_t pic[kCgLevels][16384]; };   // == StormMapStat

void barrier(VkCommandBuffer cmd, VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, sa, da};
    vkCmdPipelineBarrier(cmd, ss, ds, 0, 1, &mb, 0, nullptr, 0, nullptr);
}
}

struct SatelliteSim::StormMap
{
    VkImage imgM = VK_NULL_HANDLE, imgV = VK_NULL_HANDLE;
    VmaAllocation memM = VK_NULL_HANDLE, memV = VK_NULL_HANDLE, bufMem = VK_NULL_HANDLE;
    VkImageView viewM = VK_NULL_HANDLE, viewV = VK_NULL_HANDLE;
    VkSampler samp = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE, statBuf = VK_NULL_HANDLE;
    VmaAllocation statMem = VK_NULL_HANDLE;
    void *stat = nullptr;            // GpuStat: what the last making of every level wrote
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    struct Level { glm::dvec3 c{0, 0, 1}, e{1, 0, 0}; int slot = -1; double t = -1e300; };
    Level lev[kCgLevels], next;      // next: the one being made
    int job = -1, spare = kCgLevels;
    uint32_t row = 0;
    bool live = false, valid = false;
    int again = 0;                   // frames until everything is made once more (the weather cube follows a jump a face at a time)
    double lastT = -1e300;
    uint64_t key = 0;
    uint32_t made = 0, whole = 0;    // levels made, times all were
};

bool SatelliteSim::stormMapReady() const { return stormMap_ && stormMap_->live; }

VkDescriptorImageInfo SatelliteSim::stormMapInfo(int which) const
{
    const StormMap &M = *stormMap_;
    return {M.samp, which == 0 ? M.viewM : M.viewV, VK_IMAGE_LAYOUT_GENERAL};
}

// Made when storm_model 2 is first asked for (115 MB). Leaves live false where the device cannot write the two formats: model 1 draws.
// Not where the video memory is short of it, or the driver refuses: the recorded storms draw.
void SatelliteSim::createStormMap(VulkanContext &ctx)
{
    if (stormMap_ || !cv2MarchDescLayout) return;
    const VulkanContext::DeviceLocalBudget vb = ctx.deviceLocalBudget();
    if (vb.budget > 0 && vb.usage + (180ull << 20) > vb.budget)
    {
        stormMap_ = std::make_shared<StormMap>();
        Log::line("congestus storms: off (" + std::to_string((vb.budget - std::min(vb.usage, vb.budget)) >> 20) + " MB of video memory left, 180 needed)");
        return;
    }
    try { createStormMapImages(ctx); }
    catch (const std::exception &e)
    {
        destroyStormMap(ctx.device);
        stormMap_ = std::make_shared<StormMap>();
        Log::line(std::string("congestus storms: off (") + e.what() + ")");
    }
}

void SatelliteSim::createStormMapImages(VulkanContext &ctx)
{
    stormMap_ = std::make_shared<StormMap>();
    StormMap &M = *stormMap_;
    const VkDevice dev = ctx.device;
    for (VkFormat f : {VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_UNORM})
    {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, f, &p);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((p.optimalTilingFeatures & need) != need)
        {
            Log::line("congestus storms: off (the device cannot write R8 / RGBA16 images)");
            return;
        }
    }
    auto make = [&](uint32_t d, VkFormat fmt, VkImage &img, VmaAllocation &mem, VkImageView &view) {
        ctx.createImage(kCgNX, kCgNX, fmt, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, img, mem, 1, d);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img;
        vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
        vi.format = fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(dev, &vi, nullptr, &view);
    };
    make(kCgNZ * kCgSlots, VK_FORMAT_R8_UNORM, M.imgM, M.memM, M.viewM);
    make(kCgSlots, VK_FORMAT_R16G16B16A16_UNORM, M.imgV, M.memV, M.viewV);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(dev, &si, nullptr, &M.samp);
    {
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        for (VkImage im : {M.imgM, M.imgV})
        {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        }
        ctx.endOneTimeCommands(cmd);
    }
    ctx.createBuffer(sizeof(GpuJobs), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, M.buf, M.bufMem);
    ctx.createBuffer(sizeof(GpuStat), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     M.statBuf, M.statMem);
    vmaMapMem(dev, M.statMem, 0, sizeof(GpuStat), 0, &M.stat);
    std::memset(M.stat, 0, sizeof(GpuStat));
    VkDescriptorSetLayoutBinding b[4] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(dev, &li, nullptr, &M.setLayout);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &M.pool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = M.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &M.setLayout;
    vkAllocateDescriptorSets(dev, &ai, &M.set);
    VkDescriptorBufferInfo bi{M.buf, 0, VK_WHOLE_SIZE}, bs{M.statBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo im{VK_NULL_HANDLE, M.viewM, VK_IMAGE_LAYOUT_GENERAL}, iv{VK_NULL_HANDLE, M.viewV, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[4] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, M.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, M.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &im, nullptr, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, M.set, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &iv, nullptr, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, M.set, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bs, nullptr}};
    vkUpdateDescriptorSets(dev, 4, w, 0, nullptr);
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudMarchPC)};
    VkDescriptorSetLayout lays[2] = {cv2MarchDescLayout, M.setLayout};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = lays;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(dev, &pli, nullptr, &M.pipeLayout);
    const std::string err = reloadStormMapShader(ctx, "shaders/cloud_v2_stormmap.comp.spv");
    if (!err.empty())
    {
        Log::line("congestus storms: off (" + err + ")");
        return;
    }
    M.live = true;
    Log::line("congestus storms: the storm map is made (6 levels, 115 MB)");
}

std::string SatelliteSim::reloadStormMapShader(VulkanContext &ctx, const std::string &spv)
{
    if (!stormMap_ || !stormMap_->pipeLayout) return "";
    StormMap &M = *stormMap_;
    VkShaderModule mod = VK_NULL_HANDLE;
    try { mod = ctx.loadShader(spv); }
    catch (const std::exception &e) { return e.what(); }
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
    ci.layout = M.pipeLayout;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p);
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    if (r != VK_SUCCESS) return "no pipeline for " + spv;
    if (M.pipeline)
    {
        vkDeviceWaitIdle(ctx.device);
        vkDestroyPipeline(ctx.device, M.pipeline, nullptr);
    }
    M.pipeline = p;
    M.valid = false;
    return "";
}

void SatelliteSim::destroyStormMap(VkDevice dev)
{
    if (!stormMap_) return;
    StormMap &M = *stormMap_;
    if (M.pipeline) vkDestroyPipeline(dev, M.pipeline, nullptr);
    if (M.pipeLayout) vkDestroyPipelineLayout(dev, M.pipeLayout, nullptr);
    if (M.pool) vkDestroyDescriptorPool(dev, M.pool, nullptr);
    if (M.setLayout) vkDestroyDescriptorSetLayout(dev, M.setLayout, nullptr);
    if (M.buf) vkDestroyBuffer(dev, M.buf, nullptr);
    if (M.bufMem) vmaFreeMem(dev, M.bufMem, nullptr);
    if (M.stat) vmaUnmapMem(dev, M.statMem);
    if (M.statBuf) vkDestroyBuffer(dev, M.statBuf, nullptr);
    if (M.statMem) vmaFreeMem(dev, M.statMem, nullptr);
    if (M.samp) vkDestroySampler(dev, M.samp, nullptr);
    for (VkImageView v : {M.viewM, M.viewV}) if (v) vkDestroyImageView(dev, v, nullptr);
    for (VkImage i : {M.imgM, M.imgV}) if (i) vkDestroyImage(dev, i, nullptr);
    for (VmaAllocation a : {M.memM, M.memV}) if (a) vmaFreeMem(dev, a, nullptr);
    stormMap_.reset();
}

// Where the levels stand, into the cells' records (the march reads them as cv2Cells[kCgLevelAt + level]; the flashes read n.w of every tower's).
// (The levels' records are the last of the buffer: updateStorms keeps the towers out of them.)
void SatelliteSim::stormMapCell(const wx::Tower &T, GpuStormCell &g) const
{
    g.n.x = T.body;    // (cgStrength)
    g.r = T.rain;      // (its place, how hard)
    g.n.y = T.rainR;
    g.n.w = T.flash;   // (cloud_v2_lightning.comp)
}
void SatelliteSim::stormMapCells()
{
    if (!stormMapped || !stormMapOn()) return;
    const StormMap &M = *stormMap_;
    auto *dst = reinterpret_cast<GpuStormCell *>(static_cast<char *>(stormMapped) + kStormCellsOffset);
    const uint32_t n = stormMixOn() ? 0u : (uint32_t)std::min<size_t>(stormGpuTowers.size(), kStormMaxTowers - kCgLevels);   // (mixed: stormVolCells writes them)
    for (uint32_t i = 0; i < n; ++i)
    {
        GpuStormCell g{};
        if (i < stormTowers.size()) stormMapCell(stormTowers[i], g);
        dst[i] = g;
    }
    if (n > 0) ctx_->mirrorDirty(stormMapped, kStormCellsOffset, sizeof(GpuStormCell) * (VkDeviceSize)n);
    constexpr uint32_t kAt = kStormMaxTowers - kCgLevels;
    for (uint32_t i = 0; i < kCgLevels; ++i)
    {
        GpuStormCell g{};
        const StormMap::Level &l = M.lev[i];
        g.o = glm::vec4(glm::vec3(l.c), (float)(0.5 * kCgNX * kVox0 * (double)(1u << i)));
        g.e = glm::vec4(glm::vec3(l.e), (float)l.slot);
        dst[kAt + i] = g;
    }
    ctx_->mirrorDirty(stormMapped, kStormCellsOffset + sizeof(GpuStormCell) * (VkDeviceSize)kAt, sizeof(GpuStormCell) * (VkDeviceSize)kCgLevels);
}

// Inside recordCloudsV2, before anything reads the storms; the march's set 0 and push constants are bound.
void SatelliteSim::recordStormMap(VkCommandBuffer cmd)
{
    if (!stormMapOn()) { if (stormMap_) stormMap_->valid = false; return; }
    FPROF_SCOPE("recordStormMap");
    StormMap &M = *stormMap_;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double step = std::fabs(t - M.lastT);
    M.lastT = t;
    uint64_t key = stormEnvKey;
    for (float v : {stormTurretPace, stormTurretSize, stormMapRegions, cv2BaseLcl, cv2BaseRegional, cv2Types[4].alt.x, cv2Types[4].alt.y, cv2CbCumulusReachKm})
    {
        uint32_t b;
        std::memcpy(&b, &v, 4);
        key = (key ^ b) * 1099511628211ull;
    }
    const double ph = cloudDriftPhase();
    const glm::dvec3 ed = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 eye(ed.x * std::cos(ph) - ed.y * std::sin(ph), ed.x * std::sin(ph) + ed.y * std::cos(ph), ed.z);
    const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), eye) + glm::dvec3(1e-12, 0, 0));
    auto offM = [&](const StormMap::Level &l) { return std::acos(std::clamp(glm::dot(l.c, eye), -1.0, 1.0)) * kRe; };
    auto halfM = [](int L) { return 0.5 * kCgNX * kVox0 * (double)(1u << L); };
    const bool hq = cv2HqHistWeight > 0.0f;
    bool all = !M.valid || key != M.key || step > 20.0;
    if (all) M.again = 14;
    else if (M.again > 0 && --M.again == 0) all = true;
    if (hq)
        for (int L = 0; L < (int)kCgLevels; ++L)
            all = all || std::fabs(M.lev[L].t - t) > 0.5 || offM(M.lev[L]) > 0.2 * halfM(L);
    // (The finest level's area left behind in one step: a jump of the eye.)
    if (!all && offM(M.lev[0]) > 0.6 * halfM(0)) all = true;
    M.key = key;

    GpuJobs J{};
    J.day = glm::ivec4(simDayJ2000, 0, 0, 0);
    J.time = glm::vec4((float)simSecInDay, std::clamp(stormTurretPace, 0.1f, 5.0f), std::clamp(stormTurretSize, 0.5f, 2.0f), std::max(stormMapRegions, 0.0f));
    auto fill = [&](int L, const StormMap::Level &l) {
        J.o[L] = glm::vec4(glm::vec3(l.c), (float)halfM(L));
        J.e[L] = glm::vec4(glm::vec3(l.e), (float)l.slot);
    };
    auto clearStat = [&](int L) {   // (a frame in flight may still add to it: a number to look at)
        auto *S = static_cast<GpuStat *>(M.stat);
        S->s[L] = glm::uvec4(0u);
        std::memset(S->pic[L], 0, sizeof S->pic[L]);
    };
    auto begin = [&]() {
        // (After the last frame's reads of these slots.)
        barrier(cmd, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdUpdateBuffer(cmd, M.buf, 0, sizeof J, &J);
        barrier(cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, M.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, M.pipeLayout, 1, 1, &M.set, 0, nullptr);
    };
    auto end = [&]() {
        barrier(cmd, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    };
    if (all)
    {
        for (int L = 0; L < (int)kCgLevels; ++L)
        {
            M.lev[L] = {eye, east, L, t};
            fill(L, M.lev[L]);
            clearStat(L);
        }
        M.spare = kCgLevels;
        M.job = -1;
        begin();
        vkCmdDispatchBase(cmd, 0, 0, 0, kTiles, kTiles, kCgLevels);
        end();
        M.valid = true;
        ++M.whole;
        ++cv2CdcEpoch;               // (the clipmap's cells were made from other clouds)
        stormMapCells();
        return;
    }
    // A level finished by the last frame's work: in.
    if (M.job >= 0 && M.row >= kTiles)
    {
        const bool moved = glm::dot(M.lev[M.job].c, M.next.c) < 1.0 - 1e-12;
        std::swap(M.spare, M.lev[M.job].slot);
        M.next.slot = M.lev[M.job].slot;
        M.lev[M.job] = M.next;
        M.job = -1;
        ++M.made;
        if (moved && step < 1e-3) ++cv2CdcEpoch;   // (paused, the clipmap's cells do not expire of themselves)
    }
    if (M.job < 0 && stormMapRows >= 1.0f)
    {
        double best = 0.0;
        for (int L = 0; L < (int)kCgLevels; ++L)
        {
            constexpr double kOften[kCgLevels] = {4.0, 3.0, 2.0, 1.5, 1.0, 1.0};
            const double off = offM(M.lev[L]) / halfM(L);
            const double need = off > 0.2 ? 1e9 * off : std::fabs(t - M.lev[L].t) > 0.05 ? std::fabs(t - M.lev[L].t) * kOften[L] : 0.0;
            if (need > best) { best = need; M.job = L; }
        }
        if (M.job >= 0)
        {
            M.next = M.lev[M.job];
            if (offM(M.next) > 0.2 * halfM(M.job)) { M.next.c = eye; M.next.e = east; }
            M.next.slot = M.spare;
            M.next.t = t;
            M.row = 0;
            clearStat(M.job);
        }
    }
    if (M.job >= 0 && stormMapRows >= 1.0f)
    {
        // (Time running fast: more rows a frame, a whole level from about a second a frame on.)
        const uint32_t rows = std::min<uint32_t>(kTiles - M.row, (uint32_t)std::clamp(stormMapRows * std::max(1.0, step * 20.0), 1.0, (double)kTiles));
        fill(M.job, M.next);
        begin();
        vkCmdDispatchBase(cmd, 0, M.row, (uint32_t)M.job, kTiles, rows, 1);
        end();
        M.row += rows;
    }
    stormMapCells();
}

nlohmann::json SatelliteSim::stormMapJson() const
{
    nlohmann::json j;
    j["ready"] = stormMapReady();
    if (!stormMapReady()) return j;
    const StormMap &M = *stormMap_;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    j["levels_made"] = M.made;
    j["all_made"] = M.whole;
    for (const auto &l : M.lev) j["age_s"].push_back(std::round((t - l.t) * 100.0) / 100.0);
    const auto *S = static_cast<const GpuStat *>(M.stat);
    for (uint32_t L = 0; L < kCgLevels; ++L)
        j["levels"].push_back({{"voxels", S->s[L].x}, {"top_m", S->s[L].y}, {"strongest", S->s[L].z / 1000.0}, {"shapes", S->s[L].w}});
    j["settled"] = M.valid && M.again == 0 && M.job < 0;
    return j;
}

// One level as it was made (harness `storms map level=`): its tops on 128 x 128 squares (m over the base), and the storms' cells over it
// (km east and north of its centre).
nlohmann::json SatelliteSim::stormMapPicture(int L) const
{
    nlohmann::json j = stormMapJson();
    if (!stormMapReady()) return j;
    L = std::clamp(L, 0, (int)kCgLevels - 1);
    const StormMap::Level &l = stormMap_->lev[L];
    const double half = 0.5 * kCgNX * kVox0 * (double)(1u << L);
    j["level"] = L;
    j["half_km"] = half / 1000.0;
    const auto *S = static_cast<const GpuStat *>(stormMap_->stat);
    j["tops_m"] = std::vector<uint32_t>(S->pic[L], S->pic[L] + 16384);
    const glm::dvec3 ey = glm::cross(l.c, l.e);
    for (const wx::Tower &T : stormTowers)
    {
        const glm::dvec3 d(T.dir);
        const double x = glm::dot(d, l.e) * kRe, y = glm::dot(d, ey) * kRe;
        if (glm::dot(d, l.c) < 0.0 || std::max(std::fabs(x), std::fabs(y)) > half) continue;
        j["cells"].push_back({std::round(x) / 1000.0, std::round(y) / 1000.0, std::round(T.strength * 1000.0) / 1000.0, std::round(T.body * 1000.0) / 1000.0, T.size, T.role});
    }
    return j;
}

// The four storm bindings of every set that reads them (stormVolInfo: the recordings' atlases, the storm map), after a change of model.
void SatelliteSim::writeStormVolDescriptors(VulkanContext &ctx)
{
    VkDescriptorImageInfo im[4] = {stormVolInfo(0), stormVolInfo(1), stormVolInfo(2), stormVolInfo(3)};
    std::vector<VkWriteDescriptorSet> w;
    auto add = [&](VkDescriptorSet s, uint32_t first) {
        if (!s) return;
        for (uint32_t k = 0; k < 4; ++k)
            w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s, first + k, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &im[k], nullptr, nullptr});
    };
    add(cv2MarchDescSet, 35);
    add(cv2MarchDescSetAlt, 35);
    add(cloudReflDescSet, 35);
    add(beamSelfMarchDescSet, 11);
    frameSafeUpdateDescriptorSets(ctx.device, (uint32_t)w.size(), w.data(), 0, nullptr);
}
