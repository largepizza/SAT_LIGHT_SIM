// storm_bench: shared types. Everything is metres and seconds; x is the shear (downwind) axis, y across, z up.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <immintrin.h>
#include <mutex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

struct V3 { float x = 0, y = 0, z = 0; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) { return a * (1.0f / std::max(len(a), 1e-20f)); }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float mix(float a, float b, float t) { return a + (b - a) * t; }
inline float clamp01(float x) { return x < 0 ? 0.f : x > 1 ? 1.f : x; }
inline float sstep(float a, float b, float x) { float t = clamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); }

extern int gThreads;   // at most 6 (the machine is shared); the process runs below normal priority

// A small persistent pool (a sweep calls this once a slice: thread creation cost more than the slice on a busy machine).
struct Pool {
    std::vector<std::thread> t; std::mutex m; std::condition_variable cv, done; const std::function<void()> *job = nullptr; uint64_t gen = 0; int left = 0; bool quit = false;
    void start(int n) { for (int i = 0; i < n; ++i) t.emplace_back([this] { uint64_t seen = 0; for (;;) { const std::function<void()> *j; { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return quit || gen != seen; }); if (quit) return; seen = gen; j = job; } (*j)(); { std::lock_guard<std::mutex> l(m); if (--left == 0) done.notify_one(); } } }); }
    void run(const std::function<void()> &f) { { std::lock_guard<std::mutex> l(m); job = &f; left = int(t.size()); ++gen; } cv.notify_all(); f(); std::unique_lock<std::mutex> l(m); done.wait(l, [&] { return left == 0; }); }
    ~Pool() { { std::lock_guard<std::mutex> l(m); quit = true; } cv.notify_all(); for (auto &x : t) x.join(); }
};
extern Pool gPool;
template <class F> void parallelFor(int n, int grain, F &&f)      // not nested
{
    std::atomic<int> next{0};
    std::function<void()> work = [&] { for (;;) { int a = next.fetch_add(grain); if (a >= n) return; for (int i = a, e = std::min(n, a + grain); i < e; ++i) f(i); } };
    if (gPool.t.empty() || n <= grain) work(); else gPool.run(work);
}

// A scalar grid; cell centres; index (x fastest, then y, then z).
struct Grid {
    int nx = 0, ny = 0, nz = 0;
    std::vector<float> v;
    void init(int x, int y, int z, float f = 0) { nx = x; ny = y; nz = z; v.assign(size_t(x) * y * z, f); }
    size_t idx(int x, int y, int z) const { return (size_t(z) * ny + y) * nx + x; }
    float at(int x, int y, int z) const { return v[idx(x, y, z)]; }
    float atc(int x, int y, int z) const { return at(std::clamp(x, 0, nx - 1), std::clamp(y, 0, ny - 1), std::clamp(z, 0, nz - 1)); }
    // trilinear at cell coordinates (0 = the first cell's centre), clamped at the borders
    float tri(float x, float y, float z) const
    {
        x = std::clamp(x, 0.f, nx - 1.001f); y = std::clamp(y, 0.f, ny - 1.001f); z = std::clamp(z, 0.f, nz - 1.001f);
        int i = int(x), j = int(y), k = int(z);
        float a = x - i, b = y - j, c = z - k;
        const float *p = &v[idx(i, j, k)]; size_t sy = nx, sz = size_t(nx) * ny;
        float c0 = mix(mix(p[0], p[1], a), mix(p[sy], p[sy + 1], a), b);
        float c1 = mix(mix(p[sz], p[sz + 1], a), mix(p[sz + sy], p[sz + sy + 1], a), b);
        return mix(c0, c1, c);
    }
    // cubic B-spline (smooth: no terraces of the grid on a steep cloud edge), as eight trilinear reads
    float cub(float x, float y, float z) const
    {
        float g[3][2], o[3][2], q[3] = {x, y, z}; for (int a = 0; a < 3; ++a) { float i = std::floor(q[a]), f = q[a] - i, f2 = f * f, f3 = f2 * f; float w0 = (1 - 3 * f + 3 * f2 - f3) / 6, w1 = (4 - 6 * f2 + 3 * f3) / 6, w3 = f3 / 6, w2 = 1 - w0 - w1 - w3; g[a][0] = w0 + w1; g[a][1] = w2 + w3; o[a][0] = i - 1 + w1 / g[a][0]; o[a][1] = i + 1 + w3 / g[a][1]; }
        float s = 0; for (int k = 0; k < 2; ++k) for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) s += g[0][i] * g[1][j] * g[2][k] * tri(o[0][i], o[1][j], o[2][k]); return s;
    }
};

