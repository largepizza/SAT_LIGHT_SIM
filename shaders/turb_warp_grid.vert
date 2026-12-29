#version 450
// The turbulence warp on a phone (2026-12-28): turb_warp.frag's field, evaluated at the corners of an 8-pixel grid instead of in
// every pixel (six octaves of eight hashes a pixel took a Galaxy S22 28 ms). Its octaves start at cells of 12 pixels there
// (SatelliteSimTurbulence.cpp), 5 of a monitor's; what is finer counts as blur. An instance is a row of cells, a strip.

layout(set = 0, binding = 0) uniform TurbWarp {
    vec4  camR;      // camera right / up / forward in ECEF (xyz)
    vec4  camU;
    vec4  camF;
    vec4  up;        // the eye's up in ECEF
    vec4  screen;    // x W, y H (px), z tan(fov/2) x aspect, w tan(fov/2)
    vec4  params;    // x the pixel's angle (rad / px), y gain (the altitude fade), z 1 / (the field's rms), w 1 / (table n - 1)
    vec4  aniso;     // x horizontal amplitude, y vertical amplitude, z table eLo (rad), w table span (rad)
    vec4  band;      // x log2(aperture m x cell size), y log2(cell size), z log2(rad) where the octaves take over, w eye height (m)
    vec4  outer;     // the outer scale: x per metre of height, y min (m), z max (m)
    ivec4 anc[6];    // per octave: lattice anchor (mod 4096) xyz, seed w
    vec4  frac[6];   // xyz the anchor's fraction, w cells / rad
    vec4  oct[6];    // x log2(cell rad), y on-screen fade, z cell (px)
    vec4  tab[64];   // x aoa rms (rad), y aoaS (m)
} u;


layout(location = 0) out vec4 warp;   // xy the shift (px, y down) and z the blur (px) behind the whole of the air, w the air's distance (m)

const float kCell = 8.0;              // == kGridPx (SatelliteSimTurbulence.cpp)

uvec3 pcg3d(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}

// Vector value noise at lattice anchor a + q (q small, float-exact), uniform corners in [-1, 1], quintic interpolation.
vec2 vnoise2(ivec3 a, vec3 q, uint seed)
{
    vec3  fl = floor(q);
    vec3  f  = q - fl;
    ivec3 c  = a + ivec3(fl);
    vec3  s  = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2  acc = vec2(0.0);
    for (int k = 0; k < 8; ++k) {
        ivec3 o = ivec3(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        uvec3 h = pcg3d((uvec3(c + o) & 4095u) + uvec3(seed, seed * 7u, seed * 13u));
        vec2  v = vec2(h.xy) * (2.0 / 4294967295.0) - 1.0;
        vec3  w = mix(1.0 - s, s, vec3(o));
        acc += v * (w.x * w.y * w.z);
    }
    return acc;
}

vec2 tableAt(float e)
{
    float x = sqrt(clamp((e - u.aniso.z) / u.aniso.w, 0.0, 1.0)) / u.params.w;
    int   i = min(int(x), 62);
    return mix(u.tab[i].xy, u.tab[i + 1].xy, x - float(i));
}

// The length of [a0, a1] inside [b0, b1].
float overlap(float a0, float a1, float b0, float b1) { return max(min(a1, b1) - max(a0, b0), 0.0); }

void main()
{
    vec2  at  = vec2(float(gl_VertexIndex >> 1), float(gl_InstanceIndex + (gl_VertexIndex & 1))) * kCell;
    vec2  ndc = at / u.screen.xy * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.5, 1.0);
    warp = vec4(0.0, 0.0, 0.0, 1.0);
    vec3  v   = u.camR.xyz * (ndc.x * u.screen.z) - u.camU.xyz * (ndc.y * u.screen.w);
    float v2  = dot(v, v);
    float L   = sqrt(1.0 + v2);
    vec3  dir = (u.camF.xyz + v) / L;
    vec3  dd  = (v - u.camF.xyz * (v2 / (L + 1.0))) / L;   // dir - fwd
    float sEl = dot(dir, u.up.xyz);
    vec2  ts  = tableAt(asin(clamp(sEl, -1.0, 1.0)));
    float sigPx = ts.x * u.params.y / u.params.x;
    if (sigPx > 0.004) {
        // (turb_warp.frag's band and octaves)
        float sig2 = sigPx * sigPx;
        float zT  = max(u.band.w + ts.y * sEl + ts.y * ts.y * 7.85e-8, 0.0);
        float L0  = clamp(u.outer.x * zT, u.outer.y, u.outer.z);
        float la  = log2(max(ts.y, 1.0));
        float bLo = u.band.x - la, bHi = u.band.y + log2(L0) - la;
        float vShown = sig2 * overlap(u.band.z, 1e9, bLo, bHi) / max(bHi - bLo, 1.0);
        float wk[6];
        float wSum = 0.0;
        for (int i = 0; i < 6; ++i) {
            float lc = u.oct[i].x, hi = lc + 0.5;
            if (i == 5) hi = 1e9;
            float w = overlap(lc - 0.5, hi, bLo, bHi) * u.oct[i].y;
            wk[i] = w;
            wSum += w;
        }
        vec2  n = vec2(0.0);
        float shown2 = 0.0;
        if (wSum > 1e-4 && vShown > 0.0) {
            for (int i = 0; i < 6; ++i) {
                if (wk[i] > 0.0) {
                    float a = min(sqrt(vShown * wk[i] / wSum), 0.125 * u.oct[i].z);
                    shown2 += a * a;
                    n += a * vnoise2(u.anc[i].xyz, u.frac[i].xyz + dd * u.frac[i].w, uint(u.anc[i].w));
                }
            }
        }
        vec2 d = n * u.params.z * u.aniso.xy;
        warp = vec4(d.x, -d.y, sqrt(max(sig2 - shown2, 0.0)), ts.y);
    }
}
