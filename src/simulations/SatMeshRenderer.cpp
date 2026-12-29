#include "SatMeshRenderer.h"
#include "../Phone.h"
#include "../VulkanContext.h"
#include "../Log.h"

#include <cstring>
#include <stdexcept>
#include <string>

namespace
{
// Host-visible, coherent buffer filled from `data` (may be null for zero-filled) — the mesh data is
// small (a model is ~1e4 vertices), so staging to device-local memory isn't worth it yet.
void makeHostBuffer(VulkanContext &ctx, VkDeviceSize size, VkBufferUsageFlags usage, const void *data,
                    VkBuffer &buf, VmaAllocation &mem, void **keepMapped = nullptr)
{
    size = std::max<VkDeviceSize>(size, 16);
    ctx.createBuffer(size, usage, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buf,
                     mem);
    void *p = nullptr;
    vmaMapMem(ctx.device, mem, 0, size, 0, &p);
    if (data)
        memcpy(p, data, (size_t)size);
    else
        memset(p, 0, (size_t)size);
    if (keepMapped)
        *keepMapped = p;
    else
        vmaUnmapMem(ctx.device, mem);
}

// A device-local buffer filled once from `data` through a staging copy: the vertex and index data. In host memory
// a draw fetches its vertices across the bus — a 32k-triangle rocket stack (3.5 MB of vertices) cost ~0.5 ms a draw
// in a pass with a trivial vertex shader, no fragment shader and a 128^2 target (2026-12-08, measured with the Sun's
// shadow maps, which draw the scene's largest meshes a second time).
void makeDeviceBuffer(VulkanContext &ctx, VkDeviceSize size, VkBufferUsageFlags usage, const void *data, VkBuffer &buf,
                      VmaAllocation &mem)
{
    size = std::max<VkDeviceSize>(size, 16);
    if (phone::active() && data && size > (1u << 20)) // in pieces: a copy of all of it is program memory for good there
    {
        ctx.createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buf, mem);
        ctx.uploadBuffer(buf, 0, data, size);
        return;
    }
    VkBuffer stage = VK_NULL_HANDLE;
    VmaAllocation stageMem{};
    makeHostBuffer(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, data, stage, stageMem);
    ctx.createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buf, mem);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkBufferCopy region{0, 0, size};
    vkCmdCopyBuffer(cmd, stage, buf, 1, &region);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, stage, nullptr);
    vmaFreeMem(ctx.device, stageMem, nullptr);
}

// A buffer the CPU rewrites each frame and the GPU reads (frames in flight, VulkanContext::mirrorUpload): mapped
// with one frame in flight, else device-local with a shadow copied at the start of each frame's GPU work.
void makeMirrorBuffer(VulkanContext &ctx, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buf, VmaAllocation &mem,
                      void **mapped, bool whole, const char *name)
{
    size = std::max<VkDeviceSize>(size, 16);
    ctx.createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     ctx.framesInFlight > 1 ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                            : (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
                     buf, mem);
    *mapped = ctx.mirrorUpload(buf, mem, size, whole, name);
    memset(*mapped, 0, (size_t)size);
    ctx.mirrorDirty(*mapped, 0, size);
}

void makeImage(VulkanContext &ctx, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
               VkSampleCountFlagBits samples, VkImageAspectFlags aspect, VkImage &img, VmaAllocation &mem,
               VkImageView &view)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, img, mem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = img;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = fmt;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    vkCreateImageView(ctx.device, &vci, nullptr, &view);
}

template <typename T> void destroy(VkDevice d, T &h, void (*fn)(VkDevice, T, const VkAllocationCallbacks *))
{
    if (h != VK_NULL_HANDLE)
        fn(d, h, nullptr);
    h = VK_NULL_HANDLE;
}
} // namespace

void setMeshInstanceEarth(GpuMeshInstance &inst, const SatEarthLight &L, const glm::dmat3 &rot)
{
    inst.earthshine = glm::vec4(glm::vec3(rot * L.dir), (float)L.E);
    inst.earthX = glm::vec4(glm::vec3(rot * L.ex), (float)L.sh[0]);
    inst.earthZ = glm::vec4(glm::vec3(rot * L.ez), (float)L.sh[1]);
    inst.earthShA = glm::vec4((float)L.sh[2], (float)L.sh[3], (float)L.sh[4], (float)L.sh[5]);
    inst.earthShB = glm::vec4((float)L.sh[6], (float)L.sh[7], (float)L.sh[8], (float)L.sh[9]);
    inst.earthShC = glm::vec4((float)L.sh[10], 0.0f, 0.0f, 0.0f);
}

