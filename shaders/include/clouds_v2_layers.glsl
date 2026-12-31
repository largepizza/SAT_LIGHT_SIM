#ifndef SATLIGHTSIM_CLOUDS_V2_LAYERS_GLSL
#define SATLIGHTSIM_CLOUDS_V2_LAYERS_GLSL
// ── The mid-level layer: altocumulus / altostratus (2.8-7 km) ────────────────────────────────────
// A second, independent field above the low system, so clouds overlap in altitude and cover: the
// low field alone put every cloud on the same flat base. Present only where the map has cloud (the
// map's brightness is the column's total) and a mid-level "moisture regime" (the cluster field's
// Perlin channel, 8-64 km) says so. Altocumulus — rounded cloudlets from the shape volume's 3D
// Worley octaves (220-875 m) in a thin lens-shaped sheet — where the low cloud is broken;
// altostratus — a smooth translucent sheet the sun shows through — where it is stratiform.
const float kCv2MidWanderM = 450.0;
float cv2MidSigma(CV2Pos q, float fpM, out float hfMid, out float topMid, out float deckMid)
{
    hfMid = 0.0; topMid = 0.0; deckMid = 0.0;
    // Mid-level wisps (vert2.x, 2026-11-05) reach down to 1.35 km over the ground.
    float hLoM = cv2.vert2.x > 0.0 ? 1350.0 : 2800.0;
    if (q.h < hLoM || q.h > 12000.0) return 0.0;
    float gl  = cv2Ground(q.dirE) * 0.8;                                  // follows the terrain
#ifdef CV2_ORO
    float liftO = clamp(gCv2Oro.x, -1200.0, 1600.0);                     // the lee wave's lift (orographic clouds)
#else
    const float liftO = 0.0;
#endif
    if (q.h < hLoM + gl || q.h > 5900.0 + gl + 1300.0 * max(cv2.mid2.y, 1.0) + 0.5 * max(liftO, 0.0)) return 0.0;
    vec3  wF  = cv2FlowWeatherDirAt(q);                                 // the low cloud's (flowed) map
    vec4  w   = textureLod(cv2WeatherTex, wF, CV2_WX_LOD(max(1.0, gCv2WxLod)));                     // mid decks are broad
    float cov = clamp((w.r * cv2.look.x - cv2.cover.x) / max(cv2.cover.y - cv2.cover.x, 1e-3), 0.0, 1.0);
    // (The spread below can place mid cloud where the local low coverage is 0, so no early out on cov
    // alone when it is on.)
    if (cov <= 0.0 && cv2.flow.y <= 0.0) return 0.0;
    vec4  cl  = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w,
                           cv2Lod(fpM, cv2.anchorCluster.w));
    // Fades in with the coverage: the source map is a JPEG, and in clear areas its 8x8 blocks
    // (~40 km) sit just above or below the clear threshold. A full altostratus sheet wherever the
    // coverage was above 0 drew those blocks as straight-edged translucent rectangles.
    // Layer spread (cv2.flow.y): mid-level cloud keys on the weather over ~80 km (mip 4), not only the
    // low cloud under it, and thins over a low overcast. It used to appear only where (and wherever)
    // the low coverage was high: every layer stacked on the same spot.
    float covW   = clamp((textureLod(cv2WeatherTex, wF, CV2_WX_LOD(4.0)).r * cv2.look.x - cv2.cover.x)
                         / max(cv2.cover.y - cv2.cover.x, 1e-3), 0.0, 1.0);
    float covM   = mix(cov, max(cov, covW * 0.85), cv2.flow.y);
#ifndef SKY_LITE
    // ── Mid-level wisps (2026-11-05, vertical; "Mid-level wisps", vert2.x): the layer's second, LOW height mode. Thin
    // (260-460 m), sparse, wind-stretched shreds between the cumulus tops and the altocumulus (1.5-2.5 km + ground):
    // remnants of decayed tops and moist layers, where the low cover is broken-to-high but not overcast. The low field
    // cannot draw them (a margin bounded below by its base), so they are this layer's: one shape fetch on its period,
    // stretched 2.5x along the stand-in wind (east). Kept >= 260 m thick: the CDC's coarse reads are 160 m apart.
    if (q.h < 2800.0 + gl) {
        float crW  = clamp(0.5 + (cl.r - 0.5) * 4.4, 0.0, 1.0);
        float bWs  = 1500.0 + gl + 1000.0 * crW;
        float thW  = 260.0 + 200.0 * (1.0 - crW);
        if (q.h <= bWs - 150.0 || q.h >= bWs + thW + 150.0) return 0.0;
        float wReg = smoothstep(0.15, 0.45, covM) * (1.0 - smoothstep(0.85, 1.0, cov)) * cv2.vert2.x
                   * smoothstep(0.59 - 0.05 * cv2.vert2.x, 0.67 - 0.05 * cv2.vert2.x, cl.a);   // at 1 ~a fifth of the area, at 2 ~2/5
        if (wReg <= 0.0) return 0.0;
        // Stretched along the Earth's axis-normal plane: the drifted frame's z squeezed x0.4 (shreds ~2.5x longer east-west
        // than north-south at the equator, ~1.7x at 30 deg), on its own anchor (vert2.yzw, reduced on the CPU). A squeeze of
        // the eye-relative offset across the local wind was centred on the eye: the wisps slid and changed as the eye moved
        // (issue 20261105_084815).
        vec3  rW   = cv2Drift(q.rSeaE) * vec3(1.0, 1.0, 0.4);
        vec4  shW  = textureLod(cv2ShapeTex, cv2.vert2.yzw + vec3(0.29, 0.53, 0.11) + rW * cv2.anchorMid.w,
                                cv2Lod(fpM, cv2.anchorMid.w));
        float bW2  = bWs + 150.0 * clamp(2.5 * (shW.a - 0.5), -1.0, 1.0);
        float tW2  = bWs + thW + 150.0 * clamp(2.5 * (shW.g - 0.5), -1.0, 1.0);
        float zW   = (q.h - bW2) / max(tW2 - bW2, 150.0);
        if (zW <= 0.0 || zW >= 1.0) return 0.0;
        float lensW = smoothstep(0.0, 0.35, zW) * (1.0 - smoothstep(0.5, 1.0, zW));
        float str   = clamp((shW.b * 0.6 + shW.g * 0.4 - 0.64 + 0.12 * wReg) * 5.0, 0.0, 1.0);
        str         = mix(str, 0.08 * wReg, smoothstep(400.0, 3000.0, fpM));      // sub-pixel: their thin mean
        hfMid = zW; topMid = tW2; deckMid = 0.0;
        return lensW * str * min(wReg, 1.0) * 0.03 * cv2.atmo.z;
    }
#endif
    float clA    = cl.a, uMid = -1.0;
#ifdef CV2_MORPH_BINDING
    // Review 17: altocumulus organises in cells too — the closed-cell morphology (one read, the cube face the
    // point is on) blended into the regime field at the Perlin's spread (0.057 sd), weighted by "Morphology
    // (orbit)": from orbit the mid layer was the cluster Perlin's blotches.
    if (cv2.morph.x > 0.0) {
        vec3  wdM = cv2Drift(q.dirE), aw = abs(wdM);
        // At 1.7x the frequency, on its own anchor (farTune2.yzw): never scale an anchored coordinate by a
        // non-integer — frac(a) x 1.7 jumps 0.7 of a period as the observer crosses a period plane.
        vec3  aM  = cv2.farTune2.yzw + cv2Drift(q.seaProjE) * (cv2.anchorMorph.w * 1.7);
        vec2  uvM = (aw.x >= aw.y && aw.x >= aw.z) ? aM.yz : (aw.y >= aw.z ? aM.xz + vec2(0.37) : aM.xy + vec2(0.71));
        float uM  = textureLod(cv2MorphTex, uvM, cv2Lod(fpM, cv2.anchorMorph.w * 1.7) + 3.0).r;
        clA = mix(cl.a, 0.5 + 0.057 * 2.6 * (uM - 0.5) * 1.2, cv2.morph.x * 0.75);
        uMid = uM;
    }
#endif
    // "Mid layer field size" (mid3.x): the regime's own noise at that size on the flowed sphere (as the cirrus
    // regime's), in place of most of the cluster field's: sheets hundreds of km across, not a peppering of patches.
    if (cv2.mid3.x > 0.0) {
        vec3 rgm = wF * (R_EARTH * cv2.mid3.x);
        clA = 0.5 + (textureLod(cv2MesoTex, rgm + vec3(0.47, 0.19, 0.83), cv2Lod(fpM, cv2.mid3.x)).a - 0.5) * 0.85
            + (clA - 0.5) * 0.4;
    }
    // (Old storms of the congestus kind leave shelves and patches at mid level too: cv2OutflowAt, torn by the cluster Perlin at 8-64 km.
    // Between the patches the layer is the map's own, to the last term: a thin sheet turned into cloudlets there is nine times as dense.)
    float outF   = CV2_STORM_M ? smoothstep(0.0, 1.2, (cl.a - 0.5) * 17.5) : 0.0;
    if (outF > 0.0) outF *= cv2OutflowAt(cv2Drift(q.dirE));
    covM         = max(covM, 0.5 * outF);
    float regime = smoothstep(0.5 - cv2.mid2.w, 0.68 - cv2.mid2.w, clA + 0.15 * (covM - 0.5) + 0.03 * outF) * cv2.misc.w * smoothstep(0.0, 0.35, covM)
                 * mix(1.0, 0.55, cv2.flow.y * smoothstep(0.75, 1.0, cov));
    // The baked Perlin is 0.50 +- 0.057: read raw, the base spanned ~300 m, and the layer was one flat
    // sheet at ~4.5 km around the planet — seen edge-on from near its height, a dead-straight line
    // across every storm, with the towers below it seen dimmed through it (user snap 1, pass 17).
    // Stretched to +-2 sigma it ranges 3-5.6 km over the cluster scale.
    float cr    = clamp(0.5 + (cl.r - 0.5) * 4.4, 0.0, 1.0);
    float base  = 3000.0 + gl + 2600.0 * cr;
    float thick = mix(1200.0, 450.0, cr) * cv2.mid2.y;
    // ── Orographic clouds (2026-11-06, issue 20261105_174850; gCv2Oro, cv2OroField): the layer FOLLOWS the lee wave,
    // lifted by half the streamlines' lift over the ridges and their lee crests and sunk in the troughs (where its regime
    // thins to 15%). Where the lift passes the air's condensation lift (gCv2Oro.y x 1.3 .. 0.7 as the layer's cover covM
    // rises) the layer's cloud condenses into a LENS (lensC: a sharp rim over 120 m of lift): its vertical profile is a
    // saucer centred in the layer, half as thick as the lift's excess + 200 m (>= 160: the CDC's coarse reads are 160 m apart),
    // flatter below; its cloudlets merge (a dense texture of the same shape fetch, x2.2 contrast), x3.5 density (it was x1.5: thinner
    // since the lift is smoothed, a lens was a translucent grey film). Lenses form
    // in moist air even where the regime has no altocumulus (a lenticular in an otherwise clear sky), never with the mid
    // layer off ("Mid-level amount" 0) or no cover at all. Earth-fixed: they stay over the relief while the map drifts.
    // Finite lenses (2026-11-06, issue 20261105_201331: "too uniform"; continuous ribbons along every ridge): the air's
    // moisture at the layer is not even along a range. The cluster Perlin (the moist patches the wind carries, 8-64 km,
    // +-1.5 sd -> +-225 m of the condensation lift) and, below, the shape volume's base-wander channel (km scale, +-220 m)
    // break a crest's lens into separate almonds that form and fade as the patches drift through the standing wave.
    float lensC = 0.0, lensP = 0.0, lensV = 0.0, lensH = 1.0, tO = -1e4;
    if (liftO != 0.0) {
        base += 0.5 * liftO;
        tO = liftO - gCv2Oro.y * mix(1.3, 0.7, covM) + 150.0 * clamp((cl.a - 0.5) * 8.8, -1.5, 1.5);
        // (an upper bound for the early out: the terms below add up to 520 m)
        lensC = smoothstep(-520.0, 0.0, tO) * smoothstep(0.0, 0.15, covM) * smoothstep(0.0, 0.3, cv2.misc.w);
        regime *= 1.0 - 0.85 * smoothstep(100.0, 600.0, -liftO);
    }
    float regL = max(regime, 0.9 * lensC);
    if (regL <= 0.0) return 0.0;
    // The sheet's base and top wander by up to +-kCv2MidWanderM over a few km (the shape volume at the layer's own
    // period, already read for the cloudlets; 2026-10-27, issue 20261027_002051 shot 1): with only the cluster-scale
    // height (8-64 km) it was flat over the tens of km a view along it crosses, and seen edge-on from near its height
    // its top and base lined up into a straight translucent strip across a storm.
    if (q.h <= base - kCv2MidWanderM || q.h >= base + thick + kCv2MidWanderM) return 0.0;
    float strat = (1.0 - smoothstep(0.3, 0.55, w.g)) * (1.0 - outF);   // stratiform below -> As (outF: patches round old storms)
    // Its own period (anchorMid): on the cumulus shape period, enlarging the cumulus lobes made the
    // altocumulus cloudlets huge too.
    vec4  sh    = textureLod(cv2ShapeTex, cv2.anchorMid.xyz + cv2Drift(q.rSeaE) * cv2.anchorMid.w,
                             cv2Lod(fpM, cv2.anchorMid.w));
#ifndef SKY_LITE
    // ALTOSTRATUS VEIL ("Altostratus veil", hurrlook.w; 2026-12-29, c13). An altostratus is one smooth, faintly fibrous sheet, but its
    // base, top and lens were shaped by the altocumulus' cloudlet noise: from the ground it was a field of broken cloudlets.
    // On its share that noise falls to a fifth. (Read a second time, stretched along the wind at a third, it was a little more
    // fibrous, but the fetch cost up to ~0.8 ms in every view, the setting at 0 included.)
    sh = mix(sh, vec4(0.5, 0.47, 0.47, 0.5), 0.8 * strat * cv2.hurrlook.w);
#endif
    float bW    = base + kCv2MidWanderM * clamp(2.5 * (sh.a - 0.5), -1.0, 1.0);
    float tW    = base + thick + kCv2MidWanderM * clamp(2.5 * (sh.g - 0.5), -1.0, 1.0);
    float zm    = (q.h - bW) / max(tW - bW, 150.0);
    if (lensC > 0.0) {
        // The 4-32 km Perlin (the closed-cell volume's, on its own anchor; read only here, inside a lens): a crest's lens
        // in separate almonds 10-20 km long. Added to the lift alone it only frayed the rims of a crest lifted far past its
        // condensation level (still one ribbon down the range), so it also cuts.
        vec4  ceL = textureLod(cv2MesoTex, cv2.anchorCell.xyz + cv2Drift(q.seaProjE) * cv2.anchorCell.w,
                               cv2Lod(fpM, cv2.anchorCell.w));
        float brk = clamp((ceL.a - 0.5) * 8.8, -1.5, 1.5);
        tO   += 220.0 * clamp(2.5 * (sh.a - 0.5), -1.0, 1.0) + 200.0 * brk;
        lensC = smoothstep(0.0, 120.0, tO) * smoothstep(-0.4, 0.2, brk) * smoothstep(0.0, 0.15, covM) * smoothstep(0.0, 0.3, cv2.misc.w);
        // Its half-height grows with the lift's excess and swells and thins with the cloudlets' own lobes (x0.75 .. 1.25):
        // a lens of even thickness along its whole length was the flat ribbon.
        lensH = min((0.5 * max(tO, 0.0) + 200.0) * (0.75 + 0.5 * sh.g), 0.5 * thick + 0.5 * kCv2MidWanderM);
        lensV = (q.h - base - 0.5 * thick) / lensH;
        // A flatter base and a domed top (the saucer): rims over the outer 40%.
        lensP = 1.0 - smoothstep(0.6, 1.0, lensV < 0.0 ? -lensV / 0.7 : lensV);
        regL  = max(regime, 0.9 * lensC);
    }
    // A lens: thin at its edges and top and bottom, the cloudlets' own lobes shaping both faces. Over a lee-wave crest
    // the orographic lens' profile (lensP) instead: the cloudlets condense into one smooth-faced saucer, their texture
    // softened (x2.2 contrast, not 5) but kept, so it reads as the layer's cloud shaped by the relief.
    float lens  = (zm <= 0.0 || zm >= 1.0) ? 0.0
                : smoothstep(0.0, 0.3, zm + (sh.a - 0.5) * 0.4) * (1.0 - smoothstep(0.55, 1.0, zm + (sh.b - 0.45) * 0.5));
    lens        = mix(lens, lensP, lensC);
    if (lens <= 0.0) return 0.0;
    float ac    = clamp((sh.b * 0.7 + sh.g * 0.3 - (1.0 - regime * 0.8)) * 5.0, 0.0, 1.0);
    ac          = mix(ac, clamp(0.6 + (sh.b * 0.7 + sh.g * 0.3 - 0.45) * 2.2, 0.4, 1.0), lensC);   // (floor 0.4: from 0 it tore dark holes; x1.2 was flat paint, 201331)
    // Cloudlets far below a pixel become the haze of their coverage (as the low cells do).
    // Review 17: from orbit the cloudlets' haze is the closed cells at the regime's area fraction, not a flat sheet
    // (the mid layer over the whole low field was what flattened orbit views: low layer alone D 1.42 / slope 2.3,
    // with the mid layer 1.33 / 2.5, MODIS 1.5-1.7 / 1.5-2.3 — tools/cloud_stats.py).
    float haze  = regL * 0.45;
    if (uMid >= 0.0)
        haze = mix(haze, 0.55 * smoothstep(0.88 - regime, 1.12 - regime, uMid), cv2.morph.x);
    ac          = mix(ac, haze, smoothstep(400.0, 3000.0, fpM));
    float as_   = clamp(regime * 1.3, 0.0, 1.0) * mix(0.7, 1.0, sh.a);
    strat      *= 1.0 - lensC;
    hfMid       = clamp(mix(zm, 0.5 + 0.5 * lensV, lensC), 0.0, 1.0);
    topMid      = mix(tW, base + 0.5 * thick + lensH, lensC);
    // An orographic lens is flagged by a NEGATIVE deck share (2026-11-06, issue 20261105_201331): the march adds its own
    // body toward the Sun, which its light march cannot see (cloud_v2_march.comp, the key light).
    deckMid     = strat - lensC;
    return lens * mix(ac * 0.035, as_ * 0.004 * cv2.mid2.x, strat) * cv2.atmo.z * (1.0 + 2.5 * lensC);
}

