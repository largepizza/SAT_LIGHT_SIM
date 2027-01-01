// Vulkan on WebGPU: command buffers, submission, readback, the swapchain (web/README.md).
// vkCmd* calls are recorded into a list and replayed into a WebGPU encoder at vkQueueSubmit, because a few things have
// to happen before the pass that needs them: indirect arguments of point draws, uploads, the size of the push ring.
#include "internal.h"
#include "FrameProfile.h"
#include <unistd.h>
#include <emscripten/heap.h>
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <algorithm>
#include <map>
#include <set>

using namespace vkw;

namespace
{
enum class Op : uint8_t
{
    BeginPass, EndPass, BindPipeline, BindSet, Push, Viewport, Scissor, StencilRef, DepthBias, BindVertex, BindIndex,
    Draw, DrawIndexed, DrawIndirect, Dispatch, DispatchIndirect, CopyBuffer, CopyBufferToImage, CopyImageToBuffer,
    CopyImage, Blit, ClearColor, Fill, Update, Stamp, Apart
};
struct Cmd
{
    Op op;
    bool compute = false;
    void *a = nullptr, *b = nullptr;
    uint64_t u[3] = {};
    int32_t i[6] = {};
    float f[6] = {};
    size_t data = 0;      // offset in the payload
    uint32_t n = 0;
};
} // namespace

struct VkCommandBuffer_T
{
    std::vector<Cmd> cmds;
    std::vector<uint8_t> payload;
    uint64_t draws = 0, staging = 0, points = 0;
    template <class T> size_t put(const T *p, size_t n)
    {
        const size_t at = (payload.size() + 15) & ~size_t(15);
        payload.resize(at + sizeof(T) * n);
        if (n) memcpy(payload.data() + at, p, sizeof(T) * n);
        return at;
    }
    void reset() { cmds.clear(), payload.clear(), draws = staging = points = 0; }
    Cmd &add(Op o) { cmds.push_back({}); cmds.back().op = o; return cmds.back(); }
};
struct VkCommandPool_T { std::vector<VkCommandBuffer> bufs; };

extern "C" void vkwStep(const char *what);
#include "stream.h"
#include "flight.h"
namespace vkw
{
uint64_t submitSerial = 0, doneSerial = 0;
int readbacksPending = 0;

// ------------------------------------------------------------------------------------------------ waiting
// The app's thread is the browser's main thread: a wait suspends the WebAssembly stack (JSPI) and lets the page run.
EM_JS(int, vkw_is_software, (), {
    const i = Module.webgpuAdapterInfo || {};
    return i.isFallbackAdapter || i.architecture === 'swiftshader' || i.vendor === 'swiftshader' ? 1 : 0;
});
static double g_waitedMs;           // for the GPU, since the last vkw_report
void waitSerial(uint64_t s)
{
    if (doneSerial >= s) return;
    FPROF_SCOPE("gpu.wait");        // (inside app.wait_fence, or a phone's app.submit)
    const double t0 = emscripten_get_now();
    for (double say = 5000; doneSerial < s;)
    {
        vkw_can_suspend() ? vkw_sleep(100) : vkw_yield();
        flight::look();
        if (const double ms = emscripten_get_now() - t0; ms > say)
            logf(1, "waiting for the GPU for %.0f s now: submit %llu of %llu done", ms / 1000, (unsigned long long)doneSerial, (unsigned long long)submitSerial), say *= 2;
    }
    g_waitedMs += emscripten_get_now() - t0;
}
EM_JS(int, vkw_light_js, (), { return Module.phone || Module.satSafe ? 1 : 0; });
bool light()
{
    static const bool l = vkw_light_js() != 0;
    return l;
}
uint64_t uploaded = 0;
static uint32_t g_queued = 0;       // uploads since the last submit
constexpr uint64_t kPiece = 8u << 20;
void putBuffer(WGPUBuffer b, uint64_t at, const void *p, uint64_t n)
{
    settle();
    uploaded += n, flight::copied("write", "straight", n);
    for (uint64_t o = 0; o < n; o += kPiece)
        wgpuQueueWriteBuffer(queue(), b, at + o, (const uint8_t *)p + o, std::min(kPiece, n - o));
}
void putTexture(WGPUTexelCopyTextureInfo t, const uint8_t *p, uint64_t n, const WGPUTexelCopyBufferLayout &l, const WGPUExtent3D &ex, uint32_t block)
{
    settle();
    flight::note("(texture upload, KB)", (uint32_t)(n >> 10)), ++g_queued;
    const uint64_t layer = (uint64_t)l.bytesPerRow * l.rowsPerImage;
    if (layer * ex.depthOrArrayLayers <= kPiece || n > layer * ex.depthOrArrayLayers || !l.bytesPerRow)
    {
        uploaded += n;
        wgpuQueueWriteTexture(queue(), &t, p, n, &l, &ex);
        return;
    }
    const uint32_t rows = (uint32_t)std::max<uint64_t>(1, kPiece / l.bytesPerRow), high = (ex.height + block - 1) / block, z0 = t.origin.z, y0 = t.origin.y;
    for (uint32_t z = 0; z < ex.depthOrArrayLayers; ++z)
        for (uint32_t y = 0; y < high; y += rows)
        {
            const uint64_t at = z * layer + (uint64_t)y * l.bytesPerRow;
            if (at >= n) return;
            const uint32_t k = std::min(rows, high - y);
            WGPUTexelCopyBufferLayout pl{};
            pl.bytesPerRow = l.bytesPerRow, pl.rowsPerImage = k;
            const WGPUExtent3D pe{ex.width, std::min(k * block, ex.height - y * block), 1};
            t.origin.y = y0 + y * block, t.origin.z = z0 + z;
            const uint64_t m = std::min<uint64_t>(n - at, (uint64_t)k * l.bytesPerRow);
            uploaded += m;
            wgpuQueueWriteTexture(queue(), &t, p + at, m, &pl, &pe);
        }
}

// ------------------------------------------------------------------------------------------------ rings
static WGPUBuffer g_push, g_stage, g_indirect;
static uint64_t g_pushCap, g_stageCap, g_indirectCap;
static WGPUBindGroup g_pushGroup;
static uint64_t g_pushAt, g_stageAt, g_indirectAt;
// What the two rings got since the last submit, sent as one piece before the next: every draw's and dispatch's 128 bytes went
// to the browser in a call of their own.
struct Unsent
{
    std::vector<uint8_t> bytes;
    uint64_t from = 0;
    void add(uint64_t at, const void *p, uint64_t n)
    {
        if (bytes.empty()) from = at;
        bytes.resize((size_t)(at - from + n));
        memcpy(bytes.data() + (at - from), p, (size_t)n);
    }
    void send(WGPUBuffer b)
    {
        if (!bytes.empty()) putBuffer(b, from, bytes.data(), bytes.size());
        bytes.clear();
    }
};
static Unsent g_pushNew, g_stageNew;
// Submits stay apart, but go over a few at a time: their commands are finished one after another, then the numbers they all read are sent in one
// write (the browser's costliest call after the submit itself), then each is submitted by itself. An upload that has to land between
// two submits hands over what waits first (settle). VKWGPU_HOLD=<n> (4), 1: each at once.
static uint32_t g_held = 0, g_turns = 0;     // turns: hand-overs of this frame: 1 submit, 2, then 4, so that the GPU has the first at once and is not waited for
static double g_firstSubmitAt;      // when the first of a frame's jobs was handed over
static void sendRing(WGPUBuffer b, Unsent &u)
{
    if (!u.bytes.empty()) flight::copied("write", b == g_push ? "numbers" : "staged", u.bytes.size(), flight::g_open - g_held), put(S_Write, b, u.from, u.bytes.data(), (uint32_t)u.bytes.size()), uploaded += u.bytes.size();
}
void settle()
{
    if (!g_held) return;
    sendRing(g_push, g_pushNew), sendRing(g_stage, g_stageNew);
    put(S_Submit);
    if (g_firstSubmitAt <= 0) g_firstSubmitAt = emscripten_get_now();
    flight::gone(g_held);
    play();
    g_pushNew.bytes.clear(), g_stageNew.bytes.clear();
    g_held = 0, ++g_turns;
}
// Before something the recorded commands name is let go: the page has its own hold on it once they are played.
void land() { if (emscripten_is_main_browser_thread()) play(); }

static void ensure(WGPUBuffer &b, uint64_t &cap, uint64_t need, WGPUBufferUsage usage, uint64_t least)
{
    if (b && cap >= need && !(cap > (64ull << 20) && need < cap / 8)) return;
    retire(b);
    cap = std::max(least, need + need / 4);
    cap = (cap + 255) & ~255ull;
    WGPUBufferDescriptor d{};
    d.size = cap;
    d.usage = usage;
    b = wgpuDeviceCreateBuffer(dev(), &d);
}

// The numbers of draws and dispatches start at the same offsets every frame, while the GPU may still read the last frame's: right
// by the rules, if the driver orders the copy and the reads. On a phone each frame writes other buffers, of VKWGPU_RINGS in turn (3).
static void nextRing()
{
    static const uint32_t n = getenv("VKWGPU_RINGS") ? std::clamp(atoi(getenv("VKWGPU_RINGS")), 1, 4) : light() ? 3 : 1;
    struct Ring { WGPUBuffer push, indirect; uint64_t pushCap, indirectCap; WGPUBindGroup group; };
    static Ring kept[4];
    static uint32_t at;
    kept[at] = {g_push, g_indirect, g_pushCap, g_indirectCap, g_pushGroup};
    const Ring &k = kept[at = (at + 1) % n];
    g_push = k.push, g_indirect = k.indirect, g_pushCap = k.pushCap, g_indirectCap = k.indirectCap, g_pushGroup = k.group;
}

// ------------------------------------------------------------------------------------------------ readback
struct Readback
{
    WGPUBuffer map;
    uint64_t size, cls;
    uint64_t dst;                 // VkBuffer id
    uint64_t dstOff;
    uint32_t rowBytes = 0, pitch = 0, rows = 0;   // images: rows padded to 256 on the GPU side
    bool merge = false;           // only what the GPU changed (a buffer both sides write)
};
static std::multimap<uint64_t, WGPUBuffer> g_mapPool;
static std::vector<Readback *> g_newReadbacks;
static WGPUBuffer mapBuffer(uint64_t size, uint64_t &cls)
{
    cls = 256;
    while (cls < size) cls *= 2;
    auto it = g_mapPool.find(cls);
    if (it != g_mapPool.end()) { WGPUBuffer b = it->second; g_mapPool.erase(it); return b; }
    WGPUBufferDescriptor d{};
    d.size = cls;
    d.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    return wgpuDeviceCreateBuffer(dev(), &d);
}
static void onMapped(WGPUMapAsyncStatus st, WGPUStringView, void *ud, void *)
{
    auto *r = (Readback *)ud;
    --readbacksPending;
    vkw_wake(0);
    if (st == WGPUMapAsyncStatus_Success)
    {
        VkBuffer b = liveBuffer(r->dst);
        if (b && b->shadow)
        {
            const uint8_t *src = (const uint8_t *)wgpuBufferGetConstMappedRange(r->map, 0, (r->size + 3) & ~3ull);
            uint8_t *dst = b->shadow + r->dstOff;
            if (!src) logf(2, "a readback of %llu bytes could not be mapped", (unsigned long long)r->size);
            else if (r->rows)
                for (uint32_t y = 0; y < r->rows; ++y)
                {
                    const uint64_t at = r->dstOff + (uint64_t)y * r->rowBytes;
                    if (at + r->rowBytes <= b->size) memcpy(b->shadow + at, src + (uint64_t)y * r->pitch, r->rowBytes);
                }
            else if (r->merge && b->sent.size() == b->size)
            {
                uint32_t *sent = (uint32_t *)(b->sent.data() + r->dstOff), *cpu = (uint32_t *)dst;
                const uint32_t *g = (const uint32_t *)src;
                for (uint64_t k = 0; k < r->size / 4; ++k)
                    if (g[k] != sent[k]) cpu[k] = sent[k] = g[k];
            }
            else
            {
                memcpy(dst, src, r->size);
                if (b->sent.size() == b->size) memcpy(b->sent.data() + r->dstOff, src, r->size);
            }
        }
        wgpuBufferUnmap(r->map);
        g_mapPool.emplace(r->cls, r->map);
    }
    else
    {
        if (st != WGPUMapAsyncStatus_Aborted && st != WGPUMapAsyncStatus_CallbackCancelled) logf(2, "readback failed (%d)", (int)st);
        wgpuBufferRelease(r->map);
    }
    delete r;
}
// GPU timers: what the commands of this submit wrote is resolved at its end and mapped like any readback.
struct Stamps { WGPUBuffer map; uint64_t cls; VkQueryPool pool; uint32_t lo, n; };
static std::vector<VkQueryPool> g_stamped;
static std::vector<Stamps *> g_newStamps;
void retireQueries(VkQueryPool p)
{
    wgpuQuerySetRelease(p->set);
    wgpuBufferRelease(p->resolve);
    p->set = nullptr;       // kept, a few hundred bytes: a result may still be on its way
}
static void onStamps(WGPUMapAsyncStatus st, WGPUStringView, void *ud, void *)
{
    auto *s = (Stamps *)ud;
    if (st == WGPUMapAsyncStatus_Success)
    {
        const auto *t = (const uint64_t *)wgpuBufferGetConstMappedRange(s->map, 0, s->n * 8);
        for (uint32_t i = 0; t && i < s->n; ++i)
            if (t[i]) s->pool->v[s->lo + i] = t[i], s->pool->ready[s->lo + i] = 1;
        wgpuBufferUnmap(s->map);
        g_mapPool.emplace(s->cls, s->map);
    }
    else wgpuBufferRelease(s->map);
    delete s;
}
static Readback *readback(VkBuffer dst, uint64_t off, uint64_t size)
{
    auto *r = new Readback{};
    r->size = size, r->dst = dst->id, r->dstOff = off;
    r->map = mapBuffer((size + 3) & ~3ull, r->cls);
    g_newReadbacks.push_back(r);
    return r;
}

// ------------------------------------------------------------------------------------------------ the harness's `gpu` command
// Any dispatch or draw left out by its shader's name, and the time of every pass: web/MOBILE.md, "Where a frame's time goes".
struct PassTime { std::vector<double> ms; double mb = 0; };
static bool g_timing = false;
static std::map<std::string, PassTime> g_passTimes;
static std::vector<std::string> g_skip;
static bool skipped(const VkPipeline p)
{
    for (const std::string &s : g_skip)
        if ((p->cs && p->cs->name.find(s) != std::string::npos) || (p->fs && p->fs->name.find(s) != std::string::npos) || (p->vs && p->vs->name.find(s) != std::string::npos))
            return true;
    return false;
}
extern "C" void vkw_skip(const char *names)     // parts of shader names, commas between; "" none
{
    g_skip.clear();
    for (const char *a = names; *a;)
    {
        const char *b = a;
        while (*b && *b != ',') ++b;
        if (b > a) g_skip.emplace_back(a, b);
        a = *b ? b + 1 : b;
    }
}
extern "C" void vkw_time_passes(int on) { g_timing = on != 0; if (on) g_passTimes.clear(); }
// One line a pass: name, times it ran, the middle time, the shortest, the longest, MB of its targets loaded and stored.
extern "C" const char *vkw_pass_times()
{
    static std::string o;
    o.clear();
    for (auto &[k, t] : g_passTimes)
    {
        char b[96];
        std::sort(t.ms.begin(), t.ms.end());
        snprintf(b, sizeof b, "\t%u\t%.2f\t%.2f\t%.2f\t%.2f\n", (unsigned)t.ms.size(), t.ms[t.ms.size() / 2], t.ms.front(), t.ms.back(), t.mb);
        o += k + b;
    }
    return o.c_str();
}

// A fixed piece of work for the graphics card: longer when the phone has lowered its clock, so that two samples can be
// compared. About 3 ms on an Adreno 730 at its full clock.
static bool encodeReference(WGPUCommandEncoder e, uint32_t groups = 256)
{
    static WGPUComputePipeline p = nullptr;
    static WGPUBindGroup g = nullptr;
    if (!p)
    {
        WGPUShaderSourceWGSL w{};
        w.chain.sType = WGPUSType_ShaderSourceWGSL;
        w.code = sv(R"(@group(0) @binding(0) var<storage, read_write> o : array<vec4f>;
@compute @workgroup_size(64) fn main(@builtin(global_invocation_id) id : vec3u) {
    var v = vec4f(f32(id.x)) * vec4f(1.0, 2.0, 3.0, 4.0);
    for (var i = 0; i < 20000; i++) { v = fma(v, vec4f(0.999), vec4f(0.5)); }
    o[id.x] = v; })");
        WGPUShaderModuleDescriptor md{};
        md.nextInChain = &w.chain;
        WGPUComputePipelineDescriptor d{};
        d.compute.module = wgpuDeviceCreateShaderModule(dev(), &md);
        d.compute.entryPoint = sv("main");
        p = wgpuDeviceCreateComputePipeline(dev(), &d);
        WGPUBufferDescriptor bd{};
        bd.size = 16384 * 16, bd.usage = WGPUBufferUsage_Storage;
        WGPUBindGroupEntry en{};
        en.buffer = wgpuDeviceCreateBuffer(dev(), &bd), en.size = bd.size;
        WGPUBindGroupDescriptor gd{};
        gd.layout = wgpuComputePipelineGetBindGroupLayout(p, 0), gd.entryCount = 1, gd.entries = &en;
        g = wgpuDeviceCreateBindGroup(dev(), &gd);
    }
    WGPUComputePassEncoder c = wgpuCommandEncoderBeginComputePass(e, nullptr);
    wgpuComputePassEncoderSetPipeline(c, p);
    wgpuComputePassEncoderSetBindGroup(c, 0, g, 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(c, groups, 1, 1);
    wgpuComputePassEncoderEnd(c);
    wgpuComputePassEncoderRelease(c);
    return true;
}
// flight.h, kClock: an eighth of the reference (1.4 ms on an S22 at its full clock), or 12 MB copied (1.2 ms), in turn.
static void encodeClock(WGPUCommandEncoder e)
{
    static int turn = 0;
    static WGPUBuffer b[2];
    if (const int memory = turn++ & 1; !memory) encodeReference(e, 32);
    else
    {
        WGPUBufferDescriptor bd{};
        bd.size = 4u << 20, bd.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
        for (WGPUBuffer &x : b) if (!x) x = wgpuDeviceCreateBuffer(dev(), &bd);
        for (int k = 0; k < 3; ++k) wgpuCommandEncoderCopyBufferToBuffer(e, b[k & 1], 0, b[~k & 1], 0, bd.size);
    }
    flight::note(flight::kClock[~turn & 1], 1);
}
static double waitGpu()     // ms until everything handed over is done
{
    const double t0 = emscripten_get_now();
    static bool done;
    done = false;
    WGPUQueueWorkDoneCallbackInfo wi{};
    wi.mode = WGPUCallbackMode_AllowSpontaneous;
    wi.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *, void *) { done = true, vkw_wake(0); };
    wgpuQueueOnSubmittedWorkDone(queue(), wi);
    while (!done) vkw_sleep(100);
    return emscripten_get_now() - t0;
}
// The memory's clock: 64 MB copied. (Arithmetic alone stayed the same while a warm S22 drew everything three times slower.)
extern "C" double vkw_gpu_memory_reference()
{
    if (!vkw_can_suspend()) return 0;
    WGPUBufferDescriptor bd{};
    bd.size = 16u << 20, bd.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
    WGPUBuffer a = wgpuDeviceCreateBuffer(dev(), &bd), b = wgpuDeviceCreateBuffer(dev(), &bd);
    double ms = 0;
    for (int i = 0; i < 2; ++i)      // the first round clears them
    {
        waitGpu();
        WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev(), nullptr);
        for (int k = 0; k < 4; ++k) wgpuCommandEncoderCopyBufferToBuffer(e, k & 1 ? b : a, 0, k & 1 ? a : b, 0, bd.size);
        WGPUCommandBuffer c = wgpuCommandEncoderFinish(e, nullptr);
        wgpuQueueSubmit(queue(), 1, &c);
        wgpuCommandBufferRelease(c), wgpuCommandEncoderRelease(e);
        ms = waitGpu();
    }
    wgpuBufferDestroy(a), wgpuBufferDestroy(b);
    wgpuBufferRelease(a), wgpuBufferRelease(b);
    return ms;
}
extern "C" double vkw_gpu_reference()
{
    if (!vkw_can_suspend()) return 0;
    waitGpu();
    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev(), nullptr);
    encodeReference(e);
    WGPUCommandBuffer c = wgpuCommandEncoderFinish(e, nullptr);
    wgpuQueueSubmit(queue(), 1, &c);
    wgpuCommandBufferRelease(c), wgpuCommandEncoderRelease(e);
    return waitGpu();
}

