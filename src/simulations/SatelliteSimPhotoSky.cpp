// Photo mode, the sky content (docs/subsystems/photo-mode.md, "Sky content" and "Image layers"):
//
//   - the deep star catalogue (assets/stars/deep/star_tiles_g12.bin, Gaia G < 12 with the HYG stars at its bright
//     end) and the statistical faint stars below it (star_counts.bin), through photo::starsInField;
//   - the deep-sky objects of dso_catalog.json: globulars and open clusters as stars, the smooth light of globulars,
//     galaxies and planetary nebulae as an image layer;
//   - the exposure's limiting magnitude (PhotoState::skyBegin), which bounds all of it;
//   - the image-add pass: float32 rasters in electrons per second added into the target on the GPU
//     (sensor_image.vert / .frag, or sensor_image.comp where the target accumulates in compute);
//   - the harness sub-command `sensor sky`.
//
// Nothing here is loaded until the first exposure that wants stars: the app starts as it did. Without the files the
// built-in HYG provider draws the stars (SatelliteSimPhotoSources.cpp) and `sensor state` -> sky.note says so.

#include "SatelliteSimPhoto.h"

#include "photo/DsoModel.h"
#include "photo/StarTiles.h"

#include <iterator>
#include <atomic>
#include <thread>

using namespace satphoto;

namespace
{
double nowMsSky()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
// The boresight and the position angle of image-up of a set of axes.
void pointingOf(const Basis &b, double &raDeg, double &decDeg, double &paDeg)
{
    raDeg = std::fmod(std::atan2(b.z.y, b.z.x) / kRadP + 360.0, 360.0);
    decDeg = std::asin(std::clamp(b.z.z, -1.0, 1.0)) / kRadP;
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), b.z);
    east = glm::length(east) > 1e-12 ? glm::normalize(east) : glm::dvec3(0.0, 1.0, 0.0);
    const glm::dvec3 north = glm::cross(b.z, east);
    paDeg = std::atan2(glm::dot(b.y, east), glm::dot(b.y, north)) / kRadP;
}
// The solid angle (deg^2) of a rectangle on the tangent plane with half sides a, b (tangent units).
double rectSolidAngleDeg2(double a, double b)
{
    return 4.0 * std::atan(a * b / std::sqrt(1.0 + a * a + b * b)) / (kRadP * kRadP);
}
} // namespace

// ════ Image layers: the image-add pass ════════════════════════════════════════════════════════════════════════════
struct SatelliteSim::PhotoState::Layers
{
    struct Layer
    {
        VkImage img = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkBuffer stage = VK_NULL_HANDLE;
        VmaAllocation stageMem = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_R32_SFLOAT;
        int x = 0, y = 0, w = 0, h = 0; // the target pixels it covers (its origin may lie outside the target when scale > 1)
        int texW = 0, texH = 0;          // the texture: w x h, or the nodes of a scaled layer
        int scale = 1;                   // target pixels per texel: > 1 = nodes s px apart, bilinear between them
        float phx = 0.5f, phy = 0.5f;    // ... node 0's place from the origin (pixel centres are at k + 0.5)
        bool upload = false, releaseWhenDrawn = false;
        int retire = -1, stageRetire = -1; // draws left before the layer / its staging is destroyed (-1 = kept)
    };
    struct Add
    {
        int id;
        float seconds;
        int sx, sy, w, h; // the layer's sub-rectangle (layer texels)
        int X, Y;         // where its first texel lands in the target (clipped at draw time)
    };
    static constexpr uint32_t kMaxLayers = 1024;
    static constexpr int kRetireDraws = (int)VulkanContext::kMaxFramesInFlight + 1;
    std::vector<Layer> list;
    std::vector<Add> adds;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    bool compute = false;
    uint64_t created = 0, addsDrawn = 0, bytesLive = 0;

    void destroyLayer(VkDevice dev, Layer &L)
    {
        if (L.set && pool) vkFreeDescriptorSets(dev, pool, 1, &L.set);
        if (L.view) vkDestroyImageView(dev, L.view, nullptr);
        if (L.img)
        {
            vkDestroyImage(dev, L.img, nullptr);
            bytesLive -= std::min<uint64_t>(bytesLive, (uint64_t)L.texW * L.texH * (L.format == VK_FORMAT_R32_SFLOAT ? 4u : 16u));
        }
        if (L.mem) vmaFreeMem(dev, L.mem, nullptr);
        destroyStage(dev, L);
        L = Layer{};
    }
    void destroyStage(VkDevice dev, Layer &L)
    {
        if (L.stage) vkDestroyBuffer(dev, L.stage, nullptr);
        if (L.stageMem) vmaFreeMem(dev, L.stageMem, nullptr);
        L.stage = VK_NULL_HANDLE;
        L.stageMem = VK_NULL_HANDLE;
        L.stageRetire = -1;
    }
};

struct SensorImagePC
{
    float rect[4]; // x, y, w, h (target pixels)
    float misc[4]; // target w, h, seconds, the layer's scale (target pixels per texel; 1 = texelFetch)
    float src[4];  // the layer pixel under the rectangle's first pixel (x, y), node 0's place (scaled layers)
};
static_assert(sizeof(SensorImagePC) == 48, "SensorImagePC layout (sensor_image.vert / .frag / .comp)");

int SatelliteSim::PhotoState::layerCreate(const float *ePerSec, int x, int y, int w, int h)
{
    if (!ePerSec || w <= 0 || h <= 0 || !vk || !img || tw == 0 || th == 0) return -1;
    const int xa = std::max(x, 0), xb = std::min(x + w, (int)tw), ya = std::max(y, 0), yb = std::min(y + h, (int)th);
    if (xb <= xa || yb <= ya) return -1;
    return layerMake(ePerSec, w, h, xa - x, ya - y, xb - xa, yb - ya, xa, ya, xb - xa, yb - ya, 1);
}

// A layer held at a coarser grid: nodes (planar bands x ny x nx, electrons per TARGET pixel per second) sampled at the
// target pixels (x + i s, y + j s); a target pixel between them gets the bilinear blend of its four nodes, in
// sensor_image.frag / .comp (integer weights (t mod s) / s: exact on the GPU and in layerScaledSum). It covers the
// target pixels [x, x + w) x [y, y + h), which may reach outside the target (a moving field's margin): nothing is cut.
// nx >= (w - 1) / s + 2 and ny likewise, so the last pixel has both of its nodes.
int SatelliteSim::PhotoState::layerCreateScaled(const float *nodes, int nx, int ny, int x, int y, int w, int h, int s, double phx, double phy)
{
    if (!nodes || nx <= 0 || ny <= 0 || w <= 0 || h <= 0 || s < 1 || !vk || !img || tw == 0 || th == 0) return -1;
    if (x + w <= 0 || y + h <= 0 || x >= (int)tw || y >= (int)th) return -1;
    return layerMake(nodes, nx, ny, 0, 0, nx, ny, x, y, w, h, s, phx, phy);
}

// What a scaled layer puts into its own pixels [ox, ox + w) x [oy, oy + h) (from its origin), per band, per second:
// the bilinear weights summed per node (separable), so a provider can report its total without the GPU.
void SatelliteSim::PhotoState::layerScaledSum(const float *nodes, int nx, int ny, int ox, int oy, int w, int h, int s, int bandsN, double out[3],
                                               double phx, double phy)
{
    // The shader's rule: u = (t + 0.5 - phase) / s, node i = floor(u) kept to [0, n - 2], weight u - i to node i + 1.
    auto weights = [s](std::vector<double> &wv, int n, int t0, int t1, double ph) {
        for (int t = t0; t < t1; ++t)
        {
            const double u = (t + 0.5 - ph) / s;
            const int i = std::clamp((int)std::floor(u), 0, std::max(n - 2, 0));
            const double f = u - i;
            wv[(size_t)i] += 1.0 - f;
            wv[(size_t)std::min(i + 1, n - 1)] += f;
        }
    };
    std::vector<double> wx((size_t)nx, 0.0), wy((size_t)ny, 0.0);
    weights(wx, nx, std::max(ox, 0), ox + w, phx);
    weights(wy, ny, std::max(oy, 0), oy + h, phy);
    for (int b = 0; b < 3; ++b) out[b] = 0.0;
    for (int b = 0; b < std::min(bandsN, 3); ++b)
        for (int j = 0; j < ny; ++j)
        {
            if (wy[(size_t)j] == 0.0) continue;
            double row = 0.0;
            const float *v = nodes + ((size_t)b * ny + j) * nx;
            for (int i = 0; i < nx; ++i) row += wx[(size_t)i] * v[i];
            out[b] += wy[(size_t)j] * row;
        }
}