// ─── init / cleanup ───────────────────────────────────────────────────────────────────────────────
void SatMeshRenderer::init(VulkanContext &ctx, const EarthTextures &earth, const ProbeBindings &probes)
{
    device_ = ctx.device;
    earth_ = earth;
    probes_ = probes;
    colorFormat = ctx.swapFormat; // the viewer's output goes through the UI unchanged (UIImage)

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &props);
    const VkSampleCountFlags both =
        props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    samples = (both & VK_SAMPLE_COUNT_4_BIT) ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;

    vctx_ = &ctx;
    makeMirrorBuffer(ctx, sizeof(GpuMeshFrame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, frameBuf, frameMem, &frameMapped, true,
                     "meshFrameViewer");
    makeMirrorBuffer(ctx, sizeof(GpuMeshFrame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, checkFrameBuf, checkFrameMem,
                     &checkFrameMapped, true, "meshFrameCheck");
    makeMirrorBuffer(ctx, sizeof(GpuMeshFrame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, sceneFrameBuf, sceneFrameMem,
                     &sceneFrameMapped, true, "meshFrameScene");
    makeMirrorBuffer(ctx, sizeof(GpuMeshFrame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, glareFrameBuf, glareFrameMem,
                     &glareFrameMapped, true, "meshFrameGlare");
    // By dirty range: 4100 slots, a frame writes a few (recordViewer / recordCheck / recordScene mark theirs).
    makeMirrorBuffer(ctx, sizeof(GpuMeshInstance) * (kMaxInstances + kViewerExtra), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                     instanceBuf, instanceMem, &instanceMapped, false, "meshInstances");
    // Placeholders until setTypeModels() so the descriptor set is always complete.
    makeHostBuffer(ctx, sizeof(GpuSatMeshMaterial), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, nullptr, materialBuf,
                   materialMem);
    makeHostBuffer(ctx, sizeof(GpuSatMeshOccluder), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, nullptr, occluderBuf,
                   occluderMem);
    makeHostBuffer(ctx, sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, nullptr, componentBuf, componentMem);
    // By dirty range: writeShadowAccel marks the slot it writes.
    makeMirrorBuffer(ctx, (VkDeviceSize)kAccelSlots * kAccelStride * sizeof(glm::uvec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                     accelBuf, accelMem, &accelMapped, false, "meshShadowAccel");
    // The lobe explorer's colour-by-lobe table, by dirty range (setLobeTint), zeros until set.
    makeMirrorBuffer(ctx, (VkDeviceSize)kLobeTintCap * sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, lobeTintBuf,
                     lobeTintMem, &lobeTintMapped, false, "meshLobeTint");

    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(ctx.device, &sci, nullptr, &sampler);
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST; // texelFetch only (the G-buffer, the lighting's outputs)
    vkCreateSampler(ctx.device, &sci, nullptr, &nearestSampler);

    createDescriptors(ctx);
    createViewerPass(ctx);
    createCheckPass(ctx);
    createScenePass(ctx);
    createShadowPass(ctx);
    createViewerGlare(ctx); // its source pass must exist before createPipelines builds glareSrcMeshPipe
    createPipelines(ctx);
    createDeferred(ctx);
    Log::line(std::string("mesh renderer: viewer MSAA ") + (samples == VK_SAMPLE_COUNT_4_BIT ? "4x" : "off"));
}

void SatMeshRenderer::cleanup(VkDevice d)
{
    destroyViewerTarget();
    destroyGeometry();
    destroy(d, viewerMeshPipe, vkDestroyPipeline);
    destroy(d, checkMeshPipe, vkDestroyPipeline);
    destroy(d, checkFb, vkDestroyFramebuffer);
    destroy(d, checkColorView, vkDestroyImageView);
    destroy(d, checkDepthView, vkDestroyImageView);
    destroy(d, checkColor, vkDestroyImage);
    destroy(d, checkDepth, vkDestroyImage);
    destroy(d, checkColorMem, vmaFreeMem);
    destroy(d, checkDepthMem, vmaFreeMem);
    destroy(d, checkReadBuf, vkDestroyBuffer);
    destroy(d, checkReadMem, vmaFreeMem);
    destroy(d, checkPass, vkDestroyRenderPass);
    if (vctx_)
        for (void *m : {checkFrameMapped, glareFrameMapped, sceneFrameMapped, frameMapped, instanceMapped, accelMapped,
                         lobeTintMapped, deferredMapped})
            if (m)
                vctx_->mirrorForget(m); // (frames in flight: no more copies into these)
    destroy(d, checkFrameBuf, vkDestroyBuffer);
    destroy(d, checkFrameMem, vmaFreeMem);
    checkMapped = checkFrameMapped = nullptr;
    destroySceneTarget();
    destroy(d, glareSrcMeshPipe, vkDestroyPipeline);
    destroy(d, glareFindPipe, vkDestroyPipeline);
    destroy(d, glareDrawPipe, vkDestroyPipeline);
    destroy(d, glareFindPipeLayout, vkDestroyPipelineLayout);
    destroy(d, glareDrawPipeLayout, vkDestroyPipelineLayout);
    destroy(d, glareDescPool, vkDestroyDescriptorPool);
    destroy(d, glareFindLayout, vkDestroyDescriptorSetLayout);
    destroy(d, glareDrawLayout, vkDestroyDescriptorSetLayout);
    destroy(d, glareSrcPass, vkDestroyRenderPass);
    destroy(d, glareOverPass, vkDestroyRenderPass);
    destroy(d, glintBuf, vkDestroyBuffer);
    destroy(d, glintMem, vmaFreeMem);
    glintMapped = nullptr;
    destroy(d, glareFrameBuf, vkDestroyBuffer);
    destroy(d, glareFrameMem, vmaFreeMem);
    glareFrameMapped = nullptr;
    destroy(d, reflPipe, vkDestroyPipeline);
    destroy(d, reflPass, vkDestroyRenderPass);
    destroy(d, sceneGbufPipe, vkDestroyPipeline);
    destroy(d, lightPipe, vkDestroyPipeline);
    destroy(d, reflGbufPipe, vkDestroyPipeline);
    destroy(d, deferredPipeLayout, vkDestroyPipelineLayout);
    destroy(d, shadowPipe, vkDestroyPipeline);
    destroy(d, shadowPipeLayout, vkDestroyPipelineLayout);
    for (int i = 0; i < kMaxShadowHeroes; ++i)
    {
        destroy(d, shadowFb[i], vkDestroyFramebuffer);
        destroy(d, shadowLayerView[i], vkDestroyImageView);
    }
    destroy(d, shadowArrayView, vkDestroyImageView);
    destroy(d, shadowImg, vkDestroyImage);
    destroy(d, shadowMem, vmaFreeMem);
    destroy(d, shadowSampler, vkDestroySampler);
    destroy(d, shadowPass, vkDestroyRenderPass);
    destroy(d, deferredPool, vkDestroyDescriptorPool);
    destroy(d, deferredLayout, vkDestroyDescriptorSetLayout);
    destroy(d, deferredBuf, vkDestroyBuffer);
    destroy(d, deferredMem, vmaFreeMem);
    deferredMapped = nullptr;
    destroy(d, compositeColorPipe, vkDestroyPipeline);
    destroy(d, compositeDepthPipe, vkDestroyPipeline);
    destroy(d, compositePipeLayout, vkDestroyPipelineLayout);
    destroy(d, compositePool, vkDestroyDescriptorPool);
    destroy(d, compositeLayout, vkDestroyDescriptorSetLayout);
    destroy(d, nearestSampler, vkDestroySampler);
    destroy(d, scenePass, vkDestroyRenderPass);
    destroy(d, sceneFrameBuf, vkDestroyBuffer);
    destroy(d, sceneFrameMem, vmaFreeMem);
    sceneFrameMapped = nullptr;
    destroy(d, bloomPipe, vkDestroyPipeline);
    destroy(d, bloomPipeLayout, vkDestroyPipelineLayout);
    destroy(d, bloomDescPool, vkDestroyDescriptorPool);
    destroy(d, bloomDescLayout, vkDestroyDescriptorSetLayout);
    destroy(d, viewerBgPipe, vkDestroyPipeline);
    destroy(d, viewerMarkerPipe, vkDestroyPipeline);
    destroy(d, pipeLayout, vkDestroyPipelineLayout);
    destroy(d, viewerPass, vkDestroyRenderPass);
    destroy(d, descPool, vkDestroyDescriptorPool);
    destroy(d, descLayout, vkDestroyDescriptorSetLayout);
    destroy(d, sampler, vkDestroySampler);
    destroy(d, frameBuf, vkDestroyBuffer);
    destroy(d, frameMem, vmaFreeMem);
    destroy(d, instanceBuf, vkDestroyBuffer);
    destroy(d, instanceMem, vmaFreeMem);
    destroy(d, accelBuf, vkDestroyBuffer);
    destroy(d, accelMem, vmaFreeMem);
    accelMapped = nullptr;
    destroy(d, lobeTintBuf, vkDestroyBuffer);
    destroy(d, lobeTintMem, vmaFreeMem);
    lobeTintMapped = nullptr;
    destroy(d, materialBuf, vkDestroyBuffer);
    destroy(d, materialMem, vmaFreeMem);
    destroy(d, occluderBuf, vkDestroyBuffer);
    destroy(d, occluderMem, vmaFreeMem);
    destroy(d, componentBuf, vkDestroyBuffer);
    destroy(d, componentMem, vmaFreeMem);
    frameMapped = instanceMapped = nullptr;
}

void SatMeshRenderer::destroyGeometry()
{
    destroy(device_, vertexBuf, vkDestroyBuffer);
    destroy(device_, vertexMem, vmaFreeMem);
    destroy(device_, indexBuf, vkDestroyBuffer);
    destroy(device_, indexMem, vmaFreeMem);
}

// ─── Descriptors ──────────────────────────────────────────────────────────────────────────────────
void SatMeshRenderer::createDescriptors(VulkanContext &ctx)
{
    // (+ compute: mesh_deferred_light.comp lights the scene's G-buffer from the same set)
    const VkShaderStageFlags vf = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags f = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding b[12] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, vf, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vf, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr},
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr},
        {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr},
        {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, vf, nullptr}, // per-component pivots (Phase 4f)
        {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr},  // every env probe's SH irradiance
        {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, f, nullptr}, // viewer background (HDR)
        {10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr}, // shadow-ray accel (writeShadowAccel)
        {11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, f, nullptr}, // the lobe explorer's colour-by-lobe table
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 12;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &descLayout);

    // Four sets of the same layout — viewer, photometric check, scene, viewer glare source — each with
    // its own frame UBO (all can be recorded in one frame, and a shared host-written UBO would hold only
    // the last write).
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 28},
                                  {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 3;
    pi.pPoolSizes = ps;
    pi.maxSets = 4;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &descPool);

    VkDescriptorSetLayout layouts[4] = {descLayout, descLayout, descLayout, descLayout};
    VkDescriptorSet sets[4] = {};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = descPool;
    ai.descriptorSetCount = 4;
    ai.pSetLayouts = layouts;
    vkAllocateDescriptorSets(ctx.device, &ai, sets);
    descSet = sets[0];
    descSetCheck = sets[1];
    descSetScene = sets[2];
    descSetGlare = sets[3];
    const VkBuffer frameBufs[4] = {frameBuf, checkFrameBuf, sceneFrameBuf, glareFrameBuf};
    for (int si = 0; si < 4; ++si)
    {
    const VkDescriptorSet set = sets[si];
    VkDescriptorBufferInfo frameInfo{frameBufs[si], 0, sizeof(GpuMeshFrame)};
    VkDescriptorBufferInfo instInfo{instanceBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo img[3] = {
        {earth_.daySampler, earth_.day, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {earth_.nightSampler, earth_.night, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {earth_.cloudsSampler, earth_.clouds, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkDescriptorBufferInfo shInfo{probes_.shBuffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo accelInfo{accelBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo tintInfo{lobeTintBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[8] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            nullptr, &frameInfo, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &instInfo, nullptr};
    for (int i = 0; i < 3; ++i)
        w[2 + i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, (uint32_t)(4 + i), 0, 1,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img[i], nullptr, nullptr};
    w[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &shInfo, nullptr};
    w[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 10, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &accelInfo, nullptr};
    w[7] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 11, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &tintInfo, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 8, w, 0, nullptr);
    }
    writeGeometryDescriptors();
}

void SatMeshRenderer::setLobeTint(const glm::vec4 *data, uint32_t count)
{
    if (!lobeTintMapped || !vctx_)
        return;
    count = std::min(count, kLobeTintCap);
    if (count > 0)
        memcpy(lobeTintMapped, data, sizeof(glm::vec4) * count);
    vctx_->mirrorDirty(lobeTintMapped, 0, sizeof(glm::vec4) * std::max(count, 1u));
}

// Binding 9 of the viewer's set only: the pipelines of the other two never read it.
void SatMeshRenderer::setViewerBackground(VkImageView view, VkSampler smp)
{
    if (!descSet || !view)
        return;
    VkDescriptorImageInfo ii{smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, descSet, 9, 0, 1,
                           VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
}

void SatMeshRenderer::writeGeometryDescriptors()
{
    VkDescriptorBufferInfo matInfo{materialBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo occInfo{occluderBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo compInfo{componentBuf, 0, VK_WHOLE_SIZE};
    for (VkDescriptorSet set : {descSet, descSetCheck, descSetScene, descSetGlare})
    {
        VkWriteDescriptorSet w[3] = {};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                nullptr, &matInfo, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                nullptr, &occInfo, nullptr};
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                nullptr, &compInfo, nullptr};
        frameSafeUpdateDescriptorSets(device_, 3, w, 0, nullptr);
    }
}

// ─── Geometry ─────────────────────────────────────────────────────────────────────────────────────
void SatMeshRenderer::setTypeModels(VulkanContext &ctx, const std::vector<TypeModel> &types)
{
    vkDeviceWaitIdle(ctx.device);
    destroyGeometry();
    destroy(ctx.device, materialBuf, vkDestroyBuffer);
    destroy(ctx.device, materialMem, vmaFreeMem);
    destroy(ctx.device, occluderBuf, vkDestroyBuffer);
    destroy(ctx.device, occluderMem, vmaFreeMem);
    destroy(ctx.device, componentBuf, vkDestroyBuffer);
    destroy(ctx.device, componentMem, vmaFreeMem);

    std::vector<SatMeshVertex> verts;
    std::vector<glm::vec4> comps;
    std::vector<uint32_t> idx;
    std::vector<GpuSatMeshMaterial> mats;
    std::vector<GpuSatMeshOccluder> occs;
    typeMeshes.assign(types.size(), TypeMesh{});
    for (size_t ti = 0; ti < types.size(); ++ti)
    {
        const TypeModel &tm = types[ti];
        if (!tm.model)
            continue;
        SatRenderMesh mesh = buildSatRenderMesh(*tm.model);
        TypeMesh &out = typeMeshes[ti];
        out.valid = !mesh.indices.empty();
        out.firstIndex = (uint32_t)idx.size();
        out.indexCount = (uint32_t)mesh.indices.size();
        out.vertexOffset = (int32_t)verts.size();
        out.firstMaterial = (uint32_t)mats.size();
        out.boundsCenter = mesh.boundsCenter;
        out.boundsRadius = mesh.boundsRadius;
        out.triangles = (int)(mesh.indices.size() / 3);
        verts.insert(verts.end(), mesh.vertices.begin(), mesh.vertices.end());
        idx.insert(idx.end(), mesh.indices.begin(), mesh.indices.end());
        for (const SatMaterial &m : tm.model->materials)
        {
            mats.push_back(packSatMeshMaterial(m));
            out.hasSharp |= m.roughness < 0.02f; // sat_mesh.frag: sharp share = 1 - smoothstep(0.004, 0.02, α)
        }
        out.firstComponent = (uint32_t)comps.size();
        for (const SatComponent &c : tm.model->components)
        {
            // w = parent group (-1 = root), + 100 for a render-only part (sat_mesh_common.glsl
            // instCompRenderOnly): its light is not in the photometric model the bloom is normalised by.
            comps.push_back(glm::vec4(c.pivot, (float)tm.model->groups[c.group].parent + (c.renderOnly ? 100.0f : 0.0f)));
            // Stowed for launch (instStowScale): the axis x (1 - stowScale), the root; the unfolding window. A RADIAL
            // stow (a sail, 2026-11-04) packs the axis x (2 - stowScale) instead: a length > 1 selects the mode.
            comps.push_back(glm::vec4(c.stowScale < 1.0f ? c.stowAxis * (c.stowRadial ? 2.0f - c.stowScale
                                                                                       : 1.0f - c.stowScale)
                                                         : glm::vec3(0.0f),
                                      c.stowRoot));
            comps.push_back(glm::vec4(c.stowP0, c.stowP1, c.foldP0, c.foldP1));
            // Folded for launch (instFoldAngle): the hinge point and angle, the axis.
            comps.push_back(glm::vec4(c.foldPoint, c.foldAngle));
            // w: the build-date code (stations module by module; instCompAbsent).
            comps.push_back(glm::vec4(c.foldAxis, (float)satSinceCode(c.sinceDays)));
        }
        out.firstOccluder = (uint32_t)occs.size();
        if (tm.occlusion)
        {
            std::vector<GpuSatMeshOccluder> o = packSatMeshOccluders(*tm.occlusion);
            out.occluderCount = (uint32_t)o.size();
            occs.insert(occs.end(), o.begin(), o.end());
        }
        Log::line("mesh renderer: model '" + tm.model->id + "' " + std::to_string(out.triangles) +
                  " triangles, " + std::to_string(out.occluderCount) + " occluders");
    }
    makeDeviceBuffer(ctx, verts.size() * sizeof(SatMeshVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, verts.data(),
                     vertexBuf, vertexMem);
    for (ShadowKept &s : shadowKept_)
        s.valid = false; // (drawn with other models)
    makeDeviceBuffer(ctx, idx.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, idx.data(), indexBuf,
                     indexMem);
    makeHostBuffer(ctx, mats.size() * sizeof(GpuSatMeshMaterial),
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, // (setTypeMaterials)
                   mats.empty() ? nullptr : mats.data(), materialBuf, materialMem);
    makeHostBuffer(ctx, occs.size() * sizeof(GpuSatMeshOccluder), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                   occs.empty() ? nullptr : occs.data(), occluderBuf, occluderMem);
    makeHostBuffer(ctx, comps.size() * sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                   comps.empty() ? nullptr : comps.data(), componentBuf, componentMem);
    occsCpu = std::move(occs);
    compsCpu = std::move(comps);
    writeGeometryDescriptors();
}

void SatMeshRenderer::setTypeMaterials(VkCommandBuffer cmd, int typeIdx, const SatModel &model)
{
    const TypeMesh *tm = typeMesh(typeIdx);
    if (!tm || model.materials.empty())
        return;
    std::vector<GpuSatMeshMaterial> mats;
    for (const SatMaterial &m : model.materials)
        mats.push_back(packSatMeshMaterial(m));
    VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.buffer = materialBuf;
    b.offset = tm->firstMaterial * sizeof(GpuSatMeshMaterial);
    b.size = mats.size() * sizeof(GpuSatMeshMaterial);
    const VkPipelineStageFlags readers = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, readers, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &b, 0, nullptr);
    vkCmdUpdateBuffer(cmd, materialBuf, b.offset, b.size, mats.data());
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, readers, 0, 0, nullptr, 1, &b, 0, nullptr);
}

// ─── Viewer pass + pipelines ──────────────────────────────────────────────────────────────────────
void SatMeshRenderer::createViewerPass(VulkanContext &ctx)
{
    const bool ms = samples != VK_SAMPLE_COUNT_1_BIT;
    VkAttachmentDescription att[3] = {};
    // 0: colour (multisampled, resolved into 2; or the output itself without MSAA)
    att[0].format = colorFormat;
    att[0].samples = samples;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[0].storeOp = ms ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[0].finalLayout = ms ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // 1: depth
    att[1].format = ctx.depthFormat;
    att[1].samples = samples;
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    // 2: resolve target (MSAA only) — what the UI samples
    att[2].format = colorFormat;
    att[2].samples = VK_SAMPLE_COUNT_1_BIT;
    att[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[2].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[2].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[2].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkAttachmentReference resolveRef{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pResolveAttachments = ms ? &resolveRef : nullptr;
    sub.pDepthStencilAttachment = &depthRef;

    // In: last frame's UI read of the output (and anything else) before we overwrite it.
    // Out: the colour writes are visible to the UI pass's fragment shader this frame.
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep[0].srcAccessMask = 0;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = ms ? 3 : 2;
    rpci.pAttachments = att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2;
    rpci.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &viewerPass) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: viewer render pass");
}

void SatMeshRenderer::createPipelines(VulkanContext &ctx)
{
    // Set 0: the renderer's; set 1: one environment probe's cube (SatEnvProbes), bound per draw.
    const VkDescriptorSetLayout setLayouts[2] = {descLayout, probes_.setLayout};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 2;
    li.pSetLayouts = setLayouts;
    vkCreatePipelineLayout(ctx.device, &li, nullptr, &pipeLayout);

    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dys.dynamicStateCount = 2;
    dys.pDynamicStates = dyn;
    VkPipelineColorBlendAttachmentState cba[kGbufTargets] = {};
    for (auto &a : cba)
        a.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = cba;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    auto build = [&](const char *vs, const char *fs, bool mesh, VkRenderPass pass, VkSampleCountFlagBits ns,
                     VkPipeline &out, uint32_t colorCount = 1, VkCompareOp depthOp = VK_COMPARE_OP_LESS,
                     bool depthWrite = true, bool colorWrite = true, bool overlay = false) {
        cb.attachmentCount = colorCount;
        const VkColorComponentFlags rgba = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        for (auto &a : cba)
        {
            a.colorWriteMask = colorWrite ? rgba : 0;
            // overlay: alpha-blended over what is there (the viewer's markers)
            a.blendEnable = overlay ? VK_TRUE : VK_FALSE;
            a.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            a.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            a.colorBlendOp = VK_BLEND_OP_ADD;
            a.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            a.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            a.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineMultisampleStateCreateInfo msci{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msci.rasterizationSamples = ns;
        VkShaderModule v = ctx.loadShader(vs), f = ctx.loadShader(fs);
        VkPipelineShaderStageCreateInfo st[2] = {};
        st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, v,
                 "main", nullptr};
        st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, f,
                 "main", nullptr};

        VkVertexInputBindingDescription bind{0, sizeof(SatMeshVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attr[4] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, (uint32_t)offsetof(SatMeshVertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, (uint32_t)offsetof(SatMeshVertex, normal)},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, (uint32_t)offsetof(SatMeshVertex, uv)},
            {3, 0, VK_FORMAT_R32_UINT, (uint32_t)offsetof(SatMeshVertex, packed)},
        };
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (mesh)
        {
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bind;
            vi.vertexAttributeDescriptionCount = 4;
            vi.pVertexAttributeDescriptions = attr;
        }

        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        // Back faces culled: a two-sided plane is two coplanar quads (front + back material), which
        // would z-fight otherwise. Triangles wind CCW seen from outside; the projection's Y flip keeps
        // that CCW in framebuffer space (Scene3D's convention).
        rs.cullMode = mesh ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;

        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = (mesh || overlay) ? VK_TRUE : VK_FALSE;
        ds.depthWriteEnable = (mesh && depthWrite) ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = overlay ? VK_COMPARE_OP_LESS_OR_EQUAL : depthOp;

        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &msci;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dys;
        ci.layout = pipeLayout;
        ci.renderPass = pass;
        if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &out) != VK_SUCCESS)
            throw std::runtime_error(std::string("SatMeshRenderer: pipeline ") + fs);
        vkDestroyShaderModule(ctx.device, v, nullptr);
        vkDestroyShaderModule(ctx.device, f, nullptr);
    };
    build("shaders/sat_mesh_bg.vert.spv", "shaders/sat_mesh_bg.frag.spv", false, viewerPass, samples, viewerBgPipe);
    build("shaders/sat_mesh.vert.spv", "shaders/sat_mesh.frag.spv", true, viewerPass, samples, viewerMeshPipe);
    // Markers over the mesh: the lines take their own depth (the model hides what is behind it), the
    // dots depth 0 (sat_mesh_marker.frag).
    build("shaders/sat_mesh_bg.vert.spv", "shaders/sat_mesh_marker.frag.spv", false, viewerPass, samples,
          viewerMarkerPipe, 1, VK_COMPARE_OP_LESS_OR_EQUAL, false, true, true);
    build("shaders/sat_mesh.vert.spv", "shaders/sat_mesh.frag.spv", true, checkPass, VK_SAMPLE_COUNT_1_BIT,
          checkMeshPipe);
    build("shaders/sat_mesh.vert.spv", "shaders/sat_mesh.frag.spv", true, glareSrcPass, VK_SAMPLE_COUNT_1_BIT,
          glareSrcMeshPipe);
    // Scene: infinite reverse-Z (SatelliteSim::recordMeshScene builds depth = near / distance), so
    // GREATER and a clear to 0 — meshes from centimetres to a thousand km apart all keep precision.
    // One pass into the 4x G-buffer (sat_mesh.frag's MESH_GBUF_PASS: no lighting, so overdraw is cheap).
    build("shaders/sat_mesh.vert.spv",
          gbufWindowed_ ? "shaders/sat_mesh_gbuf_window.frag.spv" : "shaders/sat_mesh_gbuf.frag.spv", true, scenePass, kGbufSamples, sceneGbufPipe,
          kGbufTargets, VK_COMPARE_OP_GREATER, true, true);
}

// ─── Viewer target ────────────────────────────────────────────────────────────────────────────────
void SatMeshRenderer::destroyViewerTarget()
{
    destroyViewerGlareTargets();
    destroy(device_, viewerFb, vkDestroyFramebuffer);
    destroy(device_, viewerColorMsView, vkDestroyImageView);
    destroy(device_, viewerDepthMsView, vkDestroyImageView);
    destroy(device_, viewerResolveView, vkDestroyImageView);
    destroy(device_, viewerColorMs, vkDestroyImage);
    destroy(device_, viewerDepthMs, vkDestroyImage);
    destroy(device_, viewerResolve, vkDestroyImage);
    destroy(device_, viewerColorMsMem, vmaFreeMem);
    destroy(device_, viewerDepthMsMem, vmaFreeMem);
    destroy(device_, viewerResolveMem, vmaFreeMem);
    viewerW = viewerH = 0;
    viewerHasContent = false;
}

bool SatMeshRenderer::ensureViewerTarget(VulkanContext &ctx, uint32_t w, uint32_t h)
{
    w = std::max(w, 16u);
    h = std::max(h, 16u);
    if (w == viewerW && h == viewerH)
        return false;
    vkDeviceWaitIdle(ctx.device); // the UI may still reference the old image in a pending frame
    destroyViewerTarget();
    const bool ms = samples != VK_SAMPLE_COUNT_1_BIT;
    makeImage(ctx, w, h, colorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, viewerResolve, viewerResolveMem, viewerResolveView);
    if (ms)
        makeImage(ctx, w, h, colorFormat,
                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, samples,
                  VK_IMAGE_ASPECT_COLOR_BIT, viewerColorMs, viewerColorMsMem, viewerColorMsView);
    makeImage(ctx, w, h, ctx.depthFormat,
              VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, samples,
              VK_IMAGE_ASPECT_DEPTH_BIT, viewerDepthMs, viewerDepthMsMem, viewerDepthMsView);

    VkImageView views[3] = {ms ? viewerColorMsView : viewerResolveView, viewerDepthMsView, viewerResolveView};
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = viewerPass;
    fci.attachmentCount = ms ? 3 : 2;
    fci.pAttachments = views;
    fci.width = w;
    fci.height = h;
    fci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &viewerFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: viewer framebuffer");
    viewerW = w;
    viewerH = h;
    createViewerGlareTargets(ctx);

    // The UI may sample it before the first recordViewer(): give it a defined, readable layout.
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, viewerResolve, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
    return true;
}

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp: made? starts it when nobody has
#endif

void SatMeshRenderer::recordViewer(VkCommandBuffer cmd, const GpuMeshFrame &frame, const GpuMeshInstance &inst,
                                   int typeIdx, VkDescriptorSet probeSet, const GpuMeshInstance *extra,
                                   const int *extraTypes, int nExtra)
{
    if (!viewerFb)
        return;
#ifdef __EMSCRIPTEN__
    // The first model of a visit: a browser compiles these at their first draw (2.4 s on a phone, in which nothing is drawn),
    // so they are started here and the viewer says "Loading the model" (!viewerRendered) until all of them are back.
    if (!viewerHasContent)
    {
        int left = 0;
        for (VkPipeline p : {viewerBgPipe, viewerMeshPipe, viewerMarkerPipe, glareSrcMeshPipe, glareFindPipe, glareDrawPipe})
            left += p && !vkwReady(p);
        if (left)
            return;
    }
#endif
    memcpy(frameMapped, &frame, sizeof(frame));
    memcpy(instanceMapped, &inst, sizeof(inst)); // viewer = instance slot 0
    vctx_->mirrorDirty(instanceMapped, 0, sizeof(GpuMeshInstance));
    nExtra = extra && extraTypes ? std::clamp(nExtra, 0, kViewerExtra) : 0;
    if (nExtra > 0)
    {
        memcpy(static_cast<GpuMeshInstance *>(instanceMapped) + kMaxInstances, extra, sizeof(GpuMeshInstance) * nExtra);
        vctx_->mirrorDirty(instanceMapped, sizeof(GpuMeshInstance) * kMaxInstances, sizeof(GpuMeshInstance) * nExtra);
    }
    writeShadowAccel(0, static_cast<GpuMeshInstance *>(instanceMapped)[0], typeIdx);

    VkClearValue clears[3] = {};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = viewerPass;
    rbi.framebuffer = viewerFb;
    rbi.renderArea = {{0, 0}, {viewerW, viewerH}};
    rbi.clearValueCount = 3;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0.0f, 0.0f, (float)viewerW, (float)viewerH, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {viewerW, viewerH}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    const VkDescriptorSet sets[2] = {descSet, probeSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 2, sets, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, viewerBgPipe);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    const TypeMesh *tm = typeMesh(typeIdx);
    if (tm && vertexBuf)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, viewerMeshPipe);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuf, &off);
        vkCmdBindIndexBuffer(cmd, indexBuf, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, tm->indexCount, 1, tm->firstIndex, tm->vertexOffset, 0);
        for (int i = 0; i < nExtra; ++i)
            if (const TypeMesh *te = typeMesh(extraTypes[i]))
                vkCmdDrawIndexed(cmd, te->indexCount, 1, te->firstIndex, te->vertexOffset, kMaxInstances + (uint32_t)i);
    }
    if (viewerMarkerPipe && (frame.marker0.w > 0.5f || frame.marker1.w > 0.5f || frame.flame1.w > 0.0f))
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, viewerMarkerPipe);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    vkCmdEndRenderPass(cmd);
    viewerHasContent = true;
}

// ─── Viewer glare (2026-09-26) ────────────────────────────────────────────────────────────────────
// See the header. Two passes of their own: the half-res RGBA32F glare source (left in GENERAL for the
// find's imageLoad), and an overlay that LOADs the resolved viewer image, adds the sprites and hands it
// back to the UI in SHADER_READ_ONLY — the layout recordViewer() leaves it in.
void SatMeshRenderer::createViewerGlare(VulkanContext &ctx)
{
    {
        VkAttachmentDescription att[2] = {};
        att[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
        att[0].samples = VK_SAMPLE_COUNT_1_BIT;
        att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        att[1].format = ctx.depthFormat;
        att[1].samples = VK_SAMPLE_COUNT_1_BIT;
        att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
        sub.pDepthStencilAttachment = &depthRef;
        VkSubpassDependency dep[2] = {};
        dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; // last frame's find read it
        dep[0].dstSubpass = 0;
        dep[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dep[1].srcSubpass = 0;
        dep[1].dstSubpass = VK_SUBPASS_EXTERNAL; // this frame's find reads it
        dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 2;
        rpci.pAttachments = att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 2;
        rpci.pDependencies = dep;
        if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &glareSrcPass) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: viewer glare source pass");
    }
    {
        VkAttachmentDescription att{};
        att.format = colorFormat;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &colorRef;
        VkSubpassDependency dep[2] = {};
        dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; // the viewer pass's writes (its resolve), and the glint list
        dep[0].dstSubpass = 0;
        dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[1].srcSubpass = 0;
        dep[1].dstSubpass = VK_SUBPASS_EXTERNAL; // the UI samples it this frame
        dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 2;
        rpci.pDependencies = dep;
        if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &glareOverPass) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: viewer glare overlay pass");
    }

    // The glint list: include/glint_list.glsl's layout (SatelliteSim's GpuGlintList, 512 entries).
    const VkDeviceSize glintBytes = 32 + 512 * 16 * 2;
    // Host-visible (16 KB): viewerGlintCount() reads the last frame's count for the harness.
    makeHostBuffer(ctx, glintBytes,
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                       VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   nullptr, glintBuf, glintMem, &glintMapped);

    VkDescriptorSetLayoutBinding fb[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = fb;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &glareFindLayout);
    VkDescriptorSetLayoutBinding db{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    li.bindingCount = 1;
    li.pBindings = &db;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &glareDrawLayout);

    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    pi.maxSets = 2;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &glareDescPool);
    const VkDescriptorSetLayout sl[2] = {glareFindLayout, glareDrawLayout};
    VkDescriptorSet sets[2] = {};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = glareDescPool;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = sl;
    vkAllocateDescriptorSets(ctx.device, &ai, sets);
    glareFindSet = sets[0];
    glareDrawSet = sets[1];
    VkDescriptorBufferInfo gi{glintBuf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, glareFindSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &gi, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, glareDrawSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            nullptr, &gi, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 2, w, 0, nullptr); // binding 0 of the find set: createViewerGlareTargets

    // Find: compute, 32-byte push constants (viewer_glare_find.comp).
    VkPushConstantRange fpr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &glareFindLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &fpr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &glareFindPipeLayout);
    {
        VkShaderModule mod = ctx.loadShader("shaders/viewer_glare_find.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod,
                    "main", nullptr};
        ci.layout = glareFindPipeLayout;
        if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &glareFindPipe) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: viewer glare find pipeline");
        vkDestroyShaderModule(ctx.device, mod, nullptr);
    }

    // Draw: the main view's mesh-glare sprite (glare_mesh.vert/.frag), GlarePC (128 B since the glare clusters,
    // 2026-10-20; the viewer has no cluster grid: its gridW is 0), additive.
    VkPushConstantRange dpr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    pli.pSetLayouts = &glareDrawLayout;
    pli.pPushConstantRanges = &dpr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &glareDrawPipeLayout);
    {
        VkShaderModule v = ctx.loadShader("shaders/glare_mesh.vert.spv"), f = ctx.loadShader("shaders/glare_mesh.frag.spv");
        VkPipelineShaderStageCreateInfo st[2] = {};
        st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, v, "main",
                 nullptr};
        st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, f,
                 "main", nullptr};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dys.dynamicStateCount = 2;
        dys.pDynamicStates = dyn;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msci{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cba{};
        cba.blendEnable = VK_TRUE; // ONE/ONE, as the main view's glare
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                             VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &msci;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dys;
        ci.layout = glareDrawPipeLayout;
        ci.renderPass = glareOverPass;
        if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &glareDrawPipe) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: viewer glare draw pipeline");
        vkDestroyShaderModule(ctx.device, v, nullptr);
        vkDestroyShaderModule(ctx.device, f, nullptr);
    }
}

