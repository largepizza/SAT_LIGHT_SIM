// The app's thread is the browser's main thread, which must not block: a wait suspends the WebAssembly stack (JSPI) and
// lets the page run. Only main()'s own stack can suspend; an event handler that runs meanwhile spins instead.
#include <emscripten/em_js.h>
#include <emscripten/proxying.h>
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdint>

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
// A phone's frames, once the app runs (App::mainLoop sets the interval; 0 before): the first of the display's frames that
// is `ms` after the last one shown, so 30 a second is every second frame of a 60-Hz screen and every fourth of a 120-Hz one.
// A touch takes the next one. Hidden, the page gets no frames and nothing runs until it is looked at again.
EM_ASYNC_JS(void, vkw_paced_frame_js, (double ms), {
    const M = Module;
    if (!M.vkwPace) {
        M.vkwPace = { last: 0, wake: false };
        for (const e of ['pointerdown', 'touchstart', 'keydown', 'wheel']) addEventListener(e, () => { M.vkwPace.wake = true; }, { capture: true, passive: true });
    }
    await new Promise(r => { const p = M.vkwPace, f = t => {
        if (!p.wake && t - p.last < ms - 4) { requestAnimationFrame(f); return; }
        p.wake = false, p.last = t, r(); };
        requestAnimationFrame(f); });
});
// Set while main()'s stack is suspended: whatever runs then is an event handler, which cannot suspend. Counted here, on
// main()'s own stack: in JavaScript the count fell when the promise was settled, a moment before main() ran again, and a
// handler in that gap took itself for main().
static int suspended = 0;
struct Suspend { Suspend() { ++suspended; } ~Suspend() { --suspended; } };
extern "C" void vkw_yield() { Suspend s; vkw_yield_js(); }
static double paceMs = 0;
extern "C" void vkw_frame_interval(double ms) { paceMs = ms; }
extern "C" void vkw_next_frame() { Suspend s; if (paceMs > 0) vkw_paced_frame_js(paceMs); else vkw_next_frame_js(); }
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
// gives (one byte for a tile that does not exist).
EM_JS(void, web_tile_request, (int kind, int id, int z, int x, int y), {
    const done = Module.webTiles || (Module.webTiles = []);
    if (kind == 2) {
        const M = Module;
        M.streetTiles = M.streetTiles || fetch('https://tiles.openfreemap.org/planet', { credentials: 'omit', referrerPolicy: 'no-referrer' })
            .then(r => r.json()).then(j => j.tiles[0]).catch(() => { M.streetTiles = null; return null; });
        Promise.resolve(M.streetTiles)
            .then(t => t && fetch(t.replace('{z}', z).replace('{x}', x).replace('{y}', y), { cache: 'force-cache', credentials: 'omit', referrerPolicy: 'no-referrer' }))
            .then(r => !r ? null : r.status == 204 || r.status == 404 ? new ArrayBuffer(1) : r.ok ? r.arrayBuffer() : null).catch(() => null)
            .then(b => done.push([id, b && new Uint8Array(b)]));
        return;
    }
    const url = kind == 0 ? (Module.terrainTiles || 'https://s3.amazonaws.com/elevation-tiles-prod/terrarium/') + z + '/' + x + '/' + y + '.png'
              : (Module.colourTiles || 'https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless_3857/default/g/') + z + '/' + y + '/' + x + '.jpg';
    fetch(url, { cache: 'force-cache', credentials: 'omit', referrerPolicy: 'no-referrer' })
        .then(r => r.ok ? r.arrayBuffer() : null).catch(() => null)
        .then(b => done.push([id, b && new Uint8Array(b)]));
});
// The oldest arrival: its id (-1: none) and size (0: it failed), then its bytes.
EM_JS(int, web_tile_id, (), { const t = Module.webTiles; return t && t.length ? t[0][0] : -1; });
EM_JS(int, web_tile_size, (), { const b = Module.webTiles[0][1]; return b ? b.length : 0; });
EM_JS(void, web_tile_take, (unsigned char *to), { const b = Module.webTiles.shift()[1]; if (b) HEAPU8.set(b, to); });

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
        if (vkw_can_suspend()) vkw_yield();
        else emscripten_proxy_execute_queue(emscripten_proxy_get_system_queue());
    }
    return 0;
}