// The upload: a texture of the source's [cx, cx + lw) x [cy, cy + lh) (the source is planar bands x sh x sw), placed at
// target pixels (x, y) covering w x h of them at `scale` target pixels per texel.
int SatelliteSim::PhotoState::layerMake(const float *srcPlanes, int sw, int sh, int cx, int cy, int lw, int lh, int x, int y, int w, int h, int scale,
                                        double phx, double phy)
{
    VulkanContext &ctx = *vk;
    const VkDevice dev = ctx.device;
    if (!layers) layers = std::make_shared<Layers>();
    Layers &G = *layers;
    if (!G.pool)
    {
        // Made with the first layer: the set layout (0 = the layer, 1 = the target for the compute path), a pool.
        G.compute = gpuCompute;
        VkDescriptorSetLayoutBinding b[2] = {};
        b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = G.compute ? 2u : 1u;
        li.pBindings = b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &G.dsl);
        VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, Layers::kMaxLayers},
                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, Layers::kMaxLayers}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pi.poolSizeCount = G.compute ? 2u : 1u;
        pi.pPoolSizes = ps;
        pi.maxSets = Layers::kMaxLayers;
        vkCreateDescriptorPool(dev, &pi, nullptr, &G.pool);
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &sci, nullptr, &G.sampler);
        VkPushConstantRange pcr{G.compute ? (VkShaderStageFlags)VK_SHADER_STAGE_COMPUTE_BIT
                                          : (VkShaderStageFlags)(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT),
                                0, sizeof(SensorImagePC)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &G.dsl;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &pli, nullptr, &G.layout);
        if (G.compute)
        {
            VkShaderModule mod = ctx.loadShader("shaders/sensor_image.comp.spv");
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
            ci.layout = G.layout;
            if (vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &G.pipe) != VK_SUCCESS) G.pipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, mod, nullptr);
        }
        else
        {
            VkShaderModule vert = ctx.loadShader("shaders/sensor_image.vert.spv"), frag = ctx.loadShader("shaders/sensor_image.frag.spv");
            VkPipelineShaderStageCreateInfo stages[2] = {};
            stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vps.viewportCount = 1;
            vps.scissorCount = 1;
            VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            ds.dynamicStateCount = 2;
            ds.pDynamicStates = dyn;
            VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rast.polygonMode = VK_POLYGON_MODE_FILL;
            rast.cullMode = VK_CULL_MODE_NONE;
            rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rast.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            dss.depthCompareOp = VK_COMPARE_OP_ALWAYS;
            VkPipelineColorBlendAttachmentState cba{};
            cba.blendEnable = VK_TRUE;
            cba.srcColorBlendFactor = cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.colorBlendOp = VK_BLEND_OP_ADD;
            cba.srcAlphaBlendFactor = cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cba.alphaBlendOp = VK_BLEND_OP_ADD;
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &cba;
            VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            ci.stageCount = 2;
            ci.pStages = stages;
            ci.pVertexInputState = &vi;
            ci.pInputAssemblyState = &ia;
            ci.pViewportState = &vps;
            ci.pRasterizationState = &rast;
            ci.pMultisampleState = &ms;
            ci.pDepthStencilState = &dss;
            ci.pColorBlendState = &cb;
            ci.pDynamicState = &ds;
            ci.layout = G.layout;
            ci.renderPass = rp;
            if (vkCreateGraphicsPipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &G.pipe) != VK_SUCCESS) G.pipe = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev, vert, nullptr);
            vkDestroyShaderModule(dev, frag, nullptr);
        }
    }
    if (!G.pipe) return -1;
    int id = -1;
    for (size_t i = 0; i < G.list.size(); ++i)
        if (!G.list[i].img) id = (int)i;
    if (id < 0)
    {
        if (G.list.size() >= Layers::kMaxLayers) return -1;
        id = (int)G.list.size();
        G.list.emplace_back();
    }
    Layers::Layer L;
    const int nb = bands();
    const int ch = nb == 1 ? 1 : 4;
    L.format = nb == 1 ? VK_FORMAT_R32_SFLOAT : kSensorFormat;
    L.x = x, L.y = y, L.w = w, L.h = h;
    L.texW = lw, L.texH = lh;
    L.scale = std::max(scale, 1);
    L.phx = (float)phx, L.phy = (float)phy;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = G.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &G.dsl;
    if (vkAllocateDescriptorSets(dev, &ai, &L.set) != VK_SUCCESS) return -1;
    ctx.createImage((uint32_t)lw, (uint32_t)lh, L.format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, L.img, L.mem);
    ctx.setAllocationPriority(L.mem, kPhotoVramPriority);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = L.format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vci.image = L.img;
    vkCreateImageView(dev, &vci, nullptr, &L.view);
    const VkDeviceSize bytes = (VkDeviceSize)lw * lh * ch * sizeof(float);
    ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     L.stage, L.stageMem);
    void *map = nullptr;
    if (vmaMapMem(dev, L.stageMem, 0, bytes, 0, &map) != VK_SUCCESS || !map)
    {
        G.destroyLayer(dev, L);
        return -1;
    }
    float *dst = static_cast<float *>(map);
    for (int yy = 0; yy < lh; ++yy)
        for (int b = 0; b < ch; ++b)
        {
            float *row = dst + ((size_t)yy * lw) * ch + b;
            if (b >= nb)
            {
                for (int xx = 0; xx < lw; ++xx) row[(size_t)xx * ch] = 0.0f;
                continue;
            }
            const float *src = srcPlanes + ((size_t)b * sh + (size_t)(yy + cy)) * sw + cx;
            for (int xx = 0; xx < lw; ++xx) row[(size_t)xx * ch] = src[xx];
        }
    vmaUnmapMem(dev, L.stageMem);
    VkDescriptorImageInfo ii{G.sampler, L.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo ti{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2] = {};
    wr[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, L.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
    wr[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, L.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ti, nullptr, nullptr};
    vkUpdateDescriptorSets(dev, G.compute ? 2u : 1u, wr, 0, nullptr); // a new set: no frame in flight uses it
    L.upload = true;
    G.bytesLive += (uint64_t)lw * lh * ch * 4u;
    ++G.created;
    G.list[(size_t)id] = L;
    return id;
}

void SatelliteSim::PhotoState::layerAdd(int id, double seconds, int dx, int dy)
{
    if (!layers || id < 0 || (size_t)id >= layers->list.size() || !layers->list[(size_t)id].img) return;
    const Layers::Layer &L = layers->list[(size_t)id];
    layerAddRect(id, seconds, 0, 0, L.w, L.h, L.x + dx, L.y + dy);
}

void SatelliteSim::PhotoState::layerAddRect(int id, double seconds, int sx, int sy, int w, int h, int dstX, int dstY)
{
    if (!layers || id < 0 || (size_t)id >= layers->list.size() || !layers->list[(size_t)id].img || !(seconds > 0.0)) return;
    const Layers::Layer &L = layers->list[(size_t)id];
    if (sx < 0) dstX -= sx, w += sx, sx = 0;
    if (sy < 0) dstY -= sy, h += sy, sy = 0;
    w = std::min(w, L.w - sx), h = std::min(h, L.h - sy);
    if (w <= 0 || h <= 0) return;
    layers->adds.push_back({id, (float)seconds, sx, sy, w, h, dstX, dstY});
}

void SatelliteSim::PhotoState::layerRelease(int id)
{
    if (!layers || id < 0 || (size_t)id >= layers->list.size() || !layers->list[(size_t)id].img) return;
    Layers::Layer &L = layers->list[(size_t)id];
    for (const Layers::Add &a : layers->adds)
        if (a.id == id)
        {
            L.releaseWhenDrawn = true; // the countdown starts when its queued add has been recorded
            return;
        }
    if (L.retire < 0) L.retire = Layers::kRetireDraws;
}

void SatelliteSim::PhotoState::layersReset()
{
    ++layersGen;
    if (!layers || !vk) return;
    bool any = false;
    for (const Layers::Layer &L : layers->list) any = any || L.img;
    if (any) vk->drainFrames();
    for (Layers::Layer &L : layers->list) layers->destroyLayer(vk->device, L);
    layers->list.clear();
    layers->adds.clear();
}

void SatelliteSim::PhotoState::layersDestroy(VkDevice device)
{
    if (!layers) return;
    Layers &G = *layers;
    for (Layers::Layer &L : G.list) G.destroyLayer(device, L);
    G.list.clear();
    G.adds.clear();
    if (G.pipe) vkDestroyPipeline(device, G.pipe, nullptr);
    if (G.layout) vkDestroyPipelineLayout(device, G.layout, nullptr);
    if (G.pool) vkDestroyDescriptorPool(device, G.pool, nullptr);
    if (G.dsl) vkDestroyDescriptorSetLayout(device, G.dsl, nullptr);
    if (G.sampler) vkDestroySampler(device, G.sampler, nullptr);
    layers.reset();
}

// draw(), outside any render pass: retire what earlier frames released, record this frame's uploads.
bool SatelliteSim::PhotoState::layersPrepare(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!layers) return false;
    Layers &G = *layers;
    for (Layers::Layer &L : G.list)
    {
        if (!L.img) continue;
        if (L.stageRetire > 0 && --L.stageRetire == 0) G.destroyStage(ctx.device, L);
        if (L.retire > 0 && --L.retire == 0)
        {
            G.destroyLayer(ctx.device, L);
            continue;
        }
        if (L.upload)
        {
            ctx.imageBarrier(cmd, L.img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {(uint32_t)L.texW, (uint32_t)L.texH, 1};
            vkCmdCopyBufferToImage(cmd, L.stage, L.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            ctx.imageBarrier(cmd, L.img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            L.upload = false;
            L.stageRetire = Layers::kRetireDraws;
        }
    }
    return !G.adds.empty() && G.pipe != VK_NULL_HANDLE;
}

// draw(): the queued adds. Blending: inside the target's render pass. Compute: dispatches, the target in GENERAL.
void SatelliteSim::PhotoState::layersDraw(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!layers || layers->adds.empty() || !layers->pipe) return;
    Layers &G = *layers;
    const VkPipelineBindPoint bp = G.compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    const VkShaderStageFlags stages = G.compute ? (VkShaderStageFlags)VK_SHADER_STAGE_COMPUTE_BIT
                                                : (VkShaderStageFlags)(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    vkCmdBindPipeline(cmd, bp, G.pipe);
    if (!G.compute)
    {
        VkViewport vp{0, 0, (float)imgW, (float)imgH, 0, 1};
        VkRect2D sc{{0, 0}, {imgW, imgH}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
    }
    for (const Layers::Add &a : G.adds)
    {
        Layers::Layer &L = G.list[(size_t)a.id];
        if (!L.img || L.upload) continue;
        // The shifted rectangle, clipped to the target: the shaders write every pixel of rect and read src + offset.
        const int X = a.X, Y = a.Y;
        const int xa = std::max(X, 0), ya = std::max(Y, 0), xb = std::min(X + a.w, (int)imgW), yb = std::min(Y + a.h, (int)imgH);
        if (xb <= xa || yb <= ya)
        {
            if (L.releaseWhenDrawn && L.retire < 0) L.retire = Layers::kRetireDraws;
            continue;
        }
        SensorImagePC pc{{(float)xa, (float)ya, (float)(xb - xa), (float)(yb - ya)},
                         {(float)imgW, (float)imgH, a.seconds, (float)L.scale},
                         {(float)(a.sx + xa - X), (float)(a.sy + ya - Y), L.phx, L.phy}};
        if (G.compute) // one add's writes before the next one's reads (and the accumulation's before the first)
            ctx.imageBarrier(cmd, img, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindDescriptorSets(cmd, bp, G.layout, 0, 1, &L.set, 0, nullptr);
        vkCmdPushConstants(cmd, G.layout, stages, 0, sizeof(pc), &pc);
        if (G.compute) vkCmdDispatch(cmd, ((uint32_t)(xb - xa) + 7u) / 8u, ((uint32_t)(yb - ya) + 7u) / 8u, 1);
        else vkCmdDraw(cmd, 6, 1, 0, 0);
        ++G.addsDrawn;
        if (L.releaseWhenDrawn && L.retire < 0) L.retire = Layers::kRetireDraws;
    }
    G.adds.clear();
}

// SourceBatch::addImage: a raster added once, x the batch's time.
void SatelliteSim::PhotoState::addImage(const float *ePerSec, int x, int y, int w, int h, double seconds)
{
    const int id = layerCreate(ePerSec, x, y, w, h);
    if (id < 0) return;
    layerAdd(id, seconds);
    layerRelease(id);
}

// ════ Sky content ═════════════════════════════════════════════════════════════════════════════════════════════════
struct SatelliteSim::PhotoState::Sky
{
    // ── The files (opened by the first exposure that wants stars) ──
    bool tried = false;
    photo::StarTiles tiles;
    photo::StarFill fill;
    photo::DsoCatalog dso;
    bool dsoOk = false;
    std::string note;
    double loadMs = 0.0;
    std::string deepDir, dsoPath;
    std::string dirOverride; // `sensor sky reload dir=`: another folder for the two star files (a test of the fallback)

    // ── The exposure's limit ──
    struct Limit
    {
        double nEffPx = 0.0;                    // the footprint: 4 pi (sigma^2 + 1/12) pixels
        double nEffPsfPx = 0.0;                 // the PSF's noise-equivalent area (psfNoiseAreaPx; nEffPx before it is built)
        double skyRate[3] = {0, 0, 0};          // electrons / px / s at the boresight
        double noiseE[3] = {0, 0, 0};           // 1 sigma inside the footprint over the exposure
        double limitRate[3] = {0, 0, 0};        // electrons / s at the sensor below which a source is skipped
        double magNoise[3] = {99, 99, 99};      // that as a magnitude in the band, above the atmosphere at the boresight
        double mag5Sigma[3] = {99, 99, 99};     // the 5-sigma point-source limit over the field's median background
        double skyModel[3] = {0, 0, 0};         // the flat model sky at the boresight, electrons / px / s
        double skyMedian[3] = {0, 0, 0};        // the field's median background (the model without a render)
        double mag5Model[3] = {99, 99, 99};     // the 5-sigma limit the model sky alone would give
        bool measured = false;                  // skyRate / skyMedian are the scene render's level over the field
        double skyFraction = 1.0;               // of the field's sample points, the share that is sky
        double transmission = 1.0;              // the atmosphere at the boresight
        double gNoise = 99.0;                   // the Gaia G that holds every star above the noise limit
        double gLimit = 99.0;                   // what the star list was cut at (min of noise, catalogue, count)
        double catalogueEndG = 0.0;
        const char *reason = "off";             // noise | catalogue | count | off
        double fieldDeg2 = 0.0, expectedStars = 0.0;
    } lim;

    // ── The exposure's sources ──
    struct Src
    {
        glm::dvec3 dir;
        float rate[3]; // electrons / s per band above the atmosphere
        float v, bv, g;
        uint32_t tile;
        int64_t index;
        uint16_t flags;
        uint8_t kind;   // 3 catalogue star, 4 fill star, 5 deep-sky-object star
        uint8_t isStatic;
    };
    std::vector<Src> srcs;
    std::vector<uint32_t> moving;
    // A stepped exposure's moving sources by their whole path (PhotoState::skyWholePath): the sensor's axes, the
    // observer and the scene's mask at every sub-step boundary, and how far through `moving` the batches are.
    std::vector<double> pathT;
    std::vector<Basis> pathB;
    std::vector<ObsFrame> pathObs;
    std::vector<glm::dmat3> pathMask;
    bool wholePath = false;
    size_t movingCursor = 0;
    // The atmosphere's transmission (atmExtinctionMag, a function of the cosine of the zenith angle alone at the
    // observer's radius) tabulated for the paths: 16,384 steps over cos z in [-0.35, 1], linear between them
    // (1e-5 of the value at the horizon, less above it).
    std::vector<double> extTab;
    double extC0 = -0.35, extStep = 1.35 / 16383.0;
    double extTransmission(double c) const
    {
        const double u = std::clamp((c - extC0) / extStep, 0.0, (double)extTab.size() - 1.0001);
        const size_t i = (size_t)u;
        return extTab[i] + (extTab[i + 1] - extTab[i]) * (u - (double)i);
    }
    uint64_t pathSegments = 0, pathSources = 0;
    uint64_t serial = 0;
    int batches = 0;
    bool built = false;
    bool deferred = false; // the list waits for the scene render's background (skyFinish)
    photo::SkyField field;
    double epochYear = 2000.0;
    size_t nReal = 0, nFill = 0, nDsoStars = 0, nStatic = 0, nSkippedFaint = 0, nThinned = 0, thinnedTiles = 0;
    double queryMs = 0.0, dsoMs = 0.0, rasterMs = 0.0, emitMs = 0.0;
    uint64_t instances = 0;
    // The deep-sky objects of the field.
    struct Obj
    {
        int index = 0;
        double smoothScale = 0.0; // fraction of the object's light in the smooth image
        size_t stars = 0, skipped = 0;
        double drawnFlux = 0, skippedFlux = 0, remainderFlux = 0, totalFlux = 0;
        bool asPoint = false, below = false;
        bool faint = false;            // its smooth light is under the limit over its whole footprint: not drawn
        // A cluster's members in the real tier: V flux inside membersArcsec less the field's (an annulus outside
        // the cluster), stars no brighter than a member can be. The model's light budget is the total less this.
        double membersFlux = 0, membersArcsec = 0, membersFieldFlux = 0, starScale = 1.0;
        size_t membersStars = 0;
        double smoothE[3] = {0, 0, 0}; // electrons per second the raster put into the target
        // A moving field: its raster's place in an atlas layer, and where that box sat in the target then.
        int layer = -1;                // the atlas layer, -1 = none
        int sx = 0, sy = 0, bw = 0, bh = 0, bx = 0, by = 0;
        double cx = 0, cy = 0;         // the pixel of its centre when it was rastered
    };
    std::vector<Obj> objs;
    bool fieldStatic = true; // the target's corners stay within 0.05 px on the sky over the exposure
    bool smoothRecentred = false; // always false: the raster takes the boresight's pixel (DsoRaster::boresightX)
    size_t nSmoothFaint = 0, nStamp = 0;
    int layer = -1;          // the smooth image of a static exposure
    double layerSum[3] = {0, 0, 0};
    std::vector<float> scratch, planes;
    Basis anchor{};                    // a moving field: the axes its objects' layers were rastered through
    bool objLayers = false;
    // A video's next exposures (PhotoState::videoRun): what the list was made for, and whether this exposure has it again.
    struct Keep
    {
        bool valid = false, exact = false; // exact: a field at rest on the sky, asked for as its own rectangle
        uint32_t gen = 0;                  // PhotoState::layersGen then
        double T = 0.0, f = 0.0, cosRad = 1.0;
        glm::dvec3 c{0.0, 0.0, 1.0};       // the cone's centre
        Basis B0{};
        bool deepOwns = false;
    } keep;
    bool kept = false;
    uint32_t rasters = 0, layersFailed = 0, stamps = 0;

    void load(SatelliteSim &sim);
    void rasterSmooth(SatelliteSim &sim, PhotoState &P, const Basis &B, const ObsFrame &obs, double kExt, int &x0, int &y0, int &w, int &h,
                      bool perObject = false);
};

void SatelliteSim::PhotoState::Sky::load(SatelliteSim &sim)
{
    if (tried) return;
    tried = true;
    const double t0 = nowMsSky();
    const std::filesystem::path exe(sim.exeDir_);
    const std::filesystem::path deep = dirOverride.empty() ? exe / "assets" / "stars" / "deep" : std::filesystem::path(dirOverride);
    deepDir = deep.string();
    dsoPath = (exe / "dso_catalog.json").string();
    note.clear();
    tiles.close();
    fill.close();
    std::string err;
    if (!tiles.open((deep / "star_tiles_g12.bin").string(), &err))
        note = "deep star tiles: " + err + " (the HYG stars to V 8.5 only)";
    else if (!fill.open((deep / "star_counts.bin").string(), &err))
        note = "faint-star fill: " + err + " (real stars to G " + std::to_string(tiles.limitG()).substr(0, 4) + " only)";
    std::string derr;
    if (!dsoOk) dsoOk = dso.loadFile(dsoPath, &derr); // kept across a reload
    if (!dsoOk) note += std::string(note.empty() ? "" : "; ") + "dso_catalog.json: " + derr + " (no deep-sky objects)";
    loadMs = nowMsSky() - t0;
    Log::line("photo: sky content loaded in " + std::to_string(loadMs) + " ms" + (note.empty() ? "" : " (" + note + ")"));
}

// The noise inside a star's footprint over an exposure of T seconds whose middle has the axes Bm and the observer fm,
// and the limits it gives. Noise per pixel: sky (at the boresight) + dark + read, from the instrument.
SatelliteSim::PhotoState::SkyNoise SatelliteSim::PhotoState::skyNoise(SatelliteSim &sim, const Basis &Bm, const ObsFrame &fm, double T) const
{
    const photo::Instrument &I = cur();
    const int nb = bands();
    const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
    SkyNoise L;
    T = std::max(T, 1e-6);
    L.transmission = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, Bm.z, 0.0, kExt));
    L.nEffPx = 4.0 * kPiP * (sigmaPx * sigmaPx + 1.0 / 12.0);
    const double nPsf = psfNoiseAreaPx(), area5 = nPsf > 0.0 ? nPsf : L.nEffPx;
    double lumB[3] = {0, 0, 0}; // the sky in each band's colour (skyLumBands; a set sky is white)
    if (wantSky)
    {
        const glm::dvec3 enu(glm::dot(Bm.z, fm.ex), glm::dot(Bm.z, fm.ey), glm::dot(Bm.z, fm.ez));
        double bearing = std::atan2(enu.x, enu.y);
        if (bearing < 0.0) bearing += 2.0 * kPiP;
        L.skyLum = skyLumBands(sim, bearing, std::max(enu.z, 0.0), lumB);
    }
    for (int b = 0; b < nb; ++b)
    {
        L.skyRate[b] = I.skyElectronsPerPxSec(0.0, b, bin) * lumB[b];
        const double perPx = (L.skyRate[b] + I.darkEPerS * bin * bin) * T + I.readNoiseE * I.readNoiseE * bin * bin;
        L.noiseE[b] = std::sqrt(L.nEffPx * perPx);
        L.limitRate[b] = limitFraction * L.noiseE[b] / T;
        const double r0 = I.pointElectronsPerSec(0.0, b) * L.transmission;
        L.magNoise[b] = -2.5 * std::log10(L.limitRate[b] / r0);
        L.mag5Sigma[b] = -2.5 * std::log10(5.0 * std::sqrt(area5 * perPx) / T / r0); // the PSF's area, as skyBegin reports
    }
    return L;
}

// An exposure started now (the window's read-out before the shutter opens): the sensor's axes and the observer at the
// sim's time. An exposure's own numbers are skyBegin's, at its middle.
SatelliteSim::PhotoState::SkyNoise SatelliteSim::PhotoState::limitPreview(SatelliteSim &sim) const
{
    const double tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    const glm::dvec3 u = glm::normalize(glm::dvec3(sim.obsDir));
    const ObsFrame f = obsFrameAt(u, sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), tNow);
    return skyNoise(sim, basisNow(sim), f, exposureS);
}

// The limit, then the sources of this exposure. Called at the end of begin(): t0, the tracking and the PSF are set.
void SatelliteSim::PhotoState::skyFinish(SatelliteSim &sim)
{
    if (sky && sky->deferred && sky->serial == serial) skyBegin(sim, true);
}

void SatelliteSim::PhotoState::skyBegin(SatelliteSim &sim, bool finish)
{
    if (!sky) sky = std::make_shared<Sky>();
    Sky &S = *sky;
    if (videoKeep(S.keep.gen) && S.keep.valid && S.keep.T == exposureS && S.keep.f == focalPx())
    {
        // The last exposure's list and rasters while the field stays inside what they were made for.
        bool ok = true;
        for (const double t : {t0, t0 + 0.5 * exposureS, tEnd})
        {
            const Basis B = basisAt(t);
            for (int c = 0; c < 4 && ok; ++c)
            {
                const double px = (c & 1) ? (double)tw : 0.0, py = (c & 2) ? (double)th : 0.0;
                const glm::dvec3 d = glm::normalize(B.z + B.x * ((px - centreX()) / S.keep.f) + B.y * (-(py - centreY()) / S.keep.f));
                double x = 0.0, y = 0.0;
                ok = S.keep.exact ? pixelOf(S.keep.B0, d, x, y) && std::abs(x - px) + std::abs(y - py) < 0.25
                                  : glm::dot(d, S.keep.c) >= S.keep.cosRad;
            }
        }
        if (ok)
        {
            S.kept = true;
            S.serial = serial;
            S.batches = 0;
            S.moving.clear();
            S.wholePath = false;
            S.movingCursor = 0;
            S.pathSegments = S.pathSources = 0;
            S.nStatic = 0;
            S.queryMs = S.dsoMs = S.rasterMs = S.emitMs = 0.0;
            S.instances = 0;
            for (Sky::Src &s : S.srcs) s.isStatic = 0;
            deepOwnsStars = S.keep.deepOwns;
            sourceLimitRate = S.lim.limitRate[0];
            S.deferred = false;
            S.built = true;
            return;
        }
    }
    if (videoRun) // (begin() left the layers: the ones made for the old list go now)
    {
        if (S.layer >= 0) layerRelease(S.layer);
        for (const Sky::Obj &rec : S.objs)
            if (rec.layer >= 0) layerRelease(rec.layer);
    }
    S.kept = false;
    S.keep.valid = false;
    if (!finish) skyBgValid = false;
    S.deferred = false;
    const photo::Instrument &I = cur();
    const int nb = bands();
    S.serial = serial;
    S.batches = 0;
    S.built = false;
    std::vector<Sky::Src>().swap(S.srcs); // not clear(): a 2,000,000-star list is 128 MB, the next may be 3 MB
    S.moving.clear();
    S.wholePath = false;
    S.movingCursor = 0;
    S.pathSegments = S.pathSources = 0;
    S.objs.clear();
    S.layer = -1;
    S.objLayers = false;
    S.rasters = 0;
    S.stamps = 0;
    S.layersFailed = 0;
    S.nReal = S.nFill = S.nDsoStars = S.nStatic = S.nSkippedFaint = S.nThinned = S.thinnedTiles = 0;
    S.queryMs = S.dsoMs = S.rasterMs = S.emitMs = 0.0;
    S.instances = 0;
    S.smoothRecentred = false;
    S.nSmoothFaint = S.nStamp = 0;
    for (double &v : S.layerSum) v = 0.0;
    deepOwnsStars = false;

    // ── The limit: a source whose electrons over the exposure are under limitFraction x the noise in its own
    // footprint is not worth drawing. Noise per pixel: sky + dark + read, from the instrument. ──
    const double T = exposureS;
    const double tMid = t0 + 0.5 * T;
    const Basis B0 = basisAt(t0), Bm = basisAt(tMid), B1 = basisAt(tEnd);
    const ObsFrame fm = obsFrameAt(obsU, obsR, tMid);
    const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
    Sky::Limit L;
    // The model sky's numbers (skyNoise, shared with the window's limitPreview); then the background the exposure
    // really has. The reported 5-sigma limit uses the PSF's own noise-equivalent area (the pupil PSF is wider than the
    // Gaussian: sct8 158 px against 78); the skip rule keeps the Gaussian footprint (it draws a little more, never less).
    const SkyNoise N = skyNoise(sim, Bm, fm, T);
    L.transmission = N.transmission;
    L.nEffPx = N.nEffPx;
    const double nPsf = psfNoiseAreaPx();
    L.nEffPsfPx = nPsf > 0.0 ? nPsf : L.nEffPx;
    // The background: the flat model at the boresight until the scene render is in, then what the render holds
    // over the field (skyBg*, SatelliteSimPhotoSceneHook.cpp): the lowest tenth of its sky for the skip rule (no
    // star is dropped that the darkest part of the frame would show), the median for the 5-sigma limit.
    L.measured = skyBgValid;
    L.skyFraction = skyBgValid ? skyBgSkyFraction : 1.0;
    for (int b = 0; b < nb; ++b)
    {
        L.skyModel[b] = N.skyRate[b]; // the model sky in the band's own colour
        L.skyRate[b] = skyBgValid ? skyBgLow[b] : L.skyModel[b];
        L.skyMedian[b] = skyBgValid ? skyBgMedian[b] : L.skyModel[b];
        auto noiseOf = [&](double sky, double area) {
            return std::sqrt(area * ((std::max(sky, 0.0) + I.darkEPerS * bin * bin) * T + I.readNoiseE * I.readNoiseE * bin * bin));
        };
        L.noiseE[b] = noiseOf(L.skyRate[b], L.nEffPx);
        L.limitRate[b] = limitFraction * L.noiseE[b] / T;
        const double r0 = I.pointElectronsPerSec(0.0, b) * L.transmission;
        L.magNoise[b] = -2.5 * std::log10(L.limitRate[b] / r0);
        L.mag5Sigma[b] = -2.5 * std::log10(5.0 * noiseOf(L.skyMedian[b], L.nEffPsfPx) / T / r0);
        L.mag5Model[b] = -2.5 * std::log10(5.0 * noiseOf(L.skyModel[b], L.nEffPsfPx) / T / r0);
    }
    sourceLimitRate = L.limitRate[0];
    // The Gaia G that holds every star above the limit in some band, whatever its colour, with no extinction.
    L.gNoise = -99.0;
    for (int b = 0; b < nb; ++b)
    {
        double off = -99.0; // max over colour of G - m_band
        for (double bprp = -0.6; bprp <= 5.0; bprp += 0.1)
        {
            double v, bv;
            photo::gaiaToJohnson(0.0, bprp, v, bv);
            off = std::max(off, -photo::bandMagFromV(I.bands[(size_t)b].name, v, bv));
        }
        const double mNoExt = -2.5 * std::log10(L.limitRate[b] / I.pointElectronsPerSec(0.0, b));
        L.gNoise = std::max(L.gNoise, mNoExt + off + 0.3); // HYG rows carry their own V: a margin for them
    }
    S.lim = L;
    if (!wantStars || !(wantDeepStars || wantDso))
    {
        S.lim.reason = "off";
        // No stars are drawn: all of the starlight is diffuse (the table is opened for that alone).
        if (sceneWanted() && sceneMilkyWay && sceneStarlightCounts) S.load(sim);
        starlightBuild(S.fill.isOpen() ? &S.fill : nullptr, false, -99.0, S.lim.limitRate, S.fill.isOpen() ? S.fill.mag0() : 8.0);
        return;
    }
    S.load(sim);

    // ── The field: the target's rectangle on the sky. A centred target that does not move on the sky is asked for
    // exactly; anything else by a square around every place its corners reach. ──
    const double f = focalPx();
    const double reach = psfReachPx + 2.0;
    auto dirOfPx = [&](const Basis &b, double x, double y) {
        return glm::normalize(b.z + b.x * ((x - centreX()) / f) + b.y * (-(y - centreY()) / f));
    };
    const double cornersX[5] = {0.0, (double)tw, 0.0, (double)tw, 0.5 * tw}, cornersY[5] = {0.0, 0.0, (double)th, (double)th, 0.5 * th};
    S.fieldStatic = true;
    for (int c = 0; c < 5; ++c)
    {
        const glm::dvec3 d = dirOfPx(B0, cornersX[c], cornersY[c]);
        double x, y;
        for (const Basis *b : {&Bm, &B1})
            if (!pixelOf(*b, d, x, y) || std::abs(x - cornersX[c]) + std::abs(y - cornersY[c]) >= 0.05) S.fieldStatic = false;
    }
    const bool centred = std::abs(centreX() - 0.5 * tw) < 1e-6 && std::abs(centreY() - 0.5 * th) < 1e-6;
    photo::SkyField F;
    if (S.fieldStatic && centred)
    {
        double pa;
        pointingOf(B0, F.raDeg, F.decDeg, pa);
        F.rollDeg = pa;
        F.widthDeg = ((double)tw + 2.0 * reach) / f / kRadP;
        F.heightDeg = ((double)th + 2.0 * reach) / f / kRadP;
    }
    else
    {
        const glm::dvec3 c = glm::normalize(dirOfPx(B0, 0.5 * tw, 0.5 * th) + dirOfPx(B1, 0.5 * tw, 0.5 * th) + dirOfPx(Bm, 0.5 * tw, 0.5 * th) * 1e-3);
        double rad = 0.0;
        for (const Basis *b : {&B0, &Bm, &B1})
            for (int k = 0; k < 4; ++k)
                rad = std::max(rad, std::acos(std::clamp(glm::dot(c, dirOfPx(*b, cornersX[k], cornersY[k])), -1.0, 1.0)));
        rad = std::min(rad + reach / f, 80.0 * kRadP);
        if (videoRun)
        {
            // The next exposures' field too: four minutes of the sky's drift past the target, at most a third of its size.
            const double rate = std::acos(std::clamp(glm::dot(dirOfPx(B0, 0.5 * tw, 0.5 * th), dirOfPx(B1, 0.5 * tw, 0.5 * th)), -1.0, 1.0)) / std::max(T, 1e-6);
            rad = std::min(rad + std::clamp(rate * 240.0, 1e-5, rad / 3.0), 80.0 * kRadP);
        }
        S.keep.c = c;
        S.keep.cosRad = std::cos(std::max(rad - reach / f, 0.0));
        F.raDeg = std::fmod(std::atan2(c.y, c.x) / kRadP + 360.0, 360.0);
        F.decDeg = std::asin(std::clamp(c.z, -1.0, 1.0)) / kRadP;
        F.rollDeg = 0.0;
        F.widthDeg = F.heightDeg = 2.0 * std::tan(rad) / kRadP;
    }
    S.field = F;
    S.epochYear = 2000.0 + t0 / (365.25 * 86400.0);
    S.lim.fieldDeg2 = rectSolidAngleDeg2(0.5 * F.widthDeg * kRadP, 0.5 * F.heightDeg * kRadP);

    // ── The cut: the noise limit, the end of the catalogue, or the star cap, whichever is brightest ──
    const bool haveTiles = S.tiles.isOpen() && wantDeepStars;
    const bool haveFill = haveTiles && S.fill.isOpen() && wantFill;
    double gCut = S.lim.gNoise;
    const char *reason = "noise";
    if (haveTiles)
    {
        const double tier = (double)S.tiles.limitG();
        const double end = haveFill ? S.fill.mag0() + S.fill.bins() * S.fill.dmag() : tier;
        S.lim.catalogueEndG = end;
        if (gCut > end) gCut = end, reason = "catalogue";
        if (haveFill && gCut > tier)
        {
            // Gaia's own counts over the tiles the field touches (G 8 up) say how many stars a limit asks for.
            const double rB = F.boundingRadiusDeg();
            auto expected = [&](double g) { return S.fill.densityPerSqDeg(F.raDeg, F.decDeg, rB, S.fill.mag0(), g) * S.lim.fieldDeg2; };
            while (gCut > tier && expected(gCut) > (double)skyStarCap)
            {
                gCut = std::max(tier, std::floor(gCut / S.fill.dmag() - 1e-9) * S.fill.dmag());
                reason = "count";
            }
            S.lim.expectedStars = expected(gCut);
        }
    }
    S.lim.gLimit = gCut;
    S.lim.reason = reason;
    // What these stars leave undrawn is the exposure's diffuse starlight (SatelliteSimPhotoStarlight.cpp). Without
    // the tiles the built-in provider draws the HYG stars (V 8.5) whatever the limit.
    {
        const double none[3] = {0.0, 0.0, 0.0};
        starlightBuild(S.fill.isOpen() ? &S.fill : nullptr, true, haveTiles ? gCut : 8.5, haveTiles ? S.lim.limitRate : none,
                       haveTiles ? (double)S.tiles.limitG() : 8.5);
    }

    // The list waits for the scene render: its background sets the limit (skyFinish runs this again).
    if (!finish && sceneWanted())
    {
        S.deferred = true;
        return;
    }

    // ── The stars ──
    const double q0 = nowMsSky();
    auto ratesOf = [&](double v, double bv, float out[3]) {
        bool keep = false;
        for (int b = 0; b < 3; ++b)
        {
            out[b] = b < nb ? (float)I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, v, bv), b) : 0.0f;
            if (b < nb && (double)out[b] >= S.lim.limitRate[b]) keep = true;
        }
        return keep;
    };
    // The count table already has the globular clusters' own stars taken out (make_deep_star_catalog.py
    // remove_globulars), so the fill is drawn as it comes: nothing is thinned here.
    std::vector<int> dsoHit;
    if (wantDso && S.dsoOk) S.dso.inField(F, dsoHit);
    if (haveTiles)
    {
        deepOwnsStars = true;
        std::vector<photo::SkyStar> stars;
        const photo::StarFieldCounts n = photo::starsInField(S.tiles, haveFill ? &S.fill : nullptr, F, gCut, S.epochYear, stars);
        S.nReal = n.real;
        S.nFill = n.fill;
        S.srcs.reserve(stars.size());
        double drawnE[3] = {0, 0, 0}, realE[3] = {0, 0, 0}, realV10 = 0.0; // the light account (starlightAccount)
        for (const photo::SkyStar &s : stars)
        {
            Sky::Src o;
            const bool keep = ratesOf(s.v, s.bv, o.rate);
            for (int k = 0; k < 3; ++k)
            {
                if (keep) drawnE[k] += o.rate[k];
                if (!(s.flags & photo::kSkyStarFill)) realE[k] += o.rate[k];
            }
            if (!(s.flags & photo::kSkyStarFill)) realV10 += std::pow(10.0, -0.4 * ((double)s.v - 10.0));
            if (!keep)
            {
                ++S.nSkippedFaint;
                if (s.flags & photo::kSkyStarFill) --S.nFill;
                else --S.nReal;
                continue;
            }
            o.dir = raDecDir(s.raDeg, s.decDeg);
            o.v = s.v, o.bv = s.bv, o.g = s.g;
            o.tile = (uint32_t)s.tile;
            o.index = s.index;
            o.flags = s.flags;
            o.kind = (s.flags & photo::kSkyStarFill) ? 4 : 3;
            o.isStatic = 0;
            S.srcs.push_back(o);
        }
        if (S.fieldStatic && centred) starlightAccount(S.lim.fieldDeg2, drawnE, realE, realV10, stars.size());
    }
    S.queryMs = nowMsSky() - q0;

    // ── The deep-sky objects: stars to the same limit; the smooth light is rastered at the first batch ──
    const double d0 = nowMsSky();
    if (wantDso && S.dsoOk)
    {
        const std::vector<int> &hit = dsoHit;
        const double tierV = haveTiles ? (double)S.tiles.limitG() : -std::numeric_limits<double>::infinity();
        double dsoCap = std::numeric_limits<double>::infinity();
        if (haveTiles && std::string(reason) == "count") dsoCap = gCut;
        else if (haveTiles && S.fill.isOpen()) dsoCap = S.fill.mag0() + S.fill.bins() * S.fill.dmag();
        const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(obsR, satphot::kEarthRadiusM), 2.0)));
        for (const int idx : hit)
        {
            const photo::DsoObject &o = S.dso.objects()[(size_t)idx];
            if (!o.parametric()) continue; // nebulae are emission layers: another pass
            if (nebulaOwns(o.id)) continue; // ... and so is a planetary with a layer (M27, M97, the Helix): not both
            Sky::Obj rec;
            rec.index = idx;
            const glm::dvec3 od(o.unit[0], o.unit[1], o.unit[2]);
            rec.below = glm::dot(od, fm.ez) < sinLimb;
            const double bvO = o.hasBv ? o.bv : (o.kind == photo::DsoKind::OpenCluster ? 0.3 : 0.7);
            rec.totalFlux = photo::dsoTotalFlux(o, photo::DsoBand::V);
            if (rec.below)
            {
                S.objs.push_back(rec);
                continue;
            }
            // The faintest V worth a star of this colour, at the object's own extinction; never past where the
            // field's stars stop (dsoCap: the count cut, else the end of the fill's magnitudes, drawn or not).
            const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, od, 0.0, kExt));
            double vLim = -99.0;
            for (int b = 0; b < nb; ++b)
                vLim = std::max(vLim, -2.5 * std::log10(S.lim.limitRate[b] / (I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, bvO), b) * tr)));
            vLim = std::min(vLim, dsoCap);
            photo::DsoStarList list;
            bool haveList = false;
            if (o.kind == photo::DsoKind::Globular)
            {
                list = S.dso.resolveGlobular(o, vLim, tierV);
                haveList = true;
                rec.smoothScale = list.totalFlux > 0.0 ? list.remainderFlux / list.totalFlux : 1.0;
            }
            else if (o.kind == photo::DsoKind::OpenCluster)
            {
                list = photo::dsoOpenClusterStars(o, tierV);
                haveList = true;
                rec.smoothScale = 0.0;
            }
            else
                rec.smoothScale = 1.0;
            // The cluster's light budget. The real tier draws the cluster's own bright stars at their real places,
            // so the model owes the catalogue's total LESS those: not less the stars it generated above the tier
            // (M13: the real members carry 2.3 % of the total more than the generated ones did, and the cluster
            // read +2.3 %). Members = the tier's stars inside the footprint that are no brighter than a member can
            // be, less the field's share from an annulus outside the cluster. A globular's smooth remainder takes
            // the difference; an open cluster has none, so its generated stars are dimmed (never brightened).
            if (haveList && haveTiles && list.totalFlux > 0.0)
            {
                const bool gc = o.kind == photo::DsoKind::Globular;
                const double rIn = gc ? std::min(o.rtArcmin, o.rhArcmin > 0.0 ? 5.0 * o.rhArcmin : o.rtArcmin) / 60.0 : 0.9 * o.diamArcmin / 60.0;
                const double rA = std::max(1.5 * rIn, o.radiusArcsec / 3600.0), rB = std::sqrt(rA * rA + 1.44);
                const double vBright = gc ? (o.hasDistanceModulus ? o.distanceModulus - 3.0 : -99.0) : o.v1 - 0.5;
                std::vector<photo::SkyStar> near;
                S.tiles.cone(o.raDeg, o.decDeg, rB, tierV, S.epochYear, near);
                double in = 0.0, field = 0.0;
                size_t nIn = 0;
                for (const photo::SkyStar &st : near)
                {
                    if ((double)st.v < vBright) continue;
                    double u[3];
                    photo::healpix::unitVector(st.raDeg, st.decDeg, u);
                    const double sep = photo::healpix::separationDeg(u, o.unit);
                    const double fl = std::pow(10.0, -0.4 * (double)st.v);
                    if (sep <= rIn) in += fl, ++nIn;
                    else if (sep >= rA && sep <= rB) field += fl;
                }
                rec.membersFieldFlux = field * (rIn * rIn) / (rB * rB - rA * rA);
                rec.membersFlux = std::max(0.0, in - rec.membersFieldFlux);
                rec.membersArcsec = rIn * 3600.0;
                rec.membersStars = nIn;
                const double owed = std::max(0.0, list.totalFlux - rec.membersFlux);
                if (gc)
                {
                    list.remainderFlux = std::max(0.0, owed - list.drawnFlux);
                    rec.smoothScale = list.remainderFlux / list.totalFlux;
                }
                // No remainder left to take it (an open cluster, or a globular resolved to its last star: M13 on
                // `research1m` draws 95.8 % of V as stars against 94.8 % owed): the generated stars are dimmed.
                if (list.drawnFlux > owed && list.drawnFlux > 0.0)
                    rec.starScale = std::clamp(owed / list.drawnFlux, 0.0, 1.0);
            }
            if (haveList)
            {
                rec.skipped = list.skippedCount;
                rec.skippedFlux = list.skippedFlux;
                rec.remainderFlux = list.remainderFlux;
                const double dimMag = rec.starScale < 1.0 ? (rec.starScale > 0.0 ? -2.5 * std::log10(rec.starScale) : 99.0) : 0.0;
                for (photo::DsoStar st : list.stars)
                {
                    if (st.v > vLim) continue; // an open cluster's list is not cut by the library
                    st.v += dimMag;
                    Sky::Src s;
                    if (!ratesOf(st.v, bvO, s.rate)) continue;
                    double ra, dec;
                    photo::dsoStarToSky(o, st, ra, dec);
                    s.dir = raDecDir(ra, dec);
                    s.v = (float)st.v, s.bv = (float)bvO, s.g = (float)st.v;
                    s.tile = (uint32_t)idx;
                    s.index = (int64_t)rec.stars;
                    s.flags = 0;
                    s.kind = 5;
                    s.isStatic = 0;
                    S.srcs.push_back(s);
                    ++rec.stars;
                    rec.drawnFlux += std::pow(10.0, -0.4 * st.v);
                }
                S.nDsoStars += rec.stars;
            }
            // The limit for smooth light is the stars' rule over the object's own footprint: its electrons over the
            // exposure against limitFraction x the 1-sigma noise of the pixels it covers (never fewer than a
            // star's footprint). Under it in every band, no filter matched to the object would find it.
            if (rec.smoothScale > 0.0 && o.hasSmoothModel())
            {
                float rate[3];
                ratesOf(o.v - 2.5 * std::log10(rec.smoothScale), bvO, rate);
                const double rPx = o.radiusArcsec / I.plateScaleArcsec(bin);
                // On a moving field the light is spread along the object's trail: the pixels it covers are its disc
                // swept over the exposure's path (a fixed mount trails a 30 arcmin galaxy 2.5 px in 30 s on
                // `landscape`, 50 px in 600 s), so the noise it is judged against grows with that area.
                double trailPx = 0.0;
                {
                    double xa, ya, xb, yb;
                    if (pixelOf(basisAt(t0), od, xa, ya) && pixelOf(basisAt(tEnd), od, xb, yb)) trailPx = std::hypot(xb - xa, yb - ya);
                }
                const double rEff = std::max(rPx, std::sqrt(S.lim.nEffPx / kPiP));
                const double area = kPiP * rEff * rEff + 2.0 * rEff * trailPx;
                const double grow = std::sqrt(std::max(1.0, area / S.lim.nEffPx));
                rec.faint = true;
                for (int b = 0; b < nb; ++b)
                    if ((double)rate[b] * tr >= S.lim.limitRate[b] * grow) rec.faint = false;
                if (rec.faint) ++S.nSmoothFaint;
            }
            // A smooth object far smaller than the PSF is a point: the raster has no PSF.
            if (!rec.faint && rec.smoothScale > 0.0 && o.radiusArcsec / I.plateScaleArcsec(bin) < 1.5 * sigmaPx)
            {
                Sky::Src s;
                const double vObj = o.v - 2.5 * std::log10(rec.smoothScale);
                ratesOf(vObj, bvO, s.rate);
                s.dir = od;
                s.v = (float)vObj, s.bv = (float)bvO, s.g = (float)vObj;
                s.tile = (uint32_t)idx;
                s.index = -1;
                s.flags = 0;
                s.kind = 5;
                s.isStatic = 0;
                S.srcs.push_back(s);
                rec.asPoint = true;
            }
            S.objs.push_back(rec);
        }
    }
    S.dsoMs = nowMsSky() - d0;
    S.built = true;
    S.keep.valid = videoRun;
    S.keep.gen = layersGen;
    S.keep.exact = S.fieldStatic && centred;
    S.keep.T = T;
    S.keep.f = f;
    S.keep.B0 = B0;
    S.keep.deepOwns = deepOwnsStars;
}

