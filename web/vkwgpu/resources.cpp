// Vulkan on WebGPU: device, memory, images, descriptors, pipelines (web/README.md). Commands are in commands.cpp.
#include "internal.h"
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <emscripten/heap.h>
#include <unistd.h>
#include <wasm_simd128.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <set>
#include <utility>
#include <unordered_set>

namespace vkw
{
Caps caps;
static WGPUDevice g_dev;
static WGPUQueue g_queue;
// The app also makes and frees objects on worker threads; the browser's own objects live on the main one. A buffer's is
// made at its first use, there; what a worker frees goes on a list that the next submit works off (runLater).
static std::atomic<uint64_t> g_id{1};
static std::mutex g_buffersLock, g_laterLock;
static std::unordered_map<uint64_t, VkBuffer> g_buffers;
static std::atomic<VkDeviceSize> g_gpuBytes;
static std::atomic<uint32_t> g_allocs;
static std::mutex g_allocsLock;                                 // g_allocList and the names in it
static std::set<VmaAllocation> g_allocList;
static std::vector<std::function<void()>> g_later;
template <class F> static bool later(F f)
{
    if (emscripten_is_main_browser_thread()) return false;
    std::lock_guard<std::mutex> l(g_laterLock);
    g_later.push_back(f);
    return true;
}
void runLater()
{
    std::vector<std::function<void()>> todo;
    {
        std::lock_guard<std::mutex> l(g_laterLock);
        todo.swap(g_later);
    }
    for (auto &f : todo) f();
}

EM_JS(void, vkw_log_js, (int level, const char *s), {
    const t = UTF8ToString(s);
    (level >= 2 ? console.error : level == 1 ? console.warn : console.log)('[vkwgpu] ' + t);
});
void logf(int level, const char *fmt, ...)
{
    char buf[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    vkw_log_js(level, buf);
}
WGPUDevice dev() { return g_dev; }
WGPUQueue queue() { return g_queue; }
uint64_t nextId() { return g_id++; }
WGPUStringView sv(const char *s) { return {s, WGPU_STRLEN}; }
WGPUStringView sv(const std::string &s) { return {s.data(), s.size()}; }

static void initDevice()
{
    if (g_dev)
        return;
    g_dev = emscripten_webgpu_get_device();
    if (!g_dev)
    {
        logf(2, "no WebGPU device (the page must set Module.preinitializedWebGPUDevice)");
        abort();
    }
    g_queue = wgpuDeviceGetQueue(g_dev);
    wgpuDeviceGetLimits(g_dev, &caps.lim);
    auto has = [](WGPUFeatureName f) { return (bool)wgpuDeviceHasFeature(g_dev, f); };
    caps.farFields = EM_ASM_INT({ return Module.vkwFarFields ? 1 : 0; }) != 0;
    caps.float32Filterable = has(WGPUFeatureName_Float32Filterable);
    caps.float32Blendable = has(WGPUFeatureName_Float32Blendable);
    caps.tier1 = has(WGPUFeatureName_TextureFormatsTier1);
    caps.tier2 = has(WGPUFeatureName_TextureFormatsTier2);
    caps.bc = has(WGPUFeatureName_TextureCompressionBC);
    caps.astc = has(WGPUFeatureName_TextureCompressionASTC);
    caps.indirectFirst = has(WGPUFeatureName_IndirectFirstInstance);
    caps.d32s8 = has(WGPUFeatureName_Depth32FloatStencil8);
    logf(0, "device: f32filter %d f32blend %d tier1 %d tier2 %d bc %d astc %d; textures/stage %u, storage buffers %u, storage textures %u, 2D %u",
         caps.float32Filterable, caps.float32Blendable, caps.tier1, caps.tier2, caps.bc, caps.astc, caps.lim.maxSampledTexturesPerShaderStage,
         caps.lim.maxStorageBuffersPerShaderStage, caps.lim.maxStorageTexturesPerShaderStage, caps.lim.maxTextureDimension2D);
}

FormatInfo formatInfo(VkFormat f)
{
    auto mk = [](WGPUTextureFormat w, uint32_t bytes, bool render, bool storage, bool filter = true, bool integer = false) {
        FormatInfo i;
        i.f = w, i.bytes = bytes, i.renderable = render, i.storage = storage, i.filter = filter, i.integer = integer;
        return i;
    };
    FormatInfo i;
    switch (f)
    {
    case VK_FORMAT_R8_UNORM: return mk(WGPUTextureFormat_R8Unorm, 1, true, caps.tier1);
    case VK_FORMAT_R8G8_UNORM: return mk(WGPUTextureFormat_RG8Unorm, 2, true, caps.tier1);
    case VK_FORMAT_R8G8B8A8_UNORM: i = mk(WGPUTextureFormat_RGBA8Unorm, 4, true, true); i.srgbPair = WGPUTextureFormat_RGBA8UnormSrgb; return i;
    case VK_FORMAT_R8G8B8A8_SRGB: i = mk(WGPUTextureFormat_RGBA8UnormSrgb, 4, true, false); i.srgbPair = WGPUTextureFormat_RGBA8Unorm; return i;
    case VK_FORMAT_B8G8R8A8_UNORM: i = mk(WGPUTextureFormat_BGRA8Unorm, 4, true, false); i.srgbPair = WGPUTextureFormat_BGRA8UnormSrgb; return i;
    case VK_FORMAT_B8G8R8A8_SRGB: i = mk(WGPUTextureFormat_BGRA8UnormSrgb, 4, true, false); i.srgbPair = WGPUTextureFormat_BGRA8Unorm; return i;
    case VK_FORMAT_R16_SFLOAT: return mk(WGPUTextureFormat_R16Float, 2, true, caps.tier1);
    case VK_FORMAT_R16G16_SFLOAT: return mk(WGPUTextureFormat_RG16Float, 4, true, caps.tier1);
    case VK_FORMAT_R16G16B16A16_SFLOAT: return mk(WGPUTextureFormat_RGBA16Float, 8, true, true);
    // (kept as half floats: 1/2048 at a value of 1. Only images that shaders write have it: no 16-bit whole numbers are ever sent.)
    case VK_FORMAT_R16G16B16A16_UNORM: return mk(WGPUTextureFormat_RGBA16Float, 8, true, true);
    case VK_FORMAT_R32_SFLOAT: return mk(WGPUTextureFormat_R32Float, 4, true, true, caps.float32Filterable);
    case VK_FORMAT_R32G32_SFLOAT: return mk(WGPUTextureFormat_RG32Float, 8, true, true, caps.float32Filterable);
    case VK_FORMAT_R32G32B32A32_SFLOAT: return mk(WGPUTextureFormat_RGBA32Float, 16, true, true, caps.float32Filterable);
    case VK_FORMAT_R32_UINT: return mk(WGPUTextureFormat_R32Uint, 4, true, true, false, true);
    case VK_FORMAT_R32G32_UINT: return mk(WGPUTextureFormat_RG32Uint, 8, true, true, false, true);
    case VK_FORMAT_R32G32B32A32_UINT: return mk(WGPUTextureFormat_RGBA32Uint, 16, true, true, false, true);
    case VK_FORMAT_D32_SFLOAT: i = mk(WGPUTextureFormat_Depth32Float, 4, true, false, false); i.depth = true; return i;
    case VK_FORMAT_D16_UNORM: i = mk(WGPUTextureFormat_Depth16Unorm, 2, true, false, false); i.depth = true; return i;
    case VK_FORMAT_D24_UNORM_S8_UINT: i = mk(WGPUTextureFormat_Depth24PlusStencil8, 4, true, false, false); i.depth = i.stencil = true; return i;
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        if (!caps.d32s8) return i;
        i = mk(WGPUTextureFormat_Depth32FloatStencil8, 8, true, false, false); i.depth = i.stencil = true; return i;
    case VK_FORMAT_S8_UINT: i = mk(WGPUTextureFormat_Stencil8, 1, true, false, false); i.stencil = true; return i;
    case VK_FORMAT_BC4_UNORM_BLOCK: if (!caps.bc) return i; i = mk(WGPUTextureFormat_BC4RUnorm, 8, false, false); i.block = 4; return i;
    case VK_FORMAT_BC7_UNORM_BLOCK: if (!caps.bc) return i; i = mk(WGPUTextureFormat_BC7RGBAUnorm, 16, false, false); i.block = 4; return i;
    case VK_FORMAT_BC7_SRGB_BLOCK: if (!caps.bc) return i; i = mk(WGPUTextureFormat_BC7RGBAUnormSrgb, 16, false, false); i.block = 4; return i;
    case VK_FORMAT_ASTC_4x4_UNORM_BLOCK: if (!caps.astc) return i; i = mk(WGPUTextureFormat_ASTC4x4Unorm, 16, false, false); i.block = 4; return i;
    case VK_FORMAT_ASTC_4x4_SRGB_BLOCK: if (!caps.astc) return i; i = mk(WGPUTextureFormat_ASTC4x4UnormSrgb, 16, false, false); i.block = 4; return i;
    default: return i;
    }
}
WGPUTextureFormat formatFromName(const std::string &n)
{
    static const std::map<std::string, WGPUTextureFormat> m = {
        {"rgba8unorm", WGPUTextureFormat_RGBA8Unorm}, {"rgba16float", WGPUTextureFormat_RGBA16Float}, {"rgba32float", WGPUTextureFormat_RGBA32Float},
        {"r32float", WGPUTextureFormat_R32Float}, {"rg32float", WGPUTextureFormat_RG32Float}, {"r32uint", WGPUTextureFormat_R32Uint},
        {"rg32uint", WGPUTextureFormat_RG32Uint}, {"rgba32uint", WGPUTextureFormat_RGBA32Uint}, {"r8unorm", WGPUTextureFormat_R8Unorm},
        {"rg8unorm", WGPUTextureFormat_RG8Unorm}, {"rg16float", WGPUTextureFormat_RG16Float}, {"r16float", WGPUTextureFormat_R16Float},
        {"bgra8unorm", WGPUTextureFormat_BGRA8Unorm}};
    auto it = m.find(n);
    return it == m.end() ? WGPUTextureFormat_Undefined : it->second;
}

// ------------------------------------------------------------------------------------------------ buffers
void retire(WGPUBuffer b)
{
    if (!b) return;
    wgpuBufferDestroy(b);
    wgpuBufferRelease(b);
}
VkBuffer liveBuffer(uint64_t id)
{
    std::lock_guard<std::mutex> l(g_buffersLock);
    auto it = g_buffers.find(id);
    return it == g_buffers.end() ? nullptr : it->second;
}
static const uint64_t kTailSlack = 16;      // room behind a storage buffer (bindGroup)
WGPUBuffer gpuOf(VkBuffer b)
{
    if (b->gpu)
        return b->gpu;
    WGPUBufferDescriptor d{};
    d.size = b->size + ((b->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ? kTailSlack : 0);
    d.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
    if (b->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) d.usage |= WGPUBufferUsage_Uniform;
    if (b->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) d.usage |= WGPUBufferUsage_Storage | WGPUBufferUsage_Uniform;    // sat_orbit's reflector table
    if (b->usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) d.usage |= WGPUBufferUsage_Index;
    if (b->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) d.usage |= WGPUBufferUsage_Vertex;
    if (b->usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) d.usage |= WGPUBufferUsage_Indirect;
    b->gpu = wgpuDeviceCreateBuffer(dev(), &d);
    g_gpuBytes += b->size;
    return b->gpu;
}
// The same bytes? n is a multiple of 16. (The C library's memcmp goes 4 bytes at a time here: it was a tenth of a phone's core.)
static bool same(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i = 0;
    for (; i + 64 <= n; i += 64)
    {
        const v128_t d = wasm_v128_or(wasm_v128_or(wasm_v128_xor(wasm_v128_load(a + i), wasm_v128_load(b + i)), wasm_v128_xor(wasm_v128_load(a + i + 16), wasm_v128_load(b + i + 16))),
                                      wasm_v128_or(wasm_v128_xor(wasm_v128_load(a + i + 32), wasm_v128_load(b + i + 32)), wasm_v128_xor(wasm_v128_load(a + i + 48), wasm_v128_load(b + i + 48))));
        if (wasm_v128_any_true(d)) return false;
    }
    for (; i < n; i += 16)
        if (wasm_v128_any_true(wasm_v128_xor(wasm_v128_load(a + i), wasm_v128_load(b + i)))) return false;
    return true;
}
void syncHost(VkBuffer b)
{
    if (!b->shadow || b->syncSerial == submitSerial + 1)
        return;
    b->syncSerial = submitSerial + 1;
    const VkDeviceSize size = std::min(b->size, b->used);
    b->looked += size;
    WGPUBuffer g = gpuOf(b);
    if (b->sent.empty())
    {
        b->sent.assign(b->shadow, b->shadow + b->size);
        putBuffer(g, 0, b->shadow, b->size);
        return;
    }
    constexpr size_t kChunk = 16384;
    size_t run = SIZE_MAX;
    auto flush = [&](size_t end) {
        if (run == SIZE_MAX) return;
        memcpy(b->sent.data() + run, b->shadow + run, end - run);
        settle();
        wgpuQueueWriteBuffer(queue(), g, run, b->shadow + run, end - run);
        b->pushed += end - run, ++b->pushes;
        run = SIZE_MAX;
    };
    for (size_t o = 0; o < size; o += kChunk)
    {
        const size_t n = std::min<size_t>(kChunk, size - o);
        if (!same(b->shadow + o, b->sent.data() + o, n))
        {
            if (run == SIZE_MAX) run = o;
        }
        else
            flush(o);
    }
    flush(size);
}
// Only so much of a host-visible buffer is read by what is submitted next (from its start).
extern "C" void vkwHostUsed(VkBuffer b, uint64_t bytes) { b->used = (bytes + 15) & ~15ull; }

// ------------------------------------------------------------------------------------------------ shader modules
static std::shared_ptr<Module> parseModule(const char *text, size_t n);
Module::~Module()
{
    if (mod) wgpuShaderModuleRelease(mod);
    if (flat) wgpuShaderModuleRelease(flat);
}
// Vulkan ignores a fragment depth written where the pass has no depth aspect; WebGPU refuses the pipeline. There the
// shader writes a colour output no target takes instead.
WGPUShaderModule Module::get(bool noDepth)
{
    static const char kDepth[] = "@builtin(frag_depth)";
    const size_t at = noDepth ? code.find(kDepth) : std::string::npos;
    if (noDepth && flat) return flat;
    if (at != std::string::npos)
    {
        std::string t = code;
        t.replace(at, sizeof kDepth - 1, "@location(7)");
        WGPUShaderSourceWGSL src{};
        src.chain.sType = WGPUSType_ShaderSourceWGSL;
        src.code = sv(t);
        WGPUShaderModuleDescriptor d{};
        d.nextInChain = &src.chain;
        d.label = sv(name);
        return flat = wgpuDeviceCreateShaderModule(dev(), &d);
    }
    if (!mod)
    {
        if (code.empty() && !keep)                      // dropped (dropModules): only `web reload` of its pipeline's other shader asks again
        {
            logf(1, "[webgpu] %s: its text is read again", name.c_str());
            readAgain();
        }
        ++tally[cModules], tally[cModuleKb] += (int)(code.size() >> 10);
        WGPUShaderSourceWGSL src{};
        src.chain.sType = WGPUSType_ShaderSourceWGSL;
        src.code = sv(code);
        WGPUShaderModuleDescriptor d{};
        d.nextInChain = &src.chain;
        d.label = sv(name);
        mod = wgpuDeviceCreateShaderModule(dev(), &d);
        if (code.find(kDepth) == std::string::npos) code.clear(), code.shrink_to_fit();
    }
    return mod;
}
void Module::readAgain()
{
    ++tally[cTexts];
    std::ifstream f("shaders/" + name + ".spv", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), {});
    if (!text.empty()) code = std::move(parseModule(text.data(), text.size())->code);
}
static std::vector<std::string> split(const std::string &s)
{
    std::vector<std::string> r;
    size_t i = 0;
    while (i < s.size())
    {
        size_t j = s.find(' ', i);
        if (j == std::string::npos) j = s.size();
        if (j > i) r.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return r;
}
static WGPUTextureViewDimension dimFromName(const std::string &n)
{
    if (n == "3d") return WGPUTextureViewDimension_3D;
    if (n == "cube") return WGPUTextureViewDimension_Cube;
    if (n == "2d_array" || n == "depth_2d_array") return WGPUTextureViewDimension_2DArray;
    return WGPUTextureViewDimension_2D;
}
// 32-bit float textures, where the device cannot filter them (no float32-filterable: Adreno, Mali, Apple's phones): the
// shader reads their texels and does the sampler's work. By name, with the sampler the app binds: which image a binding
// gets is not known here. bindGroup() names what is missing from this list, or has another sampler, on every device.
struct Float32Texture { const char *name; bool linear, repeat; };
static const Float32Texture kFloat32Textures[] = {
    {"sceneDepthTex_texture_0", false, false}, {"sceneDepth_texture_0", false, false}, {"histDepth_texture_0", false, false},
    {"tdClipA_texture_0", false, true}, {"fieldTex_texture_0", true, false}, {"brickTTex_texture_0", true, false}, {"histAgeTex_texture_0", true, false},
    {"uSensor_texture_0", false, false}, {"imageSrc_texture_0", false, false}, {"psfCoreTex_texture_0", false, false}, {"psfWideTex_texture_0", false, false},
};
static const Float32Texture *float32Texture(const std::string &var)
{
    for (const Float32Texture &f : kFloat32Textures)
        if (var == f.name) return &f;
    return nullptr;
}
static void readFloat32ByHand(std::string &t)
{
    std::string more;
    size_t head = 0;        // the records are its first lines
    while (t.compare(head, 3, "//!") == 0 && (head = t.find('\n', head)) != std::string::npos) ++head;
    const std::string records = t.substr(0, head);
    for (const Float32Texture &f : kFloat32Textures)
    {
        const std::string v = f.name, record = " f32 filter " + v;
        if (records.find(record) == std::string::npos) continue;
        const size_t r = t.find(record);
        const size_t rec = t.rfind("//!b", r);
        const bool array = t.substr(rec, r - rec).find("2d_array") != std::string::npos;
        t.replace(r, 11, " f32 load");     // (" f32 filter")
        // textureSample((V), (S), uv...) and its like: the texture's own function, without texture and sampler
        std::string out;
        size_t from = 0;
        const std::string arg = "(" + v + "), (";
        for (size_t p = t.find(arg); p != std::string::npos; p = t.find(arg, p + 1))
        {
            size_t a = p, b = std::string::npos;
            std::string call;
            auto before = [&](const char *s) { const size_t n = strlen(s); return a >= n && t.compare(a - n, n, s) == 0; };
            if (before("textureSampleLevel(")) call = "vkwLevel_" + v + "(", b = a - 19;
            else if (before("textureSample(")) call = "vkwSample_" + v + "(", b = a - 14;
            else if (before(")), "))
            {
                const size_t g = t.rfind("textureGather((i32(", a);
                if (g != std::string::npos && a - g < 32) call = "vkwGather_" + v + "(" + t.substr(g + 14, a - g - 14), b = g;
            }
            const size_t e = t.find("), ", p + arg.size());
            if (call.empty() || e == std::string::npos) continue;     // textureLoad, textureDimensions
            out.append(t, from, b - from), out += call, from = e + 3;
        }
        out.append(t, from, std::string::npos);
        t = std::move(out);
        const std::string at = array ? ", layer : u32" : "", l = array ? ", layer" : "";
        const std::string wrap = f.repeat ? "((c % n) + n) % n" : "clamp(c, vec2<i32>(0), n - vec2<i32>(1))";
        const std::string at4 = "(uv : vec2<f32>, n : vec2<i32>" + at + ") -> mat4x4<f32>\n{\n    let a = vec2<i32>(floor(uv * vec2<f32>(n) - 0.5));\n"
            "    let i = vkwWrap_" + v + "(a, n);\n    let j = vkwWrap_" + v + "(a + vec2<i32>(1), n);\n"
            "    return mat4x4<f32>(textureLoad(" + v + ", vec2<i32>(i.x, j.y)" + l + ", 0), textureLoad(" + v + ", j" + l + ", 0), textureLoad(" + v +
            ", vec2<i32>(j.x, i.y)" + l + ", 0), textureLoad(" + v + ", i" + l + ", 0));\n}\n";
        more += "fn vkwWrap_" + v + "(c : vec2<i32>, n : vec2<i32>) -> vec2<i32> { return " + wrap + "; }\n";
        more += "fn vkwFour_" + v + at4;       // (textureGather's order)
        more += "fn vkwGather_" + v + "(c : i32, uv : vec2<f32>" + at + ") -> vec4<f32>\n{\n    let q = vkwFour_" + v + "(uv, vec2<i32>(textureDimensions(" + v +
            ", 0))" + l + ");\n    return vec4<f32>(q[0][c], q[1][c], q[2][c], q[3][c]);\n}\n";
        more += "fn vkwSample_" + v + "(uv : vec2<f32>" + at + ") -> vec4<f32>\n{\n    let n = vec2<i32>(textureDimensions(" + v + ", 0));\n";
        if (f.linear)
            more += "    let f = fract(uv * vec2<f32>(n) - 0.5);\n    let q = vkwFour_" + v + "(uv, n" + l + ");\n"
                    "    return mix(mix(q[3], q[2], f.x), mix(q[0], q[1], f.x), f.y);\n}\n";
        else
            more += "    return textureLoad(" + v + ", vkwWrap_" + v + "(vec2<i32>(floor(uv * vec2<f32>(n))), n)" + l + ", 0);\n}\n";
        more += "fn vkwLevel_" + v + "(uv : vec2<f32>" + at + ", lod : f32) -> vec4<f32> { return vkwSample_" + v + "(uv" + l + "); }\n";     // (one mip each)
    }
    t += more;
}
// Where the driver misreads fields past 64 KB (page/boot.js, readsFarFields): the shader's own changes for that, which
// web/tools/far_fields.py leaves behind it as `//!e <start> <length> <text>` lines, in order. Elsewhere they are dropped.
static void farFields(std::string &t)
{
    const size_t end = t.find("\n//!e ");
    if (end == std::string::npos) return;
    std::string out;
    size_t from = 0;
    for (size_t i = end + 1; caps.farFields && i < t.size();)
    {
        size_t e = t.find('\n', i);
        if (e == std::string::npos) e = t.size();
        char *p = nullptr;
        const size_t at = strtoul(t.c_str() + i + 5, &p, 10), len = strtoul(p, &p, 10), text = p + 1 - t.c_str();
        out.append(t, from, at - from).append(t, text, e - text);
        from = at + len, i = e + 1;
    }
    out.append(t, from, end + 1 - from);
    t = std::move(out);
}
// The converter's limit on every loop (LOOP_CAP in web/tools/build_shaders.py: 1048576 turns) is there for the compiler; a phone
// that got a loop's own end wrong would run them all, in one pass, and lose the device. 16384 is more than any loop takes there
// (the most: a list's points over its workgroups). VKWGPU_CAP sets another. The text keeps its length.
static void capLoops(std::string &t)
{
    static const std::string cap = getenv("VKWGPU_CAP") ? getenv("VKWGPU_CAP") : "16384";
    if (!light() || cap.size() > 7) return;
    static const char k[] = "32(1048576)";
    for (size_t at = 0; (at = t.find(k, at)) != std::string::npos; at += sizeof k)
        if (at > 3 && !t.compare(at - 3, 2, "< ")) t.replace(at + 3, 7, cap + std::string(7 - cap.size(), ' '));
}
static std::shared_ptr<Module> parseModule(const char *text, size_t n)
{
    auto m = std::make_shared<Module>();
    m->code.assign(text, strnlen(text, n));
    farFields(m->code);
    capLoops(m->code);
    if (!caps.float32Filterable) readFloat32ByHand(m->code);
    const std::string &t = m->code;
    size_t i = 0;
    while (t.compare(i, 3, "//!") == 0)
    {
        size_t e = t.find('\n', i);
        auto w = split(t.substr(i + 3, e - i - 3));
        i = e + 1;
        if (w.empty()) continue;
        if (w[0] == "name" && w.size() > 1) m->name = w[1];
        else if (w[0] == "points") m->points = true;
        else if (w[0] == "base") m->usesBase = true;
        else if (w[0] == "out") for (size_t k = 1; k < w.size(); ++k) m->outputs.push_back((uint32_t)atoi(w[k].c_str()));
        else if (w[0] == "b" && w.size() > 3)
        {
            Binding b;
            b.group = (uint32_t)atoi(w[1].c_str());
            b.binding = (uint32_t)atoi(w[2].c_str());
            if (w[3] == "uniform") b.kind = Binding::Uniform;
            else if (w[3] == "storage") b.kind = w[4] == "rw" ? Binding::StorageRw : Binding::StorageRo;
            else if (w[3] == "sampler")
            {
                b.kind = w[4] == "cmp" ? Binding::SamplerCmp : Binding::Sampler;
                for (size_t k = 6; k < w.size(); ++k) b.alsoFor.push_back((uint32_t)atoi(w[k].c_str()));
            }
            else if (w[3] == "texture")
            {
                b.kind = Binding::Texture;
                b.multisampled = w[4] == "multisampled_2d";
                b.dim = dimFromName(w[4]);
                if (w.size() > 7) b.var = w[7];
                if (w[5] == "u32") b.sample = WGPUTextureSampleType_Uint;
                else if (w[5] == "depth") b.sample = WGPUTextureSampleType_Depth;
                else b.sample = (w[6] == "load" || b.multisampled) ? WGPUTextureSampleType_UnfilterableFloat : WGPUTextureSampleType_Float;
            }
            else if (w[3] == "copy")
            {
                b.kind = Binding::Texture;
                b.dim = dimFromName(w[4]);
                b.sample = WGPUTextureSampleType_UnfilterableFloat;
                b.copyOf = atoi(w[5].c_str());
            }
            else if (w[3] == "join")
            {
                b.kind = Binding::Join;
                b.joinTo = (uint32_t)atoi(w[4].c_str()), b.joinAt = (uint32_t)atoi(w[5].c_str());
            }
            else
            {
                b.kind = Binding::Image;
                b.dim = dimFromName(w[4]);
                b.format = formatFromName(w[5]);
                b.access = w[6] == "read" ? WGPUStorageTextureAccess_ReadOnly
                         : w[6] == "write" ? WGPUStorageTextureAccess_WriteOnly : WGPUStorageTextureAccess_ReadWrite;
            }
            if (b.group == kPushGroup)
                (b.binding == 0 ? m->usesPush : m->usesDraw) = true;
            else
                m->bindings.push_back(b);
        }
    }
    for (size_t p = t.find("@id("); p != std::string::npos; p = t.find("@id(", p + 4))
    {
        const size_t e = t.find(';', p);
        const std::string decl = t.substr(p, e - p);
        m->overrides.push_back({(uint32_t)atoi(t.c_str() + p + 4), decl.find("f32") != std::string::npos});
    }
    if (m->name.empty())
        logf(1, "a shader module without a `//!name` record: was it converted by web/tools/build_shaders.py?");
    return m;
}

// ------------------------------------------------------------------------------------------------ layouts
static GroupLayout *groupLayout(std::vector<Binding> bs)
{
    static std::map<std::string, std::unique_ptr<GroupLayout>> cache;
    std::sort(bs.begin(), bs.end(), [](const Binding &a, const Binding &b) { return a.binding < b.binding; });
    std::string key;
    for (const Binding &b : bs)
    {
        char k[96];
        snprintf(k, sizeof k, "%d:%u:%u:%u:%d:%d:%d:%d:%d:%d:%u;", b.copyOf, b.joinTo, b.joinAt, b.binding, b.kind, (int)b.dim, (int)b.sample, (int)b.format, (int)b.access,
                 b.multisampled, (unsigned)b.stages);
        key += k;
    }
    auto &slot = cache[key];
    if (slot)
        return slot.get();
    slot = std::make_unique<GroupLayout>();
    std::vector<WGPUBindGroupLayoutEntry> es;
    for (const Binding &b : bs)
    {
        if (b.kind == Binding::Join) continue;
        WGPUBindGroupLayoutEntry e{};
        e.binding = b.binding;
        e.visibility = b.stages;
        switch (b.kind)
        {
        case Binding::Uniform: e.buffer.type = WGPUBufferBindingType_Uniform; break;
        case Binding::StorageRo: e.buffer.type = WGPUBufferBindingType_ReadOnlyStorage; break;
        case Binding::StorageRw: e.buffer.type = WGPUBufferBindingType_Storage; break;
        case Binding::Sampler: e.sampler.type = WGPUSamplerBindingType_Filtering; break;
        case Binding::SamplerCmp: e.sampler.type = WGPUSamplerBindingType_Comparison; break;
        case Binding::Texture:
            e.texture.sampleType = b.sample;
            e.texture.viewDimension = b.dim;
            e.texture.multisampled = b.multisampled;
            break;
        case Binding::Image:
            e.storageTexture.access = b.access;
            e.storageTexture.format = b.format;
            e.storageTexture.viewDimension = b.dim;
            break;
        }
        es.push_back(e);
    }
    WGPUBindGroupLayoutDescriptor d{};
    d.entryCount = es.size();
    d.entries = es.data();
    slot->layout = wgpuDeviceCreateBindGroupLayout(dev(), &d);
    slot->bindings = std::move(bs);
    return slot.get();
}
WGPUBindGroupLayout pushLayout()
{
    static WGPUBindGroupLayout l;
    if (!l)
    {
        WGPUBindGroupLayoutEntry e[2]{};
        for (int i = 0; i < 2; ++i)
        {
            e[i].binding = (uint32_t)i;
            e[i].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment | WGPUShaderStage_Compute;
            e[i].buffer.type = WGPUBufferBindingType_Uniform;
            e[i].buffer.hasDynamicOffset = true;
        }
        WGPUBindGroupLayoutDescriptor d{};
        d.entryCount = 2;
        d.entries = e;
        l = wgpuDeviceCreateBindGroupLayout(dev(), &d);
    }
    return l;
}
WGPUBindGroup emptyGroup()
{
    static WGPUBindGroup g;
    if (!g)
    {
        WGPUBindGroupDescriptor d{};
        d.layout = groupLayout({})->layout;
        g = wgpuDeviceCreateBindGroup(dev(), &d);
    }
    return g;
}
static PipeLayout *pipeLayout(std::initializer_list<std::pair<const Module *, WGPUShaderStage>> mods)
{
    static std::map<std::string, std::unique_ptr<PipeLayout>> cache;
    std::map<uint32_t, Binding> groups[3];
    PipeLayout pl;
    for (auto [m, stage] : mods)
    {
        if (!m) continue;
        pl.push |= m->usesPush || m->usesDraw;
        for (Binding b : m->bindings)
        {
            if (b.group > 2) continue;
            b.stages = stage;
            auto [it, fresh] = groups[b.group].emplace(b.binding, b);
            if (!fresh)
            {
                it->second.stages |= stage;
                if (b.sample == WGPUTextureSampleType_Float) it->second.sample = b.sample;
                if (b.kind == Binding::StorageRw) it->second.kind = b.kind;
            }
            pl.groupCount = std::max(pl.groupCount, b.group + 1);
        }
    }
    if (pl.push) pl.groupCount = 4;
    std::string key = pl.push ? "p" : "-";
    WGPUBindGroupLayout ls[4]{};
    for (uint32_t g = 0; g < std::min(pl.groupCount, 3u); ++g)
    {
        std::vector<Binding> v;
        for (auto &[k, b] : groups[g]) v.push_back(b);
        pl.groups[g] = groupLayout(v);
        ls[g] = pl.groups[g]->layout;
        key += std::to_string((uintptr_t)pl.groups[g]) + ",";
    }
    if (pl.push) ls[3] = pushLayout();
    auto &slot = cache[key];
    if (!slot)
    {
        WGPUPipelineLayoutDescriptor d{};
        d.bindGroupLayoutCount = pl.groupCount;
        d.bindGroupLayouts = ls;
        pl.layout = wgpuDeviceCreatePipelineLayout(dev(), &d);
        slot = std::make_unique<PipeLayout>(pl);
    }
    return slot.get();
}

// ------------------------------------------------------------------------------------------------ pipelines
struct Constants
{
    std::vector<std::string> keys;
    std::vector<WGPUConstantEntry> e;
    void fill(const Module &m, const std::map<uint32_t, uint32_t> &spec)
    {
        keys.reserve(m.overrides.size());
        for (auto [id, isF] : m.overrides)
        {
            auto it = spec.find(id);
            if (it == spec.end()) continue;
            keys.push_back(std::to_string(id));
            WGPUConstantEntry c{};
            c.key = sv(keys.back());
            float f;
            memcpy(&f, &it->second, 4);
            c.value = isF ? (double)f : (double)(int32_t)it->second;
            e.push_back(c);
        }
    }
};
// With the specialization constants that its shader has ("cloud_v2_march.comp[2=0,3=0,4=1]"): each set of values is a
// shader the browser compiles on its own.
std::string pipelineName(VkPipeline p)
{
    auto name = [](const Module *m, const std::map<uint32_t, uint32_t> &spec) {
        if (!m) return std::string("-");
        std::string s = m->name, c;
        for (auto [id, v] : spec)       // (by number: warm.json's names must not follow the order of a shader's includes)
            if (std::any_of(m->overrides.begin(), m->overrides.end(), [&](const auto &o) { return o.first == id; }))
                c += (c.empty() ? "" : ",") + std::to_string(id) + "=" + std::to_string((int32_t)v);
        return c.empty() ? s : s + "[" + c + "]";
    };
    if (p->compute) return name(p->cs.get(), p->csSpec);
    return name(p->vs.get(), p->vsSpec) + "+" + name(p->fs.get(), p->fsSpec);
}
bool pipelinesAsync = false;
int pipelinesPending = 0;
int tally[cCounts];
struct Ticket { std::shared_ptr<VkPipeline_T *> p; size_t variant; std::string name; double t0; };
// The page's notes (page/diag.js): what is being done, before it is done, for the next visit to show if this one dies.
EM_JS(void, vkw_note_step, (const char *what, int gpuMB, int usedMB), { Module.satGraphics = gpuMB, Module.satProgram = usedMB; window.Diag?.step(UTF8ToString(what)); });
EM_JS(void, vkw_note_pipe, (const char *name, int begins, int gpuMB), { Module.satGraphics = gpuMB; window.Diag?.pipe(UTF8ToString(name), begins); });
EM_JS(void, vkw_note_gpu, (int gpuMB), { Module.satGraphics = gpuMB; });
static int gpuMB() { return (int)(g_gpuBytes >> 20); }
extern "C" int vkw_gpu_mb() { return gpuMB(); }
extern "C" void vkwStep(const char *what) { if (emscripten_is_main_browser_thread()) vkw_note_step(what, gpuMB(), (int)((uintptr_t)sbrk(0) >> 20)); }
static void *ticket(VkPipeline p, size_t variant, const std::string &name)
{
    ++pipelinesPending, ++tally[cBegun];
    if (vkw_trace()) logf(0, "compile: %s", p->key.c_str());
    vkw_note_pipe(name.c_str(), 1, gpuMB());
    return new Ticket{p->self, variant, name, emscripten_get_now()};
}
static void warmBack(VkPipeline p, double ms);
static void settled(Ticket *t, bool ok, WGPUStringView msg)
{
    --pipelinesPending, ++tally[cDone];
    vkw_wake(0);
    vkw_note_pipe(t->name.c_str(), 0, gpuMB());
    if (*t->p) warmBack(*t->p, emscripten_get_now() - t->t0);
    startQueued();
    if (!ok) logf(3, "[webgpu] %s: %.*s", t->name.c_str(), (int)msg.length, msg.data);
    else if (vkw_trace()) logf(0, "pipeline %s: %.0f ms, %d to go", t->name.c_str(), emscripten_get_now() - t->t0, pipelinesPending);
    delete t;
}
static void madeCompute(WGPUCreatePipelineAsyncStatus s, WGPUComputePipeline cp, WGPUStringView msg, void *ud, void *)
{
    auto *t = (Ticket *)ud;
    VkPipeline p = *t->p;
    if (p) p->pending = false;
    if (p && !p->cp) { if (cp) p->cp = cp; else p->failed = true; }
    else if (cp) wgpuComputePipelineRelease(cp);
    settled(t, s == WGPUCreatePipelineAsyncStatus_Success, msg);
}
static void madeRender(WGPUCreatePipelineAsyncStatus s, WGPURenderPipeline rp, WGPUStringView msg, void *ud, void *)
{
    auto *t = (Ticket *)ud;
    VkPipeline p = *t->p;
    if (p) p->rp[t->variant].pending = false;
    if (p && !p->rp[t->variant].p) p->rp[t->variant].p = rp;
    else if (rp) wgpuRenderPipelineRelease(rp);
    settled(t, s == WGPUCreatePipelineAsyncStatus_Success, msg);
}
bool prepare(VkPipeline p)
{
    if (p->failed) return false;
    if (p->layout && (!p->compute || p->cp || (pipelinesAsync && p->pending))) return true;
    if (p->compute)
    {
        if (!p->cs) { p->failed = true; return false; }
        if (!p->layout) p->layout = pipeLayout({{p->cs.get(), WGPUShaderStage_Compute}});
        Constants c;
        c.fill(*p->cs, p->csSpec);
        WGPUComputePipelineDescriptor d{};
        d.label = sv(p->cs->name);
        d.layout = p->layout->layout;
        d.compute.module = p->cs->get();
        d.compute.entryPoint = sv("main");
        d.compute.constantCount = c.e.size();
        d.compute.constants = c.e.data();
        if (pipelinesAsync)
        {
            WGPUCreateComputePipelineAsyncCallbackInfo ci{};
            ci.mode = WGPUCallbackMode_AllowSpontaneous, ci.callback = madeCompute;
            ci.userdata1 = ticket(p, 0, pipelineName(p));
            p->pending = true;
            wgpuDeviceCreateComputePipelineAsync(dev(), &d, ci);
            return true;
        }
        p->cp = wgpuDeviceCreateComputePipeline(dev(), &d);     // needed now, whether or not one is on its way
        return p->cp != nullptr;
    }
    if (!p->vs) { p->failed = true; return false; }
    p->layout = pipeLayout({{p->vs.get(), WGPUShaderStage_Vertex}, {p->fs.get(), WGPUShaderStage_Fragment}});
    return true;
}
static WGPUCompareFunction cmp(VkCompareOp o) { return (WGPUCompareFunction)(WGPUCompareFunction_Never + (int)[](VkCompareOp v) {
    switch (v) { case VK_COMPARE_OP_NEVER: return 0; case VK_COMPARE_OP_LESS: return 1; case VK_COMPARE_OP_EQUAL: return 2;
        case VK_COMPARE_OP_LESS_OR_EQUAL: return 3; case VK_COMPARE_OP_GREATER: return 4; case VK_COMPARE_OP_NOT_EQUAL: return 5;
        case VK_COMPARE_OP_GREATER_OR_EQUAL: return 6; default: return 7; } }(o)); }
static WGPUStencilOperation sop(VkStencilOp o)
{
    switch (o)
    {
    case VK_STENCIL_OP_ZERO: return WGPUStencilOperation_Zero;
    case VK_STENCIL_OP_REPLACE: return WGPUStencilOperation_Replace;
    case VK_STENCIL_OP_INVERT: return WGPUStencilOperation_Invert;
    case VK_STENCIL_OP_INCREMENT_AND_CLAMP: return WGPUStencilOperation_IncrementClamp;
    case VK_STENCIL_OP_DECREMENT_AND_CLAMP: return WGPUStencilOperation_DecrementClamp;
    case VK_STENCIL_OP_INCREMENT_AND_WRAP: return WGPUStencilOperation_IncrementWrap;
    case VK_STENCIL_OP_DECREMENT_AND_WRAP: return WGPUStencilOperation_DecrementWrap;
    default: return WGPUStencilOperation_Keep;
    }
}
static WGPUBlendFactor bf(VkBlendFactor f)
{
    switch (f)
    {
    case VK_BLEND_FACTOR_ZERO: return WGPUBlendFactor_Zero;
    case VK_BLEND_FACTOR_SRC_COLOR: return WGPUBlendFactor_Src;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR: return WGPUBlendFactor_OneMinusSrc;
    case VK_BLEND_FACTOR_DST_COLOR: return WGPUBlendFactor_Dst;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR: return WGPUBlendFactor_OneMinusDst;
    case VK_BLEND_FACTOR_SRC_ALPHA: return WGPUBlendFactor_SrcAlpha;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return WGPUBlendFactor_OneMinusSrcAlpha;
    case VK_BLEND_FACTOR_DST_ALPHA: return WGPUBlendFactor_DstAlpha;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return WGPUBlendFactor_OneMinusDstAlpha;
    default: return WGPUBlendFactor_One;
    }
}
static WGPUBlendOperation bo(VkBlendOp o)
{
    switch (o)
    {
    case VK_BLEND_OP_SUBTRACT: return WGPUBlendOperation_Subtract;
    case VK_BLEND_OP_REVERSE_SUBTRACT: return WGPUBlendOperation_ReverseSubtract;
    case VK_BLEND_OP_MIN: return WGPUBlendOperation_Min;
    case VK_BLEND_OP_MAX: return WGPUBlendOperation_Max;
    default: return WGPUBlendOperation_Add;
    }
}
static WGPUVertexFormat vf(VkFormat f)
{
    switch (f)
    {
    case VK_FORMAT_R32_SFLOAT: return WGPUVertexFormat_Float32;
    case VK_FORMAT_R32G32_SFLOAT: return WGPUVertexFormat_Float32x2;
    case VK_FORMAT_R32G32B32_SFLOAT: return WGPUVertexFormat_Float32x3;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return WGPUVertexFormat_Float32x4;
    case VK_FORMAT_R32_UINT: return WGPUVertexFormat_Uint32;
    case VK_FORMAT_R32G32B32A32_UINT: return WGPUVertexFormat_Uint32x4;
    case VK_FORMAT_R8G8B8A8_UNORM: return WGPUVertexFormat_Unorm8x4;
    default: logf(2, "vertex format %d is not mapped", (int)f); return WGPUVertexFormat_Float32;
    }
}
WGPURenderPipeline renderPipeline(VkPipeline p, float bias, float clamp, float slope)
{
    if (!prepare(p)) return nullptr;
    VkPipeline_T::Variant *old = nullptr;
    for (auto &v : p->rp)
        if (v.bias == bias && v.clamp == clamp && v.slope == slope)
        {
            if (v.p || !v.pending || pipelinesAsync) return v.p;
            old = &v;                                   // needed now, and still on its way
        }
    Constants vc, fc;
    vc.fill(*p->vs, p->vsSpec);
    std::vector<WGPUVertexAttribute> attrs(p->va.size());
    std::vector<WGPUVertexBufferLayout> bufs;
    size_t at = 0;
    uint32_t maxB = 0;
    for (auto &b : p->vb) maxB = std::max(maxB, b.binding + 1);
    bufs.resize(maxB);
    for (uint32_t i = 0; i < maxB; ++i)
    {
        bufs[i].stepMode = WGPUVertexStepMode_Vertex;
        const size_t first = at;
        for (auto &a : p->va)
            if (a.binding == i) attrs[at].format = vf(a.format), attrs[at].offset = a.offset, attrs[at].shaderLocation = a.location, ++at;
        bufs[i].attributes = attrs.data() + first;
        bufs[i].attributeCount = at - first;
    }
    for (auto &b : p->vb)
    {
        bufs[b.binding].arrayStride = b.stride;
        bufs[b.binding].stepMode = b.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
    }
    WGPURenderPipelineDescriptor d{};
    std::string label = p->vs->name + "+" + (p->fs ? p->fs->name : "-");
    d.label = sv(label);
    d.layout = p->layout->layout;
    d.vertex.module = p->vs->get();
    d.vertex.entryPoint = sv("main");
    d.vertex.constantCount = vc.e.size();
    d.vertex.constants = vc.e.data();
    d.vertex.bufferCount = bufs.size();
    d.vertex.buffers = bufs.data();
    switch (p->topology)
    {
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: d.primitive.topology = WGPUPrimitiveTopology_TriangleStrip; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: d.primitive.topology = WGPUPrimitiveTopology_LineList; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: d.primitive.topology = WGPUPrimitiveTopology_LineStrip; break;
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
        d.primitive.topology = p->vs->points ? WGPUPrimitiveTopology_TriangleList : WGPUPrimitiveTopology_PointList;
        break;
    default: d.primitive.topology = WGPUPrimitiveTopology_TriangleList; break;
    }
    d.primitive.frontFace = p->raster.frontFace == VK_FRONT_FACE_CLOCKWISE ? WGPUFrontFace_CW : WGPUFrontFace_CCW;
    const bool pts = p->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    d.primitive.cullMode = pts || p->raster.cullMode == VK_CULL_MODE_NONE ? WGPUCullMode_None
                         : p->raster.cullMode == VK_CULL_MODE_FRONT_BIT ? WGPUCullMode_Front : WGPUCullMode_Back;
    d.multisample.count = (uint32_t)p->samples;
    d.multisample.mask = 0xFFFFFFFFu;
    WGPUDepthStencilState ds{};
    if (p->depthFormat != WGPUTextureFormat_Undefined)
    {
        const bool test = p->hasDs && p->ds.depthTestEnable;
        ds.format = p->depthFormat;
        ds.depthWriteEnabled = test && p->ds.depthWriteEnable ? WGPUOptionalBool_True : WGPUOptionalBool_False;
        ds.depthCompare = test ? cmp(p->ds.depthCompareOp) : WGPUCompareFunction_Always;
        auto face = [&](const VkStencilOpState &s) {
            WGPUStencilFaceState f{};
            f.compare = p->hasDs && p->ds.stencilTestEnable ? cmp(s.compareOp) : WGPUCompareFunction_Always;
            f.failOp = sop(s.failOp), f.depthFailOp = sop(s.depthFailOp), f.passOp = sop(s.passOp);
            if (!p->hasDs || !p->ds.stencilTestEnable) f.failOp = f.depthFailOp = f.passOp = WGPUStencilOperation_Keep;
            return f;
        };
        ds.stencilFront = face(p->ds.front);
        ds.stencilBack = face(p->ds.back);
        ds.stencilReadMask = p->hasDs && p->ds.stencilTestEnable ? p->ds.front.compareMask : 0xFFFFFFFFu;
        ds.stencilWriteMask = p->hasDs && p->ds.stencilTestEnable ? p->ds.front.writeMask : 0xFFFFFFFFu;
        if (d.primitive.topology == WGPUPrimitiveTopology_TriangleList || d.primitive.topology == WGPUPrimitiveTopology_TriangleStrip)
            ds.depthBias = (int32_t)bias, ds.depthBiasSlopeScale = slope, ds.depthBiasClamp = clamp;
        d.depthStencil = &ds;
    }
    WGPUFragmentState fs{};
    std::vector<WGPUColorTargetState> targets(p->colorFormats.size());
    std::vector<WGPUBlendState> blends(p->colorFormats.size());
    if (p->fs)
    {
        fc.fill(*p->fs, p->fsSpec);
        for (size_t i = 0; i < targets.size(); ++i)
        {
            targets[i].format = p->colorFormats[i];
            VkPipelineColorBlendAttachmentState b{};
            b.colorWriteMask = 0xF;
            if (i < p->blend.size()) b = p->blend[i];
            const bool out = std::find(p->fs->outputs.begin(), p->fs->outputs.end(), (uint32_t)i) != p->fs->outputs.end();
            targets[i].writeMask = out ? (WGPUColorWriteMask)(b.colorWriteMask & 0xF) : WGPUColorWriteMask_None;
            if (b.blendEnable && out)
            {
                blends[i].color = {bo(b.colorBlendOp), bf(b.srcColorBlendFactor), bf(b.dstColorBlendFactor)};
                blends[i].alpha = {bo(b.alphaBlendOp), bf(b.srcAlphaBlendFactor), bf(b.dstAlphaBlendFactor)};
                targets[i].blend = &blends[i];
            }
        }
        fs.module = p->fs->get(p->depthFormat == WGPUTextureFormat_Undefined || p->depthFormat == WGPUTextureFormat_Stencil8);
        fs.entryPoint = sv("main");
        fs.constantCount = fc.e.size();
        fs.constants = fc.e.data();
        fs.targetCount = targets.size();
        fs.targets = targets.data();
        d.fragment = &fs;
    }
    else if (!targets.empty())      // no fragment shader in a pass with colours (the sky tiles' stencil): WebGPU wants them named
    {
        static WGPUShaderModule nothing;
        if (!nothing)
        {
            WGPUShaderSourceWGSL w{};
            w.chain.sType = WGPUSType_ShaderSourceWGSL;
            w.code = sv("@fragment fn main() {}");
            WGPUShaderModuleDescriptor md{};
            md.nextInChain = &w.chain;
            nothing = wgpuDeviceCreateShaderModule(dev(), &md);
        }
        for (size_t i = 0; i < targets.size(); ++i) targets[i].format = p->colorFormats[i], targets[i].writeMask = WGPUColorWriteMask_None;
        fs.module = nothing;
        fs.entryPoint = sv("main");
        fs.targetCount = targets.size();
        fs.targets = targets.data();
        d.fragment = &fs;
    }
    if (pipelinesAsync)
    {
        p->rp.push_back({bias, clamp, slope, nullptr, true});
        WGPUCreateRenderPipelineAsyncCallbackInfo ci{};
        ci.mode = WGPUCallbackMode_AllowSpontaneous, ci.callback = madeRender;
        ci.userdata1 = ticket(p, p->rp.size() - 1, pipelineName(p));
        wgpuDeviceCreateRenderPipelineAsync(dev(), &d, ci);
        return nullptr;
    }
    WGPURenderPipeline rp = wgpuDeviceCreateRenderPipeline(dev(), &d);
    if (old) old->p = rp;
    else p->rp.push_back({bias, clamp, slope, rp});
    return rp;
}
bool stillMade(VkPipeline p)
{
    if (p->compute) return p->pending && !p->cp;
    for (auto &v : p->rp) if (v.pending && !v.p) return true;
    return false;
}
struct Queued { std::shared_ptr<VkPipeline_T *> self; int rank = -2, turn = 0; double t0 = 0; };
static std::deque<Queued> g_queued;
static std::vector<Queued> g_started;                   // sent to the browser, not all of them back
static std::mutex g_queuedLock;                         // the app may create a pipeline on a worker thread
EM_JS(int, vkw_prewarm_js, (), { return Module.vkwPrewarm | 0; });
static std::atomic<int> g_prewarm{0};                   // (a worker's Module has not got it: read once, by startEarly)
static int vkw_prewarm() { return g_prewarm; }
// Where web/page/warm.json has this pipeline ("name|state", or "name|" for a compute shader): 1000 x its round + its place in
// it; -1 nowhere (built when it is first used, if ever). A name there without specialization constants stands for every set of
// them, a render pipeline without a state for every state.
EM_JS(int, vkw_warm_rank, (const char *key), {
    const w = Module.vkwWarm;
    if (!w) return 0;
    const k = UTF8ToString(key), n = k.slice(0, k.indexOf('|') + 1), all = x => x.replace(/[[][^[]*?]/g, '');
    return w.rank.get(k) ?? w.rank.get(all(k)) ?? w.rank.get(n) ?? w.rank.get(all(n)) ?? -1;
});
// The i-th line of a round of warm.json, "name ms state" (malloc'd), or null past its end.
EM_JS(char *, vkw_warm_line, (int round, int i), { const l = Module.vkwWarm?.rounds[round]?.[i]; return l ? stringToNewUTF8(l) : 0; });
EM_JS(void, vkw_warm_fetch, (int round), {
    const l = Module.vkwWarm?.rounds[round] || [];
    Module.webFiles?.ahead('/app', [...new Set(l.flatMap(x => x.split(' ')[0].replace(/[[][^[]*?]/g, '').split('+')))].filter(x => x !== '-').map(x => `shaders/${x}.spv`));
});
static std::string fullName(VkPipeline p) { return pipelineName(p) + "|" + stateText(p); }
static int rankOf(VkPipeline p) { return vkw_warm_rank(fullName(p).c_str()); }
// Whose turn is first: the order of the list, but for the longest (a mode waits for all of its rounds, and ends with
// whichever of those is started last). Not in the last round: nothing waits for that one.
static double warmMs(int rank);
// A phone's switches (rounds 4 to 7, vkwWarmSoon): someone waits for them, so before that one.
constexpr int kRounds = 8;
static int turnOf(int rank) { return rank >= 4000 ? 2000 + (rank - 4000) / 1000 * 100 + rank % 1000 : rank >= 0 && rank < 3000 && warmMs(rank) >= 10000 ? rank - 3000 : rank; }
static int g_rounds = 0;                                // the rounds wanted so far, a bit each (vkwWarm)
static bool inRounds(int rank, int rounds) { return rank >= 0 && (rounds >> rank / 1000 & 1); }
static int g_most = 0;                                  // compiles at a time
static std::deque<std::pair<int, int>> g_soon;          // lines (round, place) whose turn to be read has not come (vkwWarmSoon)
EM_JS(int, vkw_test_textures, (), { return Module.vkwTextures | 0; });
// Whether using this pipeline now would not make anyone wait. (One that is not built ahead is made on its first use, so: yes.)
extern "C" int webPipelineMade(VkPipeline p)
{
    static const bool ahead = vkw_prewarm() > 0;
    if (!p || !ahead || p->failed) return 1;
    if (p->compute ? !!p->cp : std::any_of(p->rp.begin(), p->rp.end(), [](auto &v) { return !!v.p; })) return 1;
    return rankOf(p) < 0;
}
static void queuePipeline(VkPipeline p)
{
    std::lock_guard<std::mutex> l(g_queuedLock);
    g_queued.push_back({p->self});
}
void startQueued()
{
    if (vkw_prewarm() <= 0) return;
    if (!g_most) g_most = vkw_prewarm();
    while (pipelinesPending < g_most)
    {
        std::shared_ptr<VkPipeline_T *> s;
        {
            std::lock_guard<std::mutex> l(g_queuedLock);
            std::erase_if(g_queued, [](const Queued &q) { return !*q.self; });
            auto best = g_queued.end();
            for (auto it = g_queued.begin(); it != g_queued.end(); ++it)
            {
                if (it->rank == -2) it->rank = rankOf(*it->self), it->turn = turnOf(it->rank);
                if (inRounds(it->rank, g_rounds) && (best == g_queued.end() || it->turn < best->turn)) best = it;
            }
            if (best == g_queued.end()) return;
            s = best->self;
            best->t0 = emscripten_get_now();
            g_started.push_back(*best);
            g_queued.erase(best);
        }
        VkPipeline p = *s;
        if (!p || p->failed || p->layout) continue;     // gone, or a submit was first
        const bool was = std::exchange(pipelinesAsync, true);
        if (p->compute) prepare(p);
        else if (const auto &r = p->raster; !p->dynBias || r.depthBiasSlopeFactor)      // (a bias set while drawing: with the one the app names here)
        {
            if (r.depthBiasEnable) renderPipeline(p, r.depthBiasConstantFactor, r.depthBiasClamp, r.depthBiasSlopeFactor);
            else renderPipeline(p, 0.f, 0.f, 0.f);
        }
        pipelinesAsync = was;
    }
}

// What the lines of warm.json are expected to take (by rank), and what those that are back did take.
static std::map<int, double> g_warm;
static double g_warmTook = 0, g_warmMeant = 0;
static double warmMs(int rank) { const auto it = g_warm.find(rank); return it == g_warm.end() ? 0 : it->second; }
static void warmBack(VkPipeline p, double ms)
{
    const double meant = warmMs(rankOf(p));
    if (meant >= 1000) g_warmTook += ms, g_warmMeant += meant;
}
// How long until every pipeline of these rounds of warm.json (a bit each) is compiled: how many are left, and the seconds
// that should take on this computer (as much slower or faster than warm.json's times as the ones already back were).
// Whether a pipeline (without depth bias) can be used in this frame; starts it when nothing has, and never waits for it.
extern "C" int vkwReady(VkPipeline p)
{
    if (!p) return 0;
    const bool was = std::exchange(pipelinesAsync, true);
    const bool made = p->compute ? prepare(p) && p->cp : renderPipeline(p, 0.f, 0.f, 0.f) != nullptr;
    pipelinesAsync = was;
    return made;
}
extern "C" int vkwPipelinesLeft(int rounds, double *seconds)
{
    if (seconds) *seconds = 0;
    if (vkw_prewarm() <= 0) return 0;
    std::lock_guard<std::mutex> l(g_queuedLock);
    std::erase_if(g_started, [](const Queued &q) { return !*q.self || !stillMade(*q.self); });
    const double speed = (g_warmTook + 10000) / (g_warmMeant + 10000), now = emscripten_get_now();
    int n = 0;
    double longest = 0, sum = 0;
    auto add = [&](int rank, double since) {
        const double all = std::max(warmMs(rank), 20.0) * speed, left = std::max(all - since, all * 0.05);
        longest = std::max(longest, left), sum += left, ++n;
    };
    for (auto &q : g_started) if (inRounds(q.rank, rounds)) add(q.rank, now - q.t0);
    for (auto &q : g_queued)
    {
        if (!*q.self) continue;
        if (q.rank == -2) q.rank = rankOf(*q.self), q.turn = turnOf(q.rank);
        if (inRounds(q.rank, rounds) && !(*q.self)->layout) add(q.rank, 0);
    }
    for (const auto &[r, i] : g_soon) if (rounds >> r & 1) add(1000 * r + i, 0);
    if (seconds) *seconds = std::max(longest, sum / std::max(g_most, 1)) / 1000;
    return n;
}

// ------------------------------------------------------------------------------------------------ bind groups
static WGPUTextureView dummyView(const Binding &b)
{
    static std::map<std::string, WGPUTextureView> cache;
    char k[64];
    snprintf(k, sizeof k, "%d:%d:%d:%d", b.kind, (int)b.dim, (int)b.sample, (int)b.format);
    auto &v = cache[k];
    if (v) return v;
    WGPUTextureDescriptor d{};
    d.dimension = b.dim == WGPUTextureViewDimension_3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
    d.size = {1, 1, b.dim == WGPUTextureViewDimension_Cube ? 6u : 1u};
    d.mipLevelCount = 1;
    d.sampleCount = b.multisampled ? 4 : 1;
    if (b.kind == Binding::Image) d.format = b.format, d.usage = WGPUTextureUsage_StorageBinding;
    else
    {
        d.format = b.sample == WGPUTextureSampleType_Uint ? WGPUTextureFormat_R32Uint
                 : b.sample == WGPUTextureSampleType_Depth ? WGPUTextureFormat_Depth32Float : WGPUTextureFormat_RGBA8Unorm;
        d.usage = WGPUTextureUsage_TextureBinding | (b.multisampled ? WGPUTextureUsage_RenderAttachment : WGPUTextureUsage_None);
    }
    WGPUTexture t = wgpuDeviceCreateTexture(dev(), &d);
    WGPUTextureViewDescriptor vd{};
    vd.dimension = b.dim;
    vd.mipLevelCount = 1;
    vd.arrayLayerCount = d.dimension == WGPUTextureDimension_3D ? 1 : d.size.depthOrArrayLayers;
    v = wgpuTextureCreateView(t, &vd);
    return v;
}
static WGPUBuffer dummyBuffer()
{
    static WGPUBuffer b;
    if (!b)
    {
        WGPUBufferDescriptor d{};
        d.size = 65536;
        d.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_Storage;
        b = wgpuDeviceCreateBuffer(dev(), &d);
    }
    return b;
}
static WGPUSampler dummySampler(bool compare)
{
    static WGPUSampler s[2];
    if (!s[compare])
    {
        WGPUSamplerDescriptor d{};
        d.addressModeU = d.addressModeV = d.addressModeW = WGPUAddressMode_ClampToEdge;
        d.magFilter = d.minFilter = WGPUFilterMode_Linear;
        d.mipmapFilter = WGPUMipmapFilterMode_Linear;
        d.lodMaxClamp = 32.f;
        d.maxAnisotropy = 1;
        if (compare) d.compare = WGPUCompareFunction_Less;
        s[compare] = wgpuDeviceCreateSampler(dev(), &d);
    }
    return s[compare];
}
// The texture an image's copy lives in, for shaders that read what they also write (commands.cpp, refreshCopy).
static WGPUTexture copyOf(VkImage m)
{
    if (m->was) return m->was;
    WGPUTextureDescriptor d{};
    d.dimension = m->is3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
    d.size = {std::max(1u, m->w >> m->shrink), std::max(1u, m->h >> m->shrink), m->is3D ? m->d : m->layers};
    d.format = m->wf, d.mipLevelCount = m->mips, d.sampleCount = 1;
    d.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    return m->was = wgpuDeviceCreateTexture(dev(), &d);
}
static bool writtenHere(VkDescriptorSet set, GroupLayout *gl, VkImageView v)
{
    for (const Binding &b : gl->bindings)
    {
        if (b.kind != Binding::Image || b.access == WGPUStorageTextureAccess_ReadOnly) continue;
        const uint32_t bn = b.binding;
        auto it = set->slots.find((bn >= 100 ? (bn - 100) / 8 : bn) * 64 + (bn >= 100 ? (bn - 100) % 8 : 0));
        if (it == set->slots.end() || !it->second.view || it->second.view->img != v->img) continue;
        const auto &w = it->second.view->desc, &r = v->desc;
        const uint32_t rMips = r.mipLevelCount == WGPU_MIP_LEVEL_COUNT_UNDEFINED ? 64 : r.mipLevelCount;
        const uint32_t rLay = r.arrayLayerCount == WGPU_ARRAY_LAYER_COUNT_UNDEFINED ? 4096 : r.arrayLayerCount;
        const uint32_t wLay = w.arrayLayerCount == WGPU_ARRAY_LAYER_COUNT_UNDEFINED ? 4096 : w.arrayLayerCount;
        if (w.baseMipLevel >= r.baseMipLevel && w.baseMipLevel < r.baseMipLevel + rMips &&
            w.baseArrayLayer < r.baseArrayLayer + rLay && r.baseArrayLayer < w.baseArrayLayer + wLay) return true;
    }
    return false;
}
// Puts `tail` behind `head` in one GPU buffer, for a shader with more storage buffers than the browser allows. Their
// contents are NOT carried over: only for buffers cleared and written again every frame.
static uint64_t g_joinEpoch = 0;
static void joinBuffers(VkBuffer head, VkBuffer tail, uint64_t at)
{
    if (head->shadow || tail->shadow || head->joined || at < head->size) { logf(2, "two buffers could not be joined"); return; }
    WGPUBufferDescriptor d{};
    d.size = at + tail->size;
    d.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst | WGPUBufferUsage_Storage;
    WGPUBuffer g = wgpuDeviceCreateBuffer(dev(), &d);
    land();
    for (VkBuffer b : {head, tail})
    {
        if (b->gpu) wgpuBufferRelease(b->gpu);      // not destroyed: commands already recorded may name it
        b->gpu = g, b->joined = true;
    }
    wgpuBufferAddRef(g);
    tail->base = at;
    ++g_joinEpoch;      // every bind group made so far may hold the old buffers
}
VkDescriptorSet_T::Group &bindGroup(VkDescriptorSet set, GroupLayout *gl)
{
    if (set->epoch != g_joinEpoch) set->invalidate(), set->epoch = g_joinEpoch;
    for (auto &g : set->groups)
        if (g.layout == gl) return g;
    for (const Binding &b : gl->bindings)
        if (b.kind == Binding::Join)
        {
            VkBuffer t = set->slots[b.binding * 64].buf, h = set->slots[b.joinTo * 64].buf;
            if (t && h && !t->joined) joinBuffers(h, t, b.joinAt), set->invalidate(), set->epoch = g_joinEpoch;
        }
    VkDescriptorSet_T::Group g{gl, nullptr, {}, {}, {}, {}, {}};
    std::vector<WGPUBindGroupEntry> es;
    for (const Binding &b : gl->bindings)
    {
        if (b.kind == Binding::Join) continue;
        WGPUBindGroupEntry e{};
        e.binding = b.binding;
        uint32_t bn = b.copyOf >= 0 ? (uint32_t)b.copyOf : b.binding >= kSamplerShift ? b.binding - kSamplerShift : b.binding, el = 0;
        if (bn >= 100) el = (bn - 100) % 8, bn = (bn - 100) / 8;    // an array of combined samplers, one binding each
        auto it = set->slots.find(bn * 64 + el);
        const VkDescriptorSet_T::Slot *s = it == set->slots.end() ? nullptr : &it->second;
        bool missing = false;
        switch (b.kind)
        {
        case Binding::Uniform: case Binding::StorageRo: case Binding::StorageRw:
            if (s && s->buf)
            {
                e.buffer = gpuOf(s->buf);
                e.offset = s->buf->base + s->off;
                e.size = s->range == VK_WHOLE_SIZE ? s->buf->size - s->off : std::min<uint64_t>((s->range + 15) & ~15ull, s->buf->size - s->off);
                for (const Binding &t : gl->bindings)       // a buffer joined behind this one is reached through it
                    if (t.kind == Binding::Join && t.joinTo == b.binding) e.size = t.joinAt + set->slots[t.binding * 64].buf->size;
                if (b.kind == Binding::Uniform) e.size = std::min<uint64_t>(e.size, caps.lim.maxUniformBufferBindingSize);
                // (kTailSlack: WebGPU wants room for one element of a struct's last, unsized array; Vulkan does not)
                else if (!s->buf->joined && (s->buf->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) && s->off + e.size == s->buf->size &&
                         e.size + kTailSlack <= caps.lim.maxStorageBufferBindingSize) e.size += kTailSlack;
                if (s->buf->shadow)
                {
                    g.host.push_back(s->buf);
                    if (b.kind == Binding::StorageRw) g.hostWritten.push_back(s->buf), s->buf->gpuWritten = true;
                }
            }
            else missing = true, e.buffer = dummyBuffer(), e.size = 65536;
            break;
        case Binding::Sampler: case Binding::SamplerCmp:
            if (s && s->smp) e.sampler = s->smp->smp;
            for (uint32_t o : b.alsoFor)
            {
                auto ot = set->slots.find((o - kSamplerShift) * 64);
                static std::set<uint32_t> said;
                if (s && s->smp && ot != set->slots.end() && ot->second.smp && ot->second.smp->state != s->smp->state && said.insert(o).second)
                    logf(2, "bindings %u and %u share a sampler, but the app binds two different ones", o - kSamplerShift, bn);
            }
            if (!s || !s->smp) missing = true, e.sampler = dummySampler(b.kind == Binding::SamplerCmp);
            break;
        case Binding::Texture: case Binding::Image:
            if (s && s->view)
            {
                if (b.copyOf >= 0)
                {
                    WGPUTextureViewDescriptor vd = s->view->desc;
                    vd.mipLevelCount = 1;
                    g.own.push_back(e.textureView = wgpuTextureCreateView(copyOf(s->view->img), &vd));
                    g.copied.push_back(s->view);
                    break;
                }
                // Sampled and written by one dispatch: Vulkan lets a shader hold both as long as it does not read what it
                // writes (the Sun's table: one pass reads the layers the pass before wrote, and writes others). WebGPU
                // does not: the shader reads a copy made just before the dispatch.
                if (b.kind == Binding::Texture && writtenHere(set, gl, s->view))
                {
                    const VkImage m = s->view->img;
                    logf(0, "binding %u samples a texture the same dispatch writes (%ux%ux%u, mip %u): it reads a copy", bn, m->w, m->h,
                         m->is3D ? m->d : m->layers, s->view->desc.baseMipLevel);
                    g.own.push_back(e.textureView = wgpuTextureCreateView(copyOf(m), &s->view->desc));
                    g.copied.push_back(s->view);
                    break;
                }
                e.textureView = s->view->get(b.kind == Binding::Image);
                if (const WGPUTextureFormat vf = s->view->desc.format; !b.var.empty() && s->smp &&
                    (vf == WGPUTextureFormat_R32Float || vf == WGPUTextureFormat_RG32Float || vf == WGPUTextureFormat_RGBA32Float))
                {
                    const Float32Texture *f = float32Texture(b.var);
                    static std::set<std::string> said;
                    if ((b.sample == WGPUTextureSampleType_Float || f) && (!f || f->linear != s->smp->linear || f->repeat != s->smp->repeat) && said.insert(b.var).second)
                        logf(2, "%s is a 32-bit float texture with a %s, %s sampler: kFloat32Textures (resources.cpp) must say so, for devices that cannot filter it",
                             b.var.c_str(), s->smp->linear ? "linear" : "nearest", s->smp->repeat ? "repeating" : "clamped");
                }
                if (b.kind == Binding::Image && b.access != WGPUStorageTextureAccess_ReadOnly) g.written.push_back(s->view->img);
            }
            else missing = true, e.textureView = dummyView(b);
            break;
        }
        if (missing) logf(1, "binding %u was never written: using a stand-in", bn);
        es.push_back(e);
    }
    WGPUBindGroupDescriptor d{};
    d.layout = gl->layout;
    d.entryCount = es.size();
    d.entries = es.data();
    g.group = wgpuDeviceCreateBindGroup(dev(), &d);
    set->groups.push_back(std::move(g));
    return set->groups.back();
}
} // namespace vkw

using namespace vkw;

void VkDescriptorSet_T::invalidate()
{
    if (!groups.empty()) land();
    for (auto &g : groups)
    {
        wgpuBindGroupRelease(g.group);
        for (WGPUTextureView v : g.own) wgpuTextureViewRelease(v);
    }
    groups.clear();
}
WGPUTextureView VkImageView_T::get(bool oneMip)
{
    if (turn != img->turn)
    {
        land();
        if (view) wgpuTextureViewRelease(view);
        if (single) wgpuTextureViewRelease(single);
        view = single = nullptr, turn = img->turn;
    }
    WGPUTextureView &v = oneMip && desc.mipLevelCount > 1 ? single : view;
    if (!v)
    {
        WGPUTextureViewDescriptor d = desc;
        if (oneMip) d.mipLevelCount = 1;
        v = wgpuTextureCreateView(img->tex, &d);
    }
    return v;
}

// ------------------------------------------------------------------------------------------------ instance, device
static VkPipeline takeSpare(VkPipeline p);              // a pipeline that is or was the same as p and that nobody has, or null
static bool makeSpare(VkPipeline p);                    // p is given up: kept for the next one that is the same
extern "C" {
VkResult vkCreateInstance(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *o) { initDevice(); *o = (VkInstance)1; return VK_SUCCESS; }
void vkDestroyInstance(VkInstance, const VkAllocationCallbacks *) {}
VkResult vkEnumerateInstanceLayerProperties(uint32_t *n, VkLayerProperties *) { *n = 0; return VK_SUCCESS; }
VkResult vkEnumerateInstanceExtensionProperties(const char *, uint32_t *n, VkExtensionProperties *) { *n = 0; return VK_SUCCESS; }
PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance, const char *) { return nullptr; }
PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice, const char *) { return nullptr; }
VkResult vkEnumeratePhysicalDevices(VkInstance, uint32_t *n, VkPhysicalDevice *p)
{
    if (p && *n) p[0] = (VkPhysicalDevice)1;
    *n = 1;
    return VK_SUCCESS;
}
EM_JS(int, vkw_adapter_name, (char *out, int cap), {
    const i = Module.webgpuAdapterInfo || {};
    const s = [i.description || i.device || i.architecture, i.vendor].filter(Boolean).join(' / ') || 'WebGPU';
    stringToUTF8(s, out, cap);
    return i.isFallbackAdapter ? 1 : 0;
});
void vkGetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties *p)
{
    *p = {};
    p->apiVersion = VK_API_VERSION_1_2;
    p->driverVersion = 1;
    p->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;   // the browser does not say: the app then starts in Planetarium
    vkw_adapter_name(p->deviceName, VK_MAX_PHYSICAL_DEVICE_NAME_SIZE);
    VkPhysicalDeviceLimits &l = p->limits;
    const WGPULimits &w = caps.lim;
    l.maxImageDimension1D = w.maxTextureDimension1D;
    l.maxImageDimension2D = l.maxImageDimensionCube = std::max(16384u, w.maxTextureDimension2D);   // larger ones are shrunk
    l.maxImageDimension3D = w.maxTextureDimension3D;
    l.maxImageArrayLayers = w.maxTextureArrayLayers;
    l.maxUniformBufferRange = (uint32_t)w.maxUniformBufferBindingSize;
    l.maxStorageBufferRange = (uint32_t)std::min<uint64_t>(w.maxStorageBufferBindingSize, 0xFFFFFFF0ull);
    l.maxPushConstantsSize = kPushBytes;
    l.maxMemoryAllocationCount = 1u << 20;
    l.maxSamplerAllocationCount = 4000;
    l.bufferImageGranularity = 1;
    l.maxBoundDescriptorSets = 4;
    // The app drops its terrain clipmap under 19 of each (SatelliteSimTerrainClip.cpp). Textures: the browser's limit.
    // Samplers: the shaders that have more than 16 share some (build_shaders.py, SHARED_SAMPLER).
    // (?textures=19 with web/tools/fold_shaders.py's shaders: the clipmap on the software adapter, for tests.)
    l.maxPerStageDescriptorSamplers = std::max(w.maxSampledTexturesPerShaderStage, (uint32_t)vkw_test_textures());
    l.maxPerStageDescriptorSampledImages = l.maxPerStageDescriptorSamplers;
    // Vulkan counts what a layout declares, WebGPU what the shader uses: pipelines are checked for real when they are made
    l.maxPerStageDescriptorUniformBuffers = l.maxPerStageDescriptorStorageBuffers = l.maxPerStageDescriptorStorageImages = 64;
    l.maxPerStageResources = 512;
    l.maxDescriptorSetSamplers = l.maxDescriptorSetSampledImages = l.maxDescriptorSetStorageImages = 256;
    l.maxDescriptorSetUniformBuffers = l.maxDescriptorSetStorageBuffers = 256;
    l.maxVertexInputAttributes = w.maxVertexAttributes;
    l.maxVertexInputBindings = w.maxVertexBuffers;
    l.maxVertexInputAttributeOffset = l.maxVertexInputBindingStride = 2048;
    l.maxVertexOutputComponents = l.maxFragmentInputComponents = 64;
    l.maxFragmentOutputAttachments = l.maxColorAttachments = w.maxColorAttachments;
    l.maxFragmentCombinedOutputResources = 64;
    l.maxComputeSharedMemorySize = w.maxComputeWorkgroupStorageSize;
    for (int i = 0; i < 3; ++i) l.maxComputeWorkGroupCount[i] = w.maxComputeWorkgroupsPerDimension;
    l.maxComputeWorkGroupInvocations = w.maxComputeInvocationsPerWorkgroup;
    l.maxComputeWorkGroupSize[0] = w.maxComputeWorkgroupSizeX;
    l.maxComputeWorkGroupSize[1] = w.maxComputeWorkgroupSizeY;
    l.maxComputeWorkGroupSize[2] = w.maxComputeWorkgroupSizeZ;
    l.maxDrawIndexedIndexValue = 0xFFFFFFFEu;
    l.maxDrawIndirectCount = 1;
    l.maxSamplerLodBias = 0.f;
    l.maxSamplerAnisotropy = 16.f;
    l.maxViewports = 1;
    l.maxViewportDimensions[0] = l.maxViewportDimensions[1] = w.maxTextureDimension2D;
    l.minMemoryMapAlignment = 64;
    l.minTexelBufferOffsetAlignment = 256;
    l.minUniformBufferOffsetAlignment = w.minUniformBufferOffsetAlignment;
    l.minStorageBufferOffsetAlignment = w.minStorageBufferOffsetAlignment;
    l.maxFramebufferWidth = l.maxFramebufferHeight = w.maxTextureDimension2D;
    l.maxFramebufferLayers = 1;
    l.framebufferColorSampleCounts = l.framebufferDepthSampleCounts = l.framebufferStencilSampleCounts = l.framebufferNoAttachmentsSampleCounts =
        l.sampledImageColorSampleCounts = l.sampledImageDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    l.sampledImageIntegerSampleCounts = l.storageImageSampleCounts = VK_SAMPLE_COUNT_1_BIT;
    l.timestampPeriod = vkw_timers() ? 1.f : 0.f;       // nanoseconds
    l.pointSizeRange[0] = 0.f, l.pointSizeRange[1] = 8192.f;      // points are quads here
    l.lineWidthRange[0] = l.lineWidthRange[1] = 1.f;
    l.optimalBufferCopyOffsetAlignment = 4;
    l.optimalBufferCopyRowPitchAlignment = 1;
    l.nonCoherentAtomSize = 4;
}
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2 *p) { vkGetPhysicalDeviceProperties(d, &p->properties); }
void vkGetPhysicalDeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures *f)
{
    *f = {};
    f->fullDrawIndexUint32 = f->independentBlend = f->samplerAnisotropy = f->fragmentStoresAndAtomics = f->shaderStorageImageExtendedFormats =
        f->largePoints = f->drawIndirectFirstInstance = VK_TRUE;
    f->shaderStorageImageReadWithoutFormat = f->shaderStorageImageWriteWithoutFormat = VK_FALSE;
    f->textureCompressionBC = caps.bc;
    f->textureCompressionASTC_LDR = caps.astc;
    f->drawIndirectFirstInstance = caps.indirectFirst;
}
void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2 *f) { vkGetPhysicalDeviceFeatures(d, &f->features); }
void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *p)
{
    *p = {};
    p->memoryTypeCount = 3;
    p->memoryTypes[0] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    p->memoryTypes[1] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1};
    p->memoryTypes[2] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1};
    p->memoryHeapCount = 2;
    p->memoryHeaps[0] = {8ull << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};   // the browser does not say: assume a mid-range card
    p->memoryHeaps[1] = {4ull << 30, 0};
}
void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice, uint32_t *n, VkQueueFamilyProperties *p)
{
    if (p && *n)
    {
        p[0] = {};
        p[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
        p[0].queueCount = 1;
        p[0].minImageTransferGranularity = {1, 1, 1};
    }
    *n = 1;
}
VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice, const char *, uint32_t *n, VkExtensionProperties *p)
{
    if (p && *n) { p[0] = {}; strcpy(p[0].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME); p[0].specVersion = 1; }
    *n = 1;
    return VK_SUCCESS;
}
void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat f, VkFormatProperties *p)
{
    *p = {};
    const FormatInfo i = formatInfo(f);
    if (i.f == WGPUTextureFormat_Undefined) return;
    VkFormatFeatureFlags o = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if (i.filter) o |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (i.storage) o |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if (i.depth || i.stencil) o |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (i.renderable)
    {
        o |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
        const bool f32 = f == VK_FORMAT_R32_SFLOAT || f == VK_FORMAT_R32G32_SFLOAT || f == VK_FORMAT_R32G32B32A32_SFLOAT;
        if (!i.integer && (!f32 || caps.float32Blendable)) o |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    }
    p->optimalTilingFeatures = o;
}
VkResult vkCreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo *, const VkAllocationCallbacks *, VkDevice *o) { *o = (VkDevice)1; startEarly(); return VK_SUCCESS; }
void vkDestroyDevice(VkDevice, const VkAllocationCallbacks *) {}
void vkGetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue *q) { *q = (VkQueue)1; }

