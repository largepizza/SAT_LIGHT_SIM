# Earth / terrain and the sea

Terrain history, procedural terrain detail, ELEVATION ENCODING (read before touching terrain), water map, city lights, farms, the sea.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/terrain.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Active Development: Earth / Terrain Rendering

See `TERRAIN_PLAN.md` in the project root for the full step checklist and session log.
Read it at the start of any terrain-related session before making changes.

**Current state (as of 2026-07-17, session 29):**
- Steps 1, 2, 3, 4, 5, 5b, 6, 8 complete; C1–C8, C13, C15, C16 complete
- Phase E in progress (C13–C16: Cirrus rework, Anvil, Airglow, Aurora), sequenced ahead of
  C9/C11/C12. Full spec in `TERRAIN_PLAN.md`.
- **Cirrus (C13):** own standalone `cirrusMarch()` in `sat_sky.frag`, NOT a second `cloudMarch`
  call — `cloudMarch` already merges `layers[0]`/`[1]` (2-11km) into one low/mid shell, so there
  was no separate volumetric band to extend. Thin shell (700m) at `layers[1].shellAltM`,
  anisotropic streaks via a fixed global wind-axis compression (`cloud.cirrusWindAngle`/
  `cirrusStretch`, repurposed from the UBO's former `pad1`/`pad2`) — NOT a per-sample tangent
  decomposition (that's a no-op: the noise argument is purely radial from its own tangent frame).
  Sun-only lighting matching `evalCloudLayer`'s formula so it colour-matches the flat paste it
  crossfades against. See `TERRAIN_PLAN.md` session 21 log for the full writeup.
- **Airglow (C15):** three emissive bands (green 96km, sodium 90km, red 275km) gated by per-sample
  geographic day/night, not observer's. Green+sodium accumulate inside the existing `N_VIEW`
  atmosphere loop for free (their peaks fall inside its ~100km ceiling) and stay in `sat_sky.frag`.
  Red originally needed its own small 16-step supplemental march out to `R_EARTH+500km` since its
  peak/half-width sit well past that ceiling — extending the primary loop's far bound for one band
  would have coarsened the near-surface Rayleigh/Mie sampling everything else depends on; that red
  march itself moved to `cloud_march.comp` in session 29 (half-res, alongside aurora — see below),
  though the underlying peak/width/color constants and the day/night gating logic are unchanged.
  `CloudParams` UBO grew 176→192 bytes (all 3 pad slots were already consumed by C13) for 4 new gain
  fields (`airglowGain` master + per-band); peak altitude/width/color are hardcoded physical
  constants, not UBO fields. Reuses the analytic `warpPerlin3` noise (same one `cloudWarpOffset`
  uses) for horizontal patchiness — no new texture/binding. See `TERRAIN_PLAN.md` session 22 log for
  the original writeup, session 29 log for the move.
- **Airglow over time (2026-11-12, `sky_atmos.glsl` airglowTimeOfs / airglowWindDir / airglowNightK; red copies in
  cloud_march.comp).** The noise's time offset is a closed loop through noise space once a UTC day (radius 0.6:
  ~70 m/s of morphing at the 1600-km features), and the sample direction is turned about the pole by
  2 x `cloud.cloudPhase` (~47 m/s zonal; a whole multiple, so its 2-pi wrap is seamless). It was
  `pc.waveTime x 0.015` along x: ~24 km/s, and a jump at 00:00 UTC (`waveTime` = sim seconds in the day).
  Per-sample brightness (mean ~1 over a night, so the gains keep their meaning; hours since the sample's own
  sunset from the Sun's hour angle and the sunset hour angle): green 0.85 + 0.4 e^(-0.4 t) + a post-midnight
  bump at 2 h; sodium (0.9 + 0.2 e^(-t/3)) x a winter maximum (1 -/+ 0.45 at 45 deg, sin lat x sin dec);
  red 0.66 + 2.06 e^(-t/2) x (1 + 1.5 x the equatorial anomaly: |geomagnetic lat| ~15 deg +- 6, gone by 3-7 h
  after sunset). Above the air (40 -> 100 km) the bands are x the Sun's glare gate (`skyGlareVisibility`, the
  Milky Way's): with the Sun on screen from orbit the limb line stayed full beside its disc (39 levels -> 2).
  SKY_LITE has the gate and the curve's two large terms since 2026-11-21 ("Airglow in Planetarium" below; the
  noise helpers stay `#ifndef SKY_LITE`). Sky pass
  A/B at a night horizon (Atacama, 4 reps interleaved): 8.68 vs 8.84 ms without, GPU 16.64 vs 16.54, noise.
  Defaults since 2026-11-12 are the user's: gain 0.77 (was 0.066: from the ground the bands were < 1 level,
  invisible), red 0.005, sodium 0.095, coverage 0.47. Physical line ratios at a mid-latitude zenith are green
  ~250 R : sodium 30-150 R : red ~50-100 R: column-weighted, sodium 0.095 is ~1.3x green, which makes the limb
  line olive; ~0.02 reads green as in the ISS photographs (`harness_runs/airglow2`, o_na020).
- **Airglow behind the clouds (2026-11-15, issue_20261115_015559).** Green and sodium are added to the sky colour
  before `sat_sky.frag`'s cloud composite (`color * cloudB + cloudA`), so the clouds' transmittance covers them. The
  red band rides inside the half-res composite's `B_total` (`cloud_march.comp`), where it is added after the clouds:
  from under its 100-km shell it takes `A_total` (cirrus x cloud x plumes) and its derivative `gAA` into `gBA` (the
  full-res combine), and it is not marched where `A_total` < 1e-3. From above the shell its march runs from the eye to
  the top of the air, in front of every cloud, and is added unchanged. It had no cloud term: at dusk from 1.6 km the
  red band (with the geometric horizon's hard bottom edge, where the march stops on the ground) lay over an opaque
  rain cloud. At that view, over pixels with cloud transmittance < 0.05: red on - off 2.0 -> 0.13 levels; the clear
  sky's red share unchanged (0.72 vs 0.69). The aurora already took `A_total` cubed. Above 600 km the far cloud layer
  is composited behind the whole half-res composite (aurora and airglow in front of it), which is right there.
- **Airglow in Planetarium (SKY_LITE, 2026-11-21, issue_20261121_160405 shots 2-3 "Airglow is too intense in this
  mode", "makes the entire night sky green").** SKY_LITE has no per-step bands; after the N_VIEW loop it adds them in
  closed form, once a pixel, no noise (`sky_atmos.glsl` `airglowShellCol`: a shell at r0 with Gaussian half-width w
  holds 1.813 sqrt(2 r0 w) e^(-((b - r0) / w)^2) along a ray grazing over it at impact parameter b, and
  w sqrt(pi) / cos Z per crossing, sin Z = b / r0: one from under the shell, two from above and out again, one near
  the limb only (cos Z 0.18-0.32) for a ray from above down onto the Earth). It is the full sky's airglow at its MEAN
  level: both bands (green + sodium: the limb is olive, as the full sky's), x 0.6 (the patches' mean) x
  (1 - 0.727 x "Airglow coverage") (the mask's mean is 0.273; Monte Carlo of `warpPerlin3`), the green x 0.73 (the
  share of its Gaussian under R_ATMOS, where the full loop stops), x the night curve's two large terms (the evening
  decay e^(-0.4 h) as e^(1.5 sin of the Sun's height at the point); the sodium's winter maximum as it stands), x the
  Sun's glare gate above the air; night and those terms at the point the light comes from (the tangent point, else
  the shell crossing). The patches themselves are not drawn (the full noise + `airglowNightK` version measured the
  same at the report's views, 0.81 / 0.98 of Medium against 0.78 / 1.02, and cost 5.9 KB the tier does not have).
  What was wrong: (1) the block's level was set when "Airglow" was 0.066 and under the old tonemap; the default went
  to 0.77 on 2026-11-12 for AgX's toe, which SKY_LITE did not have (render-pipeline.md "Planetarium's light is the
  full sky's"); (2) it had the green band alone, with none of the loop's factors; (3) cos Z came from the RAY's
  nearest point to the Earth's centre, which for a ray going up from the ground is the eye itself, so every such ray
  took the horizon's slant (5.8 vertical columns): one flat green over the whole sky. Measured (RTX 3070 Ti,
  1920x1009, the report's views, against Medium with clouds, aurora and the red band knocked out, as Planetarium has
  them; linear luminance of the box, stars trimmed): the limb band from 572 km 3.31 x Medium -> 0.83
  (G/R 1.73 -> 1.04, Medium 1.06); the sky from the ground (Sun -5.8 deg) 7.10 x ->
  1.03, G/R 1.60 -> 1.06 (Medium 1.04), G/B 1.79 -> 0.74 (Medium
  0.71). Sky pass cost within noise (render-pipeline.md).
- **Raymarch-from-inside-a-volume fix (session 22):** `raySphere` reformulates `c = dot(ro,ro)-r*r`
  as `c = (|ro|-r)*(|ro|+r)` — the naive form catastrophically cancels at R_EARTH scale (~1e13
  float32 magnitude) exactly at grazing/near-tangent rays, i.e. every horizon, across all 29 call
  sites. Also: any shell march must classify the observer as below/inside/above the shell (keyed on
  `obsEffH`) rather than assuming a fixed forward root — `cloudMarch`/`cirrusMarch` already did this;
  the new airglow red-band march didn't, and broke (bright zenith band + horizon seams) once the
  observer flew (via the uncapped "Raise Elevation"/Q control) into or above the shell and looked
  outward, where the "always below" forward root goes negative. Fixed to match the established
  pattern. Any future shell march (Aurora/C16) needs this from the start — see
  `TERRAIN_PLAN.md` session 22 log.
- **Cloud march perf (session 22 follow-ups):** (1) `cloudMarch`'s C8 altitude-stratified stepping
  uncapped the real 3D step length for oblique rays (up to 50× the vertical step) — this is what
  made "clouds viewed from the side" undersample and band; now capped at a fixed `kCloudMaxStepM =
  250` (meters, not a multiple of the vertical step — see comment on why that matters at high
  `marchSteps`). (2) `cloud.lightSteps` (the "Light steps" slider) was declared but never read
  anywhere — the sun self-shadow cone hardcoded `N_CONE = 6` regardless; now wired up, and it's the
  dominant per-inCloud-sample cost. (3) That shadow cone is now also distance-gated
  (`cloud.shadowMaxDistM`, camera-relative) so far/orbital clouds skip it almost entirely, which
  paid for raising the render-distance cap (`cloud.maxRenderDistM`, replaces a hardcoded 80km) to
  reduce horizon pop-in. `CloudParams` grew again, 192→208 bytes. See `TERRAIN_PLAN.md` session 22
  log (multiple entries) for the full history.
- **Half-resolution cloud compute pass (session 23) — `cloudMarch()`/`cirrusMarch()` no longer live
  in `sat_sky.frag`.** They moved to `shaders/cloud_march.comp`, a new compute shader dispatched
  once per frame in `recordCompute()` at half `ctx.swapExtent` (1/4 the pixels). `sat_sky.frag`
  samples two `RGBA16_SFLOAT` targets (bindings 10/11) instead of marching per full-res pixel.
  Restructured (not just relocated): the compute-shader copies return an `(A, B)` affine-composite
  pair instead of mutating `color` in place, so cirrus-then-cloud combine into one exact
  `(A_total, B_total)` algebraically. No terrain data in the compute shader — `sat_sky.frag` does a
  post-hoc terrain-occlusion suppression using its own accurate `tSurface` against the sampled
  occlusion distance (exact for full occlusion, not for mid-shell partial truncation — accepted
  approximation). New `CloudMarchPC` push constant, new `cloudMarchDescSet` (7 bindings), 2 new
  `skyDescSet` bindings. See `TERRAIN_PLAN.md` session 23 log for the full design (why two targets,
  the barrier sequencing, the `init()` ordering constraints — several real mistakes were caught and
  fixed during design review before any code was written, don't repeat them).
- **Terrain-bleed bug fix + `cloudShadowFactor()` removed (session 23 follow-ups):** the terrain-
  suppression gate above initially used the opacity-gated `tCloudOcclude` (≥90% opaque only, meant
  for satellite depth), so most non-solid cloud rendered through terrain regardless of depth — a
  real bug, not the documented approximation. Fixed with a second, always-valid entry distance
  (`tEnterOut` from both march functions, combined via `min()`) stored in Target B's alpha;
  `cloudBlock` (displaced from that slot) is now derived from Target B's RGB instead. Separately:
  Release-build FPS testing showed the half-res compute move hadn't changed SURFACE performance at
  all (unchanged across the whole session, through every cloud-march fix) — `coverage=0` testing
  confirmed clouds were still the dominant surface cost anyway, pointing at `cloudShadowFactor()`
  (full-res cloud-shadow-on-terrain/ocean, untouched all session) as the real bottleneck. Removed
  outright per user decision (cloud shadowing on terrain isn't in use) rather than optimized — its
  `CloudParams` UBO slot reverted to `pad0`. See `TERRAIN_PLAN.md` session 23 log for both fixes.
- **Terrain/ocean/atmosphere perf follow-up (session 24):** fixed a real regression — the terrain
  march's altitude-scaled step count was `mix(320.0, 320.0, ...)` (a no-op, always paid the
  LEO-tuned 320-step budget at ground level too), restored to `mix(196.0, 320.0, ...)` matching its
  own comment. Also made 5 previously-hardcoded quality constants UBO-tunable (new sliders, all
  defaulting to prior fixed behavior): `N_VIEW`/`N_LIGHT` (main atmosphere loop, `cloud.viewSamples`/
  `lightSamples`) and ocean's `seaMap`/`seaMapDetail` octave counts + reflection sample count
  (`cloud.oceanSeaOctaves`/`oceanDetailOctaves`/`oceanReflSamples`). `CloudParams` grew 208→224
  bytes. **Session 29 update:** real GPU-timestamp profiling superseded the guess that `N_VIEW`/
  `N_LIGHT` (and a transmittance LUT) were the lead cost suspects — `optDepth`'s isolated cost was
  consistently near-zero; terrain's step-count formula (see below) and aurora (see its own entry)
  were the real dominant costs. See `TERRAIN_PLAN.md` session 24 log for the original follow-up,
  session 29 log for the profiling toolkit and the corrected picture, and "Subsystem: GPU
  Performance Profiling" below for how to re-run this kind of investigation.
- `SatDrawPC`, `PointDrawPC` and `CloudMarchPC` are all exactly **128 bytes** — the
  `maxPushConstantsSize` floor. `debugDisableMask` and the other per-frame tail fields ride in the
  CloudParams UBO now (`cloud.dbgDisableMask` etc.); see the **SatDrawPC** / **PointDrawPC** entries
  under "Subsystem: GPU Orbital Pipeline → Push constants" and the "Push-constant relief" block in
  `GpuCloudParams`. Both point pipeline layouts (`drawPipeLayout`, `starPipeLayout`) use
  `sizeof(PointDrawPC)`; `skyBgPipeLayout` uses `sizeof(SatDrawPC)`.
- Sky descriptor set has 33 bindings (0-32; 32 = the dust list `kDustBuf`, whose tail holds the engine lights the sea mirrors, 2026-10-20; 30 = the clouds' flash buffer and 31 = the clouds v2 UBO, for the clouds' shadows on the air, 2026-10-10; 29 = the far cloud layer `cloudFarImg`, a storage image read with imageLoad, review 18; 28 = the major-roads storage buffer for the city lights; 27 = the terrain material array, terrain v2 P3; 26 = terrainFrameBuf, the observer's detailed ground height
  from scene_depth.comp, 2026-09-25). Before that it had 26 (0-25; 22/23 the mesh targets, 24 the env star grid, 25 the
  sharp-reflection G-buffer — the last two read only by the SKY_ENV / SKY_REFL variants). The original 22 (0-21): GlowBuf, noise, moon, earthDay, earthNight, earthElev, earthSpec (the R8G8 water map since terrain v2 P2), earthClouds (since 2026-09-29 the v2 weather CUBE), cloudNoiseTex (sampler3D), CloudParams UBO, half-res cloud march targets A/B, lightDomeBuf, milkyWayTex, cityDayDetail, cityNightDetail, auroraNoiseTex (sampler3D), reflectBeamsBuf, beamGlowDomeBuf, sceneDepthTex, oceanGlintBuf, groundBeamsBuf. Binding 18 was `cloudShadowTex` until that pass was deleted; 19/20 were compacted down into 18/19 rather than leaving a hole, since the C++ side fills its binding array contiguously. groundBeamsBuf (21, perf follow-up) is the CPU-compacted, observer-range-culled subset of reflectBeamsBuf that sat_sky.frag's ground-spot loop reads instead of the raw (up to 2048-entry) buffer — see GpuGroundBeams in SatelliteSim.h. **As of 2026-08-10 its entries are `GpuGroundBeam` (32 bytes), not raw `GpuReflectBeam`** — a pre-solved record, see "Beam ground-spot CPU hoist" below
- GPU-side observer ground height lookup added; CPU observer height also corrected (see elevation encoding below)
- `sat_sky.frag` ground path: terrain march step count is path-length-adaptive as of session 29
  (`kN` scales with this ray's own `tExit`, clamped to a user-tuned [64,164] range — the old
  altitude-only formula gave a grazing/horizon ray and a steep ray from the same observer altitude
  identical step budgets regardless of how much further the grazing ray actually travels, a real
  bug contributing to reported terrain jitter, not just under-tuned; see `TERRAIN_PLAN.md` session
  29 log) + 12-step binary search; terrain hits use gradient-computed normals; sea-level sphere
  fallback; satellites/stars depth-tested against terrain (gl_FragDepth — since Phase 4 the unified log-distance
  encoding, see "Unified scene depth"; originally close terrain → [0, 0.5),
  sky → 1.0)
- **Rings round the nadir from altitude were the god-ray froxels' samples inside the Earth** (issue_20261124_185624,
  2026-11-24; 11.61 N 102.99 E, 53.7 km, day): sawtooth bands of 2-6 levels in the air over the sea, centred under the
  eye. Not the atmosphere loop's own sampling (step count 64, `sky_ap` 0, atmStepAttn's node switch: unchanged): in its
  MIE in-scatter (Rayleigh off: still there; Mie off: gone), and only through the clouds'/terrain's shadow on the air read
  from the froxel volume (`godray_froxels` 0 or `terrain_godrays` 0: gone). A froxel slice is ~15% of its distance deep;
  its samples past the sea read the terrain shadow map inside the Earth (T ~ 0), and the loop's trilinear read at its
  steps (all in front of the surface) took a share of that darkness that grew across each slice and dropped at the
  next: rings of constant distance, in the Mie because the haze sits at the ray's low end (~10% of it). The froxel fill
  now clamps its samples to the ray's sea-level hit (cloud_v2_froxel.comp). Ring measure at the report view (red, sea
  band high-pass sd): 0.61 -> 0.23, the exact per-step path 0.24; 20 / 120 km at or under the exact path. Land above
  sea level can still put a slice's far samples inside a hill (the froxel pass has no surface; open, fainter: land is
  textured). Multiple scattering off made them stronger: it adds an unshadowed fill.
