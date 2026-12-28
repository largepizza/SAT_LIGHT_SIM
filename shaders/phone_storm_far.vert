#version 450
// ── A phone's thunderstorms from high up: a rectangle each, over the flat clouds (phone_cloud_far.frag; web/MOBILE.md "The clouds from high up") ──
// 68 instances whatever there is, the ones without a storm nowhere: 16 towers' shadows, 16 anvils', 16 towers, 16 anvils, 4 flashes.
#define PCL_SET 1
#define PCL_B0 0
#define PCL_NO_UP
#define PCL_UBO_ONLY
#include "phone_cloud_map.glsl"
#define PST_SET 0
#define PST_B0 0
#include "phone_storms.glsl"
layout(location = 0) flat out int vWhich;
layout(location = 2) flat out vec3 vWind;                    // an anvil's: downwind, by the nearest tower
layout(location = 3) flat out ivec3 vNext;                   // a tower's: the three it may have grown into (-1: none)
layout(location = 1) out vec3 vP;                            // ENU from the eye's foot at sea level (m)

void main()
{
    int   kind = gl_InstanceIndex >> 4, i = gl_InstanceIndex & 15, v = gl_VertexIndex;
    vec2  q = vec2((v == 1 || v == 2 || v == 4) ? 1.0 : -1.0, (v == 2 || v == 4 || v == 5) ? 1.0 : -1.0);
    vec3  eye = vec3(0.0, 0.0, pcl.eye.x), c = vec3(0.0), a = vec3(0.0), b = vec3(0.0);
    bool  on = false;
    float R = 0.0;
    vWhich = gl_InstanceIndex;
    vNext = ivec3(-1);
    if (kind == 2 && i < pst.n.x) {
        vec3  least = vec3(1e9);
        for (int k = 0; k < min(pst.n.x, kPstMax); ++k) {
            float d = length(pst.ta[k].xyz - pst.ta[i].xyz) - 1.3 * (max(pst.ta[i].w, pst.td[i].y) + max(pst.ta[k].w, pst.td[k].y));
            if (k == i || d > 2500.0 || pst.te[k].y < 0.02) continue;
            if (d < least.x)      { least = vec3(d, least.xy); vNext = ivec3(k, vNext.xy); }
            else if (d < least.y) { least = vec3(least.x, d, least.y); vNext = ivec3(vNext.x, k, vNext.y); }
            else if (d < least.z) { least.z = d; vNext.z = k; }
        }
    }
    if (kind == 2) { on = i < pst.n.x; c = pst.ta[i].xyz + pst.tb[i].xyz * pst.te[i].z + pst.tc[i].xyz * (0.5 * pst.td[i].z); R = pst.td[i].w; }
    if (kind == 4) { on = i < pst.n.z && i < kPstFlash; c = pst.fl[min(i, kPstFlash - 1)].xyz; R = 30000.0; }
    if (kind == 2 || kind == 4) {
        vec3  d = eye - c;
        float l = length(d);
        on = on && l > 1.2 * R;
        d /= max(l, 1.0);
        a = normalize(cross(d, abs(d.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
        b = cross(d, a);
        R /= sqrt(max(1.0 - (R / max(l, 1.0)) * (R / max(l, 1.0)), 0.2));
        a *= R; b *= R;
    } else {
        // Flat ones: a rod from c along a, as wide as R round it. A shadow is the thing's own, slid along the light.
        bool  anvil = kind == 1 || kind == 3;
        vec3  up = anvil ? pst.sc[i].xyz : pst.tb[i].xyz, rod = anvil ? pst.sb[i].xyz : vec3(0.0);
        float top = anvil ? pst.sc[i].w : pst.tc[i].w, muS = dot(up, pcl.sun.xyz);
        c = (anvil ? pst.sa[i].xyz : pst.ta[i].xyz) + up * (kind == 3 ? top : 1500.0);
        R = anvil ? 1.55 * max(pst.sa[i].w, pst.sb[i].w) : 1.3 * max(pst.ta[i].w, pst.td[i].y);
        on = kind < 4 && i < (anvil ? pst.n.y : pst.n.x);
        if (kind < 2) {
            vec3 off = (pcl.sun.xyz - up * muS) * (-(top - 1500.0) / max(muS, 0.12));
            on = on && muS > 0.02;
            if (anvil) c += off; else rod = off;
        }
        float l = length(rod);
        a = l > 1.0 ? rod / l : normalize(cross(up, abs(up.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
        b = cross(up, a) * R;
        c += 0.5 * rod;
        a *= R + 0.5 * l;
    }
    vP = c + a * q.x + b * q.y;
    vWind = vec3(0.0);
    if (kind == 1 || kind == 3) {
        vec3  mid = pst.sa[i].xyz + 0.5 * pst.sb[i].xyz;
        float least = 1e30;
        for (int k = 0; k < min(pst.n.x, kPstMax); ++k) {
            float d = length(pst.ta[k].xyz - mid);
            if (d < least) { least = d; vWind = pst.tc[k].xyz; }
        }
        if (least > 400000.0) vWind = pst.sb[i].xyz;
        vWind = dot(vWind, vWind) > 1e-6 ? normalize(vWind) : vec3(0.0);
    }
    vec3  p = vP - eye;
    float w = dot(p, pcl.camZ.xyz);
    gl_Position = vec4(dot(p, pcl.camX.xyz) / max(dot(pcl.camX.xyz, pcl.camX.xyz), 1e-9), -dot(p, pcl.camY.xyz) / max(dot(pcl.camY.xyz, pcl.camY.xyz), 1e-9), 0.5 * w, w);
    if (!on) gl_Position = vec4(3.0, 3.0, 0.5, 1.0);
}
