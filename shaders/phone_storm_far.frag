#version 450
#extension GL_EXT_control_flow_attributes : enable
// ── A phone's thunderstorms from high up (phone_storm_far.vert): shadows, towers, anvils, lightning ──
// The towers are the solids of phone_storms.glsl, a short walk each at the few pixels they have; an anvil is a sheet. Light and lobes: phone_cloud_storm.comp's.
#include "common.glsl"
#include "dither.glsl"
#include "potato_sky.glsl"
#define PCL_SET 1
#define PCL_B0 0
#define PCL_NO_UP
#define PCL_UBO_ONLY
#include "phone_cloud_map.glsl"
#define PST_SET 0
#define PST_B0 0
#define PST_FAR
#include "phone_storms.glsl"
layout(set = 0, binding = 1) uniform sampler2D lutTex;
layout(set = 0, binding = 2) uniform sampler2D potatoTex;
layout(set = 0, binding = 3) uniform sampler3D billowTex;
#define CV2_PARAMS_BINDING 4
#define CV2_PARAMS_ONLY
#include "clouds_v2.glsl"
#include "sky_agx.glsl"
#include "phone_cloud_far.glsl"
layout(push_constant) uniform PC { vec2 texel; float k; float pix; } pc;   // phone_cloud_far.frag's
layout(location = 0) flat in int vWhich;
layout(location = 1) in vec3 vP;
layout(location = 0) out vec4 outColour;

// (the towers, shadows and anvils go onto phone_cloud_far.comp's picture, its alpha what comes through; the flashes onto the screen)
float lobes(vec3 p, float fp, out float rel)
{
    vec3  u = cv2.anchorCol.xyz + inClouds(p) * cv2.anchorStorm.w;
    float k = 128.0 * cv2.anchorStorm.w;
    vec4  a = textureLod(billowTex, u, log2(max(fp * k, 1.0)));
    vec4  b = textureLod(billowTex, u * 4.0 + vec3(0.31, 0.57, 0.13), log2(max(fp * k * 4.0, 1.0)));
    float la = a.g * 0.6 + a.b * 0.25 + a.a * 0.15 - 0.47, lb = b.g * 0.6 + b.b * 0.25 + b.a * 0.15 - 0.47;
    rel = clamp(5.0 * (0.7 * la + 0.3 * lb), -1.0, 1.0);
    return 9000.0 * la + 2400.0 * lb;
}
float tower(int i, vec3 p, float fp, out float zeta, out float lat, out float rel)
{
    float m = pstTower(i, p, zeta, lat);
    rel = 0.0;
    if (m <= -2600.0) return m;
    float k = smoothstep(-0.05, 0.12, zeta) * (1.0 - 0.8 * smoothstep(0.85, 1.0, zeta) * pst.td[i].x);   // (under its anvil a tower is flat on top)
    m += lobes(p, fp, rel) * k;
    rel *= k;
    return m;
}