void SatMeshRenderer::destroyViewerGlareTargets()
{
    destroy(device_, glareSrcFb, vkDestroyFramebuffer);
    destroy(device_, glareOverFb, vkDestroyFramebuffer);
    destroy(device_, glareSrcView, vkDestroyImageView);
    destroy(device_, glareSrcDepthView, vkDestroyImageView);
    destroy(device_, glareSrc, vkDestroyImage);
    destroy(device_, glareSrcDepth, vkDestroyImage);
    destroy(device_, glareSrcMem, vmaFreeMem);
    destroy(device_, glareSrcDepthMem, vmaFreeMem);
    glareSrcW = glareSrcH = 0;
}

// Half the viewer target (rounded up), and the overlay framebuffer on the viewer's resolved image.
void SatMeshRenderer::createViewerGlareTargets(VulkanContext &ctx)
{
    glareSrcW = std::max(1u, (viewerW + 1) / 2);
    glareSrcH = std::max(1u, (viewerH + 1) / 2);
    makeImage(ctx, glareSrcW, glareSrcH, VK_FORMAT_R32G32B32A32_SFLOAT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT, VK_SAMPLE_COUNT_1_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT, glareSrc, glareSrcMem, glareSrcView);
    makeImage(ctx, glareSrcW, glareSrcH, ctx.depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, glareSrcDepth, glareSrcDepthMem, glareSrcDepthView);
    VkImageView views[2] = {glareSrcView, glareSrcDepthView};
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = glareSrcPass;
    fci.attachmentCount = 2;
    fci.pAttachments = views;
    fci.width = glareSrcW;
    fci.height = glareSrcH;
    fci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &glareSrcFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: viewer glare source framebuffer");
    fci.renderPass = glareOverPass;
    fci.attachmentCount = 1;
    fci.pAttachments = &viewerResolveView;
    fci.width = viewerW;
    fci.height = viewerH;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &glareOverFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: viewer glare overlay framebuffer");

    VkDescriptorImageInfo ii{VK_NULL_HANDLE, glareSrcView, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, glareFindSet, 0, 0, 1,
                           VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
}

void SatMeshRenderer::recordViewerGlare(VkCommandBuffer cmd, const GpuMeshFrame &frame, int typeIdx,
                                        VkDescriptorSet probeSet, const ViewerGlare &g, const void *glarePc,
                                        uint32_t glarePcSize)
{
    const TypeMesh *tm = typeMesh(typeIdx);
    if (!glareSrcFb || !glareOverFb || !viewerHasContent || !tm || !vertexBuf || g.flarePerI <= 0.0f)
        return;

    // 1. The glare source: the viewer's instance (slot 0, written by recordViewer), sun only.
    GpuMeshFrame gf = frame;
    gf.params.w = 3.0f;
    memcpy(glareFrameMapped, &gf, sizeof(gf));
    VkClearValue clears[2] = {};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = glareSrcPass;
    rbi.framebuffer = glareSrcFb;
    rbi.renderArea = {{0, 0}, {glareSrcW, glareSrcH}};
    rbi.clearValueCount = 2;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0.0f, 0.0f, (float)glareSrcW, (float)glareSrcH, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {glareSrcW, glareSrcH}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    const VkDescriptorSet sets[2] = {descSetGlare, probeSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, glareSrcMeshPipe);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuf, &off);
    vkCmdBindIndexBuffer(cmd, indexBuf, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, tm->indexCount, 1, tm->firstIndex, tm->vertexOffset, 0); // instance slot 0
    vkCmdEndRenderPass(cmd);

    // 2. Find the glints (the list header reset first: count 0; draw 0 vertices, 1 instance).
    const uint32_t hdr[8] = {0u, 0u, 1u, 0u, 0u, 0u, 0u, 0u};
    vkCmdUpdateBuffer(cmd, glintBuf, 0, sizeof(hdr), hdr);
    VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = glintBuf;
    bb.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 1,
                         &bb, 0, nullptr);
    const float fpc[8] = {g.flarePerI, g.minFlare, g.tanHalfX, g.tanHalfY, g.tint.r, g.tint.g, g.tint.b, g.rangeM};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, glareFindPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, glareFindPipeLayout, 0, 1, &glareFindSet, 0, nullptr);
    vkCmdPushConstants(cmd, glareFindPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), fpc);
    vkCmdDispatch(cmd, 1, 1, 1); // single-workgroup float32 bright-region reduction (viewer_glare_find.comp)
    bb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, nullptr, 1,
                         &bb, 0, nullptr);

    // 3. The sprites, over the resolved viewer image.
    rbi.renderPass = glareOverPass;
    rbi.framebuffer = glareOverFb;
    rbi.renderArea = {{0, 0}, {viewerW, viewerH}};
    rbi.clearValueCount = 0;
    rbi.pClearValues = nullptr;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vp = {0.0f, 0.0f, (float)viewerW, (float)viewerH, 0.0f, 1.0f};
    sc = {{0, 0}, {viewerW, viewerH}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, glareDrawPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, glareDrawPipeLayout, 0, 1, &glareDrawSet, 0, nullptr);
    vkCmdPushConstants(cmd, glareDrawPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       std::min(glarePcSize, 128u), glarePc);
    vkCmdDrawIndirect(cmd, glintBuf, 4, 1, 0); // the list's own VkDrawIndirectCommand (offset 4)
    vkCmdEndRenderPass(cmd);
}

