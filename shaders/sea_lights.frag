#version 450
#extension GL_EXT_control_flow_attributes : enable
// ── sea_lights.frag — the mirrors' light on water (2027-01-01): docs/subsystems/terrain.md "Lights on water" ──
// Every pixel of water mirrors its view ray in the waves that stand there and reads the map of the flares and beams (sea_map.comp) in
// that direction, as the eye would: the shape, place and motion of the glints are the waves' own. Nothing is drawn per source.
//   The waves a pixel can show tilt it (sea_slopes.comp). Those it cannot are a distribution of slopes about that: part of it a mean over the distribution, part of
// it a few facets with a place on the sea, which lean with time (they flash, as real ones do).
// tools/sea_bench holds the same model against a path-traced sea.
//   Into the glare's float sum (water_points.frag's render pass): after the sky's temporal resolve, which would smear the glints.
#include "common.glsl"
#include "atmosphere.glsl"
#include "cloud_occlusion.glsl"
#include "sea_glitter.glsl"
#include "sea_ripples.glsl"
#define CLOUD_PARAMS_SET 1
#define CLOUD_PARAMS_BINDING 11
#include "cloud_params.glsl"
layout(set = 0, binding = 5) uniform sampler2D cloudTargetA;
layout(set = 0, binding = 6) uniform sampler2D cloudTargetB;
layout(set = 1, binding = 9) uniform sampler2D seaMap;
layout(set = 0, binding = 7) uniform sampler2D sceneDepthTex;
layout(set = 1, binding = 6, rgba16f) uniform readonly image2D landImg;                     // water_land.comp's skylines
layout(set = 1, binding = 17) uniform sampler2D seaSlopeTex;   // sea_slopes.comp
layout(set = 1, binding = 18) uniform sampler2D seaDistTex;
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
#include "sea_lights_pc.glsl"
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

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

// The land's skyline from the water of this pixel (rad; 0 = none).
float skylineAt(vec2 at)
{
    ivec2 hs = textureSize(sceneDepthTex, 0), full = imageSize(landImg);
    int   qy = (full.y * 3 + 7) / 8, y0 = qy + (qy + 1) / 2, nR = full.y - y0;   // (== water_land.comp wlTexel)
    vec2  q  = at * vec2(hs) - 0.5, e = vec2(0.0);
    ivec2 q0 = ivec2(floor(q));
    vec2  f  = q - vec2(q0);
    for (int k = 0; k < 4; ++k) {
        ivec2 o = ivec2(k & 1, k >> 1), p = clamp(q0 + o, ivec2(0), hs - 1);
        float a = imageLoad(landImg, ivec2(p.x + (p.y / nR) * hs.x, y0 + p.y % nR)).a;
        if (a != 0.0) e += vec2(max(a, 0.0), 1.0) * ((o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y));
    }
    return e.y > 0.0 ? e.x / e.y : 0.0;
}

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    vec4  sv = texelFetch(seaSlopeTex, at, 0);
    if (sv.w <= 0.002) discard;
    vec4 any4 = textureLod(seaMap, vec2(0.5), 20.0);                    // (the last level: what there is at all)
    if (any4.x + any4.y + any4.z + any4.w <= 0.0) discard;
    vec2  nd = uv * 2.0 - 1.0;
    vec3  d  = normalize(pc.camX.xyz * (nd.x * pc.camX.w) - pc.camY.xyz * (nd.y * pc.camY.w) - pc.camZ.xyz);
    float t  = texelFetch(seaDistTex, at, 0).r, s2 = sv.z;
    gPe = d.xy * t;
    vec2  sl = sv.xy, q = gPe + cloud.oceanState.xy;
    vec3  up = normalize(vec3(gPe, R_EARTH)), dL = normalize(vec3(d.xy, d.z + length(d.xy) * t / R_EARTH));  // the view ray over the water's own level
    float fx = pc.camZ.w * t, fa = fx / max(-dL.z, 0.01);                // a pixel on the water, across the view and along it (m)
    vec2  hz = d.xy / max(length(d.xy), 1e-6);
    vec3  n  = normalize(vec3(-sl, 1.0));
    float nv = max(-dot(n, dL), 0.03);
    float pix = pc.camZ.w, sg = sqrt(0.5 * s2), nu = max(n.z, 0.05);
    gSky = pc.landK > 0.0 ? sin(skylineAt(uv)) : 0.0;
    gSkyW = pix * 2.0;

    // Nothing in the part of the sky these slopes can mirror (4.5 sd, one wide look): most water.
    {
        vec3  w0 = normalize(dL + 2.0 * nv * n + vec3(gPe / kGlitSatM, 0.0));
        w0.z = max(w0.z, 0.0);
        vec2  q0 = w0.xy / (1.0 + w0.z);
        float r0 = (9.0 * sg + 4.0 * pix) * float(kSeaMapN) * 0.25 * (1.0 + dot(q0, q0));
        if (dot(textureLod(seaMap, q0 * 0.5 + 0.5, log2(max(2.0 * r0, 1.0))), vec4(1.0)) <= 1e-7 * dot(any4, vec4(1.0))) discard;
    }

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

    // The same slopes as facets: on lattices of cells 1.5 to 3 pixels wide that lie on the sea, two of a cell's facets, which lean round.
    vec4  spark = vec4(0.0);
    float az = atan(hz.y, hz.x) / 0.39269908, o0 = floor(az), fo = az - o0;
    [[dont_unroll]] for (int j = 0; j < 4; ++j) {
        float oj = o0 + float(j & 1), th = oj * 0.39269908;
        vec2  ax = vec2(cos(th), sin(th));
        float cd = abs(dot(ax, hz)), sd = sqrt(max(1.0 - cd * cd, 0.0));
        float lu = log2(max(6.0 * sqrt(fa * fa * cd * cd + fx * fx * sd * sd), 0.03125));     // (1.5 pixels / 0.25 m)
        float lv = log2(max(6.0 * sqrt(fa * fa * sd * sd + fx * fx * cd * cd), 0.03125));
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
    // (A pixel far out holds so many facets that single ones no longer show: the light merges into columns.)
    vec4  m  = mix(mean, spark, mix(0.6, 0.12, smoothstep(0.0, 1.0, 0.11 * log2(max(fx * fa, 1.0))))) * (PI * gv * nu / nv / kSeaMapScale);   // (x pi: the sky pass's units, white paper at irradiance 1 = 1)

    vec3  L = m.yzw;
    if (m.x > 0.0) {
        float bE, bEp; vec3 bL;
        if (bvGroundLight(d * t, bE, bEp, bL))
            L += vec3(1.0, 0.97, 0.92) * bvAirTint(dot(bL, up), 0.0, cloud.atmosRayleighGain) * (m.x * bE * cv2.beam.z);
    }
    // The air and the clouds between the water and the eye.
    float col = max(-d.z * t, 1.0);
    vec3  tau = BETA_R_BASE * cloud.atmosRayleighGain * (H_R * (1.0 - exp(-col / H_R)) * t / col)
              + vec3(BETA_M_BASE * cloud.atmosMieGain * 1.1 * (H_M * (1.0 - exp(-col / H_M)) * t / col));
    L *= exp(-tau) * (pc.gain * sv.w * cloudPointVisibilityAt(cloudTargetA, cloudTargetB, uv, t, 1.0));
    vec3  v = cv2.tone.x > 0.5 ? skyAgX(L * pc.obsECEFDir.w) : vec3(1.0) - exp(-L * pc.obsECEFDir.w);
    if (any(isnan(v)) || any(isinf(v))) discard;
    outColor = vec4(v, 0.0);
}
