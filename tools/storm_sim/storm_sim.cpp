// storm_sim: an offline moist-convection model that makes the thunderstorms the app plays back.
// Anelastic Euler equations on a staggered grid (RK3, 5th-order upwind momentum, split PPM scalars,
// Hartley + tridiagonal pressure), warm rain and a small ice scheme. See README.md.
#include <omp.h>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#define NOMINMAX
#include <windows.h>
#include "fft.h"
#include "simd.h"
#include "thermo.h"
namespace fs = std::filesystem;
using std::string;
using std::vector;
constexpr int G = 4;

static FILE* gLog = nullptr;
static void say(const char* f, ...) {
    va_list a; va_start(a, f); char s[2048]; vsnprintf(s, sizeof s, f, a); va_end(a);
    fputs(s, stdout); fflush(stdout);
    if (gLog) { fputs(s, gLog); fflush(gLog); }
}
struct Timer { double t = omp_get_wtime(); double lap() { double n = omp_get_wtime(), d = n - t; t = n; return d; } };

// ---------------------------------------------------------------- settings
struct Config {
    std::map<string, vector<vector<string>>> kv;
    void line(const string& l) {
        std::istringstream s(l.substr(0, l.find('#')));
        string k, w; vector<string> v;
        if (!(s >> k)) return;
        while (s >> w) v.push_back(w);
        kv[k].push_back(v);
    }
    void file(const string& p) { std::ifstream f(p); if (!f) { say("cannot read %s\n", p.c_str()); exit(1); } string l; while (std::getline(f, l)) line(l); }
    float num(const string& k, float d, int i = 0) const { auto it = kv.find(k); return it == kv.end() || int(it->second.back().size()) <= i ? d : float(atof(it->second.back()[i].c_str())); }
    string str(const string& k, const string& d) const { auto it = kv.find(k); return it == kv.end() || it->second.back().empty() ? d : it->second.back()[0]; }
    vector<vector<float>> rows(const string& k) const {
        vector<vector<float>> r; auto it = kv.find(k); if (it == kv.end()) return r;
        for (auto& v : it->second) { vector<float> f; for (auto& s : v) f.push_back(float(atof(s.c_str()))); r.push_back(f); }
        return r;
    }
};

// ---------------------------------------------------------------- grid and fields
struct Grid {
    int nx, ny, nz; float dx, dz;
    size_t sx, sy, sz;
    size_t at(int i, int j, int k) const { return size_t(i + G) + sx * (size_t(j + G) + sy * size_t(k + G)); }
    size_t total() const { return sx * sy * sz; }
};
struct Field {
    std::unique_ptr<float[]> d;
    void alloc(const Grid& g) {
        d.reset(new float[g.total()]);
        const size_t pl = g.sx * g.sy;
#pragma omp parallel for
        for (int k = 0; k < int(g.sz); ++k) memset(d.get() + pl * k, 0, pl * 4);
    }
    float* p() { return d.get(); }
    const float* p() const { return d.get(); }
};
enum { TH, QV, QC, QI, QR, QG, NS };
static const char* kSName[NS] = {"th", "qv", "qc", "qi", "qr", "qg"};

struct Heat { float x, y, rx, ry, H, LE, t0, t1, ramp, drift; };

struct Sim {
    Config c;
    Grid g;
    Base b;
    Field u, v, w, u1, v1, w1, u2, v2, w2, s[NS], B;
    vector<float> phi, tmp;
    Hartley hx, hy;
    vector<float> lamx, lamy;
    vector<Heat> heat;
    float dt = 0; double t = 0;
    float umove = 0, vmove = 0, sponge0 = 0, spongeTau = 60, edge = 0, edgeTau = 60;
    bool edgeX = true, edgeY = true;
    float dtMax, cfl, smag, drag;
    bool ice = true, moist = true, flipSweep = false;
    float qcAuto, qiAuto, iceR, radCool, freezeTop, freezeAll;
    double precip = 0, evapIn = 0;  // kg over the domain
    double tm[8] = {};
    std::mt19937 rng{1};
    vector<float> noiseA, noiseB; int noiseN = 0; float noiseT = 0;

