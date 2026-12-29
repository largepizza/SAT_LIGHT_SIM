// gen blob: a synthetic storm for testing the bench. gen today: the app's 2026-12 model (cv2StormGeom + Weather.cpp's
// lifecycle) with the user's settings of 2026-12-29, as the baseline to beat.
#include "common.h"

static StormMeta gridOf(const Args &a, const char *name, const char *src, float wx, float wy, float hz, float dx, float dz, int nt, float dt)
{
    StormMeta m; m.dir = a.s("out", "storm_out"); m.name = name; m.source = src; m.dx = a.f("dx", dx); m.dz = a.f("dz", dz); m.nx = int(a.f("wx", wx) * 1000 / m.dx + .5f); m.ny = int(a.f("wy", wy) * 1000 / m.dx + .5f); m.nz = int(hz * 1000 / m.dz + .5f);
    m.nt = int(a.f("nt", float(nt))); m.dt = a.f("dt", dt); m.t0 = 0; m.fields = {"qc", "qi"}; writeMeta(m); return m;
}
static float smax(float a, float b, float k) { float h = std::max(k - std::fabs(a - b), 0.f) / k; return std::max(a, b) + h * h * k * 0.25f; }
static float lerpc(float a, float b, float t) { return a + (b - a) * t; }

static int genBlob(const Args &a)
{
    StormMeta m = gridOf(a, "blob", "synthetic", 60, 60, 16, 200, 200, 25, 300);
    for (int t = 0; t < m.nt; ++t) { float u = (t + 1.f) / m.nt, top = 1500 + 10500 * sstep(0, 0.4f, u), R = 2500 + 3500 * u, an = 22000 * sstep(0.35f, 1, u), base = 1000 + 7000 * sstep(0.7f, 1.05f, u);
        Grid qc, qi; qc.init(m.nx, m.ny, m.nz); qi.init(m.nx, m.ny, m.nz);
        parallelFor(m.nz, 1, [&](int k) { for (int j = 0; j < m.ny; ++j) for (int i = 0; i < m.nx; ++i) { V3 p{(i + .5f) * m.dx, (j + .5f) * m.dx, (k + .5f) * m.dz}; float x = p.x - 22000, y = p.y - 30000; float d = std::sqrt(x * x + y * y);
            float s = std::min(R - d, std::min(top - p.z, p.z - base)); float dx = x - 0.4f * an; float e = std::sqrt(dx * dx + y * y); s = smax(s, std::min(0.3f * (an - e), 900 - std::fabs(p.z - 11000)), 800);
            float n = 0, f = 1.f / 2600, A = 1; for (int o = 0; o < 4; ++o) { n += A * (0.55f - worley(p * f + V3{0, 0, -u * 6 * f * 2600}, 5 + o)); f *= 2.1f; A *= 0.5f; } s += 1100 * n;
            if (s > 0) { float g = clamp01(s / 300); float ice = sstep(7000, 9500, p.z); qc.v[qc.idx(i, j, k)] = 1e-3f * g * (1 - ice); qi.v[qi.idx(i, j, k)] = 0.8e-3f * g * ice; } } });
        writeField(m, "qc", t, qc); writeField(m, "qi", t, qi); }
    return 0;
}