// ─── Photometric check ────────────────────────────────────────────────────────────────────────────
// A sun-only, single-sampled R32F render (sat_mesh.frag's check mode writes L·d² per pixel) copied to
// host memory, so the CPU can integrate the rendered radiant intensity and compare it with the lobe
// model (SatelliteSim::recordModelViewer / buildInfoWindow / buildViewPopoutWindow).
void SatMeshRenderer::createCheckPass(VulkanContext &ctx)
{
    VkAttachmentDescription att[2] = {};
    att[0].format = VK_FORMAT_R32_SFLOAT;
    att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    att[1].format = ctx.depthFormat;
    att[1].samples = VK_SAMPLE_COUNT_1_BIT;
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 2;
    rpci.pAttachments = att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2;
    rpci.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &checkPass) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: check render pass");

    makeImage(ctx, kCheckSize, kCheckSize, VK_FORMAT_R32_SFLOAT,
              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SAMPLE_COUNT_1_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT, checkColor, checkColorMem, checkColorView);
    makeImage(ctx, kCheckSize, kCheckSize, ctx.depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, checkDepth, checkDepthMem, checkDepthView);
    VkImageView views[2] = {checkColorView, checkDepthView};
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = checkPass;
    fci.attachmentCount = 2;
    fci.pAttachments = views;
    fci.width = kCheckSize;
    fci.height = kCheckSize;
    fci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &checkFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: check framebuffer");
    makeHostBuffer(ctx, (VkDeviceSize)kCheckSize * kCheckSize * sizeof(float), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   nullptr, checkReadBuf, checkReadMem, &checkMapped);
}

void SatMeshRenderer::recordCheck(VkCommandBuffer cmd, const GpuMeshFrame &frame, const GpuMeshInstance &inst,
                                  int typeIdx, VkDescriptorSet probeSet)
{
    const TypeMesh *tm = typeMesh(typeIdx);
    if (!checkFb || !tm || !vertexBuf)
        return;
    memcpy(checkFrameMapped, &frame, sizeof(frame));
    memcpy(static_cast<char *>(instanceMapped) + sizeof(GpuMeshInstance), &inst, sizeof(inst)); // slot 1
    vctx_->mirrorDirty(instanceMapped, sizeof(GpuMeshInstance), sizeof(GpuMeshInstance));
    writeShadowAccel(1, static_cast<GpuMeshInstance *>(instanceMapped)[1], typeIdx);

    VkClearValue clears[2] = {};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = checkPass;
    rbi.framebuffer = checkFb;
    rbi.renderArea = {{0, 0}, {kCheckSize, kCheckSize}};
    rbi.clearValueCount = 2;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0.0f, 0.0f, (float)kCheckSize, (float)kCheckSize, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {kCheckSize, kCheckSize}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    const VkDescriptorSet sets[2] = {descSetCheck, probeSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, checkMeshPipe);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuf, &off);
    vkCmdBindIndexBuffer(cmd, indexBuf, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, tm->indexCount, 1, tm->firstIndex, tm->vertexOffset, 1); // instance slot 1
    vkCmdEndRenderPass(cmd);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {kCheckSize, kCheckSize, 1};
    vkCmdCopyImageToBuffer(cmd, checkColor, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, checkReadBuf, 1, &region);
    VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = checkReadBuf;
    bb.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &bb, 0,
                         nullptr);
}

// ─── Scene: the deferred mesh pipeline (2026-12-08) ───────────────────────────────────────────────
// docs/subsystems/satellites.md "Deferred mesh pipeline". Three steps, all at the swapchain's resolution whatever the
// sky's render scale: recordScene (the 4x MSAA G-buffer), recordLighting (mesh_deferred_light.comp: lit, tonemapped
// per sample, resolved), recordComposite (blended over the finished background inside the main pass).
namespace
{
// The G-buffer's formats (include/mesh_gbuf.glsl). The depth is the scene's own infinite reverse-Z.
const VkFormat kGbufFormats[SatMeshRenderer::kGbufTargets] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                                              VK_FORMAT_R8G8B8A8_UNORM};

VkRect2D rectUnion(const VkRect2D &a, const VkRect2D &b)
{
    if (a.extent.width == 0 || a.extent.height == 0)
        return b;
    if (b.extent.width == 0 || b.extent.height == 0)
        return a;
    const int32_t x0 = std::min(a.offset.x, b.offset.x), y0 = std::min(a.offset.y, b.offset.y);
    const int32_t x1 = std::max(a.offset.x + (int32_t)a.extent.width, b.offset.x + (int32_t)b.extent.width);
    const int32_t y1 = std::max(a.offset.y + (int32_t)a.extent.height, b.offset.y + (int32_t)b.extent.height);
    return {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
}
} // namespace

void SatMeshRenderer::createScenePass(VulkanContext &ctx)
{
    // 0-3 the G-buffer, 4 depth: all 4x (kGbufSamples), kept for mesh_deferred_light.comp to read per sample.
    // The pass clears only its render area (the rectangle the lighting will read), so the layouts are held, not
    // UNDEFINED: ensureSceneTarget() puts the images in them.
    // The depth must be a float format: near / z of a mesh 1000 km away is 2e-8, under a 24-bit step.
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, VK_FORMAT_D32_SFLOAT, &fp);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        gbufDepthFormat = (fp.optimalTilingFeatures & need) == need ? VK_FORMAT_D32_SFLOAT : ctx.depthFormat;
    }
    const int nG = kGbufTargets;
    VkAttachmentDescription att[kGbufTargets + 1] = {};
    for (int i = 0; i < nG; ++i)
    {
        att[i].format = kGbufFormats[i];
        att[i].samples = kGbufSamples;
        att[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[i].initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        att[i].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    att[nG].format = gbufDepthFormat;
    att[nG].samples = kGbufSamples;
    att[nG].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[nG].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[nG].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[nG].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[nG].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    att[nG].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference colorRefs[kGbufTargets];
    for (int i = 0; i < nG; ++i)
        colorRefs[i] = {(uint32_t)i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{(uint32_t)nG, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = (uint32_t)nG;
    sub.pColorAttachments = colorRefs;
    sub.pDepthStencilAttachment = &depthRef;
    // In: last frame's lighting pass read them. Out: this frame's reads them.
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = (uint32_t)nG + 1;
    rpci.pAttachments = att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2;
    rpci.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &scenePass) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: G-buffer render pass");

    // The sharp-reflection pass: SKY_REFL's radiance, cleared, then read by mesh_deferred_light.comp.
    VkAttachmentDescription ra{};
    ra.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ra.samples = VK_SAMPLE_COUNT_1_BIT;
    // (A phone draws it in several passes and keeps what is there: only pixels the reflection G-buffer names are read.)
    ra.loadOp = phone::active() ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    ra.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ra.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    ra.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    ra.initialLayout = phone::active() ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    ra.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference rref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription rsub{};
    rsub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    rsub.colorAttachmentCount = 1;
    rsub.pColorAttachments = &rref;
    VkSubpassDependency rdep[2] = {};
    rdep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    rdep[0].dstSubpass = 0;
    rdep[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    rdep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    rdep[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT; // the reflection G-buffer; last frame's read
    rdep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    rdep[1].srcSubpass = 0;
    rdep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    rdep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    rdep[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    rdep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    rdep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1;
    rci.pAttachments = &ra;
    rci.subpassCount = 1;
    rci.pSubpasses = &rsub;
    rci.dependencyCount = 2;
    rci.pDependencies = rdep;
    if (vkCreateRenderPass(ctx.device, &rci, nullptr, &reflPass) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: reflection render pass");
}

// Set 1 of the lighting pass (mesh_deferred_light.comp), its two pipelines and its UBO.
void SatMeshRenderer::createDeferred(VulkanContext &ctx)
{
    makeMirrorBuffer(ctx, sizeof(DeferredParams), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, deferredBuf, deferredMem,
                     &deferredMapped, true, "meshDeferred");
    const VkShaderStageFlags c = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding b[18] = {
        {19, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // the sky's aerial-perspective volume
        {18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, c, nullptr}, // the cloud march's opacity profile
        {16, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // the Sun's shadow maps (a depth array)
        {12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // the clouds' composite targets
        {13, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr},
        {14, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // the sky's noise texture (the lens flare)
        {15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // the scene depth (what hides the Sun)
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // g0
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // g1
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // g2
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, c, nullptr}, // depth
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kProbeCubes, c, nullptr},
        {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, c, nullptr},
        {7, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, c, nullptr}, // display
        {8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, c, nullptr}, // HDR
        {9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, c, nullptr}, // distance
        {10, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, c, nullptr}, // the reflection G-buffer
        {11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, c, nullptr}, // SKY_REFL's radiance
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 18;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &deferredLayout);
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kGbufTargets + 1 + kProbeCubes + 6},
                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 4;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &deferredPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = deferredPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &deferredLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &deferredSet);
    VkDescriptorBufferInfo ubo{deferredBuf, 0, sizeof(DeferredParams)};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, 6, 0, 1,
                           VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);

    const VkDescriptorSetLayout sets[2] = {descLayout, deferredLayout};
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(int32_t) * 4};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &deferredPipeLayout);
    const char *files[2] = {gbufWindowed_ ? "shaders/mesh_deferred_light_window.comp.spv" : "shaders/mesh_deferred_light.comp.spv",
                            gbufWindowed_ ? "shaders/mesh_refl_gbuf_window.comp.spv" : "shaders/mesh_refl_gbuf.comp.spv"};
    VkPipeline *pipes[2] = {&lightPipe, &reflGbufPipe};
    for (int i = 0; i < 2; ++i)
    {
        VkShaderModule cs = ctx.loadShader(files[i]);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs,
                    "main", nullptr};
        ci.layout = deferredPipeLayout;
        if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, pipes[i]) != VK_SUCCESS)
            throw std::runtime_error(std::string("SatMeshRenderer: pipeline ") + files[i]);
        vkDestroyShaderModule(ctx.device, cs, nullptr);
    }
}

void SatMeshRenderer::setProbeCubes(const VkImageView *views, int n, VkSampler smp)
{
    for (int i = 0; i < kProbeCubes; ++i)
        probeCubeViews[i] = (i < n && views[i]) ? views[i] : (n > 0 ? views[0] : VK_NULL_HANDLE);
    probeCubeSampler = smp;
    writeDeferredDescriptors();
}

void SatMeshRenderer::setCloudTargets(VkImageView a, VkImageView b, VkSampler smp)
{
    cloudTargetViews[0] = a;
    cloudTargetViews[1] = b;
    cloudTargetSampler = smp;
    writeDeferredDescriptors();
}

void SatMeshRenderer::setSkyAp(VkImageView view, VkSampler smp, VkImageLayout layout)
{
    if (view == skyApViewH && smp == skyApSmp && layout == skyApLayout)
        return;
    skyApViewH = view;
    skyApSmp = smp;
    skyApLayout = layout;
    writeDeferredDescriptors();
}

void SatMeshRenderer::setDeferredAp(const glm::vec4 &skyAp, const glm::vec4 &frox)
{
    if (!deferredMapped)
        return;
    DeferredParams *dp = (DeferredParams *)deferredMapped;
    dp->skyAp = skyApViewH ? skyAp : glm::vec4(0.0f);
    dp->frox = frox;
}

void SatMeshRenderer::setCloudProfile(VkBuffer buf)
{
    cloudProfileBuf = buf;
    writeDeferredDescriptors();
}

void SatMeshRenderer::setLensTextures(VkImageView noise, VkSampler noiseSmp, VkImageView sceneDepth,
                                      VkSampler sceneDepthSmp)
{
    lensViews[0] = noise;
    lensSamplers[0] = noiseSmp;
    lensViews[1] = sceneDepth;
    lensSamplers[1] = sceneDepthSmp;
    writeDeferredDescriptors();
}

void SatMeshRenderer::writeDeferredDescriptors()
{
    if (!deferredSet)
        return;
    std::vector<VkWriteDescriptorSet> w;
    VkDescriptorImageInfo cl[2], ln[2];
    VkDescriptorBufferInfo prof{cloudProfileBuf ? cloudProfileBuf : instanceBuf, 0, VK_WHOLE_SIZE};
    if (prof.buffer)
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, 18, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &prof, nullptr});
    VkDescriptorImageInfo ap{skyApSmp, skyApViewH, skyApLayout};
    if (skyApViewH && skyApSmp)
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, 19, 0, 1,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ap, nullptr, nullptr});
    VkDescriptorImageInfo sh;
    if (shadowArrayView && shadowSampler)
    {
        sh = {shadowSampler, shadowArrayView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, 16, 0, 1,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sh, nullptr, nullptr});
    }
    for (int i = 0; i < 2; ++i)
        if (lensViews[i] && lensSamplers[i])
        {
            ln[i] = {lensSamplers[i], lensViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, (uint32_t)(14 + i), 0, 1,
                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ln[i], nullptr, nullptr});
        }
    if (cloudTargetViews[0] && cloudTargetViews[1] && cloudTargetSampler)
        for (int i = 0; i < 2; ++i)
        {
            cl[i] = {cloudTargetSampler, cloudTargetViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, (uint32_t)(12 + i), 0, 1,
                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &cl[i], nullptr, nullptr});
        }
    VkDescriptorImageInfo g[kGbufTargets + 1], cubes[kProbeCubes], out[5];
    if (gbufView[0])
    {
        for (int i = 0; i <= kGbufTargets; ++i)
        {
            const uint32_t bind = (i < kGbufTargets) ? (uint32_t)i : 4u;
            g[i] = {nearestSampler, i < kGbufTargets ? gbufView[i] : gbufDepthView,
                    i < kGbufTargets ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, bind, 0, 1,
                         VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &g[i], nullptr, nullptr});
        }
        const VkImageView ov[5] = {sceneDisplayView, sceneColorViewH, sceneDistViewH, sceneReflGViewH, reflRadView};
        for (int i = 0; i < 5; ++i)
        {
            out[i] = {VK_NULL_HANDLE, ov[i], VK_IMAGE_LAYOUT_GENERAL};
            w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, (uint32_t)(7 + i), 0, 1,
                         VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out[i], nullptr, nullptr});
        }
    }
    if (probeCubeViews[0] && probeCubeSampler)
    {
        for (int i = 0; i < kProbeCubes; ++i)
            cubes[i] = {probeCubeSampler, probeCubeViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, 5, 0, (uint32_t)kProbeCubes,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, cubes, nullptr, nullptr});
    }
    if (!w.empty())
        frameSafeUpdateDescriptorSets(device_, (uint32_t)w.size(), w.data(), 0, nullptr);
    if (compositeSet && sceneDisplayView)
    {
        VkDescriptorImageInfo ci[2] = {{nearestSampler, sceneDisplayView, VK_IMAGE_LAYOUT_GENERAL},
                                       {nearestSampler, sceneDistViewH, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet cw[2] = {};
        for (int i = 0; i < 2; ++i)
            cw[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, compositeSet, (uint32_t)i, 0, 1,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ci[i], nullptr, nullptr};
        frameSafeUpdateDescriptorSets(device_, 2, cw, 0, nullptr);
    }
}

void SatMeshRenderer::destroyGbuf()
{
    destroy(device_, sceneFb, vkDestroyFramebuffer);
    for (int i = 0; i < kGbufTargets; ++i)
    {
        destroy(device_, gbufView[i], vkDestroyImageView);
        destroy(device_, gbuf[i], vkDestroyImage);
        destroy(device_, gbufMem[i], vmaFreeMem);
    }
    destroy(device_, gbufDepthView, vkDestroyImageView);
    destroy(device_, gbufDepth, vkDestroyImage);
    destroy(device_, gbufDepthMem, vmaFreeMem);
    gbufW = gbufH = 0;
}

// The 4x G-buffer and its framebuffer, w x h; `cmd` puts the images in the layouts the pass and the lighting hold.
void SatMeshRenderer::makeGbuf(VulkanContext &ctx, VkCommandBuffer cmd, uint32_t w, uint32_t h)
{
    destroyGbuf();
    for (int i = 0; i < kGbufTargets; ++i)
        makeImage(ctx, w, h, kGbufFormats[i], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                  kGbufSamples, VK_IMAGE_ASPECT_COLOR_BIT, gbuf[i], gbufMem[i], gbufView[i]);
    makeImage(ctx, w, h, gbufDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
              kGbufSamples, VK_IMAGE_ASPECT_DEPTH_BIT, gbufDepth, gbufDepthMem, gbufDepthView);
    VkImageView views[kGbufTargets + 1];
    for (int i = 0; i < kGbufTargets; ++i)
        views[i] = gbufView[i];
    views[kGbufTargets] = gbufDepthView;
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = scenePass;
    fci.attachmentCount = kGbufTargets + 1;
    fci.pAttachments = views;
    fci.width = w;
    fci.height = h;
    fci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &sceneFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: G-buffer framebuffer");
    gbufW = w;
    gbufH = h;
    for (int i = 0; i < kGbufTargets; ++i)
        ctx.imageBarrier(cmd, gbuf[i], 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = gbufDepth;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &b);
    }
}

