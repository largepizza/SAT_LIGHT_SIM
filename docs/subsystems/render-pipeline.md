# Render pipeline: cloud shadows, AP volume, sky TAA, resolution scaling, weak-hardware tiers

The background's temporal AA and upscaling, the aerial-perspective volume, the Potato / SKY_LITE tiers and their size budgets.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/render-pipeline.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Cloud Shadows

Marched **per pixel** inside `cloud_march.comp` (`cloudGroundShadow`), sunward from the terrain hit
point `scene_depth.comp` supplies, and delivered in `cloudTargetB.a` — the channel freed by
deleting `tEnterCombined`. `sat_sky.frag` consumes it as a single `directSun *= cloudB.a`.
Gated on `tScene < kNoSurfaceT`, so sky pixels pay nothing. Knockout bit 256.

This replaced `cloud_shadow.comp`, a fixed 128x128 observer-centred tangent-plane grid, which is
worth understanding because the failure modes were structural rather than tuning:

| | 128² grid | per-pixel |
|---|---|---|
| Resolution | 1250 m/texel uniformly at the 80 km default | screen-space; metres near camera, coarsens with distance |
| From altitude | observer-centred at fixed world extent, so it covered less and less of the visible ground | follows the view ray |
| Range | hard cutoff at `cloudShadowRangeM` (which had already caused a real beam bug, worked around via `blockOpacity`) | none |
| Swimming | needed `computeCloudShadowSnap()` + a residual subtracted by every consumer | nothing to snap — the value is a function of the world point being shaded, not the camera |

Deleted with it: the image/view/sampler/descriptor set/pipeline, `CloudShadowPC`, the snapping
block, two `SatDrawPC` fields, the "Cloud shadow range (m)" slider and its settings key, and the
pass's timestamp bucket. Same 12 steps and the same `3e-3` density→optical-depth constant the grid
used, so brightness is comparable. The march phase is jittered off `noiseTex` because adjacent
half-res texels can map to ground points kilometres apart at grazing angles.

---

## Subsystem: Aerial-perspective volume (2026-10-25, branch perf-frames)

`sat_sky.frag`'s single-scattering atmosphere loop (the N_VIEW loop: Rayleigh + Mie with the Sun's path, the Earth's
shadow, god rays, haze near clouds, the orbital terminator gate, an eclipse, the city glow, green / sodium airglow, the
sky-lit shadowed air) ran for EVERY pixel: ~4.4 ms of the sky pass on the ground, more at dusk. `shaders/sky_ap.comp` now
runs it ONCE PER SCREEN TILE and stores its running sums along the tile's ray; the sky pass reads them at the pixel's
distance. Layout and lookup: `include/sky_ap.glsl`; the shared helpers (optDepth, the Earth's shadow, skyZenithSky,
atmHalfAvg3, airglow noise, cityBrightness) moved unchanged into `include/sky_atmos.glsl`, included by both.
- **Grid** = the god-ray froxels' tiles (320 x 180, `cv2FroxJitter`'s per-frame offset; the sky TAA averages the tent),
  48 slices at a NORMALISED depth: u = (t - tStart) / L, tStart the ray's entry into the atmosphere, L its length to the
  atmosphere's exit or the sea-level sphere, slices log-spaced from BOTH ends (d0 = 200 m, `skyApSlice`). A pixel maps its
  distance through its own ray's tStart and L, so a sky pixel reads the last slice exactly. A log from the start alone
  put the last ~17% of a descending ray (from orbit, from an aircraft: where its dense air is) in one slice and brightened
  every raised surface.
- **Stored per unit of air** (`skyApNorm`: the ray's analytic Rayleigh / Mie column from the eye, `atmosphere.glsl`
  atmColumn): the raw sums grow like the path (1 / cos of the incidence near the limb) and a tile's bilinear blend of that
  convex growth read up to ~9 levels brighter from orbit (0.42 -> 0.08 levels mean once normalised). The airglow columns
  are raw. 12 half floats a cell (accumR, accumM, the shadow light, the city glow, odR, odM, green, sodium), one runtime
  `uvec2` array, x 1e-4: ~63 MB, made the first frame it runs (`ensureSkyAp`; the flash buffer is the placeholder at sky
  binding 33 until then, never read: `cv2.skyAp.x` is 0).
  **Short segments take the column directly** (2026-10-27, issue 20261027_212920 "Water glitter issues when moving",
  0 m over a stormy sea in rain): `atmColumn` is a difference of two Chapman columns to infinity (~35 scale heights each
  along a level ray, r - R good to ~0.5 m in float), so a column of metres was noise of ~1e-3 columns, often 0 (floored
  1e-7); the air in front of rain a few metres off (`tAirFrontM`) read sums / 1e-7 x noise: isolated white pixels over
  the sea, many after every history reset and in motion (blue-noise-patterned: the rain texels' distances). `skyApNorm`
  integrates exp(-h / H) by Simpson along any segment climbing or falling under half a scale height (both sides use it).
  White isolated pixels in the report's path: 4800 / 10704 / 7212 per frame -> 0.
- The atmosphere step scales the Sun's optical columns with one bounded exponential of the height difference.
  An overflowing intermediate in the split exponential can propagate through the accumulated scattering and
  across the aerial-perspective LUT's filtered texels, leaving black patches across the sky and terrain.
- **The pass** (one thread a tile, after the froxel pass in the cloud bucket, march set + set 1, the march's push
  constants): steps follow the slices, cut into sub-steps no longer than the pixel loop's step (100 km / "View samples
  min"); the god rays read the tile's own froxel column (the same ray and offset); the shadowed air's sky light is taken at
  the shadow's mean point UP TO each slice. **Keep its step in step with the N_VIEW loop** — the band below still runs the
  loop (the band's fallback, see "THE LIMB VOLUME" below). ~0.3-0.7 ms (RTX 3070 Ti).
- **The band**: within `clouds_v2.sky_ap_band_deg` (2 deg, at most 12 tiles since 2026-10-28, at least 2.5 tiles) of the horizon / the Earth's limb (and the
  atmosphere's top seen from above it), where the integral changes too fast across a tile, the tile volume cannot be
  used and the pixel reads the LIMB VOLUME (since 2026-11-09; the per-pixel loop runs there only as the fallback: see the
  next bullet). Before that the band ran the loop, and over
  the band's outer part (2.5 tiles out to its edge) the pixel takes BOTH and cross-fades (`apW`). The volume is the MORE
  accurate (finer slices: against a 64-1024-sample loop 0.01-0.34 levels mean where the default loop is 0.6-0.8, ~5 levels
  at dusk near the horizon), so a hard edge was a step of ~1-4 levels. `sky_ap_band_steps` (no UI, 1) multiplies the loop's
  steps in the band: 4 matches the volume but doubled the sky pass from orbit (the band is the whole limb).
- **The band is sized in tiles as drawn at the view's centre** (2026-12-16, issue_20261216_224002 "Sky horizon flicker",
  `skyApBand` in `include/sky_ap.glsl`, mirrored by the limb-dispatch cull in `SatelliteSimCloudsV2.cpp`): a tile's
  height is `2 tan(fovY / 2) / kSkyApY` (the grid is 160 x 90 now), the limb volume alone out to **2.5 tiles** from the
  limb, cross-faded to the tile volume over **one more tile**, the `sky_ap_band_deg` setting above that (cap 6 tiles).
  Why: the tile volume is read at the sky TAA's per-frame sub-tile offset (`cv2FroxJitter`, whose y step 0.671 ~ 2/3
  cycles every ~3 frames), and near the limb its bilinear read across the twilight band's steep, curved profile changes
  with that phase; the TAA at a new-frame weight of 0.42-0.49 keeps ~30-37% of a 3-frame pulse. The old rule sized a tile
  as `fovY / kSkyApY` (the mean; 1.65x too small at the centre of a 120-deg field) and dated from the 320 x 180 grid, so
  at 120 deg from 27.7 km at dawn the band's inner edge was 0.9 real tile (10 px) above the limb and the whole red band
  pulsed at ~10 Hz. Measured there (1920x1009, 16 frames at 10x, sky rows of the band): per-pixel luminance std 1.13 ->
  0.33 levels (the TAA-off, jitter-free floor 0.25), the band's coherent row pulse 1.5 -> 0.1; paused 0.51 -> 0.20;
  band colour within 1% (B -3%); sky pass 3.81 -> 3.77 ms. Knockouts that ruled other causes out: `sky_ap_limb 0` and
  refraction off left it, sky TAA off / `sky_ap 0` removed it. The limb grid's 64 rows span the wider band (~1.2 px a
  row at the centre of a 120-deg field, finer in pixels than a 30-deg field's ~2 px, unchanged below ~60 deg).