// ------------------------------------------------------------------------------------------------ blits
struct Blitter
{
    WGPUShaderModule mod = nullptr;
    std::map<uint64_t, WGPURenderPipeline> pipes;
    WGPUBindGroupLayout bgl[3]{};          // 2D, 3D, 2D of a format the device cannot filter (32-bit floats: nearest)
    WGPUPipelineLayout pl[3]{};
    WGPUSampler smp[2]{};
};
static Blitter B;
static const char *kBlit = R"(
struct U { o : vec4f, s : vec4f };   // source origin and size, 0..1; o.z = the slice, 0..1
@group(0) @binding(0) var<uniform> u : U;
@group(0) @binding(1) var t2 : texture_2d<f32>;
@group(0) @binding(1) var t3 : texture_3d<f32>;
@group(0) @binding(2) var sm : sampler;
struct V { @builtin(position) p : vec4f, @location(0) uv : vec2f };
@vertex fn vs(@builtin(vertex_index) i : u32) -> V {
  let q = vec2f(f32((i << 1u) & 2u), f32(i & 2u));
  return V(vec4f(q.x * 2.0 - 1.0, 1.0 - q.y * 2.0, 0.0, 1.0), q);
}
@fragment fn f2(v : V) -> @location(0) vec4f { return textureSampleLevel(t2, sm, u.o.xy + v.uv * u.s.xy, 0.0); }
@fragment fn f3(v : V) -> @location(0) vec4f { return textureSampleLevel(t3, sm, vec3f(u.o.xy + v.uv * u.s.xy, u.o.z), 0.0); }
)";
static WGPURenderPipeline blitPipe(WGPUTextureFormat f, int kind)
{
    auto &p = B.pipes[(uint64_t)f * 3 + (uint64_t)kind];
    if (p) return p;
    if (!B.mod)
    {
        WGPUShaderSourceWGSL s{};
        s.chain.sType = WGPUSType_ShaderSourceWGSL;
        s.code = sv(kBlit);
        WGPUShaderModuleDescriptor d{};
        d.nextInChain = &s.chain;
        d.label = sv("vkw blit");
        B.mod = wgpuDeviceCreateShaderModule(dev(), &d);
        for (int i = 0; i < 3; ++i)
        {
            WGPUSamplerDescriptor sd{};
            sd.addressModeU = sd.addressModeV = sd.addressModeW = WGPUAddressMode_ClampToEdge;
            sd.magFilter = sd.minFilter = i == 1 ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
            sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
            sd.lodMaxClamp = 32.f, sd.maxAnisotropy = 1;
            if (i < 2) B.smp[i] = wgpuDeviceCreateSampler(dev(), &sd);
            WGPUBindGroupLayoutEntry e[3]{};
            e[0].binding = 0, e[0].visibility = WGPUShaderStage_Fragment, e[0].buffer.type = WGPUBufferBindingType_Uniform, e[0].buffer.hasDynamicOffset = true;
            e[1].binding = 1, e[1].visibility = WGPUShaderStage_Fragment, e[1].texture.sampleType = i == 2 ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
            e[1].texture.viewDimension = i == 1 ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
            e[2].binding = 2, e[2].visibility = WGPUShaderStage_Fragment, e[2].sampler.type = i == 2 ? WGPUSamplerBindingType_NonFiltering : WGPUSamplerBindingType_Filtering;
            WGPUBindGroupLayoutDescriptor bd{};
            bd.entryCount = 3, bd.entries = e;
            B.bgl[i] = wgpuDeviceCreateBindGroupLayout(dev(), &bd);
            WGPUPipelineLayoutDescriptor pd{};
            pd.bindGroupLayoutCount = 1, pd.bindGroupLayouts = &B.bgl[i];
            B.pl[i] = wgpuDeviceCreatePipelineLayout(dev(), &pd);
        }
    }
    WGPUColorTargetState ct{};
    ct.format = f, ct.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fs{};
    fs.module = B.mod, fs.entryPoint = sv(kind == 1 ? "f3" : "f2"), fs.targetCount = 1, fs.targets = &ct;
    WGPURenderPipelineDescriptor d{};
    d.label = sv("vkw blit");
    d.layout = B.pl[kind];
    d.vertex.module = B.mod, d.vertex.entryPoint = sv("vs");
    d.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    d.multisample.count = 1, d.multisample.mask = 0xFFFFFFFFu;
    d.fragment = &fs;
    return p = wgpuDeviceCreateRenderPipeline(dev(), &d);
}

// ------------------------------------------------------------------------------------------------ the encoder
// A phone's driver ends a job that runs for about two seconds, and the device with it. While frames are long, or some of
// this one's shaders have never run, every pass goes to the GPU as a job of its own, and the sky and the ground (the one pass
// that alone can take most of it) in bands across the picture, a job each (inBands, restartPass).
static bool g_slowFrame;
static int g_bands = 1;
static uint32_t g_stand, g_standTimes, g_standEnd, g_standAt;
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_stand(int groups, int times, int end) { g_stand = (uint32_t)groups, g_standTimes = (uint32_t)times, g_standEnd = (uint32_t)end; }
struct Encoder
{
    bool apart = false;     // each dispatch in a submit of its own (vkwApart)
    VkCommandBuffer cb = nullptr;
    WGPUCommandEncoder enc = nullptr;      // the page's open encoder, where webgpu.h is needed (e())
    bool cp = false, rp = false;           // a pass is open (stream.h)
    bool any = false;
    // Vulkan state, as recorded
    VkPipeline pipe[2]{};
    VkDescriptorSet sets[2][4]{};
    uint8_t push[kPushBytes]{};
    bool pushDirty = true;
    uint32_t pushOff = 0;
    VkViewport vp{};
    VkRect2D sc{};
    uint32_t stencil = 0;
    float bias[3]{};
    struct { VkBuffer b; uint64_t off; } vb[8]{};
    VkBuffer ib = nullptr;
    uint64_t ibOff = 0;
    WGPUIndexFormat ibFmt = WGPUIndexFormat_Uint32;
    // what the current pass was last given
    void *curPipe = nullptr;
    WGPUBindGroup curGroup[3]{};
    uint32_t curPush[2]{~0u, ~0u};
    bool vpDirty = true, scDirty = true, stDirty = true, vbDirty = true, ibDirty = true;
    uint32_t fbW = 0, fbH = 0;
    std::vector<VkBuffer> hostWritten;
    std::string drawn;          // timed: the shaders of the pass
    double passMb = 0;          // and what its targets load and store
    std::vector<WGPURenderPassColorAttachment> passColor;    // slow frames and passes with a vkwCut: the pass, to begin it again (restartPass)
    WGPURenderPassDepthStencilAttachment passDepth{};
    bool passHasDepth = false;
    uint32_t bandTop = 0, bandEnd = ~0u;

