// Constants, saturation tables, base state and parcel theory.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
constexpr float kG = 9.81f, kRd = 287.0f, kCp = 1004.5f, kRv = 461.5f, kLv = 2.5e6f, kLs = 2.834e6f, kLf = 3.34e5f, kP00 = 1.0e5f;
struct SatTable {  // vapour pressure over water and ice, 0.1 K steps from 150 K
    static constexpr int N = 2000;
    float w[N + 1], i[N + 1];
    SatTable() {
        for (int n = 0; n <= N; ++n) {
            double T = 150.0 + 0.1 * n;
            // Murphy and Koop 2005 (water, ice); valid to the coldest tops
            double lw = 54.842763 - 6763.22 / T - 4.210 * log(T) + 0.000367 * T +
                        tanh(0.0415 * (T - 218.8)) * (53.878 - 1331.22 / T - 9.44523 * log(T) + 0.014025 * T);
            double li = 9.550426 - 5723.265 / T + 3.53068 * log(T) - 0.00728332 * T;
            w[n] = float(exp(lw));
            i[n] = float(exp(std::min(li, T > 273.16 ? lw : li)));
        }
    }
    static float at(const float* t, float T) {
        float x = std::clamp((T - 150.0f) * 10.0f, 0.0f, float(N) - 1.001f);
        int n = int(x);
        return t[n] + (x - n) * (t[n + 1] - t[n]);
    }
};
inline const SatTable gSat;
inline float qsatW(float T, float p) { float e = SatTable::at(gSat.w, T); return 0.622f * e / std::max(p - e, e); }
inline float qsatI(float T, float p) { float e = SatTable::at(gSat.i, T); return 0.622f * e / std::max(p - e, e); }

struct Base {  // horizontally uniform reference state at the cell centres (and rho at the faces)
    std::vector<float> z, th, qv, pi, p, T, rho, rhow, u, v, rh;
};
struct Parcel { float cape = 0, cin = 0, lcl = 0, lfc = 0, lnb = 0, bmax = 0; };
// Pseudo-adiabatic ascent of the mean of the lowest `depth` metres (liquid only, as CAPE is usually quoted).
inline Parcel liftParcel(const Base& b, float dz, float depth) {
    Parcel r;
    const int nz = int(b.z.size());
    float th = 0, qv = 0; int n = 0;
    for (int k = 0; k < nz && b.z[k] < depth; ++k) { th += b.th[k]; qv += b.qv[k]; ++n; }
    if (!n) return r;
    th /= n; qv /= n;
    float neg = 0; bool freeConv = false;
    for (int k = 0; k < nz; ++k) {
        float T = th * b.pi[k];
        float qs = qsatW(T, b.p[k]);
        if (qv > qs) {
            for (int it = 0; it < 6; ++it) {
                T = th * b.pi[k]; qs = qsatW(T, b.p[k]);
                float d = (qv - qs) / (1.0f + kLv * kLv * qs / (kCp * kRv * T * T));
                qv -= d; th += kLv / (kCp * b.pi[k]) * d;
            }
            if (r.lcl == 0) r.lcl = b.z[k];
        }
        float B = kG * ((th - b.th[k]) / b.th[k] + 0.608f * (qv - b.qv[k]));
        if (B > 0 && r.lcl > 0) {
            if (!freeConv) { freeConv = true; r.lfc = b.z[k]; r.cin = neg; }
            r.cape += B * dz; r.lnb = b.z[k]; r.bmax = std::max(r.bmax, B);
        } else if (B < 0 && !freeConv) neg += B * dz;
    }
    return r;
}
