// The flight recorder: what the last submits held and which of them the GPU finished, said when one runs for more than a
// second (while it still runs: a page may die with it) and when the device is lost. On a phone, or with VKWGPU_FLIGHT=<ms>, which sets
// what counts as long. And every submit of more than a quarter of a second (VKWGPU_NEAR=<ms>), once it is done: the near misses.
// An S22's driver takes the device away after ~2 s in one submit; a frame of forty passes in one submit named none of them, so
// a frame goes over in pieces of VKWGPU_PER passes (8; 0 = in one). Names are pointers into the pipelines, kept for good.
#pragma once
namespace vkw
{
bool light();
namespace flight
{
struct Item { const char *what; uint32_t n, times; };
struct Copy { const char *how, *who; uint64_t bytes; uint32_t times; };      // beside the passes: not counted as one (full), and not what a submit is called by
struct Flight { uint64_t id = 0; int frame = 0; double at = 0, done = 0, least = 0, most = 0; std::vector<Item> items; std::vector<Copy> copies; };    // least, most: its own ms, see onDone
static constexpr uint64_t kKept = 384;     // (a frame of short dispatches is some 70 submits, one of the ground coming in 100)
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
// What the browser said of finished submits, written by its own side (stream.h) and read here once a frame and while main() waits: a call into
// the program for each, and main() woken by it, were a quarter of what a phone's page spent on handing over a frame.
static constexpr uint32_t kRows = 1024;
static double g_rows[kRows][4];    // submit, ms, when main() last slept and woke
static uint32_t g_rowN = 0, g_rowRead = 0;
// Where the app was in the last frames (vkwWhere, while it records one), and the uploads of each.
struct Where { int frame = -1; float heightM = 0, speed = 0; uint32_t bakes = 0, uploads = 0; double wall = 0, busy = 0; int count[cCounts] = {}; char at[240] = {}; };   // at: the place, for a test's log only
static Where g_where[16];
static Where &where(int frame) { Where &w = g_where[frame & 15]; if (w.frame != frame) w = {}, w.frame = frame; return w; }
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
    if (what[0] == '(' && what[1] == 't') ++where(g_frame).uploads;      // "(texture upload, KB)"
    if (!v.empty() && v.back().what == what) { v.back().n = std::max(v.back().n, n), ++v.back().times; return; }
    v.push_back({what, n, 1});
}
static const char *kept(const std::string &n) { static std::set<std::string> all; return all.insert(n).first->c_str(); }
// A copy, a clear or a write that goes before it, in the open submit (or in submit `id`): whose memory, and how much.
static void copied(const char *how, const char *who, uint64_t bytes, uint64_t id = 0)
{
    if (!on()) return;
    auto &v = g_ring[(id ? id : g_open) % kKept].copies;
    for (Copy &c : v) if (c.how == how && c.who == who) { c.bytes += bytes, ++c.times; return; }
    v.push_back({how, who, bytes, 1});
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
static int list(char *b, int size, const std::vector<Item> &items)
{
    int k = 0;
    for (const Item &i : items)
        if (k < size - 120)
            k += i.n == ~0u ? snprintf(b + k, size - k, " %.60s(?)", i.what) : snprintf(b + k, size - k, " %.60s(%u)", i.what, i.n),
            k += i.times > 1 ? snprintf(b + k, size - k, "x%u", i.times) : 0;
    return k;
}
// The same with what it copied, the largest first: "[copy sat list 96 KB, write numbers 12 KB x2]"
static int list(char *b, int size, const Flight &f)
{
    int k = list(b, size, f.items);
    std::vector<Copy> v = f.copies;
    std::sort(v.begin(), v.end(), [](const Copy &x, const Copy &y) { return x.bytes > y.bytes; });
    for (size_t i = 0; i < v.size() && i < 6 && k < size - 120; ++i)
    {
        k += snprintf(b + k, size - k, "%s%s %.48s %.0f KB", i ? ", " : " [", v[i].how, v[i].who, std::ceil((double)v[i].bytes / 1024.0));
        if (v[i].times > 1) k += snprintf(b + k, size - k, " x%u", v[i].times);
    }
    if (!v.empty()) k += v.size() > 6 ? snprintf(b + k, size - k, ", %d more]", (int)v.size() - 6) : snprintf(b + k, size - k, "]");
    return k;
}
// ---- the near misses
static double nearly()       // ms a submit may take before it is told of; a frame, twice that
{
    static const double t = getenv("VKWGPU_NEAR") ? std::max(1.0, atof(getenv("VKWGPU_NEAR"))) : 250;
    return t;
}
// Three lines a second at most, 400 a visit: they go into the page's notes too.
static bool mayTell()
{
    static double since = -1e9;
    static int n = 0, all = 0, left = 0;
    const double now = emscripten_get_now();
    if (now - since > 1000)
    {
        if (left) logf(1, "flight: slow: %d more in that second", left);
        since = now, n = 0, left = 0;
    }
    if (all >= 400 || n >= 3) { ++left; return false; }
    ++n, ++all;
    return true;
}
static int place(char *b, int size, int frame)
{
    const Where &w = g_where[frame & 15];
    if (w.frame != frame) return snprintf(b, size, "?");
    return std::min(size - 1, snprintf(b, size, "%.0f m up, %.0f m/s, %u bakes, %u uploads%s%s%s", w.heightM, w.speed, w.bakes, w.uploads, w.at[0] ? " (at " : "", w.at, w.at[0] ? ")" : ""));
}
// Told of a moment later, with how many others came back in the same instant: many when the page (a pause for its memory, another script) or
// the driver, which ends all that waits when it gives a job up, held the news of them; few when it was this one that took so long.
struct Slow { int frame = -1; float ms = 0; std::vector<Item> items; };
static Slow g_slows[8];     // the last slow submits, for vkw_slow_in
static int g_slowN = 0;
static uint64_t g_slow = 0;
static double g_slowAt = 0;
static int g_with = 0;
static void tellSlow()
{
    const Flight &f = g_ring[g_slow % kKept];
    const bool there = g_slow && f.id == g_slow;
    g_slow = 0;
    if (!there || !mayTell()) return;
    char b[1500];
    int k = f.most - f.least > 20 ? snprintf(b, sizeof b, "flight: slow: #%llu frame %d took %.0f to %.0f ms (the page was busy)", (unsigned long long)f.id, f.frame, f.least, f.most)
                                  : snprintf(b, sizeof b, "flight: slow: #%llu frame %d took %.0f ms", (unsigned long long)f.id, f.frame, f.most);
    k += snprintf(b + k, sizeof b - k, ", %d more came back with it; ", g_with);
    k += place(b + k, (int)sizeof b - k, f.frame);
    k += snprintf(b + k, sizeof b - k, ":");
    list(b + k, (int)sizeof b - k, f);
    vkwStep(b);
}
static void collect();
// A frame that took long: whose time it was, and the longest submits of it and the one before (which it waits for).
static void tellFrame(int frame)
{
    const Where &w = g_where[frame & 15];
    if (w.frame != frame || w.wall < 2 * nearly() || !mayTell()) return;
    const Flight *top[3] = {};
    double sum = 0;
    int n = 0;
    for (const Flight &f : g_ring)
    {
        if (!f.id || !f.done || (f.frame != frame && f.frame != frame - 1)) continue;
        ++n, sum += f.most;
        const Flight *c = &f;
        for (const Flight *&t : top)
            if (c && (!t || c->most > t->most)) std::swap(c, t);
    }
    char b[1900];
    int k = snprintf(b, sizeof b, "flight: slow frame: %d took %.0f ms, the program's own work %.0f, neither that nor its submits %.0f; ", frame, w.wall, w.busy, std::max(w.wall - w.busy - sum, 0.0));
    k += place(b + k, (int)sizeof b - k, frame);
    const int *c = w.count;
    if (c[cModules] | c[cTexts] | c[cGone] | c[cBegun] | c[cDone])
        k += snprintf(b + k, sizeof b - k, "; shaders: %d made (%d KB), %d read, %d let go; pipelines: %d begun, %d done", c[cModules], c[cModuleKb], c[cTexts], c[cGone], c[cBegun], c[cDone]);
    k += snprintf(b + k, sizeof b - k, "; its %d submits and the last frame's %.0f ms, the longest:", n, sum);
    for (const Flight *t : top)
        if (t && k < (int)sizeof b - 300)
        {
            k += snprintf(b + k, sizeof b - k, " [#%llu %.0f ms:", (unsigned long long)t->id, t->most);
            k += list(b + k, std::min((int)sizeof b - k, 420), *t);
            k += snprintf(b + k, sizeof b - k, "]");
        }
    vkwStep(b);
}
// A frame is over (commands.cpp, frameTaken)
static void frameEnds()
{
    static double was = 0, slept = 0;
    double a, z, asleep;
    vkw_thread(&a, &z, &asleep);
    const double now = emscripten_get_now();
    if (on())
    {
        collect();
        tellSlow();
        Where &w = where(g_frame);
        w.wall = was > 0 ? now - was : 0, w.busy = std::max(w.wall - (asleep - slept), 0.0);
        static int seen[cCounts];
        for (int i = 0; i < cCounts; ++i) w.count[i] = tally[i] - seen[i], seen[i] = tally[i];
        tellFrame(g_frame - 1);        // (its last submits are back by now)
    }
    was = now, slept = asleep;
    ++g_frame;
}
// From two before submit `id`, the one that took long or the oldest that is not done
static void tell(const char *why, uint64_t id)
{
    const double now = emscripten_get_now();
    char p[400];
    place(p, (int)sizeof p, g_ring[id % kKept].id == id ? g_ring[id % kKept].frame : g_frame);
    logf(2, "flight: %s, frame %d; submit #%llu; %s:", why, g_frame, (unsigned long long)id, p);
    const uint64_t end = std::min(g_open, id + 10);
    for (id = id > 2 ? id - 2 : 1; id < end; ++id)
    {
        const Flight &f = g_ring[id % kKept];
        if (f.id != id) continue;
        char b[1900];
        int k = snprintf(b, sizeof b, "flight: #%llu frame %d, %.0f ms ago, ", (unsigned long long)id, f.frame, now - f.at);
        k += f.done ? snprintf(b + k, sizeof b - k, "done after %.0f:", f.done - f.at) : snprintf(b + k, sizeof b - k, "NOT DONE:");
        list(b + k, (int)sizeof b - k, f);
        logf(2, "%s", b);
        if (!f.done) vkwStep(b);        // (into the page's notes too: they outlive the page)
    }
    tellCounts();
}
// For the report every 10 s (vkw_spent): each kind of submit's time since the last one, by its first and last pass.
struct Spent { const char *first, *last; double ms, least; uint32_t n; };
static std::vector<Spent> g_spent;
static std::vector<float> g_same;      // the submits that hold only the pass whose work never changes
static const char *g_sameName;
static uint64_t g_spentId = 1;
static int g_spentFrame;
// Twice a second a fixed piece of arithmetic or of copying goes with such a submit (commands.cpp, clockWork): a phone that has lowered its clock, or shares it,
// takes longer for that, a view that has more in it does not.
static const char *const kClock[2] = {"(clock)", "(memory clock)"};
static std::vector<float> g_clock[2];
static bool clockDue()
{
    static double next = 0;
    const auto &v = g_ring[g_open % kKept].items;
    if (!on() || !g_sameName || v.empty() || !std::all_of(v.begin(), v.end(), [](const Item &i) { return strstr(i.what, g_sameName) != nullptr; })) return false;
    const double now = emscripten_get_now();
    if (now < next) return false;
    next = now + 500;
    return true;
}
static uint32_t g_together;                // back in the same moment as the one before: their time went to that one
static void spent(const Flight &f)
{
    static float same = 0;                 // (its time is known once the next one came back later than it)
    static int clock = -1;
    const bool with = f.most < 0.03;
    if (with) ++g_together;
    else if (clock >= 0) g_clock[clock].push_back(same), same = 0;
    clock = -1;
    if (with) same = 0;
    if (same > 0 && g_same.size() < 4096) g_same.push_back(same);
    same = 0;
    if (f.items.empty()) return;
    const char *a = f.items.front().what, *z = f.items.back().what;
    if (z == kClock[0] || z == kClock[1])
    {
        if (!with) clock = z == kClock[1], same = (float)f.most;
        return;
    }
    if (g_sameName && !with && std::all_of(f.items.begin(), f.items.end(), [](const Item &i) { return strstr(i.what, g_sameName) != nullptr; })) same = (float)f.most;
    for (Spent &s : g_spent)
        if (s.first == a && s.last == z) { s.ms += f.most, s.least += f.least, ++s.n; return; }
    if (g_spent.size() < 256) g_spent.push_back({a, z, f.most, f.least, 1});
}
// slept, woke: when main() last went to sleep and came back, as it was at that moment.
static void onDone(uint64_t id, double now, double slept, double woke)
{
    Flight &f = g_ring[id % kKept];
    const double from = std::max(f.at, g_lastDone);
    g_lastDone = now;
    g_doneId = std::max(g_doneId, id);
    if (f.id != id) return;
    f.done = now;
    // It ended just now if this thread had been waiting for the news; else at any moment since it last did.
    f.most = now - from, f.least = now - slept > 5 ? f.most : std::max(woke - from, 0.0);
    spent(f);
    if (f.most > tooLong() && g_told < id) g_told = id, tell("a submit took too long", id);
    if (now - g_slowAt < 3) ++g_with;
    else tellSlow();
    if (f.least > nearly()) tellSlow(), g_slows[g_slowN++ & 7] = {f.frame, (float)f.most, f.items}, g_slow = id, g_slowAt = now, g_with = 0;
}
static void collect()
{
    if (g_rowN - g_rowRead > kRows) g_rowRead = g_rowN - kRows;
    for (; g_rowRead != g_rowN; ++g_rowRead)
    {
        const double *r = g_rows[g_rowRead % kRows];
        onDone((uint64_t)r[0], r[1], r[2], r[3]);
    }
}
// The way before (kOldNews): a call into the program for each submit, and main() woken by it.
static void told(uint64_t id)
{
    double slept, woke, asleep;
    vkw_thread(&slept, &woke, &asleep);
    onDone(id, emscripten_get_now(), slept, woke);
    vkw_wake(0);
}
static void track(uint32_t id)
{
    if ((oldWays() & (kOldStream | kOldNews)) != (kOldStream | kOldNews)) { vkw_track(id); return; }
    WGPUQueueWorkDoneCallbackInfo wi{};
    wi.mode = WGPUCallbackMode_AllowSpontaneous;
    wi.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *ud, void *) { told((uint64_t)(uintptr_t)ud); };
    wi.userdata1 = (void *)(uintptr_t)id;
    wgpuQueueOnSubmittedWorkDone(queue(), wi);
}
// The open submit has all its passes: its number. (Handed over a moment later: gone, for the last n.)
static uint64_t ended()
{
    Flight &f = g_ring[g_open % kKept];
    if (f.items.empty()) note("(copies only)", 1);
    if (g_counting) g_counting->id = g_open;
    f.id = g_open, f.frame = g_frame, f.at = emscripten_get_now(), f.done = 0;
    ++g_open;
    g_ring[g_open % kKept].items.clear(), g_ring[g_open % kKept].copies.clear(), g_ring[g_open % kKept].id = 0;
    return g_open - 1;
}
static void gone(uint32_t n)
{
    const double now = emscripten_get_now();
    for (uint64_t id = g_open - n; id < g_open; ++id) g_ring[id % kKept].at = now;
}
static void readCounts()
{
    Counts *c = g_counting;
    if (!c) return;
    g_counting = nullptr;
    WGPUBufferMapCallbackInfo mi{};
    mi.mode = WGPUCallbackMode_AllowSpontaneous, mi.callback = onCounts, mi.userdata1 = c;
    wgpuBufferMapAsync(c->map, WGPUMapMode_Read, 0, 256, mi);
}
// Right after a wgpuQueueSubmit of its own
static void handed()
{
    if (!on()) return;
    track((uint32_t)ended());
    readCounts();
}
// While this thread waits for the GPU
static void look()
{
    if (!on()) return;
    collect();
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
    collect();
    uint64_t id = g_open > kKept ? g_open - kKept + 1 : 1;
    while (id + 1 < g_open && g_ring[id % kKept].done) ++id;
    if (on()) tell("THE DEVICE IS LOST", id);
}
// What one submit holds: for the browser's messages about it (its commands carry the number, stream.h)
static void say(uint64_t id)
{
    const Flight &f = g_ring[id % kKept];
    if (!on() || (f.id != id && id != g_open)) return;
    char b[1500];
    const int k = snprintf(b, sizeof b, "flight: submit #%llu, frame %d:", (unsigned long long)id, f.id ? f.frame : g_frame);
    list(b + k, (int)sizeof b - k, f);
    logf(2, "%s", b);
}
} // namespace flight
static void toldBy(uint32_t id) { flight::track(id); }
} // namespace vkw
// While a frame is recorded: the eye's height above the ground, how fast it goes, and how many pieces of the ground were baked.
extern "C" void vkwWhere(float heightM, float speed, int bakes, const char *at)
{
    if (!vkw::flight::on()) return;
    auto &w = vkw::flight::where(vkw::flight::g_frame);
    w.heightM = heightM, w.speed = speed, w.bakes = (uint32_t)bakes;
    snprintf(w.at, sizeof w.at, "%s", at);
}
extern "C" int vkw_frame() { return vkw::flight::g_frame; }
// How long a slow submit of that frame took that held this pass (0: none was slow). The app knows what it gave the pass once the frame's counts are back.
extern "C" double vkw_slow_in(int frame, const char *pass)
{
    for (const auto &s : vkw::flight::g_slows)
        if (s.frame == frame)
            for (const auto &i : s.items)
                if (strstr(i.what, pass)) return s.ms;
    return 0;
}
// The clocks since the last vkw_spent, to be asked before it: the middle times of clockWork's two pieces, as long as vkw_gpu_reference's and
// vkw_gpu_memory_reference's whole ones take (0: none came back alone).
extern "C" void vkw_clocks(double *ms)
{
    using namespace vkw::flight;
    collect();
    const auto middle = [](std::vector<float> v) { return v.empty() ? 0.0 : (std::nth_element(v.begin(), v.begin() + (ptrdiff_t)(v.size() / 2), v.end()), (double)v[v.size() / 2]); };
    const double same = middle(g_same);
    for (int i = 0; i < 2; ++i)
        ms[i] = g_clock[i].empty() ? 0.0 : std::max(middle(g_clock[i]) - same, 0.0) * (i ? 64.0 / 12.0 : 256.0 / 32.0), g_clock[i].clear();
}
// The `top` kinds of submits the GPU spent most on since the last call, ms a frame (at least - at most) and how many of them a frame, into b; returns
// (At most = until the news came; that waits while this thread records the next frame. So the last submits of a frame, "(present)" and "(copies only)",
// carry the program's own time: on the S22 of 2026-12-26 (present) read 3.6 ms + 0.3 x app.submit whatever the GPU did.)
// the submits a frame. *sameMs: the middle time of the submits of the pass called `same` that came
// back alone (0: none did). *together: the part of all that came back in
// one moment with the one before, which has their time too: the more, the less the list can be trusted.
extern "C" double vkw_spent(char *b, int size, int top, const char *same, double *sameMs, double *together)
{
    using namespace vkw::flight;
    collect();
    b[0] = 0, *sameMs = 0, *together = g_open > g_spentId ? (double)g_together / (double)(g_open - g_spentId) : 0;
    const int frames = g_frame - g_spentFrame;
    const double each = frames > 0 && on() ? (double)(g_open - g_spentId) / frames : 0;
    std::sort(g_spent.begin(), g_spent.end(), [](const Spent &x, const Spent &y) { return x.ms > y.ms; });
    const auto name = [](const char *n) { static char o[2][48]; static int k; char *c = o[k ^= 1]; snprintf(c, 48, "%.40s", n); if (char *d = strstr(c, ".comp")) *d = 0; if (char *d = strstr(c, ".frag")) *d = 0; return c; };
    int k = 0;
    for (const Spent &s : g_spent)
        if (each > 0 && top-- > 0 && k < size - 110)
        {
            k += snprintf(b + k, size - k, " %s", name(s.first));
            if (s.last != s.first) k += snprintf(b + k, size - k, "..%s", name(s.last));
            k += snprintf(b + k, size - k, " %.1f-%.1f (x%.1f)", s.least / frames, s.ms / frames, (double)s.n / frames);
        }
    if (!g_same.empty())
        std::nth_element(g_same.begin(), g_same.begin() + (ptrdiff_t)(g_same.size() / 2), g_same.end()), *sameMs = g_same[g_same.size() / 2];
    g_sameName = same, g_same.clear(), g_spent.clear(), g_together = 0, g_spentId = g_open, g_spentFrame = g_frame;
    return each;
}
// Module._vkw_flight_frame(): what shares a submit, for the last frame that is done
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_flight_frame()
{
    using namespace vkw::flight;
    for (uint64_t id = g_open > kKept ? g_open - kKept + 1 : 1; id < g_open; ++id)
    {
        const Flight &f = g_ring[id % kKept];
        if (f.id != id || f.frame != g_frame - 2) continue;
        char b[1500];
        const int k = snprintf(b, sizeof b, "flight: frame %d #%llu %.1f ms:", f.frame, (unsigned long long)id, f.most);
        list(b + k, (int)sizeof b - k, f);
        vkw::logf(0, "%s", b);
    }
}
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_flight_lost() { vkw::flight::lost(); }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_told(int id) { vkw::flight::told((uint64_t)id); }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_flight_say(int id) { vkw::flight::say((uint64_t)id); }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_hang(int bits) { vkw::flight::hang() = (uint32_t)bits; }
extern "C" EMSCRIPTEN_KEEPALIVE void vkw_per(int n) { vkw::flight::per() = (uint32_t)n; }
