// The flight recorder: what the last submits held and which of them the GPU finished, said when one runs for more than a
// second (while it still runs: a page may die with it) and when the device is lost. On a phone, or with VKWGPU_FLIGHT=<ms>, which sets
// what counts as long.
// An S22's driver takes the device away after ~2 s in one submit; a frame of forty passes in one submit named none of them, so
// a frame goes over in pieces of VKWGPU_PER passes (8; 0 = in one). Names are pointers into the pipelines, kept for good.
#pragma once
namespace vkw
{
bool light();
namespace flight
{
struct Item { const char *what; uint32_t n, times; };
struct Flight { uint64_t id = 0; int frame = 0; double at = 0, done = 0; std::vector<Item> items; };
static constexpr uint64_t kKept = 192;     // (a frame of short dispatches with VKWGPU_PER=1 is some 70 submits)
static Flight g_ring[kKept];
static uint64_t g_open = 1, g_told = 0;
static int g_frame;
static double g_lastDone;
// The counts the GPU wrote for its own dispatches and point draws: copied aside before each and read back with their submit, so
// the last frames' are known when the device goes. (Of the pass that hangs only with VKWGPU_PER=1: its copy is a submit earlier.)
// The buffers are used again, last back first out, and after a hang the driver ends everything still waiting as "done" without
// running it: such a buffer holds another count of the frame before (2026-12-25: a hung frame's counts read as the list of the
// frame before, backwards). So a number of its own goes with each count, by the same way: without it, "not run".
struct Counts { uint64_t id = 0; int frame = 0; uint32_t n = 0, stamp = 0, ran = 0; bool read = false; const char *what[16]; uint32_t v[16][3]; const void *buf[16]; uint64_t off[16]; WGPUBuffer map = nullptr; };
static Counts g_counts[kKept], *g_counting;
static uint64_t g_countAt;
static WGPUBuffer g_stamps;
static std::vector<WGPUBuffer> g_countFree;
struct Known { uint64_t id; uint32_t v[3]; };                    // the last counts read back, and the submit they were copied in
static std::map<std::pair<const void *, uint64_t>, Known> g_known;
static std::map<const void *, uint64_t> g_written;               // the submit that wrote a buffer of counts last
static uint64_t g_doneId;         // every submit up to this one is done
static bool on()
{
    static const bool o = light() || getenv("VKWGPU_FLIGHT");
    return o;
}
static uint32_t &per()       // (Module._vkw_per(n) changes it under way: one page can compare)
{
    static uint32_t n = getenv("VKWGPU_PER") ? (uint32_t)atoi(getenv("VKWGPU_PER")) : 8;
    return n;
}
// Module._vkw_hang(bits) or VKWGPU_HANG: what separates a pass that stands still from a stall at the start of a frame.
// 1: a dispatch of one small group in a submit of its own opens each frame; 2: every dispatch in a submit of its own;
// 4: a dispatch whose counts have not changed since they were read back is given them directly (no check of Dawn's before it)
static uint32_t &hang()
{
    static uint32_t n = getenv("VKWGPU_HANG") ? (uint32_t)atoi(getenv("VKWGPU_HANG")) : 0;
    return n;
}
// Whether the counts are copied aside: only when asked for in the address (VKWGPU_FLIGHT or VKWGPU_HANG), a copy ends the compute pass before it.
static bool counts()
{
    static const bool o = getenv("VKWGPU_FLIGHT") || getenv("VKWGPU_HANG");
    return on() && (o || hang());
}
static const Known *known(const void *buf, uint64_t off)
{
    if (!(hang() & 4)) return nullptr;
    auto k = g_known.find({buf, off});
    auto w = g_written.find(buf);
    return k != g_known.end() && (w == g_written.end() || k->second.id > w->second) ? &k->second : nullptr;
}
static double tooLong()     // (ms; the test asks for less)
{
    static const double t = getenv("VKWGPU_FLIGHT") ? std::max(1.0, atof(getenv("VKWGPU_FLIGHT"))) : 1000;
    return t;
}
static bool full() { return on() && per() && g_ring[g_open % kKept].items.size() >= per(); }
// n: groups, vertices, KB; ~0 where the GPU decides. The same thing again only counts up.
static void note(const char *what, uint32_t n)
{
    if (!on()) return;
    auto &v = g_ring[g_open % kKept].items;
    if (!v.empty() && v.back().what == what) { v.back().n = std::max(v.back().n, n), ++v.back().times; return; }
    v.push_back({what, n, 1});
}
static void count(WGPUCommandEncoder e, const char *what, WGPUBuffer from, uint64_t at, uint32_t bytes, const void *buf, uint64_t off)
{
    if (!g_counting)
    {
        Counts &c = g_counts[g_countAt % kKept];
        if (c.map) return;                                   // (the GPU is kKept submits behind)
        ++g_countAt;
        if (!g_countFree.empty()) c.map = g_countFree.back(), g_countFree.pop_back();
        else
        {
            WGPUBufferDescriptor d{};
            d.size = 256, d.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
            c.map = wgpuDeviceCreateBuffer(dev(), &d);
        }
        if (!g_stamps)
        {
            WGPUBufferDescriptor d{};
            d.size = 4 * kKept, d.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
            g_stamps = wgpuDeviceCreateBuffer(dev(), &d);
        }
        c.stamp = 0x5A000000u + (uint32_t)(g_countAt & 0xFFFFFFu), c.ran = 0;
        wgpuQueueWriteBuffer(queue(), g_stamps, 4 * ((uint64_t)(&c - g_counts)), &c.stamp, 4);
        c.n = 0, c.read = false, c.id = 0, c.frame = g_frame;
        memset(c.v, 0, sizeof c.v);
        g_counting = &c;
    }
    Counts &c = *g_counting;
    if (c.n == 16) return;
    if (!(hang() & 256) || g_countAt % 6 == 1)     // (256: the test of the stamp: most are left out, as if they had not run)
    {
        wgpuCommandEncoderCopyBufferToBuffer(e, from, at, c.map, 16 * c.n, bytes);
        wgpuCommandEncoderCopyBufferToBuffer(e, g_stamps, 4 * ((uint64_t)(&c - g_counts)), c.map, 16 * c.n + 12, 4);
    }
    c.buf[c.n] = buf, c.off[c.n] = off, c.what[c.n++] = what;
}
static void onCounts(WGPUMapAsyncStatus st, WGPUStringView, void *ud, void *)
{
    Counts &c = *(Counts *)ud;
    const uint32_t *v = st == WGPUMapAsyncStatus_Success ? (const uint32_t *)wgpuBufferGetConstMappedRange(c.map, 0, 256) : nullptr;
    for (uint32_t i = 0; v && i < c.n; ++i) memcpy(c.v[i], v + 4 * i, 12), c.ran |= (v[4 * i + 3] == c.stamp ? 1u : 0u) << i;
    c.read = v != nullptr;
    for (uint32_t i = 0; v && i < c.n; ++i)
        if (c.ran >> i & 1u) g_known[{c.buf[i], c.off[i]}] = {c.id, {c.v[i][0], c.v[i][1], c.v[i][2]}};
    if (st == WGPUMapAsyncStatus_Success) wgpuBufferUnmap(c.map), g_countFree.push_back(c.map);
    else wgpuBufferRelease(c.map);
    c.map = nullptr;
}
static void tellCounts()     // the last four frames'
{
    char b[1500];
    int k = 0, frame = -1;
    for (uint64_t at = g_countAt > kKept ? g_countAt - kKept : 0; at <= g_countAt; ++at)
    {
        const Counts &c = g_counts[at % kKept];
        const bool end = at == g_countAt;
        if (!end && c.frame + 4 <= g_frame) continue;
        if (k && (end || c.frame != frame)) logf(2, "%s", b), k = 0;
        if (end) break;
        if (!k) k = snprintf(b, sizeof b, "flight: counts, frame %d:", frame = c.frame);
        for (uint32_t i = 0; i < c.n && k < (int)sizeof b - 120; ++i)
            k += c.read && !(c.ran >> i & 1u) ? snprintf(b + k, sizeof b - k, " %.48s(not run)", c.what[i])
                 : c.read ? snprintf(b + k, sizeof b - k, " %.48s(%u %u %u)", c.what[i], c.v[i][0], c.v[i][1], c.v[i][2])
                        : snprintf(b + k, sizeof b - k, " %.48s(not read)", c.what[i]);
    }
}
// From two before submit `id`, the one that took long or the oldest that is not done
static void tell(const char *why, uint64_t id)
{
    const double now = emscripten_get_now();
    logf(2, "flight: %s, frame %d; submit #%llu:", why, g_frame, (unsigned long long)id);
    const uint64_t end = std::min(g_open, id + 10);
    for (id = id > 2 ? id - 2 : 1; id < end; ++id)
    {
        const Flight &f = g_ring[id % kKept];
        if (f.id != id) continue;
        char b[1900];
        int k = snprintf(b, sizeof b, "flight: #%llu frame %d, %.0f ms ago, ", (unsigned long long)id, f.frame, now - f.at);
        k += f.done ? snprintf(b + k, sizeof b - k, "done after %.0f:", f.done - f.at) : snprintf(b + k, sizeof b - k, "NOT DONE:");
        for (const Item &i : f.items)
            if (k < (int)sizeof b - 120)
                k += i.n == ~0u ? snprintf(b + k, sizeof b - k, " %.60s(?)", i.what) : snprintf(b + k, sizeof b - k, " %.60s(%u)", i.what, i.n),
                k += i.times > 1 ? snprintf(b + k, sizeof b - k, "x%u", i.times) : 0;
        logf(2, "%s", b);
        if (!f.done) vkwStep(b);        // (into the page's notes too: they outlive the page)
    }
    tellCounts();
}
static void onDone(WGPUQueueWorkDoneStatus, WGPUStringView, void *ud, void *)
{
    const uint64_t id = (uint64_t)(uintptr_t)ud;
    Flight &f = g_ring[id % kKept];
    const double now = emscripten_get_now(), from = std::max(f.at, g_lastDone);
    g_lastDone = now;
    g_doneId = std::max(g_doneId, id);
    vkw_wake(0);
    if (f.id != id) return;
    f.done = now;
    if (now - from > tooLong() && g_told < id) g_told = id, tell("a submit took too long", id);
}
// Right after wgpuQueueSubmit
static void handed()
{
    if (!on()) return;
    Flight &f = g_ring[g_open % kKept];
    if (f.items.empty()) note("(copies only)", 1);
    if (Counts *c = g_counting)
    {
        g_counting = nullptr, c->id = g_open;
        WGPUBufferMapCallbackInfo mi{};
        mi.mode = WGPUCallbackMode_AllowSpontaneous, mi.callback = onCounts, mi.userdata1 = c;
        wgpuBufferMapAsync(c->map, WGPUMapMode_Read, 0, 256, mi);
    }
    f.id = g_open, f.frame = g_frame, f.at = emscripten_get_now(), f.done = 0;
    WGPUQueueWorkDoneCallbackInfo wi{};
    wi.mode = WGPUCallbackMode_AllowSpontaneous;
    wi.callback = onDone;
    wi.userdata1 = (void *)(uintptr_t)g_open;
    ++g_open;
    g_ring[g_open % kKept].items.clear(), g_ring[g_open % kKept].id = 0;
    wgpuQueueOnSubmittedWorkDone(queue(), wi);
}
// While this thread waits for the GPU
static void look()
{
    if (!on()) return;
    for (uint64_t id = g_open > kKept ? g_open - kKept + 1 : 1; id < g_open; ++id)
    {
        const Flight &f = g_ring[id % kKept];
        if (f.id != id || f.done) continue;
        if (g_told < id && emscripten_get_now() - std::max(f.at, g_lastDone) > tooLong()) g_told = id, tell("a submit is still running", id);
        return;
    }
}
static void lost()
{
    uint64_t id = g_open > kKept ? g_open - kKept + 1 : 1;
    while (id + 1 < g_open && g_ring[id % kKept].done) ++id;
    if (on()) tell("THE DEVICE IS LOST", id);
}
} // namespace flight
} // namespace vkw
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_flight_lost() { vkw::flight::lost(); }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_hang(int bits) { vkw::flight::hang() = (uint32_t)bits; }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_per(int n) { vkw::flight::per() = (uint32_t)n; }
