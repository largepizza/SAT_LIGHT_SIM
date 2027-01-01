#ifndef SATLIGHTSIM_CLOUDS_V2_LOW_GLSL
#define SATLIGHTSIM_CLOUDS_V2_LOW_GLSL
// detailAmt: > 0 = erosion from the detail volume at that strength (faded with distance by the
// caller); 0 = the MEAN erosion, no fetch — for lighting, shadows and beams, whose optical depth
// must match the eroded clouds on average (v1's cone learned this: an uneroded field is far denser
// than what is drawn, and shadowed everything); < 0 = no erosion at all, the upper bound the
// coarse march steps on (conservative: erosion only removes).
// fpM: the footprint (m) the sample stands for — the pixel's width at this distance, or a light
// step's length. The noise volumes are mip-mapped and read at that footprint, so a field that is
// finer than a pixel averages instead of aliasing (from orbit a 2 km cumulus cell is one pixel).
// stormProx: 0..1, how close the nearest Cb tower is (cv2ColumnSigma's CV2Col.prox): the storm cumulus
// rises around the towers only. 0 where the caller has no tower search (the eye's rain).
// Review 8: the ground shadow sets this: it reads at its step's coarse footprint (it must, or a low Sun's
// long path aliases), where the field would swap its cells for the far field's km-scale blobs, and the
// shadow was those blobs (stair-stepped) under the small puffs the view draws. It takes the cells'
// sub-pixel average instead. Never written by the view march, so it folds away there.
bool gCv2NoFar = false;
// Review 22: the heavy rain under a storm cell's dominant (anvil-reaching) tower, 0..1, set by cv2ColumnSigma for
// cv2FieldLow's rain shafts (cv2Field calls them in that order): a core under the tower's base, drawn out downwind
// under the anvil. The map's precipitation alone put the heaviest rain anywhere its regions said, in stripes.
float gCv2RainCore = 0.0;
// The low field's own base at the last cv2LowA (m; -1 where it returned before computing it): a storm's margin takes it
// (cv2FieldLow) so a storm cloud stands on the field's base (2026-11-08, issue_20261108_135011). A recorded storm sets its own.
float gCv2BaseLow = -1.0;
float gCv2HurrMass = 0.0;              // the hurricane's deep mass at the low field's point, 0..1 (cv2LowA; cv2Field's hand-over to the far layer)
bool  gCv2VolCap   = false;            // ... that cell stands under a hurricane's shield (CV2Cell.a.w < 0)
// A storm object's share of the low cloud at the last field read, its anvil plate apart (cv2FieldLow; the march keeps it per sample, cv2FaceOpen).
float gCv2StormShare = 0.0;
// The mixed storms (clouds_v2.storm_model 3): 1 where the congestus storms' map is the cloud, 0 where a lone storm's recording is, between the
// two where they meet (cv2StormGeom).
float gCv2CgK = 1.0;
#ifndef CV2_CG_LUMP
#define CV2_CG_LUMP 0.9    // the congestus storms' lumps of 1-2.5 km, and the small ones on their crowns (cv2FieldLow)
#define CV2_CG_FINE 0.45
#endif
vec2  gCv2VolSpan  = vec2(0.0, 1.0);   // ... the strongest cell's cv2VolSpan at the sample (cv2VolWalk)
float gCv2VolBase  = 0.0;   // a recorded storm's own cloud base where stormProx > 0 (cv2VolWalk): the cumulus round it stand on it
// HOW HIGH THE CORE IS SET (2026-11-22, issue_20261122_154502 "Rain gap below supercells"): up to this far over the
// cumulonimbus TYPE's base (types[4].alt.x + 0.9 x the ground), which is all the tower search knows. The base a tower is
// DRAWN on is the low field's own at that column (gCv2BaseLow, since 2026-11-08): the type's + the regional spread, the
// condensation level, the cell's offset and the regional ground's full lift, hundreds of metres to km higher over land by
// day. Set only below the type's base (hb < 0), the core's rain stopped there and the tower's cloud began at the field's:
// a slab of clear air between them (125 m at the report's column, 18.55 S 47.69 E: rain to 2575 m, cloud from 2700 m; the
// reporter's eye at 2604 m stood in it). cv2LowA's rain branch is what ends the rain (its floor, kCv2RainIntoM over the
// field's base); this is only a bound on where it may ask: the sliders' largest base shifts together are under 6 km.
// (A constant in the same comparison: the march stays at 128 registers.)
const float kCv2RainCoreUpM = 6000.0;
// The low field's shape, folded into the scalars the shape fetch and the erosion read (2026-11-04, storms through the
// cumulus field): cv2LowA computes them from the weather map and the cells (the cumulus), a storm object's margin
// (cv2StormGeom) supplies its own, and cv2FieldLow carves the blend of the two with ONE set of fetches.
struct CV2Carve {
    float m0;       // the 2D strength minus the profile's requirement (e units): > 0 inside before the lobes
    float hb;       // height above the (unbumped) base (m)
    float baseAmp;  // the base's bumps (m)
    float lobeRef;  // the lobes' reference height above the base (m; extruded below it)
    float bigL;     // 0..1 the storm-scale lobes' share
    float deep;     // 0..1 deep convection (the storm-scale shape and detail)
    float lobeKL;   // the lobes' strength (e units per unit noise)
    float aBase;    // the lobes' share kept at the base
    float aRamp;    // ... ramping to full over this (m)
    float AshK;     // a shallow cloud's carve
    float phK;      // the surface's density slope (1 / e units)
    float phP;      // its offset
    float subPix;   // 0..1 sub-pixel cells' haze
    float PhSub;    // that haze's presence
    float sigK;     // extinction at full presence (1/m)
    float billow;   // 0..1 billow erosion (bite the cracks)
    float erK;      // erosion strength
    float erBase;   // the erosion kept at the base
    float wispE;    // the weak cloud's share, 0..1 (the wispy edge, x cu2.y; the shreds, x hurrlook.y)
    float rV;       // the regional lobe / erosion variation (-1..1)
    float fpFade;   // sub-pixel lobes average away
    float lobeB;    // the lobes' largest possible addition (the bound before the fetch)
    float tur;      // the turrets' amplitude (e units per unit noise; cu3.x on convective cloud thicker than ~250 m)
    float bub;      // 0..1 the thermal bubbles' gate (convective share, thicker than ~250 m, not deep; shape2: no longer the turrets')
    float thk;      // the cloud's thickness (m: the cell's top over its base); the bubbles' size and base ramp follow it (shape2)
};
// A storm object at a point (cv2StormGeom): the margin of its towers and its shield, in metres.
struct CV2Storm {
    float m;        // signed distance-like margin (m): > 0 inside a tower / the shield's plate (-1e9 = none)
    float top;      // the storm cloud's top over this point (m)
    float hf;       // the lighting's height share (0 base .. 1 top)
    float deck;     // 0 a tower .. 1 the shield's plate (lit as a deck)
    float sig;      // the density factor on the congestus type's (1 a tower; an anvil plate thins with age and toward its edge)
    float near;     // under a full-height tower's head (CV2Col.near)
    float storm;    // the storm strength (CV2Col.storm)
    float prox;     // within the storm cumulus reach (CV2Col.prox)
    float inner;    // 0..1 inside the storm object's own cumulus (2026-11-10): its towers' radius + half "Storm cumulus reach"
    float cap;      // the lobes' damping share (x 0.75 of them): two thirds at the plate's outline (its edge thins
                    // instead of standing as a wall). (An overshooting dome's quarter until 2026-11-06: a smooth cap.)
    float mV;       // recorded storms (storm_model 1): the cells' margin at the point (m), the plate's alone in m
    float gap;      // ... how far the second cell stands behind the first (m)
    uint  idx;      // ... the first (cv2VolSkinAt reads its cloud once the low field's own is known: carried, not its skin)
};
CV2Storm cv2StormNone()
{
    CV2Storm g;
    g.m = -1e9; g.top = 0.0; g.hf = 0.0; g.deck = 0.0; g.sig = 0.0;
    g.near = 0.0; g.storm = 0.0; g.prox = 0.0; g.cap = 0.0; g.inner = 0.0;
    g.mV = -1e9; g.gap = 1e9; g.idx = 0xFFFFFFFFu;
    return g;
}
// Which storms the shader draws (clouds_v2.storm_model, clouds_v2.storm_unified): the march's is specialization constant 4, so
// its pipeline holds only the path in use (all behind the uniform: +0.6 ms of code size in views with no storm); the other
// shaders read the uniform. 0 the old separate density functions, 1 the margin built from towers and shields (cv2StormGeom),
// 2 the recorded storms' margin in the towers' place (cv2_stormvol.glsl), the shields as in 1; 3 (the uniform: 4) the congestus
// storms' map (clouds_v2.storm_model 2, cv2_stormmap.glsl): CV2_STORM_V holds for both, CV2_STORM_C for the map alone; 4 (the uniform: 5, 6 with
// the ice sheet) lone storms recorded, the others in the map (storm_model 3): CV2_STORM_X, and CV2_STORM_M wherever the map is read.
#ifdef CV2_DUST_SPEC
layout(constant_id = 4) const int kCv2StormSpec = 1;   // + 8: the folds of a storm's shaded flank (cloud_v2_march.comp kFaceFolds)
#define CV2_STORM_U ((kCv2StormSpec & 7) != 0)
#define CV2_STORM_V ((kCv2StormSpec & 7) >= 2)
#define CV2_STORM_C ((kCv2StormSpec & 7) == 3)
#define CV2_STORM_X ((kCv2StormSpec & 7) == 4)
#define CV2_STORM_M ((kCv2StormSpec & 7) >= 3)
#else
#define CV2_STORM_U (cv2.stormU.x > 0.5)
#define CV2_STORM_V (cv2.stormU.x > 1.5)
#define CV2_STORM_C (cv2.stormU.x > 3.5 && cv2.stormU.x < 4.5)
#define CV2_STORM_X (cv2.stormU.x > 4.5)
#define CV2_STORM_M (cv2.stormU.x > 3.5)
#endif
// What the map's towers (a) and the recordings (b) have different.
#define CV2_CG_SEL(a, b) (CV2_STORM_X ? mix(b, a, gCv2CgK) : CV2_STORM_C ? (a) : (b))
#if defined(CV2_STORMVOL_BINDING) && defined(CV2_STORM_BINDING) && !defined(SKY_LITE)
#define CV2_STORMVOL
#include "cv2_stormvol.glsl"
#endif
#if !defined(SKY_LITE) && defined(CV2_STORM_BINDING)
// The hurricane's ramp (hR), reach (hW), eye wall (hE), eyewall lift (eyw) and the eye's floor (eyeM) at the low field's map
// point, before their gains (cv2LowA applies "Hurricane eyewall / fill / smoothing" and sK). The loop over every cyclone, run
// at every low-field sample; the march skips it on a ray no cyclone's 1.3 CDO radii can touch (gCv2HurrNear, 2026-11-11:
// the same per-ray test as the flow map's; called twice, once at the cover and once at the ramp so that nothing of it crossed
// the fetches between, it still compiled to 255 registers -- regdiet, weather.md "The cyclone flow map").
void cv2HurrAt(vec3 wdF, float ceA, float clA, out float hR, out float hW, out float hE, out float eyw, out float eyeM)
{
    eyw = 0.0; hR = 0.0; hW = 0.0; hE = 1.0; eyeM = 1e9;
    for (uint i = 0u; i < min(cv2CycHead.x, kCv2CycloneMax); ++i) {
        CV2Cyclone cy = cv2Cyclones[i];
        float rC  = length(wdF - cy.b.xyz) * R_EARTH;
        float rmw = max(cy.d.x, 2000.0);
        float cdo = max(cy.c.y, 2.0 * rmw);
        if (rC > 1.3 * cdo) continue;
        float eR  = max(cy.c.x, 0.0), iK = smoothstep(0.1, 0.35, cy.a.w);
        hW = max(hW, (1.0 - smoothstep(0.9 * cdo, 1.3 * cdo, rC)) * iK);
        hR = max(hR, (1.0 - smoothstep(eR + rmw, max(0.9 * cdo, eR + 2.0 * rmw), rC)) * iK);
        if (cy.c.x <= 0.0 || rC > 1.5 * rmw + cy.c.x + 20000.0) continue;   // (the eye's cut takes any low cloud, not only the mass's)
        // THE EYE AS A BOWL (2026-11-10, hurrshape; issue_20261109_184650 "odd cloud shapes in hurricane eye"): the floor is
        // cleared through covT inside the eye radius (gentle noise, no height term), and the wall is the mass's TOP sloping
        // up and out, a stadium: ~0.16 of the span at the eye's edge to the full top at 1.5 eye radii (hE caps T in cv2LowA;
        // capped lower, inside the edge, the foot was thin flat pancakes with the cells' outlines for sides). The cut was a height-varying
        // radius through covT (0.85-1.2 eye radii, +-0.22 from saturated noise, a 1.7-km height wave): the cells' 2D outlines
        // extruded into vertical slabs and terraced shelves round the eye.
        float nE  = 1.0 + 0.12 * clamp((ceA - 0.5) * 3.0 + (clA - 0.5) * 4.0, -1.0, 1.0);
        float rE  = cy.c.x * nE;
        eyeM = min(eyeM, rC - rE);
        hE   = min(hE, smoothstep(0.7 * rE, 1.5 * rE, rC));
        eyw  = max(eyw, (1.0 - smoothstep(0.5 * rmw, 1.2 * rmw, rC - rE)) * smoothstep(0.2, 0.6, cy.c.x / (0.45 * rmw)));
    }
}
#endif
// The terms of the field the far layer's column (cv2FarColumn) shares with cv2LowA (2026-12-29, c13).
// "Cumulus clustering" (pucks.z). cv2ClumpZ: where convection gathers, the cluster Perlin at 1x, 4x and 16x (64-256 / 8, 2-16,
// 0.5-4 km octaves; spread 0.057 each), about N(0, 0.9). cv2Clump, added to a convective field fc: its cells' share shrinks towards
// their mean and that fractal noise takes its place: groups, large clouds of several domes (the cells keep them: cellsC, capS).
#ifndef CV2_NATB
#define CV2_NATB cv2.pucks.w
#endif
const float kCv2ClCell = 0.45, kCv2ClAmp = 0.22, kCv2ClLane = 0.35, kCv2ClLaneZ = 0.2;
#ifndef SKY_LITE
// NATURAL BASES, the level (2026-12-29, c16; cv2LowA and cv2FarColumn): x = metres the cloud stands higher, base and top (the
// cell volume's Perlin, 1-8 km: neighbours share a level, a field tilts and steps by some tens of metres), y = metres its base
// alone sinks (rain cools and moistens the air under it). (Two levels 450 m apart where a deck and cumulus overlap: taken out,
// grey hard-edged patches in closed decks from 120 km.)
vec2 cv2NatLevel(float conv, float ceA, float rain)
{
    return vec2(45.0 * clamp((ceA - 0.5) * 8.8, -1.5, 1.5) * conv, 180.0 * clamp(rain * 3.0, 0.0, 1.0));
}
#endif
float cv2ClumpZ(float a1, float a4, float a16)
{
    return clamp((0.4 * (a1 - 0.5) + 0.65 * (a4 - 0.5) + 0.65 * (a16 - 0.5)) * (1.0 / 0.057), -2.5, 2.5);
}
// Its share: all of it up to 0.65 coverage, none from 0.95 (a deck the map closes stays closed: lanes cut through it cost ~1 ms).
float cv2ClumpK(float covT)
{
#ifdef SKY_LITE
    return 0.0;
#else
    return cv2.pucks.z * clamp(3.167 - covT * 3.333, 0.0, 1.0);
#endif
}
float cv2Clump(float fc, float clK, float clZ) { return clK * (kCv2ClCell * (0.55 - fc) + kCv2ClAmp * clZ); }
bool cv2LowA(CV2Pos q, float detailAmt, float fpM, float stormProx, float stormIn, inout CV2Field f, out CV2Carve c)
{
    gCv2BaseLow = -1.0; gCv2StormShare = 0.0;
    c.m0 = -1e9; c.hb = 0.0; c.baseAmp = 0.0; c.lobeRef = 0.0; c.bigL = 0.0; c.deep = 0.0; c.lobeKL = 0.0; c.aBase = 1.0;
    c.aRamp = 1.0; c.AshK = 0.0; c.phK = 1.0; c.phP = 0.0; c.subPix = 0.0; c.PhSub = 0.0; c.sigK = 0.0; c.billow = 0.0;
    c.erK = 0.0; c.erBase = 1.0; c.wispE = 0.0; c.rV = 0.0; c.fpFade = 1.0; c.lobeB = 0.0; c.tur = 0.0; c.bub = 0.0; c.thk = 0.0;
    if (q.h < cv2.shell.x || q.h > cv2.shell.y) return false;

    // The map drifts in longitude exactly as v1's flat layer and the ambience driver read it
    // (cloudPhase x driftMult, rotated about the pole on the CPU into cover.zw).
    vec3  wd      = cv2Drift(q.dirE);
    // With the Cb columns on, no low cloud tops out above the congestus top or "Storm cumulus top"
    // (below: topMax, and the storm regions' mix toward column.w), plus the ground's lift: the cirrus
    // and anvil bands sit above that, and their samples paid the weather, cluster and cell reads before
    // the height test at the end (perf sprint 2026-09-29).
    // The low field's EXACT top bound (2026-10-23): over every weather type mix (CPU, anvil3.zw at the tropopause factor's
    // ends; see SatelliteSimCloudsV2.cpp), + the ground (the lift never exceeds it), + the storm cumulus target where a
    // tower is near (stormProx; its value needs the cluster read, below). The test after it took the target's LARGEST
    // value for every sample, and at the user's 12 km x (1 + 0.8) every sample up to ~22 km -- the whole cirrus and anvil
    // band over a storm -- paid the cell, smooth-weather and ground reads before the topMax test at the end returned
    // nothing. (The older test is kept as it was, so nothing it cuts comes back.)
    float hTypB = 1e30;
    if (cv2.column.x > 0.0) {
        float trB = cv2Tropo(wd);
        float cgT = cv2.types[3].alt.x + (cv2.types[3].alt.y - cv2.types[3].alt.x) * trB;
        float stT = cv2.types[1].alt.x + (cv2.types[1].alt.y - cv2.types[1].alt.x) * trB + 3500.0;
        // (+ inside a storm object its own cumulus top, "Storm tower height" x the Cb top: cv2.stormsB.x, 2026-11-10.)
        float cbT = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * trB;
        float bndC = max(max(cgT, stT), max(cv2.column.w * (1.0 + cv2.column3.z), stormIn > 0.0 ? cv2.stormsB.x * cbT : 0.0))
                   + cv2Ground(q.dirE) * 0.9 + 50.0;
        hTypB = mix(cv2.anvil3.z, cv2.anvil3.w, (trB - 0.8) / 0.55) + cv2Ground(q.dirE) + 50.0;
        // (Near a tropical cyclone's CDO the storm mass (sK below) rises to the tropopause: the bound is its top + the lobes'
        // and the base shift's reach. 2026-11-08, issue_20261108_173906: with the bound at the cumulus top the mass was cut
        // flat at ~5 km everywhere but within reach of a tower -- mesas under an empty 8 km. Looked up only above the bound.)
        // (2026-11-10, issue_20261110_183113: and before the first test too, which took "Storm cumulus top" x (1 + its
        // variation) and so cut the mass wherever the cumulus top was set below the mass's own: the storm's towers followed
        // the cumulus slider. The mass's height is its own, "Storm tower height", below.)
        float massB = 0.0;
#ifdef CV2_STORM_BINDING
        if (q.h > min(hTypB, bndC) && cv2.column.y > 0.0)
            for (uint i = 0u; i < min(cv2CycHead.x, kCv2CycloneMax); ++i)
                if (length(wd - cv2Cyclones[i].a.xyz) * R_EARTH < 1.6 * max(cv2Cyclones[i].c.y, 1000.0) + 50000.0)
                    massB = cbT + 4000.0 + cv2Ground(q.dirE);
#endif
        if (q.h > max(bndC, massB)) return false;
        hTypB = max(hTypB, massB);
        if (stormProx <= 0.0 && q.h > hTypB) return false;
    }
    float covSpan = max(cv2.cover.y - cv2.cover.x, 1e-3);

    // The noise volumes are read in the same drifted frame (the cyclone flow map's displacement is already in q: cv2Field).
    vec3 rS = cv2Drift(q.rSeaE);
    vec3 sP = cv2Drift(q.seaProjE);
    // The flow (cv2FlowDisp) moves the weather map and the cluster field by flowD (not the cells).
    vec3 flowD = cv2FlowDisp(wd, sP);
    vec3 wdF   = cv2FlowWeatherDir(wd, flowD);

    // Early out on a coarse read AT THE FLOWED position. Conservative: its 20 km texels span the
    // few-km warp below, and their box average keeps at least a sixteenth of one cloudy 5 km texel.
    // (Pass 11 tested the UNflowed position at mip 4 while the lookup moved up to ~200 km: every
    // cloud displaced past an 80 km texel was cut off along that texel's straight edge — the
    // "discontinuities cutting the clouds up" at any flow setting.)
    float wCoarse = textureLod(cv2WeatherTex, wdF, CV2_WX_LOD(2.0)).r * cv2.look.x;   // also the far field's fraction (review 17)
    bool  volN = CV2_STORM_V && (stormProx > 0.0 || gCv2RainCore > 0.0);   // (a recorded storm brings its own cumulus and rain into a clear map)
    if (wCoarse < cv2.cover.x * 0.25 && !volN) return false;

    // Towers lean downwind with height: the mesoscale fields are read that far upwind (east is the
    // stand-in wind until the weather evolves, phase 5).
    vec3 eastW = vec3(-wd.y, wd.x, 0.0) * inversesqrt(max(dot(wd.xy, wd.xy), 1e-6));
    // The flow bends the weather map and the cluster field (the systems, what shows from space) but
    // NOT the cells or the lobes: any displacement field stretches everything read through it by its
    // shear, whatever the field's scale, and the 2 km cells stretched into combed ridges that the
    // shape extruded into vertical fins (user snaps 7-10, pass 13, flow 0.2). Local convection is not
    // stretched by the synoptic flow; it is only placed by it (the map).
    vec3 mp    = sP - eastW * (cv2.form.y * max(q.h - 800.0, 0.0));
    vec3 mpF   = mp + flowD;
    vec4 cl = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w,
                         cv2Lod(fpM, cv2.anchorCluster.w));
    // ... and near a tower with the storm cumulus target's real value here (cwT below).
    if (q.h > max(hTypB, max(cv2.column.w * (1.0 + cv2.column3.z * clamp((cl.a - 0.5) * 8.8, -1.0, 1.0)),
                             stormIn > 0.0 ? cv2.stormsB.x * (cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * cv2Tropo(wd)) : 0.0)
                         + cv2Ground(q.dirE) + 50.0)) return false;
    vec4 ce = textureLod(cv2MesoTex, cv2CellUV(mp), cv2Lod(fpM, cv2.anchorCell.w));

    // The weather map's texels are 5 km: thresholding them bilinearly draws their squares, which
    // read as a grid from altitude. Warping the lookup by a few km of mesoscale noise hides it.
    // Smooth Perlin channels only. The third component was the closed-cell RIM field (ce.b: 0 on thin
    // Voronoi rims, 1 inside — a near step) - 0.6: x 7 km the lookup jumped ~4 km across every rim, the
    // map FOLDED along straight Voronoi edges, and storms extruded those folds into planar walls and
    // fins (user snaps 7-10, pass 13; project_cloud_warp_shear: a warp's shear must stay < 1).
    vec3  warp = (vec3(ce.a, cl.a, 0.5 * (ce.a + cl.a)) - 0.5) * cv2.extra.y;
    vec4  w    = cv2WeatherSmooth(wdF + warp);
    // Coverage is the map's brightness remapped: thin cloud is grey in the imagery, an overcast
    // deck is not pure white, and the raw value used as a fraction never let anywhere close over.
    float cov  = clamp((w.r * cv2.look.x - cv2.cover.x) / covSpan, 0.0, 1.0);
    // Review 18: in the far field the cloud FRACTION over ~20 km (the weather cube's mip 2, which holds the true
    // mean coverage of its fine texels) and the morphology place the clouds; the 5-km map's own zero contour no
    // longer cuts them off (it was every outline seen from orbit: blobs following the map).
    // From "Morphology from (m/px)" (morph.z = its log2) in full, fading in over the two octaves below.
    // Review 19: ONE placement at every distance (tools/harness/climb.py). Review 18 switched, as the footprint
    // grew, from the near field (the cells thresholded by the 5-km map) to a far field (the imagery thresholded
    // to the ~20 km fraction); the two put clouds in different places, and climbing over one spot the clouds
    // were replaced between ~35 and 150 km. Now the placement is the near field PLUS the imagery at a fixed
    // share ("Imagery share", morph.y) everywhere; a wider footprint only filters it, and the cells it can no
    // longer resolve become partial cover (presSub below), not a different placement.
    float covF  = clamp((wCoarse - cv2.cover.x) / covSpan, 0.0, 1.0);
    if (cov <= 0.0 && covF <= 0.0 && !volN) return false;

    CV2Type ty     = cv2TypeAt(w.g);
    float   strat  = 1.0 - ty.look.z;                  // 1 = the stratiform field, 0 = the cells
    // The threshold's coverage: the 5-km map's, and in its clear texels half the ~20 km fraction, so the
    // imagery can place scattered cloud there and a broken region's outline is not the 5-km texels'.
    float   covT   = max(cov, 0.5 * covF);
    float   tropo  = cv2Tropo(wd);
    float   topMax = ty.alt.x + (ty.alt.y - ty.alt.x) * tropo;
    // Nimbostratus: a stratiform deck where the map says it rains thickens by up to 3.5 km (its
    // base is already darkened by the precipitation loading below).
    topMax += w.b * strat * 3500.0;
    // Bases follow the (smoothed) terrain: a convective base is the condensation level, about the
    // same height above the ground everywhere; decks follow it less (they hug and bank against
    // slopes). With every base above sea level the Tibetan plateau and the Andes stood inside the
    // cloud, and every ridge cut through it. Tops rise with the base, but not past the tropopause.
    // Review 8b: the REGIONAL ground (~80 km, mip 4, never above the local) lifts in full; only the relief
    // above it banks at 0.6-0.9. A plateau is the ground its boundary layer rides on: at 0.6-0.9 of its
    // 5 km the decks over Tibet sat inside the plateau and were cut away (a clear disc with a ring rim).
    float gF     = cv2Ground(q.dirE);
    float gC     = min(gF, textureLod(cv2WeatherTex, q.dirE, CV2_WX_LOD(4.0)).a * 8000.0);
    float lift   = gC + (gF - gC) * mix(0.6, 0.9, ty.look.z);
    float topCap = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * tropo;
    topMax = min(topMax + lift, max(topCap, ty.alt.x + lift + 500.0));
    // THE STORM SHARE (2026-11-08, weather salvage; weather-v2's continuous storms): where the map types deep convection past
    // congestus (the bake: a hurricane's central dense overcast) the cumulus field draws ONE storm mass: tops up to the
    // tropopause where its tower noise rises, shoulders round them, strong cores all the way up, coarser cells and bigger
    // lobes -- continuous noise, no columns, no plate. x "Storm mass" (cv2.column.y; 0 = off).
    float sK     = cv2.column.y * smoothstep(0.7, 0.95, w.g);
    topMax = mix(topMax, topCap + 400.0 * sK * sK, sK);
    // With the Cb COLUMN layer on (cv2ColumnSigma) the towers and their heads are that layer's: here a
    // storm region is only its cumulus/congestus field, capped at column.w. A low-layer core running
    // the full span was a mountain sloping up into the anvil: a margin field thresholded per height
    // cannot narrow and flare again (user snap 4, pass 14).
    bool colOn = cv2.column.x > 0.0;
    // A TARGET, not a ceiling (as min() the slider did nothing upward, pass 19).
    // Review 5: the storm cumulus rises AROUND THE TOWERS (stormProx, within "Storm cumulus reach" of one),
    // not over the map's whole storm region. The map types regions hundreds to thousands of km across as
    // Cb, and taking the storm cumulus top over all of it made a continent-wide floor at 5-7 km with the
    // towers standing in it (user snapshots 1-2). Away from towers a Cb-typed region is a field of
    // ordinary cumulus (the cumulus type's top): the storms are the towers, their flanking cumulus and
    // their heads. Decks keep their own tops.
    if (colOn) {
        float wMap = smoothstep(0.8, 0.95, w.g);
        float cuT  = cv2.types[2].alt.x + (cv2.types[2].alt.y - cv2.types[2].alt.x) * tropo + lift;
        topMax = mix(topMax, min(topMax, cuT), wMap);
        // Its height varies by region (the cluster Perlin, ~+-2 sd -> +-"Storm cumulus variation"): one
        // flat target made every storm's cumulus field the same height (user, 2026-09-29).
        float cwT = cv2.column.w * (1.0 + cv2.column3.z * clamp((cl.a - 0.5) * 8.8, -1.0, 1.0));
        // INSIDE A STORM OBJECT (2026-11-10, issue_20261110_183113; cv2StormGeom's inner: its towers' radius + half the reach) the
        // cumulus' top is the storm's own, "Storm tower height" x the Cb top (stormsB.x), not "Storm cumulus top" x its
        // regional variation: the same 12 km x (1 + 0.6) that suits the cumulus round an anvil drew 19-km drums among the
        // towers (topCap is the Cb top here, + lift below as every target).
        cwT = mix(cwT, cv2.stormsB.x * topCap, stormIn);
        // A RECORDED STORM (storm_model 1) stands among congestus that lead up to its trunk: cover and depth rise with the
        // square of the nearness. Not closed over and not deep: at a cover of 0.7 and half the storm's height every cell reached
        // the envelope, and it was one smooth hill round the trunk.
        float leadV = CV2_STORM_V ? stormProx * stormProx * min(ty.look.z * 2.0, 1.0) : 0.0;
        topMax = mix(topMax, max(topMax, gCv2VolBase + 0.3 * topCap), leadV);
        covT   = max(covT, mix(covT, 0.45, leadV));
        if (!CV2_STORM_V) topMax = mix(topMax, cwT + lift, stormProx * min(ty.look.z * 2.0, 1.0));
        // "Storm fullness" (stormsB.y): inside a storm object the field's threshold falls, so the gaps between its cells close
        // and the storm is one mass of towers rather than separate columns with canyons between them.
        covT = min(covT + cv2.stormsB.y * stormIn * stormProx, 1.0);
        // (The storm mass keeps its own top, the tropopause's: this block's cumulus / storm-cumulus targets capped it at ~4 km
        // away from the towers and ~12 km near them -- flat mesas far under the CDO's sheet, issue_20261108_173906 shot 2.)
        topMax = mix(topMax, topCap + 400.0 * sK * sK, sK);
    }
    // THE EYEWALL (2026-11-08, issue_20261108_173906; weather-v2's cv2CycEye, "Hurricane eyewall" hurricane.y): round a
    // hurricane's eye the storm mass stands as one ring of towers, its cumulus stretched up to the tropopause -- the 18 tower
    // objects of the ring (Weather.cpp cycloneTowersAt) are not drawn (SatelliteSimCloudsV2.cpp: their columns would stand in
    // it as separate cylinders); they still rain, flash and feed the bake. Within ~0.5-1.2 radii of maximum wind of the eye's
    // edge: the top rises by up to 4 km of span (the mass's 0.8 cap then reaches ~the tropopause), every cell is a tower
    // (cellsC below: the tower noise and the cells' strength saturate), and the eye is a BOWL: its floor cleared through covT
    // inside the eye radius (1 unit per 1.5 km), its wall the mass's top sloping up and out to 1.5 eye radii (hE below), as
    // the sheet's hole, cv2CdoShare, opens over 0.9-1.5x. (The bake clears only the eye's middle, 0.45-0.8 eye radii: its
    // 2D cut was a vertical wall, the cells' extruded outline.)
    // THE HURRICANE'S RAMP (2026-11-10, hurrshape; issues 20261109_184510, 20261105_232743 shot 2, the user: "turn down erosion
    // on hurricane cumulus clouds; make the lower part fuller and smoother, rising towards the eye wall, where it meets the
    // upper disk"): hR is 1 from the eyewall out to one RMW past the eye's edge and falls to 0 at 0.9 CDO radii (the mass's
    // top rides it, below: a smooth slope up to the sheet, no canyons); hW is the cyclone's reach (to 1.3 CDO radii), where
    // "Hurricane smoothing" (hurricane.w) calms the low field's lobes, erosion and cut-through.
    // (The loop is cv2HurrAt, above, skipped on a ray no cyclone can reach: gCv2HurrNear, the march's per-ray test.)
    float eyw = 0.0, hR = 0.0, hW = 0.0, hE = 1.0;
    gCv2HurrMass = 0.0;
