#pragma once
#include "vkwgpu.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>

extern int vkwOldClock;                  // the clock's way before, to compare (platform.cpp)
namespace vkw
{
struct Caps
{
    bool farFields = false;     // storage fields past 64 KB are misread: web/tools/far_fields.py
    bool float32Filterable = false, float32Blendable = false, tier1 = false, tier2 = false, bc = false, astc = false, indirectFirst = false,
         d32s8 = false;
    WGPULimits lim{};
};
extern Caps caps;
WGPUDevice dev();
WGPUQueue queue();
uint64_t nextId();
extern "C" void vkw_yield(void);         // let the page run, then come back (platform.cpp)
extern "C" int vkw_can_suspend(void);    // 0 inside an event handler that runs while main() waits
extern "C" int vkw_timers(void);        // 1: the device has timestamps inside passes
extern "C" int vkw_trace(void);          // ?trace=1: frames; 2: and every dispatch and pass, each waited for
extern "C" void vkw_next_frame(double hold);    // the same, until the browser wants a frame (a phone: `hold` ms at least)
extern "C" int vkw_paced(void);          // the app's own frames run at an interval (a phone's main loop)
extern "C" void vkw_sleep(double ms);    // let the page run until vkw_wake, or for so long
extern "C" void vkw_wake(int idle);      // from a callback: main() may look again; idle: the GPU has nothing left
extern "C" double vkw_suspended_ms(void);
extern "C" void vkw_thread(double *slept, double *woke, double *asleep);
extern "C" void vkw_thread_at(double **slept, double **woke);
extern "C" int vkw_gpu_mb(void);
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
void logHost(int frames);                       // trace: what syncHost costs, by buffer
VkDescriptorSet_T::Group &bindGroup(VkDescriptorSet set, GroupLayout *gl);
// Creation without waiting: started for everything a submit needs (commands.cpp, warmUp), so the browser compiles in
// parallel. `pipelinesPending` counts what it still owes.
extern bool pipelinesAsync;
extern int pipelinesPending;
// Since the start, for the flight recorder's line on a slow frame: shader modules made, their KB, texts read ahead or again,
// modules let go, pipelines begun, pipelines done.
enum Count { cModules, cModuleKb, cTexts, cGone, cBegun, cDone, cCounts };
extern int tally[cCounts];
// Started ahead of use: every pipeline the app creates queues here, and a few at a time go to the browser while the
// loading screen draws. What a submit needs jumps the queue (warmUp). Off on a software adapter: it has no idle cores.
void startQueued();
std::string pipelineName(VkPipeline p);
std::string stateText(VkPipeline p);             // what else a render pipeline is made of, for web/page/warm.json
bool stillMade(VkPipeline p);                    // the browser owes this pipeline (any variant)
bool prepare(VkPipeline p);                      // layout and (for compute) the pipeline itself
WGPURenderPipeline renderPipeline(VkPipeline p, float bias, float clamp, float slope);
void startEarly();                               // the first compiles, before the app asks
VkPipeline standIn(VkPipeline p);                  // another pipeline that draws for p while p is compiled, or null
WGPUBindGroupLayout pushLayout();
WGPUBindGroup emptyGroup();
void runLater();                        // frees what worker threads gave up (main thread)
VkBuffer liveBuffer(uint64_t id);
void onSubmitted();
void dropModules();
void warmStep();                                 // the next line of the rounds that are made while a picture is drawn
void takeReloads();
void retireQueries(VkQueryPool p);                              // shaders the page wants replaced (testing)
void waitSerial(uint64_t serial);
extern uint64_t submitSerial, doneSerial;
extern int readbacksPending;
// Queue writes in pieces of 8 MB: the browser copies each into memory it shares with its graphics process, and keeps blocks
// of the largest size it was asked for. uploaded: bytes since the graphics card was last seen idle (vkQueueWaitIdle).
void putBuffer(WGPUBuffer b, uint64_t at, const void *p, uint64_t n);
void putTexture(WGPUTexelCopyTextureInfo t, const uint8_t *p, uint64_t n, const WGPUTexelCopyBufferLayout &l, const WGPUExtent3D &ex, uint32_t block);
void settle();                      // hands over the submits that are finished and still held: before anything that must come after them
void land();                        // before a view, a group or a buffer is let go while commands are recorded
extern uint64_t uploaded;
bool light();                       // a phone, or a safe start (web/page/boot.js): little memory
} // namespace vkw
