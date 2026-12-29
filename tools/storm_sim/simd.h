// Eight floats at a time: only the few operators the kernels need.
#pragma once
#include <immintrin.h>
struct vf {
    __m256 v;
    vf() {}
    vf(__m256 a) : v(a) {}
    vf(float a) : v(_mm256_set1_ps(a)) {}
    static vf load(const float* p) { return _mm256_loadu_ps(p); }
    void store(float* p) const { _mm256_storeu_ps(p, v); }
};
inline vf operator+(vf a, vf b) { return _mm256_add_ps(a.v, b.v); }
inline vf operator-(vf a, vf b) { return _mm256_sub_ps(a.v, b.v); }
inline vf operator*(vf a, vf b) { return _mm256_mul_ps(a.v, b.v); }
inline vf operator/(vf a, vf b) { return _mm256_div_ps(a.v, b.v); }
inline vf vmin(vf a, vf b) { return _mm256_min_ps(a.v, b.v); }
inline vf vmax(vf a, vf b) { return _mm256_max_ps(a.v, b.v); }
inline vf vabs(vf a) { return _mm256_andnot_ps(_mm256_set1_ps(-0.0f), a.v); }
inline vf gt(vf a, vf b) { return _mm256_cmp_ps(a.v, b.v, _CMP_GT_OQ); }
inline vf sel(vf m, vf a, vf b) { return _mm256_blendv_ps(b.v, a.v, m.v); }  // m ? a : b
inline vf andv(vf a, vf b) { return _mm256_and_ps(a.v, b.v); }