// ── The high layer: cirrus / cirrostratus / cirrocumulus (0.7-0.9 of the tropopause) ─────────────
// Ice cloud, optically thin (tau ~0.1-3). Present where a high-level moisture regime (the cluster
// field's Perlin read at an offset, so it is independent of the mid layer's) says so, a little more
// where the map is cloudy (the imagery includes thin cirrus as grey veils). Three forms:
//   cirrus        fibrous streaks: the shape volume read with its coordinate STRETCHED along the
//                 wind (east, the jet), meandered by the cluster Perlin, sheared with height so the
//                 falling ice trails (fall streaks)
//   cirrostratus  a smooth veil, where the map is stratiform (fronts: Cs rides ahead of As/Ns)
//   cirrocumulus  small rippled cloudlets, in patches of the cluster field
// The stretch needs coordinates that follow the wind everywhere, so the along-wind coordinate is
// the (drifted) LONGITUDE x R, with a period that divides the equator an integer number of times
// (high.y, no seam at the antimeridian); across it, latitude x R. Absolute angles in float resolve
// ~1 m here, plenty for km-scale fibres. Near the poles the streaks shorten (longitude converges).
// FIBROUS ICE (2026-11-05, the user: cirrus "can kind of look gooey ... more wispiness and general structure"; the
// reference, qa/waves/20261105/refs/cirrus_uncinus.png: fibrous streaks with hooked tails, thin bright filaments and
// clear sky between the bands). Self-contained so other ice (an anvil's fray, a cyclone's outflow) can reuse it.
//   p    the shape volume's coordinates, x ALONG the fibres (the caller stretches it), y across, z up; every factor
//        applied here to x is an integer, so a period the caller keeps seam-free stays so.
//   lodR the unclamped LOD of a read at p's own scale (log2 of footprint x cells per unit along y).
// Returns x: the filaments, 0..1 (ridged: thin bright lines where a stretched fBm crosses its median, dark between);
// y: the tufts, 0..1 (the elements: a less stretched fBm thresholded, so the streaks come in patches with clear sky
// round them, not as an even marbling); z: the tufts' noise in standard deviations (cirrocumulus and the heads use it);
// w: the tufts' billow cells (G, ~0.475 +- 0.12: cirrocumulus cloudlets).
// The strands are read in a frame DEFLECTED by the tufts (y += 0.12 max(sd + 0.3, 0)^2, one-sided: a two-sided
// deflection wound every strand like stirred paint): they bend round each element's head and
// fan out along its edges -- the hooks and feathers of uncinus -- instead of running as parallel contours of one field
// (the old look: Perlin contours, marbled). The baked Perlin (A) spreads 0.50 +- ~0.057.
vec4 cv2IceFibres(vec3 p, float lodR)
{
    // Tufts: 4x along, 1x across (elements ~3:1 where the fibres are ~40:1).
    vec4  t   = textureLod(cv2ShapeTex, vec3(p.x * 4.0, p.y, p.z) + vec3(0.31, 0.73, 0.17), max(lodR, 0.0));
    float tn  = (t.a - 0.5) * (1.0 / 0.057);
    // Strands: 4x across (filaments ~1/5 of a 700 m cell at the 11 km period), deflected by the tufts.
    float tp  = max(tn + 0.3, 0.0);
    // (Slow in height, 0.5x: a strand is a sheet hanging through the layer, sharp seen from below. At 2x its ridge moved
    // ~a cell across over the layer's depth and every filament seen from the ground was the blur of that.)
    vec3  pf  = vec3(p.x, p.y * 4.0 + 0.12 * tp * tp, p.z * 0.5);
    vec4  f1  = textureLod(cv2ShapeTex, pf, max(lodR + 2.0, 0.0));
    // Hair: 3x finer again, on the strands (branching, frayed ends), a little less deflected.
    vec4  f2  = textureLod(cv2ShapeTex, pf * vec3(3.0, 3.0, 3.0) + vec3(0.57, 0.11, 0.83) - vec3(0.0, 0.15 * tp * tp, 0.0),
                           max(lodR + 3.585, 0.0));
    float n1  = (f1.a - 0.5) * (1.0 / 0.057), n2 = (f2.a - 0.5) * (1.0 / 0.057);
    // Ridges: 1 on the median line, 0 by ~0.8 sd; sharpened. Sub-pixel ridges average to their area share (~0.35): faded
    // toward it with the reads' LOD, or a far streak shimmered.
    float r1  = 1.0 - smoothstep(0.0, 0.8, abs(n1));
    float r2  = 1.0 - smoothstep(0.0, 0.9, abs(n2));
    float fib = r1 * r1 * mix(0.45, 1.0, r2) + 0.3 * r2 * r2;
    fib = mix(fib, 0.32, smoothstep(1.5, 3.5, lodR + 2.0));
    float tuf = smoothstep(-0.3, 1.1, tn + 0.5 * (t.b - 0.479) * (1.0 / 0.119));
    return vec4(clamp(fib, 0.0, 1.0), tuf, tn, t.g);
}

// THE CIRRUS FLOW MAP (2026-11-08, weather salvage; from weather-v2's cv2NoiseDispAt, where the user found cirrus "astonishing
// in motion"). The fibres' coordinates are read at p - W x age, W the jet-level wind (wind_field.glsl) less the fibres' own
// even eastward slide (cv2.wind1.w x cos lat: "Cirrus wind" minus the map's drift), age the time since the texture there
// renewed. Two phases half a window apart; phase A renews at f = 0, B carries the texture across it, and within the blend
// (a fraction cv2.wind1.z of the window each side) the fibres of both are mixed: the streaks morph from one texture into
// the next. The renewal is staggered by a smooth ~3000-km field, so only ~2 x blend of the sky renews at once, and each
// renewal jumps the read by a hash of its index (fresh texture, not the same unadvected noise again).
// Returns the dominant phase's offset in the fibres' coordinates (along, across); oth the other's, wO its weight (0..0.5).
float cv2WindStagger(vec3 d)
{
    return 0.23 * sin(dot(d, vec3(4.1, 2.7, -1.3)) + 0.7) + 0.19 * sin(dot(d, vec3(-1.9, 3.6, 2.4)) + 2.1)
         + 0.11 * sin(dot(d, vec3(2.2, -1.1, 4.3)));
}
vec2 cv2CirrusFlow(vec3 dirE, out vec2 oth, out float wO)
{
    oth = vec2(0.0); wO = 0.0;
    float P = cv2.wind1.y;
    if (P <= 0.0) return vec2(0.0);
    float fT = cv2.wind1.x / P + cv2WindStagger(dirE);
    float f  = fract(fT);
    float b  = fract(cv2.wind1.z);
    float wA = smoothstep(0.0, b, f) * (1.0 - smoothstep(1.0 - b, 1.0, f));
    float kA = floor(cv2.wind1.z) + floor(fT);
    float kB = floor(cv2.wind1.z) + floor(fT + 0.5) + 0.5;
    vec2  jA = fract(sin(vec2(kA * 12.9898, kA * 78.233)) * 43758.5453) * 64.0;
    vec2  jB = fract(sin(vec2(kB * 12.9898, kB * 78.233)) * 43758.5453) * 64.0;
    vec3  W  = wfWind(dirE, kWfHighH, cv2.wind0);
    float cl = max(length(dirE.xy), 0.05);
    vec3  eE = vec3(-dirE.y, dirE.x, 0.0) / cl;
    vec2  Wr = vec2(dot(W, eE) - cv2.wind1.w * cl, dot(W, cross(dirE, eE)));
    // (metres to the fibres' coordinates: along = longitude x R x high.y, so an eastward metre is 1 / cos lat of it)
    vec2  sc = vec2(cv2.high.y / cl, cv2.high.w);
    vec2  dA = Wr * sc * (f * P) + jA;
    vec2  dB = Wr * sc * (fract(f + 0.5) * P) + jB;
    bool  pA = wA >= 0.5;
    wO  = pA ? 1.0 - wA : wA;
    oth = pA ? dB : dA;
    return pA ? dA : dB;
}

