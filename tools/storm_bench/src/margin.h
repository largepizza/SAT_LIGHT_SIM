// A signed margin (m, > 0 inside) from an extinction grid: first-order distance at the cells on the surface, an exact Euclidean
// transform away from them. What the app's atlas stores.
#pragma once
#include "common.h"
void edt1(const float *f, float *d, int n, int st, float h, std::vector<int> &v, std::vector<float> &z);
inline void marginOf(const StormMeta &m, const Grid &s, float thr, Grid &out)
{
    const float BIG = 1e12f; int nx = s.nx, ny = s.ny, nz = s.nz; Grid d; d.init(nx, ny, nz, BIG);
    // (the logarithm of the density: the crossing between two cells is found as well for a cliff as for a slope)
    auto L = [&](int x, int y, int z) { return std::log(std::max(s.atc(x, y, z), 1e-6f) / thr); };
    parallelFor(nz, 1, [&](int z) { for (int y = 0; y < ny; ++y) for (int x = 0; x < nx; ++x) { float a = s.at(x, y, z); bool in = a > thr; bool e = false; static const int D[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}; for (auto &o : D) if ((s.atc(x + o[0], y + o[1], z + o[2]) > thr) != in) { e = true; break; } if (!e) continue;
        float l = L(x, y, z), best = 0; for (int k = 0; k < 6; k += 2) { float h = k < 4 ? m.dx : m.dz, t = 1e9f; for (int q = 0; q < 2; ++q) { auto &o = D[k + q]; float b = L(x + o[0], y + o[1], z + o[2]); if ((b > 0) != in) t = std::min(t, h * std::clamp(l / (l - b), 0.02f, 1.f)); } if (t < 1e8f) best += 1 / (t * t); } d.v[d.idx(x, y, z)] = 1 / best; } });
    size_t sy = nx, sz = size_t(nx) * ny;
    parallelFor(nz, 1, [&](int z) { std::vector<int> v; std::vector<float> zz, o(std::max(nx, ny)); for (int y = 0; y < ny; ++y) { float *p = &d.v[z * sz + y * sy]; edt1(p, o.data(), nx, 1, m.dx, v, zz); std::copy(o.begin(), o.begin() + nx, p); } for (int x = 0; x < nx; ++x) { float *p = &d.v[z * sz + x]; edt1(p, o.data(), ny, int(sy), m.dx, v, zz); for (int i = 0; i < ny; ++i) p[i * sy] = o[i]; } });
    parallelFor(ny, 1, [&](int y) { std::vector<int> v; std::vector<float> zz, o(nz); for (int x = 0; x < nx; ++x) { float *p = &d.v[y * sy + x]; edt1(p, o.data(), nz, int(sz), m.dz, v, zz); for (int i = 0; i < nz; ++i) p[i * sz] = o[i]; } });
    out.init(nx, ny, nz); parallelFor(nz, 2, [&](int z) { size_t a = z * sz; for (size_t i = a; i < a + sz; ++i) out.v[i] = (s.v[i] > thr ? 1.f : -1.f) * std::min(std::sqrt(d.v[i]), 20000.f); });
}