// The smooth light of the field's objects through one set of axes: planar bands x h x w electrons per second (in
// S.planes) over the target's rectangle [x0, x0 + w) x [y0, y0 + h). w = 0: nothing to add.
//
// perObject: the objects' rasters are packed (shelves, in catalogue order) into atlas layers as wide as the target,
// each object's box recorded in its Obj (layer, sx / sy, bw / bh, bx / by, and the pixel of its centre through B in
// cx / cy), and nothing is returned in planes: what a moving field adds per batch, each box at its own shift. One
// layer per object cost about 5 ms each in image and staging allocations (596 objects in a `landscape` frame).
void SatelliteSim::PhotoState::Sky::rasterSmooth(SatelliteSim &sim, PhotoState &P, const Basis &B, const ObsFrame &obs, double kExt,
                                                 int &x0, int &y0, int &w, int &h, bool perObject)
{
    (void)sim;
    x0 = y0 = w = h = 0;
    const photo::Instrument &I = P.cur();
    const int nb = P.bands();
    const int W = (int)P.tw, H = (int)P.th;
    // The raster is the target's own gnomonic grid: tangent at the boresight, whose pixel (centreX, centreY) lies
    // outside the target for a window off the optical axis (DsoRaster::boresightX / Y).
    const Basis &b = B;
    const double scale = kArcsecPerRadP / P.focalPx();
    photo::DsoRaster R;
    double pa;
    pointingOf(b, R.raDeg, R.decDeg, pa);
    R.rollDeg = pa;
    R.arcsecPerPixel = scale;
    R.width = W;
    R.height = H;
    R.boresightX = P.centreX();
    R.boresightY = P.centreY();
    struct Hit
    {
        size_t obj;
        int x0, y0, x1, y1;
    };
    std::vector<Hit> hits;
    int ux0 = W, uy0 = H, ux1 = 0, uy1 = 0;
    const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(P.obsR, satphot::kEarthRadiusM), 2.0)));
    for (size_t k = 0; k < objs.size(); ++k)
    {
        Obj &rec = objs[k];
        const photo::DsoObject &o = dso.objects()[(size_t)rec.index];
        for (double &e : rec.smoothE) e = 0.0;
        if (rec.smoothScale <= 0.0 || rec.asPoint || rec.faint || !o.hasSmoothModel()) continue;
        const glm::dvec3 od(o.unit[0], o.unit[1], o.unit[2]);
        if (glm::dot(od, obs.ez) < sinLimb) continue;
        // The box the object can touch, from its radius (galaxies are drawn to 1.5 radii).
        const double cz = glm::dot(od, b.z);
        if (cz < 0.2) continue;
        const double fpx = kArcsecPerRadP / scale;
        const double px = P.centreX() + fpx * glm::dot(od, b.x) / cz, py = P.centreY() - fpx * glm::dot(od, b.y) / cz;
        const double rpx = 1.6 * o.radiusArcsec / scale / (cz * cz) + 3.0;
        Hit hbox{k, std::max(0, (int)std::floor(px - rpx)), std::max(0, (int)std::floor(py - rpx)), std::min(W, (int)std::ceil(px + rpx)),
                 std::min(H, (int)std::ceil(py + rpx))};
        if (hbox.x1 <= hbox.x0 || hbox.y1 <= hbox.y0) continue;
        hits.push_back(hbox);
        ux0 = std::min(ux0, hbox.x0), uy0 = std::min(uy0, hbox.y0), ux1 = std::max(ux1, hbox.x1), uy1 = std::max(uy1, hbox.y1);
    }
    if (hits.empty()) return;
    if (scratch.size() != (size_t)W * H) scratch.assign((size_t)W * H, 0.0f);
    // Where each object's raster goes in the planes: the union box (one image), or a shelf of an atlas.
    struct Place
    {
        int atlas, ax, ay;
    };
    std::vector<Place> place(hits.size(), Place{0, 0, 0});
    std::vector<int> atlasH;
    if (perObject)
    {
        int ax = 0, ay = 0, sh = 0;
        for (size_t i = 0; i < hits.size(); ++i)
        {
            const int bw = hits[i].x1 - hits[i].x0, bh = hits[i].y1 - hits[i].y0;
            if (ax + bw > W) ay += sh, ax = 0, sh = 0;
            if (ay + bh > H)
            {
                atlasH.push_back(ay + sh);
                ax = ay = sh = 0;
            }
            place[i] = Place{(int)atlasH.size(), ax, ay};
            ax += bw;
            sh = std::max(sh, bh);
        }
        atlasH.push_back(ay + sh);
    }
    else
    {
        x0 = ux0, y0 = uy0, w = ux1 - ux0, h = uy1 - uy0;
        atlasH.push_back(h);
    }
    size_t next = 0;
    for (int atlas = 0; atlas < (int)atlasH.size(); ++atlas)
    {
        const int pw = perObject ? W : w, ph = atlasH[(size_t)atlas];
        planes.assign((size_t)nb * pw * ph, 0.0f);
        const size_t firstHit = next;
        for (; next < hits.size() && place[next].atlas == atlas; ++next)
        {
            const Hit &hb = hits[next];
            Obj &rec = objs[hb.obj];
            const photo::DsoObject &o = dso.objects()[(size_t)rec.index];
            const photo::DsoRasterResult res = photo::dsoRasterizeSmooth(o, R, scratch.data(), photo::DsoBand::V, rec.smoothScale);
            if (res.stamp) ++nStamp;
            const glm::dvec3 od(o.unit[0], o.unit[1], o.unit[2]);
            const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(obs.obsEci, od, 0.0, kExt)) *
                              P.sceneTransmit(od, 0.5 * (P.t0 + P.tEnd)); // the rendered scene at the object's centre, mid-exposure
            const double bvO = o.hasBv ? o.bv : 0.7;
            double k[3] = {0, 0, 0};
            for (int bnd = 0; bnd < nb; ++bnd)
                k[bnd] = I.pointElectronsPerSec(photo::bandMagFromV(I.bands[(size_t)bnd].name, 0.0, bvO), bnd) * tr;
            // What is copied: the raster's box inside the union box, or (perObject) inside the object's own box.
            const int cx0 = perObject ? hb.x0 : ux0, cy0 = perObject ? hb.y0 : uy0, cx1 = perObject ? hb.x1 : ux1, cy1 = perObject ? hb.y1 : uy1;
            const int bx0 = std::max(res.x0, cx0), by0 = std::max(res.y0, cy0), bx1 = std::min(res.x1, cx1), by1 = std::min(res.y1, cy1);
            // Target pixel (xx, yy) is plane texel (xx - ox, yy - oy).
            const int ox = perObject ? hb.x0 - place[next].ax : ux0, oy = perObject ? hb.y0 - place[next].ay : uy0;
            double sum = 0.0;
            for (int yy = by0; yy < by1; ++yy)
            {
                const float *src = scratch.data() + (size_t)yy * W;
                for (int bnd = 0; bnd < nb; ++bnd)
                {
                    float *dst = planes.data() + ((size_t)bnd * ph + (size_t)(yy - oy)) * pw - ox;
                    const float kk = (float)k[bnd];
                    for (int xx = bx0; xx < bx1; ++xx) dst[xx] += src[xx] * kk;
                }
                for (int xx = bx0; xx < bx1; ++xx) sum += src[xx];
            }
            for (int bnd = 0; bnd < nb; ++bnd) rec.smoothE[bnd] = sum * k[bnd];
            if (perObject)
            {
                const double cz0 = glm::dot(od, B.z);
                rec.layer = cz0 > 0.2 && sum > 0.0 ? -2 : -1; // -2: in this atlas, the layer is made below
                rec.sx = place[next].ax, rec.sy = place[next].ay, rec.bw = hb.x1 - hb.x0, rec.bh = hb.y1 - hb.y0;
                rec.bx = hb.x0, rec.by = hb.y0;
                if (rec.layer == -2)
                {
                    rec.cx = P.centreX() + P.focalPx() * glm::dot(od, B.x) / cz0;
                    rec.cy = P.centreY() - P.focalPx() * glm::dot(od, B.y) / cz0;
                }
            }
            // The raster's own box back to zero for the next object.
            for (int yy = std::max(res.y0, 0); yy < std::min(res.y1, H); ++yy)
                std::fill(scratch.begin() + (ptrdiff_t)((size_t)yy * W + std::max(res.x0, 0)),
                          scratch.begin() + (ptrdiff_t)((size_t)yy * W + std::min(res.x1, W)), 0.0f);
        }
        // The PSF on the objects' smooth light (PhotoState::psfConvolveImage): each object's box when they are packed.
        if (P.psfSmoothLight && ph > 0)
        {
            if (!perObject) P.psfConvolveImage(planes.data(), pw, ph);
            else
                for (size_t i = firstHit; i < next; ++i)
                    P.psfConvolveImage(planes.data(), pw, ph, place[i].ax, place[i].ay, hits[i].x1 - hits[i].x0, hits[i].y1 - hits[i].y0);
        }
        if (perObject)
        {
            const int id = ph > 0 ? P.layerCreate(planes.data(), 0, 0, pw, ph) : -1;
            if (id < 0) ++layersFailed;
            for (size_t i = firstHit; i < next; ++i)
                if (objs[hits[i].obj].layer == -2) objs[hits[i].obj].layer = id;
        }
    }
}

