# Photo mode: the telescope / camera sensor

A second, **scene-referred** output beside the eye view: a float32 target in photoelectrons, built by an exposure
on a chosen instrument. Phase 1 (the spine) is in the tree; the plan is `.plans/PHOTO_MODE_PLAN.md` (untracked).

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Do not read this file whole:
`python tools/outline.py docs/subsystems/photo-mode.md` lists its sections with line numbers.

## Subsystem: Photo mode (2026-12-11, `SatelliteSimPhoto.h` + `SatelliteSimPhoto*.cpp`, `src/photo/Instrument.*`)

### What it is

- **Nothing in it passes through the eye's path**: no `pointPsf`, no `daySuppression` / `moonSuppression`, no
  `satGainMag`, no exposure mix, no tonemap. The target holds **electrons per pixel per band**; only the
  viewfinder (`sensor_view.frag`) and `sensor png` are display-referred.
- **It costs nothing until used.** `SatelliteSim::photo_` (`PhotoState`, defined in `SatelliteSimPhoto.h`) is
  made by the first `sensor` harness command (`PhotoState::ensure`); its GPU objects by the first `sensor use` / `expose`. The three
  hooks are `recordPhoto` (in `recordCompute`, after `recordSatStats`), `recordPhotoView` (the last draw of
  `recordDraw`, under the UI) and `destroyPhoto`.
- **There is no Settings UI yet**: the harness command `sensor` (also typed in the console) is the whole
  interface. `python tools/harness/hdoc.py sensor`.
- The old star trails (`trail_fade.comp`, `trailAccumImg`) are untouched and independent.

### Files and the four seams (`SatelliteSimPhoto.h`)

- **Layout.** `SatelliteSimPhoto.h` is internal: `PhotoState`, the GPU structs and constants (namespace
  `satphoto`) and the seams; only the photo .cpp files and code that drives photo mode include it
  (`SatelliteSim.h` forward-declares `PhotoState`, a private name). `SatelliteSimPhoto.cpp`: instrument table,
  target size, tracking (`basisAt` / `pixelOf`), the drivers (`begin`, `recordPhoto`), levels, state, PSF refresh,
  frame delivery, the control methods. `SatelliteSimPhotoSources.cpp`: `addBatch`, the providers, `emit` /
  `pushInst`, the satellite dispatch and collect, the sky grid. `SatelliteSimPhotoDraw.cpp`: GPU objects, the
  splat / background / compute-accumulate passes, the viewfinder, `readTarget`. `SatelliteSimPhotoHarness.cpp`:
  the `sensor` command. `SatelliteSimPhotoSky.cpp`: the deep stars, the fill, the deep-sky objects, the limiting
  magnitude, the image layers, `sensor sky`.
- **The registries are free functions in `satphoto`** (process-wide, one `PhotoState` per app) because code
  outside `SatelliteSim` cannot name `PhotoState`. Each seam's default is the phase-1 behaviour.
- **Pixel convention** (instances, truth lists, `sensor stats`): continuous target pixels, (0, 0) = the top-left
  corner of the top-left pixel, +x right, +y down, pixel centres at +0.5; rasters are row 0 at the top. FITS
  pixel = (x + 0.5, height - y + 0.5). At roll 0 with equatorial tracking north is up and RA increases to the
  left (image right = west: `basisAt` takes x = z cross north); roll is the position angle of image-up, north
  through east (the same as `photo::WcsParams::rollDeg`).
- **Source providers** (`satphoto::SourceProvider`, `registerSourceProvider`): per batch of sub-step boundaries
  `addBatch(sim, SourceBatch &)` adds light on the CPU: `addPoint(dirEci, rate[3])` (field + horizon cull,
  extinction, one splat or one swept segment per sub-step), `addSegment` (pixels, electrons), `addImage` (a
  planar float32 raster in electrons per second over a rectangle of the target). The batch carries the boundary
  times and axes, the instrument and `rate(vmag, bv, band)`, the field's radius, and `limitRate` (0 today).
  `recordBatch` / `collect` / `pending` are the GPU route (the satellites). The built-in four are stars, planets,
  test sources, satellites, always first and in that order (then `sky`, "Sky content" below): the instance queue's order is unchanged, which is
  what keeps the float32 sums identical. `truthSources` lists a provider's fixed sources for the frame's truth.
- **A smooth image is an image layer on the GPU** (`PhotoState::layerCreate` / `layerAdd`, "Image layers" below):
  `addImage` uploads the raster and the next draw adds it x the batch's time into the target, so the viewfinder,
  stats, dump, png and the frame hook all have it. Nothing is allocated until a provider adds one.
- **PSF** (`satphoto::PsfModel`, `psfModel()`): `PhotoState::refreshPsf()` (target resize, `sensor set`, `begin`)
  configures the model in use and caches `sigmaPx` and `psfReachPx` (the cull margin of `pushInst`, 4 sigma + 2
  for `GaussianPsf`). `kernels()` (a `photo::PsfResult`) and `wideFluxThreshold()` are the later tiers, null /
  infinite today. Providers never see the model.
- **Frame complete** (`satphoto::frameHooks()`, `ExposureFrame`): `recordPhoto` sets `framePending` when an
  exposure finishes; `PhotoState::deliverFrame` (from `finishExposure`: the harness `sensor expose` on done, a UI
  from its update code, never inside command recording) reads the target back and calls each hook once with the
  planar electrons, the instrument, plate scale, the boresight's pixel, the pointing at start / mid / end (RA,
  Dec, position angle), exposure, start time, tracking as run, the satellite streaks (brightest first) and the
  fixed sources inside the target to `truthStarLimitMagV`. With no hook nothing is read back.
- **Control**: every setting and action of `sensor` is a `PhotoState` method (`ensure`, `useInstrument`,
  `setMode` / `setBin` / `setWindow` + `applyTarget`, `pointAtRaDec` / `pointAtAzAlt` / `pointAtSat`, `setRoll`,
  `setTracking` / `setTrackSat`, `setExposure` / `setSubStep` / `setSeeing`, `setAccumCompute`, `addTestStar`,
  `startExposure`, `finishExposure`, `setView` / `viewOff`, `clearExposure`, `stretchAuto` / `setStretch` /
  `setBeta`); the plain toggles are fields (`wantStars`, `wantSky`, `extinction`, ...). `harnessSensor` parses
  and calls them; the read-outs (`state`, `sats`, `stats`, `dump`, `png`) stay in the command.
- Refactor proof (2026-12-12): `sensor_gate.py` and `--accum compute` print the same digits in every row as
  before the split, and every `.spv` is byte-identical.

### Units (`src/photo/Instrument.h`)