#if !defined(SKY_LITE) && defined(CV2_STORM_BINDING)
    if (gCv2HurrNear && cv2.hurricane.y + cv2.hurricane.z + cv2.hurricane.w > 0.0) {
        float eyeM;
        cv2HurrAt(wdF, ce.a, cl.a, hR, hW, hE, eyw, eyeM);
        hE     = mix(1.0, hE, cv2.hurricane.y * sK);
        eyw   *= cv2.hurricane.y * sK;
        topMax += 4000.0 * eyw;
        // (The ramp is full overcast: "Hurricane fill" (hurricane.z) closes the gaps between the mass's cells where it stands.)
        hR    *= cv2.hurricane.z * sK;
        gCv2HurrMass = hR;
        covT   = min(covT + smoothstep(0.0, 0.4, hR), 1.0);
        covT  += min(eyeM, 0.0) * (1.0 / 1500.0);   // (the eye's floor, whatever "Hurricane eyewall": the bake clears only its middle)
        // THE EYE'S FLOOR (2026-11-11, hurrlook; issue_20261111_165853 "Parameter to control hurricane eye clearness"): the cut
        // above clears the low field's COVERAGE inside the eye radius, but a ~600 m floor deck stays across the eye whatever
        // the coverage (an overcast eye with a few holes; covT at 1/50 per m instead of 1/1500 left it as it was, capping the
        // storm mass's top at 0 there too; a return here cleared it). "Hurricane eye cloud" (hurrlook.x) takes that floor away
        // cell by cell, by the noise the eye's edge wanders by: 1 = all of it stays (exactly as before: the noise term is at
        // most 1, under 1.075), 0.5 = the half over the weaker cells goes, 0 = a clear eye, the sea showing. Outside the eye
        // radius (the stadium wall) nothing changes.
        if (eyeM < 0.0 && 0.5 + 0.5 * clamp((ce.a - 0.5) * 3.0 + (cl.a - 0.5) * 4.0, -1.0, 1.0) > 1.15 * cv2.hurrlook.x - 0.075)
            return false;
        hW    *= cv2.hurricane.w;
    }
#endif

    // A deck is not a slab: its thickness follows the closed cells and a km-scale Perlin field, and
    // a thicker part hangs lower (an overcast seen from below was one flat, featureless plane).
    // Closed-cell rims (cl.b) fade out with the footprint: from orbit they read as cracked ice.
    float rimAmt  = 0.25 * (1.0 - smoothstep(0.5, 2.5, cv2Lod(fpM, cv2.anchorCell.w)));
    float deckVar = clamp((ce.a - 0.5) * 3.0 + (cl.b - 0.5) * rimAmt * 4.0, -1.0, 1.0);
    // The base (2026-11-05, vertical): the type's, + the regional spread and the condensation-level proxy (cv2BaseShift),
    // + each cumulus cell's own offset (ce.g, the cell's strength: a weak, dying cell sits a little higher), - the deck's
    // thickness variation. Kept >= 150 m over the ground and >= 400 m under the top (a thin cloud never inverts); the top
    // follows (cv2BaseTopShift).
    vec2  bSh     = cv2BaseShift(ty, cl.a, w, cov, covF, gF, q.dirE);
    topMax       += cv2BaseTopShift(bSh);
    float base    = ty.alt.x + lift + bSh.x + bSh.y + cv2.vert.y * (0.55 - ce.g) * ty.look.z * (1.0 - 0.7 * min(cv2.pucks.z, 1.0)) - strat * 150.0 * deckVar;
