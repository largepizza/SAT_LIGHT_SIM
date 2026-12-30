// SIMULATED STORMS (clouds_v2.storm_model 1; docs/subsystems/weather.md "Storm volumes"). A storm's shape and its life are
// a recorded volume (tools/storm_bake, assets/storms/storms.slib): at each KEY FRAME the signed distance to the cloud's
// surface in metres (margin), how the cloud moves until the next key (motion) and how thin and icy it is. The app keeps the
// frames round "now" of the storms in sight in two atlases (SatelliteSimStormVol.cpp); each tower of the storm index is one
// CELL (CV2Cell) that says which recording, which moment, turned, mirrored and stretched how.
//
// Between two keys (60 s) the surface is carried from both sides by the SHAPE's motion, fitted to the two margins: a
// turret's cap climbs at half its air's speed, so the air's own motion overshoots (storm bench, KEYFRAMES.md). CV2_VOL_STILL
// blends the two in place instead, a texture read a cell cheaper. The billows' and the grain's noise ride the AIR's motion: two copies half a period apart (120 s: over 240 a rising flank's shear drew them out into combed strands), each faded out where it starts again, so nothing winds up
// and the picture stays a pure function of the time.
//
// Needs CV2_STORMVOL_BINDING (the margin atlas; the motion atlas is the next binding) and CV2_STORM_BINDING.
#ifndef CV2_STORMVOL_GLSL
#define CV2_STORMVOL_GLSL

layout(set = 0, binding = CV2_STORMVOL_BINDING)     uniform sampler3D cv2VolM;   // R8: 5 x 5 x 2 cells of 192 x 192 x 96
layout(set = 0, binding = CV2_STORMVOL_BINDING + 1) uniform sampler3D cv2VolV;   // RGBA8: 5 x 5 x 2 cells of 48 x 48 x 52

// (= SatelliteSimStormVol.cpp kVol*, tools/storm_bake/bake.py)
const vec3  kCv2VolSlots = vec3(20.0, 20.0, 8.0);        // the atlas in its smallest slots (a quarter of a cell a side)
const float kCv2VolKM    = 600.0;                        // the margin byte's curve
const float kCv2VolVMax  = 32.0;                         // m/s at a motion byte's ends
const float kCv2VolHMax  = 20400.0;                      // m at a map byte of 1
const float kCv2VolZM    = 24.0 / 52.0;                  // a motion's share of its slot's slices: the shape's, the air's, then the maps
const float kCv2VolT     = 120.0;                        // s: the life of one copy of the noise (= kNoiseLife, SatelliteSimStormVol.cpp)
const float kCv2VolLobe  = 1.0 / 4000.0;                 // the billows under the recording's own (1 / the shape tile, m): 1000, 500, 250 m
const float kCv2VolLobeA = 900.0;                        // ... and their reach (m of margin per unit of noise x 2: a relief of 150-300 m)
const float kCv2VolUnion = 900.0;                        // neighbouring cells join over this (m)

// OLD ICE AS A SHEET (clouds_v2.storm_ice; 2026-12-29): the anvil thins toward its rim and its underside and is drawn out in fibres, the
// growing towers' billows vary in size. By the library's softness (ice that has stopped rising 5 to 20 minutes ago). Off: the shader of before.
#ifdef CV2_DUST_SPEC
#define CV2_STORM_ICE ((kCv2StormSpec & 16) != 0)
#else
#define CV2_STORM_ICE ((cv2.stormU.x > 2.5 && cv2.stormU.x < 3.5) || cv2.stormU.x > 5.5)
#endif

// The light pass alone may take cheaper reads: its samples stand for hundreds of metres of shadow.
#if defined(CV2_STAGE)
#if CV2_STAGE == 2
#define CV2_VOL_LIGHTPASS 1
#endif
#endif
#ifndef CV2_VOL_LIGHTPASS
#define CV2_VOL_LIGHTPASS 0
#endif
#ifndef CV2_VOL_CRUDE
#define CV2_VOL_CRUDE CV2_VOL_LIGHTPASS
#endif
#ifndef CV2_VOL_STILL_LIGHT
#define CV2_VOL_STILL_LIGHT 0
#endif

