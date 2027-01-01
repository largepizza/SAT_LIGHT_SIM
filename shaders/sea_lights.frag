#version 450
#extension GL_EXT_control_flow_attributes : enable
// ── sea_lights.frag — the mirrors' light on water (2027-01-01): docs/subsystems/terrain.md "Lights on water" ──
// Every pixel of water mirrors its view ray in the waves that stand there and reads the map of the flares and beams (sea_map.comp) in
// that direction, as the eye would: the shape, place and motion of the glints are the waves' own. Nothing is drawn per source.
//   The waves a pixel can show tilt it: the sky pass's field (include/sea_waves.glsl, traced as there) and short ripples
// (include/sea_ripples.glsl). Those it cannot are a distribution of slopes about that: part of it a mean over the distribution, part of
// it a few facets with a place on the sea, which lean with time (they flash, as real ones do).
// tools/sea_bench holds the same model against a path-traced sea.
//   Into the glare's float sum (water_points.frag's render pass): after the sky's temporal resolve, which would smear the glints.
#include "common.glsl"
#include "terrain.glsl"
#include "atmosphere.glsl"
#include "cloud_occlusion.glsl"
#include "depth.glsl"
#include "mesh_hide.glsl"
#include "sea_glitter.glsl"
#include "sea_ripples.glsl"
#define CLOUD_PARAMS_SET 1
#define CLOUD_PARAMS_BINDING 11
#include "cloud_params.glsl"
layout(set = 0, binding = 5) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 6) uniform sampler2D cloudTargetB;
layout(set = 0, binding = 7) uniform sampler2D sceneDepthTex;
layout(set = 1, binding = 2) uniform sampler2D earthSpecTex;
layout(set = 1, binding = 3) uniform sampler2D earthElevTex;
layout(std430, set = 1, binding = 5) readonly buffer TerrainFrame { vec4 terrainFrame; };   // (== water_points.comp's)
layout(set = 1, binding = 6, rgba16f) uniform readonly image2D landImg;                     // water_land.comp's skylines
layout(set = 1, binding = 9) uniform sampler2D seaMap;
layout(set = 1, binding = 10) uniform samplerCube earthCloudsCube;
layout(std430, set = 1, binding = 12) readonly buffer CV2Flash {
    layout(offset = 27824752) uvec2 cv2BvGround[4 * 128 * 128];
    layout(offset = 28349040) vec4  cv2BvHdr[4 * 4];
};
layout(std140, set = 1, binding = 13) uniform CloudsV2 {
    layout(offset = 688)  vec4 beam;
    layout(offset = 1776) vec4 tone;
} cv2;
#include "sky_agx.glsl"
#include "beam_ground.glsl"
#include "sea_waves.glsl"
layout(push_constant) uniform PC {
    vec4  camX, camY, camZ;   // the camera's right, up and back in ENU; w: tan(half the height's angle) x aspect, that, a pixel (rad)
    vec4  sun;                // its direction (ENU), w the sine of its elevation
    vec4  obsECEFDir;         // w the exposure
    float waveTime, clock;    // s: the sky pass's for the field, and the ripples' own (real time x 4 at most, wraps at kRipClock)
    float landK, gain;        // > 0: landImg is this frame's; the night's, the height's and the setting's share
} pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

const float kFootL = 0.7;     // the lights' own footprint filter of the waves (x a pixel): finer than the sky's, no temporal resolve follows

float fresnel(float c) { float s = 1.0 - clamp(c, 0.0, 1.0), s2 = s * s; return 0.02 + 0.98 * s2 * s2 * s; }
uint hashU(uint h) { h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16; return h; }

