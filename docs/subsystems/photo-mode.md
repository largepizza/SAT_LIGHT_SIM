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