// A slot code: x | y << 5 | z << 10 | level << 14, in the atlas' smallest slots.
vec3 cv2VolSlot(uint c, out float sz)
{
    sz = float(4u >> ((c >> 14u) & 3u));
    return vec3(float(c & 31u), float((c >> 5u) & 31u), float((c >> 10u) & 15u));
}
float cv2VolMargin(uint c, vec3 u)
{
    float sz;
    vec3  o  = cv2VolSlot(c, sz);
    vec3  ht = vec3(0.5 / 48.0, 0.5 / 48.0, 0.5 / 24.0) / sz;
    float t  = clamp(textureLod(cv2VolM, (o + clamp(u, ht, 1.0 - ht) * sz) / kCv2VolSlots, 0.0).r * 2.0 - 1.0, -0.9, 0.9);
    return kCv2VolKM * t / (1.0 - abs(t));
}
// w: 0 the shape's motion, 1 the air's (a: softness); u.z < 0 (kCv2VolMap): the maps.
const float kCv2VolMap = -1.0;
vec4 cv2VolMotion(uint c, vec3 u, float w)
{
    float sz;
    vec3  o  = cv2VolSlot(c, sz);
    vec3  ht = vec3(0.5 / 12.0, 0.5 / 12.0, 0.5 / 6.0) / sz;
    float z  = (u.z < 0.0) ? 50.0 / 52.0 : (clamp(u.z, ht.z, 1.0 - ht.z) + w) * kCv2VolZM;
    return textureLod(cv2VolV, (o + vec3(clamp(u.xy, ht.xy, 1.0 - ht.xy), z) * sz) / kCv2VolSlots, 0.0);
}

// A storm's own height scale at a place: its cloud base (m above the sea) and how far over it the anvil's lid stands
// (the tropopause there). A recording's base and anvil level are laid on these two. The base is the condensation level the
// cumulus round it stand on (cv2BaseShift's, for the storm as a whole: c.l.w, and c.z.z x how dry the country is).
vec2 cv2VolSpan(CV2Cell c, vec3 wd, vec3 dirE)
{
    float b = cv2.types[4].alt.x + cv2Ground(dirE) * 0.9 + c.l.w;
    if (c.z.z > 0.0)
        b += c.z.z * (1.0 - smoothstep(0.02, 0.35, (textureLod(cv2WeatherTex, c.o.xyz, CV2_WX_LOD(2.0)).r * cv2.look.x - cv2.cover.x)
                                                   / max(cv2.cover.y - cv2.cover.x, 1e-3)));
    float t = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * cv2Tropo(wd) - 250.0;
    return vec2(b, max(t - b, 3000.0));
}
// A point in a cell's recording: metres from the storm's axis (x downwind), height over the recording's ground.
// hn: the height over the base as a share of the span (cv2VolSpan).
vec3 cv2VolPoint(CV2Cell c, vec3 wd, float hn)
{
    vec3 dh = (wd - c.o.xyz) * R_EARTH;
    vec3 eY = cross(c.o.xyz, c.e.xyz);
    return vec3(dot(dh, c.e.xyz) * abs(c.e.w), dot(dh, eY) * c.e.w, c.z.x + hn * c.z.y);
}
vec3 cv2VolU(vec3 p, vec4 a, vec2 az) { return vec3((p.xy - a.xy) * a.z + 0.5, (p.z - az.x) * az.y); }

#include "cv2_stormmap.glsl"

float cv2VolSMax(float a, float b, float k)
{
    float h = max(k - abs(a - b), 0.0) / k;
    return max(a, b) + h * h * k * 0.25;
}