vec2  gPe;                    // the water point from the eye's foot (m, east and north)
float gSky, gSkyW;            // the skyline of the land from there (rad; 0 = none) and a pixel
// The map about w, blurred by an ellipse: sigma ra (rad) in the plane of w and the vertical, rc across it. Under the skyline: nothing.
vec4 mapAt(vec3 w, float ra, float rc)
{
    float open = gSky > 0.0 ? smoothstep(-1.0, 1.0, (w.z - gSky) / max(1.5 * ra, gSkyW)) : 1.0;
    if (open <= 0.0) return vec4(0.0);
    w = normalize(w + vec3(gPe * (max(w.z, 0.0) / kGlitSatM), 0.0));   // (the map is the eye's sky: a far point's is shifted)
    w.z = max(w.z, 0.0);
    vec2  q = w.xy / (1.0 + w.z);
    float px = float(kSeaMapN) * 0.25 * (1.0 + dot(q, q));             // texels a radian
    float lq = length(q);
    vec2  r = lq > 1e-5 ? q / lq : vec2(1.0, 0.0);
    float a = max(ra * px * 1.25, 1.0), b = max(rc * px * 1.25, max(1.0, a / 16.0));
    return textureGrad(seaMap, q * 0.5 + 0.5, r * (a / float(kSeaMapN)), vec2(-r.y, r.x) * (b / float(kSeaMapN))) * open;
}

// The ripples' slope at p (m, in the field's frame), each wave as far as the pixel (fx across the view, fa along it, m) can show it;
// left = the slope variance (both axes) of what it cannot. var = all of them.
vec2 rippleSlope(vec2 p, float fx, float fa, vec2 hz, float var, out float left)
{
    const vec2 cell = vec2(1.0 / (0.75 * kSeaFreq), 1.0 / kSeaFreq);
    vec2  s = vec2(0.0), u = fract(p / cell);
    float each = var / float(kRipN), am = sqrt(2.0 * each);
    left = 0.0;
    [[dont_unroll]] for (int i = 0; i < kRipN; ++i) {
        vec2  k = kRip[i].xy * 6.2831853 / cell;
        float ka = dot(k, hz) * fa, kx = (k.y * hz.x - k.x * hz.y) * fx, e = (ka * ka + kx * kx) * 0.08;
        if (e > 4.0) { left += each; continue; }
        float w = exp(-e);
        left += each * (1.0 - w * w);
        s += normalize(k) * (am * w * cos(6.2831853 * (fract(dot(kRip[i].xy, u)) + kRip[i].z - fract(kRip[i].w * (pc.clock / kRipClock)))));
    }
    return s;
}

vec3 rayAt(vec2 at)
{
    vec2 nd = at * 2.0 - 1.0;
    return normalize(pc.camX.xyz * (nd.x * pc.camX.w) - pc.camY.xyz * (nd.y * pc.camY.w) - pc.camZ.xyz);
}
// The share of this pixel that is water, by the frame's own surface (the skyline pass marks it; the sea's level is water wherever it is
// drawn: the water map has not got every fjord), and the skyline there. lake: the water map's level says so.
float waterAt(vec2 at, float eyeH, bool lake, out float E)
{
    ivec2 hs = textureSize(sceneDepthTex, 0), full = imageSize(landImg);
    int   qy = (full.y * 3 + 7) / 8, y0 = qy + (qy + 1) / 2, nR = full.y - y0;   // (== water_land.comp wlTexel)
    vec2  q  = at * vec2(hs) - 0.5;
    ivec2 q0 = ivec2(floor(q));
    vec2  f  = q - vec2(q0), e = vec2(0.0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1), p = clamp(q0 + o, ivec2(0), hs - 1);
        float a = pc.landK > 0.0 ? imageLoad(landImg, ivec2(p.x + (p.y / nR) * hs.x, y0 + p.y % nR)).a : 0.0;
        if (a == 0.0 && !lake) {
            vec3  r = rayAt((vec2(p) + 0.5) / vec2(hs));
            float t = texelFetch(sceneDepthTex, p, 0).r;
            if (t < 0.5 * kNoSurfaceT && abs(eyeH + r.z * t + dot(r.xy, r.xy) * t * t / (2.0 * R_EARTH)) < 0.1 + 3.0e-6 * t) a = -1.0;
        }
        if (a != 0.0) e += vec2(max(a, 0.0), 1.0) * ((o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y));
    }
    E = e.y > 0.0 ? e.x / e.y : 0.0;
    return e.y;
}