// A storm mass's ICE SHEET (2026-11-08, weather salvage; weather-v2's anvil-as-high-layer): its share here, read by the high layer
// and removed from f.thin (cv2Field) so the sheet is lit as cloud, not as thin ice.
float gCv2AnvK = 0.0;
float gCv2VolLift = 0.0;   // how near a recorded storm's trunk stands under the point, 0..1: a hurricane's sheet swells over it (cv2HighSigma)
// The CDO's sheet share at a map direction (the flowed frame the low cloud and the bake's cyclone stamp use): from each
// tropical cyclone's own disc, not the weather map's type (its coarse mips drew a blocky slab with no eye). warp: the
// outline's noise, in units of the disc's radius (+- ~0.25). Out to ~1.1 CDO radii, open at the eye, x the intensity.
// SPIRAL OUTLINE AND SWIRL RIPPLE (2026-11-08, issue_20261108_173906: "subtle swirl ripple ... more breaks and spiral frays
// along the end"; "Hurricane sheet swirl" hurricane.x). On the bake's own main arms (cloud_v2_weather.comp stormStampFinish:
// the same phase, so the sheet's arms lie over the low cloud's): the outline reaches out along each arm's crest (to ~1.45
// CDO radii) and is notched between them; its outer ~40% frays into thin streaks wound tighter than the arms (3n + 1 of
// them, their phase moved by the outline's noise, so the breaks are irregular); and gCv2CdoRip is a low ripple along a tight
// spiral (8 bands, ~10 deg pitch: ~15-20 km apart at the CDO's mid radius), the sheet's top raised and lowered by it in
// cv2HighSigma. fine = false: the reach alone (the high layer's early out), the outline's extent with no frays.
float gCv2CdoRip = 0.0;
float gCv2CdoR   = 200000.0;   // (flowmaps, 2026-11-10) the CDO radius of the sheet read last (m): the sheet's lumps scale with it
#ifdef CV2_FAR_SHEET
// The far layer's hurricane (cloud_v2_far.comp, 2026-12-29): where the sheet stands (its base, its depth, its share), the ripple and
// the swells of its top, and how far inside an eye the point is (1 in the middle). And its OUTFLOW, the far layer's alone: past the
// shield's edge the ice streams away in long streaks that turn the other way the further out they get (they trail far more openly
// than the arms, ~50 degrees across the wind), out to about two CDO radii.
float gCv2ShA = 0.0, gCv2ShB = 0.0, gCv2ShT = 0.0, gCv2ShRel = 0.0, gCv2ShEye = 0.0;
#endif
float cv2CdoShare(vec3 wF, float warp, bool fine)
{
    float a = 0.0;
    gCv2CdoRip = 0.0;
#ifdef CV2_FAR_SHEET
    if (!gCv2FlowNear) return a;
#endif
#ifdef CV2_STORM_BINDING
    vec3 eW = vec3(-wF.y, wF.x, 0.0) * inversesqrt(max(dot(wF.xy, wF.xy), 1e-6));
    vec3 nW = cross(wF, eW);
    for (uint i = 0u; i < min(cv2CycHead.x, kCv2CycloneMax); ++i) {
        CV2Cyclone cy = cv2Cyclones[i];
        vec3  off = (wF - cy.b.xyz) * R_EARTH;
        float r   = length(off);
        float cdo = max(cy.c.y, 1000.0);
#ifdef CV2_FAR_SHEET
        if (r > 2.4 * cdo) continue;
        if (cy.c.x > 0.0) gCv2ShEye = max(gCv2ShEye, 1.0 - smoothstep(0.8, 1.5, r / cy.c.x));
#else
        if (r > 1.6 * cdo) continue;
#endif
        float sw  = cv2.hurricane.x;
        float th  = atan(dot(off, nW), dot(off, eW));
        float lr  = log(max(r, 1000.0) / max(cy.d.x, 2000.0));
        float tanP = max(floor(cy.d.z * 0.5) * 0.001, 0.05);
        float n0  = floor(max(cy.d.w, 1.0));
        float hth = cy.b.w * th;
        // THE RIPPLE TURNS (flowmaps, 2026-11-10): the sheet's visible pattern from above is this ripple (the frays and
        // the outline are the storm's envelope), so it turns with the flow map's content: the same phase clock, stagger,
        // dither and vortex profile as cv2CycFlowAt, evaluated here for this cyclone (a few flops on sheet samples only;
        // carried over from the texture's evaluation it was a register the whole march paid for).
        float cang = 0.0;
        if (cv2.flowP.x > 0.0 && fine) {
            float rmw = max(cy.d.x, 2000.0);
            vec2  uv  = vec2(dot(off, eW), dot(off, nW)) * (1.0 / rmw);   // (off is in metres here)
            float st  = 0.2 * sin(1.1 * uv.x + 0.7 * uv.y) + 0.15 * sin(0.9 * uv.y - 0.5 * uv.x + 2.0) + 0.1 * sin(0.6 * uv.x - 1.3 * uv.y + 4.0);
            float fT  = cy.e.x + st, f = fract(fT), b = clamp(cv2.flowP.z, 0.01, 0.49);
            float wA  = smoothstep(0.0, b, f) * (1.0 - smoothstep(1.0 - b, 1.0, f));
#if defined(CV2_FLOW_DITHER)
            bool  pA  = fract(52.9829189 * fract(dot(vec2(CV2_RAY_ID), vec2(0.06711056, 0.00583715))) + 0.6180340 * cv2.frame.x) < wA;
#else
            bool  pA  = wA >= 0.5;
#endif
            float g   = pow(max(r / rmw, 1.0), -1.5) * (1.0 - smoothstep(0.5 * max(cy.c.z, 1000.0), max(cy.c.z, 1000.0), r));
            cang = (cv2.flowP.x * cy.d.y / rmw) * g * (pA ? f : fract(f + 0.5)) * max(cy.e.y, 60.0);
        }
        float hthR = hth - cang;   // (the ripple's angle, turned cyclonically by the content's turn)
        float bA  = 0.5 + 0.5 * cos(n0 * (hth + lr / tanP + cy.c.w));   // (1 on an arm's crest)
        float u   = r / cdo * (1.0 + warp)
                  * (1.0 + sw * (0.3 * (1.0 - smoothstep(0.0, 0.4, bA)) - 0.25 * smoothstep(0.45, 1.0, bA)));
        float eye = cy.c.x > 0.0 ? smoothstep(mix(0.9, 1.1, sw) * cy.c.x, mix(1.5, 1.6, sw) * cy.c.x, r) : 1.0;
        float s   = (1.0 - smoothstep(0.7, 1.1, u)) * eye * smoothstep(0.1, 0.35, cy.a.w);
        if (fine && s > 0.0) {
            float fr = 0.5 + 0.5 * cos((3.0 * n0 + 1.0) * (hth + lr / (0.6 * tanP) + 0.5 * cy.c.w) + 7.0 * warp);
            s *= mix(1.0, smoothstep(0.25, 0.65, fr), sw * smoothstep(0.55, 0.95, u));
            if (s > a) {
                gCv2CdoRip = sw * cos(12.0 * (hthR + lr / 0.45 + 0.3 * cy.c.w) + 5.0 * warp) * (0.55 + 0.45 * cos(3.0 * hthR + 2.0 * lr));
                gCv2CdoR   = cdo;
            }
        }
#ifdef CV2_FAR_SHEET
        {
            float ur = r / cdo;
            float o  = smoothstep(0.55, 0.95, ur) * smoothstep(0.1, 0.35, cy.a.w);
            if (fine && o > 0.0) {
                // (Whole periods round the storm: no seam. 5 swaths of streaks, 15 fine ones in them; drawn out along their run.)
                vec2  oc = vec2((hth + 0.85 * lr) * (1.0 / 6.2831853), lr);
                vec4  s1 = textureLod(cv2ShapeTex, vec3(oc.x * 4.0, oc.y * 0.30, fract(cy.c.w * 0.37)), 1.0);
                vec4  s2 = textureLod(cv2ShapeTex, vec3(oc.x * 13.0, oc.y * 0.45, fract(cy.c.w * 0.71)), 0.0);
                float n1 = clamp((s1.a - 0.36) * 4.0, 0.0, 1.0), n2 = clamp((s2.a - 0.36) * 4.0, 0.0, 1.0);
                o *= smoothstep(0.25, 0.8, 0.6 * n1 + 0.4 * n2) * (1.0 - smoothstep(0.9, 1.3 + 1.1 * n1, ur));
                // The rim itself frays the same way: soft, never a cut.
                s *= mix(1.0, smoothstep(0.1, 0.6, 0.5 * n1 + 0.5 * n2), smoothstep(0.45, 1.0, ur));
                s  = max(s, 0.45 * o);
            }
            else if (!fine) s = max(s, 0.45 * o * (1.0 - smoothstep(1.6, 2.4, ur)));
        }
#endif
        a = max(a, s);
    }
#endif
    return a;
}
float cv2HighSigma(CV2Pos q, float fpM, out float hfH, out float topH)
{
    hfH = 0.0; topH = 0.0;
    gCv2AnvK = 0.0;
    if (cv2.high.x <= 0.0 || q.h < 5500.0 || q.h > 17500.0) return 0.0;
    vec3  wd     = cv2Drift(q.dirE);
    float tropTop = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * cv2Tropo(wd);
    float base0  = 0.74 * tropTop;
    if (q.h < base0 - 700.0 || q.h > max(base0 + 2400.0, tropTop + 1000.0 + 900.0 * gCv2VolLift)) return 0.0;
    vec3  flowL  = cv2FlowDisp(wd, vec3(0.0));
    vec3  wF     = cv2FlowWeatherDir(wd, flowL);              // the low cloud's (flowed) map
    // The high layer's own frame: the low flow x "Cirrus flow" (the jet bends the upper cloud more;
    // until pass 13 cirrus ignored the flow entirely).
    vec3  wdH    = normalize(wd + flowL * (cv2.high2.z / R_EARTH));
    vec4  wc     = textureLod(cv2WeatherTex, wF, CV2_WX_LOD(max(2.0, gCv2WxLod)));
    // The storm mass's sheet: where the map types deep convection past ~0.85 (a hurricane's CDO), x "Storm mass" (column.y). It
    // is the storm's top -- a dense ice sheet just under the tropopause over its towers (the low field caps them at 0.8 of the
    // span), lumpy below and above, fibrous where its share is weak. weather-v2's CDO, "tremendously better" to the user.
    // (Its reach first, unwarped and generous, for the early out above the cirrus band; the outline below.)
    float aS     = cv2.column.y > 0.0 ? cv2CdoShare(wF, -0.3, false) : 0.0;
    if (q.h > base0 + 2400.0 && aS <= 0.0) return 0.0;
    // Cirrus lives with the weather systems: in the jet ahead of fronts and in the outflow of deep
    // convection; the subtropical highs are mostly free of it. The regime therefore follows the map's
    // coverage over the surrounding ~150 km (mip 4) as much as its own noise. On the noise alone the
    // high layer covered the globe uniformly, and from orbit it was an even field of splotches.
    vec4  wb     = textureLod(cv2WeatherTex, wF, CV2_WX_LOD(4.0));
    float span   = max(cv2.cover.y - cv2.cover.x, 1e-3);
    float covL   = clamp((wc.r * cv2.look.x - cv2.cover.x) / span, 0.0, 1.0);
    float covS   = clamp((wb.r * cv2.look.x - cv2.cover.x) / span, 0.0, 1.0);
    float sys    = max(covS, 0.7 * covL);
    vec4  cl     = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w
                              + vec3(0.41, 0.17, 0.69), cv2Lod(fpM, cv2.anchorCluster.w));
    // The baked Perlin fBm is narrow: 0.50 +- 0.057 (1-99%: 0.37-0.63, measured by replicating the
    // bake). Thresholds are set against that spread; the first cut used 0.5-0.7 and drew no cirrus.
    // A clear system shifts it by ~-1 sd (~13% of the area has some cirrus), a cloudy one by ~+1.2 sd
    // (~85%). Above 1 the amount widens the regime instead (2 = cirrus over most of the sky).
    float widen  = 0.06 * max(cv2.high.x - 1.0, 0.0);
    // Layer spread loosens the tie to the low systems (cirrus is often over clear low levels).
    // The regime's own noise at the cirrus FIELD size (high2.y, ~1200 km; two octaves for a ragged
    // edge), read on the flowed sphere: at the cluster scale it was splotches (user, pass 12). Absolute
    // coordinates are fine here: R / 1200 km ~ 5 periods, float resolves ~1 m.
    vec3  rgc    = wdH * (R_EARTH * cv2.high2.y);
    float rgN    = (textureLod(cv2MesoTex, rgc + vec3(0.23, 0.71, 0.37), 0.0).a - 0.5) * 0.75
                 + (textureLod(cv2MesoTex, rgc * 3.1 + vec3(0.61, 0.13, 0.89), 0.0).a - 0.5) * 0.45
                 + (cl.a - 0.5) * 0.2;
    // (Round old storms of the congestus kind the layer's own tufts thicken: cv2OutflowAt. Not in a hurricane, whose ice is its own.)
    float outF   = CV2_STORM_M ? cv2OutflowAt(wd) * (1.0 - smoothstep(0.0, 0.2, aS)) : 0.0;
    // (rgS: the regime without them. Between the wisps the layer is the map's own, to the last term: below, at the bundles.)
    float rgS    = 0.5 + rgN + 0.12 * (1.0 - 0.5 * cv2.flow.y) * (sys - 0.45);
    float regime = smoothstep(0.51 - widen, 0.57 - widen, rgS + 0.06 * outF) * min(cv2.high.x, 1.0);
    rgS          = smoothstep(0.51 - widen, 0.57 - widen, rgS) * min(cv2.high.x, 1.0);
    // (The outline warped by the regime's noise and the cluster Perlin: ragged, never a disc.)
    if (aS > 0.0) aS = cv2.column.y * cv2CdoShare(wF, 0.35 * rgN + 1.5 * (cl.a - 0.5), true);
    regime = max(regime, aS);
    rgS    = max(rgS, aS);
    if (regime <= 0.0) return 0.0;
    // (The sheet's underside and top lumpy, from the shape volume at twice its period.)
    // (flowmaps, 2026-11-10, issue_20261105_232743 shot 1 "repetitive ... size is not a factor": the lumps' period follows
    // the CDO's radius (x0.7 .. 1.6 of the shape volume's double period over 100 .. 400 km), and a second read at a third
    // of that period breaks the one-size stipple into lumps of two sizes; they turn with the flow map (in q), and they
    // raise and lower the top (below) so the turn shows from above, where the thick sheet's density does not.)
    float lmp = 0.0;
    if (aS > 0.02) {
        float lsc = cv2.anchorShape.w * 0.5 * clamp(180000.0 / max(gCv2CdoR, 1000.0), 0.6, 1.5);
        vec3  rL  = cv2Drift(q.rSeaE);
        vec4  shA = textureLod(cv2ShapeTex, cv2.anchorShape.xyz + rL * lsc, max(cv2Lod(fpM, lsc), 0.0));
        vec4  shB = textureLod(cv2ShapeTex, cv2.anchorShape.xyz + vec3(0.37, 0.61, 0.17) + rL * (lsc * 3.0), max(cv2Lod(fpM, lsc * 3.0), 0.0));
        lmp = (shA.r * 0.6 + shA.g * 0.4 - 0.5) + 0.45 * (shB.r - 0.5);
    }
    float zb     = base0 + (cl.r - 0.5) * 1200.0;
    float thick  = mix(500.0, 1600.0, rgS);
    {   // the sheet: its top just under the tropopause (+-200 m), 400 m + "Anvil thickness" (<= 2.2 km) where its share is full
        float thA = 400.0 + min(cv2.anvil2.x, 2200.0) * pow(aS, 1.2) * (0.8 + 0.4 * cl.g);
        float tA  = tropTop - 100.0 + 500.0 * aS * aS + (cl.r - 0.5) * 400.0 + (140.0 * gCv2CdoRip + 400.0 * lmp) * aS
                 + 500.0 * gCv2VolLift * gCv2VolLift * aS;   // (the swirl ripple, the lumps; a broad swell over each tower under it, its cap standing out of that)
        zb    = mix(zb, tA - thA, aS);
        thick = mix(thick, thA, aS);
#ifdef CV2_FAR_SHEET
        gCv2ShA = aS; gCv2ShB = zb; gCv2ShT = thick;
        gCv2ShRel = (0.18 * gCv2CdoRip + 1.8 * lmp + 5.0 * (cl.a - 0.5) + 3.0 * rgN) * smoothstep(0.2, 0.6, aS);
#endif
    }
    float z      = (q.h - zb) / thick;
    if (z <= 0.0 || z >= 1.0) return 0.0;

    float lon = atan(wdH.y, wdH.x), lat = asin(clamp(wdH.z, -1.0, 1.0));
    // Fall streaks: the ice lower in the layer lags the generating heads above it, more the further it has fallen (the
    // wind slackens below the jet core), so each tail CURVES away from its head -- the uncinus hook seen from the side --
    // and drifts a little across the wind as well (directional shear: a hook seen from below too). (Linear, 2 m a metre,
    // until 2026-11-05: straight slanted sheets.)
    float dep   = zb + thick - q.h;
    float shear = dep * (2.0 + dep * (cv2.ciHu.y / 600.0));   // ("Cirrus hooks" bends them)
    // "Cirrus direction warp" (tune.w, 2026-10-11): the across-wind coordinate displaced by three waves of whole
    // counts around the globe (no seam), so the streaks' heading swings by ~atan(0.7 x it) (rms) over 600-5700 km
    // and their spacing breathes; and the bundles break into patches (below). Every streak ran along the (flowed) parallels: from orbit, one set of stripes.
    float latW  = lat * R_EARTH + dep * dep * (cv2.ciHu.y / 2500.0);
    if (cv2.tune.w > 0.0)
        latW += cv2.tune.w * 0.45 * R_EARTH * (sin(7.0 * lon + 3.0 * lat + 1.3) / 7.0 + sin(13.0 * lon - 5.0 * lat + 4.1) / 13.0
                                               + sin(23.0 * lon + 8.0 * lat + 2.2) / 23.0 + sin(41.0 * lon - 13.0 * lat + 5.7) / 41.0
                                               + sin(67.0 * lon + 29.0 * lat + 0.4) / 67.0);
    vec3  cc  = vec3((lon * R_EARTH - shear) * cv2.high.y + cv2.high.z,
                     // meander: the cluster Perlin normalised by its spread (0.057), +-~0.35 period (+-0.7 until 2026-11-05:
                     // with the fibres' own deflection every streak wound like stirred paint)
                     latW * cv2.high.w + (cl.a - 0.5) * 6.0,
                     q.h * cv2.high.w);
    float lodR = log2(max(fpM * cv2.high.w * 128.0, 1e-6));
    float lod  = max(lodR, 0.0);
    // Bundles: the same volume read 4x coarser (swaths ~30 km across and a few hundred km long; the
    // CPU keeps the along-wind period's count around the equator a multiple of 4, so no seam).
    // Streaks come in bundles that converge and part, not as an even comb: at one scale, thresholded,
    // they read as regular sand ripples. From orbit, where the fibres are far below a pixel, the
    // bundles are what shows: long bands along the jet.
    // (The flow map: the fibres and their bundles ride the wind; the regime, the meander and the cloudlets' cluster field
    // stay with the map. Within a renewal's blend the other phase's fibres are read too and mixed, wO.)
    vec2  flO; float flW;
    vec2  flD    = cv2CirrusFlow(q.dirE, flO, flW);
    vec3  ccO    = cc - vec3(flO, 0.0);
    cc          -= vec3(flD, 0.0);
    vec4  sb     = textureLod(cv2ShapeTex, cc * 0.25 + vec3(0.13, 0.47, 0.29), max(lod - 2.0, 0.0));
    if (flW > 0.01) sb = mix(sb, textureLod(cv2ShapeTex, ccO * 0.25 + vec3(0.13, 0.47, 0.29), max(lod - 2.0, 0.0)), flW);
    float bundle = smoothstep(0.43, 0.6, sb.a);
    // ... in patches (with the direction warp): unbroken, the bundles were evenly spaced stripes hundreds of km long.
    bundle *= mix(1.0, smoothstep(-1.2, 0.6, (cl.a - 0.5) / 0.057), min(cv2.tune.w * 2.0, 1.0));
    cc.y += (sb.g - 0.45) * 0.5;                          // streaks crowd together and fan apart (1.2 until 2026-11-05: marbling)
    ccO.y += (sb.g - 0.45) * 0.5;
    // The wisps are bundles of their own with the natural sky between them (a veil turned into fibres everywhere was several times as
    // dense: a pale sheet over the sea, issue_20261230_140141 shot 1).
    outF  *= smoothstep(0.45, 0.58, sb.a);
    regime = mix(rgS, regime, outF);
    if (regime <= 0.0) return 0.0;
    bundle = max(bundle, 0.8 * outF);
    float strat = max(1.0 - smoothstep(0.3, 0.55, wc.g), smoothstep(0.2, 0.6, aS));   // (the sheet: a veil, fibrous at its edge)
    strat      *= 1.0 - outF;                         // (a wisp is fibres, not veil)
    float ccK   = smoothstep(0.5, 0.7, cl.g) * (1.0 - strat) * 0.8;

    // Fibrous ice (cv2IceFibres, 2026-11-05): tufts with clear sky round them, filaments inside, hooked by the
    // tufts' deflection. Until then: two octaves of the stretched Perlin, thresholded over 0.07 of a +-0.04 spread
    // (a soft ramp over the whole field: every streak a smooth ribbon, the gaps never clear), combed by a third --
    // marbled, "gooey" (the user, 2026-11-05).
    vec4  fb   = cv2IceFibres(cc, lodR);
    if (flW > 0.01) fb = mix(fb, cv2IceFibres(ccO, lodR), flW);
    float lo   = mix(0.6, mix(0.12, 0.3, outF), regime);
    float el   = smoothstep(lo, lo + 0.2, fb.y) * mix(0.25, 1.0, bundle);
    float ci   = el * max(mix(0.9, mix(0.04, 2.2, fb.x), cv2.ciHu.x), 0.0);   // ("Cirrus fibres": 0 = even tufts)
    // Heads: the generating cells, where an element's tuft is strongest, are a denser, less fibrous core (the bright
    // comma of uncinus); lower in the layer the same core, lagged downwind by the fall-streak shear, is its tail.
    float head = smoothstep(0.75, 1.0, fb.y) * smoothstep(0.9, 1.8, fb.z);
    ci += el * head * mix(0.6, 2.4, smoothstep(0.3, 0.85, z)) * mix(0.6, 1.0, fb.x) * cv2.ciHu.y;   // ("Cirrus hooks")
    float cs   = regime * mix(0.6, 1.0, clamp(fb.z * 0.25 + 0.5, 0.0, 1.0)) * mix(0.6, 1.0, bundle)
               * mix(0.75, 1.1, fb.x);                    // (the veil fibrous too, faintly)
    float cu   = clamp((fb.w - mix(0.75, 0.55, regime)) * 5.0, 0.0, 1.0);
    // Fibres and cloudlets far below a pixel become the haze of their coverage (as the low cells
    // do) — in their bundles, so from orbit the high layer is banded, not an even veil.
    float far = smoothstep(1.5, 4.0, lod) * (1.0 - aS);
    // Mostly a soft veil at a distance: a stretched noise is parallel streaks at every scale, and
    // thresholded far away it read as evenly spaced ripples from orbit.
    // From orbit: the bundles' streaks (squared: thin bands), not the regime's blob, and thinner —
    // cirrus from space is a translucent veil the ground shows through.
    ci = mix(ci, regime * bundle * bundle * 0.45, far);
    cs *= mix(1.0, mix(0.35, 1.0, bundle), far);
    cu = mix(cu, regime * 0.25 * bundle, far);
    // Seen from INSIDE the layer (2026-09-30): within a few km of the eye (a view footprint of 4-20 m) the
    // fibres and cloudlets, metres across and thresholded, drew puffy patches with hard gaps all around
    // the eye; an observer in cirrus sees a soft haze. The footprint is the VIEW's (the light march passes
    // it too), so this is near the eye only.
    float nearK = 1.0 - smoothstep(4.0, 20.0, fpM);
    ci = mix(ci, regime * 0.4 * mix(0.6, 1.0, bundle) * (1.0 - 0.6 * outF), nearK);
    cu = mix(cu, regime * 0.25, nearK);
    float prof = smoothstep(0.0, 0.25, z) * (1.0 - smoothstep(0.55, 1.0, z));
    prof = mix(prof, smoothstep(0.0, 0.35, z + 0.9 * lmp) * (1.0 - smoothstep(0.8, 1.0, z + 0.4 * lmp)), aS);
    float d    = prof * mix(mix(ci, cs, strat), cu, ccK);
    d = mix(d, prof * aS * clamp(0.8 + 1.0 * lmp, 0.3, 1.2), smoothstep(0.3, 0.7, aS));
    hfH  = z;
    topH = zb + thick;
    float aK = smoothstep(0.15, 0.85, aS);   // (the ice thickens toward the core over most of the share: a softer outline)
    gCv2AnvK = aK;
    if (rgS <= 0.0) d *= outF;   // (no natural cirrus here: the wisp alone, soft at its edge)
    return d * mix(mix(mix(0.0008, 0.0003, strat), 0.0016, ccK) * cv2.high2.x * (1.0 + 1.5 * outF * (1.0 - nearK)), 0.012, aK) * mix(1.0, 0.6, far);
}

// The high layer's regime (0..1) in a direction of the Earth: cv2HighSigma's own, without its fine edge (one octave of its noise,
// the weather around at mip 4). r: the regime x min(amount, 1); g: the low / mid cloud's cover there; b: its type.
vec3 cv2HighRegime(vec3 dirE)
{
    vec3  wd    = cv2Drift(dirE);
    vec3  flowL = cv2FlowDisp(wd, vec3(0.0));
    vec3  wdH   = normalize(wd + flowL * (cv2.high2.z / R_EARTH));
    vec4  wb    = textureLod(cv2WeatherTex, cv2FlowWeatherDir(wd, flowL), CV2_WX_LOD(4.0));
    float cov   = clamp((wb.r * cv2.look.x - cv2.cover.x) / max(cv2.cover.y - cv2.cover.x, 1e-3), 0.0, 1.0);
    vec3  rgc   = wdH * (R_EARTH * cv2.high2.y);
    float rgN   = (textureLod(cv2MesoTex, rgc + vec3(0.23, 0.71, 0.37), 0.0).a - 0.5) * 0.75
                + (textureLod(cv2MesoTex, rgc * 3.1 + vec3(0.61, 0.13, 0.89), 0.0).a - 0.5) * 0.45;
    float widen = 0.06 * max(cv2.high.x - 1.0, 0.0);
    return vec3(smoothstep(0.51 - widen, 0.57 - widen, 0.5 + rgN + 0.12 * (1.0 - 0.5 * cv2.flow.y) * (cov - 0.45)) * min(cv2.high.x, 1.0),
                cov, wb.g);
}

