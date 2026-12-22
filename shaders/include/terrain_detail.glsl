#ifndef SATLIGHTSIM_TERRAIN_DETAIL_GLSL
#define SATLIGHTSIM_TERRAIN_DETAIL_GLSL

// ── Procedural terrain detail: a real 3D heightfield on top of the DEM ─────────────────────────
//
// Requires common.glsl, cloud_params.glsl (the `cloud` UBO) and terrain.glsl, in that order, and
// `#extension GL_EXT_control_flow_attributes : require` in the including shader (the erosion's loops
// are [[dont_unroll]]: unrolled, their inlined copies bloated every pass that includes this file).
// Shared by every pass that needs to agree on where the ground is: sat_sky.frag (the march that
// draws it), scene_depth.comp (the shared depth every volumetric clamps to) and cloud_march.comp
// (the observer's own height). Docs: CLAUDE.md "Procedural terrain detail".
//
// The DEM is 14999x7500 (2.67 km/texel) and 8-bit (~37 m steps). From the ground it is a set of
// smooth blobs. This adds eight octaves of value noise, 2048 m down to 16 m cells, to the HEIGHT
// the march intersects — silhouettes, ridgelines and occlusion change, not only shading:
//
//   H(p) = DEM(p) + D(p),  D = sum_k amp_k * noise(p / cell_k) / (1 + erode * |slope so far|^2)
//
// The slope damping (after IQ's "Elevated") keeps steep flanks smooth and lets fine detail gather
// on ridges and in valleys — the look of eroded terrain without a simulation. amp_0 scales with
// the local relief of the DEM (|DEM - DEM at mip 3|, i.e. relative to ~21 km around it) and with
// elevation, so plains stay nearly flat and mountains become rugged; it fades to zero at the coast.
//
// World-fixed without float precision loss: the noise domain is ECEF metres on the sea-level
// sphere, but never formed as an absolute coordinate (6.4e6 m has 0.5 m float steps). The CPU
// (double) passes the observer's sea-level point as an integer 2048-m cell (terrainAnchorCell) and
// the offset inside it (terrainAnchorRel); the shader adds each point's small offset from the
// observer to the latter and the cell index to the lattice as INTEGERS (<< k per octave). Nothing
// swims as the observer moves, anywhere on the globe. Every height is formed the same way from the
// observer-relative offset q (see tdAltitude), for the same reason.
//
// LOD: an octave is geometry only while its cell is at least ~2x the march's resolution at that
// distance (tdGeomLodM: max(2 px footprint, 1.2% of the distance)); finer octaves still reach the
// shading normal (tdShadeLodM, ~1.5 px). So near ground is fully 3D, far ridgelines keep the large
// octaves, and nothing aliases.
//
// Erosion octaves (tdErosion, 2026-09-25): between the coarse and fine octaves, three octaves of
// slope-aligned stripe noise (512/256/128 m) cut gullies that run DOWNHILL and branch — the
// clayjohn 2018 / Fewes 2023 "eroded terrain noise" the `erosion` branch used, but here part of the
// marched surface (they notch ridgelines and change silhouettes), not a correction after the hit.
//
// Cost (the first cut was 15-28 ms of extra sky pass at ground level, measured with the harness):
// the octaves are evaluated in two stages. The march steps on the COARSE surface (DEM + the first
// kTdCoarseOctaves) and only runs the fine octaves on samples within their own amplitude bound of
// it; above the local bound of all the detail it steps on the DEM alone.

const int   kTdOctaves       = 8;
const int   kTdCoarseOctaves = 4;
const float kTdBaseCellM     = 2048.0;

// Off in the sky shader's environment-probe and Planetarium variants: a probe renders from a
// satellite (the anchor is the MAIN observer's, and the relief is sub-texel there anyway), and
// SKY_LITE exists to be cheap.
bool tdEnabled() {
#if defined(SKY_ENV) || defined(SKY_LITE)
    return false;
#else
    return cloud.terrainDetailStrength > 0.0;
#endif
}

// lowbias32 (two multiply-xorshift rounds) on a linear combination of the lattice coordinates.
// Do NOT drop to one round to save ALU: that was tried (2026-09-25) and the lattice values became
// correlated along one direction — the detail streaked into screen-wide stripes and lost its zero
// mean (the "detail" debug view read saturated everywhere).
float tdRand(ivec3 c) {
    uvec3 v = uvec3(c);
    uint h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return float(h >> 8) * (2.0 / 16777215.0) - 1.0;
}