// ------------------------------------------------------------------------------------------------ memory (VMA's names)
VkResult vmaCreateAllocator(const VmaAllocatorCreateInfo *, VmaAllocator *a) { *a = (VmaAllocator)1; return VK_SUCCESS; }
void vmaDestroyAllocator(VmaAllocator) {}
static void listed(VmaAllocation a)
{
    ++g_allocs;
    std::lock_guard<std::mutex> l(g_allocsLock);
    g_allocList.insert(a);
}
VkResult vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo *ci, const VmaAllocationCreateInfo *ai, VkBuffer *out, VmaAllocation *mem, VmaAllocationInfo *info)
{
    const VkMemoryPropertyFlags need = ai->requiredFlags;
    const bool host = need & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    if (host && (need & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return VK_ERROR_FEATURE_NOT_PRESENT;
    auto *b = new VkBuffer_T;
    b->id = nextId();
    b->size = std::max<VkDeviceSize>((ci->size + 15) & ~15ull, 16);
    b->usage = ci->usage;
    if (host)
    {
        b->shadow = (uint8_t *)calloc(1, b->size);
        if (!b->shadow) { delete b; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    }
    else if (b->size > caps.lim.maxBufferSize) { logf(2, "a %llu MB buffer is past this browser's limit", (unsigned long long)(b->size >> 20)); delete b; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    {
        std::lock_guard<std::mutex> l(g_buffersLock);
        g_buffers[b->id] = b;
    }
    auto *a = new VmaAllocation_T;
    a->buf = b, a->size = b->size, a->memoryType = host ? 1 : 0;
    b->alloc = a;
    listed(a);
    *out = b, *mem = a;
    if (info) *info = {a->memoryType, VK_NULL_HANDLE, 0, a->size, b->shadow, nullptr, nullptr};
    return VK_SUCCESS;
}
void vkDestroyBuffer(VkDevice, VkBuffer b, const VkAllocationCallbacks *)
{
    if (!b || later([=] { vkDestroyBuffer(nullptr, b, nullptr); })) return;
    {
        std::lock_guard<std::mutex> l(g_buffersLock);
        g_buffers.erase(b->id);
    }
    if (b->gpu) g_gpuBytes -= b->size, b->joined ? wgpuBufferRelease(b->gpu) : retire(b->gpu);
    free(b->shadow);
    if (b->alloc) b->alloc->buf = nullptr;
    delete b;
}
uint32_t vkw_texture_shrink(uint32_t w, uint32_t h)
{
    uint32_t s = 0;
    while (std::max(w, h) >> s > caps.lim.maxTextureDimension2D) ++s;
    return s;
}
VkResult vmaCreateImage(VmaAllocator, const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *, VkImage *out, VmaAllocation *mem, VmaAllocationInfo *info)
{
    // (core WebGPU cannot store to rg16float: build_shaders.py, STORED)
    const VkFormat fmt = ci->format == VK_FORMAT_R16G16_SFLOAT && (ci->usage & VK_IMAGE_USAGE_STORAGE_BIT) ? VK_FORMAT_R16G16B16A16_SFLOAT : ci->format;
    const FormatInfo fi = formatInfo(fmt);
    if (fi.f == WGPUTextureFormat_Undefined) { logf(2, "image format %d is not available", (int)ci->format); return VK_ERROR_FORMAT_NOT_SUPPORTED; }
    auto *m = new VkImage_T;
    m->id = nextId();
    m->format = fmt, m->wf = fi.f;
    m->w = ci->extent.width, m->h = ci->extent.height, m->d = ci->extent.depth;
    m->mips = ci->mipLevels, m->layers = ci->arrayLayers, m->samples = (uint32_t)ci->samples;
    m->is3D = ci->imageType == VK_IMAGE_TYPE_3D;
    if (!m->is3D && fi.block == 1)
        m->shrink = vkw_texture_shrink(m->w, m->h);
    if (m->shrink)
    {
        uint32_t most = 1;
        for (uint32_t s = std::max(m->w, m->h) >> m->shrink; s > 1; s >>= 1) ++most;
        logf(1, "a %ux%u texture is past this device's limit: kept at %ux%u", m->w, m->h, m->w >> m->shrink, m->h >> m->shrink);
        m->mips = std::min(m->mips, most);
    }
    WGPUTextureDescriptor d{};
    d.dimension = m->is3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
    d.size = {std::max(1u, m->w >> m->shrink), std::max(1u, m->h >> m->shrink), m->is3D ? m->d : m->layers};
    d.format = fi.f;
    d.mipLevelCount = m->mips;
    d.sampleCount = m->samples;
    const VkImageUsageFlags u = ci->usage;
    if (m->samples > 1) d.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    else
    {
        d.usage = WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
        if (fi.renderable) d.usage |= WGPUTextureUsage_RenderAttachment;         // clears and blits are render passes
        if ((u & VK_IMAGE_USAGE_STORAGE_BIT) && fi.storage) d.usage |= WGPUTextureUsage_StorageBinding;
    }
    if ((ci->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) && fi.srgbPair != WGPUTextureFormat_Undefined)
        d.viewFormatCount = 1, d.viewFormats = &fi.srgbPair;
    m->tex = wgpuDeviceCreateTexture(dev(), &d);
    auto *a = new VmaAllocation_T;
    a->img = m;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < m->mips; ++i)
        bytes += (uint64_t)((std::max(1u, m->w >> (i + m->shrink)) + fi.block - 1) / fi.block) * ((std::max(1u, m->h >> (i + m->shrink)) + fi.block - 1) / fi.block)
                 * std::max(1u, m->d >> i) * fi.bytes;
    a->size = bytes * m->layers * m->samples;
    g_gpuBytes += a->size;
    m->alloc = a;
    listed(a);
    *out = m, *mem = a;
    if (info) *info = {0, VK_NULL_HANDLE, 0, a->size, nullptr, nullptr, nullptr};
    return VK_SUCCESS;
}
void vkDestroyImage(VkDevice, VkImage m, const VkAllocationCallbacks *)
{
    if (!m || later([=] { vkDestroyImage(nullptr, m, nullptr); })) return;
    if (m->alloc) g_gpuBytes -= m->alloc->size, m->alloc->img = nullptr;
    if (m->was) wgpuTextureDestroy(m->was), wgpuTextureRelease(m->was);
    wgpuTextureDestroy(m->tex);
    wgpuTextureRelease(m->tex);
    delete m;
}
void vmaFreeMemory(VmaAllocator, VmaAllocation a)
{
    if (!a || later([=] { vmaFreeMemory(nullptr, a); })) return;
    --g_allocs;
    {
        std::lock_guard<std::mutex> l(g_allocsLock);
        g_allocList.erase(a);
    }
    if (a->buf) a->buf->alloc = nullptr;
    if (a->img) a->img->alloc = nullptr;
    delete a;
}
VkResult vmaMapMemory(VmaAllocator, VmaAllocation a, void **p) { *p = a && a->buf ? a->buf->shadow : nullptr; return *p ? VK_SUCCESS : VK_ERROR_MEMORY_MAP_FAILED; }
void vmaUnmapMemory(VmaAllocator, VmaAllocation) {}
VkResult vmaInvalidateAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize) { return VK_SUCCESS; }
VkResult vmaFlushAllocation(VmaAllocator, VmaAllocation, VkDeviceSize, VkDeviceSize) { return VK_SUCCESS; }
void vmaSetAllocationName(VmaAllocator, VmaAllocation a, const char *n)
{
    std::lock_guard<std::mutex> l(g_allocsLock);
    a->name = n;
}
void vmaGetAllocationInfo(VmaAllocator, VmaAllocation a, VmaAllocationInfo *i) { *i = {a->memoryType, VK_NULL_HANDLE, 0, a->size, a->buf ? a->buf->shadow : nullptr, nullptr, nullptr}; }
void vmaGetAllocationInfo2(VmaAllocator al, VmaAllocation a, VmaAllocationInfo2 *i) { vmaGetAllocationInfo(al, a, &i->allocationInfo); i->blockSize = a->size; i->dedicatedMemory = VK_TRUE; }
void vmaCalculateStatistics(VmaAllocator, VmaTotalStatistics *s)
{
    *s = {};
    s->total.statistics.allocationCount = s->total.statistics.blockCount = g_allocs;
    s->total.statistics.allocationBytes = s->total.statistics.blockBytes = g_gpuBytes;
}
void vmaGetHeapBudgets(VmaAllocator, VmaBudget *b)
{
    b[0] = {}, b[1] = {};
    b[0].statistics.allocationBytes = b[0].statistics.blockBytes = b[0].usage = g_gpuBytes;
    b[0].budget = 8ull << 30;
    b[1].budget = 4ull << 30;
}

// What the app holds, for the page's memory account (page/diag.js, web/tools/memory.js): JSON. MB by name, largest first, as
// [on the graphics card, in the program's memory, how many, name]. A host-visible buffer is there three times: the CPU's side,
// what the card last had of it (syncHost), and the card's.
extern "C" EMSCRIPTEN_KEEPALIVE const char *vkwMemJson(int most)
{
    struct Row { double gpu = 0, cpu = 0; int n = 0; };
    std::map<std::string, Row> by;
    Row all;
    double textures = 0;
    {
        std::lock_guard<std::mutex> l(g_allocsLock);
        for (VmaAllocation a : g_allocList)
        {
            double gpu = 0, cpu = 0;
            if (a->img) gpu = (double)a->size * (a->img->was ? 2 : 1), textures += gpu;
            if (a->buf) gpu = a->buf->gpu && !a->buf->joined ? (double)a->size : 0, cpu = (a->buf->shadow ? (double)a->size : 0) + (double)a->buf->sent.capacity();
            Row &r = by[a->name];
            r.gpu += gpu, r.cpu += cpu, ++r.n;
            all.gpu += gpu, all.cpu += cpu, ++all.n;
        }
    }
    std::vector<std::pair<std::string, Row>> v(by.begin(), by.end());
    std::sort(v.begin(), v.end(), [](auto &x, auto &y) { return x.second.gpu + x.second.cpu > y.second.gpu + y.second.cpu; });
    constexpr double MB = 1.0 / 1048576;
    char buf[400];
    snprintf(buf, sizeof buf, "{\"heap\":%.0f,\"sbrk\":%.0f,\"gpu\":%.1f,\"textures\":%.1f,\"cpu\":%.1f,\"n\":%d,\"list\":[", emscripten_get_heap_size() * MB,
             (double)(uintptr_t)sbrk(0) * MB, all.gpu * MB, textures * MB, all.cpu * MB, all.n);
    static std::string o;
    o = buf;
    for (int i = 0; i < most && i < (int)v.size(); ++i)
    {
        snprintf(buf, sizeof buf, "%s[%.1f,%.1f,%d,\"%.300s\"]", i ? "," : "", v[i].second.gpu * MB, v[i].second.cpu * MB, v[i].second.n, v[i].first.c_str());
        o += buf;
    }
    return (o += "]}").c_str();
}

// Which host-visible buffers cost the frames most (trace): a line every `frames` frames, KB looked through and sent a frame.
extern "C++" void vkw::logHost(int frames)
{
    struct Row { double looked, pushed, pushes; std::string name; };
    std::vector<Row> v;
    double looked = 0, pushed = 0, pushes = 0;
    {
        std::lock_guard<std::mutex> l(g_allocsLock);
        const double k = 1.0 / frames;
        for (VmaAllocation a : g_allocList)
            if (VkBuffer b = a->buf; b && b->looked)
            {
                v.push_back({b->looked * k / 1024, b->pushed * k / 1024, b->pushes * k, a->name});
                looked += v.back().looked, pushed += v.back().pushed, pushes += v.back().pushes;
                b->looked = b->pushed = 0, b->pushes = 0;
            }
    }
    std::sort(v.begin(), v.end(), [](auto &x, auto &y) { return x.looked + 4 * x.pushed > y.looked + 4 * y.pushed; });
    std::string s;
    char t[160];
    for (size_t i = 0; i < v.size() && i < 14; ++i)
        snprintf(t, sizeof t, "; %.80s %.0f/%.0f in %.1f", v[i].name.c_str(), v[i].looked, v[i].pushed, v[i].pushes), s += t;
    logf(0, "host buffers a frame: %zu, %.0f KB looked through, %.0f KB sent in %.1f writes%s", v.size(), looked, pushed, pushes, s.c_str());
}

// ------------------------------------------------------------------------------------------------ views, samplers
VkResult vkCreateImageView(VkDevice, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *, VkImageView *o)
{
    auto *v = new VkImageView_T;
    v->id = nextId();
    v->img = ci->image;
    WGPUTextureViewDescriptor &d = v->desc;
    const FormatInfo fi = formatInfo(ci->format == VK_FORMAT_R16G16_SFLOAT ? ci->image->format : ci->format);   // (as stored: vmaCreateImage)
    d.format = fi.f;
    d.dimension = ci->viewType == VK_IMAGE_VIEW_TYPE_3D ? WGPUTextureViewDimension_3D
                : ci->viewType == VK_IMAGE_VIEW_TYPE_CUBE ? WGPUTextureViewDimension_Cube
                : ci->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? WGPUTextureViewDimension_2DArray
                : ci->viewType == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? WGPUTextureViewDimension_CubeArray : WGPUTextureViewDimension_2D;
    const auto &r = ci->subresourceRange;
    d.baseMipLevel = r.baseMipLevel;
    d.mipLevelCount = r.levelCount == VK_REMAINING_MIP_LEVELS ? v->img->mips - r.baseMipLevel : std::min(r.levelCount, v->img->mips - r.baseMipLevel);
    d.baseArrayLayer = r.baseArrayLayer;
    d.arrayLayerCount = r.layerCount == VK_REMAINING_ARRAY_LAYERS ? v->img->layers - r.baseArrayLayer : r.layerCount;
    if (d.dimension == WGPUTextureViewDimension_3D) d.baseArrayLayer = 0, d.arrayLayerCount = 1;
    d.aspect = WGPUTextureAspect_All;
    if (fi.depth && fi.stencil && r.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) d.aspect = WGPUTextureAspect_DepthOnly;
    if (fi.depth && fi.stencil && r.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT) d.aspect = WGPUTextureAspect_StencilOnly;
    if (d.aspect != WGPUTextureAspect_All) d.format = WGPUTextureFormat_Undefined;
    *o = v;
    return VK_SUCCESS;
}
void vkDestroyImageView(VkDevice, VkImageView v, const VkAllocationCallbacks *)
{
    if (!v || later([=] { vkDestroyImageView(nullptr, v, nullptr); })) return;
    if (v->view) wgpuTextureViewRelease(v->view);
    if (v->single) wgpuTextureViewRelease(v->single);
    delete v;
}
VkResult vkCreateSampler(VkDevice, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *, VkSampler *o)
{
    auto mode = [](VkSamplerAddressMode m) {
        return m == VK_SAMPLER_ADDRESS_MODE_REPEAT ? WGPUAddressMode_Repeat
             : m == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT ? WGPUAddressMode_MirrorRepeat : WGPUAddressMode_ClampToEdge;
    };
    if (ci->addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER) logf(1, "border sampling is not in WebGPU: clamped to the edge");
    WGPUSamplerDescriptor d{};
    d.addressModeU = mode(ci->addressModeU), d.addressModeV = mode(ci->addressModeV), d.addressModeW = mode(ci->addressModeW);
    d.magFilter = ci->magFilter == VK_FILTER_LINEAR ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    d.minFilter = ci->minFilter == VK_FILTER_LINEAR ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
    d.mipmapFilter = ci->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
    d.lodMinClamp = std::max(0.f, ci->minLod);
    d.lodMaxClamp = std::max(d.lodMinClamp, std::min(ci->maxLod, 32.f));
    d.maxAnisotropy = 1;
    if (ci->anisotropyEnable && d.magFilter == WGPUFilterMode_Linear && d.minFilter == WGPUFilterMode_Linear && d.mipmapFilter == WGPUMipmapFilterMode_Linear)
        d.maxAnisotropy = (uint16_t)std::clamp(ci->maxAnisotropy, 1.f, 16.f);
    if (ci->compareEnable) d.compare = cmp(ci->compareOp);
    auto *s = new VkSampler_T;
    s->smp = wgpuDeviceCreateSampler(dev(), &d);
    s->linear = d.magFilter == WGPUFilterMode_Linear, s->repeat = d.addressModeU == WGPUAddressMode_Repeat;
    for (int v : {(int)d.addressModeU, (int)d.addressModeV, (int)d.addressModeW, (int)d.magFilter, (int)d.minFilter,
                  d.lodMaxClamp > 0 ? (int)d.mipmapFilter : 0 /* one level: it says nothing */, (int)d.maxAnisotropy, (int)d.compare})
        s->state = s->state * 31 + (uint64_t)v;
    *o = s;
    return VK_SUCCESS;
}
void vkDestroySampler(VkDevice, VkSampler s, const VkAllocationCallbacks *) { if (s) wgpuSamplerRelease(s->smp); delete s; }

// ------------------------------------------------------------------------------------------------ descriptors
VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *, VkDescriptorSetLayout *o)
{
    auto *l = new VkDescriptorSetLayout_T;
    l->bindings.assign(ci->pBindings, ci->pBindings + ci->bindingCount);
    *o = l;
    return VK_SUCCESS;
}
void vkDestroyDescriptorSetLayout(VkDevice, VkDescriptorSetLayout l, const VkAllocationCallbacks *) { delete l; }
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *, VkPipelineLayout *o)
{
    *o = new VkPipelineLayout_T{ci->setLayoutCount};
    return VK_SUCCESS;
}
void vkDestroyPipelineLayout(VkDevice, VkPipelineLayout l, const VkAllocationCallbacks *) { delete l; }
VkResult vkCreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo *, const VkAllocationCallbacks *, VkDescriptorPool *o) { *o = new VkDescriptorPool_T; return VK_SUCCESS; }
VkResult vkAllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *o)
{
    for (uint32_t i = 0; i < ai->descriptorSetCount; ++i)
        ai->descriptorPool->sets.push_back(o[i] = new VkDescriptorSet_T);
    return VK_SUCCESS;
}
VkResult vkFreeDescriptorSets(VkDevice, VkDescriptorPool p, uint32_t n, const VkDescriptorSet *s)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        if (!s[i]) continue;
        p->sets.erase(std::remove(p->sets.begin(), p->sets.end(), s[i]), p->sets.end());
        s[i]->invalidate();
        delete s[i];
    }
    return VK_SUCCESS;
}
void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool p, const VkAllocationCallbacks *)
{
    if (!p || later([=] { vkDestroyDescriptorPool(nullptr, p, nullptr); })) return;
    for (auto *s : p->sets) s->invalidate(), delete s;
    delete p;
}
void vkUpdateDescriptorSets(VkDevice, uint32_t n, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        VkDescriptorSet s = w[i].dstSet;
        s->invalidate();
        for (uint32_t k = 0; k < w[i].descriptorCount; ++k)
        {
            auto &slot = s->slots[w[i].dstBinding * 64 + w[i].dstArrayElement + k];
            if (w[i].pBufferInfo && (w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || w[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER))
                slot.buf = w[i].pBufferInfo[k].buffer, slot.off = w[i].pBufferInfo[k].offset, slot.range = w[i].pBufferInfo[k].range;
            else if (w[i].pImageInfo)
                slot.view = w[i].pImageInfo[k].imageView, slot.smp = w[i].pImageInfo[k].sampler;
        }
    }
    for (uint32_t i = 0; i < nc; ++i)
    {
        c[i].dstSet->invalidate();
        for (uint32_t k = 0; k < c[i].descriptorCount; ++k)
        {
            auto it = c[i].srcSet->slots.find(c[i].srcBinding * 64 + c[i].srcArrayElement + k);
            if (it == c[i].srcSet->slots.end()) continue;
            const auto from = it->second;       // (a copy: the insertion below may move the map)
            c[i].dstSet->slots[c[i].dstBinding * 64 + c[i].dstArrayElement + k] = from;
        }
    }
}

