// The storm map as shaders/cloud_v2_stormmap.comp bakes it, on the CPU, for one version of its numbers: how much of a storm line is
// cloud at a height, whether an eye is inside, which part of the bake fills it. Keep it in step with the shader (checked against
// `storms map` tops: cover.py check).
//   cover <cells.json> <x km east of the eye> <y km north> <half width km> <out.f32> [name=value ...]
// Writes 512 x 512 x 64 margins (m; x fastest, then y, then height) and prints the numbers of the eye's column.
// (The map's own storm regions, which need the app's weather cube, are left out; the base and the span are one number each.)
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>
using glm::vec2; using glm::vec3; using glm::vec4; using glm::dvec3; using glm::uvec4;
using nlohmann::json;
constexpr float kRe = 6371000.0f;
static std::map<std::string, float> V{{"soft", 190}, {"trA", 1.2f}, {"trB", 1.0f}, {"lean", 1}, {"cap", 63}, {"mass", 2}, {"rainfill", 1}, {"radius", 1}, {"base", 450}, {"span", 14330}, {"only", 0},
                                      {"m0", 0.03f}, {"m1", 0.05f}, {"m2", 0.17f}, {"cut", 1.5f}, {"any", 0.2f}, {"gain", 1.5f}, {"c0", 1}, {"c1", 1}, {"c2", 1}, {"thr", 0}, {"rm", 0.05f}, {"gA", 0}, {"gB", 0.5f}, {"wob", 0}, {"rlo", 0.3f}, {"rhi", 0.7f}};