// MESH_WINDOW: the G-buffer over the part of the screen the models cover (`r`) only. At 4 samples of 16 bytes a phone's
// whole screen is 130 MB, which its GPU clears, writes back and reads each frame however small the model is. The sides
// come in steps, so a model that comes nearer re-creates it a few times, not every frame: larger at once, smaller when
// half would have done for kGbufKeep frames. A re-creation is no wait in a browser (its objects live until the GPU is done).
void SatMeshRenderer::fitGbuf(VkCommandBuffer cmd, const VkRect2D &r)
{
    static constexpr uint32_t kSides[] = {256u, 384u, 512u, 768u, 1024u, 1536u, 2048u};
    static constexpr int kGbufKeep = 90;
    auto side = [](uint32_t need, uint32_t full) {
        for (uint32_t s : kSides)
            if (s >= need && s < full)
                return s;
        return full;
    };
    // (the first pixel is a multiple of 8: a pixel quad, and so every derivative, is the full screen's)
    const uint32_t ox = (uint32_t)r.offset.x & ~7u, oy = (uint32_t)r.offset.y & ~7u;
    uint32_t w = gbufWindowOff_ ? sceneW : side((uint32_t)r.offset.x - ox + r.extent.width, sceneW);
    uint32_t h = gbufWindowOff_ ? sceneH : side((uint32_t)r.offset.y - oy + r.extent.height, sceneH);
    gbufWantW_ = std::max(gbufWantW_, w);
    gbufWantH_ = std::max(gbufWantH_, h);
    const bool grow = w > gbufW || h > gbufH;
    if (!grow && ++gbufFrames_ >= kGbufKeep)
    {
        const bool shrink = (uint64_t)gbufWantW_ * gbufWantH_ * 2u <= (uint64_t)gbufW * gbufH;
        w = shrink ? gbufWantW_ : gbufW;
        h = shrink ? gbufWantH_ : gbufH;
        gbufFrames_ = 0;
        gbufWantW_ = gbufWantH_ = 0;
    }
    else
    {
        w = std::max(w, gbufW);
        h = std::max(h, gbufH);
    }
    if (w != gbufW || h != gbufH)
    {
#ifndef __EMSCRIPTEN__
        vctx_->drainFrames(); // (another frame may still use the old one; the pass of this one is not recorded yet)
#endif
        makeGbuf(*vctx_, cmd, w, h);
        writeGbufDescriptors();
        gbufFrames_ = 0;
        gbufWantW_ = gbufWantH_ = 0;
        ++gbufBuilds_;
    }
    gbufX = gbufW >= sceneW ? 0u : ox;
    gbufY = gbufH >= sceneH ? 0u : oy;
}

void SatMeshRenderer::writeGbufDescriptors()
{
    VkDescriptorImageInfo g[kGbufTargets + 1];
    VkWriteDescriptorSet w[kGbufTargets + 1];
    for (int i = 0; i <= kGbufTargets; ++i)
    {
        g[i] = {nearestSampler, i < kGbufTargets ? gbufView[i] : gbufDepthView,
                i < kGbufTargets ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                 : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, deferredSet, i < kGbufTargets ? (uint32_t)i : 4u, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &g[i], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(device_, kGbufTargets + 1, w, 0, nullptr); // (fitGbuf has drained the frames where it must)
}

void SatMeshRenderer::destroySceneTarget()
{
    destroy(device_, reflFb, vkDestroyFramebuffer);
    destroy(device_, sceneReflGViewH, vkDestroyImageView);
    destroy(device_, sceneReflG, vkDestroyImage);
    destroy(device_, sceneReflGMem, vmaFreeMem);
    destroy(device_, reflCloudViewH, vkDestroyImageView);
    destroy(device_, reflCloud, vkDestroyImage);
    destroy(device_, reflCloudMem, vmaFreeMem);
    destroy(device_, reflRadView, vkDestroyImageView);
    destroy(device_, reflRad, vkDestroyImage);
    destroy(device_, reflRadMem, vmaFreeMem);
    destroy(device_, sceneColorViewH, vkDestroyImageView);
    destroy(device_, sceneDistViewH, vkDestroyImageView);
    destroy(device_, sceneDisplayView, vkDestroyImageView);
    destroy(device_, sceneColor, vkDestroyImage);
    destroy(device_, sceneDist, vkDestroyImage);
    destroy(device_, sceneDisplay, vkDestroyImage);
    destroy(device_, sceneColorMem, vmaFreeMem);
    destroy(device_, sceneDistMem, vmaFreeMem);
    destroy(device_, sceneDisplayMem, vmaFreeMem);
    destroyGbuf();
    sceneW = sceneH = 0;
    reflDiv = 0;
    reflW = reflH = 0;
}

bool SatMeshRenderer::ensureSceneTarget(VulkanContext &ctx, uint32_t w, uint32_t h, uint32_t wantReflDiv)
{
    w = std::max(w, 1u);
    h = std::max(h, 1u);
    if (wantReflDiv > 2u)
        wantReflDiv = 2u;
    if (w == sceneW && h == sceneH && (wantReflDiv == 0u || wantReflDiv == reflDiv))
        return false;
    // The mirror-reflection targets (reflection G-buffer, its cloud and sky results: 40 B a pixel at 1x, 10 B/px at
    // half-res on Low/Medium) only once a model with a mirror-smooth material is drawn: until then 1x1.
    const uint32_t rw = wantReflDiv == 0u ? 1u : std::max((w + wantReflDiv - 1u) / wantReflDiv, 1u);
    const uint32_t rh = wantReflDiv == 0u ? 1u : std::max((h + wantReflDiv - 1u) / wantReflDiv, 1u);
    vkDeviceWaitIdle(ctx.device);
    destroySceneTarget();
    ensureShadowMaps(ctx); // (once: it does not depend on the size)
    const VkImageUsageFlags store = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // The lighting pass's outputs: HDR radiance (a = slot + 1 + share; mesh_bloom.frag, glare_find.comp), the
    // nearest sample's distance, the display colour x coverage.
    makeImage(ctx, w, h, VK_FORMAT_R32G32B32A32_SFLOAT, store, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
              sceneColor, sceneColorMem, sceneColorViewH);
    makeImage(ctx, w, h, VK_FORMAT_R32_SFLOAT, store | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT, sceneDist, sceneDistMem, sceneDistViewH);
    makeImage(ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, store | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT, sceneDisplay, sceneDisplayMem, sceneDisplayView);
    makeImage(ctx, rw, rh, VK_FORMAT_R32G32B32A32_UINT, store, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
              sceneReflG, sceneReflGMem, sceneReflGViewH);
    makeImage(ctx, rw, rh, VK_FORMAT_R32G32B32A32_UINT, store, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
              reflCloud, reflCloudMem, reflCloudViewH);
    makeImage(ctx, rw, rh, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | store,
              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, reflRad, reflRadMem, reflRadView);
    VkFramebufferCreateInfo rfci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    rfci.renderPass = reflPass;
    rfci.attachmentCount = 1;
    rfci.pAttachments = &reflRadView;
    rfci.width = rw;
    rfci.height = rh;
    rfci.layers = 1;
    if (vkCreateFramebuffer(ctx.device, &rfci, nullptr, &reflFb) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: reflection framebuffer");
    sceneW = w;
    sceneH = h;
    reflDiv = wantReflDiv;
    reflW = rw;
    reflH = rh;
    // Defined contents + their layouts before the first frame's readers. The G-buffer's contents stay undefined:
    // the first pass clears the whole of it (sceneFresh), and nothing reads outside a cleared rectangle.
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    for (VkImage img : {sceneColor, sceneDist, sceneDisplay, sceneReflG, reflCloud, reflRad})
    {
        ctx.imageBarrier(cmd, img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkClearColorValue zero{};
        VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
    }
    // (a windowed one is made at the size it needs by the first pass: fitGbuf)
    makeGbuf(ctx, cmd, gbufWindowed_ ? 1u : w, gbufWindowed_ ? 1u : h);
    ctx.endOneTimeCommands(cmd);
    sceneFresh = true;
    sceneRectPrev = {};
    sceneRectLit = {};
    sceneLit = false;
    reflGDirty = false;
    if (bloomDescSet)
    {
        VkDescriptorImageInfo ii{VK_NULL_HANDLE, sceneColorViewH, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w0{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, bloomDescSet, 0, 0, 1,
                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(device_, 1, &w0, 0, nullptr);
    }
    writeDeferredDescriptors();
    return true;
}

void SatMeshRenderer::recordScene(VkCommandBuffer cmd, const GpuMeshFrame &frame,
                                  const std::vector<GpuMeshInstance> &insts, const std::vector<int> &types,
                                  const DeferredParams &dp, VkRect2D rect, const ShadowPlan &shadows, const std::function<void()> &between)
{
    sceneRectLit = {};
    shadowLayersUsed = shadowDrawsUsed = 0;
    if (!sceneFb)
        return;
    const size_t n = std::min(insts.size(), (size_t)kMaxInstances - 2);
    // The rectangle this frame's meshes can touch, and last frame's (to be cleared): outside both nothing is
    // rendered, lit or changed. No mesh in either = no pass at all.
    {
        const VkRect2D full{{0, 0}, {sceneW, sceneH}};
        VkRect2D cur{};
        if (n && vertexBuf)
        {
            const int32_t x0 = std::clamp(rect.offset.x, 0, (int32_t)sceneW), y0 = std::clamp(rect.offset.y, 0, (int32_t)sceneH);
            const int32_t x1 = std::clamp(rect.offset.x + (int32_t)rect.extent.width, 0, (int32_t)sceneW);
            const int32_t y1 = std::clamp(rect.offset.y + (int32_t)rect.extent.height, 0, (int32_t)sceneH);
            if (x1 > x0 && y1 > y0)
                cur = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
        }
        // (a windowed G-buffer is cleared whole by every pass, and the outputs were when they were made)
        sceneRectLit = sceneFresh && cur.extent.width && !gbufWindowed_ ? full : rectUnion(cur, sceneRectPrev);
        sceneRectPrev = cur;
        sceneLit = cur.extent.width != 0;
        if (sceneRectLit.extent.width == 0)
            return;
        sceneFresh = false;
        if (gbufWindowed_ && sceneLit)
            fitGbuf(cmd, cur);
    }
    if (gbufWindowed_)
    {
        // The projection cropped to the window (a viewport that starts off its target is not legal in every browser),
        // and the window's first pixel for the shaders (MESH_WINDOW).
        GpuMeshFrame f = frame;
        const double sx = (double)sceneW / gbufW, sy = (double)sceneH / gbufH;
        const double tx = sx - 1.0 - 2.0 * gbufX / gbufW, ty = sy - 1.0 - 2.0 * gbufY / gbufH;
        for (int c = 0; c < 4; ++c)
        {
            f.viewProj[c][0] = (float)(sx * frame.viewProj[c][0] + tx * frame.viewProj[c][3]);
            f.viewProj[c][1] = (float)(sy * frame.viewProj[c][1] + ty * frame.viewProj[c][3]);
        }
        f.marker1 = glm::vec4((float)gbufX, (float)gbufY, 0.0f, 0.0f);
        memcpy(sceneFrameMapped, &f, sizeof(f));
    }
    else
        memcpy(sceneFrameMapped, &frame, sizeof(frame));
    if (n)
        memcpy(static_cast<char *>(instanceMapped) + 2 * sizeof(GpuMeshInstance), insts.data(),
               n * sizeof(GpuMeshInstance)); // slots 2.. (0 = viewer, 1 = check)
    vctx_->mirrorDirty(instanceMapped, 2 * sizeof(GpuMeshInstance), n * sizeof(GpuMeshInstance));
    {
        // Shadow-ray accel for the instances largest on screen (bounding radius / distance: the scene's
        // instance origins are camera-relative); the rest keep the per-pixel loop (they are small).
        GpuMeshInstance *mapped = static_cast<GpuMeshInstance *>(instanceMapped) + 2;
        std::vector<std::pair<float, size_t>> order;
        order.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            mapped[i].earthShC.w = glm::fract(mapped[i].earthShC.w); // keep the engine glow (w's fraction)
            const TypeMesh *tm = typeMesh(types[i]);
            if (tm && tm->occluderCount > 0u)
                order.push_back({-(tm->boundsRadius + glm::length(tm->boundsCenter)) /
                                     std::max(glm::length(glm::vec3(mapped[i].origin)), 1e-3f),
                                 i});
        }
        const size_t take = std::min(order.size(), (size_t)(kAccelSlots - 2));
        std::partial_sort(order.begin(), order.begin() + take, order.end());
        accelSceneUsed = 0;
        for (size_t k = 0; k < take; ++k)
        {
            writeShadowAccel((uint32_t)(2 + k), mapped[order[k].second], types[order[k].second]);
            accelSceneUsed += mapped[order[k].second].earthShC.w >= 1.0f ? 1u : 0u;
        }
    }
    {
        // The Sun's shadow maps of this frame's heroes, drawn before the G-buffer pass; the lighting's UBO with them.
        DeferredParams d = dp;
        recordShadowMaps(cmd, frame, static_cast<GpuMeshInstance *>(instanceMapped) + 2, types, sceneLit ? n : 0, shadows,
                         d, between);
        memcpy(deferredMapped, &d, sizeof(d));
    }

    VkClearValue clears[kGbufTargets + 1] = {};
    clears[kGbufTargets].depthStencil = {0.0f, 0}; // reverse-Z: 0 = no mesh
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = scenePass;
    rbi.framebuffer = sceneFb;
    // The pixels to draw, in the G-buffer's own coordinates.
    const VkRect2D area = !gbufWindowed_ ? sceneRectLit : VkRect2D{{0, 0}, {gbufW, gbufH}};
    rbi.renderArea = area;
    rbi.clearValueCount = kGbufTargets + 1;
    rbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    if (sceneLit)
    {
        VkViewport vp{0.0f, 0.0f, (float)gbufW, (float)gbufH, 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        VkRect2D sc = area;
        if (gbufWindowed_)
            sc = {{sceneRectPrev.offset.x - (int32_t)gbufX, sceneRectPrev.offset.y - (int32_t)gbufY}, sceneRectPrev.extent};
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout, 0, 1, &descSetScene, 0, nullptr);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuf, &off);
        vkCmdBindIndexBuffer(cmd, indexBuf, 0, VK_INDEX_TYPE_UINT32);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sceneGbufPipe);
        for (size_t i = 0; i < n; ++i)
            if (const TypeMesh *tm = typeMesh(types[i]))
                vkCmdDrawIndexed(cmd, tm->indexCount, 1, tm->firstIndex, tm->vertexOffset, (uint32_t)(2 + i));
    }
    vkCmdEndRenderPass(cmd);
}

// ─── The Sun's shadow maps (2026-12-08, mesh rework phase 2; the header's "The Sun's shadow maps") ──────────────────
namespace
{
// mesh_shadow.vert's push constant.
struct ShadowPC
{
    glm::mat4 lightVP;
    glm::vec4 pad[4];
};
static_assert(sizeof(ShadowPC) == 128, "ShadowPC layout (mesh_shadow.vert)");
static_assert(sizeof(SatMeshRenderer::DeferredParams) == 20 * 16 + SatMeshRenderer::kMaxShadowHeroes * (64 + 16),
              "DeferredParams layout (mesh_deferred_light.comp's MeshDeferred)");
// The pass's depth bias, in texel slopes (the receiver side's biases are mesh_deferred_light.comp's kShadow*).
const float kShadowSlopeBias = 1.5f;
// A layer's window on its hero: half the hero's width over 2^zoom, zoom 0..kShadowMaxZoom, as the camera closes in.
const int kShadowMaxZoom = 4;
// A window's centre moves in steps of this many texels (whole texels: the grid stays put on the hero; a multiple of
// 3: so do the lattice dither's 3x3 cells, mesh_shadow.frag).
const float kShadowSnapTexels = 18.0f;
} // namespace

void SatMeshRenderer::createShadowPass(VulkanContext &ctx)
{
    // The format: one a comparison sampler filters linearly (the PCF's 2x2 taps), D32_SFLOAT first.
    bool linear = false;
    {
        auto feats = [&](VkFormat f) {
            VkFormatProperties fp{};
            vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, f, &fp);
            return fp.optimalTilingFeatures;
        };
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        const VkFormatFeatureFlags lin = need | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const VkFormatFeatureFlags f32 = feats(VK_FORMAT_D32_SFLOAT), f16 = feats(VK_FORMAT_D16_UNORM);
        // Prefer D16_UNORM with hardware PCF filtering (8 MB vs 16 MB for 4x 1024^2, ~2 mm depth step over a 150 m
        // orthographic hero frustum — >30x finer than a texel), falling back to D32_SFLOAT.
        if ((f16 & lin) == lin)
            shadowFormat = VK_FORMAT_D16_UNORM, linear = true;
        else if ((f32 & lin) == lin)
            shadowFormat = VK_FORMAT_D32_SFLOAT, linear = true;
        else
            shadowFormat = (f16 & need) == need ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT;
    }
    // One layer a pass: cleared, drawn, then read by the lighting (and held in that layout from frame to frame,
    // drawn or not: ensureShadowMaps puts every layer in it).
    VkAttachmentDescription att{};
    att.format = shadowFormat;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference depthRef{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.pDepthStencilAttachment = &depthRef;
    VkSubpassDependency dep[2] = {};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; // last frame's lighting read it
    dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dep[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    dep[1].srcSubpass = 0;
    dep[1].dstSubpass = VK_SUBPASS_EXTERNAL; // this frame's reads it
    dep[1].srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    rpci.dependencyCount = 2;
    rpci.pDependencies = dep;
    if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &shadowPass) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: shadow render pass");

    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.compareEnable = VK_TRUE;
    sci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // lit where the reference is no deeper than the map
    vkCreateSampler(ctx.device, &sci, nullptr, &shadowSampler);

    // The pipeline: the renderer's set 0 (instances, materials, components) and the layer's matrix.
    VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ShadowPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &descLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &shadowPipeLayout);

    VkShaderModule v = ctx.loadShader("shaders/mesh_shadow.vert.spv"), f = ctx.loadShader("shaders/mesh_shadow.frag.spv");
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, v, "main", nullptr};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, f, "main",
             nullptr};
    VkVertexInputBindingDescription bind{0, sizeof(SatMeshVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attr[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, (uint32_t)offsetof(SatMeshVertex, pos)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, (uint32_t)offsetof(SatMeshVertex, uv)},
        {3, 0, VK_FORMAT_R32_UINT, (uint32_t)offsetof(SatMeshVertex, packed)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &bind;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = attr;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dys.dynamicStateCount = 3;
    dys.pDynamicStates = dyn;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    // Both faces: a thin part is two coplanar quads, an open shell (a nozzle, a dish) has no far side to cull to.
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    rs.depthBiasEnable = VK_TRUE; // slope-scaled, set per pass (vkCmdSetDepthBias)
    rs.depthBiasSlopeFactor = kShadowSlopeBias; // (Vulkan ignores it with a dynamic bias; the browser compiles ahead with it)
    VkPipelineMultisampleStateCreateInfo msci{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    msci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // 0 = the Sun's side, cleared to 1
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; // no colour
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vps;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &msci;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dys;
    ci.layout = shadowPipeLayout;
    ci.renderPass = shadowPass;
    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &shadowPipe) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: pipeline shaders/mesh_shadow.frag.spv");
    vkDestroyShaderModule(ctx.device, v, nullptr);
    vkDestroyShaderModule(ctx.device, f, nullptr);
    Log::line(std::string("mesh renderer: Sun shadow maps ") + (shadowFormat == VK_FORMAT_D32_SFLOAT ? "D32F" : "D16") +
              (linear ? ", linear PCF" : ", nearest PCF"));
}

void SatMeshRenderer::ensureShadowMaps(VulkanContext &ctx)
{
    if (shadowImg || !shadowPass)
        return;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = shadowFormat;
    ci.extent = {kShadowMapSize, kShadowMapSize, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = kMaxShadowHeroes;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, shadowImg, shadowMem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = shadowImg;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vci.format = shadowFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, (uint32_t)kMaxShadowHeroes};
    vkCreateImageView(ctx.device, &vci, nullptr, &shadowArrayView);
    for (int i = 0; i < kMaxShadowHeroes; ++i)
    {
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, (uint32_t)i, 1};
        vkCreateImageView(ctx.device, &vci, nullptr, &shadowLayerView[i]);
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = shadowPass;
        fci.attachmentCount = 1;
        fci.pAttachments = &shadowLayerView[i];
        fci.width = fci.height = kShadowMapSize;
        fci.layers = 1;
        if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &shadowFb[i]) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: shadow framebuffer");
    }
    // Every layer into the layout the pass and the lighting's descriptor hold it in. (Contents undefined until a
    // layer's first pass: nothing samples a layer that was not drawn that frame.)
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = shadowImg;
    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, (uint32_t)kMaxShadowHeroes};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    ctx.endOneTimeCommands(cmd);
}

