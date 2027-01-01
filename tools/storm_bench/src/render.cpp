// The bench's picture: a ray march through the grid with precomputed optical depths to the Sun, the sky and the ground.
// Light: single scattering (two-lobe HG) + a diffusion-like multiple-scattering term, 1 / (1 + k tau) along the Sun (a thick
// conservative cloud passes light like that, not like exp(-tau)), + skylight and ground light through the same law.
// Good enough to judge SHAPE; it is not the app's light.
#include "common.h"

// Optical depth from every cell centre toward d, by sweeping slices along d's main axis (O(cells); slightly diffusive).
static void sweep(float dx, float dz, const Grid &s, V3 d, Grid &out)
{
    out.init(s.nx, s.ny, s.nz);
    float c[3] = {d.x / dx, d.y / dx, d.z / dz};           // cells per metre
    int ax = std::fabs(c[2]) >= std::fabs(c[0]) && std::fabs(c[2]) >= std::fabs(c[1]) ? 2 : std::fabs(c[0]) > std::fabs(c[1]) ? 0 : 1;
    int n[3] = {s.nx, s.ny, s.nz}; int a1 = (ax + 1) % 3, a2 = (ax + 2) % 3;
    if (ax == 2) { a1 = 1; a2 = 0; } else if (ax == 1) { a1 = 2; a2 = 0; } else { a1 = 2; a2 = 1; }
    float step = 1.f / std::fabs(c[ax]), o1 = c[a1] * step, o2 = c[a2] * step;
    int dir = c[ax] > 0 ? 1 : -1, N = n[ax];
    size_t st[3] = {1, size_t(s.nx), size_t(s.nx) * s.ny};
    for (int k = 1; k < N; ++k) {
        int cur = dir > 0 ? N - 1 - k : k, prev = cur + dir;
        for (int j = 0; j < n[a1]; ++j) {
            for (int i = 0; i < n[a2]; ++i) {
                size_t me = cur * st[ax] + j * st[a1] + i * st[a2];
                float fj = j + o1, fi = i + o2; if (fj < 0 || fi < 0 || fj > n[a1] - 1.001f || fi > n[a2] - 1.001f) { out.v[me] = 0.5f * step * s.v[me]; continue; }
                int J = int(fj), I = int(fi); float b = fj - J, a = fi - I;
                size_t p = prev * st[ax] + J * st[a1] + I * st[a2];
                auto bl = [&](const std::vector<float> &v) { return mix(mix(v[p], v[p + st[a2]], a), mix(v[p + st[a1]], v[p + st[a1] + st[a2]], a), b); };
                out.v[me] = bl(out.v) + 0.5f * step * (s.v[me] + bl(s.v));
            }
        }
    }
}