// CIRRUS SHADOWS ITSELF (issue_20261228_181758): the share of the Sun that reaches the middle of the high layer at a point of it,
// past the layer's own ice and the cloud under it, over the long path of a low Sun. (The Sun transmittance volume holds the
// clouds from the path's lowest point on toward the Sun, the ice at 0.2 of its depth; this is the rest: `k` x.)
// Geometry, on the round Earth, with a = (R sin e)^2 and the layer's half depth d: a Sun above the horizon leaves the layer
// after sqrt(a + 2Rd) - R sin e (80 km at 0 deg, 25 km at +1, 6 km at +5). A Sun below it: the path sinks out of the layer, passes
// its lowest point R(1 - cos e) further down (1 km at -1 deg, 9 km at -3), and crosses the whole layer again 2R sin|e| away (222 km at -1).
// The ice on it is the layer's MEAN there (the regime, two reads: here and at the far crossing), never the sample's own density:
// tens of km of tufts and gaps average out, and the sample's own drawn along them was speckle (review of 2026-10-14).
// Its depth is delta-scaled (g ~ 0.77, f = g^2: 0.4 of it): the ice's narrow forward peak stays in the beam.
float cv2HighSelfSun(vec3 dirE, vec3 sunE, float upK, float thick, float topH, float k)
{
    const float kScale = 0.4, kVol = 0.2;                          // (the ice's scaled depth; the volume's share of it)
    float d    = 0.5 * thick, rm = R_EARTH + topH - d;
    float b    = rm * upK, a = b * b;
    float sTop = sqrt(a + 2.0 * rm * d);                           // to the layer's top, from the path's lowest point
    vec3  r0   = cv2HighRegime(normalize(dirE + sunE * (min(sTop - b, 60000.0) * 0.4 / rm)));
    // The regime's mean extinction (cv2HighSigma's: the profile's mean 0.6 x the veil's / the fibres' mean cover).
    float sg   = cv2.high2.x * 0.6 * 0.45 * 0.00065;
    if (upK >= 0.0) return exp(-k * (kScale - kVol) * sg * r0.r * (sTop - b));
    float sBas = sqrt(max(a - 2.0 * rm * d, 0.0));                 // to its base (0: the path never leaves it)
    vec3  r1   = cv2HighRegime(normalize(dirE + sunE * (-2.0 * b / rm)));
    float od   = kScale * sg * r0.r * (-b - sBas) + (kScale - kVol) * sg * r1.r * (sTop - sBas);
    // The low and middle cloud on the falling half of the path: its cover where the path is lowest, if its tops reach that high.
    vec3  rM   = cv2HighRegime(normalize(dirE + sunE * (-0.7 * b / rm)));
    float hMin = topH - d - rm * (1.0 - sqrt(max(1.0 - upK * upK, 0.0)));
    float tops = mix(2000.0, 9000.0, smoothstep(0.3, 0.9, rM.b));
    float shut = rM.g * (1.0 - smoothstep(0.7 * tops, 1.2 * tops + 300.0, hMin));
    return mix(1.0, exp(-od) * (1.0 - shut), k);
}


#ifndef CV2_NO_STORM_FIELD
// ── The cumulonimbus anvil ───────────────────────────────────────────────────────────────────────
// Deep convection's outflow spreads under the tropopause into a flat, smooth-topped ice shield tens
// to hundreds of km across, carried downwind of the towers that feed it; the strongest towers
// overshoot it in domes (the Cb column reaches ~250 m above the lid). From orbit that shield IS the
// storm: without it storms were piles of towers, "mountains". Where: the weather cube read coarse
// (~30 km texels), a little upwind, so it spans the storm region rather than each tower. Ice: a
// lower extinction than the water cloud below; the lid is sharp, the underside lumpy, the outline
// frayed by the cluster Perlin.
// -- Cumulonimbus COLUMNS (pass 15) ---------------------------------------------------------------
// A storm is three layers: the cumulus field around it (the low layer, capped at column.w), discrete
// towers rising from that field's base to the tropopause (this), and the anvil shield they feed
// (cv2AnvilSigma, which hangs lower around each tower's head). A margin field thresholded per height
// (the low layer) cannot be concave - a column narrowing to a waist and flaring again - so the Cb
// grew as a mountain sloping up into the anvil; a column with its own axis and radius profile can.
// Columns stand on a jittered 3D lattice (cells of column.y metres) sliced by the sea-level sphere:
// each cell holds one candidate centre, kept where it lies within 0.45 of a cell of the sphere, and
// present where the weather at the centre is cumulonimbus and covered. Jitter within the middle half
// of a cell keeps the 2 x 2 x 2 neighbourhood exact out to 0.75 of a cell.
float cv2SqC(float x) { return x * x; }
const float kCv2ColFlowSpan = 0.35;   // the towers' lobe flow per cycle, in periods of the storm volume (= the CPU's)
uvec3 cv2Pcg3(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v;
}

// Storm CELLS (review 4): towers come in clusters, not one per lattice cell. The lattice is grouped in
// 3x3 blocks; a block holds a storm cell with probability "Cb fill" (column3.w): ONE dominant tower —
// the only one reaching the anvil, with the flared head and the anvil's hang around it — and a flanking
// line of 0-2 towers stepping down beside it, inside the block. A tower in every filled cell stood as an
// even forest of mushroom-capped smokestacks (user snapshot 7, review 3). Returns the tower's height
// multiplier (1 dominant, 0.7 / 0.5 the flanking line, 0 = none). Shared with cloud_v2_lightning.comp.
float cv2CbRole(ivec2 ci, uint faceId)
{
    ivec2 bl = ivec2(floor(vec2(ci) / 3.0));
    ivec2 lc = ci - bl * 3;
    uvec3 hb = cv2Pcg3(uvec3(uvec2(bl + 8192), faceId ^ 0x5BD1E995u));
    if (float(hb.z >> 16u) / 65535.0 > cv2.column3.w) return 0.0;
    ivec2 dc = ivec2(int(hb.x % 3u), int((hb.x / 3u) % 3u));
    if (lc == dc) return 1.0;
    ivec2 fd = ivec2(int(hb.y % 3u) - 1, int((hb.y / 3u) % 3u) - 1);
    if (fd == ivec2(0)) fd = ivec2(1 - 2 * (dc.x >> 1), 0);          // toward the block's inside
    int   nF = int((hb.y >> 16u) % 3u);
    ivec2 f1 = dc + fd, f2 = dc + 2 * fd;
    bool  in1 = all(greaterThanEqual(f1, ivec2(0))) && all(lessThanEqual(f1, ivec2(2)));
    bool  in2 = in1 && all(greaterThanEqual(f2, ivec2(0))) && all(lessThanEqual(f2, ivec2(2)));
    if (nF >= 1 && in1 && lc == f1) return 0.7;
    if (nF >= 2 && in2 && lc == f2) return 0.5;
    return 0.0;
}

struct CV2Col {
    float sigma;   // extinction of the column (1/m)
    float hf;      // height fraction within the column
    float topH;    // the column's top (m)
    float near;    // 0..1: under a full-height column's head (the anvil thickens and hangs lower there)
    float storm;   // 0..1: the storm strength here (~40 km smooth); the mid layer gives way to it
    float prox;    // 0..1: within "Storm cumulus reach" of a tower (at any height): the low layer's
                   // storm cumulus rises there (cv2FieldLow's stormProx)
};

CV2Col cv2ColumnSigma(CV2Pos q, float detailAmt, float fpM)
{
    CV2Col o; o.sigma = 0.0; o.hf = 0.0; o.topH = 0.0; o.near = 0.0; o.storm = 0.0; o.prox = 0.0;
    gCv2RainCore = 0.0;
    // (Down to the ground while it rains: the rain core and the storm-cumulus proximity are wanted under the base.)
    if (cv2.column.x <= 0.0 || q.h < (cv2.rain.x > 0.0 ? -100.0 : 400.0)) return o;
    vec3  wd    = cv2Drift(q.dirE);
    // The towers are STORM OBJECTS (cv2_storms.glsl, 2026-10-22): the ones listed in this point's bin are every tower
    // whose reach touches it. They replaced a lattice over the weather map's cumulonimbus regions ("Cb fill" of its
    // cells held a tower), which made every bright broken stretch of the map one continent-sized alley of anvils.
    // (The height test before the bin's lookup: two atans and a probe of the hash table for every sample above the towers.)
    float tropo = cv2Tropo(wd);
    float top   = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * tropo;
    if (q.h > top - 50.0 + cv2.anvil2.w) return o;
    uvec2 bin   = cv2StormBin(wd);
    if (bin.y == 0u) return o;

    float Rb     = cv2.column.z;
    vec3  eastW0 = vec3(-wd.y, wd.x, 0.0) * inversesqrt(max(dot(wd.xy, wd.xy), 1e-6));
    vec3  northW0 = cross(wd, eastW0);
    float lift   = cv2Ground(q.dirE) * 0.9;
    float base   = cv2.types[4].alt.x + lift;
    float hb     = q.h - base;
    // Below the towers' base only the storm cumulus proximity is wanted (it must not change with the
    // sample's height, or the low layer's top would step at the Cb base).
    bool  colH   = hb >= -300.0;
    float lid    = top - 250.0;                          // the anvil's lid (cv2AnvilSigma)
    float hc     = lid - 1800.0;                         // a head rounds off from here to 300 m under the lid
    float osM    = cv2.anvil2.w;                         // overshooting top above the lid (m)
    bool  inAnvil = q.h > lid - cv2.anvil2.x * 1.2 - 600.0 - cv2.anvil2.y;   // where the hang can reach
    float best = -1e9, bestZeta = 0.0, bestTop = 0.0, bestRc = 1.0;
    float bestAng = 0.0;                                 // the point's bearing about its tower's axis (from the local east)
    float near = 0.0, prox = 0.0, bestFull = 0.0, bestLiftG = 0.0, storm = 0.0;
    float cuReach = cv2.column3.x;                       // "Storm cumulus reach" beyond a tower's edge (m)
    for (uint k = 0u; k < bin.y; ++k) {
#ifdef CV2_STORM_BINDING
        CV2Tower tw = cv2Towers[cv2StormList[bin.x + k]];
#else
        CV2Tower tw; tw.a = vec4(0.0); tw.b = vec4(0.0); tw.c = vec4(0.0);
#endif
        float str  = tw.a.w;
        if (str <= 0.02) continue;
        float role = tw.b.x;
        // The tower's reach: nothing of it (body, flared head, its anvil's hang, the storm cumulus round it) lies
        // beyond, and the CPU listed it in every bin within it. The tapers below end there.
        float limM = tw.c.x;
        vec3  dv = (wd - tw.a.xyz) * R_EARTH;             // this point minus the axis, on the sphere (m)
        vec3  dh = dv - wd * dot(dv, wd);                // horizontal offset from the axis at the base
        float dhL = length(dh);
        if (dhL > limM) continue;
        float hS = tw.b.y;                               // size
        float hO = tw.b.z;                               // overshoot
        // Downwind: the storm's shear (the anvil blows that way), as a bearing from the local east.
        vec3  eastW = cos(tw.b.w) * eastW0 + sin(tw.b.w) * northW0;
        // The storm here (the mid layer gives way to its towers and rises over the storm, cv2Field).
        // (Capped by the drawn climb squared like the storm cumulus below: on the strength alone the mid layer's deck rose
        // over a young storm in ~2 sim min, a flat plate standing in one frame at 5 min/s once the mound no longer hid it.)
        float capH = cv2TowerHeightCap(tw.c);
        storm = max(storm, min(str, capH * capH) * (1.0 - smoothstep(0.6 * limM, limM, dhL)));
        float Rc   = Rb * mix(0.7, 1.3, hS) * mix(0.8, 1.0, smoothstep(0.1, 0.6, str)) * mix(0.75, 1.0, role);
        // The storm cumulus around it (review 5), tapered to zero before the tower's reach. Both it and the tower's
        // height are capped by the drawn climb (cv2TowerHeightCap, 2026-11-03; the mound by its square, ~linear early
        // on the cubic ease-out): on the strength alone the mound rose
        // to the storm-cumulus top in ~2 sim min and the column to the anvil in ~3 (issue 20261030_210137).
        prox = max(prox, min(smoothstep(0.05, 0.3, str), capH * capH) * (1.0 - smoothstep(1.1 * Rc, 1.1 * Rc + cuReach, dhL))
                         * (1.0 - smoothstep(0.7 * limM, limM, dhL)));
        // The rain core (review 22): under the dominant tower's BODY, a little longer downwind (it leans that way).
        // It was an ellipse 2.5x longer downwind, out under the anvil where no cloud stood below it: a sheet of rain
        // hanging from nothing (issue 20261022_233857). The forward flank's rain now falls from the deck the weather
        // cube puts there (cloud_v2_weather.comp stormStamp).
        if (cv2.rain.x > 0.0 && hb < kCv2RainCoreUpM) {
            float dom = smoothstep(0.8, 1.0, smoothstep(0.02, 0.6, str) * role) * smoothstep(0.1, 0.5, str);
            float al  = dot(dh, eastW);
            float dR  = length(vec2(length(dh - eastW * al), al > 0.0 ? al * 0.8 : al));
            gCv2RainCore = max(gCv2RainCore, dom * (1.0 - smoothstep(0.2 * Rc, 0.9 * Rc, dR)));
        }
        if (!colH) continue;
        // A weaker tower is SHORTER, not thinner: its top sinks from under the anvil (full strength)
        // to its base (at the 0.02 cutoff), so at a storm's edge towers settle into the cumulus as
        // short, wide mounds. Floored at 0.7 of its radius at full height it vanished at the cutoff (a
        // flat crescent wall, pass 18); shrunk in radius instead it stood as a thin straw (user, pass 19).
        // Only the ones reaching the anvil get the waist, the flared head and the dome. With storm objects a
        // tower's strength is its LIFECYCLE: it rises from the cumulus, reaches the anvil, and sinks back.
        float hK   = min(smoothstep(0.02, 0.6, str), capH) * role;   // the flanking line steps down, below the anvil
        float topC = base + (lid - 300.0 - base) * hK;   // this tower's top
        float full = smoothstep(0.8, 1.0, hK);
        if (q.h > ((full > 0.0) ? lid + osM + 200.0 : topC + 200.0)) continue;
        float fl   = smoothstep(0.1, 0.35, str) * full;  // only anvil-reaching towers flare
        float zeta = hb / max(topC - base, 300.0);
        // Lean downwind with height, and the head blown further downwind under the lid.
        // (Head drift for anvil-reaching towers only: a short tower's zeta passes 0.55 below the
        // search's mid-height switch, and its drifted top was cut along a horizontal seam, pass 20.)
        vec3  dhz  = dh - eastW * (0.25 * max(hb, 0.0) * cv2.form.y + cv2.column2.z * cv2TowerDriftK(tw.c) * smoothstep(0.55, 1.0, zeta) * full);
        float d    = length(dhz);
        // The profile: a wide flat base (the inflow), a waist through the middle, a head flaring under
        // the lid that closes over INSIDE the anvil (by hc + 500 m), and a small overshooting dome over
        // the core. The head used to close over the last 5% of the span, right at the lid: a plate tens
        // of km wide and ~500 m high standing above the anvil — flat enough that the march steps drew
        // contour rings on it, and from orbit every tower was its own dome on the shield (user snaps 3-4).
        float rW   = Rc * mix(1.0, cv2.column2.x, full);
        float r    = mix(Rc, rW, smoothstep(0.03, 0.5, zeta));
        // The flared head's width x the storm's own anvil factor (c.z: it spreads as the storm matures, wider for
        // supercells and organised multicells; the head drift likewise, c.w).
        r += (Rc * cv2.column2.y * cv2TowerAnvilK(tw.c) - rW) * smoothstep(0.62, 0.94, zeta) * fl;
        // The head rounds off over 1.5 km and stays 300 m inside the anvil: only the anvil's own lid,
        // lit as a deck, shows from above. A head closing over 500 m at the lid stood proud of it as a
        // flat plate tens of km wide: contour rings from the march steps, a moat around it, and dark
        // from orbit (a grazing Sun's light-march ray skims through a plate; user snaps 1, 3 and 4).
        // (Up to 3 km, half the tower: over 1.5 km a flanking tower's top read as a flat box, review 4.)
        float rnd  = min(full > 0.5 ? 1500.0 : 3000.0, 0.5 * max(topC - base, 1.0));   // the top rounds off over this
        // The overshooting top (issue 20261105_201719): the head's own top swells up through the lid over the core, a broad
        // low mound (~0.55 Rc across) carrying the head's lobes; only the stronger cores (about a third), each to its own
        // height (with every tower doming through, the shield from orbit was an even grid of dots, pass 16). It was a
        // separate dome (0.35 Rc, 1 km high, its lobes damped): a smooth cap that read as a mushroom on the lid.
        float osS  = smoothstep(0.6, 0.9, hO) * mix(0.5, 1.0, smoothstep(0.3, 0.8, str));
        float sw   = (300.0 + osM * osS) * smoothstep(0.0, 0.3, osS) * full * cv2SqC(max(1.0 - cv2SqC(d / (0.55 * Rc)), 0.0));
        float zh   = (q.h - (topC + sw - rnd)) / rnd;
        // How fast the margin changes as the head's top surface is raised (per metre): the lift below moves the top
        // vertically (a margin moves the flat top of a 20-km head by metres, as the cumulus domes, liftK).
        float liftG = r / Rc * min(max(zh, 0.0) * inversesqrt(max(1.0 - cv2SqC(max(zh, 0.0)), 0.1)), 3.0) / rnd;
        r *= sqrt(max(1.0 - cv2SqC(max(zh, 0.0)), 0.0));
        r -= 10.0 * max(q.h - (topC + sw), 0.0);   // over the top the margin falls with height (cv2StormGeom)
        r *= 0.9 + 0.1 * smoothstep(0.0, 0.04, zeta);       // the base's rim curls up
        // Not a cylinder (review 4: "smokestacks"): the outline bulges into a few turrets whose places
        // turn with height, so the tower reads as a heaped cumulus mass. Low angular orders only, and
        // within ~23% so the lattice search still covers every tower.
        float ang;
        {
            vec3  nW  = cross(wd, eastW);
            ang = atan(dot(dhz, nW), dot(dhz, eastW));
            r *= 1.0 + 0.15 * sin(3.0 * ang + 6.2832 * hS + 2.5 * zeta) + 0.08 * sin(5.0 * ang + 6.2832 * hO - 4.0 * zeta);
        }
        float mC   = (r - d) / Rc;
        // ITS top over THIS point (the swell's surface here, else the head's): with lid + osM for every tower, every anvil
        // sample in a tower's footprint was shaded as if under 800 m more cloud (dark pits, user snap 3, pass 17).
        if (mC > best) { best = mC; bestZeta = zeta; bestTop = topC + sw; bestRc = Rc; bestFull = full; bestAng = ang + tw.b.w; bestLiftG = liftG; }
        // Under the head: the anvil thickens toward the column (a wide, downwind-stretched footprint),
        // tapered to zero before the search's limit (or it too would be cut along the lattice).
        if (inAnvil) {
            vec3  dn2  = dh - eastW * (cv2.column2.z * cv2TowerDriftK(tw.c) + 4000.0);
            float al   = dot(dn2, eastW);
            float ac   = length(dn2 - eastW * al);
            // Sized to fall to ~1% by the search's limit: at 4 radii along the wind it was ~48 km for
            // a 12 km tower, and a 3.6 km hang dropped to nothing over the last few km before limM —
            // a cliff in the anvil's underside (user snap 1, pass 17).
            float sa2  = cv2SqC(min(4.0 * Rc, max(limM - cv2.column2.z * cv2TowerDriftK(tw.c) - 4000.0, 0.3 * limM) / 2.2));
            float sc2  = cv2SqC(min(2.0 * Rc, limM / 2.2));
            near = max(near, fl * cv2TowerSpread(tw.c) * str * exp(-(al * al) / sa2 - (ac * ac) / sc2)
                             * (1.0 - smoothstep(0.7 * limM, limM, dhL)));
        }
    }
    o.near = near;
    o.storm = storm;
    o.prox = prox;
    if (!colH) return o;
    float fpFade = mix(1.0, 0.3, smoothstep(300.0, 2000.0, fpM));
    // Cauliflower all the way up; flatter at the base (the condensation level).
    // A head's top under the anvil is smooth: its lobes and erosion fade out over its last ~1.2 km. Under
    // the anvil's thin lid (300 m) the lumps and the cracks between them showed through as a cell
    // pattern over the whole shield (user snap 3, pass 17). Sinking the heads 900 m hid them too, but
    // rays then crossed 600 m more anvil before stopping: +15 ms from above.
    // "Anvil puffiness" (anvil3.x, 2026-10-22): that fade was for the map-fed shield's lid, which is off by default; with
    // the heads as the anvils it left them smooth plates of another material (the user: "very sharp, an entirely
    // different material", pixel noise on the smooth tops). The fade now applies only under a shield.
    float puff    = clamp(cv2.anvil3.x, 0.0, 2.0);
    float headK   = smoothstep(0.5, 0.75, bestZeta) * bestFull;                    // in an anvil-reaching tower's head
    float headTopE = smoothstep(lid - 1500.0, lid - 500.0, q.h);   // the erosion keeps it: cracks on the top read as rock
    float headTop  = headTopE * ((cv2.storm.z > 0.0) ? 1.0 : clamp(1.0 - puff, 0.0, 1.0));
    // The head has its own lobes ("Cb head lobes", motion.z; review 5), x (1 + 1.5 puff).
    float A  = mix(cv2.column2.w, cv2.motion.z * (1.0 + 1.5 * puff), headK) * fpFade * mix(0.25, 1.0, smoothstep(0.0, 0.12, bestZeta))
             * (1.0 - 0.85 * headTop);
    float liftA = puff * cv2.anvil3.y * headK * bestLiftG * fpFade;              // the top's lift, in margin units per unit lobe
    // Before the fetches: the lobes add at most ~0.75 x 2A in practice (the low layer's bound). A fixed
    // -0.6 fetched the storm noise through a shell 0.6 radii deep around every tower (7 km at 12 km).
    // "Cb tower fine lobes" (cu2.x): the cumulus-scale lobes ON the storm-scale ones, as a displacement in metres
    // (kCv2ColFineM x the setting), strongest on the big lobes' crowns; they fade out under the anvil's lid with the
    // rest. With the storm-scale volume alone (lobes of 2.5-10 km at the user's 12x) a tower's wall was one smooth
    // surface, "a different material" from the cumulus around it (issue 20261012_235712 shots 4, 6, 8).
    float Af = cv2.cu2.x * (kCv2ColFineM / bestRc) * mix(1.0, 0.3, smoothstep(100.0, 800.0, fpM))
             * mix(0.25, 1.0, smoothstep(0.0, 0.12, bestZeta)) * (1.0 - 0.85 * headTop);
    if (best + A * 1.5 + Af * 0.8 + liftA * 0.4 <= 0.0) return o;
    // The lobes FLOW with the tower (2026-10-10): up its stalk and, in an anvil-reaching tower's head, outward
    // from its axis -- the updraft spreading under the lid. The noise is read displaced against the flow by
    // up to kCv2ColFlowSpan of its period, at two phases half a cycle apart, cross-faded (the flow-map trick
    // the weather evolution uses: a displacement that only ever grew would shear the volume without bound,
    // and one that wrapped would pop), the blend's lost contrast put back. Until then the towers read the
    // storm volume at the wind's anchor, a slide along ONE direction of the drifted ECEF frame through towers
    // that stand still in it: wherever that direction points down, the lobes sank down the columns.
    vec3  colX  = cv2.anchorCol.xyz + cv2Drift(q.rSeaE) * cv2.anchorStorm.w;
    vec3  colF  = normalize(mix(wd, cos(bestAng) * eastW0 + sin(bestAng) * northW0, smoothstep(0.5, 0.85, bestZeta) * bestFull)) * kCv2ColFlowSpan;
    float colPh = cv2.anchorCol.w;
    float colW  = 1.0 - abs(2.0 * colPh - 1.0);
    float colL  = cv2Lod(fpM, cv2.anchorStorm.w);
    // (The outward direction is rebuilt from ONE carried float, its bearing: carrying the vector out of the tower
    // loop, like a second inlined copy of the smooth fetch, flipped the march to 222 registers.)
    // (One fetch site in a loop: a second inlined copy of the smooth fetch flipped the march to 222 registers.)
    // (The third pass of the same fetch site is the fine volume: the storm coordinates x the storm scale ROUNDED --
    // an anchored coordinate may only be multiplied by an integer, or the lobes jump when the observer crosses a
    // period of the storm volume -- without the flow: the small lobes stay put on the big ones that carry them.)
    vec4  s  = vec4(0.0), sF = vec4(0.0);
    [[dont_unroll]] for (int k = 0; k < 3; ++k) {
        vec4 sk = cv2ShapeSmooth((k < 2) ? colX - colF * fract(colPh + 0.5 * float(k)) : colX * floor(cv2.storm.x + 0.5) + vec3(0.31, 0.57, 0.13),
                                 (k < 2) ? colL : cv2Lod(fpM, cv2.anchorStorm.w * floor(cv2.storm.x + 0.5)));
        if (k < 2) s += sk * ((k == 0) ? colW : 1.0 - colW); else sF = sk;
    }
    // (Leaning on the finer Worley set, B: lobes of 1.3-5 km at 12x, the turrets a tower is built of.)
    float lobes = ((s.g * 0.3 + s.b * 0.55 + s.a * 0.15) - 0.47) * inversesqrt(colW * colW + (1.0 - colW) * (1.0 - colW));
    float lobF  = (sF.g * 0.6 + sF.b * 0.25 + sF.a * 0.15) - 0.47;
    float m  = best + A * lobes * 2.0 + Af * lobF * 2.0 * (0.5 + 1.3 * clamp(lobes + 0.12, 0.0, 0.5))
             + liftA * max(lobes + 0.4 * lobF + 0.12, 0.0);   // billows rise from the top; troughs dug into it read as holes
    // The surface ramps in over ~300 m whatever the tower's size (x the radius, 0.2 of it: 2.4 km of
    // thin fog around a 12 km tower, which every ray marched through lit sample by sample before it
    // turned opaque — the towers cost ~20 ms inside a storm, and at any density).
    // (A head's edge ramps in over up to ~800 m with puffiness: its ice thins out over a few hundred metres, the knife
    // edge read as another material.)
    float Ph = clamp(m * bestRc / (300.0 + 500.0 * puff * headK), 0.0, 1.0) * smoothstep(0.0, 120.0, hb + 150.0 * lobes);
    if (Ph <= 0.0) return o;
    float d  = Ph * mix(0.75, 1.0, s.r);
    if (detailAmt >= 0.0) {
        float df = 0.45;
#ifdef CV2_DETAIL_BINDING
        if (detailAmt > 0.0) {
            // (Without the wind's slide, like the lobes: the cracks stay with the tower and the lobes rise through them.)
            vec4 dd = textureLod(cv2DetailTex, cv2.lightning2.yzw + cv2Drift(q.rSeaE) * cv2.anchorStormDetail.w,
                                 cv2Lod(fpM, cv2.anchorStormDetail.w));
            df = mix(0.45, dd.r * 0.75 + dd.g * 0.25, detailAmt);
        }
#endif
        // Bite the cracks between the lumps, on the surface (deep inside, form.z of it).
        float erode = (1.0 - df) * 0.5 * cv2.look.z * cv2.storm.y * mix(1.0, cv2.form.z, smoothstep(0.35, 0.85, d))
                    * (1.0 - headTopE);
        d = clamp((d - erode) / max(1.0 - erode, 1e-3), 0.0, 1.0);
        if (d <= 0.0) return o;
    }
    d = min(d * mix(cv2.extra.x, 1.0, smoothstep(150.0, 1500.0, fpM)), 1.0);
    float zC = clamp(bestZeta, 0.0, 1.0);
    // The height share the LIGHTING reads (light from below x (1 - hf), the ground bounce x (1 - hf)^2): in an anvil-
    // reaching tower's flared head it is measured in the head's own band (0 at zeta 0.7, where the overhang's underside
    // is), so the head's underside is lit from below as a cloud's base is (2026-10-24, issue 20261023_230636 "Anvil
    // darkness": with the whole tower's zeta, 0.75-0.9 there, it took ~0 of the light from below and read near black,
    // in blotches between the shield's lit underside). Its top (zeta -> 1) is unchanged. ((zeta - 0.6) / 0.4 left the
    // blotches; smoothstep(0.8, 1) lit the whole underside one flat grey.)
    o.hf    = clamp(mix(zC, (zC - 0.7) * (1.0 / 0.3), smoothstep(0.5, 0.7, zC) * bestFull), 0.0, 1.0);
    o.topH  = bestTop;
    o.sigma = d * mix(0.6, 1.0, smoothstep(0.0, 0.3, zC)) * cv2.types[4].shape.x * cv2.look.y * cv2.column.x;
    return o;
}