void main()
{
    int   kind = vWhich >> 4, i = vWhich & 15;
    vec3  eye = vec3(0.0, 0.0, pcl.eye.x), dir = normalize(vP - eye);
    float eyeH = pcl.eye.x, bz = (kPclR + eyeH) * dir.z, tG = shell(bz, eyeH, 0.0), h, a = 0.0;
    vec3  L = vec3(0.0), key = pcl.key.xyz;
    if (kind == 4) {
        // (the flash is a little inside what it lights)
        float d = length(vec2(length(cross(vP - pst.fl[i & 3].xyz, dir)), 1500.0));
        float f = pst.fl[i & 3].w * (exp(-d * (1.0 / 2400.0)) + 0.2 * exp(-d * (1.0 / 9000.0)) - 0.0072) * pst.light.x * 0.7 * pc.k;
        if (f < 2e-4 || (tG > 0.0 && tG < length(vP - eye) - 20000.0)) discard;
        outColour = vec4(ditherSrgb8(vec3(1.0) - exp(-f * vec3(0.78, 0.88, 1.0)), gl_FragCoord.xy), 1.0);
        return;
    }
    if (kind < 2) {
        float t = shell(bz, eyeH, 1500.0);
        if (t < 0.0) discard;
        vec3  g = vec3(dir.xy * t, dir.z * t + eyeH), up = normalize(vec3(g.xy, kPclR + g.z));
        float muS = dot(up, pcl.sun.xyz), od = 0.0;
        if (kind == 0) {
            vec3  o = g - pst.ta[i].xyz, r = pst.tb[i].xyz;
            o -= r * dot(o, r);
            vec3  s = (pcl.sun.xyz - r * dot(pcl.sun.xyz, r)) * (-(pst.tc[i].w - 1500.0) / max(muS, 0.12));
            float d = length(o - s * clamp(dot(o, s) / max(dot(s, s), 1.0), 0.0, 1.0)), R = max(pst.ta[i].w, 0.8 * pst.td[i].y);
            od = 3.0 * (1.0 - smoothstep(0.7 * R, 1.25 * R, d)) * pst.te[i].y;
        } else {
            vec4 s = pstAnvil(i, g + pcl.sun.xyz * ((pst.sc[i].w - 0.5 * pst.sd[i].x - 1500.0) / max(muS, 0.12)), 1.0, h);
            od = s.x * s.x * pst.k.y * pst.sd[i].x * pst.sd[i].y / max(muS, 0.2);
        }
        a = 0.6 * (1.0 - exp(-0.35 * od)) * smoothstep(0.02, 0.15, muS) * dot(airT(t, 1000.0), vec3(0.2126, 0.7152, 0.0722)) * smoothstep(0.02, 0.1, -dot(dir, up)) * pc.k;
        if (a < 0.004) discard;
        outColour = vec4(0.0, 0.0, 0.0, 1.0 - a);
        return;
    }
    float t = 0.0, od = 0.0, aU = 0.6, aL = 0.0, grey = 0.6, fill = 0.0, hAt = 9300.0, hV = 0.75;
    vec3  p = vP;
    if (kind == 2) {
        vec3  c = pst.ta[i].xyz + pst.tb[i].xyz * pst.te[i].z + pst.tc[i].xyz * (0.5 * pst.td[i].z), q = c - eye;
        float R = pst.td[i].w, b = dot(q, dir), s = b * b - dot(q, q) + R * R;
        if (s <= 0.0) discard;
        s = sqrt(s);
        float t1 = b + s, fp = pc.pix * b, m = -1e9, best = -1e9, rel = 0.0, zeta = 0.0, lat, tB = 0.0, was = -1.0, H = pst.tc[i].w - pst.tb[i].w;
        bool  hit = false;
        if (tG > 0.0) t1 = min(t1, tG);
        t = max(b - s, 0.0);
        [[dont_unroll]] for (int k = 0; k < 18; ++k) {
            if (t > t1) break;
            p = eye + dir * t;
            m = tower(i, p, fp, zeta, lat, rel);
            if (m > best) { best = m; tB = t; }
            if (m > 0.0) { hit = true; break; }
            was = t;
            // (beside it the way across, over it the way down to its top)
            float gap = zeta > 1.0 ? (zeta - 1.0) * H / max(-dot(dir, pst.tb[i].xyz), 0.05) : 0.0;
            t += max(m > -2600.0 ? -0.6 * m : max(0.7 * (lat - 2000.0), 0.9 * gap - 500.0), max(250.0, fp));
        }
        if (hit && was >= 0.0) {
            // (the face is between the last two places: without this the picture has the steps of the walk in it)
            float t0 = was, tE = t;
            [[dont_unroll]] for (int k = 0; k < 5; ++k) {
                t = 0.5 * (t0 + tE);
                p = eye + dir * t;
                if (tower(i, p, fp, zeta, lat, rel) > 0.0) tE = t; else t0 = t;
            }
            tB = tE;
        }
        // (one whose turns ran out just over a flat top is on it)
        a = (hit ? 1.0 : clamp((t > t1 ? 1.0 : 2.0) + best / max(1.5 * fp, t > t1 ? 120.0 : 500.0), 0.0, 1.0)) * pst.te[i].y;
        if (a < 0.01) discard;
        t = tB;
        p = eye + dir * t;
        float r0, r1, z1, l1, s1 = max(300.0, 1.5 * fp), s2 = max(1100.0, 3.0 * fp), m0 = tower(i, p, fp, zeta, lat, r0);
        float m1 = tower(i, p + key * s1, fp, z1, l1, r1) - m0, m2 = tower(i, p + key * s2, 2.0 * fp, z1, l1, r1), m3 = pstTower(i, p + key * 3500.0, z1, l1);
        // (how the face stands to the light, then what is in the way further on)
        od = min(0.4 + 1.6 * smoothstep(-1.0, 0.3, m1 / s1) + pst.k.x * (150.0 * smoothstep(-200.0, 1400.0, m1) + 900.0 * smoothstep(-1400.0, 2600.0, m2) + 2500.0 * smoothstep(-2400.0, 2800.0, m3)), 22.0);
        float open = mix(0.3, 1.0, smoothstep(-0.7, 0.6, r0));
        zeta = clamp(zeta, 0.0, 1.0);
        aU = open * mix(0.14, 0.62, smoothstep(0.0, 0.75, zeta));
        aL = 0.7 * (1.0 - smoothstep(0.0, 0.5, zeta));
        fill = 0.025 * open * smoothstep(-0.1, 0.4, zeta) * smoothstep(0.0, 0.3, dot(pst.tb[i].xyz, key));
        grey = 0.75;
        hAt = max(pclHeight(p), 0.0);
        od += 1.5;                                                  // (the face the eye sees is a depth of its own, not the skin alone)
    } else {
        hAt = pst.sc[i].w - 0.5 * pst.sd[i].x;
        t = shell(bz, eyeH, hAt);
        if (t < 0.0) discard;
        p = vec3(dir.xy * t, dir.z * t + eyeH);
        float fp = pc.pix * t / clamp(-dot(dir, normalize(vec3(p.xy, kPclR + p.z))), 0.08, 1.0);
        vec3  q = inClouds(p - pst.sa[i].xyz), w = inClouds(normalize(pst.sb[i].xyz + vec3(1.0, 0.0, 0.0))), u = (q - w * (0.65 * dot(q, w))) * (1.5 * cv2.anchorStorm.w);
        vec4  s = textureLod(billowTex, u, log2(max(fp * 192.0 * cv2.anchorStorm.w, 1.0)));
        float n = s.g * 0.6 + s.b * 0.25 + s.a * 0.15 - 0.47, r1, lowK = 1.0 - smoothstep(0.02, 0.25, dot(normalize(vec3(p.xy, kPclR + p.z)), key)), soft = (1.0 - 0.75 * smoothstep(300.0, 1500.0, fp)) * (1.0 - 0.9 * lowK);   // (from far off, and before the dark ground of dusk, a veil and not its fibres: patches of their own hue)
        vec4  v = pstAnvil(i, p, 1.0 + (2.2 + 2.0 * pst.sd[i].z) * n * soft, h);
        vec3  up = normalize(vec3(p.xy, kPclR + p.z));
        float mu = max(-dot(dir, up), 0.1), muK = max(dot(up, key), 0.12), tau = v.x * v.x * pst.k.y * pst.sd[i].y * (pst.sc[i].w - v.w) * 0.75;   // (as thick as it is there: a quarter at its edge)
        a = (1.0 - exp(-tau / mu)) * smoothstep(0.0, 0.06, -dot(dir, up));     // (not on its last row before the sky: phone_cloud_far.comp's dotted line)
        if (a < 0.004) discard;
        // (fibres and the domes over the towers: the light on their slopes)
        vec4  s1 = textureLod(billowTex, u + inClouds(key - up * dot(up, key)) * (max(700.0, 2.0 * fp) * 1.5 * cv2.anchorStorm.w), log2(max(fp * 192.0 * cv2.anchorStorm.w, 1.0)));
        float n1 = s1.g * 0.6 + s1.b * 0.25 + s1.a * 0.15 - 0.47;
        od = clamp(0.35 * min(tau, 2.0) / muK + 5.0 * soft * (n1 - n) / muK * smoothstep(0.2, 0.8, v.x) * smoothstep(0.0, 0.25, dot(up, key)), 0.05, 8.0);
        aU = 0.9;
        hV = min(1.0 - exp(-0.45 * tau / mu), 0.75);                // (what scatters many times grows with the depth: a thin veil has little of it)
        aL = 0.15;
    }
    vec3  up = normalize(vec3(p.xy, kPclR + p.z)), nightL = texelFetch(lutTex, ivec2(0, 5), 0).rgb;
    float muS = dot(up, pcl.sun.xyz);
    vec3  cKey = pcl.key.w > 0.5 ? sunHigh(muS) : lutMu(4, dot(up, pcl.moon.xyz)) * (1.0 - smoothstep(-0.12, 0.0, muS)), cUp = lutMu(2, muS), ph = lutPh(dot(dir, key), od).rgb;
    L = cKey * (ph.x + ph.y * hV + fill) + mix(cUp, vec3(dot(cUp, vec3(0.2126, 0.7152, 0.0722))), grey) * aU + lutMu(3, muS) * aL + nightL * (aU + 0.35 * aL);
    a *= pc.k * byNight(muS);
    outColour = vec4(mix(hazeAt(dir), skyAgX(L), airT(t, hAt)) * a, 1.0 - a);
}