// The provider: the exposure's list (stars of the tiles, fill stars, deep-sky-object stars) and the smooth image.
//
// DRAWN ONCE. A source whose pixel position at the exposure's start, middle and end agrees within 0.05 px (the
// threshold emit() uses for one batch) is static on the sensor: in a stepped exposure it is one splat carrying the
// whole exposure, queued with the first batch. Under equatorial tracking that is every star; under alt-az tracking
// the stars near the boresight; under fixed tracking the stars at the celestial pole; under satellite tracking none.
// A source that moves is drawn per batch: one swept segment when its path over the batch is straight and uniform
// within 0.05 px (checked at the middle boundary), else one per sub-step. A live exposure accumulates per batch.
struct SatelliteSim::PhotoState::SkySource final : SourceProvider
{
    const char *name() const override { return "sky"; }

    // The whole path of the moving sources S.moving[i0, i1) over a stepped exposure. Each path is halved at sub-step
    // boundaries until every piece is straight and uniform within skyPathTolPx at its middle (and its quarters when
    // it spans four sub-steps or more) and its transmission (extinction x the scene's mask) at both ends and the middle
    // agrees within skyPathTrTol; a piece one sub-step long is always taken. A piece is one swept segment carrying
    // rate x its mean transmission x its time: a star trail on a fixed mount is one segment for 30 s, a few for 600 s,
    // where the per-batch drawing made one per 7.5 s batch.
    static void emitPaths(PhotoState &P, Sky &S, const SourceBatch &b, size_t i0, size_t i1, double sinLimb)
    {
        const int nAll = (int)S.pathT.size() - 1;
        if (nAll < 1 || i1 <= i0) return;
        const int nb = b.bands;
        const Basis &Bm = S.pathB[(size_t)nAll / 2];
        const double sweep = std::max(std::acos(std::clamp(glm::dot(S.pathB.front().z, Bm.z), -1.0, 1.0)),
                                      std::acos(std::clamp(glm::dot(S.pathB.back().z, Bm.z), -1.0, 1.0)));
        const double cosReach = std::cos(std::min(b.fieldRadiusRad + sweep, 89.0 * kRadP));
        const double tol = P.skyPathTolPx, trTol = P.skyPathTrTol, sigFrac = P.skyPathSigFrac;
        const double W = (double)P.tw, H = (double)P.th, pad = 320.0; // the smooth wing's grid reaches 256 px out
        // A pixel's 1-sigma noise over the exposure, per band: the error a piece's flat transmission leaves along its
        // trail is held under a tenth of it (below), so a faint star's piece may be long where a bright one's is not.
        double sigPx[3] = {1e30, 1e30, 1e30};
        for (int k = 0; k < nb; ++k) sigPx[k] = S.lim.noiseE[k] / std::sqrt(std::max(S.lim.nEffPx, 1.0));
        struct Node
        {
            double x = 0, y = 0, tr = 0;
            bool ok = false;
            int cls = 0;
        };
        struct Seg
        {
            double x0, y0, x1, y1, el[3], dt;
        };
        struct Out
        {
            std::vector<Seg> segs;
            uint64_t sources = 0, counts[4] = {0, 0, 0, 0};
        };
        auto work = [&](size_t m0, size_t m1, Out &out) {
            auto node = [&](const glm::dvec3 &d, int k) {
                Node v;
                v.ok = P.pixelOf(S.pathB[(size_t)k], d, v.x, v.y);
                const ObsFrame &o = S.pathObs[(size_t)k];
                const double c = glm::dot(d, o.ez);
                if (c < sinLimb) return v; // tr 0: under the horizon
                v.tr = S.extTransmission(glm::dot(d, o.obsEci) / glm::length(o.obsEci)) * P.sceneTransmitM(S.pathMask[(size_t)k], d, &v.cls);
                return v;
            };
            // How far node v at boundary k is from the uniform chord a (ka) -> c (kb).
            auto off = [&](const Node &a, const Node &c, const Node &v, int ka, int kb, int k) {
                const double u = (S.pathT[(size_t)k] - S.pathT[(size_t)ka]) / std::max(S.pathT[(size_t)kb] - S.pathT[(size_t)ka], 1e-12);
                return std::abs(v.x - (a.x + (c.x - a.x) * u)) + std::abs(v.y - (a.y + (c.y - a.y) * u));
            };
            struct Piece
            {
                int ka, kb;
                Node a, c;
            };
            std::vector<Piece> stack;
            for (size_t m = m0; m < m1; ++m)
            {
                const Sky::Src &s = S.srcs[S.moving[m]];
                if (glm::dot(s.dir, Bm.z) < cosReach) continue;
                ++out.sources;
                stack.clear();
                stack.push_back({0, nAll, node(s.dir, 0), node(s.dir, nAll)});
                while (!stack.empty())
                {
                    const Piece p = stack.back();
                    stack.pop_back();
                    const int span = p.kb - p.ka, km = p.ka + span / 2;
                    const double dt = S.pathT[(size_t)p.kb] - S.pathT[(size_t)p.ka];
                    Node mid;
                    bool take = span == 1;
                    if (!take)
                    {
                        mid = node(s.dir, km);
                        if (p.a.ok && p.c.ok && mid.ok)
                        {
                            const double dev = off(p.a, p.c, mid, p.ka, p.kb, km);
                            // Off the target and the wing's grid all along (the chord, its middle, its bulge): nothing.
                            const double e = pad + 2.0 * dev;
                            if (std::max({p.a.x, mid.x, p.c.x}) < -e || std::min({p.a.x, mid.x, p.c.x}) > W + e ||
                                std::max({p.a.y, mid.y, p.c.y}) < -e || std::min({p.a.y, mid.y, p.c.y}) > H + e)
                                continue;
                            // The transmission's change across the piece: its trail is drawn flat at the mean, so an end
                            // is off by half the change x the electrons a pixel of the trail gets (at most rate x
                            // time / length, all of a cross-section in one pixel); held under 0.1 sigma of a pixel.
                            const double trMax = std::max({p.a.tr, mid.tr, p.c.tr});
                            const double len = std::max(std::hypot(p.c.x - p.a.x, p.c.y - p.a.y), 1.0);
                            double allow = 0.05;
                            for (int k = 0; k < nb; ++k)
                            {
                                const double epp = (double)s.rate[k] * trMax * dt / len;
                                if (epp > 0.0) allow = std::min(allow, sigFrac * sigPx[k] / epp);
                            }
                            allow = std::max(allow, trTol) * trMax;
                            take = dev < tol && std::abs(p.a.tr - p.c.tr) <= allow && std::abs(mid.tr - 0.5 * (p.a.tr + p.c.tr)) <= allow &&
                                   (p.a.cls == 1) == (p.c.cls == 1) && (mid.cls == 1) == (p.a.cls == 1);
                            if (take && span >= 4)
                            {
                                const int k1 = p.ka + span / 4, k3 = p.ka + (3 * span) / 4;
                                const Node q1 = node(s.dir, k1), q3 = node(s.dir, k3);
                                take = q1.ok && q3.ok && off(p.a, p.c, q1, p.ka, p.kb, k1) < tol && off(p.a, p.c, q3, p.ka, p.kb, k3) < tol &&
                                       std::abs(q1.tr - 0.75 * p.a.tr - 0.25 * p.c.tr) <= allow && std::abs(q3.tr - 0.25 * p.a.tr - 0.75 * p.c.tr) <= allow;
                            }
                        }
                    }
                    if (!take)
                    {
                        stack.push_back({km, p.kb, mid, p.c});
                        stack.push_back({p.ka, km, p.a, mid});
                        continue;
                    }
                    if (!p.a.ok || !p.c.ok) continue;
                    ++out.counts[span >= 2 ? mid.cls : p.a.cls];
                    const double tr = span >= 2 ? 0.25 * (p.a.tr + 2.0 * mid.tr + p.c.tr) : 0.5 * (p.a.tr + p.c.tr);
                    const double r[3] = {s.rate[0] * tr, s.rate[1] * tr, s.rate[2] * tr};
                    bool keep = false;
                    for (int k = 0; k < nb; ++k) keep = keep || r[k] >= S.lim.limitRate[k];
                    if (!keep) continue;
                    out.segs.push_back({p.a.x, p.a.y, p.c.x, p.c.y, {r[0] * dt, r[1] * dt, r[2] * dt}, dt});
                }
            }
        };
        // On the cores in chunks, then queued in the sources' order (the frame does not depend on the threads).
        const size_t n = i1 - i0, chunk = 8192;
        const size_t nChunks = (n + chunk - 1) / chunk;
        std::vector<Out> outs(nChunks);
        std::atomic<size_t> next{0};
        auto run = [&]() {
            for (size_t c; (c = next.fetch_add(1)) < nChunks;) work(i0 + c * chunk, std::min(i1, i0 + (c + 1) * chunk), outs[c]);
        };
        const int nt = (int)std::min<size_t>(nChunks, (size_t)std::clamp((int)std::thread::hardware_concurrency() - 1, 1, 15));
        std::vector<std::thread> th;
        for (int t = 1; t < nt; ++t) th.emplace_back(run);
        run();
        for (std::thread &t : th) t.join();
        uint64_t cnt[4] = {0, 0, 0, 0};
        for (const Out &o : outs)
        {
            S.pathSources += o.sources;
            for (int k = 0; k < 4; ++k) cnt[k] += o.counts[k];
            for (const Seg &g : o.segs) P.pushInst(g.x0, g.y0, g.x1, g.y1, g.el, g.dt);
            S.pathSegments += o.segs.size();
        }
        P.sceneCount(cnt[1], cnt[2], cnt[3]);
    }

    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        PhotoState &P = *sim.photo_;
        if (!P.sky || !P.sky->built || P.sky->serial != P.serial) return;
        Sky &S = *P.sky;
        const double w0 = nowMsSky();
        const bool first = S.batches++ == 0;
        const size_t n = b.tb.size() - 1;
        const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(P.obsR, satphot::kEarthRadiusM), 2.0)));
        const size_t q0 = P.queue.size();
        const int nb = b.bands;
        auto below = [&](const double r[3]) {
            for (int k = 0; k < nb; ++k)
                if (r[k] >= S.lim.limitRate[k]) return false;
            return true;
        };
        if (first && !P.live && P.skyDrawOnce)
        {
            // Classify: static sources go in now, once, with the whole exposure.
            const double T = P.tEnd - P.t0, tMid = P.t0 + 0.5 * T;
            const Basis B0 = P.basisAt(P.t0), Bm = P.basisAt(tMid), B1 = P.basisAt(P.tEnd);
            const ObsFrame fm = obsFrameAt(P.obsU, P.obsR, tMid);
            const double cosF = b.cosField;
            for (size_t i = 0; i < S.srcs.size(); ++i)
            {
                Sky::Src &s = S.srcs[i];
                double xa, ya, xb, yb, xm, ym;
                const bool vis = P.pixelOf(B0, s.dir, xa, ya) && P.pixelOf(Bm, s.dir, xm, ym) && P.pixelOf(B1, s.dir, xb, yb);
                if (vis && std::abs(xb - xa) + std::abs(yb - ya) < 0.05 && std::abs(xm - xa) + std::abs(ym - ya) < 0.05)
                {
                    s.isStatic = 1;
                    ++S.nStatic;
                    if (glm::dot(s.dir, B0.z) < cosF || glm::dot(s.dir, fm.ez) < sinLimb) continue;
                    const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(fm.obsEci, s.dir, 0.0, b.extinctionCoeff)) *
                                      P.sceneTransmit(s.dir, tMid); // the rendered scene's terrain and clouds
                    const double r[3] = {s.rate[0] * tr, s.rate[1] * tr, s.rate[2] * tr};
                    if (below(r)) continue;
                    const double el[3] = {r[0] * T, r[1] * T, r[2] * T};
                    P.pushInst(xa, ya, xa, ya, el, T); // the time it covers: the PSF tiers judge it once, not once per sub-step
                }
                else
                    S.moving.push_back((uint32_t)i);
            }
            if (P.skyWholePath && !S.moving.empty())
            {
                // Every sub-step boundary of the exposure: the paths are cut at them, as the per-batch drawing was.
                S.wholePath = true;
                const int nAll = P.nSub;
                S.pathT.resize((size_t)nAll + 1);
                S.pathB.resize((size_t)nAll + 1);
                S.pathObs.resize((size_t)nAll + 1);
                S.pathMask.resize((size_t)nAll + 1);
                for (int k = 0; k <= nAll; ++k)
                {
                    const double t = std::min(P.t0 + (double)k * P.subStepS, P.tEnd);
                    S.pathT[(size_t)k] = t;
                    S.pathB[(size_t)k] = P.basisAt(t);
                    S.pathObs[(size_t)k] = obsFrameAt(P.obsU, P.obsR, t);
                    S.pathMask[(size_t)k] = P.sceneMaskAt(t);
                }
                const double rObs = glm::length(S.pathObs[0].obsEci);
                S.extTab.resize(16384);
                for (size_t k = 0; k < S.extTab.size(); ++k)
                {
                    const double c = std::min(S.extC0 + S.extStep * (double)k, 1.0);
                    S.extTab[k] = std::pow(10.0, -0.4 * atmExtinctionMag(glm::dvec3(0.0, 0.0, rObs), glm::dvec3(std::sqrt(std::max(0.0, 1.0 - c * c)), 0.0, c),
                                                                         0.0, b.extinctionCoeff));
                }
            }
        }
        else if (first)
        {
            S.moving.resize(S.srcs.size());
            for (size_t i = 0; i < S.srcs.size(); ++i) S.moving[i] = (uint32_t)i;
        }
        if (S.wholePath)
        {
            // This batch's share of the moving sources, each with its whole path (the last batch takes the rest).
            const int k0 = (int)std::lround((b.tb[0] - P.t0) / std::max(P.subStepS, 1e-9));
            const int left = std::max(1, (int)std::ceil((double)(P.nSub - k0) / (double)(kSensorSlots - 1) - 1e-9));
            const size_t rest = S.moving.size() - S.movingCursor;
            const size_t take = b.tb.back() >= P.tEnd - 1e-9 ? rest : std::min(rest, (rest + (size_t)left - 1) / (size_t)left);
            emitPaths(P, S, b, S.movingCursor, S.movingCursor + take, sinLimb);
            S.movingCursor += take;
        }
        const size_t mid = n / 2;
        const double uMid = b.total > 0.0 ? (b.tb[mid] - b.tb[0]) / b.total : 0.5;
        for (const uint32_t i : S.moving)
        {
            if (S.wholePath) break;
            const Sky::Src &s = S.srcs[i];
            if (!b.inField(s.dir) || glm::dot(s.dir, b.obsMid.ez) < sinLimb) continue;
            const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(b.obsMid.obsEci, s.dir, 0.0, b.extinctionCoeff)) *
                              P.sceneTransmit(s.dir, b.tMid);
            const double r[3] = {s.rate[0] * tr, s.rate[1] * tr, s.rate[2] * tr};
            if (below(r)) continue;
            double xa, ya, xb, yb;
            if (!b.pixelOf(b.B[0], s.dir, xa, ya) || !b.pixelOf(b.B[n], s.dir, xb, yb)) continue;
            bool one = n == 1 || std::abs(xb - xa) + std::abs(yb - ya) < 0.05;
            if (!one)
            {
                double xm, ym;
                one = b.pixelOf(b.B[mid], s.dir, xm, ym) &&
                      std::abs(xm - (xa + (xb - xa) * uMid)) + std::abs(ym - (ya + (yb - ya) * uMid)) < 0.05;
            }
            if (one)
            {
                const double el[3] = {r[0] * b.total, r[1] * b.total, r[2] * b.total};
                P.pushInst(xa, ya, xb, yb, el, b.total);
                continue;
            }
            double x0 = xa, y0 = ya;
            for (size_t j = 0; j < n; ++j)
            {
                double x1, y1;
                if (!b.pixelOf(b.B[j + 1], s.dir, x1, y1)) break;
                const double dt = b.tb[j + 1] - b.tb[j];
                const double el[3] = {r[0] * dt, r[1] * dt, r[2] * dt};
                P.pushInst(x0, y0, x1, y1, el);
                x0 = x1, y0 = y1;
            }
        }
        const uint64_t added = P.queue.size() - q0;
        P.starInstances += added;
        S.instances += added;
        S.emitMs += nowMsSky() - w0;

        // The smooth light. A stepped exposure whose field does not move: one raster, added once x the exposure.
        // A live one: the same raster x each batch's time. A moving field: a raster per batch at its middle.
        bool anySmooth = false;
        for (const Sky::Obj &o : S.objs) anySmooth = anySmooth || (o.smoothScale > 0.0 && !o.asPoint && !o.below);
        if (!anySmooth) return;
        const double r0 = nowMsSky();
        int x0, y0, w, h;
        if (S.fieldStatic)
        {
            if (first && S.kept && S.rasters > 0)
            {
                if (!P.live && S.layer >= 0) P.layerAdd(S.layer, P.tEnd - P.t0);
            }
            else if (first)
            {
                const double tMid = 0.5 * (P.t0 + P.tEnd);
                S.rasterSmooth(sim, P, P.basisAt(P.t0), obsFrameAt(P.obsU, P.obsR, tMid), b.extinctionCoeff, x0, y0, w, h);
                ++S.rasters;
                if (w > 0) S.layer = P.layerCreate(S.planes.data(), x0, y0, w, h);
                for (int k = 0; k < nb && w > 0; ++k)
                    for (size_t i = 0; i < (size_t)w * h; ++i) S.layerSum[k] += S.planes[(size_t)k * w * h + i];
                if (!P.live && S.layer >= 0) P.layerAdd(S.layer, P.tEnd - P.t0);
            }
            if (P.live && S.layer >= 0) P.layerAdd(S.layer, b.total);
        }
        else
        {
            // A moving field. Each object's raster is made once, through this batch's middle axes, into an atlas
            // layer, and added per batch at the whole-pixel shifts of the object's centre. The layers are remade
            // when a frozen raster would be wrong by more than a few pixels: an object's centre 64 px from where
            // it was rastered (what the target's edge clipped then), or the field turned so far that a point at
            // an object's radius is 3 px off.
            const double f = P.focalPx(), scale = P.cur().plateScaleArcsec(P.bin);
            auto pix = [&](const Basis &B, const glm::dvec3 &d, double &x, double &y) {
                const double cz = glm::dot(d, B.z);
                if (cz < 0.2) return false;
                x = P.centreX() + f * glm::dot(d, B.x) / cz;
                y = P.centreY() - f * glm::dot(d, B.y) / cz;
                return true;
            };
            bool remake = !S.objLayers;
            if (!remake)
            {
                const double rot = std::acos(std::clamp(glm::dot(S.anchor.x, b.basisMid.x), -1.0, 1.0));
                for (const Sky::Obj &rec : S.objs)
                {
                    if (rec.smoothScale <= 0.0 || rec.asPoint || rec.below) continue;
                    const photo::DsoObject &o = S.dso.objects()[(size_t)rec.index];
                    const glm::dvec3 od(o.unit[0], o.unit[1], o.unit[2]);
                    double xa, ya, xn, yn;
                    if (!pix(S.anchor, od, xa, ya) || !pix(b.basisMid, od, xn, yn)) continue;
                    if (std::abs(xn - xa) > 64.0 || std::abs(yn - ya) > 64.0) remake = true;
                    if (rec.layer >= 0 && rot * o.radiusArcsec / scale > 3.0) remake = true;
                    if (remake) break;
                }
            }
            if (remake)
            {
                for (Sky::Obj &rec : S.objs)
                {
                    if (rec.layer >= 0) P.layerRelease(rec.layer);
                    rec.layer = -1;
                }
                S.anchor = b.basisMid;
                S.objLayers = true;
                S.rasterSmooth(sim, P, b.basisMid, b.obsMid, b.extinctionCoeff, x0, y0, w, h, true);
                if (S.rasters++ == 0)
                    for (const Sky::Obj &rec : S.objs)
                        for (int k = 0; k < nb; ++k) S.layerSum[k] += rec.layer >= 0 ? rec.smoothE[k] : 0.0;
            }
            for (const Sky::Obj &rec : S.objs)
            {
                if (rec.layer < 0) continue;
                const photo::DsoObject &o = S.dso.objects()[(size_t)rec.index];
                // Smeared as the stars are: stamps a pixel apart along the centre's path over the batch (straight
                // between its ends), at most 256 of them, each carrying its share of the batch's time.
                const glm::dvec3 od(o.unit[0], o.unit[1], o.unit[2]);
                double xa, ya, xb, yb;
                if (!pix(b.B[0], od, xa, ya) || !pix(b.B[n], od, xb, yb)) continue;
                const int m = (int)std::clamp(std::ceil(std::max(std::abs(xb - xa), std::abs(yb - ya))), 1.0, 256.0);
                for (int j = 0; j < m; ++j)
                {
                    const double u = (j + 0.5) / m, xn = xa + (xb - xa) * u, yn = ya + (yb - ya) * u;
                    P.layerAddRect(rec.layer, b.total / m, rec.sx, rec.sy, rec.bw, rec.bh, rec.bx + (int)std::lround(xn - rec.cx),
                                   rec.by + (int)std::lround(yn - rec.cy));
                }
                S.stamps += (uint32_t)m;
            }
        }
        // The raster's CPU buffers are not kept (a target-sized scratch and up to three target-sized planes: 256 MB).
        std::vector<float>().swap(S.planes);
        std::vector<float>().swap(S.scratch);
        S.rasterMs += nowMsSky() - r0;
    }
    void truthSources(SatelliteSim &sim, double limitMagV, const TruthAdd &add) override
    {
        const PhotoState &P = *sim.photo_;
        if (!P.sky || !P.sky->built || P.sky->serial != P.serial) return;
        const Sky &S = *P.sky;
        for (size_t i = 0; i < S.srcs.size(); ++i)
            if ((double)S.srcs[i].v <= limitMagV) add((int)S.srcs[i].kind, (int)i, S.srcs[i].dir, S.srcs[i].v, S.srcs[i].bv);
    }
};

