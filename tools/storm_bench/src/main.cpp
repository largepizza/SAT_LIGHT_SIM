// storm_bench: read a storm in the exchange format (storms/FORMAT.md), render its life, measure it. See README.md.
#include "common.h"
#include <filesystem>
#include <immintrin.h>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#endif
namespace fs = std::filesystem;
int gThreads = 6;
Pool gPool;

static std::string jstr(const std::string &j, const char *k)
{ size_t p = j.find(std::string("\"") + k + "\""); if (p == j.npos) return ""; p = j.find(':', p) + 1; while (j[p] == ' ' || j[p] == '\n' || j[p] == '\r' || j[p] == '\t') ++p;
  if (j[p] == '"') { size_t e = j.find('"', p + 1); return j.substr(p + 1, e - p - 1); }
  if (j[p] == '[') { size_t e = j.find(']', p); return j.substr(p + 1, e - p - 1); }
  size_t e = j.find_first_of(",}\n", p); return j.substr(p, e - p); }

bool readMeta(const std::string &dir, StormMeta &m)
{
    FILE *f = fopen((dir + "/storm.json").c_str(), "rb"); if (!f) { fprintf(stderr, "no storm.json in %s\n", dir.c_str()); return false; }
    std::string j; char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) j.append(b, n); fclose(f);
    m.dir = dir; m.name = jstr(j, "name"); m.source = jstr(j, "source");
    auto num = [&](const char *k) { return float(atof(jstr(j, k).c_str())); };
    m.nx = int(num("nx")); m.ny = int(num("ny")); m.nz = int(num("nz")); m.nt = int(num("nt")); m.dx = num("dx_m"); m.dz = num("dz_m"); m.dt = num("dt_s"); m.t0 = num("t0_s"); m.groundZ = num("ground_z_m");
    std::string fl = jstr(j, "fields"); m.fields.clear(); for (size_t p = 0; (p = fl.find('"', p)) != fl.npos;) { size_t e = fl.find('"', p + 1); m.fields.push_back(fl.substr(p + 1, e - p - 1)); p = e + 1; }
    return m.nx > 0 && m.nt > 0;
}
void writeMeta(const StormMeta &m)
{
    fs::create_directories(m.dir); FILE *f = fopen((m.dir + "/storm.json").c_str(), "wb"); if (!f) return;
    fprintf(f, "{\"name\":\"%s\",\"source\":\"%s\",\"nx\":%d,\"ny\":%d,\"nz\":%d,\"dx_m\":%g,\"dz_m\":%g,\"nt\":%d,\"dt_s\":%g,\"t0_s\":%g,\"ground_z_m\":%g,\"fields\":[", m.name.c_str(), m.source.c_str(), m.nx, m.ny, m.nz, m.dx, m.dz, m.nt, m.dt, m.t0, m.groundZ);
    for (size_t i = 0; i < m.fields.size(); ++i) fprintf(f, "%s\"%s\"", i ? "," : "", m.fields[i].c_str()); fprintf(f, "]}\n"); fclose(f);
}
static std::string fpath(const StormMeta &m, const char *f, int fr) { char b[64]; snprintf(b, sizeof b, "/%s_%04d.f16", f, fr); return m.dir + b; }
bool readField(const StormMeta &m, const char *f, int fr, Grid &g)
{
    FILE *fp = fopen(fpath(m, f, fr).c_str(), "rb"); if (!fp) return false;
    size_t n = size_t(m.nx) * m.ny * m.nz; std::vector<uint16_t> h(n + 8); size_t got = fread(h.data(), 2, n, fp); fclose(fp); if (got != n) return false;   // (still being written)
    g.init(m.nx, m.ny, m.nz); size_t s = size_t(m.nx) * m.ny;
    parallelFor(m.nz, 4, [&](int k) { size_t i = s * k, e = i + s; for (; i + 8 <= e; i += 8) _mm256_storeu_ps(&g.v[i], _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)&h[i]))); for (; i < e; ++i) { _mm_store_ss(&g.v[i], _mm_cvtph_ps(_mm_cvtsi32_si128(h[i]))); } });
    return true;
}
void writeField(const StormMeta &m, const char *f, int fr, const Grid &g)
{
    size_t n = g.v.size(); std::vector<uint16_t> h(n + 8); size_t i = 0; for (; i + 8 <= n; i += 8) _mm_storeu_si128((__m128i *)&h[i], _mm256_cvtps_ph(_mm256_loadu_ps(&g.v[i]), 0)); for (; i < n; ++i) h[i] = uint16_t(_mm_cvtsi128_si32(_mm_cvtps_ph(_mm_load_ss(&g.v[i]), 0)));
    FILE *fp = fopen(fpath(m, f, fr).c_str(), "wb"); if (!fp) { fprintf(stderr, "cannot write a field\n"); return; } fwrite(h.data(), 2, n, fp); fclose(fp);
}
bool loadFrame(const StormMeta &m, int f, Frame &fr)
{
    Grid qi, qr; fr.rain = Grid();
    if (!readField(m, "qc", f, fr.sig)) return false;
    bool hi = readField(m, "qi", f, qi), hr = readField(m, "qr", f, qr); size_t s = size_t(m.nx) * m.ny; if (hr) fr.rain = qr;
    parallelFor(m.nz, 4, [&](int k) { for (size_t i = s * k, e = i + s; i < e; ++i) { fr.sig.v[i] = std::max(0.f, kExtC * fr.sig.v[i] + (hi ? kExtI * qi.v[i] : 0)); if (hr) fr.rain.v[i] = std::max(0.f, kExtR * qr.v[i]); } });
    return true;
}