- **The atmosphere loop's densities are INTEGRATED over each step** (2026-10-24, issue 20261023_230542 "Rings in the
  sky"): exp(-h / H) averaged exactly for a height linear from the step's start to its end (`atmHalfAvg3`, the start's
  exponentials carried from the last step's end: one vec3 exp a step, as before), split at the middle only for the step
  holding the ray's lowest point (a ray dipping toward the horizon from altitude), for the Rayleigh, the Mie and the "Haze
  near clouds" columns. With the default "View samples (min)" 6.5 (~15-km steps looking up) the midpoint sample of the Mie
  (1.2 km scale height) and the haze (2.5 km) was off by up to ~50x, and N_VIEW is a whole number that grows with the
  path's length: each time it stepped, every few degrees from the zenith, the haze's share jumped — concentric rings round
  the zenith, gone at 32 samples (the A/B that found it). Smaller N-dependent terms went with it: a step's in-scatter is
  attenuated to the step's MIDDLE (`odR_cam - 0.5 densR0`; by the whole step, the first ~15-km step looking up lost ~13%
  of its blue to its own Rayleigh column), and the god rays' shadow is weighted along the step by the Rayleigh (8 km) and
  the Mie + haze (1.5 km) profiles separately (`shK` / `shKMie`, geometric weights: two exps a step; it was one 3-km
  weighting, switched off past 30 km). Ring strength (high-pass of the zenith's radial profile, issue view): 0.158 ->
  0.069, the 32-sample reference 0.057 (0.047 without god rays); a faint step remains with god rays on (open). The zenith
  now carries its real Mie column (a little hazier overhead, mean +1-3 levels in the matrix stills; the horizon,
  already finely sampled, unchanged). SKY_LITE 226.8 of 230.4 KB. Its cost was NOT as before: interleaved in one app the
  sky pass was +0.5..+1.0 ms in every matrix cell (three divisions and an extra exp a step, four exps a step for the god
  rays' weights, a second inlined copy of the froxel lookups); perf pass 3 (2026-10-24, "Clouds v2" above) took it back to
  within +0.0..+0.4 ms of the midpoint version with the same image: `atmHalfAvg3(ea, eb, dh)` takes one reciprocal, the
  god-ray weights are ray constants, and the step's reads and the piece-in-front's share one loop.
- **The atmosphere loop starts where the ray ENTERS the atmosphere** (`tStart`, 2026-09-29), not at the eye:
  from orbit nearly every N_VIEW step fell in the vacuum above R_ATMOS (zero density, but each still paid the
  city-glow fetch, the trig and the airglow noise) while the few left in the air undersampled it. Knockout
  sweep at 2000 km: the loop was 13 of the sky pass's 16.6 ms. Sky pass 420 km 6.9 -> 3.3 ms, 2000 km
  16.5 -> 4.9, 10000 km 5.2 -> 2.3; images within ~1/255 (harness_runs/impostor). Every other atmosphere
  integral (cloud airlight, airglow red, godrays) already started at the entry. The same measurement showed
  a far-field cloud impostor is not worth building: the cloud march gets CHEAPER with altitude (10 ms at
  420 km, 8.5 at 2000, 4 at 10000, 2 at GEO), and at LEO a pixel is only ~1-2 km, finer than a globe-wide bake.
- Ocean wave material: specular map (binding 6) gates UBO-tunable-octave noise wave normals +
  Blinn-Phong sun glint (exp=300) + Schlick Fresnel on sea-level sphere hits
- **Volumetric clouds (C7+C8):** shell march with full C8 lighting:
  - `cloudDensity` takes two UVW args — `uvwPresence` (Z=posZ) for Perlin R threshold,
    `uvwDetail` (Z=hNorm×kVertTiles) for Worley erosion. Keeps cloud-existence horizontal only.
  - **Altitude-stratified stepping:** `stepLen = (shellThick/N) / max(abs(dir.z), 0.02)`.
    Equal altitude per step regardless of ray angle — no oblique-angle slab artifacts.
  - **Spectral sun color:** `sunColorCloud` from `optDepth` at shell entry → orange/red at sunset.
    Night-side gated by Earth shadow test. Replaces old gray `vec3(1.0)` lighting.
  - **Night darkening:** ambient transitions from blue day dome to near-zero at night using
    per-sample `dot(normalize(pECEF), sunDirECEF)` geographic terminator check.
  - **City upwelling:** `earthNightTex` at mip 3 contributes warm orange into cloud bases at night.
- **Aurora (C16):** visual design centered on the geomagnetic pole (`kGeomagPoleECEF`, antipodal
  dipole model covers both hemispheres with one constant), colatitude oval band (`auroraOvalMask`)
  with ripple-warped centerline, anisotropic curtain-fold noise (`auroraCurtainNoise` — high freq
  along azimuth for many separate folds, low freq along colatitude so each fold reads as a long
  streak, not a blob). Day-gated PER-SAMPLE on that sample's own geographic day/night (mirrors
  airglowRed's `rDayness`/`rNight`). `CloudParams` grew 288→304 bytes for `stormStrength` +
  `auroraGain` (mirrored in `cloud_march.comp`, which hand-duplicates this UBO layout, and in
  `GpuCloudParams`). `kAuroraScale = 0.000001`, same order as `kAirglowScale`. Visual
  design/tuning **DONE, closed 2026-07-16 (session 28 follow-up #22) after 22 follow-up rounds**
  — brightness/exposure, per-sample day/night gating, fold axis/unit calibration, cloud occlusion
  depth-ordering, terrain/ocean/cloud ambient lighting + ocean reflection glint, atmospheric
  extinction, light-pollution/moonlight suppression, a sigmoid-based airglow blend at both shell
  edges, per-column elevation variation, and organic domain-warped shimmer evolution. See
  `TERRAIN_PLAN.md` session 28 log (all 22 follow-ups) for the full design and bug history.
  **Architecture changed significantly in session 29 for performance** (a ~40fps-swing cost down
  to a minor one) — read this before touching aurora code:
  - The sky curtain march itself (whole-ray bounding pre-check → adaptive-step march →
    light-pollution/moonlight suppression → extinction) moved OUT of `sat_sky.frag` into
    `cloud_march.comp`'s `auroraMarchCS`, running at half resolution alongside clouds/cirrus.
    Its result folds additively into the same `B_total` channel clouds already write — no new
    sampling code needed in `sat_sky.frag`.
  - `sat_sky.frag` keeps its own copies of `auroraFrame`/`auroraCoverage`/`auroraOvalMask`/
    `auroraCurtainNoise`/`auroraSampleAt` — still used by `auroraGlowAt` (terrain/ocean ambient
    lighting) and the ocean sky-reflection's own aurora sample, both legitimately full-resolution.
    `cloud_march.comp` has near-verbatim duplicates of the same functions for its own march — keep
    both copies in sync, same standing rule as the cloud/cirrus code this file already duplicates.
  - Most of the curtain-fold and column-window noise is now baked into a texture
    (`aurora_noise.comp`, 1024×16×256 RGBA8, `createAuroraNoisePipeline` — same one-shot-bake-at-
    init pattern as `cloud_noise.comp`) instead of computed live via `warpPerlin3` every sample —
    the direct fix for "aurora is much more expensive than clouds despite looking simpler," since
    clouds' noise was already baked in a prior session and aurora's never was. New descriptor
    binding 16 (`auroraNoiseTex`, sampler3D) on `sat_sky.frag`'s set, binding 8 on
    `cloud_march.comp`'s own set (separate descriptor sets, same underlying image/sampler).
  - Real behavior change, not just perf: aurora now respects terrain occlusion the same way clouds
    do (folded into the same terrain-gated composite branch) — previously it ignored terrain
    entirely. Judged more physically correct and accepted without further tuning.
  - `kAuroraStepsMin`/`kAuroraStepsMax` are 4/64 (was 24/160) — user-tuned in-app; the min rarely
    binds (a straight-down path through the ~200km shell is already ~14 steps at the target
    resolution). See `TERRAIN_PLAN.md` session 29 log for the full four-round history (step cap →
    pre-filters → noise bake → resolution move) and the specific approximations each step accepted.
- **Aurora sheets (2026-09-30, `cloud_march.comp` auroraSheetIndex / auroraSheetLight, in
  auroraMarchSegment).** Thin emissive curtains over the diffuse volume: the level sets S = n of an index
  field (colatitude / spacing + a sum of travelling waves; where its gradient across the oval passes 1 the
  sheets fold into curls). Each ray crossing is integrated EXACTLY: emission x sigma sqrt(2 pi) / |dS/dt|
  (the path length through a Gaussian sheet, capped at two steps), so edge-on curtains are crisp ribbons at
  any resolution with no sampling noise; crossings are found between the volume march's own samples and
  refined by two regula-falsi steps on the exact index. **Review 11:** each sheet is integrated over each STEP
  with S linear in t (erf of both ends; candidates within 1.2 sigma of the step's S range, faded at the edge), and
  the march start is jittered per pixel and per frame (IGN + the TAA's Halton phase, `gAurJitter`). The first cut
  credited a whole Gaussian (capped at two steps) to the step holding a crossing and nothing otherwise: where a ray
  grazed a fold, detection flipped with the elevation, drawing stacked horizontal zigzags (user report). Without
  the jitter soft bands remain (piecewise-linear S). Cost +0.55 ms in a Coldfoot storm view (the first cut +0.21;
  3-sigma candidates +0.9). Crisp or fuzzy per sheet and per ~500 km of oval;
  a sharp lower border (pink N2 edge), rays (field-aligned striations: from the ground they converge on the
  magnetic zenith as a corona), red tops. The index is carried across EVERY sample (dropping it where the
  oval mask was 0 cut the sheets in whole-step chunks: a staircase). Folds finer than the 15-km steps alias
  (a crossing and its return inside one step are missed): the 71x wave does not scale with "Sheet folds",
  capped at 2. Cost +0.55 ms of cloud march in a storm. Settings (Atmosphere tab, aurora): "Curtain sheets"
  `clouds.aurora_sheets` 1.4, "Sheet spacing (deg)" 0.34, "Crisp sheets (share)" 0.77, "Sheet folds" 1.1 (2026-10-20; slots
  215-218, UBO `auroraSheets`). The aurora's light on the ground (terrain and sea) was REMOVED the same day
  (the user: green and bad); `auroraContribTerrain` stays as a zero term. Test from a DARK site (Coldfoot,
  67.25 N 150.18 W, December): Fairbanks' skyglow gates the aurora out. `scripts/aurora_sheets.satcmd`.
  - **Sheets in pieces (2026-12-16, issue_20261216_225144: "banding on aurora", a fine diagonal hatch in the storm
    curtains from 570 km that flickered paused).** From orbit a limb-grazing ray takes ~80-km steps (64 over a ~5000-km
    chord through the 700-km storm shell), and across one step the index S is far from linear (the 29x and 71x az folds
    turn by 1-2.6 rad), so the per-step linear-S crossings and erf path lengths changed with the step's offset: bands on
    the step lattice (seen with the jitter held at 0.5), which the per-pixel IGN jitter turned into the hatch and the
    user's sky TAA weights (0.42 still / 0.49 moving) did not average out. It was the SHEETS (aurora_sheets 0: no hatch),
    not the volume or the jitter pattern (a hash jitter gave grain, the same flicker). A step longer than
    `kAurSheetStepM` (20 km) now reads S at 3 interior points with `auroraSheetIndexLerp` (the frame - colatitude,
    azimuth, oval centre - interpolated between the step's samples, four sines), takes each sheet's first crossing on
    the 4 linear pieces and sums the erf integral over all of them; shorter steps interpolate the points (one piece).
    The regula-falsi refinement reads the same interpolated index (it read the point's full frame three times), and
    h / az at the crossing are linear in the step. Measured at the report's shot (1920x1009, 3070 Ti, user settings,
    run harness_runs/c02_diag5 in the c02 worktree): hatch FFT peak (crop x 700-1100, y 400-640, the ~13.6-px bins at
    -52..-68 deg) 0.0272 -> 0.0068 paused, 0.0646 -> 0.0166 at 10x (the 4x-denser reference march: 0.0072 / 0.0163);
    frame-to-frame flicker 1.04 -> 0.20 paused, 3.78 -> 1.05 at 10x; cloud march 10.84 -> 10.23 ms (A-vs-A 10.83 /
    10.85; composite 255 -> 254 registers, no spills). The hatch crop is 10% dimmer (35.1 -> 31.5): the coarse chord
    credited a fold whose ends land at nearly the same S as a ray running along the sheet for the whole step; the
    reference march reads 30.6. The whole curtain band is within 1%. Tried and dropped: exact per-point S
    (`auroraSheetIndexAt`) at the sub-points, +2.4 ms; per-sub-step candidates, +3 ms; 128 volume steps, +2.7 ms; the
    local slope at each crossing alone, hatch only 2.2x lower; 8 candidates per step, no change; 2 pieces, -1.35 ms
    but the hatch only 2.5x lower.
- **The auroral oval + space weather (2026-10-03, `include/aurora_oval.glsl`, `src/simulations/SpaceWeather.h/.cpp`).**
  The oval is a RING fixed relative to the SUN: magnetic local time from `cloud.auroraMidnight` (the anti-Sun
  direction projected on the dipole's equatorial plane), widest and furthest equatorward at ~23 MLT, thin at noon,
  the polar cap inside it dark; a sharp poleward edge (discrete arcs) and a soft equatorward one (diffuse aurora;
  the sheets carry a quarter of their light there, `auroraDiscreteShare`). Its edges are Feldstein-Starkov-like
  functions of an activity index Kp (`auroraOvalBounds`: midnight equatorward edge 66.5 - 2.1 Kp MLAT, Kp 9 ->
  ~47), brightness 0.4 + 0.2 Kp (1 at Kp 3). It replaced a band at 20 deg colatitude (+8 x storm) that faded
  out over TWICE its width: at the default storm it was lit from ~5 deg off the pole, a cap. **Kp is a pure
  function of sim time** (`spaceWeatherAt`, CPU double, each frame into the UBO's auroraMidnight / auroraOval /
  auroraSub / auroraOval2, 864 -> 928): the 11-year cycle (cycle 25 min Dec 2019), recurrent coronal-hole
  streams (27.27 d, a hole lives ~6 rotations), CME storms (a daily Poisson chance x cycle x the Russell-McPherron
  equinox bias; sudden commencement, a 3-9 h main phase, a 0.5-1.3 d recovery; peak Kp from knots fitted to
  NOAA's per-cycle counts — measured 936 / 501 / 174 / 103 / 9 three-hour intervals at G1-G5 against NOAA's
  1700 / 600 / 200 / 100 / 4), and substorms (2.5-h bins, ~2.5 a day, more with activity: onset near 23 MLT,
  a bulge pushed 2-6.5 deg poleward that widens and drifts west, brighter and filled in, ~2 h). Time reversal,
  warp and bookmarks see the same storm. `cloud.stormStrength` (fold chaos, coverage fill) is now DERIVED:
  (Kp - 1) / 9, max 0.85 (at 1 the coverage gate filled the oval). Atmosphere tab: "AURORA NOW" readout,
  "Space weather (0 manual / 1 auto)" (slot 258), "Aurora Kp (manual)" (slot 25, was "Storm strength"),
  "Storm frequency (x)" (slot 259); keys `clouds.aurora_activity_auto / aurora_kp_manual / aurora_storm_rate`
  (`storm_strength` is no longer read). The ambience's `aurora` driver uses the CPU mirror
  (`auroraOvalWeightCpu`). Harness `aurora` (docs/HARNESS.md). Open: a storm from orbit is a filled ring of
  concentric bands (the coverage noise varies with colatitude by design); the noise azimuth is still Earth-fixed
  while the oval is Sun-fixed; no dawn-side omega bands / pulsating aurora; the dipole axis is fixed (no IGRF).
- **Aurora storms + a physical sky gate (2026-10-14, issue 20261014_193231; `cloud_march.comp`, `include/darksky.glsl`,
  UBO `auroraStorm` / `auroraSky`, 928 -> 960; Atmosphere tab slots 298-301, keys `clouds.aurora_storm_features` 1.2 /
  `aurora_blue_rays` 0.004 / `aurora_arc_systems` 1 (0-1; was 2 past its slider until 2026-10-21, the coverage threshold remapped so 1 is that look) / `aurora_storm_red` 1.1; defaults since 2026-10-20).**
  - **The gate (the bug):** a Kp 9 storm was invisible from an Iowa farm and from Arizona and was cut off along a hard
    azimuth toward a town. The aurora read the Milky Way's dark-sky dome: a LOG ramp from 1e-6 (a raw glow of 0.01 is
    already 83% "city"; a sector of 0 beside one of 0.83 = the hard edge; populated farmland = 1.0 in every sector,
    harness `state` -> `light_dome`) toward an artistic 13 mag/arcsec^2. It now takes `darkSkySkyMagLinear`: skyglow is
    ADDED light, sky = pristine x (1 + d / 0.0241) with d the dome's compression undone (d / (d + 0.08) ->
    d), so a downtown core reads ~18 (Bortle 8-9), rural Arizona / Iowa ~21.3, Fairbanks ~20; and the aurora's
    brightness scale is the physical 2.5 mag per decade (was 0.85: every part of a display went at once). Still 1 under
    a pristine sky. **Since 2026-10-28 the sky is the skyglow model** ("Light Pollution Dome"), shared with the Milky Way
    and zodiacal light (`darkSkySkyMagLinear` = `darkSkySkyMag`): Iowa farm 21.7, Arizona 21.0, BC 21.7 mag/arcsec^2.
  - **Arc systems** (`auroraArcWeight`): sheets in groups of 5, ~70% of groups an arc system bright over 1-2 stretches
    of the oval (thousands of km), mean ~1, bright parts ~6x; the diffuse volume follows at 0.6. The storm coverage
    no longer fills the oval (-0.35 instead of -0.6 at "Arc systems" 1; both copies of `auroraCoverage`). A first cut
    (55% of groups, shorter stretches, coverage -0.2) left a Kp 9 sky over Coldfoot almost empty.
  - **Storm look** (`auroraStormHi` = smoothstep(Kp 5, 8.5)): a share of sheets rising with the storm are TALL (decay
    190 km, red from ~35-105 km above the border, stronger rays: red pillars), bright sheets get a magenta lower border
    9 km lower and magenta between green and red; sunlit tops add N2+ blue. **Storm red** (`auroraStormRed`): 630-nm
    glow 290-380 km up, up to 7 deg equatorward of the green edge (CPU `auroraGpuParams` widens `auroraOval2.y`), patchy,
    faint from orbit, a red northern sky from 41 deg MLAT at Kp 9. **Blue rays** (rare, like sprites): a ~100-km stretch of a
    sheet (one per ~220-km cell at the chance x smoothstep(Kp 4, 7)) whose own rays stand to 350-650 km, soft-ended,
    tapering, blue where sunlit, the sheet's dim red otherwise. A first cut (one ~10-km flat ray, magenta unlit) drew
    isolated straight lines from orbit (shots 7, 9). The march's top rises 410 -> 700 km with the storm while any of
    these is on, and every sheet fades out over the top 35% of the march's reach above 100 km (`gAurTopM`): from
    590 km the red pillars ended on a hard ceiling where lines of sight left the 700-km shell (shot 8).
  - Cost: within noise (Kp 9 at Coldfoot 13.79 vs 13.85 ms with all four off). Harness scenes: `harness_runs/aur14`.
    Open: from orbit the oval still shows the volume's concentric fold rings; blue rays are untested in sunlight
    (no dusk view framed one yet); how it looks is the user's to judge.
- **Next:** C14 (Anvil) remains not started — deferred repeatedly in favor of C15/C16 per the
  2026-07-12 session — and can be picked up whenever; it has no dependency on C15/C16. Otherwise
  Phase E is complete (C13, C15, C16 done); C9/C11/C12 and noise-repetition cleanup are next in
  line per the 2026-07-12 planning session's priority order. Resolution scaling shipped in session
  29 (background-only, satellites/stars/UI always native res) — see "Subsystem: Resolution
  Scaling" below.

### Streamed elevation (2026-12-22) — `shaders/include/terrain_stream.glsl`, `SatelliteSimTerrainStream.cpp`

Real ground round the observer from public web-mercator elevation tiles (Terrain Tiles on AWS's open data: 256 px,
terrarium PNG, zoom 7-13, ~13-19 m a pixel at the finest), baked into the terrain clipmap in place of the DEM and its
procedural detail. Compiled in with `SAT_TERRAIN_STREAM` / `-DTD_STREAM` where there is a fetch: the browser build
(`web/vkwgpu/platform.cpp`) and Windows (`src/TileFetch.cpp`: WinHTTP, 8 threads, what was fetched kept in
`%LOCALAPPDATA%/SatLightSim/tile_cache`, 1 GB at most, shared with harness runs; CMake option `SAT_TERRAIN_STREAM`).
`clouds.terrain_stream` 1 = on. Without the define the shaders and the clipmap do what they did.

- **Needles** (2026-12-31, `src/TerrainNeedles.cpp`, called where a tile is decoded; issue_20261231_172138, _172344). The tiles hold false towers and pits:
  a cone of 3,639 m on a 2,000-m ridge at Ciudad Bolivar at every zoom, 2,170 m beside -741 m in Sydney at zoom 12 and coarser (13 is right), a pit of
  -24 km in Suriname. A point that stands over (or under) everything a window of 3, 5, 9, 17 or 33 pixels can be laid on by more than 3 x the
  window's width and 250 m goes, with its foot, and the hole is filled from its rim. At zoom 10 and coarser the limit falls with the width to
  1.3, for a needle is blurred there. In a tile that had one and is gentle (200 m between its 5th and 95th percentile) a second pass takes the lower ones (1.2 x, 60 m).
  - Checked on 11,054 cached tiles and 28 of the steepest places on Earth: Matterhorn, Eiger, Nanga Parbat, Fitz Roy, the Troll Wall and Devils Tower
    keep every pixel. Do NOT mirror a tile at its edge (a wall becomes a notch: the Troll Wall lost 700 m; it is continued by a turn about the edge), nor
    use the falling limit at zoom 11 to 13 (K2 and Kinabalu lost real walls).
  - Limits: a needle cut by the tile's edge can leave its flank; 5 ms a tile on the decoder's thread. `state` -> `terrain_clip.stream.needles` = tiles mended.
- **Nothing finer than zoom 9 within 0.7 degrees of 180 E/W** (`tsBroken`; issue_20261230_134324): the tiles do not fit each other there. The mean
  step at a tile's edge is 50-290 m at zoom 11-13 (0.1-3 m ten degrees west), dark lines every 4 km; zoom 10 has a straight cliff of ~26 m through
  Chukotka and lacks Taveuni east of 180. Zoom 9 is whole (110 m a pixel in Chukotka, 290 m in Fiji) but for a small step at 180 itself.
- **Not south of 60 S** (`kTsSouth`): the tiles hold a coarse sea-floor model there (no Hut Point at McMurdo, the ice
  shelves under the sea), so none is asked for and the global map stands in, as for any missing tile.
- **North of 59.5 N the fine tiles are checked against zoom 10** (`tsBadShare`; the CPU's `terrainStreamHeightM` the same): zoom 11
  and up are ArcticDEM there, stereo pairs, which match nothing over water (Anchorage's Knik Arm: 495 m rocks, -1,551 m pits,
  under the reflector beams' best-known site). A height outside zoom 10's 4 x 4 pixels by more than 2 m (flat sea) or 10 m, plus half
  their range, gives way to zoom 10's. Only Alaska's zoom 10 is good enough to judge the land too; elsewhere only where it and the
  water map both have the sea. Tromso, Geiranger and the Matanuska valley: under 0.01 % of the ground changed. This is the guess for a tile
  that has no mask (below).
- **North of 59.5 N the sea and its shore are OpenStreetMap's** (`SatelliteSimShoreMask.cpp`, `clouds.shore_mask` 1; issue_20261229_190028).
  The elevation tiles do not know the sea there: half of Nuuk's harbour stood over 55 m, with spikes of 600, so 28 % of its water
  was drawn as land and 12 % of its land as sea. The vector tiles the streets come from have the sea as polygons that agree with the
  photographs on 98 % of the pixels. An elevation tile of any zoom is put right on the CPU before it is drawn (`wmFix`): below zero under OSM's
  `ocean` / `dock`, above it elsewhere, as deep beside the shore as the land is high, so the interpolated zero stays on the shore.
  - **Quays.** At zoom 13 the land is one pixel wider than OSM's (8 m at Nuuk): 0.7 km of Nuuk's quay roads and house walls lay on the
    shoreline or just past it, under water; 60 m are left, a track 3 km north of the town. Against the photograph: water drawn as land
    2.4 %, land drawn as water 1.0 %.
  - **The cliff.** ArcticDEM's heights are over the ellipsoid, so the shore stood at the geoid's height (Nuuk 28 m, Reykjavik 66, Iqaluit
    -11; Norway's tiles are another survey's and right). The land's low end along the shore, never more than the geoid (EGM96, a table
    of 5 degrees), is taken off and given back over ~400 m. Farther inland the ground keeps the ellipsoid's height: the whole tile let down
    would part it from zoom 10 and coarser, which are over the geoid.
  - **Tiles.** Vector tiles of zoom 12 for the elevation's 13 and 12, of 10 for 11 and 10, of 8 for 9 and 8, of 7 for 7, in the elevation's own windows, asked
    for with the streets off too. A tile waits for its mask, 10 s at most and not once the request has failed; until then the next coarser ground stands there, not the wrong one.
    `GpuTerrainClip::mk` says which tiles have it: there the bake takes the tile's own zero for the shore (`tsMasked`).
  - **Zoom 9 and coarser** are what is drawn from about 10 km up (the clipmap's level 8 has 85 m a texel). Their sea floor is kilometres
    coarse: uncorrected, Nuuk's fjords were ground painted with the photograph's blue up to the 5-km map's shore, and 13 % of the picture
    changed between 12 and 6 km. A tile that reaches south of 59.5 N stays as it came, so for zoom 7 the correction begins at 60 N.
    A pixel there is land from 30, 25 and 18 % of land on (zoom 9, 8, 7), for skerries are narrower than it: by the pixel's middle
    Bergen lost 10 % of its land at zoom 7; now 5, and the land keeps its area within ~1 % of a tile.
  - `cpuTerrainHeightM` reads the corrected copy (`TsSlot::f`), so the eye, the pads and the picture have one ground.
- **One place reads the elevation tiles: the clipmap's bake.** The marches, the raster mesh and the sky pass read the clipmap as
  before, so the tiles cost them nothing and need no texture binding of theirs (the sky pass has none to spare).
- **A holds the GROUND, not the detail** (the difference from the desktop's clipmap): DEM, tiles, octaves and erosion in
  one number, negative in the sea. `tsGround` is one gather where the desktop's march reads the DEM, the water map, A and
  the erosion. Its zero is the coastline, so coasts are the tiles' 30-m ones, not the water map's 5-km ones. B holds the
  whole ground's slope (the shading normal comes from it, no octave is evaluated at a hit), the relief's sign for the
  materials, and the streamed share.
- **Sea or land**: `ts.h` against a threshold moved by the water map's distance to shore: 0.3 m at the map's coast, 6 m
  far out (noise in the sea's data is not an island), -12 m from 6 km inland (a polder is not the sea). Checked round
  Amsterdam: Haarlemmermeer dry, the Wadden islands and the IJsselmeer right.
- **Lakes** keep the water map's outline, only where the ground is flat (slope under 0.03): its outlines climb banks.
  A salt lake's fine tiles are not flat (whole metres with 2 m of noise), so over a lake of the map **zoom 10 is the ground where zoom 10 is
  flat** (`kTsLakeFlat`: whole up to a slope of 0.0225, gone at 0.03: the salt pans reach 0.02; issue_20261229_192233), out to the
  drawn shore, which the coves (`tdShoreOffset`) move by up to 700 m. Share of Poopo that
  failed the slope test at zoom 13 / 12 / 11: 38 / 17 / 1 %, a net of ground on the water that changed with the distance; now 0.0 %.
  Reservoirs and steep shores keep the fine tiles, for zoom 10 is steep there too (zoom 12, Lake Powell 45 -> 41 %, Geneva 11.8 -> 10.6 %,
  Tahoe, Baikal unchanged): there the test is right, the map's coarse outline lies on the bank.
- **Octaves**: cells of 128 m and up (what 13-19 m pixels resolve) and the erosion fade out by the tiles' share; 64, 32
  and 16 m stay. Within 24 pixels of a missing tile or the window's edge the share fades to the next coarser zoom, last
  to the DEM.
- **A level reads the zoom whose pixel is at least 0.9 of its texel** (`tsZoomFor` = `tsSample`'s k0; keep the two equal: the
  dirty rectangles depend on it). Cubic B-spline: bilinear drew 19-m facets in the normals.
- **Pixel positions are differences from the observer** (longitude by atan2 of the small ECEF offset, mercator latitude by
  atanh of the sine's change), added to the CPU's double pixel: an absolute zoom-13 pixel in a float steps by 1/8 pixel.
- **Two more clipmap levels** (13, lod 4096 m) carry tiles out to ~600 km; past the last level the DEM itself and the
  water map's sea (`tsGround`): not `tdDemAt`, whose shores, coves, surge and pads are far under a pixel there and whose
  code a compiler writes out at each of `tsGround`'s ~14 calls (a fifth of the sky shader's size and build time).
- **Tiles**: 6 x 6 per zoom, toroidal by tile number, near before far and coarse slightly before fine, 16 in flight, none
  finer than the clipmap reads at this height, none whose window is crossed faster than ~1.5 tiles a second. A full set is
  252 tiles, ~31 MB in the Alps. An arrival marks its footprint in each level that reads it or falls back to it; at most
  3 M texels are baked a frame.
- **`cpuTerrainHeightM` reads the same tiles** (16-bit copies, the same B-spline, lakes and zoom-10 check as `tsSample`; the water map's
  distance and level bytes round the eye by `launchsim::shoreDistNearCpu`: the rule for lakes is for lakes only, a hill of Nuuk that the 5-km
  map has in the sea came out 52 m too low without the level), and an eye under 5 km keeps its height above ground when a
  tile changes the ground under it. The GPU's ground under the eye comes from the clipmap (scene_depth's frame pass runs
  the clipmap variant). A held depth (`sceneDepthHoldHash`) includes `tcBakes`.
- The passes that stand things on the ground (`city_sprites`, `bolt_ground`, `wildfire_ground`) have `_clip` variants
  that read the streamed ground (set 1 = `tcSet`), built and used in the browser only.
- Known limits: the clouds' terrain sun (`cloud_v2_terrsun.comp`) and the weather cube's ground stay on the DEM.

### Streamed ground colour (2026-12-22) — `shaders/include/ground_imagery.glsl`, `SatelliteSimGroundImagery.cpp`

Satellite pictures round the observer over the 5-km day map: EOxCloudless 2016 (EOX, Sentinel-2, 10 m), web-mercator JPEG
tiles of 256 px, zoom 14-6, fetched like the elevation (same `SAT_TERRAIN_STREAM`). `clouds.ground_imagery` 1 = on.

- **The licence decides the year**: 2016 (world) and 2017 (Europe only) are CC BY 4.0; 2018 on are CC BY-NC-SA. The credit is
  in Settings > Attributions. The service is free and slows down heavy users: 12 requests in flight, and patience
  after a failure ("When a tile fails" below). A busy public site needs its own copy of the tiles.
- **Read by the sky shader itself** (`giGround`, set 1 binding 5), not baked into the clipmap: the sampler's own trilinear
  and 8x anisotropic filtering on the original pixels is crisper at grazing angles than a resampled level, for one or two
  fetches. The pixel's footprint on the map is worked out from the ray and the DEM's normal, not from `dFdx`: no seams at
  silhouettes.
- **One layer of 2048 x 2048 a zoom, toroidal by tile** (8 x 8 tiles), BC7, five mips made per tile: 50 MB. The encoder is mode
  6 only (`bc7Block`), 3.5 ms a tile in the browser with the tone and the mips, on the elevation's decoder thread.
- **Tone** (`assets/textures/imagery_tone.png`, `tools/imagery_tone.py`): the pictures are made for screens (steep, saturated),
  the day map is what the lighting is tuned to. A pixel is c^(0.73, 0.78, 1.0) x the two maps' ratio over ~40 km of land;
  brightness whole, tint whole at zoom 6 and half from zoom 11: the day map's deserts are pink. From orbit the change-over
  to the day map (over the last 256 pixels of zoom 6's window) does not show.
- **What stands back for it**: invented fields, our own city plans and the tiled city textures everywhere (`imgA`: plans over
  the Grand Canyon, and a roof pattern over real suburbs); beaches where the picture resolves the ground (`imgK`, a pixel
  over ~0.5-1.2 m). Rock and snow by slope never; the fine mottle always. Close up the real streets' asphalt lies over it.
- **Cost** (3070 Ti, 1600x900, built-in settings, 3 interleaved reps of 60 frames, on / off): the canyon at 300 m 16.44 / 16.51 ms,
  420 km up 17.13 / 17.08: none measurable.
- **City lights** have a map of their own, "Real streets" below.
- Land only: the sea and the lakes are the app's. In Planetarium since 2026-12-23 (render-pipeline.md "Planetarium is Low without the clouds");
  not in the environment probes or the mirrors.
- **Where the mosaic has no picture it is white** (255 in every zoom): a strip of 1-1.5 degrees about 180 E/W through Chukotka (64.8-69 N) and
  Wrangel Island, one of 0.3 degrees through Fiji (Taveuni, Rabi, the end of Vanua Levu), and pieces of a column of 1.9 km at 177.21 E (issue_20261230_134324). `giFillHole` fills them in the decoded tile, before its tone:
  the strip from `assets/textures/imagery_fill.jpg` (2.8 MB), blended over ~5 km (Fiji 4); the column from the ground east of it, and its tiles of zoom 13 and 14, white all over,
  are given up (the coarser zoom stands there). By PLACE (`giNoPicture` == the tool's `no_picture`), not by whiteness: Greenland's ice is as white
  and as flat, and the outline holds in every zoom, so there is no pale rim where a coarse pixel is part hole. The tone map leaves the strip out of
  its average: before, it darkened ~40 km of good pictures beside it. Looked for at zoom 5 only,
  where Fiji's hole was a speck: another small one is possible.
- **The fill's pictures** (`imagery_fill.jpg`, `tools/imagery_tone.py`): Landsat 7, NASA's Global WELD annual mosaic V031, zoom 10 of GIBS (60 m a pixel at 67 N),
  December 1999 - November 2000, the year after in its gaps and south of 65.7 N; 1504 x 13552, Chukotka over Wrangel Island over Fiji (the darker of the two years there, the one without a cloud,
  matched by one power and one gain a channel). Matched to the mosaic as the app
  shows it at zoom 9 on the land 0.03-0.2 degrees beside the strip: contrast by a power per channel, brightness and tint by latitude, carried across in a straight
  line, the tint again over ~25 km. Kept WITHOUT the tone, in the mosaic's own colours: a tile and its fill are toned alike, and the tint's share changes with the
  zoom (a fill kept toned stepped at the edges from zoom 11 on). The sensor's specks and the lakes' black are taken out; what neither year has (0.1 %) is the
  neighbours' colour times the day map's contrast; the sea is a flat land colour, the app draws its own. Coarser zooms read averaged pixels (mips made on
  first use, 82 MB, freed after 200 tiles elsewhere). Finer than 60 m the strip is soft where its neighbours are sharp (10 m).
- Known limits: the pictures have their own sunlight and shadows (mid-morning) baked in; south-west China and parts of the
  tropics are hazy or cloudy in the 2016 mosaic.

### When a tile fails (2026-12-25) — `TilePatience` (`SatelliteSim.h`), the pictures' and the streets' tiles

- **An empty street tile is not a failure.** OpenFreeMap answers for a tile with nothing in it (sea, ice, desert) with 200 and no
  bytes (`x-ofm-debug: empty tile`); 204 and 404 mean that there is no such tile. All three become the one byte that `stDecode` reads as
  "nothing here" (`platform.cpp`, `TileFetch.cpp`; not when a Content-Length says there should have been bytes). Counted
  as failures, the 8 empty ones among the first 32 at the start place doubled the pause eight times: every start in the browser, on
  the S22 too, was without streets for half a minute, and a shore or a desert did the same, asking for its empty tiles again
  every 20 s.
- **Nor is a colour tile without a picture**: EOX sends a PNG of 116 bytes, one deep blue, for open sea (141 of the 1,152 round Tokyo). The
  browser always took it; the desktop wanted a JPEG and asked for it again and again.
- **What fails together counts once** (`old`: asked for before the last failure that counted, by the serial in the id). Then one request
  asks whether the server is back, after 3 s, 6, 12, 24, 48, 60; the first answer opens the way for all. No fewer seconds than
  Retry-After says, up to an hour (the browser lets the page read it only where the server allows it: neither of the two says so).
- **A tile that arrives and cannot be read** makes only itself wait. A tile that fails again waits 20 s, and longer each time (40, ... 320)
  if others were answered since: one bad tile is not the one request that asks for all, and a server that refused all owes no tile a wait.
- `state.observer.terrain_clip.stream.streets` / `.imagery`: `asked`, `failed`, `patience_s` (0 = all is well), `waits_s`.
- The desktop's log names the first 16 failures: tile, status, WinHTTP's error, Retry-After.
- The elevation's tiles have no common pause: each asks again after 20 s, as before.

### Real streets (2026-12-22) — `shaders/include/ground_streets.glsl`, `SatelliteSimStreets.cpp`

OpenStreetMap's roads round the observer, streamed: where a city's lamps stand at night and where its asphalt lies by day.
They replace the night map's 5-km texels, which put suburbs' lights on the hills beside them (Albuquerque's on the Sandias,
Tucson's on the Catalinas), and our own street plan, which matched no real road. `clouds.ground_streets` 1 = on (Terrain).

- **Source**: OpenFreeMap's vector tiles (MVT, OpenMapTiles schema), zoom 14, 12, 10, 8; no key and no limit stated. The
  tiles' address carries the date of the data and comes from its TileJSON (`/planet`) at the first request
  (`TileFetch.cpp` kind 2, `web/vkwgpu/platform.cpp`). 40-300 KB a tile, cached with the others. The credit (OpenFreeMap,
  OpenMapTiles, OpenStreetMap contributors, ODbL) is in Settings > Attributions and must stay there.
- **Read by our own decoder** (`Pb`, `Draw`), on the elevation's decoder thread, 0.4-2 ms a tile: layers `transportation` (by class:
  metres of street x a weight, motorway 1.2, side street 0.6, service road 0.25; tunnels none) and `landuse` (zoom 10 and 8 have no side
  streets: built-up polygons stand in, weight ~1.0).
- **Three textures**, the picture windows' (`giWin`, toroidal by tile): `stLightTex` R16F, 4 layers of 2048 with 5 mips, 100 x lit
  metres of street a m^2; `stGainTex`, 128 x 128 a layer, the light one unit of it is here and the mean light round here;
  `stNearTex` RGBA8, 4 x 4 tiles of zoom 14 at ~4 m, fetched when a pixel is under 4 m: offset to the nearest lamp, distance to the
  asphalt's edge, the sum of the lamps' pools.
- **The night map still says HOW MUCH light** (`stSolveGain`): blurred map over blurred streets, so a city keeps its brightness and
  sky glow, and the streets say where in it. Zoom 8 solves against the map (`assets/textures/night_light.png`, `tools/night_light.py`),
  each finer layer against the coarser one's light. One layer a frame. Two limits: a soft cap at twice the neighbourhood's
  usual ratio, and no more than the brightest map texel within one texel allows.
- **A road between towns is unlit** (`solveLit`): a road has lamps only where side streets or built-up land lie within ~300 m
  (500 m at zoom 10 and 8). OpenStreetMap's `lit` tag is not in the tiles; without the rule every highway across the Mojave
  was a string of beads from orbit.
- **Lamps** stand every 35 m on a world grid along the road's steeper axis, on alternating sides, so the same lamp comes out of
  every tile that sees its street. Their pools are drawn into the texture as a sum: the nearest lamp alone cut the pools at
  the line between two lamps. Which lamps (sodium or LED) goes by neighbourhoods of 256 m.
- **The lamps in rows** (2026-12-27, `clouds.city_road_lamps`, on everywhere, Settings > Display "Street lamps in rows"; `stPar.y`): close up a street's light is its lamps' and nothing
  stands at random on it. The dots that did were the ground's own points (`cityPoints` in `sat_sky_phone.frag`, `cityGlitter` here), one in each 4-m cell of a lit
  street, not `city_sprites.comp`'s, which begin farther out. The decoder (`Draw::rows`) spaces the lamps evenly, sides in turn; a one-way carriageway (the tiles'
  `oneway`) has its at the outer edge; a side street every second one at 1.5 times its light, a motorway's carriageway every second at 1.6. A slow wave across parallel streets keeps them
  out of step. Changing the setting draws the near tiles anew. On a phone the street also keeps an even glow: with pools alone an interchange fell apart into blobs from
  800 m up. Their colour: main roads are white
  LEDs all along; sodium is left in some of the blocks main roads enclose (`Draw::solveAmber`: a flood fill on a 16-m grid, two blocks in five; one that touches the tile's edge
  has none, since two tiles would judge it), the last bit of the near texture's w (`stLampAt`), so no road changes colour on its way. `kLampAmber` is redder than sodium's
  own chromaticity because look C's curve turns orange toward lemon as it brightens. The colour goes over into the city's mean as the pixels grow; a faint window on one lot in four.
  From ~6 m a pixel on the ground's points come back as they were; `city_sprites.comp`'s, which stand anywhere on a street and are larger than a lamp close by, begin at 30 m
  a pixel then (`citySpriteStartNow`), not at `citySpriteStartFootM`.
- **Cars** (2026-12-27, `SatelliteSimCars.cpp`, `road_cars.vert` / `.frag`; `clouds.city_cars`, on everywhere, "Cars at night"): headlights and tail lights on those
  streets from dusk to dawn, near the ground only: to 1.5 km and 1,200 m up on a phone, 3 km and 2,500 m on the desktop (never past the near window's tiles), faded
  out over the last 30-40%. By day nothing is listed and nothing drawn.
  - *Where they drive*: the decoder keeps a near tile's roads as runs (`cars::build`): the map cuts a road at every crossing and bridge, so lines of one class that meet
    within 35 degrees are joined. No tunnels, service roads or paths, no side street under 150 m. One-way roads run one way; else each keeps to its side by country
    (`cars::leftHand`, boxes: coarse at some land borders). A one-way road's lamps stand on that side too.
  - *When*: nothing is kept from frame to frame. A run has an endless timetable a direction: slot k enters at its own jittered time, five slots share one density
    (groups and gaps), and a car is there while its hash is under the hour's traffic (`hourly`, the hour of the Sun's day, UTC + longitude / 15). So a pause stops them, time
    runs either way, and one time gives one picture. `kFlow` has the densities at the evening's busiest: a motorway's carriageway 14 a km, a side street 0.15 (one
    car in ten minutes or so); between towns 40% of it, on ramps 30%.
  - *Moving evenly* (2026-12-28; follow single cars over 60 frames 1/30 s apart, a still shows none of it): `road_cars.vert` has no sin or cos in `onGround`. A GPU's
    sine is off by about 1e-7, and times the Earth's radius that is up to a metre: each light on its own went toward the eye in jerks. A series is good to under a
    millimetre at this range. `cars::at` places a car at the mean of its road's line over 12 m to both sides, so it goes round the map's corners; on the line itself
    its heading turned up to 45 degrees in one frame and its lane jumped up to 0.4 m sideways. No clock of their own evens out
    the frames' times: in Chrome those are off by 0.2-0.5 ms rms, a centimetre of road, and a frame that is really longer has to have the longer step.
  - *At a rate* of 10x a car is a stroke as long as it moves in a frame. From there to 60x the cars give way to the same roads' mean light in stretches of 60 m,
    which stands still.
  - *Ends*: they fade over 35 m at a run's end. A motorway's run ends at the tile's edge: the tiles overlap by 30 m and one's cars fade out where the other's
    fade in, so the stream has no gap, but no single car crosses it.
  - *Drawing*: one instanced draw in the main pass, 18 vertices a car: two headlights, two tail lights, the light on the road. Each is a stroke at least a pixel wide with
    the light it would have, put on the ground of the terrain's clipmap (`tsGround`), dimmed behind hills (the farthest of 3x3 scene depths) and, on the desktop,
    clouds; on a phone it comes before the clouds are laid over the picture. Not in photo mode's sensor image, mirrors or probes, and not under Potato (no streets there).
  - *Cost* (RTX 3070 Ti, 1600x900, High, 2 x 60 frames, GPU ms of the frame with both / with the lamps alone / with neither): the quiet street at 35.171 N 106.516 W
    15.62 / 15.63 / 15.73, over I-25 / I-40 18.50 / 18.71 / 18.69 and 16.52 / 16.56 / 16.62 from 140 m up, so below what the runs differ by; the list takes the CPU 0.3-0.6 ms (58-257 cars), 0.1-0.25 ms in Chrome
    as a phone (22-65 cars), where the cars cost 0.15-0.2 ms of 4.6-6.0. The roads of the 16 near tiles take 0.2-0.3 MB, the list 32 KB on a phone.
  - *Left out*: turning at crossings, traffic lights, stops and collisions. A car at a crossing drives through the others, one on a street that ends in a T
    fades there, and one on a bridge drives on the ground below it.
- **Shares**: of the light in sight `kStShareFar` 0.25 lies along the streets from afar and `cityStreetShareNear` close up; the rest stands
  in the glitter's points and in the sprites, which take their light and their chance from the same map (`stLight`).
  With "Fine city lights" (below) a town has `kStShareFine` 0.6 along its streets, most of it in points too.
- **What still uses the old way**: where the streets have not arrived (`stOld`), the probes and mirrors, offline.
- The sky shader's set has 23 textures with these: below 23 samplers a stage the app has no terrain clipmap at all
  (`tcSupported`; `boot.js` picks the shaders by the same number). WebGPU has 16 samplers: the streets share the pictures' and
  the clipmap's (`SHARES_SAMPLER`, `build_shaders.py`).
- **Cost** (RTX 3070 Ti, 1600x900, on / off interleaved, 3 x 60 frames, GPU ms of the frame): Albuquerque at night from 2.5 km
  13.32 / 13.12, by day from 250 m 9.28 / 9.35, from orbit at night 14.25 / 14.42, straight down from 9 km 18.99 / 19.19: up to
  0.25 ms of the sky pass at night, nothing by day.
- Known limits: OpenStreetMap's missing streets are missing here; traffic lights and neon signs are only in the glitter;
  the asphalt has one colour and no markings.

### Procedural terrain detail (2026-09-25) — `shaders/include/terrain_detail.glsl`

Built overnight with the automation harness (docs/HARNESS.md) as its first real client; the
`erosion` branch's approach (a one-Newton-step displacement at the smooth hit + a normal perturbation)
was studied and not merged — its own notes say a real 3D surface was the goal and could not be
reached by patching the bisection. This is that surface. Read the header comment of
terrain_detail.glsl first; invariants and the reasons behind them:

- **The surface is `H = DEM + D`, and every pass that needs "where is the ground" uses the same
  function and the same march** (`terrainMarchDetailed`): sat_sky.frag, scene_depth.comp,
  terrain_probe.comp. D is eight octaves of 3D value noise (2048 m .. 16 m cells) on the sea-level
  sphere, slope-damped (IQ-style erosion look), amplitude = `terrainDetailAmpM` x roughness (the DEM's
  SIGNED relief against mip 3 — ridges rugged, valley floors smooth; |relief| dug pits into every
  valley floor) x coast fade. The geometry LOD (`tdGeomLodM` = max(2 px, 1.2% of t)) depends on t
  alone at any normal FOV, which is what makes the half-res and full-res passes see the SAME surface.
- **Never form an absolute ECEF coordinate in float.** The lattice is anchored to the observer's
  sea-level point as an integer 2048-m cell + offset (CPU double -> `terrainAnchorCell/Rel`); every
  height uses the observer-relative `q` (`tdAltitude`, `tdSphereOffset`). The erosion branch fought
  exactly this precision loss (stretched/swimming noise).
- **A seed pyramid: quarter-res -> half-res -> full-res.** scene_depth.comp runs twice: a
  quarter-res pre-pass (`quarterPass`, its own descriptor set `sceneDepthQDescSet`, writes
  `sceneDepthQImg` and `terrainFrameBuf`) marches the true surface from the eye; the half-res pass
  starts from the nearest of its 2x2 texels (x0.995) or skips rays where all four were sky; sat_sky.frag
  does the same from the half-res result and usually resolves in 1-5 steps + a 3-step regula falsi.
  Conservative at every level because each coarser pass's pixel-footprint test is wider, so it stops
  EARLY and counts near misses of a crest as hits. Each set's binding 7 samples the OTHER image (so
  neither is read in the layout it is being written in). The first cuts (full-res march from the eye;
  an envelope depth) cost 10-25 ms at ground level; measured with `perf` + `debugview steps`. Below 30 km the
  rasterized terrain replaces the quarter-res level ("The rasterized terrain depth", below).
- **A step past the exit lands ON it** (`atExit`, 2026-09-29): the step floor (1.5-5% of t) is ~1 km at
  70 km, and over low land a steep ray's last step jumped from above the ground to past the sea sphere:
  a MISS, drawn as flat sea-level land in rings about the nadir (user snapshots 2, 8 — found with
  `probe`: "from eye -1 m (34 steps)" alternating with hits). The loop now clamps once to tExit, so the
  crossing is bracketed. Shared with the depth passes.
- **Past the march's range, land sits at its DEM height** (sat_sky.frag, two re-intersections of the
  sphere R + h): on the sea sphere its air column was the whole atmosphere to 0 m — from orbit the
  Tibetan plateau was clear inside the range and white-veiled past it (user snapshot 1's disc).
- **Out of budget is not a miss**: the march finishes on a coarse-octave tail. Returning -1 made the
  depth say "sky" and the sky pass skip the pixel — holes through distant hills (found with `probe`).
- **The observer's ground includes the detail** (`observerEffHeightDetailed`), computed once by
  scene_depth.comp into `terrainFrameBuf` (sky binding 26) and per texel by cloud_march.comp.
  beam_self_march.comp still takes the CPU's obsEffH (pre-existing), and the mesh shaders use the
  DEM-only `observerEffHeight` — both off by at most the detail height.
- **Shading**: detail normals at a 3 px LOD (finer aliases into paper-like grain), plus shading-only
  micro relief (`tdMicroBump`, 8 m .. 0.25 m, gradient noise, SOLID 3D so steep faces are not
  vertical smears) and a solid albedo mottle (`tdMicro`). Materials key off the day map (its white =
  snow, rock on steep faces, darker where the map is snow); a latitude snowline painted Tibet white.
  All fade out by a ~400 m pixel footprint, so orbit views are the day map untouched. Soft terrain
  sun shadows (16 steps, 3 octaves, normal-offset start — starting on the surface gave texel-sized
  acne, and lifted onto the coarse surface the ray is tested against) with a 15% bounce floor. Not marched where the
  clouds' shadow already takes the direct sun (cloudShadowT < 1e-3; every use is x cloudShadowT): ~2 ms of a clear
  ground view's sky pass, nothing under an overcast (2026-10-24).
- **Lighting of faces turned from the Sun** (found flying the harness into a glacier, where half
  the metre-scale facets of a snowfield went pure black under a 20-degree Sun):
  - `dayFrac` is the GEOGRAPHIC horizon gate only. It was also gated by the shading normal, which
    sent every face turned > ~8 degrees past edge-on to the Sun to the NIGHT branch: no skylight,
    and the city-lights map, in daylight. DEM normals seldom got there; detail normals constantly do.
  - The direct term's 0.05 floor is reached smoothly (`sunLit`); its hard clamp drew contour rims.
  - A ground bounce proportional to the day map's luminance and the Sun's local height
    (`bounceK`, scaled by the material strength): snow lifts its shaded faces, forest barely moves.
  - `tdMicroBump` is 0.3x on day-map snow, and its floor on smooth ground is 0.25 (was 0.35).
- **Erosion octaves (`tdErosion`, 2026-09-25)** — the `erosion` branch's algorithm (clayjohn 2018 /
  Fewes 2023 "eroded terrain noise": per-cell cosine stripes whose phase runs across the slope, so
  gullies run downhill, each octave following the slope plus the octaves before it = branching),
  made part of the marched surface: two octaves (512, 256 m) between the coarse and fine value
  octaves, amplitude `terrainErosion.x` x octave-0 amplitude x a slope factor, bounded, so the march
  stays conservative (`tdErosionBound`, `tdRemainingBound`). Sliders "Erosion strength" (0.6) /
  "Erosion branching" (1.0), keys `clouds.terrain_erosion_*`; `debugview erosion`.
  - **Domain**: the ECEF plane perpendicular to the dominant axis of up (drop one coordinate — the
    anchor's integer cell carries over exactly, so nothing swims), blended across cube-face edges.
    Stripes vary across the PROJECTED slope, so grooves run exactly downhill whatever the projection
    stretch. The Alps sit on the x/z face edge — views there pay for two faces in a narrow band.
  - **Kernel**: compact (1 - d^2/R^2)^3, R = 1.25 cells, points jittered within the middle half of
    their cell, so the 3x3 neighbourhood is exact (no cell-border seams); per-point frequency
    (+-25%) — one frequency read as regular ripples on a far slope; the erosion needs a cell of 4x the
    LOD for full weight (twice the value octaves' margin) for the same reason.
  - **Steering**: the DEM slope by central differences over +-1 texel (continuous across texel
    borders) plus the coarse octaves' gradient. Where that direction flips (crests, valley floors)
    the stripes crowd into fringes — visible in `debugview erosion`, faint or hidden by haze in the
    render; steering by the smoothest slope only removed them but also most of the effect (tried).
  - **Cost is what shaped the code.** GLSL inlines everything and the registers are sized for the
    largest path, so erosion code that never runs still slowed every terrain pixel: a first cut with
    the erosion inside the octave loop (copied into every unrolled iteration), two face-evaluation
    sites and three full-height sites in the march made the ground views ~50% slower with the
    erosion switched OFF. Now: one erosion call site outside the value-octave loop (`tdOctaves` =
    value octaves, erosion, value octaves; `allowEro` literal false on coarse-only paths, which use
    `terrainHeightCoarse`), one face site, `[[dont_unroll]]` loops (GL_EXT_control_flow_attributes in
    every shader including terrain_detail.glsl). The march's refinement and the shading normal take
    the erosion as the plane the last full evaluation left (`terrainHeightLinEro`,
    `terrainDetailLinEro`, `gTdHitEro`) — the gullies are flat to centimetres over a bracket. A
    per-cell cull (skip cells out of the kernel's reach) was SLOWER (divergence), a third 128-m
    octave cost ~1 ms for little. The terrain shadow's lift reuses the normal's coarse height (`hC3`).
  - **Measured** (RTX 3070 Ti, 1600x900, High, harness perf): +2.5-3 ms on the ground in mountains
    with clouds off (v1 13.0, v4 13.7 ms), ~0 from 10 km up; Grand Canyon rim with clouds at High
    15.8 ms (p90 16.4) vs 13.0 without, at Medium 12.8 vs 10.7.
- **"Erosion size" (review 6, `clouds.terrain_erosion_size`, slot 211):** the erosion octaves' cells
  x 0.5 / 1 / 2 / 4 (256-m .. 2048-m first cell), powers of two only so the lattice stays exact on the
  2048-m anchor cells (`tdErosionK`, `tdEroAnchor`: cells past 2048 m take the anchor's remainder into
  the lattice coordinate). Carried in `envMainObsDir.w` (log2 of the factor; the w was unused). On
  Fuji (a smooth cone in the DEM) the lumps are mostly the erosion, the rest the value octaves: erosion
  0 leaves soft bumps, "Detail height" 0 the clean cone.
- **Empty-space skipping was tried and removed**: a CPU-built max-mip chain of the DEM, tested in
  the depth pass where the ray cleared the local max + the detail bound. It made the depth pass
  SLOWER at every altitude (v4 3.3 -> 4.5 ms): the rays that cost are the ones just above the
  horizon, and those are within the bound of the local max for tens of km, so the extra fetches on
  every step bought almost no skipped steps. (Its upload also taught that Vulkan mip sizes round
  DOWN — the validation layer via VK_INSTANCE_LAYERS caught it; see docs/HARNESS.md.)
- **The DEM is sampled exactly near the observer** (`tdDemTexel`/`tdDemBilinear`, within 4 km):
  the float UV resolves ~2.4 m and hardware bilinear of R8 uses 8-bit sub-texel weights; together
  they built metre-high shelves on a steep wall seen from 10 m. The CPU passes the observer's texel
  (integer + fraction, `terrainObsTexel`); each point adds a cancellation-free lon/lat offset.
- **Cost (RTX 3070 Ti, 1600x900, clouds off, harness `perf`, final)**: +4-6 ms at High on the ground
  in mountains (worst total 9.7 ms vs ~4 ms without detail: depth passes 1.5-2.1 ms, sky 4-5 ms incl.
  1-2 ms shadows), ~+1 ms from aircraft, ~0 from orbit; +3 ms at Medium in the Anchorage worst
  case (measured before the quarter pass; less now). Presets: on for
  Medium/High/Ultra, off for Low/Planetarium/Potato (`applyGraphicsPreset`). Terrain tab sliders:
  Terrain detail / Detail height / roughness / erosion (the value octaves' slope damping) / Terrain
  shadows / Terrain materials / Erosion strength / Erosion branching (the gully octaves).
- **Tools**: `tools/harness/scripts/terrain_views.satcmd` (eight golden views), harness `debugview`
  (normals, detail, steps, albedo, shadow, rough, elevzebra, distzebra, erosion) and `probe x y`.
- **Known limits**: the ground within ~20 m is soft (it would need real texture maps); silhouettes
  are not antialiased; value noise shapes; the DEM itself is 2.67 km / 8-bit (the Everest region is a
  smooth plateau in it); SKY_LITE and SKY_ENV draw the plain DEM (`tdEnabled()`).
  Silhouette steps measured (2026-11-23, wave c24, .plans/TERRAIN_EDGES_PLAN.md phase 0; Chamonix, 1920 x 1009, the
  user's settings, `qa/waves/20261122/evidence/c24/`): a sunlit ridge against cloud or sky and a near ridge over a
  farther one step at 1 px (the march's one ray per pixel), the same with the volumetric clouds, the AP volume
  (`clouds_v2.sky_ap 0`) or the fog knocked out; the sky TAA softens them to 1-px ramps while the history holds. No
  coarse layer prints its grid there. The 2-px steps along a ridge against flash-lit cloud were the flashes' light
  (clouds.md "Lightning as LIGHT", "At a ridge").
- **Edge coverage (TERRAIN_EDGES_PLAN phase 1.1, 2026-11-23, wave c26):** with the sky TAA on, every silhouette pixel
  carries the march's own coverage, so an edge is a 1-px ramp on EVERY frame (no history: motion, a flash, the first
  frame), not only once the TAA has accumulated jitter. `sat_sky.frag -DSKY_TAA` (both march variants), for a ray that
  missed, or hit something 15% farther than the nearest surface round it (`tNear`, the seed's half-res minimum): how
  closely it passed over that surface (`tdEdgeCoverage`, terrain_detail.glsl: the smallest TRUE gap / footprint along
  the ray past tNear; 32 points two footprints apart, then a 6-step golden section round the best, one inlined
  height call). The march counts a pass within one footprint as a hit, so its silhouette is the e = 1 line and the
  pixel stores e - 1 (in this render's pixels when upscaling) in the colour alpha, 0.98-0.995, where it is < 1.
  `sky_taa.comp` (`edgeBlend`, both the 100% and the upscaling path) blends such a sample toward its world-down
  neighbour (the camera's ENU up projected at that pixel, nearest of eight) by 1 - e. The shared march is unchanged.
  Measured (Chamonix, 1920 x 1009, the user's settings): the pixel above view b's ridge, median e 1.26 with the
  64-footprint window (86% under 2), the pixel above that 2.4: one footprint per row. Whole-frame mean |diff| against
  the shipped build is at the A-vs-A floor (b 0.88 vs 1.10, c 2.00 vs 2.59, d 0.76 vs 0.80); `tstab.py` walk 0.99 ->
  1.01, pitch 1.04 -> 1.02. Cost (GPU frame, 3 interleaved reps, RTX 3070 Ti): ground view b 28.66 -> 28.82 ms (sky
  pass +0.06), 10 km view d 36.22 -> 36.47; the sky TAA fragment went from 255 to 168 registers with it (view c, a
  grazing slope, 29.40 -> 28.07: that is the allocation, not the feature). Dead ends: candidates taken from the march's samples (they are up to 1.5% of t apart and
  mostly LOWER BOUNDS that subtract the detail's amplitude, so the "closest pass" was another bump: 75% of the
  silhouette unmarked); halving / golden searches from the bracket's ends (the gap is bumpy at the footprint's scale:
  2-7 footprints next to the edge); a 20-footprint window (the crest lies tens of footprints past tNear: median 1.67);
  refining inside the march's two step sites (+23% code, +10 ms: keep it one call site after the march); every grazing
  bump on a slope counted (blurred the whole slope one pixel: hence the 15% rule). Not covered: TAA off (the plain
  `sat_sky.frag` draws straight to the screen, no pass reads a neighbour) and Planetarium (SKY_LITE has no terrain
  march: its Earth is the flat textured sphere).
- **Night and ambient light (terrain v2 P1, 2026-09-29, `.plans/TERRAIN_V2_PLAN.md`):** the night map
  is a Black Marble composite with a BLUE base under every texel (land sRGB ~(12,13,25)); used as the
  terrain's emission it out-shone full-moon ground and made the night side a flat blue 5 km texture.
  The terrain now takes only the LIGHTS from it (`cityLights` = night map - linear (0.006, 0.006,
  0.0132), a plain subtraction — a knee on the filtered value drew every texel as a hard square from
  orbit), and the night surface is the day albedo lit by the Moon, the moonlit sky (0.15 of the direct
  Moon) and the moonless night sky ("Night sky light", `clouds.terrain_night_sky_light`, 0.25 of the
  full Moon overhead: the relief reads, dark). The sky ambient takes a sky-view factor (0.5 + 0.5 n.up)
  and a gain ("Terrain sky light", `clouds.terrain_sky_light`, 1). Both ride in `terrainErosion.zw`.
  Only the terrain emission changed: the dome, ambience and cloud city glow read the night map with
  their own response curves; Potato (`sat_sky_minimal.frag`) still draws the raw night map, and nothing else for the
  cities (2026-11-21, issue_20261121_160405 shot 10 "Just remove the city detail texture in Potato mode"): it blended
  the tiled city detail textures (`cityDayDetailTex` / `cityNightDetailTex`, 20-km tiles) over every night-map texel
  brighter than 0.01 within 300 km, which drew each lit 5-km texel as a square of street pattern with a soft square
  halo (the mask is the bilinear night map). The blend, its constants and the two samplers are gone from the shader
  (42,688 -> 41,060 bytes of SPIR-V, budget 47,104). Against the old shader with the blend's range set to zero (the
  night-map-only reference), at the report's view (31.7 km), from 5 km and from 300 km: mean |difference|
  0.0 / 0.0 / 0.00002 levels (before: 39.9 / 153.8 / 0.00003; at 300 km the old frame already had no blend). Harness:
  `debugview nightsky` / `citylights`, `scripts/terrain_night.satcmd`. **`clouds.coverage` is the
  retired v1's — clear the volumetric clouds with `clouds_v2.coverage 0`** (a night LA view "without
  lights" was an overcast).
- **Water: lakes at their own level, shores from a distance field (terrain v2 P2, 2026-09-29).**
  Binding 6 ("earthSpecTex" everywhere) is now the WATER MAP, R8G8, baked by
  `tools/make_water_map.py` (scipy) into `assets/textures/earth_water_sdf.r8` + `earth_water_level.r8`
  and interleaved at load: R = a smoothed signed distance to the shore (0.5 + d / 2 x 19.5 km, d > 0
  in water — `r > 0.5` is still "water" for every old consumer), G = the level of the NEAREST water
  body in DEM units (each connected body's median DEM over its interior; the DEM is flat over a lake).
  The shared height function (terrain.glsl `waterAdjustHeight`, called from `tdDemAt`): a water texel
  is its body's flat level, marked `hMip3 = kTdWaterMark` (tdAmp0 0 there, and a hit tests it); land
  within 3 km is banked up to at least the level and within 1.5-3 km capped by a 0.25 m/m ramp from
  the shore (the DEM's 35-m land baseline was a step at every coast; the cap must let go, or it
  flattens mountains rising from lakes); `tdShoreOffset` moves the shoreline by one octave of
  anchored 1024-m value noise (+-700 m: coves, headlands, sea stacks at Big Sur). `sat_sky.frag`: a
  hit on a lake takes the ocean path at that level (`tSeaLvl` = the hit, `waterLevelM`), and a ray
  that fell through to the sea sphere re-tests water at that point with `tdDemAt` (`waterPx`) —
  most sea pixels come that way, and the raw map lacks the coves. Before this, water was drawn only
  where the DEM was < 160 m, at sea level: Superior, Victoria, Titicaca, Baikal were blue LAND.
  **Cost**: the map is fetched only where its mip 2 is non-zero (within ~15 km of water); in-app A/B
  (knockout bit 4194304 `water_map`, `scripts/terrain_water_perf.satcmd`): Geneva +0.5 ms, Big Sur
  from 1.5 km +0.7 ms, inland 0. The first cut fetched it on every height evaluation (+1.7 ms in the
  Alps) and a second noise octave cost +0.3-0.4 ms. The source mask's last row was all water (a
  3600-m "lake" round the South Pole) — the bake copies the row above. Re-run the bake after editing
  the mask or the DEM. Harness scene: `scripts/terrain_water.satcmd`.
- **Inland shores: the ramp on narrow land, and the relief fades in above the LAKE's level** (2026-12-19,
  issue_20261219_124207 "Odd shorelines", Lake Powell). Two causes, both only visible where a lake winds through rough
  DEM (Powell's DEM is canyon, 1624-1870 m, not a flat surface; its water bodies sit at 1765, 1800 and 1871 m):
  - `shoreDemAbove` (terrain.glsl) finds the DEM at the shore down the distance field's gradient. On the field's ridge
    (land between two shores) the gradient vanishes, and hS went to 0 there, which KEEPS the whole DEM at the waterline
    (spikes and walls). It now goes to the land's own height over the level, so the 0.25 m/m ramp takes over. Offline
    copy of the function, rise within 120 m of the shore, p90 / max: Powell 69 / 448 m -> 24 / 36 m, Mead 177 / 595 ->
    27 / 49, Sognefjord 496 / 943 -> 33 / 112, Big Sur unchanged.
  - The detail's amplitude faded in over the first 80 m above the SEA (`tdAmp0`), so a lake's bank at 1800 m took all of
    it: the ground at the report was 1794 m beside a lake at 1800 m starting 16 m away, and the water stood over its
    shore as a blue wall. `gTdShoreK` (set by `tdDemAt`, read by `tdAmp0`: call them in that order at one point) fades it
    in over 80 m above the lake's level as well, let go over `kShoreBankM`. The sea keeps its own fade.
  In the app: Sognefjord, Puyuhuapi and Big Sur differ from the old shaders by 0.05-0.12 levels mean (two captures).
- **The biplanar weights have a floor** (`tmSample`, +0.02): near the cube diagonal (|n| components all
  ~0.58, central Japan) both were ~0 and the clamped normalisation returned black material blobs and
  flat-lit relief (user snapshot 7).
- **Close-up material textures (terrain v2 P3, 2026-09-29).** Sky binding 27 (`terrainMatTex`,
  `sampler2DArray`, the stage's 16th and last sampled image): six CC0 ambientCG sets (grass, forest
  floor, rock, snow, sand, dirt) baked by `tools/make_terrain_materials.py` into
  `assets/textures/terrain_materials.rgba8` (raw, "SLTA"; mips box-filtered at load by
  `createTerrainMaterials`, a 1x1 neutral array without the file). Layer 2m = the albedo as a linear
  RATIO to the set's own mean x 0.4 + height; 2m+1 = normal XY + roughness + AO. In the hit block
  (after tdMicroBump): the day map picks the material (green = grass, dark green = forest floor,
  bright unvegetated = sand, else dirt; steep = rock; its white = snow), the two strongest are sampled
  biplanar in ECEF on the anchored lattice at 4-m tiles (2048 is a multiple, so world-fixed) with an
  explicit LOD from the footprint (no derivatives in the divergent branch), blended by height, and a
  16-m read of the main one multiplied in against tiling; the ratio multiplies the day colour (so the
  hue at distance is unchanged), the normal perturbs the shading normal, AO joins terrainAO. Fades in
  below 0.6-3 m per pixel. "Close-up textures" (`clouds.terrain_texture_strength`, the old
  `terrainPad0`, slot 57; on for Medium and up). Cost +0.27 ms on an Alpine meadow at 2 m (in-app
  A/B). Harness: `scripts/terrain_materials.satcmd`.
- **Procedural city lights (2026-09-29, `.plans/CITIES_PLAN.md` phase 1).** `cityLightPattern()` in
  sat_sky.frag MULTIPLIES the night map's lights (after the blue base is removed) on land at night.
  Layout: jittered-Voronoi districts of 4096 m (2 anchor cells, integer-anchored, on the erosion's face
  projection; an arterial runs along the face seam), but ONE street grid per region of 4x4 districts
  (angle, base spacing 90-120 m, phase and arterial interval measured from the region's origin), so
  streets run straight through district borders — districts differ only in which streets exist
  (suburbs every other street and more drop-outs); a fifth of districts lay out their own grid
  (T-junctions, organic warps). Light is LAMP POSTS, not glowing streets (user, 2026-09-29): posts
  every 35 m (30 on arterials, 3.5x brighter), each a pool on the road (sigma 6 m) + a small head
  (1.2 m, 30%), per-post brightness 0.5-1.5x and one in ten dark; they stay separate dots until the
  pool is wider than ~0.4 of the spacing, then merge into lines, then a uniform glow (normalised to the
  expected lamp density, mean 1). Macro: commercial strips along arterials, soft dark voids, a 2-km
  value noise; sodium / LED tint over ~8 km. The REAL major roads (`cityRoadLight`: Natural Earth 10m,
  647k segments baked by `tools/make_city_roads.py` into `assets/textures/city_roads.bin`, sky binding
  28 storage buffer, a 0.25-degree lat/lon cell list; distances in the anchor cell's frame, where a
  float ECEF endpoint minus the 2048-m-multiple cell origin is exact) are dotted the same way (posts
  every 40 m). The mean ramps from 0.12 of the map close up (the old tiled detail texture averaged ~0.1
  of it: a city core at the night exposure is otherwise a lit sheet) to 1 at a 350-m footprint, and
  the pattern stops at 400 m, so ORBIT IS BIT-IDENTICAL (checked: Europe from 400 km). Also on land at
  sea level (`waterPx == 0`, most of the LA basin). Knobs: "City street lights"
  (`clouds.city_lights_strength`, slot 58; 0 = the old detail texture) and "Major road lights"
  (`clouds.city_roads_strength`, slot 77), in the UBO where `oceanGlintPad0/1` were (renamed in place).
  Cost +0.8 ms over LA from 10 km (in-app A/B). Harness: `scripts/city_lights.satcmd`.
  **Not gated on terrain detail (2026-10-04):** Low and Planetarium (SKY_LITE) draw the full pattern too (it was
  `tdEnabled()`-gated, so those tiers showed the night map's blobs): +0.7 ms on Low, +2.4 ms on Planetarium over LA
  from 1.5 km (RTX 3070 Ti). Farmland and beaches still follow the terrain detail. **Planetarium no longer does
  (2026-10-06):** the pattern is compiled out of SKY_LITE with the rest of the v1.2 ground features (the tier is
  for GPUs where the compiled size is the cost); its cities are the night map + the tiled detail textures again.
  (Since 2026-12-23 Planetarium draws the full shader and so the cities of Low; this and the next note are SKY_LITE's.)
  **Planetarium's night cities are the night map alone under the city light sprites (2026-11-22, issue_20261121_160405,
  the user: "Planetarium already has city light sprites, we do not need the detail texture as having both on looks
  bad"):** the tiled NIGHT detail texture (`cityNightDetailTex`, binding 15) is not compiled into SKY_LITE (-388 B of
  SPIR-V); the tiled DAY detail texture (`cityDayDetailTex`) stays, with the city mask it shares. The sprites do draw
  there (the dispatch is skipped only on Potato): over LA from 2 km at midnight, `clouds.city_sprite_gain` 4 against
  0 changes 2.3% of the frame's pixels with the map at full strength (7.2% before, on the darker textured ground).
  **The ground under the sprites is a smooth dim glow (`LITE_CITY_GLOW` 0.04, a compile-time constant in
  `sat_sky.frag` beside the sprite hand-off; `-DLITE_CITY_GLOW=x` compiles a variant).** The texture had also stood in
  for the map's LIGHT: it replaced the map in a city's core with a pattern averaging ~0.1 of it (a city up close is
  mostly dark between its lights: the mean `cityLightPattern` keeps on the full tiers, 0.12). With it cut and nothing
  in its place the 5-km map drew at full strength: a flat cream sheet over LA from 2 km (frame mean 178 levels against
  69 with the texture), brighter than the sprites on it, and the lit ground at the twilight launch cell twice as
  bright (mean RGB 51 21 4 -> 107 67 10; Medium there 4 4 6). SKY_LITE now keeps `LITE_CITY_GLOW` of the map's light
  wherever the sprites are drawn: at every range inside their reach (`cityParams.z`), with no start footprint (nearer
  than the sprites begin there is no light to hand over to either), fading out with them from 100 to 150 km of eye
  altitude (the constants of `citySpriteGainAt`), so from orbit, and with "City light sprites" at 0 (reach 0), the map
  is whole. The full tiers' own share (`cityParams.y`, "Ground glitter under sprites") still multiplies it. Measured
  (display luminance, 8-bit; `ground_measure.py`): LA from 2 km, frame mean 69.4 (texture) / 177.8 (flat map) / 76.6 /
  60.5 / 50.5 / **38.4** / 31.5 at 0.12 / 0.08 / 0.06 / **0.04** / 0.03; the launch cell's ground 25.9 / 71.2 / 8.6 /
  5.1 / 3.7 / **2.4** / 2.2. 0.04 is ~half of the textured frame's mean over LA (the ground between the points 34,
  RGB 38 35 15, the points' mean 114 and peak 255 as before) with no pattern (largest step between adjacent row /
  column means 0.36 / 0.63 levels; 9.7 / 4.3 with the texture); one constant cannot hold both views at the same
  share of before (the texture replaced the map where it was bright and only mixed with it where it was faint), and
  at the launch cell the ground is as dark as Medium's. From 420 km the frame is byte-identical to before (the texture
  had faded out by 300 km of range, the sprites and the glow by 150 km of eye altitude); +448 B of SPIR-V. Not
  changed, measured for the decision: cutting the DAY texture too would free 7,804 B more and leave a city by day as
  the day map's flat 5-km texels (LA from 2 km and 12 km: 59% / 75% of the frame's pixels change, mean 15 / 13
  levels: the street pattern is all the detail that view has). Evidence: `qa/waves/20261122/evidence/c10/city_*`.
  **Day side (phase 2, 2026-09-29):** the same layout (`cityLayout()`, a `CityLayout` struct computed
  ONCE per pixel before the material block and reused by the night) drives `cityDayAlbedo()`: asphalt
  streets (12 m, arterials 24 m, exact box-filter coverage `cityBoxCover`), each base block split into
  2-4 lots per side, roofs with their own margins and offsets from a palette (muted terracotta in
  "warm" regions), commercial blocks (1-2 big flat-roofed buildings) along the arterials — where the
  night's bright strips are — houses between, yards lawn / paved / bare, a tree canopy (16 m / 8 m value
  noise, ~70% of suburban yards, ~30% in cores), parks in the voids. It returns a RATIO to the
  pattern's own expected mean that multiplies the day map (like the terrain textures), converging to
  exactly 1 once unresolved, so the hand-off is seamless and orbit stays bit-identical. Weighted by the
  city presence (the night map's lights); the tiled city day texture and the natural close-up textures
  step aside inside cities. First cuts: equal lots / centred square roofs / grey yards / no trees read
  as a board game; a density-only chance of big buildings made half of LA warehouses. +0.55 ms at LA
  from 2 km. Harness: `scripts/city_day.satcmd`.
  **Follow-up (2026-09-29, user review):** trees are individual CROWNS (a jittered tree per 8-m cell,
  2.5-6.5 m, own shade, darker edge, clustered by a 64-m field) — two octaves of value noise were
  same-sized blobs the user saw repeating. Night lamps each have their own type (`cityLampColor`:
  sodium / warm LED / cool LED / halide; LED share 0.25 suburbs .. 0.85 cores, +0.25 on arterials, a
  regional bias), rare neon signs on arterials, traffic lights at arterial crossings cycling with
  `pc.waveTime`; the faintest-lit countryside drew farmsteads (512-m lattice; removed in review 2) not street grids.
  **Farmland** (`farmDayAlbedo`, same ratio-to-mean scheme, stops at a 350-m footprint so orbit is
  bit-identical): where the day map is cultivated (not dark forest, desert, snow, steep, a city, >3 km
  up). Style per ~130-km area: GRID in the Americas (1024-m sections split into 1-4 fields, 10-m gravel
  roads, centre pivots with probability ~dryness^2) or PATCHWORK elsewhere (Voronoi fields stretched
  2.2:1 along the area's direction, hedgerows where green). EVERY rotated lattice is measured from the
  AREA origin (`big * 32 - dAnc`, fixed), never the district origin — that would jump as the observer
  moves; unrotated lattices must divide 4096 m. `cityFrame()` is the shared world-fixed 2D frame.
  +0.35 ms in rural Iowa. Harness: `scripts/rural.satcmd` (rural points: pick them from the night map —
  the first "Iowa" and "Punjab" points were Ames and Ludhiana).
  **Continuity + transition (2026-09-29, user review 3):** nothing in the layout may jump at a district
  border any more. Density is the night map AT THE PIXEL (it was sampled per district), street existence
  is hashed per REGION with even/odd keep probabilities falling with density (no stride switch), lamp-type
  and terracotta biases come from a 4-km value noise (not per-region hashes). Where two DIFFERENT grids
  meet (another region, or an independent district: `CityLayout::differ`) the NIGHT evaluates both grids
  (`cityNightGrid`) and cross-fades them over 80 m (lights add); the DAY does not (an 80-m blend of two
  street grids read as a ghosted double exposure) — it draws a 14-m road along the border instead.
  Low-density blocks become crop fields (`cityFieldP`, up to 80%), and the farm pass cross-fades with the
  same city-presence curve, so cities thin into farmland. Farmland at night got a farmstead FLOOR (removed in review 2)
  (`farmsteadLights` x a map-equivalent 0.004, faded out by a 350-m footprint): the map is ~0 there.
  Farms keep ~0.5 km back from shores and off water-tinted map texels (a lavender field band at Big Sur).
  **Beaches** (`beachAt`): sand 40-140 m wide on low (< ~6 m above the water level), gentle shores, from
  the height function's own shoreline (hand-filtered water map near the observer + `tdShoreOffset`), wet
  near the water; the close-up sand texture there. Harness: `scripts/quickwins.satcmd`.
  **Night v2 — points, not lines (2026-09-29, the user's reference photos).** Averaging an unresolved
  light over its pixel is right in energy but wrong on screen: a real light saturates its own pixel and
  a distant city GLITTERS; the posts-to-lines-to-uniform filtering made far cities flat yellow and the
  street grids too distinct. Now `cityGlitter()`: a world-fixed lattice of 8 m x 2^k cells tracking the
  footprint (cell ~4 footprints, two levels cross-faded, 2x2 nearest cells), a point in 40% of cells
  carrying the cell's light (lognormal weight, mean 1) drawn at ~a pixel, coloured sodium / LED mostly
  and 14% signage (green, blue, red, violet), with a slow sim-time scintillation past ~15 m a pixel.
  Street posts only close up (< ~10 m a pixel: 55% posts, 45% glitter); beyond, arterials only (15%, the
  reference's streaks) + glitter 85%. The night's two-grid border cross-fade is GONE (it doubled the
  cost there; with the streets this faint the borders do not read). Steep ground is 4% lit (the map's
  blur lit the Sandias). Roads: the cell list is 0.125 degrees (43 MB; 0.25 put ~40 segments in an LA
  cell: 0.47 ms -> 0.2). Cost now +1.1 ms at LA 10 km by night (pattern 0.9, roads 0.2), +0.8 by day,
  +0.5 rural. Harness: `scripts/city_lights.satcmd` (incl. Mount Wilson / Sandia Crest low angles).
  **Night v3 (2026-09-29):** the glitter continues at EVERY distance (`cityLightFar`: frame + glitter
  only, past a 400-m footprint; lattice levels to 4-km cells) — the smooth 5-km map read as blobs, so
  orbit views of cities CHANGED on purpose (fields of points); the day side is still orbit-identical.
  Glitter density follows the map (`dens01` = lum / 0.25 sets how many cells hold a point: a suburb is
  fewer points at the same brightness, city edges stay crisp). Points are 0.3-m sources with a star-like
  point-spread (tight core + a 2x halo whose share grows with brightness — the user found uniform discs
  "flat"). Street posts split into HEADS (emission) and POOLS: the pools light the final ground albedo
  (city layout, textures, fields) x the shading normal's up-facing (relief, detail, micro bump) x AO,
  so the street and its texture show in each pool. Close up: posts 70%, glitter 30%.
  **City light sprites (2026-09-29, `city_sprites.comp`, "City light sprites" `clouds.city_sprite_gain`
  1, slot 200):** FAR city lights drawn as SATELLITE POINT SPRITES, so the horizon seen from the ground
  and aircraft is a packed field of crisp points where the surface can only draw the map's blobs (the
  user's intent). After sat_flare.comp, `kCitySpriteLevels` (7) dispatches of a lattice whose cell grows
  with distance (64 m x 2^k cells out to 8 km x 2^k, each cross-faded in over the last quarter of the
  level before: roughly one density ON SCREEN; the last level is 250 cells a side, to 1024 km) put a light in a cell with probability 0.6 x
  the night map's density, a few metres above the DEM (below the sea-level horizon: none), and APPEND a
  finished `GpuSatVisible` to the compact list: effectFlare = 8 x the cell's area / 64^2 at 1 km, 1/r^2,
  the air along the SLANT path (8 km scale height, 40 km sea-level visibility), scintillation, lamp
  colours only (a coloured sprite read as a beacon), warmer than the ground's mix; capped at 8 (no glare
  spikes); gone by 100-150 km of eye altitude (review 2: they were gone by 40 km, so from the
  stratosphere the far towns were the ground's blobs). The point, bloom and glare draws show them with no new
  pipeline. `kCitySpriteMax` (131072) extra slots in `satVisibleBuf` / `satVisibleIdxBuf`, near levels
  first. A city record: slot index 0xFFFFFFFF (picking skips it), `meshPx = -1` (the trail pass skips
  it: `sat_point.vert` skips it when `manualTerrainTest` is 2, the trail pass's value — 1 is the LIVE
  draw at renderScale < 1, and keying on > 0.5 hid every sprite at the Medium preset (0.85); that path's
  manual depth test takes a city light at 0.95 of its range, or the half-res ground hid most of them; the CLOUD test
  takes its true range, 2026-12-12, issue_20261212_225127: 5% of the range is more than a deck's height over the ground
  from ~21 km up, and from 52.7 km over Toulouse the lamps at 0.95 x 52.4 km read in front of an overcast whose opaque
  distance was 51.5 km (transmittance ~0.01), so the city drew whole through the deck that hid it from 20 km down: "clear
  from 52 km, the cloud materializes at 14"; the flare and glare draws already used the true range). That test
  takes the FARTHEST of the 3x3 half-res depth texels round the light, soft over 0.92..1 (2026-12-01,
  issue_20261201_195336): under the true-surface terrain raster (terrain_raster 4/5) the scene depth is the raster's,
  drawn with the sky TAA jitter, and a single sample made far horizon lights blink with time paused (std 0.82 -> 0.19,
  >8 levels 2.68% -> 0.28% at its shot 1). A light more than ~one texel below a crest stays hidden. The post-flare barrier covers
  `satListBuf` for INDIRECT_COMMAND_READ (the vertex count grows after the post-orbit barrier). Where the
  sprites carry the light the ground glitter keeps "Ground glitter under sprites" (`city_sprite_ground`
  0.6, slot 202, `cityParams.y`) — a point's display saturates, so sprites cannot carry a dense city's
  light per area (gain 12 recovered ~70% at 0.35). **FAR ONLY (review 2: up close they read as
  floating lanterns):** a light is drawn only where a pixel spans more than "City sprites from (m/px)"
  (`city_sprite_start_footprint_m` 25, slot 206, `cityParams.w`) of ground — the SAME stretched footprint
  the ground uses (pixAngle x t / max(|dir . up|, 0.2)), tested per light in the compute
  (`CitySpritePC::pixAng/startFootM`), and the ground's hand-off uses it too (`cFoot`); levels whose
  reach is inside 1.5x the nearest range that can qualify are not dispatched. **Not under Potato** (it skips the
  depth pass whose terrain frame they are placed in: they froze, locked to the observer), and with terrain knocked out
  (bit 1; Planetarium until 2026-12-23) they sit on the sea-level sphere the ground is drawn as (2026-10-04). **Fog hides
  them** (point cloud occlusion: an LA radiation fog of optical depth ~3 counts as opaque while the
  brighter ground glitter still shows through) — test them with `clouds_v2.fog_amount 0`. Harness
  `state` reports `satellites.visible_count` (the list with them: +36k over LA from 2 km). Cost ~0.
  **User review (2026-09-29, snapshots in harness_runs/fb10):** twinkle 10x slower and a slider ("City
  light twinkle rate" `city_twinkle_rate` 1, slot 201, `cityParams.x`: 0.5-1 rad/s x it); the coloured
  glitter share (signs, traffic lights) only below a 4-16 m footprint; lamp pools light the albedo's
  BRIGHTNESS, not its hue (green suburbs); the city's day base is the map's brightness, not its hue (a
  blue coastal Tokyo); past the march range land is tested by the water map (the city pattern stopped
  on an arc from orbit); the glitter's point-spread is windowed to 0.55 cells (a crosshatch on the 2x2
  choice's switch lines), the arterials' share fades past 40 m a pixel (a milky veil), farmsteads only
  below 30-80 m a pixel (sodium rings round towns from orbit). Farmland needs SETTLED land: the night
  map at mip 5 (~160 km, base removed) 0.0015-0.008 — 0.005-0.05 over farm belts, 0 over the outback,
  the Amazon, the Congo, which the colour test alone drew as fields.
  **Review 2 (2026-09-29, harness_runs/fb11):** NO farm lights at all — the farmstead pattern and the
  farmland floor are deleted ("everybody is not simultaneously blasting their floodlights"; none beats
  few). The procedural lights take the night map's BRIGHTNESS only (the lamps give the colour): the
  map's blue base is uneven, so its subtraction left pure blue/red residue at city fringes, and the
  sparse fringe glitter (x ~25 per point) turned it into vivid coloured dots seen from orbit. **The
  glitter point is ANISOTROPIC** (`gCityViewE`, `gCityFootX`, set before the pattern): sgA along the
  view's ground direction (the stretched footprint), sgX across it (pixAngle x t) — a round point of the
  stretched size drew as a wide horizontal smear at grazing angles, the "gigantic yellow blobs" of far
  towns; now they are dots on screen, sprites or not. The fog's city glow is linear in the lights (a
  full core at 0.2), not `cityBrightness` (saturated by a small town: a tan fog slab over Denver read as
  a dust storm).
  **Review 7 (day at distance):** the tiled city day texture (`cityDayDetailTex`) comes back on the
  day side where the procedural streets stop resolving (weight 1 - strength x (1 - smoothstep(30, 120 m
  footprint))); it was off at every distance with "City street lights" on, and the procedural pattern
  averages to the map by design, so from an aircraft or 40 km a city was the map's smooth 5-km texels.
  `cityDayFar` adds km-scale structure over 80 m .. 4 km footprints (parks on the near layout's void
  field, bright roof zones, a mottle following the footprint; a ratio of mean ~1).
  **Farms (review 8, `farmDayAlbedo`):** rectangular fields from a recursive split of blocks
  (`farmRects`), styles per ~130-km area by region: GRID (the Americas, Australia, some steppe: mile
  sections, quarters, gravel roads, centre pivots where dry, crop rows), STRIPS (Europe, Africa, the Middle
  East, dry Asia: 300-700 m blocks split into strips, orientation per 2-km cell with a track on its edge),
  PADDIES (monsoon Asia where green: small bunded plots, a regional share flooded; `farmWet` adds a
  Fresnel sky reflection and sun glint in the terrain lighting). Replaced a stretched Voronoi patchwork.
  "Ground pattern range (m/px)" (`clouds.ground_pattern_range_m` 800, slot 212, UBO `groundPatternFootM`
  = v1's unread shadowMaxDistM renamed): the farms fade over 0.55-0.9 of it (was a fixed 400).
- **City lights under cloud (2026-10-10, `gCityFlat`):** the procedural pattern (glitter, posts, road dots) gives way to
  its own local mean (`meanC` / `cityLampMean`) as the cloud + fog transmittance in front of the ground falls from 0.35
  to 0.02. A glitter point is hundreds of times the map's value, so points stayed crisp through thick cloud once the
  map blur was removed (user snapshot, Anchorage from 3 km). Not a blur of the map; same total light. A peak cap was
  tried first (dots at 1x the map on dark ground still read as points).
- **The city pattern's footprint is an ellipse (2026-12-02, issue_20261202_183246, sat_sky.frag `cityFootN`,
  `gCityFootA` / `gCityVA3` / `gCityUpK`).** `foot` (cFoot) clamps the slope at |cos| 0.2 — the LOD choices (street
  share, posts to, layout end, sprites from) still use it — so toward a grazing view it is 5-50x narrower than the
  pixel's real footprint ALONG the view. Below |cos| 0.2 the pattern is also evaluated at the JITTERED sample (the
  SKY_TAA unjitter is off there, see the coast note below): a road or street across the view and every glitter point
  were a tenth of a pixel tall, hit or missed by each jitter phase, and the resolve's clip showed them raw — "whole
  roadways flashing" with time paused (Lille from 420 m, a 1.2-degree telephoto, every lit pixel at |cos| 0.01-0.03).
  Now each feature is filtered by the ellipse's width across IT: `foot` across the view, `cFootA` (pixAngle x t / the
  slope, floor 0.01) x the input/output pixel ratio along it (1 where |cos| > 0.3, the unjittered region). Roads:
  across / along each segment (`fN` / `fT`; posts merge into a line by the along width). Streets: per grid direction
  (`CityGrid.cs`), anisotropic pools and heads, posts -> lines per direction; once the width across the lines passes
  0.4-0.7 of the spacing the three summed lines give way to their expected mean (the further ones carry light too).
  Glitter: a point is stretched along the view to 0.6 x the long axis, its window with it (`Q(d)`, the round 0.55-cell
  window at a = 1), and the cells read are the window's span column by column (a = 1: exactly the old 2x2; up to
  ~2a + 2, capped 24); past `kGlitAMax` (4) of stretch the LEVEL coarsens instead. **The slope is the DEM's own normal**
  (`terrainNormDem`, before the detail octaves), not the shading normal: read at the jittered sample, the detail swung
  |cos| by tens of percent near grazing, and with it the stretch and the glitter's level — glitter alone stayed at 1.8%
  of pixels past 8 levels with the shading normal, 0.05% with a smooth one. Measured paused, 51 frames, user settings,
  sprites off, city rows of shot 3: std 0.87 -> 0.15, p99 11.3 -> 1.5, >8 levels 1.80% -> 0.04% (shot 1 1.89% ->
  0.05%; the same frame with the lights off: std 0.07, 0%). Light kept: at fixed exposure without tonemap the region
  means move -6..+1% (the point process's own variance at a coarsened level); with the tonemap's contrast the far
  band reads ~15% darker, the same light spread over more pixels. 3 km and 30 km views over Lille: region means within
  2%. Cost: GPU total +0.8-1.3 ms (two interleaved A/B rounds, 3 reps; sky pass +1.0) at 3 km over Lille, el -6 (RTX 3070 Ti,
  1920x1009 at 0.67); a stretch cap of 2 instead of 4 cost the same. Not in
  SKY_LITE (no jitter; 205 -> 208 KB of the 225-KB budget for the reshaped functions).
  **Quad-footprint cap + cube-face projection + raster depth hold (2026-12-06, `issue_20261203_193906`).** On narrow
  mountain ridges (Changwon from 304 m, `terrain_raster = 5`), two separate artefacts appeared: (1) `terrainNormDem`'s
  ±1-texel (7.4 km) central difference averaged opposite slopes toward flat (`|cos| ~ 0.01`) and `cityGlitterLevel`
  applied 3D ground-metre `footA` in 2D cube-face `p2` without multiplying by `lv2 = length(vec2(gCityViewE[fax]))`
  (`~0.66` near cube-face corners), stretching hillside city glitter into 14–16 px vertical "icicles" and blurring
  horizontal roads; and (2) in true-surface raster modes (`terrain_raster` 4/5), `recordTerrainRaster` renders
  `seedDepthTex` with `cp.taaJitter`, so `scene_depth.comp` (`quarterPass = -1`) overwrote `sceneDepthImg` every frame
  with jittered silhouettes and strobed occluded city sprites (`sat_point.frag`) between 3 and 248 every frame. Now
  `sat_sky.frag` computes screen-space horizontal quad derivatives `cFootQuad` (before the `cityRun` branch, in uniform
  Earth-hit control flow) and clamps `cFootA = min(cFootA, max(cFootQuad, cPixAng * cT))` on terrain hits (immune to
  silhouette depth jumps where `dFdx/dFdy` are huge; captures bilinear DEM + procedural hill slope without micro-bump
  flicker), `cityGlitterLevel` scales `fA2 = max(foot, footA * clamp(lv2, 0.5, 1.0))`, and `scene_depth.comp` accepts
  `quarterPass = -2` when `sceneDepthHoldHash` (camera, observer, resolution, terrain settings) is unchanged to hold
  static terrain/sea/sky depth while still updating sun shadows and dynamic meshes. Measured paused (10 frames,
  Changwon crop `x=6..1920, y=385..649`, `terrain_raster = 5`): severe flicker `n_gt24_sd` 1,092 -> 5 (218x drop,
  `gt24_sd` 0.216% -> 0.0010%), occluded sprite `(1688, 558)` `[248, 3, 248, 3, 248]` -> `[248]*10`, vertical streaks
  gone; Lille regression (`issue_20261202_183246`, 6 frames): shot 1 `gt8_sd` 0.0011%, shot 3 `gt8_sd` 0.0023%;
  `SKY_LITE` SPIR-V 209 / 225 KB.
- **City light LOD settings (review 13, Night lights tab, UBO `cityLod` / `cityLod2`, slots 221-226):** the ground
  footprints (m per pixel) where each layer ends — "Lamp posts to" `clouds.city_posts_footprint_m` 10, "Street grid
  to" `city_grid_footprint_m` 150, "Major roads to" `city_roads_footprint_m` 350 (capped by the layout), "Street
  layout to" `city_layout_footprint_m` 400 (past it `cityLightFar`; the macro and mean ramps scale with it, so the
  pattern's mean still reaches the map's there) — each fading in from ~0.4x its value, and the streets' share of
  the light near / as they fade (`city_street_share_near` 0.7, `_far` 0.15). Defaults reproduce review 12.
- **Fine city lights (2026-12-29, issue_20261228_210457; `clouds.city_light_detail`, on; `cloud.cityLightDetail`).** From orbit
  the glitter was dots 3-4 px wide, half white and half yellow, and each octave of a zoom changed them all for others.
  - **A tree, not lattices** (`cityGlitterFine`): a cell of 8 m x 2^K hands all its light to its four quarters in uneven shares
    (`cityShares`), they to theirs, and so on up `nA` levels. A point is the sum of the finer level's points and stands where the
    brightest of them stands (slid over the octave), so a zoom splits it and exchanges nothing. Thin places are more uneven and
    reach further up: clusters with dark between. Points are 0.42 input footprints sigma, 1.1-2.2 footprints apart, near the mean
    lamp colour from afar; what the window cuts off is given back (`gN`), which the old levels lose (15-25 %, with the octave).
  - **Evaluated at the jittered sample**, unlike the old pattern (`taaDn` fades out over 5-10 m a pixel): the points are a
    footprint wide, so the resolve finds each in every phase. Still view at 17 degrees over Toronto: pixels varying more than 8
    levels 0.14 % (old 0.84 %, the fine points unjittered 1.30 %).
  - **How much of a city is lit goes by distance** (`cityLitShare`, `gCityRefK`, `kCityRefPix` = 70 degrees over 1080 lines): by the
    pixel's footprint, a zoom from 7 to 120 degrees at 400 km made a city 2.7 times brighter (measured). Now Toronto's light stays
    within +-7 % from 120 to 2 degrees (old +-46 %), two thirds of it between 120 and 42.
    From orbit the share stops at what it is 1.5 heights away (`gCityRefMax`), or a wide view's rim is 5 times as lit as its middle.
  - **A wide view's rim** has smaller pixels than `pixAngle` (the mean), and not square ones: at an angle t off the axis cos(t)^2
    wide outward, cos(t) sideways. `cPixK` (along the view's ground direction) and `cPixX` (across it) take the true ones, never
    larger than the mean. With one mean for both, the towns at the rim of a 120 degree view were dashes; next to the limb some still are.
  - Climbing, finer points change more pixels: 1.17 to 1.4 times the old pattern's flicker (3 to 30 km, 60 frames).
  - **Main roads are lines, the rest points**: of the light along a street `kStPointsFine` 0.75 is in the points where the street is
    as bright as its neighbourhood, `kStPointsMain` 0.25 at three times that (`stLight` x over y). All flat, a dense town whose
    streets the pixel cannot part is a flat field; all points, no road can be followed.
  - Close up (under 5 m a pixel) nothing changes. The dark between the streets skips the points and the window follows the point's
    size: the sky pass is 0.4 ms cheaper than the old pattern at 17 and at 1.5 degrees, but dearer in wide views, 0.9 ms at 54 and
    1.2 ms at 120 (400 km over Toronto, RTX 3070 Ti, 1920 x 1009 at 80 %; open).
- **City lamp colour (2026-12-29, same issue; `clouds.city_lamp_colour`, 0..1, default 0; `cloud.cityLampTint.w`).** 0 = the amber
  look of `kCityLedShare`; 1 = the lamps 2040 will have: of a style's sodium lamps one in five is left (`kCityOldLamps`), the rest
  are LEDs. One blend for every city light, `cityLedShare` (city_lamps.glsl) = `photo::cityLampShares` with `LampMix::real`
  (SkySpectrum.cpp): ground, dots, close lamps, sprites, the dome and lit clouds (`cityGlowTint`), photo mode's skyglow and
  points. It moves colour, not brightness (`cityLedHold`). sensor_gate.py checks both ends. Potato (`sat_sky_minimal.frag`) stays
  at 0: its SPIR-V budget is full.
- **City light through cloud (review 14):** the cloud blur (`cityLightBlurLod`, by the cloud's opacity in front)
  applies to the FINISHED light (`nightBlurK`, before `tNight`), not to the map the pattern reads: the blurred map
  spread a city's light over the desert beside it and the pattern drew street grids there whenever a cloud was in
  front (west of Phoenix, the grid "turned on" with the eye inside the cloud). The user's tuned LOD values are the
  defaults (posts 27, grid 380, roads 1300, layout 2000 m/px, street share 0 near / 0.13 far, sprite gain 4,
  ground glitter under sprites 1).
  **The blur under cloud was REMOVED (2026-10-06):** at mip 8.1 (~1000 km of map per texel) by the cloud's opacity,
  from orbit every city under thin or broken cloud became a grey wash with the cloud's outline (the release
  cinematic's pull-out: "blobby" cities). The lights are attenuated by the cloud composite only; the slider and
  `clouds.city_light_blur_lod` are gone (slot 62 is "City lamp colour" now, the UBO float `cityLightDetail`). The
  **air's city glow** (sat_sky.frag atmosphere loop, `accumCity`) reads the night map at mip 4 below 800 km of eye
  altitude and blends to a mip following the sample's height (log2(3 h / 4.9 km)) by 3000 km (below that a quarter
  of the light comes from a wider blur: sky-bodies.md "The rendered city glow spreads past the city"): mip 4 drew every
  town as a ~150-km disc from high orbit. Applied from 30 km up it drew 10-20 km texels as squares round towns
  from 400 km (bilinear). `scripts/city_orbit_blobs.satcmd`.
- **Regional city styles (2026-09-30, sat_sky.frag `cityStyleWeights`, `kCs*` tables).** Nine styles by
  soft continental boxes with wobbled borders: 0 North America + Oceania, 1 Latin America, 2 Mediterranean
  Europe, 3 Northern Europe, 4 Middle East / N Africa / Central Asia, 5 Sub-Saharan Africa, 6 South + SE Asia,
  7 East Asia, 8 post-Soviet. GEOMETRY is one style per 16-km region, drawn from the weights at the region's
  CENTRE (`cityRegionUp`: the face frame's absolute coordinates are dAnc x 4096 + p2), so a grid never changes
  inside a region: street spacing and range, long blocks (the odd y lines dropped: `CityGrid::oddY`), grids on
  local north (US survey, Chinese plans: the angle of north at the region centre in the face frame), organic
  warp, patchwork share, lots per side, PERIMETER courtyard blocks and SLAB rows — by DISTRICT (`distH`;
  scattered single rings read as picture frames). COLOUR blends per pixel: roof shares (terracotta, light flat,
  blue-green metal, slate + the generic mix, `cityRoofS`), bare / paved / trees, lamp LED share and cool-white
  share (`gCityCool`), coloured-sign multiplier (`gCitySign`). **The day ratio is taken against the pattern
  mean's LUMINANCE where the base is greyed** (`cityDayAlbedo(..., grey)`, `cityDayFar(..., grey)`): per
  channel, the lawn-green mean turned neutral asphalt magenta on the grey base (purple streets at ground level).
  `scripts/city_styles.satcmd`. The styles' lamp columns (`kCsLamp` x, y) also colour the sky: `photo::lampMixAt`
  (src/photo/SkySpectrum.cpp) mirrors `cityStyleWeights` + `kCsLamp` on the CPU, and its mix at the observer sets the
  eye's skyglow dome colour (`cloud.cityGlowTint`, sky-bodies.md "The visible dome's colour") and photo mode's skyglow
  spectrum. Change the table or the boxes here and there together.
- **Direct unscattered city lamps vs scattered skyglow dome (2026-12-13).** Direct street lamps and far sprites
  (`shaders/include/city_lamps.glsl`: `kLampSodium` 1.307/0.924/0.102, `kLampLedW` 1.258/0.948/0.672, `kLampLedC`
  1.100/0.950/0.848, `kLampHalide` 1.241/0.959/0.712; regenerated by `sky_spectra.py --lamps`) and direct upward city
  lighting on cloud bases and rain (`cloud.cityLampTint` = `photo::cityLampMixRgb`, GpuCloudParams 12528 -> 12544) now
  use the **unscattered** lamp spectra (`photo::cityLampRgb`, matching photo mode's own lamps in
  `SatelliteSimPhotoCity.cpp`), fixing the Rayleigh `lambda^-4` blue shift that made 4000 K / 5000 K LEDs read blue.
  The atmospheric skyglow dome (`accumCity`, `cityGlowFront`), cloud-top dome skylight (`kCityDomeUp`), and fog/dust
  scatter keep the Rayleigh-scattered `cloud.cityGlowTint` (`photo::cityGlowRgb`). `sensor_gate.py` row 7h checks the
  ground lamps' Phoenix mean against `eye_city_lamp_rgb` (`cityLampMixRgb`); row 7f checks the dome against
  `eye_city_rgb`.
- **City lamp colours (2026-12-12, branch photo/qa3-colour, superseded 2026-12-13 above for direct lamps).** One lamp-mix model colours all
  of the eye's city light: the dome (`cloud.cityGlowTint` = `photo::cityGlowRgb(lampMixAt(observer))`), the ground's
  lamps and the far sprites (`shaders/include/city_lamps.glsl`), and the light on the clouds, fog and dust (clouds.md
  "City light from below"). The four lamps (`kLampSodium`, `kLampLedW`, `kLampLedC`, `kLampHalide`) are
  `cityGlowRgb`'s basis lamp by lamp: the lamp's spectrum x the night air's scatter, through the colour lens over the
  Sun's (daylight balanced), each at the luminance of the hand colour it replaced (luminance held per lamp; generated
  by `python tools/harness/sky_spectra.py --lamps`). Sodium 1.28 : 1 : 0.20 (was 1.42 : 1 : 0.47), warm LED 0.95 :
  1 : 1.16 (1.05 : 1 : 0.91), cool LED 0.82 : 1 : 1.46 (0.92 : 1 : 1.16), halide 0.87 : 1 : 1.19 (1.02 : 1 : 0.96).
  The shares are `photo::cityLampShares`' (`cityLampColor` / `cityLampMean`: sodium 1 - led; of the LEDs 0.85 (1 -
  cool) warm, the rest of 0.85 cool, 0.15 halide), so at the regional mean (density 0.5, noise 0.5) the ground's mean
  is the dome's within a few % per ratio: Phoenix (LED 0.78) 0.99 : 1 : 1.02 against the dome's 0.97 : 1 : 1.06,
  Sao Paulo (LED 0.48) 1.10 : 1 : 0.71 against 1.07 : 1 : 0.77 (the dome weights each lamp by its scattered
  luminance, a lamp seen directly by its own; `sensor_gate.py` row 7h holds Phoenix's ratios within 6 %). Each lamp
  still has its own type: individual lights vary, the mean follows the place. The major roads (`cityRoadLight`) take
  the arterials' mean (LED share + 0.25) at the warm LED's luminance 0.994, where they were all warm LED.
  The sprites (city_sprites.comp) draw their lamp from the ground's ramp (LED 0.25 suburbs .. 0.85 cores) plus the
  place's offset (`CitySpritePC::lampMix` = `SatelliteSim::cityLampMix()`: the observer's cell's led - 0.55, cool;
  the struct is 80 bytes), where they were a fixed warmer ramp (0.15 .. 0.55, cool share 0.35, no region); a colour
  band past 1 after the old per-lamp normalisation (1 / the old colour's largest band) goes into the light, so a
  point keeps its old luminance. Not changed: the coloured signs, photo mode's own lamps (`photo::cityLampRgb`, a lamp
  seen directly, no air: warmer than the eye's, Phoenix mean 1.31 : 1 : 0.61; photo-mode.md "City lights as
  points") and the night map's own colour where no procedural pattern draws (SKY_LITE, SKY_ENV probes,
  sat_sky_minimal, earth_env.glsl).
  On screen the ground keeps AgX's look (the sky's hue-preserving night tonemap is sky pixels only, sky-bodies.md
  "The eye's night colours"), so a sodium city's lamps read more saturated than its dome at the same linear hue,
  and a lone sodium lamp (B/G 0.20) reads yellow rather than orange.
  Measured (harness_runs/col3_evidence, 2040-11-09, `sensorscene render gains=eye` probes, R : G : B with G = 1, before
  -> after; luminance after / before 0.992-1.001 everywhere): Phoenix from 1.2 km, the lit ground 1.14 : 1 : 0.73 ->
  1.07 : 1 : 0.87, the horizon 1.18 : 1 : 0.69 -> 1.06 : 1 : 0.87, the sky 1.05 : 1 : 0.95 -> 1.03 : 1 : 0.99; Sao
  Paulo ground 1.24 : 1 : 0.68 -> 1.13 : 1 : 0.69, horizon 1.34 : 1 : 0.55 -> 1.22 : 1 : 0.57; overcast (`cover_full`
  0.03) cloud bases 30 deg up, Phoenix 1.08 : 1 : 0.54 -> 0.99 : 1 : 1.01, Sao Paulo 1.13 : 1 : 0.52 -> 1.08 : 1 : 0.77
  (the dome: 0.97 : 1 : 1.06 / 1.07 : 1 : 0.77). Cost (RTX 3070 Ti, 1600 x 900, one live app, the sky / march / far /
  lightning SPVs of 2acc415b against these, 3 interleaved reps + an A-vs-A rep, GPU ms base -> new (base again)):
  Phoenix 1.2 km 17.71 -> 17.62 (17.35), Phoenix overcast 23.34 -> 23.04 (23.70), Sao Paulo 17.99 -> 18.37 (17.68);
  registers 255 in both sky and march; binary size sky +256 B, march -256 B.
- **The 2040 LED share, `kCityLedShare` = 0.8 (2026-12-12, issue_20261212_224459, the user: "leans too heavily on
  white leds ... More yellow needs to come back (a value between our old and new)").** Every city light's LED share
  of the light is 0.8 x the place's style share, the rest sodium: one number in `shaders/include/city_lamps.glsl`
  (`cityLampShares`, used by sat_sky.frag `cityLampColor` / `cityLampMean` and city_sprites.comp `lampColor`) and
  `photo::kCityLedShare` (SkySpectrum.h, `photo::cityLampShares`, which `city()` and `cityGlowRgb` now call: the
  dome, `cloud.cityGlowTint` on the clouds / fog / dust, photo mode's skyglow and its city points). The styles'
  shares (`kCsLamp`, `lampMixAt`, `CitySpritePC::lampMix`, `sensor state` -> `lamp_led`) are unchanged.
  sky_spectra.py (`lamp_shares`) reads the GLSL constant, so a C++ / GLSL mismatch fails sensor_gate.py row 7f.
  A place keeps its mean lamp luminance (`cityLedHold`: the shares at the style's share over those at 0.8 x it,
  weighted by each lamp's luminance; the sprites by their drawn luminance, lamp / old largest band), so the blend
  moves colour, not brightness (sodium is the dimmest lamp). Why 0.8: 20078bc2 moved the sprites further than the
  ground (new ramp 0.25..0.85 + the place's offset where it was 0.15..0.55, and bluer LEDs) while the ground only
  changed colour, and the new sodium (B/G 0.20) is yellower than the hand one (0.47), so one factor cannot put both
  views at half: measured (city pixels = linear luminance > 0.2 of the 99ed4197 capture, sRGB-linear means of the
  AgX frames, 1600 x 900; old = the pre-0e98dfb2 lamp / sprite / dome shaders on the same exe) R/B old -> 99ed4197
  -> 0.8: shot 1 (SE US from 260 km) 1.227 -> 1.069 -> 1.203, CIE x 0.3264 -> 0.3171 -> 0.3248 (85 % / 83 % back,
  the old frame's own run-to-run floor 0.03 in R/B); shot 2 (Tehran from 28 km, sprite dominated) 1.560 -> 0.977 ->
  1.204, x 0.3425 -> 0.3112 -> 0.3249 (39 % / 44 % back); Tehran from 2 m (the ground's lamps) R/B 0.950 -> 1.096.
  City-pixel luminance after / before 1.016 (shot 1), 1.004 (shot 2), 1.005 (Tehran ground). Phoenix: the dome
  0.97 : 1 : 1.06 -> 1.02 : 1 : 0.91, the ground's mean 0.99 : 1 : 1.02 -> 1.04 : 1 : 0.86, a colour-lens frame of
  its zenith R/G 1.40 -> 1.47, B/G 0.70 -> 0.60 electrons. Row 7h (ground vs dome B/G) is -3.7 % at 1, -5.9 % at
  0.8 and -6.4 % at 0.75 (fails 6 %): the dome weights a lamp by its scattered luminance, which favours the LEDs, so
  the gap grows with the sodium share. Cost: a few ALU per lamp lookup (constants fold); not timed.
- **Terrain-following city limits (2026-09-30, terrain.glsl `cityTerrainLimit`).** Lights and built-up land end
  at a CONTOUR 150-480 m (brighter cores higher, wobbled +-90 m) above the ~40 km mean ground (DEM mip 4.5), and
  none above ~4.5 km, besides the old slope cut; shared by sat_sky.frag (surface: `cityLights` and `cityLum`
  scaled before the layout) and city_sprites.comp (the far points). Rio's peaks and the ranges behind Hong Kong
  and Salt Lake City go dark; the night map's 5-km blur no longer climbs mountainsides.
- **Land at 0 m is terrain (review 9):** a march that ends on the sea sphere over LAND (the water map's
  test at that point) is a terrain hit there, and only water voids a hit (`hitWater`). Land can read 0 m
  (the Lena delta: DEM 0, the water map land), and whether the march landed on the sphere or passed it was
  step luck — terrain shading or the flat sea-level land path: rings about the nadir and z-fighting.
- **City lights on a coast: land / sea at the UNJITTERED point (2026-11-14, issue_20261114_162442, sat_sky.frag
  `cityLand0` / `cityCoastK`, SKY_TAA only).** The city pattern is evaluated at the unjittered pixel (uvTaa0, taaDn),
  but the pixel's sea / land choice is made at its jittered sample (the march's `waterPx`, or past the march the water
  map through `textureGrad` at uvSurf). A light within half a pixel of the shore was drawn in the phases whose sample
  fell on land and replaced by the sea in the others, and on a sea sample the sky TAA clips the history (sim time
  running) and caps a lone bright sample (moving): coast lights blinked ("z-fighting near the coast", the intro's last
  beat from 638 km). Now the night lights' land test is made at the unjittered point too: past the march it is
  `cityLand` itself (the water map at uvTaa0); inside it, `tdDemAt` at the unjittered point, only where the water map's
  signed shore distance is within 1.6 x 700 m (the coves) + |taaDn| + 1 km (run on every city pixel near water it cost
  +0.3 ms of the sky pass at Norfolk from 3 km, because a launch coast patch is loaded along the whole US east coast).
  A pixel whose unjittered point is LIT city land (night, map light) never takes the sea branch; one whose unjittered
  point is water draws no city lights. Measured at the shot (mean |frame-to-frame diff| of lit pixels, 0-255): coast
  3.6 -> 0.04 time frozen, 6.2 -> 1.2 time running (inland 0.16 / 1.05); the reporter's 12-s trail 6.1 -> 1.2 (inland
  1.1); area mean -0.9% (the smear of light along the shoreline is gone, the points unchanged); sky pass +0.05 ms at the
  shot, +0.07 at Norfolk 3 km (GPU totals within the A-A spread). Not widened for a storm surge's or a coast patch's moved
  shore. Planetarium (SKY_LITE) has no TAA and is unchanged (SPIR-V byte-identical). The far city flicker left at
  Norfolk from 3 km (~4-6 levels, 20+ km out) is the grazing-angle case (|cos| < 0.2, the pattern jittered on purpose)
  and is the same inland at that distance: not a coast effect.
- **Ocean waves ride the world offset (review 9):** `seaMap` reads hitPt.xy + (cloud.pad1, pad2), the
  observer's cumulative east/north motion (CPU double, now from obsDir projected on the previous frame's
  east/north; it was the difference of float degrees, ~1 m steps). The old phase (float lat/lon x R,
  wrapped to the first octave's period only) let the other octaves slide against the terrain.
- Pre-existing bugs fixed on the way: the water mask forced INLAND lakes to sea level (pits under
  Lake Thun, Powell, Titicaca — now only where the DEM is < 160 m, `kWaterMaskMaxM`); terrain normals
  used 21600x10800 texel offsets on the 14999x7500 DEM; the per-pixel jittered march start was the
  salt-and-pepper silhouette speckle.

### The terrain height clipmap (2026-11-10) — `shaders/include/terrain_clip.glsl`, `terrain_clip_bake.comp`, `SatelliteSimTerrainClip.cpp`

The VALUE octaves of the procedural detail are baked into nested textures round the observer, and the three terrain
marches of a frame (scene_depth.comp's quarter and half passes, sat_sky.frag's full-resolution pass) read them instead
of evaluating the octaves at every step. `clouds.terrain_clipmap` 1 (0 = the procedural shaders; no UI). Issue
issue_20261109_184851; evidence `harness_runs/cloudsky/attr1`, `lc2` (t2_*), `tc`.

- **Why.** At ground level the procedural detail was the largest single cost of the frame, above the clouds:
  `clouds.terrain_detail_strength 0` = -7.7 ms at clear_2m (frame 21.9: sky pass 9.6 -> 5.1, scene depth 4.4 -> 1.0), -7.3 at
  term_2m, -9.9 at the Reflect-beam site (30.2); the march over the DEM alone is ~1 ms. The surface is static, and
  the marches re-derived it per step, per pass, per frame.
- **What is baked.** Level j (0..10) holds the value octaves at the geometry LOD lod_j = 1 m x 2^j: every octave whose
  cell is at least 2 lod_j, with the damping the erosion's slope adds to the fine ones (the bake runs tdValueOctaves,
  tdErosion, tdValueOctaves, as tdOctaves does, and stores the height WITHOUT the erosion's own). An octave's weight is
  smoothstep(lod, 2 lod, cell) and its damping depends only on coarser octaves, so for lod_j <= lod < 2 lod_j the height
  is exactly mix(level j + 1, level j, smoothstep(lod, 2 lod, 2 lod_j)): two reads. A (r32f, 11 layers of 1024^2, 46 MB):
  that height, read with one gather and exact bilinear weights. B (rgba16f, 8 layers from level 3, 67 MB): x = the
  first three octaves' height (the terrain shadow's surface, terrainSunShadow), yz = the coarse octaves' gradient
  along the plane's axes (what the erosion follows).
- **The erosion is NOT baked.** Its gullies crease at the scale of a pixel, far below a level's texel (lod / 3). A first
  cut that baked it (height + gradient) drew the gullies soft and their low-Sun shading flat (the Alps at an 8-degree
  Sun: mean |diff| 0.73 levels against a floor of 0.13, the `shadow` debug view 5.4 levels off an exact evaluation at the
  hit where the procedural march is 0.5 off). It is evaluated as before: once per march, at the sample where the ray
  comes within its bound of the value surface (tdClipErosion: tdErosion fed the baked coarse gradient), then taken as
  a plane through that sample for the refinement and the shading normal (gTdHitEro). The normal's value octaves stay
  procedural (terrainDetailLinEro: they run at the shading LOD, finer than the geometry's).
- **Levels 0-3 hold the same sum** (the finest octave's cell is 16 m): they exist for their texels. With level 3 alone
  (2.7-m texels, bilinear) the ground within ~80 m of a 2-m eye sat a few centimetres off and its features moved
  pixels at that grazing angle (the Alps from the ground 1.4 levels, with levels 0-2 0.5-0.7 against a floor of 0.35-0.5).
- **The plane.** Orthographic onto the tangent plane at an anchor point (re-anchored, and everything rebaked, 300 km
  away: 0.1% of foreshortening). Texel = lod_j / 3, so a level reaches 170 lod_j from the observer, and the LOD is at
  least 1.2% of the distance: the level a point needs always holds it (a guard takes a coarser level outside the
  window). Toroidal: a texel lives at its absolute plane cell mod 1024; the CPU (double) gives each level the
  observer's cell and the fraction inside it, so the shaders form no coordinate larger than a window.
- **The bake** (recordTerrainClip, before the scene-depth passes): the strips of each level's window that came in since
  last frame, one dispatch a rectangle. Standing still: nothing. Walking: ~2k texels a frame, 280 m/s at 2.6 km: ~9k,
  5.7 km/s at 4.5 km: ~50k. A level the observer crosses half of in one frame is dropped and the readers start one
  coarser (`tcAxU.w`). The finest level kept comes from the nearest ground on the CPU's DEM (under the eye and on five
  rings round it, + the detail's relief, x 0.7): from 5 km up the levels under 32 m are not baked. Rebaked whole when the
  terrain sliders or the launch pads' graded ground change (a hash) and on a jump (~11.5 M texels, one frame).
- **Where it runs.** The readers' set (UBO + A + B) is set 1 of the scene-depth and sky pipeline layouts; the variants
  are scene_depth_clip.comp.spv, sat_sky_clip.frag.spv and sat_sky_taa_clip.frag.spv (-DTD_CLIPMAP). Two samplers past
  sat_sky.frag's sixteen: on a device at the 16-sampler floor (build.md) there is no clipmap and the procedural
  shaders run (`tcSupported`). The observer's own ground (the frame pass, one thread) stays procedural. SKY_LITE /
  SKY_ENV have no detail and no clipmap. `state` -> `observer.terrain_clip` (active, finest_level, baked_texels).
- **Measured** (RTX 3070 Ti, 1920x1009, the user's settings, GPU frame p50, clipmap off -> on, interleaved in one app):
  the eight golden views: Alps ground 28.8 -> 21.4 ms, Alps 3.5 km low Sun 22.5 -> 19.8, Everest 24.8 -> 18.9, Grand
  Canyon 33.9 -> 27.3, Rockies 10.5 km 17.1 -> 17.3, Andes 30 km 18.0 -> 17.1, Himalaya 400 km equal, Big Sur 34.5 ->
  28.1. Matrix cells (x3): clear_2m 21.3 -> 16.3 (sky pass 10.3 -> 7.7, scene depth 4.25 -> 1.8), ovc_2m 27.1 -> 21.4,
  term_2m 27.0 -> 21.8, beams_site 29.2 -> 23.5, stA_2m / dense_6km / ovc_6km / ovc_850km within noise. Moving (GPU
  mean over a 3-s path): walking 29.0 -> 21.0, 280 m/s 19.4 -> 16.4, 5.7 km/s 18.8 -> 16.9, a 1.5 -> 14 km climb 21.9 ->
  19.4. Images, mean |diff| against the procedural shaders (a recapture of the same shaders in brackets): Alps ground
  0.66 (0.35), Alps low Sun 0.18 (0.17), Everest 0.92 (1.00), Grand Canyon 1.36 (1.55), the four from altitude and
  every matrix cell at the floor. Against a march with a 20x tighter hit test and no erosion plane (the Alps ground):
  procedural 1.75, clipmap 1.73 levels: what is left between the two is inside the march's own tolerance.
- **Costs.** 113 MB of VRAM. From altitude the sky pass is ~0.4-0.7 ms dearer where no fine level is read (two
  gathers a height against one or two hashed octaves), paid back in the depth passes (Rockies 10.5 km: +0.2 ms net).
- **Before it** (same day, e8220f3): scene_depth.comp ran the whole detail + erosion at the observer in every texel
  for the eye's ground height; a one-workgroup frame pass (quarterPass 2) writes it to terrainFrameBuf once and both
  depth passes read it (scene depth 4.49 -> 4.23 ms at clear_2m).

### The rasterized terrain depth (render rework Phase 3, 2026-11-29) — `shaders/terrain_raster.vert/.frag`, `SatelliteSimTerrainRaster.cpp`

- **What it is.** A polar grid round the observer (640 sinh-spaced distances x 256 bearings, no vertex buffer:
  gl_VertexIndex), displaced in the vertex shader by the surface the marches see (tdDemAt + the clipmap's value
  octaves + the erosion, evaluated) and rasterized into an R32F distance + reverse-Z depth target at the SKY pass's
  resolution (`cloud.skyScreenW/H`), its projection and its TAA jitter: each pixel holds the distance along its own ray
  to the mesh, 1e30 where it misses. It is a SEED, never the drawn surface: it replaces the quarter-res march as the
  half-res scene_depth.comp pass's seed (`sceneDepthRDescSet`, binding 7 = the raster), and sat_sky.frag
  (`SKY_TERRAIN_RASTER`: the TD_CLIPMAP variants outside SKY_ENV / SKY_LITE / the sky-only tiles) starts its march at
  the larger of the half-res seed and its own pixel's raster distance, and skips the march call (not the block after
  it: the edge coverage still runs) where its ray misses the mesh. tcSet binding 3 (a storage image, sat_sky.frag's
  fifth) carries it; `tcAxE.w` = 1 says it was drawn this frame.
- **The invariant: the mesh lies ABOVE the true surface.** A march started under the ground returns its start
  (terrainMarchDetailed's regula falsi with no valid previous gap), so an under-seed would cut ridges to the mesh. Each
  vertex is lifted: the highest of five heights (the vertex, half a cell out / in / either side), at a LOD never finer
  than the march's (max(cell, 1.26% of the distance): the march's 1.2% floor dominates its pixel term at any FOV),
  + tdTailBound of every octave that LOD weighs below 1, + tdErosionBound where the erosion's finer octave fades at
  this LOD but the march still has it, + `clouds.terrain_raster_lift` (0.03) x the cell + 0.25 m. Points are placed on
  the sphere exactly (azimuthal equidistant) and formed observer-relative like the marches' q, so nothing swims in
  float. A raster miss means a terrain miss only while the grid reaches the march's reach: rMax = 1.05 x min(tCap,
  terrainDistFadeEndM).
- **When it is off** (the quarter-res march runs, the reference): `clouds.terrain_raster` 0,
  `SATLIGHTSIM_NO_TERRAIN_RASTER=1`, the clipmap off (the mesh reads it), any terrain debug view, knockouts 1 / 1024,
  and an eye above 30 km (kTrMaxEyeM: from orbit the depth pass is ~0.25 ms already). Debug modes: 2 seeds only the
  half-res depth, 3 only the sky pass. `clouds.terrain_raster_samples` 1 = one height a vertex and the bound widened
  by two octaves (cheaper vertices, looser seeds: depth -0.1-0.25 ms more, but 8% of the pixels of a 2-m close-up
  shift by > 8 levels against 2.7% with five). Harness state: `observer.terrain_raster`.
- **Culling.** Per wedge (8 bearings) and radial band (8 ring ranges): the band's hull (inner and outer arcs, the
  lowest ground below the curvature drop to the eye's ground + 400 m + 2 x the outer radius) against the four side
  planes and the eye's plane; ~70-135 of the 256 cells are drawn on the bench views.
- **Measured** (RTX 3070 Ti, Low, 1600x900 window, sky TAA input 800x450, unlocked, interleaved in one app, raster on
  vs off): depth bucket low_day 1.44 -> 0.90 ms, low_sky_up 1.48 -> 1.05, low_city 0.90 -> 0.82, alps 2 m 0.48 ->
  0.55, low_storm (sea) 0.20 -> 0.28; sky bucket -0.0-0.1 ms; GPU frame -0.5 (day), -0.3 (sky up), -0.2 (city),
  +0.05 (storm, ground). The raster itself costs 0.18-0.23 ms (debug mode 3 against off), nearly all of it the
  vertex heights. The plan's premise (drop the full-res march, -6 to -11 ms) does not hold: the sky march already
  starts within a step or two of the hit, and the sky pass's terrain cost is shading.
- **Parity** (captures against the marched reference, adjacent in one app; two captures of one setting differ by 0%
  of pixels > 8 levels): sky-only seeding is pixel-identical; full raster 0.6-2.7% of the pixels > 8 levels, max
  45-80, unsigned noise in close-up material shading and the cached half-res sun shadow (the march's one-footprint
  hit test and 3-step regula falsi land a centimetre elsewhere from another start), no geometry, silhouette or wedge
  error. tstab.py (Grand Canyon rim snapshot, 12 motion scenarios): on <= off in every one. Vulkan validation clean on
  low_tiers.satcmd; the MIXED_FULL sky tile stays at 168 registers (+1.8 KB of SASS).

### Elevation texture encoding — READ THIS BEFORE TOUCHING TERRAIN CODE

**File:** `assets/textures/earth_elevation.png` (R8_UNORM, 14999×7500 — ~2.67 km/texel; older notes said 21600×10800 — land-only DEM)

**The app does not decode this PNG (2026-09-29).** It reads `earth_elevation_0.r8` / `_1.r8` (raw rows,
split under GitHub's 100 MB limit) and `8k_earth_specular_map.r8` through `readRawR8`; the city detail
maps are JPGs. stb_image decoding these PNGs froze the development machine within a few decodes with no
Vulkan involved (docs/FREEZES.md; `UploadStress --decode-only` reproduces it). The PNGs stay the source:
after editing one, run `python tools/make_raw_textures.py` (byte-exact, verified). The PNG path remains
only as a logged fallback when a `.r8` is missing.

**This is NOT ETOPO1 and has NO bathymetry / below-sea-level data.** Do not assume
pixel=0 means sea level — it does not. The actual encoding is:

| Pixel value | Meaning |
|-------------|---------|
| 0–14/255    | Compression noise in ocean regions — treat as sea level |
| **15/255**  | **Ocean / sea level baseline** |
| 16–255/255  | Land elevation, linearly scaled above sea level |
| 255/255     | ≈ 8848 m (Everest) |

**Correct formula used in `sat_sky.frag` and `SatelliteSim.cpp`:**
```
kElevOffset = 15.0/255.0 * kElevRange          // ≈ 529 m baseline
terrainH    = max(0, pixel * kElevRange − kElevOffset)
```
Failing to subtract `kElevOffset` makes every coastline on Earth appear as a ~530 m vertical
cliff because sea-level land reads as 529 m above the ocean sphere. This bug has been
introduced and re-introduced across multiple sessions. The ocean sphere sits at exactly
`R_EARTH`; the terrain height formula must produce 0 m for ocean-baseline pixels.

### The sea is not terrain — the march's `h0 <= 0` gate (2026-09-25) — `sat_sky.frag`

The terrain march can "hit" the sea-level sphere. Over water `tdDemAt` reports `h0 = 0` and nothing the
march adds on top is non-zero (the detail octaves scale with `tdAmp0`'s `smoothstep(0, 80, h0)`), so the
surface such a hit lies on *is* the sphere `tExit` bounds the march by — landing on it is step-size luck:
the ray has to land inside the sub-metre band the march accepts (`minStep` alone is 0.5 m, then the
regula-falsi branch) and beat `tExit` by a fraction of a millimetre. Which rays win flips with distance,
in **arcs concentric about the nadir**: the ocean "rings" (`harness_runs\ocean_rings_sea`, `debugview
normals` over open water — 15.26 % of the frame repainted at 60 m AGL, 0 % at 1200 m). Those pixels drew
flat, detail-free sea-level *land* shading where the ocean (wave) branch belongs.

**Fix:** after the march, `if (terrainH0 <= 0.0) { tHit = -1.0; }`, with every normal/shading consumer
gated on `tHit > 0`. `h0` alone is the test because it is the march's own height function, so the two
cannot disagree, and land cannot read 0 here: the DEM's land baseline (16/255) is 35 m above the sea
baseline (15/255, the table above), and the water mask only forces a sea height below `kWaterMaskMaxM`
(`tdDemAt`, `terrain.glsl`).

**Verified at pixel level** — probes are *not* evidence here (`probe` runs in its own compute shader and
never consumes the fragment-side `tHit` gate, so probe output is byte-identical pre/post): `debugview
normals` repaints **0.00 %** of open water at 60 m AGL afterwards, the beauty diff's `changed_frac`
(0.1526) is exactly the ring pixels, and the 1200 m captures are bit-identical. Land views: v1-v4
bit-identical to the pre-fix baselines, v6/v7 ≈0 %, v8 1.68 % confined to the seaward wedge below the
horizon (that wedge *is* ocean), and v5's 32.6 % was a moved *date* from splitting the script rather than
the fix — see `docs/HARNESS.md`, *Gotchas* → `time sun`.

### The sea (2026-09-30) — `sat_sky.frag` seaHeight / oceanSeaState / shoreSignedDist

- **The wave field is EXACTLY periodic** over (kSeaPeriodX, kSeaPeriodY) = (28571.4, 21428.6) m: the noise
  lattice hashed mod `kSeaCells` (1200), ridges every 6 cells, an INTEGER octave matrix [2 1; -1 2] and integer
  per-octave scales (`kSeaOctA`), arguments reduced mod kSeaCells per octave. The CPU wraps the observer's world
  offset (cityOffsetEast/NorthM, double) into one period (`cloud.oceanState.xy`): seamless, and small at any
  distance flown. Review 9 had fed the waves the unbounded float offset: after a long flight the octave
  arguments (~12x the offset) lost their fraction and the texture broke up (the user's report).
- **Sea state** (`oceanSeaState`, "Sea state from weather" `clouds.ocean_sea_state` 1, slot 213): the wave
  amplitude as a multiple of the old fixed sea from the weather cube (~40 km: storm = cover x convective type
  + rain), the westerly belts and a slow regional wind; choppiness follows. **Whitecaps** ("Whitecaps"
  `clouds.ocean_whitecaps` 1, slot 214): crest foam near (the crest values run ~0.35-0.8, top 5% ~0.7), the mean
  foam fraction (~Monahan) as albedo far, lit as a white diffuser (sun + 0.9 x the sky reflection).
- **Shore** (`shoreSignedDist`, the height function's own waterline): waves shoal to 0.4 over 150 m, breaker
  lines roll in, and the waterline is anti-aliased half from each side (the sea toward wet sand, the beach
  toward a dark water albedo) over a pixel footprint.
  On streamed ground the distance is looked for along eight bearings at 9, 38 and 150 m; from the sea the crossing is found ON the
  bearing (five halvings), never from the two heights at its ends: the sea is a metre deep and the land tens of metres high, so
  half of the sea within reach read 15 m (31-116 m in truth, Nuuk) and the breaker term drew the contours of its own noise, loops
  and crosses in open water. Found by matching the picture against that term: 21 sigma, chance 12 (issue_20261229_190028).
- **Breakers** (`seaBreakers`) stand only where the swell runs onto the shore (`gSurfOpen`, from `shoreSignedDist`). The drawn wave field has
  no direction of its own, so the swell comes from the open side of the water map over ~30 km plus the belt's wind (westerlies, trades). None on
  a lee shore, none with land on opposite bearings within 150 m, less behind land up to 5 km upwind. Each wave has a number that travels
  in with it at ~3 m/s (until 2026-12-30 the lines ran out to sea) and whitens in its own pieces of 30-150 m; the sea state sets how far
  out (30-75 m) and how wide. As a plain function of the distance they were closed rings round every island, a contour map.
- **The wave trace steps to the FIRST crossing** (5 coarse steps, then 6 secant) — the secant alone converged on
  back faces behind crests. **Below-horizon reflections** (a steep facet mirrors the next wave, not the sky) take
  0.2 x the horizon's light (`reflWaterK`). **The sky-reflection march uses u^2 spacing**: 6 uniform samples over
  a ~1000-km grazing path made the extinction far too high and the reflected horizon tan (streaks on every
  steep face — the "tan patches" were pre-existing). The on-screen clouds are composited into the reflection,
  leaning back to the clear march by the cloud's distance (the target lacks the air in front of it).
- **The reflected clouds come from a low-resolution march along the mirrored ray** (2026-11-15, cluster c01, issues
  20261114_233558 / _234423; `cloud_v2_searefl.comp`, "clouds_v2.sea_refl_march" 1). Per quarter-resolution pixel of the
  frame plus 25% past each edge, the view ray meets the sea-level sphere, is mirrored about its normal, and the coarse field
  (`cv2Field`, detailAmt -1, footprint a quarter of the step; the clipmap's layer mask skips known-empty air) is read at 14
  u^2-spaced, per-frame-jittered points from the shell entry to 160 km. Lighting comes from existing structures, not a light
  march: the key light's optical depth is max(the Sun transmittance volume's, the sample's own column to its top along the
  light), the column giving way to the volume as the footprint grows past 100-800 m (the volume's rays are cell MEANS: alone
  it lit deck bases ~2x too bright, 178 vs the sky's 128 levels at 20 deg in a mirror-only render; the column alone darkened a
  broken far field, ~110 vs ~150), its diffuse field as `cv2DiffuseField` (the depth away from the light = the cloud below
  the sample), the Sun / sky table's hemispheres with the cloud-over-ground map's deck above (`cv2VtUpCell`) and bounce
  (`cv2VtAt4`), the Moon as key below -0.12 Sun at the eye, city light from below. Each sample is weighted e^(-t / 40 km)
  for the air in front (the old lean); the output is rgb = the clouds' light, a = the share of the sky pass's clear
  reflected-sky march still seen: the gaps plus the air in front, which takes the Sun transmittance volume's shadow at 25%
  / 75% of the way to the first cloud (an overcast's shadowed air). It accumulates over frames (weight 0.2), reprojected as
  an Earth-fixed point (the resolve's geometry). Rows past the limb continue the ray from the limb point (even about the
  horizon). It lives in the FAR LAYER's image (`cv2FarImg`, march set 21 / sky set 29): two regions written in turn, never
  while the far layer runs (`CloudV2Params.shade.w` = 0 off, else 1 + 2 x region + 4 x history; off above 30 km, with clouds
  v2 off, or the setting at 0, where the sea mirrors the clear march x the cloud-shadow dimming). sat_sky.frag reads it at
  the facets' mean direction, blurred to their spread (next bullet), and composes clear x a + rgb. Nothing on screen is
  read, so nothing off screen or hidden is missing; flames and engine lights are not in it (their own glint draws them).
  Measured (RTX 3070 Ti, 1920x1009, 233558 shot 1, interleaved, 3 reps): the pass 0.52-0.55 ms; GPU 24.5 -> 21.7-22.2 ms
  against the screen-space composite (its sky 10.6-11.0 ms vs 7.7-7.9; an earlier app measured that sky at 8.4 and the
  difference at -0.1 ms with a pass of 0.32 ms before the margin); sat_sky 255 registers either way, -17.6 KB binary;
  SKY_LITE SPIR-V byte-identical. Hard flat cuts in the patch band (|dG/dy| > 10 in runs >= 6 px, debug view 50, h+3..h+56)
  4197 / 4982 -> 3098 / 2086 (shots 1 / 2), and after a 5x5 median (the wave speckle removed) 4171 / 3449 -> 257 / 21: no
  outline left, the rest is +-10-level wave texture. The trail's 2-frame change (blur16) 6.92 -> 6.08 just below the horizon,
  7.77 -> 3.93 below that. 220250 shot 3 pitch test (exposure held) 0.94 -> 1.15 against a same-pose 30-frame floor of 0.75
  -> 1.05 (the pitch's own share 0.19 -> 0.10); with auto exposure 3.36 -> 4.39 (the exposure ratio 1.26 left in the AgX
  curve, larger on the higher-contrast sea). Still open: lightning in clouds is not reflected; the near sea under an
  overcast with a bright far gap glitters more than before (facets mirroring the gap).
- **The reflection pass marches one texel in four a frame** (2026-12-22, `cloud_v2_searefl.comp` main): a thread has a 2x2
  block, marches its texels in turn (weight 0.3, not 0.2 every frame) and carries the other three over from last frame by
  the exact reprojection. The pass 0.36-0.49 -> 0.17-0.28 ms on the desktop (1600x900), 1.3-1.4 -> 0.45-0.6 in the browser at
  Low. The same image: captures at the same point of the sky TAA's 8-frame jitter cycle differ by 0.45 levels, their
  spread over time 0.25 either way (`-DSR_EVERY_TEXEL` = as it was). When comparing two variants by captures over
  time, space them so both visit all 8 jitter phases: at an interval of 16 frames the TAA's own ripple does not show at
  all, at 17 it does, and the slower variant looked cleaner for that alone.
- **The sea reads its cloud reflection where the facets point on average, blurred to their spread** (2026-11-15, cluster c01
  "reflflicker", issue 20261115_014814). Read where each pixel's own facet points (its reflected ray mapped back to the flat
  sea), the near sea's facets read directions tens of texels apart (a 10-deg slope turns a reflection 20 deg), and from 43 m
  in motion each pixel's facet changes every frame: each pixel drew a new sample of cloud or gap per frame, rapid bright /
  dark flicker. Filtering that one point does not help (a mip as wide as the spread, read there: 17.5 -> 15.9): the read
  itself has to stop jumping. sat_sky.frag reads at the flat sea's mirror direction lifted 3 x reflDir's roughness lift
  (3 x 0.12 x seaRough: at a grazing angle the facets facing the eye tilt toward it, so the band under the horizon mirrors
  cloud well above it; unlifted, that band's clear share was 175/255 against the facets' 51, x3 gives 46), one trilinear read at the
  mip for a spread of 0.1 rad (kSrSpreadRad; ~level 4.3 at 1600x900, 60 deg). The facets still shape the sea through the
  Fresnel term and the clear sky's reflection. The mips: `cloud_v2_searefl.comp` reduces each 8x8 workgroup's tile to
  levels 1-3 in shared memory, and a second dispatch of the same shader (specialization constant 2 = 1,
  `cv2SeaReflMipPipeline`, one workgroup per 64x64 texels) levels 4-6 from level 3; level L sits at (region x + the widths of
  levels 1..L-1, qSize.y), a row under the region. Measured (RTX 3070 Ti, 1600x900, fresh app, 014814 trail frames
  120-122, crop x0 y450 w707 h559 as imgtools crop pads it): frame-to-frame mean |d| 17.50 / 16.91 -> 12.42 / 12.40 (a
  repeat 17.25 -> 12.34; the pass off 11.70); 233558 band (5x5 median flat cuts) 262 / 15 -> 0 / 0, its clear share in
  h..h+160 50.7 -> 46.0 / 255 (reflected-cloud weight 0.80 -> 0.82); GPU at 014814 17.16 +-0.31 -> 17.01 +-0.18 ms
  interleaved (sky 5.41 -> 5.38), the mip reduction +0.03 ms in the pass timer (`lut_far`); sat_sky 255 registers either
  way, +2 KB binary; SKY_LITE SPIR-V byte-identical. Dead ends: a derivative-sized mip at the facet's point (levels to 3:
  17.0; to 6: 15.9); capping the facet's shift (12.4-13.8, but the band's clear share 91-175: the band lost its clouds);
  keeping 15-30% of the facet's shift (15.3-15.8). Measure flicker at the start of a fresh app: after a `report load` of
  another issue the same 014814 batch read ~1 higher (settings that issue sets and 014814 does not reset).
- **The satellite ocean-glint loop is skipped when its result is zero** (day, or above ~8 km): 512 entries x two
  texture fetches per ocean pixel cost 6 ms of the sky pass from orbit (the `water_map` knockout "saved" it only
  because it turns the sea into cheaper terrain).
- Debug views 40-45 (harness `debugview oceanrefl|oceanfresnel|oceanstate|oceansurf|oceannormal|oceanshore`).
- **Wave normals are filtered to the pixel footprint ALONG the view** (review 14, `gSeaFootM`, seaHeight's `lodW`:
  an octave fades as its cell nears 2 footprints, octave 0 included). A rough sea under a low Sun aliased into
  glittering pixel noise that crawled with any camera motion (the 80th-power diffuse term and the below-horizon
  reflection test amplify any normal noise); the far band's frame-to-frame change at 860 m/s fell from ~11-26 to
  ~0-5 levels. The removed slope roughens the reflection instead (`seaRough`: the reflected ray tilts up, half of
  it the next wave's water, the reflected clouds blur) or the filtered far sea was a mirror. The reflected clouds'
  weight is taken per texel by opacity (the filtered alpha mixed in the no-cloud marker: hard blocks).
- **Water map from Natural Earth 10 m** (`tools/make_water_map.py`, 2026-09-30): land + lakes rasterised at 16K
  between 60 S and 72 N, the distance field averaged down to the 8K texels (sub-texel zero crossing; ~1 km vs
  the 5-km mask's ~2.5 km). Outside the band the 8K mask (ice shelves). Reads the .r8 copies, never the PNGs.
- **Thin sea channels survive the 16K->8K mean** (2026-11-03, issue_20261030_204632): a channel 1-2 px wide at 16K
  (Puyuhuapi, Sognefjord, the Zeeland estuaries) averaged to land, so the fjord was drawn as flat 0-m land in
  the day map's sea blue, and the field's shallow negative ridge along it (~-0.3 texel) read as a shore ~1 km
  away: the shore cap shaved the wall beside it (probe at the report's slab: DEM 835 m drawn at 280 m, texel-
  stepped). The bake now finds the water a 3x3 opening removes at 16K and, where the DEM footprint reaches the
  sea byte and the nearest body is the sea, raises the 8K field by a Gaussian bump (K_CHANNEL 0.12, sigma 0.8,
  gain 2; a hard-set texel value creased the shore ramp along texel edges). 25,740 texels raised, 21,420 flip
  land->water, none the other way; lakes (level > sea) untouched. Report view: ground samples on mapped water
  2.2% -> 7.7%, fjord drawn as 0-m land 18.5% -> 13.2% (the rest is DEM sea that Natural Earth calls land).
- **Sea-level land the day map paints as sea is dunked by the bake** (2026-11-03, same issue; the user: "dunk the
  blue terrain"): texels the coastline calls land where the DEM byte is the sea's, the nearest body is the sea
  (within 3 texels) and the 8K day map is sea blue ((b - (r+g)/2) / luminance > 0.22) get the same Gaussian bump
  (K_DUNK 0.25): 39,035 texels, 32,866 of them water after it. Green polders and deltas at DEM 0 are not blue and
  stay land (Zandvoort: 0 texels changed). The bake works on whole 8K texels; the rest is in `sat_sky.frag`:
  - `seaLevelDayDunk`: ground at the sea's level (h0 <= 0.5 m) that the day map paints sea blue (`daySeaBlue`) is
    drawn as the sea, but only amid relief (the DEM's mip 3, ~20 km mean, >= 150 m): the sub-texel fringe of a fjord.
    Without the relief test it flooded Zandvoort's dunes in day-map-texel stairs (its shore texels are blue too).
  - Land 1-15 m and more above the level whose day-map texel is sea blue takes the least-blue of eight texels 2 and
    4 texels away (the forest or rock beside the fjord), again only amid relief (mip 3 100-200 m).
  Report shot (masks from a variant that paints h0 <= 0.5 m red and higher land green; sea blue = (b - (r+g)/2) /
  luminance > 0.35 in the frame): sea-level ground drawn as land 18.1% of the terrain (a669a8c) / 16.1% (bake only)
  -> 0.0%; sea-blue land above the sea 82% of it -> 0.2%. Zandvoort with these shaders vs without, same app: 0.004%
  of pixels (floor 0.001%). Measuring it: `shaders reload depth=` rebuilds the sky pipelines from the SHIPPED SPVs,
  so reload depth first and sky / sky_taa after it, or a sky variant silently is not drawn (two rounds of this
  fix's A/Bs were void for that).
- **The shore cap keeps steep shores** (2026-11-03, same issue, terrain.glsl `shoreDemAbove`): the 0.25 m/m ramp
  exists for the coastal artifact (the DEM's value where the map draws the shore), but as a plain cap it flattened
  every steep shore the DEM gets right (a restored fjord's wall: 937 m drawn at 338 m, 1.35 km from the water). Now
  the land is never pushed lower than DEM - hS x (1 - smoothstep(0, 800 m, x)), hS = the DEM (mip 0) at this
  point's shore above the level, found down the distance field's forward-difference gradient; joined to the ramp
  by a smooth max (k 20 m), and past 800 m the DEM stands. Flat coasts never reach it (offline over 0.5-0.7 deg
  boxes: Zandvoort and Zeeland 0.00% of samples changed; Sognefjord 4.8% >5 m). Report shot, 416-probe grid:
  samples > 100 m below the DEM 43.5% (before any fix) / 57.5% (channel restored, old cap) -> 1.7%; every sample
  with DEM >= 700 m within 19 m. Cost: the fetches are free (a variant with hS = 0 cost the same; Alps / NL
  0.0 +- 0.1 ms); drawing the restored relief costs +2.8 ms at the shot on a contended GPU (+6%, A-A spread 2 ms).
  A mip-1 hS (first cut) averaged a fjord's walls into its floor and changed almost nothing. hS fades with the
  field's gradient size (smoothstep 0.25-0.6 m/m): on the ridge between two shores the gradient flips and the
  found shore would jump sides. With the walls standing, the DEM's own 2.7-km bilinear facets show on them
  (straight-edged planes on Sognefjord's walls): that is the DEM's resolution, not the cap.
  Final shader set vs the a669a8c shaders, same app, report shot, new map: GPU 17.6 vs 15.4 ms (+2.2 ms, A-A
  spread 0.6); Zandvoort / Alps 0.0 +- 0.1 ms.
- **Review 16:** waves at `kSeaSpeed` 0.75 (the ~107-m ridges ran at ~27 m/s; a real 107-m wave at ~13), and a base
  ROUGHNESS from the sea state that grows toward grazing views (the unmodelled wind ripples, Cox & Munk), whatever the
  footprint: within ~8 km a calm sea mirrored clouds and the Milky Way crisply up to the horizon. It drives the same
  terms as the footprint's lost slope (reflected ray tilted up, darker, clouds blurred) and the Milky Way reflection's
  mip (3 + 4 x roughness).
- `scripts/ocean_v2.satcmd` (long travel + beach + sea state + aurora ground).
- **Review 22:** **the Sun glint is a Beckmann microfacet lobe** in this pass's units (pi L / E): slope variance
  = Cox & Munk (0.003 + 0.00512 W, W = 7 m/s x the sea state) + 0.06 x the footprint filter's lost slope
  (`seaRoughFoot`) + the Sun's disc; Schlick F (F0 0.02), Smith (Walter's rational fit); x the Sun's REAL
  transmittance (`sunTransMax`: sunSpecTint is hue-normalised). The Phong lobe it replaced peaked at ~0.6 of a white
  surface and narrowed as the waves were filtered flat — no glitter path (snap 9). **Foam, surf and wet sand are
  diffusers**: the Sun on the facet + the terrain's sky irradiance (`skyAmbientTerrain` x 0.4 x "Terrain sky light")
  + the Moon; they took the MIRRORED sky (reflColor) — whitewater showed a reflected image ("mercury").
  At night foam and surf are never darker than the water they lie on: the light of a city on the clouds, or of the beams, is in the
  mirrored sky only, and without it the breakers were black lines.
  **Under an overcast** the reflection's clear-march share (the air in front of reflected clouds, and the sky off
  screen) is x `ovcK` = mix(0.35, 1, the sea point's cloud shadow) where the reflection has cloud or is off screen;
  the on/off-screen fade spans 30% past the edge (8% drew dark wedges in the sea's lower corners under a sunset-lit
  deck). Snap 5's sea had been brighter than the overcast over it (debug view 50: full shadow, 0.48 clear march).
- **The sea's "white static" (2026-10-06):** `ovcK` read the RAW centre tap of the cloud shadow (`cloudBCenter.a`),
  which carries cloud_march.comp's 2x2 ordered march offsets — only the [1 2 1] tent (`cloudShadowT`) averages them
  out. Under broken cloud the sea's reflection took a fixed grid of period 2 half-res texels: white dots over the
  bright sea that shimmered as the waves moved under them. It reads `cloudShadowT` now (so does debug view 50).
  Measured at Big Sur, 20 m, Sun 4 deg: the period-4-px energy was 4.4x its neighbours' (5.0x with the TAA), now
  1.0x. **Anything that reads the cloud shadow must read `cloudShadowT`, never `cloudB.a` / `cloudBCenter.a`.**

### The sea on a phone (2026-12-27) — `phone_sea.glsl`, `sat_sky_phone.frag`, `SatelliteSimPhoneSea.cpp`

- **The desktop's waves read from one picture.** Every octave of `seaHeight` is the same shape (`seaOctave`) at two turns, its own scale
  and speed. The shape before its last power, its slope and a smooth noise stand in one 512 x 512 RGBA8 picture of 30 cells that repeats
  (made once on the CPU, 1.4 MB with mips; binding 14 of the sky's set, 8 of `water_points`), so an octave is two texels instead of some
  forty hashes. The chop is a power taken after the read. Field coordinates, periods (28571 x 21429 m), the integer octave matrix, the slow
  bend of the ridges (its noise from the picture too) and the clock (`pc.pad`) are the desktop's: same height and slope statistics (sd 1.04 /
  1.03 m, 0.227 / 0.234), not the same waves. 30 cells is the picture's repeat, 536 m for the longest waves; the bend and the five
  octaves' different turns and scales hide it.
- **Displaced near the eye**: `phoneSeaTrace` walks from the crests down to the troughs in steps of 7 m (4 to 20 of them, two octaves), looks
  once more where the ray came nearest between two steps, and closes in to half a pixel. (Six steps whatever the way, and three
  times closing in, until 2026-12-28: crests in splinters with hard edges near the horizon, and grain along them, where each pixel's
  loosely found root lay on another part of the crest.) A crest the ray clears by less than a pixel has its share of the pixel; the eye stands over 0.8 of the highest crest, as the desktop's does. The displacement fades from 300 m to 1 km up, the waves' slopes where a
  pixel holds a whole long wave (`foot` 9 .. 26 m) or 3 .. 7 km away; from there on it is the noise normal the phone had before.
- **`foot`, the pixel on the water, is taken between its width and its length** (by the length alone, the desktop's rule, the waves would
  end 110 m from an eye 2 m up at a phone's 25% size; the width alone left a grain on the crests), and never under 0.2 m. A
  face seen at a low angle takes the pixel on the face itself, up to 3 m (30 m up: specks 2.6 -> 1.6% of the pixels while the waves run).
- What stays at 2 m is the picture's own size: where a wave passes, the upscaler has no history and shows the bare input pixels, dotted along a
  crest. Taking the sea between its samples there (a tent in `sky_taa.comp` TAA_FAST) was tried: edges no smoother, more flicker; not kept.
- **Its colour**: the desktop's Fresnel (min((1 - c)^3, 0.5)), its water `kSeaBase` and its light in the crests; the mirrored sky is the
  table's sea row at the distance where a level sea would send the eye to the reflected height, and the sky's mean from 20 degrees up. A face
  that mirrors the next wave shows that one's water. (The table's own sea row was used for every face until then: pale and grey at noon.) Beyond the drawn waves the same colour
  stands on faces that lean 0.13 to the eye, or the far sea was a lighter strip under the horizon, plain at dusk; from 3 .. 12 km away and 1 .. 3 km up
  it is the table's level sea again.
- **Calm water** (`phoneSeaAmp`: lakes, sheltered sea, the last 150 m before the shore) has lower waves and a narrower Sun path.
- Potato keeps its sea. The mirrored scene of the satellites' models (PHONE_REFL) has the noise normal alone. No whitecaps.
- **Where a phone's glints may stand is the drawn coast, not the water map's** (2026-12-27): `scene_depth_phone.comp` (scene_depth.comp -DPHONE_PIECES) marks what the
  streamed ground says of a texel in its `.g`, inside the class every other reader takes as 2.0 (2.125 water, 1.95 land), and
  `water_points_phone.comp` reads the mark; the map only where there is none (Potato, past the drawn ground). A browser's water map is half the
  size, a mean: it said land in the middle of San Francisco Bay (37.78, -122.36: 125.9 of 255, the full map 133) and water on the quay at the
  Ferry Building (37.7955, -122.3937: 128.3, the full map 127.0), so satellites were mirrored in the paving and not in the bay. In Chrome now: 0 points
  on the quay, 92 on the bay. (Lifting a texel to 129 where two of its four are water had given the bay back and made the quay worse.)
  The desktop reads its full map as before.
- `seaShelter` reads the map at a fixed width (`SHELTER_LOD`: 2.5 on the full map).
- Cost on a 3070 Ti at a phone's 156k pixels, the sky pass: +0.03 ms at 2 m, +0.04 at 30 m, +0.02 at 1 km (S22 about x 55). The desktop's own waves ported as they
  are: +0.48 / +0.51 / +0.10.
- **The glints of `water_points` within 60 .. 200 m read the same waves**: a place shines when the drawn wave leans its way. The eye's place in the
  field goes over in `aspect` and in `nStars`' upper 20 bits, the clock is the drawn sea's (time run faster than x4: the glints' own).

### Night water (2026-12-21) — `sat_sky.frag` seaNightSky / gSeaBreeze, `water_points.comp`, `SatelliteSimWaterPoints.cpp`

- **The night sky the sea mirrors is display light, added after the tonemap** (`seaNightSky` -> `gSeaNight`): the Milky
  Way and the natural sky's veil along the facet's mirrored ray, with the terms and constants the sky's own pixels take
  (dark-sky gate, extinction, rod-vision colour, `mwLook.x`, `exposureScale`), x the sea's Fresnel and the clouds' share.
  Not dimmed by the air from the sea to the eye, which scatters the same sky's light back in: dimmed, the sea's last degrees
  were a black band under the horizon from ~200 m up. "Ocean MW refl" (`clouds.ocean_mw_refl_gain`) 0.4 = the sky's own level (x 2.5 in the
  shader). Until then the band alone was added to the sea's radiance BEFORE the tonemap: AgX's toe crushes a faint colour's
  blue (the sky's own pixels are guarded by a hue term the sea does not take), so a neutral band lay orange on the water.
  Knockout (the lake at 45.02 S 168.45 E, 2040-06-08T06:33:41Z): the old water 10.9 / 7.9 / 7.2 levels, with the band's
  gain at 0 3 / 3 / 7: the band's term carried all the yellow. The new light added before the tonemap 65 / 53 / 45, after it
  20.6 / 18.7 / 19.2. In the sensor (`SKY_SENSOR`) the same function returns u and is part of the
  linear render: flag 128 (`kPhotoSceneMirrorSky`), since an exposure keeps the panorama out of its sky (flag 4: the band is
  the CPU's starlight counts) and the water still has to mirror it.
- **Lakes are calm at night** (`gSeaBreeze`, 1 = the sea's waves): a water body whose level byte is above the sea's 15 takes
  0.005 x the waves' amplitude and 0.00015 x the unresolved ripples' slope variance while the Sun is under -6 deg (back to
  the sea's by +12 deg), more than ~5-18 km offshore or in a storm (sea state 1.3-2.2) the sea's. The open-sea state
  (slope sd ~0.25: five octaves, 0.12 x amplitude^2 both axes measured on the function, plus Cox-Munk at ~7 m/s) spreads a
  mirrored point over +-25 deg: nothing is recognisable in it. By day a lake takes 0.15 of the breeze (`kLakeDayBreeze`:
  a light wind over a short fetch; until 2026-12-22 the open sea's waves, which left no shape in a mirrored mountain). The sea is unchanged.
- **Without the marched land ("Land mirrored in water" below; Low, or `ocean_land_reflection` 0) the land in the mirrored
  direction still hides the whole reflected sky from sunset** (0.15 of it is left, the land's own light: 3.7 against the sky's 26.7 e- on the lake's mountain in an exposure),
  from the scene depth at that direction on screen; off screen it fades to unoccluded over 30% of the frame. By day water
  still mirrors a sky without land.
- **Points mirrored in water** (`clouds.ocean_point_reflections`, on): `water_points.comp` runs once a frame over the compact
  satellite list, the catalogue's stars to V 4.5 and the planets, before the glare pass. A source is mirrored about the LOCAL
  vertical at the point that reflects it (iterated on the sphere of that water's own level, from the water map: a lake's
  level, the Earth's curvature) and drawn as N images of itself, the glints of N places on the water. Each stands where a facet of
  one slope of the water's distribution (`shipSeaState`'s sea at the eye, a lake's by the rule above) mirrors the source, stays there, and
  lights up while the waves there lean that way (`facetFlash`: two swings an axis, 60% of the variance; the ripples' 40% make it shine a
  while; its mean over the waves is 1, so the column's light is the old one's within a tenth). The number is a real one: one per ~4 m of the
  column on the water, at most 2.5 / sin(depression) and 16, never more than the column's pixels hold; the last image is partly lit
  and the places spread by 1 - 1/N, so a source going down stretches from one image into a column without a step. The first place is the
  flat mirror's own, and a near image leans with the long waves under it (`waveTilt`, 5% of the slope sd), the same for neighbours: an array
  keeps its spacing. Until 2026-12-27 the slopes themselves swung: an image crossed the whole column at 0.9-3.1 rad/s, up to 80 px a frame
  at slope sd 0.12 and 160 at 0.25 (60 fps, 45 px a degree; now 1.4 and 2.7), and N jumped from 1, a still mirror image, to 2.
  In the app, 30 m over a rough sea, desktop, frames 0.12 s apart: 0.3% of the old images stood within 1.5 px of one in the next frame, 92% now;
  30 m over the bay on a phone's picture, 0.4 s apart: 2% and 45% (in that time the satellites themselves move).
  A city's lamps stand and flash the same way on the desktop since 2026-12-30 (issue_20261229_201906: "crazy city lights, bouncing on the
  farther waves"), each at its own place from the whole distribution (no first image at the flat mirror's point): "City lights hold still in
  water" (`clouds.ocean_lamps_stand`, slider 659, default 1). 0 = the swing, which a phone keeps: held side by side (2026-12-27) the streaks are longer and
  softer with it, being the sum of the swinging images, and the images jump.
  Photo mode's images never moved (an exposure draws the column). The images
  share the source's light x Fresnel (n = 1.333) x Smith masking x the facet's projected area, so calm water shows a near
  image and rough water a long, dim, broken column. Each image is a `pointPsf` point: a source whose images fall below the
  limiting magnitude costs its first test only. An image is drawn only where the frame's own surface along its ray is water
  (scene depth against the water map); the eye's height is `terrainFrameBuf`'s, the ground the frame stands on (the CPU's DEM
  is 1.8 km too high at a fjord lake: with it every image fails the water test and nothing is drawn); the source is hidden by the terrain and clouds in front of it, on screen from the
  scene depth and the cloud targets, off screen from 12 DEM samples along the mirrored ray (0.4-50 km, land rising from the shore at
  0.6 at most: a DEM texel is ~2.7 km and holds the mountains' mean beside a lake; clouds are then not tested). Drawn into the glare sprites' float sum: a faint image is under one step of the 8-bit frame.
  With the land marched, the terrain test is each facet's own water texel's skyline instead (`overSkyline`, on screen and off).
- **Fades**: night only (from sunset to -6 deg); single glints blend away with height (1 / (1 + (h / 800 m)^2): a pixel then
  holds many facets) and the pass is off from 40 km up (fading from 20 km). On rough water a flare brighter than mag -4 .. -5 is
  no point at all: "Lights on water" below, which also has the flares and the city lamps while it runs: these images are then the stars', the planets' and the tiers' without it. On calm water it keeps its images and the per-pixel glint (`OceanGlintBuf`).
- **Cost** (1920x1009, the lake at night, interleaved, 60 frames x 3-4): the points +0.12 ms (flare bucket +0.05, compute +0.07;
  the whole frame's spread is 1.5 ms); the mirrored sky's shading 15.25 against 15.21 ms on the untiled sky pass, no difference.
- Not done: launches and fires as points on the water (the sea's shading has the engine lights and the glow).

### Lights on water (2027-01-01) — `sea_slopes.comp`, `sea_lights.frag`, `sea_lamps.vert` / `.frag`, `sea_glitter.comp`, `sea_map.comp`, `SatelliteSimWaterPoints.cpp`

Satellites' flares, Reflect-Orbital beams and city lamps in water are the light the DRAWN waves mirror, worked out per pixel. Nothing draws a picture
of a source on the sea. "Sea glitter (satellites)" (`clouds.ocean_sea_glitter`, slider 657, default 1; over 1 = brighter than computed; 0 = the old round images and the
beams' smooth lobe). Issues 20270101_142645 (Murmansk), 20270101_143604 (Tromso), 20261230_190814 (Anchorage).

**Why not images or a small map**: cloned sprites stand at a calm mirror's places and know nothing of the waves; the 256^2 map of 2026-12-30 was blurred by 3 deg, so
trains of mirrors became one sheet, and the list and its normalisation jumped from frame to frame (+-3 levels of the whole water at Murmansk). The reference is
`tools/sea_bench` (`bench.py still|motion --mode ref,new`): the same height field path traced. There, flares break into dashes near the eye, and the dashes merge to columns toward the horizon.

**Judge it in motion with time running.** `path key 0 simadd=0` + `path key 1.3 simadd=1.3`: a key without `sim` / `simadd` has no time channel, and a path of such keys shows a still sea,
which every flicker test passes. Region means of six neighbouring frames, old -> new: Murmansk 125.2-128.4 -> 75.9-76.0; changes over 32-px blocks 2.4 -> 0.17 levels.

1. **The water under each pixel** (`sea_slopes.comp`, the glare sum's resolution, two images: slope east / north + the variance a pixel cannot show + the share of water; the distance).
   The waves are the sky pass's own (`include/sea_waves.glsl`, moved out of `sat_sky.frag`, traced in the same way) with a footprint filter of 0.7 pixel (`kFootL`): no temporal resolve follows.
   Under them 48 short sines, 5 cm-1.2 m (`include/sea_ripples.glsl`, table by `tools/sea_bench/make_ripples.py`), each dropped as its footprint outgrows it. What is dropped goes into the variance
   (`seaLostVar` + the ripples'). Ripples run on a clock of at most 4x real time (`waterPointsClock_`), the field on the sky's time.
   - **What is water**: the land pass's mark, or a drawn surface on the sea's level (0.1 m + 3e-6 t), since the 5-km map has not got every fjord (Murmansk is land there). Where the map has sea, 2 m + 2e-3 t:
     Low finds its ground to some metres only, and with the tight test its light was blotches. A lake's level is the drawn one, as `waterLevel` (Geneva: 635 m in the map, 372 drawn).
   - Nothing to mirror (no light in the map, no lamp): nothing is worked out. Waves that move the point by under 2 pixels are not traced; waves under 0.9 pixel are not summed.
2. **The map of the lights** (`sea_glitter.comp` sums, `sea_map.comp` turns them into a 1024^2 map with mips, eased over 0.1 s): flares from `water_points.comp`'s list and the beams
   with their own clouds. x = the beams' direction, its amount from `bvGroundLight` at the sea point; yzw = the flares. A mirror whose beam lies on the eye is a beam and no flare (`SeaBeamBits`).
   The ease's history lies in the sums' buffer as half floats: WebGPU has no read-write rgba16f image.
3. **Flares and beams** (`sea_lights.frag`, into the glare's float sum): the view ray mirrored in the pixel's wave, the map read there. Of the variance, 40 % is a mean over the slopes (nine ellipses along
   the view) and 60 % single facets with a place on the sea, which lean round at 0.6-2.4 rad/s. A facet's brightness falls to zero at its cell's edge, its middle is random and rows are shifted: as plain
   cells they showed as squares and as a dot grid. Far out (`fx * fa` over ~1 m^2, all by ~550) the facets' share goes down to 12 %: a pixel holds too many to show one.
4. **City lamps** (`sea_lamps.vert` / `.frag`): a lamp is too near for a map of directions, so `water_points.comp` lists its PATH (`SeaPath`, in the tail of `seaBitsBuf`, 16,384) and a strip on the water
   covers where the slopes can reach. Each pixel takes the slope that would mirror the lamp, less its wave's own, in the lost waves' distribution. Brightness goes through `pointPsf`, by the light in
   the area of one point: on calm water the image is the lamp's. They fade from 3 to 6 km over the water. No measurable cost (New York, Lausanne).

Where it does not run, water has the old images: Planetarium, Lite and Potato (no cloud resources: the far layer's image, the weather cube, the beams' buffers), phones, and photo mode (its own images).

**Cost** (RTX 3070 Ti, 2560x1369, the user's settings, GPU frame, setting 0 -> 1): Anchorage 61.1 -> 49.5 ms, Murmansk 26.3 -> 23.3 ms (the old beam lobe's loop is gone), Lausanne at night without mirrors about +1 ms.

Units: 1 full Moon's irradiance (a flare of mag -12.74) lights the sea as `cloud.moonGain` does the land at full phase. Past one full Moon, flares and beams together take the beams' display scale (`bvSiteScale`),
so a mirror whose beam is in no box does not light the whole sea white.

**The sea's clouds are lit by the beams too** (`cloud_v2_searefl.comp` srBeam): the march's beam term without its near march, the droplet phase and
the ice optics. The pass runs after the beam light volume's bake with `clouds_v2.pass_overlap` 0 as well. Without the term a deck the mirrors lit
as bright as day stood black in the water.

### City lights mirrored in water (2026-12-22) — `city_sprites.comp`, `water_points.comp`, `SatelliteSimPhotoCity.cpp`

**The lamps' images below are drawn only where "Lights on water" does not run** (photo mode, phones); the list and its tests are shared.

No setting of its own: it runs with "Land reflections" and `clouds.ocean_point_reflections`, from sunset, less than 1 km over the water (`cityMirrorWanted` is only a coarse bound, 6.5 km: neither `obsHeightOffset` nor `obsTerrainH` is the height over a lake).

- **Its own list** (`cityMirrorBuf`, 65,536 lights, its count cleared every frame): the sprites' lattice writes each light
  there as the water sees it, whatever draws it on land. The direct list only takes lights past `citySpriteStartFootM`; the ground's
  glitter draws nearer ones, and those have to be in the water too, so all seven levels run (`lampMix.z` 2 = a level for
  the water alone, `lampMix.w` = its own cross-fade). The near mirrored lights are the lattice's, not the glitter's own dots.
- **Land hides a lamp only if it is nearer than the lamp.** The marched skyline cannot tell: a lamp stands on the land and is
  always under it. `lampSeenFromWater` takes the mirror point on the line to the lamp (or, where that is land, the last water before it: a lamp a kilometre inland is
  seen by the water at the shore and nearer, not by its flat mirror point) and walks 14 DEM samples from
  0.6 of that way, soft from 5 to 25 m + 1.2 % of the way (the DEM's heights go in 35-m steps: New York's shore is a 35-m bank there, and at 10 m it
  hid every lamp behind it); a lamp the frame shows hidden is hidden in the
  water as well (`lampVisible`: the direct sprite's depth test). A line that meets no water gives nothing.
- **A lamp's facet is solved in closed form** (`facetLamp`; photo mode: `mirrorEmit`'s lamp branch). `facet()`'s iteration starts
  from the eye's line to the light, which a light lower than the eye fails at once, and multiplies its error by (eye height / lamp
  height) a step: from 60 m or 1 km over New York nothing was drawn, while Lausanne's hillside lamps worked. The slope a turns the
  flat mirror into a quadratic for the hit's distance; cross slope and curvature follow. Its flux goes by the bent path's length.
- **Few enough to draw**: a light under effectFlare 1.2 (mag ~0.5) enters the list with a chance that goes with its light and
  carries the drawn share for the rest, by its own number, so the same ones show every frame. Then up to 24 images a light,
  no more than leave each a magnitude over the faintest drawn (at least 2), seeded by the light's world cell. No height blend.
- **At sea the eye stands over the drawn waves** (`water_points.comp`, as `sat_sky.frag`'s seaLift: 0.8 of the highest crest + 1 m), the lamps
  as far below it as they are: from the shore at 0 m the images were laid out for an eye 2 m over a flat sea. With the standing images only (`ocean_lamps_stand`).
- **Seen from above, ripples.** In calm water's own slopes (rms ~0.01) a low lamp's light turns to the eye close to the lamp, on
  the land by it. A lamp's facets have an rms slope of at least 0.5 x the sine of the view's depression, at most 0.1 (a 3 m/s
  breeze's): little changes near the horizon, and from above the streaks reach out from the shore. A choice for the look: the water's shading keeps its calm.
- **A lamp inland is mirrored by the steeper slopes only.** `lampSeenFromWater` also returns the shore (the last water before the lamp,
  a share of the way) and about how much of the waves mirrors the lamp nearer than that; the list's draw goes by the light times that
  share, and the images are drawn from those slopes alone (the normal's tail, `tailN` / `invTailN`) and weighted by it. Drawn from
  all slopes, New York from 1 km was a few faint dots: nearly every image fell on the land.
- **They fade from 300 m over the water to nothing at 1 km** (`kLampFade`; photo mode the same, `kLampFadeLoM / HiM`). At New York and Lausanne the
  streaks read as such up to 300 m and thin out by 450; from 1 km the images lie scattered over the whole water, few to a lamp, like stars
  on black, and as smudges in an exposure. The town's lights need more images there than a point each allows: a shaded sheen would have to carry them.
- **Cost** (1920x1009, night, 3 interleaved pairs of 90 frames, points off -> on): the glare pass +0.21 ms at Lausanne and +0.30 at New York
  from 60 m, +0.17 at Queenstown; the whole frame within its noise (0.3 ms). Low has no land reflections and none of this.
- **Sheltered sea is calm at night** (`terrain.glsl seaShelter`, `shelterBreeze`): sea-level water whose mean shore distance over
  ~30 km is on the land side (New York 0.38-0.42, San Francisco 0.45, Milford 0.44, against 0.56 at Nice and 0.71 at Big Sur;
  a straight coast 0.5) and that is under 4-14 km offshore keeps 0.08 of the wave amplitude at night, all of it by day or in a storm.
  With the open sea's waves a harbour's lights were lone faint dots.
- **A lake's level is the drawn one, `terrainFrame.z`** (`scene_depth.comp` `lakeLevelAtEye`, once a frame: 0 the sea, else the lake at
  or nearest the eye). The map's level byte comes from the coarse DEM: Geneva 635 m there against 372 m of streamed ground, Tahoe
  2,647 against 1,897. With the map's level every light round a lake stood under its mirror and none was drawn. `water_points.comp`
  takes it for water whose level byte is within 2.5 steps of the eye's lake (`waterLevel`), the map's level for any other lake.
- Water the 5-km map does not have cannot mirror: Victoria Harbour and the Bosphorus are land there.

### Land mirrored in water (2026-12-22) — `water_land.comp`, `sat_sky.frag` waterLandAt, `SatelliteSimWaterLand.cpp`

"Land reflections" (`clouds.ocean_land_reflection`, slider id 631, 0-1, on; 0 on Low). A compute pass over the scene
depth's half-resolution grid, water texels only, beside the clouds' shading (`recordLand` in `recordCloudsV2`; before the
march, `lut_far` in the cloud pass timers, with `clouds_v2.pass_overlap` 0 or no staged march).

- **What a texel stores is the skyline, not a picture of the reflection**: `a` = the elevation angle of the land's skyline
  as that water point sees it in the azimuth the flat water mirrors there (-1 no land, 0 no water), `rgb` = the land's light
  toward the water at the mirrored ray's hit (at the skyline where the ray passes over it). `sat_sky.frag` compares each full-resolution
  pixel's own wave facet with the skyline angle. The angle varies slowly over the water while the ray's elevation is exact per
  pixel, so a silhouette on glass is sharp at full resolution, and the waves' vertical smear is a closed form, not a blur:
  facets seen at view elevation th mirror elevation e with weight (e + th) x a Gaussian about the drawn facet's, sd
  sqrt(2 x the slope variance below the drawn waves), integrated below the skyline. The colour is 2 reads across that spread.
- **With streamed elevation (`TD_STREAM`, every desktop and browser build) the march reads the streamed ground**, one clipmap
  lookup at any distance (`landH`): the DEM's special cases below (far steps on the DEM alone, the erosion at the two points)
  are the other build's. Water is where that ground is below 0, or flat where the map has a lake (`tdSurfAt`'s rule); the
  map's shore, up to `kShoreErrM` 2.5 km from the drawn one, only bounds the leaps over water. The land's slope is the
  clipmap's and its colour the streamed pictures' (`giGround`), so the image matches the mountain above it. The city lights'
  own test (`city_sprites.comp` lampSeenFromWater) looks along the same ground.
- **The march is over the drawn height** (DEM + water map + the clipmap's detail octaves) to 60 km: steps of 0.16 of the way
  so far, at most 1.2 km (from ~7 km on, where the DEM alone is read, but not within 3 km of a shore), leaps over water by the shore distance, then 6
  samples refining the skyline and 5 bisecting the hit; the erosion octaves only at those two points. Longer steps (0.28)
  passed over whole ridges, by other samples in every column: the mirrored far skyline fell into blocks. The raw DEM at a shore
  does the same: its texels hold the mountains' height out over the lake, a false skyline that won over the ridge behind it and
  was then thrown out at the drawn height, which left stretches of the far shore without a reflection. Nothing comes from the screen but the water's distance: land off screen or behind a nearer
  ridge is mirrored. It ends early once no land about (`ciHu.w`, `waterLandTopM`: the DEM's own maximum per 43-km block,
  `earthElevMaxCpu`, within the eye's horizon + 60 km, + 15 % and 300 m for the octaves) could rise over the skyline so far, and does not start where such land is over 30 deg off the mirrored ray.
- **Half the texels are shaded** (one of each pair along a row, a checkerboard; the partner where that one has no land), all
  of them marched: the light varies slowly where the skyline must not. The other half store r = -1, which readers skip. The 32
  of a group are handed to its first 32 invocations: left where they are, every wave would still run the shading.
- **The land's light has the sky pass's own terms** (`shadeLand`: material, Sun x relief and cloud shadow, sky, Moon, night sky, city light, the
  air in between). A change to the terrain's shading there has to be made here too. Not in it: reflector beams' light, snow
  and wildfire overlays, clouds between the water and the land.
- **The eye's mirror has none of the night map's light on a town's ground** (its lights stand in the water as points, below; an exposure keeps
  what its points leave): on land that light stands in points with dark between them, and spread evenly it lay on the water as a tan slab.
- **Cost** (Lake Wakatipu, 1920x1009, 4 interleaved pairs of 60 frames, by day): +1.5 ms at 60 m (16.02 -> 17.56), +1.7 at 2 m, +1.6 at 1 km
  (spread 0.1-0.3); at night +1.1 with a spread of 1.4.
- **Water is the drawn water** (`landH`'s mark), not the map's: the coves' noise moves the shore by up to 700 m, and a test
  on the raw shore distance left a band without reflection along every such shore. A texel of land just over the water's edge
  carries the water in front of it, since the sky pass reads four texels round a shoreline pixel.
- **It replaces everything behind it**: the sky, its clouds, the aurora, the Milky Way, and (their own tests) the mirrored
  points of the eye view and of photo mode. An exposure carries the skyline to the CPU in bits 12-17 of a water pixel's
  distance (0-0.8 rad, 63 dithered steps; the distance is then good to 3%), `sceneWater`'s `landE`.
- **No image of its own**: it sits in the far cloud layer's image under the sea's cloud reflection (`wlTexel`, the same in
  the four readers' code), so it cannot run with that layer (from ~600 km); it fades out from 25 to 60 km of eye height and,
  on the water, from 100 to 180 km.
- **Not in SKY_LITE / the probes**: compiled out.

### Satellite ocean-glint gain / floor (2026-09-26) — `sat_sky.frag`, `OceanGlintBuf`

A satellite's mirror flare reaches the water twice: the point sprite/bloom/glare the observer sees
directly, and the specular hit `sat_flare.comp` appends to `OceanGlintBuf` that `sat_sky.frag`
composites onto sea-level hits. Only the first had controls, so "a mild satellite lights up the water"
could only be answered by dimming the satellite itself (all of it shares
`brightnessScale`/`flareGlowGain`). `GpuCloudParams` grew 688 → 704 for two floats, and
`oceanGlintPad0/1` are the load-bearing std140 rounding (C++ packs the pair at 696). The pair first
shipped defaulted to the constants that were hardcoded at the use site (gain 1.0, floor 2.0) so an
unchanged `settings.json` rendered exactly as before; later the same day the defaults were moved to the
tuned values below.

| Field | Ocean tab slider | settings key | Default | Effect |
|-------|------------------|--------------|---------|--------|
| `oceanGlintGain` | "Ocean flare refl" (idx 110) | `ocean_glint_gain` | 0.020175438 | multiplier on the whole glint contribution (0 = none) |
| `oceanGlintMinFlux` | "Flare refl floor" (idx 111) | `ocean_glint_min_flux` | 37.894737 | drop an entry whose `effectFlare` (`.w`) is below this |

The floor is the surgical one: the entry is skipped before any per-pixel work, so faint satellites stop
appearing on the water while a spectacular mirror flare is untouched; the gain scales both alike. They
were written as `if (flux < 2.0) continue;` and a bare contribution term in the sea-level composite
until this change — `sat_flare.comp`'s own write threshold (`OCEAN_GLINT_THRESH`, 1.0) means the list
never carries a lower `effectFlare`, so a floor of 0 is simply "draw everything the list holds".

**Defaults are the author's tuned values** (second half of 2026-09-26): both literals in
`SatelliteSim.h` are float32-exact copies of the pair in `build-win-release/Release/settings.json`
(`0.02017543837428093` / `37.894737243652344`, i.e. the UI's `0.02` / `37.9`), so a first run or the
`SatelliteSimFresh` build reproduces the tuned look rather than the old hardcoded one. The trailing
digits are slider-drag noise, not intent — read them as "~2 % of the original glint term" and "~60 % of
`fIntens`' range". Nothing changes for the tuned file itself (it carries both keys), and nothing in
`applyGraphicsPreset`'s table owns either field, so no preset re-decides them.
`tools/settings_defaults_diff.py <settings.json>` lists every key in a settings file that differs from
the compiled-in defaults — `build-win-release/Release/settings.json` currently differs on ~38 others,
all older tuning or runtime state (camera, window geometry, active tab).

**Latent OOB found on the way:** `hovPhotoMinus/hovPhotoPlus/draggingPhoto` were `[33]` while the
Photometry table's idx range already reached 34 ("Glare near gain" 33 / "Glare near range (km)" 34 —
added after the `[33]` resize and never followed up). An idx-33/34 write therefore landed in the *next*
array's `[0]`: the near-glare rows' hover flags fought the first rows' (`hovPhotoMinus[33]` →
`hovPhotoPlus[0]`) and `draggingPhoto[33]` → `hovCloudMinus[0]`, so their drag lock could grab the wrong
slider. All three are `[35]` now — same class of silent-array bug as the `[33]`→`[46]`→`[112]` cloud
history, and the reason this pair of sliders was slotted at free idx 110/111 rather than beside
"Ocean MW refl" (renumbering a table means renumbering all four shared arrays in lockstep).
`tools/check_cloud_params.py`: 118 fields, identical order.