struct StormMeta {
    std::string dir, name, source;
    int nx = 0, ny = 0, nz = 0, nt = 0;
    float dx = 0, dz = 0, dt = 0, t0 = 0, groundZ = 0;
    std::vector<std::string> fields;
    bool has(const char *f) const { return std::find(fields.begin(), fields.end(), f) != fields.end(); }
};

bool readMeta(const std::string &dir, StormMeta &m);
void writeMeta(const StormMeta &m);
bool readField(const StormMeta &m, const char *f, int frame, Grid &g);          // false when the file is missing
void writeField(const StormMeta &m, const char *f, int frame, const Grid &g);

// Display extinction (1/m) from the water contents (kg/m3): FORMAT.md.
constexpr float kExtC = 150.f, kExtI = 41.f, kExtR = 1.5f;

struct Frame { Grid sig, rain; };     // sig = cloud + ice extinction, rain apart (metrics leave it out)
bool loadFrame(const StormMeta &m, int f, Frame &fr);

struct Image { int w = 0, h = 0; std::vector<V3> p; void init(int W, int H) { w = W; h = H; p.assign(size_t(W) * H, {}); } };
void writePPM(const std::string &path, const Image &im);      // linear in, tone-mapped sRGB out

struct RenderOpts { int w = 480, h = 300, ho = 0; float sunAz = 215, sunEl = 38; float dist = 0; };
struct Lit { const StormMeta *m; const Frame *f; Grid sun, sky, gnd, occ; V3 sunDir; };
void lightVolumes(const StormMeta &m, const Frame &f, const RenderOpts &o, Lit &l);
// view: 0 ground, 1 from 10 km, 2 nadir, 3 the tower from the ground, near. ext: the storm's extents over its life (cx, cy, half width, top) for a fixed frame
struct Extent { float cx = 0, cy = 0, half = 10000, top = 12000, tx = 0, ty = 0; };      // tx, ty: the tower's place
void renderView(const Lit &l, const RenderOpts &o, const Extent &e, int view, Image &im);

struct Args { std::vector<std::string> pos; std::vector<std::pair<std::string, std::string>> kv;
    std::string s(const char *k, const char *d) const { for (auto &p : kv) if (p.first == k) return p.second; return d; }
    float f(const char *k, float d) const { for (auto &p : kv) if (p.first == k) return float(atof(p.second.c_str())); return d; }
    bool on(const char *k) const { for (auto &p : kv) if (p.first == k) return true; return false; } };
int cmdMetrics(const Args &a);
int cmdDiff(const Args &a);
int genBasic(const Args &a);      // blob | today
int genThermals(const Args &a);
int genHybrid(const Args &a);

