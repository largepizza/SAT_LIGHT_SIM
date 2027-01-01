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
  hooks are `recordPhoto` (in `recordCompute`, after `recordSatStats`), `recordPhotoView` (in `recordPostPreUiDraw`,
  after `recordPreUiCopy` and under the UI, so the exposure meter and turbulence warp never see it) and `destroyPhoto`.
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
- At most 4096 on the long side (3200 in the browser build: a page has 4 GB in all, and one 4096 x 4096 exposure takes
  1.2 GB of it: readback, planes, calibration, display). `mode=window` is a crop at native scale (offset `dx`, `dy` in native pixels);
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
  bilinear. A kernel row maps to an image row: angles (vanes, spikes) are from image +x towards image +y, DOWN.
- **Roll: the spider belongs to the tube, the sensor turns under it.** `vane_rotation_deg`, the struts' normals, a
  mask's rotation and the aberrations' axes are the tube's, given for roll 0. `sensor point roll=` (the position angle
  of image-up) rotates the camera on the tube, so on the sensor they turn by +roll in kernel angles (clockwise on
  screen), the way the sky itself turns: `PsfModel::setRoll` (called by `refreshPsf`) is part of the build key and
  `buildAll` adds it to the vanes, struts, mask and Zernike terms (cos / sin pairs turned by m x roll); the far-wing
  spikes come from the rebuilt library. A lens's iris turns with the camera body: its sunstar keeps its angle on the
  sensor. On an alt-az mount the
  tube and the camera turn together against the sky during an exposure: spikes stay fixed on the sensor while the
  stars trail around the field centre, which is what the constant kernel already draws. A new roll is a new build
  (0.2-0.6 s, off the frame thread).
