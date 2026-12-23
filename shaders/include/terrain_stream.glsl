#ifndef SATLIGHTSIM_TERRAIN_STREAM_GLSL
#define SATLIGHTSIM_TERRAIN_STREAM_GLSL
// ── Streamed elevation (TD_STREAM; SatelliteSimTerrainStream.cpp) ─────────────────────────────────
// Real elevation tiles (web mercator, 256 px, metres), kTsZooms zoom levels, each a window of kTsTiles x kTsTiles
// tiles round the observer in one layer of tsTex (r32f, toroidal by tile). Read by the clipmap's bake only
// (terrain_clip_bake.comp): level j takes the zoom whose pixel is about the level's texel, so the marches read real
// ground through the clipmap at the cost of the lookup they already make. Where no tile has arrived the bake keeps the
// DEM and its procedural detail.
//
// A point's pixel is formed from its small offset from the observer: the exact longitude and mercator-latitude
// DIFFERENCES, scaled, added to the observer's pixel in the window (the CPU's, in double). An absolute pixel at zoom 13
// has 2^21 values across: a float would step by an eighth of a pixel.
const int   kTsZooms = 7;        // k = 0 .. 6 is zoom 13 .. 7
const int   kTsTiles = 6;
const float kTsN     = 256.0 * float(kTsTiles);

layout(set = 0, binding = 6) uniform sampler2DArray tsTex;

struct TsHit {
    float h;   // the tiles' height (m, below 0 under water)
    vec3  g;   // its slope (ECEF, tangent, m/m)
    float w;   // 0 .. 1: how much of it there is
};

bool tsValid(int k, ivec2 t) {
    int b = t.y * kTsTiles + t.x;
    return (((b < 18 ? tsWin[k].z >> b : tsWin[k].w >> (b - 18)) & 1) != 0);
}

// 1 inside the arrived tiles, 0 within 3 pixels of the window's border or of a tile that has not arrived.
float tsWeight(int k, vec2 p) {
    vec2  m = min(p, kTsN - p);
    float w = smoothstep(3.0, 24.0, min(m.x, m.y));
    if (w <= 0.0) return 0.0;
    ivec2 t = ivec2(floor(p / 256.0));
    if (!tsValid(k, t)) return 0.0;
    if (tsWin[k].z == 0x3ffff && tsWin[k].w == 0x3ffff) return w;
    vec2 f = p - vec2(t) * 256.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            ivec2 n = t + ivec2(x, y);
            if ((x == 0 && y == 0) || any(lessThan(n, ivec2(0))) || any(greaterThanEqual(n, ivec2(kTsTiles)))) continue;
            if (tsValid(k, n)) continue;
            vec2 d = vec2(x < 0 ? f.x : (x > 0 ? 256.0 - f.x : 0.0), y < 0 ? f.y : (y > 0 ? 256.0 - f.y : 0.0));
            w = min(w, smoothstep(3.0, 24.0, length(d)));
        }
    return w;
}

// The cubic B-spline through layer k at window pixel p: x = the height, yz = its derivative per pixel (east, south).
vec3 tsCubic(int k, vec2 p) {
    vec2 q = p - 0.5, b = floor(q), f = q - b, f2 = f * f, f3 = f2 * f, o = 1.0 - f;
    vec2 w[4] = vec2[4](o * o * o / 6.0, (3.0 * f3 - 6.0 * f2 + 4.0) / 6.0, (-3.0 * f3 + 3.0 * f2 + 3.0 * f + 1.0) / 6.0, f3 / 6.0);
    vec2 d[4] = vec2[4](-0.5 * o * o, 1.5 * f2 - 2.0 * f, -1.5 * f2 + f + 0.5, 0.5 * f2);
    vec3 r = vec3(0.0);
    for (int j = 0; j < 4; ++j)
        for (int i = 0; i < 4; ++i) {
            ivec2 c = clamp(ivec2(b) + ivec2(i - 1, j - 1), ivec2(0), ivec2(int(kTsN) - 1)) + tsWin[k].xy * 256;
            c -= ivec2(greaterThanEqual(c, ivec2(int(kTsN)))) * int(kTsN);
            float h = texelFetch(tsTex, ivec3(c, k), 0).r;
            r += h * vec3(w[i].x * w[j].y, d[i].x * w[j].y, w[i].x * d[j].y);
        }
    return r;
}

// The streamed ground at a sea-level point: e = its ECEF offset (m) from the observer's sea-level point, uo = the
// observer's up, texel = the level's texel (m).
TsHit tsSample(vec3 e, vec3 uo, float texel) {
    TsHit r;
    r.h = 0.0; r.g = vec3(0.0); r.w = 0.0;
    vec3  O    = uo * R_EARTH;
    float dLon = atan(O.x * e.y - O.y * e.x, O.x * (O.x + e.x) + O.y * (O.y + e.y));
    float ds   = e.z / R_EARTH, s1 = clamp(uo.z + ds, -0.9999, 0.9999);
    float x    = ds / (1.0 - uo.z * s1);                                       // tanh of the mercator latitude's change
    float dPsi = abs(x) < 0.02 ? x * (1.0 + x * x * (1.0 / 3.0 + 0.2 * x * x)) : 0.5 * log((1.0 + x) / (1.0 - x));
    vec3  up    = normalize(O + e);
    vec3  east  = normalize(vec3(-up.y, up.x, 0.0) + vec3(1e-7, 0.0, 0.0));
    vec3  north = cross(up, east);
    float cosR  = R_EARTH * sqrt(1.0 - s1 * s1);                                // metres per radian of longitude here
    int   k0    = clamp(int(ceil(log2(0.9 * texel / tsPx[0].w))), 0, kTsZooms - 1);
    float rem   = 1.0;
    for (int k = k0; k < kTsZooms && rem > 0.002; ++k) {
        vec2  p = tsPx[k].xy + vec2(dLon, -dPsi) * tsPx[k].z;
        float w = tsWeight(k, p);
        if (w <= 0.0) continue;
        vec3  c = tsCubic(k, p);
        float a = rem * w, s = tsPx[k].z / cosR;
        r.h += a * c.x;
        r.g += (a * s) * (c.y * east - c.z * north);
        rem *= 1.0 - w;
    }
    r.w = 1.0 - rem;
    if (r.w > 0.0) { r.h /= r.w; r.g /= r.w; }
    return r;
}
#endif
