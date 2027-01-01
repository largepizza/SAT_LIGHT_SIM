// Real-to-real Hartley transform of the rows of a plane, many columns at once, for lengths 2^a 3^b 5^c.
// The cas functions diagonalise the periodic second difference, so the Poisson solve never sees a complex number.
#pragma once
#include "simd.h"
#include <cmath>
#include <complex>
#include <stdexcept>
#include <vector>
struct Hartley {
    int n = 0;
    std::vector<int> radix;
    std::vector<std::vector<float>> twr, twi;  // per pass: [p*(r-1)+j-1]
    static constexpr int B = 32;               // columns are packed in pairs: B complex = 2B real columns
    void init(int n_) {
        n = n_;
        radix.clear(); twr.clear(); twi.clear();
        int m = n;
        for (int r : {4, 2, 3, 5})
            while (m % r == 0) { radix.push_back(r); m /= r; }
        if (m != 1) throw std::runtime_error("grid size must be 2^a 3^b 5^c");
        int len = n;
        for (int r : radix) {
            int mm = len / r;
            std::vector<float> wr(size_t(mm) * (r - 1)), wi(wr.size());
            for (int p = 0; p < mm; ++p)
                for (int j = 1; j < r; ++j) {
                    double a = -2.0 * 3.14159265358979323846 * double(p) * j / len;
                    wr[size_t(p) * (r - 1) + j - 1] = float(cos(a));
                    wi[size_t(p) * (r - 1) + j - 1] = float(sin(a));
                }
            twr.push_back(wr); twi.push_back(wi);
            len = mm;
        }
    }
    // One Stockham pass; every element is a run of B floats real followed by B floats imaginary.
    void pass(int r, int len, int s, const float* wr, const float* wi, const float* x, float* y) const {
        const int m = len / r, E = 2 * B;
        for (int p = 0; p < m; ++p) {
            const float* tr = wr + size_t(p) * (r - 1);
            const float* ti = wi + size_t(p) * (r - 1);
            for (int q = 0; q < s; ++q) {
                const float* in[5];
                float* out[5];
                for (int j = 0; j < r; ++j) { in[j] = x + size_t(q + s * (p + m * j)) * E; out[j] = y + size_t(q + s * (r * p + j)) * E; }
                for (int b = 0; b < B; b += VW) {
                    vf ar[5], ai[5], cr[5], ci[5];
                    for (int j = 0; j < r; ++j) { ar[j] = vf::load(in[j] + b); ai[j] = vf::load(in[j] + B + b); }
                    if (r == 4) {
                        vf s0r = ar[0] + ar[2], s0i = ai[0] + ai[2], d0r = ar[0] - ar[2], d0i = ai[0] - ai[2];
                        vf s1r = ar[1] + ar[3], s1i = ai[1] + ai[3], d1r = ar[1] - ar[3], d1i = ai[1] - ai[3];
                        cr[0] = s0r + s1r; ci[0] = s0i + s1i;
                        cr[2] = s0r - s1r; ci[2] = s0i - s1i;
                        cr[1] = d0r + d1i; ci[1] = d0i - d1r;
                        cr[3] = d0r - d1i; ci[3] = d0i + d1r;
                    } else if (r == 2) {
                        cr[0] = ar[0] + ar[1]; ci[0] = ai[0] + ai[1];
                        cr[1] = ar[0] - ar[1]; ci[1] = ai[0] - ai[1];
                    } else if (r == 3) {
                        const vf h(-0.5f), g(0.86602540378f);
                        vf sr = ar[1] + ar[2], si = ai[1] + ai[2], dr = ar[1] - ar[2], di = ai[1] - ai[2];
                        cr[0] = ar[0] + sr; ci[0] = ai[0] + si;
                        vf mr = ar[0] + h * sr, mi = ai[0] + h * si;
                        cr[1] = mr + g * di; ci[1] = mi - g * dr;
                        cr[2] = mr - g * di; ci[2] = mi + g * dr;
                    } else {
                        const vf c1(0.30901699437f), c2(-0.80901699437f), s1(0.95105651629f), s2(0.58778525229f);
                        vf t1r = ar[1] + ar[4], t1i = ai[1] + ai[4], t2r = ar[2] + ar[3], t2i = ai[2] + ai[3];
                        vf t3r = ar[1] - ar[4], t3i = ai[1] - ai[4], t4r = ar[2] - ar[3], t4i = ai[2] - ai[3];
                        cr[0] = ar[0] + t1r + t2r; ci[0] = ai[0] + t1i + t2i;
                        vf m1r = ar[0] + c1 * t1r + c2 * t2r, m1i = ai[0] + c1 * t1i + c2 * t2i;
                        vf m2r = ar[0] + c2 * t1r + c1 * t2r, m2i = ai[0] + c2 * t1i + c1 * t2i;
                        vf n1r = s1 * t3r + s2 * t4r, n1i = s1 * t3i + s2 * t4i;
                        vf n2r = s2 * t3r - s1 * t4r, n2i = s2 * t3i - s1 * t4i;
                        cr[1] = m1r + n1i; ci[1] = m1i - n1r;
                        cr[4] = m1r - n1i; ci[4] = m1i + n1r;
                        cr[2] = m2r + n2i; ci[2] = m2i - n2r;
                        cr[3] = m2r - n2i; ci[3] = m2i + n2r;
                    }
                    cr[0].store(out[0] + b); ci[0].store(out[0] + B + b);
                    for (int j = 1; j < r; ++j) {
                        vf wrv(tr[j - 1]), wiv(ti[j - 1]);
                        (cr[j] * wrv - ci[j] * wiv).store(out[j] + b);
                        (cr[j] * wiv + ci[j] * wrv).store(out[j] + B + b);
                    }
                }
            }
        }
    }
    // in: [n][m] rows; out: [m][n], transformed along n. buf: 2 * n * 2B floats.
    void run(const float* in, float* out, int m, float* buf) const {
        const int C = 2 * B;
        for (int c0 = 0; c0 < m; c0 += C) {
            int nc = m - c0 < C ? m - c0 : C;
            float *a = buf, *b = buf + size_t(n) * C;
            for (int j = 0; j < n; ++j) {
                const float* s = in + size_t(j) * m + c0;
                float* d = a + size_t(j) * C;
                for (int c = 0; c < nc; ++c) d[c] = s[c];
                for (int c = nc; c < C; ++c) d[c] = 0;
            }
            int len = n, st = 1;
            for (size_t ip = 0; ip < radix.size(); ++ip) {
                pass(radix[ip], len, st, twr[ip].data(), twi[ip].data(), a, b);
                std::swap(a, b);
                len /= radix[ip]; st *= radix[ip];
            }
            for (int k = 0; k <= n / 2; ++k) {
                int kk = (n - k) % n;
                float *zk = a + size_t(k) * C, *zq = a + size_t(kk) * C;
                for (int i = 0; i < B; i += VW) {
                    vf rk = vf::load(zk + i), ik = vf::load(zk + B + i), rq = vf::load(zq + i), iq = vf::load(zq + B + i), h(0.5f);
                    vf sr = h * (rk + rq), dr = h * (rk - rq), si = h * (ik + iq), di = h * (ik - iq);
                    (sr + di).store(zq + i); (si - dr).store(zq + B + i);
                    (sr - di).store(zk + i); (si + dr).store(zk + B + i);
                }
            }
            for (int k0 = 0; k0 < n; k0 += 8)
                for (int c = 0; c < nc; ++c) {
                    float* d = out + size_t(c0 + c) * n + k0;
                    const float* s = a + size_t(k0) * C + c;
                    int e = n - k0 < 8 ? n - k0 : 8;
                    for (int k = 0; k < e; ++k) d[k] = s[size_t(k) * C];
                }
        }
    }
};