    WGPUCommandEncoder e()
    {
        play();
        if (!enc) enc = openEncoder();
        any = true;
        return enc;
    }
    void endCompute()
    {
        if (!cp) return;
        put(S_End);
        cp = false;
        resetPass();
    }
    void openCompute()
    {
        if (cp) return;
        put(S_Compute);
        cp = any = true;
        resetPass();
    }
    void openRender(const WGPURenderPassDescriptor &d)
    {
        g_ops.insert(g_ops.end(), {S_Render, (uint32_t)d.colorAttachmentCount, d.depthStencilAttachment ? 1u : 0u});
        for (size_t i = 0; i < d.colorAttachmentCount; ++i)
        {
            const auto &c = d.colorAttachments[i];
            g_ops.insert(g_ops.end(), {word(c.view), word(c.resolveTarget), c.depthSlice, (uint32_t)c.loadOp, (uint32_t)c.storeOp});
            const double v[4] = {c.clearValue.r, c.clearValue.g, c.clearValue.b, c.clearValue.a};
            // (whole numbers past what a float holds: an integer target's)
            const bool whole = std::any_of(v, v + 4, [](double x) { return x != (double)(float)x; }) && std::all_of(v, v + 4, [](double x) { return x >= 0 && x == std::floor(x); });
            g_ops.push_back(whole);
            for (double x : v) g_ops.push_back(whole ? (uint32_t)x : word((float)x));
        }
        if (const auto *z = d.depthStencilAttachment)
            g_ops.insert(g_ops.end(), {word(z->view), word(z->depthClearValue), (uint32_t)z->depthLoadOp, (uint32_t)z->depthStoreOp, z->depthReadOnly ? 1u : 0u, z->stencilClearValue,
                                       (uint32_t)z->stencilLoadOp, (uint32_t)z->stencilStoreOp, z->stencilReadOnly ? 1u : 0u});
        if (oldWays() & kOldStream) play();
        rp = any = true;
        resetPass();
    }
    void copyB(WGPUBuffer from, uint64_t at, WGPUBuffer to, uint64_t o, uint64_t n) { put(S_CopyB, from, at, to, o, n), any = true; }
    void resetPass()
    {
        curPipe = nullptr;
        for (auto &g : curGroup) g = nullptr;
        curPush[0] = curPush[1] = ~0u;
        vpDirty = scDirty = stDirty = vbDirty = ibDirty = true;
    }
    void flush()      // submit what is encoded so far: a queue write has to land between two commands
    {
        static const uint32_t hold = getenv("VKWGPU_HOLD") ? std::clamp(atoi(getenv("VKWGPU_HOLD")), 1, 64) : 4;
        endCompute();
        if (!any) return;
        if (!g_timing && flight::clockDue()) encodeClock(e());
        if (enc) play(), wgpuCommandEncoderRelease(enc), enc = nullptr;     // (the page keeps the encoder itself)
        const uint64_t id = flight::ended();
        put(S_Finish, id, (uint32_t)flight::on());
        ++g_held, g_queued = 0, any = false;
        const bool each = g_slowFrame || flight::hang() || flight::g_counting || (oldWays() & (kOldStream | kOldNews));
        if (each || g_held >= std::min(hold, 1u << std::min(g_turns, 6u))) settle(), flight::readCounts();
        if (g_stand && ++g_standAt == 6) stand();
    }
    // Module._vkw_stand(groups, times, end): a test of the recorder. One submit in the middle of the next frame that runs for long (keep it well under
    // the 2 s after which the system resets the card); end 1: right after it the page's thread is busy for 700 ms, 2: the device is destroyed.
    void stand()
    {
        const uint32_t groups = g_stand;
        g_stand = 0;
        for (uint32_t i = 0; i < g_standTimes; ++i) encodeReference(e(), groups);
        flight::note("(a test's long one)", groups);
        flush(), settle();
        if (g_standEnd == 1) for (const double t0 = emscripten_get_now(); emscripten_get_now() - t0 < 700;) {}
        if (g_standEnd == 2) vkw_lose();
    }
    void traced(const char *what, const char *name)
    {
        static const bool all = vkw_trace() >= 2;
        if ((!all && !g_timing) || !vkw_can_suspend()) return;
        const double t0 = emscripten_get_now();
        flush(), settle();
        static bool done, failed;
        done = failed = false;
        WGPUQueueWorkDoneCallbackInfo wi{};
        wi.mode = WGPUCallbackMode_AllowSpontaneous;
        wi.callback = [](WGPUQueueWorkDoneStatus st, WGPUStringView, void *, void *) { done = true, failed = st != WGPUQueueWorkDoneStatus_Success, vkw_wake(0); };
        wgpuQueueOnSubmittedWorkDone(queue(), wi);
        while (!done) vkw_sleep(100);
        const double ms = emscripten_get_now() - t0;
        if (all) logf(0, "%s %s: %.1f ms%s", what, name, ms, failed ? " FAILED" : "");
        if (!g_timing) return;
        PassTime &p = g_passTimes[drawn.empty() ? name : drawn];
        p.ms.push_back(ms), p.mb += passMb;
        drawn.clear(), passMb = 0;
    }
    // An empty submit first: what every pass's time holds besides the pass.
    void timeEmpty(const char *name) { if (g_timing) e(), traced("", name); }
    void timeReference() { if (g_timing) encodeReference(e()), traced("", "(reference)"); }
    uint32_t pushSlot(const void *p, size_t n)
    {
        const uint32_t at = (uint32_t)g_pushAt;
        if (g_pushAt + kPushSlot > g_pushCap) { logf(2, "push ring overflow"); return 0; }
        g_pushNew.add(at, p, (n + 3) & ~3ull);
        g_pushAt += kPushSlot;
        return at;
    }
    uint64_t stage(const void *p, uint64_t n)
    {
        const uint64_t at = g_stageAt, m = (n + 3) & ~3ull;
        if (at + m > g_stageCap) { logf(2, "staging ring overflow"); return 0; }
        if (m > 65536) settle(), g_stageNew.send(g_stage), putBuffer(g_stage, at, p, m);
        else g_stageNew.add(at, p, m);
        g_stageAt += (m + 15) & ~15ull;
        return at;
    }
    void refreshCopy(VkImageView v)
    {
        VkImage m = v->img;
        if (v->wasVersion == m->version || !m->was) return;
        endCompute();
        const auto &d = v->desc;
        const uint32_t mips = d.mipLevelCount == WGPU_MIP_LEVEL_COUNT_UNDEFINED ? m->mips - d.baseMipLevel : d.mipLevelCount;
        const uint32_t layers = d.arrayLayerCount == WGPU_ARRAY_LAYER_COUNT_UNDEFINED ? m->layers - d.baseArrayLayer : d.arrayLayerCount;
        for (uint32_t k = d.baseMipLevel; k < d.baseMipLevel + mips; ++k)
        {
            WGPUTexelCopyTextureInfo s{}, t{};
            s.texture = m->tex, t.texture = m->was;
            s.mipLevel = t.mipLevel = k;
            s.origin.z = t.origin.z = m->is3D ? 0 : d.baseArrayLayer;
            s.aspect = t.aspect = WGPUTextureAspect_All;
            const uint32_t l = k + m->shrink;
            const WGPUExtent3D ex{std::max(1u, m->w >> l), std::max(1u, m->h >> l), m->is3D ? std::max(1u, m->d >> k) : layers};
            wgpuCommandEncoderCopyTextureToTexture(e(), &s, &t, &ex);
        }
        v->wasVersion = m->version;
    }
    WGPUBindGroup group(int bp, uint32_t g, GroupLayout *gl)
    {
        if (!gl || gl->bindings.empty()) return emptyGroup();
        VkDescriptorSet s = sets[bp][g];
        if (!s) { logf(2, "no descriptor set %u bound", g); return nullptr; }
        auto &G = bindGroup(s, gl);
        for (VkBuffer b : G.host) syncHost(b);
        for (VkBuffer b : G.hostWritten)
            if (std::find(hostWritten.begin(), hostWritten.end(), b) == hostWritten.end()) hostWritten.push_back(b);
        for (VkImageView v : G.copied) refreshCopy(v);
        for (VkImage i : G.written) i->touch();
        return G.group;
    }
    // draw block: the viewport (points are sized in pixels) and the draw's or dispatch's own numbers
    // (a dispatch has no viewport: its first workgroup stands there, vkCmdDispatchBase)
    uint32_t drawSlot(const Module *m, uint32_t x, uint32_t y, uint32_t z, const int32_t *base = nullptr)
    {
        if (!m || !m->usesDraw) return 0;
        struct { float v[4]; uint32_t d[4]; } u = {{vp.x, vp.y, vp.width, vp.height}, {x, y, z, 0}};
        if (m->usesBase)
            for (int k = 0; k < 4; ++k) u.v[k] = base && k < 3 ? (float)base[k] : 0.0f;
        return pushSlot(&u, sizeof u);
    }

