// gen keyed: play a storm back from key frames only (every K-th frame), the frames in between rebuilt by two-sided motion of the margin, as
// the app will; `diff` then compares it with the true frames. gen hybrid: a coarse simulation + billow detail carried by its own motion.
#include "margin.h"
#include <memory>

namespace {
struct Key { int f = -1; Grid sig, m, qc, qi, u, v, w; };
const float kThr = 2e-3f;
void loadKey(const StormMeta &M, int f, Key &k)
{
    if (k.f == f) return; k.f = f; readField(M, "qc", f, k.qc); if (!readField(M, "qi", f, k.qi)) k.qi.init(M.nx, M.ny, M.nz); if (!readField(M, "u", f, k.u)) k.u.init(M.nx, M.ny, M.nz); if (!readField(M, "v", f, k.v)) k.v.init(M.nx, M.ny, M.nz); if (!readField(M, "w", f, k.w)) k.w.init(M.nx, M.ny, M.nz);
    k.sig.init(M.nx, M.ny, M.nz); parallelFor(M.nz, 2, [&](int z) { size_t s = size_t(M.nx) * M.ny; for (size_t i = z * s; i < (z + 1) * s; ++i) k.sig.v[i] = kExtC * k.qc.v[i] + kExtI * k.qi.v[i]; }); marginOf(M, k.sig, kThr, k.m);
    // the motion is wanted outside the cloud too: spread it a few cells into the clear air
    for (int it = 0; it < 6; ++it) for (Grid *g : {&k.u, &k.v, &k.w}) { Grid o = *g; parallelFor(M.nz, 2, [&](int z) { for (int y = 0; y < M.ny; ++y) for (int x = 0; x < M.nx; ++x) { size_t I = o.idx(x, y, z); if (k.m.v[I] > 0 || k.m.v[I] < -(it + 2) * M.dx || (k.u.v[I] != 0 && it > 0 && k.m.v[I] > -(it)*M.dx)) continue; float s = 0, n = 0; for (int c = -1; c <= 1; ++c) for (int b = -1; b <= 1; ++b) for (int a = -1; a <= 1; ++a) { float q = o.atc(x + a, y + b, z + c); if (q != 0) { s += q; ++n; } } if (n > 0) g->v[I] = s / n; } }); }
}
V3 vel(const Key &k, V3 c) { return {k.u.tri(c.x, c.y, c.z), k.v.tri(c.x, c.y, c.z), k.w.tri(c.x, c.y, c.z)}; }
V3 trace(const StormMeta &M, const Key &k, V3 c, float t)      // c in cells; follow the frame's own wind for t s (two midpoint steps)
{ V3 h{1 / M.dx, 1 / M.dx, 1 / M.dz}; float s = t / 2; for (int i = 0; i < 2; ++i) { V3 a = vel(k, c), b = vel(k, c + a * h * (0.5f * s)); c = c + b * h * s; } return c; }

int keyed(const Args &a)
{
    StormMeta M, O; if (!readMeta(a.s("in", ""), M)) return 1; O = M; O.dir = a.s("out", "keyed"); int K = std::max(1, int(a.f("every", 2))); std::string mode = a.s("mode", "motion"); O.name = M.name + "_key" + std::to_string(int(K * M.dt)) + "s_" + mode; O.source = "key frames of " + M.name; O.fields = {"qc", "qi"}; int f0 = int(a.f("from", 0)), f1 = std::min(M.nt - 1, int(a.f("to", 1e6f))); O.nt = f1 - f0 + 1; O.t0 = M.t0 + f0 * M.dt; writeMeta(O);
    auto A = std::make_unique<Key>(), B = std::make_unique<Key>(); const bool mv = mode == "motion" || mode == "motionfade", fade = mode == "fade" || mode == "motionfade";
    for (int f = f0; f <= f1; ++f) {
        int k0 = f0 + (f - f0) / K * K, k1 = std::min(k0 + K, M.nt - 1); if (A->f != k0 && B->f == k0) std::swap(A, B); loadKey(M, k0, *A); loadKey(M, k1, *B); float s = k1 > k0 ? float(f - k0) / (k1 - k0) : 0, T = (k1 - k0) * M.dt;
        Grid qc, qi; qc.init(M.nx, M.ny, M.nz); qi.init(M.nx, M.ny, M.nz);
        parallelFor(M.nz, 1, [&](int z) { for (int y = 0; y < M.ny; ++y) for (int x = 0; x < M.nx; ++x) { size_t I = qc.idx(x, y, z); if (std::max(A->m.v[I], B->m.v[I]) < -3500) continue; V3 c{float(x), float(y), float(z)}; V3 p = mv ? trace(M, *A, c, -s * T) : c, q = mv ? trace(M, *B, c, (1 - s) * T) : c;
            float c0 = A->qc.tri(p.x, p.y, p.z), c1 = B->qc.tri(q.x, q.y, q.z), i0 = A->qi.tri(p.x, p.y, p.z), i1 = B->qi.tri(q.x, q.y, q.z); if (fade) { qc.v[I] = mix(c0, c1, s); qi.v[I] = mix(i0, i1, s); continue; }
            float m0 = A->m.tri(p.x, p.y, p.z), m1 = B->m.tri(q.x, q.y, q.z), m = mix(m0, m1, s); if (m <= 0) continue; float w0 = (1 - s) * (m0 > 0 ? 1.f : 0.f), w1 = s * (m1 > 0 ? 1.f : 0.f), n = w0 + w1; if (n <= 0) continue; float a0 = (w0 * c0 + w1 * c1) / n, a1 = (w0 * i0 + w1 * i1) / n, e = kExtC * a0 + kExtI * a1, g = std::max(1.f, 1.05f * kThr / std::max(e, 1e-9f)); if (e <= 1e-7f) a0 = kThr / kExtC, g = 1.05f; qc.v[I] = g * a0; qi.v[I] = g * a1; } });
        writeField(O, "qc", f - f0, qc); writeField(O, "qi", f - f0, qi);
    }
    return 0;
}

// one copy of the detail, about -0.9 .. 0.6: billow = round crowns with sharp creases, perlin = soft both ways, mix = billows whose cells are bent by a slow warp
float detail(int kind, V3 g, int oct, uint32_t seed)
{
    if (kind == 2) { V3 b = g * 0.7f; g = g + V3{perlin(b, seed + 5), perlin(b + V3{9.1f, 3.7f, 1.3f}, seed + 6), perlin(b + V3{2.9f, 7.3f, 5.1f}, seed + 7)} * 0.55f; }
    float o = 0, A = 1, f = 1;
    for (int j = 0; j < oct; ++j) {
        uint32_t sd = seed + j * 101u; V3 q = g * f + V3{float(sd % 31), float(sd % 37), float(sd % 41)};
        if (kind == 1) o += A * 1.1f * perlin(q, sd); else { float W = worley(q, sd); o += A * (0.36f - 1.5f * W * W); }
        f *= 2.17f; A *= 0.46f;
    }
    return o;
}

void smooth(Grid &g, int r)      // three box passes along each axis, about a Gaussian
{
    const int N[3] = {g.nx, g.ny, g.nz}, S[3] = {1, g.nx, g.nx * g.ny};
    for (int ax = 0; ax < 3; ++ax) { const int p = (ax + 1) % 3, q = (ax + 2) % 3; parallelFor(N[q], 4, [&](int j) { std::vector<float> b(N[ax]); for (int i = 0; i < N[p]; ++i) for (int pass = 0; pass < 2; ++pass) {
        float *v = &g.v[size_t(j) * S[q] + size_t(i) * S[p]]; const int n = N[ax], st = S[ax]; float s = 0; for (int k = -r; k <= r; ++k) s += v[size_t(std::clamp(k, 0, n - 1)) * st];
        for (int k = 0; k < n; ++k) { b[k] = s / (2 * r + 1); s += v[size_t(std::min(k + r + 1, n - 1)) * st] - v[size_t(std::max(k - r, 0)) * st]; } for (int k = 0; k < n; ++k) v[size_t(k) * st] = b[k]; } }); }
}

int hybrid(const Args &a)
{
    StormMeta M, O; if (!readMeta(a.s("in", ""), M)) return 1;
    const int F = std::max(1, int(a.f("up", 2))), cut = int(a.f("crop", 0)), top = std::min(M.nz, int(a.f("ztop", 1e6f)));      // crop: input cells taken off at each side
    O = M; O.dir = a.s("out", "hybrid"); O.name = M.name + "_hybrid"; O.source = "coarse simulation + billows carried by its motion";
    O.dx = M.dx / F; O.dz = M.dz / F; O.nx = (M.nx - 2 * cut) * F; O.ny = (M.ny - 2 * cut) * F; O.nz = top * F; O.fields = {"qc", "qi"};
    const int st = std::max(1, int(a.f("step", 1))), f0 = int(a.f("from", 0)), f1 = std::min(M.nt - 1, int(a.f("to", 1e6f)));
    O.nt = (f1 - f0) / st + 1; O.dt = M.dt * st; O.t0 = M.t0 + f0 * M.dt; writeMeta(O);
    const std::string nk = a.s("noise", "billow"); const int kind = nk == "perlin" ? 1 : nk == "mix" ? 2 : 0, oct = int(a.f("oct", 3 + (F > 2)));
    const float P = a.f("period", 200), lam = a.f("lobe", 5 * M.dx), amp = a.f("amp", 0.30f), carry = a.f("carry", 1), icy = a.f("icy", 0.35f), blur = a.f("blur", 0), fill = a.f("fill", 7e-4f), calm = a.f("calm", 1), patch = a.f("patch", 0);      // calm: share of the relief left in ice that no longer rises; patch: how much the strength varies from place to place      // s; largest added lobe (m); height / width of a lobe; share of the air motion that carries it; loss of relief in ice; smoothing of that motion (m)
    auto A = std::make_unique<Key>();
    for (int n = 0; n < O.nt; ++n) {
        int f = f0 + n * st; loadKey(M, f, *A); if (blur > 0) for (Grid *g : {&A->u, &A->v, &A->w}) smooth(*g, std::max(1, int(blur / M.dx + 0.5f)));
        float T = M.t0 + f * M.dt; Grid qc, qi; qc.init(O.nx, O.ny, O.nz); qi.init(O.nx, O.ny, O.nz);
        parallelFor(O.nz, 1, [&](int z) { for (int y = 0; y < O.ny; ++y) for (int x = 0; x < O.nx; ++x) {
            V3 c{(x + .5f) / F - .5f + cut, (y + .5f) / F - .5f + cut, (z + .5f) / F - .5f}; float m = A->m.tri(c.x, c.y, c.z); if (m < -lam) continue;
            if (m < 1.5f * lam) m = A->m.cub(c.x, c.y, c.z);
            float ql = A->qc.tri(c.x, c.y, c.z), qs = A->qi.tri(c.x, c.y, c.z), ice = qs / std::max(ql + qs, 1e-9f);
            if (amp > 0 && m < 1.2f * lam) {      // two copies half a period apart, each carried from its own last reset; divided by the root of the weights squared, so the relief does not breathe
                float sum = 0, w2 = 0;
                for (int k = 0; k < 2; ++k) {
                    float ph = T / P + 0.5f * k, i = std::floor(ph); ph -= i; float w = 1 - std::fabs(2 * ph - 1); if (w < 0.01f) continue;
                    V3 q = trace(M, *A, c, -(ph - 0.5f) * P * carry); sum += w * detail(kind, {q.x * M.dx / lam, q.y * M.dx / lam, q.z * M.dz / lam}, oct, uint32_t(int(i)) * 7u + k * 3u); w2 += w * w;
                }
                float w = A->w.tri(c.x, c.y, c.z), k = mix(1.f, calm + (1 - calm) * clamp01((w - 0.5f) / 3), ice); if (patch > 0) { V3 g{c.x * M.dx / (3.2f * lam), c.y * M.dx / (3.2f * lam), (c.z * M.dz - 4 * T) / (3.2f * lam)}; k *= std::clamp(1 + patch * 2 * perlin(g, 77), 0.15f, 1.8f); }
                m += k * amp * lam * (1 - icy * ice) * sum / std::sqrt(w2) * clamp01(1 + m / (0.45f * lam));      // nothing is added away from the body: no loose crumbs
            }
            if (m <= 0) continue;
            float live = mix(1.f, clamp01((A->w.tri(c.x, c.y, c.z) - 0.5f) / 3), ice);      // 1 = water or rising ice: body density right up to the skin (a relief of thin haze cannot be seen); 0 = old ice: the stored soft edge
            float q = std::max(ql + qs, fill * (1 + ice) * clamp01(1.3f + m / 1000) * (0.06f + 0.94f * live)), g = clamp01(m / (O.dx * mix(3.f, 1.3f, live))); size_t I = qc.idx(x, y, z); qc.v[I] = q * g * (1 - ice); qi.v[I] = q * g * ice;
        } });
        writeField(O, "qc", n, qc); writeField(O, "qi", n, qi); printf("hybrid %d / %d\n", n + 1, O.nt); fflush(stdout);
    }
    return 0;
}
}   // namespace
int genHybrid(const Args &a) { return a.pos[1] == "keyed" ? keyed(a) : hybrid(a); }