// The storm's extents over the given frames (columns of optical depth > 0.5), for one fixed camera.
static Extent extentOf(const StormMeta &m, const std::vector<int> &fr)
{
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, top = 3000; Frame f; double mw = 0, mx = 0, my = 0;
    for (int t : fr) { if (!loadFrame(m, t, f)) continue;
        std::vector<float> col(size_t(m.nx) * m.ny); std::vector<float> tz(m.nz);
        parallelFor(m.ny, 4, [&](int y) { for (int z = 0; z < m.nz; ++z) for (int x = 0; x < m.nx; ++x) col[size_t(y) * m.nx + x] += f.sig.at(x, y, z) * m.dz; });
        for (int y = 0; y < m.ny; ++y) for (int x = 0; x < m.nx; ++x) if (col[size_t(y) * m.nx + x] > 0.5f) { x0 = std::min(x0, x * m.dx); x1 = std::max(x1, x * m.dx); y0 = std::min(y0, y * m.dx); y1 = std::max(y1, y * m.dx); }
        for (int z = 0; z < m.nz && z * m.dz < 6000; ++z) for (int y = 0; y < m.ny; y += 2) for (int x = 0; x < m.nx; x += 2) { float q = std::min(f.sig.at(x, y, z), 0.05f); mw += q; mx += q * x * m.dx; my += q * y * m.dx; }
        for (int z = m.nz - 1; z >= 0; --z) { bool any = false; size_t a = f.sig.idx(0, 0, z); for (size_t i = 0; i < size_t(m.nx) * m.ny && !any; ++i) any = f.sig.v[a + i] > 1e-3f; if (any) { top = std::max(top, (z + 1) * m.dz); break; } } }
    Extent e; if (x1 < x0) { e.cx = m.nx * m.dx / 2; e.cy = m.ny * m.dx / 2; e.half = e.cx; e.top = top; return e; }
    e.tx = mw > 0 ? float(mx / mw) : e.cx; e.ty = mw > 0 ? float(my / mw) : e.cy; e.cx = (x0 + x1) / 2; e.cy = (y0 + y1) / 2; e.half = std::max({(x1 - x0) / 2, (y1 - y0) / 2, 4000.f}); e.top = top; return e;
}