void lightVolumes(const StormMeta &m, const Frame &f, const RenderOpts &o, Lit &l)
{
    l.m = &m; l.f = &f;
    float az = o.sunAz * 3.14159265f / 180, el = o.sunEl * 3.14159265f / 180;
    l.sunDir = {std::cos(el) * std::cos(az), std::cos(el) * std::sin(az), std::sin(el)};
    // the sky's and the ground's light vary slowly: at half the resolution (an eighth of the work, nine directions)
    Grid hs; hs.init((f.sig.nx + 1) / 2, (f.sig.ny + 1) / 2, (f.sig.nz + 1) / 2);
    parallelFor(hs.nz, 1, [&](int k) { for (int j = 0; j < hs.ny; ++j) for (int i = 0; i < hs.nx; ++i) { float a = 0; for (int q = 0; q < 8; ++q) a += f.sig.atc(2 * i + (q & 1), 2 * j + (q >> 1 & 1), 2 * k + (q >> 2)); hs.v[hs.idx(i, j, k)] = a / 8; } });
    // Every direction is one job on one thread: no waiting for each other at every slice (that starves on a busy machine).
    // skylight: mean transmission over five directions; ground light: straight down + slants
    static const V3 D[9] = {{0, 0, 1}, {1, 0.3f, 0.6f}, {-1, -0.3f, 0.6f}, {-0.3f, 1, 0.6f}, {0.3f, -1, 0.6f}, {0.2f, 0.1f, -1}, {1, 0.2f, -0.5f}, {-0.5f, 1, -0.5f}, {-0.5f, -1, -0.5f}};
    std::vector<Grid> t(9);
    parallelFor(10, 1, [&](int i) { if (i == 0) sweep(m.dx, m.dz, f.sig, l.sunDir, l.sun); else sweep(2 * m.dx, 2 * m.dz, hs, norm(D[i - 1]), t[i - 1]); });
    l.sky.init(hs.nx, hs.ny, hs.nz); l.gnd.init(hs.nx, hs.ny, hs.nz);
    parallelFor(hs.nz, 4, [&](int k) { size_t a = hs.idx(0, 0, k), b = a + size_t(hs.nx) * hs.ny; for (size_t i = a; i < b; ++i) { float u = 0, d = 0; for (int q = 0; q < 5; ++q) u += 0.2f / (1 + 0.12f * t[q].v[i]); for (int q = 5; q < 9; ++q) d += 0.25f / (1 + 0.12f * t[q].v[i]); l.sky.v[i] = u; l.gnd.v[i] = d; } });
    // occupancy in 8^3 blocks (max extinction, one cell of margin for the trilinear read)
    int B = 8; l.occ.init((f.sig.nx + B - 1) / B, (f.sig.ny + B - 1) / B, (f.sig.nz + B - 1) / B);
    parallelFor(l.occ.nz, 1, [&](int K) { for (int J = 0; J < l.occ.ny; ++J) for (int I = 0; I < l.occ.nx; ++I) {
        float mx = 0;
        for (int k = K * B - 2; k <= K * B + B + 1; ++k) for (int j = J * B - 2; j <= J * B + B + 1; ++j) for (int i = I * B - 2; i <= I * B + B + 1; ++i) {
            if (i < 0 || j < 0 || k < 0 || i >= f.sig.nx || j >= f.sig.ny || k >= f.sig.nz) continue;
            size_t q = f.sig.idx(i, j, k); mx = std::max(mx, f.sig.v[q] + (f.rain.v.empty() ? 0 : f.rain.v[q])); }
        l.occ.v[l.occ.idx(I, J, K)] = mx; } });
}

static float hg(float mu, float g) { float d = 1 + g * g - 2 * g * mu; return (1 - g * g) / (12.5663706f * d * std::sqrt(d)); }