#ifndef SKY_LITE
    // NATURAL BASES ("Natural cloud bases", pucks.w; 2026-12-29, c16): the level follows the air (cv2NatLevel); the relief and the
    // patchy water come below and in cv2FieldLow. (A higher cloud, not a thinner one; the rain's sinking base thickens it.)
    float natB    = CV2_NATB * (1.0 - sK);
    vec2  natL    = natB * cv2NatLevel(ty.look.z, ce.a, w.b);
    topMax       += natL.x;
    base         += natL.x - natL.y;
#endif
    if (CV2_STORM_V && stormProx > 0.0) base = mix(base, gCv2VolBase + 0.5 * cv2.vert.y * (0.55 - ce.g), smoothstep(0.0, 0.5, stormProx));
    base          = clamp(base, lift + 150.0, max(topMax - 400.0, lift + 150.0));
    gCv2BaseLow   = base;
    // The base is bumped in 3D by the lobes below, by up to ~2.2 x baseAmp: a deck's underside is
    // lumpy (rolls, pouches), a cumulus base nearly flat (the condensation level).
    float baseAmp = mix(40.0, 220.0, strat) * cv2.storm.w;
    // Turrets (cu3) rise on any cloud with a convective share (ty.look.z: half on stratocumulus), up to turH over the
    // type's top. (A shower field typed between stratocumulus and cumulus is shaped mostly as a DECK, flatK ~0.5-0.7: a
    // lumpy sheet with a hump per cell, which is what issue 20261104_181014 saw from 4.7 km.)
    if (q.h > topMax + cv2.cu3.x * ty.look.z * 1200.0) return false;
    // Below the (lowest possible) base: only rain, where the map says it precipitates.
    bool  below   = q.h <= base - 2.2 * baseAmp;
    // The bake's precipitation channel keys on the RAW map brightness (> 0.55-0.9), which few
    // storms reach: most towering fields came out dry. Deep convection at near-full (remapped)
    // coverage rains too.
    // Full overcast rains lightly whatever its type (a thick tropical deck read as stratiform).
    float rainAmt = max(w.b, smoothstep(0.75, 1.0, cov) * (0.3 + 0.7 * smoothstep(0.55, 0.9, w.g))) * cv2.rain.x;
    if (below && rainAmt < 0.02 && gCv2RainCore <= 0.0) return false;
    float z = max(q.h - base, 0.0) / max(topMax - base, 1.0);   // height through the type's full span

    // The cells (1-2 km Worley blobs; deep types two mips coarser, so neighbours merge into towers
    // several km wide) shape each cloud: its top (eB below) and the turret over each cell (capS). Until
    // review 19 they also placed the near field's clouds (a convective field of cells, a stratiform
    // baseline broken along the closed-cell rims, thresholded by the 5-km coverage).
    // ... and any cloud whose span is that of a congestus / tower (2026-10-26, issue 20261026_192322: the storm cumulus
    // round a weak tower, raised to "Storm cumulus top" (12 km) on the fine 1-2 km cells of a cumulus-typed map, stood
    // as rows of narrow spikes; a tall cloud is as wide as it is deep).
    float deep       = max(smoothstep(0.45, 0.85, w.g), smoothstep(3500.0, 8000.0, topMax - base));   // cumulus (0.5) ~0, congestus (0.75) ~0.8
    // At a FIXED coarse mip (or the footprint's, once coarser): these set a cell's width and height,
    // and at footprint + 2 (+ 4 below) they changed with the viewing distance, so every storm was
    // stretched along the view rays into fins radiating from the camera (user snaps, pass 13).
    float lodCell    = cv2Lod(fpM, cv2.anchorCell.w);
    vec3  cellUV     = cv2CellUV(mp);
    float cellsC     = cv2MesoSmoothG(cellUV, max(lodCell, 2.0 + sK)) + 1.5 * eyw;   // (a storm's cells a mip coarser: bigger masses; the eyewall's all towers)
    // Deep types: the coarse cells only. The fine cells' 2 km edges, extruded up a 10 km column, were
    // vertical grooves on every storm wall (user snaps 7-10, pass 13): the 3D lobes shape a tower.
    float cells      = mix(ce.g, min(cellsC * 1.8, 1.0), deep);
    // The cells' field (convective: cells clustered; stratiform: a high baseline broken along closed-cell rims;
    // with a floor, so at full coverage the gaps between cells close into a low deck).
    float fieldConv  = 0.15 + 0.85 * sqrt(cells) * mix(0.6, 1.0, cl.r);
    float fieldStrat = 0.5 + rimAmt * (cl.b - 0.5) + 0.125 + 0.3 * (ce.a - 0.5) + 0.2 * ce.g;
    float field      = mix(fieldStrat, fieldConv, ty.look.z);
    // ── Mesoscale structure, 3-90 km: the cluster Perlin at 1x, 4x and 16x, normalised (~N(0,1)), and the
    // cloud MORPHOLOGY (real imagery, cv2MorphZ) mixed in by "Morphology" (morph.x). Read at twice the
    // footprint (fpF, review 18): the march's ray lands at another point of its texel each visit, and a field
    // read at the footprint's own mip changed inside it (flicker on scattered puffs from MEO).
    float fpF    = fpM * 2.0 * cv2.morph.w * gCv2Stretch;   // morph.w = 2^-"Far-field sharpness"
    vec4  cl4    = textureLod(cv2MesoTex, (cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w) * 4.0
                              + vec3(0.37, 0.61, 0.13), cv2Lod(fpF, cv2.anchorCluster.w * 4.0));
    vec4  cl16   = textureLod(cv2MesoTex, (cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w) * 16.0
                              + vec3(0.71, 0.23, 0.47), cv2Lod(fpF, cv2.anchorCluster.w * 16.0));
    float fz     = ((cl.a - 0.5) * 0.5 + (cl4.a - 0.5) * 0.3 + (cl16.a - 0.5) * 0.2) / 0.035;
    float zMs    = fz;
#ifdef CV2_MORPH_BINDING
    if (cv2.morph.x > 0.0) {
        float seaM = 1.0 - smoothstep(5.0, 120.0, w.a * 8000.0);
        zMs = mix(fz, cv2MorphZ(wd, mpF, fpF, strat, seaM, cl.r), cv2.morph.x);
    }
#endif
    // The blend: the imagery's share is fixed (0.3 x morph.y in field units, ~0.1 sd at the default), the same
    // at every footprint, so the cells' masses and puffs up close and the imagery's structure from orbit are
    // one placement. (Review 17's near clustering was 0.075.)
    field += 0.3 * cv2.morph.y * clamp(zMs, -2.5, 2.5);
    // CUMULUS CLUSTERING ("Cumulus clustering", pucks.z; 2026-12-29, c13): convection gathers. The cells alone stand at an even
    // spacing, all of about one size; cv2Clump gives the field to the fractal noise already read: many scraps, few large
    // clouds of several domes on one base, clear lanes. (In fieldB too: the large ones are the tall ones.)
    float clK        = cv2ClumpK(covT), clZ = cv2ClumpZ(cl.a, cl4.a, cl16.a);
    field += cv2Clump(fieldConv, clK, clZ) * ty.look.z;
#ifndef SKY_LITE
    float lane       = clK * kCv2ClLane * max(kCv2ClLaneZ - clZ, 0.0) * ty.look.z * (1.0 - deep);
#endif
    float thr        = 1.0 - covT + cv2ZeroCoverLift(covT);
    // How far into the cloud this column is: 0 at the edge, 1 well inside. Not normalised by the
    // coverage, so sparse fair-weather cells stay small and low; only a dense field builds towers.
    // "Small cumulus" (tune.x, 2026-10-11): the field is lifted by tune.x at the threshold, tapering to nothing 3 x tune.x
    // above it (monotone: low puffs appear, formed cloud is unchanged). The sub-pixel cover below (presFar) counts cloud
    // down to about that far under the threshold, so from orbit a region of low coverage was a field of small
    // puffs that were not there on the way down (climb at the user's snapshot: cover 20-30% from 450 km up,
    // ~1% below 300 km).
    float xe         = field - thr;
    float e          = clamp(max(xe, min(xe + cv2.tune.x, cv2.tune.x + 0.6667 * xe)) / 0.55, 0.0, 1.0);
    // The same strength at the CELL scale (the cells two mips coarser: a cell's neighbourhood mean;
    // four for deep types, whose cells are already the coarse ones). It sets each cell's height and
    // its peak, so every column of a cell shares one profile (see THE CONVECTIVE PROFILE below).
    float cellsB     = deep > 0.02
                     ? mix(cellsC, cv2MesoSmoothG(cellUV, max(lodCell, 4.0 + sK)), deep)
                     : cellsC;
    float fieldB     = 0.15 + 0.85 * sqrt(min(cellsB * 1.8, 1.0)) * mix(0.6, 1.0, cl.r)
                     + 0.08 * clamp(fz, -2.5, 2.5);
    fieldB += cv2Clump(fieldB, clK, clZ) * ty.look.z;
    // Its HEIGHT keys on the 5-km map's own coverage (a cloudy texel builds tall cells, a clear one only
    // low puffs), not on the placement's fraction: that flattened the big cumulus masses (review 19).
    float eB         = clamp((fieldB - thr) / 0.55, 0.0, 1.0);

    // ── Rain shafts: under the column's cloud, heavier under convective cores than under a
    // nimbostratus deck. Curtains = the shape volume compressed along the vertical (streaks that
    // fall), slanted downwind with depth below the base. ~0.3-1.5 /km: a few km of visibility in a
    // heavy shower. Lit through the cloud above by the light march: dark under a Cb, bright at its
    // sunlit edge — which is where rainbows show (the march's rain phase). ──
    // 2026-10-22 (issue 20261022_174757): rain falls from INSIDE the cloud. Above the shafts' old top
    // (base - 2.2 baseAmp) the body path carried no rain at all, so the shafts ended a few hundred metres under a
    // visible base and the drops at the eye vanished as it rose into that band. Up to kCv2RainIntoM above the base
    // the same shaft is a RAIN FLOOR the body's samples start from (its early returns return it; inside the cloud
    // the rain is added to the body's extinction as its rain share), thickening toward the base and fading out
    // inside the cloud. One shaft fetch, as before.
    const float kCv2RainIntoM = 400.0;
    float rainLo = base - 2.2 * baseAmp;
    if (below || (q.h <= base + kCv2RainIntoM && (rainAmt >= 0.02 || gCv2RainCore > 0.0))) {
        // Review 22: the map's rain is the light, intermittent background; the heavy rain is under the dominant
        // towers' cores (gCv2RainCore), denser (to ~2x) and more uniform there.
        float core = gCv2RainCore * cv2.rain.x;
        // The rain falls FROM the cloud drawn over this column (2026-11-04, issue 20261104_020642): the body's margin
        // at its base (below, before the lobes: m0 at zeta = 0, the convective profile's req0 against the cell-capped
        // strength eS; a deck's raw strength). The map's rain keyed on the 2D strength e alone, so it hung under the
        // gaps between a storm's cells, where the profile leaves no cloud at the base: a curtain, and the drops at
        // the eye, in clear air under open sky. Sub-pixel cells keep their mean (the shaft's own fade below).
        float hVarR  = 1.0 + cv2.cu.x * (0.5 * clamp((cl16.a - 0.5) * 9.0, -1.0, 1.0) + 0.9 * (cells - 0.55) * (1.0 - deep));
        float flatR  = ty.alt.z * (1.0 - (1.0 - smoothstep(0.25, 0.65, covT)) * cv2.cu.y * smoothstep(0.1, 0.5, ty.look.z));
        float TR     = max(cv2.flow.w, 0.05) * clamp(max(pow(eB, 0.83), 0.6 * pow(e, 0.83)) * max(hVarR, 0.3),
                                                     mix(0.25, 0.12, cv2.cu.x), 1.0);
        float capR   = 0.3 + 0.7 * cells;
        float hSR    = max(0.2 - abs(e - capR), 0.0) / 0.2;
        float req0R  = 0.2 * smoothstep(0.1, 0.6, eB) + cv2.flow.z * mix(0.15, 0.3, deep) * smoothstep(0.05, 0.4, eB)
                     * smoothstep(0.4, 0.8, TR / max(cv2.flow.w, 0.3));
        float mBase  = mix(min(e, capR) - hSR * hSR * 0.05 - req0R, e, flatR);
        // (Softly from the cloud's edge in: over 0.08 the curtain's side was the base's outline cut straight down.)
        float under  = mix(smoothstep(0.0, 0.25, mBase), 1.0, smoothstep(300.0, 2000.0, fpM));
        // "Showers from cores" (cu4.w): on a convective type the map's rain falls from the strong cells only (the cell-scale
        // strength eB: the big, tall clouds), as shafts under them; at 0 every cloud base of a showery region trailed a
        // translucent curtain that wrapped the whole field in grainy haze (issue 20261104_181014: the "soft blobs").
        float rate = max(rainAmt * smoothstep(0.3, 0.8, e) * mix(0.4, 1.0, ty.look.z) * under
                         * mix(1.0, smoothstep(0.55, 0.9, eB), cv2.cu4.w * ty.look.z), core);
        if (rate <= 0.0 && below) return false;
        if (rate > 0.0) {
        vec3  rr = rS + eastW * ((base - q.h) * 0.25);
        rr -= wd * (dot(rr, wd) * 0.85);
        // The curtains read 1.5 mips coarser with a softer threshold (review 22): at the shape period's finest
        // octaves and x4 they were a striped on/off pattern a still observer saw repeat ("perliny").
        vec4  sr = textureLod(cv2ShapeTex, cv2.anchorShape.xyz + rr * cv2.anchorShape.w,
                              cv2Lod(fpM, cv2.anchorShape.w) + 1.5);
        float shaft = clamp((sr.g * 0.6 + sr.a * 0.4 - 0.42) * 2.2 + 0.42, 0.0, 1.0);
        float low = clamp((q.h - lift) / max(base - lift, 500.0), 0.0, 1.0);   // 0 the ground .. 1 the base
        float subR = smoothstep(300.0, 2000.0, fpM);
        float dens = 1.0 + core;
        if (CV2_STORM_V) {
            // A recorded storm's rain: its core is a broad profile the streaks cut, more of them toward the ground, where it
            // evaporates and thins; no outline of its own.
            float cut = clamp(1.6 * core + 1.1 * (mix(shaft, 0.45, subR) - 0.5) - 0.2 * (1.0 - low) - 0.1, 0.0, 1.0);
            shaft = mix(mix(shaft, 0.45, subR), cut, smoothstep(0.0, 0.2, core)) * mix(0.45, 1.0, low);
            dens  = 1.0;
        } else {
            shaft = mix(shaft, max(shaft, 0.75), core);
            shaft = mix(shaft, 0.45, subR);   // sub-pixel curtains: their mean
        }
        // Above the old top: denser toward the base (the shaft gathering under it), gone kCv2RainIntoM into the cloud.
        float into = (1.0 + 1.5 * smoothstep(rainLo, base, q.h)) * (1.0 - smoothstep(base, base + kCv2RainIntoM, q.h));
        f.sigma    = rate * shaft * 0.0012 * dens * (below ? 1.0 : into);
        // (Drops throw their light forward: a shaft seen from its sunlit side is a grey veil, darker than the cloud it falls from.)
        f.msBright = CV2_STORM_V ? 0.3 : 0.6;
        f.ambient  = CV2_STORM_V ? 0.6 : 0.8;
        f.rain     = 1.0;
        f.topH     = base;
        if (below) return false;
        }
    }

    // THE SHAPE IS A 3D MARGIN, not a heightfield. v1 and the first v2 cuts made cloud a column:
    // a 2D strength set a top, and the cloud filled everything below it down to one flat base. A
    // heightfield cannot bulge or undercut, so wherever its top rose steeply the side was a wall,
    // and the base ran flat to the edge: every cloud, down to the smallest puff, was a flat-bottomed
    // can with vertical sides and a fluffy top. Here cloud exists where
    //     m = e(x,y) + lobes(x,y,z) - g(z) - gBase(h) > 0
    //   e       how far inside the thresholded 2D field this column is (above)
    //   lobes   multi-scale inverted-Worley noise, in the SAME units as e, so it moves the side
    //           surface sideways as much as up: cauliflower lobes, overhangs, necks
    //   g(z)    the strength needed to reach height z of the type's span: small cells are low mounds,
    //           strong cores towers (convective); decks fill most of their (varying) thickness
    //           with a lumpy top
    //   gBase   extra strength needed just above the (bumped) base: flat under the core, curling up
    //           to the edge — no square corner
    // form.x scales the lobes, form.w is the softness of the surface (1 / its width in e units).
    float hb     = q.h - base;
    // THE CONVECTIVE PROFILE (pass 12). Until now the strength needed to reach a height rose with
    // it (z^1.2) and each COLUMN's top came from its own strength: the surface was e(x,y) = g(z), a
    // cone over every cell, whatever the lobes did on it — gumdrops and spiky towers, never a head
    // wider than its stem, and a strong core (e ~ 1 over a wide area) ran into the type's top and was
    // cut flat there. Now each CELL is one cloud with a vertical profile (the reference's per-type
    // coverage curve, applied per cell):
    //   T     the cell's top, from its cell-scale strength eB (shared by its columns), at most
    //         flow.w of the span (headroom: the lobes still fit under the type's top)
    //   req   the strength a column needs at height zeta = z / T: parabolic about zm, the cloud's
    //         widest point, high up — reqMin there (the gaps between cells stay clear), more at the
    //         base (a narrower stem, flow.z "Top-heavy"), 1 at the top. With e ~ 1 - r^2 over a
    //         cell the body is a rounded, top-heavy ellipsoid. The profile must slope everywhere: a
    //         flat stretch (smoothstep) extruded the 2D field straight up into vertical walls and
    //         flutes (tried first, pass 12). Normalising e by the cell's peak was tried too: it
    //         lifted the weak gaps between cells over the threshold and dense fields became slabs.
    //   eS    e capped by the cells' own dome: in a dense field e saturates (the coverage threshold
    //         is far below the cells), and the merged mass would end in a flat mesa at T; capped,
    //         it keeps a turret over each cell.
    // (Deep towers were tried with straighter walls, 0.9 z^1.8: that extruded the 2D field into
    // vertical flutes. They are wide via the coarse cells; the profile shapes them.)
    // "Cumulus height variation" (cu.x, issue 20261012_235712): a field's clouds are not all one height. The top
    // varies by region (~1/16 of the cluster period) and by cell (each fine cell a turret of its own height), and
    // the floor falls from 0.25 to 0.12 of the span, so a weak cell is a small puff. With one T per neighbourhood
    // and a 0.25 floor, a region of low coverage was sheets of one thickness: "pancakes".
    // (By cell on shallow types only: deep convection's coarse cells drew the towers out into fins.)