- A point source of magnitude m in band b gives `Z_b 10^(-0.4 m) A_eff tau QE_b` electrons per second
  (`Instrument::pointElectronsPerSec`). `Z_b` is the band's magnitude-0 photon flux above the atmosphere,
  photons/s/m^2: `1.51e7 x F_nu[Jy] x dlambda/lambda`, Bessell (1979) as tabulated (checked 2026-12-11 against
  the Case Western ASTR 620 and CfA Ay145 tables): B 4260 Jy x 0.22, V 3640 x 0.16 = 8.79e9, R 3080 x 0.23,
  I 2550 x 0.19. `g`, `r` are AB (3631 Jy x 0.29 / 0.22). `G` (a colour camera's green) is taken as V. `L`
  (clear, 400-700 nm) is 3.15e10, an estimate from the B / V / R values. Do not mix in another calibration's set.
- A surface brightness B mag/arcsec^2 gives the same with m = B, times the pixel's solid angle in arcsec^2
  (`skyElectronsPerPxSec`).
- `A_eff = pi/4 D^2 (1 - obstruction^2)`, or `pi/4 D_eff^2` when the table gives `effective_aperture_mm` (Rubin).
- The worked check, which is the gate's first case: 8-inch f/10 SCT (203.2 mm, 31 % obstruction,
  A_eff 0.02931 m^2), 3.76 um pixels (0.3817 arcsec/px), tau 0.8, QE 0.8, V. A V = 10 star: 16498 e-/s. A
  21.8 mag/arcsec^2 sky: 0.045795 e-/px/s.
- **Band magnitudes from V and B-V** (`bandMagFromV`): B = V + (B-V); R = V - 0.58 (B-V); I = V - 1.08 (B-V);
  g, r by Jester et al. (2005); G and L = V. A satellite reflects a solar spectrum: the same relations at
  B-V = 0.65 (no Rayleigh reddening yet: the extinction is grey). The sky background has the same magnitude in
  every band (no sky colour until phase 2).
- A satellite's magnitude is the app's convention on its **physical** flare: `V = 6 - 2.5 log10(flare / 0.008)`,
  flare = the reflectance model's flux x the atmosphere's extinction, exactly what the `-DSAT_STATS` pass bins.

### The instrument table (`data/instruments.json`)

- Seven presets: `landscape`, `widefield`, `smartscope`, `sct8`, `research1m`, `decam`, `rubin`. Each entry's
  `verified` string says what was checked against the maker's or project's pages and what is a representative
  value. Changed from the plan's from-memory numbers: DECam's focal plane is f/3.0 (11.77 m: 15 um per
  0.263 arcsec; f/2.7 is the bare prime focus); Rubin's effective aperture is 6.49 m (the current key-numbers
  page; 6.423 m on the older one); the IMX571's 50 ke- full well is the original ASI2600 (the 2025 revision
  lists 73 ke-).
- It reaches the exe both ways: the POST_BUILD copy and the `sat_sync_runtime_sources` list (CMakeLists.txt),
  and `cmake/PackageRelease.cmake` ships it. A missing or malformed file leaves the built-in `sct8` only
  (`sensor list` carries a `note`).
- `sensor`, `noise` and `mount` fields beyond the geometry and QE (read noise, dark current, full well, gain,
  bit depth, Bayer) are loaded and unused in phase 1: the noise model and the FITS header read them later.

### The target

- `VK_FORMAT_R32G32B32A32_SFLOAT`, one band in R (mono) or three in R, G, B. **Never a half-float**: a dark sky is
  ~5e-2 e-/px/s and an exposure sums thousands of sub-steps. Additive blending on that format is optional in
  Vulkan and checked at run time (`checkFormat`; the log line `photo: R32G32B32A32_SFLOAT additive blend ...`).
- **Without blending the exposure accumulates in compute** (`sensor_accum.comp`, `PhotoState::gpuCompute`): the
  target is a storage image (no render pass, no framebuffer, no splat / background pipelines), the CPU bins the
  frame's instances into 32-px tiles (`binTiles`: a capsule test per tile, at most 2^21 references a frame, the
  rest wait), and one dispatch gathers per pixel the same swept PSF and the same two-triangle background
  interpolation, then `imageLoad` + `imageStore`. One invocation owns one pixel, so nothing races. Staging is
  slotted host memory copied into device-local buffers by the frame's own commands.
  `sensor set accum=compute` takes this path on a device that can blend (it rebuilds the GPU side): that is how
  it is tested, `sensor_gate.py --accum compute`. With neither feature `sensor` refuses with a message.
- At most 4096 on the long side. `mode=window` is a crop at native scale (offset `dx`, `dy` in native pixels);
  `mode=binned` is the whole sensor at the smallest binning that fits. A 4096 x 4096 target is 256 MB of GPU
  memory, and `sensor stats / dump / png` map a host copy of the same size until the next exposure or `sensor off`.
- The projection is gnomonic about the boresight: `x = cx + f xi`, `y = cy - f eta`, f = focal length / pixel.
  It has nothing to do with the camera's FOV clamp (`kMinFovDeg`).

### Points and streaks (`sensor_splat.vert` / `.frag`)

- **One primitive**: a Gaussian swept along the segment from a source's sensor position at the start of a
  sub-step to its position at the end, an instanced quad (32 bytes: both ends, electrons per band, sigma).
  A stationary source is the zero-length case.
- **Flux-conserving by construction.** The segment is n point stamps 1.25 sigma_eff apart, each the Gaussian
  integrated exactly over the pixel's square (a product of erf differences). A stamp's pixel sums telescope,
  so each deposits its whole share at any sigma, including a star far smaller than a pixel. The stamp count
  only sets the ripple along the streak (2 exp(-2 pi^2 / 1.25^2) = 7e-6). The fragment loops only over the
  stamps within 4 sigma + 1.5 px of itself (about 20 at most).
- **Sigma** (`Instrument::psfSigmaPx`): seeing (FWHM / 2.355, `sensor set seeing=`, default 2 arcsec),
  diffraction as the Airy core's Gaussian fit (0.42 lambda / D; the first null is 1.22 lambda / D) and the
  lens blur (`blur_fwhm_um`), in quadrature. The pixel is not in it: the splat integrates over the pixel.
