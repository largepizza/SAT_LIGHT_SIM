// A quick look at the cloud: sun and sky optical depth by sweeps over the grid, then an ordinary ray march.
// Only for judging shapes; the bench and the app have their own renderers.
#pragma once
struct Vol {  // extinction per metre (below zero outside: how far from cloud), z fastest to slowest = x, y, z
    int nx = 0, ny = 0, nz = 0; float dx = 0, dz = 0; vector<float> e, sun, sky; vector<float> mx; int bx = 0, by = 0, bz = 0;
    size_t at(int i, int j, int k) const { return i + size_t(nx) * (j + size_t(ny) * k); }
    void light(float az, float el) {
        sun.assign(e.size(), 0.f); sky.assign(e.size(), 0.f);
        const float ox = -cosf(az) * dz / tanf(el) / dx, oy = -sinf(az) * dz / tanf(el) / dx, ds = dz / sinf(el);  // towards the sun, per layer up
        for (int k = nz - 1; k >= 0; --k) {
#pragma omp parallel for
            for (int j = 0; j < ny; ++j)
                for (int i = 0; i < nx; ++i) {
                    float s = 0, a = 0; size_t o = at(i, j, k);
                    if (k + 1 < nz) {
                        const float *u = &sun[at(0, 0, k + 1)], *q = &sky[at(0, 0, k + 1)], *ee = &e[at(0, 0, k + 1)];
                        float fx = i - ox, fy = j - oy;
                        if (fx >= 0 && fy >= 0 && fx < nx - 1 && fy < ny - 1) {
                            int a0 = int(fx), b0 = int(fy); float p = fx - a0, r = fy - b0; size_t m = a0 + size_t(nx) * b0;
                            s = (1 - r) * ((1 - p) * u[m] + p * u[m + 1]) + r * ((1 - p) * u[m + nx] + p * u[m + nx + 1]);
                            s += 0.5f * ds * std::max(0.f, (1 - r) * ((1 - p) * ee[m] + p * ee[m + 1]) + r * ((1 - p) * ee[m + nx] + p * ee[m + nx + 1]));
                        }
                        // the sky: mean of the cell above and four neighbours two cells off, a cone of light
                        auto sk = [&](int x, int y) { x = std::clamp(x, 0, nx - 1); y = std::clamp(y, 0, ny - 1); return expf(-0.35f * (q[x + size_t(nx) * y] + dz * std::max(0.f, ee[x + size_t(nx) * y]))); };
                        a = -logf(std::max(1e-9f, 0.2f * (sk(i, j) + sk(i - 2, j) + sk(i + 2, j) + sk(i, j - 2) + sk(i, j + 2)))) / 0.35f;
                    }
                    sun[o] = s + 0.5f * ds * std::max(0.f, e[o]); sky[o] = a;
                }
        }
        bx = (nx + 7) / 8 + 1; by = (ny + 7) / 8 + 1; bz = (nz + 7) / 8 + 1; mx.assign(size_t(bx) * by * bz, 0.f);
        for (int k = 0; k < nz; ++k) for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) { float x = e[at(i, j, k)]; if (x > 0) for (int c = std::max(0, k - 1) / 8; c <= k / 8; ++c) for (int b = std::max(0, j - 1) / 8; b <= j / 8; ++b) for (int a = std::max(0, i - 1) / 8; a <= i / 8; ++a) { float& m = mx[a + size_t(bx) * (b + size_t(by) * c)]; m = std::max(m, x); } }
    }
    float tri(const vector<float>& f, float x, float y, float z) const {
        int i = int(x), j = int(y), k = int(z); float p = x - i, q = y - j, r = z - k; size_t o = at(i, j, k), Y = nx, Z = size_t(nx) * ny;
        auto L = [&](size_t m) { return f[m] + p * (f[m + 1] - f[m]); };
        float a = L(o) + q * (L(o + Y) - L(o)), b = L(o + Z) + q * (L(o + Y + Z) - L(o + Z));
        return a + r * (b - a);
    }
    // eye, target in metres; fov in degrees (0: orthographic, `span` metres wide)
    void image(const string& path, const float eye[3], const float tgt[3], float fov, float span, int W, int H, float az, float el) const {
        auto nrm = [](float* a) { float l = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); for (int i = 0; i < 3; ++i) a[i] /= l; };
        float f[3] = {tgt[0] - eye[0], tgt[1] - eye[1], tgt[2] - eye[2]}; nrm(f);
        float r[3] = {f[1], -f[0], 0}; if (fabsf(f[2]) > 0.999f) { r[0] = 1; r[1] = 0; } nrm(r);
        float up[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
        vector<uint8_t> px(size_t(W) * H * 3);
        const float sd[3] = {cosf(az) * cosf(el), sinf(az) * cosf(el), sinf(el)};  // direction TO the sun
        const float t = tanf(fov * 0.5f * 0.0174533f), cosA = f[0] * sd[0] + f[1] * sd[1] + f[2] * sd[2];
        (void)cosA;
#pragma omp parallel for schedule(dynamic, 4)
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                float a = (x + .5f) / W * 2 - 1, b = (1 - (y + .5f) / H * 2) * H / W, d[3], o[3];
                for (int m = 0; m < 3; ++m) { if (fov > 0) { d[m] = f[m] + t * (a * r[m] + b * up[m]); o[m] = eye[m]; } else { d[m] = f[m]; o[m] = eye[m] + 0.5f * span * (a * r[m] + b * up[m]); } }
                nrm(d);
                const float hi[3] = {(nx - 1.01f) * dx, (ny - 1.01f) * dx, (nz - 1.01f) * dz}; float t0 = 0, t1 = 1e9f;
                for (int m = 0; m < 3; ++m) { if (fabsf(d[m]) < 1e-7f) { if (o[m] < 0 || o[m] > hi[m]) t1 = -1; continue; } float p = -o[m] / d[m], q = (hi[m] - o[m]) / d[m]; t0 = std::max(t0, std::min(p, q)); t1 = std::min(t1, std::max(p, q)); }
                float T = 1, L[3] = {0, 0, 0}, mu = d[0] * sd[0] + d[1] * sd[1] + d[2] * sd[2];
                auto hg = [&](float g) { return (1 - g * g) / powf(1 + g * g - 2 * g * mu, 1.5f); };
                const float ph[4] = {0.55f * hg(0.8f) + 0.45f * hg(-0.2f), 0.7f * hg(0.5f) + 0.3f, 1, 1};
                const float st = 0.5f * std::min(dx, dz);
                for (float s = t0 + st * 0.5f; s < t1 && T > 0.01f; s += st) {
                    float X = (o[0] + s * d[0]) / dx, Y = (o[1] + s * d[1]) / dx, Z = (o[2] + s * d[2]) / dz;
                    if (X < 0 || Y < 0 || Z < 0 || X >= nx - 1 || Y >= ny - 1 || Z >= nz - 1) continue;
                    if (mx[int(X) / 8 + size_t(bx) * (int(Y) / 8 + size_t(by) * (int(Z) / 8))] <= 0) { s += dx; continue; }
                    float ex = tri(e, X, Y, Z); if (ex < 1e-7f) continue;
                    float ts = tri(sun, X, Y, Z), tk = tri(sky, X, Y, Z), al = 1 - expf(-ex * st), sc = 0, w = 1, bb = 1;
                    for (int n = 0; n < 4; ++n) { sc += w * ph[n] * expf(-ts * bb); w *= 0.62f; bb *= 0.28f; }
                    sc *= 0.36f; float am = 0.42f * expf(-0.35f * tk) + 0.05f + 0.05f * expf(-Z * dz / 3000);
                    L[0] += T * al * (sc * 1.0f + am * 0.72f); L[1] += T * al * (sc * 0.97f + am * 0.85f); L[2] += T * al * (sc * 0.92f + am * 1.05f);
                    T *= 1 - al;
                }
                float sk = std::clamp(d[2] * 1.6f, 0.f, 1.f), bg[3] = {0.42f - 0.30f * sk, 0.55f - 0.30f * sk, 0.70f - 0.20f * sk};
                if (d[2] < -0.02f) { bg[0] = 0.08f; bg[1] = 0.12f; bg[2] = 0.13f; }
                for (int m = 0; m < 3; ++m) { float c = L[m] + T * bg[m]; c = c * (1 + c / 4.0f) / (1 + c) * 1.25f; px[(size_t(y) * W + x) * 3 + m] = uint8_t(255 * powf(std::clamp(c, 0.f, 1.f), 1 / 2.2f) + .5f); }
            }
        FILE* F = fopen(path.c_str(), "wb"); if (!F) return; fprintf(F, "P6\n%d %d\n255\n", W, H); fwrite(px.data(), 1, px.size(), F); fclose(F);
    }
};