#if !defined(SKY_LITE)
    // CUMULUS HEAD WIDTH ("Cumulus head width", ciHu2.w; 2026-11-05): the cell's own top follows its strength `cells`, a
    // dome (1 - d^2) over its radius, so a tall cell's outline was that dome stretched kilometres up over ~1 km: a bullet
    // with sheer sides (from below and the side, "slabs"). Toward a plateau (smoothstep(0.05, 0.45, cells)) the top is
    // near-constant over the cell and the vertical profile (widest at zm, a narrower stem) shapes the tower: a head wider
    // than its stem.
    float cellsH = mix(cells, 0.15 + 0.85 * smoothstep(0.05, 0.45, cells), cv2.ciHu2.w);
#else
    float cellsH = cells;
#endif
    float hVar   = 1.0 + cv2.cu.x * (0.5 * clamp((cl16.a - 0.5) * 9.0, -1.0, 1.0) + 0.9 * (cellsH - 0.55) * (1.0 - deep));
#if !defined(SKY_LITE)
    // CUMULUS TOWER SPREAD (envelope, 2026-11-05; clouds.md "Cumulus envelope"): the large-scale silhouette. Every cell's top
    // came from its cell-scale strength eB with the +-cu.x variation above, capped at flow.w of the span, so a mass of merged
    // cells was ONE dome with one top, and the bubbles, turrets and lobes only dressed its surface ("still gumdrops, still
    // 2D"). Here hVar takes k x (1.8 s - 1) (k = "Cumulus tower spread", shade.z; s = a km-scale field, the cell volume's
    // Perlin (its 1-8 km octaves) plus the cells), and the top's cap below is 1.7 x flow.w, then the type's span: inside one
    // mass, towers several km tall stand beside shoulders a few hundred metres high, and the dome becomes a skyline.
    // (Written as T x mix(1 - k, 1 + 0.8 k, s) after the clamp, the look was the same and the march went to 249 registers
    // on the merged tree; so did the cap as 1 + 0.9 k, and the Perlin at a fixed coarse mip read with cellsC (its tops also
    // varied too slowly: a whole mass tall again). This form is 128. The ranks of tall lit columns seen from 25 km are
    // towers, the same with the fixed mip: not a footprint artefact. The cap is a constant, so at k = 0 a cell whose hVar
    // already took it past 1 (cu.x) now rises up to 1.7 x flow.w as well.)
    hVar += cv2.shade.z * (1.8 * smoothstep(-1.0, 1.0, clamp((ce.a - 0.5) * 6.0, -1.0, 1.0) + 0.8 * (cells - 0.55)) - 1.0);
    // (Natural bases, above: the tops follow each cloud's own strength and neighbourhood too, on convective types.)
    hVar += natB * ty.look.z * (0.55 * (cellsH - 0.5) + 0.3 * clamp((cl16.a - 0.5) * 9.0, -1.0, 1.0)) * (1.0 - deep)
          * smoothstep(0.05, 0.3, eB);   // (not a weak cell's: lowered, the small clouds in the lanes were gone)
    hVar += sK * (0.55 * clamp((cellsB - 0.5) * 3.0 + (cl4.a - 0.5) * 9.0, -1.0, 1.0) - 0.1);
    const float kCv2TopCap = 1.7;
#else
    const float kCv2TopCap = 1.0;
#endif
    // A deck is a deck only where the sky is mostly covered: a stratiform type at low coverage is patches of
    // shallow cumulus (humilis, the broken edge of a stratocumulus sheet), shaped as cells with lobes like any
    // other. Kept flat, a region of low coverage was smooth lens-shaped sheets kilometres wide and a few
    // hundred metres thick ("pancakes", issue 20261012_235712 shot 1). Placement is unchanged.
    // (Not stratus: its thin, torn sheets are right as they are; as cells they came out as smooth blobs.)
    float lowCov = max(1.0 - smoothstep(0.25, 0.65, covT), cv2.cu4.z * smoothstep(0.02, 0.2, w.b)) * cv2.cu.y
                       * smoothstep(0.1, 0.5, ty.look.z);
    float flatK  = ty.alt.z * (1.0 - lowCov);
    float T      = min(mix(max(cv2.flow.w, 0.05), 0.75, sK) * clamp(max(pow(eB, 0.83), 0.6 * pow(e, 0.83)) * max(hVar, 0.3),
                                                   mix(0.25, 0.12, cv2.cu.x), kCv2TopCap), 1.0);
    // A storm's TOWERS (weather-v2, 2026-11-08): its top from the tower noise (the cluster Perlin at 1/16 and 1/4 of its period, the
    // coarse cells), its shoulders 0.15-0.28 of the span below the towers' threshold. Capped at 0.8 of the span: on this branch the
    // share is a hurricane CDO's, whose towers stay buried (with the lobes' lift they stood through it in blocks, weather-v2);
    // the eyewall's are the storm objects'.
    if (sK > 0.0) {
        float zT  = 0.55 * (cl16.a - 0.5) / 0.057 + 1.0 * (cl4.a - 0.5) / 0.057 + 2.0 * (cellsC - 0.5);
        float twN = smoothstep(-0.4, 1.2, zT);
        // INTRA-STORM CONTROLS (2026-11-10, issue_20261110_183113, the user inside a tropical storm's mass: "decouple the
        // cumulus storm height from the storm objects ... fuller, puffier, with marginal overhang"): the towers' rise and cap
        // x "Storm tower height" / 0.85 (stormsB.x, a share of the Cb top: 0.85 = the mass as it was); "Storm fullness"
        // (stormsB.y) lifts the shoulders' floor and lets the weak columns between the towers keep that share of it (the
        // floor, not the towers: given the towers' height too they stood as rows of thin spires), so the canyons down to
        // the base between the towers fill (shot 2: "This should all really be cloud").
        float hM  = cv2.stormsB.x * (1.0 / 0.85);
        float flr = 0.15 + 0.13 * smoothstep(-2.0, -0.4, zT) + 0.3 * cv2.stormsB.y;
        float eBs = smoothstep(0.1, 0.5, eB);
        T = mix(T, min(flr * mix(eBs, 1.0, cv2.stormsB.y) + (0.75 * hM * sqrt(twN) + 0.12 * (cellsB - 0.5)) * eBs, 1.0), sK);
        // (The cap varies by ~+-0.1 of the span over the 16-km cluster octave and the coarse cells, met by a smooth min: with
        // the mass reaching its top (issue_20261108_173906) a hard 0.8 drew one flat, sheet-shadowed plain under the sheet.)
        float capT = mix(1.0, min((0.8 + 0.1 * clamp((cl16.a - 0.5) * 9.0 + (cellsB - 0.5) * 3.0, -1.0, 1.0)) * hM, 1.0), sK);
        float hT   = max(0.12 - abs(T - capT), 0.0) / 0.12;
        T = min(T, capT) - hT * hT * 0.03;
        // THE HURRICANE'S RAMP (hR, above): the mass's top is a smooth slope, 0.35 of the span at 0.9 CDO radii rising to the
        // sheet's base (0.97) at the eyewall, with the tower noise kept above it at 1 - "Hurricane smoothing" of its height:
        // the shoulders, canyons and fluted columns of a cut-up field under an empty gap (issue_20261109_184510) become one
        // deep, nearly continuous cloud under the CDO, as the real one is.
        float tR = mix(0.35, 0.97, sqrt(hR));
        T = mix(T, min(tR + max(T - tR, 0.0) * (1.0 - hW), 1.0), smoothstep(0.0, 0.3, hR));
        T = min(T, max(hE, 0.04));   // (the eye's stadium wall, hE above)
    }
    // SHALLOW CUMULUS HEAPS ("Shallow cumulus heaps" pucks.x, "Shallow cumulus depth" pucks.y; 2026-11-08, issue_20261108_171510
    // "every cloud ... the exact same profile extruded upwards"). A weak cell's top sits at T's floor (~250 m) while its 2D
    // strength e is only ~0.05-0.35 (probe at the report's view: e ramps from the edge to the core over the cell, it is not a
    // plateau). Under the tall cells' profile below (the requirement flat at reqMin up to the widest point zm = 0.55, then
    // 1.3 vC^2) such a cell stood straight for the lower ~55% of its depth and its weak e domed only the top ~20%: a PUCK,
    // kilometres wide and ~250 m deep, its 2D outline extruded. On a shallow cell (shK: thinner than ~350-900 m, convective,
    // not deep / a deck / a storm mass) the widest point drops to 0.12 of the cell (a crisp flat base edge) and the dome's
    // requirement is scaled to the strengths such cells have (0.5 at the top, not 1.3): the outline slopes in from the base
    // the whole way up, so the cell is a heap whose height follows e, and the lobes and bubbles (now on a slope, not a wall)
    // shape its sides. The cell is also deeper by pucks.y (x1.8 at the default): the dome alone, on the old depth, left thin
    // lenses (tried 2026-11-08 at widest point 0.2 with the old dome scale: most of the volume gone). The base stays the
    // condensation level: the requirement never rises toward it (a narrower stem rounded the undersides into the rejected
    // "pie-crust" bottoms of issue_20261108_135011). Measured at the report's region (nadir probes, 4 spots, 41 / 32 clouds):
    // width / depth 3.8 -> 2.8 median (depth 190 -> 260 m); cover from 25 km +6% at alpha > 0.1, +13% mean alpha (the deeper
    // heaps are more opaque at their rims; the base footprints do not move); 255 registers, as before.
#if !defined(SKY_LITE)
    float shK = cv2.pucks.x * (1.0 - smoothstep(350.0, 900.0, T * max(topMax - base, 1.0))) * (1.0 - deep) * (1.0 - flatK)
              * (1.0 - sK) * smoothstep(0.1, 0.5, max(ty.look.z, lowCov));
    T = min(T * (1.0 + cv2.pucks.y * shK), 1.0);
#else
    const float shK = 0.0;
#endif
    const float kPkZm = 0.12, kPkAmp = 0.5;
    float zeta   = z / T;
    // (A smooth min: min() creased the surface where the two cross, and sqrt(cells) is a cliff at
    // each blob's rim — both drew flat, rock-like facets.)
    float capS   = mix(0.3 + 0.7 * cells, 0.85 + 0.15 * cells, sK);   // (a storm's cells: strong cores all the way up)
    float hS     = max(0.2 - abs(e - capS), 0.0) / 0.2;
    float eS     = min(e, capS) - hS * hS * 0.05;
    float zmC    = mix(mix(0.55, 0.65, deep), kPkZm, shK);
    // reqMin keeps the gaps between cells in a dense field; a weak, isolated cell (small eB) needs
    // almost none, or the fair-weather puffs vanish (e barely clears the coverage there).
    float reqMin = 0.2 * smoothstep(0.1, 0.6, eB);
    // Only TALL cells get the narrower stem: on every cell it rounded the shallow cumulus' undersides
    // into balls, and a field seen from below read as mammatus (user snap, pass 13).
    float tallC  = smoothstep(0.4, 0.8, T / max(cv2.flow.w, 0.3));
    // ("Storm overhang", stormsB.z, 2026-11-10: inside a storm object the stem needs more strength, so the heads stand out
    // over narrower bases at the cells' margins.)
    float req0   = reqMin + (cv2.flow.z * mix(0.15, 0.3, deep) + 0.35 * cv2.stormsB.z * max(stormIn * stormProx, sK))
                          * smoothstep(0.05, 0.4, eB) * tallC;
    float uC     = min(zeta / zmC, 1.0) - 1.0;                  // -1 at the base .. 0 at zm
    float vC     = max(zeta - zmC, 0.0) / (1.0 - zmC);          // 0 at zm .. 1 at the top
    // The lobes LIFT the cloud's upper surface by a height in metres (kCv2LobeLiftM x their strength), whatever
    // the cell's size: to first order, the profile's slope there x the lift. As a margin alone they moved a
    // dome's top by a few tens of metres (the profile is steep near the top), and every cumulus seen from a
    // distance was a smooth mound ("gumdrops", no cauliflower: issue 20261012_235712).
    // (At most 0.7 of the cell's own thickness per unit: a small cloud has small lobes. Uncapped, a 300 m puff took
    // 300 m bumps and a field of clean cumulus broke up into scattered shreds.)
    float thickM = T * max(topMax - base, 1.0);
    float liftK  = 2.0 * mix(1.0 + 0.5 * cv2.cu.z - reqMin, kPkAmp, shK) * min(vC, 1.3) / (1.0 - zmC) * min(kCv2LobeLiftM / thickM, 0.7)
                                * (1.0 - flatK);
    float reqC   = reqMin + (req0 - reqMin) * uC * uC + mix(1.0 + 0.5 * cv2.cu.z * (1.0 - sK) - reqMin, kPkAmp, shK) * vC * vC;
    // ("Cumulus top headroom", cu.z: the strength needed AT the cell's top is past what a column has, so the top is
    // shaped by the field and the lobes all the way up. At 1.0 every strong column reached zeta = 1 and the tops of
    // a dense field were cut flat at one level: mesas, "blocky layers".)
    // (2026-10-13: the pass-14 deep CORES of this layer, the towers drawn here while "Cb columns" was 0 -- a full-span
    // column with a waist and a head read from the cells -- are gone, with the pass-11 "old cones" (Tower top 0). Both
    // were A/B relics, and their code kept the march on the slow side of its register cliff once this pass's shape
    // terms were added: 222 registers with them, 128 without. With the column layer off a storm is tall congestus.)
    // A deck's top, in its span: thin parts glow from below, thick parts go dark (from below an
    // overcast is seen by the light it transmits, so its thickness IS its texture).
    float zTop   = clamp(0.75 + 0.3 * deckVar, 0.4, 1.0);
    float turW   = cv2.cu3.x * ty.look.z * (1.0 - deep);   // (recomputed here: carried from the top test it cost registers)
    float gStrat = 1.2 * smoothstep(0.3, 1.0, z / zTop);
    // A deck's top is lifted by the lobes too (up to ~100 m: stratocumulus tops are lumpy, not a lens's skin).
    {
        float uD = clamp((z / zTop - 0.3) / 0.7, 0.0, 1.0);
        liftK += flatK * 7.2 * uD * (1.0 - uD) / (0.7 * zTop) * min(600.0 / max(topMax - base, 1.0), 0.6);
    }
    // In e units (the stratiform margin keeps the raw strength: a deck's thickness follows it).
    float m0     = mix(eS - reqC, e - gStrat, flatK);
    float fpFade = mix(1.0, 0.3, smoothstep(100.0, 800.0, fpM));   // sub-pixel lobes average away
    // Convective lobes are 2.5x stronger with the profile: the reference's shapes come from its 3D
    // noise thresholded by a soft coverage, and here the 2D field's steep edge dominated — the lobes
    // moved a cell's side by ~100 m, so every cloud was its 2D outline extruded (flat faces).
    // Review 22: on convective types the lobes TAPER up the cell, "Cumulus lobes (bottom)" to "(top)"
    // (form.x units): strong bulges low, a smoother head. Until then they grew 0.8 -> 1.25x upward.
    float convW  = mix(ty.look.z, 1.0, lowCov) * (1.0 - flatK);
    float lobeH  = mix(cv2.farLight.z, cv2.farLight.w, smoothstep(0.2, 0.9, zeta));
    // "Lobe variation" / "Erosion variation" (tune.z / .y): by region (the cluster Perlin at ~1/4 of its
    // period, +-2 sd -> +-1), some clouds are smooth and big-lobed, others small-lobed and finely broken (ONE value: a second,
    // carried down to the erosion, put the march at 222 registers): one lobe size and one
    // erosion everywhere made every cloud the same popcorn.
    float rV     = clamp((cl4.a - 0.5) * 9.0, -1.0, 1.0);
    // (Stratocumulus, a deck type that is half convective: x2.4 on the deck's own lobes. Its tops were smooth mounds.)
    float lobeK  = mix(cv2.form.x * (1.0 + 4.0 * ty.look.z * flatK), lobeH, convW) * mix(0.5, 1.0, max(ty.look.z, lowCov)) * fpFade
                 * mix(1.0, 2.5, convW) * max(1.0 + cv2.tune.z * rV, 0.1) * (1.0 + 2.0 * sK)   // (a storm's walls billow)
                 * (1.0 + cv2.stormsB.w * max(stormIn * stormProx, sK))   // ("Storm puffiness", 2026-11-10: inside a storm object or mass)
                 * (1.0 - 0.6 * hW);   // ("Hurricane smoothing", 2026-11-10: a hurricane's low field billows less)
    // Sub-pixel cells: thresholding the mip-averaged field would erase them (the average sits
    // below the threshold), so where a cell is smaller than the footprint the presence becomes the
    // fraction of area covered — a haze of the right opacity instead of nothing, or aliasing dots.
    // Starts at a 2x footprint (it began at 3x: from orbit the barely resolved cells read as salt).
    float subPix = smoothstep(1.0, 3.0, cv2Lod(fpM, cv2.anchorCell.w)) * ty.look.z;
    // Everything the shape fetch does not change is folded into a few scalars BEFORE it: what stays alive across
    // the fetches decides the march's register allotment (128 or ~222, the second 20-60% slower; the first cut of
    // this pass, with the same maths written after the fetch, was at 223).
    // BIG lobes with the cumulus-scale ones on their crowns, for deep convection and (at 0.7) for any convective
    // cloud thicker than ~1.2-3.5 km: the storm volume read 2x finer. A tall cumulus read only the cumulus-scale
    // volume, whose strongest octave is ONE size of ball: a cone stuck all over with equal ~0.5 km balls ("popcorn";
    // shots 5, 8). Thin clouds keep the small lobes alone ("not so many lobes for smaller clouds").
    float bigL   = max(deep, 0.7 * smoothstep(1200.0, 3500.0, thickM) * convW);
    float aBase  = max(mix(0.3, 0.05, cv2.high2.w), cv2.cu.y * max(convW, 0.5 * flatK));
    float aRamp  = mix(clamp(1.2 * thickM, 150.0, 700.0), 250.0, flatK);
    float lobeKL = lobeK * mix(mix(0.4, 1.0, smoothstep(0.0, 0.25, e)), 1.0, flatK) * (1.0 + liftK);
    // A SHALLOW cloud is carved by the lobes in proportion to its own strength (cu.y): troughs cut it through to
    // the base, crests stand as puffs about as wide as they are tall. An additive lobe moves a sheet's top by a few
    // metres and its edge by a few tens: the sheet stayed a smooth lens. (A deck's thin margin, where its strength
    // runs out, frays the same way: it tapered to a knife edge.)
    float AshK   = cv2.cu.y * 1.5 * (1.0 - hW) * min(eS, e) * fpFade * max(convW, flatK * ty.look.z)
                                * mix(1.0 - smoothstep(300.0, 1200.0, thickM), 1.0 - smoothstep(0.2, 0.6, e), flatK);
    // "Cumulus break-up" (cu.y): in the cloud's lowest part the lobes are read at one height (lobeRef above the
    // base), i.e. extruded straight down to the base: they can cut a shallow cloud through to its base, into puffs
    // with flat bottoms, where lobes that vary with height would dimple the base. Until then the lobes were damped
    // to 5-30% at the base and reached full strength 700 m up, so a cloud thinner than that had none at all.
    float lobeRef = clamp(0.35 * thickM, 60.0, 400.0) * convW * cv2.cu.y;
    // The sub-pixel cells' haze, in the mesoscale presence's patches (their mean is still ~cov).
    // Review 19: the share of the pixel the unresolved cells cover — the field (its cells now at their mip:
    // ~their mean) against the threshold, spread by the variance the mip averaged away (~0.2 of field units
    // for fully sub-pixel cells). It replaced a Perlin/morphology presence of its own (a second placement).
    float sigU    = 0.03 + 0.2 * smoothstep(0.0, 3.0, lodCell);
    float presFar = clamp(0.5 + (xe + cv2.tune.x * (1.0 - smoothstep(0.0, 3.0, lodCell))) / (2.5 * sigU), 0.0, 1.0);
    float PhSub = presFar * 0.8 * clamp((mix(0.2 + 0.4 * covT, 1.0, flatK) - z) * cv2.form.w, 0.0, 1.0)
                * smoothstep(0.0, 150.0, hb);
    // Height within THIS column (for the lighting terms and billowing): the column's own top.
    // (Convective: the CELL's top T, so hf runs 0..1 up the cloud, not up each column's own cone.)
    float hf     = clamp(z / max(mix(T, zTop * 0.85, flatK), 0.05), 0.0, 1.0);
    f.hf       = hf;
    f.msBright = ty.look.x;
    f.ambient  = ty.look.y;
    f.deck     = strat * smoothstep(0.6, 1.0, e);
    // The deck's upper envelope (a lumpy top reaches ~zTop): the grazing-light shadow measures the
    // depth below it, and a mean top made every trough between the lumps black at sunrise.
    f.topH     = base + mix(T * 1.1, zTop, flatK) * (topMax - base);
    // (With turrets a deck's requirement keeps rising over its top, 1 e unit per 1.5 km x turW: only the turrets stand
    // there. Written into gStrat, with z and zTop, it put the march at 250 registers.)
    if (turW > 0.0) m0 -= flatK * max(q.h - f.topH, 0.0) / (1500.0 * turW);
    // Erosion: base = bite the lumps (torn, wispy); higher up = bite the cracks, keep the lumps (billows). Deep
    // convection keeps storm.y of it and bites far fewer cracks (dark veins over every storm otherwise).
    float billow = ty.shape.z * smoothstep(0.05, 0.4, hf) * (1.0 - 0.7 * deep);
    float erK    = ty.shape.y * cv2.look.z * mix(1.0, cv2.storm.y, deep) * max(1.0 - 0.6 * cv2.tune.y * rV, 0.1)
                 * (1.0 - 0.8 * hW);   // ("Hurricane smoothing": inside a hurricane's reach the erosion bites less)
    float erBase = mix(1.0, 1.0 - 0.7 * cv2.high2.w, ty.look.z);
    // "Cumulus wisps" (cu2.y): where a cloud is evaporating its edge is ragged and soft, where it grows it is hard.
    // Small, weak clouds are wispy all round; a formed cloud on the parts the shape volume's Perlin
    // channel picks (hundreds of metres to a km: one flank, a trailing shelf). There the erosion is 1.7x and the
    // edge sharpening is let go, so the detail noise tears the surface into shreds instead of dimpling it.
    // (Carried as the share itself, 0..1; "Cumulus wisps" multiplies it where it is used: "Cumulus shreds" needs it too.)