const float kCv2VolCapR = 1.3, kCv2VolCapM = 2500.0;   // a cap under a hurricane's shield: trunk radii + m from the trunk's axis
// The strongest cell at a point: its margin (m, as drawn), its index, how far the next one stands behind it.
// Also the rain core, the lead-in of the cumulus round a storm (prox: 1 at the trunk, 0 one and a half trunk widths from it;
// gCv2VolBase the base they share) and where a mid or high sheet gives way to it (give).
void cv2VolWalk(uvec2 bin, vec3 wd, vec3 dirE, float h, out float best, out uint idx, out float gap, out float prox, out float give)
{
    gCv2VolCap = false;
    best = -1e9; idx = 0xFFFFFFFFu; gap = 1e9; prox = 0.0; give = 0.0;
    for (uint k = 0u; k < bin.y; ++k) {
        uint  i = cv2StormList[bin.x + k];
        if (CV2_STORM_X && i >= cv2StormHead.w) break;                 // (the recorded cells are the list's first: updateStorms)
        // (A sample outside costs this one test: two of the cell's ten vectors, no texture.)
        vec4  co = cv2Cells[i].o;
        float cz = cv2Cells[i].z.w;                                    // (0: nothing resident yet, or a tower without a recording)
        vec3  dh = (wd - co.xyz) * R_EARTH;
        if (dot(dh, dh) >= co.w * co.w * cz * cz) continue;
        CV2Cell c = cv2Cells[i];
        vec2  bs = cv2VolSpan(c, wd, dirE);
        float hb = h - bs.x;
        vec3  p  = cv2VolPoint(c, wd, hb / bs.y);
        float r  = length(p.xy);
        if (r > c.o.w) continue;
        float rL = c.n.y;
        // (The cumulus leads up to the TRUNK, where its rain falls: rL holds the low anvil too and drifts off with it.)
        float pr = c.n.z * (1.0 - smoothstep(0.8 * c.l.z, c.l.z + min(cv2.column3.x, 2.5 * c.l.z), length(p.xy - c.l.xy)));
        if (pr > prox) { prox = pr; gCv2VolBase = bs.x; }
        // (A broad profile, not a disc: cv2LowA cuts it by the streaks. It trails behind the storm on its way down.)
        if (cv2.rain.x > 0.0 && hb < kCv2RainCoreUpM && c.r.w > 0.0)
            gCv2RainCore = max(gCv2RainCore, c.r.w * (1.0 - smoothstep(0.1 * c.r.z, 1.5 * c.r.z, length(p.xy - c.r.xy + vec2(0.35 * max(-hb, 0.0), 0.0)))));
        vec3  u  = cv2VolU(p, c.a, c.az.xy);
        if (any(lessThan(u, vec3(0.0))) || any(greaterThan(u, vec3(1.0)))) continue;
        if (u.z < 0.55 && r > rL + 1000.0) continue;                   // beside the trunk, under the anvil: clear
        uint  sl = floatBitsToUint(c.n.x);
        float s  = c.b.w;
#if !(defined(CV2_VOL_STILL) || CV2_VOL_STILL_LIGHT && CV2_VOL_LIGHTPASS)
        vec3  v  = (cv2VolMotion(sl & 0xFFFFu, u, 0.0).xyz * 2.0 - 1.0) * (kCv2VolVMax * abs(c.a.w));
        vec3  uA = cv2VolU(p - v * s, c.a, c.az.xy), uB = cv2VolU(p + v * (1.0 - s), c.b, c.az.zw);
#else
        vec3  uA = u, uB = cv2VolU(p, c.b, c.az.zw);
#endif
        // The nearer key first; where it is at an end of the margin's scale (a kilometre off the surface, either side) the other
        // changes nothing that shows.
        bool  bB = s > 0.5;
        float m  = cv2VolMargin(bB ? sl >> 16u : sl & 0xFFFFu, bB ? uB : uA);
        if (abs(m) < 950.0) m = mix(m, cv2VolMargin(bB ? sl & 0xFFFFu : sl >> 16u, bB ? uA : uB), bB ? 1.0 - s : s);
        // Under a hurricane's shield a cell is its trunk and its cap, a dome over it: the shield is the anvil there. The recording's own anvil
        // is wider than its box and ended on the box's walls, straight-edged white plates round the eye (issue_20261230_143204).
        if (c.a.w < 0.0) m = min(m, kCv2VolCapR * c.l.z + kCv2VolCapM - length(vec3(p.xy - c.l.xy, 3.0 * max(hb - 0.8 * bs.y, 0.0))));
        m = m * c.z.w - c.r2.x;
        give = max(give, smoothstep(-900.0, -200.0, m));
        if (m > best) { gCv2VolSpan = bs; gCv2VolCap = c.a.w < 0.0; gap = m - best; best = cv2VolSMax(m, best, kCv2VolUnion); idx = i; }
        else          { gap = min(gap, best - m); best = cv2VolSMax(best, m, kCv2VolUnion); }
    }
}