- **Off**: above 1000 km of eye altitude (the loop starts at the atmosphere's top and is cheap there; the pass cost more
  than it saved), SKY_LITE / Potato / SKY_ENV / SKY_REFL (no volume), knockout bit 2. **The HQ photo keeps it** (issue_20261104_020521):
  it set `cv2SkyAp` 0 for "the exact loop in every pixel", but the loop at the default 6.5 view samples is the coarser of
  the two. Under the report's sunset storm (822 m) it lit the haze in front of the clouds ~2x as much as a 512-step loop,
  a light blue-grey veil on every cloud of the photo: cloud mean (128,77,65) against the volume's (121,58,41) and the
  512-step loop's (120,56,38) (`harness_runs/hq-ambient-fixq`, debug-view decomposition of `airFront`).
  (The loop's step integral was the cause and is fixed since: see the next bullet.)
  "Aerial perspective volume (0/1)" (`clouds_v2.sky_ap`, slot 337; 0 = the loop everywhere, the A/B), "... horizon band
  (deg)" (slot 338).
- **A step's transmittance is integrated over the step** (2026-11-04, `sky_atmos.glsl` `atmStepAttn`, both the N_VIEW
  loop and `sky_ap.comp`). The loop took the Sun's path and the eye's column at ONE point of a step (its lit middle) for
  the whole step. With the default ~15-km steps the air sits at a step's low end, and toward a low Sun that end is the
  most extinguished, so the step was over-lit, most in the Mie and the blue; the air in front of the clouds (`fPart`, the
  piece of the first step before the split) took the WHOLE step's middle, up to ~10 km above the piece. That, not the
  step count, was the HQ photo's veil (issue_20261104_020521). Now: the Sun's Rayleigh / Mie columns are still taken once
  a step (`sunPathCols` + `atmOzoneTau`, or `optDepth`) and carried to any point by height, column x exp(-(h - hRef)/H);
  the eye's column to a point is the step start's + the exact mean of exp(-h/H); Rayleigh is averaged at 2
  Gauss-Legendre nodes weighted by its density, Mie at the median of its own column (3 nodes). The piece in front of the
  clouds is always integrated (and its multiple scattering takes Psi at the piece's height, not the step's: it was the
  last ~5 levels of blue). A whole step keeps the one-point form where the Sun's exponent changes by < 0.5 over its
  climb (day, high air, the volume's near slices), where the eye's red transmittance to it is < e^-8, and with the eye
  above the atmosphere (`kStepNodes`; from orbit the one-point loop was within ~0.1 level of a 512-step one and the
  nodes cost +0.3-0.5 ms on the limb ring). SKY_LITE keeps the one-point form (its SPIR-V budget: the nodes were +7-12 KB,
  it had ~0.5 KB left).
  Measured (RTX 3070 Ti, 1600x900, the report's replay, `harness_runs/horizon-ap/`, live run
  `harness_live/run_20261104_043848`): loop everywhere (sky_ap 0) cloud mean RGB 154,100,84 -> 146,80,59 against the
  512-step reference 146,80,57 (pixels > 8 levels off the reference 37% -> 0.1%); the default frame (volume + band) moves
  0.27 levels mean (the reference itself 0.31 run to run); from 400 km at dusk 0.08-0.19 levels either way; SKY_LITE
  identical. A Python model of the loop (low Sun, 4-15-km stretches climbing 0-13 km) put the one-point form at
  +10..+87% for a near piece and +14% for a whole climbing step; the nodes are within ~1-4%. Cost (interleaved, 3 reps):
  sky pass +0.1-0.15 ms on the ground (storm at sunset, day; GPU frame +0.05-0.2, inside the rep spread), +0 from
  orbit; `sky_ap` +0.01-0.03 ms; with the loop everywhere (sky_ap 0) the storm's sky pass +0.76 ms (13.35 -> 14.11). The gate at 0.15 instead of 0.5: same image, day sky pass +0.25. Dead ends: 4 nodes
  (Rayleigh GL2 + Mie quartiles) no more accurate in-app and dearer; one loop over (step, piece) to share one copy of
  the call — no faster; the cost is not the node count (a variant with nodes only on the piece still cost ~+0.15 ms
  from orbit: the per-step bookkeeping).
- **The band is capped at 12 tiles** (2026-10-28, issue 20261028_192855: zoomed to a 0.58-deg field on the refracted Sun
  from 96 km, a tile is 0.003 deg and the fixed 2-deg band covered the whole screen: every pixel ran the loop). Unchanged at
  a 30-deg field and wider. That view (1920x1009, interleaved): sky pass 34.6 -> 9.3 ms (FOV 5: 23.8 -> 10.9, FOV 40 10.4 ->
  10.2); against a 64-4096-sample loop the volume is within ~1 level everywhere, where the default loop read the ground just
  under the limb ~15 levels dark. Its clouds (16-24 ms, run to run) cost about the same at a 40-deg field: content (march
  ~10.5, composite 2.7, resolve 1.2, sky_ap 1.2); an LOD pixel floor at narrow fields saved ~2 ms and was not adopted.
- **Measured** (RTX 3070 Ti, 1920x1009, `harness_runs/ap/`): sky pass summed over 17 scenes 191 -> 146 ms (-24%), the GPU
  frame 425 -> 385 ms; `frame_bench.py` wall clock (uncapped, one run a side) stills 834.5 -> 767.4 ms (-8.0%), motion
  paths 1408 -> 1293 ms (-8.2%; ground and air -7..-14%, the eclipse -20..-25%, orbit -1..-11%). Matrix suite on vs off:
  every motion and noise number within 0.01-0.07 levels. Sky TAA pipeline 168 registers both, binary 811 -> 835 KB.
  Validation clean.
- Open: the pass is one thread a tile (57,600 threads, long loops). The band from orbit is the whole limb ring; it reads
  the limb volume now (previous bullet), and keeps the loop's (less accurate) result only where the volume is not
  available (`sky_ap_limb` 0, outside the grid's azimuth range, above 1000 km where the aerial-perspective volume is off).
- **THE LIMB VOLUME** (`clouds_v2.sky_ap_limb` 1; 0 = the per-pixel loop in the band; 2026-11-09, issue_20261109_184851,
  commit 95f82f3; `sky_ap.comp` second layer, `include/sky_ap.glsl`, `sat_sky.frag`). The band round the horizon / the
  Earth's limb, where a 6-px tile volume cannot be interpolated across, ran the sky pass's per-pixel atmosphere loop:
  knockout `atmosphere_loop` 2.4 / 5.7 / 3.3 ms of the sky pass at the report's shots 1 / 3 / 5. Now `sky_ap.comp`
  marches the band's rays on a grid of their own in its second dispatch layer (z = 1): 96 rows uniform in
  sin(elevation) across [limb - band, atmosphere limb + band] (about a pixel apart), 320 columns in azimuth across the
  view's azimuth range (the full circle when the nadir or zenith is inside the frustum's cone), 48 slices as the tiles.
  The frame is computed identically in the bake and the sky pass from the push constants (`skyApLimbFrame`). Band
  pixels read it bilinearly (per unit of their own air column) and cross-fade to the tile volume by `apW` where they
  used to cross-fade from the loop; a pixel outside the grid (azimuth range) falls back to the loop. The limb rays'
  god rays read the Sun transmittance volume directly (no froxel column: a limb ray is no tile's). Buffer: +35 MB
  (320 x 96 x 48 cells x 24 B) after the tiles' arrays; `cv2.skyAp.x` = 2 while it is up. **Measured** (best of 3
  interleaved reps, sky pass ms, before -> after the whole stack): shot 3 10.7 -> 6.8, shot 4 8.4 -> 6.1, shot 5 5.8 ->
  4.3, overcast 850 km 6.6 -> 4.8, overcast 6.5 km 5.7 -> 4.5, terminator 6.5 km 6.2 -> 4.6; switched alone at shot 3:
  3.9 ms. Matrix mean over 54 stills: sky 8.1 -> 6.8 ms. **Image vs the loop:** within the capture floor at 4 of 6
  views; ~0.5-0.9 level brighter air over the sea below the horizon at sunset from 2 m (mean 0.45 vs floor 0.27); at
  shot 3's limb rows 0.75-1.6 levels mean |diff|, unsigned. **SKY_LITE:** its SPIR-V budget had 92 bytes left at the
  baseline; the limb variables are `#ifdef SKY_SUN_SHADOW` and a constant otherwise (+20 bytes). The budget is exhausted
  for practical purposes: the next sky feature in `sat_sky.frag` has to pay for itself in SKY_LITE bytes.
- **The limb's own row: no blend across it** (issue_20261110_180445 "Horizon line artifact", `skyApLimbCoord`). A row
  just below the Earth's limb ends on the sea-level sphere; one just above crosses the whole atmosphere. Their sums per
  unit of air column differ far more than one row's step, so a bilinear read between the two, times the pixel's own
  column, drew a 1-3-px bright line along the horizon at every altitude (one-row luminance spike over its neighbours'
  mean: +63 levels from 111 km, +40 at 11.8 km, +25 at 386 m, +11 / +42 at 15 / 10 m; `sky_ap_limb 0` removed it).
  Now a pixel reads its OWN side's rows only: which side is its own `raySphere` against the sea-level sphere (`tBase.x >
  0`, the test that also sets its slices), a sky pixel extrapolates the first two sky rows over the gap, a ground pixel
  holds the last ground row (extrapolating it read the sea under the horizon ~2 levels dark over 5 rows at 10 m; holding
  the first sky row flat left a 2-px step of ~4 levels from orbit). The limb's sine is `skyApLimbZ` (from the height,
  `obsR - R`, exact in float, as `raySphere` decides): `-sqrt(1 - (R / obsR)^2)` keeps ~3% of its value near the ground,
  half a row at 10 m, and with it the line stayed at 10 m (+53 levels) where the rows were right everywhere else.
  After: the same spikes +4 / +1 / -1 / +4 / -2 (the 15-m figure is sea glitter, the same with the loop); the profile
  across the limb follows the loop's within ~1-2 levels.
- **The sky side of the limb HOLDS its first row** (2026-11-11, issue_20261111_170539 "Line on horizon 2",
  `skyApLimbCoord` returns `fc.z >= 0`). It used to extrapolate the first two sky rows over the gap. From orbit toward
  a low Sun (406 / 357 km, the Sun's glow saturating the limb) the cloud tops at the limb fall in the sky side's last
  pixel row, and that slope carried down to their slices drew a 1-px DARK line, segmented by the grid's columns:
  -160 levels at shot 1's row, -35 / -20 over two rows at shot 2's. `sky_ap_limb 0` removed it, and so did the cloud
  march knocked out; `sparse_block_orbit` had no effect. Holding only behind cloud, weighted by its opacity, left -90 /
  -10 (thin cloud at the edge); holding everywhere leaves none at either shot. The price is a 1-px step of ~+4 levels
  at issue_20261110_180445 shot 1 (111 km; the extrapolation had removed it, base +2 there). Its shot 3, and an orbit
  limb at night, are unchanged. The sky pass is unchanged in cost (shot 1, 3 interleaved reps: sky 6.49 -> 6.38 ms,
  GPU 21.10 +-0.85 -> 21.28 +-0.93). SKY_LITE has no limb volume and its SPIR-V is byte-identical.
- **Orbital grazing-chord slicing, telephoto frustum clamping, and limb-row pinning** (2026-12-01,
  `issue_20261201_202332` shots 3 & 4; `include/sky_ap.glsl`, `sky_ap.comp`, `sat_sky.frag`).
  (1) Orbital rays that miss `R_EARTH` (`obsR > R_ATMOS && tBase.x <= 0.0`, `limbChord`) enter and exit at 100 km vacuum
  while all dense air, elevated horizon terrain, and limb clouds sit near the tangent point `u = 0.5`; the bilateral-log
  slice schedule packed slices at `u = 0` and `u = 1` and left a 700-900 km gap between slices 15 and 16 across `u = 0.5`,
  causing +39% blue (+15..+24 RGB levels) jumps wherever a grazing ray hit terrain or cloud near the tangent point
  (amplifying quarter-res `scene_depth.comp` `seedSky` steps into 5-px horizontal stair-step cliffs along the Andes
  horizon in shot 4 and a sharp mountain-crest band in shot 3). `skyApSlice` / `skyApSliceInvU` now use tangent-centered
  `asinh` spacing (`b = 0.10`) for `limbChord` rays (max blue error 40% -> 0.4%, exact endpoints at `u = 0` and `u = 1`,
  homogeneous across every bilinear quad because `skyApLimbCoord` never blends ground and sky rows).
  (2) `skyApLimbFrame` clamps `[z0, z1]` to the camera frustum's elevation range (+6% margin, >= 3.5 rows) when the pole
  is outside the cone, keeping all 64 limb rows on-screen in narrow telephoto views (0.50 deg FOV: 97 -> ~10 px/row).
  (3) `sky_ap.comp` and `skyApLimbCoord` pin the two rows straddling Earth's limb (`kG = floor(fH)`, `kS = kG + 1`) to
  `limbZ +- eps` (`eps = max(1e-5, abs(limbZ) * 2e-5)`) and remap the two adjacent intervals `[kG - 1, fH]` and
  `[fH, kS + 1]` without extrapolation or cross-limb bleed, removing the +10..+21 level bright limb hairline caused by
  holding a ground row up to 1 full step below `limbZ`.

---

## Subsystem: Sky TAA — temporal anti-aliasing of the background (2026-09-30)

The user asked for terrain anti-aliasing; silhouettes, detail normals, far textures and city glitter all
aliased because the sky pass shades one ray per pixel. With the full sky shader at ANY render scale
(`skyTaaWanted`; Potato and SKY_LITE keep their own paths; below 100% it is also the temporal upscaler,
see the last bullets), `recordPrePass` → `recordSkyTaa`:
1. `sat_sky.frag -DSKY_TAA` (`sat_sky_taa.frag.spv`) renders the background offscreen with a Halton (2,3)
   sub-pixel jitter (`cloud.taaJitter.xy`, applied to the ray via the interpolated direction's screen
   derivatives) into RGBA16F + its unified depth as an R32F colour (no depth attachment).
2. `sky_taa.comp` reprojects the previous RESOLVED frame exactly (camera rotation + the eye's motion at each
   pixel's depth, both from the CPU in double, in this frame's ENU; sky by rotation alone), samples it
   Catmull-Rom, rejects disocclusion against the RANGE of the 2x2 history depths (against one texel it
   rejected every silhouette pixel every frame — no anti-aliasing at all), variance-clips it in YCoCg (the
   3x3 of this frame) and blends (`display.sky_taa_weight` 0.1 still, `_moving` 0.35 past ~4 px of motion).
   Ping-pong histories in GENERAL layout.
3. The result is blitted into the swapchain; the main pass (renderPassLoad) opens with `taa_depth_restore.frag`
   writing the depth back (colour writes off), so stars, planets and satellites draw over it unjittered and
   occluded. Display tab "Temporal AA (terrain, sky, sea)", `display.sky_taa`. Cost +1.1 ms still, +0.8 panning
   (1600x900). The half-res cloud composite rides in it, so cloud edges are averaged on screen too.
- **The swapchain now has TRANSFER_DST usage** (`swapTransferDstSupported`): the renderScale < 1 prepass had
  been blitting into images without it. **The main pass's three variants share ONE dependency list**
  (`mainPassDependencies`): compatibility includes dependencies, and every draw of a load or boot frame was
  invalid against the framebuffers and pipelines made with ctx.renderPass (validation layer, 2026-09-30).
- **Temporal UPSCALING below render scale 100% (2026-10-04):** the TAA path now runs at any render scale (with the
  full sky shader). The sky pass renders into the top-left `skyTaaInExtent()` of its full-size input images
  (dynamic viewport/scissor, so a scale change recreates nothing), jittered over 16 Halton phases in INPUT pixels; the
  resolve (`sky_taa.comp`, output size) builds this frame's estimate at each output pixel as a Gaussian (sigma 0.6
  output px) of the 3x3 input samples at their jittered positions, and scales its blend weight by the nearest
  sample's Gaussian weight (`conf`); the 100% path is the old code unchanged. SkyTaaPC's spare w's carry the jitter
  and the input size. The depth restore reads the RESOLVE's full-res depth (`skyTaaRestoreSet[2]`, one per ping-pong
  side). The sky pass's detail LOD uses the OUTPUT pixel (`CloudParams::skyLodScreenH`, v1's unread maxRenderDistM).
  Cost ~1 ms over the plain stretch (the full-res resolve). The plain low-res blit stays for TAA off / SKY_LITE.
  **In motion the nearest sample's weight is taken under a kernel one INPUT pixel wide** (`confWide`, 2026-10-29): under
  the 0.6-output-px kernel, at 50% (Low) a pixel whose nearest sample landed 1-1.4 px away moved by 0.06-0.25 of the
  moving weight, so the image lagged while moving; still views keep the narrow kernel. `display.sky_taa_debug 5` = the
  old weight (A/B). tstab (profile_log_1004j 37 / 38, 1920x1009): Low walk 1.26 -> 1.14, rise 1.39 -> 1.28, the rest and
  Medium within +-0.03 (`harness_runs/tiers/ts2`). Low stays ~20-30% above Medium on tstab: the 50% scale itself
  (full-res clouds, clouds at the window's size or 67% did not change that; 67% costs Medium's GPU time).
- **Point-like lights under the sky TAA (2026-10-04, user snapshots: far city lights blinking "like z-fighting").**
  Two benchmarks, run on BOTH sides of any change here (docs/HARNESS.md): the still-view flicker set
  (`harness_runs/rscale/bench4.satcmd` + `bench4.py`: Irvine horizon from 330 m, SF Bay from 1.2 km, SoCal from 1805
  km, Dallas from 3.5 km; % of pixels varying > 8 levels; TAA off reads 0%) and the climb set over clouds
  (`harness_runs/trails/r37|r38.satcmd`, tstab `rise` + `boostrise`; profile_log_1004j 37 Pacific cumulus from 2 km, 38
  Edmonton from 4.3 km). Committed state before the day: flicker 2.31 / 0.58 / 1.07 / 0.94, climb 1.60 / 0.85. Now:
  flicker 0.57 / 0.04 / 0.13 / 0.04, climb 1.65 / 0.91 (the moving frames differ from the committed ones only by
  cloud-march sampling grain, ~0.4/255 mean; checked by eye).
  - **The resolve** (`sky_taa.comp`, otherwise as committed): when NOTHING moved this frame — the CPU's exact test:
    the eye moved < 1 cm, the view did not turn, sim time <= ~1.5x; `eyeDelta.w` = 2 — the history is not clipped
    (a light smaller than a pixel is caught by only some jitter phases, and in the others the all-dark 3x3 box clipped
    its accumulated light away) and the flash rule uses the 3x3 mean without its brightest sample (a lone glint on a
    wave facet took its frame raw: white specks on the sea). Non-finite inputs are dropped (`fin`).
  - **The city lights** (`sat_sky.frag`): read at the UNJITTERED pixel only where the view is steeper than ~12
    degrees (`uvTaa0` / `taaDn`, gated on |cos| > 0.2 of the unjittered ray): the night map, the terrain contour, the
    land test and the pattern's point. Glitter points are at least an input pixel wide under the upscale, the
    glitter's presence ramps over a band of the hash, the steep-ground cut fades past a 400-1200 m footprint, `cFoot`
    takes the sphere's slope past ~100-400 m; city sprites are tested at 0.95 of their range (since 2026-10-06 against the unjittered half-res scene depth, below).
  - **Tried and REVERTED, each made rendering less stable** (the user: "over-optimizing the bugfix ... made rendering
    a lot more unstable"; trails climbing over clouds): (1) the unjitter at every view angle — the tangent-plane point
    slides kilometres toward a grazing horizon (Irvine 2.3% -> 4.6%); (2) a PER-PIXEL "still" (reprojection < 0.1 px)
    widening or dropping the clip and raising the flash threshold — climbing, the far clouds move less than that while
    the layer being crossed changes: trails and stair bands (climb 1.60 -> 3.87, and two settles of one view no
    longer agreed); (3) the flash rule against the history's neighbourhood; (4) restoring the 3x3 farthest depth with
    a wider disocclusion tolerance; (5) the disocclusion tolerance widened by the 3x3 depth spread; (6) the
    footprint's |cos| floor 0.2 -> 0.03. Most of these measured well on the still views alone.
  - **2026-10-06 (user: "z-fighting-like flicker at low angles, far away"):** the r35 view's worst pixels alternated
    ~240 / ~37 levels frame to frame on the 16-phase jitter cycle. Two causes, both at crests seen at a low angle (a
    ridge in front of the far city): (a) **city sprites against the restored depth** — it is this frame's JITTERED
    sample, so a light just behind a crest was hidden or drawn whole by turns. City sprites now take depth 0 (points
    write none) and are tested in `sat_point.frag` against the UNJITTERED half-res `sceneDepthImg` at 0.95 of their
    range (`fragManualDepth`), the renderScale < 1 path's test. Dilating the restored depth (3x3 nearest) only moved
    the flicker one pixel over; a grazing-dependent depth margin (up to half the range) changed nothing on r35 and
    worsened the Edmonton boost-climb 0.73 -> 1.11 — both dropped. (b) **the resolve's disocclusion test when STILL**:
    last frame's 2x2 jittered depths need not hold this phase's depth at an edge, so the history was rejected on
    every switch. When nothing moved (`eyeDelta.w` >= 2) the accepted range also takes this frame's 3x3 depths —
    item (5) above, but ONLY when still, so climbing is untouched (p37 1.65 / e38 rise 1.08, boost 0.68). Still
    flicker r35 0.57 -> 0.31% (worst pixel std 103 -> 34), others unchanged; time-averaged image |diff| 0.13/255.
    What is left on r35 is the EMA sawtooth of glitter points caught by one jitter phase in 16.
  - **Storm sea trails need RAIN and a slow eye (2026-10-13, issue 20261012_235712 shot 7):** the trail share
    (sat_sky.frag `gTaaSeaTrail`) is x smoothstep(0.1, 0.4, `gSeaRain`) — the map's rain over that point of the sea,
    the march's own rule, set by `oceanSeaState` — and the resolve fades it over 1-4 px of parallax. On any stormy
    sea, unclipped and held at the still weight "moving or not", the history was whatever stood over the water a
    frame ago: boosting at 22 km/s the clouds were dragged across the sea in stepped copies.
  - **"Still" / "frozen" come from the sim time itself (2026-10-06, `skyTaaPrevSimT`):** frozen (`eyeDelta.w` 3) =
    sim time did not change since the last resolve, still (2) = it moved at most 1.5x the frame step. They read
    `timePaused` and the time scale, but a cinematic holds `timePaused` while it sets sim time every frame (so does
    the harness's `path play`): the sea dropped its clip while the waves moved — grey crest trails (still-view
    pixels past 8 levels 15.6% -> 4.5% at Big Sur in that mode). Tried the same day and dropped: the glitter's
    along-view point size from the true footprint (cos floor 0.03, gCityFootA) — r35 0.31 -> 0.51%, city rise
    2.93 -> 3.10; a half-input-pixel upscale kernel — softer at 50% (detail -32%) for little.
  - **Vertical motion (2026-10-06, user snapshot: Glasgow at night, "smears moving up and down over city
    terrain"):** the resolve's moving weight also ramps with the PARALLAX — the reprojection's offset from where a
    pure rotation would put the pixel — over 0.1 -> 1 px (the total motion keeps its 0.5 -> 4 px ramp, so turns, pans
    and the far ground in a slow drift are unchanged). Climbing, the ground's reprojection is 0.1-0.5 px
    a frame, so the history sat at the still weight and was resampled at a fractional offset every frame — about ten
    frames of resampling blur stacked on the 1-px lights. tstab (Glasgow, 60 m/s, 20 deg down, motion vs settled):
    render scale 75% rise/fall 2.08/2.05 -> 1.67/1.66, 50% 2.74/2.73 -> 2.46/2.43; climb set p37 1.63/1.64 -> 1.55/1.62,
    e38 1.20/0.72 -> 1.04/0.66, Irvine rise 2.88 -> 2.80; still set unchanged. **Measure motion with
    `display.dynamic_resolution false`:** the user's settings have it on, and in a harness run (a GPU shared with other
    apps) it dropped the scale mid-path — the same up path scored 2.3 and 5.4 in two runs. In the app it also drops
    while moving (the moving cloud march costs more), and a lower scale is softer in motion: temporal upscaling only
    recovers its detail when still (sharpness 4.7 settled vs 3.1 moving at 50%).
  Debugging notes: print the worst pixels' value series (lit in 1 of 8 or 16 frames = the jitter; any other period is
  something else) and A/B with the history off (`set display.sky_taa_weight 1`); `Copy-Item` keeps a file's old
  timestamp, so restoring a shader from a backup does NOT rebuild it (touch it) — identical-to-the-digit results
  across a change mean it did not build. The harness is bit-deterministic run to run. `cloud_v2_resolve.comp` writes
  "no cloud" for a non-finite result (user snapshot: black squares at the limb after a fast climb; not reproduced).
  A pass that writes the cloud targets AFTER the resolve is not covered by it: the noctilucent layer's NaN
  (nlc_shell.comp, launches.md "The size sum is in units of 100 nm") reached the sky pass and drew black specks.
- **Presets (2026-10-04, the user):** Medium renders at 67%, Low is Medium's settings at 50% with every effect on
  (aurora, beams, fog, terrain detail); Planetarium was the "everything off" tier (since 2026-12-23 it is Low without the clouds). Measured (RTX 3070 Ti, 1600x900, the
  user's snapshots): Low 12.3 / 13.8 / 9.9 / 7.9 ms, Medium 17.8 / 18.2 / 13.8 / 11.2 (orbit storm, anvils, Dushanbe,
  Dallas night). First runs seed `SatelliteSim::recommendedPresetForDevice` (2026-10-06; static, so the
  startup chooser can call it before init): **Potato** for MoltenVK on a non-Apple GPU (the 2015 MacBook Pro's
  R9 M370X is DISCRETE, 2 GB), **Planetarium** for integrated / CPU / virtual GPUs and discrete ones with
  <= ~2 GB of VRAM, **High** for discrete GPUs with >= 5.5 GiB of device-local memory (2026-10-20: a 6-8 GB card;
  High is the compiled defaults, the author's tuned look), else Medium — logged as `graphics: recommended preset ...`. Crash recovery steps the preset
  down one tier (`crashRecoveryPreset`: full -> Planetarium -> Potato; it always forced Planetarium). A first run's opening that
  ends on Planetarium or Potato shows the light-preset notice (ui.md "The light-preset notice"): no clouds or rocket
  plumes, and Settings > Display > Preset.
- **Automatic render scale (2026-10-04, `updateDynamicResolution`, Display "Automatic render scale", keys
  `display.dynamic_resolution` (off) / `dynamic_target_fps` (60) / `dynamic_min_scale` (0.5)):** keeps the GPU frame
  under 0.9 x 1000 / fps by 5% steps (down as far as a 30% fixed + 70% x scale^2 model says, after 0.75 s; up one step
  when predicted under 85% of the budget, after 1.5 s). The clouds' history is BLITTED across a resize
  (`recreateComputeScaledTargets`), so a step does not restart them. The orbit storm snapshot settled at 55% (13.8 ms).
- **The orbit render scale (2026-11-23, wave 20261122 c30; issues 20261122_190752 / _213304, the first ascent; the
  user's pick of option A in perf.md "The first-ascent views"; `updateOrbitRenderScale`, Display "Lower render scale in
  orbit" + "Orbit render scale", keys `display.orbit_render_scale_on` (true) / `display.orbit_render_scale` (0.8; 1 =
  off too)):** above 30 km of eye altitude (`camEyeAltM`; off again below 25 km, so a hover at the line does not flip
  it) the frame renders at min(`render_scale`, 0.8) and the clouds follow it whatever `clouds_follow_render_scale`
  says; below, exactly the user's scale. `renderScale` stays the user's (the Settings row and settings.json);
  every runtime read takes `renderScaleNow` / `computeFollowsNow`, set once a frame after `updateDynamicResolution`
  and again in `createSkyLowResResources` (a stepper, a preset or the harness moving the scale mid-frame). The
  Settings row reads "Orbit render scale (in use)" while it applies; `state` -> `render.render_scale_now`,
  `orbit_render_scale_active`. With the automatic render scale on, that wins: the orbit scale is its ceiling there
  (capped at once on the crossing, then its usual steps). Off during the HQ photo and on the light tiers (cloud march
  or full sky knocked out: Potato / Planetarium, where the < 100% path's extra pass costs more than it saves).
  The flip recreates the scaled targets the way the stepper does (`rc.scaledTargets`, frames in flight drained first;
  the cloud history is blitted across): one frame of ~80 ms on each crossing at the reports' settings (the
  recreate section 45-51 ms, most of it waiting out the frame in flight; a 10 -> 80 -> 10 km climb at 17 fps, 3 reps:
  frame max 79-83 ms against 38-39 with it off). Measured with the orbit block's new defaults (4 x 4, in motion too,
  clouds.md "THE ORBIT BLOCK"), RTX 3070 Ti, 1920x1009, the user's settings + the shot's, trail played at 17 fps,
  clock 1x, 3 reps interleaved in one app (evidence `qa/waves/20261122/evidence/c30/`, gitignored): settled GPU
  48.6 -> 29.8 ms at 1517 km, 46.0 -> 28.8 at 540 km (cloud bucket 34.4 -> 19.1 / 33.5 -> 19.1, sky pass 10.3 -> 6.6 /
  7.9 -> 5.3); the first 4 s after the trail 49.2 -> 30.3 / 46.2 -> 29.5. A ground view (10 m, paused) is unchanged:
  GPU 32.3-33.8 -> 32.3-32.4 ms, image diff 0.49 / 0.68 levels against an A-vs-A floor of 0.49-0.68.
- **Things that move on their own (2026-10-21, issue 20261021_174219: "crazy trails on all models" with TAA on).** The
  resolve reprojects a static world; meshes (satellites, rockets, pads) and the plume / flame light have no motion
  vectors. `sat_sky.frag -DSKY_TAA` marks them in the colour's alpha (0.875: a mesh pixel, or a composite texel with
  the emissive flag, gathered), the resolve stores their depth NEGATED (`taa_depth_restore.frag` takes abs) so the next
  frame knows where they were, and wherever the 3x3 or the history's 2x2 holds one (`dynNb`) the still view's
  exemptions are off: no unclipped history, no widened depth test. A descending ship from below was a translucent,
  dotted ghost: its history (the sky) passed the widened test and was kept unclipped at the still weight.
  **No mesh marker (2026-12-08):** meshes are composited over the resolved sky (satellites.md, "Deferred 4x MSAA
  pipeline"), so the resolve never sees one; 0.90625 and `meshNb` are gone, the emissive composite's 0.875 stays
  (satellites.md, "Steady while the camera rides with a model").
- **Terrain edge samples (2026-11-23, wave c26):** alpha 0.98-0.995 marks a pixel a terrain silhouette crosses,
  (a - 0.98) / 0.015 = its distance to the silhouette in pixels (terrain.md "Edge coverage"); `edgeBlend` mixes the
  sample toward its world-down neighbour by 1 - that, before the neighbourhood statistics, in both the 100% and the
  upscaling paths. The Moon's range (0.975) narrowed to 0.96-0.978 to make room; its crop at the limb is at the
  reload-to-reload floor (mean 0.12-0.21 levels either way).
- **A sky sample's opaque-cloud depth is taken per texel (2026-11-23, wave c28):** `tCloudOcclude` (the depth a
  sample that hits no surface writes when cloud is opaque in front, alpha 0.8) was the FILTERED alpha of the half-res
  cloud target at the pixel centre. At the horizon a jittered sample that misses the ground sits over texels marched
  to the ground; in a downpour those are opaque at the rain light's mean distance (a few hundred m), so that sample
  wrote a near depth and the main pass depth-tested the rain particles (the near rain's whole veil) away there:
  1-px dark dashes along the far horizon, moving with the jitter, worst in whiteout rain (the sky TAA off: none, its
  pixel centres never miss over ground texels). Knockout: sky samples writing sky depth removed every dash; the
  alpha markers (cloud 0.8, edge 0.98-0.995) made no difference, and the dashes predate the edge samples. Now the
  joint-bilateral's depth-matched texels give the distance at an edge (each texel's gathered alpha, opaque where
  > 1 m; opaque if those hold half the weight, at their weighted distance), and elsewhere the four gathered texels
  the same way (the filtered alpha also mixed +d with the -60000 no-cloud marker into a near "opaque" value at plain
  cloud edges). Madagascar supercell from inside its rain (issue_20261122_154502 shot 1's settings, 2036-11-27
  13:16Z, -18.6623 47.582 agl 60, az 90 el 8): dark pixels (< 90 luma) in a 1920x300 horizon crop 860-1600 ->
  0-19 per frame; the TAA off 0. GPU +0.08 ms at Chamonix (noise; 168 registers either way, +768 B binary), tstab
  at the c26 ridge walk 1.21 -> 1.07, pitch 1.34 -> 1.05, c26's three edge views at the A-vs-A floor. A few 1x2
  specks remain per frame (a sky-depth texel itself opaque at a near distance): not chased.
- **Still-view closest-sample depth convergence (2026-12-06, `issue_20261203_193906`, `sky_taa.comp`,
  `skyTaaHistDepthImg[2]` `VK_FORMAT_R32G32_SFLOAT`).** Under temporal upscaling (`render_scale < 1.0`), writing the
  current jittered input texel's depth directly to `outDepth` flipped silhouette pixels between foreground ridge and
  background valley every frame, strobing hardware-depth-tested points restored by `taa_depth_restore.frag`. The depth
  history now stores `(depth, d2Best)` in `rg32f` (squared distance in output px² from pixel centre to the chosen input
  sample). While still (`eyeDelta.w > 1.5`) and not on dynamic meshes (`dynNb`/`dynC`), moving clouds (`cloudNb`) or
  running sea, `sky_taa.comp` keeps the depth of the sample that landed closest to the output pixel's centre so every
  silhouette converges within one Halton cycle; motion resets `.g` to `1e9` for zero depth lag.
- Run with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` after touching any of this; the harness run's
  `app_stdout.txt` holds the messages. `scripts/sky_taa.satcmd` (set `display.sky_taa` with `true`/`false`).

## Subsystem: Resolution Scaling

On a phone (`src/simulations/SatelliteSimPhonePicture.cpp`, `web/MOBILE.md` "The picture") the temporal resolve writes 65% of the screen
(`skyTaaOutScale_`), the scale goes down to 0.25 and a controller of its own moves it; the sky and the composite are the
`-DSKY_NO_CLOUDS` variants while no clouds are drawn (`skyNc_`).

Settings → Display → "Render scale" (50%-100%, default 100%, top of the tab — a user-facing perf
option, not a debug tool). Only the sky/terrain/ocean/cloud-composite background scales;
satellites, stars, and UI always render at native resolution, no exceptions — the explicit design
goal, given the earlier-session concern about losing tiny satellite point fidelity to a whole-
frame downscale.

**Two paths below 100%** (both run from `SatelliteSim::recordPrePass`, a `Simulation` hook, before the main
render pass opens; the main pass then uses `ctx.renderPassLoad`, which LOADs colour so the prepass's result
survives — same attachment formats, so the same `ctx.framebuffers` stay compatible):
- **Temporal upscaling (the default, sky TAA on with the full sky shader):** the sky pass renders jittered into the
  top-left `skyTaaInExtent()` of the TAA's input images and `sky_taa.comp` resolves to the full output size — see
  "Sky TAA" above. The depth is restored at full resolution from the resolve (`taa_depth_restore.frag`), so
  satellites, stars and planets are depth-tested by hardware exactly as at 100%.
- **Plain upscale (TAA off, or SKY_LITE):** the background renders into a low-res offscreen target and is blitted
  (`vkCmdBlitImage`, linear) into the swapchain. **Depth is not blitted** (depth-format blits are not
  spec-guaranteed, and this path exists for weak hardware), so the point draws test terrain manually against the
  half-res `sceneDepthTex` (`PointDrawPC::manualTerrainTest` = 1).
At exactly 100% with TAA off the prepass does nothing and the code path is the original one.

**Recreating the low-res target drains the frames in flight first.** `destroySkyLowResResources` frees the plain
path's pipeline, render pass, framebuffer and image, which the previous frame (two in flight) may still be drawing
with whenever it rendered TAA-off below 100%. Every runtime recreate (`applyGraphicsPreset`, the Render scale stepper,
recordCompute's size check, the harness `set`, `reloadSkyShaders`, `ensureFullSkyPipelines`) waits for the device
first. `applyGraphicsPreset` and the stepper did not until wave 20261122 c29: TAA off at a scaled preset, then TAA on
plus a preset change in one frame, aborted the app with no message right after "sky pipeline: LITE" (the validation
layer: vkDestroyPipeline / Framebuffer / Image / RenderPass "currently in use by VkCommandBuffer"). To see this class
of bug in a Release run, launch with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` and
`VK_KHRONOS_VALIDATION_LOG_FILENAME=<file>` in the environment (run.py passes it through).

**`gl_FragCoord` gotcha — read this before adding any new `gl_FragCoord`-based lookup to
`sat_sky.frag`.** `gl_FragCoord.xy` is relative to whatever framebuffer the CURRENT draw call
targets, not always the full swapchain — a real bug shipped and was fixed same-session: the cloud
composite sample divided `gl_FragCoord.xy` by `textureSize(cloudTargetA,0)*2.0` (an assumed full-
res constant, since `cloud_march.comp`'s own dispatch is unaffected by `renderScale`), which
silently broke the moment the background could render into a smaller offscreen target — clouds
drifted off-center, fully distorted at 50%. The sky render-target size is now `cloud.skyScreenW`/
`skyScreenH` in the CloudParams UBO (`skyLowResExtent` when the scaled prepass runs — recordPrePass
and recordDraw's Pass 1 are mutually exclusive, so one per-frame value suffices — else
`ctx.swapExtent`); any `[0,1]`-normalized UV in `sat_sky.frag` derived from `gl_FragCoord` divides
by `vec2(cloud.skyScreenW, cloud.skyScreenH)`, never an assumed constant. (A fixed-frequency noise
seed like the terrain-march jitter lookup, `gl_FragCoord.xy * (1.0/128.0)`, is fine as-is — no
total-resolution assumption baked in, not a normalized UV.) The point shaders (`sat_point.frag`/
`star_point.frag`) never render scaled, so they keep a plain `screenSizePx` (= `ctx.swapExtent`) in
`PointDrawPC`.

`screenSizePx` originally lived in `SatDrawPC` (which grew 132→144 for it); it moved to the
CloudParams UBO / `PointDrawPC` in the 128-byte push-constant split. `buildSkyDrawPC(ctx)` /
`buildPointDrawPC(ctx)` fill the two draw push constants; the CloudParams UBO fill in
`recordCompute()` sets `skyScreenW`/`H` from `renderScale`.

See `TERRAIN_PLAN.md` session 29 log for the full design writeup and the bug's root-cause
narrative.

**The half-res compute passes follow it (2026-10-04, "Clouds follow render scale", `display.clouds_follow_render_scale`,
default OFF since 2026-10-20 — on for Low / Medium / Planetarium / Potato, off for High / Ultra, set by
`applyGraphicsPreset`; toggling it, or the render scale, makes the preset Custom):** scene depth (+ its quarter seed), the cloud march targets and clouds v2's screen images are sized by
`computeHalfExtent()` = half of the SCALED extent, recreated by `recreateComputeScaledTargets()` (onResize, and
recordCompute's check before anything is recorded when the extent changes). Every consumer already sized itself from
`imageSize`/`textureSize` or sampled by UV. The march's noise LOD keeps the 100% pixel (`cv2.motion.w` = march pixel /
100% pixel x `fp`): with the coarser footprint the storm cumulus texture filtered away. Measured (RTX 3070 Ti,
1600x900, user snapshots, full-rate march): orbit storm total 32.4 / 20.6 / 11.9 ms at 100 / 75 / 50% (fixed-size
clouds at 50%: 28.0), Dushanbe snow 28.3 / 17.4 / 10.9 (22.6), Arizona anvils 34.0 / 21.8 / 14.0 (28.1). Rain/snow
drops (drawn in the half-res composite) get softer and larger below 100%.

---

## Subsystem: Weak-Hardware Sky Tiers (Potato / SKY_LITE)

`sat_sky.frag` is ~2900 lines. On a **2015 MacBook Pro (AMD Radeon R9 M370X / GCN 1.0, macOS 12,
MoltenVK)** it compiles to one Metal fragment function whose register pressure collapses wavefront
occupancy — measured **~490 ms/frame, the entire frame**. This is not tunable by any quality slider
or `debugDisableMask` bit: those skip *execution*, not compiled *size*, and the constraint is peak
VGPR count + total texture-fetch latency that must be hidden, not instruction count. See
`SKY_OPTIMIZATION_PLAN.md` for the full investigation and `.gputrace` capture workflow
(`tools/make_capture_bundle.sh` — needs full Xcode to read).

Two stand-in fragment shaders, both bound through **`skyBgPipeLayout` / `skyDescSet` unchanged**
(each declares only the bindings it reads) and selected in `recordDraw()` Pass 1 by
`debugDisableMask` bit:

| Tier | Bit | Pipeline | Shader | Notes |
|---|---|---|---|---|
| **Potato** | `262144` | `skyBgMinimalPipeline` | `shaders/sat_sky_minimal.frag` (own file) | since 2026-12-24 a read of a table in the full sky's own colours ("Potato's table", below): the sky, the air in front of the ground, the light on land, sea and a flat cloud deck; day/night textures (the cities are the night map alone: no city-detail textures, terrain.md), waves (one noise read), the Sun, a textured Moon, the full sky's lens flare. No Milky Way / volumetric clouds / aurora. The GCN1 occupancy ceiling is ~31-32 KB of SPIR-V (the Milky Way's `atan2`/`asin` + panorama fetch once broke it). |
| **SKY_LITE** | `524288` | `skyBgLitePipeline` | `sat_sky.frag` **recompiled with `-DSKY_LITE`** → `sat_sky_lite.frag.spv` (2nd `add_custom_command` in CMakeLists) | `#ifdef SKY_LITE` cuts inside the real shader: (2026-10-06) every v1.2 ground feature — the terrain march (`dbgSkipTerrain()` is constant true), close-up materials and terrain debug views, the sea's sky-reflection march (`dbgSkipOceanRefl()` constant true) and shore, the beam ground spots, the whole procedural city (layout, glitter, roads, farms, beaches, roof PV, solar parks: the city light sprites carry the cities at night over a dim glow of the night map (`LITE_CITY_GLOW`), and the tiled DAY detail texture by day; the tiled NIGHT detail texture is not compiled in since 2026-11-22); the satellite meshes ARE composited since 2026-11-21 (issue_20261121_160405; satellites.md "Meshes on Planetarium": no env probes, sharp reflections or pad structures there, `kNoEnvBits`); and since 2026-09: Milky Way block, 64-bin satellite sky-glow loop, the flat cloud layers (`evalCloudLayer` and its loop: `1→0` until 2026-11-22, none since: the preset's coverage is 0), the 3×3 `cloudTargetA/B` rgb blur → single tap, aurora surface glow (`auroraGlowAt` on terrain+ocean), zenith-ambient `N_ZT` 4→2, and the per-atmosphere-step **green/sodium airglow** (two `warpPerlin3` masks/step — the dominant cost) — city-glow upwelling KEPT but only on the first 3 march steps (since 2026-10-21 the bands come back in CLOSED FORM, after the loop, since 2026-11-21 at the full sky's mean level, green + sodium: terrain.md "Airglow in Planetarium"; the column along the ray from the tangent height / zenith angle at the shell, no noise — the night limb's horizon line from orbit, +3 KB of SPIR-V; a ray down onto the Earth keeps its crossing only near the limb, cos Z at the shell 0.18-0.32: the whole night disc read faintly green from orbit). **2 FPS → ~55 FPS** on the target. |

### Potato's table, and the phone's Planetarium drawn from it (2026-12-24)

**The table** (`potato_sky.comp`, `include/potato_sky.glsl` = its layout, `SatelliteSim::recordPotatoTable`): a 64 x 198
RGBA16F picture baked with the full sky's own air (single and multiple scattering, ozone, the city glow, the airglow), its
exposure, white balance and AgX, so a cheap shader only looks colours up. Its `airMarch` is kept in step with `sky_ap.comp`, its
`finish()` with `sat_sky.frag`'s tonemap block. It sits at binding 15 of the sky's set (the city detail map for every other sky). Columns: the azimuth from the Sun. Row blocks: the
sky (display colours, alpha = how much Milky Way it leaves), the air in front of the ground (light and transmittance, linear), the flat sea,
the light on the ground by the LOCAL Sun's height (row 0 all of it, 1 the Sun on the sea's glint, 2 what the other blocks are divided by (below), 3 the Moon and the night,
4 the Sun's own part of row 0, so that a shader with slopes can swap it for its own), the flat cloud deck's light (16 rows under the Sun,
16 under the Moon, by the local height and the angle to it), and header texels (Sun disc, glare, Moon, night light, exposure).
Rows crowd towards the horizon on both sides of it (`potatoVOfAB`). `include/potato_draw.glsl` holds what both readers draw:
the lookups, the sea with its glint, the Sun, the Moon, the flare.
- **The terminator is not the grid's** (2026-12-27; user on a phone: "from high orbit, the atmosphere shader shows blockiness on the terminator line"). The
  air's light in front of the ground (block A) falls by a factor of thousands within the 8 deg of `atmosTermWidth`, and from high up that line crosses a grid of
  azimuth x distance whose texels are 4-5 deg of the Earth: read bilinearly it was a row of saw teeth, one a column, as large as France. What showed it: a grid of
  the texels drawn over the picture (the teeth sit on the columns), the air alone (all of the teeth), the surface alone (none), a cubic read (still there: the
  texels miss the edge), a table 8x finer each way (gone). So A and S are stored over a **shape** in the local Sun's height, and the readers multiply it
  back with their own pixel's (row 2: `airShape` = six heights of a column of air). Only a slowly changing quotient is
  interpolated. The height is that of the air which gives the light, not of the ground: `potatoAirMu` (18 km up on the ray). With ONE height in `airShape` the quotient's blue ran away below the horizon and red and yellow patches stood along the line.
  **Every reader of the blocks needs the factor** (`phone_cloud_march.comp`'s haze too), and a bake and its readers must compute the same height.
  The sky's rows, which are screen colours, hold **roots** (`tabSky`): between the last bright column of the limb and the first dark one a thin blue arc ran on into
  the night, now half as bright. A shape over them as well drew stripes above the horizon from 12 km (linear reads of the shape's own row against its exact value in the bake).
- **It bakes when something moved**, not every frame: `recordPotatoTable` keys every input by the step of it that shows (~0.2% of
  light; the Sun 0.01-0.03 deg). `state` -> `potato_table.bakes` / `.cause` (the key's index that moved most) say how often and why. A new input
  of the bake needs its line in the key, or the table goes stale. A log quantity goes in as its log: the exposure divided by a step
  proportional to itself is a constant, and never triggered a bake (2026-12-25).
- **The airglow** is the full shader's: the green and sodium bands integrated through the air (16 nodes a side, up to `R_ATMOS` and no
  further: the closed form for a whole shell was 1.5-2.9x too bright at 98-101 km and glowed on to 110), the red one from 12 samples, all with
  the real patterns (`airglowPat`, one read a crossing or two samples) in place of one mean level, which was 27% too red in the view to the west. Against
  Planetarium with the Milky Way and the zodiacal light off, 8 directions from 600 km, linear: red 0.98-1.04 at every height. Green 1.00-1.04 up to 86 km, then 0.81
  at 86-90 and 1.17 / 2.3 at 94-98 / 98-101: the bands' sharp top falls between two rows of the table (~10 km apart there) and is blurred by
  ~5 km, a pixel or two at 720p. **Compare with the Milky Way off**: Potato has none, and behind the thin bands it reads as 15-40% missing airglow.
- **The deck** (`deckLight`, Potato only) has `cfSlabLit`'s terms (`cv2_far_lit.glsl`): the droplets' phase with its forward peak, the low orders,
  the diffuse field, the sky from above and below. Plain Lambert light left a brown slab darker than the dusk sky behind it. Its light is that of optical depth 8, a usual
  low cloud's: with 3 (what its opacity hides) the tops were too dark, from orbit under a low Sun and by moonlight most of all.
- **Where the deck is** (`deckCover`): `cv2FarColumn` in short, kept in step **by hand**: the weather cube in its drifted frame, moved by the flow, against
  the meso volume's cells and cluster field, with the far layer's bias and softness; what it hides follows the cloud's own depth, thin at its edges, and
  `cfDensityScale` (thinner under a low Sun and by night). Until 2026-12-25 the deck read the cube at another drift angle, without flow or cells: closed grey
  banks where High was clear, black by night and so not noticed until the deck had moonlight on it. Potato has the low cloud only: no altocumulus, no cirrus.
- **The cells' volume** (binding 8 of `skyDescSet`, `potatoMesoBound`) is made by `updatePotatoDescriptor` when an app that started on a light tier has none
  (`cv2FullDeferred`): **test Potato from a start in Potato** (`run.py --boot-chooser 2`), not only after High. 9.6 MB; its shader is in the first round of
  `web/page/warm.json`.
- **The coast close by**: `sat_sky_minimal.frag` blends the water map's four texels itself near the shore: the sampler's blend has 256 steps between two
  texels of 4.9 km, 19-m teeth along the coast.
- **Land along a coast** (`potatoLand`): the day map's 5-km texels (a phone's 10) hold land and the map's sea blue mixed, so San Francisco
  at 900 m, one or two texels, was as blue as the bay. The sea's part is taken out of the texel by its blue excess, near a shore of the water map only.
- **Cost** (RTX 3070 Ti, 1920x1080, before the table -> with it, two launches each in turn; the sky pass, ms): SF by day 0.61 -> 0.30, dusk 0.54 -> 0.28,
  SF by night 0.54 -> 0.15, orbit 0.44 -> 0.16. The bake is in the frame's total, which fell by 0.1-0.6 ms too.
- **A bake** takes 1.0-1.2 ms from orbit at night, 0.65-0.8 from the ground (RTX 3070 Ti), the same with the airglow's patterns and the deck as
  before them; the noise is read only where it shows (`airglowRed`: every second sample, every fourth on a short path).
- **On a phone** half of the table a frame (sky rows, then the rest; a jump bakes both), and exposure steps of 0.8%.
- **Match with the full sky** (512 views: the Sun from 60 to -18 deg, towards it, across and away, at 0 / 900 / 12,000 m / 500 km, over land, sea, city, desert; clouds
  off; CIE76 dE): the sky's mean 22.2 -> 0.7, the ground's 27.1 -> 6.6. Where it still differs: close to the ground (0 m: 11.7), where Potato
  has the day map's 5-km texels and the full sky has materials, streets and relief; the night glow seen from orbit (one view at 13).

**`sat_sky_phone.frag`** (Planetarium in phone mode only, `SatelliteSim::phoneSkyOn()`): the sky pass of the sky TAA there. No terrain
march: the ground is the terrain raster's distance (`tdRasterT`, only while `tcAxE.w` says it is drawn: from orbit it holds an old
frame), else the smooth Earth's point lifted to the clipmap's height; slopes and coast from the clipmap (`include/terrain_ground.glsl`), colour from
the streamed pictures with the streets' asphalt over them, the light and the air from the table. The table's air is that of
ground at sea level: for high ground its transmittance is raised to the share of the air passed (`airShare`). Cities: the
streets' light, the lamps beside them close up (one read of the near texture), and points on the streets farther out (`cityOf`). The sea's
waves are noise stretched along the crests, two sizes crossfaded, between the drawn pixel's size and the resolved one's (at the drawn size
they were soft blobs); the slopes they show and the glint's own width (0.04, Cox and Munk's ripples) are kept apart: with steep waves over a
narrow glint every cell was in the Sun's image or out of it, white worms on flat blue. Near the eye the glint is x 0.6: the full shader's
stands mostly in sparkles that clip at white. Full shader / before / now, 25%, looking steeply down at it: 0.145 / 0.169 / 0.145, mean dE 6.3 ->
5.3; low Sun from 60 m 13.9 -> 12.2. Not reached: the full shader's sharp crests. The Moon's path is `sat_sky.frag`'s own lobe, no read, on slopes as
steep along the crests as across: with the day's halved ones it leaned 32 px in 100 rows (now 8; the full shader's stands upright).
- WGSL 60 KB against 570 KB for the big one; on a Galaxy S22 at 25% scale 4-10 ms against 80-96 ms.
- **The pixel its levels are for is the RESOLVED picture's** (`skyLodScreenH`, as in `sat_sky.frag`), not the drawn one: at 25% scale the
  resolve gathers a picture 2.6x finer over the jitter's 16 phases, and it can only gather what the texture reads let through. Filtered
  for the drawn pixel a settled view at 25% lost the minor roads; for the output pixel it measures as at 60% (mean gradient, SF by day
  1.34 -> 1.64 against 1.76, by night 18.2 -> 23.6 against 25.9). What would fall between two drawn pixels stays a drawn pixel wide: lamps, points,
  waves (`upS`). Its price while turning (25%, a moving frame against the same pose settled, mean |diff| of 255): SF by day 0.19 -> 0.34, by night
  1.36 -> 2.30, the coasts from orbit 0.07 -> 0.08; the big shader has 0.63 / 3.62 / 0.62 there.
