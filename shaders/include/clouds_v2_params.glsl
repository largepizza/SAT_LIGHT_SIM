#ifndef SATLIGHTSIM_CLOUDS_V2_PARAMS_GLSL
#define SATLIGHTSIM_CLOUDS_V2_PARAMS_GLSL

// ── Clouds v2: THE cloud field (.plans/CLOUDS_V2_PLAN.md) ────────────────────────────────────────
// One density function for every consumer: the view march, its light march, the ground shadow and
// the beam occlusion march. Anything that needs "is there cloud here" calls cv2Field() — there are
// no hand-kept copies to drift apart (v1 had one in cloud_march.comp and one in beam_self_march.comp).
//
// Needs common.glsl. Define before including (CV2_PARAMS_ONLY: just the UBO block):
//   CV2_PARAMS_BINDING, CV2_WEATHER_BINDING, CV2_SHAPE_BINDING, CV2_MESO_BINDING
//   CV2_DETAIL_BINDING   optional; without it the field has no erosion detail (the cheap form, for
//                        consumers that only need optical depth at a coarse scale)
//
// Coverage is built in three scales:
//   weather cube (5 km texels, the real map, classified into a cloud TYPE)  x
//   mesoscale fields on the sea-level sphere (cumulus cells ~2 km, closed cells ~30 km, clusters)  x
//   a real 3D shape noise, eroded by a 3D detail noise near the surface.
// Tops rise with local presence, so a cell becomes a dome and a dense cell a tower.
//
// COORDINATES. Everything is metric and relative to the observer's SEA-LEVEL point; no absolute
// ECEF position is ever formed in float. The CPU gives each noise volume an anchor, frac(the sea
// point / period) in double, plus the wind offset; a sample adds its small relative offset. Altitude
// and the sea-level projection are formed without cancellation (see cv2Pos). This is the terrain
// detail's scheme, and the reason nothing swims or pixelates far from the origin.

const float kCv2ColFineM  = 500.0;   // the Cb towers' fine lobes: their displacement of the wall (m) at "Cb tower fine lobes" 1
const float kCv2LobeLiftM = 900.0;   // the lobes' lift of a convective cloud's top (m per unit of lobe strength)
const int CV2_NUM_TYPES = 5;   // stratus, stratocumulus, cumulus, congestus, cumulonimbus

struct CV2Type {
    vec4 alt;    // x base altitude (m); y top at full presence (m, at tropopause scale 1);
                 // z flatness: 0 = the column top is a dome over each cell, 1 = a flat deck;
                 // w base-height variation (m)
    vec4 shape;  // x extinction at density 1 (1/m); y erosion strength; z billow (0 wispy .. 1
                 // cauliflower); w anvil (spread of the top beyond the core)
    vec4 look;   // x multiple-scattering brightness; y ambient multiplier; z convective (0 = the
                 // stratiform field, 1 = the cell field); w precipitation loading of the base
};