    // A software adapter (tests: web/tools/run.js without --gpu) would bake the noise volumes for minutes on every start:
    // they come from web/tools/bake_noise.py, or stay empty.
    static bool softSkips(const VkPipeline p)
    {
        static const bool soft = vkw_is_software();
        return soft && p->cs && (p->cs->name == "cloud_noise.comp" || p->cs->name == "cloud_warp_noise.comp" || p->cs->name == "aurora_noise.comp");
    }
    bool softBake(const VkPipeline p)
    {
        if (softSkips(p))
        {
            const char *n = p->cs->name.c_str();
            auto it = sets[1][0] ? sets[1][0]->slots.find(0) : decltype(sets[1][0]->slots.find(0)){};
            VkImage m = sets[1][0] && it != sets[1][0]->slots.end() && it->second.view ? it->second.view->img : nullptr;
            FILE *f = m ? fopen((std::string("test_noise/") + n + ".rgba8").c_str(), "rb") : nullptr;
            if (!f) { logf(1, "software adapter: %s is NOT run (its texture stays empty; web/tools/bake_noise.py)", n); return true; }
            std::vector<uint8_t> px((size_t)m->w * m->h * m->d * 4);
            const size_t got = fread(px.data(), 1, px.size(), f);
            fclose(f);
            if (got != px.size()) { logf(1, "software adapter: test_noise/%s has the wrong size", n); return true; }
            WGPUTexelCopyTextureInfo t{};
            t.texture = m->tex, t.aspect = WGPUTextureAspect_All;
            WGPUTexelCopyBufferLayout l{};
            l.bytesPerRow = m->w * 4, l.rowsPerImage = m->h;
            const WGPUExtent3D ex{m->w, m->h, m->d};
            wgpuQueueWriteTexture(queue(), &t, px.data(), px.size(), &l, &ex);
            m->touch();
            return true;
        }
        return false;
    }
    bool writes(int bp, VkBuffer b) const      // does the bound compute pipeline have it as a writable storage buffer?
    {
        for (const Binding &k : pipe[bp]->cs->bindings)
        {
            if (k.kind != Binding::StorageRw || k.group > 2 || !sets[bp][k.group]) continue;
            auto it = sets[bp][k.group]->slots.find(k.binding * 64);
            if (it != sets[bp][k.group]->slots.end() && it->second.buf == b) return true;
        }
        return false;
    }
    bool beginDispatch(uint32_t x, uint32_t y, uint32_t z, VkBuffer ind, uint64_t indOff, const int32_t *base = nullptr)
    {
        VkPipeline p = pipe[1];
        if (p && (softBake(p) || (!g_skip.empty() && skipped(p)))) return false;
        if (!p || !prepare(p)) return false;
        WGPUBindGroup gs[3]{};
        for (uint32_t g = 0; g < std::min(p->layout->groupCount, 3u); ++g)
            if (!(gs[g] = group(1, g, p->layout->groups[g]))) return false;
        if (pushDirty && p->layout->push) pushOff = pushSlot(push, 128), pushDirty = false;
        uint32_t d = drawSlot(p->cs.get(), x, y, z, base);
        if (base && (base[0] || base[1] || base[2]) && !p->cs->usesBase)
            logf(2, "%s is dispatched from a workgroup other than 0: name it in DISPATCH_BASE (build_shaders.py)", p->cs->name.c_str());
        if (ind && p->cs->usesDraw)
        {
            endCompute();
            copyB(gpuOf(ind), indOff, g_push, d + 16, 12);
        }
        if (((g_slowFrame || flight::full()) && curPipe != p) || (flight::hang() & 2)) flush();
        flight::note(p->cs->name.c_str(), ind ? ~0u : x * y * z);
        openCompute();
        if (curPipe != p) put(S_Pipe, p->cp), curPipe = p;
        for (uint32_t g = 0; g < std::min(p->layout->groupCount, 3u); ++g)
            if (curGroup[g] != gs[g]) put(S_Group, g, gs[g]), curGroup[g] = gs[g];
        if (p->layout->push && (curPush[0] != pushOff || curPush[1] != d))
        {
            put(S_GroupAt, (uint32_t)kPushGroup, g_pushGroup, pushOff, d);
            curPush[0] = pushOff, curPush[1] = d;
        }
        return true;
    }
    void wroteCounts()      // (Module._vkw_hang(4): which buffers of counts the dispatch just recorded may have changed)
    {
        if (!(flight::hang() & 4)) return;
        const void *last = nullptr;
        for (const auto &k : flight::g_known)
            if (k.first.first != last && writes(1, (VkBuffer)(last = k.first.first))) flight::g_written[last] = flight::g_open;
    }
    static WGPURenderPipeline variant(VkPipeline p, const float *bias)
    {
        const auto &r = p->raster;
        return p->dynBias ? renderPipeline(p, bias[0], bias[1], bias[2])
             : r.depthBiasEnable ? renderPipeline(p, r.depthBiasConstantFactor, r.depthBiasClamp, r.depthBiasSlopeFactor)
                                 : renderPipeline(p, 0.f, 0.f, 0.f);
    }
    static const char *nameOf(const VkPipeline p) { return p->fs ? p->fs->name.c_str() : p->vs ? p->vs->name.c_str() : "?"; }
    bool beginDraw(uint32_t firstInstance, bool indexed)
    {
        VkPipeline p = pipe[0];
        if (!p || !rp || (!g_skip.empty() && skipped(p))) return false;
        if (g_timing && p->fs && drawn.find(p->fs->name) == std::string::npos) drawn += (drawn.empty() ? "" : "+") + p->fs->name;
        VkPipeline by = standIn(p);     // the shaders come from this one, everything dynamic from p
        if (!by) by = p;
        WGPURenderPipeline w = variant(by, bias);
        if (!w) return false;
        if (!p->dynViewport) vp = p->viewport, vpDirty = true;
        if (!p->dynScissor) sc = p->scissor, scDirty = true;
        if (!p->dynStencilRef && p->hasDs) stencil = p->ds.front.reference, stDirty = true;
        const float x0 = std::max(0.f, (float)sc.offset.x), y0 = std::max((float)bandTop, (float)sc.offset.y);
        const float x1 = std::min((float)fbW, (float)sc.offset.x + (float)sc.extent.width), y1 = std::min((float)std::min(fbH, bandEnd), (float)sc.offset.y + (float)sc.extent.height);
        if (x1 <= x0 || y1 <= y0 || vp.width <= 0 || vp.height == 0) return false;
        if (curPipe != w) put(S_Pipe, w), curPipe = w;
        for (uint32_t g = 0; g < std::min(by->layout->groupCount, 3u); ++g)
        {
            WGPUBindGroup bg = group(0, g, by->layout->groups[g]);
            if (!bg) return false;
            if (curGroup[g] != bg) put(S_Group, g, bg), curGroup[g] = bg;
        }
        if (by->layout->push)
        {
            if (pushDirty) pushOff = pushSlot(push, 128), pushDirty = false;
            const uint32_t d = drawSlot(p->vs.get(), firstInstance, 0, 0);
            if (curPush[0] != pushOff || curPush[1] != d)
            {
                put(S_GroupAt, (uint32_t)kPushGroup, g_pushGroup, pushOff, d);
                curPush[0] = pushOff, curPush[1] = d;
            }
        }
        if (vpDirty) put(S_Viewport, vp.x, vp.y, vp.width, vp.height, vp.minDepth, vp.maxDepth), vpDirty = false;
        if (scDirty) put(S_Scissor, (uint32_t)x0, (uint32_t)y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)), scDirty = false;
        if (stDirty && p->depthFormat != WGPUTextureFormat_Undefined) put(S_Stencil, stencil), stDirty = false;
        if (vbDirty)
        {
            for (uint32_t i = 0; i < 8; ++i)
                if (vb[i].b) syncHost(vb[i].b), put(S_Vertex, i, gpuOf(vb[i].b), vb[i].off, (uint64_t)(vb[i].b->size - vb[i].off));
            vbDirty = false;
        }
        if (indexed && ibDirty && ib) syncHost(ib), put(S_Index, gpuOf(ib), (uint32_t)ibFmt, ibOff, (uint64_t)(ib->size - ibOff)), ibDirty = false;
        return true;
    }

    void beginPass(const Cmd &c, size_t at)
    {
        endCompute();
        if (flight::full()) flush();
        // Point draws whose count the GPU wrote: {n, 1, first, 0} becomes {6, n, 0, first}, before the pass starts
        VkPipeline p = pipe[0];
        bool cut = false;      // (vkwCut inside)
        for (size_t k = at + 1; k < cb->cmds.size() && cb->cmds[k].op != Op::EndPass; ++k)
        {
            Cmd &d = cb->cmds[k];
            cut |= d.op == Op::Apart && d.n == 2;
            if (d.op == Op::BindPipeline && !d.compute) p = (VkPipeline)d.a;
            if (d.op != Op::DrawIndirect || !p || p->topology != VK_PRIMITIVE_TOPOLOGY_POINT_LIST || !p->vs || !p->vs->points) continue;
            const uint32_t init[4] = {6, 0, 0, 0};
            d.i[2] = (int32_t)g_indirectAt;
            VkBuffer src = (VkBuffer)d.a;
            syncHost(src);
            if (flight::counts()) flight::count(e(), nameOf(p), gpuOf(src), src->base + d.u[0], 4, src, d.u[0]);
            for (uint32_t q = 0; q < d.n; ++q, g_indirectAt += 16)
            {
                wgpuQueueWriteBuffer(queue(), g_indirect, g_indirectAt, init, 16);
                copyB(gpuOf(src), d.u[0] + (uint64_t)q * (uint32_t)d.i[0], g_indirect, g_indirectAt + 4, 4);
                if (caps.indirectFirst)
                    copyB(gpuOf(src), d.u[0] + (uint64_t)q * (uint32_t)d.i[0] + 8, g_indirect, g_indirectAt + 12, 4);
            }
        }
        auto *r = (VkRenderPass)c.a;
        auto *f = (VkFramebuffer)c.b;
        const VkClearValue *cv = (const VkClearValue *)(cb->payload.data() + c.data);
        auto clear = [&](uint32_t i) { return i < c.n ? cv[i] : VkClearValue{}; };
        std::vector<WGPURenderPassColorAttachment> ca(r->color.size());
        for (size_t i = 0; i < ca.size(); ++i)
        {
            ca[i].depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
            const uint32_t a = r->color[i].attachment;
            if (a == VK_ATTACHMENT_UNUSED) continue;
            const auto &ad = r->att[a];
            VkImageView v = f->views[a];
            v->img->touch();
            ca[i].view = v->get(true);
            ca[i].loadOp = ad.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? WGPULoadOp_Load : WGPULoadOp_Clear;
            ca[i].storeOp = ad.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
            if (ad.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)
            {
                const auto k = clear(a).color;
                if (formatInfo(v->img->format).integer) ca[i].clearValue = {(double)k.uint32[0], (double)k.uint32[1], (double)k.uint32[2], (double)k.uint32[3]};
                else ca[i].clearValue = {k.float32[0], k.float32[1], k.float32[2], k.float32[3]};
            }
            if (i < r->resolve.size() && r->resolve[i].attachment != VK_ATTACHMENT_UNUSED)
                ca[i].resolveTarget = f->views[r->resolve[i].attachment]->get(true), f->views[r->resolve[i].attachment]->img->touch();
        }
        WGPURenderPassDepthStencilAttachment da{};
        if (r->hasDepth)
        {
            const auto &ad = r->att[r->depth.attachment];
            VkImageView v = f->views[r->depth.attachment];
            const FormatInfo fi = formatInfo(v->img->format);
            const bool ro = r->depth.layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            v->img->touch();
            da.view = v->get(true);
            const auto k = clear(r->depth.attachment).depthStencil;
            if (fi.depth)
            {
                da.depthClearValue = ad.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? k.depth : 1.f;
                if (ro) da.depthReadOnly = true;
                else
                {
                    da.depthLoadOp = ad.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? WGPULoadOp_Load : WGPULoadOp_Clear;
                    da.depthStoreOp = ad.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
                }
            }
            if (fi.stencil)
            {
                da.stencilClearValue = k.stencil;
                if (ro) da.stencilReadOnly = true;
                else
                {
                    da.stencilLoadOp = ad.stencilLoadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? WGPULoadOp_Load : WGPULoadOp_Clear;
                    da.stencilStoreOp = ad.stencilStoreOp == VK_ATTACHMENT_STORE_OP_DONT_CARE ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
                }
            }
        }
        WGPURenderPassDescriptor d{};
        d.colorAttachmentCount = ca.size();
        d.colorAttachments = ca.data();
        if (r->hasDepth) d.depthStencilAttachment = &da;
        fbW = f->w, fbH = f->h;
        if (g_timing)
        {
            const double px = (double)f->w * f->h / 1048576.0;
            auto samplesOf = [&](uint32_t at) { return (double)std::max(1u, (uint32_t)f->views[at]->img->samples); };
            for (size_t i = 0; i < ca.size(); ++i)
                if (ca[i].view) passMb += px * samplesOf(r->color[i].attachment) * formatInfo(f->views[r->color[i].attachment]->img->format).bytes * ((ca[i].loadOp == WGPULoadOp_Load) + (ca[i].storeOp == WGPUStoreOp_Store));
            if (r->hasDepth) passMb += px * samplesOf(r->depth.attachment) * 4 * ((da.depthLoadOp == WGPULoadOp_Load) + (da.depthStoreOp == WGPUStoreOp_Store));
        }
        if (g_slowFrame) flush();
        if (g_slowFrame || cut)
        {
            for (auto &c : ca) if (c.view) c.storeOp = WGPUStoreOp_Store;     // (restartPass)
            if (da.depthStoreOp != WGPUStoreOp_Undefined) da.depthStoreOp = WGPUStoreOp_Store;
            if (da.stencilStoreOp != WGPUStoreOp_Undefined) da.stencilStoreOp = WGPUStoreOp_Store;
            passColor = ca, passDepth = da, passHasDepth = r->hasDepth;
        }
        openRender(d);
    }
    // The same pass again, on what it has drawn so far, as the next job.
    void restartPass()
    {
        endPass();
        flush();
        for (auto &c : passColor) c.loadOp = WGPULoadOp_Load;
        if (passDepth.depthLoadOp != WGPULoadOp_Undefined) passDepth.depthLoadOp = WGPULoadOp_Load;
        if (passDepth.stencilLoadOp != WGPULoadOp_Undefined) passDepth.stencilLoadOp = WGPULoadOp_Load;
        WGPURenderPassDescriptor d{};
        d.colorAttachmentCount = passColor.size(), d.colorAttachments = passColor.data();
        if (passHasDepth) d.depthStencilAttachment = &passDepth;
        openRender(d);
    }
    template <class F> void inBands(F draw)
    {
        const VkPipeline p = pipe[0];
        const int n = g_slowFrame && rp && p && p->fs && p->fs->name.rfind("sat_sky", 0) == 0 ? g_bands : 1;
        for (int k = 0; k < n; ++k)
        {
            if (k) restartPass();
            if (n > 1) bandTop = fbH * k / n, bandEnd = fbH * (k + 1) / n, scDirty = true;
            draw();
        }
        if (n > 1) bandTop = 0, bandEnd = ~0u, scDirty = true;
    }
    void endPass()
    {
        if (!rp) return;
        put(S_End);
        rp = false;
        resetPass();
    }

    // Whose memory it is, for the flight recorder: the name it was made under, else its size.
    static const char *whose(VmaAllocation a)
    {
        if (!flight::on()) return "";
        if (!a) return "?";
        if (!a->said) a->said = flight::kept(a->name.empty() ? "one of " + std::to_string((a->size + 1023) / 1024) + " KB" : a->name);
        return a->said;
    }
    void copyBuffer(VkBuffer s, VkBuffer d, const VkBufferCopy &r)
    {
        endCompute();
        const uint64_t n = (r.size + 3) & ~3ull;
        if (!n) return;
        const bool gpuSrc = !s->shadow || s->gpuWritten;
        if ((r.srcOffset | r.dstOffset) & 3) { logf(2, "a buffer copy at an unaligned offset was dropped"); return; }
        if (d->shadow && !gpuSrc) { memcpy(d->shadow + r.dstOffset, s->shadow + r.srcOffset, r.size); return; }
        if (d->shadow)
        {
            Readback *q = readback(d, r.dstOffset, r.size);
            flight::copied("read back", whose(d->alloc), n);
            copyB(gpuOf(s), s->base + r.srcOffset, q->map, 0, n);
            return;
        }
        flight::copied("copy to", whose(d->alloc), n);
        if (gpuSrc) { copyB(gpuOf(s), s->base + r.srcOffset, gpuOf(d), d->base + r.dstOffset, n); return; }
        if (!any && g_newReadbacks.empty() && n > (4u << 20)) { putBuffer(gpuOf(d), d->base + r.dstOffset, s->shadow + r.srcOffset, n); return; }
        const uint64_t at = stage(s->shadow + r.srcOffset, n);
        copyB(g_stage, at, gpuOf(d), d->base + r.dstOffset, n);
    }
    static WGPUTexelCopyTextureInfo texel(VkImage m, const VkImageSubresourceLayers &s, const VkOffset3D &o)
    {
        WGPUTexelCopyTextureInfo t{};
        t.texture = m->tex;
        t.mipLevel = s.mipLevel;
        t.origin = {(uint32_t)o.x, (uint32_t)o.y, m->is3D ? (uint32_t)o.z : s.baseArrayLayer};
        t.aspect = WGPUTextureAspect_All;
        return t;
    }
    void copyBufferToImage(VkBuffer s, VkImage m, const VkBufferImageCopy &r)
    {
        const FormatInfo fi = formatInfo(m->format);
        const uint32_t rowTexels = r.bufferRowLength ? r.bufferRowLength : r.imageExtent.width;
        const uint32_t rowsT = r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height;
        WGPUTexelCopyBufferLayout l{};
        l.bytesPerRow = (rowTexels + fi.block - 1) / fi.block * fi.bytes;
        l.rowsPerImage = (rowsT + fi.block - 1) / fi.block;
        WGPUExtent3D ex{(r.imageExtent.width + fi.block - 1) / fi.block * fi.block, (r.imageExtent.height + fi.block - 1) / fi.block * fi.block,
                        m->is3D ? r.imageExtent.depth : r.imageSubresource.layerCount};
        WGPUTexelCopyTextureInfo t = texel(m, r.imageSubresource, r.imageOffset);
        m->touch();
        const uint64_t need = (uint64_t)l.bytesPerRow * l.rowsPerImage * ex.depthOrArrayLayers;
        if (m->shrink)      // box-filtered down to the size the texture was given
        {
            if (!s->shadow || r.imageOffset.x || r.imageOffset.y || t.mipLevel >= m->mips) { logf(1, "an upload to a shrunk texture was skipped"); return; }
            const uint32_t k = 1u << m->shrink, W = ex.width >> m->shrink, H = ex.height >> m->shrink, C = fi.bytes;
            std::vector<uint8_t> px((size_t)W * H * C);
            const uint8_t *src = s->shadow + r.bufferOffset;
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x)
                    for (uint32_t c = 0; c < C; ++c)
                    {
                        uint32_t sum = k * k / 2;
                        for (uint32_t j = 0; j < k; ++j)
                            for (uint32_t i = 0; i < k; ++i) sum += src[(size_t)(y * k + j) * l.bytesPerRow + (x * k + i) * C + c];
                        px[((size_t)y * W + x) * C + c] = (uint8_t)(sum / (k * k));
                    }
            flush();
            WGPUTexelCopyBufferLayout sl{};
            sl.bytesPerRow = W * C, sl.rowsPerImage = H;
            const WGPUExtent3D se{W, H, 1};
            putTexture(t, px.data(), px.size(), sl, se, fi.block);
            return;
        }
        if (s->shadow && !s->gpuWritten)
        {
            flush();
            const uint64_t have = s->size - std::min<uint64_t>(s->size, r.bufferOffset);
            putTexture(t, s->shadow + r.bufferOffset, std::min(need, have), l, ex, fi.block);
            return;
        }
        endCompute();
        WGPUTexelCopyBufferInfo b{};
        b.buffer = gpuOf(s);
        b.layout = l;
        b.layout.offset = r.bufferOffset;
        flight::copied("copy to image", whose(m->alloc), need);
        if (l.bytesPerRow % 256 == 0) { wgpuCommandEncoderCopyBufferToTexture(e(), &b, &t, &ex); return; }
        const WGPUExtent3D row{ex.width, fi.block, 1};      // one row at a time: a lone row needs no padding
        b.layout.bytesPerRow = (l.bytesPerRow + 255) & ~255u;
        b.layout.rowsPerImage = 1;
        const uint32_t oy = t.origin.y, oz = t.origin.z;
        for (uint32_t z = 0; z < ex.depthOrArrayLayers; ++z)
            for (uint32_t y = 0; y < ex.height / fi.block; ++y)
            {
                t.origin.y = oy + y * fi.block, t.origin.z = oz + z;
                b.layout.offset = r.bufferOffset + (uint64_t)l.bytesPerRow * (y + (uint64_t)z * l.rowsPerImage);
                wgpuCommandEncoderCopyBufferToTexture(e(), &b, &t, &row);
            }
    }
    void copyImageToBuffer(VkImage m, VkBuffer d, const VkBufferImageCopy &r)
    {
        flight::note("(image read back)", r.imageExtent.width * r.imageExtent.height);
        endCompute();
        const FormatInfo fi = formatInfo(m->format);
        const uint32_t w = r.imageExtent.width, h = r.imageExtent.height, z = m->is3D ? r.imageExtent.depth : r.imageSubresource.layerCount;
        const uint32_t rowBytes = w * fi.bytes, pitch = (rowBytes + 255) & ~255u;
        WGPUTexelCopyTextureInfo t = texel(m, r.imageSubresource, r.imageOffset);
        WGPUTexelCopyBufferInfo b{};
        b.layout.bytesPerRow = pitch;
        b.layout.rowsPerImage = h;
        const WGPUExtent3D ex{w, h, z};
        if (d->shadow)
        {
            Readback *q = readback(d, r.bufferOffset, (uint64_t)pitch * h * z);
            q->rowBytes = rowBytes, q->pitch = pitch, q->rows = h * z;
            b.buffer = q->map;
            wgpuCommandEncoderCopyTextureToBuffer(e(), &t, &b, &ex);
            return;
        }
        b.buffer = gpuOf(d);
        if (pitch == rowBytes) { b.layout.offset = r.bufferOffset; wgpuCommandEncoderCopyTextureToBuffer(e(), &t, &b, &ex); return; }
        const WGPUExtent3D row{w, 1, 1};
        const uint32_t oy = t.origin.y, oz = t.origin.z;
        for (uint32_t k = 0; k < z; ++k)
            for (uint32_t y = 0; y < h; ++y)
            {
                t.origin.y = oy + y, t.origin.z = oz + k;
                b.layout.offset = r.bufferOffset + (uint64_t)rowBytes * (y + (uint64_t)k * h);
                b.layout.rowsPerImage = 1;
                wgpuCommandEncoderCopyTextureToBuffer(e(), &t, &b, &row);
            }
    }
    void blit(VkImage s, VkImage d, const VkImageBlit &r, bool linear)
    {
        flight::note("(blit)", 1);
        endCompute();
        const FormatInfo si = formatInfo(s->format), di = formatInfo(d->format);
        const auto mip = [](uint32_t v, uint32_t l) { return std::max(1u, v >> l); };
        const float sw = (float)mip(s->w, r.srcSubresource.mipLevel), sh = (float)mip(s->h, r.srcSubresource.mipLevel), sd = (float)mip(s->d, r.srcSubresource.mipLevel);
        const uint32_t dw = mip(d->w, r.dstSubresource.mipLevel), dh = mip(d->h, r.dstSubresource.mipLevel);
        if (!di.renderable) { logf(2, "blit into format %d", (int)d->format); return; }
        if (r.dstSubresource.mipLevel >= d->mips || r.srcSubresource.mipLevel >= s->mips) return;
        d->touch();
        const bool vol = s->is3D;
        const uint32_t slices = d->is3D ? (uint32_t)std::abs(r.dstOffsets[1].z - r.dstOffsets[0].z) : r.dstSubresource.layerCount;
        for (uint32_t k = 0; k < slices; ++k)
        {
            struct { float o[4], s[4]; } u{};
            u.o[0] = (float)r.srcOffsets[0].x / sw, u.o[1] = (float)r.srcOffsets[0].y / sh;
            u.s[0] = (float)(r.srcOffsets[1].x - r.srcOffsets[0].x) / sw, u.s[1] = (float)(r.srcOffsets[1].y - r.srcOffsets[0].y) / sh;
            u.o[2] = ((float)r.srcOffsets[0].z + ((float)k + 0.5f) / (float)slices * (float)(r.srcOffsets[1].z - r.srcOffsets[0].z)) / sd;
            const uint32_t off = pushSlot(&u, sizeof u);
            WGPUTextureViewDescriptor vd{};
            vd.dimension = vol ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
            vd.baseMipLevel = r.srcSubresource.mipLevel, vd.mipLevelCount = 1;
            vd.baseArrayLayer = vol ? 0 : r.srcSubresource.baseArrayLayer + std::min(k, r.srcSubresource.layerCount - 1), vd.arrayLayerCount = 1;
            vd.format = s->own ? s->wf : WGPUTextureFormat_Undefined;      // (the canvas has no sRGB format of its own)
            WGPUTextureView sv_ = wgpuTextureCreateView(s->tex, &vd);
            vd.dimension = d->is3D ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
            vd.baseMipLevel = r.dstSubresource.mipLevel;
            vd.baseArrayLayer = d->is3D ? 0 : r.dstSubresource.baseArrayLayer + k;
            vd.format = d->own ? d->wf : WGPUTextureFormat_Undefined;
            WGPUTextureView dv = wgpuTextureCreateView(d->tex, &vd);
            const int kind = vol ? 1 : si.filter ? 0 : 2;
            WGPURenderPipeline pipe_ = blitPipe(d->wf, kind);
            WGPUBindGroupEntry es[3]{};
            es[0].binding = 0, es[0].buffer = g_push, es[0].size = 32;
            es[1].binding = 1, es[1].textureView = sv_;
            es[2].binding = 2, es[2].sampler = B.smp[linear && si.filter];
            WGPUBindGroupDescriptor bd{};
            bd.layout = B.bgl[kind], bd.entryCount = 3, bd.entries = es;
            WGPUBindGroup bg = wgpuDeviceCreateBindGroup(dev(), &bd);
            WGPURenderPassColorAttachment ca{};
            ca.view = dv;
            ca.depthSlice = d->is3D ? (uint32_t)std::min(r.dstOffsets[0].z, r.dstOffsets[1].z) + k : WGPU_DEPTH_SLICE_UNDEFINED;
            const uint32_t x0 = (uint32_t)std::min(r.dstOffsets[0].x, r.dstOffsets[1].x), y0 = (uint32_t)std::min(r.dstOffsets[0].y, r.dstOffsets[1].y);
            const uint32_t w = (uint32_t)std::abs(r.dstOffsets[1].x - r.dstOffsets[0].x), h = (uint32_t)std::abs(r.dstOffsets[1].y - r.dstOffsets[0].y);
            ca.loadOp = w == dw && h == dh ? WGPULoadOp_Clear : WGPULoadOp_Load, ca.storeOp = WGPUStoreOp_Store;
            WGPURenderPassDescriptor pd{};
            pd.colorAttachmentCount = 1, pd.colorAttachments = &ca;
            WGPURenderPassEncoder q = wgpuCommandEncoderBeginRenderPass(e(), &pd);
            wgpuRenderPassEncoderSetPipeline(q, pipe_);
            wgpuRenderPassEncoderSetBindGroup(q, 0, bg, 1, &off);
            const float kx = (float)std::max(1u, (d->w >> d->shrink) >> r.dstSubresource.mipLevel) / (float)dw;
            const float ky = (float)std::max(1u, (d->h >> d->shrink) >> r.dstSubresource.mipLevel) / (float)dh;
            wgpuRenderPassEncoderSetViewport(q, (float)x0 * kx, (float)y0 * ky, (float)w * kx, (float)h * ky, 0.f, 1.f);
            wgpuRenderPassEncoderDraw(q, 3, 1, 0, 0);
            wgpuRenderPassEncoderEnd(q);
            wgpuRenderPassEncoderRelease(q);
            wgpuBindGroupRelease(bg);
            wgpuTextureViewRelease(sv_);
            wgpuTextureViewRelease(dv);
        }
    }
    void clearColor(VkImage m, const VkClearColorValue &v, const VkImageSubresourceRange &r)
    {
        const bool zero = !(v.uint32[0] | v.uint32[1] | v.uint32[2] | v.uint32[3]);
        if (zero && m->fresh) return;
        endCompute();
        m->touch();
        const FormatInfo fi = formatInfo(m->format);
        const uint32_t mips = r.levelCount == VK_REMAINING_MIP_LEVELS ? m->mips - r.baseMipLevel : r.levelCount;
        const uint32_t layers = r.layerCount == VK_REMAINING_ARRAY_LAYERS ? m->layers - r.baseArrayLayer : r.layerCount;
        for (uint32_t l = r.baseMipLevel; l < r.baseMipLevel + mips; ++l)
            for (uint32_t k = 0; k < (m->is3D ? std::max(1u, m->d >> l) : layers); ++k)
            {
                WGPUTextureViewDescriptor vd{};
                vd.dimension = m->is3D ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
                vd.baseMipLevel = l, vd.mipLevelCount = 1;
                vd.baseArrayLayer = m->is3D ? 0 : r.baseArrayLayer + k, vd.arrayLayerCount = 1;
                WGPUTextureView view = wgpuTextureCreateView(m->tex, &vd);
                WGPURenderPassColorAttachment ca{};
                ca.view = view;
                ca.depthSlice = m->is3D ? k : WGPU_DEPTH_SLICE_UNDEFINED;
                ca.loadOp = WGPULoadOp_Clear, ca.storeOp = WGPUStoreOp_Store;
                if (fi.integer) ca.clearValue = {(double)v.uint32[0], (double)v.uint32[1], (double)v.uint32[2], (double)v.uint32[3]};
                else ca.clearValue = {v.float32[0], v.float32[1], v.float32[2], v.float32[3]};
                WGPURenderPassDescriptor pd{};
                pd.colorAttachmentCount = 1, pd.colorAttachments = &ca;
                WGPURenderPassEncoder q = wgpuCommandEncoderBeginRenderPass(e(), &pd);
                wgpuRenderPassEncoderEnd(q);
                wgpuRenderPassEncoderRelease(q);
                wgpuTextureViewRelease(view);
            }
    }

    void run(VkCommandBuffer c)
    {
        cb = c;
        pipe[0] = pipe[1] = nullptr;
        memset(sets, 0, sizeof sets);
        pushDirty = true;
        for (size_t k = 0; k < c->cmds.size(); ++k)
        {
            Cmd &d = c->cmds[k];
            const uint8_t *data = c->payload.data() + d.data;
            switch (d.op)
            {
            case Op::BeginPass: beginPass(d, k); break;
            case Op::EndPass: endPass(); traced("pass up to", pipe[0] && pipe[0]->fs ? pipe[0]->fs->name.c_str() : "-"); break;
            case Op::BindPipeline: pipe[d.compute] = (VkPipeline)d.a; break;
            case Op::BindSet: if (d.n < 4) sets[d.compute][d.n] = (VkDescriptorSet)d.a; break;
            case Op::Push: memcpy(push + d.u[0], data, d.n); pushDirty = true; break;
            case Op::Viewport: vp = {d.f[0], d.f[1], d.f[2], d.f[3], d.f[4], d.f[5]}; vpDirty = true; break;
            case Op::Scissor: sc = {{d.i[0], d.i[1]}, {(uint32_t)d.i[2], (uint32_t)d.i[3]}}; scDirty = true; break;
            case Op::StencilRef: stencil = d.n; stDirty = true; break;
            case Op::DepthBias: bias[0] = d.f[0], bias[1] = d.f[1], bias[2] = d.f[2]; break;
            case Op::BindVertex: if (d.n < 8) vb[d.n].b = (VkBuffer)d.a, vb[d.n].off = d.u[0]; vbDirty = true; break;
            case Op::BindIndex: ib = (VkBuffer)d.a, ibOff = d.u[0], ibFmt = d.n ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16; ibDirty = true; break;
            case Op::Draw:
            {
                const uint32_t vc = (uint32_t)d.i[0], ic = (uint32_t)d.i[1], fv = (uint32_t)d.i[2], fi = (uint32_t)d.i[3];
                if (vc && ic) inBands([&] {
                    if (!beginDraw(fi, false)) return;
                    flight::note(nameOf(pipe[0]), vc * ic);
                    if (pipe[0]->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST && pipe[0]->vs->points) put(S_Draw, 6u, vc, 0u, fv);
                    else put(S_Draw, vc, ic, fv, fi);
                });
                break;
            }
            case Op::DrawIndexed:
                if (d.i[0] && d.i[1] && beginDraw((uint32_t)d.i[4], true))
                    flight::note(nameOf(pipe[0]), (uint32_t)d.i[0] * (uint32_t)d.i[1]), put(S_DrawIndexed, (uint32_t)d.i[0], (uint32_t)d.i[1], (uint32_t)d.i[2], d.i[3], (uint32_t)d.i[4]);
                break;
            case Op::DrawIndirect:
                inBands([&] {
                    if (!beginDraw(0, false)) return;
                    flight::note(nameOf(pipe[0]), ~0u);
                    const bool pts = pipe[0]->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST && pipe[0]->vs->points;
                    for (uint32_t q = 0; q < d.n; ++q)
                        if (pts) put(S_DrawInd, g_indirect, (uint64_t)(uint32_t)d.i[2] + 16ull * q);
                        else syncHost((VkBuffer)d.a), put(S_DrawInd, gpuOf((VkBuffer)d.a), d.u[0] + (uint64_t)q * (uint32_t)d.i[0]);
                });
                break;
            case Op::Apart:
                if (d.n < 2) apart = d.n != 0;
                else if (rp) restartPass();
                else
                {
                    if (d.n == 3 && g_queued) put(S_Open), any = true;
                    flush();
                }
                break;
            case Op::Dispatch:
                if (apart) flush();
                if (d.i[0] && d.i[1] && d.i[2] && beginDispatch((uint32_t)d.i[0], (uint32_t)d.i[1], (uint32_t)d.i[2], nullptr, 0, d.i + 3))
                {
                    put(S_Dispatch, (uint32_t)d.i[0], (uint32_t)d.i[1], (uint32_t)d.i[2]);
                    wroteCounts();
                    traced("dispatch", pipe[1]->cs->name.c_str());
                }
                if (apart) flush();
                break;
            case Op::DispatchIndirect:
                syncHost((VkBuffer)d.a);
            {
                VkBuffer args = (VkBuffer)d.a;
                // WebGPU: a dispatch may not write the buffer its own size comes from (the occlusion queue's header):
                // the size is copied aside first.
                WGPUBuffer from = gpuOf(args);
                uint64_t at = d.u[0];
                if (flight::counts() && pipe[1])
                {
                    endCompute();
                    flight::count(e(), pipe[1]->cs->name.c_str(), from, args->base + at, 12, args, at);
                    if (flight::per() == 1) flush();      // (read back even if this very pass never ends)
                    if (const auto *k = flight::known(args, at))
                    {
                        const auto n = k->v;
                        if (n[0] && n[1] && n[2] && beginDispatch(n[0], n[1], n[2], nullptr, 0)) put(S_Dispatch, n[0], n[1], n[2]);
                        wroteCounts();
                        break;
                    }
                }
                if (pipe[1] && writes(1, args))
                {
                    endCompute();
                    copyB(from, args->base + at, g_indirect, g_indirectAt, 12);
                    from = g_indirect, at = g_indirectAt, g_indirectAt += 16;
                }
                if (beginDispatch(1, 1, 1, args, d.u[0]))
                {
                    put(S_DispatchInd, from, at);
                    wroteCounts();
                    traced("indirect", pipe[1]->cs->name.c_str());
                }
                break;
            }
            case Op::CopyBuffer:
                for (uint32_t q = 0; q < d.n; ++q) copyBuffer((VkBuffer)d.a, (VkBuffer)d.b, ((const VkBufferCopy *)data)[q]);
                break;
            case Op::CopyBufferToImage:
                for (uint32_t q = 0; q < d.n; ++q) copyBufferToImage((VkBuffer)d.a, (VkImage)d.b, ((const VkBufferImageCopy *)data)[q]);
                break;
            case Op::CopyImageToBuffer:
                for (uint32_t q = 0; q < d.n; ++q) copyImageToBuffer((VkImage)d.a, (VkBuffer)d.b, ((const VkBufferImageCopy *)data)[q]);
                break;
            case Op::CopyImage:
                endCompute();
                for (uint32_t q = 0; q < d.n; ++q)
                {
                    const VkImageCopy &r = ((const VkImageCopy *)data)[q];
                    auto s = texel((VkImage)d.a, r.srcSubresource, r.srcOffset), t = texel((VkImage)d.b, r.dstSubresource, r.dstOffset);
                    const WGPUExtent3D ex{r.extent.width, r.extent.height, ((VkImage)d.a)->is3D ? r.extent.depth : r.srcSubresource.layerCount};
                    ((VkImage)d.b)->touch();
                    flight::copied("copy to image", whose(((VkImage)d.b)->alloc), (uint64_t)ex.width * ex.height * ex.depthOrArrayLayers * formatInfo(((VkImage)d.b)->format).bytes);
                    wgpuCommandEncoderCopyTextureToTexture(e(), &s, &t, &ex);
                }
                break;
            case Op::Blit:
                for (uint32_t q = 0; q < d.n; ++q) blit((VkImage)d.a, (VkImage)d.b, ((const VkImageBlit *)data)[q], d.i[0]);
                break;
            case Op::ClearColor:
            {
                VkClearColorValue v;
                memcpy(&v, d.f, sizeof v);
                for (uint32_t q = 0; q < d.n; ++q) clearColor((VkImage)d.a, v, ((const VkImageSubresourceRange *)data)[q]);
                break;
            }
            case Op::Fill:
            {
                auto *b = (VkBuffer)d.a;
                uint64_t off = d.u[0], n = d.u[1] == VK_WHOLE_SIZE ? b->size - off : std::min(d.u[1], b->size - off);
                n = (n + 3) & ~3ull;
                if (b->shadow && !b->gpu) { for (uint64_t q = 0; q + 4 <= n; q += 4) memcpy(b->shadow + off + q, &d.n, 4); break; }
                endCompute();
                flight::copied("clear", whose(b->alloc), n);
                if (d.n == 0) { put(S_ClearB, gpuOf(b), b->base + off, n), any = true; break; }
                static std::vector<uint32_t> pat;
                pat.assign(std::min<uint64_t>(n, 65536) / 4, d.n);
                const uint64_t at = stage(pat.data(), pat.size() * 4);
                for (uint64_t q = 0; q < n; q += 65536) copyB(g_stage, at, gpuOf(b), b->base + off + q, std::min<uint64_t>(65536, n - q));
                break;
            }
            case Op::Stamp:
            {
                auto *p = (VkQueryPool)d.a;
                if (!p->set) break;
                if (!rp) openCompute();
                put(S_Stamp, p->set, d.n);
                if (p->lo == ~0u) g_stamped.push_back(p);
                p->lo = std::min(p->lo, d.n), p->hi = std::max(p->hi, d.n + 1);
                break;
            }
            case Op::Update:
            {
                endCompute();
                if (flight::hang() & 4) flight::g_written[(VkBuffer)d.a] = flight::g_open;
                const uint64_t at = stage(data, d.n);
                flight::copied("copy to", whose(((VkBuffer)d.a)->alloc), d.n);
                copyB(g_stage, at, gpuOf((VkBuffer)d.a), ((VkBuffer)d.a)->base + d.u[0], (d.n + 3) & ~3u);
                break;
            }
            }
        }
    }
};

