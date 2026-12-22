// The app's thread is the browser's main thread, which must not block: a wait suspends the WebAssembly stack (JSPI) and
// lets the page run. Only main()'s own stack can suspend; an event handler that runs meanwhile spins instead.
#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <atomic>
#include <cerrno>
#include <cstdint>

EM_JS_DEPS(vkw_platform, "$webFiles");
EM_ASYNC_JS(void, vkw_yield, (), {
    const c = Module.vkwChannel || (Module.vkwChannel = new MessageChannel());
    webFiles.suspended++;
    await new Promise(r => { c.port1.onmessage = r; c.port2.postMessage(0); });
    webFiles.suspended--;
});
EM_ASYNC_JS(void, vkw_next_frame, (), {
    webFiles.suspended++;
    await new Promise(r => { let done = false; const f = () => { if (!done) { done = true; r(); } };
        requestAnimationFrame(f); if (document.hidden) setTimeout(f, 100); });
    webFiles.suspended--;
});
EM_JS(int, vkw_trace, (), { return Module.vkwTrace | 0; });
EM_JS(int, vkw_timers, (), { return Module.preinitializedWebGPUDevice.features.has('chromium-experimental-timestamp-query-inside-passes') ? 1 : 0; });
EM_JS(int, vkw_can_suspend, (), { return webFiles.suspended ? 0 : 1; });

// Every blocking primitive (join, mutex, condition variable) ends here. A worker main() waits for may itself need the
// page (a file still to be fetched, a thread to start), so main() yields between looks. Returning early is allowed:
// callers re-check and wait again.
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
        if (!vkw_can_suspend()) return __real_emscripten_futex_wait(addr, val, ms - t);
        vkw_yield();
    }
    return 0;
}