void main()
{
    vec3 d = rayAt(uv);
    if (d.z > 0.0) discard;
    vec4 any4 = textureLod(seaMap, vec2(0.5), 20.0);                    // (the last level: what there is at all)
    bool beams = any4.x > 0.0, flares = any4.y + any4.z + any4.w > 0.0;
    if (!beams && !flares) discard;

    // The water under this pixel: its level from the water map, the sea-level sphere first.
    float eyeH = terrainFrame.x + 2.0, h = eyeH, lev = 0.0, t = 0.0;
    vec3  eX, eY, eZ;
    enuBasis(pc.obsECEFDir.xyz, eX, eY, eZ);
    vec2  wm = vec2(0.0), uvS = vec2(0.0);
    float tD = textureLod(sceneDepthTex, uv, 0.0).r;
    if (tD > 0.5 * kNoSurfaceT) discard;
    {
        vec3 p = vec3(d.xy * tD, R_EARTH + eyeH + d.z * tD);
        uvS = posToUV(p.x * eX + p.y * eY + p.z * eZ);
        wm  = textureLod(earthSpecTex, uvS, 0.0).rg;
    }
    // The sea where the frame draws its level, whatever the map says; else a lake by the map (the sea's level byte is 15), at its drawn level.
    bool lake = wm.g > 15.5 / 255.0 && wm.r > 0.5 && abs(eyeH + d.z * tD + dot(d.xy, d.xy) * tD * tD / (2.0 * R_EARTH)) > 0.1 + 3.0e-6 * tD;
    if (lake) {
        lev = max(wm.g * kElevRange - kElevOffset, 0.0);
        if (abs(lev - terrainFrame.z) < 2.5 / 255.0 * kElevRange) lev = terrainFrame.z;
    }
    h = eyeH - lev;
    if (h < 0.05) discard;
    float mb = -(R_EARTH + eyeH) * d.z, c0 = h * (2.0 * (R_EARTH + lev) + h), disc = mb * mb - c0;
    if (disc <= 0.0) discard;
    t = c0 / (mb + sqrt(disc));
    float E = 0.0, share = 1.0;
    share = waterAt(uv, eyeH, lake, E);
    if (pc.landK <= 0.0 && lake) share = smoothstep(0.497, 0.503, wm.r) * step(0.9 * t, tD);   // (a lake, nothing marks it)
    share *= 1.0 - smoothstep(200000.0, 400000.0, t);
    if (share <= 0.002) discard;
    if (behindMesh(uv, t)) discard;

    // The sea there (sat_sky.frag's ocean branch).
    vec3  hit = vec3(0.0, 0.0, R_EARTH + eyeH) + d * t, up = normalize(hit);
    float day = smoothstep(-0.03, 0.02, dot(up, pc.sun.xyz));
    if (day >= 1.0) discard;
    vec3  dE = normalize(hit.x * eX + hit.y * eY + hit.z * eZ);
    float state = oceanSeaState(dE), breeze = 1.0, offM = (wm.r - 0.5) * 2.0 * kShoreSdfMaxM;
    if (lake)
        breeze = max(max(0.15 * smoothstep(-0.1, 0.2, pc.sun.w), smoothstep(1.3, 2.2, state)), smoothstep(5000.0, 18000.0, offM));
    else if (pc.sun.w < 0.2 && t < 100000.0 && offM < 14000.0)
        breeze = shelterBreeze(seaShelter(earthSpecTex, uvS, offM), pc.sun.w, state);
    gSeaAmp    = state * mix(0.005, 1.0, breeze);
    gSeaChoppy = clamp((state - 1.0) * 1.2, -1.2, 2.0);
    if (t < 20000.0 && offM > -2500.0) gSeaAmp *= mix(0.4, 1.0, smoothstep(0.0, 150.0, offM));
    float ripVar = (0.003 + 0.00512 * 7.0 * clamp(state, 0.2, 2.5)) * mix(0.00015, 1.0, breeze * breeze);

    // The first wave the ray meets, near the eye; the eye lifted clear of the crests, as the sky pass does.
    float seaTime = 1.0 + pc.waveTime * kSeaSpeed;
    vec2  phase = cloud.oceanState.xy;
    if (t < 5000.0 && eyeH - lev < 8000.0) {
        float lift = 0.0, eyeS = h;
        int   nO = clamp(int(cloud.oceanSeaOctaves), 1, 8);
        if (eyeS < 60.0) lift = max(0.0, 0.8 * 2.0 * kSeaHeight * oceanSeaState(eZ) * (1.0 - pow(0.22, clamp(cloud.oceanSeaOctaves, 1.0, 8.0))) / 0.78 + 1.0 - eyeS);
        float eyeT = eyeS + lift, tL = t * eyeT / max(eyeS, 0.05);
        float reach = min(60.0, 2.5 * max(1.0, state) / max(0.05, abs(dot(d, up))));
        float tm = max(tL - reach, 0.05), tx = tL + reach;
        float hm = eyeT + tm * d.z - seaHeight(d.xy * tm + phase, seaTime, nO), hx = eyeT + tx * d.z - seaHeight(d.xy * tx + phase, seaTime, nO);
        if (hx < 0.0) {
            float tA = tm, hA = hm;
            for (int k = 1; k <= 5; ++k) {
                float tk = mix(tL - reach < 0.05 ? 0.05 : tL - reach, tL + reach, float(k) / 5.0);
                float hk = k == 5 ? hx : eyeT + tk * d.z - seaHeight(d.xy * tk + phase, seaTime, nO);
                if (hk < 0.0) { tm = tA; hm = hA; tx = tk; hx = hk; break; }
                tA = tk; hA = hk;
            }
            for (int i = 0; i < 4; ++i) {
                float tk = mix(tm, tx, hm / (hm - hx)), hk = eyeT + tk * d.z - seaHeight(d.xy * tk + phase, seaTime, nO);
                if (hk < 0.0) { tx = tk; hx = hk; } else { tm = tk; hm = hk; }
                if (abs(hk) < 0.002) break;
            }
            t = mix(tm, tx, hm / (hm - hx));
        }
    }
    gPe = d.xy * t;
    vec2  q  = gPe + phase;
    vec3  dL = normalize(vec3(d.xy, d.z + length(d.xy) * t / R_EARTH));  // the view ray over the water's own level
    float fx = pc.camZ.w * t, fa = fx / max(-dL.z, 0.01);                // a pixel on the water, across the view and along it (m)
    vec2  hz = d.xy / max(length(d.xy), 1e-6);

    float foot = fa * kFootL, e = max(0.06, 0.5 * foot);
    vec2  sl = vec2(0.0);
    gSeaFootM = foot;
    if (foot < 17.0) {
        int   nD = clamp(int(cloud.oceanDetailOctaves), 1, 8);
        float h0 = seaHeight(q, seaTime, nD);
        sl = vec2(seaHeight(q + vec2(e, 0.0), seaTime, nD) - h0, seaHeight(q + vec2(0.0, e), seaTime, nD) - h0) / e;
    }
    gSeaFootM = 0.0;
    float left;
    sl += rippleSlope(q, fx, fa, hz, ripVar, left);
    float s2 = max(seaLostVar(foot, e, 0.0) + left, 0.0) + 1e-6;
    vec3  n  = normalize(vec3(-sl, 1.0));
    float nv = -dot(n, dL);
    if (nv < 0.03) {                                                     // leans away from the eye: turned to its edge
        n  = normalize(n + (0.03 - nv) * -dL);
        sl = -n.xy / max(n.z, 0.05);
        nv = max(-dot(n, dL), 0.03);
    }
#ifdef DSL
    sl = vec2(0.0); n = vec3(0,0,1); nv = max(-dL.z,0.03);
#endif
    float pix = pc.camZ.w, sg = sqrt(0.5 * s2), nu = max(n.z, 0.05);
    gSky = pc.landK > 0.0 ? sin(E) : 0.0;
    gSkyW = pix * 2.0;

    // The mean over the slopes N(sl, s2 / 2 an axis) a pixel cannot show. Along the view a slope turns the mirrored ray by twice
    // itself, across it by 2 sin(depression): a few places along the view, each read as an ellipse. (This sea's: a peaked middle, long tails.)
    vec4  mean = vec4(0.0);
    float wm0 = 0.0;
    [[dont_unroll]] for (int k = 0; k < 9; ++k) {
        float z = (float(k) - 4.0) * 0.85, g = exp(-0.69 * z * z) + 0.16 * exp(-0.20 * z * z);
        vec2  tt = sl + hz * (z * sg);
        float ln = sqrt(1.0 + dot(tt, tt));
        vec3  f  = vec3(-tt, 1.0) / ln;
        float c  = -dot(f, dL);
        wm0 += g;
        if (c <= 0.0) continue;
        vec3  w = dL + 2.0 * c * f;
        if (w.z <= 0.0) continue;
        mean += mapAt(w, max(0.9 * sg, pix), max(2.0 * sg * c, pix)) * (g * fresnel(c) * c * ln);
    }
    mean /= wm0;

    // The same slopes as facets: on lattices of cells two pixels wide that lie on the sea, two of a cell's facets, which lean round.
    vec4  spark = vec4(0.0);
    float az = atan(hz.y, hz.x) / 0.39269908, o0 = floor(az), fo = az - o0;
    [[dont_unroll]] for (int j = 0; j < 4; ++j) {
        float oj = o0 + float(j & 1), th = oj * 0.39269908;
        vec2  ax = vec2(cos(th), sin(th));
        float cd = abs(dot(ax, hz)), sd = sqrt(max(1.0 - cd * cd, 0.0));
        float lu = log2(max(8.0 * sqrt(fa * fa * cd * cd + fx * fx * sd * sd), 0.03125));     // (2 pixels / 0.25 m)
        float lv = log2(max(8.0 * sqrt(fa * fa * sd * sd + fx * fx * cd * cd), 0.03125));
        float fl = 0.5 * (fract(lu) + fract(lv)), ku = floor(lu) + float(j >> 1), kv = floor(lv) + float(j >> 1);
        vec2  cu = vec2(dot(q, ax), dot(q, vec2(-ax.y, ax.x))) / (0.25 * exp2(vec2(ku, kv)));
        vec4  acc = vec4(0.0);
        for (int k = 0; k < 2; ++k) {
            // (each on its own lattice, and dark at its cell's edge, so that no edge shows: the mean of the shape is 1)
            vec2  ck = k == 0 ? cu : vec2(0.8 * cu.x + 0.6 * cu.y, 0.8 * cu.y - 0.6 * cu.x) + 0.5;
            ck.x += float(hashU(uint(int(floor(ck.y))) * 0x9e3779b9u + uint(j * 2 + k)) & 0xFFFFu) / 65536.0;   // (each row shifted: no grid to see)
            ivec2 id = ivec2(floor(ck));
            uint  hh = hashU(uint(id.x) * 0x8da6b343u ^ uint(id.y) * 0xd8163841u
                             ^ (uint(ku + 7.0) * 0xcb1ab31fu + uint(kv + 7.0) * 0x165667b1u + uint((int(oj) & 15) * 2 + k) * 0x27d4eb2du));
            uint  h2 = hashU(hh * 0x9e3779b9u + 0x632be5abu);
            vec4  u  = (vec4(float(hh & 0xFFFFu), float(hh >> 16), float(h2 & 0xFFFFu), float(h2 >> 16)) + 0.5) / 65536.0;
            uint  h3 = hashU(h2 + 0x9e3779b9u);
            vec2  ce = exp2(vec2(float(h3 & 0xFFFFu), float(h3 >> 16)) / 65536.0 * 3.0 - 1.5), fr = fract(ck), den = fr + ce * (1.0 - fr);
            vec2  sh = sin(3.1415927 * fr / den);  sh *= sh * ce / (den * den);                // (its middle anywhere: no rows; the mean still 1)
            float turns = floor((0.6 + 1.8 * u.z) * (kRipClock / 6.2831853) + 0.5);            // (whole ones: the clock wraps)
            float a  = 6.2831853 * (u.y + (u.w < 0.5 ? -1.0 : 1.0) * fract(turns * (pc.clock / kRipClock)));
            vec2  tt = sl + sqrt(-s2 * 0.8 * log(1.0 - 0.5 * (float(k) + u.x) * 0.99999)) * vec2(cos(a), sin(a));
            float ln = sqrt(1.0 + dot(tt, tt));
            vec3  f  = vec3(-tt, 1.0) / ln;
            float c  = -dot(f, dL);
            if (c <= 0.0) continue;
            vec3  w = dL + 2.0 * c * f;
            if (w.z <= 0.0) continue;
            acc += mapAt(w, max(0.894 * sg, pix), max(0.894 * sg * c, pix)) * (fresnel(c) * c * ln * 4.0 * sh.x * sh.y);
        }
        spark += acc * (((j & 1) == 0 ? 1.0 - fo : fo) * ((j >> 1) == 0 ? 1.0 - fl : fl) * 0.5);
    }
    // What the eye sees of the patch: its facets hide each other (Smith; 1.2 = this sea's peaked crests).
    float av = nv / sqrt(max(1.2 * s2 * (1.0 - nv * nv), 1e-8));
    float gv = av < 1.6 ? (3.535 * av + 2.181 * av * av) / (1.0 + 2.276 * av + 2.577 * av * av) : 1.0;
#ifndef DSP
#define DSP 0.6
#endif
    vec4  m  = mix(mean, spark, DSP) * (PI * gv * nu / nv / kSeaMapScale);   // (x pi: the sky pass's units, white paper at irradiance 1 = 1)

    vec3  L = m.yzw;
    if (m.x > 0.0) {
        float bE, bEp; vec3 bL;
        if (bvGroundLight(vec3(gPe, hit.z - R_EARTH - eyeH), bE, bEp, bL))
            L += vec3(1.0, 0.97, 0.92) * bvAirTint(dot(bL, up), 0.0, cloud.atmosRayleighGain) * (m.x * bE * cv2.beam.z);
    }
    // The air and the clouds between the water and the eye.
    float col = max(h, 1.0);
    vec3  tau = BETA_R_BASE * cloud.atmosRayleighGain * (H_R * (1.0 - exp(-col / H_R)) * t / col)
              + vec3(BETA_M_BASE * cloud.atmosMieGain * 1.1 * (H_M * (1.0 - exp(-col / H_M)) * t / col));
    L *= exp(-tau) * (pc.gain * (1.0 - day) * share * cloudPointVisibilityAt(cloudTargetA, cloudTargetB, uv, t, 1.0));
    vec3  v = cv2.tone.x > 0.5 ? skyAgX(L * pc.obsECEFDir.w) : vec3(1.0) - exp(-L * pc.obsECEFDir.w);
    if (any(isnan(v)) || any(isinf(v))) discard;
#ifdef DBS
    v = vec3(sl * 2.0 + 0.5, 0.0);
#endif
    outColor = vec4(v, 0.0);
}