static double g_submitAt[64], g_doneAt, g_busyMs, g_frameBusyMs;   // (vkw_gpu_ms: a GPU without timers, a phone's)
// A phone's frames (vkAcquireNextImageKHR, vkQueueSubmit): what one takes the GPU and the app, eased, to start the next in time.
static double g_gpuEst, g_cpuEst, g_encodeEst, g_frameAt;
static bool g_gate;
static void onDone(WGPUQueueWorkDoneStatus, WGPUStringView, void *ud, void *)
{
    const uint64_t s = (uint64_t)(uintptr_t)ud;
    doneSerial = std::max(doneSerial, s);
    // The time the GPU had this submit alone: from its handing over, or from the end of the one before.
    const double now = emscripten_get_now();
    g_busyMs += std::max(0.0, now - std::max(g_submitAt[s % 64], g_doneAt));
    g_doneAt = now;
    vkw_wake(doneSerial >= submitSerial);
}
// ms since the last call that handing the frames over took of this thread (no waits), of it in the browser's calls, and how many such calls (traced pages).
static double g_handMs;
extern "C" void vkw_handing(double *o) { o[0] = g_handMs, o[1] = g_playMs, o[2] = g_plays, g_handMs = g_playMs = 0, g_plays = 0; }
extern "C" double vkw_gpu_ms() { return g_frameBusyMs; }
// For a phone's report (SatelliteSim::phoneReport): ms since the last call that this thread waited for the GPU and that it gave
// the page; then MB of graphics memory, of the program's, and of the page's own.
EM_JS(double, vkw_page_mb, (), { return (performance.memory?.usedJSHeapSize || 0) / 1048576 + (Module.webFiles ? Module.webFiles.held() / 1048576 : 0); });
extern "C" void vkw_report(double *o)
{
    o[0] = g_waitedMs, g_waitedMs = 0;
    o[1] = vkw_suspended_ms();
    o[2] = vkw_gpu_mb(), o[3] = (double)(uintptr_t)sbrk(0) / 1048576, o[4] = vkw_page_mb();
}
EM_JS(void, vkw_waiting, (int left, int all), { if (Module.vkwWaiting) Module.vkwWaiting(left, all); });
// Every pipeline these commands use that does not exist yet: started together, then waited for.
static bool warmUp(uint32_t n, const VkCommandBuffer *cbs)     // whether any had to be made
{
    if (!vkw_can_suspend()) return false;
    pipelinesAsync = true;
    const double t0 = emscripten_get_now();
    std::set<VkPipeline> need;
    static std::set<std::string> used;      // traced, for web/tools/warm_list.py
    auto use = [&](VkPipeline p) {
        static std::set<VkPipeline> seen;       // (its name and state are long strings: not for every draw of every frame)
        if (!vkw_trace() || !p || !seen.insert(p).second) return;
        std::string s = pipelineName(p) + " " + stateText(p);
        if (used.insert(s).second) logf(0, "first use: %s", s.c_str());
    };
    for (uint32_t i = 0; i < n; ++i)
    {
        VkPipeline pipe[2]{};
        float bias[3]{};
        for (const Cmd &d : cbs[i]->cmds)
            switch (d.op)
            {
            case Op::BindPipeline: pipe[d.compute] = (VkPipeline)d.a; break;
            case Op::DepthBias: memcpy(bias, d.f, sizeof bias); break;
            case Op::Dispatch: case Op::DispatchIndirect:
                use(pipe[1]);
                if (pipe[1] && !Encoder::softSkips(pipe[1]) && prepare(pipe[1]) && stillMade(pipe[1])) need.insert(pipe[1]);
                break;
            case Op::Draw: case Op::DrawIndexed: case Op::DrawIndirect:
            {
                VkPipeline p = pipe[0], q = p ? standIn(p) : nullptr;
                if (q) p = q;
                use(p);
                if (p && prepare(p) && !Encoder::variant(p, bias) && stillMade(p)) need.insert(p);
                break;
            }
            default: break;
            }
    }
    pipelinesAsync = false;
    startQueued();
    if (need.empty()) return false;
    const size_t made = need.size();
    for (;;)
    {
        int left = 0;
        for (VkPipeline p : need) left += stillMade(p);
        vkw_waiting(left, (int)made);       // the page says so once it has lasted a second
        if (!left) break;
        vkw_sleep(50);
    }
    if (vkw_trace()) logf(0, "%d pipelines made in %.0f ms", (int)made, emscripten_get_now() - t0);
    return true;
}
static void borrowCanvas(uint32_t n, const VkCommandBuffer *cbs);
static uint32_t g_oldNext = ~0u;
extern "C" void vkw_old(const char *names) { g_oldNext = oldNames(names), vkwOldClock = (g_oldNext & kOldClock) != 0; }      // from the next frame on
static void submit(uint32_t n, const VkCommandBuffer *cbs)
{
    runLater();
    if (static bool begun = false; !begun)
    {
        begun = true;
        double *slept, *woke;
        vkw_thread_at(&slept, &woke);
        vkw_stream_init(dev(), queue(), &flight::g_rows[0][0], &flight::g_rowN, flight::kRows, slept, woke, vkw_trace() != 0);
    }
    if (const uint32_t w = g_oldNext; w != ~0u) oldWays() = w, g_oldNext = ~0u;
    vkw_news(!(oldWays() & kOldNews));
    const bool made = warmUp(n, cbs);
    static const bool always = getenv("VKWGPU_SLOW") != nullptr;      // (a test: every frame as a slow one)
    g_slowFrame = light() && (made || always || g_frameBusyMs > 200);
    g_bands = made ? 6 : std::clamp((int)(g_frameBusyMs / 100), 2, 8);
    g_firstSubmitAt = 0, g_turns = g_standAt = 0;
    if (light() && !g_slowFrame && !g_timing && vkw_trace() < 2) borrowCanvas(n, cbs);     // (timed: it waits after every pass)
    uint64_t draws = 0, staging = 0, points = 0;
    for (uint32_t i = 0; i < n; ++i) draws += cbs[i]->draws, staging += cbs[i]->staging, points += cbs[i]->points;
    nextRing();
    const WGPUBuffer oldPush = g_push;
    ensure(g_push, g_pushCap, (draws + 2) * kPushSlot * 2, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst, 1u << 20);
    ensure(g_stage, g_stageCap, staging + 65536, WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst, 4u << 20);
    ensure(g_indirect, g_indirectCap, points * 16 + 256, WGPUBufferUsage_Indirect | WGPUBufferUsage_CopyDst, 4096);
    if (g_push != oldPush || !g_pushGroup)
    {
        if (g_pushGroup) wgpuBindGroupRelease(g_pushGroup);
        WGPUBindGroupEntry e[2]{};
        for (int i = 0; i < 2; ++i) e[i].binding = (uint32_t)i, e[i].buffer = g_push, e[i].size = kPushSlot;
        WGPUBindGroupDescriptor d{};
        d.layout = pushLayout(), d.entryCount = 2, d.entries = e;
        g_pushGroup = wgpuDeviceCreateBindGroup(dev(), &d);
    }
    g_pushNew.bytes.clear(), g_stageNew.bytes.clear();
    g_pushAt = kPushSlot, g_stageAt = 0, g_indirectAt = 0;     // slot 0 stays for shaders without a draw block

    Encoder en;
    if (g_timing) en.timeEmpty("(what was queued before the frame)"), en.timeEmpty("(an empty submit)"), en.timeReference();
    if ((flight::hang() & 1) && flight::on()) encodeReference(en.e(), 1), flight::note("(one small group)", 1), en.flush();
    for (uint32_t i = 0; i < n; ++i) en.run(cbs[i]);
    en.endCompute();
    for (VkBuffer b : en.hostWritten)
    {
        Readback *q = readback(b, 0, b->size);
        q->merge = true;
        en.copyB(gpuOf(b), 0, q->map, 0, b->size);
    }
    for (VkQueryPool p : g_stamped)
    {
        auto *s = new Stamps{nullptr, 0, p, p->lo, p->hi - p->lo};
        if (p->set)
        {
            s->map = mapBuffer(s->n * 8, s->cls);
            wgpuCommandEncoderResolveQuerySet(en.e(), p->set, s->lo, s->n, p->resolve, 0);
            wgpuCommandEncoderCopyBufferToBuffer(en.e(), p->resolve, 0, s->map, 0, s->n * 8);
            g_newStamps.push_back(s);
        }
        else delete s;
        p->lo = ~0u, p->hi = 0;
    }
    g_stamped.clear();
    en.flush(), settle();
    ++submitSerial;
    for (Stamps *s : g_newStamps)
    {
        WGPUBufferMapCallbackInfo ci{};
        ci.mode = WGPUCallbackMode_AllowSpontaneous, ci.callback = onStamps, ci.userdata1 = s;
        wgpuBufferMapAsync(s->map, WGPUMapMode_Read, 0, s->n * 8, ci);
    }
    g_newStamps.clear();
    for (Readback *r : g_newReadbacks)
    {
        WGPUBufferMapCallbackInfo ci{};
        ci.mode = WGPUCallbackMode_AllowSpontaneous;
        ci.callback = onMapped;
        ci.userdata1 = r;
        ++readbacksPending;
        wgpuBufferMapAsync(r->map, WGPUMapMode_Read, 0, (r->size + 3) & ~3ull, ci);
    }
    g_newReadbacks.clear();
    WGPUQueueWorkDoneCallbackInfo wi{};
    wi.mode = WGPUCallbackMode_AllowSpontaneous;
    wi.callback = onDone;
    wi.userdata1 = (void *)(uintptr_t)submitSerial;
    g_submitAt[submitSerial % 64] = g_firstSubmitAt > 0 ? g_firstSubmitAt : emscripten_get_now();
    wgpuQueueOnSubmittedWorkDone(queue(), wi);
}
void frameTaken()
{
    flight::frameEnds();
    g_frameBusyMs = g_busyMs, g_busyMs = 0;
    if (g_frameBusyMs > 0) g_gpuEst = g_gpuEst > 0 ? std::min(0.5 * (g_gpuEst + g_frameBusyMs), 1.5 * g_frameBusyMs) : g_frameBusyMs;
}
// How long to let the frame before run on before this one is begun: until it is about as far from its end as this one takes
// to record. A tenth of its time is left as a margin, so a GPU that gets faster is noticed (its end is seen only while
// this thread waits).
static double holdMs()
{
    if (doneSerial >= submitSerial || g_gpuEst <= 0) return 0;
    return g_submitAt[submitSerial % 64] + 0.9 * g_gpuEst - g_cpuEst - g_encodeEst - 2 - emscripten_get_now();
}
} // namespace vkw