// What the strongest cell's cloud is like at the point: from its maps (top, base), its thinness, and the noise carried by its motion (lobe about 0, det about the detail's mean).
struct CV2VolSkin {
    float top;     // m above the sea
    float hf;      // 0 the column's base .. 1 its top
    float over;    // 0 a tower .. 1 an anvil out over clear air
    float thin;    // 0 dense, crisp .. 1 thin, fibrous ice
    float lobe;
    float det;
    float fade;    // CV2_STORM_ICE: x the density (the sheet thins toward its underside and its rim, and in fibres)
    float cut;     // ... the depth (m) over the sheet's own underside: the margin is never more
    float rim;     // ... added to the margin (m): the fibres at the rim
};
CV2VolSkin cv2VolSkinAt(uint idx, vec3 wd, vec3 dirE, float h, float m, float gap, float detailAmt, float fpM)
{
    CV2VolSkin k;
    if (CV2_STORM_C || (CV2_STORM_X && (gCv2CgK >= 1.0 || idx == 0xFFFFFFFFu))) {
        // (storm_model 2: a cumulus tower, its lobes and its grain the cumulus' own, read by cv2FieldLow.)
        gCv2BaseLow = gCv2VolSpan.x;
        k.top  = gCv2VolSpan.x + gCv2VolSpan.y;
        k.hf   = clamp((h - gCv2VolSpan.x) / max(gCv2VolSpan.y, 300.0), 0.0, 1.0);
        k.over = 0.0; k.thin = 0.0; k.lobe = 0.0; k.det = 0.45; k.fade = 1.0; k.cut = 1e9; k.rim = 0.0;
        return k;
    }
    CV2Cell c  = cv2Cells[idx];
    vec2  bs   = CV2_STORM_X ? cv2VolSpan(c, wd, dirE) : gCv2VolSpan;  // (cv2VolSpan of this cell here: cv2VolWalk's; mixed, that holds the map's)
    vec3  p    = cv2VolPoint(c, wd, (h - bs.x) / bs.y);
    uint  sl   = floatBitsToUint(c.n.x);
    float s    = c.b.w;
    vec3  u    = cv2VolU(p, c.a, c.az.xy);
#if CV2_VOL_CRUDE
    // The light march's steps past its second (they ask for no detail): hundreds of metres each, the billows' relief averages out.
    bool  crude = detailAmt == 0.0;
#else
    const bool crude = false;
#endif
    vec4  mo   = cv2VolMotion(sl & 0xFFFFu, u, 1.0);
    vec3  uB   = cv2VolU(p, c.b, c.az.zw);
    if (!crude || CV2_STORM_ICE) mo = mix(mo, cv2VolMotion(sl >> 16u, uB, 1.0), s);        // (steady across a key)
    vec4  mp   = cv2VolMotion(sl & 0xFFFFu, vec3(u.xy, kCv2VolMap), 0.0);
    // The sheet's underside stands on the base: the next key's own map, for the baked guess of it differs by up to hundreds of metres.
    if (CV2_STORM_ICE) mp.zw = cv2VolMotion(sl >> 16u, vec3(uB.xy, kCv2VolMap), 0.0).xy;
    vec2  tb   = mix(mp.xy, mp.zw, s) * kCv2VolHMax;
    gCv2BaseLow = bs.x;   // (the low field's base from here on is the storm's own)
    k.top  = bs.x + (tb.x - c.z.x) / c.z.y * bs.y;
    k.hf   = clamp((p.z - tb.y) / max(tb.x - tb.y, 300.0), 0.0, 1.0);
    k.over = smoothstep(2500.0, 5500.0, tb.y - c.z.x);
    k.thin = mo.w;
    k.lobe = 0.0;
    k.det  = 0.45;
    k.fade = 1.0; k.cut = 1e9; k.rim = 0.0;
    float old = 0.0, sheet = 0.0, colM = max(tb.x - tb.y, 300.0);
    if (CV2_STORM_ICE) {
        // The recording's anvil is a wedge kilometres thick; a real one is 2-4 km deep at the tower and 0.5-1.5 km far out.
        old   = smoothstep(0.05, 0.6, k.thin);
        sheet = old * k.over;
        float c0 = 0.45 * sheet;
        if (sheet > 0.0) k.cut = (k.hf - c0) * colM + 300.0;
        k.fade = mix(1.0, smoothstep(c0 - 0.12, c0 + 0.45, k.hf) * mix(0.3, 1.0, smoothstep(400.0, 3000.0, colM)), sheet);
    }
    // (Past the lobes' reach, or deep inside, nothing of the noise shows.)
    if (crude || m < -kCv2VolLobeA || m > 1500.0) return k;
    vec3  v  = (mo.xyz * 2.0 - 1.0) * (kCv2VolVMax * kCv2VolT);
    float fA = c.n2.w, fB = fract(fA + 0.5);                                    // the two copies' ages, 0..1 of their life
    vec3  pA = p - v * (fA - 0.5), pB = p - v * (fB - 0.5);
    vec2  w  = 1.0 - abs(2.0 * vec2(fA, fB) - 1.0);
    w *= inversesqrt(dot(w, w));                                                // (independent noises: their spread stays 1)
    vec3  oA = c.n2.xyz, oB = c.r2.yzw;
    // Turned off the tile's axes.
    const mat3 kT = mat3(0.8138, 0.4698, 0.3420, -0.5438, 0.8232, 0.1632, -0.2049, -0.3188, 0.9254);
    pA = kT * pA; pB = kT * pB;
    // (Bent by a slow warp, half a billow: no rows of like cells.)
    pA += 380.0 * sin(pA.yzx * (6.2832 / 3300.0) + 6.2832 * oA); pB += 380.0 * sin(pB.yzx * (6.2832 / 3300.0) + 6.2832 * oB);
    float lod = cv2Lod(fpM, kCv2VolLobe);
    float fpK = 1.0 - smoothstep(120.0, 500.0, fpM);
    if (fpK > 0.0) {
        vec4 a = textureLod(cv2ShapeTex, pA * kCv2VolLobe + oA, lod);
        vec4 b = textureLod(cv2ShapeTex, pB * kCv2VolLobe + oB, lod);
        k.lobe = dot(w, vec2(dot(a.gba, vec3(0.6, 0.25, 0.15)), dot(b.gba, vec3(0.6, 0.25, 0.15))) - 0.47) * fpK
               * smoothstep(0.0, 350.0, gap);                                    // (two cells' noises meet in a smooth fillet)
        // Taller and lower domes over a few kilometres, and shallow creases: deep hollows filled with the shadow of the light steps
        // that read no billows, grey dents.
        if (CV2_STORM_ICE) k.lobe *= (1.4 + 0.25 * dot(sin(p.yzx * (6.2832 / 5200.0)), vec3(1.0))) * (k.lobe < 0.0 ? 0.6 : 1.0);
        // Cauliflower where it grows: rising air and the upwind flank stand out half as far again.
        k.lobe *= 0.75 + 0.5 * max(smoothstep(0.53, 0.65, mo.z), smoothstep(0.8, -0.8, (p.x - c.l.x) / c.l.z));
        // Few on old ice from above (a spreading lid is flat); its rim and its underside keep soft pouches (mamma).
        k.lobe *= CV2_STORM_ICE ? 1.0 - 0.75 * smoothstep(0.4, 1.0, k.thin) : max(1.0 - 0.85 * k.thin, mix(0.65, 0.15, smoothstep(0.6, 0.92, k.hf)));
    }
    // THE ANVIL'S FIBRES: old ice drawn out along its outflow, a fan from upwind of the trunk (streaks ~10 km long, ~1.5 km apart, and
    // finer ones between): a faint relief and its thickness, no lobes. Fixed in the storm's frame.
    float fib = (CV2_STORM_ICE ? old : smoothstep(0.2, 0.55, k.thin)) * (1.0 - smoothstep(300.0, 1200.0, fpM));
    if (fib > 0.0) {
        vec2  qF = p.xy - c.l.xy + vec2(9000.0, 0.0);
        vec3  cF = vec3(length(qF) * (1.0 / 24000.0), atan(qF.y, qF.x) * (16000.0 / 3600.0), p.z * (CV2_STORM_ICE ? 1.0 / 4500.0 : 1.0 / 5200.0));
        // (Skewed and bent, so the tile's repeat along a streak does not come back on the same bearing.)
        cF.y += 0.85 * cF.x + 0.12 * sin(cF.x * 17.0 + 2.0 * cF.y); cF.z += (CV2_STORM_ICE ? 1.0 : 1.7) * cF.x;
        vec4  sF = textureLod(cv2ShapeTex, cF + vec3(0.31, 0.77, 0.13), cv2Lod(fpM, 1.0 / 3600.0));
        if (CV2_STORM_ICE) {
            // Finer ones between; they show as thickness, and tear the rim. As fine up and down as sideways, threads along the outflow:
            // drawn tall they hung as pleats on a deep anvil's steep lee side.
            vec4  sG = textureLod(cv2ShapeTex, cF * vec3(2.0, 5.0, 4.0) + vec3(0.11, 0.37, 0.63), cv2Lod(fpM, 1.0 / 900.0));
            float nF = clamp(2.2 * (sF.a - 0.5) + 1.0 * (sF.g - 0.45) + 1.7 * (sG.a - 0.5) + 0.8 * (sG.g - 0.45), -0.8, 0.5)
                     * smoothstep(5000.0, 18000.0, length(qF));                  // (at the fan's origin the streaks crowd together: a comb)
            k.lobe += 0.35 * fib * nF;
            k.fade *= 1.0 + 1.1 * sheet * nF * fib;
            k.rim   = 700.0 * sheet * (nF * fib - 0.25) * (1.0 - smoothstep(300.0, 2500.0, colM));
            k.thin  = clamp(k.thin - 0.3 * nF * fib, 0.0, 1.0);
        } else {
            float nF = fib * clamp(2.2 * (sF.a - 0.5) + 1.2 * (sF.g - 0.45), -0.7, 0.7);
            k.lobe += 0.55 * (1.0 - 0.85 * k.thin) * max(nF, -0.12);                                         // (a relief that stands out: a thin sheet is never cut through)
            k.thin  = clamp(k.thin - 0.35 * nF, 0.0, 1.0);
        }
    }
#ifdef CV2_DETAIL_BINDING
    if (detailAmt > 0.0) {
        float fD = cv2.anchorDetail.w, lD = cv2Lod(fpM, fD);
        vec2  a  = textureLod(cv2DetailTex, pA * fD + oA.yzx, lD).rg;
        vec2  b  = textureLod(cv2DetailTex, pB * fD + oB.yzx, lD).rg;
        float fS = 0.25 + 0.35 * (1.0 - smoothstep(8.0, 80.0, fpM));
        vec2  n  = vec2(mix(a.x, a.y, fS), mix(b.x, b.y, fS)) - 0.45;
        k.det = 0.45 + dot(w, n) * detailAmt;
    }
#endif
    return k;
}

#endif