// presA: 0..1, how much anvil shield this column holds (its outline strength, height-independent):
// the high layer gives way to it (the anvil IS the high cloud around a storm).
// With storms through the cumulus field (cv2.stormU.x) the shield's PLATE is the low field's (cv2StormGeom); this draws
// only its thin VEIL beyond the plate (gCv2AnvVeil: the frayed outline, a cyclone's outflow cirrus), as thin ice.
bool  gCv2AnvVeil = false;
float gCv2PlateA  = 0.0;   // the plate's presence here (cv2StormGeom): the veil gives way to it
// cv2StormGeom's shield walk, reused by the veil (one walk a field read): x strength, y thickness, z age, w u (radii)
bool  gCv2ShSet = false;
vec4  gCv2Sh    = vec4(0.0);
float cv2AnvilSigmaP(CV2Pos q, float fpM, float colNear, bool wantPres, out float hfA, out float topA, out float presA)
{
    hfA = 0.0; topA = 0.0; presA = 0.0;
    if (cv2.storm.z <= 0.0 || q.h < 5000.0) return 0.0;
    vec3  wd     = cv2Drift(q.dirE);
    float top    = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * cv2Tropo(wd) - 250.0;
    // Around a column's head the shield hangs lower (the mushroom's underside): up to 1.2 km more.
    // (3 km, and the 3 km shield, swallowed the towers: from the side a shield on short stubs.)
    float hang   = cv2.anvil2.y * colNear;
    // The shield's band; below it, down through the cirrus layer's band, only its PRESENCE is wanted
    // (the high layer gives way under an anvil, cv2Field).
    bool  inBand = q.h <= top && q.h >= top - cv2.anvil2.x * 1.2 - 600.0 - hang;
    if (q.h > top || (!inBand && (!wantPres || q.h < 0.66 * (top + 250.0)))) return 0.0;
    // Fed by the towers: the weather read at ~10 km (mip 1), where it is cumulonimbus and well covered,
    // here and 12 / 25 / 40 km upwind (the outflow is blown downwind, so a point downwind of a core is
    // under its anvil). The first cut read one 30 km-blurred texel 25 km upwind: only a storm region
    // hundreds of km across got an anvil (typically one on Earth), and it did not sit on its towers.
    // With storm objects the shield is the STORMS' (cv2ShieldAt, 2026-10-23): one per storm, spread downwind by its
    // anvil-reaching towers and outliving them as it drifts and thins. Fed by the map's cumulonimbus typing, shields
    // stood over map regions with no tower under them (issue 20261023_002905 shot 3: "stranded anvils").
    float stormA = 0.0, shThick = 1.0, shAge = 0.0, shU = 9.0, shS = 0.0;
    bool  shOn   = cv2ShieldsOn();
    // (The veil inside the plate: nothing to draw, the cirrus gives way. Before the walk and the fetches. It fades out
    // across the plate's frayed outline, presence 0.42-0.55, where the plate's lobes stand as ragged fragments; overlapping
    // the solid plate (to 0.65) its thin-ice share relit the plate's edge, a ring drawn round its inside. The cirrus gives
    // way from the same fade, continuous with the plate's presA = 1.)
    float plP = gCv2AnvVeil ? smoothstep(0.3, 0.55, gCv2PlateA) : 0.0;
    presA = plP;
    // (storm-above, 2026-11-05: to 0.66, not 0.55. The plate is a 150-m wedge with a soft skin at its outline (presence 0.5)
    // and reaches its density by ~0.6; the veil gone by 0.55 left a gap between them, where the shadowed low cloud showed
    // through: the dark line round every anvil from orbit, the "crater rim". Lit as the plate is (the deck's slant path,
    // below), the veil no longer relights a ring inside the plate.)
    if (gCv2AnvVeil && gCv2PlateA >= 0.66) { presA = 1.0; return 0.0; }
    if (shOn) {
        if (gCv2ShSet) { shS = gCv2Sh.x; shThick = gCv2Sh.y; shAge = gCv2Sh.z; shU = gCv2Sh.w; }
        else shS = cv2ShieldAt(wd, shThick, shAge, shU);
        stormA = shS;                                   // (for the early out: the outline is drawn below)
    } else {
        vec3  eastW  = vec3(-wd.y, wd.x, 0.0) * inversesqrt(max(dot(wd.xy, wd.xy), 1e-6));
        float span   = max(cv2.cover.y - cv2.cover.x, 1e-3);
        vec3  wF     = cv2FlowWeatherDirAt(q);                    // the towers' (flowed) map
        [[dont_unroll]] for (int k = 0; k < 4; ++k) {
            float off  = (k == 0) ? 0.0 : (k == 1) ? 12000.0 : (k == 2) ? 25000.0 : 40000.0;
            float fall = (k == 0) ? 1.0 : (k == 1) ? 0.95 : (k == 2) ? 0.85 : 0.65;
            vec4  wk   = textureLod(cv2WeatherTex, wF - eastW * (off / R_EARTH), CV2_WX_LOD(max(1.0, gCv2WxLod)));
            float ck   = clamp((wk.r * cv2.look.x - cv2.cover.x) / span, 0.0, 1.0);
            stormA = max(stormA, smoothstep(0.72, 0.9, wk.g) * smoothstep(0.3, 0.7, ck) * fall);
        }
    }
    if (max(stormA, colNear) <= 0.0) return 0.0;
    // (The frayed outline below is 0 past 1.25 / 0.8 of the radius whatever the noise (the fray is floored at 0.8): no
    // fetches there. Exact; the cluster's cloud march -0.2 ms.)
    if (shOn && shU * 0.8 >= 1.25 && colNear <= 0.0) return 0.0;
    vec4  cl, sh;
    float sh3b = 0.45;
#ifndef SKY_LITE
    // (storm3, 2026-11-05) Storms through the cumulus field: the veil beyond the plate reads its fray from ONE fetch, the
    // plate's fibres (cv2AnvilFibre: the shape volume stretched along the wind), not three (the cluster field and two
    // storm-lobe octaves). The veil was ~30% of the cloud march at issue 111947's eye (11 km, in the anvil band): -7.7 of
    // 26 ms knocked out, -4.7 of 32 looking down on the storm from 30 km. Its outline and lid now fray into fibres, as
    // the plate's edge does. (Its Perlin channel spreads as the cluster field's does, +-0.06.)
    if (gCv2AnvVeil) {   // (not also on "Anvil fibres": a run-time choice of the two put the march at 253 registers)
        float lodF;
        sh   = cv2AnvilFibreTex(cv2Drift(q.dirE), q.h, fpM, 0.25, lodF);
        cl   = vec4(sh.a);
        sh3b = sh.g;
    } else
#endif
    {
        cl   = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w,
                          cv2Lod(fpM, cv2.anchorCluster.w));
        sh   = cv2ShapeSmooth(cv2.anchorStorm.xyz + cv2Drift(q.rSeaE) * cv2.anchorStorm.w,
                              cv2Lod(fpM, cv2.anchorStorm.w));
        // (+ an octave three times finer of the storm lobes; never below 0.8, or the noise would reach past the radius the
        // shield is binned to, 1.6.)
        if (shOn) sh3b = cv2ShapeSmooth((cv2.anchorStorm.xyz + cv2Drift(q.rSeaE) * cv2.anchorStorm.w) * 3.0,
                                        cv2Lod(fpM, 3.0 * cv2.anchorStorm.w)).b;
    }
    // A storm shield's outline, frayed at two scales (the cluster field, the storm lobes; more as it ages into cirrus):
    // its capsule's clean profile drew smooth white pills from orbit.
    if (shOn) {
        float fray = 1.0 + mix(6.0, 7.5, shAge) * (cl.a - 0.5) + 2.4 * (sh.b - 0.45) + 1.8 * (sh3b - 0.45);   // (the cluster fBm spreads only +-0.06)
        stormA = shS * (1.0 - smoothstep(0.25, 1.25, shU * max(fray, 0.8)));
    }
    stormA = max(stormA, colNear);
    if (stormA <= 0.0) return 0.0;
    // (The cluster field's fray at +-0.35 broke a storm's shield into fragments away from it: gentler for shields.)
    float a0     = stormA + (cl.a - 0.5) * (shOn ? 0.15 : 0.7);
    if (a0 <= -0.15) return 0.0;                        // the finer fray below adds at most ~0.2
    // The outline frayed at the storm-lobe scale too: on the cluster Perlin alone it was a smooth
    // ellipse, one weather texel's blur. Gently (review 5): an anvil is spreading ice, smooth and
    // diffuse, thinning out at its edge; frayed at 0.45 and cut over 0.05-0.35 it was a lumpy sheet.
    float a      = a0 + (sh.b - 0.45) * 0.15;
    // (From 0 at the cutoff: from 0.0, the outline at a = 0.05 kept ~2% of the density, and at "Anvils" 8 a view along
    // the shield's edge crossed tens of km of it: a hard arc, issue 20261023_002905 shot 1.)
    presA = max(plP, smoothstep(0.05, 0.6, a));
    if (a <= 0.05 || !inBand) return 0.0;
    float thick  = cv2.anvil2.x * clamp(a, 0.0, 1.0) * shThick + hang; // thickest over the storm, thin at its edge
    float za     = (q.h - (top - thick)) / thick;
    if (za <= -0.2) return 0.0;
    float under  = smoothstep(0.0, 0.5, za + (sh.g - 0.45) * 0.3);
    // The lid is flat but not blank: low domes of the storm-lobe scale, highest over the core
    // (overshooting tops), ~ +-8% of the thickness.
    float lid    = 1.0 - smoothstep(0.93, 1.0, za - (sh.g - 0.45) * 0.3 * a);
    float edge   = smoothstep(0.05, 0.6, a);   // (its own, not the plate's give-way in presA)
    hfA  = clamp(za, 0.0, 1.0);
    topA = top;
    // An aged (orphan) shield is thinner ice.
    return edge * edge * under * lid * mix(0.85, 1.0, sh.r) * 0.01 * cv2.storm.z * mix(1.0, 0.5, shAge)   // "Anvils" is its density
         * (gCv2AnvVeil ? 1.0 - smoothstep(0.46, 0.66, gCv2PlateA) : 1.0);
}