void SatMeshRenderer::recordShadowMaps(VkCommandBuffer cmd, const GpuMeshFrame &frame, GpuMeshInstance *mapped,
                                       const std::vector<int> &types, size_t n, const ShadowPlan &plan,
                                       DeferredParams &d, const std::function<void()> &between)
{
    for (int k = 0; k < kMaxShadowHeroes; ++k)
    {
        d.shadowVP[k] = glm::mat4(1.0f);
        d.shadowInfo[k] = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    }
    if (!shadowPipe || !shadowImg || !vertexBuf || n == 0 || plan.count <= 0)
        return;
    glm::vec3 S(frame.sunDir);
    if (glm::dot(S, S) < 1e-12f)
        return;
    S = glm::normalize(S);
    // The camera (the origin of the scene's frame): its axes x tan(half fov), and a pixel's angle.
    const glm::vec3 camR(d.camRight), camU(d.camUp), camF(d.camFwd);
    const float pixAngle = 2.0f * glm::length(camU) * d.camFwd.w;
    // Every instance's bounding sphere, as posed (the scene's camera-relative frame; r = 0: no mesh). Read once:
    // `mapped` may be write-combined memory.
    struct Ball
    {
        glm::vec3 c;
        float r;
    };
    std::vector<Ball> balls(n, Ball{glm::vec3(0.0f), 0.0f});
    for (size_t i = 0; i < n; ++i)
        if (const TypeMesh *tm = typeMesh(types[i]); tm && tm->boundsRadius > 0.0f)
        {
            const GpuMeshInstance &in = mapped[i];
            const glm::vec3 o(in.origin), t(in.trans[0]), a0(in.rot[0]), a1(in.rot[1]), a2(in.rot[2]);
            balls[i] = {o + t + glm::mat3(a0, a1, a2) * tm->boundsCenter, tm->boundsRadius};
        }

    // 1. Each hero's layer: its frame and its window.
    struct Layer
    {
        int hero;
        glm::vec3 hc, X, Y;
        float R, W; // the sphere's radius (x 1.05), the window's half width
        glm::vec2 ctr;
        uint32_t mapN;
    };
    Layer layers[kMaxShadowHeroes];
    int nLayers = 0;
    for (int h = 0; h < std::min(plan.count, (int)kMaxShadowHeroes); ++h)
    {
        const int hi = plan.hero[h];
        if (hi < 0 || (size_t)hi >= n || balls[hi].r <= 0.0f)
            continue;
        bool twice = false;
        for (int k = 0; k < nLayers; ++k)
            twice = twice || layers[k].hero == hi;
        if (twice)
            continue;
        const glm::vec3 hc = balls[hi].c;
        const float R = balls[hi].r * 1.05f;
        // The light's axes: Z the Sun's direction; X a body axis of the hero made perpendicular to it (its first,
        // or its second where the first lies within ~18 deg of the Sun), so the map's grid turns with the body.
        glm::vec3 X(0.0f);
        for (int c = 0; c < 3 && glm::dot(X, X) < 0.1f; ++c)
        {
            glm::vec3 a(mapped[hi].rot[c]);
            if (glm::dot(a, a) < 1e-12f)
                continue;
            a = glm::normalize(a);
            const glm::vec3 p = a - S * glm::dot(a, S);
            if (glm::dot(p, p) > 0.1f)
                X = glm::normalize(p);
        }
        if (glm::dot(X, X) < 0.1f) // (no usable body axis: any perpendicular)
            X = glm::normalize(glm::cross(S, std::abs(S.z) < 0.9f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(1.0f, 0.0f, 0.0f)));
        const glm::vec3 Y = glm::cross(S, X);
        // The layer's window on the hero, in the light's XY about the sphere's centre: the whole sphere (half width
        // R) from afar; closer, the part of it the camera can see — the view pyramid between the sphere's nearest and
        // farthest depths, projected — at half width R / 2^zoom, its centre on a grid of kShadowSnapTexels texels of
        // that zoom. Every zoom's texel grid is the hero's own (R / 512 / 2^zoom from its centre along its axes), so
        // a shadow keeps its place as the window follows the view; only a change of zoom re-filters it.
        float W = R;
        glm::vec2 ctr(0.0f);
        {
            const float zc = glm::dot(hc, camF), zn = std::max(zc - R, 0.02f), zf = zc + R;
            if (zf > zn)
            {
                glm::vec2 lo(1e30f), hi2(-1e30f);
                for (int k = 0; k < 8; ++k)
                {
                    const glm::vec3 P = ((k & 4) ? zf : zn) *
                                        (camF + ((k & 1) ? 1.0f : -1.0f) * camR + ((k & 2) ? 1.0f : -1.0f) * camU) - hc;
                    const glm::vec2 q(glm::dot(P, X), glm::dot(P, Y));
                    lo = glm::min(lo, q);
                    hi2 = glm::max(hi2, q);
                }
                lo = glm::max(lo, glm::vec2(-R));
                hi2 = glm::min(hi2, glm::vec2(R));
                if (hi2.x > lo.x && hi2.y > lo.y)
                {
                    // (x 1.15: room for the centre's snap, half a step = 9 texels = W / 57, and the PCF's edge)
                    const float need = 0.5f * std::max(hi2.x - lo.x, hi2.y - lo.y) * 1.15f;
                    int zoom = 0;
                    while (zoom < kShadowMaxZoom && R / (float)(1 << (zoom + 1)) >= need)
                        ++zoom;
                    if (zoom > 0)
                    {
                        W = R / (float)(1 << zoom);
                        const float step = kShadowSnapTexels * 2.0f * W / (float)kShadowMapSize;
                        ctr = glm::round(0.5f * (lo + hi2) / step) * step;
                    }
                }
            }
        }
        // Its size in texels: the whole layer, or less for a hero small on screen (a texel no finer than half a
        // pixel at the sphere's near side).
        uint32_t mapN = kShadowMapSize;
        {
            const float pixM = std::max(glm::length(hc) - R, 0.0f) * pixAngle; // a pixel there (m)
            const float want = 2.0f * W / std::max(0.5f * pixM, 1e-6f);
            while (mapN > 128u && (float)(mapN / 2u) >= want)
                mapN /= 2u;
        }
        layers[nLayers++] = {hi, hc, X, Y, R, W, ctr, mapN};
    }
    if (nLayers == 0)
        return;

    // 2. Who samples which layer: a hero its own; any other instance the layer whose column it reaches into (within
    // 8 x the two radii along the Sun's direction: past that a shadow is all penumbra anyway), preferring one that
    // holds it whole, then the one it sits deepest in. Outside the layer's square a pixel keeps the analytic test
    // (mesh_deferred_light.comp shadowMapSun).
    struct Reach
    {
        glm::vec2 q; // the instance's centre in the layer's window (m from the window's centre)
        float zc;    // its centre along the Sun's direction
        bool in;     // it reaches into the layer's column
    };
    auto reach = [&](const Layer &L, size_t j) {
        const glm::vec3 dv = balls[j].c - L.hc;
        const float r = balls[j].r;
        const glm::vec2 q = glm::vec2(glm::dot(dv, L.X), glm::dot(dv, L.Y)) - L.ctr;
        const bool in = r > 0.0f && std::abs(q.x) < L.W + r && std::abs(q.y) < L.W + r &&
                        std::abs(glm::dot(dv, S)) < 8.0f * (L.R + r);
        return Reach{q, glm::dot(balls[j].c, S), in};
    };
    std::vector<int8_t> sampled(n, (int8_t)-1);
    for (int k = 0; k < nLayers; ++k)
        sampled[layers[k].hero] = (int8_t)k;
    for (size_t j = 0; j < n; ++j)
    {
        if (sampled[j] >= 0 || balls[j].r <= 0.0f)
            continue;
        float best = 1e30f;
        for (int k = 0; k < nLayers; ++k)
        {
            const Reach rc = reach(layers[k], j);
            if (!rc.in)
                continue;
            const float off = std::max(std::abs(rc.q.x), std::abs(rc.q.y));
            const float score = (off + balls[j].r <= layers[k].W ? 0.0f : 1.0f) + off / (layers[k].W + balls[j].r);
            if (score < best)
            {
                best = score;
                sampled[j] = (int8_t)k;
            }
        }
    }
    for (size_t j = 0; j < n; ++j)
        if (sampled[j] >= 0)
            mapped[j].trans[3].w = (float)(sampled[j] + 1);

    // 3. Each layer: the hero, the instances that sample it, and the others in its column that stand on the Sun's
    // side of the lowest of those (they can shadow one of them); nearest the window's centre first.
    struct Caster
    {
        float key; // samplers first, then by distance from the window's centre
        uint32_t i;
    };
    std::vector<Caster> casters;
    for (int k = 0; k < nLayers; ++k)
    {
        const Layer &L = layers[k];
        float zLoRecv = glm::dot(L.hc, S) - L.R; // the lowest receiver's far side
        for (size_t j = 0; j < n; ++j)
            if (sampled[j] == k && (int)j != L.hero)
                zLoRecv = std::min(zLoRecv, glm::dot(balls[j].c, S) - balls[j].r);
        casters.clear();
        for (size_t j = 0; j < n; ++j)
        {
            if ((int)j == L.hero)
                continue;
            const Reach rc = reach(L, j);
            if (!rc.in || (sampled[j] != k && rc.zc + balls[j].r <= zLoRecv))
                continue;
            casters.push_back({glm::length(rc.q) + (sampled[j] == k ? 0.0f : 1e9f), (uint32_t)j});
        }
        if (casters.size() > (size_t)kShadowMaxCasters - 1)
        {
            std::partial_sort(casters.begin(), casters.begin() + (kShadowMaxCasters - 1), casters.end(),
                              [](const Caster &a, const Caster &b) { return a.key != b.key ? a.key < b.key : a.i < b.i; });
            // (one left out that was to sample this layer is not in it: back to the analytic test)
            for (size_t c = (size_t)kShadowMaxCasters - 1; c < casters.size(); ++c)
                if (sampled[casters[c].i] == k)
                    mapped[casters[c].i].trans[3].w = 0.0f;
            casters.resize((size_t)kShadowMaxCasters - 1);
        }
        // The depth range: the hero and every caster whole (nothing is clipped at the near or far plane).
        float zHi = glm::dot(L.hc, S) + L.R, zLo = glm::dot(L.hc, S) - L.R;
        for (const Caster &c : casters)
        {
            const float zc = glm::dot(balls[c.i].c, S), r = balls[c.i].r * 1.05f;
            zHi = std::max(zHi, zc + r);
            zLo = std::min(zLo, zc - r);
        }
        const float range = std::max(zHi - zLo, 1e-3f), W = L.W;
        // clip = ((dot(P - hc, X) - ctr.x) / W, (dot(P - hc, Y) - ctr.y) / W, (zHi - dot(P, S)) / range, 1)
        glm::mat4 M(0.0f);
        M[0] = glm::vec4(L.X.x / W, L.Y.x / W, -S.x / range, 0.0f);
        M[1] = glm::vec4(L.X.y / W, L.Y.y / W, -S.y / range, 0.0f);
        M[2] = glm::vec4(L.X.z / W, L.Y.z / W, -S.z / range, 0.0f);
        M[3] = glm::vec4((-glm::dot(L.hc, L.X) - L.ctr.x) / W, (-glm::dot(L.hc, L.Y) - L.ctr.y) / W, zHi / range, 1.0f);
        d.shadowVP[k] = M;
        d.shadowInfo[k] = glm::vec4(2.0f * W / (float)L.mapN, range, (float)L.mapN / (float)kShadowMapSize, 1.0f);

        // The layer as it was drawn before, where nothing in it has moved: read through the hero's pose of now.
        ShadowKept &kept = shadowKept_[k];
        if (!shadowKeep_)
            kept.valid = false;
        else
        {
            const GpuMeshInstance hero = mapped[L.hero];
            const glm::mat3 HR(glm::vec3(hero.rot[0]), glm::vec3(hero.rot[1]), glm::vec3(hero.rot[2]));
            const glm::mat3 HRt = glm::transpose(HR);
            const glm::vec3 Sb = HRt * S, Xb = HRt * L.X;
            std::vector<ShadowBody> bodies(casters.size() + 1);
            const float texel = 2.0f * W / (float)L.mapN;
            // (the Sun's turn moves a shadow by the depth it falls through at most)
            bool same = kept.valid && kept.W == W && kept.mapN == L.mapN && kept.bodies.size() == bodies.size() &&
                        glm::length(kept.ctr - L.ctr) < 0.5f * texel && glm::length(Xb - kept.X) * W < 0.5f * texel;
            const float turn = same ? glm::length(Sb - kept.S) * std::min(range, kept.range) : 0.0f;
            for (size_t c = 0; c < bodies.size(); ++c)
            {
                const uint32_t j = c ? casters[c - 1].i : (uint32_t)L.hero;
                const GpuMeshInstance in = mapped[j];
                ShadowBody &b = bodies[c];
                b.type = types[j];
                b.same = {in.trans[0].w, in.earthShC.z, (float)in.firstMaterial, (float)in.firstComponent};
                const glm::vec3 o = c ? glm::vec3(in.origin) - glm::vec3(hero.origin) : glm::vec3(0.0f);
                for (int g = 0; g < 4; ++g)
                {
                    b.R[g] = HRt * glm::mat3(glm::vec3(in.rot[g * 3]), glm::vec3(in.rot[g * 3 + 1]), glm::vec3(in.rot[g * 3 + 2]));
                    b.t[g] = HRt * (o + glm::vec3(in.trans[g]) - glm::vec3(hero.trans[0]));
                }
                if (!same)
                    continue;
                const ShadowBody &was = kept.bodies[c];
                same = was.type == b.type && was.same == b.same;
                const TypeMesh *tm = typeMesh(b.type);
                const float arm = tm->boundsRadius + glm::length(tm->boundsCenter);
                for (int g = 0; g < 4 && same; ++g)
                {
                    const glm::mat3 dR = b.R[g] - was.R[g];
                    const float swing = std::sqrt(glm::dot(dR[0], dR[0]) + glm::dot(dR[1], dR[1]) + glm::dot(dR[2], dR[2]));
                    same = turn + glm::length(b.t[g] - was.t[g]) + 2.0f * swing * arm <= kShadowKeepTexels * texel;
                }
            }
            const glm::dmat3 R(HR);
            glm::dmat4 B(R); // the hero's body frame -> the world
            B[3] = glm::dvec4(glm::dvec3(hero.origin) + glm::dvec3(hero.trans[0]), 1.0);
            if (same)
            {
                d.shadowVP[k] = glm::mat4(kept.M * glm::inverse(B));
                d.shadowInfo[k].y = kept.range;
                ++shadowKeptLayers_;
                continue;
            }
            kept.valid = true;
            kept.S = Sb;
            kept.X = Xb;
            kept.W = W;
            kept.range = range;
            kept.ctr = L.ctr;
            kept.mapN = L.mapN;
            kept.M = glm::dmat4(M) * B;
            kept.bodies = std::move(bodies);
            ++shadowDrawnLayers_;
        }

        VkClearValue clear{};
        clear.depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = shadowPass;
        rbi.framebuffer = shadowFb[k];
        rbi.renderArea = {{0, 0}, {L.mapN, L.mapN}}; // (the layer's top-left mapN^2: the lighting reads no further)
        rbi.clearValueCount = 1;
        rbi.pClearValues = &clear;
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0.0f, 0.0f, (float)L.mapN, (float)L.mapN, 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &rbi.renderArea);
        vkCmdSetDepthBias(cmd, 0.0f, 0.0f, kShadowSlopeBias);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeLayout, 0, 1, &descSetScene, 0, nullptr);
        VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuf, &off);
        vkCmdBindIndexBuffer(cmd, indexBuf, 0, VK_INDEX_TYPE_UINT32);
        ShadowPC pc{};
        pc.lightVP = M;
        vkCmdPushConstants(cmd, shadowPipeLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
        auto draw = [&](size_t i) {
            const TypeMesh *tm = typeMesh(types[i]);
            vkCmdDrawIndexed(cmd, tm->indexCount, 1, tm->firstIndex, tm->vertexOffset, (uint32_t)(2 + i));
            ++shadowDrawsUsed;
        };
        draw((size_t)L.hero);
        for (const Caster &c : casters)
            draw(c.i);
        vkCmdEndRenderPass(cmd);
        if (between) between();
    }
    shadowLayersUsed = (uint32_t)nLayers;
}