#ifndef SKY_LITE
    // (Past 1, "Cumulus shreds" reaches into stronger clouds, up to e = 0.8 at 2.)
    float wispE  = (1.0 - smoothstep(0.05, cv2.hurrlook.z, e)) * (1.0 - deep);
#else
    float wispE  = (1.0 - smoothstep(0.05, 0.3, e)) * (1.0 - deep);
#endif
    // The surface's softness scales with the cloud: a small cell (low strength) reaches full density over its own
    // smaller margin. With one ramp for all (form.w), a small cumulus never left the ramp's foot: a translucent,
    // fuzzy blob whatever the edge sharpness, where a real one is as white and hard-edged as a large one.
    // The ramp steepens ABOUT the level the erosion cuts at (~half its strength), so the cloud's outline stays where
    // it was: steepened about zero, every small cloud grew by the margin the erosion used to remove, and a field of
    // separate cumulus closed up into a sheet.
    // "Cumulus edge" (cu4.y): the margin's density ramp x this on every low cloud with a convective share (a deck type's
    // humps ramped in over ~100-300 m: the soft, foggy flanks of issue 20261104_181014), less as the footprint grows.
    float phK     = cv2.form.w / mix(1.0, clamp(eS, 0.3, 1.0), convW)
                  * mix(1.0, cv2.cu4.y, smoothstep(0.1, 0.5, ty.look.z) * (1.0 - smoothstep(60.0, 600.0, fpM)));
    float phP     = 0.5 * erK * (1.0 - phK / cv2.form.w);
    // Denser upward (cloud water grows with height); precipitation loads the base.
    float sigK   = mix(0.6, 1.0, smoothstep(0.0, 0.4, hf)) * (1.0 + w.b * ty.look.w * (1.0 - hf)) * ty.shape.x * cv2.look.y;
    // (cloudflip: the cloud's margin itself also falls at zero coverage, past the lobes', bubbles' and turrets' reach: they
    // stand on the margin, and with only the threshold lifted they kept a field of lobes standing where e is 0.)
    m0 -= cv2.cloudflip.z * cv2ZeroCoverLift(covT);
#ifndef SKY_LITE
    // CLEAR LANES ("Cumulus clustering", 2026-12-29, c13): e is clamped at 0, so the margin of a clear column is ~0 however far the
    // field lies under the threshold, and the bubbles' and lobes' crests stand over it everywhere: the same ~400 m round puffs at
    // the same even spacing at 0.10 and at 0.45 coverage. Between the groups (cv2ClumpZ under kCv2ClLaneZ) the margin falls away:
    // the puffs shrink toward a lane and are gone inside it. By the 0.5-64 km noise only: with the field's whole shortfall the
    // imagery's ~320 km term emptied whole regions of their fair-weather cumulus.
    m0 -= lane;
#endif
#ifndef SKY_LITE
    // Natural bases: the base's relief in metres, raise only (the base above is the cloud's lowest point; carried negative,
    // cv2FieldLow, which takes the strength of the patchy water from it too): small on a fresh fair-weather cumulus, larger on a
    // deck, most where it rains -- and calm or busy by region (rV, ~4-16 km): one strength everywhere
    // was an even mottle over every underside.
    if (natB > 0.0) {
        float wetB = clamp(w.b * 3.0, 0.0, 1.0);
        // (At most 0.35 of the depth, x the 1.5 of cv2FieldLow's noise: past that the relief drilled holes through closed decks,
        // grey patches from above.)
        baseAmp = -natB * min((0.75 + 0.6 * rV) * mix(mix(130.0, 300.0, strat), 450.0, wetB), 0.35 * thickM)
                // (Not a weak cell's -- "Cumulus shreds" tears those -- nor a cloud's thin rim: it moved the outline inward, and
                // the cover fell by 9 % on a broken deck.)
                * mix(1.0, smoothstep(0.05, 0.3, eB), ty.look.z) * smoothstep(0.1, 0.5, e);
    }
#endif
    c.m0 = m0; c.hb = hb; c.baseAmp = baseAmp; c.lobeRef = lobeRef; c.bigL = bigL; c.deep = deep; c.lobeKL = lobeKL;
    c.aBase = aBase; c.aRamp = aRamp; c.AshK = AshK; c.phK = phK; c.phP = phP; c.subPix = subPix; c.PhSub = PhSub;
    c.sigK = sigK; c.billow = billow; c.erK = erK; c.erBase = erBase; c.wispE = wispE; c.rV = rV; c.fpFade = fpFade;
    // TURRETS (cu3, 2026-11-04, issue 20261104_181014): every convective cloud, not only the thick ones, takes the big
    // lobes' 3D field (the storm volume x2: 2.9 km / 1.4 km / 710 m / 360 m) as towers ON TOP of its own lobes, read
    // stretched upward and leaned (cv2FieldLow). Without them a cell was ONE dome (a 2D strength under a parabolic
    // profile) dimpled by lobes <= 475 m: "every cloud a gumdrop". Shallow puffs (< ~250 m) keep their small lobes alone.
    // Their amplitude is their own (not "Cumulus lobes (bottom/top)", the small billows' strength), lifted at the top as the
    // lobes are (liftK), and kept off the bottom by its own ramp in cv2FieldLow (a cumulus base stays flat).
    float tur = turW * (1.0 - deep) * fpFade
              * mix(0.5 * (1.0 + liftK) * smoothstep(250.0, 900.0, thickM), 1.0, flatK);
    c.tur = tur;
    // The bubbles' gate: the turrets' own gate without their strength (cu3.x), so "Cumulus turrets" 0 keeps the bubbles
    // (shape2, 2026-11-05; until then the bubbles rode on tur and went with it). The old min(tur / (0.5 cu3.x), 1), but from
    // ~60 m of thickness, not ~250 m: a small cloud is where the fine bubbles matter most (they were one smooth oval).
    c.bub = min(2.0 * ty.look.z * (1.0 - deep) * (1.0 - deep) * fpFade
                * mix(0.5 * (1.0 + liftK) * smoothstep(60.0, 400.0, thickM), 1.0, flatK), 1.0);
    c.thk = thickM;
    // (The fine lobes' weight on deep convection is "Storm billow lobes", storms2.x: cv2FieldLow.)
    c.lobeB = lobeK * 0.75 * (1.0 + (1.5 + 0.4 * mix(cv2.cu.w, cv2.storms2.x, deep)) * bigL) * (1.0 + liftK) + cv2.cu.y * 1.2
            + tur * 2.7 * (1.0 + 1.5 * cv2.cu3.w);
#ifndef SKY_LITE
    // (The bubbles, cv2FieldLow: m0 -> (m0 + x B) / (1 + x) with B <= 1.2 y, the lobes L added undivided: nothing where
    // m0 + x 1.2 y + (1 + x) L <= 0.)
    if (c.bub > 0.0) c.lobeB = c.lobeB * (1.0 + cv2.cu5.x) + cv2.cu5.x * 2.0 * cv2.cu5.y * (0.6 + 0.45 * cv2.cu5.z);
#endif
    return true;
}

// -- Anvil fibres (2026-11-05, storm3; "Anvil fibres", clouds_v2.anvil_fibres) -------------------------------------------
// An anvil is ice spreading from the tower's top and blown downwind: a smooth-ish sheet combed into fibres, thinning into
// streaks at its edge (refs cb_cluster_sunset, cb_lightning_layers). Carved by the cumulus' Worley erosion it was an
// eroded slab with holes ("swiss cheese", the user, 2026-11-05). The plate's erosion is now mostly gone (storm3b.x) and its
// extinction is combed by this: the shape volume's Perlin + Worley read STRETCHED along the (drifted) parallels, as the
// cirrus' fibres are (cv2HighSigma; the along-wind period divides the equator, storm3a.y: no seam), in absolute
// coordinates (an observer-relative stretch would slide as the eye moves). One fetch, only where the plate has density.
// Returns the density factor: gentle inside (0.55-1.1), fibres with clear gaps toward the skin (edge 0..1). Self-contained:
// it shares neither the cirrus' code nor its tunables.
// (The fetch alone: the anvil's veil reads its fray from it too, cv2AnvilSigmaP. w of the result: the lod.)
// (acrossK: x the across-wind frequency; the veil reads it 4x wider, fibres 2-3x longer than wide: at the plate's ~10:1
// the veil seen along the wind from 10 km was a sunburst of rays converging on the vanishing point.)
vec4 cv2AnvilFibreTex(vec3 wd, float h, float fpM, float acrossK, out float lod)
{
    float lon = atan(wd.y, wd.x), lat = asin(clamp(wd.z, -1.0, 1.0));
    float aK  = cv2.storm3a.z * acrossK;
    vec3  c   = vec3(lon * cv2.storm3a.y, lat * (R_EARTH * aK), h * (2.0 * aK));
    // The fibres meander (two waves along the wind, +-~3 spacings): straight, they read as ruled lines.
    c.y += 1.8 * sin(c.x * 0.79 + 1.3) + 1.1 * sin(c.x * 2.3 + c.y * 0.11);
    // (Across the wind the read also climbs through the tile, so no two of its repeats meet the same slice: a storm line's plate seen
    // from below had one gap at the same place in every repeat, a comb of dark gashes.)
    c.z += 0.618 * c.y;
    lod = cv2Lod(fpM, aK);
    return textureLod(cv2ShapeTex, c + vec3(0.37, 0.61, 0.19), lod);
}
// (open: 0 inside the plate, 1 at its outline. Only there do gaps nearly go through: over the plate itself, seen from below, they were dark
// tears in the sheet.)
float cv2AnvilFibre(vec3 wd, float h, float fpM, float edge, float open)
{
    float lod;
    vec4  s   = cv2AnvilFibreTex(wd, h, fpM, 1.0, lod);
    float n   = clamp(0.5 + 2.5 * (s.a - 0.5) + 1.2 * (s.g - 0.45), 0.0, 1.0);
    float cut = mix(0.0, 0.42, edge);
    float k   = mix(mix(0.8, 0.55, open), 1.1, smoothstep(cut, cut + 0.45, n))
              * mix(mix(0.8, 0.35, open), 1.0, smoothstep(cut - 0.05, cut + 0.2, n + 0.25 * (1.0 - edge)));
    // Sub-pixel fibres average to their mean (the far field keeps the sheet's opacity).
    return mix(k, mix(0.85, 0.6, edge), smoothstep(1.5, 4.0, lod));
}