// std140; mirrored by GpuCloudV2Params in SatelliteSim.h (offsetof static_asserts there).
layout(std140, set = 0, binding = CV2_PARAMS_BINDING) uniform CloudV2Params {
    mat4  prevSkyView;    // previous frame's ENU -> camera rotation
    vec4  prevObs;        // xyz previous observer ECEF unit vector, w previous tan(fovY/2)
    vec4  obsDelta;       // xyz eye(now) - eye(prev), ECEF metres (double on the CPU); w previous aspect
    vec4  anchorShape;    // xyz = frac(anchor / period) in [0,1), w = 1 / period (1/m)
    vec4  anchorDetail;
    vec4  anchorCluster;  // the mesoscale anchors are sampled on the sea-level sphere
    vec4  anchorCell;
    vec4  frame;          // x frame index, y history valid (0/1), zw this frame's pixel in each 2x2
    vec4  march;          // x base step (m), y step growth per metre of distance, z max step (m),
                          // w max distance (m)
    vec4  light;          // x light-march length (m), y light steps, z MS extinction ratio per
                          // octave, w MS contribution ratio per octave
    vec4  look;           // x coverage scale, y density scale, z detail strength, w ambient gain
    vec4  look2;          // x ground-bounce gain, y sun gain, z powder, w new-sample weight (resolve)
    vec4  phase;          // x/y forward lobe g/weight, z/w backward lobe g/weight
    vec4  shell;          // x lowest base (m), y highest top (m), z debug view, w distance LOD start (m)
    vec4  extra;          // x edge sharpness (density gain after erosion, clamped at 1),
                          // y weather-lookup warp (rad), zw cos/sin of the drift since last frame
    CV2Type types[CV2_NUM_TYPES];
    vec4  cover;          // x map value that is clear sky, y map value that is overcast,
                          // zw cos/sin of the map's longitude drift (v1's cloudPhase x driftMult)
    vec4  form;           // x wobble (3D noise on the column edge, fraction of the span),
                          // y lean (m of horizontal shift per m of height), z interior erosion
                          // kept (0..1), w column-edge softness (1/fraction of the span)
    vec4  misc;           // x march budget (iterations), y moon key-light gain, z full rate: every
                          // half-res pixel marched this frame (0/1), w mid-layer amount (Ac/As)
    vec4  storm;          // x storm feature scale (deep convection's lobes and erosion are this much
                          // larger), y erosion kept on deep convection, z anvil amount, w base roughness
    vec4  anchorStorm;    // the shape volume at period x storm scale
    vec4  anchorStormDetail; // the detail volume at period x storm scale
    vec4  motion;         // x how far the noise volumes slid against each other since last frame (m):
                          // the evolution the resolve cannot reproject; y the new-sample weight in motion ("History weight moving"), z "Cb head lobes",
                          // w the march pixel / the 100%-render-scale one (the noise LOD footprint scale)
    vec4  high;           // the high layer: x amount, y 1/along-wind period (m^-1, divides the equator),
                          // z along-wind offset (periods, the jet), w 1/across-wind period (m^-1)
    vec4  high2;          // x high-layer density, y 1 / cirrus field size (m^-1), z cirrus flow (x the low
                          // flow), w cumulus base flatness (0..1: the lobes damped at the base)
    vec4  rain;           // x rain amount (0 = none), y optics strength (halos, sundogs, rainbows),
                          // z rain streaks at the eye, w wind (m/s, east) for the streaks' slant
    vec4  beam;           // Reflect-Orbital beams as light (.plans/BEAMS_V2_PLAN.md): x shaft gain (0 =
                          // the old drawn pointing ray in cloud_march.comp), y aerosol (haze/dust)
                          // multiplier for the shafts, z beam light on cloud (x the physical
                          // irradiance), w 1 / (1361 x beamGain): intensity -> reflecting area (m^2)
    vec4  anchorMid;      // the shape volume at the mid layer's own period (its cloudlets)
    vec4  atmo;           // x Rayleigh gain on the SUNLIGHT reaching cloud (independent of the sky's
                          // atmosRayleighGain), y twilight sky light, z mid-layer density, w beam lines
    vec4  anchorFlow;     // the mesoscale volume at the flow period (the large swirls that bend the noise)
    vec4  flow;           // x flow displacement (m per unit of the normalised field), y layer spread
    vec4  anchorCol;      // the Cb towers' lobe noise (2026-10-10): xyz the storm shape anchor WITHOUT the wind's
                          // slide (period = anchorStorm.w), w the phase 0..1 of the towers' flow (cv2ColumnSigma)
    vec4  column;         // x Cb column amount (0 = no towers: a storm is tall congestus), y lattice
                          // cell (m), z column base radius (m), w the low layer's top in storm regions (m)
    vec4  column2;        // x waist (x the base radius), y head flare (x the base radius), z head drift
                          // downwind (m), w lobe strength (fraction of the radius)
    vec4  anvil2;         // x anvil thickness (m), y anvil hang around a tower's head (m), z tower
                          // sparsity (0 = every candidate in a storm, 1 = only the strongest cores),
                          // w overshooting top: how far a tower's dome rises above the anvil lid (m)
    vec4  column3;        // x weather mip for the storm cumulus reach (log2 of reach / 5 km texels),
                          // y light LOD footprint (m, 0 = off; cloud_v2_march.comp), z the storm cumulus
                          // top's regional variation (+- fraction), w Cb fill (share of lattice cells with a tower)
    vec4  lightning;      // x flashes per minute of a full-strength tower (0 = off), y the glow in the
                          // cloud, z the cloud-to-ground channels, w sim time (s, wrapped at 1e5)
    vec4  lightVol;       // the light volume (cloud_v2_lightvol.comp): x the first level baked this frame,
                          // y its half-extent (m), z its top (m), w the godrays' strength (0 = off)
    vec4  misc2;          // x red-sprite chance per ground stroke (0 = none), y sprite brightness,
                          // z 1 = the eye moved too far this frame for history (decorrelated ray jitter), w free
    vec4  fog;            // fog + dust (cv2FogDust): x fog amount (0 = none), y fog depth (m above the
                          // smoothed ground), z fog extinction (1/m), w dust amount (0 = none)
    vec4  fog2;           // x dust scale height (m), y dust extinction (1/m), z debug view 11 (the resolve's
                          // adaptive-tile overlay; the march then sees view 0), w free
    vec4  sunE;           // xyz the Sun's direction, Earth-fixed (fog's burn-off), w free
    vec4  rainE, rainN, rainU;  // the rain lattice's frame: xyz its axes (ECEF), w the eye in it (m, mod 1024)
    vec4  precip;         // x the air temperature at the eye (deg C): rain / sleet / snow; y sim time mod 600 s; w the shafts' liquid share (500 m over the ground)
    vec4  anchorMorph;    // review 17: the morphology texture's anchor (xyz frac(anchor / period), w 1 / period)
    vec4  morph;          // x its share of the placement (vs the cluster Perlin), y "Imagery share" (review 19), z "Foveated full rate (radius)" (review 22, cloud_v2_tiles.comp), w 2^-"Far-field sharpness"
    vec4  farLight;       // review 18: the far cloud layer's key-light and sky-light gains (cloud_v2_far.comp);
                          // zw review 22: "Cumulus lobes (bottom / top)", replacing form.x on convective types
    vec4  farTune;        // review 24: the far layer's x slant coverage, y coverage bias (field units), z density, w edge softness
    vec4  farTune2;       // review 24: x the far layer's low-Sun light (0 = a flat slab's mu0); yzw the mid layer's
                          // morphology anchor, frac(anchor x 1.7) reduced on the CPU
    // 2026-10-04: the low cloud's shape volume is read in a ROTATED frame chosen at the observer
    // (SatelliteSimCloudsV2.cpp): shapeRotA = its columns (drifted ECEF -> texture); the anchors in that frame.
    vec4  shapeRotA[3];
    vec4  anchorShapeA, anchorStormA;
    // 2026-10-05, the rain particles' motion, integrated on the CPU over sim time (SatelliteSimRain.cpp): rainMotion
    // x the fall phase (the integral of the reference fall speed / 64, m, mod 1024), y the reference fall speed now
    // (x a drop's terminal speed), zw the rain's wind drift (rain frame E/N, m, mod 1024); rainWind xy the wind now
    // (m/s), zw the snow's wind drift (x "Snow wind", m, mod 1024).
    vec4  rainMotion, rainWind;
    // 2026-10-05: lightning from whole storms. x "Storm lightning (flashes/min/cell)" (cells of ~20 km); yzw the
    // storm DETAIL anchor without the wind's slide (2026-10-10, the towers' erosion; period = anchorStormDetail.w).
    vec4  lightning2;
    // 2026-10-06: the Reflect beams' light at the eye (CPU, SatelliteSim.cpp), for the rain / snow particles: beamEye x the
    // irradiance (Suns) x "Beam light on cloud", y 1 - dayness; beamEyeDir xyz the direction to the satellites (ENU).
    vec4  beamEye, beamEyeDir;
    // 2026-10-06: the snow's own fall: x its phase (as rainMotion.x), y its reference speed now (flakes are not "Rain fall speed").
    vec4  snowMotion;
    // 2026-10-11. tune: x "Small cumulus" (the near field's threshold bias, field units), y "Erosion variation",
    // z "Lobe variation", w "Cirrus direction warp" (the streaks' slope). mid2: x altostratus density (x),
    // y the mid layer's thickness (x), z the share of its extinction left OUT of the shadow it casts
    // (1 - "Mid layer shadow"), w its regime bias (noise units). mid3: x 1 / its field size (m^-1; 0 = the cluster
    // field), y the multiple-scattering octaves (march), z "Lobe occlusion", w "Haze near clouds" (the sky pass's humid air). samp (cloud_v2_resolve.comp): x the accumulation's cap (samples; 0 = off), y new-pixel
    // smoothing, z the motion clamp (sd), w spare.
    vec4  tune, mid2, mid3, samp;
    // 2026-10-13 (issue 20261012_235712), the cumulus shape. cu: x "Cumulus height variation", y "Cumulus break-up"
    // (the lobes' strength at the base), z "Cumulus top headroom", w "Storm cumulus fine lobes". cu2: x "Cb tower fine
    // lobes", y "Cumulus wisps", z "Silver lining" (march), w spare.
    vec4  cu, cu2;
    // The cloud density clipmap's plane (include/cv2_cdc.glsl): layA / layE / layN the anchor's axes (observer ENU; it was the
    // layer shadow map's anchor, 2026-10-14, deleted 2026-10-22 with the other Sun shadow structures for the STV). w spare.
    vec4  layA, layE, layN;
    // 2026-10-21, the cloud density clipmap (EXPERIMENT, include/cv2_cdc.glsl): cdcA xy the eye on the layer map's plane (m),
    // z level 0's cell (m), w 1 = baked and used by the march's coarse steps ("cdc_skip"); cdcB x the epoch, y the bake's read footprint
    // (x the cell), z the bake budget (cells a frame), w the levels the march may use; cdcP0 / cdcP1 each level's sim-time phase (sim time / its period, mod 4096).
    vec4  cdcA, cdcB, cdcP0, cdcP1;
    // 2026-10-22, the Mie phase (tools/make_mie_lut.py, march binding 24): x its share of the single scattering ("Mie
    // phase", 0 = the two-lobe Henyey-Greenstein), y the table row for the droplets' effective radius (v coordinate),
    // z "Mie optics" (the tuned phase x the table's structure), w that radius's structure row.
    vec4  mie;
    // 2026-10-22, the god rays' froxel volume (cloud_v2_froxel.comp, EXPERIMENT "godray_froxels"): x 1 = filled and read by
    // the sky pass, y the first slice's distance (m), z the log ratio per slice.
    vec4  frox;
    // 2026-10-22, S2: x 1 = the light march reads the clipmap's mean light extinction beyond its first two steps, y on the
    // levels below this ("cdc_light_levels": a cell-mean is unbiased only where cells are smaller than the cloud structure);
    // z: coarse steps skip only beyond this distance from the eye (m, "cdc_near_m": the coarse field's ~100-m lobes near the
    // eye are finer than level 0's cells).
    vec4  cdcC;
    // 2026-10-22, S9 (full-resolution clouds): xy the cloud grid (the v2 march / resolve images; half the render extent,
    // or all of it with "Full-resolution clouds"), z log2(cloud grid / scene depth) (0 or 1), w 1 = full-res clouds on
    // (cloud_march.comp composites at half res and writes the derivatives cloud_v2_combine.comp needs).
    vec4  grid;
    // 2026-10-22, the anvils' look: x "Anvil puffiness" (0 = the smooth heads of before: lobes and erosion kept on the head,
    // its lobes stronger, a lift of its top, a softer edge), y the lift (m), zw spare.
    vec4  anvil3;
    // 2026-10-22, S3: the Sun transmittance volume (cloud_lightning.glsl cv2Stv). stvL0..3: xy the eye on level n's lattice
    // (cells, mod 1024), z its cell (m), w its fill weight; stvH: x / y the knots' lowest / highest height (m), z 1 = on (the
    // march's key light, the god rays, the fog and the ground shadow read it), w spare;
    // stvV: xy the eye's motion this frame across the Sun in level 0's cells (the bake takes the leading edge), zw spare.
    vec4  stvL0, stvL1, stvL2, stvL3, stvH, stvV;
    // 2026-10-22, the terrain Sun-horizon map (cloud_lightning.glsl cv2TerrSun, cloud_v2_terrsun.comp): tsh0..3 = level n:
    // xy the eye's fractional position on the level's Earth-fixed lattice across the Sun (cells, 0..1), z its cell (m),
    // w 1 = on (the god rays' froxels, the sky pass's direct path and the fog/dust march read it; not the ground).
    vec4  tsh0, tsh1, tsh2, tsh3;
    // 2026-10-24, the perf pass: x "Near cirrus stride" (1 = off: a pure thin-ice sample within y of footprint stands for
    // x steps; the high layer is a soft haze there), y that footprint (m); z (perf pass 3) "God ray reads": the sky pass's
    // Sun shadow reads a step within 30 km (half that beyond; 8 as built), w spare.
    vec4  perf;
    // 2026-10-25: the aerial-perspective volume (include/sky_ap.glsl, sky_ap.comp): x 1 = it ran this frame (the sky pass
    // reads it), y its first slice depth d0 (m), z the horizon band where the sky pass keeps its own loop (sin), w spare
    vec4  skyAp;
    // 2026-10-26: multiple scattering: x the model (0 = octaves + powder, 1 = delta-Eddington), y the slab's g,
    // z its gain, w how far the march away from the light reaches (m) (cloud_v2_march.comp cv2DiffuseField)
    vec4  ms;
    // 2026-10-26: the sky's light on the clouds: x the model (0 = the zenith x "Sky ambient" + the twilight terms, 1 = the
    // hemispheres' mean radiance with multiple scattering, cloud_v2_sunlut.comp layers 2-3), y its gain (1 = physical),
    // z the ground albedo in the multiple scattering and under the lower hemisphere, w 1 = the sky pass's own multiple
    // scattering (sat_sky.frag, sky_ap.comp: (sigma_R + sigma_M) x Psi per step, in place of the shadowed air's sky light)
    vec4  amb;
    // 2026-10-26: the sky pass's tonemap: x 1 = AgX (0 = 1 - e^-x with "Highlight roll-off"), y its saturation, z its
    // contrast (the look's power about mid grey), w "AgX range" (light3: x the scene's log contrast about mid grey)
    vec4  tone;
    // 2026-10-26: the ground's light under cloud: x 1 = the cloud over the ground (cv2Vt) dims and greys the sky light and
    // adds the sunlight it scatters down (sat_sky.frag); y (2026-10-26) x the wildfire smoke's Angstrom exponent
    // (smoke.glsl smokeSpecK; "Smoke spectral", 1 = physical); z (2026-11-04) the full-res grid's sparse block K (one ray per
    // K x K a frame, "sparse_block"; 2 elsewhere), w the resolve's depth-consistent history (0 = off, "history_depth_test")
    vec4  gnd;
    // 2026-11-04, the droplet phase (cloud_v2_march.comp cv2Micro*, "Droplet phase"): x "Droplet size" (x the adiabatic
    // effective radius; 0 = off: the tuned phase as before), y the sea-level air temperature under the eye (C: the
    // glaciation by height), z 1 / the Mie table's row count (both halves), w the diffuse field's gain in this model
    vec4  micro;
    // 2026-11-04, storms through the cumulus field (cv2StormGeom, cv2FieldLow; clouds_v2.storm_unified): x 1 = on (the
    // towers and shields are a margin the low field's lobes and erosion carve; 0 = cv2ColumnSigma + cv2AnvilSigmaP),
    // y metres of storm surface per margin unit, z the storm surface's density ramp (m), w the storm lobes' gain
    vec4  stormU;
    // 2026-11-04, cumulus turrets (cv2LowA / cv2FieldLow; issue 20261104_181014 "General Cloud Shapes"): x "Cumulus turrets"
    // (0 = off), y "Turret stretch" (the turret noise runs 1 - y as fast upward: towers taller than wide), z "Turret lean"
    // (x form.y, the cells' lean), w "Turret skew" (their positive excursions grow: few tall towers, many low ones)
    vec4  cu3;
    // 2026-11-04 round 2 (issue 20261104_181014): x "Cumulus body" (the adiabatic water profile: extinction x (1 + x 2
    // (height above the base / 1 km)^(2/3)), 0 = off), y "Cumulus edge" (the surface's sharpening x this; 1 = off),
    // z "Showers as cells" (a convective type's deck shaping gives way to cells where the map rains), w "Showers from
    // cores" (a convective type's map rain falls from the strong cells only)
    vec4  cu4;
    // 2026-11-04 (structure round): x "Cumulus bubbles" (the thermal bubbles' share of a convective cloud's margin, m0 ->
    // (m0 + x B) / (1 + x)), y "Bubble relief" (margin units per unit of bubble distance); 2026-11-05 (shape2, clouds.md
    // "Bubble hierarchy"): z "Bubble hierarchy" (the fine bubbles, 4x smaller, on the big ones' surface: 0 off), w packs
    // floor(w) / 1000 "Bubbles follow cloud size" (0 = one size for all) and fract(w) "Bubble base flatness" (0 = uniform).
    // (Packed, not a new member: with a `vec4 shape2` appended after `shade` the app died silently creating
    // rain_particles.vert's graphics pipeline at boot (NVIDIA 596.19, 2026-11-05); packed, it boots. ciHu / ciHu2 were
    // appended the same night and boot, so the member count alone is not the cause.)
    vec4  cu5;
    // 2026-11-04, cloud contrast (cloud_v2_march.comp; clouds.md "Cloud contrast"): x "Sky light keeps its colour" (the
    // sky's light diffused through cloud keeps its hue: cloud scattering is grey; 0 = greyed with depth as before), y the
    // diffuse field's side escape ("Multi-scatter side escape": e^-y t; 0.05 as fitted 2026-10-26), z "Cumulus tower spread" (envelope,
    // 2026-11-05: each cumulus top x(1 - z) .. x(1 + 0.8 z) by a km-scale field; 0 = off), w spare
    vec4  shade;
    // -- cirrus-hurr (2026-11-05, night wave agent D) -- x "Cirrus fibres" (cv2IceFibres' filament contrast), y "Cirrus hooks"
    // (heads and hooked fall streaks), z the strength of the land mirrored in water
    // (water_land.comp, 0 = not run this frame), w the height no land about stands over (m); ciHu2: x the haze volume's columns (sky_ap.glsl SKY_AP_COLS), y "Cumulus core", z "Cumulus bubble warp" (m), w "Cumulus head width"
    vec4  ciHu;
    vec4  ciHu2;
    // 2026-11-05 (storm3, storms in the cumulus look; cv2AnvilFibre / cv2FieldLow): x "Anvil fibres" (0 = the eroded plate
    // as before), y the fibres' along-wind count round the equator / 2 pi (their period divides it: no seam), z 1 / their
    // across-wind spacing (m^-1), w "Storm bubbles" (the towers' share of the cumulus bubbles and turret skew; 0 = off)
    vec4  storm3a;
    // x the anvil plate's share of the Cb erosion (1 = all of it), y its lid's lobes (x the storm lobes), z its underside's,
    // w spare
    vec4  storm3b;
    // -- vertical (2026-11-05, night wave agent E): varied cloud bases, mid-level wisps, orographic clouds --
    // vert: x "Cloud base condensation level" (cv2BaseShift's LCL proxy, x1), y "Cloud base cell spread" (m, per cumulus
    // cell), z "Cloud base regional spread" (x the type's alt.w at the cluster scale), w spare (was "Fractus", the scud under
    // raining bases, removed 2026-11-18 at the user's request)
    // vert2: x "Mid-level wisps" (the mid layer's low thin mode), yzw their anchor (anchorMid's, the drifted z x0.4)
    // oro0: x "Orographic clouds" (0 = off), y the lee wavelength (m, 2 pi U / N), zw the wind's (east, north) unit vector (the
    // way it blows); oro1: x lens moisture (0..1), y x the dryness (faster wind lifts more), zw the regional moisture phase
    vec4  vert;
    vec4  vert2;
    vec4  oro0;
    vec4  oro1;
    // 2026-11-06: the shape volume's PREVIOUS frame while a change of frame cross-fades (SatelliteSimCloudsV2.cpp, cv2Field):
    // [0..2] xyz its rotation's columns (as shapeRotA), [0].w the share of reads still taking it (0 = no fade); [3] xyz its
    // anchorShape, [4] xyz its anchorStorm
    vec4  shapeB[5];
    // (2026-11-07) The CELL volume's anchor in the shape frame (cellA) and in the fading frame (cellB, shapeB's): see cv2CellUV.
    vec4  cellA;
    vec4  cellB;
    // (2026-11-08, weather salvage) the cirrus fibres' flow map: wind0 the wind's state, wind1 x time in the window, y the
    // window (s, 0 off), z the window count + blend, w the fibres' own eastward slide (m/s at the equator)
    vec4  wind0;
    vec4  wind1;
    // (2026-11-08, pucks) Shallow cumulus heaps (cv2LowA): x "Shallow cumulus heaps" (0 = the old flat-walled profile),
    // y "Shallow cumulus depth" (the extra depth at full share: T x (1 + y)); z "Cumulus clustering", w "Natural cloud bases" (2026-12-29)
    vec4  pucks;
    // (2026-11-08, hurricane) A hurricane's CDO and eyewall (cv2CdoShare, cv2LowA "THE EYEWALL"): x "Hurricane sheet swirl"
    // (the sheet's spiral outline, frays and ripple), y "Hurricane eyewall" (the storm mass's ring round the eye), zw unused
    vec4  hurricane;
    // (2026-11-10, optics) The ice crystals' traced halo table (cv2_optics.glsl cv2IceOptics): x 1 = the table (0 = the analytic
    // lobes), y the Parry share of a region's well-aligned crystals (Parry arcs), z the singly-oriented-column share of its
    // halo crystals (tangent arcs), w "sky_light_depth": the sky's light through a cloud by its own depth (cloud_v2_march.comp kSkyDepthN)
    vec4  optics;
    // (2026-11-10, grain) x "cdc_base_band": the occupancy clipmap bake's extra reads over the low field's base
    // (cloud_v2_cdc.comp "THE BASE BAND"; 0 = off), y the city light from below's scale (2026-11-23, cloud_v2_march.comp
    // "CITY LIGHT FROM BELOW": a thick deck's base seen from below keeps the old flat term's level), z 1 = Low's cheap light,
    // w (2026-12-29) "Sky light through cloud" (cloud_v2_march.comp cv2SkyThru; 0 = the ambient alone, as before)
    vec4  grain;
    // -- flowmaps (2026-11-10, issue_20261109_184801 "Hurricane rotation"; cv2CycFlowAt, cloud_v2_resolve.comp) --
    // flowP: x "Hurricane rotation" (the cloud texture's angular rate as a share of the surface wind's, 0 = off), y the
    //   winding per flow-map window (rad; sets the window: it / the rate at the radius of maximum wind), z the window share
    //   each side of a renewal that cross-fades the phases, w spare
    // flowA: xyz the reprojected cyclone's axis (ECEF), w its read-rotation per frame at the RMW (rad, signed); flowB: xyz the
    //   storm-lock shift per frame (ECEF m), w its RMW (m); flowC: xyz the eye (ECEF m), w its outer reach (m; 0 = none)
    vec4  flowP;
    vec4  flowA;
    vec4  flowB;
    vec4  flowC;
    // (2026-11-10, storms) stormsA: x the moat strength ("Storm clear moat"), y its width (m), z its feathering, w the share of
    // storms with one; stormsB: x the cumulus top inside a storm object (share of the Cb top), y fullness, z overhang, w puffiness
    vec4  stormsA;
    vec4  stormsB;
    // (2026-11-11, hurrperf) x "cloud_deep_light_t" (cloud_v2_march.comp: a lit sample deeper than this transmittance borrows
    // the previous lit sample's light path; 0 = off), y "cloud_opacity_stop_t" (the ray's opacity stop; 0 = the 1% cut)
    vec4  hurrperf;
    // (2026-11-11, hurrlook) x "Hurricane eye cloud" (cv2LowA: the low cloud on the eye's floor; 1 = as before, 0 = clear); y "Cumulus shreds", z the strength under which a cell is weak, w "Altostratus veil" (2026-12-29, cv2FieldLow)
    vec4  hurrlook;
    // (2026-11-12, storms) x "Storm billow lobes" (cv2FieldLow: the cumulus-scale lobes' weight on deep convection), yzw unused
    vec4  storms2;
    // (2026-11-14, cloudflip) x "zero_cover_fade", y the threshold's and z the margin's lift at zero coverage (cv2ZeroCoverLift), w unused
    vec4  cloudflip;
    // (2026-11-23, nightvol) the transmittance volume's light: xyz its direction (Earth-fixed; the Sun by day, else the night
    // key: the brighter of the Moon and the supernova), w 1 = on for the night key (stvH.z stays the Sun's flag)
    vec4  stvKey;
    // (2026-12-30) the volume at a low Sun: xyz the eye on level 0 / 1 / 2's knots along the ray (mod 192; < 0: knots by height),
    // w the height (m) of the windows' centre over the eye (cloud_lightning.glsl cv2StvAlong)
    vec4  stvS;
    // xyz those levels' cells across the rays in b (m), w what takes the clouds' whole shadow besides the clouds: 1 the air, + 2 the ice cloud
    vec4  stvB;
    // (2027-01-01, issue_20270101_173637) The passing mirrors' beams that moved over the last frames, for the clouds' history
    // (cloud_v2_resolve.comp beamSwept), three vec4s each: where the beam lands now (xyz, ECEF m from the eye; w its radius,
    // 0 = none), where it landed then (xyz; w how much it moved, 0..1), and the direction toward its mirror (xyz).
    vec4  sweep[24];
} cv2;
#include "wind_field.glsl"

#endif // SATLIGHTSIM_CLOUDS_V2_PARAMS_GLSL