// ---- today's model ------------------------------------------------------------------------------------------------
struct Tw { float x, y, t0, life, peak, grow, decay, role, size, os, seed; };
static int genToday(const Args &a)
{
    // The user's settings (verify/user_settings_20261229.json, clouds_v2.*).
    const float Rb = 20000, flare = 1.088f, waist = 0.89f, headDrift = 7873, thickA = 50, hang = 2769, cuReach = 31493, cuTop = 12000, lifeK = 5, riseS = 120 * 60, formS = 240 * 60, lingerS = 240 * 60;
    const float base = 1000, top = 13500, lid = top - 250;
    StormMeta m = gridOf(a, "today", "cv2StormGeom + Weather.cpp, the user's settings", 160, 160, 16, 400, 200, 40, 900);
    float cx = m.nx * m.dx * 0.42f, cy = m.ny * m.dx * 0.5f;
    std::vector<Tw> tw = {{0, 0, 0, 5400 * lifeK, 1, 1200 * lifeK, 1500 * lifeK, 1, 0.55f, 0.8f, 0.3f}, {-17000, 9000, 1500 * lifeK * 0.5f, 4200 * lifeK, 0.9f, 1200 * lifeK, 1200 * lifeK, 0.7f, 0.4f, 0.2f, 0.6f}, {-9000, -16000, 2600 * lifeK * 0.5f, 3600 * lifeK, 0.8f, 1200 * lifeK, 1200 * lifeK, 0.5f, 0.5f, 0.4f, 0.1f}};
    for (int t = 0; t < m.nt; ++t) {
        float T = (t + 0.5f) * m.dt; struct S { float str, cap, anvK, drK, spread, fl; }; std::vector<S> st;
        for (auto &w : tw) { float x = T - w.t0; S s{}; if (x > 0 && x < w.life) { s.str = w.peak * sstep(0, w.grow, x) * sstep(0, w.decay, w.life - x); float c = clamp01(x / riseS); s.cap = 1 - (1 - c) * (1 - c) * (1 - c); float mat = sstep(0, 2700, x - w.grow); float fa = x - std::max(0.45f * w.grow, 0.42f * riseS); float g = clamp01(fa / formS); s.spread = g * (0.6f + 0.4f * g); float K = std::max(1 / flare, (0.65f + 0.8f * mat) * 0.85f); s.anvK = 1 / flare + (K - 1 / flare) * s.spread; s.drK = (0.25f + 1.3f * mat) * 0.85f; } st.push_back(s); }
        // the shield: a capsule from the heads downwind, on the "Anvil formation time", lingering
        float on = 0.42f * riseS, off = tw[0].life - 0.5f * tw[0].decay; float g = clamp01((T - on) / std::min(formS, 0.7f * (off - on))); float shS = g * (0.6f + 0.4f * g), age = clamp01((T - off) / lingerS); shS *= 1 - age * (0.6f + 0.4f * age);
        float rA = Rb * flare * 1.15f, L = std::min(std::max(T - on, 0.f) * 4.f, 45000.f), rBb = rA * 1.3f;
        Grid qc, qi; qc.init(m.nx, m.ny, m.nz); qi.init(m.nx, m.ny, m.nz); float ph = T / 1800;   // the lobes' upward flow
        parallelFor(m.nz, 1, [&](int k) { for (int j = 0; j < m.ny; ++j) for (int i = 0; i < m.nx; ++i) {
            V3 p{(i + .5f) * m.dx - cx, (j + .5f) * m.dx - cy, (k + .5f) * m.dz}; float hb = p.z - base, best = -1e9f, prox = 0; if (hb < -300) continue;
            for (size_t q = 0; q < tw.size(); ++q) { auto &w = tw[q]; auto &s = st[q]; if (s.str <= 0.02f) continue; float X = p.x - w.x, Y = p.y - w.y, dhL = std::sqrt(X * X + Y * Y);
                float Rc = Rb * lerpc(0.7f, 1.3f, w.size) * lerpc(0.8f, 1, sstep(0.1f, 0.6f, s.str)) * lerpc(0.75f, 1, w.role);
                prox = std::max(prox, std::min(sstep(0.05f, 0.3f, s.str), s.cap * s.cap) * (1 - sstep(1.1f * Rc, 1.1f * Rc + cuReach, dhL)));
                float hK = std::min(sstep(0.02f, 0.6f, s.str), s.cap) * w.role, topC = base + (lid - 300 - base) * hK, full = sstep(0.8f, 1, hK), fl = sstep(0.1f, 0.35f, s.str) * full; if (p.z > (full > 0 ? lid + 800 : topC + 200)) continue;
                float zeta = hb / std::max(topC - base, 300.f); float dhx = X - headDrift * s.drK * sstep(0.55f, 1, zeta) * full, d = std::sqrt(dhx * dhx + Y * Y);
                float rW = Rc * lerpc(1, waist, full), r = lerpc(Rc, rW, sstep(0.03f, 0.5f, zeta)); float hH = std::clamp(1.5f * thickA + hang, 600.f, 0.45f * std::max(topC - base, 300.f)), sH = clamp01((p.z - (topC - hH)) / hH); r += (Rc * flare * s.anvK - rW) * sH * sH * fl;
                float rnd = std::min(full > 0.5f ? 1500.f : 3000.f, 0.5f * std::max(topC - base, 1.f)); float zh = (p.z - (topC - rnd)) / rnd; r *= std::sqrt(std::max(1 - std::max(zh, 0.f) * std::max(zh, 0.f), 0.f)); r -= 10 * std::max(p.z - topC, 0.f);
                float ang = std::atan2(Y, dhx); r *= 1 + 0.15f * std::sin(3 * ang + 6.2832f * w.size + 2.5f * zeta) + 0.08f * std::sin(5 * ang + 6.2832f * w.os - 4 * zeta); best = smax(best, r - d, 1500); }
            // the storm's cumulus round the towers (cv2LowA's raised cloud top; approximate: a mound with the same lobes)
            float mo = prox > 0 ? std::min(6000 * (prox - 0.35f), base + 0.45f * (cuTop - base) * prox * (0.6f + 0.8f * worley(V3{p.x, p.y, 0} * (1 / 9000.f), 77)) - p.z) : -1e9f; float sM = smax(best, mo, 800);
            // the shield's plate
            float sig = 1; if (shS > 0.02f && p.z > 5000) { float tt = clamp01(p.x / std::max(L, 1.f)); float r = lerpc(rA, rBb, tt), ux = p.x - L * tt, u = std::sqrt(ux * ux + p.y * p.y) / r; u *= 1 + 0.35f * (0.5f + 0.5f * (0.5f * std::sin(3.1f * p.x / r + 2.2f * p.y / r) + 0.3f * std::sin(-2.6f * p.x / r + 5.3f * p.y / r)));
                float aP = shS * lerpc(1, 0.3f, sstep(0.35f, 1, tt)); aP = aP * (1 - sstep(0.25f, 1.25f, u / (0.25f + 0.85f * std::sqrt(aP)))) * (1 - sstep(0.15f, 0.6f, age)); float mP = aP - 0.5f; float th = thickA * std::max(mP, 0.f) * 2 + hang * 0.5f * shS + 150; float mS = std::min(mP * 12000, std::min(p.z - (lid - th), lid - p.z)); if (mS > sM) sig = 0.5f; sM = smax(sM, mS, 400); }
            if (sM < -2200) continue;
            float lob = 0, A = 1, f = 1.f / 4000; for (int o = 0; o < 4; ++o) { lob += A * (0.5f - worley(V3{p.x, p.y, p.z - 4000 * 0.35f * ph} * f, 11 + o)); f *= 2.2f; A *= 0.5f; }
            sM += 1500 * lob; if (sM <= 0 || hb < 0) continue; float gg = clamp01(sM / 250) * sig, ice = sstep(6500, 9500, p.z); qc.v[qc.idx(i, j, k)] = 0.7e-3f * gg * (1 - ice); qi.v[qi.idx(i, j, k)] = 1.0e-3f * gg * ice; } });
        writeField(m, "qc", t, qc); writeField(m, "qi", t, qi);
    }
    return 0;
}
int genBasic(const Args &a) { return a.pos[1] == "today" ? genToday(a) : genBlob(a); }