// diff A B: mean overlap of the cloud masks (|A and B| / |A or B|) and mean error of the side silhouette's outline height (m), per frame
int cmdDiff(const Args &a)
{
    StormMeta A, B; if (!readMeta(a.pos.at(1), A) || !readMeta(a.pos.at(2), B)) return 1; int off = int((B.t0 - A.t0) / A.dt + 0.5f); double iS = 0, eS = 0, tS = 0; int n = 0; int K = std::max(1, int(a.f("every", 1)));
    for (int f = 0; f < B.nt; ++f) { if (K > 1 && f % K == 0) continue; Frame x, y; if (!loadFrame(A, f + off, x) || !loadFrame(B, f, y)) break; size_t in = 0, un = 0; for (size_t i = 0; i < x.sig.v.size(); ++i) { bool p = x.sig.v[i] > kThr, q = y.sig.v[i] > kThr; in += p && q; un += p || q; } if (un < 50) continue;
        double e = 0, tt = 0, ta = 0; int c = 0; for (int X = 0; X < A.nx; ++X) { int zx = -1, zy = -1; for (int z = 0; z < A.nz; ++z) { double tx = 0, ty = 0; for (int Y = 0; Y < A.ny; ++Y) { tx += x.sig.at(X, Y, z); ty += y.sig.at(X, Y, z); } if (tx * A.dx > 1) zx = z; if (ty * A.dx > 1) zy = z; tt += std::fabs(std::exp(-tx * A.dx) - std::exp(-ty * A.dx)); ta += 1 - std::exp(-tx * A.dx); } if (zx >= 0 || zy >= 0) { e += std::fabs(float(zx - zy)) * A.dz; ++c; } }
        double I = double(in) / un; e /= std::max(c, 1); tt /= std::max(ta, 1.0); printf("t %6.0f overlap %.3f  outline error %4.0f m  side view error %.3f\n", A.t0 + (f + off) * A.dt, I, e, tt); iS += I; eS += e; tS += tt; ++n; }
    printf("MEAN overlap %.3f  outline error %.0f m  side view error %.3f  (%d frames)\n", iS / std::max(n, 1), eS / std::max(n, 1), tS / std::max(n, 1), n); return 0;
}
