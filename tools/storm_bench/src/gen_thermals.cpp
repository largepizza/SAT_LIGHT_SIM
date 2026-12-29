// gen thermals: the FORMULA candidate. A storm is a deterministic list of thermals (birth, start, radius, height gained); where
// each stands at any time is closed form, so time runs both ways and any frame can be asked for alone.
//   rise      z = z0 + H (1 - exp(-s / tau)), radius r0 + a (z - z0) (entrainment)
//   overturn  the surface flows from the pole down the flanks: on the unit sphere tan(theta0/2) = tan(theta/2) exp(-Phi) (a conformal
//             map: lobes stay round while they grow), Phi = c ln(r/r0)/a, the ring's turn over the rise. Lobes are born small at the
//             crown, grow, slide down the sides (an endless zoom over kOct octaves); when the thermal stalls they stop.
//   residue   a stalled thermal stays where it stopped, drifts with the wind of its height and evaporates: minutes low down, hours up high
//   anvil     a thermal that reaches the equilibrium level (EL) overshoots, falls back, and is spread as a pancake; it is pushed out by
//             the volume that arrives after it: rho^2 = rho0^2 + dV / (pi h) (the gravity current's own kinematics), + the wind up there
#include "common.h"
#include <array>

namespace {
constexpr float PI = 3.14159265f;
constexpr int kOct = 4;
constexpr float kL = 0.79f;                 // ln 2.2: the octaves' ratio

struct Th { float t0, x, y, z0, r0, H, tau, ta, V, ang; uint32_t seed; int cell; bool up; float ax, ay, sq; };   // ta: reaches the EL (up only)
struct Cell { float t0, x, y, life, grow, EL, wK, shear, thk; std::vector<int> arr; };      // grow: s to the EL; life: s the updraft feeds it
struct Puff { float vx, vy; float x, y, V, s2, dx, dy, age, zt; uint32_t seed; };                       // the anvil: a volume of ice with a Gaussian footprint
struct Blob {              // a thermal at one moment
    float ax = 1, ay = 1;  // its footprint's stretch
    int id = -1; V3 v; float dR = 0;   // velocity and widening (m/s): the difference to the state a second later
    V3 c; float R, Rz; float Phi; float q, ice; float ramp, erode, lobe; uint32_t seed; float anv; V3 flow; float bot;
};
struct Params { float base = 1200, EL = 12000, alpha = 0.14f, steer = 3500; };

float lut(const float *x, const float *y, int n, float t) { if (t <= x[0]) return y[0]; for (int i = 1; i < n; ++i) if (t < x[i]) { float a = (t - x[i - 1]) / (x[i] - x[i - 1]); a = a * a * (3 - 2 * a) * 0.4f + a * 0.6f; return mix(y[i - 1], y[i], a); } return y[n - 1]; }
// NUMBERS.md section 2: envelope of the top (km) and tower width (km) of an ordinary cell, time in minutes of a 55-min growth
float envTop(const Cell &c, float s) { static const float X[] = {0, 10, 20, 30, 40, 50}, Y[] = {2.0f, 3.5f, 5.5f, 8.f, 10.5f, 12.f}; float m = s * 50 / c.grow; return 1000 * lut(X, Y, 6, m) * c.EL / 12000; }
float envW(const Cell &c, float s) { static const float X[] = {0, 10, 20, 30, 40, 50, 60}, Y[] = {1.0f, 2.f, 3.2f, 4.6f, 6.f, 7.f, 7.f}; float m = s * 50 / c.grow; return 1000 * lut(X, Y, 7, m) * c.wK; }
float windRel(const Cell &c, const Params &P, float z) { return c.shear * std::clamp((z - P.steer) / (c.EL - P.steer), -0.35f, 1.1f); }     // storm-relative (m/s) along x
float axisX(const Cell &c, const Params &P, float z) { float u = std::max(0.f, z - P.base) / 1000; return c.shear * 12.f * u * std::min(1.f, u / 6); }   // the updraft leans downshear

struct Storm {
    Params P; std::vector<Cell> cells; std::vector<Th> th;
    void spawn(uint32_t seed, float every)
    {
        for (int ci = 0; ci < int(cells.size()); ++ci) {
            Cell &c = cells[ci]; Rng R{seed * 7919u + ci * 104729u + 1};
            for (float s = 0; s < c.life; s += every * (0.6f + 0.8f * R())) {
                float W = envW(c, s), E = envTop(c, s); float tail = sstep(c.grow + 0.35f * (c.life - c.grow), c.life, s); if (R() < 0.75f * tail) continue; W *= 1 - 0.35f * tail; float kind = R() * (E > c.EL - 1500 ? 0.85f : 1.f); Th t{}; t.t0 = c.t0 + s; t.cell = ci; t.seed = hash3(int(th.size()), ci, 3, seed); t.ang = 2 * PI * R();
                float rr = R(), a = 2 * PI * R(), big = R(); float peak, rho, r; bool flank = false;
                // the updraft comes in PULSES of ~7 min, each at its own place in the storm: clusters of turrets, the staircase of the top
                int pu = int(s / 400); float pk = u01(hash3(pu, ci, 21, seed)), pa = 2 * PI * u01(hash3(pu, ci, 22, seed)), px = 0.34f * W * std::sqrt(u01(hash3(pu, ci, 23, seed)));
                if (kind < 0.5f) {          // the core's chain: out of the present top, each a little higher
                    r = W * mix(0.17f, 0.27f, big); rho = 0.20f * W * std::sqrt(rr); peak = envTop(c, s + 240) * (0.86f + 0.2f * pk) * mix(0.90f, 1.04f, R());
                } else if (kind < 0.8f) {   // shoulders: turrets beside the core that stop part of the way up
                    r = W * mix(0.12f, 0.2f, big); rho = W * mix(0.30f, 0.52f, rr); peak = P.base + (E - P.base) * mix(0.35f, 0.85f, R());
                } else {                    // the low flank: congestus feeding the base, mostly on the upshear (inflow) side
                    r = W * mix(0.09f, 0.16f, big) + 150; int p2 = int(s / 560); float fa = PI + (u01(hash3(p2, ci, 31, seed)) - 0.5f) * 3.8f, fr = W * mix(0.5f, 0.85f, u01(hash3(p2, ci, 32, seed))), up = std::fmod(s, 560.f) / 560; rho = 0.13f * W * std::sqrt(rr); peak = P.base + 700 + (E - P.base) * 0.42f * u01(hash3(p2, ci, 33, seed)) * std::min(1.f, 1.6f * up) + r; flank = true; px = fr; pa = fa;
                }
                r = std::clamp(r, 260.f, 1900.f); peak = std::min(peak, c.EL + 200); t.r0 = r / (1 + P.alpha * 2.2f); t.H = std::clamp(r * mix(2.4f, 4.2f, R()), 700.f, 5200.f);
                float zc = peak - r; t.z0 = zc - t.H; if (flank || t.z0 < P.base + 0.2f * r) { t.z0 = P.base + 0.2f * r; t.H = std::max(zc - t.z0, 250.f); }
                float w0 = std::clamp(3.5f + 4.5f * r / 1000 + 5.f * (peak - P.base) / 11000 + 3 * R(), 3.f, 18.f); t.tau = t.H / w0;
                t.x = c.x + axisX(c, P, t.z0) + rho * std::cos(a) + px * std::cos(pa); t.y = c.y + rho * std::sin(a) + px * std::sin(pa);
                t.ax = mix(0.82f, 1.2f, R()); t.sq = mix(0.8f, 1.12f, R()); t.ay = 1 / std::sqrt(t.ax);
                t.up = zc + r > c.EL - 700; t.ta = t.t0 + t.tau * 1.6f; float rE = t.r0 + P.alpha * t.H; t.V = 4.19f * rE * rE * rE * 1.25f;
                if (t.up) c.arr.push_back(int(th.size())); th.push_back(t);
            }
        }
    }
    float volAfter(const Cell &c, int i, float T) const { float v = 0; for (int j : c.arr) if (th[j].ta > th[i].ta && T > th[j].ta) v += th[j].V * sstep(0, 420, T - th[j].ta); return v; }

