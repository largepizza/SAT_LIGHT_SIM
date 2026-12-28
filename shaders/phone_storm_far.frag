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
layout(location = 2) flat in vec3 vWind;
layout(location = 3) flat in ivec3 vNext;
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
// Tower i and the ones it has grown into, one body (the desktop's smooth union, over 1500 m): each for itself, a cluster was a stack of discs, every one with a wall.
// zeta: the height in it; inner: how deep under its head, of its radius; way: how far to it at the soonest.
void one(int i, vec3 p, vec3 dir, out float m, out float zeta, out float inner, out float way)
{
    float lat;
    m = pstTower(i, p, zeta, lat);
    inner = -lat / pst.ta[i].w;
    // (beside it the way across, over it the way down to its top)
    way = m > -2600.0 ? -0.6 * m : max(0.7 * (lat - 2000.0), 0.9 * (zeta > 1.0 ? (zeta - 1.0) * (pst.tc[i].w - pst.tb[i].w) / max(-dot(dir, pst.tb[i].xyz), 0.05) : 0.0) - 500.0);
}
float bodyAt(int i, vec3 p, vec3 dir, out float zeta, out float inner, out float way)
{
    float m, z, n, w, k;
    one(i, p, dir, m, zeta, inner, way);
    [[dont_unroll]] for (int j = 0; j < 3; ++j) {
        if (vNext[j] < 0) break;
        one(vNext[j], p, dir, k, z, n, w);
        k -= 6000.0 * (1.0 - pst.te[vNext[j]].y);
        float h = clamp(0.5 + (k - m) * (0.5 / 1500.0), 0.0, 1.0);
        zeta = mix(zeta, z, h);
        m = mix(m, k, h) + 1500.0 * h * (1.0 - h);
        inner = max(inner, n);
        way = min(way, w);
    }
    return m;
}
float tower(int i, vec3 p, vec3 dir, float fp, out float zeta, out float inner, out float way, out float rel)
{
    float m = bodyAt(i, p, dir, zeta, inner, way);
    rel = 0.0;
    if (m <= -2600.0) return m;
    float k = smoothstep(-0.05, 0.12, zeta) * (1.0 - 0.4 * smoothstep(0.85, 1.0, zeta) * pst.td[i].x);
    m += lobes(p, fp, rel) * k;
    way = m > -2600.0 ? -0.6 * m : way;
    rel *= k;
    return m;
}