// ------------------------------------------------------------------------------------------------ recording
extern "C" {
VkResult vkCreateCommandPool(VkDevice, const VkCommandPoolCreateInfo *, const VkAllocationCallbacks *, VkCommandPool *o) { *o = new VkCommandPool_T; return VK_SUCCESS; }
void vkDestroyCommandPool(VkDevice, VkCommandPool p, const VkAllocationCallbacks *)
{
    if (!p) return;
    for (auto *c : p->bufs) delete c;
    delete p;
}
VkResult vkAllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *o)
{
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) ai->commandPool->bufs.push_back(o[i] = new VkCommandBuffer_T);
    return VK_SUCCESS;
}
void vkFreeCommandBuffers(VkDevice, VkCommandPool p, uint32_t n, const VkCommandBuffer *c)
{
    for (uint32_t i = 0; i < n; ++i) p->bufs.erase(std::remove(p->bufs.begin(), p->bufs.end(), c[i]), p->bufs.end()), delete c[i];
}
VkResult vkBeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo *) { c->reset(); return VK_SUCCESS; }
VkResult vkEndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
VkResult vkResetCommandBuffer(VkCommandBuffer c, VkCommandBufferResetFlags) { c->reset(); return VK_SUCCESS; }

void vkCmdBeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo *b, VkSubpassContents)
{
    const size_t at = c->put(b->pClearValues, b->clearValueCount);
    Cmd &d = c->add(Op::BeginPass);
    d.a = b->renderPass, d.b = b->framebuffer, d.data = at, d.n = b->clearValueCount;
}
void vkCmdEndRenderPass(VkCommandBuffer c) { c->add(Op::EndPass); }
void vkCmdBindPipeline(VkCommandBuffer c, VkPipelineBindPoint bp, VkPipeline p) { Cmd &d = c->add(Op::BindPipeline); d.compute = bp == VK_PIPELINE_BIND_POINT_COMPUTE, d.a = p; }
void vkCmdBindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint bp, VkPipelineLayout, uint32_t first, uint32_t n, const VkDescriptorSet *s, uint32_t, const uint32_t *)
{
    for (uint32_t i = 0; i < n; ++i) { Cmd &d = c->add(Op::BindSet); d.compute = bp == VK_PIPELINE_BIND_POINT_COMPUTE, d.a = s[i], d.n = first + i; }
}
void vkCmdPushConstants(VkCommandBuffer c, VkPipelineLayout, VkShaderStageFlags, uint32_t off, uint32_t n, const void *v)
{
    if (off + n > kPushBytes) return;
    const size_t at = c->put((const uint8_t *)v, n);
    Cmd &d = c->add(Op::Push);
    d.u[0] = off, d.n = n, d.data = at;
}
void vkCmdSetViewport(VkCommandBuffer c, uint32_t, uint32_t, const VkViewport *v) { Cmd &d = c->add(Op::Viewport); memcpy(d.f, v, sizeof *v); }
void vkCmdSetScissor(VkCommandBuffer c, uint32_t, uint32_t, const VkRect2D *r) { Cmd &d = c->add(Op::Scissor); memcpy(d.i, r, sizeof *r); }
void vkCmdSetStencilReference(VkCommandBuffer c, VkStencilFaceFlags, uint32_t v) { c->add(Op::StencilRef).n = v; }
void vkCmdSetLineWidth(VkCommandBuffer, float) {}
void vkCmdSetDepthBias(VkCommandBuffer c, float k, float cl, float sl) { Cmd &d = c->add(Op::DepthBias); d.f[0] = k, d.f[1] = cl, d.f[2] = sl; }
void vkCmdBindVertexBuffers(VkCommandBuffer c, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o)
{
    for (uint32_t i = 0; i < n; ++i) { Cmd &d = c->add(Op::BindVertex); d.a = b[i], d.u[0] = o[i], d.n = first + i; }
}
void vkCmdBindIndexBuffer(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { Cmd &d = c->add(Op::BindIndex); d.a = b, d.u[0] = o, d.n = t == VK_INDEX_TYPE_UINT32; }
void vkCmdDraw(VkCommandBuffer c, uint32_t v, uint32_t i, uint32_t fv, uint32_t fi) { Cmd &d = c->add(Op::Draw); d.i[0] = (int)v, d.i[1] = (int)i, d.i[2] = (int)fv, d.i[3] = (int)fi; ++c->draws; }
void vkCmdDrawIndexed(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, int32_t vo, uint32_t fi) { Cmd &d = c->add(Op::DrawIndexed); d.i[0] = (int)n, d.i[1] = (int)i, d.i[2] = (int)f, d.i[3] = vo, d.i[4] = (int)fi; ++c->draws; }
void vkCmdDrawIndirect(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t stride) { Cmd &d = c->add(Op::DrawIndirect); d.a = b, d.u[0] = o, d.n = n, d.i[0] = (int)stride; ++c->draws, c->points += n; }
void vkCmdDispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { Cmd &d = c->add(Op::Dispatch); d.i[0] = (int)x, d.i[1] = (int)y, d.i[2] = (int)z; ++c->draws; }
void vkCmdDispatchBase(VkCommandBuffer c, uint32_t bx, uint32_t by, uint32_t bz, uint32_t x, uint32_t y, uint32_t z)
{
    vkCmdDispatch(c, x, y, z);
    int32_t *i = c->cmds.back().i;
    i[3] = (int)bx, i[4] = (int)by, i[5] = (int)bz;
}
// Not Vulkan's: the direct dispatches between vkwApart(c, 1) and (c, 0) get a submit each (SatelliteSim::phonePieces)
extern "C" void vkwApart(VkCommandBuffer c, int on) { c->add(Op::Apart).n = on != 0; }
// What was recorded so far is one submit, what comes next another; inside a render pass too (its targets are kept over it)
extern "C" void vkwCut(VkCommandBuffer c) { c->add(Op::Apart).n = 2; }
// The same where only textures were uploaded since the last one: those wait in the queue and go with the next submit, whatever is in it
extern "C" void vkwCutUploads(VkCommandBuffer c) { c->add(Op::Apart).n = 3; }
void vkCmdDispatchIndirect(VkCommandBuffer c, VkBuffer b, VkDeviceSize o) { ++c->points; Cmd &d = c->add(Op::DispatchIndirect); d.a = b, d.u[0] = o; ++c->draws; }
void vkCmdCopyBuffer(VkCommandBuffer c, VkBuffer s, VkBuffer t, uint32_t n, const VkBufferCopy *r)
{
    const size_t at = c->put(r, n);
    Cmd &d = c->add(Op::CopyBuffer);
    d.a = s, d.b = t, d.n = n, d.data = at;
    if (s->shadow) for (uint32_t i = 0; i < n; ++i) c->staging += r[i].size + 32;
}
void vkCmdCopyBufferToImage(VkCommandBuffer c, VkBuffer s, VkImage t, VkImageLayout, uint32_t n, const VkBufferImageCopy *r) { const size_t at = c->put(r, n); Cmd &d = c->add(Op::CopyBufferToImage); d.a = s, d.b = t, d.n = n, d.data = at; }
void vkCmdCopyImageToBuffer(VkCommandBuffer c, VkImage s, VkImageLayout, VkBuffer t, uint32_t n, const VkBufferImageCopy *r) { const size_t at = c->put(r, n); Cmd &d = c->add(Op::CopyImageToBuffer); d.a = s, d.b = t, d.n = n, d.data = at; }
void vkCmdCopyImage(VkCommandBuffer c, VkImage s, VkImageLayout, VkImage t, VkImageLayout, uint32_t n, const VkImageCopy *r) { const size_t at = c->put(r, n); Cmd &d = c->add(Op::CopyImage); d.a = s, d.b = t, d.n = n, d.data = at; }
void vkCmdBlitImage(VkCommandBuffer c, VkImage s, VkImageLayout, VkImage t, VkImageLayout, uint32_t n, const VkImageBlit *r, VkFilter f)
{
    const size_t at = c->put(r, n);
    Cmd &d = c->add(Op::Blit);
    d.a = s, d.b = t, d.n = n, d.data = at, d.i[0] = f == VK_FILTER_LINEAR;
    for (uint32_t i = 0; i < n; ++i) c->draws += t->is3D ? (uint64_t)std::abs(r[i].dstOffsets[1].z - r[i].dstOffsets[0].z) : r[i].dstSubresource.layerCount;
}
void vkCmdClearColorImage(VkCommandBuffer c, VkImage m, VkImageLayout, const VkClearColorValue *v, uint32_t n, const VkImageSubresourceRange *r) { const size_t at = c->put(r, n); Cmd &d = c->add(Op::ClearColor); d.a = m, d.n = n, d.data = at; memcpy(d.f, v, sizeof *v); }
void vkCmdFillBuffer(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t v) { Cmd &d = c->add(Op::Fill); d.a = b, d.u[0] = o, d.u[1] = n, d.n = v; c->staging += 65600; }
void vkCmdUpdateBuffer(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, const void *v) { const size_t at = c->put((const uint8_t *)v, n); Cmd &d = c->add(Op::Update); d.a = b, d.u[0] = o, d.n = (uint32_t)n, d.data = at; c->staging += n + 32; }
void vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier *, uint32_t, const VkBufferMemoryBarrier *, uint32_t, const VkImageMemoryBarrier *) {}
void vkCmdResetQueryPool(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t) {}
void vkCmdWriteTimestamp(VkCommandBuffer c, VkPipelineStageFlagBits, VkQueryPool p, uint32_t q) { if (p && vkw_timers()) { Cmd &d = c->add(Op::Stamp); d.a = p, d.n = q; } }