// 3D value noise with its analytic gradient (per unit of x). x is the local lattice coordinate,
// cellOff the integer lattice offset of the anchor.
vec4 tdNoised(vec3 x, ivec3 cellOff) {
    vec3  fl = floor(x);
    ivec3 i  = ivec3(fl) + cellOff;
    vec3  w  = x - fl;
    vec3  u  = w * w * w * (w * (w * 6.0 - 15.0) + 10.0);
    vec3  du = 30.0 * w * w * (w * (w - 2.0) + 1.0);
    float a = tdRand(i);
    float b = tdRand(i + ivec3(1, 0, 0));
    float c = tdRand(i + ivec3(0, 1, 0));
    float d = tdRand(i + ivec3(1, 1, 0));
    float e = tdRand(i + ivec3(0, 0, 1));
    float f = tdRand(i + ivec3(1, 0, 1));
    float g = tdRand(i + ivec3(0, 1, 1));
    float h = tdRand(i + ivec3(1, 1, 1));
    float k1 = b - a, k2 = c - a, k3 = e - a, k4 = a - b - c + d;
    float k5 = a - c - e + g, k6 = a - b - e + f, k7 = -a + b + c - d + e - f - g + h;
    float v = a + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x
            + k7 * u.x * u.y * u.z;
    vec3 gr = du * vec3(k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z,
                        k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x,
                        k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(v, gr);
}

// 3D gradient (Perlin) noise with its analytic gradient, same lattice convention. Used for the
// shading-only micro octaves: value noise's lattice shows up in the lighting at pebble scale as
// sheared boxes (seen in a 3x harness crop of the Grand Canyon foreground); gradient noise does not.
vec3 tdGrad(ivec3 c) {
    uvec3 v = uvec3(c);
    uint h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    uint h2 = h * 0x9e3779b9u;
    return normalize(vec3(float(h & 1023u), float((h >> 10) & 1023u), float(h2 >> 22)) - 511.5 + 1e-3);
}
vec4 tdGradNoised(vec3 x, ivec3 cellOff) {
    vec3  fl = floor(x);
    ivec3 i  = ivec3(fl) + cellOff;
    vec3  w  = x - fl;
    vec3  u  = w * w * w * (w * (w * 6.0 - 15.0) + 10.0);
    vec3  du = 30.0 * w * w * (w * (w - 2.0) + 1.0);
    vec3 ga = tdGrad(i), gb = tdGrad(i + ivec3(1, 0, 0)), gc = tdGrad(i + ivec3(0, 1, 0)), gd = tdGrad(i + ivec3(1, 1, 0));
    vec3 ge = tdGrad(i + ivec3(0, 0, 1)), gf = tdGrad(i + ivec3(1, 0, 1)), gg = tdGrad(i + ivec3(0, 1, 1)), gh = tdGrad(i + ivec3(1, 1, 1));
    float va = dot(ga, w), vb = dot(gb, w - vec3(1, 0, 0)), vc = dot(gc, w - vec3(0, 1, 0)), vd = dot(gd, w - vec3(1, 1, 0));
    float ve = dot(ge, w - vec3(0, 0, 1)), vf = dot(gf, w - vec3(1, 0, 1)), vg = dot(gg, w - vec3(0, 1, 1)), vh = dot(gh, w - vec3(1, 1, 1));
    float k1 = vb - va, k2 = vc - va, k3 = ve - va, k4 = va - vb - vc + vd;
    float k5 = va - vc - ve + vg, k6 = va - vb - ve + vf, k7 = -va + vb + vc - vd + ve - vf - vg + vh;
    float v = va + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x + k7 * u.x * u.y * u.z;
    vec3 g = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.z * (ge - ga) + u.x * u.y * (ga - gb - gc + gd)
           + u.y * u.z * (ga - gc - ge + gg) + u.z * u.x * (ga - gb - ge + gf)
           + u.x * u.y * u.z * (-ga + gb + gc - gd + ge - gf - gg + gh)
           + du * vec3(k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z,
                       k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x,
                       k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(v * 1.6, g * 1.6); // ~[-1, 1] like the value noise
}

// ── Observer-relative geometry, all without forming a 6.4e6-m coordinate ─────────────────────
// q = point - (the observer's sea-level point), in the observer's ENU axes. The march builds it as
// vec3(0, 0, hEye) + t * dir.

// Height above the sea-level sphere. |p|^2 - R^2 = 2 R q.z + |q|^2, divided by |p| + R.
float tdAltitude(vec3 q) {
    float len = length(vec3(q.xy, R_EARTH + q.z));
    return (2.0 * R_EARTH * q.z + dot(q, q)) / (len + R_EARTH);
}

// The point on the sea-level sphere below q, as an offset from the observer's sea-level point
// (ENU axes). R*p/|p| - (0,0,R) with its z formed as -R |q.xy|^2 / ((R+q.z+|p|) |p|): exact.
vec3 tdSphereOffset(vec3 q) {
    float rz  = R_EARTH + q.z;
    float len = length(vec3(q.xy, rz));
    float s   = R_EARTH / len;
    float r2  = dot(q.xy, q.xy);
    return vec3(q.x * s, q.y * s, -R_EARTH * r2 / ((rz + len) * len));
}

// ECEF unit up at q.
vec3 tdUpECEF(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    return normalize(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
}

vec2 tdUV(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    return posToUV(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
}

// The DEM texel coordinate of q (texel-centre convention), relative to the observer's texel from
// the CPU, with the lon/lat offsets formed from the SMALL ECEF offset of q — no cancellation. The
// float UV route (atan of an absolute ECEF position, then *W) resolves only ~2.4 m on the ground, and
// the hardware bilinear filter adds 8-bit sub-texel weights (~10 m steps): together they built
// metre-high shelves on a steep wall seen from 10 m (found with the harness, a valley-wall close-up).
//
// Only used within kTdExactDemM of the observer, so the offset is the observer's local projection
// (east/north metres over R cos(lat) and R): smooth, a few metres off true lon/lat at 4 km, which is
// invisible — quantization STEPS are what show, and this has none. (Exact spherical angles via two
// atans cost measurably more in the depth pass for no visible difference.)
void tdDemTexel(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, vec2 size, out ivec2 base, out vec2 frac) {
    float cosLat = max(length(enuZ.xy), 1e-3);
    float dLon = q.x / (R_EARTH * cosLat);
    float dLat = q.y / R_EARTH;
    vec2  t = cloud.terrainObsTexel.zw + vec2(dLon * size.x / (2.0 * PI), -dLat * size.y / PI);
    vec2  fl = floor(t);
    base = ivec2(cloud.terrainObsTexel.xy + fl);
    frac = t - fl;
}

float tdDemBilinear(sampler2D elevTex, ivec2 base, vec2 f, ivec2 sz) {
    int x0 = ((base.x % sz.x) + sz.x) % sz.x, x1 = (x0 + 1) % sz.x;
    int y0 = clamp(base.y, 0, sz.y - 1), y1 = clamp(base.y + 1, 0, sz.y - 1);
    float a = texelFetch(elevTex, ivec2(x0, y0), 0).r, b = texelFetch(elevTex, ivec2(x1, y0), 0).r;
    float c = texelFetch(elevTex, ivec2(x0, y1), 0).r, e = texelFetch(elevTex, ivec2(x1, y1), 0).r;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}

// DEM at q: mip 0 (the height) and mip 3 (roughness — the ~21 km mean needs no precision).
// Water-masked like terrain.glsl. Within kTdExactDemM (horizontally) of the observer the height is
// the exact bilinear at the observer-relative texel (tdDemTexel); beyond it, where 2.4 m and 10 m
// steps are far below a pixel, the hardware filter at the float UV (1 fetch instead of 4 plus the
// angle math — the exact path everywhere measured +1 ms in the depth pass). The choice depends on q
// alone, so every pass makes the same one for the same point.
const float kTdExactDemM = 4000.0;
// The exact DEM near the observer, the coast patches and the launch pads are all in the MAIN observer's frame (its
// DEM texel, its sea-level point): SKY_ENV renders from another viewpoint (a satellite, the Info window's camera),
// where they described a different place. A rocket's 3D view on its pad at night was a flat beige wall
// (2026-10-20): the exact DEM read the main observer's terrain ~80 km away. Off there.
bool tdExactNear(vec3 q) {
#ifdef SKY_ENV
    return false;
#else
    return dot(q.xy, q.xy) < kTdExactDemM * kTdExactDemM;
#endif
}

// Coves and headlands (terrain v2 P2): the water map's shore is a ~5 km-smooth curve, so from the
// ground a coast was one long clean line. One octave of the detail's value noise (1024 m cells, the
// same integer-anchored lattice, salted so it is not the terrain's own octave) moves the
// shoreline by up to kTdShoreNoiseM. Only near a shore (the noise is not paid elsewhere), only with
// the detail on (the anchor is the main observer's), and inside tdDemAt, so every pass sees one coast.
const float kTdShoreNoiseM = 700.0;
float tdShoreOffset(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, vec2 wm) {
    if (!tdEnabled() || wm.g < 14.5 / 255.0) return 0.0;
    float d = (wm.r - 0.5) * 2.0 * kShoreSdfMaxM;
    if (abs(d) > 1.6 * kTdShoreNoiseM) return 0.0;
    vec3  off    = tdSphereOffset(q);
    vec3  rel    = cloud.terrainAnchorRel.xyz + off.x * enuX + off.y * enuY + off.z * enuZ;
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
    const ivec3 kSalt = ivec3(7919, 104729, 1299709);
    // One octave: a second (256 m) cost Geneva / Big Sur 0.3-0.4 ms more (in-app A/B, knockout water_map).
    float n = tdNoised(rel / 1024.0, (anchor << 1) + kSalt).x;
    return n * kTdShoreNoiseM;
}
// Coasts around launch sites (2026-10-20, data/launch_coasts.json baked by tools/make_pad_coasts.py; the nearest
// COAST_MAX patches in cloud.coast*, launchFillPadParams). The water map's ~5 km texels cannot hold the narrow land
// and water around most coastal pads (Boca Chica's strip between the Gulf and its bay, the Cape's barrier island
// between the Atlantic and the Banana River), and the DEM reads 0 m on that land: the pads stood on islands in what
// was drawn as sea. Inside a patch the shoreline is the patch's own signed distance grid (Natural Earth 10 m, every
// pad's graded disc forced to land, ~250-420 m cells), blended back to the map over its outer edge; tdDemAt lifts its
// land to at least the patch's floor (coastCol.w: land at 0 m reads like the sea) and sat_sky.frag gives it the
// patch's ground colour where the 5-km day map shows water. Returns the distance (m, > 0 water), k the patch's
// weight (0 outside every patch), ci its index, pOut the point in its east / north metres.
#ifndef SKY_LITE
const float kCoastSdfMaxM = 3000.0;   // == tools/make_pad_coasts.py SDF_MAX_M
float tdCoastByte(int pi, ivec2 c) {
    int   idx = (pi * COAST_GRID_N + c.y) * COAST_GRID_N + c.x;
    uvec4 v   = cloud.coastG[idx >> 4];
    uint  w   = v[(idx >> 2) & 3];
    return float((w >> (8u * uint(idx & 3))) & 255u);
}
float tdCoastPatch(vec3 q, out float k, out int ci, out vec2 pOut) {
    k = 0.0;
    ci = -1;
    pOut = vec2(0.0);
    float dOut = 0.0;
    int n = int(cloud.coastInfo.x + 0.5);
    [[dont_unroll]] for (int i = 0; i < n; ++i) {
        vec3  d = q - cloud.coastC[i].xyz;
        float R = cloud.coastC[i].w;
        if (dot(d, d) > 2.0 * R * R + 2.5e7) continue;              // (5 km of height above the sea point)
        vec2  p  = vec2(dot(d, cloud.coastE[i].xyz), dot(d, cloud.coastN[i].xyz));
        vec2  a  = abs(p) / R;
        float ki = (1.0 - smoothstep(0.72, 0.97, a.x)) * (1.0 - smoothstep(0.72, 0.97, a.y));
        if (ki <= k) continue;
        // C1 bilinear (the fraction smoothstep-remapped): plain bilinear drew the shore as straight chords.
        vec2  g  = (p / R * 0.5 + 0.5) * float(COAST_GRID_N) - 0.5;
        vec2  fl = floor(g), f = g - fl;
        f = f * f * (3.0 - 2.0 * f);
        ivec2 c0 = clamp(ivec2(fl), ivec2(0), ivec2(COAST_GRID_N - 1));
        ivec2 c1 = clamp(ivec2(fl) + 1, ivec2(0), ivec2(COAST_GRID_N - 1));
        float b  = mix(mix(tdCoastByte(i, c0), tdCoastByte(i, ivec2(c1.x, c0.y)), f.x),
                       mix(tdCoastByte(i, ivec2(c0.x, c1.y)), tdCoastByte(i, c1), f.x), f.y);
        dOut = (b - 127.5) / 127.5 * kCoastSdfMaxM;
        k    = ki;
        ci   = i;
        pOut = p;
    }
    return dOut;
}
// The water map texel(s) wm with a coast patch's shore mixed in (k, its distance d): r the distance, g the sea's level.
vec2 tdCoastWm(vec2 wm, float k, float d) {
    if (k <= 0.0) return wm;
    return vec2(0.5 + 0.5 * mix((wm.r - 0.5) * 2.0 * kShoreSdfMaxM, d, k) / kShoreSdfMaxM,
                mix(max(wm.g, 15.0 / 255.0), 15.0 / 255.0, k));
}
#endif
// Launch pads (2026-10-19, SatelliteSimLaunches.cpp launchFillPadParams): the ground under a pad is graded flat
// to its plateau height (cloud.padAux.x, read from the DEM on the CPU — the tower and the rocket on the mount stand
// on the same height), over its flattened radius and blending back to the terrain over the same distance again,
// with no detail relief on it (tdAmp0 x (1 - k)) and never water (a marsh pad, Louisiana). Only the nearest
// cloud.padInfo.w pads (those within ~300 km): nothing at all elsewhere. Horizontal distance at the pad's own up.
// k of the last tdDemAt (for tdAmp0 right after it in the march; tdBegin recomputes it from its own q).
// gTdShoreK (2026-12-19, issue_20261219_124207 "Odd shorelines"): the detail's share at the last tdDemAt's point near a
// LAKE, read by tdAmp0 (every caller calls it, or tdBegin, right after tdDemAt at the same point). The relief fades in over
// the first 80 m above the SEA's level, but a lake's bank 1800 m up took all of it: the noise dug the bank below the
// water beside it (Lake Powell: ground at 1794 m against a lake at 1800 m starting 16 m away) and the lake stood over its
// own shore as a wall. Now it fades in over the first 80 m above the lake's level too, let go with the bank (kShoreBankM).
#ifndef SKY_LITE
float gTdShoreK = 1.0;
#endif
#if !defined(SKY_LITE) && !defined(SKY_ENV)   // (the pads are in the main observer's frame: tdExactNear)
float gTdPadK = 0.0;
float tdPadFlat(vec3 q, out float padH, out float landK) {
    padH = 0.0;
    landK = 0.0;
    float k = 0.0;
    int n = int(cloud.padInfo.w + 0.5);
    [[dont_unroll]] for (int i = 0; i < n; ++i) {
        vec3  d  = q - cloud.padQ[i].xyz;
        float fr = cloud.padAux[i].z;
        if (dot(d, d) > 4.0 * fr * fr + 2.5e7) continue;             // (5 km of height above the sea point)
        vec3  up = normalize(cloud.padQ[i].xyz + vec3(0.0, 0.0, R_EARTH));
        float r  = length(d - up * dot(d, up));
        float ki = 1.0 - smoothstep(fr, 2.0 * fr, r);
        if (ki > k) { k = ki; padH = cloud.padAux[i].x; }
        landK = max(landK, 1.0 - smoothstep(0.3 * fr, 0.4 * fr, r));   // the apron: land even on the map's water
    }
    return k;
}
float tdPadFlatK(vec3 q) { float h, l; return cloud.padInfo.w > 0.5 ? tdPadFlat(q, h, l) : 0.0; }
#define TD_PAD_K(q) (1.0 - tdPadFlatK(q))
#define TD_PAD_LAST (1.0 - gTdPadK)
#else
#define TD_PAD_K(q) 1.0
#define TD_PAD_LAST 1.0
#endif
// Storm surge (2026-10-23; SatelliteSim::weatherFillSeaParams fills cloud.surge*, CPU mirror SatelliteSim::surgeAtDir).
// A tropical cyclone's onshore winds pile the sea up on the coast to the RIGHT of its track (left in the south): the rise
// at the coast is surgeA.w (the peak, from vmax and size) x a field in the storm's frame, in units of its radius of
// maximum wind: across the track a Gaussian about 1 rmw on the surge side (sigma 1.8 rmw outward, 0.9 toward the other
// side), along it about the centre (sigma 4 rmw ahead: the sea rises over the ~12 h before landfall; 2.5 rmw behind:
// it drains as the storm moves on and weakens). x the shelf: flat land around (the DEM's ~85 km mean, mip 5) stands for a
// shallow shelf (full), high land for deep water (0.45). Returns the rise (m); dShift = how far inland (m) the shore
// moves: the rise over the coastal plain's slope (the same mean / 40 km, 0.25-20 m per km), to 0.7 of the water map's
// reach, only through the DEM's lowest land class (hDem below ~30-60 m: the 8-bit DEM cannot tell 2 m from 30 m).
// Only near a cyclone (the uniform gate first, then each storm's reach): nothing is paid elsewhere.
#if !defined(SKY_LITE) && !defined(SKY_ENV)
float tdSurgeAt(sampler2D elevTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, vec2 uv, float hDem, out float dShift) {
    dShift = 0.0;
    vec3  pE = normalize(q.x * enuX + q.y * enuY + (R_EARTH + q.z) * enuZ);
    float S  = 0.0;
    [[dont_unroll]] for (int k = 0; k < 2; ++k) {
        float H = cloud.surgeA[k].w;
        if (H <= 0.0 || dot(pE, cloud.seaCycA[k].xyz) < cloud.surgeB[k].w) continue;
        vec3  rel = (pE - cloud.seaCycA[k].xyz) * (R_EARTH / cloud.seaCycA[k].w);
        float a   = dot(rel, cloud.surgeA[k].xyz);   // along the motion (rmw)
        float x   = dot(rel, cloud.surgeB[k].xyz);   // toward the surge side (rmw)
        float sx  = (x > 1.0) ? 1.8 : 0.9;
        float sa  = (a > 0.0) ? 4.0 : 2.5;
        S = max(S, H * exp(-0.5 * ((x - 1.0) * (x - 1.0) / (sx * sx) + a * a / (sa * sa))));
    }
    if (S < 0.02) return 0.0;
    float hM    = max(0.0, textureLod(elevTex, uv, 5.0).r * kElevRange - kElevOffset);
    S          *= mix(1.0, 0.45, smoothstep(40.0, 500.0, hM));
    float slope = clamp(hM / 40000.0, 2.5e-4, 0.02);
    dShift      = min(S / slope, 0.7 * kShoreSdfMaxM) * (1.0 - smoothstep(30.0, 60.0, hDem));
    return S;
}
#endif
// (2026-10-29, perfhigh) Over water, how far (m, horizontally) the last tdDemAt's point is from any land: the water
// map's shore distance less a margin for its bilinear error on ~5 km texels and the coves (tdShoreOffset); -1 = not
// known (land, no map, a coast patch, a storm surge, a launch pad near). Every point within that distance is this water
// body's flat surface, so the march may step that far (terrainMarchDetailed). Over the open sea a grazing ray from
// near the surface took ~200 relaxation steps of a few % of t to reach the horizon.
#if !defined(SKY_LITE) && !defined(SKY_ENV)
const float kTdWaterClearMarginM = 4500.0;
float gTdWaterClearM = -1.0;
#define TD_WATER_CLEAR gTdWaterClearM
#define TD_STEP_FLOOR(a, f) max((a), (f))
#else
#define TD_WATER_CLEAR 0.0
#define TD_STEP_FLOOR(a, f) (a)
#endif
void tdDemAt(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
             out float h0, out float hMip3) {
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    gTdWaterClearM = -1.0;
#endif
#ifndef SKY_LITE
    gTdShoreK = 1.0;
#endif
    ivec2 sz = textureSize(elevTex, 0);
    vec2  uv;
    if (tdExactNear(q)) {
        ivec2 base;
        vec2  f;
        tdDemTexel(q, enuX, enuY, enuZ, vec2(sz), base, f);
        uv = (vec2(base) + f + 0.5) / vec2(sz);
        h0 = max(0.0, tdDemBilinear(elevTex, base, f, sz) * kElevRange - kElevOffset);
    } else {
        uv = tdUV(q, enuX, enuY, enuZ);
        h0 = max(0.0, textureLod(elevTex, uv, 0.0).r * kElevRange - kElevOffset);
    }
    hMip3 = max(0.0, textureLod(elevTex, uv, 3.0).r * kElevRange - kElevOffset);
    float cK = 0.0, cD = 0.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    if (cloud.coastInfo.x > 0.5) {
        int  cI;
        vec2 cP;
        cD = tdCoastPatch(q, cK, cI, cP);
        if (cK > 0.0) h0 = max(h0, cloud.coastCol[cI].w * cK);   // its land never at the sea's level
    }
#endif
    // The water map (terrain.glsl waterAdjustHeight): a water texel is its body's flat level (0 = sea),
    // marked by hMip3 = kTdWaterMark so the detail stays off it (tdAmp0) and a hit can tell it from
    // land. It only changes anything within a few km of a shore, so a coarse probe first: mip 2 of the
    // distance field is 0 only where every texel around is > ~15 km from water (the land side is 0
    // only at the field's full scale) — the old mask was fetched only below 160 m, and fetching the
    // map on every height evaluation cost up to ~1.7 ms at ground level in the Alps.
    if ((cloud.dbgDisableMask & 4194304u) == 0u && (textureLod(specTex, uv, 2.0).r > 0.0 || cK > 0.0)) {   // knockout "water_map"
        vec2 wm = textureLod(specTex, uv, 0.0).rg;
        // Storm surge: the sea's level and how far its shore moves inland near a cyclone (tdSurgeAt).
        float sDs = 0.0, sS = 0.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        // (Not over the open sea past 0.95 of the water map's reach, where the rise tapers to nothing and the shore
        // offset is 0 whatever the shift (2026-10-27, exact): it ran on every height evaluation over a cyclone's sea,
        // ~0.5 ms of the sky pass at sea level under a hurricane.)
        if (cloud.surgeInfo.x > 0.5 && (wm.r < 0.975 || cK > 0.0)) sS = tdSurgeAt(elevTex, q, enuX, enuY, enuZ, uv, h0, sDs);
#endif
        // Near the observer AND the shore (the moved one too), filtered by hand like the DEM: hardware
        // filtering's 8-bit weights step the shoreline every ~20 m.
        if (abs((wm.r - 0.5) * 2.0 * kShoreSdfMaxM + sDs) < kShoreBankM && tdExactNear(q)) {
            ivec2 wsz = textureSize(specTex, 0);
            vec2  tw  = uv * vec2(wsz) - 0.5;
            vec2  fl  = floor(tw), f = tw - fl;
            int   x0  = ((int(fl.x) % wsz.x) + wsz.x) % wsz.x, x1 = (x0 + 1) % wsz.x;
            int   y0  = clamp(int(fl.y), 0, wsz.y - 1), y1 = clamp(int(fl.y) + 1, 0, wsz.y - 1);
            wm = mix(mix(texelFetch(specTex, ivec2(x0, y0), 0).rg, texelFetch(specTex, ivec2(x1, y0), 0).rg, f.x),
                     mix(texelFetch(specTex, ivec2(x0, y1), 0).rg, texelFetch(specTex, ivec2(x1, y1), 0).rg, f.x), f.y);
        }
        // A coast patch's shore, at the sea's level; the coves' noise x0.3 there (+-700 m would swallow its strips).
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        wm = tdCoastWm(wm, cK, cD);
#endif
        bool water;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        // The coves follow the moved shore.
        vec2 wmS = vec2(wm.r + sDs * (0.5 / kShoreSdfMaxM), wm.g);
        float dOff = tdShoreOffset(q, enuX, enuY, enuZ, wmS) * (1.0 - 0.7 * cK);
        h0 = waterAdjustHeightSurge(h0, wm, dOff, sS, sDs,
                                    elevTex, specTex, uv, water);
        if (water && wm.g >= 14.5 / 255.0 && cK <= 0.0 && sS <= 0.0 && sDs <= 0.0)
            gTdWaterClearM = (wm.r - 0.5) * 2.0 * kShoreSdfMaxM - kTdWaterClearMarginM;
#else
#ifndef SKY_LITE
        float dOff = tdShoreOffset(q, enuX, enuY, enuZ, wm) * (1.0 - 0.7 * cK);
        h0 = waterAdjustHeight(h0, wm, dOff, elevTex, specTex, uv,
                               water);
#else
        h0 = waterAdjustHeight(h0, wm, tdShoreOffset(q, enuX, enuY, enuZ, wm) * (1.0 - 0.7 * cK), water);
#endif
#endif
        if (water) hMip3 = kTdWaterMark;
#ifndef SKY_LITE
        else if (wm.g > 15.5 / 255.0) {   // (the sea's level: tdAmp0's own fade)
            float lvl = wm.g * kElevRange - kElevOffset;
            float dS  = -((wm.r - 0.5) * 2.0 * kShoreSdfMaxM + dOff);   // m inland of the shore
            gTdShoreK = mix(smoothstep(0.0, 80.0, h0 - lvl), 1.0, smoothstep(0.0, kShoreBankM, dS));
        }
#endif
    }
#if !defined(SKY_LITE) && !defined(SKY_ENV)
    gTdPadK = 0.0;
    if (cloud.padInfo.w > 0.5) {
        float pH, landK;
        gTdPadK = tdPadFlat(q, pH, landK);
        if (hMip3 <= kTdWaterMark) {
            // On the map's water: left alone (the map's coasts are ~1 km off), except the apron itself.
            if (landK > 0.5) { h0 = pH; hMip3 = pH; }
            else gTdPadK = 0.0;
        } else if (h0 <= 0.5) {
            // Land at the sea's level (marsh, a sand bar: drawn as the sea): left alone too, except the apron.
            if (landK > 0.5) h0 = pH;
            else gTdPadK = 0.0;
        } else if (gTdPadK > 0.0) {
            h0 = mix(h0, pH, gTdPadK);
        }
        // A pad's apron is land on the map's water: the clearance stops short of every pad's graded disc.
        if (gTdWaterClearM > 0.0) {
            int n = int(cloud.padInfo.w + 0.5);
            [[dont_unroll]] for (int i = 0; i < n; ++i)
                gTdWaterClearM = min(gTdWaterClearM, length(q - cloud.padQ[i].xyz) - 2.0 * cloud.padAux[i].z - 1000.0);
        }
    }
    // ... and of every coast patch (its own shore: barrier islands the map draws as sea).
    if (gTdWaterClearM > 0.0 && cloud.coastInfo.x > 0.5) {
        int n = int(cloud.coastInfo.x + 0.5);
        [[dont_unroll]] for (int i = 0; i < n; ++i)
            gTdWaterClearM = min(gTdWaterClearM, length(q - cloud.coastC[i].xyz) - 1.5 * cloud.coastC[i].w - 1000.0);
    }
#endif
}

// Roughness from the DEM around a point: SIGNED relief against the ~21 km mean (mip 3) — ridges and
// peaks (above their surroundings) are rugged, valley floors (below them) are the flattest ground
// there is — plus elevation. The first cut used |relief| and dug 250 m pits into every Alpine valley
// floor, where the observer stands.
float tdRoughness(float h0, float hMip3) {
    float relief = h0 - hMip3;
    return clamp(0.12 + 0.88 * smoothstep(-250.0, 450.0, relief) * (0.35 + 0.65 * smoothstep(400.0, 2500.0, h0)),
                 0.06, 1.0);
}

// The octave-0 amplitude at a point (0 on water, fading in over the first 80 m of land).
float tdAmp0(float h0, float hMip3) {
    if (hMip3 <= kTdWaterMark) return 0.0;   // water: a flat surface at its level (tdDemAt)
    // (2026-10-29, perfhigh) Under ~4 cm the octaves are skipped (0 below 2 cm, eased back in by 4 cm): on low flat land
    // (deltas, coastal plains: h0 a few metres from the DEM's bilinear filter) every octave and the erosion ran at
    // centimetre amplitude for nothing — Shanghai from 3 km, sky pass 13.2 -> 9.6 ms, captures within the noise floor.
#ifndef SKY_LITE   // (no relief there; its SPIR-V budget)
    float a = cloud.terrainDetailAmpM * cloud.terrainDetailStrength * tdRoughness(h0, hMip3) * smoothstep(0.0, 80.0, h0) * gTdShoreK;
    return a * smoothstep(0.02, 0.04, a);
#else
    return cloud.terrainDetailAmpM * cloud.terrainDetailStrength * tdRoughness(h0, hMip3) * smoothstep(0.0, 80.0, h0);
#endif
}

// Upper bound on what octaves k.. can still add, given octave k's amplitude.
float tdTailBound(float ampK) { return ampK / max(1.0 - cloud.terrainDetailGain, 0.05); }

// ── The detail field, evaluated in stages ─────────────────────────────────────────────────────
struct TdState {
    float h;      // metres added to the DEM so far
    vec3  grad;   // tangential gradient of h (ECEF, metres per metre)
    vec3  slope;  // accumulated slope driving the damping
    float amp;    // amplitude of the NEXT octave
    float cell;   // cell size of the next octave
    int   k;      // next octave
    float rough;  // 0..1 roughness (material/AO)
    float amp0;   // octave-0 amplitude
    vec3  rel;    // noise-domain position (ECEF metres from the anchor cell origin)
    vec3  up;     // ECEF up
    vec3  flow;   // the slope the erosion follows: the gradient after the two largest octaves
    bool  ero;    // the erosion octaves have been added
    bool  lodDone; // the value octaves stopped at the LOD (none finer will run)
    float hEro;   // metres of h that came from them (debug view, the march's refinement)
    vec3  gEro;   // their tangential gradient (ECEF, m/m)
    float hC3;    // h after the first three octaves: the terrain shadow's surface (terrainSunShadow)
};

TdState tdBegin(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float h0, float hMip3) {
    TdState s;
    s.h = 0.0; s.grad = vec3(0.0); s.slope = vec3(0.0);
    s.ero = false; s.hEro = 0.0; s.gEro = vec3(0.0); s.flow = vec3(0.0); s.lodDone = false; s.hC3 = 0.0;
    s.rough = tdRoughness(h0, hMip3);
    s.amp0  = tdAmp0(h0, hMip3) * TD_PAD_K(q);   // graded flat under a launch pad
    s.amp   = s.amp0;
    s.cell  = kTdBaseCellM;
    s.k     = 0;
    vec3 off = tdSphereOffset(q);
    s.rel = cloud.terrainAnchorRel.xyz + off.x * enuX + off.y * enuY + off.z * enuZ;
    s.up  = tdUpECEF(q, enuX, enuY, enuZ);
    return s;
}

// ── Erosion octaves ───────────────────────────────────────────────────────────────────────────
// Each octave is a cell grid of jittered points, each drawing a cosine stripe whose phase runs
// ACROSS the local slope, so its ridges and grooves run down it; the weighted average over the 3x3
// neighbourhood gives gullies that wander and end. Each octave's direction follows the slope PLUS the
// octaves before it (tributaries run down the walls of the gully they feed — the branching; the
// terrainErosion.y slider scales that feedback).
//
// Differences from the source, each for a reason:
//  - a compact kernel (1 - d^2/R^2)^3, R = 1.25 cells, with the points jittered within the middle
//    half of their cell: every point that can reach p is in the 3x3, so cell borders have no seam
//    (the Gaussian of the source needs a 4x4 and still truncates);
//  - the value and its gradient are exact (weights' derivatives included): the gradient is the
//    shading normal and the branching input, not only an approximation;
//  - the 2D domain is world-fixed and anchored like the value noise: the ECEF plane perpendicular to
//    the dominant axis of up (dropping one coordinate keeps the anchor's integer cell exact), blended
//    between the two dominant axes near a cube-face edge. The projection stretches spacing up to
//    1.7x near the corners but not the direction: the stripes vary across the PROJECTED slope, and
//    the plane projection is a linear bijection on the tangent plane, so grooves run exactly downhill.
const int   kTdErosionOctaves = 2;
const int   kTdErosionFirstK  = 2;       // first cell 2048 / 2^2 = 512 m (x "Erosion size")

// "Erosion size" (review 6): the octaves' cells x 2^s, s = cloud.envMainObsDir.w in -1..2 (256-m to
// 2048-m first cell). Powers of two keep the lattice exactly world-fixed on the 2048-m anchor cells.
int tdErosionK() { return kTdErosionFirstK - int(clamp(floor(cloud.envMainObsDir.w + 0.5), -1.0, 2.0)); }

// The anchor's 2048-m cell in units of an octave's cell (2048 / 2^k): its integer part `off` and, for
// cells larger than 2048 m (k < 0), the remainder, in cells.
ivec2 tdEroAnchor(ivec2 anc2, int k, out vec2 rem) {
    rem = vec2(0.0);
    if (k >= 0) return anc2 << k;
    int   d = 1 << (-k);
    ivec2 q = ivec2(floor(vec2(anc2) / float(d)));
    rem = vec2(anc2 - q * d) / float(d);
    return q;
}
const float kTdErosionSum     = 0.75;    // 0.5 + 0.25: |sum| of the octave weights

// Upper bound on the erosion's height (|stripe average| <= 1, slope factor <= 1).
float tdErosionBound(float amp0) { return amp0 * cloud.terrainErosion.x * kTdErosionSum; }

// Three values in [-1, 1] from one hash (tdRand's mix): 11 + 11 + 10 bits.
vec3 tdRand3(ivec3 c) {
    uvec3 v = uvec3(c);
    uint h = v.x * 0x8da6b343u ^ v.y * 0xd8163841u ^ v.z * 0xcb1ab31fu;
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return vec3(float(h >> 21) * (2.0 / 2047.0), float((h >> 10) & 0x7FFu) * (2.0 / 2047.0),
                float(h & 0x3FFu) * (2.0 / 1023.0)) - 1.0;
}

// One octave at p (lattice units, lattice offset `off`), stripes varying along the unit 2D `dir`.
// Returns (value in [-1, 1], d/dp) per lattice unit. Each point draws its stripe at its own
// frequency (0.75-1.25 per cell): with one frequency, a far slope where only the 512-m octave is
// left read as regular parallel ripples (harness, the Andes from 30 km).
vec3 tdErosionCell(vec2 p, ivec2 off, int salt, vec2 dir) {
    const float kTwoPi = 6.2831853;
    const float kInvR2 = 1.0 / 1.5625;   // kernel radius 1.25 cells
    vec2  fl = floor(p);
    vec2  f  = p - fl;
    ivec2 i  = ivec2(fl) + off;
    float wsum = 0.0, vsum = 0.0;
    vec2  dwsum = vec2(0.0), dvsum = vec2(0.0);
    [[dont_unroll]] for (int c = 0; c < 9; ++c) {
        {
            int   x  = c % 3 - 1, y = c / 3 - 1;
            vec3  r  = tdRand3(ivec3(i + ivec2(x, y), salt));
            vec2  pp = f - (vec2(float(x), float(y)) + 0.5 + 0.25 * r.xy);
            float s  = 1.0 - dot(pp, pp) * kInvR2;
            if (s <= 0.0) continue;
            float w  = s * s * s;
            vec2  dw = (-6.0 * kInvR2 * s * s) * pp;
            float fr = kTwoPi * (1.0 + 0.25 * r.z);
            float ph = fr * dot(pp, dir);
            float cv = cos(ph), sv = sin(ph);
            wsum  += w;
            dwsum += dw;
            vsum  += w * cv;
            dvsum += dw * cv - (w * sv * fr) * dir;
        }
    }
    float v = vsum / wsum;               // wsum > 0: p's own cell point is always within R
    return vec3(v, (dvsum - v * dwsum) / wsum);
}

// Face axes: the two ECEF axes left when the dominant one (f) is dropped.
ivec2 tdFaceAxes(int f) { return f == 0 ? ivec2(1, 2) : (f == 1 ? ivec2(2, 0) : ivec2(0, 1)); }

// The erosion octaves on one face: vec4(height in amplitude units, gradient in ECEF per metre, not
// yet projected onto the tangent plane). g = the slope they follow (ECEF, m/m); amp = the metres
// one amplitude unit is (for the branching feedback, which is in real slope).
vec4 tdErosionFace(vec3 rel, int f, vec3 g, float amp, float lodM) {
    ivec2 ax     = tdFaceAxes(f);
    vec2  rel2   = vec2(rel[ax.x], rel[ax.y]);
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
    ivec2 anc2   = ivec2(anchor[ax.x], anchor[ax.y]);
    vec2  g2     = vec2(g[ax.x], g[ax.y]);
    float h = 0.0, a = 0.5;
    vec2  dh = vec2(0.0);                // per metre, face coordinates
    int   k0   = tdErosionK();
    float cell = kTdBaseCellM * exp2(-float(k0));
    [[dont_unroll]] for (int o = 0; o < kTdErosionOctaves; ++o) {
        // Twice the value noise's margin: a stripe period is one cell, so a cell of 2 LODs is a
        // stripe pattern at the resolution limit — the ripples above.
        float fade = smoothstep(2.0 * lodM, 4.0 * lodM, cell);
        if (fade <= 0.0) break;
        vec2 gs  = g2 + cloud.terrainErosion.y * amp * dh;   // slope + the gullies so far
        vec2 dir = vec2(-gs.y, gs.x) / max(length(gs), 1e-6);
        vec2  rem;
        ivec2 offA = tdEroAnchor(anc2, k0 + o, rem);
        vec3 e   = tdErosionCell(rel2 / cell + rem, offA, 4099 + 17 * f + o, dir);
        h  += a * fade * e.x;
        dh += (a * fade / cell) * e.yz;
        a *= 0.5;
        cell *= 0.5;
    }
    vec3 G = vec3(0.0);
    G[ax.x] = dh.x;
    G[ax.y] = dh.y;
    return vec4(h, G);
}

// The DEM's slope at up (ECEF, m/m): central differences over two texels of the bilinear DEM, which
// is continuous across texel borders (a one-sided difference of the bilinear jumps there, and the
// stripes would break along every texel edge) and smooth enough to steer by: stripes cross-cut the
// slope, so where its direction turns fast (a crest, a valley floor) they crowd into fringes — seen as
// thin parallel lines along the ridges with a one-texel difference (harness, Alps from 3.5 km). Only
// the erosion needs it, so only it pays the fetches.
vec3 tdDemGrad(sampler2D elevTex, vec3 up) {
    vec2  sz = vec2(textureSize(elevTex, 0));
    vec2  uv = dirToUV(up);
    vec2  du = vec2(1.0 / sz.x, 0.0), dv = vec2(0.0, 1.0 / sz.y);
    float hE = textureLod(elevTex, uv + du, 0.0).r, hW = textureLod(elevTex, uv - du, 0.0).r;
    float hN = textureLod(elevTex, uv - dv, 0.0).r, hS = textureLod(elevTex, uv + dv, 0.0).r;
    float cosLat = max(length(up.xy), 0.02);
    float dE = (hE - hW) * kElevRange / (4.0 * PI * R_EARTH * cosLat / sz.x);
    float dN = (hN - hS) * kElevRange / (2.0 * PI * R_EARTH / sz.y);
    vec3  east  = normalize(vec3(-up.y, up.x, 0.0) + vec3(1e-7, 0.0, 0.0));
    vec3  north = cross(up, east);
    return dE * east + dN * north;
}

// Add the erosion octaves to s (once). They follow the DEM slope plus the two largest octaves'
// (s.flow): the 512/256-m octaves turn too fast to steer 512-m gullies by (fringes on every crest).
void tdErosion(sampler2D elevTex, inout TdState s, float lodM) {
    s.ero = true;
    float strength = cloud.terrainErosion.x;
    if (strength <= 0.0 || s.amp0 <= 0.0) return;
    if (kTdBaseCellM * exp2(-float(tdErosionK())) <= 2.0 * lodM) return;
    vec3  g   = tdDemGrad(elevTex, s.up) + s.grad;
    g -= s.up * dot(g, s.up);
    // Gullies need a slope to run down: none on flats, valley floors and crests (where the slope's
    // direction flips, the other source of fringes).
    float amp = s.amp0 * strength * smoothstep(0.03, 0.25, length(g));
    if (amp <= 0.0) return;
    vec3 au = abs(s.up);
    int  f0 = (au.x >= au.y && au.x >= au.z) ? 0 : (au.y >= au.z ? 1 : 2);
    int  f1 = (f0 == 0) ? (au.y >= au.z ? 1 : 2) : (f0 == 1 ? (au.x >= au.z ? 0 : 2) : (au.x >= au.y ? 0 : 1));
    float w0 = 0.5 + 0.5 * smoothstep(0.0, 0.02, au[f0] - au[f1]);
    // One call site for both faces (a second site doubled the inlined code, and GLSL inlines all of
    // it: the shader's registers are sized for its largest path, so code that never runs still cost
    // every terrain pixel ~40% — measured with the harness).
    vec4 e  = vec4(0.0);
    int  nf = (w0 < 1.0) ? 2 : 1;
    [[dont_unroll]] for (int fi = 0; fi < nf; ++fi)
        e += (fi == 0 ? w0 + (1.0 - w0) * float(nf == 1) : 1.0 - w0) * tdErosionFace(s.rel, fi == 0 ? f0 : f1, g, amp, lodM);
    vec3 G = e.yzw - s.up * dot(e.yzw, s.up);
    s.h     += amp * e.x;
    s.hEro   = amp * e.x;
    s.gEro   = amp * G;
    s.grad  += amp * G;
    s.slope += amp * G;
}

// What the octaves not yet run can still add (the march's bounds).
float tdRemainingBound(TdState s) {
    return (s.k < kTdOctaves && !s.lodDone ? tdTailBound(s.amp) : 0.0) + (s.ero ? 0.0 : tdErosionBound(s.amp0));
}

// Run octaves s.k .. kEnd-1 (and stop at the LOD: octaves with a cell below lodM are dropped,
// faded in between lodM and 2*lodM). The erosion octaves run once, between the coarse and the fine
// octaves, whenever the call reaches past the coarse ones — also when the value octaves stopped at
// the LOD before that (the erosion's first cell is larger than theirs): a stop below the coarse
// octaves jumps to them with lodDone set, so the erosion still comes up. ONE call site for the
// erosion, and allowEro is a literal at every call site so the coarse-only paths compile without it.
void tdValueOctaves(inout TdState s, float lodM, int kEnd) {
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
    for (; s.k < kEnd; ++s.k) {
        float fade = s.lodDone ? 0.0 : smoothstep(lodM, 2.0 * lodM, s.cell);
        if (fade <= 0.0 || s.amp <= 0.0) {
            s.lodDone = true;
            if (s.k < kTdCoarseOctaves) { s.k = kTdCoarseOctaves - 1; continue; }
            s.k = kTdOctaves;
            break;
        }
        vec4 n  = tdNoised(s.rel / s.cell, anchor << s.k);
        vec3 g  = n.yzw / s.cell;
        g -= s.up * dot(g, s.up);                         // tangential part only
        s.slope += g * s.amp;
        float damp = 1.0 / (1.0 + cloud.terrainDetailErode * dot(s.slope, s.slope));
        s.h    += s.amp * fade * damp * n.x;
        s.grad += s.amp * fade * damp * g;
        if (s.k == 1)
            s.flow = s.grad;
        if (s.k <= kTdCoarseOctaves - 2)
            s.hC3 = s.h;
        s.amp  *= cloud.terrainDetailGain;
        s.cell *= 0.5;
    }
}
// The erosion call sits OUTSIDE the octave loop: inside it, an unrolled loop that starts at a
// runtime s.k cannot know which iteration reaches the coarse boundary, so the compiler copied the
// whole erosion into every iteration.
void tdOctaves(sampler2D elevTex, inout TdState s, float lodM, int kEnd, bool allowEro) {
    if (!allowEro || kEnd <= kTdCoarseOctaves) {
        tdValueOctaves(s, lodM, kEnd);
        return;
    }
    tdValueOctaves(s, lodM, kTdCoarseOctaves);
    if (!s.ero)
        tdErosion(elevTex, s, lodM);
    tdValueOctaves(s, lodM, kEnd);
}

// The full detail at q (for shading, AO, and the debug views).
struct TdSample {
    float h;     // metres added to the DEM
    vec3  grad;  // tangential gradient of h (ECEF, metres per metre)
    float rough; // 0..1 roughness used (material/AO)
    float amp;   // the octave-0 amplitude used (metres)
    float hEro;  // metres of h from the erosion octaves
    float hC3;   // metres of h from the first three octaves (the terrain shadow's surface)
};

// Shading-only micro relief: octaves 8..13 (8 m down to 0.25 m cells) — see tdMicroBump.
const int kTdMicroFirst = 8;
const int kTdMicroLast  = 13;
TdSample terrainDetail(sampler2D elevTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, float h0,
                       float hMip3, int kEnd) {
    TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
    tdOctaves(elevTex, st, lodM, kEnd, true);
    TdSample s;
    s.h = st.h; s.grad = st.grad; s.rough = st.rough; s.amp = st.amp0; s.hEro = st.hEro; s.hC3 = st.hC3;
    return s;
}

// The TRUE 3D point in the noise domain (not projected to the sea-level sphere like the heightfield's
// octaves): solid noise for the surface texture, so a steep face seen edge-on is not a vertical smear
// of one ground-plan value (the first cut's "curtains" on every hillside facing the observer).
vec3 tdSolidRel(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ) {
    return cloud.terrainAnchorRel.xyz + q.x * enuX + q.y * enuY + q.z * enuZ;
}

// Shading-only micro relief (rock and turf in the lighting within a few hundred metres, which the
// fractal alone left as smooth plastic): gradient noise at a constant SLOPE (amplitude proportional
// to the cell), solid in 3D, returned as the part of its gradient tangent to the macro normal nE
// (ECEF) — subtract it from nE. Gradient noise, not value noise: value noise's lattice showed as
// sheared boxes in the lighting at pebble scale.
// smoothness (0..1) flattens it: snow (the caller's day-map snow mask) is far smoother at metre scale
// than rock or turf. At full slope a snowfield under a 20-degree Sun turned half its metre-scale
// facets away from the Sun — near-black blobs across a glacier seen from the ground (harness
// flight). The floor on smooth ground came down from 0.35 to 0.25 of the rough value for the
// same reason.
vec3 tdMicroBump(vec3 q, vec3 nE, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, float rough, float smoothness) {
    vec3  rel = tdSolidRel(q, enuX, enuY, enuZ);
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
    vec3  gsum = vec3(0.0);
    float slopeAmp = 0.22 * max(rough, 0.25) * mix(1.0, 0.3, smoothness) * cloud.terrainDetailStrength;
    for (int k = kTdMicroFirst; k <= kTdMicroLast; ++k) {
        float cell = kTdBaseCellM / float(1 << k);
        float fade = smoothstep(lodM, 2.0 * lodM, cell);
        if (fade <= 0.0) break;
        vec4 n = tdGradNoised(rel / cell, anchor << k);
        gsum += fade * slopeAmp * n.yzw;               // amplitude slopeAmp*cell, per metre: cancels
    }
    return gsum - nE * dot(gsum, nE);
}

// World-fixed albedo mottle in [-1, 1] at q: four octaves of the same anchored value noise
// (32, 8, 2 and 0.5 m cells, decorrelated from the height field by a lattice offset), solid in 3D,
// each faded out once the pixel footprint `foot` reaches its cell size, so it never shimmers.
float tdMicro(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float foot) {
    vec3  rel = tdSolidRel(q, enuX, enuY, enuZ);
    ivec3 anchor = ivec3(cloud.terrainAnchorCell.xyz);
    float m = 0.0, wsum = 0.0;
    for (int j = 0; j < 4; ++j) {
        int   k    = 6 + 2 * j;               // 32, 8, 2, 0.5 m
        float cell = kTdBaseCellM / float(1 << k);
        float w    = 1.0 - smoothstep(0.12 * cell, 0.4 * cell, foot);
        if (w <= 0.0) break;
        m    += w * tdNoised(rel / cell, (anchor << k) + ivec3(911, 373, 1297)).x;
        wsum += 1.0;
    }
    return wsum > 0.0 ? m / wsum : 0.0;
}

// Geometry and shading LODs for a point at distance t along a ray with the given pixel angle.
// lodScale > 1 coarsens the geometry (scene_depth.comp, which only needs occlusion).
float tdGeomLodM(float t, float pixAngle) { return max(2.0 * pixAngle * t, 0.012 * t); }
// 3 px: finer normal detail than that aliases into a paper-like grain at a few km.
float tdShadeLodM(float t, float pixAngle) { return max(3.0 * pixAngle * t, 0.25); }

// Full terrain height (DEM + detail) at q. h0 returns the DEM part. terrainHeightCoarse: the same
// up to kEnd <= kTdCoarseOctaves, without the erosion (shadows, the tail march) — a separate
// function so those paths do not carry its code.
#ifdef TD_CLIPMAP
// ── The clipmap's variants (terrain_clip.glsl): the VALUE octaves read from the baked levels; the DEM and the
// erosion octaves as ever. The erosion is not baked: its gullies crease at the scale of a pixel, far below a level's
// texel (a baked erosion drew every gully soft and its low-Sun shading flat: harness_runs/cloudsky/tc, 2026-11-10),
// and it was already evaluated once per march and taken as a plane round that point (terrainHeightLinEro).
#include "terrain_clip.glsl"
#ifdef TD_STREAM
// ── The streamed ground (terrain_clip.glsl's TD_STREAM note) ──
// The ground at q (m; below 0 in the sea) at the geometry LOD lodM: one lookup, the DEM's past the last level.
float tsGround(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM) {
    vec3  off = tdSphereOffset(q);
    vec2  d   = tcPlane(off.x * enuX + off.y * enuY + off.z * enuZ);
    float fade, h = 0.0;
    int   j = tcLevelAt(d, lodM, fade);
    if (j < kTcLevels) h = tcHeightAt(j, d);
    if (j + 1 < kTcLevels) {
        if (fade < 1.0) h = mix(tcHeightAt(j + 1, d), h, fade);
    } else if (j >= kTcLevels || fade < 1.0) {
        // (~600 km out, or a pixel of kilometres: the DEM itself and the water map's sea. tdDemAt's shores, coves, surge
        // and pads are far under a pixel there, and its code was written out here at each of this function's ~14 calls.)
        vec2  uv = tdUV(q, enuX, enuY, enuZ);
        vec2  wm = textureLod(specTex, uv, 0.0).rg;
        float hD = (wm.r > 0.5 && wm.g < 15.5 / 255.0) ? -1.0
                 : max(0.0, textureLod(elevTex, uv, 0.0).r * kElevRange - kElevOffset);
        h = j < kTcLevels ? mix(hD, h, fade) : hD;
    }
    return h;
}
// B at q, the slope turned to ECEF (tangent to the sphere there): xyz = the slope, w = the relief. share: streamed.
vec4 tsSlope(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, out float share) {
    vec3  off = tdSphereOffset(q);
    vec4  b   = tcSide(off.x * enuX + off.y * enuY + off.z * enuZ, lodM);
    vec3  up  = tdUpECEF(q, enuX, enuY, enuZ);
    float gU  = -(b.y * dot(tcAxE.xyz, up) + b.z * dot(tcAxN.xyz, up)) / max(dot(tcAxU.xyz, up), 0.5);
    share = b.w;
    return vec4(b.y * tcAxE.xyz + b.z * tcAxN.xyz + gU * tcAxU.xyz, b.x);
}
#endif
// The value octaves' height at q (A): every octave in LOD range, damped by the slope the erosion added, as baked.
float tdClipH(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM) {
    vec3 off = tdSphereOffset(q);
    return tcDetail(off.x * enuX + off.y * enuY + off.z * enuZ, lodM);
}
// The erosion at q: tdErosion fed the coarse octaves' gradient from the bake (B.yz, along the anchor's east / north;
// tangent to the sphere at q, so its third component follows) instead of running them.
void tdClipErosion(sampler2D elevTex, inout TdState st, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM) {
    // (tdErosion's own early returns, before the lookup: past ~21 km the gullies are out of LOD range.)
    if (cloud.terrainErosion.x <= 0.0 || st.amp0 <= 0.0 || kTdBaseCellM * exp2(-float(tdErosionK())) <= 2.0 * lodM) {
        st.ero = true;
        return;
    }
    vec3  off = tdSphereOffset(q);
    vec4  sd  = tcSide(off.x * enuX + off.y * enuY + off.z * enuZ, lodM);
    float gU  = -(sd.y * dot(tcAxE.xyz, st.up) + sd.z * dot(tcAxN.xyz, st.up)) / max(dot(tcAxU.xyz, st.up), 0.5);
    st.grad = sd.y * tcAxE.xyz + sd.z * tcAxN.xyz + gU * tcAxU.xyz;
    tdErosion(elevTex, st, lodM);
}
// (The observer's ground under the scene-depth knockout, and nothing else: the value octaves alone.)
float terrainHeightDetailed(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
                            float lodM, int kEnd, out float h0) {
#ifdef TD_STREAM
    h0 = max(tsGround(elevTex, specTex, q, enuX, enuY, enuZ, lodM), 0.0);
    return h0;
#else
    float hMip3;
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
    if (!tdEnabled()) return h0;
    return h0 + tdClipH(q, enuX, enuY, enuZ, lodM);
#endif
}
// kEnd below the coarse octaves' count: the first three octaves (the terrain shadow's surface, B.x); else the value
// octaves (the march's tail, which took the coarse ones).
float terrainHeightCoarse(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
                          float lodM, int kEnd, out float h0) {
#ifdef TD_STREAM
    h0 = max(tsGround(elevTex, specTex, q, enuX, enuY, enuZ, lodM), 0.0);
    return h0;
#else
    float hMip3;
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
    if (!tdEnabled()) return h0;
    if (kEnd >= kTdCoarseOctaves) return h0 + tdClipH(q, enuX, enuY, enuZ, lodM);
    vec3 off = tdSphereOffset(q);
    return h0 + tcSide(off.x * enuX + off.y * enuY + off.z * enuZ, lodM).x;
#endif
}
#else
float terrainHeightDetailed(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
                            float lodM, int kEnd, out float h0) {
    float hMip3;
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
    if (!tdEnabled()) return h0;
    TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
    tdOctaves(elevTex, st, lodM, kEnd, true);
    return h0 + st.h;
}
float terrainHeightCoarse(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
                          float lodM, int kEnd, out float h0) {
    float hMip3;
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
    if (!tdEnabled()) return h0;
    TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
    tdOctaves(elevTex, st, lodM, kEnd, false);
    return h0 + st.h;
}
// The full height with the erosion taken as a plane through (qB, hEroB, slope gEroB) — for the
// march's refinement inside a bracket a few metres to tens of metres long, where the 256/512-m
// gullies are flat to a few centimetres. The erosion was ~4 ms of the terrain passes at ground
// level and the refinement was half of its evaluations (harness perf, 2026-09-25).
float terrainHeightLinEro(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ,
                          float lodM, vec3 qB, float hEroB, vec3 gEroB) {
    float h0, hMip3;
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
    if (!tdEnabled()) return h0;
    TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
    tdValueOctaves(st, lodM, kTdCoarseOctaves);
    vec3 d = q - qB;
    float he = hEroB + dot(gEroB, d.x * enuX + d.y * enuY + d.z * enuZ);
    st.h += he; st.grad += gEroB; st.slope += gEroB; st.ero = true;
    tdValueOctaves(st, lodM, kTdOctaves);
    return h0 + st.h;
}

#endif // TD_CLIPMAP
// The observer's ground: DEM + full detail right under the eye, so the eye (observerPos, +2 m) can
// never sit inside a detail bump. The one definition for every pass that shares the depth buffer.
float observerEffHeightDetailed(sampler2D elevTex, sampler2D specTex, vec4 obsECEFDir) {
    vec3 enuX, enuY, enuZ;
    enuBasis(obsECEFDir.xyz, enuX, enuY, enuZ);
    float h0;
    float g = terrainHeightDetailed(elevTex, specTex, vec3(0.0), enuX, enuY, enuZ, 0.0, kTdOctaves, h0);
    return max(max(g, 0.0), max(0.0, obsECEFDir.w));
}

// The erosion at the hit point of the last terrainMarchDetailed(), for the caller's shading
// (terrainDetailLinEro): xyz = its gradient, w = its height, at gTdHitEroQ. Zero for hits that
// carry no erosion (DEM-only, or the coarse tail march — consistent with their geometry). A module
// variable rather than out-parameters so the depth passes, which ignore it, are unchanged.
vec4 gTdHitEro  = vec4(0.0);
vec3 gTdHitEroQ = vec3(0.0);

// The full detail at q with the erosion as the plane the march left (see terrainHeightLinEro): the
// shading normal, at the shading LOD. Saves one full erosion evaluation per terrain pixel.
TdSample terrainDetailLinEro(vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM, float h0, float hMip3) {
    TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
    tdValueOctaves(st, lodM, kTdCoarseOctaves);
    vec3 d = q - gTdHitEroQ;
    st.hEro = gTdHitEro.w + dot(gTdHitEro.xyz, d.x * enuX + d.y * enuY + d.z * enuZ);
    st.gEro = gTdHitEro.xyz;
    st.h += st.hEro; st.grad += st.gEro; st.slope += st.gEro; st.ero = true;
    tdValueOctaves(st, lodM, kTdOctaves);
    TdSample s;
    s.h = st.h; s.grad = st.grad; s.rough = st.rough; s.amp = st.amp0; s.hEro = st.hEro; s.hC3 = st.hC3;
    return s;
}

// ── Edge coverage (TERRAIN_EDGES_PLAN phase 1.1, 2026-11-23) ──────────────────────────────────────
// TD_EDGE_AA (sat_sky.frag's SKY_TAA variants): how closely a ray that did NOT hit a near crest passed over it, in pixel
// footprints (e = the smallest true gap / (pixAngle * t)). The crest is the nearest surface the half-res depth found
// round this pixel (sat_sky.frag's seed, tNear): next to a silhouette that is the ridge the pixel below hits. A ray one
// pixel above a hit passes within ~1-2 footprints of what that hit: the march counts a pass within ONE footprint as a
// hit, so its silhouette is the e = 1 line, and sat_sky.frag marks e - 1 < 1; sky_taa.comp blends those pixels toward
// the world-down neighbour by 2 - e (a 1-px ramp from the geometry itself, continuous with the march's silhouette).
// The true gap along the ray is bumpy at the footprint's scale (the detail octaves down to the geometry LOD), so a
// search from a bracket's ends (halving, a golden section) settled on side bumps: 2-7 footprints next to the edge. And
// the march's own samples are no help: up to 1.5% of t apart, and their gaps are mostly lower bounds that subtract the
// detail's whole amplitude (a candidate taken from them was a different bump; both measured on view b, 2026-11-23).
// So: TD_EDGE_SCAN points two footprints apart from just before tNear (the depth pass's envelope stops early, never
// late), then a golden section on the two intervals round the best; the smallest of all. The window matters most:
// tNear is the nearest of four half-res texels (one can hit the face rows below, nearer) and the envelope stops up to
// tens of metres short, so the crest lies tens of footprints past it. Measured on view b's ridge, the pixel above
// the silhouette: window 20 footprints, median e 1.67 (30% < 1); 44: 1.44; 64: 1.26 (86% < 2), the pixel two
// above 2.4 -- one footprint per row, as it should be. Every number is a true gap
// at some point of the ray, never below the real closest approach: an error only weakens the blend.
// ONE call site of the height, inside the loop: the sky pass's speed follows its code size (render-pipeline.md).
#ifdef TD_EDGE_AA
#ifndef TD_EDGE_SCAN
#define TD_EDGE_SCAN 32
#endif
#ifndef TD_EDGE_GOLD
#define TD_EDGE_GOLD 6
#endif
float tdEdgeCoverage(sampler2D elevTex, sampler2D specTex, float hEye, vec3 dir, vec3 enuX, vec3 enuY, vec3 enuZ,
                     float tNear, float pixAngle) {
    const float kR = 0.381966;
    float dS = 2.0 * pixAngle * tNear;                 // two footprints
    float a  = max(tNear - 2.0 * dS, 1.0);
    float c  = 0.0;
    float gBest = 1e30, tBest = a;
    float x1 = 0.0, x2 = 0.0, f1 = 0.0, f2 = 0.0;
    bool  at1 = true;                                  // golden section: the point to evaluate next, x1 else x2
    for (int k = 0; k < TD_EDGE_SCAN + TD_EDGE_GOLD; ++k) {
        if (k == TD_EDGE_SCAN) {                       // the scan intervals either side of the best
            a = tBest - dS; c = tBest + dS;
            x1 = a + kR * (c - a); x2 = c - kR * (c - a);
        }
        float tt = (k < TD_EDGE_SCAN) ? a + float(k) * dS : (at1 ? x1 : x2);
        vec3  q  = vec3(0.0, 0.0, hEye) + tt * dir;
#ifdef TD_STREAM
        float g = tdAltitude(q) - max(tsGround(elevTex, specTex, q, enuX, enuY, enuZ, tdGeomLodM(tt, pixAngle)), 0.0);
#else
        float h0, hMip3;
        tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
        float g = tdAltitude(q) - h0;
        if (tdEnabled()) {
            float lod = tdGeomLodM(tt, pixAngle);
            TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
#ifdef TD_CLIPMAP
            tdClipErosion(elevTex, st, q, enuX, enuY, enuZ, lod);
            g -= tdClipH(q, enuX, enuY, enuZ, lod) + st.hEro;
#else
            tdOctaves(elevTex, st, lod, kTdOctaves, true);
            g -= st.h;
#endif
        }
#endif
        float gF = g / max(pixAngle * tt, 1e-6);       // in footprints
        if (gF < gBest) { gBest = gF; if (k < TD_EDGE_SCAN) tBest = tt; }
        if (k < TD_EDGE_SCAN) continue;
        if (at1) f1 = gF; else f2 = gF;
        if (k == TD_EDGE_SCAN) { at1 = false; continue; }
        if (f1 < f2) { c = x2; x2 = x1; f2 = f1; x1 = a + kR * (c - a); at1 = true; }
        else         { a = x1; x1 = x2; f1 = f2; x2 = c - kR * (c - a); at1 = false; }
    }
    return max(gBest, 0.0);
}
#endif

// ── The march ─────────────────────────────────────────────────────────────────────────────────
// Returns the distance to the first terrain hit along dir, or -1. hEye = observer height above
// the sea-level sphere (obsEffH + 2). tExit bounds the search (sea-level hit, shell exit, reach).
//
// Per sample, from cheapest to dearest:
//   - above DEM + the local bound on ALL the detail: step on that gap (DEM fetches only);
//   - else run the coarse octaves; above the coarse surface + the bound on the fine ones: step on
//     that gap;
//   - else run the fine octaves too and step on the true gap.
// Steps are a fraction of the gap (relaxation), never below minStep(t); a sign change is refined
// by bisection on the same height function; passing within one pixel footprint of the surface is
// a hit. Grazing rays are what cost: that, the step floor (1% of t, rising with the step count)
// and maxSteps bound them. lodScale coarsens the geometry LOD.
//
// envelope = true (scene_depth.comp): return where the ray first meets the coarse surface PLUS the
// bound on every octave it did not evaluate, never running the fine octaves. That is always at or
// before the true surface, whatever the LOD — which is what makes it a safe seed for sat_sky.frag's
// full-resolution march (it starts there) — and cheap. Consumers of the shared depth (cloud and
// beam clamps, the cloud-shadow start point) see a surface at most that bound (~30 m on the most
// rugged terrain) above the real one.
#if defined(TD_CLIPMAP) && defined(TD_STREAM)
// The streamed ground's march: every sample is the ground itself (tsGround), so a step is 0.6 of the true gap and a sign
// change closes by regula falsi (Illinois). The sea is no hit (the callers' sea sphere). The rest of the signature is
// the other marches'.
float terrainMarchDetailed(sampler2D elevTex, sampler2D specTex, float hEye, vec3 dir,
                           vec3 enuX, vec3 enuY, vec3 enuZ, float tStart, float tExit, float pixAngle,
                           int maxSteps, float lodScale, bool envelope, int coarseK, out int stepsUsed) {
    stepsUsed = 0;
    gTdHitEro = vec4(0.0);
    float t = max(tStart, 2.0), tPrev = t, gPrev = 0.0;
    float tail = 0.0;                                    // out of steps: the step that reaches tExit in 48 more
    bool  atExit = false;
    for (int i = 0; i < maxSteps + 48; ++i) {
        if (t > tExit) {
            if (atExit || tPrev >= tExit) break;
            t = tExit;
            atExit = true;
        }
        stepsUsed = i + 1;
        vec3  q    = vec3(0.0, 0.0, hEye) + t * dir;
        float rayH = tdAltitude(q);
        if (rayH < -1.0) break;
        float h   = tsGround(elevTex, specTex, q, enuX, enuY, enuZ, tdGeomLodM(t, pixAngle) * lodScale);
        float gap = rayH - max(h, 0.0);
        if (gap < 0.0) {
            float tA = tPrev, gA = max(gPrev, 1e-3), tB = t, gB = gap;
            for (int j = 0; j < 4; ++j) {
                float tM = tA + (tB - tA) * gA / (gA - gB);
                vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                float gM = tdAltitude(qm) - max(tsGround(elevTex, specTex, qm, enuX, enuY, enuZ,
                                                         tdGeomLodM(tM, pixAngle) * lodScale), 0.0);
                if (gM < 0.0) { tB = tM; gB = gM; gA *= 0.5; }
                else          { tA = tM; gA = max(gM, 1e-3); gB *= 0.5; }
            }
            return tA + (tB - tA) * gA / (gA - gB);
        }
        if (h > 0.0 && gap < pixAngle * t) return t;
        if (i == maxSteps) tail = max((tExit - t) / 48.0, 50.0);
        float grow    = min(float(i) / float(maxSteps), 1.0);
        float minStep = tail > 0.0 ? 0.2 * tail : max(0.5, t * mix(0.015, 0.05, grow * grow));
        float maxStep = tail > 0.0 ? tail : clamp(t * 0.3, 20.0, 12000.0);
        tPrev = t;
        gPrev = gap;
        t += clamp(0.6 * gap, minStep, maxStep);
    }
    return -1.0;
}
#elif defined(TD_CLIPMAP)
// The clipmap's march: the procedural march's steps and tests with the value octaves one lookup.
//   - above the DEM + the bound on all the detail: step on that gap (DEM fetches only), as ever;
//   - else read the value octaves; above them + the bound on the erosion: step on that gap;
//   - else evaluate the erosion at the sample (tdClipErosion) and step on the true gap; a sign change is refined by
//     regula falsi with the erosion as the plane through that sample, which also goes to the caller's shading normal
//     (gTdHitEro), exactly as in the procedural march. (envelope and coarseK are the procedural march's.)
float terrainMarchDetailed(sampler2D elevTex, sampler2D specTex, float hEye, vec3 dir,
                           vec3 enuX, vec3 enuY, vec3 enuZ, float tStart, float tExit, float pixAngle,
                           int maxSteps, float lodScale, bool envelope, int coarseK, out int stepsUsed) {
    stepsUsed = 0;
    gTdHitEro = vec4(0.0);
    bool  detail = tdEnabled();
    float t = max(tStart, 2.0), tPrev = t;
    float prevGap = 0.0;        // the TRUE gap at tPrev, when it was computed (regula falsi)
    bool  prevGapValid = false;
    bool  atExit = false;
    for (int i = 0; i < maxSteps; ++i) {
        if (t > tExit) {
            if (atExit || tPrev >= tExit) break;
            t = tExit;
            atExit = true;
        }
        stepsUsed = i + 1;
        vec3  q    = vec3(0.0, 0.0, hEye) + t * dir;
        float rayH = tdAltitude(q);
        if (rayH < -1.0) break;
        float h0, hMip3;
        tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
        float grow    = float(i) / float(maxSteps);
        float minStep = max(0.5, t * mix(0.015, 0.05, grow * grow));
        float maxStep = clamp(t * 0.3, 20.0, 12000.0);
        float amp0 = detail ? tdAmp0(h0, hMip3) * TD_PAD_LAST : 0.0;
        float eroBound = detail ? tdErosionBound(amp0) : 0.0;
        float allBound = detail ? tdTailBound(amp0) + eroBound : 0.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        float stepFloor = 0.0;   // over open water: the distance to any land (gTdWaterClearM), at most 12 km a step
#endif
        float gap;
        if (rayH > h0 + allBound) {
            gap = rayH - h0 - allBound;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
            if (hMip3 <= kTdWaterMark) stepFloor = min(TD_WATER_CLEAR, 12000.0);
#endif
        } else if (!detail) {
            gap = rayH - h0;
            if (gap < 0.0) {
                float tLo = tPrev, tHi = t;
                for (int j = 0; j < 10; ++j) {
                    float tM = 0.5 * (tLo + tHi);
                    vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                    float m0, m3;
                    tdDemAt(elevTex, specTex, qm, enuX, enuY, enuZ, m0, m3);
                    if (tdAltitude(qm) < m0) tHi = tM; else tLo = tM;
                }
                return 0.5 * (tLo + tHi);
            }
        } else {
            float lod = tdGeomLodM(t, pixAngle) * lodScale;
            float hv  = tdClipH(q, enuX, enuY, enuZ, lod);
            gap = rayH - h0 - hv - eroBound;
            if (gap <= 0.0) {
                TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
                tdClipErosion(elevTex, st, q, enuX, enuY, enuZ, lod);
                gap = rayH - h0 - hv - st.hEro;
                if (gap >= 0.0 && gap < pixAngle * t) {
                    gTdHitEro = vec4(st.gEro, st.hEro); gTdHitEroQ = q;
                    return t;
                }
                if (gap < 0.0) {
                    float tA = tPrev, gA = max(prevGap, 1e-3), tB = t, gB = gap;
                    for (int j = prevGapValid ? 0 : -1; j < 3; ++j) {
                        float tM = (j < 0) ? tA : tA + (tB - tA) * gA / (gA - gB);
                        vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                        float m0, m3;
                        tdDemAt(elevTex, specTex, qm, enuX, enuY, enuZ, m0, m3);
                        vec3  dq = qm - q;
                        float gM = tdAltitude(qm) - m0 - tdClipH(qm, enuX, enuY, enuZ, tdGeomLodM(tM, pixAngle) * lodScale)
                                 - (st.hEro + dot(st.gEro, dq.x * enuX + dq.y * enuY + dq.z * enuZ));
                        if (j < 0)            gA = max(gM, 1e-3);
                        else if (gM < 0.0)  { tB = tM; gB = gM; }
                        else                { tA = tM; gA = max(gM, 1e-3); }
                    }
                    gTdHitEro = vec4(st.gEro, st.hEro); gTdHitEroQ = q;
                    return tA + (tB - tA) * gA / (gA - gB);
                }
                prevGap = gap;
                prevGapValid = true;
                tPrev = t;
                t += clamp(0.6 * gap, minStep, maxStep);
                continue;
            }
        }
        prevGapValid = false;
        tPrev = t;
        t += TD_STEP_FLOOR(clamp(0.6 * gap, minStep, maxStep), stepFloor);
    }
    // Out of budget before tExit: finished in at most 48 steps sized to reach tExit (the procedural march's tail).
    if (t < tExit) {
        float tailStep = max((tExit - t) / 48.0, 50.0);
        for (int i = 0; i < 48 && t < tExit; ++i) {
            vec3  q  = vec3(0.0, 0.0, hEye) + t * dir;
            float h0;
            float gap = tdAltitude(q) - terrainHeightCoarse(elevTex, specTex, q, enuX, enuY, enuZ,
                                                            tdGeomLodM(t, pixAngle) * lodScale, kTdCoarseOctaves, h0);
            if (gap < 0.0) {
                float tLo = tPrev, tHi = t;
                for (int j = 0; j < 8; ++j) {
                    float tM = 0.5 * (tLo + tHi);
                    vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                    float m0;
                    float mT = terrainHeightCoarse(elevTex, specTex, qm, enuX, enuY, enuZ,
                                                   tdGeomLodM(tM, pixAngle) * lodScale, kTdCoarseOctaves, m0);
                    if (tdAltitude(qm) < mT) tHi = tM; else tLo = tM;
                }
                return 0.5 * (tLo + tHi);
            }
            tPrev = t;
            t += clamp(0.6 * gap, 0.2 * tailStep, tailStep);
        }
    }
    return -1.0;
}
#else
float terrainMarchDetailed(sampler2D elevTex, sampler2D specTex, float hEye, vec3 dir,
                           vec3 enuX, vec3 enuY, vec3 enuZ, float tStart, float tExit, float pixAngle,
                           int maxSteps, float lodScale, bool envelope, int coarseK, out int stepsUsed) {
    stepsUsed = 0;
    gTdHitEro = vec4(0.0);
    bool  detail = tdEnabled();
    float t = max(tStart, 2.0), tPrev = t;
    // An envelope hit only counts once the ray has been OUTSIDE the envelope: an eye 2 m above the
    // ground starts inside it (the fine bound is tens of metres), and without this every ground-
    // level ray would "hit" at t = 2 — a useless seed.
    bool armed = false;
    float prevGap = 0.0;        // the TRUE gap at tPrev, when it was computed (regula falsi)
    bool  prevGapValid = false;
    bool  atExit = false;
    for (int i = 0; i < maxSteps; ++i) {
        // A step that would pass tExit lands ON it once, so a crossing in the last step is bracketed.
        // The step floor (1.5-5% of t, for grazing rays) is ~1 km at 70 km: over low land a steep ray's
        // last step jumped from above the ground to beyond the sea sphere and the march reported a MISS
        // — flat, unlit sea-level land in rings about the nadir, wherever the jump happened to straddle
        // it (user snapshots 2 and 8).
        if (t > tExit) {
            if (atExit || tPrev >= tExit) break;
            t = tExit;
            atExit = true;
        }
        stepsUsed = i + 1;
        vec3  q    = vec3(0.0, 0.0, hEye) + t * dir;
        float rayH = tdAltitude(q);
        if (rayH < -1.0) break;
        float h0, hMip3;
        tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
        float grow    = float(i) / float(maxSteps);
        float minStep = max(0.5, t * mix(0.015, 0.05, grow * grow));
        // The cap only binds far above the terrain (0.6 * gap is safe for any DEM slope below ~0.6):
        // at 2.5 km, rays leaving the terrain shell a few degrees above the horizon took 160-220
        // steps in the half-res depth pass (harness probe) — most of that pass's cost at ground level.
        float maxStep = clamp(t * 0.3, 20.0, 12000.0);
        float gap;
        float amp0 = detail ? tdAmp0(h0, hMip3) * TD_PAD_LAST : 0.0;
        float allBound = detail ? tdTailBound(amp0) + tdErosionBound(amp0) : 0.0;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
        float stepFloor = 0.0;   // over open water: the distance to any land (gTdWaterClearM), at most 12 km a step
#endif
        if (rayH > h0 + allBound) {
            gap = rayH - h0 - allBound;
            armed = true;
#if !defined(SKY_LITE) && !defined(SKY_ENV)
            if (hMip3 <= kTdWaterMark) stepFloor = min(TD_WATER_CLEAR, 12000.0);
#endif
        } else if (!detail) {
            gap = rayH - h0;
            if (gap < 0.0) {
                float tLo = tPrev, tHi = t;
                for (int j = 0; j < 10; ++j) {
                    float tM = 0.5 * (tLo + tHi);
                    vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                    float m0, m3;
                    tdDemAt(elevTex, specTex, qm, enuX, enuY, enuZ, m0, m3);
                    if (tdAltitude(qm) < m0) tHi = tM; else tLo = tM;
                }
                return 0.5 * (tLo + tHi);
            }
        } else {
            TdState st = tdBegin(q, enuX, enuY, enuZ, h0, hMip3);
            float lod = tdGeomLodM(t, pixAngle) * lodScale;
            tdOctaves(elevTex, st, lod, coarseK, false);
            float fineBound = tdRemainingBound(st);
            gap = rayH - h0 - st.h - fineBound;
            if (envelope && armed && gap < pixAngle * t)
                return (gap >= 0.0) ? t : tPrev;   // conservative: the last sample before, if inside
            if (gap > 0.0)
                armed = true;
            if (gap <= 0.0) {
                tdOctaves(elevTex, st, lod, kTdOctaves, true);
                gap = rayH - h0 - st.h;
                // Within a pixel footprint of the surface is a hit: a ray skimming a slope or a
                // plain would otherwise creep along it in ever smaller relaxation steps (and a ray
                // that runs out of steps is a MISS). IQ's "Elevated" terminates the same way.
                if (gap >= 0.0 && gap < pixAngle * t) {
                    gTdHitEro = vec4(st.gEro, st.hEro); gTdHitEroQ = q;
                    return t;
                }
                if (gap < 0.0) {
                    // Bracket [tPrev, t]: regula falsi on the same height function. The bracket is
                    // a fraction of the gap one step back, so three secant steps land well inside a
                    // pixel; bisection took eight full evaluations for the same answer.
                    // One evaluation site (j = -1 fills in the gap at tPrev when the last step did
                    // not compute it): each inlined full-height call is the whole detail + erosion.
                    float tA = tPrev, gA = max(prevGap, 1e-3), tB = t, gB = gap;
                    for (int j = prevGapValid ? 0 : -1; j < 3; ++j) {
                        float tM = (j < 0) ? tA : tA + (tB - tA) * gA / (gA - gB);
                        vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                        float gM = tdAltitude(qm) - terrainHeightLinEro(elevTex, specTex, qm, enuX, enuY, enuZ,
                                                                        tdGeomLodM(tM, pixAngle) * lodScale,
                                                                        q, st.hEro, st.gEro);
                        if (j < 0)            gA = max(gM, 1e-3);
                        else if (gM < 0.0)  { tB = tM; gB = gM; }
                        else                { tA = tM; gA = max(gM, 1e-3); }
                    }
                    gTdHitEro = vec4(st.gEro, st.hEro); gTdHitEroQ = q;
                    return tA + (tB - tA) * gA / (gA - gB);
                }
                prevGap = gap;
                prevGapValid = true;
                tPrev = t;
                t += clamp(0.6 * gap, minStep, maxStep);
                continue;
            }
        }
        prevGapValid = false;
        tPrev = t;
        t += TD_STEP_FLOOR(clamp(0.6 * gap, minStep, maxStep), stepFloor);
    }
    // Out of budget before tExit: a long grazing ray (the far side of a valley, a horizon seen from
    // a summit). Finish it in at most 48 steps sized to reach tExit, on the DEM plus the coarse
    // octaves (those still in LOD range). Returning a miss here punched sky-coloured holes through
    // terrain — the half-res depth said "sky", so the full-res pass skipped the pixel. A DEM-only
    // tail was the first fix and still missed hills that exist only in the detail (found with the
    // harness `probe`: seed "SKY", but a march from the eye hit at 2.6 km after 150 steps).
    if (t < tExit) {
        float tailStep = max((tExit - t) / 48.0, 50.0);
        for (int i = 0; i < 48 && t < tExit; ++i) {
            vec3  q  = vec3(0.0, 0.0, hEye) + t * dir;
            float h0;
            float gap = tdAltitude(q) - terrainHeightCoarse(elevTex, specTex, q, enuX, enuY, enuZ,
                                                            tdGeomLodM(t, pixAngle) * lodScale, coarseK, h0);
            if (gap < 0.0) {
                float tLo = tPrev, tHi = t;
                for (int j = 0; j < 8; ++j) {
                    float tM = 0.5 * (tLo + tHi);
                    vec3  qm = vec3(0.0, 0.0, hEye) + tM * dir;
                    float m0;
                    float mT = terrainHeightCoarse(elevTex, specTex, qm, enuX, enuY, enuZ,
                                                   tdGeomLodM(tM, pixAngle) * lodScale, coarseK, m0);
                    if (tdAltitude(qm) < mT) tHi = tM; else tLo = tM;
                }
                return 0.5 * (tLo + tHi);
            }
            tPrev = t;
            t += clamp(0.6 * gap, 0.2 * tailStep, tailStep);
        }
    }
    return -1.0;
}

#endif // TD_CLIPMAP

// The surface a hit or a sea-level crossing lies on, for the sky pass and the depth pass: h0 the height, hMip3 the DEM's
// ~20 km mean or kTdWaterMark on water. TD_STREAM: the streamed ground decides (its coast is A's zero; a lake is the
// water map's, where the ground is flat: the map's ~5-km outlines climb the banks).
void tdSurfAt(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 enuX, vec3 enuY, vec3 enuZ, float lodM,
              out float h0, out float hMip3) {
    tdDemAt(elevTex, specTex, q, enuX, enuY, enuZ, h0, hMip3);
#if defined(TD_CLIPMAP) && defined(TD_STREAM)
    if (h0 > 0.0 && h0 < 12.0 && hMip3 <= kTdWaterMark) return;                  // a storm surge's sea
    bool  lake = hMip3 <= kTdWaterMark && h0 > 0.0;
    float h    = tsGround(elevTex, specTex, q, enuX, enuY, enuZ, lodM);
    if (lake) {
        float share;
        vec3  g = tsSlope(q, enuX, enuY, enuZ, max(lodM, 30.0), share).xyz;
        if (dot(g, g) < 0.03 * 0.03) { h0 = max(h, 0.05); return; }
    }
    h0 = max(h, 0.0);
    if (h <= 0.0)                    hMip3 = kTdWaterMark;
    else if (hMip3 <= kTdWaterMark)  hMip3 = max(0.0, textureLod(elevTex, tdUV(q, enuX, enuY, enuZ), 3.0).r * kElevRange - kElevOffset);
#endif
}

// Soft sun shadow from the terrain at q (a hit point): 0 = in shadow, 1 = lit. sunDir and n (the
// shading normal) in ENU. Coarse octaves only (the fine ones are normal-mapped at shading distances
// anyway) and a penumbra that widens with distance. The ray starts a distance-proportional bias off
// the surface along n: the shadow's surface is a coarser LOD than the one drawn, and starting on it
// shadowed every sun-facing facet in texel-sized blocks (acne) — found with the harness's shadow view.
float terrainSunShadow(sampler2D elevTex, sampler2D specTex, vec3 q, vec3 n, vec3 sunDir,
                       vec3 enuX, vec3 enuY, vec3 enuZ, float lodBase, float hCoarseAtQ) {
    float res  = 1.0;
    float bias = 1.0 + 1.5 * lodBase;
    // The ray is tested against the COARSE octaves only, but q lies on the full surface: where the
    // fine octaves dip below the coarse ones the ray began inside the surface it is tested against
    // and the point shadowed itself — black blobs with grey rims tracing the fine octaves' contours
    // on any gentle sunlit slope seen from the ground (found with a harness flight into a glacier).
    // Start from the coarse surface instead where it is higher. hCoarseAtQ = DEM + the first three
    // octaves at q, which the caller's shading-normal evaluation already has (TdSample::hC3):
    // recomputing it here cost ~0.5 ms at ground level.
    float lift = max(0.0, hCoarseAtQ - tdAltitude(q));
    vec3  q0   = q + normalize(vec3(q.xy, R_EARTH + q.z)) * lift + n * bias;
    float t    = bias;
    // 16 steps, three octaves, the step floor at 8% of t: measured 2-4 ms at ground level with 24
    // steps / four octaves / 5% (harness perf, clouds off), for no visible difference at the
    // shadow's own scale.
    for (int i = 0; i < 16; ++i) {
        vec3  qs   = q0 + sunDir * t;
        float rayH = tdAltitude(qs);
        if (rayH > kMaxTerrain + 600.0) break;
        float h0;
        float H = terrainHeightCoarse(elevTex, specTex, qs, enuX, enuY, enuZ, max(lodBase, 0.05 * t),
                                      kTdCoarseOctaves - 1, h0);
        float gap = rayH - H;
        res = min(res, 6.0 * gap / t);
        if (res < 0.0) break;
        t += clamp(0.7 * gap, max(6.0, 0.08 * t), 5000.0);
        if (t > 50000.0) break;
    }
    return smoothstep(0.0, 1.0, clamp(res, 0.0, 1.0));
}

#endif // SATLIGHTSIM_TERRAIN_DETAIL_GLSL
