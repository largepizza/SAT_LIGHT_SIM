#pragma once
#include "vkwgpu.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>

namespace vkw
{
struct Caps
{
    bool float32Filterable = false, float32Blendable = false, tier1 = false, tier2 = false, bc = false, indirectFirst = false,
         d32s8 = false;
    WGPULimits lim{};
};
extern Caps caps;
WGPUDevice dev();
WGPUQueue queue();
uint64_t nextId();
WGPUStringView sv(const char *s);
WGPUStringView sv(const std::string &s);

struct FormatInfo
{
    WGPUTextureFormat f = WGPUTextureFormat_Undefined;
    uint32_t bytes = 0;          // per texel, or per block
    uint32_t block = 1;
    bool renderable = false, storage = false, depth = false, stencil = false, filter = true, integer = false;
    WGPUTextureFormat srgbPair = WGPUTextureFormat_Undefined;
};
FormatInfo formatInfo(VkFormat f);
WGPUTextureFormat formatFromName(const std::string &n);

void retire(WGPUBuffer b);                       // destroy and release
WGPUBuffer gpuOf(VkBuffer b);                    // its GPU buffer, made on demand
void syncHost(VkBuffer b);                       // push the CPU's changes to the GPU twin
VkDescriptorSet_T::Group &bindGroup(VkDescriptorSet set, GroupLayout *gl);
bool prepare(VkPipeline p);                      // layout and (for compute) the pipeline itself
WGPURenderPipeline renderPipeline(VkPipeline p, float bias, float clamp, float slope);
WGPUBindGroupLayout pushLayout();
WGPUBindGroup emptyGroup();
VkBuffer liveBuffer(uint64_t id);
void onSubmitted();
void waitSerial(uint64_t serial);
extern uint64_t submitSerial, doneSerial;
extern int readbacksPending;
} // namespace vkw
