// Numbers per frame (metrics.json): sizes, widening, outline roughness, lobe spectrum, texture motion, continuity.
// Everything is read from the grid itself, no camera: cloud = extinction over 1e-3 /m; a column / side view is cloudy
// where its optical depth passes 1.
#include "margin.h"
#include <array>

static const float kCloud = 1e-3f;

struct Map2 { int w = 0, h = 0; std::vector<float> v; void init(int W, int H, float f) { w = W; h = H; v.assign(size_t(W) * H, f); }
    float &at(int x, int y) { return v[size_t(y) * w + x]; } float at(int x, int y) const { return v[size_t(y) * w + x]; } };

// Box-counting dimension of a mask's outline (boxes from 2 cells to 1/6 of its size), equal cell sizes assumed.
static float outlineDim(const Map2 &t, float thr)
{
    std::vector<std::pair<int, int>> e; int x0 = 1 << 30, x1 = -1, y0 = 1 << 30, y1 = -1;
    for (int y = 0; y < t.h; ++y) for (int x = 0; x < t.w; ++x) { bool c = t.at(x, y) > thr; if (!c) continue;
        bool edge = (x + 1 < t.w && t.at(x + 1, y) <= thr) || (x > 0 && t.at(x - 1, y) <= thr) || (y + 1 < t.h && t.at(x, y + 1) <= thr) || (y > 0 && t.at(x, y - 1) <= thr);
        if (edge) { e.push_back({x, y}); x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); } }
    int size = std::max(x1 - x0, y1 - y0); if (int(e.size()) < 40 || size < 24) return 0;
    std::vector<float> lx, ly; for (float b = 2; b <= size / 5.f; b *= 1.5f) { std::vector<uint64_t> k; k.reserve(e.size()); for (auto &p : e) k.push_back(uint64_t((p.first - x0) / b) << 32 | uint32_t((p.second - y0) / b)); std::sort(k.begin(), k.end()); size_t n = std::unique(k.begin(), k.end()) - k.begin(); lx.push_back(-std::log(b)); ly.push_back(std::log(float(n))); }
    if (lx.size() < 3) return 0;
    float mx = 0, my = 0; for (size_t i = 0; i < lx.size(); ++i) { mx += lx[i]; my += ly[i]; } mx /= lx.size(); my /= lx.size(); float a = 0, b = 0; for (size_t i = 0; i < lx.size(); ++i) { a += (lx[i] - mx) * (ly[i] - my); b += (lx[i] - mx) * (lx[i] - mx); } return a / b;
}

// Gaussian blur of a map with holes (NaN = no cloud), normalised.
static Map2 blur(const Map2 &m, float s)
{
    int r = std::max(1, int(3 * s + 0.5f)); std::vector<float> k(r + 1); for (int i = 0; i <= r; ++i) k[i] = std::exp(-0.5f * i * i / (s * s));
    Map2 a, w, b, wb; a.init(m.w, m.h, 0); w.init(m.w, m.h, 0); b.init(m.w, m.h, 0); wb.init(m.w, m.h, 0);
    parallelFor(m.h, 8, [&](int y) { for (int x = 0; x < m.w; ++x) for (int i = -r; i <= r; ++i) { int q = x + i; if (q < 0 || q >= m.w || std::isnan(m.at(q, y))) continue; float g = k[std::abs(i)]; a.at(x, y) += g * m.at(q, y); w.at(x, y) += g; } });
    parallelFor(m.h, 8, [&](int y) { for (int x = 0; x < m.w; ++x) { for (int i = -r; i <= r; ++i) { int q = y + i; if (q < 0 || q >= m.h) continue; float g = k[std::abs(i)]; b.at(x, y) += g * a.at(x, q); wb.at(x, y) += g * w.at(x, q); } b.at(x, y) = wb.at(x, y) > 0 && !std::isnan(m.at(x, y)) ? b.at(x, y) / wb.at(x, y) : NAN; } });
    return b;
}