float grain(vec3 u, float lod) { vec4 s = textureLod(billowTex, u, lod); return s.g * 0.6 + s.b * 0.25 + s.a * 0.15 - 0.47; }
// An anvil from over it. rag: how much further in its outline lies here (the lobes, 0 on average). It reaches further downwind and thins out there;
// against the wind its edge is steep. x how much of it (0..1), y its thickness (m).
vec2 anvilTop(int i, vec3 p, float rag)
{
    vec4  b = pst.sb[i], c = pst.sc[i], d = pst.sd[i];
    vec3  q = p - pst.sa[i].xyz, o = q - c.xyz * dot(q, c.xyz);
    float s = clamp(dot(o, b.xyz) / max(dot(b.xyz, b.xyz), 1.0), 0.0, 1.0), r = mix(pst.sa[i].w, b.w, s);
    o -= b.xyz * s;
    float l = length(o), side = dot(o, vWind) / max(l, 0.3 * r);
    float x = l / r * (1.0 - 0.25 * side) + rag * smoothstep(0.1, 0.8, l / r);
    float u = 1.0 - smoothstep(mix(0.8, 0.35, 0.5 + 0.5 * side), 1.15, x);
    u *= d.w > 0.0 ? smoothstep(0.6 * d.w, 1.2 * d.w, l) : 1.0;
    return vec2(u, d.x * mix(0.25, 1.0, u * u));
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
            // (as thin at its edge as the anvil is: a plain one made a grey rim round it)
            vec3 q = g + pcl.sun.xyz * ((pst.sc[i].w - 0.5 * pst.sd[i].x - 1500.0) / max(muS, 0.12));
            vec2 s = anvilTop(i, q, 2.2 * grain(inClouds(q - pst.sa[i].xyz) * (0.4 * cv2.anchorStorm.w), log2(max(pc.pix * t * 51.0 * cv2.anchorStorm.w, 1.0))));
            od = s.x * s.x * pst.k.y * s.y * pst.sd[i].y * 0.4 / max(muS, 0.2);
        }
        a = 0.6 * (1.0 - exp(-0.35 * od)) * smoothstep(0.02, 0.15, muS) * dot(airT(t, 1000.0), vec3(0.2126, 0.7152, 0.0722)) * smoothstep(0.02, 0.1, -dot(dir, up)) * pc.k;
        if (a < 0.004) discard;
        outColour = vec4(0.0, 0.0, 0.0, 1.0 - a);
        return;
    }
    float t = 0.0, od = 0.0, aU = 0.6, aL = 0.0, grey = 0.6, fill = 0.0, hAt = 9300.0, hV = 0.75, body = 1.0;
    vec3  p = vP;
    if (kind == 2) {
        vec3  c = pst.ta[i].xyz + pst.tb[i].xyz * pst.te[i].z + pst.tc[i].xyz * (0.5 * pst.td[i].z), q = c - eye;
        float R = pst.td[i].w, b = dot(q, dir), s = b * b - dot(q, q) + R * R;
        if (s <= 0.0) discard;
        s = sqrt(s);
        float t1 = b + s, fp = pc.pix * b, m = -1e9, best = -1e9, rel = 0.0, zeta = 0.0, inner, way, tB = 0.0, was = -1.0;
        bool  hit = false;
        if (tG > 0.0) t1 = min(t1, tG);
        t = b - s;
        // (from before the first of them: from its own sphere on, a walk began inside a neighbour)
        [[dont_unroll]] for (int j = 0; j < 3; ++j) {
            int   n = vNext[j];
            if (n < 0) break;
            vec3  e = pst.ta[n].xyz + pst.tb[n].xyz * pst.te[n].z + pst.tc[n].xyz * (0.5 * pst.td[n].z) - eye;
            float c0 = dot(e, dir), c1 = c0 * c0 - dot(e, e) + pst.td[n].w * pst.td[n].w;
            if (c1 > 0.0) t = min(t, c0 - sqrt(c1));
        }
        t = max(t, 0.0);
        [[dont_unroll]] for (int k = 0; k < 24; ++k) {
            if (t > t1) break;
            p = eye + dir * t;
            m = tower(i, p, dir, fp, zeta, inner, way, rel);
            if (m > best) { best = m; tB = t; }
            if (m > 0.0) { hit = true; break; }
            was = t;
            t += max(way, max(250.0, fp));
        }
        if (hit && was >= 0.0) {
            // (the face is between the last two places: without this the picture has the steps of the walk in it)
            float t0 = was, tE = t;
            [[dont_unroll]] for (int k = 0; k < 5; ++k) {
                t = 0.5 * (t0 + tE);
                p = eye + dir * t;
                if (tower(i, p, dir, fp, zeta, inner, way, rel) > 0.0) tE = t; else t0 = t;
            }
            tB = tE;
        }
        // (one whose turns ran out just over a flat top is on it)
        a = (hit ? 1.0 : clamp((t > t1 ? 1.0 : 2.0) + best / max(1.5 * fp, t > t1 ? 120.0 : 500.0), 0.0, 1.0)) * pst.te[i].y;
        if (a < 0.01) discard;
        t = tB;
        p = eye + dir * t;
        float r0, r1, z1, n1, w1, s1 = max(800.0, 1.5 * fp), s2 = max(1100.0, 3.0 * fp), m0 = tower(i, p, dir, max(fp, 700.0), zeta, inner, way, r0);
        float m1 = tower(i, p + key * s1, dir, max(fp, 700.0), z1, n1, w1, r1) - m0, m2 = tower(i, p + key * s2, dir, 2.0 * fp, z1, n1, w1, r1), m3 = bodyAt(i, p + key * 3500.0, dir, z1, n1, w1);
        // (how the face stands to the light, then what is in the way further on)
        od = min(0.4 + 1.6 * smoothstep(-1.2, 1.0, m1 / s1) + pst.k.x * (150.0 * smoothstep(-200.0, 1400.0, m1 * (300.0 / s1)) + 900.0 * smoothstep(-1400.0, 2600.0, m2) + 2500.0 * smoothstep(-2400.0, 2800.0, m3)), 22.0);
        float open = mix(0.3, 1.0, smoothstep(-0.7, 0.6, r0));
        zeta = clamp(zeta, 0.0, 1.0);
        // (over a head the light has gone the deeper into it the nearer its middle: toward its rim, and in its hollows, more of it is lost at the sides)
        body = mix(1.0, mix(0.62, 0.92, smoothstep(0.0, 0.55, inner) * (0.6 + 0.4 * smoothstep(-0.6, 0.4, r0))), smoothstep(0.5, 0.85, zeta) * smoothstep(0.1, 0.5, dot(pst.tb[i].xyz, key)));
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
        float ld = log2(max(fp * 192.0 * cv2.anchorStorm.w, 1.0)), n = grain(u, ld), lowK = 1.0 - smoothstep(0.02, 0.25, dot(normalize(vec3(p.xy, kPclR + p.z)), key)), soft = (1.0 - 0.75 * smoothstep(300.0, 1500.0, fp)) * (1.0 - 0.9 * lowK);   // (from far off, and before the dark ground of dusk, a veil and not its fibres: patches of their own hue)
        // The masses it is made of, tens of km across: they tear its outline and stand up out of its top.
        vec3  uB = (q - inClouds(vWind) * (0.4 * dot(q, inClouds(vWind)))) * (0.4 * cv2.anchorStorm.w);
        float lb = log2(max(fp * 51.0 * cv2.anchorStorm.w, 1.0)), nB = grain(uB, lb), nM = grain(uB * 3.1 + vec3(0.37, 0.61, 0.13), lb + 1.63);
        vec2  v = anvilTop(i, p, 2.2 * nB + 1.2 * nM + (1.0 + 1.5 * pst.sd[i].z) * n * soft);
        vec3  up = normalize(vec3(p.xy, kPclR + p.z)), kL = inClouds(key - up * dot(up, key));
        float mu = max(-dot(dir, up), 0.1), muK = max(dot(up, key), 0.12), tau = v.x * v.x * pst.k.y * pst.sd[i].y * v.y * 3.75;   // (as thick as it is there: a quarter at its edge. Five times the thin ice: the desktop's shield covers half of what is below)
        a = (1.0 - exp(-0.7 * tau / mu)) * smoothstep(0.0, 0.06, -dot(dir, up));     // (what goes through it goes on nearly straight. Not on its last row before the sky: phone_cloud_far.comp's dotted line)
        if (a < 0.004) discard;
        // The light on their slopes, and less of the sky between them.
        float n1 = grain(u + kL * (max(700.0, 2.0 * fp) * 1.5 * cv2.anchorStorm.w), ld), nB1 = grain(uB + kL * (6000.0 * 0.4 * cv2.anchorStorm.w), lb), thick = smoothstep(0.2, 0.8, v.x);
        float hill = 1.0 - smoothstep(-0.13, 0.1, nB + 0.5 * nM + 0.25 * soft * n);
        od = clamp(0.35 * min(tau, 2.0) / muK + ((5.0 * soft * (n1 - n) + 12.0 * (nB1 - nB)) / muK * smoothstep(0.0, 0.25, dot(up, key)) + 1.2 * hill) * thick, 0.05, 8.0);
        aU = 0.9 - 0.45 * hill * thick;
        hV = min(1.0 - exp(-0.45 * tau / mu), 0.75);                // (what scatters many times grows with the depth: a thin veil has little of it)
        hV = max(hV, 0.35 * smoothstep(0.0, 0.5, tau));             // (over a deck its thin edge is lit from below too, not a grey rim)
        aL = 0.15;
    }
    vec3  up = normalize(vec3(p.xy, kPclR + p.z)), nightL = texelFetch(lutTex, ivec2(0, 5), 0).rgb;
    float muS = dot(up, pcl.sun.xyz);
    vec3  cKey = pcl.key.w > 0.5 ? sunHigh(muS) : lutMu(4, dot(up, pcl.moon.xyz)) * (1.0 - smoothstep(-0.12, 0.0, muS)), cUp = lutMu(2, muS), ph = lutPh(dot(dir, key), od).rgb;
    L = body * cKey * (ph.x + ph.y * hV + fill) + mix(cUp, vec3(dot(cUp, vec3(0.2126, 0.7152, 0.0722))), grey) * aU + lutMu(3, muS) * aL + nightL * (aU + 0.35 * aL);
    a *= pc.k * byNight(muS);
    outColour = vec4(mix(hazeAt(dir), skyAgX(L), airT(t, hAt)) * a, 1.0 - a);
}
