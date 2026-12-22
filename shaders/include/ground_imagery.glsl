#ifndef SATLIGHTSIM_GROUND_IMAGERY_GLSL
#define SATLIGHTSIM_GROUND_IMAGERY_GLSL
// ── Streamed ground colour (TD_STREAM; SatelliteSimGroundImagery.cpp) ──────────────────────────────
// Satellite pictures round the observer (web mercator, 256 px a tile, sRGB, their brightness and most of their tint already
// brought to the day map's: the decoder's work), kGiZooms zoom levels, each a window of kGiTiles x kGiTiles tiles in one
// layer of giTex, toroidal by tile: a pixel's place is its number mod kGiN, so the sampler's REPEAT and its filtering
// run across tiles. Read where the ground's day colour is; where nothing has arrived the day map stands.
// A point's pixel comes from its offset from the observer, like terrain_stream.glsl's.
const int   kGiZooms = 9;        // k = 0 .. 8 is zoom 14 .. 6 (9.6 m a pixel at the equator .. 2.4 km)
const int   kGiTiles = 8;
const float kGiN     = 256.0 * float(kGiTiles);
const float kGiAniso = 8.0;

layout(set = TD_CLIP_SET, binding = 5) uniform sampler2DArray giTex;

bool giValid(int k, ivec2 t) {
    int b = t.y * kGiTiles + t.x;
    return (((b < 32 ? giWin[k].z >> b : giWin[k].w >> (b - 32)) & 1) != 0);
}
// 1 inside the arrived tiles, 0 within a few pixels of the window's border or of a tile that has not arrived.
float giWeight(int k, vec2 p) {
    vec2  m = min(p, kGiN - p);
    float w = smoothstep(4.0, k == kGiZooms - 1 ? 256.0 : 48.0, min(m.x, m.y));
    if (w <= 0.0) return 0.0;
    ivec2 t = ivec2(floor(p / 256.0));
    if (!giValid(k, t)) return 0.0;
    if ((giWin[k].z & giWin[k].w) == -1) return w;
    vec2 f = p - vec2(t) * 256.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            ivec2 n = t + ivec2(x, y);
            if ((x == 0 && y == 0) || any(lessThan(n, ivec2(0))) || any(greaterThanEqual(n, ivec2(kGiTiles)))) continue;
            if (giValid(k, n)) continue;
            vec2 d = vec2(x < 0 ? f.x : (x > 0 ? 256.0 - f.x : 0.0), y < 0 ? f.y : (y > 0 ? 256.0 - f.y : 0.0));
            w = min(w, smoothstep(4.0, 48.0, length(d)));
        }
    return w;
}

// The ground's colour at q (observer ENU, terrain_detail.glsl's q): rgb linear, a = how much of it there is.
// dir = the view ray, t = the distance, nrm = the surface normal (all observer ENU), pixA = the angle of a pixel;
// footM = the narrow side of the pixel's footprint (m).
vec4 giGround(vec3 q, vec3 dir, float t, vec3 nrm, float pixA, vec3 enuX, vec3 enuY, vec3 enuZ, out float footM) {
    footM = pixA * t;
    if (tcObs.w <= 0.0) return vec4(0.0);
    vec3  off  = tdSphereOffset(q);
    vec3  e    = off.x * enuX + off.y * enuY + off.z * enuZ;
    vec3  O    = enuZ * R_EARTH;
    float dLon = atan(O.x * e.y - O.y * e.x, O.x * (O.x + e.x) + O.y * (O.y + e.y));
    float ds   = e.z / R_EARTH, s1 = clamp(enuZ.z + ds, -0.9999, 0.9999);
    float x    = ds / (1.0 - enuZ.z * s1);
    float dPsi = abs(x) < 0.02 ? x * (1.0 + x * x * (1.0 / 3.0 + 0.2 * x * x)) : 0.5 * log((1.0 + x) / (1.0 - x));
    float cosR = R_EARTH * sqrt(1.0 - s1 * s1);                                 // metres per radian of longitude here

    // One pixel to the right and one up, on the surface, as metres east and north on the map.
    vec3  up   = normalize(O + e);
    vec3  east = normalize(vec3(-up.y, up.x, 0.0) + vec3(1e-7, 0.0, 0.0));
    vec3  nrth = cross(up, east);
    vec3  a    = abs(dir.z) < 0.999 ? normalize(vec3(dir.y, -dir.x, 0.0)) : vec3(1.0, 0.0, 0.0);
    vec3  b    = cross(a, dir);
    float c    = dot(dir, nrm);
    c = c < 0.0 ? min(c, -0.04) : max(c, 0.04);
    vec3  sa   = (a - dir * (dot(a, nrm) / c)) * footM, sb = (b - dir * (dot(b, nrm) / c)) * footM;
    vec3  aE   = sa.x * enuX + sa.y * enuY + sa.z * enuZ, bE = sb.x * enuX + sb.y * enuY + sb.z * enuZ;
    vec2  ga   = vec2(dot(aE, east), -dot(aE, nrth)), gb = vec2(dot(bE, east), -dot(bE, nrth));
    float la   = length(ga), lb = length(gb);
    float foot = max(min(la, lb), max(la, lb) / kGiAniso);

    float lod = max(log2(foot * giPx[0].z / cosR), 0.0);
    int   k0  = min(int(lod), kGiZooms - 1);
    float w0  = 1.0 - smoothstep(0.6, 1.0, lod - float(k0));
    vec3  col = vec3(0.0);
    float rem = 1.0;
    for (int k = k0; k < kGiZooms && rem > 0.004; ++k) {
        vec2  p = giPx[k].xy + vec2(dLon, -dPsi) * giPx[k].z;
        float w = giWeight(k, p) * (k == k0 && k < kGiZooms - 1 ? w0 : 1.0);
        if (w <= 0.0) continue;
        float s = giPx[k].z / (cosR * kGiN);
        col += (rem * w) * textureGrad(giTex, vec3(p / kGiN + vec2(giWin[k].xy) * (1.0 / float(kGiTiles)), float(k)), ga * s, gb * s).rgb;
        rem *= 1.0 - w;
    }
    float A = 1.0 - rem;
    return A > 0.004 ? vec4(col / A, A * tcObs.w) : vec4(0.0);
}
#endif
