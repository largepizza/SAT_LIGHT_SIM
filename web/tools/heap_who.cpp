// Who holds the program's memory: a measuring build only (cmake -DSAT_HEAP_WHO=ON; web/MOBILE.md, "Memory").
// Every allocation from 32 KB on, and of the smaller ones a sample each 128 KB handed out (it stands for those 128 KB),
// is written down with the functions that asked for it. vkwHeapWho(): JSON, KB by caller, now and when most was in use.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <emscripten.h>
#include <new>

extern "C" {
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__real_memalign(size_t, size_t);
void __real_free(void *);
}
EM_JS_DEPS(heapwho, "$stringToUTF8");
EM_JS(void, who_stack, (char *to, int n), {
  Error.stackTraceLimit = 40;
  const s = new Error().stack.split('\n').slice(1).map(l => l.trim().replace(/^at /, '').split(' (')[0].replace(/^satlightsim\.wasm\./, ''))
    .filter(l => !/^(who_|__wrap_|std::__2|operator new|wasm:|invoke|dynCall|nlohmann|void std|unsigned|decltype|bool std|emscripten|_do_call|Object\.|callUser)/.test(l) && !/^std::/.test(l));
  stringToUTF8(s.slice(0, 7).join(' < ').split('"').join(''), to, n);
});

namespace {
constexpr uint32_t kBig = 32768, kEach = 131072, kBuckets = 16384, kWays = 8, kSites = 6000;
struct Held { uint32_t p, site, bytes; };
Held held[kBuckets][kWays];
struct Site { uint32_t hash; char name[420]; int64_t now, top; } *sites;
std::atomic<uint32_t> nSites{0};
std::atomic<int64_t> inUse{0};
int64_t topUse = 0, noted = 0, dropped = 0;
std::atomic_flag lockFlag = ATOMIC_FLAG_INIT;
thread_local int inside = 0;
thread_local uint32_t gone = 0;
struct Lock { Lock() { while (lockFlag.test_and_set(std::memory_order_acquire)) {} } ~Lock() { lockFlag.clear(std::memory_order_release); } };
uint32_t bucket(uint32_t p) { return ((p >> 3) * 2654435761u) >> 18; }

void note(void *p, size_t n)
{
    if (!p || inside) return;
    uint32_t w = (uint32_t)n;
    if (n < kBig)
    {
        if ((gone += (uint32_t)n) < kEach) return;
        w = gone, gone = 0;
    }
    inside = 1;
    static thread_local char name[420];
    who_stack(name, sizeof name);
    uint32_t h = 2166136261u;
    for (const char *c = name; *c; ++c) h = (h ^ (uint8_t)*c) * 16777619u;
    {
        Lock l;
        if (!sites) sites = (Site *)__real_calloc(kSites, sizeof(Site));
        uint32_t s = 0, c = nSites;
        while (s < c && sites[s].hash != h) ++s;
        if (s == c)
        {
            if (c == kSites) s = 0;
            else sites[s].hash = h, memcpy(sites[s].name, name, sizeof name), nSites = c + 1;
        }
        Held *b = held[bucket((uint32_t)(uintptr_t)p)];
        int k = 0;
        while (k < (int)kWays && b[k].p) ++k;
        if (k == (int)kWays) dropped += w;
        else
        {
            b[k] = {(uint32_t)(uintptr_t)p, s, w};
            sites[s].now += w, inUse += w;
            if (inUse > topUse) topUse = inUse;
            if (inUse > noted + (4 << 20))
            {
                noted = inUse;
                for (uint32_t i = 0; i < nSites; ++i) sites[i].top = sites[i].now;
            }
        }
    }
    inside = 0;
}
void forget(void *p)
{
    if (!p) return;
    Held *b = held[bucket((uint32_t)(uintptr_t)p)];
    for (int k = 0; k < (int)kWays; ++k)
        if (__atomic_load_n(&b[k].p, __ATOMIC_RELAXED) == (uint32_t)(uintptr_t)p)
        {
            Lock l;
            sites[b[k].site].now -= b[k].bytes, inUse -= b[k].bytes;
            b[k].p = 0;
            return;
        }
}
} // namespace

extern "C" {
void *__wrap_malloc(size_t n) { void *p = __real_malloc(n); note(p, n); return p; }
void *__wrap_calloc(size_t a, size_t b) { void *p = __real_calloc(a, b); note(p, a * b); return p; }
void *__wrap_realloc(void *q, size_t n) { forget(q); void *p = __real_realloc(q, n); note(p, n); return p; }
void *__wrap_memalign(size_t a, size_t n) { void *p = __real_memalign(a, n); note(p, n); return p; }
void *__wrap_aligned_alloc(size_t a, size_t n) { return __wrap_memalign(a, n); }
int __wrap_posix_memalign(void **o, size_t a, size_t n) { *o = __wrap_memalign(a, n); return *o ? 0 : 12; }
void __wrap_free(void *p) { forget(p); __real_free(p); }
void *__wrap__Znwm(size_t n) { return __wrap_malloc(n); }
void *__wrap__Znam(size_t n) { return __wrap_malloc(n); }
void *__wrap__ZnwmRKSt9nothrow_t(size_t n, const void *) { return __wrap_malloc(n); }
void *__wrap__ZnamRKSt9nothrow_t(size_t n, const void *) { return __wrap_malloc(n); }
void *__wrap__ZnwmSt11align_val_t(size_t n, size_t a) { return __wrap_memalign(a, n); }
void *__wrap__ZnamSt11align_val_t(size_t n, size_t a) { return __wrap_memalign(a, n); }
void __wrap__ZdlPv(void *p) { __wrap_free(p); }
void __wrap__ZdaPv(void *p) { __wrap_free(p); }
void __wrap__ZdlPvm(void *p, size_t) { __wrap_free(p); }
void __wrap__ZdaPvm(void *p, size_t) { __wrap_free(p); }
void __wrap__ZdlPvSt11align_val_t(void *p, size_t) { __wrap_free(p); }
void __wrap__ZdaPvSt11align_val_t(void *p, size_t) { __wrap_free(p); }
void __wrap__ZdlPvmSt11align_val_t(void *p, size_t, size_t) { __wrap_free(p); }
void __wrap__ZdaPvmSt11align_val_t(void *p, size_t, size_t) { __wrap_free(p); }

EMSCRIPTEN_KEEPALIVE const char *vkwHeapWho()
{
    static char *out = nullptr;
    constexpr size_t N = 1500000;
    Lock l;
    if (!out) out = (char *)__real_malloc(N);
    size_t at = snprintf(out, N, "{\"use\":%lld,\"top\":%lld,\"dropped\":%lld,\"list\":[[0,0,\"\"]", (long long)inUse >> 10, (long long)topUse >> 10, (long long)dropped >> 10);
    for (uint32_t i = 0; i < nSites && at < N - 600; ++i)
        if (sites[i].now > 200000 || sites[i].top > 200000)
            at += snprintf(out + at, N - at, ",[%lld,%lld,\"%s\"]", (long long)sites[i].now >> 10, (long long)sites[i].top >> 10, sites[i].name);
    snprintf(out + at, N - at, "]}");
    return out;
}
}