CV2Field cv2FieldLow(CV2Pos q, float detailAmt, float fpM, float stormProx, CV2Storm sg)
{
    CV2Field f;
    f.sigma = 0.0; f.hf = 0.0; f.msBright = 1.0; f.ambient = 1.0; f.deck = 0.0; f.topH = 0.0; f.thin = 0.0;
    f.rain = 0.0; f.soft = 0.0;
    CV2Carve c;
    bool cu = cv2LowA(q, detailAmt, fpM, stormProx, sg.inner, f, c);
    // A storm object's towers and shield (cv2StormGeom): their margin, in this field's units, joins the cumulus' as a
    // smooth max, and the carve's scalars blend toward the storm's where it dominates: the SAME lobes and erosion shape
    // both, from one set of fetches (2026-11-04, storm-rework.md). Past the lobes' reach the storm is not there at all.
    float wV = 0.0, lobeV = 0.0, detV = 0.45, thinV = 0.0;   // the recorded storm's share here, its noise and thinness
#ifdef CV2_STORMVOL
    float vol = 0.0;                                         // ... its share of the storm (the rest: a shield's plate)
    if (CV2_STORM_V && sg.mV > -1150.0) {
        vec3  wdV  = cv2Drift(q.dirE);
        CV2VolSkin k = cv2VolSkinAt(sg.idx, wdV, q.dirE, q.h, sg.mV, sg.gap, detailAmt, fpM);
        // (The mixed storms: the recording's cloud toward the map's towers', where one meets the other.)
        if (CV2_STORM_X && gCv2CgK > 0.0 && gCv2CgK < 1.0) {
            k.top  = mix(k.top, gCv2VolSpan.x + gCv2VolSpan.y, gCv2CgK);
            k.hf   = mix(k.hf, clamp((q.h - gCv2VolSpan.x) / max(gCv2VolSpan.y, 300.0), 0.0, 1.0), gCv2CgK);
            gCv2BaseLow = mix(gCv2BaseLow, gCv2VolSpan.x, gCv2CgK);
            k.over *= 1.0 - gCv2CgK; k.thin *= 1.0 - gCv2CgK;
        }
        vol   = clamp(0.5 + (sg.mV - sg.m) / 800.0, 0.0, 1.0);
        float hU = max(400.0 - abs(sg.mV - sg.m), 0.0) / 400.0;
        sg.m    = max(sg.mV, sg.m) + hU * hU * 100.0;
        sg.top  = mix(sg.top, k.top, vol);
        sg.hf   = mix(sg.hf, k.hf, vol);
        sg.deck = mix(sg.deck, k.over, vol);
        sg.sig  = mix(sg.sig, exp(-2.4 * k.thin * k.thin), vol);
        sg.cap *= 1.0 - vol;
        lobeV = k.lobe; detV = k.det; thinV = k.thin * vol;
        if (CV2_STORM_ICE) { float vR = vol * CV2_CG_SEL(0.0, 1.0); sg.sig *= mix(1.0, k.fade, vR); sg.m = mix(sg.m, min(sg.m + k.rim, k.cut), vR); }   // (the anvil's sheet: cv2VolSkinAt)
    }
#else
    const float vol = 0.0;
#endif
    float mS = sg.m / cv2.stormU.y;
    float deckU = f.deck;
    if (mS > -2.0) {
        float lobeS = cv2.stormU.w * cv2.column2.w * cv2.column.z * 0.35 / cv2.stormU.y
                    * mix(1.0, 0.3, smoothstep(300.0, 2000.0, fpM));   // (sub-pixel lobes average away)
        // (storm3, 2026-11-05) The anvil plate's share (x "Anvil fibres" up to 1): its lobes, erosion, skin and fibres.
        float plK  = sg.deck * min(cv2.storm3a.x, 1.0);
        float wS    = cu ? clamp(0.5 + (mS - c.m0) * 5.0, 0.0, 1.0) : 1.0;
        float hS    = cu ? max(0.2 - abs(mS - c.m0), 0.0) / 0.2 : 0.0;
        c.m0      = max(c.m0, mS) + hS * hS * 0.05;     // a smooth max (over 0.2 e units)
        // (The towers' base, cv2StormGeom's: recomputed, the ground is cached. Carried in CV2Storm it cost a register
        // across cv2LowA, and the march sits at the 128-register cliff.)
        // ON THE FIELD'S BASE (2026-11-08, issue_20261108_135011 "rain poke downs"): the cumulonimbus type's fixed base (900 m
        // over 0.9 x the ground) has none of the field's condensation-level spread (cv2BaseShift, the cell offsets): under
        // every storm cell the cloud hung hundreds of metres below the base around it, a bulge poking down into its rain.
        // The field's own base here when cv2LowA reached it; the type's where it returned before.
        c.hb      = mix(c.hb, q.h - (gCv2BaseLow > 0.0 ? gCv2BaseLow : cv2.types[4].alt.x + cv2Ground(q.dirE) * 0.9), wS);
        // (The congestus storms stand on a base like the cumulus' own natural one under rain, folds of up to ~400 m, and the lobes carve nothing out of
        // the lowest few hundred metres: carved from below, the seams between the lumps let the sky's light through the low cloud
        // between the towers, bright veins on a pale blue underside.)
        c.baseAmp = mix(c.baseAmp, mix(200.0, CV2_CG_SEL(-260.0, 200.0), vol), wS);
        // (lobeRef < 0 carries the plate's share past the fetch: its lobes only BULGE (cv2FieldLow, after m), the lid's
        // gentle domes and the underside's pouches; cutting into a sheet a few hundred metres thick they holed it through,
        // the "swiss cheese". A negative lobeRef is inert where it is read, max(lobeRef - hb, 0).)
        // (2026-11-08: the whole plate's share, sg.deck -- x "Anvil fibres" (plK) it left 1 - 0.47 of the lobes at the user's
        // 0.47 cutting down into a ~700 m plate: a mature anvil from 30 km a holed, grey sheet.)
        c.lobeRef = mix(c.lobeRef, -sg.deck, wS);
        // (wV: the recording's own noise in place of the field's. The congestus storms are carved by the cumulus' lobes and grain.)
        wV        = wS * vol * CV2_CG_SEL(0.0, 1.0);
        c.bigL    = CV2_CG_SEL(mix(c.bigL, 0.7, wS * vol), max(c.bigL, wS) * (1.0 - wS * vol));   // (the map's towers: bulges of 1.3-5 km at every height)
        // THE CUMULUS' MATERIAL (2026-11-06, the user: anvils read as another material next to the billows, meet the cumulus
        // at a seam, miss the bubbles and only scattered like cloud at density ~0.1): a storm is a thick cumulus of this
        // layer, not deep convection with its own surface. The storm gives the SHAPE (its margin: towers, lid, plate, the
        // overshoot's swell); the lobes, bubbles, billow erosion, density and lighting are the congestus type's, read
        // through the same path as every cumulus. (deep 0: the cumulus-scale shape and detail under the storm-scale lobes,
        // bigL, as on a thick cumulus; the core floor, ciHu2.y, keeps the bubbles from holing the plate.)
        c.deep    = CV2_CG_SEL(c.deep * (1.0 - wS * vol), max(c.deep, wS));   // (the map's towers: the cumulus' own detail)
        // An anvil plate's lid is smooth-ish (spreading ice under the tropopause); its underside and edges billow.
        // Over a tower's head (sg.near) the lid is smoother still; toward the plate's outline (sg.cap) it keeps a
        // quarter fewer (an overshooting dome's smooth cap shared sg.cap until 2026-11-06, issue 20261105_201719).
        // (storm3, 2026-11-05: the plate's lid keeps storm3b.y of the lobes, its underside storm3b.z; plK blends from the
        // polished plate's 0.4 / 1.)
        float nr  = min(sg.near, 1.0);
        // (2026-11-08: "Anvil lid / underside lobes" over the whole plate, not x "Anvil fibres" as plK: at the user's 0.47
        // half the lid kept the polished 0.4 of the storm lobes, bulges whose shadows mottled a mature anvil grey.)
        float lkP = mix(cv2.storm3b.z, cv2.storm3b.y * (1.0 - 0.8 * nr), smoothstep(0.55, 0.95, sg.hf));
        lobeS     = mix(lobeS, 0.0, vol);
        c.lobeKL  = mix(c.lobeKL, lobeS * mix(1.0, lkP, sg.deck) * (1.0 - 0.75 * sg.cap), wS);
#ifdef CV2_STORMVOL
        // (The recording holds the storm's own turrets: only the billows under its resolution are added, cv2VolSkinAt's.)
        float lobeA = kCv2VolLobeA * min(cv2.stormU.w, 2.0) / cv2.stormU.y;
        if (CV2_STORM_V) c.lobeKL += lobeA * wS * vol;
#endif
        c.aBase   = mix(c.aBase, mix(0.3, CV2_CG_SEL(0.04, 0.3), vol), wS);
        c.aRamp   = mix(c.aRamp, mix(600.0, CV2_CG_SEL(1000.0, 600.0), vol), wS);
        c.AshK    = mix(c.AshK, 0.0, wS);
        // The surface ramps in over stormU.z metres whatever the storm's size (a tower is km wide, its skin is not).
        // (Never sharper than ~1.5 footprints: a cut-out edge a pixel cannot resolve stipples from afar.)
        c.phK     = mix(c.phK, cv2.stormU.y / max(mix(cv2.stormU.z, 80.0 + 400.0 * thinV, vol), 1.5 * fpM), wS);
        c.phP     = mix(c.phP, 0.0, wS);
        c.subPix  = mix(c.subPix, 0.0, wS);
        // (sg.sig: 1, or a hurricane CDO's top density factor.)
        c.sigK    = mix(c.sigK, mix(0.6, 1.0, smoothstep(0.0, 0.4, sg.hf)) * cv2.types[3].shape.x * cv2.look.y * sg.sig, wS);
        c.billow  = mix(c.billow, cv2.types[3].shape.z * smoothstep(0.05, 0.4, sg.hf) * 0.3, wS);
        c.erK     = mix(c.erK, cv2.types[3].shape.y * cv2.look.z * cv2.storm.y * mix(1.0, cv2.storm3b.x, plK), wS);
        c.erBase  = mix(c.erBase, 1.0 - 0.7 * cv2.high2.w, wS);
        c.wispE   = mix(c.wispE, 0.0, wS);
        c.rV      = mix(c.rV, 0.0, wS);
        float fpS = mix(1.0, 0.3, smoothstep(300.0, 2000.0, fpM));
        c.fpFade  = mix(c.fpFade, fpS, wS);
        // (The storm lobes' largest addition in practice: 2 x lobeS x ~0.7 (the billow channels' spread is ~0.12, the
        // storm-scale lobes x 2.5 plus the fine ones on their crowns), x (1 + x) with the cumulus bubbles, + their own reach
        // (cv2LowA's bound). The cumulus' lobe formula, 3.35 lobeS, kept every point within ~6 km of a storm's surface
        // fetching: coarse view reads x1.8 looking down on an anvil plate.)
        float bubS = 0.0;
#ifndef SKY_LITE
        bubS = fpS * (1.0 - sg.deck) * (1.0 - sg.deck) * (1.0 - vol);
#endif
        c.lobeB   = mix(c.lobeB, lobeS * (1.4 + 0.3 * cv2.storms2.x) * (1.0 + cv2.cu5.x * bubS) + cv2.cu5.x * bubS * 2.0 * cv2.cu5.y * (0.6 + 0.45 * cv2.cu5.z), wS);
#ifdef CV2_STORMVOL
        if (CV2_STORM_M) c.lobeB += 1.1 * lobeA * wS * vol * CV2_CG_SEL(1.0, 0.0);                    // (the lobes' reach: 2 x at most ~0.55)
        if (CV2_STORM_V && !CV2_STORM_C) c.lobeB += max(2.0 * lobeA * lobeV, 0.0) * wV;   // (its noise is known already)
#endif
        c.tur    *= 1.0 - wS;
        c.bub     = mix(c.bub, bubS, wS);
        c.thk     = mix(c.thk, 4000.0, wS);
        // (The storm's height fraction counts from the base it is DRAWN on, c.hb above: 0 below the field's base, as the
        // cumulus' own (cv2LowA's z). cv2StormGeom's counts from the cumulonimbus type's base, which lies under the
        // field's over land by day: the rain between the two (issue_20261122_154502) carried a height fraction > 0, so
        // the march did not take it for rain alone -- fine steps and a full light march per rain sample.)
        // Below that base it is carried NEGATED: <= 0, rain alone to the march (CV2_RAIN_LIT), and the cloud body, which
        // hangs up to 2.2 baseAmp (440 m) below the unbumped base in its bumps, takes it back (abs, at its density below).
        // Zeroed there, the bumps that carry the rain floor's share (f.rain > 0) were lit as rain: no light march, the Sun
        // volume read at the sample -- the storm's base seen from outside on its sunward side turned bright cream.
        f.hf       = mix(f.hf, c.hb > 0.0 ? sg.hf : -sg.hf, wS);
        f.topH     = mix(f.topH, sg.top, wS);
        f.msBright = mix(cu ? f.msBright : 1.0, cv2.types[3].look.x, wS);
        f.ambient  = mix(cu ? f.ambient : 1.0, cv2.types[3].look.y, wS);
        // (f.deck is a WIDE sheet's: the shading takes the path to its top along a low Sun for cloud (cv2KeyOD). A storm's shield has an
        // edge, and its shadow is the Sun volume's; its share goes by the column, from the trunk's 0 to the anvil's 1 at one step of the
        // recording's map, down the whole wall: tens of km of cloud that is not there, a dark face with a straight edge turned
        // to the Sun (issue_20261230_135513). None of it for a storm; the underside's rolling, below, still knows the plate: deckU.)
        deckU      = mix(f.deck, sg.deck, wS);
        f.deck    *= 1.0 - wS;
        gCv2StormShare = wS * (1.0 - clamp(sg.deck, 0.0, 1.0));
    } else if (!cu) return f;
    float m0 = c.m0, hb = c.hb, baseAmp = c.baseAmp, lobeRef = c.lobeRef, bigL = c.bigL, deep = c.deep, lobeKL = c.lobeKL;
    float aBase = c.aBase, aRamp = c.aRamp, AshK = c.AshK, phK = c.phK, phP = c.phP, subPix = c.subPix, PhSub = c.PhSub;
    float sigK = c.sigK, billow = c.billow, erK = c.erK, erBase = c.erBase, wispE = c.wispE, rV = c.rV, fpFade = c.fpFade;
    float tur = c.tur;
    float mEnv = m0;   // the envelope, before the bubbles divide it (the core floor, below)
    {
        // Before the shape fetch, bounded as if the base bumps lifted this point all the way (the
        // gBase and the lobe damping only fall with height): the lobes add at most ~0.6 x 1.25 lobeK.
        float hbMax = hb + 2.2 * max(baseAmp, 0.0);
        float gB    = 0.3 * (1.0 - smoothstep(0.0, 350.0, hbMax));
        if (m0 - gB * gB / 0.3 + c.lobeB <= 0.0 && subPix <= 0.0) return f;
    }
    vec3 wd = cv2Drift(q.dirE);
    vec3 rS = cv2Drift(q.rSeaE);

    // The shape volume tiles, and a sphere slices it: wherever the local horizontal plane holds a short lattice
    // direction of the tile (an axis, a face or body diagonal), the slice repeats along it every 1-1.7 periods and
    // the puffs lie in rows of the same clouds (user snapshot 2026-10-04, 9.6 N 134.6 W: the equator always holds
    // the z axis, and there the drifted frame's x axis too). It is read in a rotation of the tile chosen by the CPU
    // at the observer, clear of such alignments (a pure function of position and time; a change of frame reshapes
    // the lobes, never where the clouds are). Tried: a per-sample warp breaking the lattice (Perlin or analytic)
    // flipped this function to ~220 registers (+5-9 ms); a cross-fade between two frames cost 0.7 ms while idle.
    // A change of frame cross-fades (2026-11-06, issue_20261105_202810 "Sudden shape change"): for ~90 frames a falling
    // share of the RAYS (shapeB[0].w; IGN of the invocation, a new offset each frame: a ray -- one invocation of the view
    // march -- sees one frame's field whole) take the old frame, and the history blends the two images. Picked per point,
    // a ray crossed a random mix of two fields: a foggy mush for the fade's length; a per-ray global set by the march put
    // it at 253 registers (the invocation id is a special register). (Each use selects its product, not the matrix: a
    // selected mat3 + anchors held across the reads put the march at 250 registers; the UBO operands need none.)
    bool  useB = cv2.shapeB[0].w > 0.0
              && fract(52.9829189 * fract(dot(vec2(CV2_RAY_ID), vec2(0.06711056, 0.00583715))) + 0.6180340 * cv2.frame.x)
                 < cv2.shapeB[0].w;
    vec3  vS  = rS + wd * max(lobeRef - hb, 0.0);
    vec3  rSA = useB ? mat3(cv2.shapeB[0].xyz, cv2.shapeB[1].xyz, cv2.shapeB[2].xyz) * vS
                     : mat3(cv2.shapeRotA[0].xyz, cv2.shapeRotA[1].xyz, cv2.shapeRotA[2].xyz) * vS;
#ifdef CV2_STORMVOL
    vec4  s   = vec4(0.75, 0.45, 0.45, 0.5);   // (a recorded storm alone: its own noise is in lobeV)
    if (wV < 0.999)
          s   = textureLod(cv2ShapeTex, (useB ? cv2.shapeB[3].xyz : cv2.anchorShapeA.xyz) + rSA * cv2.anchorShape.w,
                           cv2Lod(fpM, cv2.anchorShape.w));
#else
    vec4  s   = textureLod(cv2ShapeTex, (useB ? cv2.shapeB[3].xyz : cv2.anchorShapeA.xyz) + rSA * cv2.anchorShape.w,
                           cv2Lod(fpM, cv2.anchorShape.w));
#endif
    float lobes = (s.g * 0.6 + s.b * 0.25 + s.a * 0.15) - 0.47;
    // Deep convection's lobes are storm.x times larger: at the cumulus scale a 12 km storm was a
    // pile of small bubbles, a "mountain" rather than towers.
    float turL = 0.0;   // the turrets' share of the lobes (added after the base bumps: a cumulus base stays flat)
    if (bigL > 0.02 || tur > 0.02 || c.bub > 0.0) {
        // (x2 of the storm anchor -- an integer, so the tile stays in register: lobes of 5, 2.6 and 1.3 km at 12x.)
        // (The storm anchor carries the lobes' FLOW: anchorStormA rises along the observer's up, CPU side, as the
        // towers' own did up their columns: SatelliteSimCloudsV2.cpp.)
        // Turrets: the field read slower upward (cu3.y: columns taller than wide) and leaned downwind with the cells
        // (cu3.z x form.y; the cells are read upwind with height, cv2LowA's mp). A shift along the sample's own up and
        // east by its own height: no observer dependence, the anchored tile stays in register.
        vec3 rT = rSA;
        if (tur > 0.0 || c.bub > 0.0) {
            float hP    = max(hb, 0.0);
            vec3  eastT = vec3(-wd.y, wd.x, 0.0) * inversesqrt(max(dot(wd.xy, wd.xy), 1e-6));
            vec3 dT = eastT * (cv2.cu3.z * cv2.form.y * hP) - wd * (cv2.cu3.y * hP);
            rT += useB ? mat3(cv2.shapeB[0].xyz, cv2.shapeB[1].xyz, cv2.shapeB[2].xyz) * dT
                       : mat3(cv2.shapeRotA[0].xyz, cv2.shapeRotA[1].xyz, cv2.shapeRotA[2].xyz) * dT;
            // BUBBLE WARP ("Cumulus bubble warp", ciHu2.z, m; 2026-11-05): the bubbles are a union of true spheres, and from
            // below their faces and creases read as circles and polka dots (harness: gone with the bubbles off, kept with
            // the fine ones off). The read is displaced by the cumulus lobes already fetched (s: Worley G, B and the Perlin,
            // each ~+-0.1-0.2 about its mean), so each sphere becomes a lumpy blob. No fetch; the tile stays in register.
            rT += (vec3(s.g, s.b, s.a) - vec3(0.45, 0.45, 0.5)) * (4.0 * cv2.ciHu2.z);
        }
        vec4 s2 = textureLod(cv2ShapeTex, ((useB ? cv2.shapeB[4].xyz : cv2.anchorStormA.xyz) + rT * cv2.anchorStorm.w) * 2.0,
                             cv2Lod(fpM, cv2.anchorStorm.w * 2.0));
        // "Storm cumulus fine lobes" (cu.w): the cumulus-scale lobes stay ON the storm-scale ones, strongest on
        // their crowns (big lobes carrying small ones). With the storm-scale noise alone (storm.x, 12x at the user's
        // settings: 10 km lobes) deep convection was smooth, lobeless mounds and pillars.
        // Read at 2x the storm coordinates (period / 8, 16, 32 of the storm scale: 5, 2.6 and 1.3 km at 12x), the
        // lobes a few km across that a congestus mass is made of. Amplitude follows size (x2.5 on them): at the
        // cumulus lobes' strength a 5 km lobe moved the surface by a few hundred metres, i.e. not at all.
        // (Tried: the storm scale itself on thick cumulus, smooth blobs; a third fetch 4x finer, 219 registers.)
        float lobS = (s2.g * 0.6 + s2.b * 0.25 + s2.a * 0.15) - 0.47;
        // (Skewed: the positive excursions grow with cu3.w, so a few turrets stand well over the rest.)
        if (tur > 0.0) lobS += cv2.cu3.w * max(lobS, 0.0) * 1.5;
        // STORM BILLOW LOBES (storms2.x, 2026-11-12, issue_20261112_220642 "Storm shape": "flat vertical storm mountains,
        // where are the billows?"). On deep convection (the storm mass, a storm object's towers: deep -> 1) the cumulus-scale
        // lobes weigh "Storm billow lobes" (2) in place of cu.w (0.28 at the user's settings). At "Storm feature size" 30
        // (clamped to 16) x the 3.1 km period the storm-scale lobes here are 6.2 / 3.1 / 1.6 / 0.8 km: they make the towers'
        // mass, and with the cumulus' 0.8 / 0.4 / 0.2 km lobes at 0.28 nothing in between showed, a smooth ridge with only
        // the storm erosion's grain. (Harness knockouts at the shot: the lobes' 900 m lift raised to 2.5 km on deep, alone,
        // changed little; the thermal bubbles and the fine bubbles on deep, nothing visible; this term, cauliflower heads.)
        // Faded back to cu.w over footprints of 25-100 m (~25-100 km away at 1080p): there the 0.2-0.8 km lobes are a few
        // pixels, and a storm object's tower seen from 60 km turned to a perforated popcorn of sky-blue gaps. (The bounds
        // take the unfaded weight.)
        lobes = mix(lobes, 2.5 * lobS + mix(cv2.cu.w, cv2.storms2.x, deep * (1.0 - smoothstep(25.0, 100.0, fpM))) * lobes
                                      * (0.35 + 1.3 * clamp(lobS + 0.12, 0.0, 0.5)), bigL);
#ifdef CV2_STORMVOL
        // (The congestus storms: lumps of 1-2.5 km (s2.b), and the cumulus' own lobes on the big lumps' crowns and edges only,
        // and only near the top of their column (f.hf: a steep wall has its top far above it, a crown or a shoulder close): all over a
        // sunlit flank, down to the base, they were even crumbs. More carved than added: the reach.)
        if (CV2_STORM_M) {
            float lob2 = s2.b - 0.47, cgS = gCv2StormShare * CV2_CG_SEL(1.0, 0.0);
            lobes += cgS * (CV2_CG_LUMP * lob2 + (0.06 + CV2_CG_FINE * smoothstep(-0.05, 0.2, lobS + 0.5 * lob2) * smoothstep(0.35, 0.85, abs(f.hf))) * (s.g * 0.6 + s.b * 0.25 + s.a * 0.15 - 0.47) - 0.12);
            float over = max(lobes - 0.25, 0.0);
            lobes -= cgS * (over - over / (1.0 + 3.3 * over));   // (within the reach, 0.55)
        }
#endif
        turL  = tur * 2.5 * lobS;
#ifndef SKY_LITE
        // CUMULUS BUBBLES (cu5, 2026-11-04, the structure round of issue 20261104_181014): a cumulus is a cluster of thermal
        // bubbles, not one dome. The billow shape bake's R is the signed distance to a heavy-tailed union of spheres (radii
        // 0.08-0.9 of an eighth of the period: at the user's 1.9 km x 12 / 2, ~110 m to 1.3 km; cloud_v2_noise.comp
        // bubbleSdf), read here with the turrets (the same fetch, the same upward stretch and lean). The dome's margin is
        // DIVIDED by 1 + x and the bubbles added x times: the dome keeps the cloud where it was (the envelope: where, how
        // big, how high) while the bubbles, the turrets and the small lobes, all un-divided, now shape it at x + 1 times their
        // old weight against it -- stacked sub-cells of different sizes and heights, heads wider than their stems, creases
        // and concavities between them, masses splitting into fragments. (Added to the dome undivided, the bubbles had to
        // out-steepen it, and their smooth faces swallowed the lobes: sausages, 2026-11-04.) Faded out by a footprint of
        // ~1 km (the far field keeps its dome). Rides on the turret fetch, gated on its own (c.bub): "Cumulus turrets" 0 keeps them.
        if (c.bub > 0.0) {
            float gB  = c.bub * cv2.cu5.x * (1.0 - smoothstep(150.0, 1000.0, fpM));
            // BUBBLE HIERARCHY (shape2, 2026-11-05; clouds.md "Bubble hierarchy"). (a) Base flatness (cu5.w, fract): the
            // bubbles' share fades toward the base, so a dense field stands on ONE flat-ish base (the dome's) with distinct
            // towers over it, not a sheet draped over bubble-shaped bumps.
            gB *= 1.0 - fract(cv2.cu5.w) * (1.0 - smoothstep(0.0, max(0.4 * c.thk, 150.0), hb));
            float sdB = 1.2 * (s2.r - 0.5);   // the big bubbles' signed distance (eighth-periods of this read)
            // (b) Lobes on lobes (cu5.z): the same bubble volume read 4x finer (bubbles ~30-330 m) shapes a shell of
            // +-shF around the big bubbles' surface, sd = clamp(sdF, sdB - shF, sdB + shF): deep inside / far outside the
            // big bubble nothing changes, at its surface the fine bubbles carve and add (cauliflower on the cauliflower).
            // The fine distance is x3 its geometric value (0.9 = 3 x 1.2 / 4): at its true scale it moved a surface by tens
            // of metres and the views did not change (harness A/B, 2026-11-05).
            // (c) Size follows the cloud (cu5.w, floor / 1000): on a small cloud the big bubbles are bigger than the cloud (it was ONE
            // smooth oval slice of one sphere); their distance is scaled toward 0 by the cloud's thickness, and a small
            // cloud is built of the fine bubbles alone, a big one of big bubbles carrying the fine ones.
            float shF = 0.45 * cv2.cu5.z * (1.0 - smoothstep(80.0, 400.0, fpM)) * (1.0 - deep);
#ifndef CV2_NO_FINE_BUBBLES
            if (shF > 0.0) {
                float sdF = 0.9 * cv2.cu5.z * (textureLod(cv2ShapeTex, ((useB ? cv2.shapeB[4].xyz : cv2.anchorStormA.xyz) + rT * cv2.anchorStorm.w) * 8.0
                                              + vec3(0.41, 0.17, 0.73), cv2Lod(fpM, cv2.anchorStorm.w * 8.0)).r - 0.5);
                sdB *= mix(1.0, smoothstep(250.0, 1800.0, c.thk), floor(cv2.cu5.w) * 0.001);
                sdB  = min(max(sdF, sdB - shF), sdB + shF);
            }
#endif
            m0 = (m0 + gB * sdB * (2.0 * cv2.cu5.y)) / (1.0 + gB);
        }
#endif
#ifndef SKY_LITE
        // STORM BUBBLES (storm3, 2026-11-05): a tower is the same thermal-bubble cumulus at storm scale (ref
        // cb_lightning_layers: cauliflower towers): the bubbles above, from the same fetch, on the storm margin
        // (wispE < 0: cv2FieldLow's storm block), and the turrets' skew on its lobes (a few crowns standing proud).
        // (They carve, and bulge at most 0.1 margin units (~400 m) past the storm's surface: added freely as on a cumulus,
        // a tower's margin, kilometres deep in metres / 4000, let them stand as detached blobs up to ~2 km out, a debris of
        // puffs round every tower and along the anvil's edge.)
        if (wispE < 0.0) {
            float gS = -wispE * cv2.cu5.x;
            m0 = min((m0 + gS * (s2.r - 0.5) * (2.4 * cv2.cu5.y)) / (1.0 + gS), m0 + 0.1);
            lobes += bigL * 3.75 * cv2.cu3.w * max(lobS, 0.0) * -wispE;
        }
#endif
        s = mix(s, s2, deep);
    }
#ifdef CV2_STORMVOL
    lobes = mix(lobes, lobeV, wV);
#endif
    // Inverted Worley at 4/8/16 cells (G: 1.75 km, 875 m, 440 m lobes for the 7 km period) and
    // 8/16/32 (B), with a little Perlin (A) so the lobes are not all spheres. ~zero mean.
    float hbE   = hb + baseAmp * lobes * 4.0;          // height above the bumped base
#ifndef SKY_LITE
    // (Natural bases: raised by 0 .. 1.5 |baseAmp|. Both noises in standard deviations: the ~700 m waves, and lumps of 100-400 m
    // that stand only where the waves are high -- a third of a base stays on its level, and the sizes are uneven.)
    float nzP = 0.0;
    if (baseAmp < 0.0) {
        nzP = clamp((s.a - 0.5) * 16.0, -2.0, 2.0);
        float nzB = clamp((s.b - 0.47) * 8.0, -2.0, 2.0);
        float nzU = 0.2 + 0.45 * nzP + 0.25 * nzB * smoothstep(-1.0, 1.0, nzP);   // (0.5: round pouches under broken decks)
        // (A deck's underside rolls with the waves alone: with the Worley lumps it hung in round pouches, a mammatus sky.)
        nzU = mix(nzU, 0.4 + 0.45 * nzP + 0.1 * nzB, clamp(deckU, 0.0, 1.0));
        hbE = hb + baseAmp * clamp(nzU, 0.0, 1.5);
    }
#endif
    if (hbE <= 0.0 && subPix <= 0.0) return f;
    // (Over 80 m, 2026-11-08, issue_20261108_135011 shots 3-4 "pie-crust ends ... convex downwards bottom": over 350 m the
    // extra strength curled every cumulus' underside up toward its edge; a cumulus base is flat to a crisp edge.)
    float gBase = 0.3 * (1.0 - smoothstep(0.0, 80.0, hbE));
    // Lobes are strong on convective types, gentler on decks, and damped near the base (cumulus
    // bases are flat: they are the condensation level, not a surface the turbulence shapes).
    // Convective lobes grow up the cloud (a cauliflower head over a smoother stem).
    // (With the profile, faded in from the cell's edge: at 2.5x the lobes alone grew cloud in the
    // clear gaps between cells.)
    // "Base flatness" (high2.w): how little of the lobes survives at the base (0.3 of them at 0; at
    // the default 0.8, 0.1 — the lobes are 2.5x on convection, and the bases read as mammatus).
    float A     = lobeKL * mix(aBase, 1.0, smoothstep(0.0, aRamp, hbE));
    float m     = m0 + (A + AshK) * lobes * 2.0 + turL * mix(0.3, 1.0, smoothstep(0.0, aRamp, hbE)) - gBase * gBase / 0.3;
#ifndef SKY_LITE
    if (lobeRef < 0.0) m -= lobeRef * A * 2.0 * max(-lobes, 0.0);   // (storm3: an anvil plate's lobes only bulge)
#endif
#ifndef SKY_LITE
    // CUMULUS CORE ("Cumulus core", ciHu2.y; 2026-11-05, issue 20261105_084815's follow-up: "keep turrets contained a bit so
    // that they don't entirely tear up clouds into tiny pieces. We still need some big continuous clouds"). The bubbles divide
    // the envelope's margin by 1 + x and the turrets and lobes are signed: together, deep inside a big mass, they cut it through
    // into a field of fragments. Toward the envelope's interior the margin blends toward max(m, envelope): the carving gets
    // shallower with depth, so the surface keeps the bubbles' shape (the blend is 0 at the envelope's skin) but a cut cannot
    // reach through a big mass. (A hard floor, max(m, envelope - D), bared the envelope's smooth inner shell wherever the
    // bubbles cut past D: paper cut-outs and gumdrops, harness 2026-11-05.) The positive side (towers) is untouched; cumulus
    // only (deep convection keeps its own surface).
    // (Its floor lumpy like the skin: a wide cut bared a smooth piece of the envelope, a white lens or a saucer beside a tower; issue_20261230_140141.)
    if (CV2_STORM_M) m = max(m, 1.5 * (mEnv - 0.18 + 0.45 * (s.g * 0.6 + s.b * 0.25 + s.a * 0.15 - 0.47)) - 4.0 * (1.0 - gCv2StormShare * CV2_CG_SEL(1.0, 0.0)));   // (no carving goes deeper than ~700 m: none through a tower)
    if (cv2.ciHu2.y > 0.0) m = mix(m, max(m, mEnv), min(cv2.ciHu2.y, 1.0) * (1.0 - (CV2_STORM_M ? max(deep, gCv2StormShare * CV2_CG_SEL(1.0, 0.0)) : deep)) * smoothstep(0.0, 0.25, mEnv));
#endif
    float Ph    = clamp(m * phK + phP, 0.0, 1.0) * smoothstep(0.0, 60.0, hbE);
    Ph = mix(Ph, PhSub, subPix);
    if (Ph <= 0.0) return f;

    // Inside, a little of the macro noise for density variation (the surface is the margin).
    float d = Ph * mix(0.75, 1.0, s.r);
#ifndef SKY_LITE
    // (storm3) An anvil plate's ice combed into fibres (cv2AnvilFibre), inside the cloud only (one fetch where the plate
    // has density, not over the band its surface may reach): toward its skin (Ph small) the fibres open into wisps.
    if (lobeRef < 0.0) {
        d *= mix(1.0, cv2AnvilFibre(wd, q.h, fpM, 1.0 - Ph, smoothstep(0.5, 0.95, sg.cap)), -lobeRef);
        if (d <= 0.0) return f;
    }
#endif

    if (detailAmt >= 0.0) {
        float df = 0.45;   // the detail's mean (inverted-Worley fBm), when it is not fetched
        float dL = 0.0;    // its coarse octaves (138-17 m) about the mean: the lumps (shreds, below)
#ifdef CV2_DETAIL_BINDING
        if (detailAmt > 0.0 && wV < 0.999) {
            vec3  dist = (vec3(s.a, s.g, s.b) - vec3(0.5, 0.45, 0.45)) * 0.35;
            // (Not at deep ~ 1, a storm's own surface: only the storm-scale detail is used there.)
            vec4  dn   = (deep < 0.99) ? textureLod(cv2DetailTex, cv2.anchorDetail.xyz + rS * cv2.anchorDetail.w + dist,
                                                    cv2Lod(fpM, cv2.anchorDetail.w)) : vec4(0.45);
            if (deep > 0.02) {
                vec4 dn2 = textureLod(cv2DetailTex,
                                      cv2.anchorStormDetail.xyz + rS * cv2.anchorStormDetail.w + dist,
                                      cv2Lod(fpM, cv2.anchorStormDetail.w));
                dn = mix(dn, dn2, deep);
            }
            // Mostly the coarse octave: the fine one (~125 m cells) made every dense cumulus
            // surface a uniform popcorn grain.
            // Faded with distance TOWARD THE MEAN (the value used where it is not fetched), at full
            // strength. It used to fade the erosion itself toward none, then switch to the mean at
            // full strength where detailAmt reached 0: a band of uneroded, denser cloud just inside
            // that distance, seen from above as a ring (~220 km out, 143 km up).
            float fS = clamp(0.25 - 0.35 * cv2.tune.y * rV + 0.35 * (1.0 - smoothstep(8.0, 80.0, fpM)), 0.0, 0.7);   // the fine octave's share, by region; more of it up close
            df = mix(0.45, dn.r * (1.0 - fS) + dn.g * fS, detailAmt);
            dL = (dn.r - 0.45) * detailAmt;
        }
#endif
        df = mix(df, detV, wV);
        float wz     = cv2.cu2.y * max(wispE, smoothstep(0.45, 0.62, s.a) * (1.0 - 0.6 * billow));
        float erode  = min(mix(df, 1.0 - df, billow) * erK * (1.0 + 0.7 * wz), 0.92);
        // Erosion shapes the SURFACE. Deep inside (d high) only form.z of it applies: at full
        // strength it punched holes through the interior, and from inside a cloud the sky showed.
        erode *= mix(1.0, cv2.form.z, smoothstep(0.35, 0.85, d));
        // A cumulus base is the condensation level: flat. The base erosion ("bite the lumps") dimpled
        // every underside, and a field seen from below read as mammatus (user snap 1, pass 13; the
        // pass-11 shape too). "Base flatness" keeps 1 - 0.7 x it of the erosion in the lowest ~400 m.
        erode *= mix(erBase, 1.0, smoothstep(0.0, 400.0, hbE));
#ifndef SKY_LITE
        // CUMULUS SHREDS ("Cumulus shreds", hurrlook.y; 2026-12-29, c13): a small or dissolving cloud is torn. The bubbles
        // stand outside their cell's dome as single spheres, and with "Erosion detail" at 0.16 nothing bit them: every puff
        // was a smooth egg. Where the cell is weak (wispE) the erosion is the lumps of 340-17 m (the shape volume's B and the
        // detail's coarse octaves, half each) at full contrast, inside included: fragments with holes and tails. The density is
        // raised first, so the cover stays about as it was. (The detail's bite with its fine octave, at the same contrast, drew
        // confetti: a cloud became specks of 20-40 m.) Gone by a 600 m footprint.
        float rag  = min(cv2.hurrlook.y, 1.0) * max(wispE, 0.0) * (1.0 - smoothstep(100.0, 600.0, fpM));
        float nL   = 0.5 * (s.b - 0.47) + 0.5 * dL;
        d     = min(d * (1.0 + 0.8 * rag), 1.0);
        erode = mix(erode, clamp(0.28 - 3.2 * nL, 0.0, 0.85), rag);
#endif
        d = clamp((d - erode) / max(1.0 - erode, 1e-3), 0.0, 1.0);
        if (d <= 0.0) return f;
    }

    // Edge sharpness (the reference's noiseEdgeHardness): real cumulus surfaces are abrupt, but a
    // remapped noise ramps in over hundreds of metres and reads as fog. Applied AFTER erosion, so
    // the eroded lumps are what gets sharpened, and clamped so the interior saturates.
    // Relaxed toward 1 as the footprint grows: a surface a pixel cannot resolve should not be a
    // hard cut-out edge (orbit views read as paper cut-outs otherwise).
    // ... and tightened as it shrinks below ~80 m (x3 by 8 m; x4 cost another 0.2 of tstab's walk score at shot 5): the margin's slope across a weak cell's edge is gentle, so
    // its density ramps in over ~100 m whatever the sharpness — sub-pixel from afar, but a cloud a kilometre or two
    // from the eye was an out-of-focus blob (issue 20261012_235712: "muddy", "no fine detail").
    d = min(d * mix(cv2.extra.x * (1.0 + 2.0 * (1.0 - smoothstep(8.0, 80.0, fpM))), 1.0,
                    max(smoothstep(150.0, 1500.0, fpM), max(0.8 * cv2.cu2.y, 0.45 * min(cv2.hurrlook.y, 1.0)) * wispE)), 1.0);   // (shreds: thin, translucent tails)

    // (+ the rain floor above, if any: its share of the extinction is rain.)
    float sigR = f.sigma;
    // "Cumulus body" (cu4.x): cloud water grows adiabatically with height over the base (LWC ~ hb, extinction ~ LWC^2/3):
    // a 1.2 km cumulus is tau ~100 (30-60 with entrainment), where the old profile gave its bases 13-19 toward the Sun
    // (cloud-bottoms, 2026-11-04). Optically thick, a lobe shadows the next and the creases go dark. Not on a storm's
    // own surface (deep). (Here, not in cv2LowA's sigK: there it put the march at 248 registers.)
    f.sigma    = d * sigK * (1.0 + cv2.cu4.x * 2.0 * (1.0 - deep) * pow(max(hb, 0.0) * 0.001, 0.6667)) + sigR;
#ifndef SKY_LITE
    // (Natural bases: a cloud's water is patchy, lognormal over 200-800 m; its thin places let the light through to the base.)
    // Its spread follows the relief's strength (0.8 at 250 m); the mean is kept, and a footprint that cannot see it gets none.
    if (baseAmp < 0.0) {
        float nzV = min(baseAmp * (-0.8 / 250.0), 1.0) * (1.0 - smoothstep(200.0, 1000.0, fpM));
        f.sigma *= exp(nzV * (0.8 * clamp((s.g - 0.45) * 7.0, -2.0, 2.0) + 0.6 * nzP - 0.5 * nzV));
    }
#endif
    f.rain     = sigR / max(f.sigma, 1e-9);
    f.hf       = abs(f.hf);   // (a storm's body below its drawn base: the height fraction carried negated, above)
    // (A recorded storm's lobes hang below its column's own base too, where that fraction is 0: with any share of rain, however little,
    // they counted as rain alone and lost their light march: a dark base cut off along the circle where the rain ends.)
    if (gCv2StormShare > 0.0) f.hf = max(f.hf, 1e-3);
    // "Lobe occlusion" (mid3.z): the sky light by where the sample sits in the lobe noise: the creases between
    // lobes (low) see a narrow cone of sky, the tips (high) most of it; mean ~1. The probe 250 m up and the depth
    // under the column's top cannot tell a crease from a tip.
    // The creases dim the DIFFUSE sunlight as well (the multiple-scattering term; never brightened): occluding the sky
    // light alone left the creases in the Sun's colour and the lobes in the sky's, a two-colour noise pattern on the
    // underside of an overcast at a low Sun (issue 20261012_235159).
    float occL = 1.0 - cv2.mid3.z * clamp(-4.0 * lobes, -0.6, 1.0) * fpFade;
    f.ambient  *= occL;
    // (Toward the base only: on a sunlit top the creases went dirty grey, and the direct light there is not diffuse.)
    f.msBright *= mix(min(occL, 1.0), 1.0, f.hf);
    return f;
}