float cv2AnvilSigma(CV2Pos q, float fpM, float colNear, out float hfA, out float topA)
{
    float presA;
    return cv2AnvilSigmaP(q, fpM, colNear, false, hfA, topA, presA);
}

// Debug view 7: when gCv2DbgWant is set, cv2Field records the density each layer added (low incl.
// rain, mid, anvil + Cb columns, high) in gCv2Dbg. The march used to call the layer functions a second
// time for it: every extra inlined copy of the field costs every sample registers (perf sprint).
bool gCv2DbgWant = false;
vec4 gCv2Dbg     = vec4(0.0);

// THE cloud field: the low system (stratus .. cumulonimbus, nimbostratus), the mid layer, the anvils
// and the high layer (cirrus family).
// ── Fog and dust (2026-09-29; replaced v1's fogMarchCS, a global 1.4 km noise haze) ──────────────
// Both follow the weather cube. They are NOT layers of cv2Field: every addition to the march's main loop
// (even an unused struct member) flipped cloud_v2_march.comp to ~224 registers, +19%; the march gives them
// a short march of their own after the clouds' (its state is dead by then), composited by distance.
// FOG: a layer over the SMOOTHED ground (cv2Ground, ~15 km): valleys below it fill deeper, ridges stand
// out of it. Radiation fog under a clear sky at night in valleys and low ground (it forms through the
// night and burns off as the Sun climbs past ~17 deg), advection / sea fog near water under a stratiform
// regime, and mist in rain; patchy on the cluster field. Lit like a cloud deck.
// DUST: over dry land (the map clear over ~80 km, not rain, not sea), in plumes on the coarse cluster
// field, falling off with height (scale height fog2.x). Returns the fog's extinction; dustS the dust's.
// A smooth value noise on the unit sphere's direction (float is fine at these ~200-1000 km scales).
float cv2DirNoise(vec3 p)
{
    vec3  i = floor(p), f = p - i;
    vec3  u = f * f * (3.0 - 2.0 * f);
    float a[8];
    for (int k = 0; k < 8; ++k) {
        uvec3 c = uvec3(ivec3(i) + ivec3(k & 1, (k >> 1) & 1, k >> 2));
        uint  h = c.x * 73856093u ^ c.y * 19349663u ^ c.z * 83492791u;
        h = (h ^ (h >> 16)) * 0x7feb352du;
        h = (h ^ (h >> 15)) * 0x846ca68bu;
        a[k] = float((h ^ (h >> 16)) & 0xFFFFu) / 65535.0;
    }
    return mix(mix(mix(a[0], a[1], u.x), mix(a[2], a[3], u.x), u.y),
               mix(mix(a[4], a[5], u.x), mix(a[6], a[7], u.x), u.y), u.z);
}

// ICE FOG / DIAMOND DUST (2026-09-29, user review): over the ice sheets (Antarctica, Greenland's high
// interior, the high Arctic's land) under a clear sky, a thin haze of ice crystals in the lowest few
// hundred metres (scale height kIceFogH), patchy on the cluster field. It carries the ice optics (halos,
// sundogs, arcs, pillars: the fog march in cloud_v2_march.comp). fog2.w = amount, sunE.w = its
// extinction at the ground (1/m). iceS = its extinction here; the caller integrates its height profile.
const float kIceFogH = 250.0;

float cv2FogDust(CV2Pos q, float fpM, out float dustS, out float fogTopH, out float fogHf, out float dustAgl,
                 out float iceS)
{
    dustS = 0.0; fogTopH = 0.0; fogHf = 0.0; dustAgl = 0.0; iceS = 0.0;
    if (cv2.fog.x <= 0.0 && cv2.fog.w <= 0.0 && cv2.fog2.w <= 0.0) return 0.0;
    float gF  = cv2Ground(q.dirE);
    float agl = q.h - gF;
    float topMax = max(max((cv2.fog.x > 0.0) ? 1.6 * cv2.fog.y : 0.0, (cv2.fog.w > 0.0) ? 4.0 * cv2.fog2.x : 0.0),
                       (cv2.fog2.w > 0.0) ? 6.0 * kIceFogH : 0.0);
    if (agl > topMax) return 0.0;
    vec3  wF   = cv2FlowWeatherDirAt(q);
    vec4  w1   = textureLod(cv2WeatherTex, wF, CV2_WX_LOD(max(1.0, gCv2WxLod)));
    vec4  w4   = textureLod(cv2WeatherTex, wF, CV2_WX_LOD(4.0));
    float span = max(cv2.cover.y - cv2.cover.x, 1e-3);
    float cov1 = clamp((w1.r * cv2.look.x - cv2.cover.x) / span, 0.0, 1.0);
    float cov4 = clamp((w4.r * cv2.look.x - cv2.cover.x) / span, 0.0, 1.0);
    float sea  = 1.0 - smoothstep(5.0, 60.0, gF);                  // the coast and the sea
    float sig  = 0.0;
    if (cv2.fog.x > 0.0 && agl < 1.6 * cv2.fog.y) {
        vec4  cl    = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w,
                                 cv2Lod(fpM, cv2.anchorCluster.w));
        float sunS  = dot(q.dirE, cv2.sunE.xyz);                   // sin of the Sun's elevation here
        float night = 1.0 - smoothstep(0.0, 0.2, sunS);            // burns off by ~12 deg of Sun
        float gC    = textureLod(cv2WeatherTex, q.dirE, CV2_WX_LOD(3.5)).a * 8000.0;   // the ground over ~80 km
        float valley = smoothstep(20.0, 400.0, gC - gF);          // lower than its surroundings: cold air pools
        float strat = cov1 * (1.0 - smoothstep(0.35, 0.55, w1.g));  // an overcast, stratiform regime
        // Radiation fog: a clear or broken night sky cools the ground; it pools in valleys (and on low
        // ground by the sea). Sea / advection fog: the marine layer, on the coast and at sea under a
        // stratiform regime, day or night. Mist in rain. (The first cut also made fog under ANY stratiform
        // regime inland: the Sahara at noon under fog patches, the Po plain white at 15 deg of Sun.)
        float rad   = night * (1.0 - smoothstep(0.3, 0.8, cov1)) * max(valley, 0.5 * sea);
        float pot   = max(max(rad, sea * strat), 0.4 * w1.b) * cv2.fog.x;
        // Patches on the cluster field (the baked Perlin is 0.50 +- 0.057: x 8.8 spans +-1 over 2 sd).
        float n01   = clamp(0.5 + 0.5 * ((cl.a - 0.5) * 8.8 + 0.5 * (cl.r - 0.5) * 4.4), 0.0, 1.0);
        float pres  = smoothstep(0.3, 0.7, pot * (0.4 + 1.2 * n01));
        // Its top undulates with the low cloud's shape noise (~2 km): a flat sheet read as a painted plane.
        float sN    = textureLod(cv2ShapeTex, cv2.anchorShape.xyz + cv2Drift(q.rSeaE) * cv2.anchorShape.w,
                                 cv2Lod(fpM, cv2.anchorShape.w)).r;
        float top   = cv2.fog.y * (0.5 + pres) * (0.6 + 0.8 * sN);
        sig     = cv2.fog.z * pres * (1.0 - smoothstep(0.55 * top, top, agl));
        fogTopH = gF + top;
        fogHf   = clamp(agl / max(top, 1.0), 0.0, 1.0);
    }
    if (cv2.fog.w > 0.0) {
        vec4  clC   = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w,
                                 cv2Lod(fpM, cv2.anchorCluster.w) + 2.0);
        float dry   = (1.0 - smoothstep(0.02, 0.25, cov4)) * (1.0 - sea) * (1.0 - clamp(w1.b * 3.0, 0.0, 1.0));
        float plume = smoothstep(0.42, 0.68, clC.a);
        // Regions (~500-1500 km): dry land is not all equally dusty — but a GENTLE variation. A uniform
        // level read as one flat veil (user snapshot 9), and hard-edged regions times hard-edged plumes
        // read as distinct blobs scattered over the land (user review 2, snapshot 2).
        float reg   = 0.7 * cv2DirNoise(q.dirE * 5.0) + 0.3 * cv2DirNoise(q.dirE * 15.0 + 7.3);
        float region = 0.3 + 0.7 * smoothstep(0.3, 0.8, reg);
        dustAgl = max(agl, 0.0);
        dustS = cv2.fog2.y * cv2.fog.w * dry * region * (0.35 + 0.65 * plume) * exp(-dustAgl / cv2.fog2.x);
    }
    if (cv2.fog2.w > 0.0) {
        float latD = degrees(asin(clamp(q.dirE.z, -1.0, 1.0)));
        // Antarctica: the ice shelves read ~0 m in the DEM, so "not the sea" cut the ice fog at every grounding
        // line (a hard arc from 180 km over the Ronne shelf, review 14). South of ~78 S everything is ice; north
        // of it the land test uses the regional (~80 km) ground, so a coast is a gradient, not an edge.
        float seaR = 1.0 - smoothstep(5.0, 120.0, textureLod(cv2WeatherTex, q.dirE, CV2_WX_LOD(4.0)).a * 8000.0);
        float antL = max(1.0 - seaR, 1.0 - smoothstep(-80.0, -72.0, latD));
        float ice  = max((1.0 - smoothstep(-72.0, -63.0, latD)) * antL,                          // Antarctica + shelves
                     max(smoothstep(62.0, 70.0, latD) * smoothstep(800.0, 1600.0, gF),          // Greenland
                         smoothstep(70.0, 78.0, latD) * (1.0 - sea)));                            // high Arctic land
        if (ice > 0.0) {
            float clear = 1.0 - smoothstep(0.25, 0.7, cov1);
            vec4  clI   = textureLod(cv2MesoTex, cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w,
                                     cv2Lod(fpM, cv2.anchorCluster.w) + 1.0);
            float patchI = smoothstep(0.40, 0.64, clI.a);
            // REGIONS of its own (~960 km and ~590 km; the dust's frequencies are not reused): one stretch of
            // the ice sheet hazes, the next one barely does. patchI alone (the cluster field at ~30 km) left the
            // ice fog one uniform white film over the whole continent and the ocean south of it, at every amount
            // (issue 20261030_204305: "encroaches too much ... uniformly"; "more variation than the noise scale
            // that's there"). 0.12..1: the thinnest regions keep a trace, none is erased.
            float regI    = 0.78 * cv2DirNoise(q.dirE * 6.64 - 8.47) + 0.22 * cv2DirNoise(q.dirE * 10.86 - 6.04);
            float regionI = 0.12 + 0.88 * smoothstep(0.32, 0.57, regI);
            dustAgl = max(agl, 0.0);
            iceS = cv2.sunE.w * cv2.fog2.w * ice * clear * (0.2 + 0.8 * patchI) * regionI * exp(-dustAgl / kIceFogH);
        }
    }
    return sig;
}

// (The haboobs' dust walls, cv2DustWallSigma, were retired 2026-11-06.)