void SatelliteSim::PhotoState::registerSkySources()
{
    static bool registered = false;
    if (registered) return;
    registered = true;
    satphoto::registerSourceProvider(std::make_shared<SkySource>());
}

double SatelliteSim::PhotoState::skyPixelSigma() const
{
    if (!sky || sky->serial != serial || !(sky->lim.nEffPx > 0.0)) return 0.0;
    double m = 1e300;
    for (int b = 0; b < bands(); ++b) m = std::min(m, sky->lim.noiseE[b] / std::sqrt(sky->lim.nEffPx));
    return m < 1e300 && m > 0.0 ? m : 0.0;
}

nlohmann::json SatelliteSim::PhotoState::skyJson() const
{
    nlohmann::json j;
    j["want"] = {{"deep", wantDeepStars}, {"fill", wantFill}, {"dso", wantDso}};
    j["limit_fraction"] = limitFraction;
    j["star_cap"] = skyStarCap;
    j["draw_once"] = skyDrawOnce;
    j["whole_path"] = skyWholePath;
    j["path_tol_px"] = skyPathTolPx;
    j["path_sig_frac"] = skyPathSigFrac;
    if (!sky || !sky->tried)
    {
        j["loaded"] = false;
        j["note"] = "not loaded yet: the first exposure with stars=1 opens assets/stars/deep and dso_catalog.json";
    }
    else
    {
        const Sky &S = *sky;
        j["loaded"] = true;
        j["load_ms"] = S.loadMs;
        j["deep_stars"] = S.tiles.isOpen();
        j["fill"] = S.fill.isOpen();
        j["dso_objects"] = S.dsoOk ? S.dso.objects().size() : (size_t)0;
        if (S.tiles.isOpen()) j["tier_limit_g"] = S.tiles.limitG(), j["tier_stars"] = S.tiles.header().stars;
        if (!S.note.empty()) j["note"] = S.note;
        // Memory held between exposures: the tiles' two tables, the fill's counts and colours, the catalogue.
        j["memory_mb"] = {{"tile_tables", S.tiles.isOpen() ? (S.tiles.header().npix + 1.0 + (double)S.tiles.header().npix * S.tiles.header().indexBins) * 4.0 / 1048576.0 : 0.0},
                          {"fill_tables", S.fill.isOpen() ? (double)S.tiles.header().npix * (S.fill.bins() * 6.0 + 48.0) / 1048576.0 : 0.0},
                          {"exposure_list", (double)S.srcs.capacity() * sizeof(Sky::Src) / 1048576.0},
                          {"raster_scratch", (double)(S.scratch.capacity() + S.planes.capacity()) * 4.0 / 1048576.0},
                          {"layers_gpu", layers ? (double)layers->bytesLive / 1048576.0 : 0.0}};
    }
    j["stars_from"] = deepOwnsStars ? "deep tiles (Gaia G < 12 with HYG) + fill" : "HYG catalogue (built-in provider)";
    if (sky)
    {
        const Sky &S = *sky;
        const Sky::Limit &L = S.lim;
        const int nb = bands();
        auto arr = [&](const double v[3]) {
            nlohmann::json a = nlohmann::json::array();
            for (int b = 0; b < nb; ++b) a.push_back(v[b]);
            return a;
        };
        j["limit"] = {{"footprint_px", L.nEffPx}, {"psf_noise_area_px", L.nEffPsfPx}, {"sky_e_px_s", arr(L.skyRate)}, {"noise_e", arr(L.noiseE)},
                      {"limit_rate_e_s", arr(L.limitRate)}, {"mag_noise_limit", arr(L.magNoise)}, {"mag_5sigma", arr(L.mag5Sigma)},
                      {"sky_from", L.measured ? "scene render (lowest tenth of the field's sky; mag_5sigma at its median)" : "model sky at the boresight"},
                      {"sky_model_e_px_s", arr(L.skyModel)}, {"sky_median_e_px_s", arr(L.skyMedian)},
                      {"mag_5sigma_model", arr(L.mag5Model)}, {"sky_fraction", L.skyFraction}, {"list_waits_for_scene", S.deferred},
                      {"transmission", L.transmission}, {"g_noise_limit", L.gNoise}, {"g_cut", L.gLimit},
                      {"catalogue_end_g", L.catalogueEndG}, {"cut_by", L.reason}, {"field_deg2", L.fieldDeg2},
                      {"expected_stars", L.expectedStars}};
        j["exposure"] = {{"built", S.built && S.serial == serial}, {"epoch_year", S.epochYear}, {"real", S.nReal}, {"fill", S.nFill},
                         {"dso_stars", S.nDsoStars}, {"sources", S.srcs.size()}, {"static", S.nStatic},
                         {"moving", S.moving.size()}, {"under_limit", S.nSkippedFaint}, {"fill_thinned", S.nThinned},
                         {"fill_thinned_tiles", S.thinnedTiles}, {"instances", S.instances},
                         {"field_static", S.fieldStatic}, {"objects", S.objs.size()}, {"smooth_recentred", S.smoothRecentred},
                         {"smooth_faint", S.nSmoothFaint}, {"smooth_stamps", S.nStamp},
                         {"smooth_e_per_s", arr(S.layerSum)}, {"query_ms", S.queryMs}, {"dso_ms", S.dsoMs},
                         {"raster_ms", S.rasterMs}, {"rasters", S.rasters}, {"stamps", S.stamps}, {"layers_failed", S.layersFailed}, {"emit_ms", S.emitMs},
                         {"path_segments", S.pathSegments}, {"path_sources", S.pathSources},
                         {"field", {{"ra", S.field.raDeg}, {"dec", S.field.decDeg}, {"roll", S.field.rollDeg},
                                    {"width_deg", S.field.widthDeg}, {"height_deg", S.field.heightDeg}}}};
    }
    if (layers) j["layers"] = {{"created", layers->created}, {"adds_drawn", layers->addsDrawn}, {"live_mb", (double)layers->bytesLive / 1048576.0}};
    return j;
}