- **The tier is `GpuSensorInst::flux.a`** (32 bytes as before; `pushInst` hands the segment to `pushPsfInst`):
  > 0 a Gaussian of that sigma; -1 **core**; -2 **wide**; <= -16 **far wings** out to (-a - 16) px.
  - Core: F x the **core residual** inside a box of 1.75 FWHM (`BandKernels::cHalf`: `sct8` 23 px, `newt8` 13 px;
    never under the library's core, at most 31 px; `core_box_px`), in TRUE fractions of the PSF, plus the source's
    share of the exposure's **smooth wing** (next bullet). Residual = the true kernel - the smooth wing as a source at
    a cell centre receives it; every sub-pixel phase is scaled to sum 1 - the wing's fraction (the scale is 1 to
    ~1e-3: the residual is ~0 at the box's edge), so residual + wing is exactly the source's electrons wherever it
    sits. A residual texel can be slightly negative at the box's rim (bilinear cells over a convex profile); the wing
    brings it back above zero when the exposure ends.
  - Wide: F x the whole kernel out to the wide kernel's edge in TRUE fractions of the PSF
    (coreFraction x core + wingFraction x wide, one texture, not renormalised to 1): the image is the library's
    kernel to float32, and the star's electrons inside the wide box are F x (coreFraction + wingFraction)
    (`sct8` at 2 arcsec: 0.9940; the other 0.60 % is beyond the box and is what the far wings draw part of).
  - Far wings: beyond the wide box, F x halo(r) per arcsec^2 x the pixel's area + per spike F x lineDensity(u)
    per arcsec x a Gaussian across the spike (FWHM `spikeWidthArcsec`) integrated over the pixel's width, both
    read from a 96-entry table of ln(value) over ln(r) (a power law interpolates exactly). Zero where the wide
    kernel already put the light, faded to zero over the last fifth of the reach. At most 12 spikes (the
    brightest of the library's).
- **The invariant: every source of a frame has the same encircled-energy curve and all of its electrons, whatever tier
  drew it.** A tier only decides at what resolution the light beyond the core box is drawn. Gated
  (`sensor_psf_gate.py`, part F): one star at a time over V 4-21 on `sct8` (obstructed) and `newt8` (vanes), the
  fraction of the hand-count electrons inside r = 3, 5, 10, 24 px differs between tiers by at most 0.26 % on `sct8`
  and 0.44 % on `newt8` (limit 0.5 %), and the frame total is within 0.006 % / 0.07 % of the hand count (limit 0.1 %).
  Before (2026-12-12 morning) the core tier put all of a star's light inside the library's core box: a V 18 star on
  `sct8` 10 s read +12 % in r = 3 px, +8.7 % in r = 5 px against a V 14 one, and a wide-tier star's frame total was
  0.6 % short.
- **The smooth wing** (`PsfGpu::wingDeposit`, `PhotoState::psfWingFlush`): a core-tier source's light outside its
  residual, and a wide-tier source's light beyond the wide box when it draws no far wings, are not drawn per source.
  Each is summed into a grid of 4-px cells (`kWingQ`; bilinear for a point, a sample every 2 px along a streak)
  covering the target + 256 px on every side, one grid per kind and band, on the CPU as instances are queued. When
  every source of the exposure is in (`recordPhoto`, before it ends the exposure) each grid is convolved with its
  kernel and the sum goes into the target as ONE scaled image layer holding the cells themselves (`layerCreateScaled`,
  s = 4, the cells' phase; since 2026-12-12 the add blends them bilinearly on the GPU, where the CPU used to build and
  upload a target-sized image; the far remainder's 16-px cells are a second scaled layer). A cell that is not finite
  is dropped, counted in `psf.wing.nonfinite` and logged (see "The flush keeps the frame finite" below). Kernels (per band, 129 x 129
  cells = 256 px reach): `k1` = the true kernel outside the core box and a plateau under it (min(kernel, the
  brightest pixel just outside the box)); `k2` = the part beyond the wide box only. Beyond the wide box both take
  the library's halo table scaled so the kernel sums to exactly what the box does not hold (the spikes' and the
  field beyond 256 px folded in: 0.60 % of the light on `sct8`). Up to 1024 non-empty cells are stamped directly
  (a handful of stars); more go through one radix-2 FFT per grid and band (`PsfFft2D`, the kernels' spectra
  kept per build as complex float32): 1024^2 for a target up to ~3600 px, 2048^2 above.
  Measured: one to five stars (stamped) 35-63 ms on a 4096^2 target, nearly all of it the bilinear upsample and the
  layer's upload; a star field through the 2048^2 FFT 0.25-0.55 s on one band (`sct8`: 0.51 s on a 47,000-star M27
  field at 300 s, whose exposure takes 1.6 s against 0.7 s with `wing=0`), 1.9-3.1 s on M13 with `research1m`
  (28,492 wide-tier stars), 1.2-1.3 s on `landscape`'s three bands at 4096 px and 0.31-0.46 s on its 3000 x 2000
  frame (1024^2).
  In a live exposure the wing arrives when the exposure ends. Why 4 px and 1.75 FWHM: with a 15-px box the wing just
  outside it falls 12 x per cell and the cells move 0.8 % of the light across r = 10 px; from 1.75 FWHM the worst
  encircled-energy error over sub-cell positions is 0.17 % (`sct8`) / 0.09 % (`newt8`) in a model of the split.
  `sensor psf wing=0` leaves the layer out (an A/B: the wing's light is then missing).
- **Encircled energy is exposed**: `PsfModel::encircledEnergy(radiusPx, band, fracX, fracY)` (`PhotoState::
  psfEncircled`) = the fraction of a source's electrons in the pixels whose centre is within r px of it, for a source
  at (fracX, fracY) of its pixel: the number an aperture reads, so 1 / it is the aperture correction. `sensor psf
  ee=3,5,10,24 [phase=fx,fy] [band=i]` returns it; `psf.bands[].ee` in `sensor state` and every dump's sidecar holds
  the curve at a pixel centre (r = 1 ... 256 px). `sct8` at 2 arcsec: 0.416 / 0.722 / 0.939 / 0.982 at 3 / 5 / 10 / 24
  px, 0.9933 at 64; `newt8`: 0.795 / 0.926 / 0.964 / 0.983. The Gaussian's is its continuous integral.
- **Which tier** (`pushPsfInst`): an instance is wide when the brightest pixel a core-tier draw would leave to the
  smooth wing (the plateau, `wing_plateau`: `sct8` 8.1e-5 of the light, `newt8` 1.8e-4) passes the floor over the
  exposure: `e x plateau x pile >= floor`, where `pile` is how many like it land on one pixel: exposure / dt for a source that stays put (`pushInst`'s new `dt`
  argument: a batch for a tracked star, else one sub-step), at most wingLine / L for one that moves L px per
  instance. The far wings reach the last table radius where halo + the brightest spike's ridge is above the floor.
  With the larger core box the threshold is ~7 x higher than when the test used the library's wing peak (`sct8`
  60 s at 21.5 mag/arcsec^2: 2,090 e- against 286 e-), so fewer instances pay for the 129-px kernel.
- **What a far-wing star leaves undrawn** is the halo past its reach (it fades over the last fifth; below the floor by
  the reach's definition): 0.38 % of a V 4 star on `sct8` and 0.22 % on `newt8` (10 s) before it was added. It is
  added with the smooth wing: per place and reach (`PsfGpu::farRes`, at most 512 entries) the halo x (1 - the fade)
  outside the wide box at the centres of 16-px cells, bilinear to the target. Past 512 entries (or with `wing=0`) the
  light is only reported, as an estimate from the halo table: `psf.wing.beyond_far_reach_e`. The spikes' own remainder
  past the reach is not added.
- **The flush keeps the frame finite**: a non-finite halo-table value, far-remainder entry or cell, or grid cell is
  dropped, counted in `psf.wing.nonfinite` and the first of the exposure logged with its inputs
  ("photo: PSF wing flush: non-finite ..."). None is expected; `sensor_sky_gate.py` wants 0 over every exposure and no
  NaN / inf pixel in any dump. Why: `lnInterp` looked the halo table up with `(float)x`; at r = 4096 px the
  radius is the table's last entry (`rMax` = 4096 x plate), and when the float rounded up onto it while the double
  was below, the index ran one past the table. The far remainder then held a ring of NaN 16-px cells at 4096 px
  around each far-wing star, in some runs only (the plate scale's last digits). The lookup now compares in double
  and clamps; the guard stays for anything else.
- **The floor is tied to the frame's noise**: `floor_sigma` (0.1, `setPsfFloor`) x sqrt((sky + dark) x exposure +
  read noise^2) per pixel, the sky at the boresight when the exposure starts (`beginPsf`). `PsfModel::
  wideFluxThreshold()` returns the point-source electrons at that floor.
- **The cost is bounded by a budget** (`setPsfBudget`, 6e8 pixel x tap evaluations per exposure for the wide tier
  and as much for the far wings), shared out per batch. Each batch's wide candidates are binned by brightness over
  the floor; `endPsfBatch` (once per frame) raises the threshold to the smallest power of two at which a batch
  fits its share, and a batch never spends more than twice its share. A candidate over the threshold is drawn as
  core (residual + smooth wing: the same encircled energy and total, only its wing's fine structure is at 4 px) and
  counted in `tiers.demoted`; far wings over their share are skipped (`far_skipped`: the smooth wing's outer part
  then carries that light). An instance that covers more than one batch (`dt` > the batch's time: a static source
  the sky provider draws once for the whole exposure) is charged `batch time / dt` of its cost, so the exposure's
  budget bounds such sources and not the share of the batch they arrive in.
- **`pushInst`'s `dt` is the time the instance covers** and the tier test piles `exposure / dt` instances on a pixel:
  a caller that draws a source once for the whole exposure passes the exposure (`SkySource`,
  `SatelliteSimPhotoSky.cpp`: `T` for a static source, the batch's time for one segment per batch). Until 2026-12-12
  the provider passed nothing (one sub-step): a tracked 300 s frame judged every catalogue star 600 times too bright.
  On an M27 field on `sct8` every star was a candidate for the wide kernel, the threshold scale went to 32,768 and
  45,363 of the 47,172 were drawn as bare core stamps, all but those that arrived first (white squares at a deep
  stretch; 536,429 demoted on the sky gate's M13 frame). The same M27 frame now draws 2,771 wide, 19 with far wings,
  none demoted.
- **No stamp edge.** A core-tier source's box does not show at any stretch: its residual falls to ~0 at the box's edge
  and the wing runs through it. Gated (`sensor_psf_gate.py` part H, `sct8` 10 s): a V 15 star just under the wide
  threshold (1,650 e- against 1,859) differs from the whole kernel by at most 0.023 sigma of the frame's pixel noise
  at the rim of its 23-px box and out to 64 px (limit 0.1 sigma, the floor); a V 11 star that `budget=0` forces
  into the core tier (35 x the threshold) has a mean jump of -0.09 sigma across the box's edge, and the wing's
  4-px cells differ from the kernel by at most 10.5 % of the kernel's value at the rim (0.9 sigma; limits 0.25
  sigma and 20 %). A wide-tier star without far wings has its light beyond the 129-px box on the 4-px cells: the
  join is a ramp +-4 px wide, under the floor by the tier test (0.03-0.04 e- = 0.01 sigma on the M27 frame; it shows
  only in a noise-free dump stretched from the sky level). A far wing the budget skipped leaves the same ramp
  above the floor.
- **The sweep is the midpoint rule**: n stamps along the segment, each depositing 1 / n. Flux is exact at any
  speed (every stamp deposits its whole share). The spacing is 1.25 x sqrt(sigma^2 + 1/12) px with sigma the
  Gaussian estimate (`Instrument::psfSigmaPx`, the smallest over the bands), the same rule as phase 1. The error
  is only ripple along the streak at the stamp frequency: the PSF's MTF there. Diffraction is band-limited at
  D / lambda and the spacing is 0.53 lambda / D or finer, so an optics-limited core has none; Moffat seeing leaves
  about 3e-4 of the level; an instrument whose blur and seeing are both far under a pixel shows the pixel box's own
  side lobes, a few per cent: `landscape` is one (sigma 0.29 px binned 2: its 600-s fixed trails, drawn as a few
  long segments, rippled 1.3 sigma along their length against the same trails drawn per 0.5-s sub-step). So since
  2026-12-12 an undersampled PSF's spacing is held to max(0.25, 1.25 sigma) px (`coreStampPx`; 0.36 px for
  `landscape`, was 0.51), and `psfStamps` makes the step along the segment's major axis a whole fraction of a pixel
  (1 / m, never longer than the spacing): stamps 1 / m px apart along x sum to the same light at every sub-pixel
  phase of a pixel-integrated kernel, which takes the ripple of a near-horizontal or near-vertical trail to zero and
  cuts a diagonal one's 3 to 10 x (a numeric check with a Gaussian of 0.12 px: 3.8 % -> 0.1 to 0.4 % at 0.36 px).
  The far wings use stamps 0.6 spike widths apart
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
  mask's outer diffraction orders stop at the wide box (64 px on `sct8`) and continue as plain spikes. A core-tier
  source's wing is at 4-px resolution: its spikes are soft, and beyond the wide box it is the halo's shape with the
  spikes' energy in it (below the floor by the tier test, exact in total). The smooth wing lands at the end of the
  exposure, so a live viewfinder shows core-tier sources without it until then. An instrument one of whose bands
  has no wide kernel draws no smooth wing at all (none of the presets). Far wings of a moving source are point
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
| Trail 40 s, 157 px per sub-step, wide tier (far wings off), the whole frame | -0.0018 % | 0.1 % |
| Trail 40 s, core tier, the whole frame | -0.0000 % | 0.1 % |
| `newt8` spikes: 4 found, worst angle from 0 / 90 / 180 / 270 | 0.008 deg | 1 deg |
| `rubin` spikes: 4 found, worst angle from 45 / 135 / 225 / 315 | 0.081 deg | 1 deg |
| Faint (V = 18, core tier) star's electrons over the whole frame, corner / centre | -0.0000 % of 10.4096 | 0.1 % |
| Tier invariant, `sct8` V 4-21 one star at a time (far, far, wide, wide, core, core, core): fraction inside r = 3 / 5 / 10 / 24 px, largest difference between stars | 0.093 / 0.162 / 0.261 / 0.050 % | 0.5 % |
| The same on `newt8` (far, far, far, wide, core, core, core) | 0.281 / 0.413 / 0.439 / 0.033 % | 0.5 % |
| Frame total / hand count, worst star, `sct8` / `newt8` | -0.0064 % / -0.0684 % | 0.1 % |
| Spikes at roll 30 / 90 against vane angle + roll, `newt8` | 0.036 / 0.008 deg | 1 deg |
| Spikes at roll 30 / 90, `rubin` | 0.068 / 0.081 deg | 1 deg |
| A star 0.09 deg north found at kernel angle roll - 90 (four frames) | 0.0000 deg | 0.3 deg |
| Stamp edge, core-tier star at the wide threshold (V 15, 1,650 e-): image - whole kernel at the 23-px box's rim and out to 64 px, worst pixel | 0.023 sigma | 0.1 sigma |
| Stamp edge, V 11 star demoted by `budget=0`: mean jump across the box's edge; worst pixel outside it | -0.093 sigma; 10.5 % of the kernel at the rim | 0.25 sigma; 20 % |

- The centroid rows prove the kernel sits on the source at both phases; they do not test an asymmetric offset
  (0.3, 0.7), where the bilinear step between the three phases per axis is what is being trusted.
- **`sensor_gate.py` with the pupil PSF** (same day; every row passes): star V = 10: r = 24 px holds
  0.9816 of its light, +0.0000 % against the hand count x the model's encircled energy (limit 0.2 %; the script asks
  `sensor psf ee=24 phase=0,0`); equatorial 60 s star -0.0072 %, fixed 10 s trail -0.0040 % and the satellite streak
  -0.0079 % over the whole image (-0.53 %, -0.60 % and -0.34 % when the light beyond the wide box was not drawn);
  sky -0.0014 %; the two lengths -0.0091 px and -0.62 px (limit 1 px).
- **`sensor_sky_gate.py` runs on the pupil PSF**: its aperture rows expect the hand value x the model's encircled
  energy (`ee_of`: `psf.bands[].ee` of the dump's sidecar). Photometry rows +0.025 to
  +0.034 % (limit 0.5 %; -1.93 % against the bare hand value), Barnard's star in r = 10 px +0.047 % of 0.9388 of its
  light, M13 -0.009 %. A row holds the budget's threshold scale at 1 over its 16 tracked frames (limit 8).
- **The PSF on smooth light** (`PhotoState::psfConvolveImage(planes, w, h, rx, ry, rw, rh)`): a provider's raster,
  in `layerCreate`'s layout, is convolved in place per band with the PSF's core kernel before it becomes a layer: the
  whole-pixel kernel at the centred phase inside the core box (seeing + diffraction + lens blur; `sct8` 23 x 23 px
  holding 95 % of the PSF), scaled to sum 1. The wide wings and spikes are left out (on smooth light they move ~5 %
  of it by tens of pixels: that is the stated error against the full kernel). The rectangle's edges reflect and its
  sum is restored to float precision, so boxes packed into one raster do not leak and the electrons a provider
  reports are unchanged. A band whose kernel has over 90 % in its central pixel is left alone (the PSF is under a
  pixel). Bounded: the full 2-D kernel while pixels x taps <= 4e8 (8 threads), else the kernel's two marginals in two
  passes (exact for a Gaussian; `psf.smooth.separable_error_of_peak` is the largest difference between the kernel and
  the product of its marginals over its peak). The deep-sky provider calls it in `Sky::rasterSmooth` (the union box
  of a static field, each object's box of a moving one) when `PhotoState::psfSmoothLight` (`sensor psf smooth=0|1`,
  default on). Gated in `sensor_sky_gate.py` on M57 (`sct8`, 60 s, 2 arcsec): the frame's deep-sky electrons with
  the PSF against without +0.0000 % (limit 0.01 %); the frame against the unconvolved one convolved in Python with
  PsfTool's kernel (23 px, symmetric edges): worst pixel 1.9e-5 % of the peak, where the PSF itself moves a pixel
  by up to 12 % of the peak. Cost: 11 ms for M57's raster, 0.16-0.24 s for a field of larger objects, 0.68 s on the
  `landscape` twilight frame, where a fixed mount redraws 654 rasters (one per object and batch).
- **Cost**, `landscape` whole sensor (3000 x 2000 at bin 2), fixed, 30 s at 0.5 s, twilight (Sun -15 deg), az 250
  alt 50: 19,788 satellite streaks, 1.08 M segments, 0.68 M star instances. Gaussian 394 ms; pupil 583 / 597 ms
  (two runs, same launch): 1,681,764 core, 78,448 wide, 150 far-wing instances, 1,019,725 candidates demoted by
  the budget (threshold x 64). The 4096 x 4000 window on the same sky (16,399 streaks): 408 ms against 460-478 ms.
  This is not the 27,844-streak frame of the phase-1 table (its time and pointing are not recorded).
  2026-12-12, after the sky provider's catalogue stars and objects joined this frame (4.72 M core instances, 654
  object rasters; the Gaussian frame itself now takes 17.7 s at 4096 x 4000 and 23.6 s on the whole sensor): pupil
  18.6 / 19.0 s (+5 to +7 %) and 24.2 s (+2.6 %); of that the smooth wing is 1.2-1.3 s / 0.31-0.46 s and the
  smooth-light convolution 0.68 s. 1,727 wide, 139 far-wing instances, 19,249 demoted (threshold x 8).

- **Compute path** (`sensor set accum=compute`): `sensor_psf_gate.py --accum compute` passes every row with the
  blend path's numbers (2026-12-12). The smooth wing and the convolved rasters are image layers: the image-add pass
  puts them in on this path.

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
- **A "striped" wide streak is a formation, not the sweep** (checked 2026-12-12, issue_20261212_174412 shot 6, landscape
  bin 2, 1 s fixed): the 30 x 14 px object with 4-5 stripes along it is ten SpaceX Starmind X-ring satellites
  (`cluster_size` 10 on a 1.5 km ring, data/constellations.json; consecutive ids 1403937-1403946, V 1.22-1.24 each),
  2-5 px apart at 380-750 km, each its own 1-px streak (`sensor sats n=400`, x 728-740). A single bright streak of the
  same frame (Reflect Orbital, 148k e- in R, 14 px long) sums to 9,700 e- per column within 0.6 % along its length:
  the swept stamps are smooth.

### Video (`SatelliteSimPhotoVideo.*`; 2026-12-21)

- What it is. `satphoto::photoVideo()` is the control surface of the window's Video group and of `sensor video`:
  exposures one after another in sim time, straight into an MP4 (the Video export's encoder). `photoVideoPoll` takes
  photoPoll's place while a run goes (Idle, Meter, Run, Drain); a worker thread resamples, stacks, displays and encodes.
- Time. Sub k starts at T0 + k x step: the run holds `timePaused` and sets the clock before each exposure, and puts it back at
  the end. From orbit (follow mode) the observer is placed later in the frame than photoPoll runs, so the exposure starts one
  frame after the clock; the same after a step over 600 s. **Before the first exposure the run waits for `launchesSettled()`**:
  after a jump of the clock the launches' satellites are built in the background for seconds, and a video begun then
  missed some of them in its first frames (another run of the same script did not).
- The stack is made of the exposure's noise-free electrons, one exposure's grain is added after it. A lighten stack of noisy
  subs climbs with their number; this one has no such bias. Tail: the light above the new sub decays by
  exp(-ln 50 x step / tail) per sub. Add: what each sub has over the darkest one seen at that pixel, summed on top of it.
- Read-back: the target is copied into a ring of host buffers by the frame's own command buffer (`recordPhotoVideo`);
  nothing waits for the GPU, no CPU copy, truth list or auto levels are made.
- What a run keeps between exposures (`PhotoState::videoRun`; every owner checks it, a normal exposure is unchanged): the star
  query, starlight and deep-sky layers (`Sky::Keep`), the nebula raster (within 0.25 px or its margin), the city lights and the
  scene layers while the scene render is reused (`scene=`: 60 s of sim time for trails, every frame for a time-lapse).
  `layersGen` counts `layersReset()`: a kept layer of an older generation is gone.
- Size. `cropAspect` cuts the target to the video's shape about its centre; it is binned as far as it still has the video's
  pixels (`windowBin` in window mode: the same field).
- Levels are frozen from the first frame. Night: black at a tenth of the sky, the sky at `sky` (0.15), white where the frame's
  brightest thousandth lands at 0.9, an asinh between, each band's sky offset subtracted (the trails keep their colour). Its
  unit is the sky, or 4 sigma of the grain where the sky is under the noise (video-rate exposures). `skye` + `white` replace
  both measurements: levels that repeat from one video to the next.
- `source=eye`: the app's frames before the UI (`recordPreUiCopy`), decoded to linear light and averaged over the shutter's
  `samples`, the eye's auto exposure held. It is display light, not photometry. 4 samples show separate ghosts of fast fragments.
- Settings on disk: while a run borrows the exposure, binning and pointing, `photoPrefsJson` returns the block kept at its start.
- Collisions (`CollisionSource`): from `kCollVis`, the projectile's approach as a point (its own photometry) and the flash with the
  eye's light model, integrated over each batch. An exposure does not draw satellites' shapes, the micro-debris glitter or the
  dust of a tracked run (which uses the sky model, not the scene render): the eye source has them.
- An engineering camera rides a ring neighbour (`follow sat= offset=0,0,12`, then `camera look sel` on the target). Fragments strike
  other members within seconds; when they hit the ridden one it tumbles and its panel fills the frame with flat grey. Check
  that `follow sat=` does not answer "(dead)" at the clip's end time, in the same app state: which member is struck, and when,
  changes with the other breakups staged (415778 lived 6 s with seven more staged, 4.1 s with its ring's hit alone).
- Cost (1920x1080, landscape lens, 2040 roster, RTX 3070): 0.25-0.32 s per one-second sub, ~0.55 s at 4K, 1.7-2.7 s per 10-s time-lapse exposure (each renders its scene),
  0.11-0.13 s per real-time sensor frame, ~0.2 s per eye frame of 12 samples; `sensor cam seq` took ~2.3 s at 1500x1000.
  What is left is mostly the PSF's smooth wing (30-110 ms by target size) and the frames an exposure takes to travel.

### Sky background (`sensor_bg.vert` / `.frag`)

- `starSkyLum(bearing, mu)` (linear `10^(-0.4 B)`) in each band's colour ("The sky's colour" below) on a 33 x 21
  grid over the target, at the batch's mid-time, times `skyElectronsPerPxSec(0)` x the batch's seconds x cos^3 of the field angle (a flat sensor's pixel
  subtends less sky off-axis), drawn additively as interpolated triangles. Below the horizon the horizon's
  value is used. `sensor set sky=<mag>` replaces the model with a set brightness.
- `starSkyLum` reads this frame's `starSky_` terms: a stepped exposure's sky is the sky at its start.
- The analytic sum at the target's centre is kept (`background_expected_e`).
- The grid is drawn only when the rendered scene is not in the exposure (`scene=0`, `bg=1` with a set `sky=<mag>`,
  or a render that could not start): with the scene in, the same model is inside the render and the grid's sum is
  kept as the expected value only ("The scene in an exposure").

### The sky's colour (`src/photo/SkySpectrum.*`, `tools/harness/sky_spectra.py`; 2026-12-12)

- **Every `starSkyLum` term has its own spectrum** and reaches each band through it; the V levels are untouched.
  `SatelliteSim::starSkySplit` returns the terms (natural, city, Moon, beams from `starSky_` and the beam lines of
  `starSkyLum`; twilight = the sum less the others, so a change to the twilight term follows by itself).
  `PhotoState::skyLumBands` = total + sum over terms of (f_term,band - 1) x term: a band whose factors are 1 (V)
  gets `starSkyLum` exactly. Used by the flat grid, `background_expected_e`, the limit (`Sky::Limit::skyRate`, so the
  limiting magnitudes) and the PSF noise floor (band `pb`'s own rate). A set `sky=<mag>` stays a zero-colour sky.
- **A band factor** is 10^(-0.4 (m_band - m_V)) of the term's spectrum, each magnitude against the band's own
  zero-colour reference (Vega's photon spectrum through the Bessell zero points for the Vega bands, a flat f_nu for
  g, r), integrated on a 1-nm grid (300-1100 nm) through `bandResponse` (the colour sensor's R / G / B curves when
  `bayer`). Mono V (and a mono "G") is exactly 1. `PhotoState::skyColourRefresh` keeps the factors per instrument
  bands and per 0.25-degree place; `sensor state` -> `sky_colour` (`terms`, `sun`, `lamp_led`, `lamp_cool`).
- **The spectra** (photons per nm; sources as cited in `SkySpectrum.cpp`):
  - natural: zodiacal light + starlight as a solar spectrum, 0.10 photons s^-1 m^-2 nm^-1 arcsec^-2 at 550 nm (about
    half of B and V, Noll et al. 2012 A&A 543 A92 Sect. 3.3); the airglow continuum (their Table 2: 0.080 at 543 nm;
    the shape elsewhere assumed); the airglow lines at their Table 2 means (solar cycles 19-23): [OI] 557.7 190 R,
    Na D 43 R, [OI] 630.0 + 636.4 190 R (3:1), O2 864.5 320 R, OH (6-1)..(6-2) 3200 R (split by band as assumed) +
    (7-3) 882 nm 1100 R. Its colours B-V 0.79, V-R 0.80, V-I 1.83 against Patat 2003 (Paranal: 1.03, 0.74, 1.90) and
    Benn & Ellison 1998 (La Palma: 0.80, 0.90, 1.90); its own V (21.64) is not used.
  - city: the eye view's lamp mix at the observer (`lampMixAt`: `cityStyleWeights` + `kCsLamp` at the regional mean,
    density 0.5: LED share 0.725 + the style's offset, clamped) as luminance shares of high-pressure sodium (the
    self-reversed D band + 568.8 / 615.4 / 498.3 / 466.7 / 819.5 nm lines), 4000 K and 5000 K phosphor LEDs (pump +
    phosphor, fitted to the Planckian locus in the colour bands) and a 4200 K metal halide; x the air's scattering,
    0.5 lambda^-4 + 0.5 lambda^-1.3 at 550 nm (assumed: Rayleigh and aerosol about equal for a city's zenith).
  - twilight: the Sun x lambda^-4 x the Chappuis band (5.2e-21 cm^2 at 602 nm, sigma 55 nm) through 300 DU at an
    ozone air mass of 10 (assumed): B-V -0.61. Its V level is starSkyLum's (refit elsewhere).
  - Moon: the Sun reddened by the lunar albedo (B-V 0.92) x the same scattering: B-V 0.17. Beams: the Sun x it.
- **Daylight-balanced colours** (colour lens R : G : B over the Sun's, G = 1): natural 1.35 : 1 : 0.80 (warm, red
  airglow and OH); Phoenix's skyglow (LED share 0.78) 0.97 : 1 : 1.05, its zenith (17.23 mag/arcsec^2) the same;
  Sao Paulo's (LED 0.48) 1.07 : 1 : 0.77; all sodium 1.28 : 1 : 0.20; Moon 0.81 : 1 : 1.31; twilight 0.46 : 1 : 2.3.
- **The eye's city dome has the sensor's skyglow colour** (2026-12-12, branch photo/domecolour, the user: "make the
  city glow follow the lamp mix"). sat_sky.frag's dome (`accumCity`, `cityGlowFront`) is `cloud.cityGlowTint` x 0.758:
  `photo::cityGlowRgb(photo::lampMixAt(observer))` = the city term's colour-lens R / G / B factors over the Sun's
  (exactly the daylight-balanced hue a colour frame shows), at luminance 1; 0.758 is the luminance of the fixed sodium
  orange (1.0, 0.72, 0.42) it replaced, so the dome's brightness is unchanged. One source: the same `lampMixAt` and
  0.25-degree cell as `skyColourRefresh` (`SatelliteSim::cityGlowTint`, cached per cell; `sensor state` ->
  `sky_colour.eye_city_rgb`; `photo::cityGlowRgb` sums four per-lamp colours worked out once, so a new cell costs a
  few multiplies). Cost: none measurable (a UBO read for a constant; Phoenix at night, RTX 3070 Ti, 1600 x 900, sky pass
  13.71 ms with the tint vs 13.64 ms with the constant, GPU 21.81 +- 0.07 vs 21.88 +- 0.32 ms over 3-4 interleaved
  reps). Gate: `sensor_gate.py` row 7f, the eye's dome R, G, B in Phoenix against sky_spectra.py
  (0.5 %). Measured (harness_runs/domecolour_evidence, eye `sensorscene render gains=eye` vs the landscape lens's
  scene render, az 0 alt 60, R : G : B with G = 1): Phoenix eye 1.37 : 1 : 0.50 -> 1.05 : 1 : 0.86, sensor 1.00 : 1 :
  1.00; Sao Paulo 1.40 : 1 : 0.52 -> 1.15 : 1 : 0.67, sensor 1.08 : 1 : 0.77; Novosibirsk 1.34 : 1 : 0.48 -> 1.10 : 1 :
  0.66, sensor 1.06 : 1 : 0.82; Mauna Kea 1.30 : 1 : 0.35 -> 1.16 : 1 : 0.51, sensor 1.19 : 1 : 0.85. The dome itself
  matches (Phoenix 0.97 : 1 : 1.05); it is 72-79 % of the eye's sky over the cities and 32 % on Mauna Kea. The rest of
  the eye's night sky (its airglow bands green 557.7, sodium, red 630 and the night air) is 1.2-1.5 : 1 : 0.25, where
  the sensor's natural sky is 1.35 : 1 : 0.80 (it also holds the zodiacal light, starlight and the OH bands): that
  was the remaining difference, largest at a dark site. Those numbers predate the eye's photo colours: since
  2026-12-12 the eye's whole night and twilight sky takes these same tints (`skyTermRgb`, `starlightBalance`) and
  agrees with this lens within 2 % per ratio, linear (sky-bodies.md, "The eye's night colours").
- **Per place, not per city.** The tint is the mix at the observer, not at each city the glow comes from: the styles
  are continental (borders softened over ~3 degrees), the glow a ground observer sees comes from within a few hundred
  km, and the sky-AP volume's twelve channels are full (a per-sample colour would need a second scalar beside
  `accumCity` there). Seen from orbit, every city's glow takes the sub-observer point's mix.
  City light on the clouds, fog and dust (cloud_v2_march.comp / cv2_far_lit.glsl / cloud_refl.comp /
  cloud_v2_searefl.comp / cloud_v2_lightning.comp, kCityUpwellStrength) takes `cloud.cityGlowTint` too (2026-12-12,
  photo/qa3-colour; it was the night map's own hue, cr / lum), and the eye's ground lamps and far sprites take the
  dome's lamp model lamp by lamp (`city_lamps.glsl`, terrain.md "City lamp colours"): one hue for the lamps, the dome
  and the lit cloud bases of a place. Photo mode's own points keep the lamps seen directly (`cityLampRgb`).
- **The scene render** carries the same colours: `cloud.sensorSkyTint[4]` (natural, city, Moon, beams; GpuCloudParams
  12384 -> 12448, `photoSceneSkyTint`) = f_term / f_sun per band (a mono sensor's one band in all three), and the
  hook turns u into electrons x the Sun's factor (`sunFac`): 1 u is a white diffuser under the Sun, so everything the
  render lights (twilight scatter, moonlit ground, the zodiacal light) now reaches a band in the Sun's colour, where
  it was a zero-colour (Vega) source before (0.65 mag too blue in B-V for a colour sensor). Mono V: unchanged
  (factors 1). A standalone `sensorscene render` uses the current instrument's tint (1 with no photo state).
- **Display.** A colour frame's auto levels keep the sky's colour (`photo::colourLevels`; `autoLevels`, `liveLevels`,
  the camera view and auto PNGs): white balance = daylight (`daylightBalance`: 1 / a Sun-coloured source's electrons
  per band), black = one fraction k of every band's median (the sky at `kColourSkyShow` = 0.015 of the span in its
  brightest balanced band), one span in balanced units. Black = each band's median, as before, subtracted the sky's
  colour band by band and showed every sky grey. Mono and the rejected-light map: unchanged.
- **The auto stretch's floor** (`autoLevels` and the camera's `levelsOf`; see "Auto black in a gradient frame"): the
  "median" above becomes the darkest percent when the median - 1st percentile exceeds 10 x sqrt(median): a twilight
  or city sky, a wide lens's falloff. The span runs from that black. With the median as
  black a 14 mm twilight frame (issue_20261212_193019, Greenville, Sun -5, az 25 alt 21: p1 0.32 x the median, the
  corners 0.27 to 0.29 x the centre, the left edge 0.70, the right 0.32) put its darker half under black and showed
  as a bright oval with black corners and edges. The lens is not the cause: the field falls off as cos^3 (2.0 stops
  at the 50.8 degree corner, a fast 14 mm's ~2) and the render covers the field (`scene.coverage` 1). A star field's
  floor stays the median (a flat sky's p1 is 2.3 sigma under it).
- **Gate** (`sensor_gate.py` rows 7, 2026-12-12, all pass): V levels at a dark site (21.984) and Phoenix (17.234)
  against the hand value of `stars skymag` within 0.0002 %; the dark zenith's B-V, R-V, I-V through the SCT's filters
  against `sky_spectra.py` (an independent integration of the same spectra) within 0.0001 mag; the natural term's
  colours inside the two sites' range widened by 0.1 mag; the colour lens per band at both sites within 0.002 %; the
  scene render's zenith R/G and B/G in Phoenix against the model's within 0.02 %.

### Sky content (`SatelliteSimPhotoSky.cpp`: deep stars, fill, deep-sky objects, the limit; 2026-12-12)

- **What an exposure draws beyond planets and satellites**: the deep star tiles (`assets/stars/deep/star_tiles_g12.bin`,
  Gaia G < 12 with the HYG stars at the bright end), the statistical stars below them (`star_counts.bin`, to G 21) and
  the deep-sky objects of `dso_catalog.json`, all through one provider (`PhotoState::SkySource`, name `sky`, after the
  built-in four). `sensor set stars=0` (`wantStars`) turns all of it off; `wantDeepStars` / `wantFill` / `wantDso`
  (`sensor sky deep= fill= dso=`) one by one.
- **Loaded by the first exposure that wants stars** (`Sky::load`), never at start-up: the tiles' two tables (1.3 MB),
  the fill's counts and colours (7.3 MB) and its corner table (2.25 MB), the object catalogue (95 to 104 ms in all, about 74 of them the JSON). Tile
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
- **The fill has no tile borders.** Gaia's counts differ from one level-6 tile to the next by far more than
  Poisson where dust is patchy at a degree (G 12 to 17.5, neighbouring tiles within 4.6 degrees: rms 31 sigma in
  Carina, 27 at the North America nebula, 10 in the Veil and the Rosette, 1.06 at the galactic pole; a factor 6
  between two tiles on the dark cloud L935, in every bin from G 12 down, so it is dust and not incompleteness). A fill
  uniform inside each tile drew those steps as diamonds and zigzags a degree across in every `widefield` frame of the
  Milky Way. `StarFill` draws from a density that is continuous across every border and still integrates to each
  tile's count ("Deep star tiles" below has the construction and the border statistic). The provider's limit, count
  cap and draw-once were not part of it: all three act on the whole field, never per tile.
- **Globular clusters' own stars are not in the count table.** The builder takes them out (`remove_globulars`,
  "Deep star tiles"), so the fill of a tile that holds a globular is the field's and the provider thins nothing
  (`sky.exposure.fill_thinned` / `fill_thinned_tiles` stay in the JSON and read 0). Until 2026-12-12 the provider
  cut such a tile's bins to the median of a ring of tiles at exposure time, which over-thinned against a density
  gradient and, with the catalogue's 335 arcmin tidal radius for Terzan 1, reached tiles 5 degrees from the cluster.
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
  satellite tracking none. A live exposure accumulates per batch (the viewfinder shows it building). `sensor sky
  once=0` is the per-batch behaviour for an A/B.
- **A moving source of a stepped exposure is drawn by its whole path** (`emitPaths`, `PhotoState::skyWholePath`,
  `sensor sky path=0|1`, default 1; 2026-12-12). The first batch tabulates the sensor's axes, the observer and the
  scene's mask (`sceneMaskAt`) at every sub-step boundary of the exposure; each batch then takes its share of the
  moving list, and each source's path over the WHOLE exposure is halved at those boundaries until every piece is
  straight and uniform within `skyPathTolPx` (0.05 px, the old per-batch test) at its middle and, from four sub-steps
  up, its quarters, and its transmission (extinction x the scene's terrain / cloud mask) at its ends, middle and
  quarters agrees within what keeps the trail's flat brightness under 0.1 sigma of a pixel (half the change x rate x
  time / length against `noise_e / sqrt(footprint)`, `skyPathSigFrac` = `sensor sky pathsig=` 0.2 / 2; 0.2 % to 5 %) and it does not cross the terrain's edge; a piece of
  one sub-step is always taken. A piece is one swept segment carrying rate x (ends + 2 x middle) / 4 x its time,
  `pushInst` told its duration. A path wholly 320 px off the target (the smooth wing's grid reaches 256) is dropped.
  The extinction is a 16,384-step table over cos z (`Sky::extTransmission`, 1e-5 of the value at the horizon), and the
  pieces are cut on the cores in chunks of 8,192 sources and queued in the list's order (the frame does not depend on
  the thread count). Before it, a moving source was one segment per 7.5-s batch, or one per sub-step where the
  batch's path was not straight: `landscape` 30 s fixed drew 4.35 M instances, 600 s 87.4 M; now 1.10 M and 4.75 M
  (`sky.exposure.path_segments`, `path_sources`). A star setting behind terrain is cut at the sub-step where it
  meets the ridge (per batch it was cut at the batch's middle, up to 2 px off at `landscape` scale).
  Measured 2026-12-12 (`landscape` binned 2, 3000 x 2000, fixed, az 180 alt 45, Death Valley 2026-06-15 08:00 UTC,
  clear, scene on, sats on), with the nebula box fix below and the stamp spacing above: 30 s took 5.4 s and takes
  2.7 - 3.3 s (scene render 0.8, sky raster 0.56, query 0.47, nebula 0.25 - 0.35, emit 0.19 - 0.22, wing 0.13 - 0.24);
  600 s took 58 - 69 s and takes 14 - 16 s (nebula 20 composites 5 - 5.8, sky raster 5 rasters 2.8 - 3.2, emit 2.3 -
  2.5, scene 1.7 + 0.6). Against `path=0` in the same build: 30 s totals +0.003 %, mean -0.0001 sigma, 17 of 2.85 M
  pixels outside star cores and the ground's edge over 0.5 sigma (worst 2.0, a ground pixel; the sky alone 0.6);
  600 s totals +0.003 %, mean +0.002 sigma, 1,141 of 1.9 M over 0.5 sigma (worst 1.18; two `path=0` runs differ by
  up to 1.88 there, 157 pixels over 0.5), mostly at the frame's top (near the pole's curved trails) and bottom
  (the horizon's haze, sampled per sub-step now, per batch before). `pathsig=0.05` (a 4x tighter transmission
  test) changes neither the count nor the worst.
- **Deep-sky objects.** Globulars: `resolveGlobular` to the exposure's limit (never past the star list's cut), their
  smooth remainder scaled by `remainderFlux / totalFlux`. Galaxies and planetary nebulae: `dsoRasterizeSmooth`.
  Open clusters: their star list with the same two cuts. Nebulae (`"layer": true`) are skipped: emission layers are
  another pass. An object smaller than 1.5 sigma of the PSF is a point source (the raster has no PSF). Each object's
  colour turns V flux into the bands (`bandMagFromV` at its B-V, 0.7 when the catalogue has none); extinction is taken
  at the object's centre.
- **A cluster's light budget is the catalogue's V less its members in the real tier.** The tier draws a cluster's
  bright stars at their real places, so the model owes the rest: `members` = the V flux of the tier's stars within
  min(r_t, 5 r_h) of a globular (0.9 x the diameter of an open cluster) that are no brighter than a member can be
  (V >= the distance modulus - 3; an open cluster: its brightest star's V - 0.5), less the field's share measured in
  an annulus of 4.5 square degrees outside the cluster (never negative). A globular's smooth remainder is total -
  drawn stars - members. Where no remainder is left to take the difference (an open cluster has no smooth part; a
  globular resolved to its last star: M13 on `research1m` 60 s draws 95.8 % of V as stars against 94.8 % owed), the
  generated stars are dimmed by (total - members) / drawn, never brightened (`sensor sky objects` ->
  `members_flux`, `members_stars`, `members_radius_arcsec`, `members_field_flux`, `star_scale`). M13: 22 tier
  stars inside 8.4 arcmin carry 5.77 % of V, the field's share is 0.57 %, and the cluster as drawn (object light +
  those stars - the field's share) is the catalogue's V to -0.0007 %. Until 2026-12-12 the budget took off the
  stars the model itself generated above the tier instead (2.83 % of V): the cluster read +2.3 % once the tier's
  stars were counted.
- **Smooth light under the limit is not rastered** (`faint` per object, `sky.exposure.smooth_faint`): the stars' rule
  over the object's own footprint. An object is skipped when, in every band, its smooth electrons over the exposure
  are under `limitFraction` x the 1-sigma noise of the pixels it covers (pi r^2 at its catalogue radius, never fewer
  than a star's footprint, PLUS 2 r x its trail over the exposure on a moving field: a fixed mount spreads a galaxy
  along its path, 2.5 px in 30 s and 50 px in 600 s on `landscape`): no filter matched to the object would find it at
  0.1 sigma. The stars' own rule still uses the static footprint (a trailed star is judged as if it stayed put).
- **The smooth raster** is the target's own gnomonic grid (`DsoRaster`: tangent at the boresight, roll = the
  position angle of image-up, `boresightX` / `boresightY` = the boresight's pixel, which lies outside the target for
  a window off the optical axis). Until 2026-12-12 an off-axis window was rastered about its own centre's direction
  (4 px wrong at the corner of a 4096 px window 1.75 deg off Rubin's axis); `smooth_recentred` stays in the JSON and
  reads false. SkyTool's selftest draws M51 1.17 deg off a boresight into a window and gets the pixels of the whole
  picture's crop exactly.
- **Small objects are stamped, not subdivided** (`kDsoStampSupportPx` = 8 px of support; `sky.exposure.smooth_stamps`):
  rings about the object's own centre in its own tangent plane, from a millionth of the support out (5 % apart, at
  most a quarter pixel or 1/128 of the support), samples a quarter pixel apart along a ring, each shared by area
  among the pixels its own small square covers. Against the pixel subdivision (5 objects at radius 4, 1.5 and 0.4
  px): totals within 0.11 %, worst pixel 2.1 % of the peak (a cusp's central pixel, where the subdivision is the
  one that is off: M87 at 6 px of support sums to V 9.0010 stamped, 9.0017 subdivided, 9.0009 analytic), 0.43 ms
  against 7.3 ms an object.
- **A large object's pixel box is rasterised on the machine's cores** (`kDsoRasterThreadPixels` = 65,536 pixels and
  up; rows handed out eight at a time, at most 16 threads; `DsoRaster::threads` = 1 turns it off). Pixels are
  independent and each row keeps its own sum, added in row order, so the picture and the reported flux are the
  one-thread ones bit for bit (SkyTool selftest "raster: rows in parallel": M31 at 5.76 arcsec / px in 2048 px,
  258 ms on one thread, 29 ms on the cores).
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
- **Smooth light gets the PSF's core kernel** (`PhotoState::psfConvolveImage`, "The pupil PSF on the sensor"): the
  objects' rasters are convolved before they become layers; `sensor psf smooth=0` is the model's own sharpness.
- **Gate**: `python tools/harness/sensor_sky_gate.py` (one launch, ~60 s; needs numpy, Pillow and
  `build/Release/SkyTool.exe`; `--run <folder>` measures an existing run, `--also x.satcmd` appends commands).

Measured 2026-12-12 (RTX 3070 Ti, Release, `sensor_sky_gate.py`; epoch 2036.25 to 2036.58):

| Check | Measured | Expected | Error | Limit |
|---|---|---|---|---|
| Stars drawn, pole field (`sct8`, G <= 21) | 470 (11 real + 459 fill) | 470 (`SkyTool field`) | 0 in one list only, 4.8e-11 px | equal |
| Stars drawn, galactic plane | 3603 (31 + 3572) | 3603 | 0, 9.7e-11 px | equal |
| Stars drawn, mid latitude | 1160 (14 + 1146) | 1160 | 0, 1.2e-11 px | equal |
| Pairs within 2 arcsec, pole / plane / mid | 0 / 44 / 1 | 0 / 44 / 1 (the files' own) | 0 | no more |
| 5 isolated stars V 10.4 to 11.2, `sct8` 60 s | aperture electrons | rate x T | -0.0008 to +0.0060 % | 2 % |
| Barnard's Star, 2036: centroid | 0.061 px from the hand position | (J2000 place: 993 px away) | 0.061 px | 1 px |
| Barnard's Star: electrons (r = 10 px) | 241322 | 241344 | -0.0090 % | 2 % |
| M13: the real tier's members the provider found (22 stars inside 8.4 arcmin) | 5.76849 % of V | 5.76849 (`star_tiles.py`) | 0.0000 | 0.01 % of V |
| M13 `research1m` 60 s: object stars + smooth | 9.51544e8 e- | 9.51551e8 (V 5.78 less those members) | -0.0007 % | 0.5 % |
| M13: + the real-tier stars drawn inside 8.4 arcmin, less the field's share | 1.00979e9 e- | 1.0098e9 (catalogue V 5.78) | -0.0007 % | 0.5 % |
| M13 profile, six annuli 0 to 10 arcmin, those stars included | | `dso_render.py` | -4.7 to +4.8 % | 10 % |
| M31 `widefield` 300 s, G band | 2.69716e8 e- | 2.70101e8 | -0.14 % | 3 % |
| M57 `sct8` 60 s | 2.98944e6 e- | 2.98942e6 | +0.0008 % | 3 % |
| Image add, compute path: M57 frame total | 7.33493e7 e- | the blend path's | +0.0000 % | 0.001 % |
| Moving field: M57 6 s, fixed mount | 298941 e- | 298944 (equatorial) | -0.0010 % | 0.1 % |
| Fill in M13's field, cluster drawn | 1255 stars | 1255 without the cluster | 0 | equal |
| Fill in M13's field against the tiles 2 to 4.5 deg around it | 1255 stars | 1333 (6800 / deg^2 to G 21, 55 tiles) | -5.9 % | 25 % |
| Viewfinder over M57 against the CPU dump | 82.11 levels | 81.19 | +0.92 | 3 levels |

- The fill does not know a globular is there: the count table has the clusters' own stars taken out ("Deep star
  tiles"), the provider thins nothing (`fill_thinned` reads 0), and M13's field holds the same 1255 fill stars with
  the cluster drawn or not, 5.9 % under the density of the tiles around it (Gaia's own count of M13's tile is 9 x
  that). Until 2026-12-12 the provider thinned the fill inside a globular's footprint (10,533 of 11,783 at M13).
- The M13 total and profile rows count the cluster as drawn: the object's light plus the real-tier stars the app
  drew inside the members' cone, less the field's share. The object's light alone is 94.8 % of V by design.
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
- **After the continuous fill, the small-object stamp and the parallel raster** (same gate run, same machine; the
  table above and the two bullets before this one are the measurements before them): `widefield` 300 s on Carina
  1,858 ms (tile query 648 ms for 2,262,187 fill + 17,323 real stars, emit 224 ms) and on the North America nebula
  1,956 ms (query 590 ms, 2,153,528 + 7,947): the fill costs 0.27 to 0.29 us a star in the query against 0.24
  (candidates thinned against the density, 1.13 x the count at the median). M31 on `widefield` 300 s 1,680 ms
  (raster 433 ms; 2,754 to 2,982 ms and 1,539 to 1,710 ms on one thread). `landscape` 30 s fixed, az 180 alt 45,
  2036-10-03 07:00 UTC: 1,473 ms, raster 512 ms for 758 objects (396 stamped, 1 under the limit), query 385 ms,
  emit 358 ms; the 512 ms is not the cores' to take (494 to 540 ms before the parallel raster) and is not
  attributed further.
- Objects, same machine: M13 on `research1m` 60 s 672 ms (84,834 object stars; raster 384 ms); M31 on `widefield`
  300 s 3,255 ms (raster 1,494 ms, one 4096 x 4096 three-band layer); NGC 6946 on a `rubin` window 30 s alt-az
  4,569 ms, of which four rasters 4,496 ms (the field turns 3 px at the galaxy's radius every batch and a half);
  M57 trailed 6 s on `sct8` 24 ms (one raster, 196 stamps).
- Memory held between exposures: tile tables 1.31 MB, fill tables 9.56 MB (counts and colours 7.31, the tiles at
  each tile's corners 2.25), the exposure's list 64 bytes a source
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
- **Scaled layers** (`layerCreateScaled(nodes, nx, ny, x, y, w, h, s, phx, phy)`, 2026-12-12): a smooth raster held
  at nodes s target pixels apart, in electrons per TARGET pixel per second, covering [x, x + w) x [y, y + h) (its
  origin may lie off the target: nothing is cut). The add blends the four nodes around a pixel
  (`shaders/include/sensor_image_sample.glsl`): u = (t + 0.5 - ph) / s, node i = floor(u) kept to [0, n - 2],
  weight u - i; ph = node 0's place (0.5 = on the first pixel's centre; the smooth wing's cells sit between pixels).
  `layerScaledSum` sums the same weights on the CPU, so a provider's reported electrons are what the add puts in.
  Users: the H-alpha underlay ("Nebula layers in exposures") and the smooth wing ("The pupil PSF on the sensor"). The
  layer's scale and phase ride in `SensorImagePC.misc.w` / `src.zw`.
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
- **A finished exposure drops its layers** (`photoPoll`, step 1b: `done && !exposing` -> `layersReset`). Everything
  they hold is in the target by then. The 135 mm IMX571 4096^2 window with the scene on holds ~790 MB of them
  (`sensor state` -> `sky.layers.live_mb`); until 2026-12-12 they stayed until the next exposure began (and through
  `sensor off`), and after a sequence the process sat at its video-memory budget. That alone costs nothing, but the
  scene render rebuilds the eye's frame-size targets twice a render (render scale 1, then back), and a target rebuilt
  at the budget lands in system memory and stays there: the eye ran GPU 13 -> 50-60 ms (cloud march 7 -> 34, the
  composite 1.1 -> 13, orbit compute 3.8 -> 12.7) after a 10 x 20 s sequence, open or closed, on a 3070 Ti whose
  other apps held 4.5 GB (issue_20261212_204114). Freeing the layers does not move those targets back; the
  re-placement rebuild does (perf.md "VRAM pressure: frame-size targets re-placed"). With the layers dropped, the same
  sequences (budget 3.7-3.9 GB) never came within 512 MB of the budget: the eye after them 12.7-14.9 ms (6 of 8 reps;
  2 had transient spikes, min 13, in both A/B arms), closed 11.6-13.1, against 13.0-13.9 before photo mode.
- **Closing photo mode gives its video memory back** (photoWindowTick, the window closed with no exposure, sequence or
  scene render running): `PhotoState::parkGpu` reads the finished frame back (its CPU copy is host memory), drops the
  layers, the eye-hold image and the 256 MB target; `satphoto::cameraReleaseGpu` frees the camera's display image and
  staging (the worker's stack stays in CPU memory); `photoSceneReleaseImage` frees the scene render's target and keeps
  its pipeline (whose first build takes seconds). The next open (or a `sensor` command needing the target) makes them
  again: `ensureGpu` copies the parked electrons into the new target (`done` kept), `cameraRefreshDisplay` asks the
  worker for the display again. Measured (135 mm window, 10 x 20 s, view stack): VRAM usage 2340 MB before opening,
  2717 after the sequence, 2372 after closing (VMA 1840 / 2232 / 1881); reopened 2692, closed again 2372.
- **Photo images have a low residency priority** (`kPhotoVramPriority` 0.25: the target, the layers, the camera view,
  the scene render; set through `VulkanContext::setAllocationPriority`, with pageable video memory). Over the budget during a
  sequence the driver pages them out before the eye view's memory, and moves the eye's memory back once there is room.
  Without it, the eye stayed 2x slower with the window open after a sequence (perf.md "VRAM pressure").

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
- The fixed stretch (auto off) belongs to a setup: `PhotoState::levelsSetup` = `levelsKey()` (instrument index,
  window / binned, binning, exposure time) when black / white were last set (by hand, `setStretch`, or by
  `autoLevels` / `liveLevels`). A finished exposure on another setup seeds them from its own sky (`autoLevels`) and
  leaves auto off, so a manual user starts from the frame's levels; levels set by hand stay while the setup does.
  Electrons scale with the exposure and the instrument: a 60 s widefield frame's black 32,480 / white 171,279 on a
  1 s landscape frame (sky ~160 e-) showed nothing (issue 20261212_174412 shot 5); seeded, 164 / 9,372 (R).
  `sensor state` -> `stretch.levels_for`.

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
- **Highlights** (issue_20261212_193019). A colour pixel whose largest band reaches the raw clip level
  (`Cam::clipE`: (min(2^bits - 1, pedestal + full well / gain) - pedestal) x gain - mean dark, in calibrated
  electrons) is shown neutral at the brightest band's white-balanced clip level, as a raw converter clips, not in the
  hue of the bands that did not clip (ISO 800 at Sun -5 had 12.0 M of 16.4 M samples clipped and showed green). The
  weight ramps (smoothstep) from 90 % to 100 % of the clip level, so a clipped area's edge does not ring with colour.
  The display image carries each band x (1 - weight) with the weight's mean in alpha; `sensor_view.frag` (push
  constant `clip`) adds the neutral share under whatever levels it is given, so the box average stays exact.
  `sensor cam png` does the same per pixel (`clip_e` in its result). The linear electrons and the FITS are untouched.
- **Auto black in a gradient frame.** `levelsOf` (camera) and `autoLevels` (target) put black at the darkest percent
  instead of the median when the median - 1st percentile exceeds 10 x sqrt(median) (twilight, a lit horizon, the
  ground): at the median the darker half of a twilight sky, and every streak on it, sat below black, and a frame
  mostly at the clip level had black = white (all black). A flat deep-sky frame keeps the median.
- **Linked and neutral options** (`sensor stretch linked=1` / `neutral=1`, `stretch_linked` / `stretch_neutral` in the
  window's block; both off by default). Linked = one asinh factor from the three bands' mean, the same for each band,
  scaled down by the largest past white (Lupton et al. 2004). Neutral = each band's black at its own background
  (`colourLevels` k = 1). Measured on the report's frames (mean chroma max - min RGB of the top 45 %, 0-255; Sun -5,
  1 s ISO 100): per-band 37.9, linked 79.3, neutral + linked 90.5, neutral per-band 47.2; dark sky (Sun -27, 10 s ISO
  800): 1.98 / 2.03 / 2.85. The twilight colour is in the daylight-balanced linear data: each band's own curve
  compresses it, linking keeps it, so linking is not the default.
- **Display: as shot, auto, manual** (issue_20261213_014255, issue_20261213_004124; `satphoto::displayResolve`,
  `Camera::setDisplay / setLevels / histogram / savePicture`, `sensor_view.frag` push constant `curve`; `SensorViewPC`
  is 96 bytes). One setting, `photo.display`: `camera` ("As shot"), `auto`, `manual`; absent = the instrument's
  default (camera for a body with `base_iso`, auto for the astronomy cameras). The auto stretch's brightness does not
  depend on the exposure or the ISO, so a camera body used as a DSLR showed a 0.1 s ISO 50 night frame mid-grey
  (shot 1: panel mean luminance 118.6 / 255) and read as a washed-out renderer.
  - **Camera** = the body's own JPEG: black 0 e- above the pedestal, white = the raw clip level at the ISO in use
    (`Camera::clipLevelFor` for the Ideal target, `Cam::clipLevel` for a camera image, mono included; each band's
    white is the clip over its daylight balance relative to the smallest, so the Sun's colour clips white together),
    then the screen's sRGB transfer, no asinh and no shoulder. Linear: 0.25 s -> 0.5 s gives 2.00 x (per band
    1.999 / 2.003 / 2.003) in decoded panel pixels, ISO 100 -> 200 2.003 / 2.009 / 2.006 (shot 3, 125k unclipped px).
  - **Auto** = the auto stretch as before, with one rule: its white never lies above the clip level of the image
    shown (every band's span x one factor, so the colour holds). Before, `levelsOf` put white at 4 x the 99.9th
    percentile, which on a frame 26 % clipped is ~4 x the clip: the clipped area (drawn neutral at the clip level)
    sat at clip / white, grey 177 / 255 on shot 3. Now >= 250 in every channel (99.9 % of that area; the rest is its
    smoothstep edge). A deep-sky frame (sct8, 30 s) is unchanged: mean |diff| 0.005 / 255.
  - **Manual** = levels on ONE axis for every rendering: x = an image's daylight-balanced electrons / the clip level
    (0 = no light, 1 = the sensor clips). A band b runs from black + off[b] to white + off[b] (off keeps auto's sky
    colour when manual starts from auto), through the curve it started from (asinh or sRGB), then the midtone: a power
    1 / gamma on the encoded value (Photoshop's levels gamma: black and white stay put, closed form for the handle).
    Moving a handle starts manual from what was shown (the screen does not jump).
  - **The screen value.** auto writes its stretch d as d^2.2 (the old approximate sRGB undo, kept: an exact decode
    lifts the near-black noise of every auto frame, which this change was not to touch); camera writes the linear value and the swapchain encodes it exactly.
    A saved picture writes what the screen shows (`displayPixel`, the shader's steps on the CPU).
  - **Histogram** (`DisplayHistogram`, worker, every pixel of a camera image at full resolution, ~20 ms for 6 M px;
    the Ideal target sampled to <= 250k px on the frame thread once per exposure): 256 bins on h = asinh(1000 x) /
    asinh(1000) (linear below x ~ 1e-3, logarithmic above, 1 = the clip), per band, plus each pixel's brightest band
    (for "at or below black") and the clipped count. Shot 3: 26.45 % of pixels have a band clipped; clipped band
    samples 3,217,751 vs `sensor cam stats` saturated 3,217,547 (0.001 % of samples).
  - **Saving a picture** (`savePicture`, worker): 8-bit sRGB PNG or JPG (stb, quality 92) of the image shown at its own
    resolution, under `<user data>/exports/photo/<sim UTC>_<instrument>_<image>.png|jpg` (the FITS sequence folders
    sit beside them). The Ideal view's CPU copy is memcpy'd in row blocks on the worker threads into unfilled memory
    (frame gap 35.7 ms for 3000 x 2000; zero-filling it first made 52 ms). Worker time 0.15-0.3 s (PNG), JPG 0.16 s.
    Downscaled to the panel the file differs from it by 0.04-0.6 / 255 (camera, Ideal, shot 3 auto); a noise-dominated
    auto frame (shot 1, beta 500) differs by 3.75 / 255 because the panel averages electrons before the curve and the
    file is curved per pixel. `CameraStatus` says whether the exposure shown was saved (`pictureSaved`,
    `picturePath`) or exported as FITS (`fitsExported`, `fitsFolder`); the panel's title bar reads "Not saved" /
    "Saved: <file>" (+ FITS) / "Exported as FITS", and goes back to "Not saved" on the next exposure.
  - **The panel** (`PhotoPip`): title bar = progress, save state, Save PNG / Save JPG (`PhotoPipSave:0|1`, icon
    `pixel--save.png`, atlas 55), Full screen (the maximize icon), X; under the image a strip (`PhotoPipStrip`) with
    the histogram (`PhotoHist`, curves as UILines at the panel's zIndex 9: a lower one draws under the panel) and its
    three handles (a press on the plot takes the nearest handle and drags it), the As shot / Auto / Manual buttons
    (`PhotoDisp:0..2`) and the shares at black / clipped. The panel grows by the strip; the image keeps its shape.
    The full-screen bar has the buttons and the save state but no histogram. The View group's auto stretch, levels
    (electrons) and strength rows stay: with auto stretch off the fixed levels are what Auto shows.
- **Why a twilight frame shows few satellites** (the same report, landscape 14 mm, 1 s, Sun -5): the truth list holds
  33,939 streaks, the brightest V 0.2-0.6 (Reflect Orbital, 187k e- in R over 24 px). Per pixel such a streak is ~5 %
  of the sky's light (sky ~20k e- per px); the Starmind swarm the eye shows (V 3-6) is 0.1-0.5 %. In the window's
  panel the 4096-px frame is averaged ~7x per screen pixel, which takes a 1-px streak's contrast down as much; the
  full-resolution frame (`sensor cam png`) shows the bright ones as faint lines.
- **Twilight clouds against the eye's** (issue_20261212_222835, 40.23 N 94.03 W, Sun -5.25, `landscape` az 116.5
  alt 23, `sensorscene render` both gain sets, the physical render's alpha as the mask): sky / cloud / terrain medians,
  physical 4.06e-5 / 2.37e-4 / 2.53e-5 u (cloud : sky 5.8), eye gains 5.06e-4 / 8.53e-4 / 2.49e-4 (1.7). The eye's air is
  4 x the u scale (its variants keep the old balance, sky-bodies.md "Twilight" item 1): x 4 its ratio is 6.7, the
  physical one within 15 %. (Since 2026-12-13 the physical render's cloud light is in u too, x 1/4 through the Sun /
  sky table, "The extended scene": that frame's cloud : sky is ~1.5, as the eye's; not re-measured.) Clouds below the shadow (no cloud under 15 km is Sun-lit past -4 deg) facing the observer
  are lit by the bright western twilight. In a 1 s ISO 100 f/1.8 frame they reach 1.3e5 to 2.7e5 e- in R against the
  landscape sensor's 95,000 e- full well (the R p90 1.26e5 e-): the flat, posterised grey is the camera's clipping,
  drawn neutral; the noise-free electrons are smooth. The physical sky there, 11.46 mag/arcsec^2 at 23 deg up, matches
  `stars skymag` (11.49).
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

### A camera lens's stop (`photo::Instrument::setFNumber`; 2026-12-13, issue_20261213_014255)

- An instrument with `f_number_max` in `data/instruments.json` is a camera lens with an iris: `landscape` (14 mm,
  f/1.8 to f/16, as a 14 mm f/1.8 full-frame lens closes) and `widefield` (135 mm, f/2 to f/22). Telescopes have none
  and refuse a stop. The table's `aperture_mm` is wide open, the default: nothing changes until a stop is set.
- `setFNumber(N)` sets `apertureMm = focal / N` (N <= wide open restores the table's aperture exactly; above the
  smallest stop clamps). Everything reads the aperture through that one field, so the collecting area (stars, sky,
  scene, lines), `psfSigmaPx`'s diffraction, the pupil PSF (its cache key holds the aperture; the iris polygon is
  inscribed in the stopped circle), `limitPreview`, the FITS `APTDIA`, the window's aperture row and the meter all
  follow. `PhotoState::setFNumber` also drops the stars' rate cache and rebuilds the PSF; the levels key holds the
  aperture. The lens's own blur (`blur_fwhm_um`) stays as it is wide open (a real lens sharpens a little stopped down).
- Measured (run c02f_gate): the same unclipped sky patch at f/1.8 and f/5.6 differs by 9.62 to 9.72 against
  (5.6 / 1.7995)^2 = 9.68 (-0.6 .. +0.4 %; patches with streaks and cloud edges, where the PSF differs, to +1.3 %). The
  pupil PSF's FWHM with the seeing at 0: `landscape` G 121.7" -> 185.5" (f/1.8 -> f/16), `widefield` G 9.66" ->
  17.44" (f/2 -> f/16) and 22.17" (f/22); the diffraction term (FWHM^2 difference) is 1.04 to 1.08 x the Airy core's
  1.029 lambda / D growth over the band's middle wavelength (the polychromatic core is a little wider than its
  middle wavelength's, and Airy (x) Gaussian is not exactly quadrature). On `landscape`'s native 88"/px pixels the
  star grows from 1.4 to 2.1 px FWHM at f/16; binned x4 (353"/px) it stays under a pixel, and only the sunstar shows it.

### The light meter and auto exposure (`SatelliteSimPhotoMeter.cpp` / `.h`; 2026-12-13, issue_20261213_014255)

- **What a reading is.** The light an exposure started now would collect, before noise, in electrons per pixel per
  second: a scene render (`photoSceneBegin`, `PhotoMeter::settleFrames` = 8 frames + the read; the mean is settled by 8)
  aimed at the target's field as the scene hook aims it (the middle of the target's 7 x 5 points, rolled to the
  sensor's up, + 3 %), then sampled by direction at a grid of target pixels (96 along the long side) with the hook's
  own conversion: rgb (u) x `skyElectronsPerPxSec(1.075, band)` x `sunFac[band]` x cos^3 of the field angle. So the
  meter and the frame cannot disagree about the scene: at the twilight city of issue_20261213_004124 the raw frame
  the meter's recommendation took read +0.009 EV against the meter's prediction (centre-weighted), at a dark site
  (Mauna Kea, 10 UTC, `landscape` tracked) +0.005 EV, in daylight (noise-free electrons; the raw clips) -0.018 EV.
- **In it**: the air, twilight, clouds, terrain, sea, the ground's city light (the render's glitter: the meter's render
  hands none to the city points), aurora, the Moon's disc, the zodiacal light, and the Milky Way as ALL of its
  starlight smoothed over the count table's 0.9-degree tiles (from the table's V components: all / diffuse =
  1.2 (o3 + o5) / ((o4 + o5) + 0.2 (o3 + o5)), less the poles' share). The table's own diffuse share (the counts less
  the stars the last exposure drew) left a Milky Way field +0.5 EV brighter in its frame than metered. Before any
  exposure has built the table the render's panorama stands in (`from.starlight` = counts | panorama | off).
  **Out**: stars, planets, satellites and the far city lights as points (a star does not move a camera's meter; the
  integrated starlight does), the nebula layers and the H-alpha underlay (faint). The Sun's disc is IN the render
  (the scene pass draws it; the reading says `sun_in_field`) and counts as a capped highlight: "The Sun in a frame",
  the meter's specular guard, below. With no scene in the exposure (`scene=0`, `bg=0`, a set sky) or a render that
  cannot start or draws nothing for 60 frames past its settle (the orbit render-scale latch, sky TAA held on), the
  reading is the sky model at the boresight (`limitPreview`), `from.source` = model with the reason in `from.note`.
- **The three reductions**: average (the frame's mean of the bands' mean per pixel), centre-weighted (0.75 x the middle
  half x half + 0.25 x the frame), highlight (the 99th percentile of each pixel's brightest band).
- **The target.** A camera body: mid-grey at 10 / 78 = 12.8 % of the raw clip level (`kMeterMidGrey`, the
  saturation-based ISO speed of ISO 12232 with a reflected-light meter's K = 12.5: 2.96 EV of highlight headroom);
  highlight mode: the 99th percentile at 80 % of the clip. An astronomy camera: the sky at 10 x the read noise squared
  (sky-limited subs) unless the highlights pass 80 % first. The clip is `Cam::clipE`'s rule at the settings judged
  ((ADU ceiling - pedestal) x gain - mean dark; `landscape` binned x2 at ISO 100: 377,100 e-). EV offset =
  log2(level / target), + over; the compensation (thirds, -3 .. +3) moves the target.
- **The program line** (camera body, `base_iso`). Dark side, wide open: base ISO and a longer shutter, on the third-stop
  series (`shutterSpeeds()`), up to the limit (fixed tripod: 500 / focal length mm, at most 30 s; tracked: 30 s), then
  the ISO in thirds to 6400, then a longer shutter to the hard cap (30 s fixed, 300 s tracked). Bright side, a lens with
  an iris: (1) wide open down to 1/500 s (`kMeterStopDownS`); (2) stop down to f/8 (`kMeterSweetStop`): its diffraction
  core (FWHM ~1.03 lambda N = 4.5 um) stays under the lens's own blur (8 um `landscape`, 6 um `widefield`), so the
  stop costs no sharpness; (3) the shutter to 1/8000 s (`kShutterMechanicalS`); (4) the stop to its smallest
  (diffraction now shows: 9 um at f/16); (5) the shutter to the electronic 1/32000 s. A shorter shutter costs a still
  scene nothing (it only shortens a satellite's streak), which is why the shutter goes before the stop past f/8. The
  stop is snapped to the lens's stops, then the shutter re-solved and snapped (the result is within 1/6 stop of the
  target). **Average mode guards the highlights**: when mid-grey would clip more than 1 % of the frame
  (`kMeterClipGuard`), the target comes down until the brightest 1 % sits at 98 % of the clip (`limit` "highlights";
  the needle then reads against that target). The recommendation's `limit` says which bound held (shortest shutter,
  iso ceiling, longest shutter, highlights, no light). Astronomy camera: the sub length only, at the stop as it is,
  2 significant figures, 1/32000 s .. 3600 s.
- **The stop and the rates.** A reading's rates are metered at the stop of the moment (`from.f_number`,
  `readAreaM2`); the verdict and the program line scale them by the collecting area at any other stop (1 / N^2), so a
  stop changed after a reading moves the needle without a new reading.
- **The shutter.** Exposures run from 1/32000 s (`PhotoState::kMinExposureS`, every instrument; was 1 ms). Nothing in
  the exposure path has a floor (one sub-step, the scene's still render, streaks a few pixels long); what limits it is
  the sim clock: J2000 seconds in a double are 2.4e-7 s apart in 2041, so the exposure the frame gets is the nominal
  to +-2.4e-7 s (0.8 % at 1/32000 s, 0.1 % at 1/4000 s), and that real duration is what `accumulated_s` and the FITS
  `EXPTIME` report (1/4000 s: 0.000250101 s).
- **Daylight.** `landscape` at base ISO in a sunlit cloud view with the Sun in the field (issue_20261213_014255's place,
  19:00 UTC, az 200 alt 12) needed 1/17,500 s for mid-grey at f/1.8 (at the old 1 ms floor 41 % of the frame clipped).
  With the stop: 1/1600 s at f/8, ISO 100 in both modes; average mode's guard holds (mid-grey alone clipped 2.0 %): 0.13 %
  clipped, the mean 0.87 EV under mid-grey; centre-weighted +0.05 EV of mid-grey. The frame against the meter: -0.04 to
  -0.05 EV. Away from the Sun (az 20): 1/500 s at f/6.3 (average, -0.18 EV, 0.07 % clipped) and f/7.1 (centre, +0.06 EV).
- **Harness note.** `sensor point` in the same frame as `ui open photo` is followed over by the unlocked frame (its first
  frame follows without comparing): `wait` a few frames or `set photo.frame_locked true` first.
- **Cost** (RTX 3070 Ti, 1600 x 900, the photo window open): a reading takes 0.35 to 0.7 s of wall time (8 + 1 frames).
  The meter's own CPU is 3 to 6 ms (the render's copy) + 1 to 2 ms (the grid); `photoSceneFinish` is 68 to 164 ms in the
  reading's last frame (its drain waits on the two fine-air frames, then the float32 read-back). Frames: the idle
  window's worst 44 / 49 ms against 130 ms with a reading every 4 s (day) and 107 ms every 0.5 s (twilight city). So a
  reading is on request (a button, the shutter with auto on), not continuous: twice a second costs a 100+ ms frame
  each time and pauses the clock for 8 frames of every 30. The eye's picture is held over the render (`eyeHoldRequest`,
  as an exposure's). No GPU memory is the meter's: the render's target is the one exposures use (VMA 1731 MB before
  and after a reading), the read-back's staging buffer is freed by `photoSceneFinish`. A cheaper reading needs the
  scene render to read back without a drain (a copy in the frame's own commands, mapped frames later) and an option
  to skip the fine-air frames.
- **Interface.** `satphoto::meter()` (`SatelliteSimPhotoMeter.h`): `mode`, `evComp`, `autoExposure`, `continuousS`,
  `settleFrames`; `request()`, `busy()`, `ready()`, `reading()` (a `MeterReading`: the rates, the verdict on the
  settings as they are now, recomputed every frame, and the recommendation), `ageS()`, `apply()`, `shootAuto(subs,
  gap, live)` (auto on: meter, apply, `camera().startSequence`; off: start at once), `json()`. Polled by
  `PhotoState::meterPoll` at the top of `photoScenePoll` (it gives the frame back at once when an exposure starts, so
  the exposure's own render begins that frame). `apply` sets `exposureS`, the stop (`PhotoState::setFNumber`) and the
  ISO (the window's `iso` through its prefs patch, and `CameraSettings::gainScale`). For a UI: `shutterSpeeds()`,
  `shutterLabel(t)` ("1/4000" below 0.3 s, "0.3 s" .. "8 s", "30 s"), `Instrument::fStops()`, `fStopLabel(N)`
  ("f/1.8", "f/5.6", "f/11"). Settings: `photo.metering` (average | centre | highlight), `photo.ev_comp`,
  `photo.auto_exposure`, `photo.f_number` (the current lens's stop). Harness: `sensor meter` (`hdoc.py "sensor meter"`; `check=1` reads the raw
  frame back by the meter's weighting).
- **Open.** At issue_20261213_014255 shot 1 (pre-dawn, low clouds lit by Tucson) the frame reads 0.36 to 0.49 EV under
  the meter with the Milky Way off: 0.14 EV of it is the 8 settle frames against the exposure's 48 (`frames=48`), the
  rest not found (the city points' hand-off is not it: `city=0` moved the frame 0.17 EV and the meter not at all).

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
- **Pinned at the top** (`PhotoPinned`, above the groups' scroll, always in view; the user's QA 2026-12-12: "the
  exposure start button is basically hidden", then issue_20261212_223639: the Exposure group merged into it). Top to
  bottom: the shutter (`PhotoStart:0`, a camera icon and "Take photo" / "Take sequence", lit while it can run), Stop
  and the progress line; One exposure / A sequence (`PhotoShots`) and the frame lock (`PhotoLock:0`); a grid of cells,
  each a small label over the value and its - / + (exposure, a camera body's ISO or an astronomy camera's gain as a
  read-out; for a sequence, subs and gap); the shutter's clock (At once / With the clock); for a sequence its total
  and "Show the stack as it builds"; the warning that keeps the shutter from opening; and while there is a frame "Back
  to the sky" / "Show the frame" and "Full screen" / "In a panel". There is no Exposure group (`kGrpExposure`, id 2,
  is not drawn).
- **The frame lock** (`PhotoWin::locked`, settings `photo.frame_locked`, default false = following;
  issue_20261212_223639). Unlocked, `photoWindowTick` -> `followTick` points the camera at the centre of the eye view
  every frame while the window is open (`pointAtView`, lookHere's direction, in the tracking's own frame: azimuth /
  altitude on a tripod, RA / Dec on a tracking mount), so the field frame stays centred on the view. It costs a
  matrix and two angles: the pointing is plain numbers, nothing (target, PSF, star list) is rebuilt from it. It does
  not follow while a run is going (`busy`: the subs are registered on the pointing they started with) or while a
  scene render holds the eye's camera; the button reads "Held for the run" then, and following resumes when the run
  ends. Locked ("Frame locked", lit), the pointing holds as set, the tripod or tracking as before, and the field frame
  moves on screen as the eye turns. A typed Set Az / Alt or Set RA / Dec, "Follow selected satellite", Satellite
  tracking, a `set photo.pointing` patch, or a pointing written by anything else (`sensor point`: `followTick` keeps
  what it last wrote, `mark`, and a difference locks) lock the frame; unlocking starts from where the eye looks
  (`lookHere`, which also leaves satellite-rate tracking). "Point where I am looking" is greyed while following (it
  would do nothing). Reset unlocks. A whole `photo` block (the settings file, a report) applies `frame_locked` and the
  pointing it carries, which following then replaces if unlocked.
- **The frame's panel** (picture-in-picture, the default; `viewfinder_panel`): the finished frame or stack, or the
  exposure building, is drawn by `recordPhotoView` into `PhotoState::viewBox` (UI pixels of a `viewBoxScreen` UI, scaled
  to the framebuffer, letterboxed, scissored) instead of over the whole frame, and the eye view stays live around it
  (the field frame too: its lines are cut where they cross the panel, which has no background). The panel
  (`PhotoPip`, zIndex 9) is a title bar (the progress; drag to move; "Full screen",
  `PhotoPipFull`; "X", `PhotoPipClose`) over a body with no background: the UI is drawn after the frame, so the image
  shows through. It is resized at its edges like a window (`updateWindowChrome` on `PhotoWin::pip`), first sized to the
  image's shape left of the window. `photoWindowTick` clears the box each frame and copies last frame's; the window's
  build sets this frame's. Without the UI (Tab) the panel's frame is not shown (the sky only); a `capture` without UI
  shows the box with no chrome. Full screen (`viewfinder_panel` false) is the old view with a bar at the top centre
  (`PhotoFullBar`: "Back to the sky (Esc)", `PhotoFullBack`; "In a panel", `PhotoFullPanel`). A scene render's eye hold
  works under the panel (`eyeHoldRequest` / `recordPhotoView` treat a boxed view as off for the hold, then draw the
  panel over the held picture).
- **Back to the sky** (`photoBackToSky`): "Back to the sky", the panel's X, the full-screen bar's button and Esc set
  `PhotoWin::frameHidden`: the frame is put away, not lost ("Show the frame", `PhotoShowFrame`, or the next Start shows
  it again). While a frame is shown `capturesKeyboard` is true, so Esc does not quit the app; with the frame put away
  Esc is the app's again.
- **ISO** (`PhotoNumV` / `PhotoMinus` / `PhotoPlus:14`, whole stops with - / +, any value typed, `iso` in the block):
  only for an instrument with `base_iso` in data/instruments.json (the landscape body, 100; the astronomy cameras have
  none). `CameraSettings::gainScale` = ISO / base, set by `photoWindowTick` while nothing runs: the camera's gain in
  e-/ADU is divided by it (a native pixel's 14-bit ADC clips at about 94000 e- above the pedestal at ISO 100, 5900 e- at
  1600), and of the read noise a representative 0.4 (upstream of the amplifier) stays in electrons while the rest falls
  with the gain (3.0 e- at ISO 100, 1.21 e- at 1600). It acts on the raw frame and the stack (the electrons are calibrated back with the same gain),
  not on the Ideal image; with auto stretch the brightness does not change, the clipping and the grain do. The Sensor
  group's gain row shows the gain at the ISO chosen; `sensor cam state` has `settings.gain_scale`. Not modelled: a
  dual-gain sensor's step, ISO's effect on the "This frame" estimate.
- **Checked (2026-12-12, RTX 3070 Ti, Release, 1600 x 900).** The report's shot 4 replayed (landscape, tripod, 1 s,
  Huntsville at night): Start -> the frame in its panel, auto stretched (not black); ISO 100 -> 1600 (four clicks):
  `sensor cam stats what=raw` gain 23.2 -> 1.45 e-/ADU and read noise 6.0 -> 2.42 e- (bin 2), saturated pixels 0 -> 1;
  Esc -> `view` false and the app still running; Show the frame -> panel; Full screen -> `view_panel` false; Esc ->
  `view` false. `photo_window.satcmd` (now 413 commands, 44 s at 1024 x 768) adds the panel, Esc, Show the frame, full
  screen and back, and ISO (two clicks -> `iso` 400, `gain_scale` 4): 0 errors. With the pinned top the groups' clicks
  in the script open the lower groups first (an opened group pushes the headers below it out of view).
- **Groups, top to bottom**: Instrument (the chosen one's name and "Change", which unfolds the table's instruments;
  the sensor area when the sensor is larger than 4096 px a side; aperture, focal length, field, pixel scale, sensor,
  image size; the filter), Pointing and tracking, Exposure, Sky content, This frame, Optics and seeing, Sensor, View,
  Export, then "Reset photo mode". The PSF model (pupil / Gaussian) and the PSF on smooth light are not offered: they
  are the gates' A/Bs, not choices an observer has.
- **The filter** (Instrument group): the band in use and its wavelength ("V (550 nm)"). On a mono sensor "Filters"
  unfolds two rows of buttons: "As built" (the table's own, `setFilter("")`) and `photo::filterNames()` without G (a
  colour camera's green, taken as V: no filter a mono camera is sold with), U B V R I L g r Ha OIII SII; a pick calls
  `PhotoState::setFilter` (the stars' rates and the PSF follow) and folds the list. A colour sensor shows its bands
  greyed ("Colour sensor: R G B") with the button disabled and the reason as its tooltip. The list is hidden while a
  run is going (`setFilter` refuses during an exposure).
- **Sky content** holds every source an exposure collects, read at the next exposure's start: Stars (the catalogue's;
  off removes the whole star provider: deep stars, fill and deep-sky objects too), under it Deep stars (Gaia, in place
  of HYG), under that Faint-star fill, and Galaxies and clusters (`wantDso`); Nebulae, under it Diffuse H-alpha (the
  all-sky underlay); Planets; Satellites; Sky background, under it the Landscape and sky scene (`wantScene`: the scene
  is used only with the sky background on and no set sky magnitude, `sceneWanted()`), under that Milky Way glow,
  Zodiacal light and Hide sources behind terrain and cloud (`sceneOcclude`); a "Background" line (none / the flat
  sky model / "the scene, rendered at Start" / the scene render once `sceneOwnsSky()`: with the scene on the
  background is the render's and the flat model only its fallback); Atmospheric extinction. Each switch has a
  one-line tooltip. A switch whose parent is off is indented, greyed and keeps the kit row's ids (`<Key>:0` is the
  pill) but ignores clicks; its tooltip says what it needs. The window draws that greyed row itself (the kit's
  `uiToggleRow` has no disabled state).
- **This frame** (open by default, `frame_readout` in the block) is right-aligned read-outs rebuilt four times a
  second while it is open (`PhotoWin::refreshFrame`). "Numbers for" says whose they are: the last exposure's while one
  runs or is done (`skyJson()` -> `limit`, `exposure`; `sceneJson()`; `nebulaJson()`), else an estimate for an
  exposure started now, `PhotoState::limitPreview` (the provider's own `skyNoise`, which `skyBegin` also uses: the
  footprint, the model sky at the boresight, dark and read noise, the extinction there; the target is not drawn and
  nothing is loaded), with a line saying the cut and counts come with the first exposure. Rows: the 5-sigma
  point-source limit per band; the star list's end in Gaia G and what set it (under the noise / the catalogue's end
  / the star cap); stars drawn (catalogued + fill, or "the bright-star catalogue" when HYG drew them) and galaxies
  and clusters drawn; the background's source; the sky at the centre in mag/arcsec^2 and per pixel (e-/s and e- per
  sub; the scene's centre when it is the sky, a colour sensor's numbers in G); the extinction at the centre (mag
  and the share that gets through); with the scene, the clear-sky haze and dust (`scene.extinction`) and the
  sources behind terrain / cloud; the star's FWHM (arcsec, px) and the light within 1, 2 and 4 FWHM
  (`psfEncircled`); then the nebulae in the field, each with a plain line ("brightest part saturated in the source
  data: brighter than shown" when a line `clips`, else "see the note") and the manifest's caveat as its tooltip.
- **"Rendering the scene..."** is the progress line while an exposure waits for its scene render(s)
  (`scenePending()`). With the viewfinder on, the viewfinder (which `begin` turns on) covers the frames the render
  takes. With it off the window sets `PhotoState::sceneHoldEye` (while it is open or a run it started goes on) and
  the eye's own picture is held over the render (SatelliteSimPhotoDraw.cpp): before the render starts, `scenePoll`
  waits one frame (`eyeHoldRequest`), that frame's picture is copied before the UI (`recordPhotoEyeHoldGrab` from
  `recordPreUiCopy`, which `wantsPreUiCopy` asks for that frame only) into a swapchain-format image, and
  `recordPhotoView` draws the copy texel for texel (`sensor_view.frag` with `tex.z < 0`) as the last draw under the
  UI until nothing is awaited, plus `sceneHoldTail` = 8 frames while the eye's clouds rebuild their history. The
  UI stays live over it. `photoScenePoll` runs after `photoWindowTick` so the hold reads the viewfinder the window
  has just set. Without a readable swapchain (`screenshotSupported` false) or during an HQ photo nothing is held.
- **Reset photo mode** (bottom of the window, `PhotoReset:0`, a danger pill: the first click arms it for 3 s and
  reads "Click again to reset"; disabled while a run is going): the landscape lens, the whole sensor, Tripod, pointed
  where the player looks, roll 0, every source on, every instrument's own filter, seeing 2", focus 0, no mask, auto
  stretch with strength 50, the camera's defaults with nothing saved until Export, one exposure, the viewfinder and
  field frame on, the instruments listed.
- **Locked while it runs.** `busy` = an exposure is accumulating or the camera's sequence is active. What defines
  the frame (instrument, area, pointing, roll, tracking, exposure, the sequence's numbers, the alignment) is shown as
  plain text then; optics, noise switches, combine, view and stretch stay live (they apply to the next sub or to
  the display).
- **A change of instrument or tracking keeps the boresight.** `pointingNow` is read first and the pointing is set
  again in the new mount's frame (azimuth / altitude on a tripod, RA / Dec on a tracking mount); typing one coordinate
  of a pair keeps the stored value of the other. "Point where I am looking" takes the eye view's centre through the
  view matrix; "Follow selected satellite" = `setTrackSat` + satellite-rate + `pointAtSat(sel, 0)`, and Satellite
  tracking without a valid satellite refuses with a line of text.
- **Start and Stop** (pinned at the top). Start is always `camera().startSequence(n, gap, live)` (one exposure = one sub), so every
  picture taken from the window passes through the camera: there is a raw frame and a stack to look at and to export.
  "Shutter: At once" is the stepped driver (sim time does not move), "With the clock" the live one; while time is
  paused a run on the clock says that it waits. Stop = `stopSequence()` + `PhotoState::stopExposure()`: the running
  exposure ends with what it has (stepped: the sub-steps drawn; live: the time accumulated, `tEnd` pulled back to
  `tLast`) and is delivered as a shorter sub. Progress reads "Sub k of n: s of t s".
- **The viewfinder is the window's while it is open.** `photoWindowTick` sets `viewOn = switch && !frameHidden &&
  (full screen || (UI shown && the panel sized)) && (exposing || done) && img` every frame (an exposure's start turns `viewOn` on by itself: the switch has to hold against that), and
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
- **Hot pixels** are a switch; the numbers are the instrument's (`hot_pixel_fraction`, `hot_pixel_e_per_s` in
  `data/instruments.json`), and no preset gives its own, so every instrument has the representative 0.02 % of the
  pixels at 20 e-/s of an uncooled CMOS sensor. A change of instrument with the switch on takes the new one's.
- **Settings: the `photo` block** (`photoPrefsJson` / `photoPrefsLoad`, called by `buildSettingsJson` /
  `applySettingsJson`): `instrument`, `mode` (`window` | `binned`), `tracking`, `pointing` (`frame` `azalt` |
  `radec`, `az`, `alt`, `ra`, `dec`, `roll`), `exposure_s`, `sequence`, `subs`, `gap_s`, `live`, `live_stack`,
  `seeing_arcsec`, `focus_offset_um`, `mask` (`none` | `bahtinov`), `shot_noise`, `read_noise`, `hot_pixels`,
  `combine`, `kappa`, `align`, `save_subs`, `view`, `viewfinder`, `viewfinder_panel` (true: the frame in its panel),
  `iso` (a camera body's; 100 = the landscape's base), `field_frame`, `stretch_auto` (true by default: a fixed
  black / white in electrons from one frame turns the next instrument's or exposure's frame black), `black`, `white`,
  `beta`, `stars`, `planets`, `satellites`, `sky`, `extinction`, `deep_stars`, `faint_fill`, `deep_sky_objects`,
  `nebulae`, `h_alpha_underlay`, `scene`, `scene_milky_way`, `scene_zodiacal`, `scene_occlude`, `frame_readout`,
  `filter` (the current mono instrument's band when it is not the table's own, else ""; applied after the
  instrument), `track_sat` (with satellite-rate tracking: `{constellation, member}`, the satellite's constellation
  name and its place in it, `PhotoWin::satKey`). Before the window is first opened the block is kept as loaded and
  written back unchanged (no block loaded = none written, and `get photo` has nothing); after, it is the live state.
  Only the keys present are applied, so a file without the block, or with part of it, loads: a file from before the
  sky content keys has all of it on (the `PhotoState` defaults). `tracking: sat` comes back on the same satellite
  when `satFromKey` finds it in orbit now (not destroyed or re-entered: `rosterFateAt < 2`); else (no key, an
  unknown constellation, a dead satellite) it loads as equatorial and the Exposure group's status line says the
  satellite tracked last time is not in orbit. What defines the frame is skipped while an exposure runs.
- **Ids for scripts** (`ui click <Id>:<index>`): `TimePhotoModeBtn`; `PhotoGrp:<g>` the group headers (0
  instrument, 1 pointing, 2 exposure, 3 optics, 4 sensor, 5 view, 6 export, 7 sky content, 8 this frame);
  `PhotoInstList:0` then `PhotoInst:<i>`; `PhotoFilterPick:0` then `PhotoFilter:<i>` (0 as built, 1-11 = U B V R I
  L g r Ha OIII SII); `PhotoArea` / `PhotoTrack` / `PhotoShots` / `PhotoClock` / `PhotoMask` / `PhotoCombine` /
  `PhotoAlign` / `PhotoView` `:<option>`; the switches `PhotoFrameOn`, `PhotoLiveStack`, `PhotoStars`, `PhotoDeep`,
  `PhotoFill`, `PhotoDso`, `PhotoNebulae`, `PhotoUnderlay`, `PhotoPlanets`, `PhotoSats`, `PhotoSkyOn`, `PhotoScene`,
  `PhotoMilkyWay`, `PhotoZodiacal`, `PhotoOcclude`, `PhotoExt`, `PhotoShot`, `PhotoRead`, `PhotoHot`, `PhotoFinder`,
  `PhotoAuto`, `PhotoFramePanel`, `PhotoSaveSubs` `:0`; the buttons `PhotoPointHere`, `PhotoFollowSat`, `PhotoStart`,
  `PhotoStop`, `PhotoBackSky`, `PhotoShowFrame`, `PhotoFrameMode`, `PhotoPipFull`, `PhotoPipClose`, `PhotoFullBack`,
  `PhotoFullPanel`, `PhotoRecombine`, `PhotoExport`, `PhotoReset` (twice) `:0`; a number is `PhotoNumV:<n>` (click, `ui type`, `ui key enter`) with
  `PhotoMinus` / `PhotoPlus:<n>` (0 az, 1 alt, 2 RA, 3 Dec, 4 roll, 5 exposure, 6 subs, 7 gap, 8 seeing, 9 focus, 10
  kappa, 11 black, 12 white, 13 stretch, 14 ISO). A row scrolled out of the window cannot be clicked: fold the groups above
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
- **Checked, second pass (2026-12-12, RTX 3070 Ti, Release, 1024 x 768 then 1920 x 1009).** The same script, now 383
  commands in one launch (42 s): every Sky content switch off children first and on parents first, each round read
  back through `sensor state` (`sky.want`, `nebulae.enabled` / `underlay`, `scene.want` / `milky_way` / `zodiacal` /
  `occlude`, `sources`, `extinction`); a click on a greyed switch leaves it alone; `sct8` through Ha, OIII, as built,
  Ha (`instrument.filter`); "This frame" before and after a 20 s exposure at the North America nebula (estimate:
  Ha 15.7 at 5 sigma; exposure: Ha 15.3, the list cut at G 20.3 under the noise, 22 + 5425 stars, the scene's sky
  17.02 mag/arcsec^2, haze 0.173 mag, the nebula with no caveat); the satellite key (Starlink Gen2 member 10 ->
  roster index 4402 = first 4392 + 10; an unknown constellation -> equatorial, trackSat -1, the note); Reset (two
  clicks -> landscape, fixed, every source on). The takeover: frames captured while the scene renders
  (`scene.status` "rendering") differ from the frame before Start by 2.7 / 255 on average over 4.0 % of the pixels
  (the window's own text and star twinkle); the same exposure started by `sensor cam seq` with the window closed and
  `sensor view off` differs by 11.9 / 255 over 68.5 % (the sensor's camera). `ui_lowres.py check` passes on the
  script's 18 dumps, and `ui_lowres.py run` on 310 views.
- **Checked, the frame lock and the merged top (2026-12-12, issue_20261212_223639, RTX 3070 Ti, Release).** At the
  report's view (1920 x 1009): unlocked, `camera az=150 el=30` and `az=80 el=15` read back as the pointing within
  1e-6 deg; locked, turns to (120, 25) and (135, 28) leave (80, 15); unlocked at (135, 28), a 3 x 60 s stepped
  sequence holds (135, 28) while the view turns to (60, 20) and (70, 22), and following picks up (70, 22) when it
  ends; closing and reopening keeps the lock; a launch from the settings that run ended with opens locked at
  (70, 22), and unlocking follows the view. `ui_lowres.py check` passes on the window's dumps at the five sizes, one
  exposure and a sequence. `photo_window.satcmd` runs at 1600 x 900 (run.py's default: at 1024 x 768 the open Sky
  content group runs below the window). The harness has no wheel for a window's scroll view and a `ui click` on a
  row clipped by it lands on nothing (no error): the script's Sky content section runs at UI scale 0.85 (before, the
  Atmospheric extinction switch had been missed that way), and it switches the viewfinder with `set photo.viewfinder`.
- **The camera bar and the setup window (2026-12-13, issue_20261213_014255; replaces "Pinned at the top" above and its
  ids).** Three places, one job each. The **camera bar** (`PhotoBar`, the HUD's black rounded panel, `uiHudPanel`,
  zIndex 8: over the HUD, under the windows and the frame's panel) holds what is touched for every shot, left to right:
  the shutter (`PhotoStart:0`, the camera icon in a round accent button; `PhotoStop:0` "Stop" in its place while a run
  goes, with the progress beside it), the exposure (`PhotoNumV / PhotoMinus / PhotoPlus:5`, "s"), the ISO of a camera
  body (`:14`) or an astronomy camera's gain as a read-out, One / Sequence (`PhotoShots`), a sequence's subs (`:6`), the
  frame lock (`PhotoLock:0`, the pin icon, lit when locked; its tooltip says unlocked / locked / held for the run),
  the meter (`PhotoBarMeter`), "A" (`PhotoAutoExp:0`, auto exposure) and "Show the last frame" (`PhotoShowFrame:0`, the
  eye icon) while a frame is put away. The exposure cell steps through `satphoto::shutterSpeeds()` (one entry per - / +,
  past 30 s on in thirds of a stop to 3600 s) and shows `shutterLabel`; typed text is read by `parseValue` (spaces, a
  leading "f/" and a trailing "s" dropped, "a/b" = a / b: "1/4000" and "0.00025" both give 0.00025 s). A camera lens
  (`Instrument::hasStop`) adds the stop cell (`:15`, `fStops()`, `fStopLabel`, applied through `PhotoState::setFNumber`;
  no cell for a telescope). The meter is an EV scale -3 ... +3 (a tick per stop, 140 UI px) with a marker at
  `meter().reading().evOffset`, which `meterPoll`'s `evaluate` keeps in step with the exposure, ISO and stop as they
  change (no new reading); past the scale an arrow at that end and no marker; "no reading" (dimmed) before the first
  reading; "stale" when the boresight has turned more than max(2 deg, a quarter of the smaller field) from where it was
  when the reading arrived (the window records `basisNow().z` on each new `reading().serial`), the sim clock is more than
  120 s from `simTimeJ2000S`, or the instrument changed. A click is `meter().request()`; nothing else meters except the
  auto shutter. The tooltip (held in `PhotoWin::meterTip`: longer than `uiKitStr`'s 160 characters) gives the offset, the
  recommended shutter / stop / ISO, `recLimit`, the metering mode and compensation, and that a click meters. With "A"
  on the shutter calls `meter().shootAuto(subs, gap, live)`: the run starts after the reading, the progress says
  "Metering the light..." while `shotPending()`, and `photoWindowTick` waits for it before it ends the window's run. "A"
  is on for a window with no `photo.auto_exposure` in settings (`adopt` sets it before the prefs are applied) and after
  Reset (with average metering and no compensation). Metering mode (`PhotoMeterMode:<0 average, 1 centre, 2 highlight>`)
  and compensation (`PhotoNum:16`, thirds of a stop, -3 ... +3) are rows in the Capture group. Two rows (the break after
  the ISO, `PhotoBarRow:<0, 1>`) when the one-row width does not fit the screen, or the room beside the window when the
  window reaches down to the bar's strip (1024 x 768: 448 x 81 beside the window; 1280 x 720 and up: one row). The bar is
  built inside `buildPhotoWindow` only while the
  window is open and the UI shown (Tab hides it), after `PhotoWin::fieldGeometry` has made the field frame's segments
  and box for this frame (`buildPhotoFieldFrame` only draws them). Placement: centred 8 UI px under the rectangle when
  every sample point of its edges is in front of the eye and on screen and the bar fits there above the HUD's bottom
  bars (`uiBottomClearance`) and off the window and the frame's panel; otherwise (rectangle off screen or partly off,
  a field wider than the view where only the cross shows, the field frame off, the frame full screen) docked at the
  bottom centre above the HUD's bottom bars, moved beside the window or the panel when it would cover them. Whole
  pixels; its size is last frame's layout. While following the view the rectangle is centred, so the bar is still.
  The **window** is the setup, ordered as a session goes. Its top is two rows: the instrument's name with Change
  (`PhotoInstList:0`, which opens the Instrument group with the list and is lit while it shows), and one status line
  (the warning that keeps the shutter shut, else the progress). Groups: Instrument (while choosing only the list;
  else a one-line summary, field / pixel scale / image size, the sensor area, the filter, and "Details",
  `PhotoInstDetails:0`, folding the six read-outs), Target and pointing (`PhotoGrp:1`), Capture (`PhotoGrp:2`: the
  shutter's clock `PhotoClock`, a sequence's gap `:7`, total and `PhotoLiveStack`), Sky content, This frame (the
  nebulae in the field brightest first by e-/s, five shown, `PhotoNebMore:0` "+ N more" / "Show fewer"), Optics and
  seeing, Sensor, View, Export ("Nothing is saved until you export or save the picture", Export FITS, the last
  export's folder), Reset. A new window opens Instrument and Capture only. "Back to the sky" and "Full screen" left
  the window (`PhotoBackSky` and `PhotoFrameMode` are gone: the panel's X / Esc and `PhotoPipFull`, the full-screen
  bar's `PhotoFullBack` / `PhotoFullPanel`, and the View group's `PhotoFramePanel` do the same). Settings: the block
  adds `groups_open` (nine booleans in `PhotoGrp` order) and `instrument_details`; `frame_readout` is still written
  but no longer read (true in every older file, the old default, it would open This frame).
- **Checked, the camera bar (2026-12-13, RTX 3070 Ti, Release, 1920 x 1009).** At issue_20261213_014255 shot 1
  (landscape 14 mm, frame locked, eye field 120 deg) the bar (481 x 46 px at the report's UI scale 1.125) sits 8 px
  under the rectangle at (719, 763), clear of the window (x 1496) and the HUD (y 925); `ui click PhotoStart:0` takes a
  photo (`camera.stack.frames` 0 -> 1), `PhotoPlus:5` 0.1 -> 0.2 s, `PhotoPlus:14` ISO 50 -> 100 (`gain_scale` 0.5 ->
  1); turned to az 280 (locked) and at a 50 deg eye field (the 104 deg field wider than the view) it docks at
  (702, 871). A new window at UI scale 1.5 shows every group header with the instrument list unfolded (Reset ends at
  y 790 of 855). `groups_open`, `instrument_details`, the lock, the exposure and the ISO survive close / reopen and a
  launch from the run's settings. Perf at the shot with the window open (600 frames, separate launches): GPU 21.20 ->
  21.35 ms, `build_ui` 0.51 -> 0.17 ms. `photo_window.satcmd` (412 commands, 42 s): 0 errors, every outcome read back.
  `ui_lowres.py --only photo` (views `photo`, docked, and `photo_frame`, the 135 mm field: under the frame at 1366 x 768
  and up, docked beside the window at 1024 x 768 and 1280 x 720 where the window covers the place under the frame):
  10 views, 0 failures.
- **Checked, the meter, stop and auto on the bar (2026-12-13, pass 2, 1920 x 1009, UI 1.125).** At shot 1 (pre-dawn
  Tucson) the lookup's "m13" + Enter points the locked frame at az 68.25 (alt 44.1). The marker matches `sensor meter
  read=0` `now.ev_offset` to the pixel's 0.047 EV: -0.117 vs -0.127, -0.352 vs -0.390. A shutter step moves it by the
  table's step without a new reading: 1/10 -> 1/8 +0.32 EV, 60 -> 76 s +0.34 EV, 30 -> 25 s -0.26 EV (the nominal 25 s
  is a quarter stop under 30 s). Turned 30 deg it reads "-0.4 EV, stale", turned back it is fresh again. Auto on, centre
  metering, the night shot became 30 s f/1.8 ISO 4000 from 1/10 (`check=1` on the same path: +0.41 EV against the
  target, 4.98 % clipped in the panel, the dawn sky). Daylight (19:00 UTC, az 20 alt 12, locked): auto gave 1/500 f/7.1
  ISO 100, 0.01 % clipped (meter 0.07 %). Auto off, the typed 1/4000 and f/8 are shot as set (`sub_exposure_s`
  0.00025, `f_number` 8); the SCT has no stop cell. `photo.auto_exposure`, `metering`, `ev_comp` and `f_number` survive a
  launch from the run's settings. `photo_window.satcmd` (489 commands): 0 errors. `ui_lowres.py --only photo` (photo,
  photo_frame, photo_target): 15 views, 0 failures.

### Target lookup (`SatelliteSimPhotoTargets.cpp`, 2026-12-13, issue_20261213_014255)

- **What it is.** The first row of the Pointing group: "Target <name or none>" and the magnifier
  (PhotoTargetBtn:0). The magnifier opens the bottom bar's Look up panel. That is the user's design of 2026-12-02: an
  entry box (PhotoTargetField) and a rightward arrow (PhotoTargetGo:0), where Enter or the arrow commits and a click
  outside the panel drops the text and closes it (textEdit_.blurCancels). The window has the hits under the box,
  live as the text changes (PhotoTargetHit:<i>, at most 8). Each hit shows its name, kind, magnitude and catalogue
  size, and "alt N deg" or "below the horizon". The panel floats at zIndex 20, opaque (panelSolid at alpha 255; the
  HUD panel's translucent black let the window's rows read through), under the magnifier and kept on screen. Its
  footprint in the window is one call at the top of `grpPointing`, plus the `target` key at the ends of
  applyPrefs / prefs.
- **The index** (PhotoTargets::build) is made by the first search, never at start-up. It holds:
  - the 3358 objects of dso_catalog.json (a nebula without V takes its `v_visual`, so M 42 has 4.0);
  - the nebula fields of assets/dso/nebulae/manifest.json whose name no catalogue object carries (12 of 26). The
    layer ids are not keys: "orion", "m16", "m8" would be exact names that outrank the objects;
  - the 417 stars of the star catalogue with an IAU proper name.

  Measured (RTX 3070 Ti machine, Release): 42-59 ms to build, 0.90 MB. Each search adds the bodies that move, as
  the photo path sees them at the sim's time: the 6 planets (PlanetState::geoEci, as PlanetSource), the Moon
  (topocentric: moonGeoEciAt minus the observer, as the satellites' light uses it), the Sun (sunDirEciAt), and the
  comets in cometNow_ (headEnu through eci2enu).
- **Search.** Keys are lower case, letters and digits only. "messier" / "caldwell" + digits read as m / c, and the
  leading zeros of a number after a letter are dropped: "M 31" = "m31" = "M031", "ngc224" = "NGC 0224". Ranking: an
  exact id or name, then the beginning of a name, then inside a name; brighter first within a rank (no magnitude
  sorts last). Display names are the first proper name with the first designation, "Omega Centauri (NGC 5139)".
- **Go-to** (PhotoTargets::gotoHit). A planet, the Moon and the Sun are resolved again at the moment of the go-to.
  - The camera points in its tracking's own frame: a tripod gets az / alt, a tracking mount RA / Dec. Satellite-rate
    tracking goes back to the mount's own, as lookHere.
  - The frame locks through a `frame_locked` patch, photoPrefsLoad: applyPrefs re-marks the pointing, so followTick
    holds it.
  - The eye turns to the target (aimCameraAzEl), and the Target row shows its name until the pointing changes
    (compared with what the go-to wrote).
  - Refusals: a target at or below 0 deg altitude is not pointed at, and the panel says so in one line ("... is below
    the horizon (alt -73 deg): the camera was not moved"); `force=1` points anyway, for the harness. A run that is
    going holds the pointing, and the go-to says so.
- **Harness.** `sensor target find|goto <text> [force=1]|state`. Note that `sensor` itself makes PhotoState: the
  instrument table, nothing on the GPU.
- **Point at selected** (2026-12-15, issue_20261215_203855; `photoGotoSelected`, PhotoPointSel:0). While the sky's
  selection is the Moon, a planet or Galilean moon, a comet or a star (no satellite), the Pointing group's "Follow
  selected satellite" row becomes "Point at selected". It builds a Hit of that kind and calls gotoHit, so the
  pointing, the frame lock, the eye's turn, the Target row and the refusals are the lookup's. A Galilean moon goes as
  a fixed direction (its drawn place now). Checked at shot 6: from RA / Dec 34.5 / 13.0, the newt8 pointed at
  33.66631 / 12.32703, equal to `sensor target find moon`. The 1/1600 s frame's light centroid (r = 400 px) was
  16 / 23 px from the 4096 px centre, which is the crescent's own offset. The lookup's Moon magnitude is the
  selection panel's (`moonApparentMagnitude`, SatelliteSimMoonBases.cpp: Allen's phase law at the observer's phase
  angle and distance; never from moonDirENU.w, which is the light relative to full, not the lit fraction): -6.9 in
  both at shot 6 (a 7 % crescent, phase angle 149 degrees).
- **Checked (2026-12-13, RTX 3070 Ti, Release, user settings, Texas 30.83 N, 2040-12-08 03:00 UTC):**
  - First hits, each at the catalogue's RA / Dec to 1e-5 deg: m31 / "M 31" / ngc224 / andromeda -> M 31; "omega cen"
    -> NGC 5139; orion -> M 42, then Orion B, then the Orion field; jupiter -> Jupiter; moon -> Moon; m45 -> M 45.
    A nonsense string, an empty one and spaces give 0 hits.
  - `goto jupiter force=1`: RA / Dec equal the planet state's to 1e-6 deg, and the eye's `camera look sel` on
    Jupiter agrees with the pointing's az / alt to 1e-5 deg. A tripod holds az / alt (M 45: 94.613 / 59.834 = RA / Dec
    56.869 / 24.105), the sct8 RA / Dec, and the frame is locked after each go-to.
  - The UI: Enter on m45 points; "jupiter" then a click outside leaves the pointing as it was, with the popup closed;
    a click on Omega Cen (alt -73) leaves the pointing and keeps the popup open with the note.
  - A 30 s sct8 exposure after `goto m31` has the brightest extended blob (8 x 8 block medians, half-maximum region)
    at -0.01 % / +0.02 % of the frame's width / height from the centre.
  - `ui_lowres.py` (view photo_target, "orion" typed) passes at the five sizes, after the hit names were made to wrap
    (the 70-character Orion field name was cut by its clip), and photo_window.satcmd passes.

### The gate (`tools/harness/sensor_gate.py`)

One launch, a fixed script, then measurements of the raw dumps against hand formulas in the tool (no shared code
with the app). `python tools/harness/sensor_gate.py [--out dir] [--also extra.satcmd]`, or `--run <dir>` to
re-measure a finished run; `--json` writes the rows. The script pins Tucson (lat 32.2, lon -110.9, 800 m),
2036-03-20, the Sun 15 degrees down and setting, time paused. Measurements below.

### Open in phase 1

- The compute path has run only forced, on a device that can blend (the same objects a device without blending
  gets, but not that device's driver), and without the validation layers.
- No refraction or aberration for sensor sources; planets are points. The Sun and the Moon are not point sources
  either: both are discs in the scene render (`sat_sky.frag -DSKY_SENSOR`), so Live View, an exposure with the scene
  in it and the meter's render all show them, and `scene=0`, `bg=0` or a set sky show neither. The Sun: a
  limb-darkened disc in u at its true size, hidden by the Earth, terrain, the Moon and thick cloud, plus the
  instrument's flare added per view ("The Sun in a frame"). The Moon: the eye's disc (phase, eclipse, earthshine) as
  radiance, 0.122 u at full ("The Moon's disc is radiance", in the extended scene's notes); it rides with the ground
  in a two-part exposure and has no alpha of its own (a star behind it is drawn).
- Sky colour, clouds, terrain, the Milky Way, terrain and cloud in front of point sources: the rendered scene
  ("The scene in an exposure").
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
- **The fill** draws from Gaia's measured count per tile per half magnitude (G 8 to 21, from one GROUP BY over all
  1,811,709,771 sources). A star is a pure function of (seed, tile, bin, i) through a splitmix64 hash, so any two
  fields agree star for star.
- **The fill's density is continuous across tile borders and integrates to each tile's count.** Per bin: a node at
  every tile corner = min(mean count of the 3 or 4 tiles that meet there, 1.8 x the smallest); inside a tile the
  bilinear interpolation of its four nodes, plus a bump (count above the nodes' mean) or times a dip (below) that
  vanishes on the edges and makes the integral the count exactly. On an edge the density is the line between two
  nodes that both tiles compute from the same integers, so there is no step, inside a face or across faces
  (`healpix::neighbour`, HEALPix's own tables; three tiles at the 8 three-face vertices). The 1.8 keeps the dip from
  going negative. Stars: M = ceil(the density's largest value) candidates per (tile, bin), uniform in the tile;
  candidate i is a star when a sixth hash x M is under the density at its place. The EXPECTED number of stars of a
  tile is its count (the number drawn scatters by less than Poisson: chi^2 per tile 0.19 over 35 tiles); 13 %
  more candidates are hashed than stars drawn in the median tile, 55 % at the 95th percentile, 2x at most.
  `tools/photo/STAR_TILES_FORMAT.md` section 4 is the specification.
- **The border statistic** (`check_sky_libs.py --only borders`): for every pair of edge-sharing tiles inside a 4.6
  degree cone, the fill stars with 12 <= G < 17.5 in the strip of width w (tile widths) either side of the shared
  edge, z = (N_a - N_b) / sqrt(N_a + N_b); 1 in the rms for two draws of one density. Measured 2026-12-12 at w = 1/32
  (1.7 arcmin), continuous fill against a fill uniform per tile from the same table: Carina 1.06 against 5.79; North
  America 0.96 against 4.91; Veil 1.04 against 2.08; Rosette 0.94 against 2.39; galactic pole 1.08 against 1.01. At
  w = 1/8 the continuous fill reads 3.1 / 2.6 / 1.6 / 1.5 / 1.0 (11.1 / 9.6 / 3.7 / 4.2 / 1.0 uniform): that is the
  ramp the density has near an edge, not a step (the same strips on a tile's own centre line read 1.0 to 1.35).
- **What is inside a tile is invented.** The table knows nothing below 0.9 degrees: a dark lane narrower than a tile
  is a smooth dip of the right depth, and a tile much richer than its neighbours is a round bump. Real + fill
  agreed with direct Gaia cone counts within 10 % per half magnitude in three test fields (up to 7 % high in a
  patchy galactic-plane field) with the uniform fill; not re-measured with the continuous one.
- **The globular clusters' own stars are taken out of the counts** by the builder (`remove_globulars`;
  `--keep-globulars` writes Gaia's counts as they are, byte for byte the table shipped until 2026-12-12). Per
  catalogue globular and bin a plane is fitted to log(count + 1) of the tiles no globular touches, from the tidal
  radius to 3 degrees outside it (three rounds clipped at 2.5 robust sigma: a plane follows the Milky Way's
  gradient, a ring's median does not); a tile the tidal radius touches is set to the plane where it stands above
  it by 3 x the ring's scatter and 3 x Poisson, and by no more than 2 x the stars the object model itself has in
  that tile at those magnitudes (its luminosity function x the share of its King profile in the tile). Without
  that cap 47 Tuc and NGC 362 lost 2.3 million stars of the Small Magellanic Cloud behind them. Result: 1,181,738
  sources out of 85 tiles for 58 of 155 clusters (omega Cen 230,135; 47 Tuc 188,242; NGC 6752 54,701; M13 45,638);
  M13's tile reads 1,086 at G 20.5 where Gaia has 7,445. 97 clusters show no excess that passes the test (most of
  the bulge's: M22 loses three bins) and their tiles are Gaia's. The file is the same format and size (7.67 MB).
- **Licences**: Gaia DR3 is CC BY-SA 3.0 IGO with the DPAC acknowledgement; HYG is CC BY-SA 4.0. Both are share-alike
  and apply to a shipped tile file.
- **C++ side** (`src/photo/StarTiles.h/.cpp`, no Vulkan; called by `SatelliteSimPhotoSky.cpp`): `StarTiles` holds the two
  tables and reads a tile's prefix on demand (`preload` reads all records); `cone()` selects on the J2000 position as
  the reference does and returns positions at an epoch; `field()` takes a `SkyField` (tangent-plane rectangle in the
  `photo::Wcs` orientation: roll 0 = north up, west right) and selects on the position at the epoch, padding the tile
  search by 10.5 arcsec/yr. `StarFill` is the fill (`density(tile, bin)`, `star(tile, bin, i, &exists)`); `starsInField()` returns the real tier to its `limitG` and the
  fill from `limitG` down.
- **Invariant: the C++ follows the Python references operation for operation** (same order of the HEALPix
  arithmetic, G compared as the stored integer for real stars and as the float32 for fill stars), so the two give
  the same stars to the last bit on MSVC: `tools/photo/check_sky_libs.py` finds 0 difference in position and
  magnitude over 24 cones (3 fields x 4 limits x 2 epochs) and 7 fill fields (pole, plane, a 4-tile corner, limits
  inside bins, a border between three faces, a three-face vertex, the north pole). Reordering that arithmetic, or
  the density's (`+ - * /` on doubles only, in the reference's order), breaks the star-for-star agreement.
- The fill drops a star after two hashes when its 1/8-tile sub-cell (a level-9 pixel) cannot touch the query's
  bounding cone, before any trigonometry; a rim star of a cone is decided from its rounded RA / Dec, as the reference
  does.
- Measured (Release, one thread, `SkyTool time`): a 0.66 x 0.44 deg field to G 12 takes 0.05 ms at the galactic
  pole (12 stars) and 0.23 ms in the plane at l = 80 (46); to G 20.5, 0.25 ms (12 real + 573 fill) and 1.5 ms
  (46 + 3937, 59,229 stars hashed in 4 tiles); a 3.5 deg Rubin field to G 12, 0.21 ms (260 stars) and 0.69 ms (1801).
- With the continuous fill (2026-12-12) the same two fill fields take 0.18 ms (12 + 569, 7,144 candidates hashed)
  and 1.26 ms (46 + 4204, 80,731).
- Gates: `SkyTool selftest <deep-dir> data/dso_catalog.json` (32 checks) and `tools/photo/check_sky_libs.py`
  (32 checks: 6 cones, 8 fill, 5 borders, 13 objects).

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
- **A globular's fitted tidal radius is bounded by 3 x Harris's own r_c 10^c.** Where V_t, r_h and the central
  brightness disagree (reddened or core-collapsed clusters) the two-parameter fit paid with r_t, which is the
  object's footprint everywhere (Terzan 1 335 arcmin, Pal 12 173, HP 1 153, NGC 6397 128). 19 clusters keep r_h,
  take the capped r_t and give up the central brightness (`"fit": "rh+rt"`); the largest r_t is now 47 Tuc's 101
  arcmin. `dso_check.py` fails on an extent out of bounds (3 x Harris, 120 arcmin, r_t / r_h in 2 to 45).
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
- **A layer in Rayleighs overflows a half-float** in bright cores (M42's [OIII] reaches 399 kR, its clipped
  H-alpha 128 kR; the limit is 65,504): on disk a layer is a 16-bit logarithmic code, in memory R32F, or R16F in kR.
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
  than the caller's cut (`notBrighterThanV`), and the remainder does not change with the cut. A draw brighter than
  the catalogue magnitude is dimmed onto it (remainder 0). That is the library's own budget; the photo-mode provider
  replaces "skipped" by the real tier's members inside the cluster ("Sky content": the light budget).
- **The rasteriser subdivides a pixel 5 x 5 towards the object's centre** until a cell is small against the profile
  there (0.15 of the minor-axis distance, bounded by the core radius, the Sersic scale or the disc scale length), so
  the same flux lands at any plate scale: within 0.002 mag of V from 30 px to 0.002 px per object radius (M13, M87,
  M57, M51); under 0.01 px the object is a bilinear point; at 8 px of support or less it is a ring stamp
  ("Sky content"; `DsoRaster::exact` forces the subdivision). Pixels carry their true solid angle (cos^3 of the field
  angle); galaxies are cut at a circle of 1.5 x the 99.7 % radius.
- Against `dso_render.py` at the gate's plate scale (700 px): integrated V within 0.003 mag of the catalogue for the
  8 smooth gate objects (M87 +0.0026, where the reference is +0.0015); image RMS difference 3e-8 to 4e-5 of the
  peak, worst single pixel 2.6 % (the central pixel of M87's cusp, which the reference's fixed 25 x 25 sampling
  under-resolves).
- Measured (Release, one thread): catalogue load 74 ms; lookup of a 3.5 deg field 0.05 ms; M13 resolved to V 16
  0.28 ms (1682 stars), to V 22 17 ms (126,712); M13's smooth raster at 1024 x 1024, 2 arcsec/px, 14 ms.

### Nebula emission layers (`assets/dso/nebulae/`, `data/dso_nebula_layers.json`, `tools/photo/make_nebula_layer.py`, `nebula_layers.py`, `check_nebula_layers.py`; 2026-12-12)

- 26 fields ship as calibrated layers over one all-sky H-alpha underlay, 68.0 MB (cap 80): 21 from NSNS DR0.2 in
  H-alpha, [OIII] 5007 and [SII] 6716+6731 (6 arcsec pixels, 8 for fields over 2.5 deg; about 10 arcsec usable),
  and five south of NSNS's -16 deg limit (Lagoon + Trifid, Helix, Carina, Tarantula, Cat's Paw) in H-alpha only
  from SHASSA at 48 arcsec. The list, with each field and its `dso_catalog.json` ids, is
  `data/dso_nebula_layers.json`. Exposures draw them: "Nebula layers in exposures" below.
- **Neighbours are one field.** `orion` (5.2 deg at 6 arcsec, 3120 x 3120, 15.4 MB) holds M42, M43, the Running
  Man, the Flame, the Horsehead and IC 434: the former `m42` and `horsehead` cuts (2 deg each) ended on IC 434 and
  showed as a rectangle. `m8` (4 deg) holds the Lagoon and the Trifid (the former `m20` is gone); `carina` is 5.2
  deg (was 3.2). A list entry carries every catalogue id it covers, so `nebulaOwns` and the catalogue's links are
  as before. Sizes: the six replaced or widened files were 5.5 MB, the three new fields are 15.6 MB.
- **The underlay** (`manifest.json` -> `underlay`, files `underlay_halpha_<0..5>.png` + `_q`, 9.7 MB) is the
  Finkbeiner (2003) composite itself, the map every layer's H-alpha is fitted to, in its own Rayleighs and in the
  layers' format: six cube faces, each a layer entry (TAN about (0, 0), (90, 0), (180, 0), (270, 0), (180, +90),
  (0, -90); 92 deg and 1536 px, so a face reaches 1 deg = 26 px past the cube's edge and neighbours overlap;
  4.6 arcmin pixels at a face's centre, 2.3 at its edge, against the composite's 6 arcmin FWHM on 3.4 arcmin
  HEALPix pixels). Code step 0.02 R at the faint end (a = 10, c = 0.1: the composite's floor), 0.2 % above 10 R.
  Calibration: nothing is fitted or removed; it is WHAM's 1 degree beam where neither SHASSA nor VTSS has a
  field (most of the north) and 6 arcmin elsewhere, continuum-subtracted, with [NII] partly inside the wide-field
  filters and bright cores clipped (SHASSA near 9.5 kR). Median 0.9 R at high latitude, 4 R on the Orion face.
  **hips2fits returns the Dec = +90 face turned by 180 deg** (FITS's default LONPOLE for that one case): the image
  it gives for (0, +90) is the usual north-up TAN about (180, +90), and the manifest says so. Measured: against
  the per-field calibration cutouts the north face correlates at -0.10 labelled (0, 90) and 0.9999 labelled
  (180, 90). The data gate holds it (faces agree where they overlap to 0.1 - 1.8 %, median; each layer's own
  calibration cutout against the underlay r > 0.996).
- **Border match** (`border_match` per line: `surface` = [s0, s1, s2, s3], Rayleighs). What the line reads along
  the layer's border above its surroundings, as S = s0 + s1 u + s2 v + s3 u v with u = (col - (W - 1)/2) / (W/2),
  v = (row - (H - 1)/2) / (H/2). The surroundings are the underlay for H-alpha and zero for [OIII] and [SII].
  Fitted (builder step 8, every run, from the shipped codes) to the medians of 12 stretches of each side of a
  ring two feather widths deep. When the three tilt terms sum to more than 15 R only the level is kept (9 of 68
  lines: the Heart, California, Crescent, M17, Bubble and Flaming Star in H-alpha): a larger tilt is the underlay
  not resolving the field, and bending the layer to follow it would trade a soft edge for a wrong nebula. Measured,
  the bilinear terms lower the border's rms by under 20 % in every H-alpha field but the Flaming Star (90 -> 37 R
  for a 90 R tilt), which is why nothing of higher order is fitted.
- **Format.** `manifest.json` + per object per line `<id>_<line>.png` and `<id>_<line>_q.png` (the 4 x 4 mean of the
  decoded layer): 16-bit greyscale PNG, value 0 = no data, else **R = c + a (exp(b (v - 1)) - 1)** with the line's
  a, b, c from the manifest (b = 0.002, a = 250 x the noise floor, c = the floor). The quantisation error is at most
  (exp(b/2) - 1)(R - c + a): half the noise floor at the faint end, 0.1% of the value at the bright end.
- **WCS.** TAN about the entry's (ra, dec) J2000, north up. The file's first pixel is the NORTH-EAST corner, +col west,
  +row south; for a pixel centre, xi = -(col - (width/2 - 1)) s and eta = -(row - height/2) s, s = `scale_arcsec` in
  radians. That half-pixel asymmetry is hips2fits's CRPIX = n/2, kept so the grid is the one that was measured:
  Gaia stars against a DSS2 red cutout on the same grid sit within 0.15 px (median) for every 6 - 8 arcsec layer and
  0.48 px for the 48 arcsec ones; the nebulosity itself registers on the red plate within 0.5 px where it correlates.
- **PNG, not raw.** The PNGs take 0.5 - 0.6 bytes a pixel (the code's step follows the
  noise, so the noise costs about 3 bits). A layer is at most 3120 x 3120 (Orion; the rest 1800 or less), decoded on demand off the launch path with
  `stbi_load_16`; the raw-file rule of `docs/FREEZES.md` is about launch-time decodes of far larger maps. If on-demand
  decoding ever has to go, the codes pre-decode to raw uint16 unchanged.
- **Minifying** happens after decoding to linear Rayleighs: 2 x 2 box mips of the decoded image (or the `_q` overview
  for a wide field, so a 20-degree frame never opens the full layers). Stored codes are logarithmic and must never be
  averaged. Negative values are noise about the background: clamp after resampling, if at all. Where layers overlap
  the finer one wins; they are the same sky, never a sum (only the Heart and the Soul still touch, by 1.5 arcmin).
- 1 R = 1e10/(4 pi) photons m^-2 s^-1 sr^-1 = 0.018704 photons s^-1 m^-2 arcsec^-2 at any wavelength (656.28, 500.68,
  672.4 nm for the energy). `nebula_layers.py` (field centre, roll, plate scale, size, line -> Rayleighs + coverage)
  is the reference the C++ loader is checked against: identity on a layer's own grid to 1e-11, the integral within
  0.03% when minified 7.3 x under a 30 degree roll.
- **A layer includes the diffuse sky around its object** (`background_R`, the median of the field edge: 10 R at the
  Veil, 157 R at the Cone). The app has no other diffuse H-alpha, so a layer's edge is a step unless it is feathered
  or the background is subtracted.
- **The H-alpha scale is the linear-range fit only where the Finkbeiner composite resolves the field.** The composite
  is SHASSA or VTSS at 6 arcmin where those exist and WHAM's 1 degree beam elsewhere (most of the northern sky); a
  6 arcmin fit against a 1 degree map is biased low (slopes 0.28 - 0.85) and means nothing. A fit is kept when the
  20-arcmin high-pass of both maps correlates above 0.9 over the fitted pixels (0.97 - 0.99 where resolved) and the
  slopes over 30 - 300 R and 10 - 300 R agree within 5%. Five NSNS fields pass: Orion 0.928 (as two fields: M42
  0.903, Horsehead 0.908), Rosette 0.969, Cone 1.015, M17 1.196, M16 1.332. Every other NSNS object takes NSNS's
  own scale (it is calibrated on WHAM) times their median. **The shipped unfitted layers were built on 0.992** (the
  median when Orion was two fields); the median of the five is 1.015, so rebuilding one of them alone moves it
  2.3 % against its neighbours. SHASSA fields fit at 0.97 - 1.05, as they must.
- **Accuracy that can be claimed.** H-alpha: +-20% on the scale (the spread of those six slopes, on top of WHAM's
  own calibration), not counting clipped cores, and "H-alpha" includes part of [NII] (the 3.5 nm filter passes 6548
  and some of 6584: [NII]-strong objects read high). [OIII] and [SII]: NSNS states +-30% (reference-star photometry
  relative to its H-alpha, no calibrated all-sky survey exists), carried through the H-alpha slope with no offset;
  the line-ratio checks below agree with it for M27's [OIII] and for [SII] in the Veil and IC 443, and contradict
  it in M42's inner 3 arcmin and for M27's [SII]: three loose agreements are not a verification.
- Flux checks (layer / extinction-free H-alpha from the 5 or 2.7 GHz free-free flux density, Dickinson et al. 2003,
  T_e 8000 K, 8500 K for M42): M42 0.58 (A 0.59 mag; clipped, so a lower limit), NGC 281 0.40 (1.0 mag), W80 0.29
  (1.3 mag), M16 0.11 (2.4 mag), M17 0.03 (3.9 mag: most of the radio source is behind the dark cloud). Against
  Celnik's (1983) integrated H-alpha the Rosette reads 1.21; the Helix through the SHASSA route reads 0.94 of Frew et
  al.'s (2013) SHASSA-band flux.
- Line-ratio checks against published spectra (check [4]; every reference was read on its page). A layer ratio is
  in Rayleighs, a photon ratio: **times lambda(H-alpha) / lambda(line) (1.311 for [OIII], 0.976 for [SII]) before
  comparing with a spectrum**, and the expected range allows for [NII] in the H-alpha band (1 + 0.375 [NII]/H-alpha).
  In energy: M27 [OIII]/H-alpha 2.69 (2.4 - 4.2 from one slit, Acker et al. 1992): ok. Veil [SII]/H-alpha 0.75
  (0.76 - 0.84 in radiative filaments, Sankrit et al. 2014, Raymond et al. 2020), IC 443 0.99, Rosette 0.13, North
  America 0.08: shocks and photoionised gas separate as they should. Veil [OIII]/H-alpha 0.91 as a region mean
  (1.54 at the 84th-percentile pixel) against 1.65 - 2.13 at single bright filaments: low or a different region,
  not decided. M27 [SII]/H-alpha 0.032 against 0.17 (that one slit, both lines flagged uncertain): 4 - 5 times low.
- **M42's inner 3 arcmin is not photometric in any line.** In the 97 arcsec box on theta1 Ori C where MUSE measured
  H-alpha 96 kR, [OIII] 62 kR and [SII] 3.8 kR (Weilbacher et al. 2015, Table 4, observed), the layers hold 124 kR
  (81% of the box on the plateau), 180 kR and 33 kR: 1.29, 2.9 and 8.9 times the measurement. So the H-alpha
  plateau is either scaled high or the published figure is being misread (a clip of a rightly scaled image reads
  low). **Star light is part of it**: the survey leaves the Trapezium and theta2 Ori A / B in [OIII] and [SII]. Its
  [OIII] has a 400 kR plateau within 1 px of theta1 Ori C (296 kR over the box before the star pass); pass 1
  replaces it by a 54 arcsec disc filled from its rim (a flat disc with a bright crescent, the layer's 399 kR
  `peak_R`), and leaves theta2 Ori A / B in [SII] (its 53 kR `peak_R`): on the Bright Bar they fail the local-sigma
  test. Look at `build/dso_evidence/m42_core_lines.png` (rows H-alpha, [OIII], [SII]; source, after pass 1, final).
  **The rest is open.** The four Trapezium stars through a 4 nm filter come to about 34 kR ([OIII]) and 23 kR
  ([SII]) averaged over the box (from their V magnitudes): most of the [SII] excess, a seventh of the [OIII] excess.
  What is left is 4.3 times MUSE in BOTH lines, and both ratios would equal MUSE's exactly if the true H-alpha there
  were 410 kR, with the plateau a real clip; the radio flux density's concentration argues the same way, the
  prototype's 74 kR expectation and the integrated extinction (0.6 mag) the other. Settle it with a second
  measured H-alpha surface brightness of the Huygens region before trusting or patching the core.
  The manifest carries the defect as the object's `caveat` (also on the Horsehead, IC 443 and M27, from the list).
  From 3 arcmin outwards M42 falls to [OIII]/H-alpha 0.42 - 0.29 and [SII]/H-alpha 0.18 - 0.12 in energy (no
  published value found for those radii). The integrated H-alpha check (0.58 of the radio value) is dominated by
  this core. `build/dso_cache/m42/hst_ha_core.fits` from the prototype is the obvious patch for the core.
- **The sources clip, at a level that changes from field to field**: M42's H-alpha is flat at 128 kR over 11.5
  arcmin^2 holding 12.6% of the field's flux (its [OIII] "peak" of 399 kR is the Trapezium, see above), M27 is flat at 6.6 kR and 14 kR,
  M17 and M97 have flat tops too; SHASSA stops at 9.5 kR (M8, Carina, Tarantula). `clips` in the manifest marks them
  (the 20 brightest pixels agree to 0.2%); such a layer is a lower limit in its core.
- **NSNS removes compact objects with its stars.** M57 is a hole in H-alpha and a 43 R smudge in [OIII]: it is listed
  and not built. NSNS's continuum HiPS is star-subtracted too and contains the nebula, so it cannot confirm a star.
- **Stars are removed twice.** Pass 1: a compact residual at a Gaia G < 12 star is refilled from its surroundings
  (disc sized on the sky; holes only at 48 arcsec, where both signs replaced the Trifid's core). Pass 2 detects
  compact roundish outliers with no catalogue, and refills one only where a Gaia G 12 - 15 star lies within 2 px and
  the outlier is no larger than half that star's unsubtracted peak (900 R at G 13 in a 3.5 nm filter at 9 arcsec).
  **On shape alone the blind detector eats real knots**: 14% of M27's [SII] and 1.4% of its H-alpha; with the
  position test alone still 1.2% (a tenth of that field lies within 2 px of a G < 15 star). A compact HOLE in
  [OIII] or [SII] is also refilled where H-alpha has no hole at the same place (dust dims every line, so a globule
  shows in H-alpha too; a hole in one line is a subtraction artifact). As built the pass changes the brightest
  5 arcmin of every H-alpha layer by under 0.13% (M42 0, M27 0.0005%) and of any [OIII] / [SII] layer by under 1.7%;
  60,466 of 332,249 compact detections are refilled, 11,255 of them such lone holes. Holes at stars too red for
  Gaia G < 15 that NSNS subtracted in all three lines stay ([SII] of M16, M17, the Soul, NGC 281). In the Veil the refill rate (11%) equals the chance rate (12% of the field is near a star): there the
  pass removes nothing that can be told from noise.
- Gaia G < 15 over a field comes from one source_id range per HEALPix level-6 pixel; a cone or a box with a magnitude
  cut runs into the archive's 60 s limit in the Milky Way.
- Licence: every NSNS-derived file is CC BY-NC-SA 4.0 (non-commercial, share-alike; `assets/dso/nebulae/LICENSE.txt`,
  `THIRD_PARTY_NOTICES.txt`). The app is free, so they ship; a commercial build must leave that folder out.
- Licence of the underlay: the CDS HiPS `CDS/P/Finkbeiner` it is cut from declares `ODbL-1.0` (attribution, and a
  database adapted from it stays under ODbL; `hips_copyright` CNRS/Unistra, `obs_copyright` "Composite map by
  Douglas Finkbeiner (2004)", "available to the public"). The six `underlay_halpha_*` files are shipped under
  ODbL-1.0 with that attribution and the three surveys' acknowledgements (`LICENSE.txt` section 5); it is not
  non-commercial, so a commercial build may keep the underlay and the SHASSA layers and drop only the NSNS ones.
  As read from the HiPS record and the paper, not from counsel.
- Gate: `tools/photo/check_nebula_layers.py` in `build/dso_venv` (round trip, WCS, size, reader and the underlay's
  faces decide the exit code; flux, ratios and borders are reported). `tools/photo/nebula_contact_sheet.py` writes
  the sheets to `build/dso_evidence/`.
- **The border table** (check [7]; reported, a side is flagged past 3 x the line's `noise_R`). Per layer, line and
  side, the median and 90th percentile in the feather strip of what the edge steps from: `R - background_R` with
  the underlay off, `R - border surface - underlay` (H-alpha) or `R - border surface` (the others) as drawn.
  Flagged layers, 2026-12-12: underlay off H-alpha 19 of 26, [OIII] 13 of 21, [SII] 10 of 21; as drawn 9, 9, 6.
  Worst side medians before (above `background_R`): Horsehead S 127 R, Heart E 72, Carina W 49 (p90 287), M8 E 60
  (p90 368), North America S 53 (p90 183). As drawn: Orion 1.9 R at most (1.1 x noise), Carina 1.6, M8 2.2,
  Rosette 1.1, every SHASSA field under 0.5 x noise. **Still flagged in H-alpha: the fields the underlay does not
  resolve** (WHAM's beam): Flaming Star W 92 R (41 x; IC 410 just outside its south-east corner is smeared into
  the underlay), Crescent E -55, Heart N -16 / E 15, Bubble 15, North America W -12, California, IC 1396,
  Jellyfish, Cave. [OIII] and [SII] flags are small in Rayleighs (Orion [OIII] W -0.6 R against a 0.16 R noise).

### Nebula layers in exposures (`src/photo/NebulaLayers.*`, `SatelliteSimPhotoNebula.cpp`, `tools/nebula_tool`, `tools/harness/sensor_nebula_gate.py`; 2026-12-12)

- The 26 layers and the all-sky H-alpha underlay are in every exposure (`PhotoState::wantNebulae`, on by default;
  `sensor set nebulae=0|1`, `sensor nebula`; the underlay has its own switch, `PhotoState::nebulaUnderlay`, `sensor
  nebula underlay=0|1` / `sensor set underlay=`, on by default): subs, stacks and FITS exports read the same
  target. Nothing is opened at start-up: the manifest is read by the first exposure with nebulae on, a PNG by the
  first exposure whose field holds its layer; with the underlay on that is every exposure (one to three faces).
- **The loader** (`photo::NebulaLayers`, no Vulkan; `NebulaTool` drives it without the app). `renderLayer` is the
  reference reader's `render_one`, operation for operation: the integer part of the scale ratio as a box pre-binning
  of the decoded image (the shipped `_q` overview from 4 up), then k x k bilinear samples per output pixel
  (k = 2 x the remaining ratio, rounded up, at most 8), one sample when magnifying; a sample counts inside the
  layer's footprint and on data. The field's trigonometry is replaced by dot products: a direction is linear in the
  output pixel, and so are its components along a layer's east / north / centre axes (both grids are central
  projections of one sphere, so a layer's footprint is a quadrilateral and its four corners bound its box).
  `tools/photo/check_nebula_loader.py` holds the two together: 13 single-layer cases (own scale, overview, bins 2 / 3 /
  16, magnified, SHASSA, edges, the 3120 px layer's corner, three underlay faces) and 10 composites (with and
  without the underlay, a cube corner where three faces meet, the north pole over five faces, a level-only border
  match) agree to 1.4e-7 of the value (float32 against float64), coverage exactly.
- **The composite** (`NebulaLayers::composite`, mirrored by `Layers.composite` in `nebula_layers.py`). Per line:
  first the underlay's faces the field touches (H-alpha only), in the manifest's order and in ABSOLUTE Rayleighs,
  `out = out (1 - alpha) + R x gain x alpha` with `alpha` = coverage x a smoothstep over the faces' fixed 8 pixels
  (inside the 26 two faces share, so the cross-fade is complete and the sky has no seam at a cube edge); then the
  layers coarsest first, `out = out (1 - alpha) + (R - B) x gain x alpha`, `alpha` = coverage x feather. The finer
  layer lies over the coarser: the same sky, never a sum. **B is the line's border-match surface** (see "Nebula
  emission layers"), evaluated at the layer pixel under the output pixel's centre, whenever an underlay face is
  drawn (in `use` with a gain above 0): an H-alpha edge then fades into the underlay, an [OIII] or [SII] edge to
  zero along its own plane. With the underlay off B is the scalar `background_R` in every line and the layers fade
  to zero from one level, as they did before there was an underlay. The feather is a smoothstep of the distance to
  the layer's edge over 5 % of its shorter side, clamped to 4 to 64 layer pixels (`kNebulaFeatherMaxPx`;
  `PhotoState::nebulaFeather`, `sensor nebula feather=`). Negative values (noise about the background) are kept:
  clamping would bias the mean up. `gain` is the extinction at the layer's centre, frozen per raster; a layer
  whose centre is under the horizon is left out. The underlay has no centre: it takes the extinction at the
  field's centre (one value for the frame) and is left out when that is under the horizon. `renderLayer` with a
  negative feather leaves `cover` bare (the reader's `render_one`), which is what `NebulaTool render-one` asks.
- **Line light to electrons** (`Instrument::lineElectronsPerPxSec`): `R x 0.018704 photons s^-1 m^-2 arcsec^-2 x
  (arcsec/px)^2 x A_eff x tau x QE_b x T_b(lambda)`, then x cos^3 of the field angle (a pixel off the axis sees less
  sky; the sky background has the same term). No magnitude and no zero point: a line is not a continuum.
  `T_b(lambda)` (`photo::bandResponse`) is the band's response at the line relative to its peak. The band table has
  only an effective wavelength and a width, so the curves are ASSUMED, tabulated in `Instrument.cpp`, linear between
  knots: Bessell (1990) B, V, R, I as remembered for a mono camera's filters (their integrals: 96, 89, 159, 130 nm
  against the zero points' 97, 88, 147, 150 nm; I's is rough at 130 nm and holds none of the three lines); for a colour sensor (`bayer`) the R / G / B of a Sony filter array
  under an IR-cut filter closing at 700 nm (representative shapes as remembered from the maker's relative-QE plot, not a table; integrals 100, 98, 94 nm); L = 1 from 400 to 700 nm;
  Sloan g, r as trapezoids. `QE_b` is the band's one number from the table, taken as the QE at the line.

  | band | H-alpha 656.28 | [OIII] 500.68 | [SII] 672.4 | presets |
  |---|---|---|---|---|
  | colour R | 0.815 | 0 | 0.738 | landscape, widefield, smartscope |
  | colour G | 0.050 | 0.808 | 0.050 | |
  | colour B | 0 | 0.505 | 0 | |
  | V | 0.032 | 0.480 | 0.016 | sct8, newt8, research1m |
  | r | 0.964 | 0 | 0.878 | decam, rubin |
  | R / B / L / g (filters) | 0.829 / 0 / 1 / 0 | 0 / 0.319 / 1 / 0.974 | 0.766 / 0 / 1 / 0 | `filter=` |
  | Ha / OIII / SII (7 nm) | 1 / 0 / 0 | 0 / 1 / 0 | 0 / 0 / 1 | `filter=` |

  So a colour camera shows H-alpha red and [OIII] teal (G + 0.6 B), a V-filtered mono telescope sees a nebula
  almost only by its [OIII] (M27 well, the Rosette hardly), and DECam / Rubin's r sees H-alpha and [SII].
  The inconsistency this leaves: a colour sensor's R is given Cousins R's zero point (147 nm) while its curve
  integrates to about 100 nm, so its continuum (stars, sky) is about 1.4 x generous against its lines. The line side
  is the one that matches the sensor (QE 0.55 x 0.815 = 0.45 at H-alpha; the maker's plot gives about 0.48).
- **Filters on a mono instrument** (`Instrument::setFilter`, `PhotoState::setFilter`; `sensor use <id> filter=` or
  `sensor set filter=`): `B V R I L g r`, or 7 nm narrowbands `ha` / `oiii` / `sii`; `none` gives the table's own
  back. The filter replaces the instrument's one band (its QE kept, the FITS `FILTER` and `sensor state` follow) and
  stays with that instrument. The narrowband bands are in the band table: zero point = 7 nm of the continuum's
  photon flux per nm at the line (R's 7.27e7 for H-alpha and [SII]; 1.21e8 for [OIII], 45 % of the way from V's to
  B's, which is Vega at 500 nm), the star's magnitude there by the same relations (as R; V + 0.45 (B-V)). So stars
  and the sky drop by the bandwidth ratio (7 / 147 against R) and the line passes whole. Not modelled: [NII] in an
  H-alpha filter, the filter's own peak transmission, the mono sensor's QE falling to the red (0.8 is kept), the
  PSF's band (a narrowband PSF is built as a 20 % band about the line).
- **The provider** (`PhotoState::NebulaSource`, registered after the sky's). `nebulaBegin` (in `begin`, before
  `skyBegin`) finds the layers whose bounding cone meets the field at the exposure's start, middle or end; nothing
  is decoded there. A field static on the sensor (the sky provider's 0.05 px test): one raster through the first
  boundary's axes over the layers' union box, one image layer, added once x the exposure (a live exposure: x each
  batch's time). A moving field (a fixed mount, alt-az rotation): a raster through the batch's middle axes over the
  target PLUS a margin (the batch's own drift + 16 px, 64 to 768), cut into image layers no larger than the target
  (an image layer is cut to the target when it is made), added per batch as stamps along the path of the sky under
  the target's centre, each with its share of the batch's time; the stamps are a pixel apart, or half a layer pixel
  apart where the layers are coarser than the target (a 6 arcsec layer on 0.38 arcsec pixels is smooth over 8 px),
  at most 256. The margin is why the entering edge is not dark: a raster cut to the target would leave the strip
  that drifts in empty until the next raster. Remade when the path leaves the margin or the field has turned 3 px
  at the target's corner.
- **Planetaries with a layer.** `PhotoState::nebulaOwns(catalogue id)` is true when this exposure draws a layer that
  lists the object (M27, M97, the Helix): `skyBegin` then leaves its parametric model out, so the two are never
  summed. With nebulae off, or the folder missing, the model is back. M57 has no layer and keeps its model.
  The Helix's layer is H-alpha only (SHASSA): through V it is nearly dark where the model, by its V magnitude, was
  bright.
- **What the data cannot claim is carried, not fixed**: `sensor state` -> `nebulae.exposure.in_field[]` lists each
  layer in the field with the manifest's `caveat` (M42's inner 3 arcmin, ...) and `clips` (the lines whose core is
  flat-topped: a lower limit). A window should show both next to the frame.
- **Cost and memory.** Decoded images (full layers, overviews, pre-binned copies) are kept as float32 up to 256 MB
  (`NebulaLayers::setCacheLimit`, `sensor nebula cache=`), least recently used first out; an 1800 x 1800 line is
  13 MB, Orion's 3120 x 3120 lines 39 MB each, an underlay face 9.4 MB; the Orion field alone holds 133 MB
  (three lines, their overviews, one face), and the gate plus the twelve evidence frames stay between 185 and
  254 MB by evicting: the limit is now within reach of an ordinary session.
  A layer's lines are decoded in parallel (`std::async`), the resampling runs on up to 16 threads.
- **Measured** (RTX 3070 Ti, Release, 2026-12-12; `sensor state` -> `nebulae.exposure`): reading the manifest
  1.9 ms. Decoding costs 25 ms a file for a 1200 x 1200 line and 51 ms for a 1712 x 1712 one (summed over the
  threads; six files at once take 29 ms of wall time). **With the underlay every exposure's raster box is the
  whole frame** (before it, the box was the layers' footprint and a field with no layer paid nothing). First
  exposure on the Orion field, `widefield` binned 4 (1562 x 1044; 1 layer x 3 lines + 1 face): raster 237 ms =
  decode 139 + resample 86 + the upload, of a 394 ms exposure; again at another roll 113 ms with nothing decoded;
  the same field with the underlay off 75 ms (box 819 x 818). The underlay alone, same target: 49 ms. The Veil on
  `smartscope` (1920 x 1080, 3 lines, 2 faces): 184 ms first (decode 53), 128 ms after. `widefield` native
  4096 x 4096: Orion 601 - 636 ms of a 1.5 s exposure, the Veil 785 ms, Carina 546 ms; M27 on `sct8` 4096 x 4096
  619 ms of 1.32 s (H-alpha alone under the filter 320 ms, [OIII] alone, which has no underlay, 179 ms). A fixed
  mount over 60 s on Orion binned 2 (box 3252 x 2216 with its margin): 1.59 s of a 3.37 s exposure. A moving
  field pays the raster again whenever its drift leaves the margin. The underlay's share is the resampling of
  one or two faces over every output pixel (about 17 ns a pixel of wall time): it is the first thing to cut (a face magnified
  20 - 100 x is smooth enough to be rastered at a quarter of the frame and upscaled).
- **A layer behind the view has no box** (`layerBox`, 2026-12-12). The covering cone takes layers up to 1024 / f
  radians past the field's edge (about 50 degrees for `landscape`), so a wide frame's list holds layers whose four
  corners all lie behind the view (87 degrees or more off its axis). Their box is empty; before, any corner behind
  gave the whole target, and a 147-degree `landscape` frame rendered every layer near its horizon over all 6.6 M
  pixels to put nothing in: 1.5 s of a 1.9 s composite, about 20 composites in a 600-s fixed exposure. A layer with
  only some corners behind still takes the whole target. `in_field[].render_ms` / `box_px` time each layer's renders.
- **The underlay at nodes** (`Nebula::rasterSplit`, `sensor nebula nodes=0|1`, default 1; 2026-12-12). Where a face
  pixel (4.6 arcmin) spans 24 or more target pixels, the faces are composited at nodes s = floor(face pixel / 12 /
  target pixel) apart (at most 64; a coarse NebulaView whose pixel centres land on the nodes) and added as ONE
  scaled image layer over the whole box; the layers are composited at full resolution over their own union box only,
  as the full composite there LESS the nodes' blend (the GPU's weights, computed on the CPU), so the sum is the full
  composite exactly inside the layers' boxes and the bilinear blend of the nodes outside them (a twelfth of a face pixel apart: at a quarter, the blend rounding
  off the faces' own bilinear kinks left the lambda Orionis ring's worst pixel 1.07 % of the brightest off in `sensor_nebula_gate`; at a twelfth
  that frame is composited at full resolution and passes).
  Where the face pixel is coarser than that (`landscape`: 177 arcsec a pixel, a face pixel 1.6 px) the nodes go 4 px
  apart when the underlay is faint against the frame's noise: a probe composite at nodes 8 px apart, its brightest
  node x 2 x the exposure, under 0.2 x a pixel's 1-sigma noise (`skyPixelSigma`; `nebulae.exposure.
  underlay_peak_sigma`, `underlay_node_px`, `underlay_node_ms`). The electrons per layer in `in_field` / `underlay`
  are the nodes' x s^2 for the faces (a node stands for s x s pixels).
- **Gate**: `build/dso_venv/Scripts/python tools/harness/sensor_nebula_gate.py` (one launch; numpy, scipy, Pillow).
  77 rows, all pass. What it holds and what it measured:
  - electrons: the frame total, a 4 x 3 grid of boxes (or annuli to 10 arcmin) and every pixel against the reference
    reader's Rayleighs x the conversion written out in the gate (curve values interpolated by hand): the Orion
    field (the `orion` layer over the underlay) on `widefield` binned 4 at roll 0 and 35 (R 1.845e8, G 5.647e7,
    B 2.025e7 e- in 60 s at roll 0), the eastern Veil on `smartscope` at roll 0 and -50, M27 on `sct8` binned 4:
    totals within 0.0001 %, boxes within 5e-6 of the box (M27's annuli 4e-5), the worst pixel 2e-5 of the brightest (limits 1 % / 3 % /
    0.5 %). (The first run read -0.0011 % on every row: `kRayleighPhotons` had been typed 0.018704029 for
    0.0187042315. The gate is that sharp.) The hand values moved with the data: before the one Orion field and
    the underlay this frame held R 8.369e7, G 4.652e7, B 1.977e7.
  - the underlay: the same Orion frame with `underlay=0` (R 9.935e7, G 4.924e7, B 2.043e7: the layer alone, on
    its scalar `background_R`), and a field with no layer in it (the lambda Orionis ring, 83.8 / +9.9, roll 20:
    R 9.693e7, G 8.651e6 e- in 60 s, nothing in B because only [OIII] reaches it), each against the reader to the
    same limits; the state must list no layer in the target there and one face under the Orion field.
  - position: the least-squares offset of the app's frame against the reference at the same centre / roll / scale
    is under 1e-6 px in all seven frames (limit 0.5 px); the frame at roll 35 against the reference at roll 0
    correlates at r = 0.000, so a wrong roll would not pass.
  - with and without: (stars + nebulae) - (stars alone) on M27 = the layer over the underlay by hand (3.091e6 e-
    in 30 s through V), so the planetary's model (5.43e6 e- when the layers are off) is not under it; `sensor sky
    objects` drops NGC 6853 when its layer is drawn.
  - a moving field: M27 alone, 6 s under a fixed mount (1 raster with a 64 px margin in 4 tiles, 24 stamps) holds
    618,008 e- against 618,144 tracked (-0.022 %, limit 0.2 %).
  - narrowband: M27 through `filter=ha` 3.403e6 e- in 30 s = its H-alpha and the underlay's by hand; a V = 10,
    B-V = 0.65 star 13,502 e- in 10 s against 13,505 = 7 nm of R's continuum (-0.02 %: the aperture now sits on
    the underlay's gradient); a 21.8 mag/arcsec^2 sky through the Ha filter 0.4776 e-/px = the sky's 0.4238 + the
    underlay's 0.0538 at that field (-0.002 %): **a narrowband sky is no longer the continuum alone**.
  - The reference reader and the loader share the resampling rule by construction (`check_nebula_loader.py`), so
    these rows test everything between the loader and the target: pointing, roll, the pixel grid, the line
    conversion, the layers' time, the stamps. They do not test the layers' own calibration.
- Packaging: `assets/` reaches the exe whole (POST_BUILD copy + `sat_sync_runtime_sources`) and
  `cmake/PackageRelease.cmake` ships `assets/` whole, so `assets/dso/nebulae/` with its `LICENSE.txt` and
  `manifest.json` (150 files, 68.0 MB) is in `build/Release` and in the package with no CMake change. The NSNS layers are
  CC BY-NC-SA: a commercial build leaves the folder out and the provider reports `note` (no nebulae, the
  planetaries' models back).
- **Evidence** (`tools/harness/scripts/sensor_nebula_evidence.satcmd` run through the gate's `--also`, then
  `tools/photo/nebula_evidence_sheets.py <run>`: whole frames, a hard "deep" stretch and native crops at each
  layer's centre, north-east corner and east edge; 300 s, stars, sky 21.8, pupil PSF). What the frames show:
  - M42, the Flame and the Horsehead, the Rosette, the Veil's arcs (red and teal apart), the North America, M27
    and Carina read as themselves; under a fixed mount (60 s, `widefield` binned 2) the nebulae smear along the
    same 78 px as the star trails. In the app's frames (stars on) the former Horsehead and Carina cuts leave no
    line at native scale or at the deep stretch, and Barnard's Loop's side of the Orion frame glows from the
    underlay.
  - **Edges** (`tools/photo/nebula_edge_check.py <captures dir>`: the reference reader's composite of each
    evidence frame, and per layer, line and side the step across the feather beyond the slope on either side of
    it, from zone medians one feather wide). Before the underlay and the wider cuts 60 of 106 borders in these
    frames stepped by more than 3 x the line's noise, the worst 173 R (the Horsehead cut's south side, 85 x: IC 434
    ran off it); now 15 of 64, the worst 23 R in H-alpha (North America S, where the underlay is WHAM's beam) and
    12.6 R on the Rosette's east side (9.4 x its 1.35 R noise). Orion: no side over 8.3 R (S, 4.9 x); Carina: none
    over 14 R (2.5 x). With the underlay switched off the same layers give 31 of 64.
  - **What still shows at the deep stretch is a change of texture, not of level**: inside a layer the picture is
    6 - 48 arcsec sharp, outside it the underlay is 6 arcmin (or 1 degree) smooth, and the 64-pixel feather (6.4
    arcmin of Orion, 16 of Carina) cross-fades between them along a straight line. Carina's SHASSA layer also
    carries its star-subtraction dots to that line. A wider cross-fade or a middle-resolution skirt would hide it
    (open, below).
  - The layers' own marks show at a hard stretch: M27's [OIII] has a dark wedge from the core to the south-west
    and both its lines a dimple west of the core (star removal); Orion's H-alpha a cross near Alnitak;
    faint backgrounds are mottled at a few R. **Carina's wider SHASSA cut holds a CCD bleed trail** of p Carinae
    (158.0 / -61.69): a horizontal bar about 30 arcmin long, up to 4700 R, plain in the 300 s frame; another,
    east of the nebula's core, was already in the old cut. SHASSA's continuum subtraction does not remove them and the builder
    has no patch step (open). The underlay itself carries a bright bar west of M42 near 81.5 / -5.4 (origin
    not examined), visible only where no layer covers it.
  - At the Tucson site of the gates the sky model reads 18.5 to 19.6 mag/arcsec^2 and buries everything but M42
    and M27 in a display stretch: the evidence frames set `sky=21.8`.
- Open, edges: (1) the nine H-alpha fields the underlay does not resolve keep a soft edge of 10 - 90 R; the cure is
  in the data: the builder already caches each NSNS field's `halpha_wide` cutout (the field + 2 deg at 30 arcsec),
  which would make a middle-resolution skirt layer under each of them. (2) The feather's 64-pixel cap is still a
  constant; with the underlay under it a wider cross-fade costs nothing in level and would soften the texture
  line. Tried offline at 15 % of the short side with a 512-pixel cap: Orion's square is gone, but an object that
  fills its field loses light in the ring (share of the layer's light in a 15 % ring: Orion 16 %, the Veil 17 %,
  the Cone 29 %; in the present 5 % ring 2, 3 and 11 %), so the width has to be per layer, from where its own
  emission ends: a `feather_px` in the manifest. (3) The Heart and the Soul are one field on the sky (2.7 deg apart) and still two layers. (4) The underlay
  is sampled bilinearly from 4.6 arcmin pixels: fine for a 6 arcmin beam, facets on nothing yet seen.
  (5) The underlay is in every exposure: gates that measure a sky level with nebulae on now hold 1 - 100 R of
  H-alpha (0.1 % of a 21.8 mag sky per Rayleigh through R) and pay its raster; `sensor_nebula_gate.py` is the
  only gate re-run with it. (6) The bleed trails in Carina (above) want a per-object patch list in the builder.
- Open: no PSF on this light (the layers are 10 arcsec sharp at best: on `sct8` they are already 26 px soft, on
  `landscape` they are sub-pixel and would need the star PSF); a layer magnified more than about 4 x shows its
  bilinear facets (SHASSA's 48 arcsec on anything but `landscape`); the nebulae are not in the exposure's noise
  limit (`skyBegin` counts the sky model only); extinction is one value per layer; the stamps of a moving field
  translate only (rotation inside a batch is not drawn).


## Subsystem: The extended scene (`SatelliteSimPhotoScene.cpp`, `sat_sky.frag -DSKY_SENSOR`, `tools/harness/sensor_scene_gate.py`; 2026-12-12)

The air, twilight, clouds, terrain, sea, city lights, aurora, airglow, Moon-lit surfaces, Milky Way, zodiacal light
and skyglow as **linear radiance in a float32 image at the sensor's projection**. `sensor expose` adds it to every
exposure ("The scene in an exposure" below); the render's own interface is the functions below and the harness
command `sensorscene` (`hdoc.py sensorscene`).

- **Unit: u.** 1 u = the radiance of a white diffuser under the Sun above the air = E_sun / pi = -26.74 + 2.5
  log10(pi x 206264.8^2) = **1.075 mag/arcsec^2 (V)** = 4.01e4 cd/m^2 (`kPhotoSceneUnitMag`). The sky pass's air is
  4 pi L / E_sun (its phase functions have a mean of 1), so the sensor variant takes the air's `color` and `airFront`
  x 1/4 into u (2026-12-12, sky-bodies.md "Twilight"; read as u it was 4 x, 1.5 mag, day and twilight: the zenith
  with the Sun 45 deg up from 4.5 km read 0.105 u = 4200 cd/m^2); a white diffuser (the terrain's albedo x cos) is
  in u as it stands, and the city dome, airglow and background added after the tap are in u. Electrons:
  `u x Instrument::skyElectronsPerPxSec(1.075, band)`. A 22.0 mag/arcsec^2 sky is 4.27e-9 u.
- **Clouds and the ground's sky light in u** (2026-12-13, issue_20261213_014255). The Sun / sky table's sky radiances
  (layers 1-3, `cv2GroundSky`) are in the air's units, 4 pi L / E_sun, and what the march makes of its Sun's colour
  (layer 0) with the droplets' phase (mean 1) is too: so the physical render bakes the table x G / 4
  (`photoSceneLutGain`), which takes the clouds, the march's fog and dust, the far layer, the sea's cloud reflections
  and the terrain's sky light into u with the air (night terms, the Moon's light and the city's are not in the
  table). The ground is Lambert's in the variant (the eye's direct term is 1.5 x cos capped at 1, a look; its bounce,
  0.3 x the albedo x sin(Sun) on every face, is the face's ground view x the albedo x sin(Sun), 0 on flat ground; the
  under-cloud Sun term 1.0 x, not 1.5 x), and "Terrain sky light" is held at its physical 8. The eye's variants are
  byte-identical. Measured (report shot 1's place, 32.0 N 111.4 W 1448 m, 2041-01-08 19:00 UTC, Sun 35.4 deg,
  `sensorscene render` probes, u): zenith 0.0435 -> 0.0416 (1670 cd/m^2), the ground 222 / 385 / 2023 m off 0.356 /
  0.294 / 0.291 -> 0.199 / 0.168 / 0.170, opaque cloud (transmittance < 0.05, its median) 60-90 deg from the Sun 1.97 ->
  0.51 (twice a white sheet facing the Sun before), 10-20 deg 4.25 -> 1.10; clear sky 30 deg from the Sun 0.071 ->
  0.065, 10-20 deg 0.138 -> 0.117 (the march's dust). The
  zenith against models: Kittler's clear sky (Linke turbidity 2.5 / 3) 0.038 / 0.050 u; a plane-parallel Monte Carlo
  of the place (Rayleigh tau 0.081 at 1448 m, aerosol 0.06, g 0.7, ground albedo 0.25) 0.038, and with the sim's own
  air (aerosol 2.1e-5 / m x 1200 m = 0.0075 at the site) 0.028: the render is 1.4 x that. The auto-metered frame (az
  20 alt 12) went from 1/500 f/7.1 to 1/500 f/5.6; clear sky 84 deg from the Sun / near ground in its as-shot pixels
  0.105 -> 0.167 (the Monte Carlo for the real place: 0.23 to 0.28 for albedo 0.3 to 0.25). What is left is shared
  with the eye: the day map as albedo (0.36 here, `sensorscene` ground / (mu0 T + diffuse); a desert's visible
  albedo is ~0.2-0.25) and the aerosol (an eighth of a clear desert day's). Twilight: the clear zenith rows are not in
  the table (`sensor_scene_gate.py` unchanged); a sunlit cirrus over the zenith at Sun -6 lost its share (13.23 ->
  13.37 mag/arcsec^2 with 1 % of it in the disc).
- **The eye's night is not in u.** With the eye's gains a moonless dark zenith reads 2.65e-4 u (10.0 mag/arcsec^2;
  1.81e-4 of it airglow): 62,000 x the physical sky. Every night source carries its own look gain, so the sensor
  render swaps the gains, it does not scale the frame.
- **`sat_sky_sensor.frag.spv` / `sat_sky_sensor_clip.frag.spv`** are `sat_sky.frag -DSKY_SENSOR` (+ `TD_CLIPMAP`): the
  tap sits right after the half-res cloud composite, before the eye's Milky Way / zodiacal
  blocks, exposure and tonemap, and returns early. `pc.sunDirENU.w` carries `flags + log10(G) / 16` (the variant
  re-derives sin(Sun el) from `.z`, as SKY_ENV). Every other variant is byte-identical with and without it (checked by
  SHA-1 over all `.spv`: 145 of 147 files unchanged by the 2026-12-12 defect pass, the two sensor variants 624,020 and
  633,436 bytes); the shared edits are macros and constants that expand to the old values (`SKY_CITY_GROUND_K`,
  `SKY_NIGHT_GLOW_K`, `kCityHeadM`, `kGlitSrc2`) and `#ifdef SKY_SENSOR` blocks. **A sensor-only change goes in the
  variant or in the gain set, never in `cloud_v2_march.comp`**: the march has no sensor variant (six pipelines per
  SPV), so anything it draws for the sensor is reached through its uniforms alone.
- **The pre-gain G.** The cloud targets are half-float (smallest step 6e-8, ceiling 65,504): a 4e-9 u night would be
  zero. The physical gain set is uploaded x G and the tap divides by G. **The Sun's light carries G too**: the Sun /
  sky table (`cloud_v2_sunlut.comp`, layers 0 to 3 and the ground's sky light `cv2GroundSky`) is stored x G
  (`cloud.cityGlowTint.w`, `SatelliteSim::photoSceneLutGain`; 0 / 1 = none, the eye), so every Sun-lit term the
  march, the far layer, the reflections and the terrain's sky light take from it is x G, and the air's in-scatter
  is x G in the variant. The table is baked again when G changes (`cv2SunLutKey[4]`): as a render starts and as it
  ends. Auto: G = 10^(0.5 (-Sun el - 2)), clamped to 1 .. 1e6: 1 down to Sun -2, 1e4 at -10, 1e6 from -14 down. Twilight
  at the zenith is 1e-6 to 1e-8 u from Sun -10 to -16: at G = 1 (the old rule above -18) the march's Sun-lit dust
  and cloud light sat in the half float's subnormals, and its 6e-8 steps drew green / magenta contours across a
  twilight frame's sky (issue 20261212_174412, Huntsville at Sun -10: render centre 1.9e-7 u). No cloud below 15 km is
  Sun-lit past -4 degrees, so the brightest Sun-lit value stays far under the ceiling. Direct sunlight the variant
  computes itself (terrain, the sea's glint) is still x 1: it is zero once G passes 1 except on peaks above ~4 km.
  Across 95 renders (night, Moon, twilight, city from 3 km, aurora) no pixel is non-finite or at the ceiling; the
  brightest pre-gained value is 627 (a city light, 6.3e-4 u).
- **The air is marched fine in the frames that are read** (flag 32 of `pc.sunDirENU.w`, set by `recordPhotoScene` for
  the last `kPhotoSceneFineFrames` = 2 frames of a render): `viewSamplesMin` / `Max` at least 64 / 512 (1.6-km steps
  over the 100-km reference path; the eye's settings are 6 / 96, 17 km) and the aerial-perspective volume bypassed
  (`apW` 0), so every pixel runs the loop. At the eye's step a twilight sky's in-scatter, which changes ~10 x over a
  step's height, drew contours of constant elevation in R and G (the eye's TAA hides them; a frame's stretch lifts a
  1 % ripple into a band): issue_20261212_193019 (Greenville 33.56 N 91.29 W, 350 m, Sun -5, `landscape` az 25 alt
  21), the rms of each sky column's residual from a 61-px quadratic 0.28-0.45 % in R / G -> 0.03-0.06 %; Sun -2
  0.13 / 0.05 %, Sun -8 0.02-0.04 %. Neither the AP volume (`clouds_v2.sky_ap 0`), the fog / dust, the clouds, the
  satellite glow bins nor G (1000 for 31.6) changed the contours; `clouds.view_samples_min 32` alone took them to
  0.06-0.10 %. Cost: the two frames 66 ms against 40 (1920 x 1009), ~0.05 s a render. The fine integral is the
  more accurate one: the zenith twilight against Patat et al. (gate `twilight measured` rows) -6 13.57 / 13.30, -9
  17.28 / 17.00, -12 19.80 / 19.73, -15 21.60 / 21.62 (the coarse loop 13.18, 16.53, 19.32, 21.48). The sky model's
  twilight ramp (sky-bodies.md "Twilight") is fitted to the fine render: the gate's Sun -12 row reads 19.681
  against 19.683 (19.309 with the knots of the coarse render). The gate's naked-eye-limit row at -12 now reads 5.69
  against Belokrylov's 4.94 (limit 0.6; 5.33 with the too-bright ramp): the threshold model's, not the sky's.
- **The physical gain set** (`photoSceneApplyGains`, called just before the `CloudParams` upload): Moon light
  2.5e-6 x G of the Sun's; night-sky light on surfaces 0.003 of the full Moon's; aurora x 4.27e-8 / 0.02 x G with the
  eye's Moon dim divided out; city light on the ground 1.25e-5 u x G per unit of the night map (1.0 = 0.5 cd/m^2);
  the march's city light on clouds, fog, dust and rain OFF (`cloud.ambientGain = 0`: the variant adds its own, below);
  airglow off (it is in the background), or with flag 16 at half the
  natural zenith sky with the background giving that half up; the twilight ramp's uniforms disabled (twilight is the
  rendered scatter); white balance, TAA jitter and the orbit grade zero.
- **The background is the model the stars are gated by**, in the tap, for sky rays, x the cloud transmittance:
  `darkSkySkyMag` (natural 22.0 + the city dome) + `moonSkyBgMag` + `beamSkyRatio`, the Milky Way from its magnitude
  anchor, and the zodiacal light + gegenschein from Leinert et al. (1998) in S10 units (2.08e-11 u): 259 x (90 /
  elongation)^2.23 in the ecliptic inside 90 degrees, 147 at 135, 180 at the antisolar point, x exp(-1.5 (sin b / sin
  elongation)^2), **minus the pole's 77** (the natural sky already holds the all-sky part). The Moon's scatter in the
  air is this model, not the render: surfaces and the sea do not reflect a Moon-lit sky.
- **City light on the clouds is the march's, in the sensor's model** (2026-12-15, issue_20261215_202659 /
  issue_20261215_203134). The eye's term (`cloud_v2_march.comp` "CITY LIGHT FROM BELOW": the night map with its blue
  base ((0.006, 0.006, 0.0132) on all land; the eye's floor is a luminance of 0.002, the base's 0.0065) through a
  compressive curve, x `cloud.ambientGain`) is off in the gain set (`ambientGain` 0, which also keeps the fog / dust
  and the dome-from-above term dark: the background model holds the skyglow; at the physical gains the eye's term lit
  every cloud over land navy blue at 2 to 4 x the dark sky). In its place, when `sensorSkyTint[0].w > 1.5`, the same
  march samples take the sensor's linear model: the map's B-spline at mip 3 (the eye's read) less the base and
  `kSensorCityFloor` 0.0005, x `sensorSkyTint[1].w` (= `kSensorCityU` x G, written by `photoSceneApplyGains`; the
  slot was unused, no GpuCloudParams change) x 0.6 x `cv2.grain.y` x `lC`, in `cloud.cityLampTint`. `grain.y` is
  3 / `lC` at a thick deck's base seen from below, and the march's integral over a thick base is about a third of its
  base sample's `lC`, so a thick base seen from below returns ~0.6 x the map (sensor_scene_gate `cloud_city`: implied
  map value 0.276 on defaults, 0.47 on the user's settings; with x grain.y / 3 it read 0.15). The far layer
  (`cv2_far_lit.glsl`, also `cloud_refl.comp`) takes the flat form: x 0.6 seen from below, x 0.25 from above, x (1 - T).
  So the light has the cloud's 3D shading, thin edges and the air in front (`odA`, per sample): at Bonoua (52 km from
  Abidjan) the low clouds' brightest are 2.3e-7 u (R/B 7, reddened by the air) and the sliver at Warnes 1.3e-7 u.
- *History.* Until 2026-12-15 the term was a flat share added in `sat_sky.frag` after the composite (the tap):
  map x 1.25e-5 x 0.6 (0.25 from above) x the opacity along the ray x `smoothstep(0.15, 0.6, opacity past a haze
  allowance exp(0.10 / slant))`, in a fixed lamp colour, bilinear. Near the horizon the allowance (x 7.4 at a slant
  of 0.05) made the gate a cliff across a few percent of transmittance, and with no air in front the clouds over a city
  50-100 km off read 1.4e-6 u (150 x the sky): hard-edged white bands in a photo (1.7 % of neighbouring cloud pixels
  jumped by more than 40 display levels at issue_20261215_202659; now 0.01 %). Live View drew it on top of the eye's
  own term. With the B-spline read, clouds over a rural site within ~80 km of a large city now glow faintly (Bonoua,
  overhead: 2.8e-8 u, 2.7 x the clear sky there; the bilinear tap read nothing at that cell); Death Valley's stay dark
  (gate `cloud_dark` 0.133 of the clear zenith).
- **City ground in the variant.** A sensor resolves a lamp where the eye's pattern draws a glow: the street lamps'
  heads are 0.25 m (`kCityHeadM`, the eye's 1.2), the glitter's sources 0.1 m with no halo (`kGlitSrc2`, the eye's
  0.3 m + a halo twice as wide, which made a 2.5-m soft disc on the ground from 30 m), and a neon sign's post lights
  its pool in the lamp's colour (the sign's blue on the pool flooded 40 m of ground: 57 % of the lit ground within
  60 m of a Phoenix street was B > 1.6 R, 0.4 % now). Every one is normalised, so the footprint's light does not
  move: Phoenix from 3 km (6 x 3.5 km) 0.1123 cd/m^2 against 0.1159 before (-3 %; median 0.0069, 99th
  percentile 1.43, brightest pixel 25.4); the street frame's ground mean 0.0594 against 0.0580 cd/m^2, its brightest
  pixel 163 against 27 cd/m^2. What is left in a street-level frame is the layout itself: the pools light the
  procedural city's flat albedo, so a white roof is a lit quadrilateral with straight edges (it is in the day view
  at the same place), and every lamp lies on the ground plane. The raw night map close up is no alternative
  (`clouds.city_lights_strength 0`): bilinear 5-km texels in the residue's colours (red, green, yellow).
- **The Moon's disc is radiance** (`kSensorMoonFlux` / (`kSensorMoonEyeMean` x `kMoonAngR`^2) x G on the eye's disc):
  its mean is the gain set's moonlight over its solid angle, 2.5e-6 x the phase law x pi / (pi r^2) = 0.122 u (4900
  cd/m^2) at full at the mean distance. Measured at Mauna Kea, Moon 82 degrees up, phase angle 6.5 degrees (phase law
  0.858), radius 0.284 degrees: mean 0.0816 u = 3270 cd/m^2, brightest 0.165 u; mean x solid angle / pi = 2.006e-6 u
  = 0.935 x the 2.145e-6 the ground is lit with (the air's 6.5 %, the same as the eye's disc at 4.2 km against 30
  km); the Moon-lit snow beside it 1.70e-6 u (albedo 0.86). The eye's disc mean is 0.195 x the phase law (0.1671
  measured from 30 km). Earthshine and the eclipse's red ride on the same factor (the eye's 0.0008 of the lit disc:
  about 8 x the real earthshine).
- **The fog / dust layer is extinction, not cloud.** With `clouds_v2.coverage 0` the render's transmittance is still
  0.990 at Mauna Kea's zenith and 0.923 to 0.947 over Phoenix: the clouds-v2 fog / dust / ice-fog layer
  (`cv2FogDust`, `clouds_v2.dust_amount` 0.5, `fog_amount`, `ice_fog_amount`), marched with the clouds whatever the
  cover (Phoenix: 1.000 with `knockout +fog_layer` and with `dust_amount 0`; Mauna Kea: 1.000 with `dust_amount 0`,
  unchanged with `ice_fog_amount 0` or `fog_amount 0`: it is the dust). It is an aerosol the sim models, so the
  1 to 8 % it takes from what comes from one direction stays (stars, the Milky Way, the zodiacal light);
  `sensor state` -> `scene.extinction` reports it (`clear_sky_transmittance` = the clearest sky pixel of the render,
  `clear_sky_mag`), `sources_behind_cloud` counts only lookups under 0.9 x that, `sources_through_haze` the rest. It
  comes on top of the stars' own extinction (`extinction=1`, which already has a standard aerosol). In a field near
  the horizon the layer itself passes that 0.9 (Phoenix, 15 degrees up: clearest 0.907, 0.2 at the horizon), so
  `sources_behind_cloud` there counts stars behind deep haze too.
  **The model background is not dimmed by it**: the tap multiplies it by `min(transmittance x exp(kSensorHazeTau /
  slant), 1)` (slant on the observer's vertical, floored at 0.05). Haze of albedo ~1 under a near-uniform night sky
  scatters back in what it takes out. The march's city term used to do that by accident (the night map's blue base
  lit the dust 2 to 4e-9 u along a dark site's horizon); with that term off and the background x the full
  transmittance the sky fell to 0.35 x within a degree of Owens Valley's skyline (transmittance 0.28) and the
  gate's terrain row lost the edge (90th percentile 10.9 px against 1.2). The cost: within 3 degrees of the horizon
  a cloud of transmittance over 0.14 does not dim the background either (0.56 at 10 degrees, 0.77 at 22). Under a
  Moon the lit dust still adds to the model's own Moon scatter (2.2e-8 u at Mauna Kea's zenith: the gate's Moon row).
- **It takes the frame.** `photoSceneBegin` aims the camera (boresight, roll, a field of view that covers the field at
  the window's aspect, below the camera's own 0.5 degree limit), pauses time, turns sky TAA and render scale off,
  marches the clouds at full rate and restarts their history; `recordPhotoScene` (top of `recordPrePass`) draws the
  variant into an R32G32B32A32_SFLOAT image at the swapchain extent each frame; `photoSceneFinish` reads it back and
  restores everything. **The eye's picture is wrong for those frames** (physical gains, the sensor's camera), so the
  Planetarium sky (`skyBgLitePipeline`) draws it: nothing reads it, and the full one doubled the frame's sky cost.
  Alpha = the surface's distance in metres where the ray ends on terrain or sea, else -(cloud transmittance).
- **Neither render-scale controller may lower the scale while a render runs** (issue_20261213_014255 shots 2-3).
  `recordPhotoScene` draws only at `renderScaleNow` 1, and two controllers set the scale every frame:
  - The orbit render scale latches on above 30 km of eye height and off below 25 km (`updateOrbitRenderScale`). While
    latched it capped `renderScaleNow` at 0.8 whatever `photoSceneBegin` set `renderScale` to.
  - The dynamic resolution can step `renderScale` down mid-render.

  A render under either never drew a frame. After 48 + 240 frames the exposure gave up ("failed (the model background
  instead)") and the frame was the flat `sensor_bg` model: sky in every direction, no horizon, ground or limb. That
  model below the horizon passes the raw clip in B and was drawn as a neutral grey half-disc.

  Now `refreshRenderScaleNow` ignores the latch while `photoSceneBusy()` (the latch itself is kept, so the eye returns
  to 0.8 after the render), and `updateDynamicResolution` stands still while a render runs. Reproduced: climbing to
  31 km and back to 29.2 / 27.6 km, then exposing at the reporter's pose, gave the reporter's own levels (white 286,677
  / 2,618,304 e- against their 286,672 / 2,642,454).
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
- **Gate** (`python tools/harness/sensor_scene_gate.py`, one launch, 60 to 80 s): the rendered zenith against `stars
  skymag`, limit 0.2 mag. Measured: moonless dark site 21.989 against 21.984 (+0.004); full Moon 82 degrees up 17.976
  against 18.134 (-0.159, all of it the Moon-lit dust layer, transmittance 0.991 at coverage 0: 2.4e-8 u with `bg=0`);
  Phoenix 17.233 against 17.234 (-0.000; +0.058 while the background was x the dust's 0.947).
  **Defect rows** (the last five renders; hand values, the reason beside each in the script): thick cloud (sky rays
  of transmittance under 0.05) at a moonless dark site against the model's clear zenith 0.181 / 0.170 / 0.145 per
  band (band 0.1 to 0.5: darker than the sky, not black, never the 0.87 to 1.42 of the blue clouds), its B/R against
  the clear sky's 0.80 (0.7 to 1.4; the blue clouds' was 1.64); thick cloud over Phoenix (5.05, 3.83, 1.86) e-6 u =
  0.158 cd/m^2 = a night-map value of 0.526 through `1.25e-5 x 0.6` (0.05 to 1: it is the city's light, linear in
  the map); Phoenix from 3 km straight down 0.1123 cd/m^2 against the 0.116 measured before the sensor's lamp sizes
  (within 10 %: the upward light did not move); a street frame's lit ground with B > 1.6 R 0.45 % (limit 5 %; 57 %
  with the sign-coloured pools); the Moon disc's mean x solid angle / pi against the gain set's moonlight x the
  phase law 0.934 (0.80 to 1.0: the air's 6.5 % at 82 degrees from 4.2 km). **Twilight** (2026-12-12, sky-bodies.md
  "Twilight"): the Sun -12 row is PASS/FAIL (render 19.257 against the ramp's 19.309); the two low-sky rows within 0.75
  (+0.44 on the Sun's side, +0.04 opposite); `twilight measured` rows: the zenith at Mauna Kea + 22.0 against Patat et
  al. (2006) less Paranal's night, + 22.0, within 0.5: -6 13.18 / 13.30, -9 16.53 / 17.00, -12 19.32 / 19.73, -15
  21.48 / 21.62; -18 scatter 0.025 x the natural sky (under 0.25); the naked-eye limit at -12 (fov 100) 5.33 against
  4.94 (0.6). The -12 row read 19.60 at G = 1 (before the twilight pre-gain, 2026-12-12): the march's haze and cloud
  light lost in the half float's subnormals was 0.28 mag of the zenith.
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
  - Clouds on a moonless night at a dark site (Death Valley, cover 0.6, transmittance under 0.05): (0.82, 0.76,
    0.63) e-9 u = 0.19 / 0.17 / 0.14 of the model's clear zenith (4.5e-9 u), B/R 0.78 of the clear sky's: darker
    than the sky and slightly warm (the moonless sky light through the cloud, reddened by the air in front). Over
    open ocean 1.1e-9 u against 6.8e-9 beside them. Over land they were blue and 2 to 4 x the sky until the
    march's city light went off (above; Hawaii's 2.1e-8 u was the same term).
  - Clouds over a city (Phoenix, the same cover): thick bases (5.0, 3.8, 1.9) e-6 u = 0.157 cd/m^2 = 14.6
    mag/arcsec^2, a night-map value of 0.53 at mip 3; the clear gaps between them 2.0e-7 u, grey (an overcast over a
    large city is commonly put at about ten times its clear sky; as remembered, not looked up).
- **Open**: the twilight sky's colour is too red at sea level (Sun -12 zenith R/G 1.19, B/G 1.36 in solar units
  against Patat's 0.93 / 1.75; Mauna Kea 0.88 / 1.91), and soft ridges of ~0.5 % remain at Sun -6 (the Psi table's
  bilinear kinks; sky-bodies.md "Twilight"); the aurora's skyglow gate in
  `cloud_march.comp` is still the eye's; the Moon glitter on the sea,
  the Moon's corona / halo and lightning are the eye's values / G or absent (not physical; the Sun's disc is the
  tap's own, physical: "The Sun in a frame", below); the Moon's disc rides
  with the ground in a two-part exposure, has no alpha of its own (a star behind it is drawn) and takes no
  background in front of it; city light on clouds is a flat share of their opacity (no 3D shading, none on thin
  cloud, none on fog and dust); a moonless cloud top seen from above takes 0.2 of the terrain's night-sky light (the
  march's constant: about a third of a white cloud's return); the haze allowance is one constant (`kSensorHazeTau`
  0.10: the variant does not see `cv2FogDust`), so a `dust_amount` well over the default brings the horizon band and
  the dimmed background back, and thin cloud low in the sky does not dim the background; the Moon-lit dust adds to
  the model's Moon scatter; the city's lamps lie on the ground plane and their pools light
  flat roofs; the city sprites are a pass the render does not have, and the ground keeps the eye's 2 % cut where
  they would draw (`cityParams.y` 0.98); the render is at window resolution, so a sensor wider than the window is upsampled ("Limits" below
  has what a tiled render needs); nothing dims the eye's view while a render runs.

### The scene in an exposure (`SatelliteSimPhotoSceneHook.cpp`; 2026-12-12)

- **What an exposure's light is made of**, with `scene=1` (`PhotoState::wantScene`, the default), `bg=1` and
  `sky=model`:

  | Light | Comes from |
  |---|---|
  | The air's glow (natural 22.0 mag/arcsec^2), the city dome, the Moon's scatter, the beams' sky glow | the scene render: the sky model `sat_sky.frag SKY_SENSOR` adds for sky rays, behind the clouds' transmittance. The flat `sensor_bg` grid is **not** drawn (`sceneOwnsSky`) |
  | Twilight | the scene render's own scatter (within 0.5 mag of measured twilight, sky-bodies.md "Twilight"); the model's twilight ramp is off in the render |
  | Clouds, terrain, sea, city lights on the ground, aurora, Moon-lit and sky-lit surfaces | the scene render |
  | The Milky Way's diffuse light | Gaia's counts less the stars the exposure draws (`scenemw=counts`, `SatelliteSimPhotoStarlight.cpp`), added to the render's sky directions x extinction, behind terrain and clouds; the render leaves the eye's panorama out ("What an exposure's light adds up to" below) |
  | The zodiacal light, the gegenschein | the scene render (`scenezod`) |
  | Stars to the exposure's limit, the fill, globulars' stars | the star providers (`SatelliteSimPhotoSky.cpp`), x extinction x `sceneTransmit` |
  | Galaxies, planetaries, globulars' smooth remainder | the deep-sky rasters, x `sceneTransmit` at the object's centre at mid-exposure |
  | Planets, test sources, satellites | their providers, x `sceneTransmit` (a satellite per segment, at its middle) |

  Starlight is counted once: what the star providers draw is left out of the diffuse light, and what they skip
  (fainter than the list's cut or under the limit) is in it ("What an exposure's light adds up to" below).
  `scene=0`, `bg=0` or a set `sky=<mag>` leave the scene out (the phase-1 exposure: `sensor_bg` with the model or the set
  value, nothing in front of the sources). A render that cannot start (an HQ photo or cinematic owns the frame, the
  Potato / Planetarium sky tiers, the full sky pipelines not built yet) falls back to the flat model for that
  exposure (`scene.status` = `failed ...`, `scene.note`).
- **The order of an exposure.** `begin` -> `sceneBegin` marks the exposure as waiting; `SatelliteSim::photoScenePoll`
  (every frame after `photoPoll`, outside command recording) plans the render from the exposure's times (so a
  sequence's sub, whose `t0` is patched after `begin`, is planned right), calls `photoSceneBegin`, waits
  `sceneSettleFrames` (48) drawn frames, `photoSceneFinish`, copies the image (`photoSceneImage`), and on a second
  pass does it again; `recordPhoto` holds every batch back while `scenePending()` (a live exposure starts after
  the render: time is paused for it). Then each batch calls `sceneAddBatch` after the providers.
- **The aim.** The render is aimed at the mean of what the target sees over the exposure (a 7 x 5 grid of target
  points at five instants, as ENU directions), rolled to the sensor's up at mid-exposure, with the field that
  holds every one of those points + 3 %. So an off-axis window, a tracked exposure's drift over the ground and a
  rolled field are covered; `scene.coverage` is the share of the points inside the render (1.0 in every case run).
  The target is filled by direction, not by `photoSceneResample`: a target pixel's ECI direction through the
  sensor's axes -> ENU -> `mat3(skyView)` -> the render's pixel (one 3 x 3 matrix per raster), bilinear, x
  `skyElectronsPerPxSec(1.075, band)` x cos^3 of the field angle; three bands read R, G, B, one reads the luminance.
  Outside the render the light is zero.
- **`photoSceneBegin` holds the camera's auto-level off** (`camLevelEnabled`): left on, a rolled render lost its
  roll over the settle frames (a 52-degree roll at the western horizon under equatorial tracking: coverage 0.68).
- **The tracking rule.** The ground's part (air, clouds, terrain, sea, city lights, aurora, the model background)
  is fixed to the observer's ENU frame; the sky's part (Milky Way, zodiacal light) to the inertial frame. One render
  holds both, riding with the ground, while the two drift apart by less than 24 target pixels at the target's centre
  over the exposure (`scene.drift_ground_vs_sky_px`; `landscape` binned, 30 s fixed: 2.4 px; 600 s at bin 4: 23.5). Past that (`scenesplit=auto`)
  a second render without the Milky Way and the zodiacal light is made: sky = (first - second) / the clouds'
  transmittance, continued down each column behind terrain and thick cloud (it is smooth) and averaged 7 x 7 where a
  cloud is in the way (the clouds' dither differs between two renders); ground = first - sky x mask.
  - A part that does not move on the sensor (under 0.5 px anywhere) is one raster added once x the exposure
    (the ground under a fixed mount; the sky under equatorial tracking).
  - A moving part is rastered at up to 8 key instants (`kSceneMaxKeys`; a new key when a pure shift leaves the
    corners more than 3 px off, or the drift passes a quarter of the target's short side) with a margin, in up to
    four image layers, and added per batch as whole-pixel stamps along the path of the target's centre, straight
    between the batch's ends. The stamps of one part over an exposure are bounded (1.2e9 target pixels written, 16 to
    256 stamps): a 750 px smear is stepped every few pixels.
  - The sky's part under tracking gets the ground's mask (terrain 0, cloud transmittance) averaged over the
    exposure at each pixel's own sky direction (up to 32 instants), so a mountain drifting across the Milky Way
    dims it in proportion to the time it covers it. Where the sky's part is the moving one (a fixed mount, long
    exposure) its mask is the key's instant and moves with the stamps: sky light leaks across a terrain edge by
    up to half a key's drift.
  - `widefield` 60 s equatorial at 4 degrees altitude (11.5 arcsec/px binned): ground 77 px of path, 1 key, 80
    stamps, 0.77 px left at the corners; sky static.
- **The fog and dust take no sky light by night in the render** (cloud_v2_march.comp, the fog / dust march: `skyF x
  (1 - nightF)` when `cloud.sensorSkyTint[0].w` = 2, which `photoSceneApplyGains` sets for the physical gain set only;
  0 in the eye's frames, whose CloudParams fill starts from zero). The sensor variant adds its background behind the
  haze undimmed (haze under a near-uniform sky scatters back what it takes out), so the march's sky light on the haze
  counted that light twice; with the Sun 12 degrees down it was the Sun LUT's grazing twilight light, red, and noisy
  pixel to pixel. Measured (issue_20261212_174412 shot 7: Huntsville, 2040-11-09 23:40 UTC, Sun -11.9, Moon +26,
  `widefield` window on M31, a thin cloud over two thirds of the field): the render's per-pixel scatter 3.0e-8 u (30 %
  of the sky) -> 3e-10 u, and the cloud's side had +5.8e-8 u in R alone (R / G 1.66 against 1.07 beside it), gone. The
  ground part's stamps smeared that grain along the rows (equatorial, field frame on the sky: the ground drifts
  along rows) and a stack registered on the sky smeared it further (the shot 8 streaks): both go with it. By day and
  in twilight (`nightF` < 1, the Sun above -5.7 degrees at the haze) the term stays.
- **Renders per exposure: 1 or 2, at the sim's clock.** A stepped exposure does not move the clock, so the scene is
  the scene at its start; a long exposure across twilight or a moonrise holds one instant's light (and one instant's
  clouds). A sequence's later subs take the first sub's render again while it is under `sceneMaxAgeS` (120 s of
  sim time) old and still covers them (`sceneReuseNext`, set by the camera's sequence; `scene.reused`).
- **Occlusion** (`PhotoState::sceneTransmit(dirEci, t)`, `occlude=1`): the render's alpha at the source's ENU
  direction at time t, nearest texel: 0 where the ray ends on terrain or sea, the clouds' transmittance elsewhere, 1
  outside the render. Asked per batch for moving sources (so a star setting behind a ridge under a fixed mount
  goes out when it gets there), once at mid-exposure for sources drawn once and for deep-sky rasters (a tracked
  star that the ridge crosses during the exposure is all there or all gone), per segment for satellites (the
  truth list's electrons include it). Not handled: the edge is one render pixel wide (1.4 to 5.4 target pixels in
  the cases below); a source's PSF wings are not cut by the edge; the cloud mask is the render instant's;
  a galaxy is dimmed whole by its centre's value; `scene.sources_behind_terrain` / `_cloud` count lookups, not sources.
  A clear sky is not quite clear: the clouds-v2 fog / dust layer is in the transmittance at any cover (0.990 from
  Mauna Kea, 0.92 to 0.95 over Phoenix; "The fog / dust layer is extinction" above), so every star is 1 to 8 % down
  with the scene on (the model background is not); `scene.extinction` reports it.
- **The eye's view during a render** is drawn with the sensor's gains and camera for the 48 (or 96) frames, and its
  clouds restart their history afterwards. `begin` turns the viewfinder on, which covers it. With the viewfinder
  off, an exposure started from the photo mode window holds the last picture of the eye's own view over those
  frames (`sceneHoldEye`, "The photo mode window": one frame's wait before the render, a copy taken before the UI,
  8 frames past it); one started by the harness with `sensor view off` and the window closed shows them.
- **Cost** (RTX 3070 Ti, Release, window 1280 x 720 / 1600 x 900): one render 0.78 to 0.84 s (1.06 s under a cloud deck),
  two 1.6 to 1.9 s; the rasters and their uploads 20 to 85 ms per exposure for one part (3124 x 2088 x 3 on 12
  threads), 365 ms with a tracked sky part (the mask at 32 instants per pixel). Whole exposures, wall time with /
  without the scene: `widefield` binned 10 s at the zenith 0.90 / 0.012 s; `landscape` 30 s fixed, stars and
  satellites on, dark site 23.7 / 23.6 s, with clouds 25.3 / 22.9 s, city 27.8 / 26.6 s (the stars' and satellites'
  splats are the cost); `widefield` 60 s equatorial over a horizon 3.6 / 1.3 s; `landscape` bin 4, 600 s fixed
  45.0 / 43.0 s. A full-target layer is 96 MB
  (three bands, 3000 x 2000) on the GPU and the same in staging for three frames, twice when there are two parts.
- **Limits that show in a frame.** The render is at the window's resolution: `landscape` binned is 2.9 target
  pixels per render pixel at 1280 x 720 (2.3 at 1600 x 900), `widefield` binned at the zenith 5.4, and a ridge line
  is the render's aliased edge, bilinearly enlarged (steps a pixel or two high). Smooth light has no PSF.
  **A Reflect site's column is the background model's term, not the beams' light** (issue_20261213_005916, 43.49 N
  92.67 E, 4.3 km, Sun -11.8, `landscape` az 138 alt 7):
  - The tap adds `beamSkyRatio` (the stars' limit model: 16 azimuth sectors x (0.25 / (sin el + 0.25))^2) as image
    light. It makes a band about 36 degrees wide from the horizon to the top of the frame: 14.5 x the sky beside it at
    25 degrees up (2.36e-6 against 1.6e-7 u), peak 1.85e-5 u at the base.
  - The beams' own light (the light volume's air, ground and clouds: `cv2.beam.z`, display Suns with the per-site
    compression) is not in the physical gain set, so the tap's / G leaves it at the eye's look value / G (G = 1e5 at
    Sun -12).
  - The eye's column at the same pose is a compact glow at its base (20 x its sky) with no excess 25 degrees up.
  - Measured by attribution (`sensorscene render` at that pose):
    - With `bg=0` the band is gone: 0.48 x the sky beside it at 25 degrees, base peak 2.7e-7 u.
    - With `bg=0 g=1` the light volume shows its own structure: a fan of shafts converging on the site, base peak
      1.85e-2 (the eye's linear 1.9e-2), 39 x the sky at 25 degrees.
    - At the auto G of 1e5 that light is 1e-5 of its display value.
  - Open: a physical beam light (uncompressed irradiance x G in the sensor's set, the march's air term included)
    would replace the model term in the image.

  **Nothing in the sensor path moves light sideways but these** (measured 2026-12-13, issue_20261213_014255):
  - the pupil PSF on points: an isolated 246,000 e- star has 2.4 % of its light past 2 px, 1.5 % past 5 px and
    1.35 % past 20 px (its halo);
  - the bilinear enlargement of the render;
  - the display's box average.

  There is no blooming, charge spill, veiling glare or ghosting: `photo::simulateFrame` clamps each pixel at its full
  well. Below
  about half a degree of field a cloud is the march's dither grain. A street-level city frame shows the layout's
  flat roofs as lit quadrilaterals. The Moon's disc saturates a long exposure (0.08 to 0.12 u); the Sun's is not
  drawn. Twilight frames follow measured twilight within 0.5 mag at the zenith (sky-bodies.md "Twilight").
- **What a higher-resolution render needs** (not built). Every screen-space input of the sky pass is the swap
  extent's: the scene depth and terrain clipmap lookups, the half-res cloud targets and their history, the far
  cloud layer, the froxel and Sun volumes' screen maps. A target of its own extent would need all of them at that
  extent for the render's frames (the window's swapchain is what sizes them: `createCloudsV2Targets`, the sky
  descriptor set), so the way in is tiles: n x n sub-fields rendered in turn through the same path (each a
  `photoSceneBegin` at its own boresight with 1 / n of the field, 48 frames, 0.8 s), each resampled by direction
  (its `skyView`) into one gnomonic canvas n x the window's size that the hook then uses as `ground` unchanged
  (`W`, `H`, `V`, `tanX`, `tanY` are the canvas's). Needed: the tile's roll so its rows follow the canvas's
  (`rollDeg` is against the zenith: undefined at the zenith itself), a margin and a coverage check per tile, the
  second render of a two-part exposure tiled the same way, alpha resampled by nearest texel, and the cloud
  march's dither accepted as different from tile to tile (the means agree; a seam shows only in the grain). Cost
  3.3 s for 2 x 2, 7.5 s for 3 x 3; `landscape` binned needs 2.3 to 2.9 x, `widefield` at the zenith 5.4 x.
- **Gate** (`sensor_scene_gate.py`, the exposure rows, through `sensor expose` + `sensor stats` / `sensor dump`;
  2026-12-12): dark-site zenith (`widefield` binned, 10 s, Milky Way and zodiacal light off) 46.84 e-/px against the
  model's 45.60 = 21.951 against 21.980 mag/arcsec^2 (-0.029, limit 0.2; the scene off: +0.000; 45.39 e-/px =
  21.985, +0.005, since the background is no longer x the dust layer's transmittance); with the Milky Way
  and the zodiacal light 103.4 e-/px (21.09 with the eye's panorama; 21.40 since the Milky Way is Gaia's counts less
  the drawn stars, 2026-12-12: the gate's zenith is at the gegenschein and near the winter Milky Way; information). A V = 8 star: scene on / off 0.990 (limit 2 %; the cloud march's 0.990). The terrain's edge in a
  `landscape` frame over the Sierra against the alpha of a separate `sensorscene render`: median 0.50 px, 90 %
  within 1.1 px over 59 columns (limit 4.1 px = 1.5 render pixels + 2; 0.39 / 1.2 px over 40 columns when the
  town's lamps had halos: 19 more columns have dark ground at their foot now). The row needs the sky bright down
  to the skyline: with the background x the dust's transmittance it read 10.9 px at the 90th percentile. A V = 2 star behind terrain: -0.2 e- with
  occlusion, 9404 e- without.
- **Paths checked by hand, not by the gate** (`landscape` bin 4 at 36.23, -116.77, az 215 alt 22, the electrons in
  a 20 px aperture on the Milky Way; 2026-12-12): two parts forced on a fixed 120 s exposure against one part
  +0.38 %; the compute accumulation against the blend path 0.02 %; alt-az 60 s (one part, 4 stamps, 2.9 px left
  over), a live 3 s exposure with the clock running (180 frames' stamps) and the fixed 10 s and 120 s frames all at
  41.75 to 41.96 thousand e-/s in that aperture; the second and third subs of a 3 x 5 s sequence with a 10 s gap take
  the first sub's render (`reused`, 0 renders). Satellite-rate tracking has not been run with the scene.
- **Control** (seam 4, plain fields of `PhotoState`): `wantScene`, `sceneMilkyWay`, `sceneZodiacal`, `sceneOcclude`,
  `sceneSplit` (-1 auto, 0, 1), `sceneSettleFrames`, `sceneMaxAgeS`; read-outs `sceneJson()` (`sensor state` ->
  `scene`), `scenePending()` (a render is running: show "rendering the scene"), `sceneOwnsSky()`.

### City lights as points (`SatelliteSimPhotoCity.cpp`, `city_sprites.comp -DCITY_SENSOR`; 2026-12-12)

- **Why.** The eye draws far city lights as point sprites (`city_sprites.comp`, terrain.md "City light sprites"); the
  scene render holds only the ground's glitter, which at the horizon is far under a render pixel. A town on the
  horizon (issue_20261212_174412 shot 4: Huntsville from 24 km, landscape, tripod, 1 s) was a faint stepped line in
  the frame. And the render's ground kept the eye's 0.6 share of the glitter where the eye's sprites draw
  (`city_sprite_ground`), so 40 % of that light was nowhere in a frame.
- **The same lattice.** `city_sprites_sensor.comp.spv` is `city_sprites.comp` with `-DCITY_SENSOR`: the same levels,
  cells, occupancy (0.6 x dens01), terrain limit, water and pad tests, and the same hand-off footprint
  (`city_sprite_start_footprint_m` at the RENDER's pixel, `sceneGroundPixAng` = fovY / its height; levels inside
  1.5 x the start range skipped, as the eye). It binds the eye's own sprite set as set 0 and writes one 32-byte record
  per light into its own buffer (set 1, at most 262,144): ENU direction, range, `lum x cellM^2 x w / (0.6 dens01) x
  fade` (w = the light's lognormal weight over its mean sinh(1.3) / 1.3, so the points carry the map's light per
  area; fade = the level cross-fade x the footprint hand-off), the slant air path, a lamp draw, the lamp's height.
  One dispatch per exposure at its first batch (`CitySource::recordBatch`), read back a frame cycle later
  (`collect`, `pending` until then); batches that came first wait in a backlog and are drawn then.
- **The light.** flux (u sr) = record x `kCityU` (1.25e-5 u per night-map unit: sat_sky.frag `kSensorCityU`) / range^2
  x exp(-air / 40 km) x the night (1 - smoothstep(-0.105, 0.02, sin Sun elevation): the ground's 1 - twilightFrac) x
  the eye's fade with height (gone by 150 km) x what the render's terrain lets through (`sceneGroundVisible`: the
  farthest surface of the 3 x 3 render pixels round the light against its range, soft over 0.92..1, as
  sat_point.vert's sprite test; a sky pixel among them lets it through). Band b: `pointElectronsPerSec(1.075 -
  2.5 log10(flux x arcsec^2/sr), b)` x the Sun's band factor x the lamp's daylight-balanced colour. The lamp is drawn
  per light from the place's mix (`lampMixAt` at the observer, as the skyglow) by its share of the light
  (`photo::cityLampShares`), its colour seen directly (`photo::cityLampRgb`: cityGlowRgb's lamps without the air's
  scatter). Each light is a ground-fixed point source through `pushInst` (one splat per batch when it stays put,
  else one segment per sub-step), so it takes the PSF's tiers like a star.
- **No double count.** While the render runs for an exposure that draws them (`photoCityHandOff`,
  `photoSceneApplyGains`) its `cityParams` are y = 1 - the height fade (the ground keeps NONE of its glitter where
  the points take over), z = the sprites' reach, w = the start footprint, whatever the eye's sprite gain: the
  points and the ground split the same `smoothstep` of the same footprint. The pools of lamp light on the ground
  stay in the render. A standalone `sensorscene render` keeps the eye's values.
- **Isotropic lamps.** A light keeps its intensity seen from the side (the eye's sprites, 1/r^2 with no cosine); the
  render's glitter is a Lambertian surface (its radiance is the map's, so its light falls with the view's cosine).
  Seen from above the two carry the same light; toward the horizon the points carry more, which is what a lamp
  does. Not modelled: lamp shielding, twinkle.
- **Cloud and fog in front (2026-12-19, issue_20261219_193137: lights shone through thick cloud).** Each light is
  multiplied by the cloud composite's transmittance, the mean of the 3 x 3 render pixels round it
  (`sceneGroundVisible`'s `cloudT`); under 2 % it is not drawn (`sensor state` -> `city.behind_cloud`). A surface pixel's
  alpha is its distance, so the transmittance rides in that float's 6 lowest mantissa bits (0..63; the next six mark water, "Points mirrored in water";
  500 m at 1000 km with them): every other reader takes the alpha as the distance, unchanged. It holds only because the target is
  float32 and the pixel is read exactly: never filter or average this alpha.
  The report's view (a broken deck under a 4.4 km eye by Fuji, 14 mm, 1.3 s): of 18,283 lights past the terrain 2,322
  are behind cloud and the drawn lights' total falls from 4.40e10 to 3.41e10 e-/s in band 0; gaps keep theirs.
- Only with the scene in the exposure (`scene=1`, `bg=1`, `sky=model`), at night, with "City street lights" on,
  not under Potato. `sensor set city=0` is the A/B (the render then keeps the eye's share). `sensor state` -> `city`:
  `status`, `records`, `overflow`, `lights`, `behind_terrain`, `partly_hidden`, `levels`, `render_rad_per_px`,
  `start_range_m`, `nearest_m`, `night`, `altitude_share`, `brightest_mag`, `e_per_s_all`, `instances`.
- Measured (shot 4's scene, 14 mm landscape, binned 3000 x 2000, 1 s, tripod): 15,758 records over 7 levels (no
  overflow), start range 823 m at the render's 2.0 mrad pixel, 13,795 lights after the terrain (1,963 behind it),
  31 of them in the field, the nearest 6.1 km, the brightest V -5.4 (a whole level-3+ cell at its range, as the eye's
  sprite). The town is a row of PSF-stamped points (rows 1672-1676, x 2329-2437, up to 6.4e6 e- in a pixel) where
  `city=0` has one dim smear; the frame gains 3.8e7 e- in band 0 (2.3 %), the 300 rows round the horizon 31 %. An
  equatorial 10 s frame draws them as 1,600 trail segments. The scene gate passes unchanged.

### Points mirrored in water (`SatelliteSimPhotoMirror.cpp`; 2026-12-21)

- **What it is**: the satellites, stars and planets a lake or the sea shows, as light on the sensor. Each source and sub-step
  becomes N Gaussian instances (`GpuSensorInst.flux.a` > 0: an exactly flux-conserving splat), one per wave facet, whose
  slopes are drawn from the water's slope distribution: they build up, saturate and streak with the exposure as the direct
  light does. The model is the eye's (terrain.md "Night water"): the local vertical of the water's own sphere, Fresnel,
  Smith masking, the facet's projected area, extinction eye to water, nothing above 40 km (fading from 20 km).
- **The render marks the water.** `sat_sky.frag -DSKY_SENSOR` returns a surface's distance in alpha; its 12 lowest mantissa
  bits (5e-4 of the distance) carry the clouds' transmittance in front (bits 0-5), water (6) and its slope variance (7-11:
  1e-6..0.3 in 31 log steps). `scanWater` takes the medians of the water pixels once per render: their slope variance, the
  eye's height over that water (from their distance and direction, so a lake's level needs no lookup) and their share
  of the frame. No scene render, `occlude=0` or no water: no mirrored points.
- **Satellites**: `sat_orbit_sensor.comp` appends a second record for a satellite brighter than V 7 whose mirrored direction is
  in the (widened) field, `satIdx | 0x80000000` with the mirrored direction's tangent-plane position; `collectSats` pairs them
  like the direct ones and hands them to `mirrorSat`. **Stars and planets** to V 5.5: a source provider, up to 4 parts a batch.
- What the scene hides: the source by `sceneTransmitM` at its own direction (terrain, clouds; outside the render unknown = clear),
  the image by the water bit under it and the clouds in front. `sensor set mirror=0|1` (default 1) switches it;
  `scene.mirror` in `sensor state` reports the slope variance, the height, the images drawn and the water's share of the frame.
- **City lights** (2026-12-22): a render with water in it runs all the sprite lattice's levels, and each record carries its light as
  the water sees it (`CityRec.light.w`; terrain.md "City lights mirrored in water" has the hiding rule). About 3,000 of them
  (`kMirrorKeep`) go through `mirrorEmit`, each kept with a chance that goes with its light and weighted by the inverse, so
  the sum is every light's. The mirrored ground then keeps none of the night map's light (`water_land.comp`, `cityParams.y`).
  `sensor state` -> `city`: `mirror_seen`, `mirrored`.
- Open: Live View does not show them; faint stars' reflections are only in the Milky Way's panorama; the slopes are the
  frame's median, one value for all its water.

### What an exposure's light adds up to (`SatelliteSimPhotoStarlight.cpp`, `tools/harness/sensor_light_gate.py`; 2026-12-12)

- **The sum, with everything on** (the defaults; each source's own gate holds its part):

  | Light | Source | Counted once because |
  |---|---|---|
  | Stars brighter than the list's cut and over the limit | the tiles (real to G 12, the fill to G 21) or HYG | drawn as points; left out of the diffuse light |
  | Stars fainter than the cut or under the limit, Gaia G 8 to 21 | `star_counts.bin` x the share of each half-magnitude bin under the limit (the fill's slope inside it) | the same limit and cut as the list, per bin at the bin's mean colour |
  | Starlight past G 21 (the tail) | a geometric series from the G 18 bin at the counts' own ratio (at most 0.8 per half magnitude), less what the table holds past G 18.5 | not in any catalogue |
  | Diffuse galactic light | 0.20 x the direction's starlight (G 8 up + tail; Leinert et al. 1998, 20 to 30 % at low latitudes, as remembered) | not in any catalogue |
  | The galactic poles' tail + DGL (3.7 S10 = 26.4 mag/arcsec^2) | taken OFF the diffuse light everywhere (never below zero) | the natural sky (22.0) is a sky measured between the stars of deep images at high latitude: it holds them, as it holds the zodiacal light's pole (77 S10) |
  | Air glow, city dome, Moon scatter, zodiacal light, terrain, clouds | the scene render | the eye's Milky Way panorama is left out of the render (`kPhotoSceneNoMilkyWay`) |
  | Emission nebulae, H-alpha underlay | `SatelliteSimPhotoNebula.cpp` | not in the star counts; the panorama's nebulae are no longer in the frame |
  | Galaxies, globulars' smooth light | the deep-sky rasters | globulars' own stars are out of the counts (remove_globulars) |

- **Why not the panorama.** The eye's Milky Way (`8k_stars_milky_way.jpg` through `darkSkySurfMag`, 0.05 -> 21.0
  mag/arcsec^2 at 0.85 mag per decade) is a stretched photograph of ALL the Galaxy's light: drawn stars on top of it
  counted every star twice, and its floor reads 22.5 mag/arcsec^2 at the galactic poles where Gaia's stars to G 21 give
  24.6 and all of the starlight from G 8 down about 23.7. The counts carry no nebulae, the Magellanic Clouds only as
  Gaia resolves them (the tail adds a little), no Andromeda (the deep-sky catalogue has it). `scenemw=panorama` is
  the old way, for an A/B; without `star_counts.bin` the panorama is used and `scene.starlight.note` says so.
- **How it reaches the frame.** The per-tile values (`kComps` floats a tile, built in 70 to 95 ms when the
  instrument, the limit or the cut changes: twice per exposure with the scene, for the model's limit and then the
  render's; a sequence's later sub with the same limit reuses them; adding them to a render takes 28 to 34 ms) are made smooth across tile borders by
  the fill's own construction (`StarFill::smoothAt`: nodes = the corner means capped at 1.8 x the least, a bump or a
  dip that keeps each tile's integral), sampled on a 4-px grid of the render, x the air's extinction, and added to the
  render's sky part as it is (behind the clouds' transmittance, nothing on terrain), before it is rastered. Nothing
  below a tile (0.9 degrees) is known: a dark lane narrower than that is not in it, as in the fill.
- **The limit uses the exposure's own background.** With the scene wanted, `skyBegin` stops after the limit, the cut
  and the starlight table (`sky.limit.list_waits_for_scene`); the scene hook samples its render over the field (9 x 7
  points at mid-exposure, + the starlight not yet added), and the skip rule takes the lowest tenth of the field's sky
  (no star the darkest part shows is dropped), the reported `mag_5sigma` its median; `sky_model_e_px_s` /
  `mag_5sigma_model` are the flat model's beside them, `sky_fraction` the share of the points that are sky (behind
  terrain is no background at all). A render that fails builds the list at the first batch with the model. The
  nebula layers and the underlay are not in that background yet (a narrowband exposure on an H-alpha region reads
  its limit over the continuum sky only).
- **The account** (`sensor state` -> `scene.starlight.field`, a centred field static on the sky): stars drawn +
  diffuse + the poles' offset against the real tier's own stars in the field (drawn or not) + the table's light from
  the tier's end down + tail + DGL; `ratio_sigma_one_draw` = the fill's Poisson scatter (a small field's fill stars are
  one draw of the counts). Measured (2026-05-16 08:30 UTC from 32.2 N, new Moon; `sct8` 30 s window 0.19 deg^2,
  `landscape` binned 10 s 7126 deg^2, equatorial):

  | Field (l, b) | sct8: total S10(V)/deg^2, diffuse share, ratio | landscape: total, cut, diffuse share, ratio |
  |---|---|---|
  | pole (108, 90) | 42.5 (23.71 mag/arcsec^2), 2.1 %, 1.010 | 52.0 (23.49), G 14.9 noise, 7.9 %, 1.003 |
  | mid (96, 30) | 51.7 (23.50), 7.5 %, 1.098 (one draw) | 114.5 (22.63), G 13.5 count, 28.9 %, 1.010 |
  | plane (67, 0) | 505.8 (21.02), 13.7 %, 0.987 | 137.0 (22.44), G 13.0 count, 38.5 %, 1.011 |

  Integrated starlight in the literature (as remembered, not looked up: Roach & Gordon 1973, Leinert et al. 1998):
  about 40 to 60 S10(V) at the galactic poles, about 100 averaged over the sky, several hundred to over 1000 in the
  bright plane. The table's all-sky mean from G 8 down is 66 S10 + tail 0.8 + DGL 13; the stars brighter than G 8
  add the rest. In a frame: the sct8 plane field's background median with the diffuse light on less off reads
  0.0104 e-/px/s against the starlight's 0.0108 (x the air 0.809 and the dust layer) (-4 %).
- **`pushInst`'s `dt`, every caller** (audited 2026-12-12): the sky provider's static stars pass the exposure and its
  per-batch segments the batch's time; `emit` (the HYG fallback, planets, test sources through `addPoint`) passes the
  batch's time for a source that stays put and the sub-step's own `dt` per segment; satellites pass each segment's
  sub-step `dt` (both were the default, `min(subStepS, exposureS)`, which a live exposure's shorter sub-steps do not
  match); globulars' and open clusters' stars are the sky provider's. Left on the default: the sky provider's
  per-sub-step segments of a moving star (`SatelliteSimPhotoSky.cpp`, where `photo/perf` is changing how trailed stars
  are drawn) and `SourceBatch::addSegment` (no caller). Gate rows: a tracked 60 s `sct8` frame with each provider alone
  (the sky provider, HYG with `deep=0`, two test stars at V 3 and 6) and `landscape` satellites alone, 20 s: the PSF
  budget's `threshold_scale` stays 1 in all four (wide 105 / 0 / 16 / 90, demoted 0). Not checked: that the rows would
  have failed on the old code (the bug's frame was 300 s on M27). The city provider (`CitySource::emit`) passes the
  batch's time for a light that stays put and the sub-step's `dt` per segment. The satellites' frame looks 35° up, but
  its foot is 5.6° under the horizon over Tucson, so with `city=1` (the default since the far city lights) its row was
  theirs: wide 37,910, scale 16, demoted 64. The row runs with `city=0` (wide 94, scale 1, 2026-12-13); the city alone
  on that frame (scale 16, wide 37,880, demoted 0: 28,909 lights, 39,327 instances) is a note, not a row: thousands of
  lamps 1-30 km off keep their wings above the floor for the whole exposure, so the scale there is the budget doing its
  job. Drawn as one chord per batch instead of per sub-step, the
  longer segments cost the extra stamps and the scale rose to 16384 (wide 450, demoted 2,431), so that stays undone.
- **The reported limit is the PSF's, measured in exported FITS** (gate rows `limit`, `sct8` 30 s window, scene on,
  Milky Way from the counts; 8 test stars per magnitude at `maglim=-0.5 / 0 / +0.5`, the matched filter's template the
  star's own noise-free profile, the noisy sub from `sensor cam export`): with the Gaussian footprint (4 pi (sigma^2 +
  1/12) = 78 px) a star at the reported `mag_5sigma` read S/N 3.51 (pole) / 3.52 (plane): the limit was 0.38 mag too
  faint. `mag_5sigma` now uses the pupil PSF core's noise-equivalent area (`psfNoiseAreaPx`, `sky.limit.
  psf_noise_area_px`: 116.5 px on `sct8` at 2 arcsec seeing): 4.23 / 4.24 at the limit (6.42 / 3.15 at -0.5 / +0.5 against
  7.92 / 3.15 expected for 5), i.e. still 0.18 mag optimistic: the clouds-v2 dust layer's 0.927 (not in the limit's
  transmission) and the source's sub-pixel phase (the area is for a centred source). The S/N measured in the FITS agrees
  with the noise-free prediction in every row (within 3 standard errors), the filter's scatter at 400 blank places is
  0.93 / 0.99 of the noise model, and the pixel noise z = (raw - noise-free) / sqrt(signal + dark t + read^2) has
  std 0.9998 (`sct8`, median signal 11.2 e-) / 0.9967 (`landscape` fixed, Bayer, 827 e-). The skip rule keeps the
  Gaussian footprint (it draws stars down to slightly fainter than the PSF would justify, never fewer). On a dark
  field the scene's sky is the model's to 2 % (0.372 against 0.366 e-/px/s at the pole, 0.350 against 0.336 on the
  plane at 0.19 deg^2 with the stars drawn to G 21), so the limit moves 0.01 to 0.02 mag on `sct8`; on `landscape`
  (cut at G 13 to 15) 0.05 mag.
- **Exports with the scene on** (gate rows `export`): the WCS of an equatorial `sct8` frame (17 stars to V 14) 0.027 px
  RMS, a fixed `landscape` Bayer frame 0.28 px (79 stars); the truth streak of a V 0.4 satellite on its ridge within
  0.25 px; every file verifies; the light cards carry `LMILKYWY = 'counts'`, `SKYFROM`, `SKYLEV0` and `MAGLIM0` equal
  to `sensor state`'s.
- **The diffuse light's unit and colour** (issue_20261214_200333, 2026-12-14). `starlightAt` returns the render's u,
  whose white is the Sun's spectrum: electrons = u x the band's zero-colour rate x `solarBandFactor` (sceneAddBatch,
  the meter, centreRate and refineLimit all take it so). Until 2026-12-14 the starlight's u left the Sun's factor out
  (u = electrons / zero-colour rate), so the field reached the frame x the Sun's factor a second time: R / B 2.16x its
  own (landscape: sun factors 1.372 / 0.957 / 0.635), an orange-brown band on a neutral sky; and refineLimit read the
  render's sky without the Sun's factor (sky_median_e_px_s 72 / 75 / 88 on a sky whose model is 79 / 59 / 47; now
  98 / 72 / 56, the model's colour within 3 %). Each
  bin's band light is the mean over the bin's colour scatter (the count table's sigma, as the fill draws its stars;
  7-point Gauss-Hermite): at the bin's mean colour alone a bin was redder than its own stars (G 8-12 over every tile
  of 15 < |b| < 20, against the real tier star by star: R +5.5 %, B -11.4 %; with the scatter within 0.5 % in V R G B).
  Offline, no app: `tools/photo/mw_light_check.py .` (per direction S10(V), B-V, balanced R : G : B; the star-by-star rows).
  Measured at the issue's frames (landscape 60 s f/1.8, Milky Way on less off, satellites off): Moncton (sky 20.0
  mag/arcsec^2, b 18 at the centre) the band's brightest part is 17 / 16 / 12 % of the sky in R / G / B, 6-12 sigma
  per pixel; mid-Montreal (18.6) at most 6 / 5 / 4 %, 1 % at the centre. A 14 mm frame's bright middle is the pixel's
  solid angle (cos^3 of the angle off-axis, 5.75x centre to corner over 104 x 81 deg), not the Milky Way.
- **Open**: the nebula layers and the H-alpha underlay are not in the limit's background (a narrowband frame on an
  H II region overstates its depth); the dust layer's transmittance is not in the limit; satellite-rate tracking with
  the scene (`track=sat`), a star's dimming by a cloud of known transmittance, and the colour of the scene's grey sky
  against the providers' B-V 0.65 sources were not run; the starlight table is built twice per scene exposure (once for
  the model's limit so the render can be planned).

### Live Viewfinder, peak-preserving PiP streaks, and physical Reflect beams (2026-12-13)

- **Peak-preserving streak visibility & GPU live noise (`shaders/sensor_view.frag`)**:
  - When downsampling (`max(pc.tex.z, pc.tex.w) > 1.0`, e.g., a 6000x4000 target into the PiP panel), the 4x4 footprint
    computes `meanLum`, `minLum`, and `peakLum` and blends up to `0.45 * down` toward `ePeak.rgb` gated by the
    outlier asymmetry `(peakLum - meanLum) / max(meanLum - minLum, 1e-12)` (`smoothstep(2.0, 3.0, asym)`). A 1-px
    satellite streak (4/16 taps -> asymmetry 3.0) or star (1/16 -> 15.0) stays crisp in the PiP preview, while flat sky,
    smooth cloud edges, and symmetric sky noise (asymmetry ~1.0) are untouched. Bypassed at 1:1 (`tex.z <= 1.0`).
  - `pc.curve.zw` carries `(readNoiseE, frameSeed)` for GPU Live View shot + read noise (`pc.curve.w > 0.0`), scaled
    by `inversesqrt(max(1.0, pc.tex.z * pc.tex.w))` using an Irwin-Hall 3-uniform PCG hash. Zero impact on HQ exposures.
- **Physical Reflect-Orbital beams in Photo Mode (`cloud_v2_beamvol.comp`, `SatelliteSimCloudsV2.cpp`, `sat_sky.frag`; `issue_20261213_005916`)**:
  - When `cloud.sensorSkyTint[0].w > 1.5` (physical `SKY_SENSOR` render), `cloud_v2_beamvol.comp` disables eye-display
    compression (`bvSiteScale` / `bvDisplayScale` -> `1.0`), keeping linear physical irradiance in Suns.
  - `SatelliteSim::photoSceneBeamGain()` drives `cv2.beam.x = 1.0` and `cv2.beam.z = 0.25 * G` during physical renders
    (matching `photoSceneLutGain()` so 4*pi*L/E_sun shafts and beam-lit clouds divide by `G` into `u`); `sat_sky.frag`
    scales `bvGroundLight` on terrain and sea by `4.0` to put Lambert ground irradiance into `G * u`.
  - When `bvAnySite()` is true, `sat_sky.frag` `SKY_SENSOR` sets `beamU = 0.0` so real per-beam shafts in `cloudA.rgb`
    replace the coarse 16-sector `beamSkyRatio` horizon band.
- **GPU-resident Live Viewfinder & continuous aperture/ISO metering (`SatelliteSimPhotoLive.cpp`, `shaders/sensor_live_*.vert/.frag`)**:
  - Toggled via the **Live** pill on the camera bar (`PhotoLive`, persisted as `photo.live_view`, default off) or
    `sensor live on|off`. Runs inside the normal frame loop with no camera hijack, no time pause, no cloud-history reset,
    and no CPU satellite readback (~25 MB VRAM at `kPhotoVramPriority = 0.25f`, freed on `parkGpu()` / `destroyAll()`).
  - **Satellite snapshot (`recordPhotoLiveSatSnap`)**: in `recordCompute` (right after `recordPhoto` and before
    `sat_flare.comp`), GPU-copies pre-flare `satVisibleBuf` -> `liveSatSnapBuf` and copies `satListBuf.count` (4 bytes)
    into `liveSatIndirectBuf.instanceCount` (`vertexCount = 6`). Forces one `sat_orbit.comp` refresh if turned on while paused.
  - **Scene + points (`recordPhotoLive`, in `recordPrePass`)**:
    1. Reuses `PhotoSceneState::pipe` (now dynamic viewport/scissor) with `SKY_SENSOR` flag `64` (`gSensorLive`) into a
       `<= 960 px` long-side `RGBA32F` `liveSceneImg`. `sat_sky.frag` reprojects ENU rays into the eye camera's cloud
       targets via `GpuCloudParams::eyeCamX/Y/Z` (`12544 -> 12592`), converts eye-gain `cloudA.rgb` and terrain lighting
       to physical `u`, suppresses eye-gain `airglowGain` / `beamProximityGlow` / `skyAp` / `godFrox` / `sceneDepthTex`,
       and uses `darkSkyPollutionMagPhys(dir)` so twilight is not double-counted. Zero SPIR-V bytes added to `SKY_LITE`.
    2. Renders `liveImg` (`RGBA32F`, electrons/targetPx): `sensor_live_bg.frag` (`u * ePerU * cos^3 + darkE`), additive
       `sensor_live_star.vert` + `sensor_live_point.frag` (~62k HYG stars, area-scaled so aperture changes need no
       re-upload), and additive indirect `sensor_live_sat.vert` + `sensor_live_point.frag` (exact swept orbital streaks
       via `satEciAt(orb, deltaT + streakDt)`, extinction, and `liveSceneTex.a` terrain/cloud occlusion).
    3. Blits `liveImg` -> `32x24` `liveMeterImg` -> per-slot host-mapped `liveMeterBuf` (12 KB, zero GPU stall).
    - **Synchronisation of `liveSceneImg` (issue_20261215_203855)**: `sceneRp` keeps the image in
      `COLOR_ATTACHMENT_OPTIMAL` at both ends and `liveRecord` moves it with explicit barriers: in (`UNDEFINED ->
      COLOR_ATTACHMENT_OPTIMAL`, after the previous frame's `VERTEX | FRAGMENT` reads) and out (`COLOR_ATTACHMENT_WRITE
      -> SHADER_READ`, `COLOR_ATTACHMENT_OUTPUT -> VERTEX_SHADER | FRAGMENT_SHADER`, to `SHADER_READ_ONLY_OPTIMAL`).
      The star and satellite **vertex** shaders fetch `.a` there, and a render pass's implicit external dependencies
      order nothing against them; without the barriers they read the cleared image (alpha 0 = opaque) and culled every
      star, planet and satellite while the background (a later fragment read) looked right. It was timing-dependent:
      Venus at V -4.3 reappeared with `occlude=0` or with clouds at coverage 0 (a cheaper pass 1). Dependencies are
      not put in the render pass itself: the pass shares pipelines with `PhotoSceneState::rp`, and render-pass
      compatibility allows only layouts and load/store ops to differ. The clear alpha is `-1` (clear sky) so a
      texel the pass never writes cannot hide a source.
    - `areaScaleInv` (`liveW x liveH / (tw x th)`, 0.0549 for the 4096^2 Centre crop into 960^2) is pixel-area
      conservation (`liveImg` is electrons per target pixel), not a dimming: Venus at 1/217 s still saturates the
      live pixel (255) in both Centre crop and Whole sensor, as a ~2 px dot in the 960 px preview.
  - **Continuous Live Auto-Exposure (`photoLivePoll`)**: feeds the 32x24 rates straight into `satphoto::meter()`
    (`meterFeedLive`, `source = "live"`). When Auto Exposure (`A`) is on, adjusts aperture (`f/wide -> f/8 -> f/max`),
    ISO (`base -> 25600`), and fast live shutter (`1/32000 s .. 1/4 s`, nominal `1/30 s`) at ~4 Hz with EMA rate
    smoothing (alpha 0.35) and a 0.28 EV hysteresis deadband.
  - **Comets, planets, and orbital cloud conversion (2026-12-14, `issue_20261213_231603` & `issue_20261213_230951`)**:
    - `comet_composite.frag` (`pc.screen.w > 0.5`) adds physical comet comae + dust/ion tails (`kCometUPerLum = 2.1430386e-7`,
      matching `lum 0.05 = 21.0 mag/arcsec^2`) with RGB-only additive blend (`ONE, ONE / ZERO, ONE`, alpha untouched) directly
      into both HQ `recordPhotoScene` (`S.fb`, `pc.screen.w = 1`) and Live View (`L.sceneFb`, `pc.screen.w = 2`, reprojected
      splat + direct Photo-ray analytic comae).
    - `SatelliteSimPhotoSources.cpp` registers `CometSource` for inner-coma point heads in HQ exposures, and
      `SatelliteSimPhotoLive.cpp` appends `kLiveDynMax = 64` persistently mapped trailing slots to `liveStarBuf` for live
      planets and comet heads (drawn through `sensor_live_star.vert` + `sensor_live_point.frag`).
    - `sat_sky.frag` `gSensorLive` computes `liveCloudScale` from each cloud point's local solar/lunar elevation (not
      observer `sunDirENU.w`) and damps eye-only moonless cloud ambient (`0.015x` when moonless) so night hurricanes seen
      from sunlit orbit stay physically dark.
  - **The red airglow band and Live View's cloud conversion from above the weather (2026-12-15, `issue_20261215_203855`
    shots 2-4; `cloud_march.comp` `airglowRedMarchCS`, `sat_sky.frag` `gSensorLive`)**:
    - `airglowRedMarchCS` marches the band's shell (`R_ATMOS` .. 500 km) in up to two pieces laid end to end in its 16
      samples: the near one (eye, or the shell's top, down to the air) and, for a ray that crosses the air without meeting
      the ground, the far one (out of the air to the shell's top). The far piece is returned apart (`agFar`) and the
      caller puts it behind the clouds (`B_total += agRed + agFar * A_total`, `gBA += agFar * gAA`); from under the air
      all of it is the far piece, as before. Until then, above 100 km the march stopped where the ray met the air: every
      ray between the Earth's limb and the air's (-10.3 to -2.3 deg from 105 km) lost the limb behind the air, a black
      gap in the eye view and in Live View. Same register count (253), +128 B binary, composite pass 1.154 -> 1.163 ms
      at shot 2 and 1.169 -> 1.159 ms at shot 4 (3 interleaved reps, RTX 3070 Ti, 1920x1009).
      **The near piece starts in front of the eye** (`n0 = max(tAirFar.x, 0)` above the shell's top, 500 km): a ray
      that looks away from the Earth from above the shell has both roots of the 500-km sphere behind it, and a piece
      from one negative root to the other has a positive length, so the band was marched behind the eye and drawn
      mirrored across the sky (riding a satellite at 701 km, looking 27 deg up: red 48 of 255 over a fifth of the frame,
      `issue_20261215_200902` shot 2 on the merged build; 3 of 255 with the clamp). The limb from 701 km (mean
      difference 0.001 levels, max 2), the 105-km view (0.29, the same as two settles of one shader) and the ground
      are unchanged; the cloud bucket in the mirrored view 4.18 -> 3.78 ms (2 interleaved reps).
    - Live View's eye-to-u conversion of `cloudA` takes its point from the ray: the far cloud layer's distance; the 6-km
      shell's entry; from inside the shell its exit **or the ground, whichever is nearer** (a ray down to the sea took the
      exit 150 km on, past the sea and deeper into the night); and for a ray from above that misses the shell, its lowest
      point (the tangent, or the eye on a climbing ray). A ray whose lowest point is above 20 km meets no cloud: `cloudA`
      there is only the red airglow band and the aurora, which glow only in night air, so it takes the night conversion.
      It took the sunlit eye's day conversion (x 0.25 for an eye-gain band ~5e4 x u): from 91-105 km the whole sky above
      the limb was red at R 120-138/255 at ISO 5000-6400, ending in half-res stair-steps on the limb; now 0.6/255, as
      with the band knocked out (the green and sodium bands are not in Live View either).
    - The sea in Live View (`SKY_SENSOR`): the clear reflected sky is x G / 4 like the sky's own in-scatter; the sea
      reflection pass (`cloud_v2_searefl.comp`, marched in the eye's frame) is read through `cloud.eyeCam*`, as is the
      scene depth for `reflTerrainOccl`, and its light is converted to u like `cloudA` at the point where the mirrored
      ray leaves the 6-km shell.
    - The weight between the day (x 0.25) and night conversions is the light's shares, not a ramp in the Sun's
      elevation: "Live View's cloud conversion by shares", below.
  - **Reflect-Orbital beam light in Live View (2026-12-16, `issue_20261215_194909`; `sat_sky.frag` `gSensorLive`,
    `cloud_v2_beamvol.comp`, docs/subsystems/orbits.md "The eye's display mapping")**:
    - Live View draws inside the eye's frame, whose beam light volume carries the eye's display scale (a site's light
      x `bvSiteScale`, ~330-500x for one or two mirrors). The ground and the sea read the physical irradiance back
      (`bvGroundLight`'s `Ep` = the stored light / the scale in the ground header's `cv2BvHdr[s * 4 + 1].w`, in u, no
      "Beam light on cloud" gain); the ground spots of sites beyond the boxes are physical too (`GroundBeam`).
      Until then Live View took the eye's display light x 280 as if it were physical: the ground under two mirrors
      594x (+9.2 EV) too bright, the meter at +0.45 EV where the exposure's own read -8.19 EV (1/30 s, f/2.5, ISO 100,
      issue 194909 shot 3; the reporter's bar said +0.3 EV).
    - The cloud targets (`cloudA`: clouds, and the beams' shafts in clear air) hold one colour in the eye's gains, so
      the share that is beam light is estimated per ray: the beams of `GroundBeamsBuf` whose cylinder the ray crosses
      in the air (landing point, direction, radius, each beam's own irradiance `eTop` and its site's scale `dispK`),
      their display irradiance against the eye's night light on a cloud (`cloud.moonGain` x the Moon and the night
      sky) weighed by how much cloud the ray holds. That share takes 0.25 x eP / (eD x `cv2.beam.z`) (the physical
      render's shafts are x G / 4), the rest the night conversion. Night only. Until then the shafts took the night
      conversion (the Moon's gain): 16 to 40x too dark (-4.0 to -5.3 EV in a wide field over the site), a black sky
      over the lit ground.
    - Measured, the meter's average rate, Live View against the scene render (`sensor meter` read=0 against
      frames=12), at issue 194909's shots over Kamuthi (2 / 16 / 84 beams on the site, and 5 at NP Kunta): the ground
      0.00 EV at all four (was +7.9 to +9.2), a wide field of the shafts -0.03 / +0.04 / +0.10 / -0.05 EV (was -4.0
      to -5.3), the reporter's pointing -0.06 EV at 2 beams (-8.19 against -8.25 EV) and -0.02 at 16 (-5.26 / -5.28).
      At 84 beams the reporter's pointing reads -3.84 EV in the scene render and -0.55 EV in Live View: the 84
      mirrors are in the frame, Live View draws them as points and the meter's scene render leaves satellites out
      ("Out", above); with `sats=0` the two agree to +0.05 EV.
    - **What takes the beams' conversion (2026-12-29, `issue_20261220_233000`: solid salmon-red columns to 60 km).** The
      conversion is 16-40x the night's, so whatever else a ray holds must not take it. (1) The red airglow band
      (`liveRedAirglow`, the twin of cloud_march.comp's `airglowRedMarchCS`: keep them in step) is taken out of `cloudA`
      again before the conversion: the exposure draws no airglow (`airglowGain` 0, the natural sky's background holds
      it), and Live View, which adds that background too, counted the band twice (red +0.9 EV over the exposure in every
      clear cell, +3 EV inside a beam's cylinder). (2) In clear air the share is held to the light the crossed beams put
      there (`liveBeamAir` = the volume's `bvColumnLight`), 1.15x at most, per channel, so an aurora behind a shaft
      keeps the night conversion. (3) A cloud takes it where the ray is inside the beam AT the cloud (`cloudA.a` of the
      four texels around it, each by its own distance: one texel's drew the eye's texels as steps in a narrow field): a deck behind or under a beam's length stays with the night conversion (it was hard white columns). (4)
      Only the beams of the light volume's sites count (`groundBeamPad1` on): a site beyond the four boxes puts no
      shaft in `cloudA`, only the merged clusters from 15.5 km up, and those keep the night conversion (dim). And of
      those sites' beams only what the box holds: the CPU scales `eTop` by the volume's own on-site test
      (`beamOnSite`) and the slot's fade, 0 for a beam still slewing to its site. Slewing beams light no air and no
      cloud by design; in Live View their cylinders were the hard white columns over the deck.
    - The physical render's shafts use the real upper air (`atmRayScatK` in `cloud_v2_beamvol.comp`, `sensorSkyTint[0].w`
      > 1.5): the 8-km exponential held 1.35x (25 km) to 2.2x (40 km) the air there is. The eye keeps the exponential.
    - Not covered: a rocket's exhaust trail in `cloudA` (another light than the beams'): 1200 km off in twilight, Live View
      drew it 4.7x the exposure (blue 150 against 32 e-/px/s; 26 with launches off), behind a beam site in the report's
      shot 3. Compare beams there with `launches.enabled false`.
    - Limits: `GroundBeamsBuf` holds the 256 strongest beams in range; "Beam shafts" (`cv2.beam.x`) other than 1 scales the shafts here too; the
      landing point is taken at sea level (a high site's cylinder is offset by its height / tan(elevation)).
    - Cost: the loop runs in Live View's scene render only (<= 960 px). Live View at 1920x1009 (RTX 3070 Ti), GPU
      total less the orbit bucket, one launch each: 32.1 -> 29.4 ms at 2 beams, 37.8 -> 37.3 ms at 84 (not
      interleaved: launches differ by more than the loop costs).
  - **Live View's cloud conversion by shares (2026-12-16, `issue_20261215_203855` shot 4; `sat_sky.frag`
    `liveCloudShares`, `gSensorLive`)**:
    - The cloud targets hold one colour in the eye's gains: the day's light (the Sun / sky table, physical x 4), the
      Moon's (x `cloud.moonGain`, ~5000 x physical) and the night sky's (`terrainErosion.z`, ~3e5 x) summed. Live View
      converts the sum by the shares of the three at the cloud point, from the numbers the march lights a sample by,
      in closed form (no march output, no free channel in the targets): E_day = 0.5 x `cv2.amb.y` x the sky table's
      cosine-weighted hemisphere at the point's height and Sun elevation (`cv2GroundSkyAt`) x kSky; E_moon =
      `cloud.moonGain` x `cv2.misc.y` x the Moon's brightness x the march's `nightK` x (kKey x the Moon's rise ramp +
      0.03 mu), the aurora's light with it; E_sky = `cloud.moonGain` x `cv2.misc.y` x 0.2 x `terrainErosion.z`.
      `liveDayK` = E_day / (E_day + E_moon + E_sky) takes the day conversion (x 0.25); the rest takes
      `kSensorMoonFlux / cloud.moonGain` x (E_moon + the night sky at its physical 0.003) / (E_moon + E_sky), which is
      1 under a bright Moon and 0.003 / `terrainErosion.z` (0.015 at the default) with none.
    - kSky is the cloud's sky light over the table's cosine-weighted mean (the lower hemisphere and the horizon's
      glow, which the cosine weighs down): 1.3 to Sun -6 deg at the point, 2.6 from -10 deg (smoothstep on the sine);
      kKey 1.5. Both are fitted to exposures (the table below); neither has a setting.
    - What glows BEHIND a cloud rides the same targets at the eye's night gains (the red airglow band, the aurora)
      and keeps the night conversion: with the Sun under the point's horizon the day share goes to the cloud's part
      of the ray, opq / (opq + (1 - opq) x 0.5 x the night sky's share), opq = 1 - the targets' transmittance; 0.5 is
      the band's radiance over a cloud's under the same night sky (measured 0.2-0.4 at Sun -12 deg). Without it a
      30-s exposure's Live View at Sun -12 deg has a pink veil: +8.7 of 255 in red over the sky half (now +1.8, the
      cloud deck itself). The sea reflection's cloud light (`cloud_v2_searefl.comp`'s target) takes the same shares
      at the point where the mirrored ray leaves the 6-km shell.
    - It replaced a fixed ramp (the point's Sun from 4.6 deg under its horizon to 1.1 above, and 0.015 or 1 by the
      Moon alone): at shot 4 (Sun -3.4 deg, 1.3 km over the Amazon, 1/25 s) the low clouds took 0.1 of the day factor
      while all of their eye light was the sky table's, and were drawn 2.6 EV under the exposure, darker than the
      water beside them. Display levels there, cloud cores / the water beside them: Live View 1.92 (128.9 / 67.2; was
      0.95, 63.6 / 67.1), the eye view 2.26, the finished exposure 1.91.
    - Measured, Live View against the finished exposure of the same settings (as-shot display, decoded to linear),
      the low clouds' EV less the surface's in the same frame (the frame-wide offset below removed), metered
      exposures 1/80 s ISO 100 to 30 s ISO 3200; in brackets the ramp:

      | Sun at the observer | -2 | -4 | -6 | -8 | -10 | -12 |
      |---|---|---|---|---|---|---|
      | shot 4's site, crescent Moon 22-27 deg up | -0.01 (-0.75) | -0.04 (-2.88) | -0.26 (-3.16) | -0.24 (-1.44) | -0.36 (-1.66) | -0.23 (-1.33) |
      | the same, Moon 0.68 lit and 69 deg up | | +0.13 (-2.18) | | +0.11 (-2.24) | | -0.06 (-0.40) |
      | inland, 1.5 km (lat -5.5, lon -58.5) | -0.01 (-0.67) | -0.04 (-1.57) | -0.35 (-1.70) | -0.15 (-0.40) | -0.26 (-0.67) | -0.17 (-0.77) |

      From 91 and 105 km (shots 2 and 3, the reporter's exposures) the terminator's clouds read -0.22 and -0.21 EV
      against the rest of the frame (were -1.08 / -1.11); everything else in those frames is unchanged (1 block of
      3394 16-px blocks under 0.95 x) and the sky above the limb stays black (red 0.45 / 0.54 of 255, largest row
      step 3.7 / 5.1). A daytime frame (Sun +30 deg, 1/500 s) and a night one (Sun -40 deg, 30 s ISO 6400) are within
      0.07 / 0.21 levels of the ramp's in 16-px block means (run to run: 0.2). The sea (open ocean, Sun -4 deg, level
      and pitched 12 deg down) is the same as with the ramp within 0.05 EV and follows the exposure: the sea's bands
      -0.50 to -0.52 EV, the clear sky above them -0.49; the reflection's structure correlates 0.984 with the
      exposure's at no vertical shift.
    - Limits: one colour per ray, so the Moon-lit and shaded sides of a cloud share one split, and thin cloud in
      deep twilight (opq small) keeps mostly the night conversion; Live View's twilight clouds are less red than the
      exposure's from Sun -6 deg down (R/G 1.15-1.20 against 1.39-1.46: the eye's colour, not the physical
      render's); the city's light on a cloud takes the night conversion; `cv2.amb.x` = 0 (the old sky-light model)
      is read as the table's.
    - Open, not this block's: Live View as a whole reads ~0.5 EV under the finished exposure's as-shot display
      (-0.38 to -0.54 EV on clear twilight sky, the sea and the ground alike, the same on 9aceec37) and less blue
      (B/G 0.83 x the exposure's). After `sensorscene render` ... `sensorscene off` in the same session Live View
      frames read 1.25 x brighter until the next launch (seen once, not traced).

### The Sun in a frame: the disc, the instrument's flare, the meter's specular guard (2026-12-15, issue_20261215_203855)

`sat_sky.frag -DSKY_SENSOR` (the early-return tap), `shaders/include/sensor_sun_flare.glsl`, `sensor_sun_flare.vert` /
`.frag`, `SatelliteSimPhotoSunFlare.cpp`, `SatelliteSimPhotoMeter.h`. Every photo frame draws the Sun:
Live View, exposures and the meter's render ("The light meter" and the extended scene's Open list, above).

- **The disc is the scene render's.** The sensor tap returns before the eye's Sun disc and lens flare, so it draws its
  own, in u: limb-darkened (u = 0.6), centre 1.25 / r^2 and mean 1 / r^2 (r = `kSunAngR`, the true angular radius:
  the disc's light is pi u sr above the air), x the Sun path's air (`sunPathTauExact`), x min(the pixel's cloud
  transmittance, the eye's Sun-line cloud), cut where that is under 0.02 .. 0.10 (the march stops at 0.01: the eye
  disc's own rule). It is drawn only on rays that end in the sky (`tSurface <= 0`, so the Earth, terrain and the sea
  hide it), not on the Moon's disc (an eclipse), and only with the Sun above the observer's limb. A disc under a pixel
  keeps its light: it is drawn with the radius 0.564 px and 1 / that radius squared. HQ exposures, the meter's render
  and Live View all read this one pass, so they cannot differ. Sunspots, refraction and the Moon's edge
  over it: "The Sun through a filter, and eclipsed" below.
- **The flare is the instrument's, and every term is a share of the disc's own light** (no look gain). One model,
  `sensor_sun_flare.glsl`, written in the subset GLSL and C++ / glm share and compiled twice: into Live View's pass and
  into `SatelliteSimPhotoSunFlare.cpp` (`namespace sunflare`), so the two cannot drift. Its parameters are one 128-byte
  block (`SunFlareParams` = `SunFlarePC`, `static_assert`ed) built by `PhotoState::sunFlareSetup` from the instrument:
  - Edge diffraction (Fraunhofer far from the core; Babinet for a vane): a straight edge of length L in a pupil of area
    A sends L lambda / (4 pi^2 A theta^2) per radian into each of its two arms; a round edge of perimeter P sends
    P lambda / (4 pi^3 A theta^3) per steradian. A lens's stop is its iris (`iris_blades`, `iris_rotation_deg`): blade
    edges are arcs (radius 3 x the barrel's), so one edge's light fans over (360 / blades) x (N wide / N) / 3 degrees.
    Wide open the barrel is the stop and the light is an even halo; within a third of a stop the blades take over and
    the fan narrows as the lens stops down, while the diffracted share itself grows as 1 / D. An odd blade count gives
    2 x blades arms, an even one blades (`landscape`, 9 blades: 18; `widefield`, 8: 8). A telescope's arms are its
    vanes (`spider_vanes`, `vane_width_mm`, `vane_rotation_deg`) and struts, its ring the aperture and the secondary.
    Each arm is widened by the Sun's own disc (rms r / 2): a reflector's spikes on the Sun are bands as wide as the
    disc, 7-20 % of its halo, not crisp lines (on a star they are; that is the pupil PSF's job).
  - Scatter: a Harvey-Shack wing f / (2 pi l^2) (1 + theta^2 / l^2)^-3/2, and for a lens a flat veil over the
    instrument's whole frame. Lens: 0.3 % in the wing (l = 1 degree) + 0.2 % veil (0.5 % in all: the veiling glare
    index of a multi-coated prime, ISO 9358). Mirrors: 1 %, l = 2 arcmin, no veil.
  - Ghosts, refracting lenses only: six, each the product of two coated reflections (0.6 - 2.0e-5 of the light), on
    the line through the image centre, their size as 1 / N and their outline the iris's. Places and tints are
    representative (the table has no prescription). A reflector has none.
  - The hood: all of the light while any of the disc is in the instrument's whole frame, none once its limb is 1.4
    half fields out (`kOffFrameReach`; representative).
- **Orientation follows the pupil PSF's rule**: the iris belongs to the camera body, so a lens's sunstar keeps its
  angle in the picture when `photo.roll` turns the camera (the horizon turns, the star does not); vanes and struts
  belong to the tube and turn by + roll on the sensor.
- **The flare's energy is measured from the disc the render drew**: E = the sum over the disc of (radiance - 8 u) x the
  pixel's solid angle, per band (8 u = `kSunFlareFloorU`: a sunlit cloud beside the Sun is ~1 u). Whatever hides the
  disc (terrain, the limb, the Moon, cloud, the air's reddening) therefore dims and colours the flare by the same
  factor, and a hidden Sun has none. Only the part of the disc outside the image at hand takes the CPU's estimate
  (the limb x `moonEclipseSolarObs` x the eye's Sun-line cloud x the stars' extinction; terrain is not in it).
- **Where it is added.** Live View: pass 2a' of `liveRecord`, one fullscreen triangle after the background, additive
  into `liveImg` in electrons (the vertex shader measures E from `liveSceneImg` in at most 12 x 12 taps and hands it
  on flat; the fragment shader reads no texture). An exposure: `SceneHook::makeReady` adds it to the render's CPU copy
  (`ground`) before the raster, and takes the old one out again when a reused render meets a new stop, roll or
  instrument (`sunFlareKey`). The meter: `meterPoll` adds it to its own copy of the render. `sensor set sunflare=0|1`
  switches it (harness only, on by default, not saved); `sensor state` -> `sun_flare` reports the last render's.
- **The meter's specular guard** (`kMeterSpecularCapU` = 8 u, `meterSpecularGuard`): a metered point over 8 u counts
  as 8 u while such points cover under 2 % of the frame, blending to no guard at 4 % (a telescope filled by the Sun
  meters the Sun). The scene meter and Live View's 32 x 24 meter both apply it (`from.specular_share`,
  `from.specular_guard`). Without it a 5.9e4-u disc would swing the reading by whether a grid point lands on it.
- **Measured** (2026-12-15, RTX 3070 Ti, 1920 x 1009, issue_20261215_203855 shot 1: `landscape` f/8, ISO 100, Sun
  +0.97 degrees from 128 km; runs `c10_main`, `c10_follow`, `c10_final`):
  - Disc: peak 5.914e4 u (1.25 / r^2 x the air's 0.996), 99.63 % of the clear Sun's light in the render (radius 2.6
    render px); 99.94 % at `widefield` (39 px), 99.96 % at `newt8` (287 px).
  - Meter at 1/250 s: +0.28 EV with the flare, +0.25 without (the reporter's bar read +0.3 before any disc was
    drawn); Live View's +0.30. Three readings in a row: 0.015 EV apart. Guarded share 0.03 % of the points.
  - Flare over the Sun's light inside the frame: f/1.8 0.86 %, f/8 1.99 %, f/16 3.46 %; `widefield` f/8 0.63 %;
    `newt8` 0.74 %. Arm / gap at 5.4 degrees from the Sun in the displayed exposure: f/1.8 1.12 (no star), f/8 4.6,
    f/16 8.4. Arms: 18 at 10 + 20 k degrees (`landscape`), unchanged by roll +30; 8 at 22.5 + 45 k (`widefield`);
    `newt8` shows a halo, no ghosts and no separable spikes.
  - Hidden Sun: 2.6 degrees behind the limb: disc 0, flare 0 (not drawn), meter -10.9 EV; behind overcast at four
    Southern Ocean sites (Sun 10-12 degrees up, Sun-line cloud 2e-13 .. 3e-4): disc 0, flare 0.
  - The Sun 4 degrees outside the `landscape` frame: the hood passes 0.68; ghosts and arm ends show in both views.
  - Cost: Live View GPU frame 29.90 +- 0.59 ms with the pass, 29.41 +- 1.28 without (3 x 90 frames each: inside the
    spread); a meter reading ~0.7 s with it, ~0.6 without (the model on 8 threads over the 1920 x 1009 render).
  - `sat_sky_sensor.frag.spv` +1.7 KB; the eye's and SKY_LITE's SPIR-V are byte-identical (220,436 of 230,400).
  - `sensor_scene_gate.py`: every row passes (run `c10_scene_gate`).
- **Open**: the exposure's flare is at the scene render's resolution (the window's), added to the scene image, not a
  full-resolution layer; the flare's light is not taken out of
  the disc (2 % at f/8); the off-image estimate ignores terrain; ghost places are not from a prescription; a cropped
  target (`mode=window` with an offset) still centres the ghosts' line on its own centre; Live View and the exposure
  agree only as far as their displays do (flare / scene, exposure over Live View: 0.9 - 1.3 in display levels; not
  measured in electrons). Live View's meter and the Sun: the next section.

### The Sun through a filter, and eclipsed: sunspots, corona, totality (2026-12-22)

Scripts and clips: `tools/video/photo_sun/`. Everything new in the shaders is under `SKY_SENSOR`; the eye's SPIR-V is
byte-identical.

- **Solar filter** (`PhotoState::solarNd`, `Instrument::solarT()` = 10^-ND; `sensor set solar=nd5|nd3.8|none`, the
  window's Solar filter choice, prefs `solar_nd`, FITS `SOLARND`). It is a factor on the collecting area
  (`Instrument::lightAreaM2()`), so it takes the scene, the points, the sky and the flare alike, on every instrument.
  With one on, the meter exposes the brightest part of the render (the disc's centre) at the highlight target and the
  specular guard is off: the filter says the Sun is the subject.
- **`track=sun`** (tracking mode 4): the boresight is the Sun's geometric centre (a low Sun is drawn up to half a
  degree above it) + `sunoff=` arcsec, frame up is the ecliptic pole, so the disc keeps its orientation for days, and a comet near perihelion keeps its place beside it.
- **The photosphere** (`sensorPhotosphere`): the eye's groups (`sunspotFactor`: the same places, sizes, umbra 0.16 and
  penumbra 0.66-0.80 of the photosphere, the Fury's region) + what a telescope resolves: outlines displaced by 3 / 1.7 /
  0.8 arcsec noise, penumbral threads 1.2 arcsec wide, granulation in 1.4-arcsec cells that turn over in ~10 min. Each scale
  fades out before it is under two pixels, so a wide view is the eye's Sun and nothing aliases.
- **The disc goes through the refraction table**, as the Moon always did: with one of the two refracted, a totality at 65
  degrees had them 27 arcsec apart, more than its 18-arcsec margin. What shows of the photosphere in a pixel both limbs
  cross is max(Sun's coverage - Moon's coverage, 0), the strip between them. The product of the two coverages leaked a
  beaded ring all through totality (one percent of a pixel of photosphere is 500 u; the corona is 0.1).
  Both limbs' ramps use one pixel angle, `gSensorPixA`, taken at the top of main: read inside the branch only part of a
  2x2 quad takes, the derivative is undefined, and single limb pixels held 5 % of the photosphere through totality (at 155
  arcsec a pixel 1.4 % of the clear Sun, enough for lens ghosts).
- **The corona in radiance.** Unit: 1e-6 of the disc's centre (1.25 / r^2 u). K corona = the eye's `solarCoronaDyn`
  structure (streamers, CMEs, polar plumes) on Baumbach's r^-7 and r^-17 terms, no display lift, no tint; F corona = the
  zodiacal light's own power law run in to the limb (its value at 4 radii, 1.06e-4 u, is Baumbach's r^-2.5 term within
  10 %). Source: Baumbach 1937 as in Allen, 1e-6 (0.0532 r^-2.5 + 1.425 r^-7 + 2.565 r^-17). `kSensorCorInnerK` /
  `kSensorCorOuterK` are fitted so ring means match it: ring mean less the sky over Baumbach is
  1.17 at 1.2 R, 1.05 at 1.5, 1.00 at 2, 1.09 at 3, 1.18 at 4, 1.42 at 5 (17 arcsec a pixel, 2041-04-30 11:52:31).
  It has no visibility rule: the day sky is over it, the sky of totality under it, and an airless eye with the inertial
  lock's occulter has it alone. Prominences (to ~60 arcsec) and a 7-arcsec chromosphere are finer than the eye's.
- **The sky of totality is photometric** (`eclipse.glsl`, `kEclipseSensorFar` 0.025). The eye's shadow sky was 7.4
  mag/arcsec^2 beside the eclipsed Sun (117 cd/m^2) and ~70 lux on the ground, which its exposure adapts to; measured
  totalities have ~11.5-13 mag/arcsec^2 and 1-10 lux, and at 7.4 the corona past 2 radii and the comet's tail drown.
  In photo mode a point's sky light is the Sun's share over the air within 15 km, + 1/40 of the eye's sideways share.
  Measured beside the Sun at 2041-04-30 11:52:31: 11.4 mag/arcsec^2 (1.3e-9 of the disc's centre); the Moon's face, by earthshine, 2.3e-9. The clouds arrive marched in the eye's eclipse light and are
  rescaled at the composite by the ratio of the two at their mean distance.
- **A crescent's glare is the crescent's** (`sunFlareAddScene`): under an eclipse the wings within 5-9 solar radii are the
  sum over the disc's lit parts (a 9x9 grid, each with its light, centroid and a size of at least a cell, or the arms show as stripes), eased in over the first 30 % of
  the eclipse. As one source at the Sun's centre the veil peaked in the middle of the Moon's face; against the exact sum
  over a 0.12 % crescent it was twice too bright on the Moon's far half and far too dim beside the crescent
  (the parts: within 10 % from half a radius off the crescent, a third of it at the limb itself). Live
  View's shader keeps the one source.
- **The comet**: hidden behind the Moon's disc (`comet_composite.frag`); its tail is built at every phase of an eclipse
  while a photo is taken (the eye builds it under a quarter of the Sun: a pop in a time-lapse).
- **Open**: a thin crescent's light changes a little as its pixels do (a drifting Sun: the frame mean jitters 0.23 of 255
  rms in the partial phases, 0.02 in totality); the Moon's earthlit face is about twice as bright as measured ones; the partial phases saturate to a hard-edged
  crescent (the scene has no PSF core, only the flare's wings, which veil the Moon's face); stars and planets in photo mode
  are not refracted while the Sun, Moon and comet are; clouds in totality are rescaled at the composite only and were not
  checked in a cloudy scene; the airless coronagraph view, `mode=trails` and `mode=realtime` on the Sun were not run.

### Live View's meter: the scene before the points, a specular cell left out (2026-12-16; follows issue_20261215_203855, issue_20261215_194909)

- **What it is.** 768 sparse samples: `liveRecord` blits `liveImg` (linear) to 32 x 24, so each cell is ONE 2 x 2-texel
  tap of its footprint (`landscape` binned, 960 x 640: a cell is 30 x 26.7 px, the tap 1 / 200 of it). Anything
  smaller than a cell is in the reading or out of it by where the taps sit. The exposure meter is not built this
  way (6144 points on its own scene render, "The light meter"). Two rules follow; neither changes the picture.
- **The points are drawn after the blit.** Pass 2 = the background and the Sun's flare, pass 3 = the blit and the
  read-back, pass 4 = stars, planets, comet heads and satellites over the same image (`livePointRp`: `liveRp` with
  LOAD, on `liveFb`, the same pipelines). So the reading holds no points, as the exposure meter's render holds none
  ("The light meter", Out). A mirror on a tap was not a specular cell either: at issue_20261215_194909 shot 4 (84
  beams, `landscape mode=window` 4096 x 4000, 1/30 s f/2.5) no cell was over the cap while Live View read stops high.
- **A specular cell is left out, not counted as the cap** (`livePoll`; `kMeterSpecularKnee`, `kMeterSunMaskR0` / `R1`,
  SatelliteSimPhotoMeter.h). One cell AT the cap is 8 u / 768 = 0.0104 u on the mean: +0.3 EV at shot 1 (whose mean is
  0.035 u), in or out with the tap's place. A cell's weight is 1 up to half the cap and 0 from the cap, by value;
  and 0 within 0.75 cells of the Sun's centre, 1 from 1.5 cells, by place (the flare's core falls from the cap to
  nothing between two taps, so its value alone still let it in and out; the Sun's place and its disc's mean
  radiance are `sunFlareSetup`'s, the mask fading in from a disc of 8 u to one of 32 u). Both x `meterSpecularGuard(share)`, the share being the cells over the cap as before: the Sun filling a
  telescope is still metered as it is. The reading is the weighted mean; a cell left out stands at it in the average,
  the centre, the bands, the highlights and the clipped share. `from.specular_guard` is the guard while any cell is
  left out. The exposure meter keeps c10's rule (a point over 8 u counts as 8 u): at 6144 points a capped one is
  0.0013 u.
- **Measured** (2026-12-16, RTX 3070 Ti, Release, 1920 x 1009; runs `d05_before2`, `d05_after`; evidence and scripts in
  qa/waves/20261216/evidence/d05). The metered average (`rates_e_px_s.average`), in EV:
  - 84 beams, Live View minus the exposure meter at eight pointings 0.4 degrees apart. Before: +3.28 +0.06 +0.05
    +5.19 +3.37 +0.77 +0.72 +0.52 with the satellites, +0.02 .. +0.05 without. Now: +0.02 .. +0.06 with them,
    +0.02 .. +0.05 without (with minus without: 0.01 at most). Live View's picture: unchanged (capture diff max 5 / 255).
  - Shot 1 (`landscape` f/8, 1/250 s, Sun +0.97 degrees from 128 km), the Sun dragged along a row of taps, against the
    pan's first frame. 0.15 degrees a frame across one tap (31 frames): range 0.388 -> 0.068, largest step between
    frames 0.075 -> 0.023. 0.77 degrees a frame across six taps (31 frames): range 0.408 -> 0.121, largest step
    0.253 -> 0.068. The same steps with the Sun between two rows of taps (16 frames, no cell ever over the cap):
    range 0.054 -> 0.054, largest step 0.041 -> 0.039.
  - What is left is the scene's, not the Sun's: the same 768 taps laid over a scene dump of that frame with the Sun's
    disc painted out (`simq.py`, off line, no flare) give ranges 0.067 / 0.121 / 0.050 and largest steps 0.021 /
    0.070 / 0.030 for the three pans. That frame's light is the glitter path under the Sun (up to 5 u) and the limb:
    its true capped mean x cos^3 is 0.0329 u, and the 768 taps moved over one cell (90 positions) read -0.10 ..
    +0.28 EV against it (standard deviation 0.11; -0.11 .. +0.51 and 0.12 under c10's rule; -0.11 at the reporter's
    pointing).
  - Shot 1, the reporter's pointing: Live View 4.552e6 -> 3.977e6 e-/px/s (-0.19 EV: two taps sat on the flare's
    vertical arms, 10 and 17 px from the Sun); the exposure meter 4.879e6 both times (needle +0.31 / +0.29 before,
    +0.29 / +0.32 now). Live View's needle: +0.23 / +0.22 / +0.22 before, +0.43 / +0.43 now; at the same pointing
    set again after the pans +0.36 before, +0.34 now.
- **Open.**
  - The needle moves in thirds of a stop with nothing changing in the frame: in the pan with no cell over the cap its
    largest step between frames is 0.42 EV (0.44 and 0.54 in the other two before, 0.41 and 0.51 now), and two
    readings at one pointing gave +0.40 and +0.06. It is `evaluate()`'s target on a camera body (the highlights guard's
    passes of 2^(-1/3) and the shutter's steps), not the metered rates: untouched here.
  - The flare's core (within 1.5 cells of the Sun) is not in Live View's reading at all; farther out the flare is
    sampled as the scene is. The exposure meter's render holds all of it.
  - 768 taps cannot follow a frame whose light is in thin features (a limb, a glitter path): 0.1 EV (one standard
    deviation at shot 1) as the camera moves, with or without a Sun. An area mean would: a downsample of `liveImg`
    that caps each pixel before it averages (a shader pass; a chain of 2:1 blits averages but cannot cap). Not built.
