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
  made by the first `sensor` harness command or the first opening of the photo mode window (`PhotoState::ensure`); its
  GPU objects by the first `sensor use` / `expose` or the window's first Start. The three
  hooks are `recordPhoto` (in `recordCompute`, after `recordSatStats`), `recordPhotoView` (the last draw of
  `recordDraw`, under the UI) and `destroyPhoto`.
- **Two interfaces onto one state**: the photo mode window ("The photo mode window" below; the left HUD's telescope
  button, or F) and the harness command `sensor` (also typed in the console; `python tools/harness/hdoc.py sensor`).
  Nothing of it is in the Settings window.
- It replaces the eye view's star trails (a decaying accumulation of the point draws: `trail_fade.comp`,
  `trail_composite.*`, `trailAccumImg`, the Photometry tab's two sliders, removed 2026-12-12). A trail is now a fixed
  tripod's exposure: the `landscape` instrument on Tripod tracking, which is what the window opens with.

### Files and the four seams (`SatelliteSimPhoto.h`)

- **Layout.** `SatelliteSimPhoto.h` is internal: `PhotoState`, the GPU structs and constants (namespace
  `satphoto`) and the seams; only the photo .cpp files and code that drives photo mode include it
  (`SatelliteSim.h` forward-declares `PhotoState`, a private name). `SatelliteSimPhoto.cpp`: instrument table,
  target size, tracking (`basisAt` / `pixelOf`), the drivers (`begin`, `recordPhoto`), levels, state, PSF refresh,
  frame delivery, the control methods. `SatelliteSimPhotoSources.cpp`: `addBatch`, the providers, `emit` /
  `pushInst`, the satellite dispatch and collect, the sky grid. `SatelliteSimPhotoDraw.cpp`: GPU objects, the
  splat / background / compute-accumulate passes, the viewfinder, `readTarget`. `SatelliteSimPhotoHarness.cpp`:
  the `sensor` command.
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
  test sources, satellites, always first and in that order: the instance queue's order is unchanged, which is
  what keeps the float32 sums identical. `truthSources` lists a provider's fixed sources for the frame's truth.
- **A smooth image lives on the CPU** (`PhotoState::smooth`, electrons): `readTarget` adds it to the copy of the
  target, so stats, dump, png and the frame hook have it and the viewfinder does not. Nothing allocates it until
  a provider calls `addImage`.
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

### The pupil PSF on the sensor (`SatelliteSimPhotoPsf.cpp`, `shaders/include/sensor_psf.glsl`; 2026-12-12)

- **The default `PsfModel` is the pupil PSF** (`satphoto::defaultPsfModel()`): per instrument band it calls
  `photo::buildPsf` with the instrument's pupil (`Instrument::psfOptics()`: aperture, obstruction, vanes, struts,
  mask, aberrations, the iris as a transmission image), the band as 5 wavelengths across its width, the seeing
  joined in quadrature with the lens blur (`blur_fwhm_um`), the binned plate scale, grid 1024 (2048 if that fails),
  `oversample` 3, a 129-px wide kernel. A colour sensor gets three builds, one per band. `GaussianPsf` stays
  selectable (`sensor psf model=gaussian`, `PhotoState::setPsfModel`) for an A/B.
- **The build runs on another thread** (`std::async`), keyed on everything it depends on (instrument, binning,
  seeing, focus, mask, spider, iris): `configure()` starts it, `refreshPsf()` takes a finished one
  (`syncPsf(false)`), the start of an exposure and `sensor psf` wait for it (`beginPsf`, `psfWait`). Until it is in,
  and when it fails (the log says why), instances are Gaussians. The kernels never change during an exposure.
  Measured: `sct8` 160-170 ms, `rubin` 166 ms, `landscape` (three bands + the iris) 620 ms.
- **Three textures and one uniform block** (`PsfGpu`, RGBA32F, rgb = the bands), one descriptor set bound as set 0
  of the splat pipeline and set 1 of `sensor_accum.comp`. `sensor_psf.glsl` holds the whole per-pixel body
  (`psfSplat`), so the blend path and the compute path draw every tier with the same code; `binTiles` takes each
  instance's reach from `instReach` (the CPU mirror of `psfReach`). Texels are read with `texelFetch` and
  interpolated in the shader: no dependence on linear filtering of float32, identical on both paths.
- **A kernel texel is a whole pixel's share**: sample (x, y) of a library kernel is the integral of the PSF over
  one sensor pixel whose centre is (x - centre) / 3 pixels from the star. A tap at (pixel centre - source) x 3 is
  therefore that pixel's value at the source's own sub-pixel phase; between the three phases per axis the tap is
  bilinear. A kernel row maps to an image row: angles (vanes, spikes) are from image +x towards image +y, DOWN,
  and do not turn with `roll`.