// -- Storms through the cumulus field (2026-11-04, issue 20261104_111947 "Anvil performance", storm-rework.md) ---------
// The storm objects' towers (with their flared heads: the anvil's mushroom) and shields (the anvil plate spreading
// downwind) as a MARGIN in metres, with no noise of their own: cv2FieldLow joins it to the cumulus' margin and carves
// both with the same billow lobes and billow erosion, from one set of fetches. Until then each was its own density
// function with its own noise (cv2ColumnSigma: 3 shape + 1 detail fetch; cv2AnvilSigmaP: 3 more), summed with the
// cumulus' at every sample: a storm looked like another material, and a thin anvil haze cost a full field read per
// fine step (issue 111947: 36 anvil samples a ray at 11 km). The geometry is cv2ColumnSigma's (the same towers, radii,
// waist, flared head, drift, overshoot, lean, turrets) and cv2ShieldAt's capsules.
float cv2SMax(float a, float b, float k)
{
    float h = max(k - abs(a - b), 0.0) / k;
    return max(a, b) + h * h * k * 0.25;
}
CV2Storm cv2StormGeom(CV2Pos q, float fpM)
{
    CV2Storm g = cv2StormNone();
    gCv2RainCore = 0.0;
    gCv2PlateA   = 0.0;
    gCv2ShSet    = false;
    if (cv2.column.x <= 0.0 || q.h < (cv2.rain.x > 0.0 ? -100.0 : 400.0)) return g;
    vec3  wd    = cv2Drift(q.dirE);
    float tropo = cv2Tropo(wd);
    float top   = cv2.types[4].alt.x + (cv2.types[4].alt.y - cv2.types[4].alt.x) * tropo;
    // An overshooting top swells kCv2DomeU higher than "Cb overshoot" puts it over the old shield's haze: the plate's lid
    // here is a cloud surface with lobes of +-600 m (40% of them), which buried a 140-m swell (the supercell from orbit,
    // 2026-11-04); through the old translucent haze a dense top showed whatever its height.
    const float kCv2DomeU = 600.0;
    if (q.h > top + 50.0 + cv2.anvil2.w + kCv2DomeU + (CV2_STORM_V ? 2000.0 : 0.0)) return g;
    float lift  = cv2Ground(q.dirE) * 0.9;
    float base  = cv2.types[4].alt.x + lift;
    float hb    = q.h - base;
    bool  colH  = hb >= -300.0;
    float lid   = top - 250.0;
    float osM   = cv2.anvil2.w + kCv2DomeU;
    bool  inAnvil = q.h > lid - cv2.anvil2.x * 1.2 - 600.0 - cv2.anvil2.y;
    float best = -1e9, bestTop = 0.0, bestZeta = 0.0, bestFull = 0.0;
    float near = 0.0, prox = 0.0, storm = 0.0, inner = 0.0;
#ifdef CV2_STORMVOL
    uvec2 bin   = CV2_STORM_C ? uvec2(0u) : cv2StormBin(wd);
    // THE CONGESTUS STORMS (storm_model 2): one read of their map, however many storms stand here.
    if (CV2_STORM_C) {
        float rn;
        cv2CongWalk(wd, q.h, fpM, g.mV, gCv2VolSpan, rn, prox, storm);
        gCv2VolBase = gCv2VolSpan.x;
        gCv2VolCap  = false;
        g.idx = 0u;
        if (cv2.rain.x > 0.0 && q.h - gCv2VolSpan.x < kCv2RainCoreUpM) gCv2RainCore = rn;
    } else
    // THE MIXED STORMS (storm_model 3): a lone storm's recording (at most one stands at a place: Catalog::cellsAt) and the map's towers. Where
    // they meet they are one cloud: a smooth union, the material going over from one to the other across it.
    if (CV2_STORM_X) {
        float mR = -1e9, pR = 0.0, gR = 0.0, mC, rn, pC, gC;
        if (bin.y > 0u) cv2VolWalk(bin, wd, q.dirE, q.h, mR, g.idx, g.gap, pR, gR);
        float bR = gCv2VolBase, rR = gCv2RainCore;
        cv2CongWalk(wd, q.h, fpM, mC, gCv2VolSpan, rn, pC, gC);
        gCv2VolBase = pR > 0.0 ? mix(gCv2VolSpan.x, bR, pR / (pR + pC)) : gCv2VolSpan.x;
        gCv2VolCap  = false;
        if (cv2.rain.x <= 0.0 || q.h - gCv2VolSpan.x >= kCv2RainCoreUpM) rn = 0.0;
        gCv2RainCore = max(rR, rn);
        gCv2CgK = mR > -1150.0 ? clamp(0.5 + (mC - mR) / 800.0, 0.0, 1.0) : (rR > rn ? 0.0 : 1.0);
        g.mV  = mR > -1150.0 ? cv2VolSMax(mR, mC, kCv2VolUnion) : mC;
        prox  = max(pR, pC);
        storm = max(gR, gC);
        if (mR <= -1150.0) g.idx = 0xFFFFFFFFu;   // (no recording to read here: cv2VolSkinAt)
    } else
#else
    uvec2 bin   = cv2StormBin(wd);
#endif
#ifdef CV2_STORMVOL
    // THE RECORDED STORMS (storm_model 1): the strongest cell's margin; its cloud is read after the low field's own
    // (cv2FieldLow). A mid or high sheet gives way where the storm itself is (give), not over a circle round it.
    if (CV2_STORM_V) {
        if (bin.y > 0u) cv2VolWalk(bin, wd, q.dirE, q.h, g.mV, g.idx, g.gap, prox, storm);
    } else
#endif
    if (bin.y > 0u) {
        float Rb      = cv2.column.z;
        vec3  eastW0  = vec3(-wd.y, wd.x, 0.0) * inversesqrt(max(dot(wd.xy, wd.xy), 1e-6));
        vec3  northW0 = cross(wd, eastW0);
        float cuReach = cv2.column3.x;
        for (uint k = 0u; k < bin.y; ++k) {
#ifdef CV2_STORM_BINDING
            CV2Tower tw = cv2Towers[cv2StormList[bin.x + k]];
#else
            CV2Tower tw; tw.a = vec4(0.0); tw.b = vec4(0.0); tw.c = vec4(0.0);
#endif
            float str  = tw.a.w;
            if (str <= 0.02) continue;
            float role = tw.b.x;
            float limM = tw.c.x;
            vec3  dv   = (wd - tw.a.xyz) * R_EARTH;
            vec3  dh   = dv - wd * dot(dv, wd);
            float dhL  = length(dh);
            if (dhL > limM) continue;
            float hS   = tw.b.y;
            float hO   = tw.b.z;
            vec3  eastW = cos(tw.b.w) * eastW0 + sin(tw.b.w) * northW0;
            float capH = cv2TowerHeightCap(tw.c);
            float Rc   = Rb * mix(0.7, 1.3, hS) * mix(0.8, 1.0, smoothstep(0.1, 0.6, str)) * mix(0.75, 1.0, role);
            // Where the mid layer gives way (cv2Field), 2026-11-10 (issue_20261110_185127 "Storm moats"): over the towers
            // themselves (1.15 Rc: a mid sheet cut a tower as a horizontal belt, pass 20), and, round the share "Storm moat
            // frequency" of the storms (by the dominant tower's seed) when "Storm clear moat" is on, out through the storm's
            // cumulus (Rf, the bake's: 1.15 Rc + "Storm cumulus reach") and THE MOAT past it, the clear subsiding air: "Storm
            // moat width" further, its outer edge feathered over "Storm moat feathering" of it (the bake clears the low
            // field's coverage over the same ring, cloud_v2_weather.comp). It gave way out to 0.6-1.0 of the tower's whole
            // reach (its anvil's, ~50-80 km) whatever the moat: from orbit every storm stood in a dark annulus of the low
            // field's shadowed cumulus where the mid deck had been cut away, "Storm clear moat" 0 or not.
            {
                float Rf  = 1.15 * Rc + max(cuReach, 0.5 * Rc);
                uint  sd  = floatBitsToUint(tw.c.y) * 747796405u + 2891336453u;
                float mo  = (role > 0.9 && float(sd >> 8u) * (1.0 / 16777216.0) < cv2.stormsA.w) ? min(cv2.stormsA.x, 1.0) : 0.0;
                float W   = cv2.stormsA.y;
                float fW  = max(cv2.stormsA.z * W, 1500.0);
                float cut = max(1.0 - smoothstep(0.9 * Rc, 1.15 * Rc, dhL), mo * (1.0 - smoothstep(Rf + W - fW, Rf + W, dhL)));
                storm = max(storm, min(str, capH * capH) * cut * (1.0 - smoothstep(0.85 * limM, limM, dhL)));
            }
            prox = max(prox, min(smoothstep(0.05, 0.3, str), capH * capH) * (1.0 - smoothstep(1.1 * Rc, 1.1 * Rc + cuReach, dhL))
                             * (1.0 - smoothstep(0.7 * limM, limM, dhL)));
            // (2026-11-10, storms: how far INSIDE the storm object's own cumulus this is, its towers' radius + half the reach:
            // there cv2LowA takes the storm's own cumulus ("Storm tower height", fullness, overhang, puffiness), and only the
            // outer half of the reach band, the cumulus round the storm, keeps "Storm cumulus top".)
            inner = max(inner, 1.0 - smoothstep(1.1 * Rc + 0.5 * cuReach, 1.1 * Rc + cuReach, dhL));
            if (cv2.rain.x > 0.0 && hb < kCv2RainCoreUpM) {
                float dom = smoothstep(0.8, 1.0, smoothstep(0.02, 0.6, str) * role) * smoothstep(0.1, 0.5, str);
                float al  = dot(dh, eastW);
                float dR  = length(vec2(length(dh - eastW * al), al > 0.0 ? al * 0.8 : al));
                gCv2RainCore = max(gCv2RainCore, dom * (1.0 - smoothstep(0.2 * Rc, 0.9 * Rc, dR)));
            }
            if (!colH) continue;
            float hK   = min(smoothstep(0.02, 0.6, str), capH) * role;
            float topC = base + (lid - 300.0 - base) * hK;
            float full = smoothstep(0.8, 1.0, hK);
            if (q.h > ((full > 0.0) ? lid + osM + 200.0 : topC + 200.0)) continue;
            float fl   = smoothstep(0.1, 0.35, str) * full;
            float zeta = hb / max(topC - base, 300.0);
            vec3  dhz  = dh - eastW * (0.25 * max(hb, 0.0) * cv2.form.y + cv2.column2.z * cv2TowerDriftK(tw.c) * smoothstep(0.55, 1.0, zeta) * full);
            float d    = length(dhz);
            float rW   = Rc * mix(1.0, cv2.column2.x, full);
            float r    = mix(Rc, rW, smoothstep(0.03, 0.5, zeta));
            // The head flares over a band under its top as thick as the anvil it feeds ("Anvil thickness" x 1.5 + "Anvil
            // hang"), on a TRUMPET (s^2: the tower's wall curves out into the anvil's underside). It flared over zeta
            // 0.62..0.94 on a smoothstep: a third of the tower's height (~3.5 km of a 12-km Cb at any "Anvil thickness"),
            // a cone into a slab with a cliff for a side -- the "anvil heads too thick", "pyramid connection" and "slab
            // anvils" of issues 20261107_125130, 20261106_171931, 20261106_184711 (2026-11-10).
            float hH   = clamp(1.5 * cv2.anvil2.x + cv2.anvil2.y, 600.0, 0.45 * max(topC - base, 300.0));
            float sH   = clamp((q.h - (topC - hH)) / hH, 0.0, 1.0);
            float dF   = (Rc * cv2.column2.y * cv2TowerAnvilK(tw.c) - rW) * (sH * sH) * fl;
            r += dF;
            // oK: the head has flared out past its trunk at this height (2026-12-11, issue_20261211_174239): 0 on the trunk,
            // under the flare, 1 once the trumpet stands out ~2 km (past the lobes' ~1 km), where its underside is open to the
            // ground below. The head's restarted height fraction (hfT, after the loop) is for that overhang only.
            float oK   = smoothstep(0.02 * Rc, 0.1 * Rc, dF);
            float rnd  = min(full > 0.5 ? 1500.0 : 3000.0, 0.5 * max(topC - base, 1.0));
            // The overshooting top (issue 20261105_201719): the head's own top SWELLS up through the lid over the core, a
            // broad low mound (~0.55 Rc across, ~1 km high at most) carrying the head's lobes and bubbles, merging into the
            // plate by the smooth max. It was a separate dome primitive (0.35 Rc, 1 km high, a smooth cap): standing on the
            // flat lid with its lower part in the plate's thin ice it read as a mushroom, a stem under a round cap, popping
            // in as the tower's head reached the lid. hO pulses over the tower's life on the CPU (SatelliteSimWeather.cpp).
            float osS  = smoothstep(0.6, 0.9, hO) * mix(0.5, 1.0, smoothstep(0.3, 0.8, str));
            float sw   = (300.0 + osM * osS) * smoothstep(0.0, 0.3, osS) * full * cv2SqC(max(1.0 - cv2SqC(d / (0.55 * Rc)), 0.0));
            float zh   = (q.h - (topC + sw - rnd)) / rnd;
            r *= sqrt(max(1.0 - cv2SqC(max(zh, 0.0)), 0.0));
            // Over the top the margin falls with height (10 m a metre): r reached 0 there and the margin was -d, the distance
            // from the axis whatever the height, so the lobes (+-1-2 km of margin with "Storm bubbles") stood a pillar ~2 km wide
            // over every axis up to the search's cut (lid + overshoot + 200 m): the mushroom's stem, a flat-topped spire with
            // the overshoot at 0 (issue 20261105_201719).
            r -= 10.0 * max(q.h - (topC + sw), 0.0);
            r *= 0.9 + 0.1 * smoothstep(0.0, 0.04, zeta);
            {
                vec3  nW  = cross(wd, eastW);
                float ang = atan(dot(dhz, nW), dot(dhz, eastW));
                r *= 1.0 + 0.15 * sin(3.0 * ang + 6.2832 * hS + 2.5 * zeta) + 0.08 * sin(5.0 * ang + 6.2832 * hO - 4.0 * zeta);
            }
            float mT   = r - d;
            // A SMOOTH union of the towers (2026-11-10, issue 20261105_233447 "anvils rise and fall directly intersecting one
            // another"): the strongest margin alone met a neighbour's head at the same height in a crease, the seam where one
            // surface's choice (its top, its height fraction) gave way to the other's. Within kU of each other the margins
            // blend into one fillet and the profile follows the blend.
            const float kU = 1500.0;
            float wB   = clamp(0.5 + (mT - best) / kU, 0.0, 1.0);
            bestTop  = mix(bestTop, topC + sw, wB);
            bestZeta = mix(bestZeta, zeta, wB);
            bestFull = mix(bestFull, full * oK, wB);   // (read only by hfT: the restart's weight, x the overhang)
            best     = cv2SMax(best, mT, kU);
            if (inAnvil) {
                vec3  dn2  = dh - eastW * (cv2.column2.z * cv2TowerDriftK(tw.c) + 4000.0);
                float al   = dot(dn2, eastW);
                float ac   = length(dn2 - eastW * al);
                float sa2  = cv2SqC(min(4.0 * Rc, max(limM - cv2.column2.z * cv2TowerDriftK(tw.c) - 4000.0, 0.3 * limM) / 2.2));
                float sc2  = cv2SqC(min(2.0 * Rc, limM / 2.2));
                near = max(near, fl * cv2TowerSpread(tw.c) * str * exp(-(al * al) / sa2 - (ac * ac) / sc2)
                                 * (1.0 - smoothstep(0.7 * limM, limM, dhL)));
            }
        }
    }
    g.near = near; g.storm = storm; g.prox = prox; g.inner = inner;
    float zC = clamp(bestZeta, 0.0, 1.0);
    // The head's height fraction restarts at zeta 0.7 (cv2ColumnSigma's, 2026-10-24) only where the head has flared out
    // over open air (bestFull carries x oK). The head's flare starts at topC - hH (zeta ~0.73-0.77 for a 12-14 km tower),
    // so the restart reached down onto the TRUNK: hf 0 at zeta ~0.63-0.72, with ~9 km of tower below, lit a horizontal band
    // right round the tower from edge to edge as the base a city lights from below (the march's "CITY LIGHT FROM BELOW":
    // depth to the base hf (top - h) / (1 - hf) = 0), issue_20261211_174239 "Odd nightlight bands across anvil clouds".
    float hfT = clamp(mix(zC, (zC - 0.7) * (1.0 / 0.3), smoothstep(0.5, 0.7, zC) * bestFull), 0.0, 1.0);
    // The shield (the strongest capsule over this point): a lens under the lid, thickest over the storm, thin at its
    // edge, hanging lower under a tower's head. Its outline is the margin's zero, frayed by the cumulus lobes.
    float mSh = -1e9, topS = lid, hfS = 0.0, sigS = 0.0, edgeS = 0.0;
    if (cv2.storm.z > 0.0 && cv2ShieldsOn() && q.h > max(5000.0, 0.66 * top)) {   // (down through the cirrus band: its presence)
        float shThick, shAge, shU, shR;
        float shS = cv2ShieldAtR(wd, shThick, shAge, shU, shR);
        gCv2ShSet = true; gCv2Sh = vec4(shS, shThick, shAge, shU);
        // The plate: the shield with the largest plate margin (cv2ShieldAtR), its presence a.
        float a  = cv2ShieldPlateA(shS, shU);
        // AGEING INTO ICE (2026-11-08, weather salvage; the user: lingering anvils as "gigantic toxic-sludge looking clouds"):
        // an orphan shield's plate is cumulus material, and thinned in place the cumulus erosion holed it into a grey
        // Swiss-cheese sheet for hours. The plate now recedes as it ages (gone by age 0.6) and the veil -- thin, smooth
        // ice, cv2AnvilSigmaP, which gives way only to the plate (gCv2PlateA) -- is what lingers.
        a *= 1.0 - smoothstep(0.15, 0.6, shAge);
        // (Not frayed at the cluster scale as well, the veil's +-0.12 of presence: the plate's fringe then reached issue
        // 111947's eye at 11 km, which stood in fog, and the fetch cost ~3 ms over a plate.)
        if (a > 0.25) {   // (the margin there, -3 km, is past the lobes' reach: 1.4 lobeS ~ 2.7 km)
            gCv2PlateA  = a;
            // The plate is where the old shield's presence passes 0.5, thinning toward it (below that its density x
            // presence^2 is a haze tens of km wide that every ray crossed in fine steps, issue 111947: there it is the veil,
            // thin ice at coarse steps; with the outline at 0.35 the eye at 11 km stood inside a plate of fog, -10% only).
            // (mP: the walk's choice, the plate margin in presence units; inside, x the thickness and age factors.)
            float mP    = (a - 0.5) * ((a > 0.5) ? shThick * mix(1.0, 0.5, shAge) : 1.0);
            float thick = cv2.anvil2.x * max(mP, 0.0) * 2.0 + cv2.anvil2.y * near + 150.0;
            // To the outline: a function of the plate margin (continuous where the shields overlap), and gentle (12 km of
            // margin per unit presence): the storm lobes (+-1.5 km of margin) fray the edge over ~10% of the radius into
            // ragged billows thinning into the veil, and its outer part is a wedge, thinner toward the edge. As a distance
            // in metres (~1.2 shS a radius) the edge was a cliff as high as the plate is thick, its lobes a km of fray on a
            // 100-km outline (the supercell's plate from 19 km, 2026-11-04: a mesa).
            float mH    = mP * 12000.0;
            float mV    = min(q.h - (topS - thick), topS - q.h);        // to the underside / the lid (m)
            mSh  = min(mH, mV);
            // Toward the outline the lobes shrink (to half at it): at full height there the edge stood as a wall of
            // billows +-1.5 km about a plate a few hundred metres thick (the supercell from 19 km: a mesa); a real
            // anvil's edge thins out.
            edgeS = 1.0 - smoothstep(0.0, 0.12, mP);
            hfS  = clamp((q.h - (topS - thick)) / thick, 0.0, 1.0);
            sigS = mix(1.0, 0.5, shAge) * mix(0.35, 1.0, smoothstep(0.35, 0.8, a));   // thinner as it ages and toward its edge
        }
    }
    float m = cv2SMax(best, mSh, 400.0);
    if (m < -1e8) return g;
    float wT = clamp(0.5 + (best - mSh) / 800.0, 0.0, 1.0);
    // (An overshooting top is the head's own swell: the tower's cloud above the lid, the plate's inside it, merging into the
    // lid. The old dome primitive was forced to the tower's cloud down its last km, inside the plate too: its lower part
    // there was a dense core in thin ice, the mushroom's stem, issue 20261105_201719.)
    g.m    = m;
    g.top  = mix(topS, bestTop, wT);
    g.hf   = mix(hfS, hfT, wT);
    g.deck = 1.0 - wT;
    g.sig  = mix(sigS, 1.0, wT);   // a factor on the congestus' density (cv2FieldLow): the storm is the cumulus' material
    g.cap  = 0.67 * edgeS * (1.0 - wT);   // (x 0.75 of the lobes: the edge's half)
    return g;
}

// The haboob code in the field on / off (perf pass 4, 2026-10-25). Its mere presence, never run, cost the march 0.5-1 ms in
// every view (the field is inlined at two sites: code size), so the march is built twice, specialization constant 3, and the
// host binds the dust-free one while the dust grid holds no wall (SatelliteSim::dustGpuOn). Other shaders keep it on.
#ifdef CV2_DUST_SPEC
layout(constant_id = 3) const int kCv2DustOn = 1;
#else
const int kCv2DustOn = 1;
#endif
// The LAYER MASK (2026-11-04, the occupancy clipmap's cells, cv2_cdc.glsl): which layer functions cv2Field calls. The march
// sets it per field read from the clipmap cell the point lies in (every bit where the cell is unknown); every other caller
// keeps all of them. A bit is clear only where the bake found that layer's function zero, and without effect on the
// others, at every one of the cell's points: a storm's tower walk, the low field's weather reads, the shields, the mid and
// high layers' reads ran in every field read of the light march through an altostratus sheet, nothing to add there.
// The bake (CV2_LAYER_HITS) collects the bits a read needed in gCv2LayHit.

const uint kCv2LayCol  = 1u;    // the storm objects' towers (cv2ColumnSigma): their sigma, or a proximity / strength /
                                // rain core another layer reads