// The sharp-reflection G-buffer of the mirror instances' rectangles (mesh_refl_gbuf.comp), for cloud_refl.comp and
// SKY_REFL. Cleared first: they read it wherever their rectangles reach. With no rectangle it is cleared once.
void SatMeshRenderer::recordReflGbuf(VkCommandBuffer cmd, const std::vector<VkRect2D> &rects)
{
    if (!sceneReflG || !reflGbufPipe)
        return;
    if (rects.empty() && !reflGDirty)
        return;
    VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    pre.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &pre, 0, nullptr, 0, nullptr);
    VkClearColorValue zero{};
    VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, sceneReflG, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rng);
    VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &post, 0,
                         nullptr, 0, nullptr);
    reflGDirty = !rects.empty();
    if (rects.empty() || !sceneLit)
        return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, reflGbufPipe);
    const VkDescriptorSet sets[2] = {descSetScene, deferredSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipeLayout, 0, 2, sets, 0, nullptr);
    for (const VkRect2D &r : rects)
    {
        if (r.extent.width == 0 || r.extent.height == 0)
            continue;
        const int32_t pc[4] = {r.offset.x, r.offset.y, (int32_t)r.extent.width, (int32_t)r.extent.height};
        vkCmdPushConstants(cmd, deferredPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
        vkCmdDispatch(cmd, (r.extent.width + 7) / 8, (r.extent.height + 7) / 8, 1);
    }
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

// Lights and resolves the G-buffer over the rectangle recordScene() cleared and drew (mesh_deferred_light.comp).
void SatMeshRenderer::recordLighting(VkCommandBuffer cmd, const std::function<void()> &between)
{
    if (!lightPipe || !sceneFb || sceneRectLit.extent.width == 0)
        return;
    // Last frame's readers of the three outputs (the bloom draw, glare_find.comp, the composite) are done.
    VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    pre.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    pre.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &pre, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lightPipe);
    const VkDescriptorSet sets[2] = {descSetScene, deferredSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deferredPipeLayout, 0, 2, sets, 0, nullptr);
    const VkRect2D &r = sceneRectLit;
    // A phone's (MESH_QUAD): a thread lights 2x2 pixels, from an even one on; bands of at most kLightPiecePx pixels, with
    // `between` between them (each a submit of its own).
    const int32_t px = gbufWindowed_ ? 2 : 1, x0 = r.offset.x & -px, y0 = r.offset.y & -px, group = 8 * px;
    const int32_t w = r.offset.x + (int32_t)r.extent.width - x0, h = r.offset.y + (int32_t)r.extent.height - y0;
    const int32_t band = gbufWindowed_ ? std::max((int32_t)(kLightPiecePx / (uint32_t)w) / group, 1) * group : h;
    for (int32_t y = 0; y < h; y += band)
    {
        if (y > 0 && between)
            between();
        const int32_t bh = std::min(band, h - y), pc[4] = {x0, y0 + y, w, bh};
        vkCmdPushConstants(cmd, deferredPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
        vkCmdDispatch(cmd, (uint32_t)(w + group - 1) / group, (uint32_t)(bh + group - 1) / group, 1);
    }
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    // (vertex: glare.vert asks for the distance)
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// mesh_composite.frag's two pipelines in the main pass (colour: premultiplied blend, depth test, no write; depth:
// colour off, depth write).
void SatMeshRenderer::createCompositePipelines(VulkanContext &ctx, VkRenderPass mainPass)
{
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &compositeLayout);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &compositePool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = compositePool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &compositeLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &compositeSet);
    VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(float)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &compositeLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &compositePipeLayout);

    VkShaderModule vs = ctx.loadShader("shaders/taa_fullscreen.vert.spv");
    VkShaderModule fs = ctx.loadShader("shaders/mesh_composite.frag.spv");
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main",
             nullptr};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main",
             nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dys.dynamicStateCount = 2;
    dys.pDynamicStates = dyn;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    for (int k = 0; k < 2; ++k)
    {
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = k == 1 ? VK_TRUE : VK_FALSE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // unified scene depth (include/depth.glsl): LESS, cleared to 1
        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = k == 0 ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                       VK_COLOR_COMPONENT_A_BIT)
                                    : 0;
        cba.blendEnable = k == 0 ? VK_TRUE : VK_FALSE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE; // premultiplied
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.alphaBlendOp = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dys;
        ci.layout = compositePipeLayout;
        ci.renderPass = mainPass; // compatible with renderPassLoad (same formats)
        if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr,
                                      k == 0 ? &compositeColorPipe : &compositeDepthPipe) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: mesh composite pipeline");
    }
    vkDestroyShaderModule(ctx.device, vs, nullptr);
    vkDestroyShaderModule(ctx.device, fs, nullptr);
    writeDeferredDescriptors();
}

void SatMeshRenderer::recordComposite(VkCommandBuffer cmd, uint32_t w, uint32_t h)
{
    if (!compositeColorPipe || !sceneLit || w != sceneW || h != sceneH)
        return;
    // Only the rectangle this frame's meshes can touch (recordScene).
    const VkRect2D sc = sceneRectPrev;
    if (sc.extent.width == 0)
        return;
    const VkViewport vp{0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipeLayout, 0, 1, &compositeSet, 0, nullptr);
    const float depthOnly[2] = {0.0f, 1.0f};
    const VkPipeline pipes[2] = {compositeColorPipe, compositeDepthPipe};
    for (int k = 0; k < 2; ++k)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[k]);
        vkCmdPushConstants(cmd, compositePipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(float), &depthOnly[k]);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    // The caller's pipelines use the full-frame viewport and scissor: put them back.
    const VkRect2D full{{0, 0}, {w, h}};
    vkCmdSetScissor(cmd, 0, 1, &full);
}


