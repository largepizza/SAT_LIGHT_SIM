#version 450
#extension GL_EXT_control_flow_attributes : require // [[dont_unroll]] in cloud_occlusion.glsl
// A phone's flames, streaks and dust (SatelliteSimPhoneFlames.cpp): the Gaussians of cloud_march.comp's dustCloudsCS that give
// light and dim nothing (col.w 1: emissive; 0: a breakup's dust), added to the half-size picture where their cones reach,
// in place of the whole composite. Keep the terms in step with it. Out: rgb their light, a the emissive light's distance
// (km, negated and flagged: include/cloud_occlusion.glsl) or the no-cloud mark.
#include "common.glsl"
#include "atmosphere.glsl"
#include "cloud_occlusion.glsl"

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outLight;

struct DustCloud { vec4 c; vec4 ia; vec4 ib; vec4 col; vec4 cone; };   // cloud_march.comp
layout(std430, set = 0, binding = 0) readonly buffer FlameBuf { DustCloud dust[]; };
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;   // m to the first surface, 1e30 sky; this picture's size

layout(push_constant) uniform PC {
    vec4 right;   // xyz the view's right (ENU) x tan(half the width), w the first Gaussian
    vec4 up;      // xyz its up x tan(half the height), w how many
    vec4 fwd;     // xyz, w the eye's altitude (m)
    vec4 sun;     // xyz the Sun, w the extinction (magnitudes at the zenith)
    vec2 size;    // the picture's, texels
} pc;

float dustErf(float x)
{
    float x2 = x * x;
    const float a = 0.147;
    float t = 1.0 - exp(-x2 * (1.2732395 + a * x2) / (1.0 + a * x2));
    return sign(x) * sqrt(max(t, 0.0));
}

void main()
{
    vec2 ndc = gl_FragCoord.xy / pc.size * 2.0 - 1.0;
    vec3 dir = normalize(pc.right.xyz * ndc.x - pc.up.xyz * ndc.y + pc.fwd.xyz);
    float T = min(texelFetch(sceneDepthTex, ivec2(gl_FragCoord.xy), 0).r, 2.0e7);
    vec3  Le = vec3(0.0), L = vec3(0.0);
    float wE = 0.0, tE = 0.0, wT = 0.0, tS = 0.0;
    int   first = int(pc.right.w), n = int(pc.up.w);
    for (int i = first; i < first + n; ++i) {
        vec4 cone = dust[i].cone;
        if (dot(dir, cone.xyz) < cone.w) continue;
        vec4 c = dust[i].c, ia = dust[i].ia, ib = dust[i].ib;
        mat3 M = mat3(ia.x, ib.x, ib.y, ib.x, ia.y, ib.z, ib.y, ib.z, ia.z);
        vec3 Md = M * dir;
        float q = dot(dir, Md);
        if (q <= 0.0) continue;
        float tc = dot(Md, c.xyz) / q;   // the closest approach (Mahalanobis) along the ray
        vec3  r  = tc * dir - c.xyz;
        float e  = dot(r, M * r);
        if (e > 60.0) continue;
        float sq  = sqrt(0.5 * q);
        float tau = ia.w * c.w * max(exp(-0.5 * e) * sqrt(PI / (2.0 * q)) * (dustErf(sq * (T - tc)) - dustErf(-sq * tc)), 0.0);
        vec4  col = dust[i].col;
        float at  = clamp(tc, 0.0, T);
        if (col.w > 0.5) {
            float we = tau * dot(col.rgb, vec3(0.3333));
            Le += col.rgb * tau, wE += we, tE += we * at;
            continue;
        }
        vec3  P  = vec3(0.0, 0.0, R_EARTH + pc.fwd.w) + at * dir;   // sunlit, but in the Earth's shadow
        float sp = dot(P, pc.sun.xyz);
        float lit = tau * (sp > 0.0 ? 1.0 : smoothstep(R_EARTH * 0.995, R_EARTH * 1.01, length(P - sp * pc.sun.xyz)));
        L += col.rgb * lit, wT += lit, tS += lit * at;
    }
    if (dot(L, L) > 0.0) {
        const float g = 0.7;
        float hg = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * dot(dir, pc.sun.xyz), 1e-4), 1.5);
        L *= (0.6 * hg + 0.4) * (1.0 / (4.0 * PI)) *
             pow(10.0, -0.4 * atmExtinctionMag(vec3(0.0, 0.0, R_EARTH + pc.fwd.w), dir, max(tS / wT, 1.0), pc.sun.w));
    }
    outLight = vec4(L + Le, dot(Le, Le) > 0.0 ? cloudAlphaFlag(max(tE / wE, 1.0) * -0.001, true) : -60000.0);
}
