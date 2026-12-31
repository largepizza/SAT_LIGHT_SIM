#pragma once
// Vulkan on WebGPU: the subset of Vulkan 1.x this app calls, implemented over webgpu.h (web/README.md).
// Everything here lives on the browser's main thread: only that thread may call vk*.
#include <vulkan/vulkan.h>
#include <webgpu/webgpu.h>
#include "vk_mem_alloc.h"

#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace vkw
{
constexpr uint32_t kSamplerShift = 200;   // build_shaders.py: a combined sampler's sampler half = binding + this
constexpr uint32_t kPushGroup = 3;        // push constants (binding 0) and the draw block (binding 1)
constexpr uint32_t kPushSlot = 256;       // one uniform-offset-aligned slot
constexpr uint32_t kPushBytes = 256;      // the largest push-constant range kept

void logf(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

struct Binding   // one `//!b` record of a converted shader
{
    enum Kind : uint8_t { Uniform, StorageRo, StorageRw, Sampler, SamplerCmp, Texture, Image, Join } kind{};
    uint32_t group = 0, binding = 0;
    std::vector<uint32_t> alsoFor;      // Sampler: the other sampler bindings whose textures use this one
    int32_t copyOf = -1;                // Texture: a copy of the storage image at this binding, as it was before the dispatch
    uint32_t joinTo = 0, joinAt = 0;    // Join: this buffer lives behind binding joinTo's, at byte joinAt
    WGPUTextureViewDimension dim = WGPUTextureViewDimension_2D;
    WGPUTextureSampleType sample = WGPUTextureSampleType_Float;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    WGPUStorageTextureAccess access = WGPUStorageTextureAccess_WriteOnly;
    bool multisampled = false;
    std::string var;                    // Texture: its name in the shader (for messages)
    WGPUShaderStage stages = 0;
};

struct Module    // shared by the VkShaderModule and the pipelines made from it
{
    std::string name, code;
    std::vector<Binding> bindings;
    std::vector<uint32_t> outputs;
    std::vector<std::pair<uint32_t, bool>> overrides;   // @id numbers present in the text
    bool points = false, usesPush = false, usesDraw = false, usesBase = false;
    bool keep = false;                                  // its text is not the file's (takeReloads): never dropped
    std::atomic<bool> open{false};                      // the app still has the VkShaderModule: more pipelines may come from it
    WGPUShaderModule mod = nullptr, flat = nullptr;
    WGPUShaderModule get(bool noDepth = false);         // noDepth: for a pass without a depth aspect (see its body)
    void readAgain();                                   // the text, from its file
    ~Module();
};

struct GroupLayout
{
    WGPUBindGroupLayout layout = nullptr;
    std::vector<Binding> bindings;
};
struct PipeLayout
{
    WGPUPipelineLayout layout = nullptr;
    GroupLayout *groups[3] = {};
    uint32_t groupCount = 0;
    bool push = false;
};
} // namespace vkw

struct VkBuffer_T
{
    uint64_t id = 0;
    VkDeviceSize size = 0;             // rounded up to 16
    VkBufferUsageFlags usage = 0;
    WGPUBuffer gpu = nullptr;          // host-only staging buffers never get one
    uint8_t *shadow = nullptr;         // host-visible memory: what the CPU maps
    uint64_t base = 0;                 // where it starts in `gpu`: not 0 only for one joined behind another (joinBuffers)
    bool joined = false;               // shares `gpu` with another
    std::vector<uint8_t> sent;         // host-visible with a GPU twin: what the GPU last had
    bool gpuWritten = false;           // a shader writes it: read back after each submit
    uint64_t syncSerial = 0;           // the submit its CPU side was last pushed for
    VkDeviceSize used = ~0ull;         // the part of it that is read at all (vkwHostUsed)
    uint64_t looked = 0, pushed = 0;   // bytes compared and sent since the last logHost
    uint32_t pushes = 0;
    VmaAllocation alloc = nullptr;
};
struct VkImage_T
{
    uint64_t id = 0;
    WGPUTexture tex = nullptr;
    VkFormat format{};
    WGPUTextureFormat wf{};
    uint32_t w = 0, h = 0, d = 1, mips = 1, layers = 1, samples = 1;
    uint32_t shrink = 0;               // a 2D size past the browser's limit is halved this many times (vkw: copyBufferToImage)
    WGPUTexture was = nullptr;         // a copy for shaders that read and write it (refreshCopy), made on demand
    uint64_t version = 0;              // counts the writes
    void touch() { fresh = false, ++version; }
    WGPUTexture own = nullptr;         // a swapchain image that stands for the canvas now: its own texture (borrowCanvas)
    uint32_t turn = 0;                 // counts the changes of tex: views of the one before are made again
    bool is3D = false, fresh = true;   // fresh: nothing has written it, so it still holds zeros
    VmaAllocation alloc = nullptr;
};
struct VkImageView_T
{
    uint64_t id = 0;
    VkImage img = nullptr;
    WGPUTextureViewDescriptor desc{};
    WGPUTextureView view = nullptr, single = nullptr;   // single: its first mip alone, for storage and attachments
    uint32_t turn = 0;                 // (the image's, when view and single were made)
    uint64_t wasVersion = ~0ull;       // the version of the image this view's part of `was` holds
    WGPUTextureView get(bool oneMip);
};
struct VkSampler_T
{
    WGPUSampler smp = nullptr;
    bool linear = false, repeat = false;
    uint64_t state = 0;     // filters and address modes (not the mip range: views end at their last mip anyway)
};
struct VkDescriptorSetLayout_T
{
    std::vector<VkDescriptorSetLayoutBinding> bindings;
};
struct VkPipelineLayout_T
{
    uint32_t setCount = 0;
};
struct VkDescriptorPool_T
{
    std::vector<VkDescriptorSet> sets;
};
struct VkDescriptorSet_T
{
    struct Slot
    {
        VkBuffer buf = nullptr;
        VkDeviceSize off = 0, range = 0;
        VkImageView view = nullptr;
        VkSampler smp = nullptr;
    };
    std::unordered_map<uint32_t, Slot> slots;    // binding * 64 + element
    struct Group
    {
        vkw::GroupLayout *layout;
        WGPUBindGroup group;
        std::vector<VkBuffer> host;              // host-visible buffers it reads: pushed before use
        std::vector<VkBuffer> hostWritten;       // and those a shader writes: read back after
        std::vector<VkImage> written;
        std::vector<VkImageView> copied;         // images it reads through a copy (Binding::copyOf)
        std::vector<WGPUTextureView> own;        // the views of those copies
    };
    std::vector<Group> groups;
    uint64_t epoch = 0;
    void invalidate();
};
struct VkShaderModule_T
{
    std::shared_ptr<vkw::Module> m;
};
struct VkRenderPass_T
{
    std::vector<VkAttachmentDescription> att;
    std::vector<VkAttachmentReference> color, resolve;
    bool hasDepth = false;
    VkAttachmentReference depth{};
};
// GPU timers: only where the browser times inside a pass (test browsers: web/tools/chrome.js); elsewhere the app sees a
// device without timestamps. Results come back a moment after the submit; until then the last ones stand.
struct VkQueryPool_T
{
    WGPUQuerySet set = nullptr;
    WGPUBuffer resolve = nullptr;
    std::vector<uint64_t> v;
    std::vector<uint8_t> ready;
    uint32_t lo = ~0u, hi = 0;          // written by the commands being submitted
};
struct VkFramebuffer_T
{
    std::vector<VkImageView> views;
    uint32_t w = 0, h = 0;
};
struct VkPipeline_T
{
    bool compute = false;
    int users = 0;                      // how many of the app's pipelines this is (the same ones are one)
    std::string key;                    // its shaders, constants and state
    std::shared_ptr<vkw::Module> vs, fs, cs;
    std::map<uint32_t, uint32_t> vsSpec, fsSpec, csSpec;     // constant id -> bits
    std::vector<VkVertexInputBindingDescription> vb;
    std::vector<VkVertexInputAttributeDescription> va;
    VkPrimitiveTopology topology{};
    VkPipelineRasterizationStateCreateInfo raster{};
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool hasDs = false, dynBias = false, dynViewport = true, dynScissor = true, dynStencilRef = true;
    VkPipelineDepthStencilStateCreateInfo ds{};
    std::vector<VkPipelineColorBlendAttachmentState> blend;
    VkViewport viewport{};
    VkRect2D scissor{};
    std::vector<WGPUTextureFormat> colorFormats;
    WGPUTextureFormat depthFormat = WGPUTextureFormat_Undefined;
    // made at first use
    vkw::PipeLayout *layout = nullptr;
    WGPUComputePipeline cp = nullptr;
    struct Variant
    {
        float bias, clamp, slope;
        WGPURenderPipeline p;
        bool pending = false;       // the browser is still compiling it
    };
    std::shared_ptr<VkPipeline_T *> self = std::make_shared<VkPipeline_T *>(this);    // null once destroyed: the browser may still owe it a pipeline
    std::vector<Variant> rp;
    bool failed = false, pending = false;
};
struct VkFence_T
{
    uint64_t serial = 0;
    bool signaled = false;
};
struct VmaAllocation_T
{
    VkBuffer buf = nullptr;
    VkImage img = nullptr;
    VkDeviceSize size = 0;
    uint32_t memoryType = 0;
    std::string name;                  // who made it (nameAllocation, src/VulkanContext.cpp): the memory account
    const char *said = nullptr;        // the same for the flight recorder, kept for good (whose)
};
