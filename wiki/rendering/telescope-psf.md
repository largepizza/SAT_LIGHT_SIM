# Telescope PSF

Photo mode draws every star, planet, satellite streak and city lamp with the point-spread function (PSF) of the
instrument in use: the image a point of light makes after the telescope's pupil, the atmosphere and the sensor's
pixels. This page covers the library that computes that image from the pupil (`src/photo/PupilPsf.*`) and the way
the sensor draws it (`src/simulations/SatelliteSimPhotoPsf.cpp`, `shaders/include/sensor_psf.glsl`). The sensor
target, the splat pass and the image-add pass are on [Photo mode rendering](photo-mode.md); units, instruments and
the noise model are on [Photo mode: the physical model](../simulation/photo-mode.md); the controls are in the
[player's guide](../using/photo-mode.md).

## Concept

A telescope's far-field image of a point is the squared modulus of the Fourier transform of its pupil. Everything
that makes a real star image recognisable is a feature of that pupil: the Airy rings of a round aperture, the
brighter rings of a central obstruction, the spikes thrown by spider vanes, the three-spike pattern of a Bahtinov
focusing mask, the sunstar of a lens's iris blades. The library builds the pupil as a picture and takes its
transform, so all of them come from one model:

\[
\mathrm{PSF} \;=\; \Big( \sum_{\lambda \in \text{band}} w_\lambda \, \big| \mathcal{F}\{ P_\lambda \} \big|^2 \Big)
\;\ast\; \text{Moffat seeing} \;\ast\; \text{pixel}
\]

where \(P_\lambda\) is the complex pupil at one wavelength (transmission times the wavefront phase), the sum runs
over the filter band, the Moffat profile is the atmosphere, and the last convolution integrates over one sensor
pixel. One build costs 0.1 to 0.6 s on the CPU. It runs when the instrument, the seeing, the focus or the sensor's
roll changes, on a worker thread, and never per frame.

The sensor then has to draw that image for anything from one star to several million sources per exposure. It does
so in **tiers**: every source gets the PSF's core at full resolution, and only sources bright enough for their wings
to show above the frame's noise pay for the wide kernel or the far wings. The tiers decide the resolution at which
light beyond the core is drawn, never how much light arrives.

!!! warning "Invariant"
    Every source of a frame has the same encircled-energy curve and all of its electrons, whatever tier drew it.
    An aperture of any radius reads the same fraction of a faint star as of a bright one, so a calibration plot has
    no step at a tier threshold and no source shows the edge of its stamp.

## The pupil library

`photo::buildPsf()` (`src/photo/PupilPsf.cpp`) is CPU-only, has no Vulkan dependency and uses its own radix-2 FFT
(`PsfFft2D` in `src/photo/PsfFft.cpp`, the sign convention of `numpy.fft.fft2`, unscaled in both directions).

### Conventions

- Angles on the sky are arcseconds, lengths in the pupil millimetres, wavelengths nanometres.
- A kernel is row-major, `data[row * size + col]`; +x is increasing column and +y increasing row. Angles (a vane's
  rotation, a spike's direction) are degrees from +x towards +y. A kernel row maps to an image row, so on the
  sensor +y is down.
- "Energy" is a fraction of the light the pupil transmits: the whole PSF, out to infinity, sums to 1.
- Zernike coefficients are Noll-normalised, in waves RMS at `PsfZernike::referenceNm` (550 nm). The optical path
  error is fixed, so the phase scales as reference / wavelength.

### The pupil

`PsfOptics` describes the pupil. `psfPupilTransmission()` rasterises it with analytic edge coverage, so a grid
sample that an edge crosses is part open and not grey.

| Element | Struct | What it is |
|---|---|---|
| Aperture and central obstruction | `apertureMm`, `obstruction` | a disc and a concentric disc given as a fraction of the diameter |
| Spider vanes | `PsfVanes` | `count` radial vanes of `widthMm`, evenly spaced, the first at `rotationDeg`. A vane at angle a throws a spike pair at a + 90 and a + 270 degrees: four vanes give four spikes, three give six |
| Struts | `PsfStrut` | a straight support across the whole pupil that need not pass through the centre: the line \( \mathbf p \cdot \mathbf n = \) `offsetMm` with \( \mathbf n \) at `normalDeg`. Its spikes lie along \( \pm\mathbf n \) |
| Bahtinov mask | `PsfMaskKind::Bahtinov` | three gratings of period `bahtinovPeriodMm` (slit + bar, the slits half the period): half the aperture at 0 degrees and two quadrants at \( \pm \) `bahtinovAngleDeg` (20) |
| Hexagonal segments | `PsfMaskKind::HexSegments` | a flat-top hexagonal tiling of `hexFlatMm` segments with `hexGapMm` gaps, clipped by the aperture circle, optionally limited to `hexRings` rings and with the centre segment left out |
| Transmission image | `PsfTransmissionImage` | any 0..1 image stretched over the aperture's bounding square, sampled bilinearly. A camera lens's iris is one: a regular polygon of `iris_blades` sides inscribed in the aperture circle |
| Wavefront error | `PsfZernike` | Noll terms 4 to 11: defocus, two astigmatisms, two comas, two trefoils, spherical |

### From the pupil to a pixel

A build works on two grids of `gridSize` samples (a power of two, 1024 by default):

1. **The diffraction grid.** Its sample is at most half of \( \lambda_{min}/D \) and a whole fraction of the next
   grid's. `psfDiffractionGrid()` fills the complex pupil for each wavelength of the band, transforms it and adds
   \( |\cdot|^2 \) with the band's weight. A wavelength changes the pupil's size on the grid, not the image scale,
   so the band's wavelengths add on one image grid.
2. **The seeing grid.** An odd number S of samples per sensor pixel, at least the kernel oversampling and fine
   enough to hold the seeing (FWHM / 6). The diffraction grid is box-summed onto it; where the seeing grid reaches
   past the diffraction grid's field, its samples come from the wing model below.
3. **Seeing.** The seeing grid is convolved with a Moffat profile of the given FWHM and
   \( \beta = 4.765 \), the value that best fits Kolmogorov turbulence. A profile narrower than six samples is
   supersampled inside each sample.
4. **Pixels.** Each kernel sample is the sum of the S x S seeing samples of one whole pixel.

!!! warning "Invariant"
    The diffraction grid is normalised by the energy through the pupil and is divided by
    \( \mathrm{sinc}^2(r/N) \), the envelope that the antialiased pupil puts on the image. With a Parseval
    normalisation the peak reads 0.4 % high; without the envelope correction the halo is up to 2.5 times too
    faint at the edge of the grid.

!!! warning "Invariant"
    A grid is trusted to 65 % of its half-width (`kMeasuredFrac`). Past that the wings the sampling folds back
    draw a faint axis-aligned cross at about \(10^{-7}\) of the peak, which a bright star would show. The wide
    kernel is clamped to that radius and the wing model takes over beyond it.

A build fails, with a reason, when the pupil is under 8 grid samples across (pixels far finer than
\( \lambda/D \)) or the grid is too small for the plate scale. The caller retries on a 2048 grid.

### What a build returns

`PsfResult` holds three descriptions of one PSF, for three distances from the source:

- **The core kernel** (`core`): the pixel-integrated PSF in a box that grows until it holds `coreEnergy` (0.90) of
  the light, at most `maxCoreSize` (31) pixels, normalised to sum 1.
- **The wide kernel** (`wide`): the wings only, zero under the core box, out to `wideSize` (129) pixels, also
  normalised to 1. `coreFraction` and `wingFraction` are the true shares of the whole PSF in the two boxes;
  `coreWeight + wingWeight = 1` are the same shares renormalised for a renderer that draws nothing further out.
- **The wing description** (`PsfWings`), for use beyond any kernel: the halo's radial profile in energy per
  arcsec\(^2\) at 96 log-spaced radii out to 4096 sensor pixels, measured to the trusted radius and continued as
  \( r^{-3} \) (the asymptote of a hard-edged aperture); and, per diffraction spike found by `psfFindSpikes()`, its
  direction and its line density in energy per arcsec of length. A spike from a vane or strut of width w follows
  the band-averaged \( \mathrm{sinc}^2(w\,r/\lambda) \), fitted over the whole measured spike; a mask's spike has
  no single width and continues as \( r^{-2} \). `spikeWidthArcsec` is a spike's transverse width, about
  \( 2\lambda/D \) joined with the seeing. Inside \( 8\lambda/D \) a spike is not told from the rings.

With `oversample` = os (odd, at most 15) a kernel gives the same whole-pixel integral every 1/os pixel: sample
(x, y) is the pixel centred ((x - c)/os, (y - c)/os) pixels from the star. A star at a sub-pixel position reads the
samples of its own phase. Shifting an os = 1 kernel bilinearly instead would blur a sampled PSF; that is exact
only when the core is far below a pixel.

`PsfResult` also carries the Strehl ratio (the band-weighted \( |\langle e^{i\varphi} \rangle|^2 \) over the pupil)
and `fwhmArcsec`, the width of optics plus seeing before pixel integration.

`buildPsfFieldSet()` repeats the build on a grid of field positions with coma growing as the normalised field
radius h, pointing along the field direction, and astigmatism and defocus (field curvature) as \( h^2 \). Every
position shares one core size, so a renderer can blend the kernels. The sensor does not use it: the PSF is the
on-axis one over the whole frame.

### Seeing and diffraction do not add in quadrature

The diffraction pattern's \( r^{-3} \) wings widen the convolved image more than the quadrature sum of the two
FWHMs predicts. An 8-inch Schmidt-Cassegrain in 3 arcsec seeing comes out at 3.22 arcsec, where quadrature says
3.05. The full convolution is the reason the library exists; a Gaussian of the quadrature width (the model that
stays selectable as `sensor psf model=gaussian`) has neither the rings, the spikes nor the wings.

## On the sensor

### The build and its key

`satphoto::defaultPsfModel()` is the pupil model. For each band of the instrument, `buildAll()` calls `buildPsf()`
with

- the instrument's pupil (`Instrument::psfOptics()`: aperture, obstruction, vanes, struts, mask, aberrations, the
  iris as a transmission image),
- the band as five equally weighted wavelengths across its width (16 % of the centre for V and G, 22 % for B and
  r, 23 % for R, 19 % for I, 29 % for g, 54.5 % for L, 20 % for anything else, including a narrowband filter),
- the seeing joined in quadrature with the lens's own blur (`blur_fwhm_um`),
- the binned plate scale, a 1024 grid (2048 when that fails), `oversample` 3 and a 129-pixel wide kernel.

A colour sensor gets three builds, one per band. The build runs under `std::async` and is keyed on everything it
depends on: the instrument's optics, the binning, the seeing, the focus, mask, spider and iris overrides, the grid
and the sensor's roll. `configure()` starts it, `refreshPsf()` takes a finished one, and the start of an exposure
and the `sensor psf` command wait for it. Until a build is in, and when one fails (the log says why), instances are
drawn as Gaussians. The kernels an exposure starts with are the ones it ends with.

### Textures

Three RGBA32F textures (rgb = the three bands) and one uniform block make up one descriptor set, bound as set 0 of
the splat pipeline and set 1 of `sensor_accum.comp`:

| Texture | Holds |
|---|---|
| Core | the core residual (below), every sub-pixel phase summing to 1 minus the smooth wing's share |
| Wide | the whole kernel out to the wide box in true fractions of the PSF: `coreFraction` x core + `wingFraction` x wide, not renormalised |
| Wings | the natural log of the halo (row 0) and of each spike's line density (rows 1 to 12) over ln r: a power law interpolates exactly |

`sensor_psf.glsl` holds the whole per-pixel body, `psfSplat()`, so the additive-blend path and the compute path
draw every tier with the same code. Texels are read with `texelFetch` and interpolated in the shader, which makes
the result independent of float32 linear filtering and identical on both paths.

A kernel texel is a whole pixel's share: a tap at (pixel centre - source) x 3 is that pixel's value at the
source's own sub-pixel phase, and between the three phases per axis the tap is bilinear.

### Tiers

The tier of an instance rides in `GpuSensorInst::flux.a`:

| `flux.a` | Tier | Drawn |
|---|---|---|
| > 0 | Gaussian | a Gaussian of that sigma in pixels, integrated over each pixel by error functions (the comparison model) |
| -1 | core | flux x the **core residual** inside a box of 1.75 FWHM |
| -2 | wide | flux x the whole kernel out to 129 px, in true fractions of the PSF |
| <= -16 | far wings | beyond the wide box out to (-a - 16) px: the halo per arcsec\(^2\) x the pixel's area, plus per spike the line density x a Gaussian across the spike integrated over the pixel's width |

**Core.** The residual is the true kernel minus the smooth wing as a source at a cell centre receives it (next
section), inside a box of 1.75 FWHM: 23 px for the `sct8` preset at 2 arcsec seeing, 13 px for `newt8`, never
smaller than the library's own core and at most 31 px. Each sub-pixel phase is scaled to sum to 1 minus the wing's
share. The scale differs from 1 by about \(10^{-3}\), because the residual is close to zero at the box's edge. A
residual texel can be slightly negative at the rim (bilinear cells over a convex profile); the wing brings the
pixel back above zero when the exposure ends.

**Wide.** A wide-tier source's image is the library's kernel to float32 precision. Inside the wide box it holds
`coreFraction + wingFraction` of the star (0.9940 for `sct8` at 2 arcsec); the remaining 0.60 % lies beyond the box.

**Far wings.** Zero where the wide kernel already put the light, faded to zero over the last fifth of the reach, at
most 12 spikes (the brightest of the library's). The far wings of a moving source are point stamps 0.6 spike widths
apart (4 px without spikes), at most 48 per instance; a longer segment is split.

### The smooth wing

A core-tier source's light outside its residual, and a wide-tier source's light beyond the wide box when it draws
no far wings, are not drawn per source. `PsfGpu::wingDeposit()` sums each into a grid of 4-px cells (`kWingQ`) that
covers the target plus 256 px on every side, one grid per kind and band, on the CPU as instances are queued: a
point is shared bilinearly among four cells, a streak is sampled every 2 px along its length.

When every source of the exposure is queued, `PhotoState::psfWingFlush()` convolves each grid with its kernel and
adds the result as one scaled [image layer](photo-mode.md) that holds the cells themselves; the image-add pass
blends them bilinearly at the target's pixels. Two kernels of 129 x 129 cells (256 px of reach) exist per band:

- `k1`, for core-tier sources: the true kernel outside the core box and a plateau under it, min(kernel, the
  brightest pixel just outside the box);
- `k2`, for wide-tier sources: the part beyond the wide box only.

Beyond the wide box both take the halo table's shape, scaled so that the kernel sums to exactly what the box does
not hold. The spikes' energy and the field beyond 256 px are folded into that scale, which is how a source's light
sums to 1.

Up to 1024 occupied cells are stamped directly (a handful of stars costs next to nothing); more go through one FFT
per grid and band, 1024\(^2\) for a target up to about 3600 px and 2048\(^2\) above, with the kernels' spectra kept
per build.

Why 4 px and 1.75 FWHM: with a box of the library's 90 % core alone the wing just outside it falls twelvefold per
cell and the cells move 0.8 % of the light across a 10-px radius. From 1.75 FWHM outwards the wing is smooth
enough that the worst encircled-energy error over sub-cell positions is 0.17 % (`sct8`) and 0.09 % (`newt8`).

In a live exposure the smooth wing arrives when the exposure ends. `sensor psf wing=0` leaves the layer out for
comparison; the wing's light is then missing from the frame.

!!! note
    The flush keeps the frame finite. A non-finite halo-table value, far-remainder entry or grid cell is dropped,
    counted in `psf.wing.nonfinite` and logged with its inputs. None is expected, and the sky gate requires zero.

### Which tier

The floor is tied to the frame's noise: `floor_sigma` (0.1) x
\( \sqrt{(\text{sky} + \text{dark})\,t + \text{read}^2} \) electrons per pixel, the sky taken at the boresight
when the exposure starts (`beginPsf()`).

`pushPsfInst()` makes an instance **wide** when the brightest pixel a core-tier draw would leave to the smooth
wing passes that floor over the exposure:

\[
e \times \text{plateau} \times \text{pile} \;\ge\; \text{floor}
\]

- *plateau* is the wing's level just outside the core box: \(8.1\times10^{-5}\) of the light on `sct8`,
  \(1.8\times10^{-4}\) on `newt8` (`wing_plateau` in the state).
- *pile* is how many instances like this one land on one pixel: exposure / dt for a source that stays put, at most
  (wing ridge width) / L for one that moves L pixels per instance.

`PsfModel::wideFluxThreshold()` returns the point-source electrons at that floor (2,090 e- for `sct8` over 60 s at
21.5 mag/arcsec\(^2\)).

A wide instance also draws **far wings** out to the last table radius where the halo plus the brightest spike's
ridge is above the floor. What a far-wing source leaves undrawn is the halo past its reach, 0.2 to 0.4 % of a
V 4 star in 10 s. It is added with the smooth wing through 16-px cells, one entry per place and reach
(`PsfGpu::farRes`, at most 512 entries). Past 512 entries the light is only reported, as
`psf.wing.beyond_far_reach_e`. The spikes' own remainder past the reach is not added.

!!! warning "Invariant"
    `pushInst()`'s `dt` argument is the time the instance covers. A caller that draws a source once for the whole
    exposure must pass the exposure; a per-batch segment passes the batch's time. The tier test piles
    exposure / dt instances onto a pixel, so a tracked star passed with the sub-step's time is judged hundreds of
    times too bright, the budget runs out, and most of the field falls back to bare core stamps.

### The budget

The wide tier and the far wings may each spend 6e8 pixel x tap evaluations per exposure (`setPsfBudget()`), shared
out per batch. Each batch's wide candidates are binned by brightness over the floor; `endPsfBatch()` raises the
threshold to the smallest power of two at which a batch fits its share, and a batch never spends more than twice
its share. A candidate over the threshold is drawn as core (residual plus smooth wing: the same encircled energy
and total, only its wing's fine structure is at 4 px) and counted in `tiers.demoted`. Far wings over their share
are skipped (`far_skipped`); the smooth wing's outer part then carries that light. An instance that covers more
than one batch is charged batch time / dt of its cost, so the exposure's budget bounds such sources and not the
share of the batch they arrive in.

### The sweep

A streak is the PSF swept along a segment by the midpoint rule: n stamps, each depositing 1/n, so flux is exact at
any speed. The spacing is \( 1.25\sqrt{\sigma^2 + 1/12} \) px with \( \sigma \) the Gaussian estimate of the PSF,
held to max(0.25, 1.25 \( \sigma \)) px for an undersampled PSF. `psfStamps()` makes the step along the segment's
major axis a whole fraction of a pixel: stamps 1/m px apart along x sum to the same light at every sub-pixel phase
of a pixel-integrated kernel, which takes the ripple of a near-horizontal or near-vertical trail to zero. The
only error left is ripple along the streak at the stamp frequency: none for an optics-limited core (diffraction is
band-limited at \( D/\lambda \)), about \(3\times10^{-4}\) of the level under Moffat seeing.

### Roll

The spider, the struts, a mask and the aberrations belong to the tube, and the sensor turns under them. Their
angles in `data/instruments.json` are given for roll 0. `sensor point roll=` (the position angle of image-up)
rotates the camera on the tube, so on the sensor they turn by +roll in kernel angles, the way the sky itself
turns. The roll is part of the build key: `buildAll()` adds it to the vanes, struts and mask and turns the Zernike
cos / sin pairs by m x roll, and the far-wing spikes come from the rebuilt library. A new roll is a new build of
0.2 to 0.6 s, off the frame thread.

A lens's iris turns with the camera body, so its sunstar keeps its angle on the sensor. On an alt-az mount the
tube and the camera turn together against the sky during an exposure: spikes stay fixed on the sensor while the
stars trail around the field centre, which is what a constant kernel draws.

### The PSF on smooth light

Deep-sky rasters ([Deep star catalogue](deep-star-catalogue.md)) are convolved with the PSF before they become
image layers. `PhotoState::psfConvolveImage()` convolves a raster in place, per band, with the whole-pixel kernel
at the centred phase inside the core box (23 x 23 px holding 95 % of the PSF on `sct8`), scaled to sum 1. The
rectangle's edges reflect and its sum is restored to float precision, so boxes packed into one raster do not leak
into each other and the electrons a provider reports are unchanged. The wide wings and spikes are left out; on
smooth light they move about 5 % of it by tens of pixels. A band whose kernel has over 90 % in its central pixel
is left alone. The cost is bounded: the full 2-D kernel while pixels x taps stay under 4e8, the kernel's two
marginals in two passes beyond that (exact for a Gaussian; `psf.smooth.separable_error_of_peak` reports the
difference). `sensor psf smooth=0` shows the model's own sharpness.

### Encircled energy

`PsfModel::encircledEnergy(radiusPx, band, fracX, fracY)` is the fraction of a source's electrons in the pixels
whose centre lies within r px of it, for a source at (fracX, fracY) of its pixel: the number an aperture reads, so
its reciprocal is the aperture correction. `sensor psf ee=3,5,10,24 [phase=fx,fy] [band=i]` returns it, and
`psf.bands[].ee` in `sensor state` and in every dump's sidecar holds the curve for a source at a pixel centre
(r = 1 to 256 px).

| Preset, 2 arcsec seeing | r = 3 px | 5 px | 10 px | 24 px | 64 px |
|---|---|---|---|---|---|
| `sct8` (0.38 arcsec/px) | 0.416 | 0.722 | 0.939 | 0.982 | 0.9933 |
| `newt8` (0.78 arcsec/px) | 0.795 | 0.926 | 0.964 | 0.983 | |

## Focus, masks and settings

`sensor psf` sets the model and its overrides; each one only records a setting, and the kernels follow from the
next build.

| `sensor psf` argument | Effect |
|---|---|
| `model=pupil\|gaussian` | the pupil PSF (default) or the Gaussian comparison model |
| `defocus=<waves>` | defocus in waves RMS at 550 nm |
| `focus_um=<um>` | a focuser offset d, converted to defocus as \( d / (16\sqrt{3}\,N^2\lambda) \) at focal ratio N |
| `mask=none\|bahtinov\|instrument`, `maskrot=`, `period=` | a Bahtinov mask of period focal length / 150, kept between D/40 and D/8, at 20 degrees |
| `vanes=<n>\|instrument`, `vanewidth=`, `vanerot=` | replace the spider (width defaults to D/100) |
| `blades=<n>\|instrument`, `bladerot=` | replace the iris |
| `floor=<sigma>`, `budget=<px taps>` | the tier floor (0.1) and budget (6e8) |
| `far=0\|1`, `wing=0\|1`, `smooth=0\|1` | far wings, the smooth wing layer, the PSF on smooth light (all on) |
| `grid=<N>`, `reset=1` | the FFT grid (1024); back to defaults |
| `ee=<r,..> [phase=] [band=]` | read the encircled energy |

The Photo mode window exposes three of these in its "Optics and seeing" group:

| UI label | `settings.json` key | Default |
|---|---|---|
| Seeing (arcsec) | `photo.seeing_arcsec` | 2.0 |
| Focus offset (um) | `photo.focus_offset_um` | 0 |
| Focusing mask | `photo.mask` | `none` |

The pupil fields of `data/instruments.json` are `spider_vanes`, `vane_width_mm`, `vane_rotation_deg`, `struts`
(`normal_deg`, `offset_mm`, `width_mm`), `mask`, `aberrations`, `iris_blades` and `iris_rotation_deg`:

| Preset | Pupil |
|---|---|
| `landscape`, `widefield` | camera lenses with 9 and 8 straight iris blades (18 and 8 sunstar spikes) |
| `smartscope` | a clear 50 mm aperture |
| `sct8` | 203 mm, obstruction 0.31, no spider |
| `newt8` | 203 mm f/5 Newtonian, obstruction 0.30, four 2 mm vanes at 0 / 90 / 180 / 270 degrees |
| `research1m`, `decam` | four vanes at 45 degrees (12 mm and 40 mm), obstruction 0.40 and 0.33 |
| `rubin` | obstruction 0.612 and four 50 mm struts in two parallel pairs (normals 45 / 135 degrees, offsets of 400 mm either side); the strut width is inferred |

## Measured accuracy

The library against closed forms and against an independent numpy implementation (`tools/photo/psf_reference.py`):

| Check | Measured |
|---|---|
| First Airy null | 1.2216 \( \lambda/D \) (0.15 % off) |
| Encircled energy inside it | 0.8378 |
| Obstruction 0.33 against the Bessel closed form, to the third bright ring | within \(2\times10^{-5}\) of the peak |
| Strehl at 0.05 waves RMS against Marechal | within 0.1 % |
| C++ kernels against numpy, RMS | \(10^{-6}\) to \(3\times10^{-5}\) of the peak (\(6\times10^{-4}\) with a Bahtinov mask) |
| Moffat x Airy FWHM, C++ against numpy | 0.01 % |

The sensor against the library (`tools/harness/sensor_psf_gate.py`, RTX 3070 Ti, Release):

| Check | Measured | Limit |
|---|---|---|
| `sct8` bright star at a pixel centre against `PsfTool render`, largest pixel difference | 6.7e-6 % of peak | 2 % |
| Radial profile to the wide kernel's edge, worst ring | 5.2e-6 % | 20 % |
| FWHM against `PsfResult::fwhmArcsec` (2.225 arcsec) | +0.90 % (the pixel's own width) | 3 % |
| Electrons in the wide box plus the stated 0.599 % beyond it | 0.0000 % off | 0.5 % |
| Centroid, bright and faint star, pixel centre and pixel corner | under 1e-11 px | 0.05 px |
| Trail of 157 px per sub-step, wide tier and core tier, whole frame | -0.0018 % and 0.0000 % | 0.1 % |
| `newt8` spikes against 0 / 90 / 180 / 270 degrees | 0.008 deg | 1 deg |
| `rubin` spikes against 45 / 135 / 225 / 315 degrees | 0.081 deg | 1 deg |
| Tier invariant, one star at a time over V 4 to 21: fraction inside r = 3 / 5 / 10 / 24 px, largest difference between tiers | 0.26 % (`sct8`), 0.44 % (`newt8`) | 0.5 % |
| Frame total against the hand count, worst star | -0.006 % (`sct8`), -0.07 % (`newt8`) | 0.1 % |
| Spikes at roll 30 and 90 against vane angle + roll | 0.04 deg (`newt8`), 0.08 deg (`rubin`) | 1 deg |
| Stamp edge: a core-tier star just under the wide threshold against the whole kernel, at the rim of its box and out to 64 px | 0.023 sigma of the pixel noise | 0.1 sigma |
| Stamp edge: a star 35 times over the threshold forced into the core tier by `budget=0`, mean jump across the box's edge | -0.09 sigma | 0.25 sigma |

The centroid rows prove that the kernel sits on the source at a pixel centre and a pixel corner. They do not test
an asymmetric offset such as (0.3, 0.7), where the bilinear step between the three phases per axis is what is
trusted. The compute accumulation path passes every row with the blend path's numbers.

## Cost

| What | Time |
|---|---|
| `buildPsf()`, 1024 grid, 5 wavelengths | about 0.1 s (0.6 s on a 2048 grid, 1.2 s for a 3 x 3 field set) |
| Kernel build for a mono preset (`sct8`, `rubin`) | 160 to 170 ms |
| Kernel build for `landscape` (three bands plus the iris) | 620 ms |
| Smooth wing, one to five stars (stamped), 4096\(^2\) target | 35 to 63 ms |
| Smooth wing, a star field through the 2048\(^2\) FFT, one band | 0.25 to 0.55 s |
| Smooth wing, `landscape`'s three bands, 3000 x 2000 frame (1024\(^2\) FFT) | 0.31 to 0.46 s |
| PSF on smooth light | 11 ms for a planetary nebula's raster, 0.16 to 0.24 s for a field of larger objects |

On a `landscape` twilight frame with about 20,000 satellite streaks and 0.7 million star instances the pupil PSF
takes 583 to 597 ms against 394 ms for the Gaussian. A deep tracked frame gives every star over the threshold its
wide kernel: an M27 field on `sct8` over 300 s draws 2,771 wide-tier stars, 19 with far wings and none demoted
among 47,000 stars, and its smooth wing costs 0.51 s.

## Known limits

- Beyond the wide kernel the library describes only a halo and straight spikes. A Bahtinov mask's outer
  diffraction orders stop at the wide box (64 px on `sct8`) and continue as plain spikes.
- A core-tier source's wing is at 4-px resolution: its spikes are soft, and beyond the wide box it has the halo's
  shape with the spikes' energy in it. That light is below the floor by the tier test and exact in total.
- A wide-tier star without far wings has its light beyond the 129-px box on the 4-px cells. The join is a ramp
  4 px wide either side, under the floor by the tier test; it shows only in a noise-free dump stretched from the
  sky level. A far wing that the budget skipped leaves the same ramp above the floor.
- The smooth wing lands at the end of the exposure, so a live viewfinder shows core-tier sources without it until
  then.
- An instrument one of whose bands has no wide kernel draws no smooth wing at all. None of the presets is one.
- Far wings of a moving source are point stamps, not an integral: a spike swept sideways is as smooth as its stamp
  spacing.
- The PSF is the on-axis one everywhere, and the lens blur is a Moffat of the seeing's shape.
- A narrowband filter's PSF is built as a 20 % band about the line.

## Tools and gates

- **`PsfTool`** (`cmake --build build --config Release --target PsfTool`) runs the library without the app.
  `PsfTool selftest` runs the library's own checks; `PsfTool render out=<prefix> [key=value ...]` writes a PNG with
  a log stretch, the raw float32 kernel and a JSON description (sizes, energy split, wings, spikes) for any pupil,
  band, seeing and plate scale.
- **`python tools/photo/psf_reference.py`** recomputes the PSF in numpy and compares it with `PsfTool`. It is
  independent in how it gets each number: a binary pupil supersampled 4 x 4 per grid sample, numpy's FFT, and the
  Bessel closed form for the annular aperture. It needs scipy.
- **`python tools/harness/sensor_psf_gate.py`** is the sensor's gate: one launch, then measurements of the raw
  dumps against `PsfTool render` with the same optics (the table above). `--accum compute` runs it on the compute
  path, `--evidence` adds log-stretched crops and a timing comparison, `--run <dir>` measures a finished run again.

## Where in the code

| File | What |
|---|---|
| `src/photo/PupilPsf.h`, `PupilPsf.cpp` | `buildPsf()`, `buildPsfFieldSet()`, `psfDiffractionGrid()`, `psfFindSpikes()`, `psfPupilTransmission()`, the structs |
| `src/photo/PsfFft.h`, `PsfFft.cpp` | `PsfFft2D`, `psfParallelFor()` |
| `src/photo/Instrument.cpp` | `Instrument::psfOptics()`: the instrument table's pupil, the iris as a transmission image |
| `src/simulations/SatelliteSimPhotoPsf.cpp` | `buildAll()`, `assemble()` (`BandKernels`: residual, `k1`, `k2`), `PupilPsfModel`, `uploadPsf()`, `beginPsf()`, `pushPsfInst()`, `endPsfBatch()`, `psfWingFlush()`, `psfConvolveImage()`, `harnessPsf()` |
| `shaders/include/sensor_psf.glsl` | `psfSplat()`, `psfTap()`, `psfFar()`, `psfStamps()`, `psfReach()` |
| `data/instruments.json` | the pupil of each preset |
| `tools/psf_tool/main.cpp`, `tools/photo/psf_reference.py` | the stand-alone tool and the numpy reference |
| `tools/harness/sensor_psf_gate.py` | the sensor gate |