// ------------------------------------------------------------------------------------------------ submission, sync
// A phone's page keeps one frame on the GPU: the next is recorded while it runs and handed over when it is done but for its last
// piece (flight.h: a frame goes over in pieces of 8 passes). Handed over only at the very end, the GPU had nothing to do for as
// long as the news of the end, this thread's encoding and the browser's own copy of the commands took: 12 ms of a frame on
// the S22. With two whole frames on their way it finished them in pairs (one after 900 ms, the next after 40), and a touch
// was seen two frames late.
static bool g_overlap = false;          // (the harness: gpu overlap on|off; off until an S22 has run it for a night)
static uint64_t g_frameFirst, g_frameEnd;       // the last frame's submits, as flight.h counts them
extern "C" void vkw_overlap(int on) { g_overlap = on != 0; }
static void waitNearlyDone()
{
    // (one piece alone, or pieces of any length while shaders are made: as before)
    if (!g_overlap || !flight::on() || g_slowFrame || g_timing || g_frameEnd < g_frameFirst + 2) { waitSerial(submitSerial); return; }
    const double t0 = emscripten_get_now();
    vkw_want((double)g_frameEnd - 2);
    while (flight::collect(), flight::g_doneId + 2 < g_frameEnd && doneSerial < submitSerial)
    {
        vkw_sleep(100);
        flight::look();
    }
    vkw_want(-1);
    g_waitedMs += emscripten_get_now() - t0;
}
VkResult vkQueueSubmit(VkQueue, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
    if (g_gate && f && vkw_can_suspend())
    {
        g_gate = false;
        const double ms = emscripten_get_now() - g_frameAt;
        g_cpuEst = std::max(ms, g_cpuEst + 0.1 * (ms - g_cpuEst));
        g_cpuEst = std::min(g_cpuEst, 100.0);
        waitNearlyDone();
    }
    const double encode0 = emscripten_get_now();
    g_frameFirst = f ? flight::g_open : g_frameFirst;
    std::vector<VkCommandBuffer> all;      // (one job: the uploads' batch is apart only because of the swapchain's semaphore)
    for (uint32_t i = 0; i < n; ++i) all.insert(all.end(), si[i].pCommandBuffers, si[i].pCommandBuffers + si[i].commandBufferCount);
    submit((uint32_t)all.size(), all.data());
    g_handMs += emscripten_get_now() - encode0;
    if (f)
    {
        g_frameEnd = flight::g_open;
        const double ms = std::min(emscripten_get_now() - encode0, 50.0);
        g_encodeEst += 0.2 * (ms - g_encodeEst);
    }
    if (f) f->serial = submitSerial, f->signaled = false;
    return VK_SUCCESS;
}
// Only a pending readback makes an idle wait observable to the app: without one there is nothing to wait for.
// But the start's maps would all be on their way at once, each a second time in memory: a phone waits for every 16 MB.
VkResult vkQueueWaitIdle(VkQueue)
{
    while (readbacksPending > 0) vkw_can_suspend() ? vkw_sleep(100) : vkw_yield();
    if (light() && uploaded > (16u << 20) && vkw_can_suspend())
    {
        waitSerial(submitSerial);
        uploaded = 0;
    }
    return VK_SUCCESS;
}
VkResult vkDeviceWaitIdle(VkDevice) { return vkQueueWaitIdle(nullptr); }
VkResult vkCreateFence(VkDevice, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *, VkFence *o) { *o = new VkFence_T{0, (ci->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0}; return VK_SUCCESS; }
void vkDestroyFence(VkDevice, VkFence f, const VkAllocationCallbacks *) { delete f; }
VkResult vkResetFences(VkDevice, uint32_t n, const VkFence *f) { for (uint32_t i = 0; i < n; ++i) f[i]->signaled = false, f[i]->serial = UINT64_MAX; return VK_SUCCESS; }
VkResult vkWaitForFences(VkDevice, uint32_t n, const VkFence *f, VkBool32, uint64_t)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        if (f[i]->signaled) continue;
        if (f[i]->serial == UINT64_MAX) { logf(1, "waiting on a fence nothing will signal"); continue; }
        waitSerial(f[i]->serial);
        f[i]->signaled = true;
    }
    return VK_SUCCESS;
}
VkResult vkCreateSemaphore(VkDevice, const VkSemaphoreCreateInfo *, const VkAllocationCallbacks *, VkSemaphore *o) { *o = (VkSemaphore)1; return VK_SUCCESS; }
void vkDestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks *) {}
} // extern "C"

