// The app's thread is the browser's main thread, which must not block: a wait suspends the WebAssembly stack (JSPI) and
// lets the page run. Only main()'s own stack can suspend; an event handler that runs meanwhile spins instead.
#include <unistd.h>
#include <time.h>
#include <new>
#include <emscripten/em_js.h>
#include <emscripten/proxying.h>
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdlib>

EM_JS_DEPS(vkw_platform, "$webFiles");
EM_ASYNC_JS(void, vkw_yield_js, (), {
    const c = Module.vkwChannel || (Module.vkwChannel = new MessageChannel());
    await new Promise(r => { c.port1.onmessage = r; c.port2.postMessage(0); });
    if (window.vkwLost) await new Promise(() => {});     // the graphics device is gone (page/boot.js says so): stop here
});
EM_ASYNC_JS(void, vkw_next_frame_js, (), {
    await new Promise(r => { let done = false; const f = () => { if (!done) { done = true; r(); } };
        requestAnimationFrame(f); if (document.hidden) setTimeout(f, 100); });
    if (window.vkwLost) await new Promise(() => {});
});
// A wait for something the browser reports (work done, a buffer mapped): its callback calls vkw_wake, and the page sleeps until
// then. Looking again and again through vkw_yield kept a phone's fastest core at full speed for as long as the GPU worked.
EM_ASYNC_JS(void, vkw_sleep_js, (double ms), {
    await new Promise(r => { const t = setTimeout(r, ms); Module.vkwWake = () => { clearTimeout(t); r(); }; });
    Module.vkwWake = null;
    if (window.vkwLost) await new Promise(() => {});
});
EM_JS(void, vkw_wake_js, (int idle), { if (Module.vkwWake) Module.vkwWake(); if (idle && Module.vkwPace) Module.vkwPace.done?.(); });
// The same for a futex: another thread's wake-up ends the wait (every browser with JSPI has waitAsync).
EM_ASYNC_JS(void, vkw_futex_js, (int addr, int val, double ms), {
    const w = Atomics.waitAsync(HEAP32, addr >> 2, val, ms);
    if (w.async) await w.value;
});
// A phone's frames, once the app runs (App::mainLoop sets the interval; 0 before): the first of the display's frames that
// is `ms` after the last one shown, so 30 a second is every second frame of a 60-Hz screen and every fourth of a 120-Hz one.
// A touch takes the next one. Hidden, the page gets no frames and nothing runs until it is looked at again.
// hold: the GPU has the frame before for about that much longer than the app needs for this one (vkAcquireNextImageKHR): starting
// earlier would only make this one's input older. The GPU done sooner ends that at once.
EM_ASYNC_JS(void, vkw_paced_frame_js, (double ms, double hold), {
    const M = Module;
    if (!M.vkwPace) {
        M.vkwPace = { last: 0, wake: false };
        for (const e of ['pointerdown', 'touchstart', 'keydown', 'wheel']) addEventListener(e, () => { M.vkwPace.wake = true; }, { capture: true, passive: true });
    }
    const p = M.vkwPace;
    if (hold > 1) {
        await new Promise(r => { const t = setTimeout(r, hold); p.done = () => { clearTimeout(t); r(); }; });
        p.done = null;
    }
    // Late already: at once. Waiting for the display's next frame here made every frame a whole number of them: 36 ms of
    // work took 50 on a screen of 60 Hz. The canvas is shown with the display's next frame in any case.
    if (!document.hidden && M.vkwAlign === false && performance.now() - p.last >= ms) {
        const c = M.vkwChannel || (M.vkwChannel = new MessageChannel());
        await new Promise(r => { c.port1.onmessage = r; c.port2.postMessage(0); });
        p.wake = false, p.last = performance.now();
        if (window.vkwLost) await new Promise(() => {});
        return;
    }
    await new Promise(r => { const f = t => {
        if (!p.wake && t - p.last < ms - 4) { requestAnimationFrame(f); return; }
        p.wake = false, p.last = t, r(); };
        requestAnimationFrame(f); });
    if (window.vkwLost) await new Promise(() => {});
});
// Set while main()'s stack is suspended: whatever runs then is an event handler, which cannot suspend. Counted here, on
// main()'s own stack: in JavaScript the count fell when the promise was settled, a moment before main() ran again, and a
// handler in that gap took itself for main().
static int suspended = 0;
static double suspendedMs = 0;      // since the last vkw_suspended_ms: the rest of a frame is this thread's own work
// News of the GPU reaches this thread only while it is suspended: since when it is (or was last), when it last came back from it, and how
// long it has been so altogether (flight.h: whether a submit was long, or only its news was late).
static double sleptAt = 0, wokeAt = 0, sleptMs = 0;
struct Suspend
{
    double t0 = emscripten_get_now();
    Suspend() { if (!suspended++) sleptAt = t0; }
    ~Suspend() { const double t = emscripten_get_now(); if (!--suspended) wokeAt = t, sleptMs += t - t0; suspendedMs += t - t0; }
};
extern "C" void vkw_thread(double *slept, double *woke, double *asleep)
{
    *slept = sleptAt, *woke = wokeAt, *asleep = sleptMs + (suspended ? emscripten_get_now() - sleptAt : 0);
}
extern "C" void vkw_thread_at(double **slept, double **woke) { *slept = &sleptAt, *woke = &wokeAt; }
extern "C" double vkw_suspended_ms() { const double ms = suspendedMs; suspendedMs = 0; return ms; }
extern "C" void vkw_sleep(double ms) { Suspend s; vkw_sleep_js(ms); }
extern "C" void vkw_wake(int idle) { vkw_wake_js(idle); }
extern "C" void vkw_yield() { Suspend s; vkw_yield_js(); }
// The steady clock of the C++ library: straight from the page's, not through the system's call with its two 64-bit numbers (as BigInts).
extern "C" int __real_clock_gettime(clockid_t id, struct timespec *t);
int vkwOldClock = -1;      // 1: the way before, to compare (stream.h, oldWays)
extern "C" int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    if (vkwOldClock < 0) { const char *o = getenv("VKWGPU_OLD"); vkwOldClock = o && (strstr(o, "clock") || strstr(o, "all")); }
    if (id != CLOCK_MONOTONIC || vkwOldClock) return __real_clock_gettime(id, t);
    const double ms = emscripten_get_now(), s = __builtin_floor(ms * 1e-3);
    t->tv_sec = (time_t)s, t->tv_nsec = std::clamp((long)((ms - s * 1e3) * 1e6), 0l, 999999999l);
    return 0;
}
static double paceMs = 0;
extern "C" void vkw_frame_interval(double ms) { paceMs = ms; }
EM_JS(void, vkw_align_js, (int on), { Module.vkwAlign = !!on; });
extern "C" void vkw_align(int on) { vkw_align_js(on); }     // (the harness: off = a late frame does not wait for the display's next one)
extern "C" int vkw_paced() { return paceMs > 0; }
extern "C" void vkw_next_frame(double hold) { Suspend s; if (paceMs > 0) vkw_paced_frame_js(paceMs, hold); else vkw_next_frame_js(); }
extern "C" int vkw_can_suspend() { return suspended == 0; }
// Opening a file that is still to be fetched suspends too (page/files.js).
extern "C" int __real___syscall_openat(int dirfd, intptr_t path, int flags, ...);
extern "C" int __wrap___syscall_openat(int dirfd, intptr_t path, int flags, ...)
{
    va_list ap;
    va_start(ap, flags);
    const int mode = va_arg(ap, int);
    va_end(ap);
    if (!emscripten_is_main_browser_thread()) return __real___syscall_openat(dirfd, path, flags, mode);
    Suspend s;
    return __real___syscall_openat(dirfd, path, flags, mode);
}
EM_JS(int, vkw_trace, (), { return Module.vkwTrace | 0; });
EM_JS(int, vkw_timers, (), { return Module.preinitializedWebGPUDevice.features.has('chromium-experimental-timestamp-query-inside-passes') ? 1 : 0; });
// Tiles of the ground (src/simulations/SatelliteSimTerrainStream.cpp), 256 px: 0 its elevation, Terrain Tiles on AWS's open data
// (terrarium PNGs); 1 its colour (SatelliteSimGroundImagery.cpp), EOX's Sentinel-2 cloudless 2016 (JPEG); 2 its streets
// (SatelliteSimStreets.cpp), OpenStreetMap's as OpenFreeMap's vector tiles, whose address has a date in it that their description
// gives (one byte for a tile that does not exist; the server's answer for one with nothing in it, sea or ice, is 200 and no bytes).
// A failure keeps the seconds of Retry-After, where the server lets the page read it.
EM_JS(void, web_tile_request, (int kind, int id, int z, int x, int y), {
    const done = Module.webTiles || (Module.webTiles = []);
    let wait = 0;
    const refused = r => {
        const h = r.headers.get('retry-after');
        if (h) wait = Math.max(0, Math.ceil(isNaN(h) ? (Date.parse(h) - Date.now()) / 1000 : +h)) || 0;
        return null;
    };
    const bring = b => done.push([id, b && new Uint8Array(b), Math.min(wait, 86400)]);
    if (kind == 2) {
        const M = Module;
        M.streetTiles = M.streetTiles || fetch('https://tiles.openfreemap.org/planet', { credentials: 'omit', referrerPolicy: 'no-referrer' })
            .then(r => r.ok ? r.json() : refused(r)).then(j => j.tiles[0]).catch(() => { M.streetTiles = null; return null; });
        Promise.resolve(M.streetTiles)
            .then(t => t && fetch(t.replace('{z}', z).replace('{x}', x).replace('{y}', y), { cache: 'force-cache', credentials: 'omit', referrerPolicy: 'no-referrer' }))
            .then(r => !r ? null : r.status == 204 || r.status == 404 ? new ArrayBuffer(1) : r.ok ? r.arrayBuffer().then(b => b.byteLength ? b : new ArrayBuffer(1)) : refused(r)).catch(() => null)
            .then(bring);
        return;
    }
    const url = kind == 0 ? (Module.terrainTiles || 'https://s3.amazonaws.com/elevation-tiles-prod/terrarium/') + z + '/' + x + '/' + y + '.png'
              : (Module.colourTiles || 'https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless_3857/default/g/') + z + '/' + y + '/' + x + '.jpg';
    fetch(url, { cache: 'force-cache', credentials: 'omit', referrerPolicy: 'no-referrer' })
        .then(r => r.ok ? r.arrayBuffer() : refused(r)).catch(() => null)
        .then(bring);
});
// The oldest arrival: its id (-1: none) and size (0: it failed), then its bytes.
EM_JS(int, web_tile_id, (), { const t = Module.webTiles; return t && t.length ? t[0][0] : -1; });
EM_JS(int, web_tile_size, (), { const b = Module.webTiles[0][1]; return b ? b.length : 0; });
EM_JS(int, web_tile_wait, (), { return Module.webTiles[0][2]; });     // (of a failed one: Retry-After, s)
EM_JS(void, web_tile_take, (unsigned char *to), { const b = Module.webTiles.shift()[1]; if (b) HEAPU8.set(b, to), Module.webFiles.free(b); });   // (freed at once: files.js)

