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
static constexpr uint64_t kKept = 64;
static Flight g_ring[kKept];
static uint64_t g_open = 1, g_told = 0;
static int g_frame;
static double g_lastDone;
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
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_per(int n) { vkw::flight::per() = (uint32_t)n; }