struct Meas {
    int f; float t, top = 0, base = 0, vol = 0, mass = 0, anvR = 0, anvUp = 0, anvDown = 0, anvArea = 0, towW = 0, dimSide = 0, dimTop = 0;
    float width[8] = {}; float relief[6] = {}; float vz = 0, vx = 0, vConf = 0; int vN = 0; float newLow = 0, newHigh = 0, gone = 0, jump = 0;
    float wSurf = 0, wSurf90 = 0, wHigh = 0; float wMax = 0, flux = 0, lowVol = 0, shA = 0, shTau = 0, edgeUp = 0, edgeDown = 0;   // updraft (m/s; km3/min), cloud at 2.5-4 km (km3), the shield over 9.6 km: area (km2), depth, edge widths (m)
};

// squared Euclidean distance transform along one line (Felzenszwalb), cell size h
void edt1(const float *f, float *d, int n, int st, float h, std::vector<int> &v, std::vector<float> &z)
{
    v.resize(n); z.resize(n + 1); int k = 0; v[0] = 0; z[0] = -1e20f; z[1] = 1e20f; float h2 = h * h;
    for (int q = 1; q < n; ++q) { float s; for (;;) { int p = v[k]; s = ((f[q * st] + h2 * q * q) - (f[p * st] + h2 * p * p)) / (2 * h2 * (q - p)); if (s <= z[k] && k > 0) --k; else break; } ++k; v[k] = q; z[k] = s; z[k + 1] = 1e20f; }
    k = 0; for (int q = 0; q < n; ++q) { while (z[k + 1] < q) ++k; float x = float(q - v[k]); d[q] = h2 * x * x + f[v[k] * st]; }
}
struct Coarse { int nx, ny, nz; float dx, dz; std::vector<float> m; };   // max extinction in b^3 blocks
static Coarse coarse(const StormMeta &m, const Grid &s, int b)
{
    Coarse c; c.nx = (s.nx + b - 1) / b; c.ny = (s.ny + b - 1) / b; c.nz = (s.nz + b - 1) / b; c.dx = m.dx * b; c.dz = m.dz * b; c.m.assign(size_t(c.nx) * c.ny * c.nz, 0);
    parallelFor(c.nz, 1, [&](int K) { for (int z = K * b; z < std::min(s.nz, K * b + b); ++z) for (int y = 0; y < s.ny; ++y) for (int x = 0; x < s.nx; ++x) { float &q = c.m[(size_t(K) * c.ny + y / b) * c.nx + x / b]; q = std::max(q, s.at(x, y, z)); } });
    return c;
}
static std::vector<float> distanceTo(const Coarse &c)
{
    std::vector<float> d(c.m.size()); for (size_t i = 0; i < d.size(); ++i) d[i] = c.m[i] > kCloud ? 0 : 1e12f;
    size_t sy = c.nx, sz = size_t(c.nx) * c.ny;
    parallelFor(c.nz, 1, [&](int z) { std::vector<int> v; std::vector<float> zz, o(std::max(c.nx, c.ny)); for (int y = 0; y < c.ny; ++y) { float *p = &d[z * sz + y * sy]; edt1(p, o.data(), c.nx, 1, c.dx, v, zz); for (int i = 0; i < c.nx; ++i) p[i] = o[i]; } for (int x = 0; x < c.nx; ++x) { float *p = &d[z * sz + x]; edt1(p, o.data(), c.ny, int(sy), c.dx, v, zz); for (int i = 0; i < c.ny; ++i) p[i * sy] = o[i]; } });
    parallelFor(c.ny, 1, [&](int y) { std::vector<int> v; std::vector<float> zz, o(c.nz); for (int x = 0; x < c.nx; ++x) { float *p = &d[y * sy + x]; edt1(p, o.data(), c.nz, int(sz), c.dz, v, zz); for (int i = 0; i < c.nz; ++i) p[i * sz] = o[i]; } });
    return d;
}