- **Low land is land** (2026-12-25): the sea is the ground BELOW zero, never at it. Past the clipmap's last level `tsGround` is -1 for the
  sea and exactly 0 for all land under the DEM's first 35-m step or under the sea's level (the Central Valley, the Netherlands, Death
  Valley, the Caspian shore); with `<= 0` those were a blue lake by day and black by night from orbit. The water map's water under flat ground counts only
  off the sea's own level (its byte 15): the map has no small islands, and with it alone the Wadden chain was sea.
- **Lamps do not twinkle more than the big shader's** (16 consecutive frames at 2 deg/s, the turn undone, a pixel against the mean of its two
  neighbours in time, levels; this shader / the big one at 25%): SF night 3.5 / 3.6, its worst 1% 24 / 20; the night from orbit 0.9 / 1.4.
- `knockout +phone_city_lamps` (67108864) gives the streets one even light in place of single lamps (`cityOf`): a timing switch, nothing sets it.
- **The grain of the 8-bit screen** (`include/dither.glsl`, 2026-12-25; every machine since 2026-12-28): the draw that puts the resolved picture on the screen
  (`taa_restore_colour.frag`) adds up to half a step of grain. 16-bit colours rounded to 8 with nothing over the steps showed rings in dark
  skies, one step apart (the big shader's sky as much as this one's: no sky shader has a dither; the table's half floats are ~80 times
  finer than the screen's steps there). It must be that draw: before the resolve the history averages the grain away. It depends on the
  pixel alone, so a kept frame and a fresh one have the same. Potato writes 8 bits itself and has it in
  `sat_sky_minimal.frag` (bit 134217728 of the UBO's mask). On a desktop `display.sky_grain` (settings.json only, on) turns both off: the
  resolved picture is then blitted (`skyColourInPass()`). At 100% without the upscaler the full sky writes 8 bits with no grain.
  Measured on PNGs at 25% (never on a video: the encoder smooths it away): stretched 14 times the sky shows a fine 4x4
  texture, which is the grain: 0.23-0.28 of a step rms with it, at most 0.02 without, settled, turning, at a fast clock, after a clock
  jump and while the auto exposure eases. The upscaler's jitter does not show through; taking a flat sky's samples alike there gave
  nothing. At dusk (Sun below about -2 deg) the auto exposure stands still, so a test of the easing needs the Sun up.
  Kept frames (skyHold_) repeat the picture exactly, grain included; what moves in a still view is the fresh frame about every eighth,
  along silhouettes.
- **City lights from orbit are points** (`cityGlint`, 2026-12-25): past ~100-400 m a pixel three quarters of the night map's light stands in points
  on rows of latitude fixed to the Earth; the map's texels alone were flat tan patches.
- **The lens flare of a Sun outside the frame** (`potatoFlare`, Potato too) needs sky at the frame's edge nearest to it, as `sunDiscSeen`
  does it: from orbit at night a Sun behind the limb left red and green ghosts over the ground.
- Rules the S22 needs in it: every texture read with an explicit level (an automatic one after a branch read 0), plain `if` on
  vectors (`flag ? a : b` broke `sky_ap.comp` there), few values alive at once.
- Reference: `SATLIGHTSIM_PHONE_SKY=0` starts with the big shader; `shaders reload sky_taa=shaders/sat_sky_taa_nc_clip.frag.spv`
  switches in a running app, and a file whose name holds `sat_sky_phone` is a variant of the small one. **Compare at a fixed exposure**
  (`set clouds_v2.auto_exposure 0`, `exposure hold`, `set clouds_v2.exposure_ev -2` for a bright day): the automatic one eases for
  seconds after a jump and made equal shaders differ by dE 5-18.

**Keep these tiers protected (2026-10-06).** `sat_sky_lite.frag.spv` had grown 142 KB (v1.1.0) → 567 KB and
the minimal shader had taken on terrain v2's water code, unnoticed, because each new feature was gated by a
RUNTIME knockout or `if (false)` — glslc (no `-O`) still compiles every call, and the driver must allocate
registers for the largest path. The rule: a new feature in `sat_sky.frag` is `#if`'d out of SKY_LITE (not just
gated on a uniform), nothing new goes into `sat_sky_minimal.frag` (what it shows is baked in `potato_sky.comp`), and its CPU work is skipped for those presets.
The build enforces it: `cmake/CheckSpvSize.cmake` runs after both compiles and fails past `SKY_LITE_MAX_BYTES`
(225 KB) / `SKY_MINIMAL_MAX_BYTES` (46 KB) in CMakeLists.txt — ~10% over the trimmed 199 / 41 KB (glslc versions
differ by a few percent). As of 2026-10-21 they are ~212 / ~41 KB (SKY_LITE grew with the UBO's pad/coast blocks and
the closed-form airglow limb): ~13 KB of SKY_LITE headroom left. Raise a budget only with a measurement on the target hardware.
**2026-12-25: the minimal shader is counted without its debug names** (`STRIP`: 44 KB; with them 51). Its code grew 39.3 -> 45.6 KB (stripped) with the deck's
cover (`deckCover`): in effect a raise of 6 KB, measured on an RTX 3070 Ti only (no difference in the sky pass), not on GCN1 or a phone.
**2026-11-21: SKY_LITE is 229,584 B of 230,400** (it stood at 230,364, 36 B under, before the mesh composite went in). The
composite costs +768 B (one `imageLoad` of the mesh distance a pixel, the colour's on a hit, the tests on `meshHit`); it is
paid for by `MARCH_OUT` (sat_sky.frag, at `tHit`'s declaration): the twelve variables only the terrain march writes are
`const` in SKY_LITE, which has no march, so glslang folds every branch on them when it parses. **2026-12-08: 212,312 B**
(the in-sky mesh composite is gone: meshes are the deferred pipeline's on every tier, 18 KB of headroom) (-1,548 B of code that
could never run; glslc runs without `-O`, and a runtime `if (tHit > 0.0)` is kept whole). The full, env, refl and TAA
variants compile to the same bytes as before. The same trick is there for the next feature that needs room: a value
that is fixed in SKY_LITE should be a `const` there, not a variable that happens never to change.
**Planetarium's light is the full sky's (2026-11-21, issue_20261121_160405 shot 4 "our atmosphere shader pre
ozone").** SKY_LITE ran the scattering and the tonemap from before the 2026-10-26 lighting work: `1 - e^-x` (the full
sky: AgX), `optDepth`'s Sun path without ozone, and the zenith sky standing in for the shadowed air (the full sky:
multiple scattering). At the report's twilight (10 km, Sun -3.5 deg) its sky was grey-green over an orange band
where Medium's is blue-violet: the three boxes below read 12-27% / 52-66% / 164-200% off per channel. Medium with
`clouds_v2.tonemap 0` + `sky_multiple_scattering 0` reproduces the old Planetarium frame within ~10% (the knockout
that named the cause). SKY_LITE now takes, in `sat_sky.frag`:
- **AgX** (`include/sky_agx.glsl`, the full sky's `skyAgX` moved to a header unchanged; `clouds_v2.tonemap` 0 still
  gives the old curve on both);
- **the Sun's exact path with ozone** per step (`sunPathCols` + `atmOzoneTau`, in place of `optDepth`), and
  `sunPathTauExact` for the ground's Sun;
- **the air's multiple scattering** per step, `(sigma_R + sigma_M) x Psi` (its own copy of `cv2SkyPsiAt`), for the
  ray and for the air in front of the cloud composite; ALWAYS on there: the stand-in it replaced (the shadowed air's
  sky light, `skyZenithSky`) is compiled out, which is what paid for all of this, so `sky_multiple_scattering` 0 has
  no old path on this tier;
- **the ground's sky light** from the Sun table's sea-level row (`cv2GroundSky`, the full sky's `cv2GroundSkyAt` at
  h = 0: Planetarium's Earth is flat), in place of its 2-step zenith integral, which had no twilight and no ozone.
It keeps its own white balance reference (the full sky's, tried, cost 1.5 KB and moved the day sky 2-5% further from
Medium); the one-point step form and the 4-10 view samples it also kept on 2026-11-21 are gone since 2026-11-22
("Planetarium's twilight", below: `atmStepAttn` for whole steps, 5-10 view samples). **The blocks by offset:** it
declares `cv2.tone` and the two tables as blocks of their own with `layout(offset = ...)` (`CloudsV2Lite`, binding 31,
offset 1776; `CV2FlashLite`, binding 30, offsets 27603248 / 27619632): the whole blocks' declarations cost 10.8 KB of
SPIR-V (names and decorations), these 0.7 KB. `SatelliteSim.h` static_asserts the three offsets. **The Sun table's
bake runs on Planetarium too** (`recordCloudsV2`, before the knockout-32768 return; not on Potato): an app started
on that tier never ran it and the tables would be zeros. Measured (RTX 3070 Ti, 1920x1009, the report's shot 4,
Medium with the clouds, the aurora and the red band knocked out as the reference; mean display colour of three boxes,
largest per-channel difference): horizon band 27% -> 4%, 10 deg up 66% -> 7%, 30 deg up 200% -> 21%. With the airglow
gain 0 on both tiers (the atmosphere alone): 3.8% / 9.9% / 48%, the last in the RED alone (24.7 against 16.7 levels;
green 1%, blue 5%). **That red is the one-point step** (SKY_LITE takes the Sun's transmittance at the middle of a
step's lit part, 4-10 steps a ray): with the full sky's `atmStepAttn` in SKY_LITE it is 19% (and 5% at 10 deg), for
+9.2 KB of SPIR-V and +0.26 ms of sky pass; with more view samples instead, 6/16: 32% (+0.36 ms), 8/24: 21%
(+0.87 ms), 12/48: 19% (+1.95 ms). Neither fitted the tier that day (its budget, the 0.3 ms); the step integral is
in since 2026-11-22, and these percentages were against a reference that read a stale volume ("Planetarium's
twilight", below: 24% before, 1.3% now). The day sky has the
same cause: zenith-ish (Sun 45 deg, out of frame) 48-74% brighter than Medium before, 29-55% now; toward the horizon
4-15% -> 1-5%. The sunset limb from 572 km: 3-41% over the frame -> 1-10% (one night-side cell 11% -> 14%). GPU frame
at the report's shots 2 / 3 / 4, base and new interleaved in one app, 3 reps: 4.23 / 3.79 / 4.39 -> 4.35 / 3.54 /
4.42 ms (run-to-run 0.1-0.4); sky pass 1.15 / 1.38 / 1.40 -> 1.25 / 1.36 / 1.40. **SPIR-V, on the tree with the mesh
composite (229,584 B, above): 226,632 B with this change, 229,140 B with the airglow rewrite on top (terrain.md
"Airglow in Planetarium"): 1,260 B free.** What each piece costs there, for the next change: AgX 2.2 KB, the Psi
lookup 1.7 KB + 0.7 KB of block declarations, the exact Sun path + ozone ~2.9 KB, the airglow rewrite +2.5 KB over
the old block; what paid: `skyZenithSky` and the shadowed-air sums ~5.2 KB, the ground's zenith integral with its
`earthShadowSpan` / `earthShadowLit` / `optDepth` calls ~4.1 KB.
`tools/harness/scripts/low_tiers.satcmd` is the check: Potato / Planetarium / Low at a day, night-city, orbit and
storm view, perf + captures, and run once with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`. First run
(RTX 3070 Ti, 1600x900, GPU frame): Potato 0.8-1.0 ms, Planetarium 1.4-3.0 ms, Low 4.8-6.7 ms (coverage forced
1.6 in its views); no validation errors (3 pre-existing `ShaderOutputNotConsumed` warnings at pipeline creation).
**Planetarium's twilight: the step integral, 5-10 view samples, and what SKY_LITE no longer compiles (2026-11-22,
issue_20261121_160405, the user's decisions on the open items above: "There aren't any clouds in planetarium mode by
design", "appreciable banding near the zenith at twilight. We can raise that up a tad", "we do not need the detail
texture").** Three changes in `sat_sky.frag`, the full, env, refl, TAA and clip variants byte-identical to before:
- **No flat cloud layer in SKY_LITE.** `evalCloudLayer` and its loop are `#ifndef SKY_LITE` (they were the stand-in for
  the knocked-out march, and drew nothing at the preset's coverage 0): **-21,704 B**, the largest single piece the
  tier carried. A hand-raised coverage draws nothing there ("What the light tiers offer").
- **No night city detail texture in SKY_LITE** (`cityNightDetailTex`; terrain.md "Planetarium's night cities"): -388 B.
  **Low-tier procedural nighttime city lights in SKY_LITE (2026-11-30, issue_20261130_213532 shots 4–6):**
  SKY_LITE now compiles the nighttime procedural city lights (`cityLayout` + `cityLightPattern` + `cityLightFar`,
  gated on `twilightFrac < 1.0`, while keeping daytime `cityDayAlbedo` / `cityDayFar` cut and fading
  `cityDayDetailTex` out at night) and retires the old `LITE_CITY_GLOW = 0.04` night-map hack. This eliminates
  blocky 5-km night-map patches from orbit, sudden sprite transitions and yellow smudges at 74 km, and tiled
  detail textures at 3.4 km; SKY_LITE SPIR-V is **205 KB / 225 KB budget** (20 KB headroom) and GPU time on
  RTX 3070 Ti at 1920×1009 is 5.3–6.2 ms (160–188 FPS).
  The day texture and the mask it shares stay (cutting them too: -7,804 B more, and a city by day is the day map's
  flat texels).
- **The full sky's step integral for whole steps** (`atmStepAttn`, nodes 1: three nodes where the Sun's transmittance
  changes over a step, inside the atmosphere only, as on the full tiers): +10,040 B. The piece in front of the
  clouds keeps the step's own (`pieceK = aFK`: no volumetric clouds there). `skyMsOn` is a constant in SKY_LITE, so
  the `optDepth` branch of the shared code folds away.
**SPIR-V: 229,140 -> 207,436 -> 207,048 -> 217,088 -> 217,536 B (the ground glow) of 230,400: 12,864 B free.** The
driver's fragment program (`shaders reload sky_lite=`, `lite:` in `sky_stats`; before the ground glow): 167 -> 162
registers, 165,760 -> 159,744 B.
`applyGraphicsPreset`: `viewSamplesMin` 4 -> 5 (max 10 as before; a named preset is re-derived at load, so existing
Planetarium installs take it).
**Measured (RTX 3070 Ti, 1920x1009, the report's shot 4: 10 km, Sun -3.5 deg; airglow gain 0 on both tiers; mean
display colour of the three boxes, largest per-channel difference from Medium):** horizon band 3.5% -> 4.5% (blue
81.0 -> 80.2 against 83.9: 0.8 of a level the wrong way), 10 deg up 7.8% -> 2.5%, **30 deg up 23.8% -> 1.3%** (red
24.9 -> 20.2 against 20.1). **The reference matters:** "Medium with the clouds, the aurora and the red band knocked
out" still READS the clouds' Sun transmittance volume (`stvOn` does not test `cloudsV2Off()`, so `cv2.stvH.z` stays 1
at a Sun above -5.7 deg) while knockout 32768 stops FILLING it: knocked out before the volume was ever filled at that
place the frame is nearly black (horizon band 35 / 46 / 66 against 170 / 126 / 84), and a volume left from another
place shadows part of the sky. The 2026-11-21 figures (48%, and 19% with the integral) were against such a frame
(red 16.7 at 30 deg). The reference here adds `clouds_v2.sun_volume 0` (the sky then reads no volume) and is the same
whether the knockout comes at once or after six seconds of Medium (`qa/waves/20261122/evidence/c10/medi_ref.satcmd`).
Open, full tiers: the knocked-out state itself (with the cloud march knocked out in the Performance tab, the sky
within ~6 deg of sunrise or sunset is shadowed by whatever the volume last held, wherever the eye has moved since).
**The rings round the zenith** (the step count is a whole number that follows the ray's length: 4 looking up, +1 per
25 km of path, and each change of it is a step in brightness; `zenith_profile.py`: the largest step between adjacent
rows of a 40-px-wide column through the zenith, 8-bit levels, camera at 89.9 deg with a 110-deg field): from 10 km
3.26 -> 1.25 levels, from the ground 4.18 -> 1.04, the ground view 45 deg up 4.18 -> 1.03, 12 deg up 2.26 -> 0.99
(Medium, 6-96 samples: 0.69 from 10 km). By part: the integral alone at 4-10 samples 1.95 / 0.98 (10 km / ground),
5-10 samples alone without it 1.67 / 1.70, 6-14 with it 0.85 / 0.82. 5 is the smallest minimum that halves both.
**Cost** (the sky pass, the four SPVs interleaved in one app, 3 reps: 37293e99 -> the two cuts -> + the integral ->
+ 5 samples): shot 2 (572 km, night limb) 1.18 -> 1.12 -> 1.14 -> 1.20 ms, shot 3 (132 m, dusk) 1.29 -> 1.20 -> 1.67 ->
1.75, shot 4 1.33 -> 1.27 -> 1.56 -> 1.64, 500 km by night 1.22 -> 1.14 -> 1.18 -> 1.24, the ground by night 1.14 ->
1.07 -> 1.23 -> 1.28; the GPU frame +0.08 / +0.46 / +0.34 / +0.07 / +0.13 ms. The cuts give 0.06-0.09 ms back
everywhere; the integral costs where the Sun is low and the eye inside the air (its three nodes run on most steps at
twilight), nothing from orbit or with the Sun high. At the twilight launch cell (launches.md "No plumes on Planetarium
or Potato") the sky pass is 1.19 -> 1.58 ms and the frame's GPU 13.29 -> 4.38 ms (3.9 with the cuts alone).
**Measured and not taken:** a lower maximum gives the twilight cost back (launch cell sky 1.57 -> 1.42 at 5-8, 1.33
at 5-7; shot 4 1.64 -> 1.47 / 1.37) with FEWER rings (the ground's zenith 1.04 -> 0.29 at 5-7: the count stops
changing sooner) and the three boxes within 4.3 / 3.5 / 7.7% (5-8) and 4.8 / 5.2 / 3.7% (5-7); but from orbit the
loop is one-point by design (`obsR < R_ATMOS` gates the nodes) and the limb's long chords take the maximum, and the
day sky was not measured at it. A two-node integral for SKY_LITE (both species density-weighted at the Rayleigh
nodes): -0.04..-0.07 ms only. `harness_runs/c10_sky_cost` (the worktree's), `qa/waves/20261122/evidence/c10/`.

**Planetarium on the 2015 MacBook: 5-6 view samples (2026-11-27, v1.2.1).** On the R9 M370X over MoltenVK (1600x900,
GPU timers off: they split Metal encoders and add 5-15 ms there, so wall time from `hitches`, 3 reps interleaved in
one app; scripts `benchmarks/skylite_ab/`) Planetarium's frame is ~60 ms and the atmosphere loop over half of it
(knockout 2: 60.4 -> 28.2 ms). Where it goes, SKY_LITE variants by `shaders reload sky_lite=` (night / sunset / day
from the ground, medians): `atmStepAttn` off -10 / -7 / -2 ms, the multiple scattering's `cv2SkyPsiAt` off
-4 / -3 / -4 ms, both -15 / -12 / -7 ms, ozone ~0. Neither is taken: without the integral the sunset sky goes paler
with a ring arc high up (6-11 levels mean over the frame, the redness this section fixed), without the multiple
scattering the whole sky is 16-20 levels darker and duller by day. **The maximum is: 10 -> 6.** Ground: 60.6 -> 51.8 ms
at night (16.5 -> 19.3 FPS), the zenith at sunset within 4 levels (no pixel past 8), west at 10 deg ~1 level mean.
From 400 km the limb's chords: 48 -> 44.5 ms by day, 49.4 -> 45.9 at the twilight limb (2.4 levels mean, 4.6% of
pixels past 8, a broad shift in the haze, no rings), the day limb's blue line a touch fainter (0.38% past 8).
4-6 saves ~1 ms more and is the minimum the user raised to 5 for the zenith rings: kept at 5. This is the "lower
maximum" measured and not taken above, on a machine where it is 15% of the frame rather than 0.15 ms.
To boot an A/B there: the app seeds Potato on that GPU, which defers the full sky pipelines, and `shaders reload
sky_lite=` then fails; `preset Low; wait 120` first builds them.

**The CPU side of the tiers (2026-10-06).** Knockout 32768 (both tiers set it) switches off ALL of clouds v2
host-side: `recordCloudsV2` records only the weather evolution (the flat decks read the cube) — no march,
resolve, far layer (`cloudFarBlend()` is 0), lightning pass or tiles, and none of their barriers (each restarts
the encoder on MoltenVK); bolts, rain particles, thunder, the rain ambience and the Sun's cloud transmittance key on
`cloudsV2LightningActive()` / `cv2LightningRanThisFrame`, and `cloud_march.comp` ignores the stale resolved
images. Potato also skips `cloud_march.comp` itself (the minimal sky never reads its targets) after clearing them
once to "no cloud" for the point passes (`cloudMarchTargetsClear`). Knockout 1024 (Potato) clears the depth images
to `kNoSurfaceT` once when it is switched on (they kept the last frame) and, outside Potato, fills
`terrainFrameBuf` from the CPU ground for its GPU readers (city sprites, far layer, lightning).

262144 wins if both bits are set. The always-on `Log::line` breadcrumb in `recordDraw` reports
`MINIMAL` / `LITE (SKY_LITE)` / `FULL sat_sky.frag` on any change (into `satlight_log.txt`) — this
is also the instrument for `potato-mode-intermittent-slow-start` (see memory).

**Preset wiring** (`applyGraphicsPreset`, `SatelliteSimUI.cpp`): **Potato** sets `kBitMinimalSky`
plus every compute-side knockout; **Planetarium** is Low without the clouds since 2026-12-23 (its own section below; until then
`kBitLiteSky` + `kBitCloudMarch | kBitCirrusMarch` + `viewSamplesMin/Max 5/10`). Low and up keep the full
shader unchanged. `GraphicsPreset::Potato` is enum value 6 (appended after `Custom` to preserve
persisted int indices); `kGraphicsPresetNames` and the preset-row UI list it first.

`skyLowResPipeline` (renderScale < 1.0 prepass) is **not** given a lite/minimal variant: Potato forces
`renderScale = 1.0`, and Planetarium draws the full shader.

### Planetarium is Low without the clouds (2026-12-23)

The user: "it may just be worth it to have the streamed terrain in Planetarium, where the jump to low just adds the
clouds. Potato can stay potato". Until then Planetarium was SKY_LITE (above): a flat Earth with the day map on it.

- **The preset is Low's row** (`applyGraphicsPreset`) at Low's 50% render scale with the sky TAA, the terrain raster, the streamed
  ground and streets, the aurora, the beams, the sea and the env probes of Low, plus four knockouts: `kBitCloudMarch | kBitCirrusMarch`
  (`cloudlessOn()`), `kBitCloudShadow` and `kBitBeamBlock`, and `clouds.coverage` 0. What Low switches off (the land
  mirrored in water, terrain ambient occlusion...) is off here too. `isLow` in that function covers both.
- **Not drawn, by that pair of bits**: the volumetric clouds and the flat layers that stand in for them (`cloudsNotDrawn()`), weather and
  lightning, launch plumes (`launchPlumesDrawn()`: the user's call of 2026-11-22, and with plumes a frame's CPU is 4.5 ms in
  place of 0.6) and wildfire smoke. A Custom preset with the same two bits is the same mode, also to the startup chooser.
- **The haze volume runs without the clouds**: `recordSkyAp` is called from `recordCloudsV2`'s early return, and the stencil sky
  tiles, which need it, work as on Low. The beam sites' light volume is a cloud pass and stays off (`bvOn`).
- **The clouds' pipelines and noise volumes are not made on a start without clouds** (`cloudsDeferred`; `ensureCloudsV2Full`
  makes them when a mode with clouds is picked: 144 ms from a warm driver cache).
- **SKY_LITE remains** for the photo scene's cheap background, for a Custom preset that has its bit (524288), and nowhere else.
- **Cost** (RTX 3070 Ti, 1600x900, one live app, 3 interleaved reps, spread under 0.05 ms but for Low's orbit; GPU ms a frame), each
  view timed once its streamed elevation, imagery and streets were all there (`state` -> `terrain_clip.stream`, `missing` 0: the
  imagery server answers a burst with refusals, the app then pauses up to a minute, and `wait settle` does not wait that long):

| view | SKY_LITE (before) | Planetarium | Low |
|---|---|---|---|
| Alps, day | 2.37 | 3.23 | 4.78 |
| Los Angeles, night | 3.18 | 3.58 | 6.22 |
| orbit 420 km, day | 2.34 | 2.95 | 7.02 |
| a lake at dusk | 3.74 | 3.87 | 6.28 |
| New York, day | 2.85 | 3.07 | 4.67 |

  The CPU's part of a frame is unchanged (0.4-0.9 ms; Low 2.2-5.8). The oldest machines pay more than that: on the 2015 MacBook
  Pro above the full sky shader does not fit the GPU's registers, whatever is knocked out. It is seeded to Potato
  (`seedGraphicsPresetFromDevice`), and an integrated GPU that is too slow is stepped down by the opening's benchmark
  (over 33 ms) or the startup safety net (over 250 ms). A saved Planetarium preset becomes the new one at the next start.

**What the light tiers offer (2026-10-29, workstream C).** Every Watch / Go on Planetarium and Potato was walked
(`harness_runs/tiers/vis1`); what lands on nothing is disabled with its reason as the tooltip, through
`SatelliteSim::tierNeedReason(needs)` (`kNeedClouds` = the volumetric clouds, `kNeedAurora` = knockout 32,
`kNeedEclipse` = not the Potato sky):
- **Weather** (`weatherUnavailable()` = `cloudsV2Off()`): the HUD button is dimmed, the window shows only a notice and
  runs nothing (no radar, no storm search), the Settings Weather tab's label is dimmed with a notice on top.
- **Bookmarks** (`defaultBookmarkNeeds(id)`, by the shipped ids so seeded copies are gated too): Beam-lit Snow,
  Rainbow, Typhoon need clouds; Solar Storm needs the aurora (since 2026-12-23 only Potato lacks it); on Potato the Great Australian
  Eclipse and the Blood Moon (sat_sky_minimal.frag draws neither the Moon over the Sun nor the Earth's shadow on it).
  Harness `bookmark go` fails with the same reason.
- **Sky events**: solar and lunar eclipse Watches on Potato (`skyKindNeeds`; `skyEventWatch` refuses too); a
  geomagnetic storm's Watch (`sky::kCme` with `a == 0`, the cards and the space-weather tab's storm rows) and "Watch the
  aurora" need the aurora.
- **The Sun's Fury is offered on every tier (2026-11-21, issue_20261121_160405: "Planetarium mode disables suns
  fury"; this reverses the 2026-10-29 line "the Sun's Fury card's Watch: the storm night is the aurora").** Its Watch
  (the Sky events card, the storm row, the default bookmark, harness `skyevents watch cme` / `bookmark go`) needs
  nothing of the tier (`skyEventNeeds`: `kCme` with `a == 1`; `defaultBookmarkNeeds`). The gate was the only thing a
  light tier switched off about the storm, and it read as the storm itself being off: **the tiers gate drawing, never
  the simulation** (kessler.md "Nor is it a graphics setting": the same prebake, fingerprints and counts on
  Planetarium, Potato and Medium, no restart on a preset switch; the event windows have no tier branch and the Sun's
  Fury's opens on Planetarium as the running clock crosses the arrival). What the
  storm night shows there (Monument Valley, 3.5 h after the arrival: 12,848 satellites dead, the first 5 collisions,
  164 fragments): the satellites and the dead ones' tumbling flashes, collision flashes, debris and re-entry
  fireballs as points on both light tiers, the dust Gaussians on Planetarium; not the aurora (`harness_runs/
  c05_after_planetarium`, `qa/waves/20261121/evidence/c05/fury_night_*`).
- **Potato draws the point sources again**: its recordCompute branch now runs `kesslerFillDust` (the CPU fill of
  kFireBuf: rockets, re-entry fireballs, meteor heads, comet heads, Moon-base glints, the supernova). It skipped it
  with cloud_march.comp, so those Watches showed an empty sky and Betelgeuse went dark at its supernova. The Gaussians
  it also lists (plumes, streaks, dust) are not drawn on Potato; launch plume parcels are not built there.
- **No launch plumes on Planetarium either (2026-11-22, issue_20261121_160405; launches.md "No plumes on Planetarium
  or Potato").** A launch on Planetarium is the rocket's point, its 3D model, its flame and its engine light: no
  exhaust trail, staging cloud, jellyfish, vent spiral or launch-made noctilucent cloud is built or drawn
  (`launchPlumesDrawn()`), and Settings > Launches says so. The Missions window's pinned twilight-launch Watch (the
  "jellyfish": 300 s after lift-off, framed on the sunlit exhaust) is disabled there with its reason
  (`TipTierNeedPlumes`; harness `missions launch twilight` fails with it), and a twilight launch among the next five
  is watched at lift-off like any other. The Sun's Fury's dust stays on Planetarium: at the report's shot 6 (day 57 of the cascade from 1024 km, 547
  dust Gaussians in the list) it is 1.17 ms of GPU (the composite's bucket 1.29 against 0.12 ms with `kessler.dust_gain`
  0, interleaved, 3 reps) and ~1.0 ms of main-thread CPU, and on the storm night (3.5 h after the arrival, no dust
  cloud in view yet) nothing; the plumes it is compared with were 9.6 ms near a launch.
- **No clouds on Planetarium at all (2026-11-22).** SKY_LITE no longer compiles the flat cloud layer (below), and the full
  shader's two flat layers are off while `cloudsNotDrawn()` (2026-12-23), so a Planetarium user who raises "Cirrus coverage" (`clouds.coverage`; the preset sets 0) or any other cloud setting by
  hand gets no cloud: the capture with `clouds.coverage` 1 and `clouds_v2.coverage` 1.6 is byte-identical to the one
  at 0. The Settings Clouds tab says so on Planetarium, like the Weather tab: its label is dimmed and a note sits on
  top (`NoteCloudsTabOff`, `SatelliteSim::cloudsNotDrawn()`; the rows still edit the settings). Not on Potato, whose
  own shader keeps its flat deck (`sat_sky_minimal.frag`, `flatClouds`: unchanged).
- Everything else draws: comets (tails included), conjunctions, occultations, Moon glints, meteors (heads),
  launches (points; + models and flames on Planetarium), re-entries, the twilight launch, Starmind; Planetarium draws
  both eclipses. The validation layer is clean on both tiers through all of them.

**Preset benchmark** (2026-10-29, Planetarium still SKY_LITE; RTX 3070 Ti, uncapped, one app alone on the GPU; `harness_runs/tiers/bench2`, script
generator in the workstream-C report). GPU ms at 1600x900 / 1920x1009:

| view | Potato | Planetarium | Low | Medium | High | Ultra |
|---|---|---|---|---|---|---|
| day, Alps 50 m | 1.1 / 1.1 | 1.9 / 2.1 | 8.5 / 10.0 | 11.8 / 15.0 | 19.6 / 24.2 | 21.4 / 26.4 |
| LA night 2 km | 0.9 / 1.3 | 2.1 / 2.8 | 6.4 / 7.9 | 8.7 / 11.2 | 14.6 / 19.3 | 15.9 / 21.5 |
| orbit 420 km | 1.3 / 1.6 | 2.5 / 2.9 | 6.2 / 7.4 | 11.1 / 14.8 | 20.2 / 26.7 | 24.0 / 30.6 |
| storm (issue 20261023_230322) | 1.6 / 1.7 | 2.5 / 2.9 | 11.3 / 12.4 | 15.5 / 18.5 | 22.1 / 26.7 | 30.7 / 32.9 |
| launch Watch | 1.6 / 1.8 | 4.1 / 5.3 | 8.6 / 9.6 | 10.4 / 12.2 | 15.8 / 19.5 | 18.3 / 23.3 |
| 1 h/s, Shanghai 1 km | 2.4 / 2.6 | 3.6 / 4.2 | 7.3 / 8.4 | 11.5 / 13.9 | 23.7 / 28.8 | 26.4 / 32.8 |
| Great Comet Watch | 2.0 / 2.4 | 2.9 / 3.6 | 8.9 / 10.1 | 11.6 / 13.7 | 16.6 / 20.0 | 18.3 / 21.8 |
| 2037 eclipse Watch | 1.0 / 1.1 | 2.1 / 2.6 | 3.6 / 4.1 | 4.4 / 5.5 | 6.7 / 8.4 | 6.8 / 8.6 |
| supernova Watch | 1.0 / 1.2 | 2.2 / 2.6 | 3.6 / 4.1 | 4.7 / 6.0 | 7.9 / 10.1 | 8.1 / 10.4 |

The main-thread CPU (summed buckets) is 0.5-2 ms everywhere but 1 h/s (~4 ms Potato, ~6-7 ms the rest: Kessler,
launches, storms). Potato's frame is mostly fixed cost; Planetarium is 2-5 ms; Low is ~0.6-0.75x Medium.

### The sky without cloud code, and Lite: a phone's Full on the desktop (2026-12-28)

**Planetarium's sky is its own pipeline** (`skyNoClouds()` = `cloudlessOn()` and, off phones, `display.sky_cloudless`,
default on): `sat_sky.frag`, the haze volume and the march built with `SKY_NO_CLOUDS`, what the phone has always used
(web/MOBILE.md "The picture"). The knockout bits skip the clouds' work, but the code stayed in the shader and cost its
registers. `ensurePhoneSky` builds both sets on demand and `skyNc_` says which one the frame has.
In a browser on a computer Planetarium keeps the full sky's shaders (`kOwnCloudlessSky`): the second set took 36 s to compile.
- Same picture as the old way within the noise of two equal runs (six views); GPU time of the frame -3 to -15 %.
- The haze volume's columns are a RUNTIME number under `SKY_NO_CLOUDS` (`cv2.ciHu2.x` = `skyApCols()`: 80 on phones, 160 on
  the desktop), so one SPIR-V serves both. Writer and reader take it from the same block.
- The march has no beam loop under `SKY_NO_CLOUDS`: the Reflect Orbital beams are drawn as quads (`recordPhoneBeams`) whenever
  `skyNc_`. The quads count the air only up to the beam; the loop dimmed it by the air to the END of the view ray, so
  a beam faded before it reached the ground. They reach the ground now. Seen from INSIDE a beam the loop leaves a dark band along
  the horizon (35.38 N 120.05 W, 2040-12-08T02:30Z); Low and up still draw the loop and have it. With the beams off the two skies agree
  within the noise there.

**`liteMode` (`display.lite`)** turns the rest of a phone's set on without phone mode. Ask the right question:
- `phone::active()`: is this a phone (its interface, memory limits, watchdogs, short dispatches)?
- `phoneSet()` = `phone::active() || liteMode`: does the picture come from the phone's set (small sky, stand-in clouds,
  storms, plumes, beams)? Off phones `setLite(on)` sets the four switches `phoneProtoClouds / Plumes / Beams / Weather`.
- `skySmallNow_`: this frame draws the sky in the small target the phone's composite reads (`phoneSkyOn()`).

**Only where ground is streamed** (`kHasLite` = `SAT_TERRAIN_STREAM`): without the stream `sat_sky_phone.frag -DTD_CLIPMAP` has no ground to
read, and with `sat_sky.frag` in its place the clouds have no target (seen 2026-12-31: blue sky under Low's overcast). Linux and macOS go
from Planetarium to Low; `tx()` swaps the five texts that send a person to Lite.

**The preset Lite** (`GraphicsPreset::Lite`, appended as 7: the saved numbers of the others stay) sits between Planetarium
and Low: Planetarium's row of values plus `setLite(true)`. It is what the first-run benchmark and `recommendedFullPreset` give a
weak machine that asks for full graphics. `bootModeOf` counts it as Full, though its mask holds the cloud knockouts, and
its launch builds no volumetric cloud pipelines (`cloudsDeferred`).
- GPU ms, Lite / Low, RTX 3070 Ti, 1600x900: ground 1.11 / 5.34, 9 km 1.20 / 4.85, among clouds at 11 km 1.61 / 5.63, 400 km
  3.10 / 5.94 (over clouds 3.47 / 7.29), a launch at twilight 2.61 / 8.71. Not measured on a weak card.
- Known differences from Low: smoother ground close up, the stand-in clouds' softer edges, a storm's shadow on the ground much weaker
  (5 S 67 W under a multicell: Low's ground is dark, Lite's sunlit). No fog, no radar, no storm bookmarks (`tierNeedReason`).
- **The way back is the part that breaks.** The stand-in borrows bindings of the desktop's clouds (the noise volume) and the
  weather cube. Leaving it must bind `cv2ShapeActiveView()` again and forget the cube's stamp (`cv2WxHash = 0`), or Low
  and High have an empty sky afterwards. Check with the same view before and after a visit:
  `preset Low; capture a; preset Lite; wait 600; preset Low; capture b`.

### All-platform changes that came out of this pass (land on `main`, not tier-gated)

- **Sun corona bridge** (`sat_sky.frag` "Sun disc + atmospheric corona"): three stacked
  `pow(cosA, 1800/320/55)` lobes peaking at ~disc brightness, added between the hard disc and the
  `×0.12` wide `corona` Gaussian. Without it the disc dropped straight to the dim corona at its
  edge — a hard brightness step that read post-tonemap as a dark ring / "cutout." Same shape as
  `sat_sky_minimal.frag`'s Potato corona so the tiers match.
- **Moon `squish` dead code removed**: the disabled (`squish = 0`) atmospheric-refraction block
  still ran an `asin` + (below 15° elevation) two `tan` + `radians` to feed the identity
  `dir.z * (1.0 + 0.0)`. Gone; ray/disc intersection uses `dir` directly.
- **Cloud-shadow blur 5×5 → 3×3** (`kShadowBlurSpread = 1.7` keeps the ~radius-2 footprint;
  centre tap reuses the already-sampled `cloudBCenter.a`): −17 texture samples on every ground-hit
  pixel, the largest sample-count cut in the file. If ocean graininess returns, strengthen
  `cloudGroundShadow`'s dither in `cloud_march.comp` rather than widening this back out.
- **Push constants trimmed to the 128-byte `maxPushConstantsSize` floor** (2026-09-07). The same
  old AMD integrated parts that need Potato/Planetarium also report exactly the Vulkan-guaranteed
  minimum `maxPushConstantsSize` of 128, and `SatDrawPC` (176) / `CloudMarchPC` (148) both blew
  past it — the app could not create those pipeline layouts at all. `SatDrawPC` split into a
  128-byte sky core + a new 128-byte `PointDrawPC` for the point pipelines; `CloudMarchPC` trimmed
  to 128. Every per-frame-uniform tail field (`debugDisableMask`, `screenSizePx`,
  `skyGlareVisibility`, the `beam*` scalars, `mwSuppressEased`, `showBeamDebugRays`,
  `cloudShadowRangeM`) moved into the CloudParams frame UBO — see the **SatDrawPC** / **PointDrawPC**
  entries under "Subsystem: GPU Orbital Pipeline → Push constants" and the "Push-constant relief"
  block in `GpuCloudParams`. **Consequence for future work:** `SatOrbitPC` and `SatFlarePC` are
  already at exactly 128 — any new push-constant field on any of these structs must go in a UBO,
  not the push constant. Prefer the CloudParams UBO where the consumer already binds it.

---