void renderView(const Lit &l, const RenderOpts &o, const Extent &e, int view, Image &im)
{
    const StormMeta &m = *l.m; const Grid &S = l.f->sig; const Grid &R = l.f->rain;
    const int H = view == 2 && o.ho > 0 ? o.ho : o.h; im.init(o.w, H);
    // the volume's box in world metres (origin: the domain's corner at the ground)
    V3 lo{0, 0, 0}, hi{m.nx * m.dx, m.ny * m.dx, m.nz * m.dz};
    float halfW = e.half * 1.12f, top = e.top; float ecx = e.cx, ecy = e.cy; const bool close = view == 3; if (close) { view = 0; halfW = 1; ecx = e.tx; ecy = e.ty; }
    V3 eye, fwd, right, up; float tanH; bool ortho = view == 2; float aspect = float(H) / o.w;
    if (view == 2) {   // north (+y) up, downwind right
        eye = {e.cx, e.cy, 400000}; fwd = {0, 0, -1}; right = {1, 0, 0}; up = {0, 1, 0}; tanH = halfW * std::max(1.f, 1.f);
        tanH = std::max(halfW, 1.05f * e.half / aspect);
    } else {
        float need = std::max(halfW, (top * 1.12f) / (2 * aspect) );       // the frame's half width at the storm
        float d = o.dist > 0 ? o.dist : std::max(need * (view == 0 ? 1.55f : 1.75f), 14000.f);
        float az = view == 0 ? -90.f : -62.f; az *= 3.14159265f / 180;
        eye = {ecx + d * std::cos(az), ecy + d * std::sin(az), view == 0 ? 2.f : 10000.f};
        // the frame's bottom sits just under the horizon from the ground; from 10 km the storm's middle is centred
        V3 at{ecx, ecy, view == 0 ? need * aspect * 0.93f : top * 0.42f};
        fwd = norm(at - eye); right = norm(cross(fwd, {0, 0, 1})); up = cross(right, fwd); tanH = need / d;
        if (view == 0) { fwd = norm(V3{at.x - eye.x, at.y - eye.y, 0}); up = {0, 0, 1}; }      // shifted lens: verticals stay vertical
    }
    float shift = view == 0 ? 0.93f : 0.f;
    const float E = 7.5f; V3 sunC = V3{1.f, 0.955f, 0.88f} * E, skyC = V3{0.36f, 0.55f, 0.95f} * 0.85f, gndC = V3{0.30f, 0.29f, 0.22f} * 0.9f;
    float cell = std::min(m.dx, m.dz);
    parallelFor(H, 2, [&](int y) {
        for (int x = 0; x < o.w; ++x) {
            float sx = (x + 0.5f) / o.w * 2 - 1, sy = (1 - (y + 0.5f) / H * 2 + shift) * aspect;
            V3 ro = eye, rd = fwd;
            if (ortho) ro = eye + right * (sx * tanH) + up * (sy * tanH); else rd = norm(fwd + right * (sx * tanH) + up * (sy * tanH));
            float mu = dot(rd, l.sunDir);
            // background: sky gradient or lit ground with the cloud's shadow
            V3 bg; float tG = rd.z < -1e-5f ? -ro.z / rd.z : 1e9f;
            float h = clamp01(rd.z); bg = V3{0.62f, 0.74f, 0.88f} * std::exp(-h * 5) + V3{0.10f, 0.22f, 0.50f} * (1 - std::exp(-h * 5)); bg = bg * 0.9f + V3{1, .95f, .85f} * (0.25f * std::pow(std::max(mu, 0.f), 60.f));
            if (tG < 1e8f) {
                V3 g = ro + rd * tG; float n = perlin(g * (1 / 3000.f), 9) + 0.5f * perlin(g * (1 / 700.f), 10);
                float sh = 1; float gx = g.x / m.dx - .5f, gy = g.y / m.dx - .5f;
                if (gx >= 0 && gy >= 0 && gx < m.nx - 1 && gy < m.ny - 1) { float t = l.sun.tri(gx, gy, 0); sh = 1.f / (1 + 0.11f * t) * 0.6f + 0.4f * std::exp(-t); }
                V3 alb = V3{0.075f, 0.095f, 0.045f} * (1 + 0.5f * n); V3 c = alb * (sunC * (0.32f * sh * l.sunDir.z) + skyC * 0.8f);
                float hz = view == 2 ? 0.88f : std::exp(-tG / 60000); bg = c * hz + V3{0.50f, 0.62f, 0.78f} * (0.85f * (1 - hz)) * (view == 2 ? 0.8f : 1.f);
            }
            V3 L{}; float T = 1, depthW = 0, depthS = 0;
            float t0 = 0, t1 = std::min(tG, 1e9f);
            const float *a[3] = {&ro.x, &ro.y, &ro.z}; const float *b[3] = {&rd.x, &rd.y, &rd.z}; const float *L0[3] = {&lo.x, &lo.y, &lo.z}, *H0[3] = {&hi.x, &hi.y, &hi.z};
            for (int k = 0; k < 3; ++k) { float d = *b[k]; if (std::fabs(d) < 1e-7f) d = 1e-7f; float p = (*L0[k] - *a[k]) / d, q = (*H0[k] - *a[k]) / d; if (p > q) std::swap(p, q); t0 = std::max(t0, p); t1 = std::min(t1, q); }
            float ph = 0.8f * hg(mu, 0.82f) + 0.2f * hg(mu, -0.25f);
            float t = t0 + cell * 0.5f * u01(hash3(x, y, view, 3));
            while (t < t1 && T > 0.004f) {
                V3 p = ro + rd * t; float gx = p.x / m.dx - .5f, gy = p.y / m.dx - .5f, gz = p.z / m.dz - .5f;
                int I = std::clamp(int((gx + .5f) / 8), 0, l.occ.nx - 1), J = std::clamp(int((gy + .5f) / 8), 0, l.occ.ny - 1), K = std::clamp(int((gz + .5f) / 8), 0, l.occ.nz - 1);
                if (l.occ.at(I, J, K) <= 1e-6f) {   // skip the block
                    float tx = rd.x > 0 ? ((I + 1) * 8 * m.dx - p.x) / rd.x : rd.x < 0 ? (I * 8 * m.dx - p.x) / rd.x : 1e9f;
                    float ty = rd.y > 0 ? ((J + 1) * 8 * m.dx - p.y) / rd.y : rd.y < 0 ? (J * 8 * m.dx - p.y) / rd.y : 1e9f;
                    float tz = rd.z > 0 ? ((K + 1) * 8 * m.dz - p.z) / rd.z : rd.z < 0 ? (K * 8 * m.dz - p.z) / rd.z : 1e9f;
                    t += std::max(std::min(tx, std::min(ty, tz)), 0.f) + 0.05f * cell; continue;
                }
                float s = S.cub(gx, gy, gz), r = R.v.empty() ? 0.f : R.tri(gx, gy, gz); float se = s + r;
                float ds = std::clamp(0.35f / std::max(se, 1e-6f), 0.08f * cell, 0.6f * cell);
                if (se > 1e-6f) {
                    float ts = l.sun.tri(gx, gy, gz), sk = l.sky.tri(0.5f * gx - 0.25f, 0.5f * gy - 0.25f, 0.5f * gz - 0.25f), gd = l.gnd.tri(0.5f * gx - 0.25f, 0.5f * gy - 0.25f, 0.5f * gz - 0.25f);
                    float ms = 0.115f * std::pow(1 + 0.16f * ts, -0.9f);                                    // diffuse part of the Sun's light
                    float ss = ph * std::exp(-ts) + 0.5f * hg(mu, 0.45f) * std::exp(-0.35f * ts);
                    V3 src = sunC * (0.55f * ss + ms) + skyC * (0.30f * sk) + gndC * (0.30f * gd);
                    if (r > 0) { float w = r / se; src = mix(src.x, 0.5f * src.x, w) > 0 ? src * (1 - 0.5f * w) : src; }
                    float dT = std::exp(-se * ds); L = L + src * (T * (1 - dT)); depthS += t * T * (1 - dT); depthW += T * (1 - dT); T *= dT;
                }
                t += ds;
            }
            float A = 1 - T;
            if (depthW > 0 && view < 2) { float hz = std::exp(-(depthS / depthW) / (view == 0 ? 110000.f : 200000.f)); L = L * hz + V3{0.52f, 0.66f, 0.86f} * (0.85f * (1 - hz) * A); }
            im.p[size_t(y) * o.w + x] = (L + bg * T) * (view == 2 ? 0.72f : 1.f);
        }
    });
}

void writePPM(const std::string &path, const Image &im)
{
    std::vector<uint8_t> b(size_t(im.w) * im.h * 3);
    auto tm = [](float c) { c = std::max(c, 0.f) * 1.02f; c = c * (1 + c * 0.25f) / (1 + c * 0.72f + 0.02f); c = clamp01(c * 1.06f); return c < 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; };
    for (size_t i = 0; i < im.p.size(); ++i) { b[i * 3] = uint8_t(255 * tm(im.p[i].x) + .5f); b[i * 3 + 1] = uint8_t(255 * tm(im.p[i].y) + .5f); b[i * 3 + 2] = uint8_t(255 * tm(im.p[i].z) + .5f); }
    FILE *f = fopen(path.c_str(), "wb"); if (!f) { fprintf(stderr, "cannot write %s\n", path.c_str()); return; }
    fprintf(f, "P6\n%d %d\n255\n", im.w, im.h); fwrite(b.data(), 1, b.size(), f); fclose(f);
}