    // ------------------------------------------------------------ set-up
    void init() {
        g.nx = int(c.num("n", 200, 0)); g.ny = int(c.num("n", 200, 1)); g.nz = int(c.num("n", 80, 2));
        g.dx = c.num("dx", 250); g.dz = c.num("dz", g.dx);
        if (g.nx % 16) { say("nx must be a multiple of 16\n"); exit(1); }
        g.sx = g.nx + 2 * G; g.sy = g.ny + 2 * G; g.sz = g.nz + 2 * G;
        for (Field* f : {&u, &v, &w, &u1, &v1, &w1, &u2, &v2, &w2, &B}) f->alloc(g);
        for (auto& f : s) f.alloc(g);
        phi.assign(size_t(g.nx) * g.ny * g.nz, 0.f); tmp.assign(size_t(g.nx) * g.ny * omp_get_max_threads(), 0.f);
        hx.init(g.nx); hy.init(g.ny);
        auto lam = [&](int n) { vector<float> l(n); for (int i = 0; i < n; ++i) l[i] = float((2 * cos(2 * 3.141592653589793 * i / n) - 2) / (double(g.dx) * g.dx)); return l; };
        lamx = lam(g.nx); lamy = lam(g.ny);
        lagPressure = c.num("lag_pressure", 1) != 0;
        dtMax = c.num("dt_max", g.dx * 0.02f); cfl = c.num("cfl", 0.9f); smag = c.num("smag", 0); drag = c.num("drag", 0.002f);
        ice = c.num("ice", 1) != 0; moist = c.num("moist", 1) != 0;
        qcAuto = c.num("qc_auto", 1.0e-3f); qiAuto = c.num("qi_auto", 0.8e-3f); iceR = c.num("ice_radius", 40e-6f);
        radCool = c.num("rad_cool", 0); freezeTop = c.num("freeze_from", -10); freezeAll = c.num("freeze_all", -38);
        umove = c.num("move", 0, 0); vmove = c.num("move", 0, 1);
        sponge0 = c.num("sponge", g.nz * g.dz - 3000); spongeTau = c.num("sponge_tau", 60);
        edge = c.num("edge", 0); edgeTau = c.num("edge_tau", 60); edgeX = c.num("edge_xy", 1, 0) != 0; edgeY = c.num("edge_xy", 1, 1) != 0;
        rng.seed(unsigned(c.num("seed", 1)));
        baseState();
        for (auto& r : c.rows("heat")) { r.resize(10, 0.f); heat.push_back({r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9]}); }
        // coarse noise that makes a heated patch gusty: blotches a turret wide that change over a few minutes
        noiseN = std::max(4, int(g.nx * g.dx / c.num("heat_blotch", 2500))); noiseA = noisePlane(); noiseB = noisePlane();
        start();
        makeB(); fillAll();
        project(u, v, w); velGhost(u, v, w);
    }
    vector<float> noisePlane() { std::normal_distribution<float> d(0, 1); vector<float> n(size_t(noiseN) * noiseN); for (auto& x : n) x = d(rng); return n; }
    float noise(const vector<float>& n, float x, float y) const {  // x, y in domain fractions, periodic
        float fx = x * noiseN, fy = y * noiseN; int i = int(floorf(fx)), j = int(floorf(fy)); fx -= i; fy -= j;
        auto a = [&](int p, int q) { return n[size_t((q + noiseN) % noiseN) * noiseN + (p + noiseN) % noiseN]; };
        return (1 - fy) * ((1 - fx) * a(i, j) + fx * a(i + 1, j)) + fy * ((1 - fx) * a(i, j + 1) + fx * a(i + 1, j + 1));
    }
    static float interp(const vector<vector<float>>& r, float z, int c) {
        if (r.empty()) return 0;
        if (z <= r[0][0]) return r[0][c];
        for (size_t i = 1; i < r.size(); ++i) if (z <= r[i][0]) return r[i - 1][c] + (r[i][c] - r[i - 1][c]) * (z - r[i - 1][0]) / (r[i][0] - r[i - 1][0]);
        return r.back()[c];
    }
    void baseState() {
        // Weisman and Klemp (1982): theta and humidity curves below the tropopause, isothermal above.
        const float ztr = c.num("tropopause", 12500), th0 = c.num("theta0", 301), qv0 = c.num("qv0", 14.5f) * 1e-3f;
        const float thtr = c.num("theta_trop", 345), rhTop = c.num("rh_top", 0.35f), rhExp = c.num("rh_exp", 1.25f), zmix = c.num("mixed_layer", 0), pw = c.num("theta_exp", 1.25f);
        const float rhStrat = c.num("rh_strat", 0.1f), rhMax = c.num("rh_max", 0.95f), cap = c.num("cap", 0), zcap = c.num("cap_z", 1800);
        auto bumps = c.rows("stable");  // stable layers: height, warming above it (K), depth
        auto rh = c.rows("rh");  // optional points: height, relative humidity
        const bool neutral = c.num("neutral", 0) != 0;
        const int nz = g.nz;
        for (auto* a : {&b.z, &b.th, &b.qv, &b.pi, &b.p, &b.T, &b.rho, &b.u, &b.v, &b.rh}) a->resize(nz);
        b.rhow.resize(nz + 1);
        auto wind = c.rows("wind");
        double pi = pow(double(c.num("psfc", 1000)) * 100 / kP00, kRd / kCp);
        float Ttr = 0, thPrev = 0; double piTr = 0;
        for (int k = 0; k < nz; ++k) {
            float z = (k + 0.5f) * g.dz; b.z[k] = z;
            float zz = std::max(0.f, z - zmix) / std::max(1.f, ztr - zmix);
            float th, r;
            if (neutral) { th = th0; r = 0; }
            else if (z <= ztr) { th = th0 + (thtr - th0) * powf(zz, pw); r = 1 - (1 - rhTop) * powf(z / ztr, rhExp); }
            else { if (Ttr == 0) { piTr = pi; Ttr = float(thtr * piTr); } th = thtr * expf(kG / (kCp * Ttr) * (z - ztr)); r = rhStrat + (rhTop - rhStrat) * expf(-(z - ztr) / 700); }
            if (cap > 0) { float d = (z - zcap) / 400; th += cap * expf(-d * d); }
            for (auto& q : bumps) th += q[1] * 0.5f * (1 + tanhf((z - q[0]) / q[2])) * std::clamp((ztr - z) / 4000, 0.f, 1.f);  // fades out below the tropopause
            r = std::min(r, rhMax);
            if (!rh.empty()) r = interp(rh, z, 1);
            b.th[k] = th;
            float qv = 0;
            if (k > 0) thPrev = b.th[k - 1] * (1 + 0.608f * b.qv[k - 1]);
            for (int it = 0; it < 4; ++it) {
                float thv = th * (1 + 0.608f * qv);
                double p0 = k == 0 ? pi - kG * 0.5 * g.dz / (kCp * thv) : pi - kG * g.dz / (kCp * 0.5 * (thv + thPrev));
                b.pi[k] = float(p0); b.p[k] = float(kP00 * pow(p0, kCp / kRd)); b.T[k] = th * b.pi[k];
                if (moist && !neutral) qv = std::min(qv0, r * qsatW(b.T[k], b.p[k]));
            }
            pi = b.pi[k]; b.qv[k] = qv; b.rh[k] = r;
            b.rho[k] = b.p[k] / (kRd * b.T[k] * (1 + 0.608f * qv));
            if (c.num("boussinesq", 0) != 0) b.rho[k] = 1;
            b.u[k] = (wind.empty() ? 0 : interp(wind, z, 1)) - umove; b.v[k] = (wind.empty() ? 0 : interp(wind, z, 2)) - vmove;
        }
        for (int k = 1; k < nz; ++k) b.rhow[k] = 0.5f * (b.rho[k] + b.rho[k - 1]);
        b.rhow[0] = 1.5f * b.rho[0] - 0.5f * b.rho[1]; b.rhow[nz] = 1.5f * b.rho[nz - 1] - 0.5f * b.rho[nz - 2];
        if (moist) {
            Parcel p = liftParcel(b, g.dz, 500);
            say("sounding: CAPE %.0f J/kg  CIN %.0f  cloud base (LCL) %.0f m  LFC %.0f  neutral level (LNB) %.0f m  tropopause %.0f m  max buoyancy %.3f\n", p.cape, p.cin, p.lcl, p.lfc, p.lnb, ztr, p.bmax);
            for (int k = 0; k < nz; k += std::max(1, int(1500 / g.dz))) say("  z %6.0f  th %6.1f  T %6.1f C  p %5.0f  qv %6.3f g/kg  rho %.3f  u %5.1f v %5.1f\n", b.z[k], b.th[k], b.T[k] - 273.15f, b.p[k] / 100, b.qv[k] * 1e3, b.rho[k], b.u[k], b.v[k]);
        }
    }
    void start() {
        const float amp = c.num("noise", 0.1f), zn = c.num("noise_depth", 1000);
        std::normal_distribution<float> d(0, 1);
        auto bub = c.rows("bubble");  // x y z rx rz dTheta dRH
        for (int k = 0; k < g.nz; ++k)
            for (int j = 0; j < g.ny; ++j) {
                size_t o = g.at(0, j, k);
                for (int i = 0; i < g.nx; ++i) {
                    float th = b.th[k], qv = b.qv[k];
                    if (b.z[k] < zn && amp > 0) th += amp * d(rng);
                    for (auto& q : bub) {
                        float X = ((i + .5f) * g.dx - q[0]) / q[3], Y = ((j + .5f) * g.dx - q[1]) / q[3], Z = (b.z[k] - q[2]) / q[4], r = sqrtf(X * X + Y * Y + Z * Z);
                        if (r < 1) { float f = 0.5f + 0.5f * cosf(3.14159265f * r); th += q[5] * f; if (q.size() > 6) qv += q[6] * 1e-3f * f; }
                    }
                    s[TH].p()[o + i] = th; s[QV].p()[o + i] = qv; u.p()[o + i] = b.u[k]; v.p()[o + i] = b.v[k];
                }
            }
    }
    // ------------------------------------------------------------ ghosts
    void ghostXY(float* f, int k) {
        for (int j = 0; j < G; ++j) { memcpy(f + g.at(0, -1 - j, k), f + g.at(0, g.ny - 1 - j, k), 4 * g.nx); memcpy(f + g.at(0, g.ny + j, k), f + g.at(0, j, k), 4 * g.nx); }
        for (int j = -G; j < g.ny + G; ++j) { float* r = f + g.at(0, j, k); for (int i = 0; i < G; ++i) { r[-1 - i] = r[g.nx - 1 - i]; r[g.nx + i] = r[i]; } }
    }
    void ghost(Field& F, bool face = false) {
        float* f = F.p();
        const int kn = face ? g.nz + 1 : g.nz; const size_t pl = g.sx * g.sy;
#pragma omp parallel for schedule(static)
        for (int k = 0; k < kn; ++k) ghostXY(f, k);
        float* o = f;  // plane k starts at o + pl * (k + G)
#pragma omp parallel for schedule(static)
        for (int m = 0; m < G; ++m) {
            if (!face) { memcpy(o + pl * (G - 1 - m), o + pl * G, pl * 4); memcpy(o + pl * (G + g.nz + m), o + pl * (G + g.nz - 1), pl * 4); }
            else {
                float *a = o + pl * (G - 1 - m), *q = o + pl * (G + 1 + m);
                for (size_t i = 0; i < pl; ++i) a[i] = -q[i];
                if (m < G - 1) { a = o + pl * (G + g.nz + 1 + m); q = o + pl * (G + g.nz - 1 - m); for (size_t i = 0; i < pl; ++i) a[i] = -q[i]; }
            }
        }
    }
    void velGhost(Field& U, Field& V, Field& W) { ghost(U); ghost(V); ghost(W, true); }
    void fillAll() { velGhost(u, v, w); for (auto& f : s) ghost(f); }

    // ------------------------------------------------------------ momentum
    // Flux through one row of faces: mean mass flux (c0 m0 + c1 m1) / 2 times the 5th-order upwind value.
    static void flux5(float* out, const float* m0, float c0, const float* m1, float c1, const float* q, ptrdiff_t s, int n) {
        const vf a0(0.5f * c0), a1(0.5f * c1), k1(37.f / 60), k2(-8.f / 60), k3(1.f / 60), d1(10.f / 60), d2(-5.f / 60), d3(1.f / 60);
        for (int i = 0; i < n; i += VW) {
            vf m = a0 * vf::load(m0 + i) + a1 * vf::load(m1 + i);
            vf p0 = vf::load(q + i), p1 = vf::load(q + i + s), p2 = vf::load(q + i + 2 * s), q1 = vf::load(q + i - s), q2 = vf::load(q + i - 2 * s), q3 = vf::load(q + i - 3 * s);
            (m * (k1 * (p0 + q1) + k2 * (p1 + q2) + k3 * (p2 + q3)) - vabs(m) * (d1 * (p0 - q1) + d2 * (p1 - q2) + d3 * (p2 - q3))).store(out + i);
        }
    }
    // new = old + h * L(cur)
    void momentum(const Field& U0, const Field& V0, const Field& W0, const Field& Uc, const Field& Vc, const Field& Wc, Field& Un, Field& Vn, Field& Wn, float h) {
        const int nx = g.nx, ny = g.ny, nz = g.nz; const ptrdiff_t sy = g.sx, sz = g.sx * g.sy;
        const float rd = 1 / g.dx, rz = 1 / g.dz;
#pragma omp parallel
        {
            const int row = nx + 32;
            vector<float> zb[3]; for (auto& z : zb) z.assign(size_t(row) * ny, 0.f);
            vector<float> buf(size_t(row) * 12);
            float* fx = buf.data() + 8; float *yl[3], *yh[3]; for (int m = 0; m < 3; ++m) { yl[m] = buf.data() + row * (1 + m); yh[m] = buf.data() + row * (4 + m); }
            float* zn = buf.data() + row * 8;
            const float *U = Uc.p(), *V = Vc.p(), *W = Wc.p(), *Bp = B.p();
            const int slab = 6;
#pragma omp for schedule(dynamic, 1)
            for (int ka = 0; ka < nz; ka += slab) {
            const int kb = std::min(nz, ka + slab);
            for (auto& z : zb) std::fill(z.begin(), z.end(), 0.f);
            // fluxes through the lower face of the slab
            for (int j = 0; j < ny; ++j) {
                size_t o = g.at(0, j, ka);
                if (ka > 0) {
                    flux5(&zb[0][size_t(j) * row], W + o - 1, b.rhow[ka], W + o, b.rhow[ka], U + o, sz, nx);
                    flux5(&zb[1][size_t(j) * row], W + o - sy, b.rhow[ka], W + o, b.rhow[ka], V + o, sz, nx);
                    flux5(&zb[2][size_t(j) * row], W + o - sz, b.rhow[ka - 1], W + o, b.rhow[ka], W + o, sz, nx);  // at the centre of layer ka-1
                }
            }
            for (int k = ka; k < kb; ++k) {
                const float r = b.rho[k], ir = 1 / r;
                for (int j = 0; j < ny; ++j) {
                    const size_t o = g.at(0, j, k);
                    if (j == 0) {
                        flux5(yl[0], V + o - 1, r, V + o, r, U + o, sy, nx);
                        flux5(yl[1], V + o - sy, r, V + o, r, V + o, sy, nx);
                        if (k > 0) flux5(yl[2], V + o - sz, b.rho[k - 1], V + o, r, W + o, sy, nx);
                    }
                    flux5(yh[0], V + o + sy - 1, r, V + o + sy, r, U + o + sy, sy, nx);
                    flux5(yh[1], V + o, r, V + o + sy, r, V + o + sy, sy, nx);
                    if (k > 0) flux5(yh[2], V + o + sy - sz, b.rho[k - 1], V + o + sy, r, W + o + sy, sy, nx);
                    auto put = [&](const float* q0, float* qn, const float* xl, const float* xh, const float* yL, const float* yH, float* zl, const float* zh, float irr, const float* b0, const float* b1) {
                        const vf cx(-h * rd * irr), cz(-h * rz * irr), hb(0.5f * h);
                        for (int i = 0; i < nx; i += VW) {
                            vf zt = vf::load(zh + i);
                            vf x = vf::load(q0 + i) + cx * (vf::load(xh + i) - vf::load(xl + i) + vf::load(yH + i) - vf::load(yL + i)) + cz * (zt - vf::load(zl + i));
                            if (b0) x = x + hb * (vf::load(b0 + i) + vf::load(b1 + i));
                            x.store(qn + i); zt.store(zl + i);
                        }
                    };
                    // u: x flux at the centres i-1 .. nx-1
                    flux5(fx, U + o - 1, r, U + o, r, U + o, 1, nx + 1);
                    if (k + 1 < nz) flux5(zn, W + o + sz - 1, b.rhow[k + 1], W + o + sz, b.rhow[k + 1], U + o + sz, sz, nx); else memset(zn, 0, 4 * nx);
                    put(U0.p() + o, Un.p() + o, fx, fx + 1, yl[0], yh[0], &zb[0][size_t(j) * row], zn, ir, nullptr, nullptr);
                    // v
                    flux5(fx, U + o - sy, r, U + o, r, V + o, 1, nx + 1);
                    if (k + 1 < nz) flux5(zn, W + o + sz - sy, b.rhow[k + 1], W + o + sz, b.rhow[k + 1], V + o + sz, sz, nx); else memset(zn, 0, 4 * nx);
                    put(V0.p() + o, Vn.p() + o, fx, fx + 1, yl[1], yh[1], &zb[1][size_t(j) * row], zn, ir, nullptr, nullptr);
                    // w at the lower face of layer k
                    flux5(zn, W + o, b.rhow[k], W + o + sz, b.rhow[k + 1], W + o + sz, sz, nx);
                    if (k > 0) {
                        flux5(fx, U + o - sz, b.rho[k - 1], U + o, r, W + o, 1, nx + 1);
                        put(W0.p() + o, Wn.p() + o, fx, fx + 1, yl[2], yh[2], &zb[2][size_t(j) * row], zn, 1 / b.rhow[k], Bp + o - sz, Bp + o);
                    } else { memset(Wn.p() + o, 0, 4 * nx); memcpy(&zb[2][size_t(j) * row], zn, 4 * nx); }
                    for (int m = 0; m < 3; ++m) std::swap(yl[m], yh[m]);
                }
            }
            }
        }
        float* wt = Wn.p() + g.at(-G, -G, nz); memset(wt, 0, 4 * g.sx * g.sy);
    }
    void makeB() {
        float* o = B.p();
#pragma omp parallel for schedule(static)
        for (int k = 0; k < g.nz; ++k) {
            const vf t0(b.th[k]), it(kG / b.th[k]), q0(b.qv[k]), a(0.608f * kG), gg(kG);
            for (int j = 0; j < g.ny; ++j) {
                const size_t r = g.at(0, j, k);
                for (int i = 0; i < g.nx; i += VW) {
                    vf l = vf::load(s[QC].p() + r + i) + vf::load(s[QI].p() + r + i) + vf::load(s[QR].p() + r + i) + vf::load(s[QG].p() + r + i);
                    ((vf::load(s[TH].p() + r + i) - t0) * it + a * (vf::load(s[QV].p() + r + i) - q0) - gg * l).store(o + r + i);
                }
            }
        }
    }
    // ------------------------------------------------------------ pressure: makes rho * velocity divergence free
    void project(Field& U, Field& V, Field& W) {
        const int nx = g.nx, ny = g.ny, nz = g.nz; const ptrdiff_t sy = g.sx, sz = g.sx * g.sy; const size_t pl = size_t(nx) * ny;
        const float rd = 1 / g.dx, rz = 1 / g.dz;
#pragma omp parallel
        {
            vector<float> buf(size_t(4 * Hartley::B) * std::max(nx, ny));
            float* tp = tmp.data() + pl * omp_get_thread_num();
#pragma omp for schedule(dynamic, 2)
            for (int k = 0; k < nz; ++k) {
                float* f = phi.data() + pl * k;
                for (int j = 0; j < ny; ++j) {
                    const size_t o = g.at(0, j, k); const float *a = U.p() + o, *q = V.p() + o, *e = W.p() + o; float* d = f + size_t(j) * nx;
                    const int jp = j + 1 == ny ? 1 - ny : 1; const float ch = b.rho[k] * rd, c1 = b.rhow[k + 1] * rz, c0 = b.rhow[k] * rz;
                    for (int i = 0; i < nx - 1; ++i) d[i] = ch * (a[i + 1] - a[i] + q[i + jp * sy] - q[i]) + c1 * e[i + sz] - c0 * e[i];
                    int i = nx - 1; d[i] = ch * (a[0] - a[i] + q[i + jp * sy] - q[i]) + c1 * e[i + sz] - c0 * e[i];
                }
                hy.run(f, tp, nx, buf.data());
                hx.run(tp, f, ny, buf.data());
            }
            // tridiagonal solve, one row of kx at a time
            vector<float> cp(size_t(nz) * nx);
#pragma omp for schedule(dynamic, 2)
            for (int j = 0; j < ny; ++j) {
                const float nrm = 1.f / (float(nx) * ny), rz2 = rz * rz;
                for (int k = 0; k < nz; ++k) {
                    float* f = phi.data() + pl * k + size_t(j) * nx; const float* fm = f - pl;
                    float *cc = &cp[size_t(k) * nx]; const float* cm = cc - nx;
                    const float lo = k ? b.rhow[k] * rz2 : 0, up = k + 1 < nz ? b.rhow[k + 1] * rz2 : 0;
                    const float pin = (j == 0 && k == 0) ? up : 0;
                    if (k == 0) for (int i = 0; i < nx; ++i) { float dg = -(lo + up) + b.rho[k] * (lamx[i] + lamy[j]); if (i == 0) dg -= pin; dg = 1 / dg; cc[i] = up * dg; f[i] = f[i] * nrm * dg; }
                    else for (int i = 0; i < nx; ++i) { float dg = 1 / (-(lo + up) + b.rho[k] * (lamx[i] + lamy[j]) - lo * cm[i]); cc[i] = up * dg; f[i] = (f[i] * nrm - lo * fm[i]) * dg; }
                }
                for (int k = nz - 2; k >= 0; --k) {
                    float* f = phi.data() + pl * k + size_t(j) * nx; const float *fp = f + pl, *cc = &cp[size_t(k) * nx];
                    for (int i = 0; i < nx; ++i) f[i] -= cc[i] * fp[i];
                }
            }
#pragma omp for schedule(dynamic, 2)
            for (int k = 0; k < nz; ++k) { float* f = phi.data() + pl * k; hy.run(f, tp, nx, buf.data()); hx.run(tp, f, ny, buf.data()); }
        }
        pushBy(U, V, W, 1);
    }
    // velocity -= h * gradient of phi
    void pushBy(Field& U, Field& V, Field& W, float h) {
        const int nx = g.nx, ny = g.ny, nz = g.nz; const size_t pl = size_t(nx) * ny; const float rd = h / g.dx, rz = h / g.dz;
#pragma omp parallel for schedule(dynamic, 2)
        for (int k = 0; k < nz; ++k) {
            const float* f = phi.data() + pl * k;
            for (int j = 0; j < ny; ++j) {
                const size_t o = g.at(0, j, k); float *a = U.p() + o, *q = V.p() + o, *e = W.p() + o; const float* d = f + size_t(j) * nx;
                const ptrdiff_t jm = j ? -ptrdiff_t(nx) : ptrdiff_t(nx) * (ny - 1);
                a[0] -= rd * (d[0] - d[nx - 1]);
                for (int i = 1; i < nx; ++i) a[i] -= rd * (d[i] - d[i - 1]);
                for (int i = 0; i < nx; ++i) q[i] -= rd * (d[i] - d[i + jm]);
                if (k) for (int i = 0; i < nx; ++i) e[i] -= rz * (d[i] - d[i - ptrdiff_t(pl)]);
            }
        }
    }
    // ------------------------------------------------------------ scalars: one split PPM step (Colella and Woodward 1984)
    // cr = signed Courant number of the face between cells -1 and 0 (referred to the upwind cell); out = face value * mass
    static inline vf ppm(const float* q, ptrdiff_t s, vf mass, vf cour) {
        vm pos = gt(mass, vf(0.f));
        vf q0 = vf::load(q), q1 = vf::load(q + s), q2 = vf::load(q + 2 * s), q3 = vf::load(q + 3 * s), m1 = vf::load(q - s), m2 = vf::load(q - 2 * s), m3 = vf::load(q - 3 * s), m4 = vf::load(q - 4 * s);
        vf a = sel(pos, m1, q0), p1 = sel(pos, q0, m1), p2 = sel(pos, q1, m2), p3 = sel(pos, q2, m3), n1 = sel(pos, m2, q1), n2 = sel(pos, m3, q2), n3 = sel(pos, m4, q3);
        const vf k1(37.f / 60), k2(-8.f / 60), k3(1.f / 60);
        vf R = k1 * (a + p1) + k2 * (n1 + p2) + k3 * (n2 + p3), L = k1 * (n1 + a) + k2 * (n2 + p1) + k3 * (n3 + p2);
        R = vmax(vmin(R, vmax(a, p1)), vmin(a, p1)); L = vmax(vmin(L, vmax(a, n1)), vmin(a, n1));
        vf dR = R - a, dL = L - a;
        vm ok = gt(vf(0.f), dR * dL); vf aR = vabs(dR), aL = vabs(dL);
        vf dR2 = sel(gt(aR, aL + aL), vf(-2.f) * dL, dR), dL2 = sel(gt(aL, aR + aR), vf(-2.f) * dR, dL);
        dR2 = andv(ok, dR2); dL2 = andv(ok, dL2);
        vf cc = vabs(cour);
        return mass * (a + dR2 - vf(0.5f) * cc * (dR2 - dL2 + (vf(3.f) - vf(2.f) * cc) * (dL2 + dR2)));
    }
    // Mass left in a cell after the sweeps already done (Easter 1993): keeps a constant exactly constant.
    void sweep(int dir, bool xDone, bool zDone) {
        const int nx = g.nx, ny = g.ny, nz = g.nz; const ptrdiff_t sy = g.sx, sz = g.sx * g.sy;
        const float hx = dt / g.dx, hz = dt / g.dz;
        const float *U = u1.p(), *V = v1.p(), *W = w1.p();
        // row of fictitious densities for cells i = -1 .. nx (loads at o + i)
        auto rhoRow = [&](float* o, size_t at, int k, int i0, int i1) {
            const float r = b.rho[k];
            for (int i = i0; i < i1; ++i) {
                float x = r;
                if (dir != 0 && xDone) x -= hx * r * (U[at + i + 1] - U[at + i]);
                if (dir != 2 && zDone) x -= hz * (b.rhow[k + 1] * W[at + i + sz] - b.rhow[k] * W[at + i]);
                if (dir != 1 && (dir == 0 ? !xFirst : xFirst)) x -= hx * r * (V[at + i + sy] - V[at + i]);
                o[i] = x;
            }
        };
        if (dir == 0) {
#pragma omp parallel
            {
                vector<float> B1(nx + 32), F(nx + 32); float *ro = B1.data() + 8, *f = F.data() + 8;
#pragma omp for schedule(dynamic, 2)
                for (int k = 0; k < nz; ++k)
                    for (int j = 0; j < ny; ++j) {
                        const size_t o = g.at(0, j, k); const float r = b.rho[k];
                        rhoRow(ro, o, k, -1, nx + 1);
                        for (int n = 0; n < NS; ++n) {
                            if (!live[n]) continue;
                            float* q = s[n].p() + o;
                            for (int i = 0; i < G; ++i) { q[-1 - i] = q[nx - 1 - i]; q[nx + i] = q[i]; }
                            for (int i = 0; i < nx + 1; i += VW) {
                                vf m = vf(hx * r) * vf::load(U + o + i), ru = sel(gt(m, vf(0.f)), vf::load(ro + i - 1), vf::load(ro + i));
                                ppm(q + i, 1, m, m / ru).store(f + i);
                            }
                            for (int i = 0; i < nx; i += VW) {
                                vf r0 = vf::load(ro + i), r1 = r0 - vf(hx * r) * (vf::load(U + o + i + 1) - vf::load(U + o + i));
                                ((vf::load(q + i) * r0 - (vf::load(f + i + 1) - vf::load(f + i))) / r1).store(q + i);
                            }
                        }
                    }
            }
        } else if (dir == 1) {
#pragma omp parallel
            {
                const int row = nx + 8; vector<float> F(size_t(row) * (ny + 1)), R(size_t(row) * (ny + 2));
#pragma omp for schedule(dynamic, 2)
                for (int k = 0; k < nz; ++k) {
                    const float r = b.rho[k];
                    for (int j = -1; j <= ny; ++j) rhoRow(&R[size_t(row) * (j + 1)], g.at(0, j, k), k, 0, nx);
                    for (int n = 0; n < NS; ++n) {
                        if (!live[n]) continue;
                        float* q = s[n].p();
                        for (int m = 0; m < G; ++m) { memcpy(q + g.at(0, -1 - m, k), q + g.at(0, ny - 1 - m, k), 4 * nx); memcpy(q + g.at(0, ny + m, k), q + g.at(0, m, k), 4 * nx); }
                        for (int j = 0; j <= ny; ++j) {
                            const size_t o = g.at(0, j, k); float *f = &F[size_t(row) * j], *ro = &R[size_t(row) * (j + 1)];
                            for (int i = 0; i < nx; i += VW) {
                                vf m = vf(hx * r) * vf::load(V + o + i), ru = sel(gt(m, vf(0.f)), vf::load(ro + i - row), vf::load(ro + i));
                                ppm(q + o + i, sy, m, m / ru).store(f + i);
                            }
                        }
                        for (int j = 0; j < ny; ++j) {
                            const size_t o = g.at(0, j, k); float *f = &F[size_t(row) * j], *ro = &R[size_t(row) * (j + 1)];
                            for (int i = 0; i < nx; i += VW) {
                                vf r0 = vf::load(ro + i), r1 = r0 - vf(hx * r) * (vf::load(V + o + i + sy) - vf::load(V + o + i));
                                ((vf::load(q + o + i) * r0 - (vf::load(f + i + row) - vf::load(f + i))) / r1).store(q + o + i);
                            }
                        }
                    }
                }
            }
        } else {
            double rain = 0;
#pragma omp parallel reduction(+ : rain)
            {
                const int row = nx + 8; vector<float> F(size_t(row) * (nz + 1)), R(size_t(row) * (nz + 2)), Vt(size_t(row) * (nz + 1));
#pragma omp for schedule(dynamic, 2)
                for (int j = 0; j < ny; ++j) {
                    for (int k = 0; k < nz; ++k) rhoRow(&R[size_t(row) * (k + 1)], g.at(0, j, k), k, 0, nx);
                    memcpy(&R[0], &R[row], 4 * row); memcpy(&R[size_t(row) * (nz + 1)], &R[size_t(row) * nz], 4 * row);
                    for (int n = 0; n < NS; ++n) {
                        if (!live[n]) continue;
                        float* q = s[n].p();
                        for (int m = 0; m < G; ++m) { memcpy(q + g.at(0, j, -1 - m), q + g.at(0, j, 0), 4 * nx); memcpy(q + g.at(0, j, nz + m), q + g.at(0, j, nz - 1), 4 * nx); }
                        const bool falls = n == QR || n == QG || n == QI;
                        if (falls) fallSpeed(n, j, Vt.data(), row);
                        for (int k = 0; k <= nz; ++k) {
                            const size_t o = g.at(0, j, k); float *f = &F[size_t(row) * k], *ro = &R[size_t(row) * (k + 1)];
                            if (k == nz) { memset(f, 0, 4 * row); continue; }
                            if (k == 0) {
                                if (!falls) memset(f, 0, 4 * row);
                                else for (int i = 0; i < nx; ++i) { f[i] = -std::min(hz * b.rhow[0] * Vt[i], 0.9f * ro[i]) * q[o + i]; rain -= f[i]; }
                                continue;
                            }
                            const vf hr(hz * b.rhow[k]);
                            for (int i = 0; i < nx; i += VW) {
                                vf wv = vf::load(W + o + i);
                                if (falls) wv = wv - vf::load(&Vt[size_t(row) * k + i]);
                                vf m = hr * wv, ru = sel(gt(m, vf(0.f)), vf::load(ro + i - row), vf::load(ro + i));
                                ppm(q + o + i, sz, m, vmin(vabs(m / ru), vf(1.f))).store(f + i);
                            }
                        }
                        for (int k = 0; k < nz; ++k) {
                            const size_t o = g.at(0, j, k); float *f = &F[size_t(row) * k], *ro = &R[size_t(row) * (k + 1)];
                            for (int i = 0; i < nx; i += VW) {
                                vf r0 = vf::load(ro + i), r1 = r0 - vf(hz) * (vf(b.rhow[k + 1]) * vf::load(W + o + i + sz) - vf(b.rhow[k]) * vf::load(W + o + i));
                                ((vf::load(q + o + i) * r0 - (vf::load(f + i + row) - vf::load(f + i))) / r1).store(q + o + i);
                            }
                        }
                    }
                }
            }
            precip += rain * double(g.dx) * g.dx * g.dz;
        }
    }
    bool live[NS] = {true, true, true, true, true, true}; bool xFirst = true;
    void fallSpeed(int n, int j, float* Vt, int row) {  // at the lower face of layer k, from the content above it
        const float cap = 0.85f * g.dz / dt;
        for (int k = 0; k < g.nz; ++k) {
            const float* q = s[n].p() + g.at(0, j, k); float* o = Vt + size_t(row) * k; const float r = b.rho[k], fr = sqrtf(b.rho[0] / r);
            for (int i = 0; i < g.nx; ++i) {
                float x = q[i] * r, V = 0;
                if (x > 1e-8f) {
                    if (n == QR) V = 14.34f * powf(x, 0.1346f) * fr;          // Klemp and Wilhelmson 1978
                    else if (n == QG) V = 9.0f * powf(x, 0.12f) * fr;          // between snow and graupel
                    else V = 3.29f * powf(x, 0.16f);                           // Heymsfield and Donner 1990
                }
                o[i] = std::min(V, cap);
            }
        }
    }
    void scalars() {
        if (xFirst) { sweep(0, false, false); sweep(1, true, false); sweep(2, true, false); }
        else { sweep(2, false, false); sweep(1, false, true); sweep(0, false, true); }
    }
    // ------------------------------------------------------------ unresolved mixing (Smagorinsky and Lilly)
    // K = (smag * cell)^2 * |deformation| * sqrt(1 - Ri / Pr): stops cumulus and shear layers from collapsing to one cell.
    // Velocities are mixed before the last pressure solve, so that what carries the scalars stays free of divergence.
    void mixing(bool velocities) {
        if (smag <= 0) return;
        if (velocities) {
        float* K = u2.p(); const size_t X = 1, Y = g.sx, Z = g.sx * g.sy; const float rd = 1 / g.dx, rz = 1 / g.dz, l2 = smag * smag * powf(g.dx * g.dx * g.dz, 2.f / 3), kMax = 0.1f * g.dx * g.dx / dt;
#pragma omp parallel for schedule(dynamic, 2)
        for (int k = 0; k < g.nz; ++k) {
            const int kp = std::min(k + 1, g.nz - 1), km = std::max(k - 1, 0); const float iz = 1 / ((kp - km) * g.dz), gt0 = kG / b.th[k];
            for (int j = 0; j < g.ny; ++j) {
                const size_t o = g.at(0, j, k); const float *U = u.p() + o, *V = v.p() + o, *W = w.p() + o, *T = s[TH].p() + o, *C = s[QC].p() + o, *I = s[QI].p() + o; float* q = K + o;
                const ptrdiff_t up = (kp - k) * ptrdiff_t(Z), dn = (km - k) * ptrdiff_t(Z);
                for (int i = 0; i < g.nx; ++i) {
                    float ux = (U[i + 1] - U[i]) * rd, vy = (V[i + Y] - V[i]) * rd, wz = (W[i + Z] - W[i]) * rz;
                    float uy = (U[i + Y] + U[i + 1 + Y] - U[i - Y] - U[i + 1 - Y]) * 0.25f * rd, vx = (V[i + 1] + V[i + 1 + Y] - V[i - 1] - V[i - 1 + Y]) * 0.25f * rd;
                    float uz = (U[i + up] + U[i + 1 + up] - U[i + dn] - U[i + 1 + dn]) * 0.5f * iz, wx = (W[i + 1] + W[i + 1 + Z] - W[i - 1] - W[i - 1 + Z]) * 0.25f * rd;
                    float vz = (V[i + up] + V[i + Y + up] - V[i + dn] - V[i + Y + dn]) * 0.5f * iz, wy = (W[i + Y] + W[i + Y + Z] - W[i - Y] - W[i - Y + Z]) * 0.25f * rd;
                    float S2 = 2 * (ux * ux + vy * vy + wz * wz) + (uy + vx) * (uy + vx) + (uz + wx) * (uz + wx) + (vz + wy) * (vz + wy);
                    float N2 = C[i] + I[i] > 1e-6f ? 0 : gt0 * (T[i + up] - T[i + dn]) * iz;  // cloudy air mixes as if neutral
                    q[i] = std::min(kMax, l2 * sqrtf(std::max(0.f, S2 - 3 * N2)));
                }
            }
        }
        ghost(u2);
        }
        const size_t X = 1, Y = g.sx, Z = g.sx * g.sy; const float rd = 1 / g.dx, rz = 1 / g.dz;
        auto apply = [&](Field& F, ptrdiff_t so, float fac, const vector<float>* base) {
            float* o = v2.p(); const float* f = F.p(); const float *Kp = u2.p();
#pragma omp parallel for schedule(dynamic, 2)
            for (int k = 0; k < g.nz; ++k) {
                const bool face = so == ptrdiff_t(Z);
                const float r = face ? b.rhow[k] : b.rho[k], rl = face ? (k ? b.rho[k - 1] : 0) : b.rhow[k] * (k > 0), rh = face ? b.rho[k] : b.rhow[k + 1] * (k + 1 < g.nz);
                const vf c(0.25f * fac * dt * rd * rd), cl(0.25f * fac * dt * rz * rz * rl / r), ch(0.25f * fac * dt * rz * rz * rh / r);
                const vf bl(base && k > 0 ? (*base)[k] - (*base)[k - 1] : 0.f), bh(base && k + 1 < g.nz ? (*base)[k + 1] - (*base)[k] : 0.f);
                for (int j = 0; j < g.ny; ++j) {
                    const size_t a = g.at(0, j, k);
                    for (int i = 0; i < g.nx; i += VW) {
                        const float *p = f + a + i, *q = Kp + a + i;
                        auto kk = [&](ptrdiff_t s) { return vf::load(q + s) + vf::load(q + s - so); };
                        vf f0 = vf::load(p), k0 = kk(0);
                        auto fl = [&](ptrdiff_t s) { return (k0 + kk(s)) * (vf::load(p + s) - f0); };
                        vf d = c * (fl(X) + fl(-ptrdiff_t(X)) + fl(Y) + fl(-ptrdiff_t(Y))) + ch * (k0 + kk(Z)) * (vf::load(p + Z) - f0 - bh) + cl * (k0 + kk(-ptrdiff_t(Z))) * (vf::load(p - Z) - f0 + bl);
                        (f0 + d).store(o + a + i);
                    }
                }
            }
            if (so == ptrdiff_t(Z)) for (int k : {0, g.nz}) memset(o + g.at(-G, -G, k), 0, 4 * Z);
            std::swap(F, v2);
        };
        if (velocities) { velGhost(u1, v1, w1); apply(u1, X, 1, nullptr); apply(v1, Y, 1, nullptr); apply(w1, Z, 1, nullptr); return; }
        for (int n = 0; n < QR; ++n) ghost(s[n]);
        const float pr = c.num("smag_heat", 2);
        apply(s[TH], 0, pr, &b.th); apply(s[QV], 0, pr, &b.qv); apply(s[QC], 0, pr, nullptr); apply(s[QI], 0, pr, nullptr);
    }
    // ------------------------------------------------------------ phase changes
    void micro() {
        if (!moist) return;
        const float h = dt;
#pragma omp parallel for schedule(dynamic, 2)
        for (int k = 0; k < g.nz; ++k) {
            const float pi = b.pi[k], p = b.p[k], r = b.rho[k], lv = kLv / (kCp * pi), ls = kLs / (kCp * pi), lf = kLf / (kCp * pi);
            const float Dv = 2.2e-5f * powf(b.T[k] / 273.f, 1.94f) * 1.0e5f / p, mi = 4.18879f * 700.f * iceR * iceR * iceR;
            const float qsFar = std::min(qsatW(b.T[k] - 6.f, p), 1.f);
            for (int j = 0; j < g.ny; ++j) {
                const size_t o = g.at(0, j, k);
                float *th = s[TH].p() + o, *qv = s[QV].p() + o, *qc = s[QC].p() + o, *qi = s[QI].p() + o, *qr = s[QR].p() + o, *qg = s[QG].p() + o;
                for (int i = 0; i < g.nx; ++i) {
                    float c = std::max(qc[i], 0.f), e = std::max(qi[i], 0.f), a = std::max(qr[i], 0.f), f = std::max(qg[i], 0.f), v = qv[i], t = th[i];
                    if (c + e + a + f < 1e-9f) {
                        v += c + e + a + f; c = e = a = f = 0;
                        if (v < 0.9f * qsFar && fabsf(t - b.th[k]) < 5.f) { qv[i] = v; qc[i] = qi[i] = qr[i] = qg[i] = 0; continue; }
                    }
                    float T = t * pi, Tc = T - 273.15f;
                    // rain formation and growth
                    if (c > 0) {
                        float d = 1e-3f * std::max(0.f, c - qcAuto) * h; 
                        if (a > 1e-8f) d += 2.2f * c * powf(a, 0.875f) * h;
                        d = std::min(d, c); c -= d; a += d;
                        if (f > 1e-8f && Tc < 0) { d = std::min(c, 2.2f * c * powf(f, 0.875f) * h); c -= d; f += d; t += lf * d; }
                    }
                    if (ice) {
                        if (e > 0) {
                            float d = 1e-3f * expf(0.025f * std::min(Tc, 0.f)) * std::max(0.f, e - qiAuto) * h;
                            if (f > 1e-8f) d += 0.4f * e * powf(f, 0.875f) * h;
                            d = std::min(d, e); e -= d; f += d;
                        }
                        if (c > 0 && Tc < freezeTop) {
                            float x = std::clamp((freezeTop - Tc) / (freezeTop - freezeAll), 0.f, 1.f);
                            float d = x >= 1 ? c : c * std::min(1.f, x * x * h / 60.f);
                            c -= d; e += d; t += lf * d;
                        }
                        if (a > 0 && Tc < -4) { float d = a * std::min(1.f, h * (-4 - Tc) / 600.f); a -= d; f += d; t += lf * d; }
                        if (Tc > 0) {
                            float d = e; e = 0; c += d; t -= lf * d;
                            d = std::min(f * std::min(1.f, h * Tc / 600.f), Tc / (lf * pi)); d = std::max(d, 0.f); f -= d; a += d; t -= lf * d;
                        }
                        T = t * pi;
                        if (e + f > 0 && T < 273.15f) {
                            float qs = qsatI(T, p), gm = 1 + kLs * kLs * qs / (kCp * kRv * T * T);
                            // crystals of one mean mass: thin cloud holds few of them and answers slowly, so edges fray instead of vanishing
                            float n = r * e / mi, rate = 12.566f * Dv * n * iceR;
                            float d = (v - qs) / gm * (1 - expf(-rate * h));
                            d = d < 0 ? std::max(d, -e) : d;
                            e += d; v -= d; t += ls * d;
                            if (f > 1e-9f && v < qs) {  // falling ice sublimates like rain evaporates
                                float x = r * f, d2 = h * (1 - v / qs) * (1.6f + 30.39f * powf(x, 0.2046f)) * powf(x, 0.525f) / ((2.03e4f + 9.584e6f / (qs * p)) * r);
                                d2 = std::min({d2, f, (qs - v) / gm}); f -= d2; v += d2; t -= ls * d2;
                            }
                        }
                    }
                    // cloud water <-> vapour: instantaneous
                    T = t * pi;
                    float qs = qsatW(T, p);
                    if (c > 0 || v > qs) {
                        for (int it = 0; it < 2; ++it) {
                            float d = (v - qs) / (1 + kLv * kLv * qs / (kCp * kRv * T * T));
                            d = std::max(d, -c); v -= d; c += d; t += lv * d;
                            T = t * pi; qs = qsatW(T, p);
                        }
                    }
                    if (a > 1e-9f && v < qs) {
                        float x = r * a, d = h * (1 - v / qs) * (1.6f + 30.39f * powf(x, 0.2046f)) * powf(x, 0.525f) / ((2.03e4f + 9.584e6f / (qs * p)) * r);
                        d = std::min({d, a, (qs - v) / (1 + kLv * kLv * qs / (kCp * kRv * T * T))}); a -= d; v += d; t -= lv * d;
                    }
                    th[i] = t; qv[i] = v; qc[i] = c; qi[i] = e; qr[i] = a; qg[i] = f;
                }
            }
        }
    }
    // ------------------------------------------------------------ forcing: heated ground, cloud-top cooling, sponges, drag
    void forcing() {
        const int nx = g.nx, ny = g.ny, nz = g.nz; const float h = dt;
        noiseT += h; if (noiseT > c.num("heat_period", 300)) { noiseT = 0; noiseA.swap(noiseB); noiseB = noisePlane(); }
        const float mix = noiseT / c.num("heat_period", 300), hd = c.num("heat_depth", 150), gust = c.num("heat_noise", 0.6f), grain = c.num("heat_grain", 1), H0 = c.num("ground_heat", 0), L0 = c.num("ground_vapour", 0), tOff = c.num("ground_until", 1e9f);
        double added = 0;
        const int kh = std::min(nz, int(5 * hd / g.dz) + 1);
        vector<float> prof(kh); float sum = 0; for (int k = 0; k < kh; ++k) { prof[k] = expf(-b.z[k] / hd); sum += prof[k] * g.dz; } for (auto& x : prof) x /= sum;
#pragma omp parallel for reduction(+ : added)
        for (int j = 0; j < ny; ++j)
            for (int i = 0; i < nx; ++i) {
                float H = t < tOff ? H0 : 0, L = t < tOff ? L0 : 0; const float X = (i + .5f) * g.dx, Y = (j + .5f) * g.dx;
                for (auto& q : heat) {
                    float ramp = std::min(std::clamp(float(t - q.t0) / std::max(1.f, q.ramp), 0.f, 1.f), std::clamp(float(q.t1 - t) / std::max(1.f, q.ramp), 0.f, 1.f));
                    if (ramp <= 0) continue;
                    float ax = (X - q.x - q.drift * float(t)) / q.rx, ay = (Y - q.y) / q.ry, w = ramp * expf(-(ax * ax + ay * ay)); H += q.H * w; L += q.LE * w;
                }
                if (H == 0 && L == 0) continue;
                float nn = std::max(0.f, 1 + gust * ((1 - mix) * noise(noiseA, X / (nx * g.dx), Y / (ny * g.dx)) + mix * noise(noiseB, X / (nx * g.dx), Y / (ny * g.dx))));
                H *= nn; L *= nn;
                uint32_t hsh = uint32_t(i) * 73856093u ^ uint32_t(j) * 19349663u ^ uint32_t(steps) * 83492791u; hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
                H *= 1 + grain * (float(hsh & 0xffff) / 32768 - 1);  // cell by cell: trips turbulence in the rising air
                for (int k = 0; k < kh; ++k) { size_t o = g.at(i, j, k); s[TH].p()[o] += h * H * prof[k] / (b.rho[k] * kCp * b.pi[k]); float d = h * L * prof[k] / (b.rho[k] * kLv); s[QV].p()[o] += d; added += double(d) * b.rho[k]; }
            }
        evapIn += added * double(g.dx) * g.dx * g.dz;
        if (radCool > 0) {  // long-wave: F = F0 exp(-tau above): cools the anvil's skin, and warms its base half as much
#pragma omp parallel for
            for (int j = 0; j < ny; ++j) {
                vector<float> up(nx, 0.f), dn(nx, 0.f);
                auto tauOf = [&](size_t o, int k) { return g.dz * b.rho[k] * 0.5f * (150 * s[QC].p()[o] + 41 * s[QI].p()[o]); };
                for (int k = nz - 1; k >= 0; --k) for (int i = 0; i < nx; ++i) { size_t o = g.at(i, j, k); float ta = tauOf(o, k); if (ta > 1e-5f) { s[TH].p()[o] -= h * radCool * (expf(-up[i]) - expf(-up[i] - ta)) / (b.rho[k] * kCp * b.pi[k] * g.dz); up[i] += ta; } }
                for (int k = 0; k < nz; ++k) for (int i = 0; i < nx; ++i) { size_t o = g.at(i, j, k); float ta = tauOf(o, k); if (ta > 1e-5f) { s[TH].p()[o] += h * 0.5f * radCool * (expf(-dn[i]) - expf(-dn[i] - ta)) / (b.rho[k] * kCp * b.pi[k] * g.dz); dn[i] += ta; } }
            }
        }
        // `feed_end t0 tau z f`: from t0 the storm runs into drier air: below z the vapour sinks to the fraction f of the sounding's (a supercell ends no other way).
        for (auto& r : c.rows("feed_end")) if (r.size() >= 4 && t > r[0]) {
            const float e = std::min(0.5f, h / r[1]); double lost = 0;
#pragma omp parallel for reduction(+ : lost)
            for (int k = 0; k < nz; ++k) {
                const float m = e * std::clamp((r[2] - b.z[k]) / (0.4f * r[2]), 0.f, 1.f), q1 = r[3] * b.qv[k]; if (m <= 0) continue;
                float* q = s[QV].p();
                for (int j = 0; j < ny; ++j) { const size_t o = g.at(0, j, k); for (int i = 0; i < nx; ++i) { float d = m * std::min(0.f, q1 - q[o + i]); q[o + i] += d; lost += double(d) * b.rho[k]; } }
            }
            evapIn += lost * double(g.dx) * g.dx * g.dz;
        }
        const float top = nz * g.dz;
#pragma omp parallel for
        for (int k = 0; k < nz; ++k) {
            float a = b.z[k] > sponge0 ? powf(sinf(1.5708f * (b.z[k] - sponge0) / (top - sponge0)), 2) * h / spongeTau : 0;
            for (int j = 0; j < ny; ++j) {
                const size_t o = g.at(0, j, k);
                for (int i = 0; i < nx; ++i) {
                    float e = a;
                    if (edge > 0) {
                        float X = std::min(i + .5f, nx - i - .5f) * g.dx, Y = std::min(j + .5f, ny - j - .5f) * g.dx, D = 1e9f;
                        if (edgeX) D = std::min(D, X); if (edgeY) D = std::min(D, Y);
                        if (D < edge) { float x = 1 - D / edge; e = std::max(e, x * x * h / edgeTau); }
                    }
                    if (e > 0) {
                        e = e / (1 + e);
                        u.p()[o + i] += e * (b.u[k] - u.p()[o + i]); v.p()[o + i] += e * (b.v[k] - v.p()[o + i]); w.p()[o + i] *= 1 - e;
                        s[TH].p()[o + i] += e * (b.th[k] - s[TH].p()[o + i]); s[QV].p()[o + i] += e * (b.qv[k] - s[QV].p()[o + i]);
                        for (int n = QC; n < NS; ++n) s[n].p()[o + i] *= 1 - e;
                    }
                    if (k == 0 && drag > 0) { float ug = u.p()[o + i] + umove, vg = v.p()[o + i] + vmove, d = std::min(0.5f, drag * sqrtf(ug * ug + vg * vg) * h / g.dz); u.p()[o + i] -= d * ug; v.p()[o + i] -= d * vg; }
                }
            }
        }
    }
    // ------------------------------------------------------------ one step
    void step() {
        Timer T;
        float cm = 0, cs = 0;
#pragma omp parallel
        {
            float a = 0, q = 0;
#pragma omp for
            for (int k = 0; k < g.nz; ++k) for (int j = 0; j < g.ny; ++j) { const size_t o = g.at(0, j, k); for (int i = 0; i < g.nx; ++i) { float x = fabsf(u.p()[o + i]) / g.dx, y = fabsf(v.p()[o + i]) / g.dx, z = fabsf(w.p()[o + i]) / g.dz; a = std::max(a, std::max(x, std::max(y, z))); q = std::max(q, x + y + z); } }
#pragma omp critical
            { cm = std::max(cm, a); cs = std::max(cs, q); }
        }
        float want = std::min({dtMax, cfl * 0.95f / std::max(cm, 1e-6f), cfl * 1.35f / std::max(cs, 1e-6f)});
        dtFree = dtFree == 0 ? want : std::min(want, dtFree * 1.05f);
        double left = stopAt - t;  // land on frame times without one tiny last step
        dt = left <= dtFree * 1.001 ? float(left) : left < 2 * dtFree ? float(left * 0.5) : dtFree;
        tm[0] += T.lap();
        const float hs[3] = {dt / 3, dt / 2, dt};
        // stages 1 and 2 may use the pressure of the last step (a third of the pressure work); the last stage is always solved
        const bool lag = lagPressure && steps > 3;
        auto press = [&](Field& a, Field& q, Field& e, float h) { if (lag) pushBy(a, q, e, h / dtPhi); else project(a, q, e); };
        momentum(u, v, w, u, v, w, u1, v1, w1, hs[0]); tm[1] += T.lap(); press(u1, v1, w1, hs[0]); tm[2] += T.lap(); velGhost(u1, v1, w1); tm[3] += T.lap();
        momentum(u, v, w, u1, v1, w1, u2, v2, w2, hs[1]); tm[1] += T.lap(); press(u2, v2, w2, hs[1]); tm[2] += T.lap(); velGhost(u2, v2, w2); tm[3] += T.lap();
        momentum(u, v, w, u2, v2, w2, u1, v1, w1, hs[2]); tm[1] += T.lap(); mixing(true); tm[7] += T.lap(); project(u1, v1, w1); dtPhi = dt; tm[2] += T.lap(); velGhost(u1, v1, w1); tm[3] += T.lap();
        std::swap(u, u1); std::swap(v, v1); std::swap(w, w1);
        const size_t N = g.total();  // u1 = mean of old and new: carries the scalars
        for (int m = 0; m < 3; ++m) {
            const float* a = (m == 0 ? u : m == 1 ? v : w).p(); float* o = (m == 0 ? u1 : m == 1 ? v1 : w1).p();
#pragma omp parallel for schedule(static)
            for (int64_t i = 0; i < int64_t(N / VW * VW); i += VW) (vf(0.5f) * (vf::load(a + i) + vf::load(o + i))).store(o + i);
        }
        scalars(); xFirst = !xFirst; tm[4] += T.lap();
        mixing(false); tm[7] += T.lap();
        micro(); tm[5] += T.lap();
        forcing(); makeB(); velGhost(u, v, w); tm[6] += T.lap();
        t += dt; ++steps;
    }
    // ------------------------------------------------------------ restart files: everything the next step depends on
    bool state(const string& path, bool save, double* extra, int nExtra) {
        FILE* f = fopen(path.c_str(), save ? "wb" : "rb"); if (!f) return false;
        bool ok = true;
        auto io = [&](void* p, size_t n) { char* q = (char*)p; while (n && ok) { size_t m = std::min(n, size_t(1) << 28); ok = (save ? fwrite(q, 1, m, f) : fread(q, 1, m, f)) == m; q += m; n -= m; } };
        int id[5] = {0x5354, g.nx, g.ny, g.nz, noiseN}, in[5]; memcpy(in, id, sizeof id); io(in, sizeof in);
        if (memcmp(in, id, sizeof id)) { say("restart file %s is of another grid\n", path.c_str()); fclose(f); return false; }
        io(&t, 8); io(&dt, 4); io(&dtFree, 4); io(&dtPhi, 4); io(&steps, 8); io(&xFirst, 1); io(&precip, 8); io(&evapIn, 8); io(&noiseT, 4); io(noiseA.data(), noiseA.size() * 4); io(noiseB.data(), noiseB.size() * 4); io(&rng, sizeof rng); io(extra, size_t(nExtra) * 8);
        for (Field* a : {&u, &v, &w, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5]}) io(a->p(), g.total() * 4);
        io(phi.data(), phi.size() * 4);
        ok = fclose(f) == 0 && ok;
        return ok;
    }
    // Start from the restart file of a run on cells twice as wide (same domain and case): saves the hour before the first cloud.
    bool refine(const string& path, double* extra, int nExtra) {
        FILE* f = fopen(path.c_str(), "rb"); if (!f) return false;
        const int cx = g.nx / 2, cy = g.ny / 2, cz = g.nz / 2; int in[5];
        if (fread(in, 4, 5, f) != 5 || in[1] != cx || in[2] != cy || in[3] != cz || in[4] != noiseN) { say("%s is not a run with half the cells\n", path.c_str()); fclose(f); return false; }
        auto rd = [&](void* p, size_t n) { if (fread(p, 1, n, f) != n) say("short restart file\n"); };
        rd(&t, 8); rd(&dtFree, 4); rd(&dtPhi, 4); rd(&dtPhi, 4); rd(&steps, 8); rd(&xFirst, 1); rd(&precip, 8); rd(&evapIn, 8); rd(&noiseT, 4); rd(noiseA.data(), noiseA.size() * 4); rd(noiseB.data(), noiseB.size() * 4); rd(&rng, sizeof rng); rd(extra, size_t(nExtra) * 8);
        steps = 0; dtFree = 0;
        const size_t X = cx + 2 * G, Y = cy + 2 * G, Z = cz + 2 * G; vector<float> q(X * Y * Z);
        auto base = [&](const vector<float>& p, float z) { float a = std::clamp(z / g.dz - 0.5f, 0.f, float(g.nz) - 1.001f); int k = int(a); return p[k] + (a - k) * (p[k + 1] - p[k]); };
        Field* all[9] = {&u, &v, &w, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5]};
        for (int n = 0; n < 9; ++n) {
            rd(q.data(), q.size() * 4);
            const vector<float>* b0 = n == 3 ? &b.th : n == 4 ? &b.qv : nullptr;
            const float ox = n == 0 ? 0 : -0.25f, oy = n == 1 ? 0 : -0.25f, oz = n == 2 ? 0 : -0.25f; const int kn = n == 2 ? cz : cz - 1;
#pragma omp parallel for
            for (int k = 0; k < g.nz; ++k) {
                float az = k * 0.5f + oz; int k0 = int(floorf(az)); float rz = az - k0; int k1 = std::clamp(k0 + 1, 0, kn); k0 = std::clamp(k0, 0, kn);
                const float bf = b0 ? (*b0)[k] : 0, c0 = b0 ? base(*b0, (k0 + 0.5f) * 2 * g.dz) : 0, c1 = b0 ? base(*b0, (k1 + 0.5f) * 2 * g.dz) : 0;
                for (int j = 0; j < g.ny; ++j) {
                    float ay = j * 0.5f + oy; int j0 = int(floorf(ay)); float ry = ay - j0; int j1 = (j0 + 1) % cy; j0 = (j0 + cy) % cy;
                    for (int i = 0; i < g.nx; ++i) {
                        float ax = i * 0.5f + ox; int i0 = int(floorf(ax)); float rx = ax - i0; int i1 = (i0 + 1) % cx; i0 = (i0 + cx) % cx;
                        auto L = [&](int jj, int kk) { const float* r = &q[G + X * (size_t(jj + G) + Y * size_t(kk + G))]; return r[i0] + rx * (r[i1] - r[i0]); };
                        float a = L(j0, k0) + ry * (L(j1, k0) - L(j0, k0)) - c0, e = L(j0, k1) + ry * (L(j1, k1) - L(j0, k1)) - c1;
                        all[n]->p()[g.at(i, j, k)] = bf + a + rz * (e - a);
                    }
                }
            }
        }
        fclose(f);
        std::normal_distribution<float> d(0, c.num("noise", 0.1f));
        for (int k = 0; k < g.nz && b.z[k] < 1000; ++k) for (int j = 0; j < g.ny; ++j) for (int i = 0; i < g.nx; ++i) s[TH].p()[g.at(i, j, k)] += d(rng);
        makeB(); fillAll(); project(u, v, w); velGhost(u, v, w);
        return true;
    }
    double stopAt = 1e18; float dtPhi = 1, dtFree = 0; int64_t steps = 0; bool lagPressure = true;
    // Signed water excess, kg/m3: condensate inside cloud, minus the vapour missing to saturation outside. Its zero
    // crossing is the cloud's edge between the cells, where qc alone jumps from nothing to a lot in one cell.
    float excess(size_t o, int k) const {
        float q = s[QC].p()[o] + s[QI].p()[o];
        if (q > 1e-7f) return b.rho[k] * q;
        float T = s[TH].p()[o] * b.pi[k], qs = T > 235.f ? qsatW(T, b.p[k]) : qsatI(T, b.p[k]);
        return b.rho[k] * std::min(0.f, (s[QV].p()[o] - qs) / (1 + kLv * kLv * qs / (kCp * kRv * T * T)));
    }
    double total(int n) const { double m = 0;
#pragma omp parallel for reduction(+ : m)
        for (int k = 0; k < g.nz; ++k) { double q = 0; for (int j = 0; j < g.ny; ++j) { const float* a = s[n].p() + g.at(0, j, k); for (int i = 0; i < g.nx; ++i) q += a[i]; } m += q * b.rho[k]; }
        return m * g.dx * g.dx * g.dz; }
    float maxDiv() { float m = 0;
#pragma omp parallel for
        for (int k = 0; k < g.nz; ++k) { float q = 0; for (int j = 0; j < g.ny; ++j) { size_t o = g.at(0, j, k); for (int i = 0; i < g.nx; ++i) { float d = b.rho[k] * (u.p()[o + i + 1] - u.p()[o + i] + v.p()[o + i + g.sx] - v.p()[o + i]) / g.dx + (b.rhow[k + 1] * w.p()[o + i + g.sx * g.sy] - b.rhow[k] * w.p()[o + i]) / g.dz; q = std::max(q, fabsf(d)); } }
#pragma omp critical
            m = std::max(m, q); }
        return m; }
};
#include "render.h"
#include "output.h"