// ------------------------------------------------------------------------------------------------ passes, pipelines
VkResult vkCreateRenderPass(VkDevice, const VkRenderPassCreateInfo *ci, const VkAllocationCallbacks *, VkRenderPass *o)
{
    auto *r = new VkRenderPass_T;
    r->att.assign(ci->pAttachments, ci->pAttachments + ci->attachmentCount);
    if (ci->subpassCount != 1) logf(2, "render passes with %u subpasses are not supported", ci->subpassCount);
    const VkSubpassDescription &s = ci->pSubpasses[0];
    r->color.assign(s.pColorAttachments, s.pColorAttachments + s.colorAttachmentCount);
    if (s.pResolveAttachments) r->resolve.assign(s.pResolveAttachments, s.pResolveAttachments + s.colorAttachmentCount);
    if (s.pDepthStencilAttachment && s.pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED) r->hasDepth = true, r->depth = *s.pDepthStencilAttachment;
    *o = r;
    return VK_SUCCESS;
}
void vkDestroyRenderPass(VkDevice, VkRenderPass r, const VkAllocationCallbacks *) { delete r; }
VkResult vkCreateFramebuffer(VkDevice, const VkFramebufferCreateInfo *ci, const VkAllocationCallbacks *, VkFramebuffer *o)
{
    auto *f = new VkFramebuffer_T;
    f->views.assign(ci->pAttachments, ci->pAttachments + ci->attachmentCount);
    f->w = ci->width, f->h = ci->height;
    *o = f;
    return VK_SUCCESS;
}
void vkDestroyFramebuffer(VkDevice, VkFramebuffer f, const VkAllocationCallbacks *) { delete f; }
VkResult vkCreateShaderModule(VkDevice, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *, VkShaderModule *o)
{
    *o = new VkShaderModule_T{parseModule((const char *)ci->pCode, ci->codeSize)};
    if ((*o)->m) (*o)->m->open = true;
    return VK_SUCCESS;
}
void vkDestroyShaderModule(VkDevice, VkShaderModule m, const VkAllocationCallbacks *)
{
    if (m && m->m) m->m->open = false;
    delete m;
}
static std::set<VkPipeline> g_pipelines;
static std::mutex g_pipelinesLock;                      // the app makes pipelines on several threads at once
// The app's new pipeline: one it already has that is the same, one compiled before it was asked for, or p itself.
static VkPipeline keep(VkPipeline p)
{
    p->key = fullName(p);
    std::lock_guard<std::mutex> l(g_pipelinesLock);
    for (VkPipeline q : g_pipelines)
        if (q->key == p->key && q->dynViewport == p->dynViewport && q->dynScissor == p->dynScissor && q->dynStencilRef == p->dynStencilRef &&
            !memcmp(&q->viewport, &p->viewport, sizeof p->viewport) && !memcmp(&q->scissor, &p->scissor, sizeof p->scissor))
        {
            ++q->users;
            delete p;
            return q;
        }
    if (VkPipeline e = takeSpare(p)) delete p, p = e;
    else queuePipeline(p);
    p->users = 1;
    g_pipelines.insert(p);
    return p;
}
static void readSpec(const VkSpecializationInfo *s, std::map<uint32_t, uint32_t> &out)
{
    if (!s) return;
    for (uint32_t i = 0; i < s->mapEntryCount; ++i)
    {
        uint32_t v = 0;
        memcpy(&v, (const char *)s->pData + s->pMapEntries[i].offset, std::min<size_t>(4, s->pMapEntries[i].size));
        out[s->pMapEntries[i].constantID] = v;
    }
}
VkResult vkCreateComputePipelines(VkDevice, VkPipelineCache, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *, VkPipeline *o)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        auto *p = new VkPipeline_T;
        p->compute = true;
        if (ci[i].stage.module) p->cs = ci[i].stage.module->m;
        readSpec(ci[i].stage.pSpecializationInfo, p->csSpec);
        o[i] = keep(p);
    }
    return VK_SUCCESS;
}
VkResult vkCreateGraphicsPipelines(VkDevice, VkPipelineCache, uint32_t n, const VkGraphicsPipelineCreateInfo *cis, const VkAllocationCallbacks *, VkPipeline *o)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        const auto &ci = cis[i];
        auto *p = new VkPipeline_T;
        for (uint32_t s = 0; s < ci.stageCount; ++s)
        {
            const auto &st = ci.pStages[s];
            const bool v = st.stage == VK_SHADER_STAGE_VERTEX_BIT;
            if (st.module) (v ? p->vs : p->fs) = st.module->m;
            readSpec(st.pSpecializationInfo, v ? p->vsSpec : p->fsSpec);
        }
        if (ci.pVertexInputState)
        {
            const auto &v = *ci.pVertexInputState;
            p->vb.assign(v.pVertexBindingDescriptions, v.pVertexBindingDescriptions + v.vertexBindingDescriptionCount);
            p->va.assign(v.pVertexAttributeDescriptions, v.pVertexAttributeDescriptions + v.vertexAttributeDescriptionCount);
        }
        p->topology = ci.pInputAssemblyState->topology;
        p->raster = *ci.pRasterizationState;
        if (ci.pMultisampleState) p->samples = ci.pMultisampleState->rasterizationSamples;
        if (ci.pDepthStencilState) p->hasDs = true, p->ds = *ci.pDepthStencilState;
        if (ci.pColorBlendState) p->blend.assign(ci.pColorBlendState->pAttachments, ci.pColorBlendState->pAttachments + ci.pColorBlendState->attachmentCount);
        p->dynViewport = p->dynScissor = p->dynStencilRef = false;
        if (ci.pDynamicState)
            for (uint32_t k = 0; k < ci.pDynamicState->dynamicStateCount; ++k)
                switch (ci.pDynamicState->pDynamicStates[k])
                {
                case VK_DYNAMIC_STATE_VIEWPORT: p->dynViewport = true; break;
                case VK_DYNAMIC_STATE_SCISSOR: p->dynScissor = true; break;
                case VK_DYNAMIC_STATE_STENCIL_REFERENCE: p->dynStencilRef = true; break;
                case VK_DYNAMIC_STATE_DEPTH_BIAS: p->dynBias = true; break;
                default: break;
                }
        if (ci.pViewportState && ci.pViewportState->pViewports) p->viewport = ci.pViewportState->pViewports[0];
        if (ci.pViewportState && ci.pViewportState->pScissors) p->scissor = ci.pViewportState->pScissors[0];
        for (auto &c : ci.renderPass->color)
            p->colorFormats.push_back(c.attachment == VK_ATTACHMENT_UNUSED ? WGPUTextureFormat_Undefined : formatInfo(ci.renderPass->att[c.attachment].format).f);
        if (ci.renderPass->hasDepth) p->depthFormat = formatInfo(ci.renderPass->att[ci.renderPass->depth.attachment].format).f;
        o[i] = keep(p);
    }
    return VK_SUCCESS;
}
static void unmake(VkPipeline p)
{
    if (p->cp) wgpuComputePipelineRelease(p->cp);
    for (auto &v : p->rp) if (v.p) wgpuRenderPipelineRelease(v.p);
    *p->self = nullptr;
}
void vkDestroyPipeline(VkDevice, VkPipeline p, const VkAllocationCallbacks *)
{
    if (!p) return;
    {
        std::lock_guard<std::mutex> l(g_pipelinesLock);
        if (--p->users > 0) return;
        g_pipelines.erase(p);
    }
    if (makeSpare(p)) return;
    unmake(p);
    delete p;
}
VkResult vkCreatePipelineCache(VkDevice, const VkPipelineCacheCreateInfo *, const VkAllocationCallbacks *, VkPipelineCache *o) { *o = (VkPipelineCache)1; return VK_SUCCESS; }
void vkDestroyPipelineCache(VkDevice, VkPipelineCache, const VkAllocationCallbacks *) {}
VkResult vkGetPipelineCacheData(VkDevice, VkPipelineCache, size_t *n, void *) { *n = 0; return VK_SUCCESS; }
VkResult vkCreateQueryPool(VkDevice, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *, VkQueryPool *o)
{
    auto *p = new VkQueryPool_T;
    WGPUQuerySetDescriptor d{};
    d.type = WGPUQueryType_Timestamp;
    d.count = ci->queryCount;
    p->set = wgpuDeviceCreateQuerySet(dev(), &d);
    WGPUBufferDescriptor b{};
    b.size = (uint64_t)ci->queryCount * 8;
    b.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
    p->resolve = wgpuDeviceCreateBuffer(dev(), &b);
    p->v.resize(ci->queryCount);
    p->ready.resize(ci->queryCount);
    *o = p;
    return VK_SUCCESS;
}
void vkDestroyQueryPool(VkDevice, VkQueryPool p, const VkAllocationCallbacks *) { if (p) vkw::retireQueries(p); }
VkResult vkGetQueryPoolResults(VkDevice, VkQueryPool p, uint32_t first, uint32_t n, size_t size, void *d, VkDeviceSize, VkQueryResultFlags)
{
    for (uint32_t i = 0; i < n; ++i)
        if (!p->ready[first + i]) { memset(d, 0, size); return VK_NOT_READY; }
    memcpy(d, p->v.data() + first, std::min<size_t>(size, n * sizeof(uint64_t)));    // (the app asks for 64-bit results)
    return VK_SUCCESS;
}
} // extern "C"

