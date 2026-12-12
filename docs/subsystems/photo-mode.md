# Photo mode: the telescope / camera sensor

A second, **scene-referred** output beside the eye view: a float32 target in photoelectrons, built by an exposure
on a chosen instrument. Phase 1 (the spine) is in the tree; the plan is `.plans/PHOTO_MODE_PLAN.md` (untracked).

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Do not read this file whole:
`python tools/outline.py docs/subsystems/photo-mode.md` lists its sections with line numbers.

## Subsystem: Photo mode (2026-12-11, `SatelliteSimPhoto.cpp`, `src/photo/Instrument.*`)

### What it is

- **Nothing in it passes through the eye's path**: no `pointPsf`, no `daySuppression` / `moonSuppression`, no
  `satGainMag`, no exposure mix, no tonemap. The target holds **electrons per pixel per band**; only the
  viewfinder (`sensor_view.frag`) and `sensor png` are display-referred.
- **It costs nothing until used.** `SatelliteSim::photo_` (`PhotoState`, defined in `SatelliteSimPhoto.cpp`) is
  made by the first `sensor` harness command; its GPU objects by the first `sensor use` / `expose`. The three
  hooks are `recordPhoto` (in `recordCompute`, after `recordSatStats`), `recordPhotoView` (the last draw of
  `recordDraw`, under the UI) and `destroyPhoto`.
- **There is no Settings UI yet**: the harness command `sensor` (also typed in the console) is the whole
  interface. `python tools/harness/hdoc.py sensor`.
- The old star trails (`trail_fade.comp`, `trailAccumImg`) are untouched and independent.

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
  `load_hyg()` corrects it; `tools/make_star_catalog.py` does not, so `assets/stars/star_catalog.bin` carries it.
- **The fill** draws exactly Gaia's measured count per tile per half magnitude (G 8 to 21, from one GROUP BY over all
  1,811,709,771 sources). Each star is a pure function of (seed, tile, bin, i) through a splitmix64 hash, so any two
  fields agree star for star. Density is constant inside a tile: real + fill agrees with direct Gaia cone counts
  within 10% per half magnitude in three test fields, up to 7% high in total in a patchy galactic-plane field.
- **Licences**: Gaia DR3 is CC BY-SA 3.0 IGO with the DPAC acknowledgement; HYG is CC BY-SA 4.0. Both are share-alike
  and apply to a shipped tile file.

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
- **A layer in Rayleighs overflows a half-float** in bright cores (M42's [OIII] reaches 399 kR, its clipped
  H-alpha 128 kR; the limit is 65,504): on disk a layer is a 16-bit logarithmic code, in memory R32F, or R16F in kR.

### Nebula emission layers (`assets/dso/nebulae/`, `data/dso_nebula_layers.json`, `tools/photo/make_nebula_layer.py`, `nebula_layers.py`, `check_nebula_layers.py`; 2026-12-12)

- 28 nebulae ship as calibrated layers, 47.8 MB: 22 from NSNS DR0.2 in H-alpha, [OIII] 5007 and [SII] 6716+6731
  (6 arcsec pixels, 8 for fields over 2.5 deg; about 10 arcsec usable), and the six south of NSNS's -16 deg limit
  (M8, M20, Helix, Carina, Tarantula, Cat's Paw) in H-alpha only from SHASSA at 48 arcsec. The list, with each
  field and its `dso_catalog.json` ids, is `data/dso_nebula_layers.json`. The app does not load them yet.
- **Format.** `manifest.json` + per object per line `<id>_<line>.png` and `<id>_<line>_q.png` (the 4 x 4 mean of the
  decoded layer): 16-bit greyscale PNG, value 0 = no data, else **R = c + a (exp(b (v - 1)) - 1)** with the line's
  a, b, c from the manifest (b = 0.002, a = 250 x the noise floor, c = the floor). The quantisation error is at most
  (exp(b/2) - 1)(R - c + a): half the noise floor at the faint end, 0.1% of the value at the bright end.
- **WCS.** TAN about the entry's (ra, dec) J2000, north up. The file's first pixel is the NORTH-EAST corner, +col west,
  +row south; for a pixel centre, xi = -(col - (width/2 - 1)) s and eta = -(row - height/2) s, s = `scale_arcsec` in
  radians. That half-pixel asymmetry is hips2fits's CRPIX = n/2, kept so the grid is the one that was measured:
  Gaia stars against a DSS2 red cutout on the same grid sit within 0.15 px (median) for every 6 - 8 arcsec layer and
  0.48 px for the 48 arcsec ones; the nebulosity itself registers on the red plate within 0.5 px where it correlates.
- **PNG, not raw.** A raw 16-bit copy is 161 MB, the PNGs 47.7 MB (0.63 bytes a pixel: the code's step follows the
  noise, so the noise costs about 3 bits). A layer is at most 1800 x 1800, decoded on demand off the launch path with
  `stbi_load_16`; the raw-file rule of `docs/FREEZES.md` is about launch-time decodes of far larger maps. If on-demand
  decoding ever has to go, the codes pre-decode to raw uint16 unchanged.
- **Minifying** happens after decoding to linear Rayleighs: 2 x 2 box mips of the decoded image (or the `_q` overview
  for a wide field, so a 20-degree frame never opens the full layers). Stored codes are logarithmic and must never be
  averaged. Negative values are noise about the background: clamp after resampling, if at all. Where layers overlap
  (M42 and the Horsehead field) the finer one wins; they are the same sky, never a sum.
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
  slopes over 30 - 300 R and 10 - 300 R agree within 5%. Six NSNS fields pass: M42 0.903, Horsehead 0.908, Rosette
  0.969, Cone 1.015, M17 1.196, M16 1.332. Every other NSNS object takes NSNS's own scale (it is calibrated on WHAM)
  times their median, 0.992. SHASSA fields fit at 0.97 - 1.05, as they must.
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
- Gate: `tools/photo/check_nebula_layers.py` in `build/dso_venv` (round trip, WCS, size, reader decide the exit code;
  flux and ratios are reported). `tools/photo/nebula_contact_sheet.py` writes the sheets to `build/dso_evidence/`.