- **Stars, planets, test sources: on the CPU in double.** RA/Dec -> ECI unit vector -> tangent-plane
  coordinates on the sensor's axes at each sub-step boundary. The catalogue's RA/Dec are float32 degrees
  (0.08 arcsec at RA 360). No refraction, no aberration, no terrain: a source under the geometric horizon is
  dropped. Extinction is `atmExtinctionMag` (the satellites' model) at the batch's mid-time.
- A source that moves under 0.05 px over a batch of sub-steps is one splat carrying the whole batch's time.
- Planets are point sources at `planetApparentMagnitude` (B-V 0.85 for all): a disc is phase 2's job.

### Satellites (`sat_orbit.comp -DSAT_STATS -DSAT_SENSOR` -> `sat_orbit_sensor.comp.spv`)

- A fourth compile of `sat_orbit.comp`. It reuses the orbit set (set 0) read-only, as the stats pass does, and
  its own set 1: the stats params array (16 slots), `SensorParams[16]` (the sensor's axes in ECI, the cull
  cone, the faintest flare kept) and an output buffer (16 counters + 16 x 65536 records of 32 bytes:
  33.5 MB on the device and one host readback copy per frame in flight, made by the first exposure).
- **One dispatch per sub-step boundary** (slot = `pc.padMask0`, as the stats sweeps): every lit satellite
  inside the cull cone appends `{satIdx, xi, eta, physical flare, omega, range, constellation, sin el}`.
  The CPU reads the buffer back two frames later, sorts each slot by satellite and pairs a satellite at
  boundary j with itself at j + 1 into one segment carrying the mean of the two flares x the sub-step.
  Both ends come from the orbit math at their own times; the sub-step is 0.5 s by default.
- The cull cone is the field plus what 2 deg/s crosses in a sub-step, so a streak entering mid-step has both ends.
  A satellite lit at one boundary only (entering the shadow) loses that half step.
- Past 65536 satellites in the cone at one boundary the rest are dropped, uncounted in the image and counted in
  `sensor sats` -> `overflow`. The 14 mm `landscape` preset in twilight over Tucson has ~37k lit satellites in its
  57-degree cone per boundary (a cap of 32768 dropped 326k records over a 30 s exposure; 65536 drops none).
- The direction is float32 in the shader (the orbit pipeline's own precision). Against the CPU's double orbit
  (`satOrbitStateAt`, which steers `track=sat`) the tracked satellite sits ~2 px off the centre on the 8-inch SCT
  (0.75 arcsec, ~2.6 m at 718 km): a streak's absolute place is good to that, its length and flux are not affected.
- `omega` is the stats pass's `v_perp / range` against the stars, so a streak's length is `omega x T` under
  **equatorial** tracking (under fixed tracking the sidereal rate adds vectorially).
- The **truth list** (`sensor sats`): per satellite the entry / exit pixel and time (clipped to the target),
  the expected electrons inside it, the mean magnitude, rate and range.

### Sky background (`sensor_bg.vert` / `.frag`)

- `starSkyLum(bearing, mu)` (linear `10^(-0.4 B)`) on a 33 x 21 grid over the target, at the batch's mid-time,
  times `skyElectronsPerPxSec(0)` x the batch's seconds x cos^3 of the field angle (a flat sensor's pixel
  subtends less sky off-axis), drawn additively as interpolated triangles. Below the horizon the horizon's
  value is used. `sensor set sky=<mag>` replaces the model with a set brightness.
- `starSkyLum` reads this frame's `starSky_` terms: a stepped exposure's sky is the sky at its start.
- The analytic sum at the target's centre is kept (`background_expected_e`).

### Sky content (`SatelliteSimPhotoSky.cpp`: deep stars, fill, deep-sky objects, the limit; 2026-12-12)

- **What an exposure draws beyond planets and satellites**: the deep star tiles (`assets/stars/deep/star_tiles_g12.bin`,
  Gaia G < 12 with the HYG stars at the bright end), the statistical stars below them (`star_counts.bin`, to G 21) and
  the deep-sky objects of `dso_catalog.json`, all through one provider (`PhotoState::SkySource`, name `sky`, after the
  built-in four). `sensor set stars=0` (`wantStars`) turns all of it off; `wantDeepStars` / `wantFill` / `wantDso`
  (`sensor sky deep= fill= dso=`) one by one.
- **Loaded by the first exposure that wants stars** (`Sky::load`), never at start-up: the tiles' two tables (1.3 MB),
  the fill's counts and colours (7.3 MB), the object catalogue (95 to 104 ms in all, about 74 of them the JSON). Tile
  records are read from the file per query. A missing file is named in `sensor state` -> `sky.note` and that part is
  skipped: without the tiles the stars are the HYG catalogue of the eye view (the built-in provider, `stars_from`
  says so), without the counts they stop at G 12. `sensor sky reload [dir=]` opens the files again (another folder,
  or the fallback on purpose).
- **Who owns which star.** The tile file holds every star of the HYG catalogue's range (HYG rows to V 7, Gaia rows
  below), so while the tiles are open the built-in HYG provider draws nothing and lists nothing
  (`PhotoState::deepOwnsStars`, set per exposure). The tiles hold G < 12 and the fill G >= 12; a deep-sky object's
  generated stars brighter than the tier's limit are not drawn (`notBrighterThanV` = 12: the catalogue has them).
  The gate proves it three ways: the drawn list equals `SkyTool field` star for star, it holds no more pairs within
  2 arcsec than the files do, and an isolated star's aperture holds one star's electrons.
- **The fill is thinned where a globular is drawn.** Gaia's counts for a tile holding a globular cluster include the
  cluster's own stars, and the fill would scatter them over the whole tile (level 6, 0.84 square degrees) while the
  object model draws the cluster again: on M13 with the 1 m, 11,783 fill stars carrying 19 % of the cluster's
  light. So for each tile a drawn globular touches, a (tile, half-magnitude bin) holding more than 1.3 x the
  median of the ring of tiles 1 to 3 degrees outside the cluster + 3 keeps only its first `median` fill stars (a
  fill star is a pure function of its index, so the kept ones are the same every time): `sky.exposure.fill_thinned`
  / `fill_thinned_tiles`; M13's field keeps 1,250 of them. The real tier (G < 12) is left alone: those are real
  stars at their real places, and the model skips its own stars above that limit. Open clusters are not thinned:
  their members are a small part of a tile's count, and on the Milky Way's ridge the ring's median is below the
  tile's own field count (the test thinned 651 tiles of a `landscape` frame when it included them). A globular
  against the bulge has the same bias, smaller than the double count it removes.
- **Epoch.** Positions are asked for at `2000 + t0 / (365.25 x 86400)` (the sim's date as a Julian epoch): the tile
  reader moves each star by its proper motion in double. Fill stars and deep-sky objects do not move.
- **The limit** (`PhotoState::skyBegin`, per exposure). A source is skipped when its electrons over the exposure are
  under `limitFraction` (0.1, `sensor sky frac=`) x the 1-sigma noise inside its own footprint: footprint =
  `4 pi (sigma^2 + 1/12)` pixels (the noise-equivalent area of the Gaussian on the pixel grid), noise per pixel =
  (sky at the boresight + dark) x T + read noise^2, from the instrument and the sky in use. That rate is
  `sourceLimitRate` (`SourceBatch::limitRate`, band 0; the built-in providers ignore it). With three bands a star is
  kept when any band passes.
- **The cut actually applied** is the brightest of three (`sky.limit.cut_by`): `noise` (above); `catalogue` (the fill
  ends at G 21, the tiles at G 12 without it); `count` (the list may hold `skyStarCap` stars, 2,000,000: Gaia's own
  counts over the field's tiles say what a limit asks for, and the cut steps brighter by half magnitudes until it
  fits). The tile query is in Gaia G, so the noise limit is turned into the G that holds every star above it in some
  band whatever its colour (`g_noise_limit`), and each star is then tested on its own rate.
- **Where the simulator runs out of stars before the instrument does**: every telescope preset. The 0.1-sigma rule
  asks for stars 4.25 mag below the 5-sigma limit, and the 5-sigma limit itself passes G 21 for the 1 m and for
  Rubin (table below): there the frame is complete to G 21 only and the light of the fainter stars is missing (no
  unresolved-starlight layer). The two camera presets are cut by the count instead, in rich fields.
- **Drawn once.** A source whose pixel at the exposure's start, middle and end agrees within 0.05 px (the threshold
  `emit` uses within a batch) is static on the sensor: in a stepped exposure it is ONE splat carrying rate x T, queued
  with the first batch (extinction at mid-exposure). Under equatorial tracking that is every star; under alt-az the
  stars near the boresight (the field rotates about it); under fixed tracking the stars at the celestial pole; under
  satellite tracking none. A moving source is drawn per batch: one swept segment when its path over the batch is
  straight and uniform within 0.05 px (checked at the middle boundary), else one per sub-step. A live exposure
  accumulates per batch (the viewfinder shows it building). `sensor sky once=0` is the per-batch behaviour for an A/B.