// ------------------------------------------------------------------------------------------------ swapchain
// The app draws into textures of ours; presenting copies one to the canvas, which the browser shows when the frame yields.
struct VkSwapchainKHR_T
{
    std::vector<VkImage> images;
    uint32_t next = 0;
};
static WGPUSurface g_surface;
static VkSwapchainKHR g_swapchain;
// Off unless VKWGPU_DIRECT_PRESENT is set: on the Galaxy S22 the whole screen flickered and showed the picture twice while
// menus were open (no screenshot or recording has it), and with the copy it did not.
// What it does, on phones: a frame is drawn straight into the canvas. The swapchain's own images cost a copy of the whole screen a frame:
// the picture goes from the tiles to memory, back, and out again. The canvas's texture lives until this turn of the page's
// loop ends, so it is taken when the commands that draw into it are handed over (nothing waits from there to the
// present), and a frame that is handed over in pieces (g_slowFrame) keeps the copy.
namespace vkw
{
static VkImage g_borrowed;
static void borrowCanvas(uint32_t n, const VkCommandBuffer *cbs)
{
    static const bool on = getenv("VKWGPU_DIRECT_PRESENT") != nullptr;
    if (!on || g_borrowed || !g_swapchain) return;
    const VkImage im = g_swapchain->images[g_swapchain->next];
    bool draws = false;
    for (uint32_t i = 0; i < n && !draws; ++i)
        for (const Cmd &c : cbs[i]->cmds)
            if (c.op == Op::BeginPass)
                for (VkImageView v : ((VkFramebuffer)c.b)->views) draws |= v->img == im;
    if (!draws) return;
    WGPUSurfaceTexture st{};
    wgpuSurfaceGetCurrentTexture(g_surface, &st);
    if (!st.texture) return;
    if (wgpuTextureGetWidth(st.texture) != im->w || wgpuTextureGetHeight(st.texture) != im->h) { wgpuTextureRelease(st.texture); return; }
    im->own = im->tex, im->tex = st.texture, ++im->turn;
    g_borrowed = im;
}
static bool giveBackCanvas()
{
    if (!g_borrowed) return false;
    wgpuTextureRelease(g_borrowed->tex);
    g_borrowed->tex = g_borrowed->own, g_borrowed->own = nullptr, ++g_borrowed->turn;
    g_borrowed = nullptr;
    return true;
}
} // namespace vkw
static uint32_t g_cw, g_ch;
EM_JS(int, vkw_canvas_w, (), { return Module['canvas'].width; });
EM_JS(int, vkw_canvas_h, (), { return Module['canvas'].height; });

extern "C" {
VkResult glfwCreateWindowSurface(VkInstance, struct GLFWwindow *, const VkAllocationCallbacks *, VkSurfaceKHR *o)
{
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector s{};
    s.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
    s.selector = sv("#canvas");
    WGPUSurfaceDescriptor d{};
    d.nextInChain = &s.chain;
    g_surface = wgpuInstanceCreateSurface(nullptr, &d);
    *o = (VkSurfaceKHR)1;
    return VK_SUCCESS;
}
void vkDestroySurfaceKHR(VkInstance, VkSurfaceKHR, const VkAllocationCallbacks *) {}
VkResult vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32 *b) { *b = VK_TRUE; return VK_SUCCESS; }
VkResult vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR *c)
{
    *c = {};
    c->minImageCount = 2, c->maxImageCount = 3;
    c->currentExtent = {(uint32_t)std::max(1, vkw_canvas_w()), (uint32_t)std::max(1, vkw_canvas_h())};
    c->minImageExtent = {1, 1};
    c->maxImageExtent = {caps.lim.maxTextureDimension2D, caps.lim.maxTextureDimension2D};
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    return VK_SUCCESS;
}
VkResult vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t *n, VkSurfaceFormatKHR *f) { if (f && *n) f[0] = {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}; *n = 1; return VK_SUCCESS; }
VkResult vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t *n, VkPresentModeKHR *m) { if (m && *n) m[0] = VK_PRESENT_MODE_FIFO_KHR; *n = 1; return VK_SUCCESS; }
VkResult vkCreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *, VkSwapchainKHR *o)
{
    auto *s = new VkSwapchainKHR_T;
    for (uint32_t i = 0; i < std::max(2u, ci->minImageCount); ++i)
    {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D, ii.format = ci->imageFormat, ii.extent = {ci->imageExtent.width, ci->imageExtent.height, 1};
        ii.mipLevels = ii.arrayLayers = 1, ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.usage = ci->imageUsage;
        VmaAllocationCreateInfo ai{};
        VkImage im;
        VmaAllocation mem;
        vmaCreateImage(nullptr, &ii, &ai, &im, &mem, nullptr);
        s->images.push_back(im);
    }
    WGPUSurfaceConfiguration c{};
    c.device = dev();
    c.format = WGPUTextureFormat_BGRA8Unorm;
    c.usage = WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;
    const WGPUTextureFormat srgb = WGPUTextureFormat_BGRA8UnormSrgb;       // (the swapchain images' format)
    c.viewFormatCount = 1, c.viewFormats = &srgb;
    c.width = g_cw = ci->imageExtent.width, c.height = g_ch = ci->imageExtent.height;
    c.alphaMode = WGPUCompositeAlphaMode_Opaque;
    c.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(g_surface, &c);
    giveBackCanvas(), g_swapchain = s;
    *o = s;
    return VK_SUCCESS;
}
void vkDestroySwapchainKHR(VkDevice, VkSwapchainKHR s, const VkAllocationCallbacks *)
{
    if (!s) return;
    if (s == g_swapchain) giveBackCanvas(), g_swapchain = nullptr;
    for (VkImage i : s->images) { VmaAllocation a = i->alloc; vkDestroyImage(nullptr, i, nullptr); vmaFreeMemory(nullptr, a); }
    delete s;
}
VkResult vkGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR s, uint32_t *n, VkImage *i)
{
    if (i) for (uint32_t k = 0; k < std::min<uint32_t>(*n, (uint32_t)s->images.size()); ++k) i[k] = s->images[k];
    *n = (uint32_t)s->images.size();
    return VK_SUCCESS;
}
VkResult vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR s, uint64_t, VkSemaphore, VkFence f, uint32_t *i)
{
    if (vkw_trace())
    {
        // (one line every two seconds, not one a frame: each went to the test's server too, a request ten times a second that a visitor's page has not)
        static int n, from;
        static double t, said;
        static std::string some;
        const double now = emscripten_get_now();
        char b[16];
        snprintf(b, sizeof b, " %.0f", std::min(now - t, 99999.0));
        some += b, t = now, ++n;
        if (now - said > 2000 || (oldWays() & kOldClock))
        {
            logf(0, "frame %d to %d:%s ms, submits %llu done %llu, heap %zu MB", from, n - 1, some.c_str(), (unsigned long long)submitSerial, (unsigned long long)doneSerial, emscripten_get_heap_size() >> 20);
            some.clear(), from = n, said = now;
        }
        if (n % 600 == 0) logHost(600);
    }
    giveBackCanvas();      // (a frame that was never presented)
    takeReloads();
    warmStep();
    dropModules();
    vkw_next_frame(light() ? holdMs() : 0);
    frameTaken();
    g_gate = light() && vkw_paced();
    g_frameAt = emscripten_get_now();
    if ((uint32_t)vkw_canvas_w() != g_cw || (uint32_t)vkw_canvas_h() != g_ch) return VK_ERROR_OUT_OF_DATE_KHR;
    s->next = (s->next + 1) % (uint32_t)s->images.size();
    *i = s->next;
    if (f) f->signaled = true;
    return VK_SUCCESS;
}
EM_JS(void, vkw_presented, (), { Module.frames = (Module.frames | 0) + 1; });   // (boot.js: from then on its notes lie over the picture)
VkResult vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR *p)
{
    VkImage im = p->pSwapchains[0]->images[p->pImageIndices[0]];
    if (giveBackCanvas()) { vkw_presented(); return VK_SUCCESS; }
    WGPUSurfaceTexture st{};
    wgpuSurfaceGetCurrentTexture(g_surface, &st);
    if (!st.texture) return VK_ERROR_OUT_OF_DATE_KHR;
    WGPUTexelCopyTextureInfo a{}, b{};
    a.texture = im->tex, b.texture = st.texture;
    a.aspect = b.aspect = WGPUTextureAspect_All;
    const WGPUExtent3D ex{std::min(im->w, wgpuTextureGetWidth(st.texture)), std::min(im->h, wgpuTextureGetHeight(st.texture)), 1};
    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(dev(), nullptr);
    wgpuCommandEncoderCopyTextureToTexture(e, &a, &b, &ex);
    WGPUCommandBuffer c = wgpuCommandEncoderFinish(e, nullptr);
    wgpuQueueSubmit(queue(), 1, &c);
    flight::note("(present)", ex.width * ex.height), flight::handed();
    wgpuCommandBufferRelease(c);
    vkw_presented();
    wgpuCommandEncoderRelease(e);
    wgpuTextureRelease(st.texture);
    return VK_SUCCESS;
}
} // extern "C"