// ─── Shadow-ray acceleration (2026-10-20) ─────────────────────────────────────────────────────────
// sat_mesh.frag's shadow rays used to loop over every occluder of the model per pixel, composing each
// one's group rotation, pivot and stow state from the instance on the way (rayBlocked): up to three rays
// x ~50 occluders x every pixel of a close-up station - the ISS filling the screen cost ~60 ms. Here, once
// per instance per frame, the occluders are posed in world space and bounded by spheres, and binned on the
// plane across the Sun. Layout per slot (uvec4s, sat_mesh.frag accel*): [0] e1.xyz, u0  [1] e2.xyz, v0
// [2] 1/cell u, 1/cell v, -, count (floats; count as an integer)  [3] unused; then kAccelMaxOcc records of 5:
// (centre, radius) (axis x, half x) (axis y, half y) (axis z, half z) (kind, component); then the grid,
// two cells per uvec4, each a 64-bit mask of records.
void SatMeshRenderer::writeShadowAccel(uint32_t slot, GpuMeshInstance &inst, int typeIdx)
{
    // earthShC.w = the accel slot + 1 (integer part) + 0.49 x the engine glow (fraction; 2026-10-20: the two shared w).
    const float glowPart = glm::fract(inst.earthShC.w);
    inst.earthShC.w = glowPart;
    const TypeMesh *tm = typeMesh(typeIdx);
    if (!accelEnabled || !accelMapped || slot >= kAccelSlots || !tm || tm->occluderCount == 0u ||
        tm->firstOccluder + tm->occluderCount > occsCpu.size())
        return;
    glm::uvec4 *A = static_cast<glm::uvec4 *>(accelMapped) + (size_t)slot * kAccelStride;
    if (vctx_)
        vctx_->mirrorDirty(accelMapped, (VkDeviceSize)slot * kAccelStride * sizeof(glm::uvec4),
                           (VkDeviceSize)kAccelStride * sizeof(glm::uvec4));
    auto f2u = [](float x) { uint32_t u; memcpy(&u, &x, 4); return u; };
    auto put = [&](glm::uvec4 &d, glm::vec3 v, float w) { d = glm::uvec4(f2u(v.x), f2u(v.y), f2u(v.z), f2u(w)); };
    auto groupRot = [&](uint32_t g) {
        g = std::min(g, 3u);
        return glm::mat3(glm::vec3(inst.rot[g * 3]), glm::vec3(inst.rot[g * 3 + 1]), glm::vec3(inst.rot[g * 3 + 2]));
    };
    struct Rec { glm::vec3 c; float r; };
    Rec recs[kAccelMaxOcc];
    uint32_t n = 0;
    const float unfold = inst.earthShC.z;
    for (uint32_t i = 0; i < tm->occluderCount && n < kAccelMaxOcc; ++i)
    {
        const GpuSatMeshOccluder &O = occsCpu[tm->firstOccluder + i];
        if (O.kind > 5u)
            continue; // an open lattice: light passes between its members
        const size_t ci = (size_t)tm->firstComponent + 5u * i; // five vec4s a component (sat_mesh_common.glsl)
        if (ci + 4 >= compsCpu.size())
            continue;
        if (unfold > 0.0f) // instStowScale / instFoldAngle: a stowed or folded part is not where its occluder says
        {
            const glm::vec4 st = compsCpu[ci + 1], ph = compsCpu[ci + 2], fp = compsCpu[ci + 3];
            const float ls = glm::length(glm::vec3(st));
            if (ls > 0.0f && glm::mix(1.0f - ls, 1.0f, glm::smoothstep(ph.x, ph.y, 1.0f - unfold)) < 1.0f)
                continue;
            if (fp.w != 0.0f && 1.0f - glm::smoothstep(ph.z, ph.w, 1.0f - unfold) > 0.0f)
                continue;
        }
        // A station module not launched yet (instCompAbsent): casts no shadow.
        if (inst.trans[0].w > 0.0f && compsCpu[ci + 4].w > 0.0f && compsCpu[ci + 4].w > inst.trans[0].w)
            continue;
        const glm::mat3 R = groupRot(O.group);
        const glm::vec4 pc = compsCpu[ci];
        const float parent = pc.w >= 50.0f ? pc.w - 100.0f : pc.w;
        glm::vec3 pivot(0.0f);
        if (parent >= 0.0f && glm::vec3(pc) != glm::vec3(0.0f))
            pivot = (groupRot((uint32_t)parent) - R) * glm::vec3(pc);
        const glm::vec3 C = glm::vec3(inst.origin) + glm::vec3(inst.trans[std::min(O.group, 3u)]) + pivot + R * O.center;
        const glm::vec3 h = O.half;
        float r;
        switch (O.kind)
        {
        case 0u: r = glm::length(glm::vec2(h.x, h.y)); break;
        case 1u: r = glm::length(h); break;
        case 4u: r = h.x; break;
        case 5u: r = glm::length(glm::vec2(std::max(h.x, h.y), h.z)); break;
        default: r = glm::length(glm::vec2(h.x, h.z)); break; // cylinder (and cone, at its larger radius)
        }
        r = r * 1.001f + 1e-4f;
        glm::uvec4 *o = A + 4 + n * 5;
        put(o[0], C, r);
        put(o[1], R * glm::vec3(O.axisX), h.x);
        put(o[2], R * glm::vec3(O.axisY), h.y);
        put(o[3], R * glm::vec3(O.axisZ), h.z);
        o[4] = glm::uvec4(O.kind, i, 0u, 0u);
        recs[n++] = {C, r};
    }
    // The grid across the Sun: a record can block a sun ray from p only if its sphere's shadow disc covers p.
    const glm::vec3 S = glm::normalize(glm::vec3(inst.sun));
    const glm::vec3 e1 = glm::normalize(glm::cross(S, std::abs(S.z) < 0.9f ? glm::vec3(0, 0, 1) : glm::vec3(1, 0, 0)));
    const glm::vec3 e2 = glm::cross(S, e1);
    float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
    for (uint32_t k = 0; k < n; ++k)
    {
        const float u = glm::dot(recs[k].c, e1), v = glm::dot(recs[k].c, e2);
        u0 = std::min(u0, u - recs[k].r);
        u1 = std::max(u1, u + recs[k].r);
        v0 = std::min(v0, v - recs[k].r);
        v1 = std::max(v1, v + recs[k].r);
    }
    glm::uvec4 *G = A + 4 + kAccelMaxOcc * 5;
    memset(G, 0, sizeof(glm::uvec4) * kAccelGrid * kAccelGrid / 2);
    float iu = 0.0f, iv = 0.0f;
    if (n > 0)
    {
        const float pu = 0.01f * (u1 - u0) + 1e-3f, pv = 0.01f * (v1 - v0) + 1e-3f;
        u0 -= pu, u1 += pu, v0 -= pv, v1 += pv;
        iu = (float)kAccelGrid / (u1 - u0);
        iv = (float)kAccelGrid / (v1 - v0);
        uint32_t *cells = reinterpret_cast<uint32_t *>(G); // cell c: words 2c (records 0-31), 2c + 1 (32-63)
        for (uint32_t k = 0; k < n; ++k)
        {
            const float u = glm::dot(recs[k].c, e1) - u0, v = glm::dot(recs[k].c, e2) - v0, r = recs[k].r;
            const int ia = std::clamp((int)std::floor((u - r) * iu), 0, (int)kAccelGrid - 1);
            const int ib = std::clamp((int)std::floor((u + r) * iu), 0, (int)kAccelGrid - 1);
            const int ja = std::clamp((int)std::floor((v - r) * iv), 0, (int)kAccelGrid - 1);
            const int jb = std::clamp((int)std::floor((v + r) * iv), 0, (int)kAccelGrid - 1);
            for (int j = ja; j <= jb; ++j)
                for (int i = ia; i <= ib; ++i)
                    cells[2 * (j * kAccelGrid + i) + (k >> 5)] |= 1u << (k & 31u);
        }
    }
    put(A[0], e1, u0);
    put(A[1], e2, v0);
    A[2] = glm::uvec4(f2u(iu), f2u(iv), 0u, n);
    A[3] = glm::uvec4(0u);
    inst.earthShC.w = (float)(slot + 1) + glowPart;
}

// ─── Sharp reflections (2026-09-25) ───────────────────────────────────────────────────────────────

void SatMeshRenderer::createReflPipeline(VulkanContext &ctx, VkPipelineLayout skyLayout, bool small)
{
    skyLayout_ = skyLayout;
    // SKY_REFL: the sky's own vertex shader (its ray is unused) and layout, one attachment, no depth.
    {
        VkShaderModule vs = ctx.loadShader("shaders/sat_sky.vert.spv");
        VkShaderModule fs = ctx.loadShader(small ? "shaders/sat_sky_phone_refl.frag.spv" : "shaders/sat_sky_refl.frag.spv");
        VkPipelineShaderStageCreateInfo st[2] = {};
        st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs,
                 "main", nullptr};
        st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs,
                 "main", nullptr};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vps.viewportCount = 1;
        vps.scissorCount = 1;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dys.dynamicStateCount = 2;
        dys.pDynamicStates = dyn;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                             VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vps;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dys;
        ci.layout = skyLayout;
        ci.renderPass = reflPass;
        if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &reflPipe) != VK_SUCCESS)
            throw std::runtime_error("SatMeshRenderer: sharp reflection pipeline");
        vkDestroyShaderModule(ctx.device, vs, nullptr);
        vkDestroyShaderModule(ctx.device, fs, nullptr);
    }
    // (mesh_deferred_light.comp adds the SKY_REFL output to the mirror's samples: recordLighting.)
}

void SatMeshRenderer::recordReflections(VkCommandBuffer cmd, VkDescriptorSet skyDescSet,
                                        const std::vector<ReflDraw> &draws, uint32_t pcSize, const std::function<void()> &between)
{
    if (draws.empty() || !reflPipe || !reflFb || reflDiv == 0u || reflW == 0u || reflH == 0u)
        return;
    VkClearValue clear{};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = reflPass;
    rbi.framebuffer = reflFb;
    rbi.renderArea = {{0, 0}, {reflW, reflH}};
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clear;
    const VkViewport vp{0.0f, 0.0f, (float)reflW, (float)reflH, 0.0f, 1.0f};
    const auto begin = [&] {
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, reflPipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyLayout_, 0, 1, &skyDescSet, 0, nullptr);
    };
    const auto draw = [&](const VkRect2D &r, const void *pc) {
        vkCmdSetScissor(cmd, 0, 1, &r);
        vkCmdPushConstants(cmd, skyLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, pcSize, pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    };
    if (between)
    {
        for (const ReflDraw &d : draws)
        {
            const uint32_t rows = std::max(kReflPiecePx / std::max(d.rect.extent.width, 1u), 1u);
            for (uint32_t y = 0; y < d.rect.extent.height; y += rows)
            {
                between();
                begin();
                draw({{d.rect.offset.x, d.rect.offset.y + (int32_t)y}, {d.rect.extent.width, std::min(rows, d.rect.extent.height - y)}}, d.pc);
                vkCmdEndRenderPass(cmd);
            }
        }
        return;
    }
    begin();
    for (const ReflDraw &d : draws)
        draw(d.rect, d.pc);
    vkCmdEndRenderPass(cmd); // (recordLighting reads the result: the pass's own dependency covers it)
}


// ─── Bloom source (4c) ────────────────────────────────────────────────────────────────────────────
struct MeshBloomPC
{
    float exposure, gain, scale, surfGain;
};

void SatMeshRenderer::createBloomPipeline(VulkanContext &ctx, VkRenderPass flareSourcePass)
{
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &bloomDescLayout);
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &bloomDescPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = bloomDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &bloomDescLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &bloomDescSet);
    {
        VkDescriptorBufferInfo bi{instanceBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w1{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, bloomDescSet, 1, 0, 1,
                                VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 1, &w1, 0, nullptr);
    }
    if (sceneColorViewH)
    {
        VkDescriptorImageInfo ii{VK_NULL_HANDLE, sceneColorViewH, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w0{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, bloomDescSet, 0, 0, 1,
                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
        frameSafeUpdateDescriptorSets(ctx.device, 1, &w0, 0, nullptr);
    }

    VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(MeshBloomPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &bloomDescLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &bloomPipeLayout);

    VkShaderModule v = ctx.loadShader("shaders/sat_mesh_bg.vert.spv"), f = ctx.loadShader("shaders/mesh_bloom.frag.spv");
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, v, "main",
             nullptr};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, f, "main",
             nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dys{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dys.dynamicStateCount = 2;
    dys.pDynamicStates = dyn;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    // Additive, like flareSourcePipeline (the target is summed, then blurred).
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                         VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vps;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dys;
    ci.layout = bloomPipeLayout;
    ci.renderPass = flareSourcePass; // later recreations of that pass stay compatible (same format)
    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &bloomPipe) != VK_SUCCESS)
        throw std::runtime_error("SatMeshRenderer: bloom pipeline");
    vkDestroyShaderModule(ctx.device, v, nullptr);
    vkDestroyShaderModule(ctx.device, f, nullptr);
}

void SatMeshRenderer::recordBloom(VkCommandBuffer cmd, uint32_t targetW, uint32_t targetH, float exposure, float gain,
                                  float surfGain)
{
    if (!bloomPipe || !sceneColorViewH || targetW == 0 || targetH == 0)
        return;
    VkViewport vp{0.0f, 0.0f, (float)targetW, (float)targetH, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, {targetW, targetH}};
    if (gbufWindowed_)
    { // (a phone: where the models are lit; the image is empty elsewhere, and a texel reads the s x s pixels at its place x s)
        const uint32_t s = std::max(1u, (uint32_t)((float)sceneW / (float)targetW + 0.5f));
        const uint32_t x0 = std::min((uint32_t)sceneRectLit.offset.x / s, targetW), y0 = std::min((uint32_t)sceneRectLit.offset.y / s, targetH);
        // (the last texels read the last pixels again: out to the edge with a rectangle that touches it)
        const uint32_t rx = (uint32_t)sceneRectLit.offset.x + sceneRectLit.extent.width, ry = (uint32_t)sceneRectLit.offset.y + sceneRectLit.extent.height;
        const uint32_t x1 = rx >= sceneW ? targetW : std::min((rx + s - 1) / s, targetW), y1 = ry >= sceneH ? targetH : std::min((ry + s - 1) / s, targetH);
        if (x1 <= x0 || y1 <= y0)
            return;
        sc = {{(int32_t)x0, (int32_t)y0}, {x1 - x0, y1 - y0}};
    }
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bloomPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bloomPipeLayout, 0, 1, &bloomDescSet, 0, nullptr);
    MeshBloomPC pc{exposure, gain, (float)sceneW / (float)targetW, std::max(surfGain, 0.0f)};
    vkCmdPushConstants(cmd, bloomPipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