const uint kCv2LayLow  = 2u;    // cv2FieldLow (the low layer, rain)
const uint kCv2LayMid  = 4u;    // cv2MidSigma
const uint kCv2LayHigh = 8u;    // cv2HighSigma
const uint kCv2LayAnv  = 16u;   // cv2AnvilSigmaP, its presence (the cirrus gives way) and the shield-less presence read
const uint kCv2LayDust = 32u;   // the haboob's dust (never skipped: its own specialization)
uint gCv2LayMask = 0xFFFFu;
#ifdef CV2_LAYER_HITS
uint gCv2LayHit = 0u;
#endif
CV2Field cv2Field(CV2Pos q, float detailAmt, float fpM)
{
    gCv2HurrMass = 0.0;
    uint lm = gCv2LayMask;
    gCv2StormShare = 0.0;   // (a read that skips the low cloud)
    gCv2CgK = 1.0;
    gCv2FlowSet = false;
    gCv2FlowD   = cv2FlowDisp(cv2Drift(q.dirE), vec3(0.0));
    gCv2FlowSet = true;
    // The cyclone flow map (cv2CycFlowAt): its displacement goes INTO q (undrifted: every layer reads its noise through
    // cv2Drift(q.rSeaE / q.seaProjE)), so no layer carries it as state -- as a global held across the layers, with the
    // loop inlined at five read sites, the march compiled to 255 registers (2026-11-10: +13-23 ms).
    // (CV2_CYC_EXTERNAL, the march: computed ONCE at the main sample and kept across the light march's samples -- the
    // displacement varies over ~10 km, the light steps are within a few km -- in place of a loop in every inlined copy:
    // the clean A/B put those at +4 ms over a hurricane.)
    {
#ifdef CV2_CYC_EXTERNAL
        vec3 cD = gCv2CycD;
#else
        vec3 cD = cv2CycFlowAt(cv2Drift(q.dirE));
#endif
        vec3 cU = vec3(cD.x * cv2.cover.z + cD.y * cv2.cover.w, -cD.x * cv2.cover.w + cD.y * cv2.cover.z, cD.z);
        q.seaProjE += cU;
        q.rSeaE    += cU * (1.0 + q.h * (1.0 / R_EARTH));
    }
    gCv2GroundSet = false;
    gCv2Ground    = cv2Ground(q.dirE);
    gCv2GroundSet = true;
#if defined(CV2_ORO) && !defined(CV2_ORO_EXTERNAL)
    gCv2Oro = cv2OroField(q);   // (the march sets it itself, at its main sample: CV2_ORO_EXTERNAL)
#endif
    CV2Col col;
    col.sigma = 0.0; col.hf = 0.0; col.topH = 0.0; col.near = 0.0; col.storm = 0.0; col.prox = 0.0;
    gCv2RainCore = 0.0;
    // Storms through the cumulus field (cv2.stormU.x): the towers and shields are the low field's margin (cv2StormGeom),
    // carved by its lobes and erosion; their own density functions are not called.
    bool stU = CV2_STORM_U;
    CV2Storm sg = cv2StormNone();
    if (stU) {
        if ((lm & (kCv2LayCol | kCv2LayLow)) != 0u) sg = cv2StormGeom(q, fpM);
        col.near = sg.near; col.storm = sg.storm; col.prox = sg.prox;
    } else if ((lm & kCv2LayCol) != 0u) col = cv2ColumnSigma(q, detailAmt, fpM);
#ifdef CV2_LAYER_HITS
    float rcHit = gCv2RainCore;
#endif
    CV2Field f;
    f.sigma = 0.0; f.hf = 0.0; f.msBright = 1.0; f.ambient = 1.0; f.deck = 0.0; f.topH = 0.0; f.thin = 0.0;
    f.rain = 0.0; f.soft = 0.0;
    if ((lm & kCv2LayLow) != 0u) f = cv2FieldLow(q, detailAmt, fpM, col.prox, sg);
#ifdef CV2_ORO
    // The low cloud PARTS round a massif (orographic clouds, 2026-11-06, issue 20261105_174850): its bases ride on the ~20 km
    // ground, so a deck crossed the prominent relief as a slab through the mountains. Where the ~5 km relief stands
    // prominent over that ground (gCv2Oro.w), the low cloud below the relief + 900 m gives way (soft over 1.1 km): the deck
    // lies in the valleys and flows over the lower ridges, and the peaks stand in clear gaps.
    f.sigma *= 1.0 - gCv2Oro.w * (1.0 - smoothstep(gCv2Oro.z - 300.0, gCv2Oro.z + 900.0, q.h));
#endif
    float dbgLow = f.sigma;
#ifdef CV2_LAYER_HITS
    // The towers' proximity and rain core change the low field (the storm cumulus' top moves toward its own, either way;
    // the rain core adds rain): needed where the low field reads differently without them, which is what a skip reads.
    bool colLow = false;
    if (col.prox > 0.0 || rcHit > 0.0) {
        if (dbgLow > 0.0) colLow = true;
        else { gCv2RainCore = 0.0; colLow = cv2FieldLow(q, detailAmt, fpM, 0.0, cv2StormNone()).sigma > 0.0; gCv2RainCore = rcHit; }
    }
#endif
    // (Haboobs retired 2026-11-06, Weather v2: the dust walls and their clear air are gone from the field.)
    float hfX = 0.0, topX = 0.0, deckX = 0.0;
    float sm = 0.0;
    if ((lm & kCv2LayMid) != 0u) sm = cv2MidSigma(q, fpM, hfX, topX, deckX);
#ifdef CV2_LAYER_HITS
    float smRaw = sm;
#endif
    // The mid layer (a thin Ac/As lens) gives way over a storm: drawn through it, it sliced every
    // tower with a flat plate at ~6 km, seen edge-on as a hard line across the storm (user snap 1,
    // pass 17). Only where the towers are drawn (the storm's strength is read for them).
    // Wherever towers can stand (a weak storm-edge tower cut by a mid-layer belt, pass 20).
    if (cv2.column.x > 0.0) sm *= 1.0 - smoothstep(0.0, 0.15, col.storm);
    if (sm > 0.0) cv2Add(f, sm, hfX, topX, deckX);
    float hfH = 0.0, topHh = 0.0;
    float sh = 0.0;
#ifdef CV2_STORMVOL
    // (Recorded storms only. The storm map's prox is 1 over a whole tower foot and 0 a kilometre from it: every tower under a hurricane
    // raised a flat round disk in the shield, 500 m high, whose rim a low Sun lit and whose shadow ran for 24 km: issue_20261230_143204.)
    gCv2VolLift = CV2_STORM_V && !CV2_STORM_M ? col.prox : 0.0;
#endif
    if ((lm & kCv2LayHigh) != 0u) sh = cv2HighSigma(q, fpM, hfH, topHh);
#ifdef CV2_LAYER_HITS
    float shPre = sh;
#endif
    float presA = 0.0;
    // (With the storms' shields its presence below the band comes from the same lookup: wantPres.)
    float sa = 0.0;
    // (Unified: the plate is in the low field's margin; the veil beyond it is thin ice, shaded at coarse steps.)
    bool veil = stU && cv2ShieldsOn();
    gCv2AnvVeil = veil;
    if ((lm & kCv2LayAnv) != 0u) sa = cv2AnvilSigmaP(q, fpM, col.near, sh > 0.0 && cv2ShieldsOn(), hfX, topX, presA);
    gCv2AnvVeil = false;
    gCv2ShSet   = false;
    if (col.sigma > 0.0) cv2Add(f, col.sigma, col.hf, col.topH, 0.0);
    if (sh > 0.0 && cv2.storm.z > 0.0 && !cv2ShieldsOn() && (lm & kCv2LayAnv) != 0u) {
        // Where the storms that feed anvils are (the anvil's own test, one ~20 km read): running the
        // anvil's evaluation through the whole cirrus band cost ~10 ms from orbit.
        vec4  wa = textureLod(cv2WeatherTex, cv2FlowWeatherDirAt(q), CV2_WX_LOD(2.0));
        float ca = clamp((wa.r * cv2.look.x - cv2.cover.x) / max(cv2.cover.y - cv2.cover.x, 1e-3), 0.0, 1.0);
        presA = max(presA, smoothstep(0.65, 0.85, wa.g) * smoothstep(0.25, 0.6, ca));
    }
    // (The veil too is a DECK for the light, storm-above 2026-11-05: its self-shadow is the slant path to its top, the
    // march's deckK term. As thin ice with a fixed 400-m self-shadow it was lit through its whole depth under a grazing
    // Sun, ~5x the plate beside it: the bright halo round every anvil at sunset from orbit, the plate a dark crater in it.)
    if (sa > 0.0) cv2Add(f, sa, hfX, topX, 1.0);
    float saThin = veil ? sa : 0.0;
    // The anvil is the high cloud around a storm: the cirrus layer (0.69-0.93 of the tropopause, the
    // anvil ~0.7-0.98) gives way to it, and continues outward from its edge. Both drawn, cirrus sheets
    // cut straight through the anvils' sides (user snap 3, pass 15).
    sh *= 1.0 - presA;
#ifdef CV2_STORMVOL
    // (A cirrus sheet ends at a recorded storm's own ice; a hurricane's shield does not: its towers stand in it, one surface with their
    // caps. Cut away there, each tower stood in a dark hole of its own.)
    // (Whole from half its share on: at "Storm mass" 0.62 a quarter was still cut away, in the shape of the clipmap's cells.)
    if (CV2_STORM_V) sh *= 1.0 - col.storm * (1.0 - smoothstep(0.0, 0.5, gCv2AnvK));
#endif
    hfX = hfH; topX = topHh;
    if (sh > 0.0) cv2Add(f, sh, hfX, topX, 0.0);
    if (sh + saThin > 0.0) f.thin = (sh * (1.0 - gCv2AnvK) + saThin) / f.sigma;   // (a storm mass's sheet is lit as cloud)
    if (sm > 0.0) f.soft = sm / f.sigma;
    if (gCv2DbgWant)
        gCv2Dbg = vec4(dbgLow, max(sm, 0.0), max(sa, 0.0) + max(col.sigma, 0.0), max(sh, 0.0));
#ifdef CV2_LAYER_HITS
    // The layers this read needed: a function whose result was zero AND changed nothing else. The towers' strength
    // (col.storm, ~40 km smooth) matters only where it cut a mid sheet; their proximity and rain core where the low field
    // reads differently without them, their heads (near) where the shields do. The anvil's presence cut the cirrus (computed only where the cirrus is: sh > 0).
    // (A shield without the head's hang: the same reruns as the low field's.)
    bool colAnv = false;
    if (col.near > 0.0) {
        if (sa > 0.0 || presA > 0.0) colAnv = true;
        else {
            float hA, tA, pA;
            colAnv = cv2AnvilSigmaP(q, fpM, 0.0, shPre > 0.0 && cv2ShieldsOn(), hA, tA, pA) > 0.0 || pA > 0.0;
        }
    }
    gCv2LayHit = ((col.sigma > 0.0 || colLow || colAnv || (col.storm > 0.0 && (smRaw > 0.0 || (CV2_STORM_V && shPre > 0.0)))) ? kCv2LayCol : 0u)
               | (dbgLow > 0.0 ? kCv2LayLow : 0u) | (sm > 0.0 ? kCv2LayMid : 0u)
               | (sh > 0.0 ? kCv2LayHigh : 0u)
               | ((sa > 0.0 || presA > 0.0) ? kCv2LayAnv : 0u);
#endif
#ifdef CV2_FAR_KEEP
    // THE FAR LAYER KEEPS THE STORMS (2026-11-30, issue_20261130_225726 "Mirrors are sharper"): from orbit the far cloud
    // layer (cloud_v2_far.comp, full res) draws the low / mid / high clouds, but not the storms' towers and shields. With
    // its share fk (cloud.auroraLight.w; 0 = off: the march's OUTPUT fades by farBlend instead) the march (and its
    // occupancy bake) thin every other cloud by fk here and keep the storm body: the unified storms' margin sg.m (> 0
    // inside a tower or plate; the lobes reach ~1.5-2 km past it). Past full share the bake drops the cells holding no
    // storm, so the march skips them.
    {
        float fk = (gCv2FarKeep >= 0.0) ? gCv2FarKeep : cloud.auroraLight.w;
        if (fk > 0.0) {
            float keep = stU ? smoothstep(-3000.0, -1000.0, CV2_STORM_V && !gCv2VolCap ? max(sg.m, sg.mV) : sg.m) : 0.0;
            // (Not a hurricane's towers: from orbit they stand under the shield, which the far layer draws behind whatever the march
            // keeps, so each tower lay on it as a grey patch.)
            float thin = 1.0 - fk * (1.0 - keep);
            // A HURRICANE, its sheet, the mass under it and the towers in it: down through the blend the march has all of it or
            // nothing, ray by ray, and the far layer the other rays. Thinned as the rest is, 20 optical depths of it stay to
            // nearly full share, in the sheet's shadow: a dark hole round the eye in the far layer's white shield (300-390 km).
            if (CV2_STORM_V) {
                float hu = max(max(gCv2HurrMass, sh > 0.0 ? gCv2AnvK : 0.0), gCv2VolCap ? smoothstep(-1150.0, -900.0, sg.mV) : 0.0);
                if (hu > 0.0) {
                    float mk = 1.0 - smoothstep(0.75, 1.0, fk);
#if defined(CV2_FLOW_DITHER)
                    mk = step(0.01 + 0.99 * fract(52.9829189 * fract(dot(vec2(CV2_RAY_ID), vec2(0.06711056, 0.00583715))) + 0.6180340 * cv2.frame.x), mk);
#else
                    mk = step(1e-4, mk);   // (the occupancy bake: whole until the end)
#endif
                    thin = mix(thin, mk, smoothstep(0.0, 0.3, hu));
                }
            }
            f.sigma *= thin;
#ifdef CV2_LAYER_HITS
            if (fk >= 0.999 && keep <= 0.0) gCv2LayHit = 0u;
#endif
        }
    }
#endif
    gCv2FlowSet = false;
    gCv2GroundSet = false;
    return f;
}

#endif // CV2_NO_STORM_FIELD
// ── Atmospheric optics (.plans/ATMOS_OPTICS_AND_STORMS.md) ──────────────────────────────────────
// Added to the single-scattering phase of ice (the high layer) and rain samples. Every POSITION is
// Snell's law on the real shape, per colour channel (R 650 / G 550 / B 450 nm), so the colour order
// and the dependence on the light's elevation are exact; the intensity profiles are analytic
// stand-ins (a sharp inner edge and an outward tail for halos; a caustic peak, a bright interior and
// Alexander's dark band for the bows), to be replaced by baked phase tables later. v and s are unit
// vectors in the observer's ENU frame (z up): the view ray and the direction TO the light (Sun, or
// the Moon at night — moon halos and moonbows come free).
#include "cv2_optics.glsl"   // CV2_N_ICE / CV2_N_WATER, cv2Sq, the ice and rain optics, cv2HG

// Crystal habits, per region (the cluster field, tens of km): which ice optics a patch of cirrus can
// show at all. A halo needs crystals of the right shape; sundogs and the arcs need plates falling
// flat, which calm air allows and turbulence scrambles. Real skies show a 22 degree halo in maybe a
// third of cirrostratus, sundogs less often, the circumzenithal arc and parhelic circle rarely and the
// 46 degree halo very rarely. The first cut drew every arc on every cirrus, which made the rare
// look commonplace. x = 22 deg halo, y = sundogs (flat plates), z = circumzenithal arc + parhelic
// circle (very well aligned plates), w = 46 deg halo. Evaluated once per RAY (the march caches it).
vec4 cv2IceHabit(CV2Pos q)
{
    vec3  m = cv2.anchorCluster.xyz + cv2Drift(q.seaProjE) * cv2.anchorCluster.w;
    float a = textureLod(cv2MesoTex, m + vec3(0.73, 0.29, 0.11), 1.0).a;
    float b = textureLod(cv2MesoTex, m + vec3(0.17, 0.83, 0.47), 1.0).a;
    float c = textureLod(cv2MesoTex, m * 2.0 + vec3(0.61, 0.07, 0.35), 1.0).a;
    // fBm 0.50 +- 0.057: P(> 0.53) ~ 30%, P(> 0.565) ~ 13%, P(> 0.6) ~ 4%
    float halo = smoothstep(0.51, 0.55, a) * mix(0.35, 1.0, smoothstep(0.44, 0.56, c));
    float dogs = smoothstep(0.545, 0.585, b) * mix(0.5, 1.0, smoothstep(0.44, 0.56, c));
    float arcs = smoothstep(0.545, 0.585, b) * smoothstep(0.53, 0.58, c);
    float h46  = smoothstep(0.585, 0.615, a);
    return vec4(halo, dogs, arcs, h46);
}

// The ray's in-shell intervals: [lowest base, highest top] minus whatever lies inside the inner
// sphere. No below/inside/above special cases — the observer's position only changes which roots
// are negative. Returns the number of segments (0..2).
int cv2ShellSegments(vec3 eye, vec3 dir, out vec2 seg0, out vec2 seg1)
{
    seg0 = vec2(0.0); seg1 = vec2(0.0);
    vec2 tO = raySphere(eye, dir, R_EARTH + cv2.shell.y);
    if (tO.y <= 0.0 || tO.x > tO.y) return 0;
    float a0 = max(tO.x, 0.0), a1 = tO.y;
    vec2 tI = raySphere(eye, dir, R_EARTH + cv2.shell.x);
    if (tI.y > 0.0 && tI.x < tI.y) {
        int n = 0;
        if (tI.x > a0) { seg0 = vec2(a0, min(a1, tI.x)); n = 1; }
        if (tI.y < a1) {
            vec2 s = vec2(max(a0, tI.y), a1);
            if (n == 0) seg0 = s; else seg1 = s;
            ++n;
        }
        return n;
    }
    seg0 = vec2(a0, a1);
    return 1;
}

#endif // SATLIGHTSIM_CLOUDS_V2_LAYERS_GLSL