    // The anvil: every arrival leaves kP puffs of ice under the EL; each is pushed out by the volume that came after it (area
    // preserving), blown downwind, spreads and thins. Their footprints ADD UP to the sheet's thickness, so volume is kept.
    static constexpr int kP = 4;
    void puffs(float T, std::vector<Puff> &out) const
    {
        out.clear();
        for (int i = 0; i < int(th.size()); ++i) { const Th &t = th[i]; if (!t.up || T <= t.ta) continue; const Cell &c = cells[t.cell]; float a = T - t.ta, r = t.r0 + P.alpha * t.H, U = windRel(c, P, c.EL), dV = volAfter(c, i, T); float x0 = t.x + axisX(c, P, t.z0 + t.H) - axisX(c, P, t.z0);
            for (int k = 0; k < kP; ++k) { uint32_t h = hash3(i, k, 11, t.seed); float an = t.ang + 2 * PI * (k + 0.7f * u01(h)) / kP, rho0 = r * (0.25f + 0.5f * u01(h * 31u + 5)); float rho = std::sqrt(rho0 * rho0 + dV * mix(0.75f, 1.35f, u01(h * 77u + 1)) / (PI * c.thk)); float ux = U * a * mix(0.85f, 1.1f, u01(h * 13u + 9));
                Puff q; q.dx = (rho - rho0) * std::cos(an) + ux; q.dy = (rho - rho0) * std::sin(an); q.x = x0 + rho0 * std::cos(an) + ux + (rho - rho0) * std::cos(an); q.y = t.y + rho * std::sin(an); q.age = a; q.seed = h; q.zt = c.EL - 40 - 0.02f * a - 120 * sstep(5000, 30000, rho);
                float sg = r * 0.85f; q.s2 = sg * sg + 0.02f * rho * rho + 900.f * a; q.V = t.V * 1.35f / kP * sstep(20, 420, a) * std::exp(-std::max(0.f, a - 1500) / 6500); out.push_back(q); } }
    }