struct Cell { vec3 d, sh; float body, role, size, reach, peak; vec4 rain; float rainR; };
static std::vector<Cell> cells;
static std::vector<std::vector<int>> bins;
static float ss(float a, float b, float x) { const float t = glm::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3 - 2 * t); }
static vec4 rnd(uvec4 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    return vec4(v >> 8u) * (1.0f / 16777216.0f);
}
static uint32_t binKey(const dvec3 &w)
{
    const dvec3 a = glm::abs(w);
    const int f = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
    const double mj = f == 0 ? w.x : f == 1 ? w.y : w.z, u = f == 0 ? w.y : w.x, v = f == 2 ? w.y : w.z;
    const auto ix = [&](double q) { return (uint32_t)glm::clamp(std::floor((std::atan(q / std::fabs(mj)) + 0.7853982) * (256 / 1.5707963)), 0.0, 255.0); };
    return (uint32_t)(f * 2 + (mj < 0)) * 65536 + ix(v) * 256 + ix(u);
}
static double daySec; static int day;
static vec2 clk(float K, float h, uint32_t &n)
{
    const float k = std::floor(K + 0.5f), x = (float)daySec * (k / 86400.0f) + h, f = std::floor(x);
    n = (uint32_t)day * (uint32_t)k + (uint32_t)(int)f;
    return {x - f, k};
}
static vec2 strength(const vec3 &wd, vec3 &lean)
{
    float s = 0, rn = 0, wA = 0;
    const vec3 eW = glm::normalize(vec3(-wd.y, wd.x, 0)), nW = glm::cross(wd, eW);
    vec3 l = eW * 0.03f;
    for (int i : bins[binKey(dvec3(wd))]) {
        const Cell &T = cells[i];
        const float d = glm::length(wd - T.d) * kRe, r = V["radius"] * (6000 * glm::mix(1.0f, 1.9f, T.size) * glm::mix(0.7f, 1.0f, T.role) + 1500);
        const float f = glm::mix(0.45f, 1.0f, T.role) * std::exp(-(d * d) / (r * r)) * (1 - ss(0.7f * T.reach, T.reach, d)), g = ss(0.02f, 0.7f, T.body) * f;
        if (T.rain.w > 0) rn = std::max(rn, T.rain.w * (1 - ss(0.1f, 1.5f, glm::length(wd - vec3(T.rain)) * kRe / std::max(T.rainR, 1.0f))));
        s += g; l += g * T.sh; wA += g;
    }
    const dvec3 q = dvec3(wd) * (6371000.0 * 6.2831853 / 1000.0);
    const auto k = [&](double a, double b, double c) { return glm::dot(q, dvec3(a, b, c)); };
    const double n = std::sin(k(.043, .061, -.052) + 1.3 * std::sin(k(-.027, .019, .031))) + std::sin(k(-.071, .038, .066) + 1.1 * std::sin(k(.022, .035, -.017)) + 2.0) + 0.7 * std::sin(k(.093, -.082, .041) + 4.0);
    lean = (eW * glm::dot(l, eW) + nW * glm::dot(l, nW)) / (wA + 0.05f);
    return {1 - std::exp(-V["gain"] * glm::clamp(1 + 0.33f * (float)n, 0.2f, 2.0f) * s), rn};
}
struct Prim { vec4 a, b; };
static std::vector<Prim> P;
static vec3 C, ex, ey;
static void lattice(uint32_t cls, float s, vec2 R, vec2 p, float K, float thr, int nTur, int nSat, float half)
{
    const float span = V["span"];
    const int n = (int)std::ceil((half + 12000) * 1.5f / s) + 1;
    const glm::ivec3 c0 = glm::ivec3(glm::floor(C * kRe / s));
    for (int kz = -n; kz <= n; ++kz) for (int ky = -n; ky <= n; ++ky) for (int kx = -n; kx <= n; ++kx) {
        const glm::ivec3 ic = c0 + glm::ivec3(kx, ky, kz);
        if (std::fabs(glm::length((dvec3(ic) + 0.5) * (double)s) - 6371000.0) > 1.37 * s) continue;
        const glm::uvec3 uc(ic);
        const vec4 h0 = rnd(uvec4(uc, cls));
        uint32_t r_;
        const vec2 ck = clk(K * glm::mix(0.8f, 1.25f, h0.x), h0.y, r_);
        const float ph = ck.x;
        const uint32_t sd = cls + 16u * (r_ + 1u);
        const vec4 h1 = rnd(uvec4(uc, sd));
        const dvec3 Q = (dvec3(ic) + dvec3(vec3(h1))) * (double)s;
        const double rad = glm::length(Q);
        if (std::fabs(rad - 6371000.0) > 0.5 * s) continue;
        const dvec3 wd = Q / rad, dP = (wd - dvec3(C)) * 6371000.0;
        vec2 x((float)glm::dot(dP, dvec3(ex)), (float)glm::dot(dP, dvec3(ey)));
        if (std::max(std::fabs(x.x), std::fabs(x.y)) > half + 10500) continue;
        vec3 ln;
        const float st = strength(vec3(wd), ln).x;
        const vec4 h2 = rnd(uvec4(uc, sd + 0x10000000u));
        float a = ss(thr, thr + 0.45f, st + 0.25f * (h2.x - 0.5f));
        if (cls && V["gA"] != 0) {      // the small ones stand in groups, with clear lanes between them
            const dvec3 q = wd * (6371000.0 * 6.2831853 / 1000.0);
            const auto k = [&](double a_, double b_, double c_) { return glm::dot(q, dvec3(a_, b_, c_)); };
            const float w = (float)(std::sin(k(.031, -.058, .049) + 1.2 * std::sin(k(.024, .029, -.021))) + std::sin(k(-.067, -.034, .057) + 1.2 * std::sin(k(-.019, .037, .026)) + 1.0));
            a *= ss(V["gA"], V["gA"] + V["gB"], w);
        }
        if (a <= (cls ? 0.02f : 3e-4f)) continue;
        float r = glm::mix(R.x, R.y, std::pow(h2.y, 1.3f)) * (0.6f + 0.4f * a), pk = span * glm::mix(p.x, p.y, h2.z) * (0.38f + 0.62f * ss(0.4f, 0.95f, st));
        if (cls) pk = std::min(pk, (cls == 1 ? 1.4f : 1.25f) * r);
        else {   // kCgWide, kCgAspect, kCgCrown
            r = glm::mix(r, std::max(r, pk / 3.8f), 0.75f);
            float q = pk / (4.8f * r); q *= q;
            pk /= std::sqrt(std::sqrt(1 + q * q));
            const float lim = std::min(13200.0f, span - 300) * glm::mix(0.86f, 1.0f, h1.w), cr = pk + 0.6f * r - 0.8f * lim;
            if (cr > 0) pk = lim - 0.2f * lim * std::exp(-cr / (0.2f * lim)) - 0.6f * r;
        }
        float g = 1 - std::min(ph / 0.55f, 1.0f); g = 1 - g * g;
        const float die = ss(0.75f, 1, ph), ends = ss(0, 0.08f, ph) * (1 - ss(0.92f, 1, ph)) * (cls ? ss(0.08f, 0.19f, std::sqrt(a / 3)) : ss(0, 0.12f, std::sqrt(a / 3))), gone = 700 * (1 - ss(0, 0.25f, ends));
        float top = pk * (0.25f + 0.75f * g) * (1 - 0.22f * die);
        r *= (0.55f + 0.45f * std::min(ph / 0.35f, 1.0f)) * (1 - 0.55f * die);
        r *= glm::mix(0.25f, 1.0f, ends); top *= glm::mix(0.2f, 1.0f, ends);
        const vec2 ld(glm::dot(ln, ex), glm::dot(ln, ey));
        const vec2 le = V["lean"] > 0 ? ld * glm::mix(0.05f, 0.22f, h2.w) + 0.07f * vec2(std::cos(6.2831853f * h1.w), std::sin(6.2831853f * h1.w)) : ld * 0.2f;
        x -= le * 0.5f * top;
        const float r1 = (cls ? 0.62f : 0.42f) * r, H = std::max(top - r1, 50.0f);
        const auto add = [&](vec4 A, vec4 B) { P.push_back({A, {B.x - gone, B.y - gone, B.z, B.w}}); };
        if (cls == 0) add({x, 0, -H}, {V["trA"] * r, V["trB"] * r1, le}); else add({x, 0, H}, {1.12f * r, r1, le});
        for (int b = 0; b < nSat; ++b) {
            const vec4 q0 = rnd(uvec4(uc, sd + 0x20000000u + (uint32_t)b * 0x01000000u));
            uint32_t m;
            const vec2 cb = clk(ck.y * glm::mix(1.6f, 2.9f, q0.x), q0.y, m);
            const vec4 q = rnd(uvec4(uc + m * 7919u, sd + 0x40000000u + (uint32_t)b * 0x01000000u));
            const float lf = ss(0, 0.45f, cb.x) * (1 - ss(0.65f, 1, cb.x)), an = 6.2831853f * (b * 0.375f + 0.17f * q.x), ds = r * (0.65f + 1.15f * q.y);
            const float tb = top * (0.84f - 0.55f * q.y + 0.14f * (q.w - 0.5f)) * lf, rb = r * (cls ? 0.38f + 0.3f * q.z : 0.45f + 0.35f * q.z) * (0.2f + 0.8f * lf);
            if (rb < 150) continue;
            add({x + ds * vec2(std::cos(an), std::sin(an)), 0, std::max(tb - 0.7f * rb, 50.0f)}, {1.15f * rb, 0.7f * rb, le});
        }
        for (int b = 0; b < nTur; ++b) {
            const vec4 q0 = rnd(uvec4(uc, sd + 0x50000000u + (uint32_t)b * 0x01000000u));
            uint32_t m;
            const vec2 cb = clk(ck.y * glm::mix(3.1f, 5.7f, q0.x), q0.y, m);
            const vec4 q = rnd(uvec4(uc + m * 7919u, sd + 0x80000000u + (uint32_t)b * 0x01000000u));
            const float u = 0.12f + 0.86f * ((b + 0.25f + 0.5f * q.x) / nTur), rb = r * (cls == 0 ? 0.36f + 0.42f * q.z * q.z : 0.30f + 0.38f * q.z) * (1.15f - 0.35f * u);
            if (rb < 150) continue;
            const float lf = ss(0, 0.35f, cb.x) * (1 - ss(0.7f, 1, cb.x)), an = 2.4f * b + 2 * q.y;
            float of = r * (cls ? 1.12f - 0.5f * u : 1.3f - 0.75f * u) * (0.55f + 0.45f * lf) - 0.15f * rb, zc = u * top + 0.6f * rb * (cb.x - 0.3f) * lf;
            if (u > 0.9f) { of *= 0.25f; zc = top - 0.35f * rb + 0.7f * rb * lf; }
            const float rr = rb * (0.4f + 0.6f * lf) * glm::mix(0.3f, 1.0f, ends);
            add({x + le * zc + of * vec2(std::cos(an), std::sin(an)), zc, 0}, {rr, rr, 0, 0});
        }
    }
}
int main(int argc, char **argv)
{
    if (argc < 6) return std::fprintf(stderr, "cover <cells.json> <x km> <y km> <half km> <out.f32> [name=value ...]\n"), 1;
    for (int i = 6; i < argc; ++i) { const std::string a = argv[i]; const size_t e = a.find('='); if (!V.count(a.substr(0, e))) return std::fprintf(stderr, "%s?\n", a.c_str()), 1; V[a.substr(0, e)] = (float)std::atof(a.c_str() + e + 1); }
    json J; std::ifstream(argv[1]) >> J;
    day = J["day"]; daySec = J["sec"];
    const auto v3 = [](const json &q) { return dvec3(q[0], q[1], q[2]); };
    const dvec3 eye = v3(J["eye"]), e0 = glm::normalize(glm::cross(dvec3(0, 0, 1), eye)), n0 = glm::cross(eye, e0);
    const dvec3 c = glm::normalize(eye * 6371000.0 + e0 * (std::atof(argv[2]) * 1000) + n0 * (std::atof(argv[3]) * 1000)), xa = glm::normalize(glm::cross(dvec3(0, 0, 1), c));
    C = vec3(c); ex = vec3(xa); ey = vec3(glm::cross(c, xa));
    const float half = (float)std::atof(argv[4]) * 1000, vox = 2 * half / 512;
    // The cells and their bins (updateStorms: reach, the strongest first as they come).
    for (const json &q : J["cells"]) {
        Cell T;
        const dvec3 d = v3(q["dir"]), sh = v3(q["shear"]), xs = glm::normalize(sh - d * glm::dot(sh, d));
        const float t = q["t"], life = q["life"], grown = q["grown"], share = q["share"], ac = q["across"];
        T.d = vec3(d); T.sh = vec3(xs); T.role = q["role"]; T.size = q["size"]; T.peak = q["peak"];
        T.body = T.peak * share * ss(0, 1, t / grown) * (1 - ss(0.5f, 0.97f, t / life));
        const double rx = ((double)q["rain"][0] - 175.0) * ac, ry = (q["mirror"].get<bool>() ? -1.0 : 1.0) * (double)q["rain"][1] * ac;
        T.rain = vec4(vec3(glm::normalize(d * 6371000.0 + xs * rx + glm::cross(d, xs) * ry)), (float)q["rain"][3]); T.rainR = (float)q["rain"][2] * ac;
        T.reach = 1.9f * (6000 * (1 + 0.9f * T.size) * (0.7f + 0.3f * T.role) + 1500);
        if (V["rainfill"] > 0 && T.rain.w > 0) T.reach = std::max(T.reach, glm::length(vec3(T.rain) - T.d) * kRe + 1.5f * T.rainR + 200);
        if (std::max(T.body, T.peak * T.rain.w) > 0.004f) cells.push_back(T);
    }
    bins.resize(6 * 65536);
    int cut = 0;
    for (int i = 0; i < (int)cells.size(); ++i) {
        const Cell &T = cells[i];
        const vec3 xs = glm::normalize(glm::cross(vec3(0, 0, 1), T.d)), ys = glm::cross(T.d, xs);
        std::vector<uint32_t> ks;
        for (float y = -1; y <= 1.001f; y += 0.0625f) for (float x = -1; x <= 1.001f; x += 0.0625f)
            if (x * x + y * y <= 1.05f) ks.push_back(binKey(glm::normalize(dvec3(T.d) + dvec3(xs * x + ys * y) * (double)(T.reach / kRe))));
        std::sort(ks.begin(), ks.end()); ks.erase(std::unique(ks.begin(), ks.end()), ks.end());
        for (uint32_t k : ks) if ((float)bins[k].size() < V["cap"]) bins[k].push_back(i); else ++cut;
    }
    if (V["c0"] > 0) lattice(0, 7600, {2300, 3700}, {0.62f, 1}, 28.8f, 0.38f + V["thr"], 24, 8, half);
    if (V["c1"] > 0) lattice(1, 4600, {1350, 2500}, {0.18f, 0.45f}, 50.8f, 0.30f + V["thr"], 11, 3, half);
    if (vox < 500) if (V["c2"] > 0) lattice(2, 2600, {650, 1150}, {0.06f, 0.18f}, 86.4f, 0.26f + V["thr"], vox < 200 ? 7 : 0, 0, half);
    std::vector<float> M(512 * 512 * 64, -4000.0f), W(512 * 512 * 4);
    std::atomic<int> row{0};
    const float soft = V["soft"], span = V["span"]; const int mm = (int)V["mass"], only = (int)V["only"];
    const float rm = V["rm"], wob = V["wob"], rlo = V["rlo"], rhi = V["rhi"], m0 = V["m0"], m1 = V["m1"], m2 = V["m2"], cutS = V["cut"], anyS = V["any"], rf = V["rainfill"];
    std::vector<std::vector<int>> tl(64 * 64);
    for (int i = 0; i < (int)P.size(); ++i) {
        const Prim &p = P[i]; const float H = std::fabs(p.a.w), r = std::max(p.b.x, p.b.y) + 1300 + 8 * vox;
        const vec2 a = vec2(p.a), b = a + vec2(p.b.z, p.b.w) * H, lo = glm::min(a, b) - r, hi = glm::max(a, b) + r;
        for (int y = std::max(0, (int)((lo.y + half) / vox / 8)); y <= std::min(63, (int)((hi.y + half) / vox / 8)); ++y)
            for (int x = std::max(0, (int)((lo.x + half) / vox / 8)); x <= std::min(63, (int)((hi.x + half) / vox / 8)); ++x) tl[y * 64 + x].push_back(i);
    }
    const auto work = [&] {
        for (int j; (j = row++) < 512;) for (int i = 0; i < 512; ++i) {
            const vec2 x((i + 0.5f) * vox - half, (j + 0.5f) * vox - half);
            vec3 ln;
            const vec2 SU = strength(C * std::sqrt(1 - glm::dot(x, x) / (kRe * kRe)) + (ex * x.x + ey * x.y) / kRe, ln);
            const float S = SU.x, rain = SU.y;
            int li[256], nL = 0; float core = 0;
            for (int q : tl[(j / 8) * 64 + i / 8]) {
                const Prim &p = P[q]; const float H = std::fabs(p.a.w), r = std::max(p.b.x, p.b.y);
                const vec2 v = vec2(p.b.z, p.b.w) * H, dx = x - vec2(p.a);
                const float t = glm::clamp(glm::dot(dx, v) / std::max(glm::dot(v, v), 1.0f), 0.0f, 1.0f);
                if (p.a.w < 0) core = std::max(core, std::exp(-glm::dot(dx, dx) / (3.6f * r * r)));
                if (glm::length(dx - v * t) < r + 1300 && nL < 256) li[nL++] = q;
            }
            const float gS = ss(0.22f, 0.6f, S);
            float mass = 0; bool on = false;
            if (mm == 1) { mass = (0.03f + 0.05f * ss(.35f, .95f, S) + 0.17f * core * ss(.2f, .7f, S)) * span * gS; on = S > 0.2f; }                        // 80e84bfa
            if (mm == 2) { mass = (0.035f + 0.045f * ss(.35f, .95f, S) + 0.12f * core * ss(.2f, .7f, S)) * span * gS; on = S > 0.2f; }                    // 1e9b43c3
            if (mm == 3) { mass = (m0 + m1 * ss(.35f, .95f, S) + m2 * core * ss(.2f, .7f, S)) * span * gS; on = S > anyS; }                               // tried here
            float fl = on ? 1.0f : 0.0f;
            if (mm == 4) {
                const dvec3 q = (dvec3(C) + dvec3(ex * x.x + ey * x.y) / 6371000.0) * (6371000.0 * 6.2831853 / 1000.0);
                const auto k = [&](double a_, double b_, double c_) { return glm::dot(q, dvec3(a_, b_, c_)); };
                fl = ss(rlo, rhi, rain + wob * (float)(std::sin(k(.17, .11, -.14) + 1.3 * std::sin(k(-.09, .12, .08))) + 0.7 * std::sin(k(-.21, .24, .19) + 1.2 * std::sin(k(.13, -.1, .11)))) * ss(0, 0.3f, rain));
                mass = rm * span * fl; on = false; }                                                                      // the new one: only in the rain
            else if (rf > 0) { mass = std::max(mass, rm * span * ss(.02f, .4f, rain)); on = on || rain > 0.02f; fl = on ? 1.0f : 0.0f; }
            W[(j * 512 + i) * 4] = S; W[(j * 512 + i) * 4 + 1] = rain; W[(j * 512 + i) * 4 + 2] = core; W[(j * 512 + i) * 4 + 3] = mass;
            if (!nL && fl <= 0) continue;
            for (int k = 0; k < 64; ++k) {
                const float z = -480 + (k + 0.5f) * 240;
                float e = only == 2 ? 0 : std::exp2(((mass - z) * 0.75f - glm::mix(4000.0f, 150.0f, mm == 4 ? ss(0, 0.3f, fl) : fl)) / soft);
                if (only != 1) for (int n = 0; n < nL; ++n) {
                    const Prim &p = P[li[n]]; const float H = std::fabs(p.a.w), q = glm::clamp(z - p.a.z, 0.0f, H), r = glm::mix(p.b.x, p.b.y, q / std::max(H, 1.0f));
                    const float d = glm::length(vec3(x - vec2(p.a) - vec2(p.b.z, p.b.w) * q, std::max(z - p.a.z, H > 0 ? 0.0f : z - p.a.z) - q));
                    e += std::exp2(std::min(r - d, 8000.0f) / soft);
                }
                M[(k * 512 + j) * 512 + i] = glm::clamp(soft * std::log2(std::max(e, 1e-9f)), -4000.0f, 4000.0f);
            }
        }
    };
    std::vector<std::thread> th; for (int i = 0; i < 12; ++i) th.emplace_back(work); for (auto &t : th) t.join();
    if (FILE *f = std::fopen(argv[5], "wb")) { std::fwrite(M.data(), 4, M.size(), f); std::fwrite(W.data(), 4, W.size(), f); std::fclose(f); }
    std::printf("%zu cells, %zu shapes, %d list entries cut\n", cells.size(), P.size(), cut);
}