- **Deep-sky objects.** Globulars: `resolveGlobular` to the exposure's limit (never past the star list's cut), their
  smooth remainder scaled by `remainderFlux / totalFlux`. Galaxies and planetary nebulae: `dsoRasterizeSmooth`.
  Open clusters: their star list with the same two cuts. Nebulae (`"layer": true`) are skipped: emission layers are
  another pass. An object smaller than 1.5 sigma of the PSF is a point source (the raster has no PSF). Each object's
  colour turns V flux into the bands (`bandMagFromV` at its B-V, 0.7 when the catalogue has none); extinction is taken
  at the object's centre.
- **The smooth raster** is in the target's own gnomonic grid (`DsoRaster`: boresight at the centre, roll = the
  position angle of image-up) when the window is centred. A window off the axis is rastered about its own centre's
  direction (`smooth_recentred`): the two grids differ by the field angle squared (4 px at the corner of a 4096 px
  window 1.75 deg off Rubin's axis).
- **A field static on the sky** (the target's corners within 0.05 px over the exposure: equatorial tracking) gets one
  raster over the objects' union box, one layer, added once x T.
- **A moving field** (alt-az rotation, a fixed mount): the objects' rasters are made once, through the first batch's
  middle axes, and packed into atlas layers as wide as the target (shelves, in catalogue order; one layer per
  object cost about 5 ms each in image and staging allocations, 3.3 s for the 596 objects of a `landscape` frame).
  Per batch each object's box is added as stamps one pixel apart along the path of its centre over the batch
  (straight between the batch's ends, at most 256 stamps, each with its share of the batch's time:
  `layerAddRect`), so a trailed nebula is smeared like the stars beside it, to whole pixels. The atlas is remade
  when a frozen raster would be wrong by more than a few pixels: an object's centre 64 px from where it was
  rastered (what the target's edge clipped then, and what had not yet entered), or the field turned so far that a
  point at an object's radius is 3 px off (`sky.exposure.rasters`, `stamps`). Extinction is frozen at each raster.
  Until 2026-12-12 a moving field rastered the union box every batch and stamped it once at the batch's middle:
  12.9 s of a 14.1 s `landscape` 30 s exposure, and a nebula trailed as a row of discs.
- **Smooth light has no PSF**: a galaxy's core is as sharp as the model. The pupil PSF's work, not done here.
- **Gate**: `python tools/harness/sensor_sky_gate.py` (one launch, ~60 s; needs numpy, Pillow and
  `build/Release/SkyTool.exe`; `--run <folder>` measures an existing run, `--also x.satcmd` appends commands).

Measured 2026-12-12 (RTX 3070 Ti, Release, `sensor_sky_gate.py`; epoch 2036.25 to 2036.58):

| Check | Measured | Expected | Error | Limit |
|---|---|---|---|---|
| Stars drawn, pole field (`sct8`, G <= 21) | 471 (11 real + 460 fill) | 471 (`SkyTool field`) | 0 in one list only, 4.8e-11 px | equal |
| Stars drawn, galactic plane | 3354 (31 + 3323) | 3354 | 0, 9.7e-11 px | equal |
| Stars drawn, mid latitude | 1138 (14 + 1124) | 1138 | 0, 1.2e-11 px | equal |
| Pairs within 2 arcsec, pole / plane / mid | 0 / 34 / 1 | 0 / 34 / 1 (the files' own) | 0 | no more |
| 5 isolated stars V 10.4 to 11.2, `sct8` 60 s | aperture electrons | rate x T | -0.0008 to +0.0060 % | 2 % |
| Barnard's Star, 2036: centroid | 0.061 px from the hand position | (J2000 place: 993 px away) | 0.061 px | 1 px |
| Barnard's Star: electrons (r = 10 px) | 241322 | 241344 | -0.0090 % | 2 % |
| M13 `research1m` 60 s: object stars + smooth | 9.81264e8 e- | 9.81271e8 | -0.0007 % | 5 % |
| M13: with the real tier's stars inside 2 r_h | 1.03282e9 e- | 1.0098e9 (catalogue V 5.78) | +2.28 % | 5 % |
| M13 profile, six annuli 0 to 10 arcmin | | `dso_render.py` | -6.8 to +3.1 % | 10 % |
| M31 `widefield` 300 s, G band | 2.69716e8 e- | 2.70101e8 | -0.14 % | 3 % |
| M57 `sct8` 60 s | 2.98944e6 e- | 2.98942e6 | +0.0008 % | 3 % |
| Image add, compute path: M57 frame total | 7.35137e7 e- | the blend path's | +0.0000 % | 0.001 % |
| Moving field: M57 6 s, fixed mount | 298941 e- | 298944 (equatorial) | -0.0010 % | 0.1 % |
| Fill in M13's field, cluster drawn | 1250 stars | 11783 - 10533 thinned | 0 | equal |
| Viewfinder over M57 against the CPU dump | 81.72 levels | 80.86 | +0.86 | 3 levels |

- The M13 frames are taken without the fill: with the cluster drawn its tiles are thinned, so a with / without
  pair would differ by more than the cluster (the gate's first version read -11.8 % that way).
- The first Barnard run failed at a 40 px aperture (+8.7 %, centroid 1.5 px): in 2036 a real G 11.86 star sits
  7.4 arcsec (19 px) from Barnard's Star with 8.6 % of its light. The gate measures inside 10 px.
- `sensor_gate.py` passes to the digits of the table below ("Measurements") with the sky provider registered.

Limits and cost per preset (sky set to 21.8 mag/arcsec^2, no extinction, 2 arcsec seeing, no satellites or planets;
Scutum, RA 282 Dec -6, unless noted; stepped, 0.5 s sub-steps; wall = the whole exposure, +-15 % run to run):

| Preset, exposure, tracking | 5-sigma | 0.1-sigma limit | Cut at | Stars (real + fill + object) | Instances | Wall | HYG-only wall |
|---|---|---|---|---|---|---|---|
| `sct8` 60 s equatorial | V 20.06 | V 24.31 | G 21 (catalogue) | 51 + 143,552 | 143,337 | 225 ms | 142 ms (16 instances) |
| `research1m` 60 s equatorial | V 21.96 | V 26.21 | G 21 (catalogue) | 52 + 147,415 | 147,160 | 191 ms | |
| `rubin` window 30 s alt-az | r 23.89 | r 28.14 | G 21 (catalogue) | 24 + 79,250 | 159,481 | 106 ms | |
| `rubin`, 0.8 arcsec, sky 21.2 | r 24.61 | r 28.85 | G 21 (catalogue) | 23 + 78,748 | 157,796 | 93 ms | |
| `widefield` 300 s equatorial | G 18.43 | G 22.68 | G 17.5 (count) | 8,897 + 1,932,479 + 3,518 | 1,942,283 | 1,399 ms | |
| `landscape` 30 s fixed, az 180 alt 45 | G 11.79 | G 16.04 | G 12.5 (count) | 898,793 + 546,549 + 1,201 | 4,244,941 | 4,359 ms | 61 ms (522,694) |

- Rubin's single 30 s visit is quoted at about r 24.5 at 5 sigma; here 24.61 at 0.8 arcsec seeing and a
  21.2 mag/arcsec^2 sky, 23.89 at 2 arcsec and 21.8. The `sct8` figure (V 20.06 in 60 s) is the ideal case: optimal
  extraction over the footprint, no tracking error, the preset's throughput.
- **Drawn once, measured** (`once=0` is the old per-batch drawing): `widefield` 300 s 1,399 ms against 9,995 ms
  (1.94 M instances against 77.7 M; emit 164 ms against 5,086 ms); `sct8` 60 s 225 against 252 ms (143 k against
  1.15 M instances). `rubin` alt-az is unchanged (104 to 106 ms): every star moves, one segment per batch each.
- Where the time goes: `widefield`, the tile query 459 ms (1.94 M stars), emit 164 ms, the rest is the queue
  draining at 262,144 instances a frame (47 frames). `landscape`, 3,215 ms in `dsoRasterizeSmooth` for 596 objects
  (5 ms each: the library subdivides a pixel 5 x 5 up to nine levels where an object's core is far smaller than
  a 30 arcsec pixel), once per exposure; query 424 ms, emit 414 ms.
- Objects, same machine: M13 on `research1m` 60 s 672 ms (84,834 object stars; raster 384 ms); M31 on `widefield`
  300 s 3,255 ms (raster 1,494 ms, one 4096 x 4096 three-band layer); NGC 6946 on a `rubin` window 30 s alt-az
  4,569 ms, of which four rasters 4,496 ms (the field turns 3 px at the galaxy's radius every batch and a half);
  M57 trailed 6 s on `sct8` 24 ms (one raster, 196 stamps).
- Memory held between exposures: tile tables 1.31 MB, fill tables 7.31 MB, the exposure's list 64 bytes a source
  (10 MB for the `sct8` frame, 136 MB at the 2,000,000 cap; freed when the next exposure starts) and the layers
  (M13: 64 MB; M31 on `widefield`: 256 MB, until the next exposure or `clear`). The raster's CPU buffers (a
  target-sized scratch and the planes, up to 256 MB) are freed after each raster.
- First exposure of a session against a repeat (`sct8` 60 s, files in the OS cache): 298 ms against 194 ms; the
  load is 95 to 104 ms of it. A cold disk was not measured.
- Not done: a PSF on the smooth light; unresolved starlight below the cut; one raster per exposure for a field
  that rotates (an add that resamples through an affine map instead of whole-pixel stamps).

### Image layers: the image-add pass (`sensor_image.vert` / `.frag` / `.comp`)

- "Add this float32 image, in electrons per second, times a time, into the target." `PhotoState::layerCreate(ePerSec,
  x, y, w, h)` uploads a planar raster (bands x h x w, row 0 at the top, clipped to the target) as a texture
  (`R32_SFLOAT` with one band, else `R32G32B32A32_SFLOAT`); `layerAdd(id, seconds, dx, dy)` queues one add, the
  rectangle shifted by whole pixels; `layerAddRect(id, seconds, sx, sy, w, h, dstX, dstY)` adds a sub-rectangle of
  the layer anywhere (an atlas); both are clipped to the target; `layerRelease(id)` frees it once no frame in flight
  can use it; `layersReset()` drops all (every new exposure, `clear`, a target resize). One texel is one target
  pixel (`texelFetch`): nothing is filtered or convolved.
- The add runs in `PhotoState::draw` with the splats: a quad over the rectangle in the target's render pass
  (additive), or `sensor_image.comp` (`imageLoad` + `imageStore`) where the target accumulates in compute. So the
  viewfinder, `stats` / `dump` / `png` and the frame hook all read the same target; `PhotoState::smooth` and the
  CPU-side sum in `readTarget` are gone.
- `layerCreate` / `layerAdd` / `layerRelease` are safe inside `SourceProvider::addBatch` (command recording): the
  upload is a staging buffer copied by the frame's own commands, and nothing waits for the GPU. `layersReset` waits
  for the frames in flight. `SourceBatch::addImage` is create + add x the batch's time + release.
- Push constants (`SensorImagePC`, 48 bytes): `rect` = the clipped rectangle in target pixels, `misc` = target w, h,
  seconds, `src` = the layer texel under the rectangle's first pixel.
- At most 1024 layers at once (one descriptor set each); a full-target layer is 64 MB (one band) or 256 MB (three)
  beside the target's 256 MB, plus the same again in staging for three frames.

### Tracking and the two drivers

- Tracking is the sensor's axes as a function of time (`PhotoState::basisAt`): **fixed** (the boresight is an
  az / alt, zenith up), **alt-az** (the boresight holds an RA/Dec, zenith stays up, so the field rotates),
  **equatorial** (holds an RA/Dec, north up, no rotation), **sat** (the boresight is a roster satellite from
  `satOrbitStateAt`, zenith up). Image right = boresight x up reference; `roll` turns the image's up
  counter-clockwise. East is left when north is up.
- **Stepped** (`sensor expose`): sub-steps `t0 + k x substep`, up to 15 per frame (16 boundaries = the sensor
  pass's slots), new ones held back while more than half an instance buffer (262144) is queued. Sim time does
  not move; every position is a pure function of its sub-step's time. The exposure is complete when the last
  satellite batch has been read back and the queue is drawn.
- **Live** (`sensor expose live=1`): each frame accumulates the sim time elapsed since the last, split into
  sub-steps; it ends when sim time passes `t0 + T`.
- The observer is the one at the exposure's start.

### The view

- `sensor_view.frag`, a fullscreen triangle: black outside the letterboxed sensor, inside
  `asinh(beta v) / asinh(beta)` of `v = (e - black) / (white - black)` per band, written through `pow(2.2)` so the
  sRGB swapchain shows the stretch as written. When the target is larger than the window each pixel is the mean
  of 4 x 4 bilinear taps over its footprint. `sensor stretch auto` (the default after an exposure): black = the
  band's median, white = black + the larger of 4 x (99.9th percentile - black) and 200 x sqrt(black) (a photon-noise scale, so
  one saturated glint does not set the white point and an empty frame is not stretched into its rounding).

### The gate (`tools/harness/sensor_gate.py`)

One launch, a fixed script, then measurements of the raw dumps against hand formulas in the tool (no shared code
with the app). `python tools/harness/sensor_gate.py [--out dir] [--also extra.satcmd]`, or `--run <dir>` to
re-measure a finished run; `--json` writes the rows. The script pins Tucson (lat 32.2, lon -110.9, 800 m),
2036-03-20, the Sun 15 degrees down and setting, time paused. Measurements below.

### Open in phase 1

- The compute path has run only forced, on a device that can blend (the same objects a device without blending
  gets, but not that device's driver), and without the validation layers.
- No refraction, aberration or terrain for sensor sources; planets are points; the Sun and the Moon are not drawn.
- Sky colour, clouds, terrain, the Milky Way: phase 2 (the extended scene).
- No noise, full well, ADU, Bayer, FITS, WCS, stacking: phase 3. No pupil PSF, vignetting, distortion: phase 4.

### Measurements (2026-12-12, RTX 3070 Ti, Release, `sensor_gate.py`, the `sct8` preset, V band)

| Check | Measured | Expected | Error | Limit |
|---|---|---|---|---|
| Star V = 10, 1 s | 16498.1 e- | 16498.2 | -0.0004 % | 2 % |
| Sky set to 21.8 mag/arcsec^2, 1 s | 0.045794 e-/px | 0.045795 | -0.0014 % | 2 % |
| Model sky (`stars skymag` 19.63), 10 s | 3.37525 e-/px | 3.37524 | +0.0004 % | 2 % |
| Equatorial 60 s: star's centroid drift | 0 px | 0 | 0 | 0.5 px |
| Equatorial 60 s: star's electrons | 989887 | 989891 | -0.0004 % | 2 % |
| Fixed 10 s: trail at dec 2.20 | 393.786 px (15.0297 arcsec/s) | 393.794 (15.0300) | -0.008 px | 1 px |
| Fixed 10 s: trail's electrons | 164981 | 164982 | -0.0002 % | 2 % |
| Satellite V 0.77, 0.40 s: streak's electrons | 3.24628e7 | 3.24630e7 | -0.0004 % | 3 % |
| Satellite at 2137.2 arcsec/s, 0.40 s: length | 2239.51 px | 2239.83 | -0.32 px | 1 px |
| Crossing 30 s: image against the truth list | 6.35280e7 e- | 6.35282e7 | -0.0004 % | 3 % |

- The flux errors are float32 accumulation, not the model. The equatorial drift is zero by construction (the axes
  are constant in ECI and a star's position is a pure function of them); the row guards the tracking code path.
- **What the satellite rows do not test**: the expected electrons come from the magnitude the sensor pass itself
  reported, so they check the conversion and the splat's conservation, not the reflectance model (that is the
  accuracy gate's job, on the same `processSatellite`).
- Wall time, stepped driver, 0.5 s sub-steps unless noted: `sct8` 60 s 120 ms (9 frames); `sct8` 30 s with
  satellites ~95 ms; `landscape` 30 s in twilight, 27,844 satellite streaks in frame (2.42 M records, 1.55 M
  segments, 0.66 M star instances) 419 ms (11 frames); `landscape` 1800 s at 10 s sub-steps (2.23 M star instances)
  156 ms (13 frames).
- **Compute path** (`--accum compute`, same day and machine): every row of the table to the digits shown. Against
  the blend path on the `landscape` 30 s twilight frame (1.55 M satellite segments, 0.66 M star instances): total
  electrons +8e-8, largest per-pixel difference 2.4e-6 of the pixel (the order of float32 sums); 585 ms against
  450 ms.
- The `landscape` preset's sky falls to about half from the centre to the frame's median (cos^3 over a 104-degree
  field; 7744 e- median against 15801 at the centre in the 1800 s frame): there is no flat-field step in phase 1.

## Subsystem: Photo mode sensor library (`src/photo/` FitsWriter, Wcs, SensorModel, Stack; 2026-12-11)

The CPU half of photo mode. No Vulkan, no external library; compiled into SatLightSim by the `src/*.cpp` glob and
into `PhotoTool` (`tools/photo_tool/main.cpp`, EXCLUDE_FROM_ALL, explicit source list). Nothing in the app calls it yet.

- **Buffers are planar, row-major, TOP-DOWN** (row 0 is the top of the picture); plane p starts at p x width x height.
- **FitsWriter** writes one primary HDU: BITPIX 16 with BZERO 32768 for unsigned data, signed 16, or BITPIX -32;
  NAXIS 2, or NAXIS 3 with NAXIS3 = 3. Big-endian, 2880-byte blocks. FITS row 1 is the bottom row, so a top-down
  buffer is written last row first. `FitsHeader` keeps ordered 80-character cards; the mandatory cards belong to the
  writer. The writer never adds a wall-clock card: same inputs, same bytes.
- **The truth sidecar is JSON** ("satlightsim-photo-truth-1"): per frame, each streak's endpoints in FITS px and
  RA/Dec, magnitude, angular rate, electrons, id, constellation; each drawn star to `starMagLimit`.
- **Wcs** is the gnomonic (TAN) projection in double. Its pixel coordinates are FITS pixels (1-based, the centre of the
  bottom-left pixel = (1,1), y up); `rasterToFits` is fx = rx + 0.5, fy = height - ry + 0.5. Roll 0, no flips = north
  up, east left; roll is the position angle of image-up, north through east. CD = s x [[-cos r, sin r], [sin r, cos r]].
- **The header always carries LONPOLE = 180**: wcslib's default flips to 0 at CRVAL2 = +90 and would rotate a polar
  field by 180 degrees. Measured against astropy: < 1.3e-9 px at 0.2 arcsec/px, < 7e-12 px at 88 arcsec/px, poles and
  RA = 0 included. SIP: A/B polynomials on pixel - CRPIX, inverted by fixed-point iteration.
- **SensorModel**, per pixel: mean = max(signal, 0) + (sky + dark + hot rate) x t; e = Poisson(mean); e += N(0, read);
  e = min(e, fullWell); ADU = clamp(floor(bias + e / gain + 0.5), 0, 2^bits - 1). The clip comes after the read noise,
  so a saturated pixel reads exactly bias + fullWell / gain. Poisson is exact below `gaussianThreshold` (1000).
- **Determinism**: xoshiro256** seeded per (seed, frame index, plane, row), so a frame is identical for any thread
  count and frame k needs no earlier frame. No `<random>` distributions. Bit-equality holds within one build only.
- **Bayer** is RGGB from the raster's top-left pixel; in the bottom-up FITS file that reads GBRG for an even height.
- **stackSigmaClip**: pass 1 uses the median and 1.4826 x MAD (two streaks in twenty frames inflate a standard
  deviation enough to hide themselves); later passes use the survivors' mean and standard deviation and re-test EVERY
  sample. A pass that would leave fewer than `minKeep` samples is not applied.
- **The rejected-light map** is the sum over rejected samples of (sample - stacked value); sum(frames) = N x stack +
  rejected holds per pixel. It is not zero-mean on clean sky (Poisson skew: +1.07 e-/px over 20 frames of a 400 e-
  sky), so integrate it over a footprint or subtract the off-streak level.
- **LiveStack** keeps four running images (Welford mean and M2, accepted count, rejected light), 14 bytes a sample;
  kappa is scaled to the Student-t quantile for n - 1 degrees of freedom. Without the noise model the first
  `warmupFrames` samples are accepted unconditionally, so a streak in them stays in the mean, diluted.
- **Measured** (20 subs, a 2000 e- streak in two): plain mean keeps 9.4 sigma_frame, the clip leaves 1.0, the rejected
  map holds 99.2% of the streak flux (live stack 98.8%); the clip costs 3.6% in stack noise. Noise variance within
  1.5 sigma of the model over 2.1 Mpx at 2.5, 200 and 20,000 e-.
- **Gates**: `PhotoTool selftest` (61 checks); `tools/photo/check_photo_tool.py` in a venv with astropy and numpy
  (40 checks, opens the demo FITS files in astropy).

## Subsystem: Pupil PSF (`src/photo/PupilPsf.*`, `PsfFft.*`, `tools/psf_tool`, `tools/photo/psf_reference.py`; 2026-12-11)

- `photo::buildPsf` computes the PSF on the CPU, no Vulkan, no dependency: the sum over the band of |FFT(pupil)|^2,
  convolved with Moffat seeing (beta 4.765), integrated over sensor pixels. It runs when the instrument changes, never
  per frame: ~0.1 s at grid 1024 with 5 wavelengths, ~0.6 s at 2048, ~1.2 s for a 3x3 field set. Nothing in the app
  calls it yet (the splats use a Gaussian).
- **Units**: arcsec on the sky, mm in the pupil, nm for wavelengths. Kernels are row-major, +y is increasing row,
  angles are degrees from +x towards +y. "Energy" is a fraction of the light through the pupil.
- **The pupil** is rasterised with analytic edge coverage: aperture, central obstruction, radial vanes (a vane at a
  throws spikes at a+90 and a+270), offset struts, a Bahtinov or hex-segment mask, a transmission image, and
  Zernike Noll 4-11 in waves RMS at 550 nm.
- **Invariant**: the fine grid is normalised by the energy through the pupil, not by Parseval, and is divided by
  sinc^2(r / N), the envelope the antialiased pupil puts on the image. Without the first the peak reads 0.4% high;
  without the second the halo is up to 2.5x too faint at the grid edge.
- **Invariant**: a grid is trusted to 65% of its half-width (`kMeasuredFrac`). Past that the folded-back wings draw a
  faint axis-aligned cross, so the wide kernel is clamped there and the power laws take over.
- **Two tiers**: core (sum 1, grows to `coreEnergy` 0.90, at most 31 px) and wide (wings only, zero under the core,
  sum 1); `coreWeight + wingWeight = 1`. Renderer contract: faint star = F x core; bright star =
  F x (coreWeight x core + wingWeight x wide); beyond the wide kernel, F x radial(r) per arcsec^2 plus
  F x lineDensity(r) per arcsec along each spike angle. Halo plus spikes integrate to 0.9985.
- `oversample` (odd) gives the whole-pixel integral every 1/os pixel, so a sub-pixel star reads its own phase.
- **Seeing and diffraction do not add in quadrature of FWHMs**, because of the r^-3 diffraction wings: an 8-inch SCT in
  3 arcsec seeing gives 3.22 arcsec, quadrature 3.05.
- **Measured**: Airy null 1.2216 lambda/D, encircled energy 0.8378, obstruction 0.33 within 2e-5 of peak of the Bessel
  form, Strehl within 0.1% of Marechal at 0.05 waves, C++ vs numpy 1e-6..3e-5 RMS of peak (6e-4 with a Bahtinov mask).
- **Rubin geometry**: obstruction 0.612 (batoid); spider as four 50 mm struts, normals 45 / 135 deg, offsets +-400 mm
  (imSim; the width is inferred), giving 4 spikes.
- **Gates**: `PsfTool selftest` (24 checks); `tools/photo/psf_reference.py` (15 checks, needs scipy).

## Subsystem: Deep star tiles (tools only; `tools/make_deep_star_catalog.py`, `tools/photo/`; 2026-12-12)

- `tools/make_deep_star_catalog.py` builds `build/star_cache/deep/star_tiles_g<limit>.bin` ('SLST') and
  `star_counts.bin` ('SLSN'); the G < 12 tier and the counts ship in `assets/stars/deep/` and photo mode reads them
  ("Sky content" above). Format:
  `tools/photo/STAR_TILES_FORMAT.md`. Reference reader: `tools/photo/star_tiles.py` (`cone`). Fill:
  `tools/photo/star_fill.py`. Gate: `tools/photo/check_star_tiles.py`.
- **Source**: Gaia DR3 `gaia_source_lite` on the ESA archive TAP, anonymous (60 s and 50,000 rows per query). Every
  query is a `source_id` range (a HEALPix pixel); magnitude slices are more than 10x slower.
- **Sizes**: G < 12 holds 3,088,011 stars in 50.8 MB (G 11: 21.1 MB, G 10: 8.7 MB; estimates G 13: 120 MB, G 14:
  271 MB, G 15: 593 MB). `star_counts.bin` is 7.7 MB.
- **Tiles** are HEALPix nested level 6 (49,152 tiles, 0.84 deg^2, bounding radius 0.9552 deg), the same index as
  Gaia's `source_id >> 47`. A record is 16 bytes: u16 x, y in 1/65536 of the tile edge (0.052 arcsec worst); u16 G and
  V in 0.001 mag offset -2; i16 B-V; i16 pmra, pmdec in 0.5 mas/yr; u16 flags. Stars are sorted by G inside a tile, and
  `cum[tile][k]` gives the prefix brighter than G 6 + k.
- **G is floored**, so every stored G is below `limitG` and the fill starts exactly at `limitG`: no star is drawn twice.
- **Positions** are ICRS at epoch J2000.0: Gaia's 2016.0 positions moved back with Gaia's proper motion, no radial
  velocity. V and B-V come from G and BP-RP by the Gaia DR3 relations (documentation 5.5.1), B-V clamped at 1.70.
  Against HYG: V median +0.006, robust sigma 0.019.
- **Hand-over**: HYG supplies the star to V 7.0 and wherever Gaia has no proper motion; Gaia supplies the rest.
- **HYG's right ascensions are short by pmra x 8.75 yr x (1/cos dec - 1)** (15.7 arcsec for Epsilon Indi).
  `load_hyg()` and `tools/make_star_catalog.py` (`hyg_ra_j2000`) both correct it, so the tiles and
  `assets/stars/star_catalog.bin` agree: in the shipped catalogue 350 of 61,816 stars move by more than 1 arcsec
  (largest 16.5, Alpha Cen B); against Gaia DR3 at J2000 Epsilon Indi is 0.03 arcsec off (15.67 uncorrected) and
  61 Cyg A 0.04 (7.93). Count, order and record format are those of the uncorrected file.
- **The fill** draws exactly Gaia's measured count per tile per half magnitude (G 8 to 21, from one GROUP BY over all
  1,811,709,771 sources). Each star is a pure function of (seed, tile, bin, i) through a splitmix64 hash, so any two
  fields agree star for star. Density is constant inside a tile: real + fill agrees with direct Gaia cone counts
  within 10% per half magnitude in three test fields, up to 7% high in total in a patchy galactic-plane field.
- **Licences**: Gaia DR3 is CC BY-SA 3.0 IGO with the DPAC acknowledgement; HYG is CC BY-SA 4.0. Both are share-alike
  and apply to a shipped tile file.
- **C++ side** (`src/photo/StarTiles.h/.cpp`, no Vulkan; called by `SatelliteSimPhotoSky.cpp`): `StarTiles` holds the two
  tables and reads a tile's prefix on demand (`preload` reads all records); `cone()` selects on the J2000 position as
  the reference does and returns positions at an epoch; `field()` takes a `SkyField` (tangent-plane rectangle in the
  `photo::Wcs` orientation: roll 0 = north up, west right) and selects on the position at the epoch, padding the tile
  search by 10.5 arcsec/yr. `StarFill` is the fill; `starsInField()` returns the real tier to its `limitG` and the
  fill from `limitG` down.
- **Invariant: the C++ follows the Python references operation for operation** (same order of the HEALPix
  arithmetic, G compared as the stored integer for real stars and as the float32 for fill stars), so the two give
  the same stars to the last bit on MSVC: `tools/photo/check_sky_libs.py` finds 0 difference in position and
  magnitude over 24 cones (3 fields x 4 limits x 2 epochs) and 4 fill fields (pole, plane, a 4-tile corner, limits
  inside bins). Reordering that arithmetic breaks the star-for-star agreement.
- The fill drops a star after two hashes when its 1/8-tile sub-cell (a level-9 pixel) cannot touch the query's
  bounding cone, before any trigonometry; a rim star of a cone is decided from its rounded RA / Dec, as the reference
  does.
- Measured (Release, one thread, `SkyTool time`): a 0.66 x 0.44 deg field to G 12 takes 0.05 ms at the galactic
  pole (12 stars) and 0.23 ms in the plane at l = 80 (46); to G 20.5, 0.25 ms (12 real + 573 fill) and 1.5 ms
  (46 + 3937, 59,229 stars hashed in 4 tiles); a 3.5 deg Rubin field to G 12, 0.21 ms (260 stars) and 0.69 ms (1801).
- Gates: `SkyTool selftest <deep-dir> data/dso_catalog.json` (29 checks) and `tools/photo/check_sky_libs.py`.

## Subsystem: Deep-sky objects (`data/dso_catalog.json`, `tools/make_dso_catalog.py`, `tools/photo/dso_*.py`; 2026-12-11)

- Deep-sky objects are stored as physical emission, never as pictures: a parametric table for clusters, galaxies and
  planetary nebulae, and calibrated emission layers for showpiece nebulae. Photo mode draws the first three
  ("Sky content" above); the emission layers are not drawn yet.
- `data/dso_catalog.json` (776 KB, one object per line, 3358 objects: 2321 galaxies, 486 open clusters, 155
  globulars, 129 planetary nebulae, 267 nebulae) is generated from OpenNGC (CC BY-SA 4.0), the Harris 2010 globular
  catalogue and the Dias open-cluster catalogue; sources download into `build/dso_cache/`.
- Nebula entries carry position and extent only (`"layer": true`): their catalogue magnitudes are visual estimates.
- **Every parametric profile integrates to the entry's V magnitude.** A reference image is flux per pixel in units of
  a magnitude-0 source, so sum = 10^(-0.4 m).
- **Globulars** use the analytic King (1962) profile with r_c and c solved per cluster onto Harris's half-light radius
  and central V surface brightness: Harris's own r_c and c are King (1966) parameters and are 0.45 mag off in the
  analytic profile for 47 Tuc (kept as `rc_h`, `c_h`). A globular resolves into stars through the `gc_lf` table in the
  JSON header; the smooth remainder is total minus drawn stars, so stars + remainder conserve V exactly. M13 at V 16
  gives about 1650 stars carrying about 60% of the light.
- **Galaxies** are a Sersic bulge plus exponential disc: bulge fraction from Hubble stage, scale solved so the B
  surface brightness at the catalogue radius is 25 mag/arcsec^2; 456 of 2321 have no root and use h = R25/3.2.
- **Open clusters** are N stars with fluxes f_1 x i^-p summing to V in a Plummer cloud. Their bright members are also
  in the real star catalogues: a renderer draws procedural cluster stars only fainter than the real tier's limit.
- `tools/photo/dso_render.py` is the reference a shader is checked against; `tools/photo/dso_check.py` is its gate
  (10 objects within 0.05 mag; galaxy mean B surface brightness inside D25 within 0.3 mag; M13 resolved).
- **Emission layers** are linear surface brightness in Rayleighs (1 R = 1e6/(4 pi) photons cm^-2 s^-1 sr^-1), built by
  `tools/photo/make_nebula_layer.py`. The absolute scale comes from a calibrated low-resolution survey, transferred to
  a linear higher-resolution image by a fit over the survey's linear range only (30-300 R, clear of the core).
  **Totals are never matched**: the Finkbeiner composite reads 5.1 kR at the Trapezium where about 74 kR is expected
  at its beam, and SHASSA clips at 9.5 kR. A morphology source with no linear relation to the calibrated survey is
  rejected (SkyMapper r, ZTF r, DSS2 red all fail in M42).
- **A layer in Rayleighs overflows a half-float** in bright cores (M42 exceeds 65,504 R): layers are stored
  log-encoded or in kR.
- The M42 H-alpha prototype (NSNS DR0.2 morphology, 2 deg at 6 arcsec/px) holds 0.935 R sr inside 30 arcmin, 0.66 of
  the extinction-free value implied by 374 Jy at 1.42 GHz; the source clips in the core, so that is a lower limit.
  NSNS is CC BY-NC-SA 4.0: no layer built from it ships until that licence question is decided.
- **C++ side** (`src/photo/DsoModel.h/.cpp`; called by `SatelliteSimPhotoSky.cpp`): `DsoCatalog` loads the JSON and finds the
  objects touching a cone or a `SkyField`; `dsoSurfaceBrightness` is the smooth model in flux / arcsec^2 (mag-0
  units) at an (east, north) offset; `resolveGlobular` and `dsoOpenClusterStars` return star lists;
  `dsoRasterizeSmooth` adds an object's smooth component to a float image (top-down, `photo::Wcs` orientation).
- **The star lists are the reference's own**: numpy's `default_rng` (SeedSequence, PCG64, its uniform and Poisson
  draws) is reproduced in `DsoModel.cpp`, so M13 at V 16 is the same 1682 stars (offsets within 1e-13 arcsec, V
  equal) and M45 / M44 the same 1000.
- **A globular's stars are flattened along the same axis as its smooth profile** (major axis north): the reference
  stretches the stars along x while its profile is long along y, so the C++ list is the reference's with east = x q,
  north = y / q.
- **Flux budget of a star list**: drawn + skipped + remainder = total. "Skipped" are the generated stars brighter
  than the caller's cut (`notBrighterThanV`): the real star catalogue supplies them, and the remainder does not
  change with the cut. A draw brighter than the catalogue magnitude is dimmed onto it (remainder 0).
- **The rasteriser subdivides a pixel 5 x 5 towards the object's centre** until a cell is small against the profile
  there (0.15 of the minor-axis distance, bounded by the core radius, the Sersic scale or the disc scale length), so
  the same flux lands at any plate scale: within 0.002 mag of V from 30 px to 0.002 px per object radius (M13, M87,
  M57, M51); under 0.01 px the object is a bilinear point. Pixels carry their true solid angle (cos^3 of the field
  angle); galaxies are cut at a circle of 1.5 x the 99.7 % radius.
- Against `dso_render.py` at the gate's plate scale (700 px): integrated V within 0.003 mag of the catalogue for the
  8 smooth gate objects (M87 +0.0026, where the reference is +0.0015); image RMS difference 3e-8 to 4e-5 of the
  peak, worst single pixel 2.6 % (the central pixel of M87's cusp, which the reference's fixed 25 x 25 sampling
  under-resolves).
- Measured (Release, one thread): catalogue load 74 ms; lookup of a 3.5 deg field 0.05 ms; M13 resolved to V 16
  0.28 ms (1682 stars), to V 22 17 ms (126,712); M13's smooth raster at 1024 x 1024, 2 arcsec/px, 14 ms.