    void at(float T, std::vector<Blob> &out) const
    {
        out.clear();
        for (int i = 0; i < int(th.size()); ++i) {
            const Th &t = th[i]; const Cell &c = cells[t.cell]; float s = T - t.t0; if (s <= 0) continue; Blob b{}; b.id = i; b.seed = t.seed; b.ax = t.ax; b.ay = t.ay;
            float e = 1 - std::exp(-s / t.tau), z = t.z0 + t.H * e, r = t.r0 + P.alpha * t.H * e; float birth = sstep(-20, 150, s);
            // horizontal: the wind of the height it has (closed form of the integral over the exponential rise)
            float u0 = windRel(c, P, t.z0), u1 = windRel(c, P, t.z0 + t.H); float X = t.x + (axisX(c, P, z) - axisX(c, P, t.z0));
            float stall = std::max(0.f, s - 1.6f * t.tau); (void)u0;
            b.Phi = 1.15f * std::log(r / t.r0) / P.alpha; b.R = r * birth; b.Rz = b.R * t.sq; b.lobe = 1; b.bot = 0;
            if (!t.up || T < t.ta) {
                float life = 60 * mix(6.5f, 30.f, sstep(2500, 9500, z)); float x = stall / life; if (x > 1.25f) continue;
                if (!t.up) z -= 0.35f * stall;                                // it settles back while it dissolves
                b.c = {X + u1 * stall * 0.8f, t.y, z}; b.erode = r * (0.95f * x * x + 0.25f * x); b.q = 1.6e-3f * (1 - 0.75f * clamp01(x)); b.lobe = 1 + 0.8f * x; b.ice = sstep(7000, 10500, z); b.ramp = 130 + 260 * x;
                if (b.R < 60) continue; out.push_back(b); continue;
            }
            // arrived at the EL: the head overshoots, falls back and melts into the anvil sheet (its volume: puffs() below)
            float a = T - t.ta, w = t.H / t.tau * std::exp(-1.6f), N = 0.0125f; float os = 1.5f * w / N * std::sin(std::min(a * N, PI)) * std::exp(-a / 260); float x = a / 1700; if (x > 1.3f) continue;
            float dV = volAfter(c, i, T), rho0 = 0.35f * r, push = std::sqrt(rho0 * rho0 + dV / (PI * c.thk)) - rho0;
            b.c = {X + windRel(c, P, c.EL) * a * 0.7f + 0.8f * push * std::cos(t.ang), t.y + 0.8f * push * std::sin(t.ang), std::min(z, c.EL - 0.75f * r * sstep(0, 600, a)) + os - 0.25f * a * 0.5f};
            b.Rz = r * t.sq * (1 - 0.35f * sstep(100, 900, a)); b.R = r * (1 + 0.25f * sstep(100, 900, a)); b.erode = r * (0.75f * x * x + 0.1f * x); b.q = 1.5e-3f * (1 - 0.6f * clamp01(x)); b.ice = std::max(sstep(0, 500, a), sstep(7000, 10500, z)); b.ramp = 140 + 500 * x; b.lobe = 1; out.push_back(b);
        }
        // the updraft's own body, inside the turrets: it closes the gaps between them, from the base to under the present top
        for (int ci = 0; ci < int(cells.size()); ++ci) {
            const Cell &c = cells[ci]; float s = T - c.t0; if (s < 0) continue; float W = envW(c, std::min(s, c.life)), E = std::min(envTop(c, std::min(s, c.life)), c.EL - 900); float off = std::max(0.f, s - c.life + 300);
            for (float z = P.base + 250; z < E - 0.3f * W; z += 450) { float lf = 60 * mix(9.f, 32.f, sstep(2500, 9500, z)); float x = off / lf; if (x > 1.2f) continue; float r = W * (0.36f + 0.05f * std::sin(z * 0.0021f + ci)) * (1 - 0.3f * sstep(0, 3500, z - P.base) * (1 - sstep(8000, 11000, z)));
                Blob b{}; b.id = 100000 + ci * 1000 + int(z / 450); b.R = r; b.Rz = std::max(700.f, 0.5f * r); b.c = {c.x + axisX(c, P, z) + windRel(c, P, z) * off * 0.8f, c.y, z}; b.Phi = 0; b.seed = hash3(int(z / 450), ci, 77, 5); b.q = 1.5e-3f * (1 - 0.7f * clamp01(x)); b.ice = sstep(7000, 10500, z); b.ramp = 150 + 250 * x; b.erode = r * (0.9f * x * x + 0.3f * x); b.lobe = 0.8f + x; out.push_back(b); }
        }
    }
};

// The lobes on a thermal's surface at direction n: an endless zoom, born small at the crown. Mean about 0, crowns +, creases sharp.
inline float lobes(const Blob &b, V3 n, float cell)
{
    float sum = 0, KL = kOct * kL; float ct = std::clamp(n.z, -0.9999f, 0.9999f); float tn = std::sqrt((1 - ct) / (1 + ct)); float sr = 1 / std::max(1e-5f, std::sqrt(1 - ct * ct)); float cx = n.x * sr, cy = n.y * sr;
    float RR = std::min(b.R, b.Rz * 1.6f);
    for (int k = 0; k < kOct; ++k) {
        float ph = b.Phi + k * kL + (b.seed & 255) * 0.01f; float turn = std::floor(ph / KL), a = ph - turn * KL;           // a: this octave's age in e-foldings
        float size = 0.115f * std::exp(a); if (size * RR < 1.3f * cell) continue;                                        // its lobes' width, in radii: 0.11 .. 2.7
        float wgt = std::sin(PI * a / KL); wgt *= wgt; float t0 = tn * std::exp(-a), c0 = (1 - t0 * t0) / (1 + t0 * t0), s0 = 2 * t0 / (1 + t0 * t0);
        V3 n0{cx * s0, cy * s0, c0}; float f = 1 / 0.115f * 0.8f; uint32_t sd = b.seed + uint32_t(int(turn)) * 31u + k * 977u;
        float F = worley(n0 * f + V3{float(sd % 97), float(sd % 89), float(sd % 83)}, sd); float bump = std::max(0.f, 1 - 1.5f * F * F) - 0.55f;
        sum += wgt * std::min(size, 0.9f) * 0.62f * bump;
    }
    return sum;
}
}   // namespace