- **The tier is `GpuSensorInst::flux.a`** (32 bytes as before; `pushInst` hands the segment to `pushPsfInst`):
  > 0 a Gaussian of that sigma; -1 **core**; -2 **wide**; <= -16 **far wings** out to (-a - 16) px.
  - Core: F x the core kernel, with every sub-pixel phase of the texture normalised to sum 1: the instance
    deposits exactly its electrons wherever the star sits in its pixel (the library's off-centre phases sum to
    within the edge loss of 1). The core box holds 90 % of the real PSF, so a core-tier star's pixels are
    1 / coreFraction too bright: the light of its unseen wings is in its core (the library's contract).
  - Wide: F x the whole kernel out to the wide kernel's edge in TRUE fractions of the PSF
    (coreFraction x core + wingFraction x wide, one texture, not renormalised to 1): the image is the library's
    kernel to float32, and the star's electrons inside the wide box are F x (coreFraction + wingFraction)
    (`sct8` at 2 arcsec: 0.9940; the other 0.60 % is beyond the box and is what the far wings draw part of).
  - Far wings: beyond the wide box, F x halo(r) per arcsec^2 x the pixel's area + per spike F x lineDensity(u)
    per arcsec x a Gaussian across the spike (FWHM `spikeWidthArcsec`) integrated over the pixel's width, both
    read from a 96-entry table of ln(value) over ln(r) (a power law interpolates exactly). Zero where the wide
    kernel already put the light, faded to zero over the last fifth of the reach. At most 12 spikes (the
    brightest of the library's).
- **Which tier** (`pushPsfInst`): an instance is wide when its brightest wing pixel over the exposure passes the
  floor: `e x wingFraction x wingPeak x pile >= floor` (`psfWingFluxThreshold`'s test, in true fractions), where
  `pile` is how many like it land on one pixel: exposure / dt for a source that stays put (`pushInst`'s new `dt`
  argument: a batch for a tracked star, else one sub-step), at most wingLine / L for one that moves L px per
  instance. The far wings reach the last table radius where halo + the brightest spike's ridge is above the floor.
- **The floor is tied to the frame's noise**: `floor_sigma` (0.1, `setPsfFloor`) x sqrt((sky + dark) x exposure +
  read noise^2) per pixel, the sky at the boresight when the exposure starts (`beginPsf`). `PsfModel::
  wideFluxThreshold()` returns the point-source electrons at that floor.
- **The cost is bounded by a budget** (`setPsfBudget`, 6e8 pixel x tap evaluations per exposure for the wide tier
  and as much for the far wings), shared out per batch. Each batch's wide candidates are binned by brightness over
  the floor; `endPsfBatch` (once per frame) raises the threshold to the smallest power of two at which a batch
  fits its share, and a batch never spends more than twice its share. A candidate over the threshold is drawn as
  core (its electrons all arrive: flux is conserved either way) and counted in `tiers.demoted`; far wings over
  their share are skipped (`far_skipped`).
- **The sweep is the midpoint rule**: n stamps along the segment, each depositing 1 / n. Flux is exact at any
  speed (every stamp deposits its whole share). The spacing is 1.25 x sqrt(sigma^2 + 1/12) px with sigma the
  Gaussian estimate (`Instrument::psfSigmaPx`, the smallest over the bands), the same rule as phase 1. The error
  is only ripple along the streak at the stamp frequency: the PSF's MTF there. Diffraction is band-limited at
  D / lambda and the spacing is 0.53 lambda / D or finer, so an optics-limited core has none; Moffat seeing leaves
  about 3e-4 of the level; an instrument whose blur and seeing are both far under a pixel (none of the presets)
  would show the pixel box's own side lobes, a few per cent. The far wings use stamps 0.6 spike widths apart
  (4 px without spikes), at most 48 per instance (`pushPsfInst` splits a longer segment).
- **The instrument table's pupil** (`data/instruments.json`, `Instrument.h`): `spider_vanes` + `vane_width_mm` +
  `vane_rotation_deg`, `struts`, `mask`, `aberrations`, `iris_blades` + `iris_rotation_deg`. Rubin: obstruction
  0.612 and four 50 mm struts in two parallel pairs (normals 45 / 135 deg, offsets +-400 mm, from batoid / imSim;
  the width is inferred, the file says so). `newt8` is an 8-inch f/5 Newtonian with a 4-vane spider. `landscape`
  and `widefield` carry 9 and 8 straight iris blades (representative: 18 and 8 sunstar spikes).
- **Focus and masks** (`sensor psf`, `setPsfFocus` / `setPsfFocusOffset` / `setPsfMask` / `setPsfSpider` /
  `setPsfIris`): defocus in waves RMS at 550 nm, or a focuser offset d converted as d / (16 sqrt(3) N^2 lambda);
  a Bahtinov mask of period focal length / 150 (between D / 40 and D / 8) at 20 degrees.
- **Known limits.** Beyond the wide kernel the library describes only a halo and straight spikes: a Bahtinov
  mask's outer diffraction orders stop at the wide box (64 px on `sct8`) and continue as plain spikes. The tier
  step is a photometric step: a star just under the threshold has its wing light in its core (+11 % in a small
  aperture at coreFraction 0.90), one just over has the true profile. Far wings of a moving source are point
  stamps, not an integral: a spike swept sideways is as smooth as its stamp spacing. The PSF is the on-axis one
  everywhere (`buildPsfFieldSet` is not used). The lens blur is a Moffat of the seeing's shape.
- **The gate** (`tools/harness/sensor_psf_gate.py`; `--accum compute`, `--evidence`), measured 2026-12-12, RTX 3070
  Ti, Release:

| Check | Measured | Limit |
|---|---|---|
| `sct8` V = 2 star at a pixel centre: core against `PsfTool render`, largest pixel difference | 6.7e-6 % of peak | 2 % |
| ... wings: radial profile to the wide kernel's edge, worst ring | 5.2e-6 % | 20 % |
| ... FWHM against `PsfResult::fwhmArcsec` (2.225 arcsec) | 2.245 arcsec, +0.90 % (the pixel's own width) | 3 % |
| ... electrons in the wide box + the stated 0.599 % beyond it | -0.0000 % of 2.61478e7 | 0.5 % |
| Centroid, bright star at a pixel centre / at a pixel corner | 2e-12 / 3e-12 px | 0.05 px |
| Centroid, faint (core tier) star at a corner / at a centre | 3e-12 / 4e-12 px | 0.05 px |
| Trail 40 s, 157 px per sub-step, wide tier (far wings off), image + stated beyond | -0.0018 % | 0.5 % |
| Trail 40 s, core tier | -0.0000 % | 0.5 % |
| `newt8` spikes: 4 found, worst angle from 0 / 90 / 180 / 270 | 0.008 deg | 1 deg |
| `rubin` spikes: 4 found, worst angle from 45 / 135 / 225 / 315 | 0.081 deg | 1 deg |
| Faint (V = 18, core tier) star's electrons, corner / centre | -0.0000 % of 10.4096 | 0.5 % |

- The centroid rows prove the kernel sits on the source at both phases; they do not test an asymmetric offset
  (0.3, 0.7), where the bilinear step between the three phases per axis is what is being trusted.
- **`sensor_gate.py` with the pupil PSF** (same day; every row passes): star V = 10 in r = 24 px -1.84 % (limit 2 %:
  the aperture misses the real halo, 0.60 % of it beyond the wide box); equatorial 60 s star -0.53 %, fixed 10 s
  trail -0.60 % and the satellite rows -0.34 % over the whole image (the energy beyond the wide box, less what the
  far wings drew); sky, drift, smear and the two lengths unchanged (-0.0074 px, -0.32 px). With the Gaussian these
  flux rows were -0.0004 % by construction.
- **Cost**, `landscape` whole sensor (3000 x 2000 at bin 2), fixed, 30 s at 0.5 s, twilight (Sun -15 deg), az 250
  alt 50: 19,788 satellite streaks, 1.08 M segments, 0.68 M star instances. Gaussian 394 ms; pupil 583 / 597 ms
  (two runs, same launch): 1,681,764 core, 78,448 wide, 150 far-wing instances, 1,019,725 candidates demoted by
  the budget (threshold x 64). The 4096 x 4000 window on the same sky (16,399 streaks): 408 ms against 460-478 ms.
  This is not the 27,844-streak frame of the phase-1 table (its time and pointing are not recorded).
- **Compute path** (`sensor set accum=compute`): the V = 2 `sct8` star with its wide kernel and far wings gives the
  blend path's total (26,102,185.95 e-) and r = 64 aperture to every digit printed. The full gate has not been run
  with `--accum compute`.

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

### The camera: frames, stacks, export (`SatelliteSimPhotoExport.h/.cpp`, 2026-12-12)

What turns a finished exposure (noise-free electrons) into what a camera records. The control surface is
`satphoto::camera()` (`SatelliteSimPhotoExport.h`: `setEnabled`, `startSequence`, `stopSequence`, `recombine`,
`setView`, `exportAll`, `requestStats` / `requestPng` / `requestBench`, `status`); the harness command is `sensor cam`.

- **An exposure finishes by itself.** `SatelliteSim::photoPoll` runs every frame after `harnessTick` (buildUI, outside
  command recording): an exposure that is `done` with `framePending` gets `finishExposure` once per serial (the frame
  hooks, then the auto levels), so a stepped or live exposure started from anywhere delivers its frame. A harness
  `sensor expose` that already finished it the same frame is not repeated.
- **Two threads.** The frame thread only copies: the frame-complete hook (registered by the first `camera().setEnabled(true)`;
  from then on every finished exposure is read back) copies the electrons and the frame's facts into a job. One worker
  thread does the rest in order: `photo::simulateFrame`, the 16-bit FITS sub, calibration, registration, the running
  stack, the batch combine, the float FITS files, statistics, PNGs. Results the frame thread needs come back as a
  status snapshot and a display image under one mutex; requests with an answer are jobs with an id (`jobDone`,
  `jobResult`).
- **The sensor** (`photo::SensorParams` from the instrument): dark, read noise, full well, gain, bit depth from
  `data/instruments.json`; `skyEPerS` stays 0 because the sky and every source are already in the frame's electrons.
  The pedestal is max(2^bits / 128, 10 x read noise in ADU) unless set. A colour instrument at bin 1 is an RGGB mosaic
  (one plane); binned, it is three planes. A binned pixel is bin x bin native ones summed off the chip: dark and full
  well x bin^2, read noise x bin, gain x bin^2. Hot pixels are a setting (off: the table has no datum). Noise stream =
  (`seed`, the sub's index in its sequence): the same sequence twice is bit-identical within one build.
- **A sequence** is N subs of the sensor's exposure time, `gap` seconds apart. Stepped: sim time does not move and sub
  k runs at t0 + k (t + gap) (`photoPoll` overwrites `PhotoState::t0 / tEnd / tLast` after `startExposure`, before the
  first batch). Live: sub k starts when sim time reaches that moment. The pointing (`zEci`, `zEnu`) is the first
  sub's for every sub: the mount does not re-point between subs. A single exposure with the camera on is a sequence
  of one.
- **Registration is computed, not measured.** Each sub's mid-exposure pointing (RA, Dec, position angle) gives its
  axes; sub k is resampled onto sub 0's grid through the homography of the rotation between the two sets of axes
  (both frames are gnomonic about their own boresight), bilinear, times the Jacobian 1 / v.z^3 so flux per unit sky
  is kept. That covers alt-az derotation and a fixed mount's sidereal shift with one formula; when the corners move
  less than 0.01 px (equatorial) the sub is not resampled at all. A pixel with no source in sub k takes the running
  mean's value. `align=sensor` skips registration (star trails, a satellite-rate stack). Bilinear resampling smooths
  the noise of a resampled sub (its variance falls by up to 4/9), so a resampled stack's noise is below sigma / sqrt(N).
- **Calibration** before stacking: (ADU - pedestal) x gain - dark x t, a mosaic demosaiced bilinearly to three planes.
- **Combining.** Every sub goes into a `photo::LiveStack` (with the noise model: read noise + the pixel's level), which
  is what the viewfinder's stack shows while the sequence runs. At the end the subs kept in memory (float32, up to
  `batchBudgetMB`, 4096) are combined by `stackSigmaClip` (kappa 3, its rejected-light map) or `stackMean` (no map); `combine=live` keeps no subs; past the
  budget the stack stays the running one (`stack_live.fits`). `recombine` re-runs the combine on the kept subs.
- **The viewfinder** (`camera().setView`): electrons (the target, as before), raw (the last sub, calibrated), stack,
  rejected. The worker box-averages the chosen image to at most 2048 on the long side with its own auto levels (black = the
  median, white = the larger of 4 x (99.9th percentile - black) and 20 robust sigma, one span for the three bands: a raw
  sub shows its grain unless bright streaks cover more than 0.1% of it, and the rejected map is not stretched into its
  rounding); the frame thread uploads it to an RGBA32F image (frames drained once per sub) and `recordPhotoView` binds it instead of the
  target through `satphoto::cameraViewOverride`, with the same shader and stretch. With `sensor stretch black= white=`
  the manual levels apply to every view.
- **Files**: `<user data>/exports/photo/<sim UTC stamp of the first sub>[_n]/` holds `sub_NNNN.fits` (BITPIX 16,
  BZERO 32768, ADU; `BAYERPAT` as stored bottom-up, GBRG for an even height), `stack_sigclip.fits` / `stack_mean.fits`
  / `stack_live.fits` and `rejected.fits` (BITPIX -32, electrons; three planes for colour) and `truth.json`
  (`photo::TruthSidecar`: per sub every streak's endpoints in FITS pixels and RA/Dec at its own entry and exit times,
  V, rate, electrons collected, roster index, constellation; every drawn star and planet).
- **The header.** `DATE-OBS` is the UTC START of the exposure on the sim's clock, `DATE-AVG` the middle; **the WCS
  (TAN, CD matrix, LONPOLE 180) is the pointing at mid-exposure**, CRPIX = (boresightX + 0.5, height - boresightY +
  0.5). `EXPTIME`, `GAIN` and `EGAIN` (e-/ADU), `RDNOISE`, `DARKCUR`, `FULLWELL`, `PEDESTAL`, `BITDEPTH`, `INSTRUME`
  (the preset id), `TELESCOP` (its name), `FOCALLEN`, `APTDIA`, `XPIXSZ` / `YPIXSZ` (after binning), `XBINNING`,
  `FILTER`, `SITELAT` / `SITELONG` (east positive) / `SITEELEV` (geocentric, on the 6371 km sphere), `OBJCTRA` /
  `OBJCTDEC` (sexagesimal) and `RA` / `DEC` (degrees), `POSANGLE`, `TRACKING`, `SEEING`, `SKYMAG`, `SWCREATE` /
  `SIMVER`, `SEED`, `FRAMEIDX`; a stack adds `NCOMBINE`, `COMBINE`, `KAPPA`, `ALIGN`, `SUBEXP` and its `EXPTIME` is
  the sum.
- **Cost** (RTX 3070 Ti, 15 worker threads, Release, 2026-12-12). Worker, per 4096 x 4096 sub: simulate 49-63 ms, 16-bit FITS
  43-69 ms, calibrate 15 ms, registration test 13-17 ms (equatorial: nothing to resample), running stack 200-220 ms;
  the batch kappa-sigma clip of 20 such subs 740-910 ms; stack + map + sidecar to disk 80-185 ms. A 6248 x 4176
  (26.1 Mpx) frame: simulate 152-170 ms on 15 threads, write 54-74 ms. Frame thread: the hook (readback of the 268 MB
  target, planar copy, job copy) 98-132 ms per 4096 x 4096 sub, which is the worst gap between two frames while a
  sequence runs (120-138 ms over three runs); a display upload 24-63 ms; 44-50 ms worst gap during the 26-Mpx benchmark, which never
  touches the frame thread. At 1920 x 1080 the hook is 52 ms. Memory: 20 kept 4096 x 4096 subs are 1.34 GB.
- **Invariant: nothing here feeds back.** The target, the truth and `sensor_gate.py` are untouched: with the poll and
  the hook compiled in, `sensor_gate.py` prints the same digits in every row as before.

#### The camera's gate (`tools/harness/sensor_export_gate.py`, astropy in `build/photo_venv`)

One launch (about a minute), then astropy on the exported files; no code shared with the app. Tucson, 2036-03-20,
Sun -15 degrees, time paused. Measured 2026-12-12 (30 checks, all pass):

| Check | Measured | Limit |
|---|---|---|
| WCS, sct8 equatorial, 5 s: centroids against astropy's WCS of the truth RA/Dec (7 test stars, asymmetric) | 0.0125 px RMS, mean (+0.002, -0.003) | 0.5 px, no offset |
| WCS, sct8 alt-az with roll 37 (position angle 79.15) | 0.0120 px RMS, mean (+0.005, +0.003) | 0.5 px |
| WCS, landscape fixed 2 s, raw Bayer mosaic, green sites (155 catalogue stars to V 4.5) | 0.184 px RMS, mean (+0.004, -0.016) | 0.5 px |
| Registered stack, landscape fixed, 4 subs over 126 s (158 stars) | 0.172 px RMS | 0.5 px |
| Registered stack, smartscope alt-az, 20 subs over 10 min, field rotating (12 stars) | 0.045 px RMS | 0.5 px |
| Sidecar star pixels against astropy's WCS of their RA/Dec | <= 0.0009 px | 0.01 px |
| Noise, 512 x 512 star-free patch of a raw sct8 sub: mean | 512.3179 ADU (model 512.3158 +- 0.0041) | 4 standard errors |
| ... variance | 4.3975 ADU^2 (model 4.3942 +- 0.0121) = 2.4918 e-^2 against signal + dark t + read^2 = 2.490 | 4 standard errors |
| Saturation, a V = 2 star: 144 px at | 65535 ADU | = min(2^bits - 1, pedestal + full well / gain) |
| Stack of 20 sct8 subs, a V 1.1 satellite across sub 5 (5.5e7 e-, ridge 1534 sigma_frame): sigma-clip leaves | 1.23 sigma_frame max on the footprint (mean 0.013) | < 3 |
| ... the plain mean keeps | 79.0 sigma_frame (predicted truth / 20: 76.7) | >= 3 |
| Rejected-light map over the streak's footprint, flank level (0.116 e-) subtracted, against the truth's electrons | 0.9984 | 1 +- 0.10 |
| The streak's electrons in its own raw sub against the truth | 0.9999 | 1 +- 0.05 |
| Truth: the streak's ridge from the sidecar's line, 9 stations along a full crossing (sub-step 0.1 s) | mean -0.19 px, worst 0.26 px | 2 px |
| Truth: endpoint RA/Dec against astropy's WCS of the endpoint pixels | < 0.0001 arcsec | 0.2 arcsec |
| Every exported FITS: `verify('exception')`, required keys | ok (7 folders) | |

- The orientation statement of "Files and the four seams" (north up, east left at roll 0; roll = position angle of
  image-up through east; FITS pixel = (x + 0.5, height - y + 0.5)) is thereby checked numerically, with and without
  roll and on a 100-degree field: no flip, no offset.
- Not tested in the app: the full-well branch. On `sct8`, `smartscope` and `landscape` the ADC ceiling is below
  pedestal + full well / gain (sct8: 65535 against 66301), so a saturated pixel reads 2^bits - 1. `PhotoTool selftest`
  covers the full-well clip.
- The same sky had 11 more streaks in those 20 subs (a train of 8 in sub 6); where they cross the measured one the
  footprint is left out (72% of it is clear).
- Seen, not gated: the running stack of a colour sequence shows faint streak residue after 5 subs (a streak in the
  first subs is accepted or half rejected during `LiveStack`'s warm-up) and none visible after 20; the G-plane noise
  falls 2.15 -> 0.83 -> 0.40 e- for 1, 5, 20 subs (below 1 / sqrt(N): resampling and demosaicing smooth it).
- Open: no dark / flat / bias calibration frames (the calibration uses the known pedestal and mean dark); no hot-pixel
  rejection; the registered stack has no coverage map (uncovered pixels take the running mean); no "star-aligned"
  measurement (registration is from the pointing only); amp glow, banding, non-linearity, cosmic rays; no UI window.

### The photo mode window (`SatelliteSimPhotoWindow.cpp`, 2026-12-12)

- **Opening.** The left HUD's picture group ends in the photo mode button (`TimePhotoModeBtn`, the telescope, lit
  while the window is open) and the Photo Mode key is F (`KB_PHOTO_MODE`, slot 17, the one Star Trails had: a
  settings file's "Star Trails" binding loads as "Photo Mode" with its key). Both call `photoWindowToggle()`;
  `ui open photo` is the harness's way in. `photoChrome`, `winId = 16`; by default 400 px wide at the right edge and
  min(860, H - 130, 0.8 H) tall (400 x 614 = 31 % of 1024 x 768 at UI scale 1.15; 400 x 807 = 17 % of 1920 x 1009
  at UI scale 1.5, where the widest rows, Tracking and the View's image choice, still fit), at least 360 x 300.
- **The window owns no simulation state.** Every control calls a `PhotoState` control method or the camera
  (`satphoto::camera()`), and what the window shows is read back from them every frame: a `sensor set t=30` typed in
  the console shows in the window on the next frame, and `sensor state` / `sensor cam state` are how a script checks
  a click. `PhotoWin` (private to the .cpp, `photoWin_`) holds only what those two do not: one exposure or a
  sequence, its subs and gap, the shutter's clock, the focuser offset and mask as last set, the viewfinder and field
  frame switches, which groups are folded, the export's message.
- **It still costs nothing until used.** `photoWin_` is null until the window is first built; `photoWindowTick`
  returns at once and `photoPrefsLoad` only stores the settings' JSON. The first opening makes `PhotoState` (the
  instrument table, no GPU object) and works the target's size out with `sizeTarget()`; the GPU side appears at the
  first Start.
- **The first opening** (`PhotoWin::adopt`), with nothing configured (no `sensor` command this session, no `photo`
  block in the settings): the `landscape` instrument, the whole sensor binned (3000 x 2000 at bin 2), Tripod
  tracking, pointed at the centre of the eye view, the instruments listed. With a `photo` block: that block over
  those defaults. After a `sensor` command made the state: the state as it is.
- **Groups, top to bottom**: Instrument (the chosen one's name and "Change", which unfolds the table's instruments;
  the sensor area when the sensor is larger than 4096 px a side; aperture, focal length, field, pixel scale, sensor,
  image size), Pointing and tracking, Exposure, Sky content, Optics and seeing, Sensor, View, Export. Sky content
  holds the sources an exposure collects (stars, planets, satellites, sky background, extinction): the switches of later
  sources (deep stars, deep-sky objects, the extended scene) belong there. The PSF model (pupil / Gaussian) is not
  offered: the Gaussian is the gate's A/B, not a choice an observer has.
- **Locked while it runs.** `busy` = an exposure is accumulating or the camera's sequence is active. What defines
  the frame (instrument, area, pointing, roll, tracking, exposure, the sequence's numbers, the alignment) is shown as
  plain text then; optics, noise switches, combine, view and stretch stay live (they apply to the next sub or to
  the display).
- **A change of instrument or tracking keeps the boresight.** `pointingNow` is read first and the pointing is set
  again in the new mount's frame (azimuth / altitude on a tripod, RA / Dec on a tracking mount); typing one coordinate
  of a pair keeps the stored value of the other. "Point where I am looking" takes the eye view's centre through the
  view matrix; "Follow selected satellite" = `setTrackSat` + satellite-rate + `pointAtSat(sel, 0)`, and Satellite
  tracking without a valid satellite refuses with a line of text.
- **Start and Stop.** Start is always `camera().startSequence(n, gap, live)` (one exposure = one sub), so every
  picture taken from the window passes through the camera: there is a raw frame and a stack to look at and to export.
  "Shutter: At once" is the stepped driver (sim time does not move), "With the clock" the live one; while time is
  paused a run on the clock says that it waits. Stop = `stopSequence()` + `PhotoState::stopExposure()`: the running
  exposure ends with what it has (stepped: the sub-steps drawn; live: the time accumulated, `tEnd` pulled back to
  `tLast`) and is delivered as a shorter sub. Progress reads "Sub k of n: s of t s".
- **The viewfinder is the window's while it is open.** `photoWindowTick` sets `viewOn = switch && (exposing || done)
  && img` every frame (an exposure's start turns `viewOn` on by itself: the switch has to hold against that), and
  closing the window turns the viewfinder off; a run started from the window goes on unseen. Closing also saves the
  settings.
- **An exposure still building is shown against its own sky** (`PhotoState::liveLevels`, auto stretch only): black
  = the analytic sky accumulated at the centre so far (`bgCenter`), white = black + 200 sqrt(black), set in
  `recordPhotoView` (after the frame's sub-steps: set earlier in the frame they lag a stepped exposure by a batch
  of 15 sub-steps, a sky twice the black level) while `liveLevelsWanted`, which the open window sets.
  The target is not read back while it builds (up to 268 MB); `finishExposure`'s `autoLevels` replaces the levels
  with the image's own. Without it the first exposure of a session showed white (levels 0 .. 1 e-).
- **After the target changes** (instrument, sensor area) the camera's raw frame and stacks are another field's: the
  view goes to the sensor's own image and returns to the chosen one when a run started from the window has finished
  (`viewAfter`). "Show the stack as it builds" (a sequence only) sets the view to the live stack at Start.
- **The field frame** (`buildPhotoFieldFrame`): while the window is open and the viewfinder is not shown, the
  sensor's rectangle, a cross at the boresight and a tick towards image-up are drawn on the eye view through
  `PhotoState::basisNow` (the running exposure's basis, else the one an exposure started now would begin with) and
  `projectSkyDirToScreen`. Each edge is 24 pieces so that a part behind the eye can be dropped, clipped to the
  screen: at most 100 segments in one `UILines` element (ui.md) under the windows, nothing built when not drawn. A
  field wider than the eye's view shows only the cross. Geometric directions, as the sensor's own: the eye view's
  refraction is not applied (under 0.1 degrees above 10 degrees of altitude).
- **Nothing is written until Export.** The window makes the session with `saveSubs` off ("Save each sub as it is
  taken" in the Export group turns it on), and the frame hook makes the sequence's folder only when it saves subs
  (`runExport` / `writeFile` make it otherwise). Export = `camera().exportAll()`: the stack, the rejected-light map,
  the truth sidecar and the last raw sub; the window then shows the count and `exports/photo/<folder>`. With the
  switch off the earlier raw subs of a sequence are not in the export (they were never encoded).
- **Hot pixels** are a switch, not the instrument's: 0.02 % of the pixels at 20 e-/s (`kHotFraction`, `kHotEPerS`),
  representative of an uncooled CMOS sensor.
- **Settings: the `photo` block** (`photoPrefsJson` / `photoPrefsLoad`, called by `buildSettingsJson` /
  `applySettingsJson`): `instrument`, `mode` (`window` | `binned`), `tracking`, `pointing` (`frame` `azalt` |
  `radec`, `az`, `alt`, `ra`, `dec`, `roll`), `exposure_s`, `sequence`, `subs`, `gap_s`, `live`, `live_stack`,
  `seeing_arcsec`, `focus_offset_um`, `mask` (`none` | `bahtinov`), `shot_noise`, `read_noise`, `hot_pixels`,
  `combine`, `kappa`, `align`, `save_subs`, `view`, `viewfinder`, `field_frame`, `stretch_auto`, `black`, `white`,
  `beta`, `stars`, `planets`, `satellites`, `sky`, `extinction`. Before the window is first opened the block is kept
  as loaded and written back unchanged (no block loaded = none written, and `get photo` has nothing); after, it is
  the live state. Only the keys present are applied, so a file without the block, or with part of it, loads. The
  tracked satellite is not kept (a roster index means nothing next session): `tracking: sat` loads as equatorial.
  What defines the frame is skipped while an exposure runs.
- **Ids for scripts** (`ui click <Id>:<index>`): `TimePhotoModeBtn`; `PhotoGrp:<g>` the group headers (0
  instrument, 1 pointing, 2 exposure, 3 optics, 4 sensor, 5 view, 6 export, 7 sky content); `PhotoInstList:0` then
  `PhotoInst:<i>`; `PhotoArea` / `PhotoTrack` / `PhotoShots` / `PhotoClock` / `PhotoMask` / `PhotoCombine` /
  `PhotoAlign` / `PhotoView` `:<option>`; the switches `PhotoFrameOn`, `PhotoLiveStack`, `PhotoStars`,
  `PhotoPlanets`, `PhotoSats`, `PhotoSkyOn`, `PhotoExt`, `PhotoShot`, `PhotoRead`, `PhotoHot`, `PhotoFinder`,
  `PhotoAuto`, `PhotoSaveSubs` `:0`; the buttons `PhotoPointHere`, `PhotoFollowSat`, `PhotoStart`, `PhotoStop`,
  `PhotoRecombine`, `PhotoExport` `:0`; a number is `PhotoNumV:<n>` (click, `ui type`, `ui key enter`) with
  `PhotoMinus` / `PhotoPlus:<n>` (0 az, 1 alt, 2 RA, 3 Dec, 4 roll, 5 exposure, 6 subs, 7 gap, 8 seeing, 9 focus, 10
  kappa, 11 black, 12 white, 13 stretch). A row scrolled out of the window cannot be clicked: fold the groups above
  it first. `tools/harness/ui_lowres.py` has the window as its `photo` view.
- **Checked (2026-12-12, RTX 3070 Ti, Release).** `tools/harness/scripts/photo_window.satcmd` drives the window end
  to end in one launch (160 commands, 21 s): the HUD button's first opening (landscape, fixed, binned), two
  instruments, a 4 x 10 s sequence, the stack, the export (4 files), every group, a 60 s tripod exposure, F, then
  1920 x 1009; each click is followed by `sensor state` / `sensor cam state`. `ui_lowres.py check` passes on its
  dumps and on the `photo` view at the five sizes (310 views, no failure). "Combine again" on 6 x 5 s wide-field
  subs with satellites crossing: clip threshold 3 to 1.5 moves the rejected light from 1.2297e8 to 1.2353e8 e-,
  and Mean puts it back in the stack (mean 1995.9 to 1999.1 e-/px). A settings file with a `photo` block, the three
  old trail keys and a "Star Trails" binding on J loads: the block is applied at the first opening, the keys are
  ignored, J opens the window.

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
into `PhotoTool` (`tools/photo_tool/main.cpp`, EXCLUDE_FROM_ALL, explicit source list). The app calls it from the camera
(`SatelliteSimPhotoExport.cpp`, "The camera: frames, stacks, export").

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
  `star_counts.bin` ('SLSN'); nothing is committed and the app does not read them yet. Format:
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
- **C++ side** (`src/photo/StarTiles.h/.cpp`, no Vulkan; the app does not call it yet): `StarTiles` holds the two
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
  planetary nebulae, and calibrated emission layers for showpiece nebulae. The app does not draw them yet.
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
- **C++ side** (`src/photo/DsoModel.h/.cpp`; the app does not call it yet): `DsoCatalog` loads the JSON and finds the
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


## Subsystem: The extended scene (`SatelliteSimPhotoScene.cpp`, `sat_sky.frag -DSKY_SENSOR`, `tools/harness/sensor_scene_gate.py`; 2026-12-12)

The air, twilight, clouds, terrain, sea, city lights, aurora, airglow, Moon-lit surfaces, Milky Way, zodiacal light
and skyglow as **linear radiance in a float32 image at the sensor's projection**. Not yet added to `sensor expose`:
the interface is the five functions below and the harness command `sensorscene` (`hdoc.py sensorscene`).

- **Unit: u.** 1 u = the radiance of a white diffuser under the Sun above the air = E_sun / pi = -26.74 + 2.5
  log10(pi x 206264.8^2) = **1.075 mag/arcsec^2 (V)** = 4.01e4 cd/m^2 (`kPhotoSceneUnitMag`). The sky pass's linear
  `color` is already in u by day (zenith, Sun 45 deg up, 4.5 km: 0.105 u = 4200 cd/m^2). Electrons:
  `u x Instrument::skyElectronsPerPxSec(1.075, band)`. A 22.0 mag/arcsec^2 sky is 4.27e-9 u.
- **The eye's night is not in u.** With the eye's gains a moonless dark zenith reads 2.65e-4 u (10.0 mag/arcsec^2;
  1.81e-4 of it airglow): 62,000 x the physical sky. Every night source carries its own look gain, so the sensor
  render swaps the gains, it does not scale the frame.
- **`sat_sky_sensor.frag.spv` / `sat_sky_sensor_clip.frag.spv`** are `sat_sky.frag -DSKY_SENSOR` (+ `TD_CLIPMAP`): the
  tap sits right after the half-res cloud composite, before the eye's Milky Way / zodiacal
  blocks, exposure and tonemap, and returns early. `pc.sunDirENU.w` carries `flags + log10(G) / 16` (the variant
  re-derives sin(Sun el) from `.z`, as SKY_ENV). Every other variant is byte-identical with and without it (checked by
  SHA-1 over all `.spv`); the two shared edits are macros that expand to the old constants (`SKY_CITY_GROUND_K`,
  `SKY_NIGHT_GLOW_K`).
- **The pre-gain G.** The cloud targets are half-float (smallest step 6e-8, ceiling 65,504): a 4e-9 u night would be
  zero. The physical gain set is uploaded x G and the tap divides by G. Auto: G = 1e6 with the Sun below -18 degrees,
  else 1. The Sun's terms in the cloud march, on terrain and on the sea carry no G (the air's in-scatter is x G in the
  variant), so **G must be 1 while the Sun lights anything**: with G = 1e3 at Sun -15 the terrain renders black.
  Across 95 renders (night, Moon, twilight, city from 3 km, aurora) no pixel is non-finite or at the ceiling; the
  brightest pre-gained value is 627 (a city light, 6.3e-4 u).
- **The physical gain set** (`photoSceneApplyGains`, called just before the `CloudParams` upload): Moon light
  2.5e-6 x G of the Sun's; night-sky light on surfaces 0.003 of the full Moon's; aurora x 4.27e-8 / 0.02 x G with the
  eye's Moon dim divided out; city light on the ground 1.25e-5 u x G per unit of the night map (1.0 = 0.5 cd/m^2) and
  the clouds' city upwell by the same ratio; airglow off (it is in the background), or with flag 16 at half the
  natural zenith sky with the background giving that half up; the twilight ramp's uniforms disabled (twilight is the
  rendered scatter); white balance, TAA jitter and the orbit grade zero.
- **The background is the model the stars are gated by**, in the tap, for sky rays, x the cloud transmittance:
  `darkSkySkyMag` (natural 22.0 + the city dome) + `moonSkyBgMag` + `beamSkyRatio`, the Milky Way from its magnitude
  anchor, and the zodiacal light + gegenschein from Leinert et al. (1998) in S10 units (2.08e-11 u): 259 x (90 /
  elongation)^2.23 in the ecliptic inside 90 degrees, 147 at 135, 180 at the antisolar point, x exp(-1.5 (sin b / sin
  elongation)^2), **minus the pole's 77** (the natural sky already holds the all-sky part). The Moon's scatter in the
  air is this model, not the render: surfaces and the sea do not reflect a Moon-lit sky.
- **It takes the frame.** `photoSceneBegin` aims the camera (boresight, roll, a field of view that covers the field at
  the window's aspect, below the camera's own 0.5 degree limit), pauses time, turns sky TAA and render scale off,
  marches the clouds at full rate and restarts their history; `recordPhotoScene` (top of `recordPrePass`) draws the
  variant into an R32G32B32A32_SFLOAT image at the swapchain extent each frame; `photoSceneFinish` reads it back and
  restores everything. **The eye's picture is wrong for those frames** (physical gains, the sensor's camera).
  Alpha = the surface's distance in metres where the ray ends on terrain or sea, else -(cloud transmittance).
- **Interface** (`SatelliteSim.h`, one block): `PhotoSceneRequest {azDeg, altDeg, rollDeg, fieldWDeg, fieldHDeg,
  preGain (0 = auto), flags, settleFrames = 48}`; `bool photoSceneBegin(rq, err)`; `bool photoSceneBusy()`;
  `bool photoSceneFinish(err)`; `bool photoSceneResample(outW, outH, fieldWDeg, fieldHDeg, std::vector<float>& rgba)`
  (gnomonic, bilinear, row 0 at the top, rgb in u); flags `kPhotoSceneEyeGains` 1 (the eye's own linear value: the
  radiance probe), `NoBackground` 2, `NoMilkyWay` 4, `NoZodiacal` 8, `Airglow` 16. Cost at 1280 x 720 (RTX 3070 Ti):
  16-18 ms per frame (22 looking along a cloud deck), 15-20 ms to read back; 48 frames = 0.8-0.9 s per call.
- **Narrow fields** hold numerically to 0.01 degrees (a Moon-lit cloud reads 1.37 / 1.29 / 1.20 / 1.21e-6 u at 11.8 /
  0.79 / 0.1 / 0.01 degrees; a Moon-lit cumulus 1.49 / 1.45 / 1.47 / 1.56e-6 u at 11.8 / 1.28 / 0.79 / 0.1). What
  breaks first is the cloud march's per-pixel dither: 20 / 16 / 10.5 % rms grain on a Moon-lit cumulus at 8 / 48 / 160
  frames at 0.79 degrees, and no cloud structure below about half a degree (a 0.1 degree field of cloud is grain).
  Terrain 150 m away is smooth below 0.1 degrees. The mean is settled by 8 frames.
- **Gate** (`python tools/harness/sensor_scene_gate.py`, one launch, 30 s): the rendered zenith against `stars
  skymag`, limit 0.2 mag. Measured: moonless dark site 21.951 against 21.972 (-0.021); full Moon 82 degrees up 17.984
  against 18.134 (-0.150, all of it a cloud of transmittance 0.991 left at coverage 0: 2.4e-8 u with `bg=0`); Phoenix 17.239
  against 17.233 (+0.005). The Sun -12 row is information only: the render reads 16.2 where the model's twilight ramp
  says about 21.1 (4.85 mag apart). A fit of the ramp to the render closed it to -0.004 but made the eye view lose its
  stars at dusk (zenith limit at Sun -12: 7.0 to 2.4), so it is not applied; see "Open".
- **Per source, measured** (clear sky unless said; reference values from the literature as remembered, not looked up):
  - Moon-lit snow, Moon 42.8 degrees up: 1.41e-6 u = an albedo of 0.83 under 2.5e-6 x sin(el). Moon-lit desert, Moon
    77 degrees up: 3.8e-7 u (albedo 0.16). Moon-lit cumulus tops, Moon 56 degrees up: 0.8 to 2.2e-6 u, patch mean
    1.7e-6 (reflectance 0.82).
  - City lights from 3 km over Phoenix (a 6 x 3.5 km footprint): mean 0.11 cd/m^2, median 0.009, 99th percentile
    1.4, brightest pixel 25 (VIIRS-class city cores average 0.1 to 0.3 cd/m^2).
  - Aurora from Coldfoot: Kp 7 with a substorm 4.6 to 6.4e-8 u in the bright forms (10 to 13 kR of 557.7 nm, IBC II;
    a G3 storm's brightest forms reach IBC III, 4.8e-7 u); Kp 9 2.4e-8 (the oval has moved south); Kp 0 9e-10.
  - Airglow with flag 16: 2.0e-9 u rendered at the zenith (target 2.13e-9), total 22.00 against the model's 21.95;
    at 15 degrees the rendered layer is 2.8 x its zenith value (van Rhijn x extinction) and the sky reads 21.30, about
    0.65 mag brighter than the flat-background default.
  - Milky Way toward the galactic centre, 41 degrees up: 1.19e-8 u = 20.9 mag/arcsec^2 (21 expected).
  - Zodiacal light on the Sun's vertical, Sun -20: 19.54 / 21.04 / 22.23 mag/arcsec^2 at 30 / 60 / 90 degrees
    (the table less the pole: 19.1 / 20.8 / 22.1 above the air; the 30 degree point is 10 degrees up); gegenschein
    2.0e-9 u (103 S10: 2.1e-9). The eye block's shape through a magnitude anchor read 22.0 / 21.8 / none.
  - Clouds on a moonless night over open ocean: 1.1e-9 u against 6.8e-9 for the clear sky beside them (dark clouds,
    as it should be). Over Hawaii's island they read 2.1e-8 u, three times the sky: not traced (the towns' upwell?).
- **Open**: the rendered twilight scatter is 10 to 30 x the real one (twilight illuminance tables, as remembered),
  disagrees with the sky-brightness model's twilight ramp by about 5 mag at Sun -12, still doubles the natural sky at Sun -18
  (4.4e-9 u at 55 degrees from the Sun at -20), and shows contour bands in a stretched frame; the clouds' own twilight
  light is quantised by the half-float below about 1e-6 u (Sun -13 to -18, G = 1); the aurora's skyglow gate in
  `cloud_march.comp` is still the eye's; the Moon's and Sun's discs, the Moon glitter on the sea and lightning are
  the eye's values / G (not physical); the render is at window resolution, so a sensor wider than the window is
  upsampled; nothing dims the eye's view while a render runs.
