// Threads are kept when they end, for the next one to run on. Only the page's own thread can start or take back a
// browser worker, and it does so between frames: the app's bursts of short threads (a few for each piece of a background
// job) waited for it again and again, and a job that takes 3 s on the desktop took 12 to 47. A kept thread is started
// with a futex, which needs nobody. Linked with --wrap; a thread that asks for attributes of its own is left alone.
// What does not start afresh is the app's own thread_local data: a flag set there must be put back (gBuildBg).
#include <emscripten/threading.h>
#include <pthread.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <emscripten/em_js.h>
// The cores the app sees: no more than its bursts of threads have workers for. The pool is made at the start (CMakeLists.txt,
// boot.js: Module.satWorkers), and a thread past it could not start while main() is busy. Asked once, by main().
EM_JS(int, vkw_cores, (), { return Math.min(Module.satCores || 8, navigator.hardwareConcurrency || 4); });
extern "C" int emscripten_num_logical_cores(void)
{
    static std::atomic<int> n{0};
    if (!n && emscripten_is_main_browser_thread()) n = vkw_cores();
    return n ? n.load() : 4;
}

EM_JS(void, vkw_who, (int n), { console.log('[threads] ' + n + ' at once: ' + new Error().stack.split('\n').slice(3, 14).map(s => s.trim().split(' (')[0]).join(' < ')); });
extern "C" int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);
extern "C" int __real_pthread_join(pthread_t t, void **out);
extern "C" int __real_pthread_detach(pthread_t t);

namespace
{
enum State : uint32_t { Running, Ended, Detached };
struct Kept
{
    void *(*fn)(void *) = nullptr;
    void *arg = nullptr, *result = nullptr;
    pthread_t id = 0;
    std::atomic<uint32_t> state{Running}, turn{0};
};
std::mutex lock;
std::vector<Kept *> idle;
std::unordered_map<pthread_t, Kept *> all;

void await(std::atomic<uint32_t> &a, uint32_t while_)
{
    while (a.load() == while_) emscripten_futex_wait(&a, while_, INFINITY);
}
Kept *find(pthread_t t)
{
    std::lock_guard<std::mutex> l(lock);
    auto it = all.find(t);
    return it == all.end() ? nullptr : it->second;
}
void keep(Kept *k)
{
    std::lock_guard<std::mutex> l(lock);
    idle.push_back(k);
}
void *live(void *p)
{
    auto *k = (Kept *)p;
    {
        std::lock_guard<std::mutex> l(lock);
        all[k->id = pthread_self()] = k;
    }
    for (uint32_t turn = 0;; ++turn)
    {
        k->result = k->fn(k->arg);
        auto &own = std::__thread_local_data();     // libc++'s part of a thread's end
        delete own.get();
        own.set_pointer(nullptr);
        if (k->state.exchange(Ended) == Detached) keep(k);
        else emscripten_futex_wake(&k->state, INT32_MAX);
        await(k->turn, turn);
    }
}
}

extern "C" int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    if (attr) return __real_pthread_create(t, attr, fn, arg);
    Kept *k = nullptr;
    {
        std::lock_guard<std::mutex> l(lock);
        if (!idle.empty()) k = idle.back(), idle.pop_back();
    }
    if (k)
    {
        k->fn = fn, k->arg = arg;
        k->state = Running;
        *t = k->id;
        ++k->turn;
        emscripten_futex_wake(&k->turn, 1);
        return 0;
    }
    k = new Kept;
    k->fn = fn, k->arg = arg;
    pthread_t id;
    static const bool tell = getenv("VKWGPU_THREADS") != nullptr; // who asks for the pool's last workers
    if (static std::atomic<int> made{0}; ++made > 12 && tell) vkw_who(made.load());
    if (const int err = __real_pthread_create(&id, nullptr, live, k)) { delete k; return err; }
    std::lock_guard<std::mutex> l(lock);
    all[id] = k;
    *t = id;
    return 0;
}
extern "C" int __wrap_pthread_join(pthread_t t, void **out)
{
    Kept *k = find(t);
    if (!k) return __real_pthread_join(t, out);
    await(k->state, Running);
    if (out) *out = k->result;
    keep(k);
    return 0;
}
extern "C" int __wrap_pthread_detach(pthread_t t)
{
    Kept *k = find(t);
    if (!k) return __real_pthread_detach(t);
    if (k->state.exchange(Detached) == Ended) keep(k);
    return 0;
}