// Spare pipelines, by name and state: what is compiled before the app asks for it (vkwWarm, from warm.json: the app makes some
// of its pipelines late in its start, and some only when a window opens), and what the app gave up (a resized window makes the
// sky's again: 40 s of compiling, were they not kept). A WebGPU pipeline knows nothing of the pass or the sizes it draws with.
static std::multimap<std::string, VkPipeline> g_spare;
static std::mutex g_spareLock;
// Everything of a render pipeline that its compile depends on besides the shaders, as numbers. warm.json carries it for the
// ones to be compiled before the app has made them (a traced run logs it with a pipeline's first use; web/tools/warm_list.py).
std::string vkw::stateText(VkPipeline p)
{
    if (p->compute) return "";
    std::string s;
    auto n = [&](int64_t v) { s += (s.empty() ? "" : ",") + std::to_string(v); };
    n(p->topology), n(p->raster.cullMode), n(p->raster.frontFace), n(p->samples), n(p->dynBias);
    n(p->raster.depthBiasEnable);
    if (p->raster.depthBiasEnable) for (float f : {p->raster.depthBiasConstantFactor, p->raster.depthBiasClamp, p->raster.depthBiasSlopeFactor}) n((int64_t)std::floor(f * 1000 + 0.5f));
    n(p->depthFormat), n(p->hasDs);
    if (p->hasDs)
    {
        const auto &d = p->ds;
        n(d.depthTestEnable), n(d.depthWriteEnable), n(d.depthCompareOp), n(d.stencilTestEnable);
        if (d.stencilTestEnable)
            for (const auto *f : {&d.front, &d.back})
                n(f->failOp), n(f->passOp), n(f->depthFailOp), n(f->compareOp), n(f->compareMask), n(f->writeMask), n(f->reference);
    }
    n((int64_t)p->vb.size());
    for (auto &b : p->vb) n(b.binding), n(b.stride), n(b.inputRate);
    n((int64_t)p->va.size());
    for (auto &a : p->va) n(a.location), n(a.binding), n(a.format), n(a.offset);
    n((int64_t)p->colorFormats.size());
    for (auto f : p->colorFormats) n(f);
    n((int64_t)p->blend.size());
    for (auto &b : p->blend)
    {
        n(b.blendEnable), n(b.colorWriteMask);
        if (b.blendEnable) n(b.srcColorBlendFactor), n(b.dstColorBlendFactor), n(b.colorBlendOp), n(b.srcAlphaBlendFactor), n(b.dstAlphaBlendFactor), n(b.alphaBlendOp);
    }
    return s;
}
static bool readState(VkPipeline p, const char *t)
{
    bool ok = true;
    auto n = [&]() -> int64_t {
        char *e = nullptr;
        const long long v = strtoll(t, &e, 10);
        if (e == t) return ok = false, 0;
        t = *e == ',' ? e + 1 : e;
        return v;
    };
    p->topology = (VkPrimitiveTopology)n(), p->raster.cullMode = (VkCullModeFlags)n(), p->raster.frontFace = (VkFrontFace)n();
    p->samples = (VkSampleCountFlagBits)n(), p->dynBias = n();
    if ((p->raster.depthBiasEnable = (VkBool32)n()))
        for (float *f : {&p->raster.depthBiasConstantFactor, &p->raster.depthBiasClamp, &p->raster.depthBiasSlopeFactor}) *f = (float)n() / 1000.f;
    p->depthFormat = (WGPUTextureFormat)n(), p->hasDs = n();
    if (p->hasDs)
    {
        auto &d = p->ds;
        d.depthTestEnable = (VkBool32)n(), d.depthWriteEnable = (VkBool32)n(), d.depthCompareOp = (VkCompareOp)n(), d.stencilTestEnable = (VkBool32)n();
        if (d.stencilTestEnable)
            for (auto *f : {&d.front, &d.back})
                f->failOp = (VkStencilOp)n(), f->passOp = (VkStencilOp)n(), f->depthFailOp = (VkStencilOp)n(), f->compareOp = (VkCompareOp)n(),
                f->compareMask = (uint32_t)n(), f->writeMask = (uint32_t)n(), f->reference = (uint32_t)n();
    }
    p->vb.resize((size_t)n() & 15);
    for (auto &b : p->vb) b.binding = (uint32_t)n(), b.stride = (uint32_t)n(), b.inputRate = (VkVertexInputRate)n();
    p->va.resize((size_t)n() & 15);
    for (auto &a : p->va) a.location = (uint32_t)n(), a.binding = (uint32_t)n(), a.format = (VkFormat)n(), a.offset = (uint32_t)n();
    p->colorFormats.resize((size_t)n() & 15);
    for (auto &f : p->colorFormats) f = (WGPUTextureFormat)n();
    p->blend.resize((size_t)n() & 15);
    for (auto &b : p->blend)
    {
        b.blendEnable = (VkBool32)n(), b.colorWriteMask = (VkColorComponentFlags)n();
        if (b.blendEnable)
            b.srcColorBlendFactor = (VkBlendFactor)n(), b.dstColorBlendFactor = (VkBlendFactor)n(), b.colorBlendOp = (VkBlendOp)n(),
            b.srcAlphaBlendFactor = (VkBlendFactor)n(), b.dstAlphaBlendFactor = (VkBlendFactor)n(), b.alphaBlendOp = (VkBlendOp)n();
    }
    return ok && !*t;
}
static VkPipeline takeSpare(VkPipeline p)
{
    if (vkw_prewarm() <= 0) return nullptr;
    std::lock_guard<std::mutex> l(g_spareLock);
    const auto it = g_spare.find(p->key);
    if (it == g_spare.end()) return nullptr;
    VkPipeline e = it->second;
    g_spare.erase(it);
    e->csSpec = p->csSpec, e->vsSpec = p->vsSpec, e->fsSpec = p->fsSpec;
    e->dynViewport = p->dynViewport, e->dynScissor = p->dynScissor, e->dynStencilRef = p->dynStencilRef;
    e->viewport = p->viewport, e->scissor = p->scissor;
    return e;
}
static bool makeSpare(VkPipeline p)
{
    if (vkw_prewarm() <= 0 || p->failed || !p->layout) return false;    // (nothing was compiled for it)
    std::lock_guard<std::mutex> l(g_spareLock);
    g_spare.emplace(p->key, p);
    return true;
}
static std::map<std::string, std::weak_ptr<Module>> g_moduleFiles;
static std::shared_ptr<Module> moduleFile(const std::string &n)
{
    if (auto m = g_moduleFiles[n].lock())
    {
        if (!m->mod && m->code.empty()) m->readAgain();     // (let go: its file is here now, vkw_warm_fetch, not when the compile begins)
        return m;
    }
    ++tally[cTexts];
    std::ifstream f("shaders/" + n + ".spv", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), {});
    if (text.empty()) return nullptr;
    auto m = parseModule(text.data(), text.size());
    g_moduleFiles[n] = m;
    return m;
}
// "cloud_v2_walk.comp[2=0,4=1]": the shader and its constants.
static std::shared_ptr<Module> moduleOf(std::string n, std::map<uint32_t, uint32_t> &spec, bool &all)
{
    const size_t b = n.find('[');
    all = b == std::string::npos;
    if (!all)
        for (const char *t = n.c_str() + b; *t == '[' || *t == ',';)
        {
            char *e = nullptr;
            const uint32_t id = (uint32_t)strtoul(t + 1, &e, 10);
            if (*e != '=') break;
            spec[id] = (uint32_t)strtol(e + 1, &e, 10);
            t = e;
        }
    auto m = moduleFile(n.substr(0, b));
    if (m && all && !m->overrides.empty()) return nullptr;      // (which constants? the app's own pipeline has them)
    return m;
}
// One line of warm.json, made without the app, into the queue. False: past the round's end.
static bool warmLine(int r, int i)
{
    char *line = vkw_warm_line(r, i);
    if (!line) return false;
    char name[256], state[1024];
    double ms = 0;
    const int got = sscanf(line, "%255s %lf %1023s", name, &ms, state);
    free(line);
    if (got < 2) return true;
    g_warm[1000 * r + i] = ms;
    const std::string n = name;
    const size_t plus = n.find('+');
    auto *p = new VkPipeline_T;
    bool all = false;
    if (plus == std::string::npos) p->compute = true, p->cs = moduleOf(n, p->csSpec, all);
    else if (got == 3)
    {
        p->vs = moduleOf(n.substr(0, plus), p->vsSpec, all);
        if (n.substr(plus + 1) != "-" && !(p->fs = moduleOf(n.substr(plus + 1), p->fsSpec, all))) p->vs = nullptr;
        if (p->vs && !readState(p, state)) logf(2, "warm.json: the state of %s does not read", name), p->vs = nullptr;
    }
    if (!p->cs && !p->vs) { delete p; return true; }
    p->key = fullName(p);
    std::lock_guard<std::mutex> l(g_pipelinesLock);
    if (std::any_of(g_pipelines.begin(), g_pipelines.end(), [&](VkPipeline q) { return q->key == p->key; })) { delete p; return true; }    // (the app was first)
    { std::lock_guard<std::mutex> l2(g_spareLock); g_spare.emplace(p->key, p); }
    queuePipeline(p);
    return true;
}
// These rounds of warm.json are wanted too (a bit each), `most` compiles at a time (0: as many as the page says): everything
// in them that can be made without the app goes into the queue now.
extern "C" void vkwWarm(int rounds, int most)
{
    if (vkw_prewarm() <= 0) return;
    g_most = most > 0 ? std::min(most, vkw_prewarm()) : vkw_prewarm();
    const int more = rounds & ~g_rounds;
    g_rounds |= rounds;
    for (int r = 0; r < 4; ++r) if (more >> r & 1) vkw_warm_fetch(r);
    for (int r = 0; r < 4; ++r)
        for (int i = 0; more >> r & 1; ++i)
            if (!warmLine(r, i)) break;
    startQueued();
}
// The same while a picture is drawn (a phone's switches): the files are fetched beside it, and warmStep reads one line a frame,
// none whose file is not here yet, so no frame waits for the network or parses more than one pipeline's shaders.
extern "C" void vkwWarmSoon(int rounds)
{
    if (vkw_prewarm() <= 0) return;
    const int more = rounds & ~g_rounds;
    g_rounds |= rounds;
    for (int r = 0; r < kRounds; ++r)
    {
        if (!(more >> r & 1)) continue;
        vkw_warm_fetch(r);
        for (int i = 0; char *line = vkw_warm_line(r, i); ++i)
        {
            double ms = 0;
            sscanf(line, "%*s %lf", &ms);
            free(line);
            g_warm[1000 * r + i] = ms;
            g_soon.push_back({r, i});
        }
    }
}
// (its open would wait: asked for once more if it had failed, for as long as it takes)
EM_JS(int, vkw_warm_here, (int round, int i), {
    const W = Module.webFiles, names = Module.vkwWarm.rounds[round][i].split(' ')[0].replace(/[[][^[]*?]/g, '').split('+').filter(x => x !== '-');
    const away = W ? names.map(x => W.pending(`/app/shaders/${x}.spv`)).filter(Boolean) : [];
    for (const n of away) n.webMust = true, W.fetch(n);
    return away.length ? 0 : 1;
});
void vkw::warmStep()
{
    if (g_soon.empty() || pipelinesPending >= std::max(g_most, 1)) return;
    const auto [r, i] = g_soon.front();
    if (!vkw_warm_here(r, i)) return;
    g_soon.pop_front();
    warmLine(r, i);
    startQueued();
}
// With the device, before the app has read its settings: Planetarium's rounds, which every mode but Potato needs (and the
// longest compile of all is one of them), unless the last visit ended in Potato.
EM_JS(int, vkw_was_potato, (), { try { return localStorage.getItem('potato') ? 1 : 0; } catch { return 0; } });
void vkw::startEarly() { g_prewarm = vkw_prewarm_js(); vkwWarm(vkw_was_potato() ? 1 : 3, 0); }
static bool drawable(VkPipeline p) { return std::any_of(p->rp.begin(), p->rp.end(), [](auto &v) { return v.p != nullptr; }); }
// The sky's shaders for tiles of one kind (only sky, sea, land) are the mixed one with parts cut away, minutes to compile
// together: until such a one is there the mixed one draws its tiles. Null: draw with p itself.
VkPipeline vkw::standIn(VkPipeline p)
{
    static const bool ahead = vkw_prewarm() > 0;        // (else nothing would build p but its use)
    if (!ahead || p->compute || !p->fs || p->fs->name.rfind("sat_sky_taa_", 0) || drawable(p)) return nullptr;
    auto is = [](VkPipeline q, const char *s) { return q->fs && q->fs->name.find(s) != std::string::npos; };
    if (!is(p, "_only") && !is(p, "_ocean") && !is(p, "_terrain")) return nullptr;
    if (rankOf(p) < 0) return nullptr;
    std::lock_guard<std::mutex> l(g_pipelinesLock);
    for (VkPipeline q : g_pipelines)
        if (is(q, "sat_sky_taa_clip") && q->ds.stencilTestEnable == p->ds.stencilTestEnable && !q->failed && q->colorFormats == p->colorFormats && q->depthFormat == p->depthFormat) return q;
    return nullptr;
}
// While the page holds a shader module, the browser's graphics process keeps the parsed program (half a megabyte and more
// each, some 280 of them: 180 MB, counted in the 80 KB blocks of its parser). On a phone a module is let go once every
// pipeline made from it is there and the app has closed it, so nobody can ask for it again (a new pipeline opens the file itself);
// not one whose depth bias is set while drawing: that makes pipelines as it goes. Not before 10 s without a compile (the rounds
// of warm.json share shaders), and four in a frame: the graphics process frees each one's program when it is told.
void vkw::dropModules()
{
    static const bool off = !light() || getenv("VKWGPU_KEEP_MODULES");      // (to compare)
    static double next = 0;
    const double now = emscripten_get_now();
    if (off) return;
    if (pipelinesPending) { next = now + 10000; return; }
    if (now < next) return;
    next = now + 5000;
    std::set<Module *> done, wanted;
    const auto look = [&](VkPipeline p) {
        const bool made = p->failed || (p->compute ? p->cp != nullptr : !p->dynBias && drawable(p));
        for (auto *m : {p->vs.get(), p->fs.get(), p->cs.get()}) if (m) (made ? done : wanted).insert(m);
    };
    std::lock_guard<std::mutex> l(g_pipelinesLock);
    std::lock_guard<std::mutex> l2(g_spareLock);
    for (VkPipeline p : g_pipelines) look(p);
    for (auto &kv : g_spare) look(kv.second);
    int n = 0;
    for (Module *m : done)
    {
        if (m->keep || m->open || (!m->mod && !m->flat) || wanted.count(m)) continue;
        if (m->mod) wgpuShaderModuleRelease(m->mod);
        if (m->flat) wgpuShaderModuleRelease(m->flat);
        m->mod = m->flat = nullptr;
        ++tally[cGone];
        if (++n == 4) { next = now; break; }
    }
    if (n && vkw_trace()) logf(0, "%d shader modules let go", n);
}
// Testing (web/tools/live.js, `web reload <shader>`): the page fetched a new text for a shader; every pipeline made
// from the old one is made again at its next use.
EM_JS(char *, vkw_take_reload, (), { const q = Module.vkwReload; return q && q.length ? stringToNewUTF8(q.shift()) : 0; });
void vkw::takeReloads()
{
    while (char *text = vkw_take_reload())
    {
        const auto m = parseModule(text, strlen(text));
        m->keep = true;
        free(text);
        int n = 0;
        for (VkPipeline p : g_pipelines)
        {
            bool hit = false;
            for (auto *sh : {&p->vs, &p->fs, &p->cs}) if (*sh && (*sh)->name == m->name) *sh = m, hit = true;
            if (!hit) continue;
            unmake(p);
            p->self = std::make_shared<VkPipeline_T *>(p);
            p->cp = nullptr;
            p->rp.clear();
            p->layout = nullptr;
            p->failed = p->pending = false;
            ++n;
        }
        std::erase_if(g_spare, [&](auto &kv) {
            VkPipeline p = kv.second;
            for (auto &sh : {p->vs, p->fs, p->cs}) if (sh && sh->name == m->name) { unmake(p); delete p; return true; }
            return false;
        });
        g_moduleFiles.erase(m->name);
        logf(0, "reloaded %s: %d pipelines", m->name.c_str(), n);
    }
}