#ifdef CV2_MORPH_BINDING
// ── Review 18: the FAR CLOUD LAYER's column (cloud_v2_far.comp) ──────────────────────────────────────
// The low layer as cv2FieldLow places it, as a 2D column (review 19: the same blend of the cells and the imagery,
// at this footprint; kept in step BY HAND): its strength e (0 at the edge .. 1 well inside), the share of the
// pixel the unresolved cells cover (frac, cv2FieldLow's presFar), the type's extinction, base and top.
#ifdef CV2_FAR_MARGIN   // (a phone's cloud map, phone_cloud_map.comp: the margin itself, for its own edge)
struct CV2Far { float e; float eRaw; float frac; float sigma; float base; float top; float msBright; float strat; float deep; float covE; float margin; float thick; float conv; float heap; float open; };
bool gCv2FarOwn = false;   // the coarse levels: the far layer's own edge and share (open: that share, not clamped)
#else
struct CV2Far { float e; float eRaw; float frac; float sigma; float base; float top; float msBright; float strat; float deep; float covE; };
#endif
CV2Far cv2FarColumn(CV2Pos q, float fpM)
{
    CV2Far r;
    r.e = 0.0; r.eRaw = -1.0; r.frac = 0.0; r.sigma = 0.0; r.base = 0.0; r.top = 0.0; r.msBright = 1.0; r.strat = 0.0; r.deep = 0.0; r.covE = 0.0;
#ifdef CV2_FAR_MARGIN
    r.margin = -4.0; r.thick = 0.0; r.conv = 0.0; r.heap = 0.0; r.open = -6.0;
#endif
    vec3  wd    = cv2Drift(q.dirE);
    vec3  sP    = cv2Drift(q.seaProjE);
    vec3  flowD = cv2FlowDisp(wd, vec3(0.0));   // as cv2Field evaluates it for every layer (gCv2FlowD)
    vec3  wdF   = cv2FlowWeatherDir(wd, flowD);
    float covSpan = max(cv2.cover.y - cv2.cover.x, 1e-3);
    float wCoarse = textureLod(cv2WeatherTex, wdF, CV2_WX_LOD(2.0)).r * cv2.look.x;
    if (wCoarse < cv2.cover.x * 0.25) return r;
    vec3  mp  = sP;
    vec3  mpF = mp + flowD;
    vec4  cl  = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w, cv2Lod(fpM, cv2.anchorCluster.w));
    vec3  cellUV = cv2CellUV(mp);
    vec4  ce  = textureLod(cv2MesoTex, cellUV, cv2Lod(fpM, cv2.anchorCell.w));
    vec3  warp = (vec3(ce.a, cl.a, 0.5 * (ce.a + cl.a)) - 0.5) * cv2.extra.y;
    vec4  w    = cv2WeatherSmooth(wdF + warp);
    float cov  = clamp((w.r * cv2.look.x - cv2.cover.x) / covSpan, 0.0, 1.0);
    float covF = clamp((wCoarse - cv2.cover.x) / covSpan, 0.0, 1.0);
    if (cov <= 0.0 && covF <= 0.0) return r;
    CV2Type ty = cv2TypeAt(w.g);
    float strat = 1.0 - ty.look.z;
    float covT  = max(cov, 0.5 * covF);
    float lodCell = cv2Lod(fpM, cv2.anchorCell.w);
    float rimAmt  = 0.25 * (1.0 - smoothstep(0.5, 2.5, lodCell));
    float field = mix(0.5 + rimAmt * (cl.b - 0.5) + 0.125 + 0.3 * (ce.a - 0.5) + 0.2 * ce.g,
                      0.15 + 0.85 * sqrt(ce.g) * mix(0.6, 1.0, cl.r), ty.look.z);
    float fcF   = 0.15 + 0.85 * sqrt(ce.g) * mix(0.6, 1.0, cl.r);
    float fpF   = fpM * 2.0 * cv2.morph.w;   // the march's placement filter (2^-"Far-field sharpness" x 2)
    vec4  cl4   = textureLod(cv2MesoTex, (cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w) * 4.0
                             + vec3(0.37, 0.61, 0.13), cv2Lod(fpF, cv2.anchorCluster.w * 4.0));
    vec4  cl16  = textureLod(cv2MesoTex, (cv2.anchorCluster.xyz + mpF * cv2.anchorCluster.w) * 16.0
                             + vec3(0.71, 0.23, 0.47), cv2Lod(fpF, cv2.anchorCluster.w * 16.0));
    float fz    = ((cl.a - 0.5) * 0.5 + (cl4.a - 0.5) * 0.3 + (cl16.a - 0.5) * 0.2) / 0.035;
    float seaM  = 1.0 - smoothstep(5.0, 120.0, w.a * 8000.0);
    float zMs   = mix(fz, cv2MorphZ(wd, mpF, fpF, strat, seaM, cl.r), cv2.morph.x);
    // (Clustering as cv2LowA, 2026-12-29.)
    float clK   = cv2ClumpK(covT), clZ = cv2ClumpZ(cl.a, cl4.a, cl16.a);
    field += 0.3 * cv2.morph.y * clamp(zMs, -2.5, 2.5) + cv2Clump(fcF, clK, clZ) * ty.look.z;
    float thr   = 1.0 - covT - cv2.farTune.y + cv2ZeroCoverLift(covT);   // review 24: "Far cloud layer coverage bias"
    float sigU = mix(0.03, 0.03 + 0.2 * smoothstep(0.0, 3.0, lodCell), ty.look.z) * max(cv2.farTune.w, 0.05);
    // WHERE THE MARCH DRAWS CLOUD (issue 20261021_173412). The march does not draw cloud wherever the field passes the
    // coverage threshold: a column is cloud where its density at the cloud's widest point survives the EROSION. That
    // density is the convective profile's margin (e capped by the cell, less the profile's narrowest requirement
    // reqMin), steepened about the erosion level (phK / phP), or for cells below the pixel the sub-pixel share
    // (presFar), x the macro noise's mean (0.875); the mean erosion takes "Detail" (look.z) x the type's strength. At the
    // shipped "Detail" 0.77 that moves the edge well inside the field's: the layer had ~2x the march's cloud from
    // 1000-2000 km (frames 72% against 45% at bias 0; at the review-24 bias +0.12, 90%, r 0.59), and with "Detail" 0
    // the march covers far MORE than the field (94%). So the edge here is found the way cv2FieldLow draws it: the
    // smallest margin xe = field - thr at which that eroded density is positive (bisection on the same terms). Kept in
    // step with cv2FieldLow BY HAND (small-cumulus lift, eS / capS, reqMin, flatK, convW, phK / phP, subPix / presFar,
    // erosion with billow at the cloud's middle and the edge wisps; the lobes average out).
    float xe0  = field - thr;
    float xeMin = 0.0;
    float eLift;
    {
        float thr0   = 1.0 - covT + cv2ZeroCoverLift(covT);
        float deepE  = smoothstep(0.45, 0.85, w.g);
        float cellsC = cv2MesoSmoothG(cellUV, max(lodCell, 2.0));
        float cellsB = deepE > 0.02
                     ? mix(cellsC, cv2MesoSmoothG(cellUV, max(lodCell, 4.0)), deepE)
                     : cellsC;
        float fieldB = 0.15 + 0.85 * sqrt(min(cellsB * 1.8, 1.0)) * mix(0.6, 1.0, cl.r) + 0.08 * clamp(fz, -2.5, 2.5);
        fieldB += cv2Clump(fieldB, clK, clZ) * ty.look.z;
        float eB     = clamp((fieldB - thr0) / 0.55, 0.0, 1.0);
        float reqMin = 0.2 * smoothstep(0.1, 0.6, eB);
        float capS   = 0.3 + 0.7 * mix(ce.g, min(cellsC * 1.8, 1.0), deepE);
        float lowCov = max(1.0 - smoothstep(0.25, 0.65, covT), cv2.cu4.z * smoothstep(0.02, 0.2, w.b)) * cv2.cu.y
                       * smoothstep(0.1, 0.5, ty.look.z);
        float flatK  = ty.alt.z * (1.0 - lowCov);
        float convW  = mix(ty.look.z, 1.0, lowCov) * (1.0 - flatK);
#ifdef CV2_FAR_MARGIN
        float subPix = gCv2FarOwn ? smoothstep(1.0, 3.0, lodCell) * ty.look.z : 0.0;   // (the fine levels: one edge, phone_cloud_map.glsl gives a pixel its share)
#else
        float subPix = smoothstep(1.0, 3.0, lodCell) * ty.look.z;
#endif
        float tE     = cv2.tune.x;
        float tP     = cv2.tune.x * (1.0 - smoothstep(0.0, 3.0, lodCell));
        float sigM   = 0.03 + 0.2 * smoothstep(0.0, 3.0, lodCell);           // the march's own presFar spread
        float rVE    = clamp((cl4.a - 0.5) * 9.0, -1.0, 1.0);
        float billE  = ty.shape.z * (1.0 - 0.7 * deepE);
        float erK    = ty.shape.y * cv2.look.z * mix(1.0, cv2.storm.y, deepE) * max(1.0 - 0.6 * cv2.tune.y * rVE, 0.1);
        float lo = -0.6, hi = 0.6;
        [[dont_unroll]] for (int it = 0; it < 10; ++it) {
            float x   = 0.5 * (lo + hi);
            float eM  = clamp(max(x, min(x + tE, tE + 0.6667 * x)) / 0.55, 0.0, 1.0);
            float eS  = min(eM, capS);
            float m   = mix(eS - reqMin, eM, flatK);
            float phK = cv2.form.w / mix(1.0, clamp(eS, 0.3, 1.0), convW);
            float phP = 0.5 * erK * (1.0 - phK / cv2.form.w);
            float Ph  = clamp(m * phK + phP, 0.0, 1.0);
            float pS  = clamp(0.5 + (x + tP) / (2.5 * sigM), 0.0, 1.0) * 0.8;
            float d   = mix(Ph, pS, subPix) * 0.875;
            float wz  = max(cv2.cu2.y * (1.0 - smoothstep(0.05, 0.3, eM)) * (1.0 - deepE), cv2.cu2.y * 0.2 * (1.0 - 0.6 * billE));
            float er  = min(mix(0.45, 0.55, billE) * erK * (1.0 + 0.7 * wz), 0.92) * mix(1.0, cv2.form.z, smoothstep(0.35, 0.85, d));
            if (d > er && d > 0.0) hi = x; else lo = x;
        }
#ifdef CV2_FAR_MARGIN
        // For a phone's map (phone_cloud_map.comp): how far the column's widest point lies inside the edge the march draws (in e's
        // units, without the far layer's coverage bias), and the cloud's height there as cv2LowA has it.
        {
            float x  = field - thr0, eG = max(x, min(x + tE, tE + 0.6667 * x)) / 0.55, hG = max(0.2 - abs(eG - capS), 0.0) / 0.2;
            float eC = clamp(eG, 0.0, 1.0), cH = mix(ce.g, min(cellsC * 1.8, 1.0), deepE);
            cH = mix(cH, 0.15 + 0.85 * smoothstep(0.05, 0.45, cH), cv2.ciHu2.w);
            float hVar = 1.0 + cv2.cu.x * (0.5 * clamp((cl16.a - 0.5) * 9.0, -1.0, 1.0) + 0.9 * (cH - 0.55) * (1.0 - deepE))
                       + cv2.shade.z * (1.8 * smoothstep(-1.0, 1.0, clamp((ce.a - 0.5) * 6.0, -1.0, 1.0) + 0.8 * (cH - 0.55)) - 1.0);
            r.margin = mix(min(eG, capS) - hG * hG * 0.05, min(eG, 1.0), flatK) - max(hi, 0.0) / 0.55 - cv2.cloudflip.z * cv2ZeroCoverLift(covT);
            r.thick  = min(max(cv2.flow.w, 0.05) * clamp(max(pow(eB, 0.83), 0.6 * pow(eC, 0.83)) * max(hVar, 0.3), mix(0.25, 0.12, cv2.cu.x), 1.7), 1.0);
            r.thick  = mix(r.thick, clamp(0.75 + 0.3 * clamp((ce.a - 0.5) * 3.0 + (cl.b - 0.5) * rimAmt * 4.0, -1.0, 1.0), 0.4, 1.0), flatK);
            r.conv   = 1.0 - flatK;
            r.heap   = cv2.pucks.x * (1.0 - deepE) * (1.0 - flatK) * smoothstep(0.1, 0.5, max(ty.look.z, lowCov));   // (x 1 - the height's share: cv2LowA's shK)
        }
#endif
        xeMin = hi;
        eLift = max(xe0, min(xe0 + tE, tE + 0.6667 * xe0));
    }
    r.eRaw  = eLift / 0.55;
    r.e     = clamp(r.eRaw, 0.0, 1.0);
    // The share of the pixel: the march's eroded density grows from its edge over ~half the cells' spread (1.25 sigU);
    // while the cells resolve, its 3D lobes (zero mean, ~+-0.05 field units) move the edge both ways (lobeW).
    float lobeW = 0.1 * (1.0 - smoothstep(1.0, 3.0, lodCell));
    r.frac  = clamp((xe0 - xeMin + 0.5 * lobeW) / (1.25 * sigU + lobeW), 0.0, 1.0);