// No memory left. A request past 4 GB does not reach the browser: sbrk refuses it without a word, and the page said only
// "native code called abort()". (page/boot.js knows "out of memory".)
EM_JS(void, web_no_memory, (int mb), { abort('out of memory: the program holds ' + mb + ' MB'); });
[[maybe_unused]] static const std::new_handler gNoMemory = std::set_new_handler([] { web_no_memory((int)((uintptr_t)sbrk(0) >> 20)); });

// Every blocking primitive (join, mutex, condition variable) ends here. A worker main() waits for may itself need the
// page (a file still to be fetched, a thread to start), so main() yields between looks. An event handler looks until the
// owner lets go, doing the page's share of the workers' calls meanwhile: the real wait is an error on this thread (it
// unwound main() and with it the app). Returning early is allowed: callers re-check and wait again.
extern "C" int __real_emscripten_futex_wait(volatile void *addr, uint32_t val, double ms);
extern "C" int __wrap_emscripten_futex_wait(volatile void *addr, uint32_t val, double ms)
{
    if (!emscripten_is_main_browser_thread()) return __real_emscripten_futex_wait(addr, val, ms);
    auto *a = reinterpret_cast<volatile std::atomic<uint32_t> *>(addr);
    if (a->load() != val) return -EWOULDBLOCK;
    const double t0 = emscripten_get_now();
    while (a->load() == val)
    {
        const double t = emscripten_get_now() - t0;
        if (t >= ms) return -ETIMEDOUT;
        if (t < 0.1) continue;
        if (vkw_can_suspend())
        {
            Suspend s;
            vkw_futex_js((int)(intptr_t)addr, (int)val, std::min(ms - t, 20.0));
        }
        else emscripten_proxy_execute_queue(emscripten_proxy_get_system_queue());
    }
    return 0;
}