static int cmdRender(const Args &a)
{
    StormMeta m; if (!readMeta(a.pos.at(1), m)) return 1; std::string out = a.s("out", "bench_out"); fs::create_directories(out);
    RenderOpts o; o.w = int(a.f("w", 480)); o.h = int(a.f("h", 300)); o.ho = int(a.f("ho", 0)); o.sunAz = a.f("sun-az", 215); o.sunEl = a.f("sun-el", 38); o.dist = a.f("dist", 0);
    int n = int(a.f("times", 10)), f0 = int(a.f("from", 0)), f1 = std::min(int(a.f("to", float(m.nt - 1))), m.nt - 1);
    // frames written so far (a simulation may still run)
    while (f1 > f0) { FILE *fp = fopen(fpath(m, "qc", f1).c_str(), "rb"); if (fp) { fclose(fp); break; } --f1; }
    std::vector<int> fr; if (a.on("frames")) { std::string s = a.s("frames", ""); for (size_t p = 0; p < s.size();) { fr.push_back(atoi(s.c_str() + p)); p = s.find(',', p); if (p == s.npos) break; ++p; } }
    else { n = std::min(n, f1 - f0 + 1); for (int i = 0; i < n; ++i) fr.push_back(f0 + int((f1 - f0) * (i + 0.5f * (n == 1)) / std::max(1, n - 1) + 0.5f)); }
    std::string views = a.s("views", "gao");
    Extent e; if (a.on("extent")) { sscanf(a.s("extent", "").c_str(), "%f,%f,%f,%f", &e.cx, &e.cy, &e.half, &e.top); e.tx = e.cx; e.ty = e.cy; }
    else { std::vector<int> probe; for (size_t i = 0; i < fr.size(); i += std::max<size_t>(1, fr.size() / 5)) probe.push_back(fr[i]); probe.push_back(fr.back()); e = extentOf(m, probe); }
    FILE *ix = fopen((out + "/frames.txt").c_str(), "wb"); fprintf(ix, "extent %g %g %g %g\n", e.cx, e.cy, e.half, e.top);
    for (int t : fr) {
        auto c0 = std::chrono::steady_clock::now(); Frame f; if (!loadFrame(m, t, f)) { fprintf(stderr, "frame %d missing\n", t); continue; }
        Lit l; lightVolumes(m, f, o, l); auto c1 = std::chrono::steady_clock::now(); Image im;
        for (char v : views) { int k = v == 'g' ? 0 : v == 'a' ? 1 : v == 'c' ? 3 : 2; renderView(l, o, e, k, im); char b[64]; snprintf(b, sizeof b, "/%c_%04d.ppm", v, t); writePPM(out + b, im); }
        auto c2 = std::chrono::steady_clock::now(); fprintf(ix, "%d %g\n", t, m.t0 + t * m.dt);
        printf("frame %d t=%.0f s  load+light %.2f s  views %.2f s\n", t, m.t0 + t * m.dt, std::chrono::duration<double>(c1 - c0).count(), std::chrono::duration<double>(c2 - c1).count()); fflush(stdout);
    }
    fclose(ix); return 0;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#endif
    Args a; for (int i = 1; i < argc; ++i) { std::string s = argv[i]; if (s.rfind("--", 0) == 0) { std::string v; if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) != 0) v = argv[++i]; a.kv.push_back({s.substr(2), v}); } else a.pos.push_back(s); }
    gThreads = std::clamp(int(a.f("threads", 6)), 1, 6);
    gPool.start(gThreads - 1);
    std::string c = a.pos.empty() ? "" : a.pos[0];
    if (c == "render" && a.pos.size() > 1) return cmdRender(a);
    if (c == "metrics" && a.pos.size() > 1) return cmdMetrics(a);
    if (c == "diff" && a.pos.size() > 2) return cmdDiff(a);
    if (c == "gen" && a.pos.size() > 1) { if (a.pos[1] == "thermals") return genThermals(a); if (a.pos[1] == "hybrid" || a.pos[1] == "keyed") return genHybrid(a); return genBasic(a); }
    fprintf(stderr, "storm_bench render <storm> --out d [--times 10|--frames 1,2] [--views gao] [--w 480 --h 300] [--sun-az --sun-el]\n"
                    "storm_bench metrics <storm> --out numbers.json [--every 1]\n"
                    "storm_bench gen blob|today|thermals|hybrid|keyed --out <storm> [--in <storm>] [...]\n"
                    "storm_bench diff <true> <rebuilt> [--every K]\n");
    return 2;
}