#ifdef CV2_FAR_MARGIN
    r.open  = clamp((xe0 - xeMin + 0.5 * lobeW) / (1.25 * sigU + lobeW), -6.0, 6.0);
#endif
    r.covE  = covT;
    float tropo  = cv2Tropo(wd);
    float lift   = cv2Ground(q.dirE) * mix(0.6, 0.9, ty.look.z);
    float topMax = ty.alt.x + (ty.alt.y - ty.alt.x) * tropo + w.b * strat * 3500.0;
    vec2  bSh    = cv2BaseShift(ty, cl.a, w, cov, covF, cv2Ground(q.dirE), q.dirE);   // as cv2LowA (vertical, 2026-11-05)
    r.top   = topMax + lift + cv2BaseTopShift(bSh);
    vec2  natL = vec2(0.0);
#ifndef SKY_LITE
    natL    = CV2_NATB * (1.0 - cv2.column.y * smoothstep(0.7, 0.95, w.g)) * cv2NatLevel(ty.look.z, ce.a, w.b);
    r.top  += natL.x;
#endif
    r.base  = clamp(ty.alt.x + lift + bSh.x + bSh.y + natL.x - natL.y, lift + 150.0, max(r.top - 400.0, lift + 150.0));
    r.sigma = ty.shape.x * cv2.look.y;
    r.msBright = ty.look.x;
    r.strat = strat;
    r.deep  = smoothstep(0.45, 0.85, w.g);
    // (The storm share, as cv2LowA: one mass, full cover and strength, up to the CDO's cap at 0.8 of the span. weather-v2.)
    float sK = cv2.column.y * smoothstep(0.7, 0.95, w.g);
    if (sK > 0.0) {
        float lidS = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * tropo - 250.0;
        r.top   = mix(r.top, max(r.top, r.base + min(0.8 * cv2.stormsB.x * (1.0 / 0.85), 1.0) * (lidS - r.base)), sK);   // ("Storm tower height")
        r.e     = mix(r.e, 1.0, sK);
        r.eRaw  = mix(r.eRaw, max(r.eRaw, 1.0), sK);
        r.frac  = mix(r.frac, 1.0, sK);
        r.covE  = mix(r.covE, 1.0, sK);
        r.sigma = mix(r.sigma, cv2.types[3].shape.x * cv2.look.y, sK);
        r.msBright = mix(r.msBright, cv2.types[3].look.x, sK);
        r.strat = mix(r.strat, 0.0, sK);
        r.deep  = max(r.deep, sK);
    }
    return r;
}
#endif

#endif // SATLIGHTSIM_CLOUDS_V2_LOW_GLSL