int main(int argc, char** argv) {
    if (argc < 2) { puts("storm_sim <case file> [key=value,value ...]   (see README.md)"); return 1; }
    // sleep instead of spinning at barriers: with compilers running, spinners take the cores the working threads need
    SetEnvironmentVariableA("KMP_BLOCKTIME", "0"); SetEnvironmentVariableA("OMP_WAIT_POLICY", "passive");
    Sim S; S.c.file(argv[1]);
    for (int i = 2; i < argc; ++i) { string a = argv[i]; for (auto& ch : a) if (ch == '=' || ch == ',') ch = ' '; std::istringstream q(a); string k; q >> k; S.c.kv.erase(k); S.c.line(a); }
    if (S.c.num("low_priority", 0) != 0) SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    omp_set_num_threads(int(S.c.num("threads", 6)));
#pragma omp parallel
    _mm_setcsr(_mm_getcsr() | 0x8040);  // flush denormals: the still air is full of them
    Output out(S);
    S.init();
    out.begin();
    const double t0 = omp_get_wtime(), end = S.c.num("t_end", 3600), dtOut = S.c.num("out_dt", 120), dtLog = S.c.num("log_dt", 60), every = S.c.num("restart_every", 900);
    double x[4] = {S.c.num("out_from", 0), 0, out.water(), 0};  // next frame, next log line, water at the start, frames written
    if (S.c.kv.count("restart")) {
        string p = S.c.str("restart", ""); if (p == "last") p = out.dir + "/restart.bin";
        if (!S.state(p, false, x, 4)) { say("cannot restart from %s\n", p.c_str()); return 1; }
        S.makeB(); S.fillAll();
        if (S.c.num("new_frames", 0) != 0) { x[0] = S.t; x[3] = 0; }  // branch off: another folder with its own frame spacing
        out.nf = int(x[3]); out.tFirst = x[0] - x[3] * dtOut;
        say("restarted at %.1f min\n", S.t / 60);
    }
    if (S.c.kv.count("refine")) {
        if (!S.refine(S.c.str("refine", ""), x, 4)) { say("cannot refine\n"); return 1; }
        x[0] = std::max(double(S.c.num("out_from", 0)), S.t); x[1] = S.t; x[2] = out.water() + S.precip - S.evapIn; x[3] = 0;
        say("refined from %s at %.1f min\n", S.c.str("refine", "").c_str(), S.t / 60);
    }
    double lastSave = t0; int64_t n = 0;
    while (true) {
        if (S.t >= x[1] - 1e-3) { out.log(n, omp_get_wtime() - t0, x[2]); x[1] += dtLog; }
        if (S.t >= x[0] - 1e-3) { out.frame(); x[0] += dtOut; x[3] = out.nf; }
        if (S.t >= end - 1e-3) break;
        if (every > 0 && omp_get_wtime() - lastSave > every) {
            string p = out.dir + "/restart.bin"; std::error_code ec;
            if (S.state(p + ".new", true, x, 4)) fs::rename(p + ".new", p, ec);
            lastSave = omp_get_wtime();
        }
        S.stopAt = std::min({x[0], x[1], end});
        if (S.c.kv.count("save_at") && S.t < S.c.num("save_at", 0)) S.stopAt = std::min(S.stopAt, double(S.c.num("save_at", 0)));
        S.step(); ++n;
        if (S.c.kv.count("save_at") && fabs(S.t - S.c.num("save_at", 0)) < 1e-3) S.state(out.dir + "/branch.bin", true, x, 4);
    }
    double w = omp_get_wtime() - t0;
    say("done: %lld steps in %.0f s, %.1f ns per cell and step. cfl %.0f momentum %.0f pressure %.0f ghosts %.0f scalars %.0f micro %.0f forcing %.0f mixing %.0f s\n", (long long)n, w, w * 1e9 / (double(n) * S.g.nx * S.g.ny * S.g.nz), S.tm[0], S.tm[1], S.tm[2], S.tm[3], S.tm[4], S.tm[5], S.tm[6], S.tm[7]);
    return 0;
}