// ---- noise ------------------------------------------------------------------------------------------------------
inline uint32_t hash3(int x, int y, int z, uint32_t s)
{
    uint32_t h = uint32_t(x) * 0x7FEB352Du ^ uint32_t(y) * 0x9E3779B1u ^ uint32_t(z) * 0x846CA68Bu ^ s * 0xC2B2AE35u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15; return h;
}
inline float u01(uint32_t h) { return float(h >> 8) * (1.0f / 16777216.0f); }
struct Rng { uint32_t s; uint32_t n = 0; float operator()() { return u01(hash3(int(n++), 17, 5, s)); } };
// gradient noise about -0.7 .. 0.7
inline float perlin(V3 p, uint32_t s)
{
    float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z); int X = int(fx), Y = int(fy), Z = int(fz);
    float x = p.x - fx, y = p.y - fy, z = p.z - fz;
    auto g = [&](int i, int j, int k) { uint32_t h = hash3(X + i, Y + j, Z + k, s); static const float G[12][3] = {{1,1,0},{-1,1,0},{1,-1,0},{-1,-1,0},{1,0,1},{-1,0,1},{1,0,-1},{-1,0,-1},{0,1,1},{0,-1,1},{0,1,-1},{0,-1,-1}};
        const float *q = G[h % 12]; return q[0] * (x - i) + q[1] * (y - j) + q[2] * (z - k); };
    auto f = [](float t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    float u = f(x), v = f(y), w = f(z);
    return mix(mix(mix(g(0,0,0), g(1,0,0), u), mix(g(0,1,0), g(1,1,0), u), v), mix(mix(g(0,0,1), g(1,0,1), u), mix(g(0,1,1), g(1,1,1), u), v), w);
}
// Worley: distance to the nearest feature point (0 .. ~1), 27 cells, eight at a time
inline float worley(V3 p, uint32_t s)
{
    alignas(32) static const int ox[32] = {-1,0,1,-1,0,1,-1,0, 1,-1,0,1,-1,0,1,-1, 0,1,-1,0,1,-1,0,1, -1,0,1,1,1,1,1,1}, oy[32] = {-1,-1,-1,0,0,0,1,1, 1,-1,-1,-1,0,0,0,1, 1,1,-1,-1,-1,0,0,0, 1,1,1,1,1,1,1,1}, oz[32] = {-1,-1,-1,-1,-1,-1,-1,-1, -1,0,0,0,0,0,0,0, 0,0,1,1,1,1,1,1, 1,1,1,1,1,1,1,1};
    float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const __m256i X = _mm256_set1_epi32(int(fx)), Y = _mm256_set1_epi32(int(fy)), Z = _mm256_set1_epi32(int(fz)); const __m256 rx = _mm256_set1_ps(p.x - fx), ry = _mm256_set1_ps(p.y - fy), rz = _mm256_set1_ps(p.z - fz);
    const __m256i S = _mm256_set1_epi32(int(s * 0xC2B2AE35u)); __m256 best = _mm256_set1_ps(9.f); const __m256 k = _mm256_set1_ps(1.f / 1024);
    for (int b = 0; b < 32; b += 8) {
        __m256i a = _mm256_load_si256((const __m256i *)(ox + b)), c = _mm256_load_si256((const __m256i *)(oy + b)), d = _mm256_load_si256((const __m256i *)(oz + b));
        __m256i h = _mm256_xor_si256(_mm256_xor_si256(_mm256_mullo_epi32(_mm256_add_epi32(X, a), _mm256_set1_epi32(0x7FEB352D)), _mm256_mullo_epi32(_mm256_add_epi32(Y, c), _mm256_set1_epi32(int(0x9E3779B1u)))), _mm256_xor_si256(_mm256_mullo_epi32(_mm256_add_epi32(Z, d), _mm256_set1_epi32(int(0x846CA68Bu))), S));
        h = _mm256_xor_si256(h, _mm256_srli_epi32(h, 15)); h = _mm256_mullo_epi32(h, _mm256_set1_epi32(0x2C1B3C6D)); h = _mm256_xor_si256(h, _mm256_srli_epi32(h, 12)); h = _mm256_mullo_epi32(h, _mm256_set1_epi32(0x297A2D39)); h = _mm256_xor_si256(h, _mm256_srli_epi32(h, 15));
        const __m256i M = _mm256_set1_epi32(1023); auto j = [&](__m256i o, __m256i q, __m256 r) { return _mm256_sub_ps(_mm256_add_ps(_mm256_cvtepi32_ps(o), _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(q, M)), k)), r); };
        __m256 x = j(a, h, rx), y = j(c, _mm256_srli_epi32(h, 10), ry), z = j(d, _mm256_srli_epi32(h, 20), rz);
        best = _mm256_min_ps(best, _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(x, x), _mm256_mul_ps(y, y)), _mm256_mul_ps(z, z)));
    }
    __m128 m = _mm_min_ps(_mm256_castps256_ps128(best), _mm256_extractf128_ps(best, 1)); m = _mm_min_ps(m, _mm_movehl_ps(m, m)); m = _mm_min_ss(m, _mm_shuffle_ps(m, m, 1)); return std::sqrt(_mm_cvtss_f32(m));
}