int genThermals(const Args &a)
{
    StormMeta m; m.dir = a.s("out", "storm_thermals"); std::string kind = a.s("kind", "cell"); m.name = "thermals_" + kind; m.source = "formula: a stream of thermals"; m.dx = a.f("dx", 150); m.dz = a.f("dz", 150);
    Storm S; uint32_t seed = uint32_t(a.f("seed", 7)); float wx = 96, wy = 60, tEnd = 7800; float ox = 20000, oy = 30000; float every = a.f("every", 22);
    if (kind == "cell") S.cells = {{0, ox, oy, 4300, 3000, 12000, 1.3f, 13, 1500, {}}};
    else if (kind == "multicell") { wx = 100; wy = 70; tEnd = 10800; ox = 34000; oy = 35000; S.cells = {{0, ox, oy, 4000, 2800, 11800, 0.9f, 11, 1500, {}}, {1100, ox - 5500, oy + 4500, 4200, 2800, 12000, 1.0f, 11, 1600, {}}, {2300, ox - 9000, oy - 3000, 4400, 2800, 12200, 1.1f, 11, 1700, {}}, {3500, ox - 14500, oy + 1500, 4000, 2800, 12000, 1.0f, 11, 1600, {}}}; }
    else { wx = 130; wy = 90; tEnd = 14400; ox = 36000; oy = 45000; S.cells = {{0, ox, oy, 11000, 3000, 13000, 1.8f, 18, 2000, {}}, {1800, ox - 9000, oy - 7000, 3800, 2600, 8500, 0.8f, 10, 1200, {}}, {3300, ox - 15000, oy - 11000, 3800, 2600, 7000, 0.7f, 10, 1200, {}}}; for (auto &c : S.cells) (void)c; every *= 1.3f; }
    wx = a.f("wx", wx); { float d = a.f("wy", wy) * 500 - oy; for (auto &c : S.cells) c.y += d; }      // (the storm stays in the middle of the box)
    S.spawn(seed, every); m.nx = int(a.f("wx", wx) * 1000 / m.dx + .5f); m.ny = int(a.f("wy", wy) * 1000 / m.dx + .5f); m.nz = int(a.f("hz", 15.6f) * 1000 / m.dz + .5f); m.dt = a.f("dt", 120); m.t0 = a.f("t0", 0); m.nt = int(a.f("nt", (tEnd - m.t0) / m.dt)); const bool vel = a.on("vel"); m.fields = {"qc", "qi"}; if (vel) m.fields = {"qc", "qi", "u", "v", "w"}; writeMeta(m);
    printf("%d thermals\n", int(S.th.size()));
    const int B = 8; int bx = (m.nx + B - 1) / B, by = (m.ny + B - 1) / B, bz = (m.nz + B - 1) / B; float cell = std::max(m.dx, m.dz); const Params &P = S.P;
    for (int fr = 0; fr < m.nt; ++fr) {
        float T = m.t0 + (fr + 0.5f) * m.dt; std::vector<Blob> bl; S.at(T, bl); std::vector<Puff> pf; S.puffs(T, pf);
        if (vel) {   // (the lists come in the same order a second later; an entry that dies in between keeps its last guess, 0)
            std::vector<Blob> b2; S.at(T + 1, b2); size_t j = 0; for (auto &b : bl) { while (j < b2.size() && b2[j].id < b.id) ++j; if (j < b2.size() && b2[j].id == b.id) { b.v = b2[j].c - b.c; b.dR = b2[j].R - b.R; } }
            std::vector<Puff> p2; S.puffs(T + 1, p2); size_t k = 0; for (auto &q : pf) { while (k < p2.size() && p2[k].seed != q.seed) ++k; if (k == p2.size()) break; q.vx = p2[k].x - q.x; q.vy = p2[k].y - q.y; } }
        // the anvil sheet's fields per column: thickness, mean displacement (its noise rides with it), age, top
        struct Col { float vx, vy; float h, zt, zb, den, age, ramp; }; std::vector<Col> co(size_t(m.nx) * m.ny, Col{}); float zAnvLo = 1e9f; float Ux = 1;
        parallelFor(m.ny, 4, [&](int y) { struct W3 { float w; const Puff *q; }; std::vector<W3> near; for (int x = 0; x < m.nx; ++x) { float px = (x + .5f) * m.dx, py = (y + .5f) * m.dx; Col c{}; float W = 0, fx = 0, fy = 0, mx = 0; near.clear();
            for (auto &q : pf) { float ex = px - q.x, ey = py - q.y, e = (ex * ex + ey * ey) / (2 * q.s2); if (e > 9) continue; float w = q.V / (2 * PI * q.s2) * std::exp(-e); W += w; fx += w * q.dx; fy += w * q.dy; c.vx += w * q.vx; c.vy += w * q.vy; c.age += w * q.age; c.zt += w * q.zt; mx = std::max(mx, w); near.push_back({w, &q}); }
            if (W < 3) continue; float i = 1 / W; c.vx *= i; c.vy *= i; c.age *= i; c.zt *= i; float ag = sstep(900, 6000, c.age); float fl = std::sqrt(fx * fx + fy * fy) + 1; fx /= fl; fy /= fl; (void)Ux;
            // streaks along the flow in the ageing ice: they fray its thin parts into fibres
            float al = px * fx + py * fy, ac = -px * fy + py * fx; float st = perlin({al / 14000, ac / 1500, 3}, 21) + 0.6f * perlin({al / 7000, ac / 620, 5}, 22) + 0.4f * perlin({px / 6000, py / 6000, 1}, 23);
            float Wf = W * std::max(0.f, 1 + ag * 1.7f * st);
            // billows: every puff carries its own patch of lobes (no stretching, no seams), the nearest ones weigh most
            float lob = 0, lw = 0; for (auto &n : near) { if (n.w < 0.12f * mx) continue; float g = n.w * n.w * n.w; V3 q{px - n.q->x, py - n.q->y, float(n.q->seed % 911)}; float l1 = worley({q.x / 2700, q.y / 2700, q.z}, 51), l2 = worley({q.x / 1150, q.y / 1150, q.z}, 52), l3 = m.dx < 260 ? worley({q.x / 500, q.y / 500, q.z}, 53) : 0.6f; lob += g * ((0.72f - 1.5f * l1 * l1) + 0.5f * (0.6f - 1.5f * l2 * l2) + 0.24f * (0.6f - 1.5f * l3 * l3)); lw += g; }
            lob /= std::max(lw, 1e-20f); float th = 3000 * (1 - std::exp(-Wf / 3000)); float A = 850 * std::min(1.f, W / 1000) * (1 - 0.7f * ag);
            float mam = worley({px / 1700 + 31, py / 1700, T / 3000}, 41); float pouch = 420 * sstep(1500, 4000, c.age) * std::min(1.f, th / 1000) * std::max(0.f, 0.75f - 1.6f * mam * mam);
            // a young edge is a cliff of billows; an old one keeps its depth and loses its density
            float edge = mix(sstep(120 - 260 * lob * 0.5f, 420, Wf), 1.f, ag); c.den = edge * mix(1.f, sstep(20, 1500, Wf), ag) / (1 + 0.8f * std::max(0.f, c.age - 1800) / 3600);
            c.h = std::max(th, 550 * ag) * mix(edge, 1.f, ag) + 1; c.ramp = mix(160, 900, ag); c.zb = c.zt - c.h - 0.8f * A * lob - pouch; c.zt += 0.42f * A * lob; if (c.den < 0.004f) c.h = 0; co[size_t(y) * m.nx + x] = c; } });
        for (auto &c : co) if (c.h > 0) zAnvLo = std::min(zAnvLo, c.zb - 300);
        std::vector<std::vector<int>> bin(size_t(bx) * by * bz);
        for (int i = 0; i < int(bl.size()); ++i) { const Blob &b = bl[i]; float mr = b.R * 1.7f + 200, mz = b.Rz * 1.45f + 200 + 700 * b.bot; int x0 = std::max(0, int((b.c.x - mr) / (m.dx * B))), x1 = std::min(bx - 1, int((b.c.x + mr) / (m.dx * B))), y0 = std::max(0, int((b.c.y - mr) / (m.dx * B))), y1 = std::min(by - 1, int((b.c.y + mr) / (m.dx * B))), z0 = std::max(0, int((b.c.z - mz) / (m.dz * B))), z1 = std::min(bz - 1, int((b.c.z + mz) / (m.dz * B)));
            for (int z = z0; z <= z1; ++z) for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) bin[(size_t(z) * by + y) * bx + x].push_back(i); }
        Grid qc, qi, gu, gv, gw; qc.init(m.nx, m.ny, m.nz); qi.init(m.nx, m.ny, m.nz); if (vel) { gu.init(m.nx, m.ny, m.nz); gv.init(m.nx, m.ny, m.nz); gw.init(m.nx, m.ny, m.nz); }
        parallelFor(int(bin.size()), 16, [&](int q) { auto &L = bin[q]; int BZ = q / (bx * by), BY = q / bx % by, BX = q % bx; bool anvB = (BZ + 1) * B * m.dz > zAnvLo; if (L.empty() && !anvB) return;
            for (int z = BZ * B; z < std::min(m.nz, BZ * B + B); ++z) for (int y = BY * B; y < std::min(m.ny, BY * B + B); ++y) for (int x = BX * B; x < std::min(m.nx, BX * B + B); ++x) {
                V3 p{(x + .5f) * m.dx, (y + .5f) * m.dx, (z + .5f) * m.dz}; if (p.z < P.base - 100) continue; float D = 1e9f, wS = 0, qS = 0, iS = 0, rS = 0, bot = 0, qm = 0; V3 fl{}, vS{};
                for (int i : L) { const Blob &b = bl[i]; V3 d = p - b.c; V3 e{d.x / (b.R * b.ax), d.y / (b.R * b.ay), d.z / b.Rz}; float l = len(e); if (l > 1.5f) continue;
                    float RR = std::min(b.R, b.Rz); float grad = len(V3{e.x / b.R, e.y / b.R, e.z / b.Rz}) / std::max(l, 1e-4f); float s0 = (l - 1) / std::max(grad, 1e-6f);      // distance to the ellipsoid (first order)
                    if (s0 > 0.5f * RR + 700 * b.bot + 100) continue; float dd = s0;
                    if (s0 > -0.6f * RR) { V3 n = e * (1 / std::max(l, 1e-4f)); dd -= RR * b.lobe * lobes(b, n, cell) + 0.42f * RR * perlin(e * 1.35f + V3{float(b.seed % 71), float(b.seed % 67), 0}, 91);
                        if (b.bot > 0 && d.z < 0) { float mm = worley({p.x / 1900 + b.seed % 7, p.y / 1900, T / 2400}, 41); dd -= b.bot * 520 * std::max(0.f, 0.8f - 1.6f * mm * mm) * clamp01(-e.z * 1.5f) - 150 * b.bot; } }
                    if (b.erode > 0) { V3 q = d * (1 / (0.75f * RR)); float F = worley(q + V3{float(b.seed % 61), 7, 3}, 61), G = worley(q * 2.3f + V3{float(b.seed % 53), 1, 9}, 62); dd += b.erode * (0.35f + 1.5f * F * F + 0.7f * G * G); } float k = 0.16f * RR + 60; float h = std::max(k - std::fabs(D - dd), 0.f) / k; D = std::min(D, dd) - h * h * k * 0.25f;
                    float w = std::exp(-std::clamp(dd / 180, -6.f, 20.f)); wS += w; qS += w * b.q; iS += w * b.ice; rS += w * b.ramp; bot += w * b.anv * b.bot; fl = fl + b.flow * w; qm = std::max(qm, b.q);
                    if (vel) {   // the thermal's own motion: its path, its widening, and Hill's vortex inside it (up the middle, out at the cap, down the sides)
                        float U = 0.75f * std::max(0.f, b.v.z), s2 = e.x * e.x + e.y * e.y, in = l < 1 ? 1.f : std::exp(-4 * (l - 1)), n = l > 1 ? 1 / l : 1; V3 g{e.x * n, e.y * n, e.z * n}; s2 *= n * n;
                        V3 vv = b.v + V3{g.x, g.y, g.z} * b.dR + V3{1.5f * U * g.x * g.z, 1.5f * U * g.y * g.z, 1.5f * U * (1 - 2 * s2 - g.z * g.z)} * in; vS = vS + vv * w; } }
                if (anvB) { const Col &c = co[size_t(y) * m.nx + x]; if (c.h > 0 && p.z > c.zb - 300 && p.z < c.zt + 300) {
                    float dd = std::max(p.z - c.zt, c.zb - p.z); float ag = sstep(900, 6000, c.age); float k = 350, h = std::max(k - std::fabs(D - dd), 0.f) / k; D = std::min(D, dd) - h * h * k * 0.25f;
                    float w = std::exp(-std::clamp(dd / 180, -6.f, 20.f)); wS += w; qS += w * 0.6e-3f * c.den; iS += w; rS += w * c.ramp; bot += 0 * ag; if (vel) vS = vS + V3{c.vx, c.vy, -0.1f * ag} * w; } }
                if (wS <= 0) continue; if (vel) { size_t I = gu.idx(x, y, z); float f = 1 / wS; gu.v[I] = vS.x * f; gv.v[I] = vS.y * f; gw.v[I] = vS.z * f; } float ramp = std::max(rS / wS, 1.8f * cell); if (D >= 0) continue; float g = clamp01(-D / ramp); g *= sstep(P.base - 100, P.base + 120, p.z + 60 * perlin(p * (1 / 900.f), 4)); float ice = iS / wS, anv = clamp01(bot / wS); float Q = qS / wS;
                if (anv > 0.02f) {   // the old anvil's ice: fibres along its flow, thin at the edge
                    V3 f = norm(fl + V3{1e-3f, 0, 0}); float al = p.x * f.x + p.y * f.y, ac = -p.x * f.y + p.y * f.x; float n = perlin({al / 9000, ac / 1100, p.z / 2500}, 21) + 0.5f * perlin({al / 4500, ac / 480, p.z / 1300}, 22); g *= mix(1, clamp01(0.75f + 1.5f * n + 0.9f * (g - 0.35f)), anv); }
                float qv = Q * g; size_t I = qc.idx(x, y, z); qc.v[I] = qv * (1 - ice); qi.v[I] = qv * ice; }
        });
        writeField(m, "qc", fr, qc); writeField(m, "qi", fr, qi); if (vel) { writeField(m, "u", fr, gu); writeField(m, "v", fr, gv); writeField(m, "w", fr, gw); }
        if (fr % 10 == 0) { printf("frame %d: %d blobs\n", fr, int(bl.size())); fflush(stdout); }
    }
    return 0;
}