// ── Harness: sensor sky [deep=0|1] [fill=0|1] [dso=0|1] [frac=<f>] [cap=<n>] [once=0|1] [path=0|1] | stars [file=] | objects ────────────
harness::Status SatelliteSim::PhotoState::harnessSky(SatelliteSim &sim, harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    const std::string what = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string("state");
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    if (what == "stars")
    {
        // The list this exposure drew, in SkyTool's record (52 bytes: ra, dec f64; g, v, bv, pmra, pmdec f32; flags
        // u16 + pad; tile i32; index i64), then per star x, y (f64, target pixels at the exposure's start) and kind.
        if (!sky || !sky->built) return fail("sensor sky stars: no exposure with sky content yet");
        const Sky &S = *sky;
        const std::string dir = sim.harnessRunner_ ? sim.harnessRunner_->runDir() + "/captures/" : std::string();
        if (dir.empty()) return fail("sensor sky stars: no run folder");
        std::string name = c.str("file", "sky_stars");
        for (char &ch : name)
            if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-')) ch = '_';
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream f(dir + name + ".stars", std::ios::binary);
        if (!f) return fail("sensor sky stars: cannot write " + dir + name + ".stars");
        const Basis B0 = basisAt(t0);
        size_t inside = 0;
        std::vector<char> buf(S.srcs.size() * 72);
        char *p = buf.data();
        for (const Sky::Src &s : S.srcs)
        {
            const double ra = std::fmod(std::atan2(s.dir.y, s.dir.x) / kRadP + 360.0, 360.0);
            const double dec = std::asin(std::clamp(s.dir.z, -1.0, 1.0)) / kRadP;
            double x = -1e9, y = -1e9;
            pixelOf(B0, s.dir, x, y);
            if (x >= 0.0 && y >= 0.0 && x <= (double)tw && y <= (double)th) ++inside;
            const float fl[5] = {s.g, s.v, s.bv, 0.0f, 0.0f};
            const uint16_t fz[2] = {s.flags, (uint16_t)s.kind};
            const int32_t tile = (int32_t)s.tile;
            std::memcpy(p, &ra, 8);
            std::memcpy(p + 8, &dec, 8);
            std::memcpy(p + 16, fl, 20);
            std::memcpy(p + 36, fz, 4);
            std::memcpy(p + 40, &tile, 4);
            std::memcpy(p + 44, &s.index, 8);
            std::memcpy(p + 52, &x, 8);
            std::memcpy(p + 60, &y, 8);
            const float r0 = s.rate[0];
            std::memcpy(p + 68, &r0, 4);
            p += 72;
        }
        f.write(buf.data(), (std::streamsize)buf.size());
        r["file"] = "captures/" + name + ".stars";
        r["record_bytes"] = 72;
        r["count"] = S.srcs.size();
        r["inside_target"] = inside;
        r["sky"] = skyJson();
        return Status::Done;
    }
    if (what == "objects")
    {
        nlohmann::json arr = nlohmann::json::array();
        static const char *kKinds[5] = {"globular", "galaxy", "open_cluster", "planetary", "nebula"};
        if (sky && sky->built)
            for (const Sky::Obj &o : sky->objs)
            {
                const photo::DsoObject &d = sky->dso.objects()[(size_t)o.index];
                double x = 0, y = 0;
                pixelOf(basisAt(t0), glm::dvec3(d.unit[0], d.unit[1], d.unit[2]), x, y);
                arr.push_back({{"id", d.id}, {"kind", kKinds[(int)d.kind]}, {"ra", d.raDeg}, {"dec", d.decDeg}, {"v", d.v},
                               {"bv", d.hasBv ? d.bv : 0.7}, {"radius_arcsec", d.radiusArcsec}, {"x", x}, {"y", y},
                               {"stars", o.stars}, {"skipped_stars", o.skipped}, {"smooth_fraction", o.smoothScale},
                               {"total_flux", o.totalFlux}, {"drawn_flux", o.drawnFlux}, {"skipped_flux", o.skippedFlux},
                               {"remainder_flux", o.remainderFlux}, {"as_point", o.asPoint}, {"below_horizon", o.below},
                               {"faint", o.faint}, {"members_flux", o.membersFlux}, {"members_stars", o.membersStars},
                               {"members_radius_arcsec", o.membersArcsec}, {"members_field_flux", o.membersFieldFlux},
                               {"star_scale", o.starScale},
                               {"smooth_e_per_s", {o.smoothE[0], o.smoothE[1], o.smoothE[2]}}});
            }
        r["objects"] = arr;
        return Status::Done;
    }
    if (what == "reload")
    {
        // Open the files again at the next exposure (after replacing them), optionally from another folder.
        if (exposing) return fail("sensor sky reload: an exposure is running");
        if (!sky) sky = std::make_shared<Sky>();
        sky->tried = false;
        sky->built = false;
        sky->dirOverride = c.str("dir", "");
        r["sky"] = skyJson();
        return Status::Done;
    }
    if (what != "state") return fail("sensor sky: [state] [deep=0|1] [fill=0|1] [dso=0|1] [frac=<f>] [cap=<n>] [once=0|1] [path=0|1] [pathtol=<px>] [pathsig=<f>] | stars [file=] | objects | reload [dir=]");
    if (c.has("deep")) wantDeepStars = c.flag("deep", true);
    if (c.has("fill")) wantFill = c.flag("fill", true);
    if (c.has("dso")) wantDso = c.flag("dso", true);
    if (c.has("frac")) limitFraction = std::clamp(c.num("frac", 0.1), 1e-4, 100.0);
    if (c.has("cap")) skyStarCap = (uint32_t)std::clamp(c.num("cap", 2e6), 1e3, 2e7);
    if (c.has("once")) skyDrawOnce = c.flag("once", true);
    if (c.has("path")) skyWholePath = c.flag("path", true);
    if (c.has("pathtol")) skyPathTolPx = std::clamp(c.num("pathtol", 0.05), 1e-4, 10.0);
    if (c.has("pathsig")) skyPathSigFrac = std::clamp(c.num("pathsig", 0.2), 0.0, 10.0);
    r["sky"] = skyJson();
    return Status::Done;
}
