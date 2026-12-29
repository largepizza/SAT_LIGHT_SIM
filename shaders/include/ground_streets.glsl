#ifndef SATLIGHTSIM_GROUND_STREETS_GLSL
#define SATLIGHTSIM_GROUND_STREETS_GLSL
// ── The real streets (TD_STREAM; SatelliteSimStreets.cpp) ─────────────────────────────────────────
// OpenStreetMap's round the observer, after ground_imagery.glsl, whose map and windows they share. stLight: the light of a
// city's streets, in place of the night map's texels; stLamps: the lamps themselves, close up; stRoadEdge: the asphalt.
const int   kStLayers = 4;        // j = 0 .. 3: the windows of zoom 14, 12, 10, 8 (k = 2 j)
const float kStLampM  = 35.0;     // the metres of street a lamp stands for (SatelliteSimStreets.cpp kLampStepM)
const float kStPoolM  = 9.0;      // a lamp's pool on the ground (sigma, kPoolM there): neighbours meet, a lit road with peaks of ~3:1
const float kStHeadShare = 0.7;  // of a lamp's light in its bright head (kCityHeadShare for the made-up streets): more in the pools and they clip to white discs

#include "city_lamps.glsl"
layout(set = TD_CLIP_SET, binding = 6) uniform sampler2DArray stLightTex;   // 100 x lit metres of street a m^2
layout(set = TD_CLIP_SET, binding = 7) uniform sampler2D      stNearTex;    // xy = to the nearest lamp, z = to the asphalt's edge, w = the lamps' pools
layout(set = TD_CLIP_SET, binding = 8) uniform sampler2DArray stGainTex;    // x = the light one of stLightTex's units is, y = the mean light round here

// The light at m, in the night map's luminance: x over the pixel's footprint x grow, y = the mean a few km round it, z = the
// gain of its layer; w = how much of it there is (1 where the streets have arrived).
vec4 stLight(GiMap m, float grow) {
    if (stPar.x <= 0.0) return vec4(0.0);
    float lod = max(log2(m.foot * grow * giPx[0].z / m.cosR), 0.0);
    int   j0  = min(int(0.5 * lod), kStLayers - 1);
    float w0  = 1.0 - smoothstep(1.2, 2.0, lod - 2.0 * float(j0));
    vec3  sum = vec3(0.0);
    float rem = 1.0;
    for (int j = j0; j < kStLayers && rem > 0.004; ++j) {
        int   k = 2 * j;
        vec2  p = giPx[k].xy + m.d * giPx[k].z;
        float w = giWeight(stWin[j].zw, p, j == kStLayers - 1 ? 256.0 : 48.0) * (j == j0 && j < kStLayers - 1 ? w0 : 1.0);
        if (w <= 0.0) continue;
        float s = giPx[k].z / (m.cosR * kGiN) * grow;
        vec3  c = vec3(p / kGiN + vec2(giWin[k].xy) * (1.0 / float(kGiTiles)), float(j));
        vec2  g = textureLod(stGainTex, c, 0.0).rg;
        sum += (rem * w) * vec3(textureGrad(stLightTex, c, m.ga * s, m.gb * s).r * g.x, g.yx);
        rem *= 1.0 - w;
    }
    float A = 1.0 - rem;
    return A > 0.004 ? vec4(sum / A, A) : vec4(0.0);
}

// The near texture's texel at m (~4 m each, 2048 a side, repeating); w = how much of it there is.
vec2 stNearAt(GiMap m, out float w) {
    vec2  p = giPx[0].xy + m.d * giPx[0].z;                       // the z14 window's pixels
    vec2  t = p / 256.0 - vec2(stWin[4].xy);                      // tiles in the near window
    vec2  e = min(t, 4.0 - t);
    w = 0.0;
    if (min(e.x, e.y) > 0.0) {
        ivec2 i = ivec2(floor(t));
        if (((stWin[4].z >> (i.y * 4 + i.x)) & 1) != 0) w = stPar.x * smoothstep(0.0, 0.15, min(e.x, e.y));
    }
    return 2.0 * (p + vec2(giWin[0].xy) * 256.0);
}

// The light of the lamps' pools at p (a texel of the near texture's), 1 = under the lamp of a street whose weight is 1.
float stPool(vec2 p) {
    float v = textureLod(stNearTex, p / 2048.0, 0.0).w;
    return 4.0 * v * v;                                           // (kPoolMax)
}

// The lamps in rows (stPar.y). Their colour at p (a texel of the near texture's): white LEDs, but in some of the blocks between main roads,
// the last bit of w, still sodium. A main road is white all along it.
vec3 stLampAt(vec2 p) {
    int w = int(texelFetch(stNearTex, ivec2(floor(p)) & 2047, 0).w * 255.0 + 0.5);
    return (w & 1) != 0 ? cityAmberLamp() : 0.5 * (kLampLedW + kLampLedC);
}
// (round pN, over a few texels: a pool's)
vec3 stLampNear(vec2 pN) {
    return 0.25 * (stLampAt(pN + vec2(2.0, 1.0)) + stLampAt(pN + vec2(-1.0, 2.0)) + stLampAt(pN + vec2(-2.0, -1.0)) + stLampAt(pN + vec2(1.0, -2.0)));
}
// And the windows beside a street: one lot of 16 m in four has one, 5 to 15 m from the asphalt. c = floor(pN / 4), r = its random numbers,
// mT = m a texel, the footprint's axes nA lA lX, l2 = its half-width's share squared. Times the lamps' E.
vec3 stWindows(vec2 pN, vec2 c, vec3 r, float mT, vec2 nA, float lA, float lX, float l2, float town) {
    if (r.z >= 0.25) return vec3(0.0);
    vec2  at = (c + 0.2 + 0.6 * r.xy) * 4.0, d = (at - pN) * mT;
    float eg = texelFetch(stNearTex, ivec2(floor(at)) & 2047, 0).z * 63.75 - 32.0;
    float wl = smoothstep(4.0, 7.0, eg) * (1.0 - smoothstep(13.0, 16.0, eg)) * smoothstep(0.02, 0.12, town);
    if (wl <= 0.0) return vec3(0.0);
    vec2  h2 = l2 * vec2(lA * lA, lX * lX) + 0.25;
    float a = dot(d, nA), b = dot(d, vec2(-nA.y, nA.x));
    return mix(cityAmberLamp(), kLampLedW, 0.65 + 0.3 * fract(r.x * 61.0))
         * (0.006 * wl * (0.3 + fract(r.y * 61.0)) / sqrt(h2.x * h2.y) * exp(-0.5 * (a * a / h2.x + b * b / h2.y)));
}

// Metres to the edge of the nearest street's asphalt (negative on it), and in w how much of the near texture there is.
float stRoadEdge(GiMap m, out float w) {
    vec2 p = stNearAt(m, w);
    return w > 0.0 ? textureLod(stNearTex, p / 2048.0, 0.0).z * 63.75 - 32.0 : 32.0;
}
#endif