int cmdMetrics(const Args &a)
{
    StormMeta m; if (!readMeta(a.pos.at(1), m)) return 1; int every = std::max(1, int(a.f("every", 1)));
    std::vector<Meas> R; Map2 pDepth; Coarse pC; bool have = false; float pT = 0;
    const float cell = std::max(m.dx, m.dz); const float vmax = a.f("vmax", 45);
    for (int fr = int(a.f("from", 0)); fr < std::min(m.nt, int(a.f("to", 1e6))); fr += every) {
        Frame F; if (!loadFrame(m, fr, F)) break; const Grid &S = F.sig; Meas M; M.f = fr; M.t = m.t0 + fr * m.dt;
        std::vector<double> area(m.nz, 0), mass(m.nz, 0); std::vector<std::array<float, 4>> ext(m.nz);
        Map2 col, side, depth; col.init(m.nx, m.ny, 0); side.init(m.nx, m.nz, 0); depth.init(m.nx, m.nz, NAN);
        parallelFor(m.nz, 2, [&](int z) { double n = 0, q = 0; double sx = 0; float x0 = 1e9f, x1 = -1e9f; for (int x = 0; x < m.nx; ++x) { double tau = 0; for (int y = 0; y < m.ny; ++y) { float s = S.at(x, y, z); q += s; if (s > kCloud) { ++n; sx += x; x0 = std::min(x0, x * m.dx); x1 = std::max(x1, x * m.dx); } float dt = s * m.dx; if (tau < 1 && tau + dt >= 1) depth.at(x, z) = (y + float((1 - tau) / std::max(dt, 1e-9f))) * m.dx; tau += dt; } side.at(x, z) = float(tau); } area[z] = n * m.dx * m.dx; mass[z] = q; ext[z] = {x0, x1, n > 0 ? float(sx / n * m.dx) : 0.f, 0}; });
        for (int y = 0; y < m.ny; ++y) for (int x = 0; x < m.nx; ++x) for (int z = 0; z < m.nz; ++z) col.at(x, y) += S.at(x, y, z) * m.dz;
        const float a0 = 4 * m.dx * m.dx; int zt = -1, zb = -1; for (int z = 0; z < m.nz; ++z) if (area[z] > a0) { zt = z; if (zb < 0) zb = z; }
        if (zt < 0) { have = false; R.push_back(M); continue; }
        M.top = (zt + 1) * m.dz; M.base = zb * m.dz; for (int z = 0; z < m.nz; ++z) { M.vol += float(area[z] * m.dz * 1e-9); M.mass += float(mass[z] * 1e-6); }
        for (int i = 0; i < 8; ++i) { int z = int((2000 * (i + 1)) / m.dz - 0.5f); if (z < m.nz) M.width[i] = 2 * std::sqrt(float(area[z]) / 3.14159265f); }
        double aA = 0; int za = -1; for (int z = int(0.7f * zt); z <= zt; ++z) if (area[z] > aA) { aA = area[z]; za = z; }
        double aT = 0; int nT = 0; for (int z = int(0.3f * zt); z < int(0.6f * zt); ++z) { aT += area[z]; ++nT; } M.towW = 2 * std::sqrt(float(aT / std::max(1, nT)) / 3.14159265f);
        M.anvR = std::sqrt(float(aA) / 3.14159265f); M.anvArea = float(aA * 1e-6); { int zm = std::max(zb, int(0.45f * zt)); float ax = ext[zm][2]; if (za >= 0 && ext[za][1] > 0) { M.anvUp = ax - ext[za][0]; M.anvDown = ext[za][1] - ax; } }
        // the cold shield (cloud over 9.6 km, as the satellite's 240 K): its area, depth, and how wide its upwind and downwind edges are
        {
            Map2 sh; sh.init(m.nx, m.ny, 0); int z96 = int(9600 / m.dz); for (int z = z96; z < m.nz; ++z) parallelFor(m.ny, 16, [&](int y) { for (int x = 0; x < m.nx; ++x) sh.at(x, y) += S.at(x, y, z) * m.dz; });
            double n = 0, tS = 0; std::vector<float> up, dn; for (int y = 0; y < m.ny; ++y) { int a = -1, b = -1, A5 = -1, B5 = -1; for (int x = 0; x < m.nx; ++x) { float t = sh.at(x, y); if (t > 1) { ++n; tS += std::min(t, 200.f); if (a < 0) a = x; b = x; } if (t > 8) { if (A5 < 0) A5 = x; B5 = x; } } if (A5 >= 0 && b - a > 6000 / m.dx) { up.push_back((A5 - a) * m.dx); dn.push_back((b - B5) * m.dx); } }
            M.shA = float(n * m.dx * m.dx * 1e-6); M.shTau = n > 0 ? float(tS / n) : 0; auto med = [](std::vector<float> &v) { if (v.empty()) return 0.f; std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); return v[v.size() / 2]; }; M.edgeUp = med(up); M.edgeDown = med(dn);
            for (int z = int(2500 / m.dz); z < m.nz && z * m.dz < 4000; ++z) M.lowVol += float(area[z] * m.dz * 1e-9);
            Grid W; if (m.has("w") && readField(m, "w", fr, W)) { int z5 = int(5000 / m.dz); double fx = 0; for (size_t i = 0; i < W.v.size(); ++i) if (S.v[i] > kCloud) M.wMax = std::max(M.wMax, W.v[i]); for (int y = 0; y < m.ny; ++y) for (int x = 0; x < m.nx; ++x) if (S.at(x, y, z5) > kCloud) fx += std::max(0.f, W.at(x, y, z5)); M.flux = float(fx * m.dx * m.dx * 60 * 1e-9);
                std::vector<float> ws, wh; for (int z = int((M.base + 1000) / m.dz); z < std::min(m.nz, int(0.92f * M.top / m.dz)); ++z) for (int x = 0; x < m.nx; ++x) if (!std::isnan(depth.at(x, z))) ws.push_back(W.at(x, std::min(m.ny - 1, int(depth.at(x, z) / m.dx)), z));      // the air at the visible side
                for (int z = int(4000 / m.dz); z < m.nz; ++z) for (int y = 0; y < m.ny; y += 2) for (int x = 0; x < m.nx; x += 2) if (S.at(x, y, z) > kCloud) wh.push_back(W.at(x, y, z));
                auto pc = [](std::vector<float> &v, float q) { if (v.size() < 20) return 0.f; size_t k = size_t(q * (v.size() - 1)); std::nth_element(v.begin(), v.begin() + k, v.end()); return v[k]; }; M.wSurf = pc(ws, 0.5f); M.wSurf90 = pc(ws, 0.9f); M.wHigh = pc(wh, 0.95f); }
        }
        // side silhouette on square cells
        Map2 sq; float c = std::min(m.dx, m.dz); sq.init(int(m.nx * m.dx / c), int(m.nz * m.dz / c), 0); for (int z = 0; z < sq.h; ++z) for (int x = 0; x < sq.w; ++x) sq.at(x, z) = side.at(std::min(m.nx - 1, int((x + .5f) * c / m.dx)), std::min(m.nz - 1, int((z + .5f) * c / m.dz)));
        M.dimSide = outlineDim(sq, 1); M.dimTop = outlineDim(col, 1);
        // relief spectrum of the visible side: the rms of the depth map's bands (m), 0.4 .. 12.8 km wavelength octaves
        Map2 dq; dq.init(sq.w, sq.h, NAN); for (int z = 0; z < dq.h; ++z) for (int x = 0; x < dq.w; ++x) dq.at(x, z) = depth.at(std::min(m.nx - 1, int((x + .5f) * c / m.dx)), std::min(m.nz - 1, int((z + .5f) * c / m.dz)));
        int zl = int(M.base / c + 1000 / c), zh = std::min(dq.h, int(0.95f * M.top / c));
        std::vector<Map2> B; for (int i = 0; i <= 6; ++i) { float lam = 400.f * (1 << i); float s = lam / (6.2832f * c) * 1.0f; if (s < 0.35f) { B.push_back(dq); continue; } B.push_back(blur(dq, s)); }
        for (int i = 0; i < 6; ++i) { std::vector<float> q; for (int z = zl; z < zh; ++z) for (int x = 0; x < dq.w; ++x) { float d = B[i].at(x, z) - B[i + 1].at(x, z); if (!std::isnan(d)) q.push_back(std::fabs(d)); } if (q.size() > 50) { size_t k = q.size() * 68 / 100; std::nth_element(q.begin(), q.begin() + k, q.end()); M.relief[i] = q[k]; } }   // (the 68th percentile: silhouettes' jumps left out)
        // texture motion between this frame and the last: patches of the 0.6 .. 3 km band, normalised correlation
        Map2 hi = blur(dq, std::max(0.6f, 130.f / c)), lo = blur(dq, 550.f / c); for (size_t i = 0; i < hi.v.size(); ++i) hi.v[i] -= lo.v[i];
        if (have && M.t - pT <= 240 && pDepth.w == hi.w) {
            float dt = M.t - pT; int P = std::max(6, int(1400 / c)), sr = std::max(2, int(40 * dt / c)), sx = std::max(2, int(15 * dt / c)); sr = std::min(sr, 60); std::vector<float> vz, vx;
            std::vector<std::pair<int, int>> pt; for (int z = std::max(P, int((M.base + 1500) / c)); z < std::min(hi.h - P, int(0.85f * M.top / c)); z += P) for (int x = P; x < hi.w - P; x += P) pt.push_back({x, z});
            std::vector<std::array<float, 3>> r(pt.size(), {0, 0, -1});
            parallelFor(int(pt.size()), 2, [&](int k) { int X = pt[k].first, Z = pt[k].second; int st = std::max(1, P / 12);
                auto corr = [&](int ox, int oz) { double sa = 0, sb = 0, sab = 0; int n = 0, tot = 0; for (int j = -P; j <= P; j += st) for (int i = -P; i <= P; i += st) { ++tot; int x2 = X + i - ox, z2 = Z + j - oz; if (x2 < 0 || z2 < 0 || x2 >= hi.w || z2 >= hi.h) continue; float A = hi.at(X + i, Z + j), Bv = pDepth.at(x2, z2); if (std::isnan(A) || std::isnan(Bv) || std::fabs(A) > 450 || std::fabs(Bv) > 450) continue; sa += A * A; sb += Bv * Bv; sab += A * Bv; ++n; } return n > 0.6 * tot && sa > 0 && sb > 0 ? float(sab / std::sqrt(sa * sb)) : -1.f; };
                float best = -1; int bx = 0, bz = 0; for (int oz = -sr; oz <= sr; ++oz) for (int ox = -sx; ox <= sx; ox += std::max(1, sx / 6)) { float q = corr(ox, oz); if (q > best) { best = q; bx = ox; bz = oz; } }
                r[k] = {bx * c / dt, bz * c / dt, std::abs(bz) == sr ? -1.f : best}; });
            for (auto &q : r) if (q[2] > 0.55f) { vx.push_back(q[0]); vz.push_back(q[1]); } M.vN = int(vz.size()); M.vConf = r.empty() ? 0 : float(vz.size()) / r.size();
            if (vz.size() >= 4) { std::nth_element(vz.begin(), vz.begin() + vz.size() / 2, vz.end()); M.vz = vz[vz.size() / 2]; std::nth_element(vx.begin(), vx.begin() + vx.size() / 2, vx.end()); M.vx = vx[vx.size() / 2]; }
        }
        // continuity: cloud now farther than vmax dt from every cloudy cell of the last frame (and the reverse)
        Coarse C = coarse(m, S, 2);
        if (have) { float lim = vmax * (M.t - pT) + 2.f * std::max(C.dx, C.dz); lim *= lim; std::vector<float> d0 = distanceTo(pC), d1 = distanceTo(C); size_t n = 0, nl = 0, nh = 0, n0 = 0, g = 0;
            float far = 0; for (size_t i = 0; i < C.m.size(); ++i) { float z = (i / (size_t(C.nx) * C.ny) + 0.5f) * C.dz; if (C.m[i] > kCloud) { ++n; if (d0[i] > lim) ++(z < 4000 ? nl : nh); if (z >= 4000) far = std::max(far, d0[i]); } if (pC.m[i] > kCloud) { ++n0; if (d1[i] > lim) ++g; } }
            M.newLow = float(nl) / std::max<size_t>(1, n); M.newHigh = float(nh) / std::max<size_t>(1, n); M.gone = float(g) / std::max<size_t>(1, n0); M.jump = std::sqrt(std::min(far, 1e12f)) / (M.t - pT); }
        pC = std::move(C); pDepth = hi; pT = M.t; have = true; R.push_back(M);
        printf("t %6.0f top %5.1f km  tower %4.1f km  anvil R %4.1f km (up %4.1f down %4.1f)  dim side %.2f top %.2f  vz %5.1f (%d)  new %.3f\n", M.t, M.top / 1000, M.towW / 1000, M.anvR / 1000, M.anvUp / 1000, M.anvDown / 1000, M.dimSide, M.dimTop, M.vz, M.vN, M.newHigh); fflush(stdout);
    }
    FILE *f = fopen(a.s("out", "metrics.json").c_str(), "wb"); if (!f) return 1; fprintf(f, "{\"name\":\"%s\",\"dx\":%g,\"dz\":%g,\"cell\":%g,\"frames\":[\n", m.name.c_str(), m.dx, m.dz, cell);
    for (size_t i = 0; i < R.size(); ++i) { auto &M = R[i]; fprintf(f, "{\"f\":%d,\"t\":%g,\"top\":%g,\"base\":%g,\"vol\":%g,\"mass\":%g,\"anvR\":%g,\"anvUp\":%g,\"anvDown\":%g,\"towW\":%g,\"dimSide\":%g,\"dimTop\":%g,\"vz\":%g,\"vx\":%g,\"vN\":%d,\"vConf\":%g,\"newLow\":%g,\"newHigh\":%g,\"gone\":%g,\"wMax\":%g,\"wSurf\":%g,\"wSurf90\":%g,\"wHigh\":%g,\"flux\":%g,\"lowVol\":%g,\"shA\":%g,\"shTau\":%g,\"edgeUp\":%g,\"edgeDown\":%g,\"width\":[", M.f, M.t, M.top, M.base, M.vol, M.mass, M.anvR, M.anvUp, M.anvDown, M.towW, M.dimSide, M.dimTop, M.vz, M.vx, M.vN, M.vConf, M.newLow, M.newHigh, M.gone, M.wMax, M.wSurf, M.wSurf90, M.wHigh, M.flux, M.lowVol, M.shA, M.shTau, M.edgeUp, M.edgeDown);
        for (int k = 0; k < 8; ++k) fprintf(f, "%s%g", k ? "," : "", M.width[k]); fprintf(f, "],\"relief\":["); for (int k = 0; k < 6; ++k) fprintf(f, "%s%g", k ? "," : "", M.relief[k]); fprintf(f, "]}%s\n", i + 1 < R.size() ? "," : ""); }
    fprintf(f, "]}\n"); fclose(f); return 0;
}
