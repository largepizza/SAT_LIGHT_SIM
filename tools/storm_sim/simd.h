// VW floats at a time (16 with AVX-512, else 8): only the few operators the kernels need.
#pragma once
#include <immintrin.h>
#ifdef __AVX512F__
constexpr int VW = 16;
using vreg = __m512;
struct vm { __mmask16 m; };
#define VF(op) _mm512_##op##_ps
#else
constexpr int VW = 8;
using vreg = __m256;
struct vm { __m256 m; };
#define VF(op) _mm256_##op##_ps
#endif
struct vf {
    vreg v;
    vf() {}
    vf(vreg a) : v(a) {}
    vf(float a) : v(VF(set1)(a)) {}
    static vf load(const float* p) { return VF(loadu)(p); }
    void store(float* p) const { VF(storeu)(p, v); }
};
inline vf operator+(vf a, vf b) { return VF(add)(a.v, b.v); }
inline vf operator-(vf a, vf b) { return VF(sub)(a.v, b.v); }
inline vf operator*(vf a, vf b) { return VF(mul)(a.v, b.v); }
inline vf operator/(vf a, vf b) { return VF(div)(a.v, b.v); }
inline vf vmin(vf a, vf b) { return VF(min)(a.v, b.v); }
inline vf vmax(vf a, vf b) { return VF(max)(a.v, b.v); }
#ifdef __AVX512F__
inline vf vabs(vf a) { return _mm512_abs_ps(a.v); }
inline vm gt(vf a, vf b) { return {_mm512_cmp_ps_mask(a.v, b.v, _CMP_GT_OQ)}; }
inline vf sel(vm m, vf a, vf b) { return _mm512_mask_blend_ps(m.m, b.v, a.v); }  // m ? a : b
inline vf andv(vm m, vf b) { return _mm512_maskz_mov_ps(m.m, b.v); }
#else
inline vf vabs(vf a) { return _mm256_andnot_ps(_mm256_set1_ps(-0.0f), a.v); }
inline vm gt(vf a, vf b) { return {_mm256_cmp_ps(a.v, b.v, _CMP_GT_OQ)}; }
inline vf sel(vm m, vf a, vf b) { return _mm256_blendv_ps(b.v, a.v, m.m); }
inline vf andv(vm m, vf b) { return _mm256_and_ps(m.m, b.v); }
#endif
