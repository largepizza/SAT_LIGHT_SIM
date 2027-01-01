# Photo mode: the telescope and camera model

Photo mode simulates a telescope or a camera looking at the simulated sky: an instrument, a sensor, an
exposure, and the picture that comes out, in physical units. This page is the model: units, the instrument
table, the sensor's noise, exposures and tracking, which light reaches a frame and by which route, the
sky's colour, the light meter, how a frame is shown, and the files it writes. How to use it is on
[Photo mode (player guide)](../using/photo-mode.md); how the GPU builds a frame is on
[Photo mode rendering](../rendering/photo-mode.md).

## What photo mode is

The eye view is display-referred: every source passes through a model of the human eye (a point-spread
function tuned for a screen, sky suppression, an exposure mix, a tone map; see
[Seeing a satellite from the ground](visibility.md)). Photo mode is a second, **scene-referred** output
beside it. Its image holds **photoelectrons per pixel per band**, collected by an instrument from
`data/instruments.json` over an exposure.

!!! warning "Invariant"
    Nothing in a photo-mode frame passes through the eye's display path: no eye point-spread function, no
    day or Moon suppression, no look gain on the night sky, no exposure mix, no tone map. Only the last
    step, showing the electrons on a screen or saving a picture, is display-referred.

## Units

### Electrons from a point source

A point source of magnitude \( m \) in band \( b \) gives

\[
\dot N_b = Z_b \, 10^{-0.4 m} \, A_\text{eff} \, \tau \, \mathrm{QE}_b \quad [\mathrm{e^-/s}]
\]

(`Instrument::pointElectronsPerSec()`), with \( Z_b \) the band's magnitude-0 photon flux above the
atmosphere, \( \tau \) the optical throughput (every surface and filter except the sensor),
\( \mathrm{QE}_b \) the electrons per photon reaching the sensor, and the collecting area
\( A_\text{eff} = \tfrac{\pi}{4} D^2 (1 - o^2) \) for an aperture \( D \) with a central obstruction of
\( o \) of the diameter (or \( \tfrac{\pi}{4} D_\text{eff}^2 \) when the table gives
`effective_aperture_mm`). A surface brightness of \( B \) mag/arcsec² gives the same rate with
\( m = B \), times the pixel's solid angle in arcsec² (`skyElectronsPerPxSec()`).

The zero points are \( Z_b = 1.51 \times 10^7 \, F_\nu[\mathrm{Jy}] \, \Delta\lambda/\lambda \) photons
s⁻¹ m⁻², from the Bessell (1979) flux densities:

| Band | \( F_\nu \) (Jy) | \( \Delta\lambda/\lambda \) | \( Z_b \) (photons s⁻¹ m⁻²) | System |
|---|---|---|---|---|
| B | 4260 | 0.22 | \( 1.42 \times 10^{10} \) | Vega |
| V, and G (a colour camera's green) | 3640 | 0.16 | \( 8.79 \times 10^{9} \) | Vega |
| R | 3080 | 0.23 | \( 1.07 \times 10^{10} \) | Vega |
| I | 2550 | 0.19 | \( 7.32 \times 10^{9} \) | Vega |
| g | 3631 | 0.29 | \( 1.59 \times 10^{10} \) | AB |
| r | 3631 | 0.22 | \( 1.21 \times 10^{10} \) | AB |
| L (clear, 400 to 700 nm) | | | \( 3.15 \times 10^{10} \), an estimate from B, V, R | Vega |

The narrowband filters Ha, OIII and SII are 7 nm top-hats: a continuum source goes through 7 nm of the
neighbouring broad bands' zero points, and an emission line through `lineElectronsPerPxSec()` (surface
brightness in Rayleighs; see [Nebula layers](../rendering/nebula-layers.md)). The gates' hand formulas are
built from exactly these numbers: do not mix in a value from another table. **The worked check**: the
8-inch f/10 SCT preset (203.2 mm, 31 % obstruction, \( A_\text{eff} = 0.02931 \) m², 0.3817 arcsec/px,
\( \tau = 0.8 \), QE 0.8, V) collects 16 498 e⁻/s from a V = 10 star and 0.0458 e⁻/px/s from a
21.8 mag/arcsec² sky.

### Colours and satellites

A source carries a V magnitude and a B−V colour. `bandMagFromV()` turns them into a band magnitude:
B = V + (B−V); R = V − 0.58 (B−V); I = V − 1.08 (B−V); g and r by Jester et al. (2005); G and L = V.
Stars use their catalogue colour; a satellite reflects sunlight (B−V 0.65), a planet takes 0.85 and a
comet's head 0.72.

A satellite's light is the reflectance model's flux times atmospheric extinction, the quantity the
[Satellite Light Statistics](visibility.md#satellite-light-statistics) bin, before any eye term:
\( V = 6 - 2.5 \log_{10}(\text{flare} / 0.008) \), with *flare* in the units of
[Satellite photometry](photometry.md#from-intensity-to-the-displays-flare-units) (the "Brightness" setting
included). Electrons follow from the point-source formula.

### The scene unit u

Extended light (air, clouds, ground, sea, city glow, aurora, the Moon's disc) is rendered as linear
radiance in a unit called **u**: 1 u = \( E_\odot / \pi \), a white diffuser under the Sun above the air,
= 1.075 mag/arcsec² (V) ≈ \( 4.0 \times 10^4 \) cd/m². A 22.0 mag/arcsec² sky is
\( 4.27 \times 10^{-9} \) u. The white of u is the Sun's spectrum, so a band's electrons are

\[
\dot N_b = u_b \times \texttt{skyElectronsPerPxSec}(1.075, b) \times f_{\odot,b} \times \cos^3\theta ,
\]

where \( f_{\odot,b} \) is the Sun's colour factor in the band (1 in V; about 1.37 / 0.96 / 0.64 for the
landscape lens's R / G / B) and \( \cos^3\theta \) is the solid angle of a pixel \( \theta \) off the axis
of a flat sensor. The render, the diffuse starlight, the light meter and the limiting magnitude's
background all use this one conversion, which is what keeps them in agreement.

**Daylight.** Every Sun-lit term of the render is in u: the sensor's render takes the air, the clouds,
the fog and dust and the terrain's sky light times ¼ (the sky shader's air is \( 4\pi L / E_\odot \)), and
its ground is Lambertian (albedo × cos). Measured at Tucson at noon in January: zenith 0.042 u
(1670 cd/m²; Kittler's clear sky at a Linke turbidity of 2.5 to 3 gives 0.038 to 0.050 u), opaque cloud
0.51 u, sunlit ground 0.20 u. The eye's night is not in u: with its look gains a moonless zenith reads
about 62 000 times the physical sky, so the scene is rendered with a separate physical gain set.

## Instruments

`data/instruments.json` holds the presets; `src/photo/Instrument.cpp` loads it. A missing or malformed
file leaves the built-in 8-inch SCT only.

| Id | Optics | Sensor | Scale (arcsec/px) | Field | Default mount, sub |
|---|---|---|---|---|---|
| `landscape` | 14 mm f/1.8 lens, iris to f/16 | 6000 × 4000, 6.0 µm, colour, base ISO 100, 14 bit | 88.4 | 104 × 81 deg | fixed, 20 s |
| `widefield` | 135 mm f/2 lens, iris to f/22 | 6248 × 4176, 3.76 µm, colour, 16 bit | 5.74 | 9.9 × 6.7 deg | equatorial, 60 s |
| `smartscope` | 50 mm f/5 smart telescope | 1920 × 1080, 2.9 µm, colour, 12 bit | 2.39 | 1.28 × 0.72 deg | alt-az, 10 s |
| `sct8` | 203.2 mm f/10 SCT, 31 % obstruction | 6248 × 4176, 3.76 µm, mono + V | 0.382 | 0.66 × 0.44 deg | equatorial, 30 s |
| `newt8` | 203.2 mm f/5 Newtonian, 4-vane spider | 6248 × 4176, 3.76 µm, mono + V | 0.776 | 1.35 × 0.90 deg | equatorial, 30 s |
| `research1m` | 1 m f/8 Ritchey-Chrétien, 40 % obstruction | 4096 × 4096, 15 µm, mono + V | 0.387 | 26.4 arcmin | equatorial, 60 s |
| `decam` | Blanco 4 m, f/3.0 at the focal plane (11.77 m) | 30 114 px square bounding box, 15 µm, r | 0.263 | 2.2 deg | equatorial, 90 s |
| `rubin` | 8.36 m, effective aperture 6.49 m, f/1.233 | 63 000 px square bounding box, 10 µm, r | 0.200 | 3.5 deg | alt-az, 30 s |

An entry has an `optics` block (`aperture_mm`, `obstruction` as a fraction of the diameter, `focal_mm`,
`throughput`, `blur_fwhm_um`, `effective_aperture_mm`, the pupil's spider, mask, aberrations and iris,
`f_number_max` for a lens with an iris), a `sensor` block (`width_px`, `height_px`, `pixel_um`, `bands`
with a `qe` each: one for a mono sensor with a filter, R, G, B for a colour sensor; `read_noise_e`,
`dark_e_per_s`, `full_well_e`, `gain_e_per_adu`, `bit_depth`, `bayer`, `base_iso` for a camera body) and a
`mount` block (`type`, `sub_exposure_s`). Its `verified` string says which numbers are the maker's or the
project's and which are representative.

| Control | Model |
|---|---|
| Sensor area | The image holds at most 4096 px on its long side. **Centre crop** (`window`) is a crop at native scale; **Whole sensor** (`binned`) is the whole sensor at the smallest integer binning that fits (the landscape lens: 2 × 2, 3000 × 2000). |
| Aperture | Only a lens with `f_number_max` has an iris. `Instrument::setFNumber()` sets the aperture to focal length / N, so the collecting area, the diffraction, the pupil point-spread function and the FITS `APTDIA` follow. The lens's own blur stays at its wide-open value. Measured: an unclipped sky patch at f/1.8 against f/5.6 differs by 9.62 to 9.72 times, for an expected 9.68. |
| Shutter | 1/32000 s to 86 400 s for every instrument. The sim clock resolves about \( 2.4 \times 10^{-7} \) s, so a very short exposure's real duration differs slightly from the nominal one; the real one is reported and written as `EXPTIME`. |
| ISO | A camera body only (`base_iso`). The gain in e⁻/ADU is divided by ISO / base ISO, so the converter clips at fewer electrons. A representative 0.4 of the base-ISO read noise is taken as arising before the amplifier and stays in electrons; the rest shrinks with the gain. |
| Filter | A mono sensor takes any band of the table (B V R I L g r Ha OIII SII); a colour sensor keeps its filter array. |

## Projection and orientation

The image is a gnomonic (tangent-plane) projection about the boresight: \( x = c_x + f\,\xi \),
\( y = c_y - f\,\eta \), with \( f \) the focal length in pixels. Pixel coordinates are continuous, (0, 0)
at the top-left corner of the top-left pixel, +x right, +y down. With equatorial tracking and roll 0,
north is up and east is left; **roll** is the position angle of the image's up axis, from north through
east. The corresponding FITS pixel is \( (x + 0.5,\ h - y + 0.5) \). A flat sensor's pixel subtends less
sky off-axis: its solid angle falls as \( \cos^3\theta \), 2.0 stops at the corner of the 14 mm frame,
the only falloff modelled.

## Exposures

An exposure of length \( T \) is cut into **sub-steps** (0.5 s by default). Every source's position on the
sensor is computed at each sub-step boundary and its light is swept along the segment between two
boundaries, so a moving source leaves a streak of the right length with the right electrons per pixel.
Stars and planets are placed on the CPU in double precision; satellites come from the GPU orbit code, one
dispatch per boundary. Two drivers run the same sub-steps:

- **At once** (stepped): the whole exposure is computed now, up to 15 sub-steps per rendered frame. Sim
  time does not move; every position is a pure function of its sub-step's time.
- **With the clock** (live): each rendered frame adds the sim time elapsed since the last one; the
  exposure ends when sim time passes its end.

The observer is the one at the exposure's start. Tracking is the sensor's axes as a function of time
(`PhotoState::basisAt()`):

| Mode | Boresight | Image up | What trails |
|---|---|---|---|
| Tripod (`fixed`) | a set azimuth and altitude | the zenith | the stars, at the sidereal rate |
| Alt-az (`altaz`) | holds an RA / Dec | the zenith, so the field rotates | the field turns about its centre |
| Equatorial (`equatorial`) | holds an RA / Dec | celestial north | the landscape |
| Satellite (`sat`) | one roster satellite, from its orbit in double precision | the zenith | stars and landscape |

A **sequence** is \( N \) sub-exposures ("subs") a set gap apart, all at the first sub's pointing. Each
sub becomes a raw frame (next section), is calibrated, registered onto the first sub's sky grid and
stacked. Registration is **computed, not measured**: each sub's mid-exposure pointing gives its axes, and
the sub is resampled bilinearly through the homography of the rotation between the two sets of axes,
times the Jacobian that keeps flux per unit sky. One formula covers an alt-az mount's field rotation and
a tripod's sidereal shift; an equatorial sub, whose corners move less than 0.01 px, is not resampled.
"Align subs on: The sensor" skips registration, which is how a tripod sequence becomes star trails.

### Video: exposures in a row

A video (`SatelliteSimPhotoVideo.cpp`) is a series of exposures at \( T_0 + k\,\Delta \), with the clock held still and set
before each one. The launches' satellites must have settled before the first, or the opening frames would miss some. What does
not change from one exposure to the next is kept: the star field, the nebulae, the city lights and, for trails, the scene
render for 60 s of sim time.

**Trails are stacked without noise.** The stack holds each exposure's noise-free electrons, and the grain of a single
exposure is added after it. The brighter of many noisy values climbs with their number, so a stack of noisy exposures
would turn the sky grey. *Lighten* keeps the maximum, *Add* sums what each exposure has over the darkest value seen at
that pixel. With a trail decay, light above the new exposure falls to 1/50 over the decay time.

**The levels are frozen from the first frame.** Night levels put black at a tenth of the sky, the sky at 0.15 of the
display range and the frame's brightest thousandth at 0.9, with an asinh curve between, and take the sky's colour off as
an offset, so the trails keep their own colour.

**Collisions.** An exposure draws the approaching body as a point with its own photometry, and the flash as light: a
thousandth of the smaller body's kinetic energy over about 0.2 s. The app-view source is display light averaged over
12 moments of the shutter, not photometry.

## The sensor

A finished exposure is noise-free mean electrons. `photo::simulateFrame()` (`src/photo/SensorModel.h`)
turns it into a raw frame in ADU, per pixel and in this order:

\[
\begin{aligned}
\mu &= \max(\text{signal}, 0) + (\text{dark} + \text{hot-pixel rate})\, t \\
e &= \mathrm{Poisson}(\mu) + \mathcal N(0, \sigma_\text{read}) \\
e &= \min(e, \text{full well}) \\
\mathrm{ADU} &= \mathrm{clamp}\big(\mathrm{round}(\text{pedestal} + e / g),\ 0,\ 2^\text{bits} - 1\big)
\end{aligned}
\]

so the variance of an unsaturated pixel is \( \mu + \sigma_\text{read}^2 \) electrons² plus 1/12 ADU² of
quantisation. Poisson sampling is exact below a mean of 1000 and Gaussian above.

- **Parameters** come from the instrument; the pedestal is
  \( \max(2^\text{bits}/128,\ 10\,\sigma_\text{read} \text{ in ADU}) \) and the bit depth is capped at 16.
  A binned pixel is bin × bin native pixels summed off the chip: dark current and full well × bin², read
  noise × bin, gain × bin² (so the sum keeps the converter's range).
- **Mosaic**: a colour sensor at bin 1 is an RGGB Bayer mosaic (one plane, R at the top-left pixel);
  binned, it is three full planes. A mosaic is demosaiced bilinearly during calibration.
- **Hot pixels** are a switch, off by default: 0.02 % of the pixels with a mean extra dark current of
  20 e⁻/s, at places set by a hash of the instrument's id, the same in every frame.
- **Determinism**: every row draws from its own xoshiro256** stream keyed by (seed, sub index, plane,
  row). A frame is identical for any thread count, and sub \( k \) can be made without the subs before it.

The **raw clip level**, used by the display and the meter, is in calibrated electrons

\[
E_\text{clip} = \big(\min(2^\text{bits} - 1,\ \text{pedestal} + \text{full well}/g) - \text{pedestal}\big)\, g - \text{dark} \cdot t ,
\]

377 100 e⁻ for the landscape body binned 2 × 2 at ISO 100. **Calibration** is
\( (\mathrm{ADU} - \text{pedestal})\, g - \text{dark} \cdot t \), from the known pedestal and mean dark
(there are no dark, flat or bias frames). Subs are then combined (`src/photo/Stack.h`):

- **Mean**: the plain average. Satellite streaks stay in the stack, diluted by \( 1/N \).
- **Sigma clip** (the default, \( \kappa = 3 \)): the first pass uses the median and 1.4826 × MAD, because
  two streaks in twenty frames inflate a standard deviation enough to hide themselves; later passes use
  the survivors' mean and standard deviation and re-test every sample.
- **Live**: a running Welford stack that keeps four images and no subs, as a smart telescope does. Its
  \( \kappa \) is scaled to the Student-t quantile for the samples seen so far.

The **rejected-light map** is the sum, over the samples the clip threw out, of (sample − stacked value):
the light the satellites cost the stack, in electrons summed over subs. For the batch clip
\( \sum_\text{subs} = N \cdot \text{stack} + \text{rejected} \) holds per pixel. The map is not zero-mean
on clean sky (Poisson skew), so integrate it over a footprint or subtract the level beside a streak.

## Which light reaches a frame

With everything on (the defaults), a frame's light is the sum of these, each counted once:

| Light | Route | Counted once because |
|---|---|---|
| Stars brighter than the exposure's cut | point sources from the Gaia star tiles (real to G 12, statistical fill to G 21); see [Deep star catalogue](../rendering/deep-star-catalogue.md) | drawn as points and left out of the diffuse starlight |
| Starlight under the cut, the tail past G 21, diffuse galactic light | Gaia's count table, added to the scene's sky | the same limit and cut as the star list, bin by bin |
| Planets, comet heads, test sources | point sources | |
| Satellites | swept streaks from the GPU orbit pass | physical flare, never the eye's point path |
| Galaxies, clusters, planetary nebulae | deep-sky rasters and resolved stars | globulars' own stars are out of the count table |
| Emission nebulae, diffuse H-alpha | [nebula layers](../rendering/nebula-layers.md) in Rayleighs | not in the star counts |
| Natural sky, city skyglow, Moon scatter, twilight | the scene render: the sky-brightness model's terms, added for sky rays behind the clouds; twilight is the render's own scattering | the flat model background is not drawn when the scene is in, and the model's twilight ramp is off in the render |
| Clouds, terrain, sea, city light on the ground, aurora, Moon-lit surfaces, the Moon's and the Sun's discs | the scene render | |
| Reflect-Orbital beams | the scene render's beam light volume | the model's beam term is dropped while a site is in the volume |
| Zodiacal light, gegenschein | the scene render | less the ecliptic pole's level, which the natural sky holds |
| Far city lights | point sources on the eye's sprite lattice | the ground hands its glitter to the points |

### Point sources

Every point passes the same tests (`SourceBatch::addPoint()`): inside the field, above the geometric
horizon at the observer's height, times [atmospheric extinction](visibility.md#atmospheric-extinction)
(the satellites' model, the same factor in every band), times what the rendered scene lets through in that
direction. There is no refraction and no aberration; planets are points.

Each point is spread by the instrument's point-spread function, built from the pupil (aperture,
obstruction, spider, iris, seeing, lens blur): see
[Telescope point-spread function](../rendering/telescope-psf.md). A splat integrates the profile over each
pixel's square.

**The limiting magnitude.** A star is skipped when its electrons over the exposure are under 0.1 of the
1-sigma noise (sky, dark current, read noise) inside its own footprint; the list is cut at the brightest
of that limit, the end of the catalogue (G 21) and a cap of 2 000 000 stars. The reported 5-sigma limit
uses the pupil point-spread function's noise-equivalent area (116.5 px on the SCT at 2 arcsec seeing).
With the scene in the exposure the skip rule takes the lowest tenth of the background the render holds
over the field, and the reported limit its median.

### The sky background and the rendered scene

The sky-brightness model is the one the eye view's stars are gated by (`starSkyLum()`; see
[Sky brightness](visibility.md#sky-brightness)): the natural sky at 22.0 mag/arcsec², the city dome,
twilight, the Moon's scatter and the beams.

- **With the scene in the exposure** (the default), an exposure first renders the scene at the sensor's
  pointing and field as linear radiance in u and adds it to the electron image (the mechanism is on
  [Photo mode rendering](../rendering/photo-mode.md)). The model's natural, city and Moon terms are inside
  that render, added as emission behind the clouds' transmittance, and twilight is the render's own
  scatter. The flat background is not drawn, so the sky is counted once.
- **Without the scene** (the scene switched off, a set sky brightness, or a render that cannot start, as
  on the Potato tier), the model is drawn as a flat background: evaluated on a
  33 × 21 grid over the image at mid-batch, times the pixel's \( \cos^3\theta \), with nothing in front
  of the sources. Switching "Sky background" off removes both.

**The tracking rule.** The ground's part (air, clouds, terrain, sea, city light, aurora, the model
background) is tied to the observer's frame; the sky's part (diffuse starlight, zodiacal light) to the
inertial frame. One render holds both while the two drift apart by less than 24 px at the image centre
over the exposure; past that, a second render without the sky's part separates them, and each part is
added along its own drift: a landscape under equatorial tracking smears and a tripod's Milky Way drifts.

**Occlusion.** Stars, planets, satellites and galaxies behind the render's terrain or sea land no light,
and those behind cloud are dimmed by its transmittance. A clear sky is not quite clear: the cloud
renderer's fog and dust layer is modelled extinction (a transmittance of 0.99 from Mauna Kea, 0.92 to 0.95
over Phoenix), so every point source is 1 to 8 % down with the scene in. The model background is not
darkened by it.

### The Milky Way's starlight

The diffuse Milky Way in a frame is **Gaia's integrated starlight less the stars this exposure draws one
by one**. Both sides come from one table, Gaia's counts per HEALPix tile per half magnitude (G 8 to 21,
`assets/stars/deep/star_counts.bin`), so the sum of resolved and unresolved light does not depend on where
an instrument's limit falls. Per tile and band it is:

- the count in each half-magnitude bin × a star's electrons × the share of the bin's light fainter than
  the limit (with the fill's own slope inside the bin);
- plus the **tail** past G 21, a geometric series from the G 18 bin at the counts' own ratio;
- plus the **diffuse galactic light**, starlight scattered by dust: 0.20 of the direction's integrated
  starlight (the low end of the 20 to 30 % Leinert et al. 1998 give for low latitudes);
- less the galactic poles' share of the last two (3.7 S10, 26.4 mag/arcsec²), because the natural sky
  constant is a sky measured between the stars of deep images at high latitude and already holds them.

Each bin's band light is the mean over the bin's colour scatter (7-point Gauss-Hermite over the table's
BP−RP sigma). So computed, the table's light matches the real G < 12 stars within 0.5 % in V, R, G and B
over the 4048 tiles of \( 15 < |b| < 20 \). The field is continuous across tile borders, is multiplied by
the air's extinction and is added at the render's sky directions, behind terrain and clouds. It knows
nothing below a tile (0.9 deg): a narrower dark lane is not in it. The eye's Milky Way panorama is left
out of the render: it is a stretched photograph of all the Galaxy's light, so under stars drawn to G 21
it would count every star twice.

Measured totals (drawn stars + diffuse): 42.5 S10(V)/deg² (23.7 mag/arcsec²) at the north galactic pole
on the SCT and 506 S10 (21.0) at \( l = 67, b = 0 \); the diffuse share runs from 2 % to 39 %.

**The zodiacal light** and the gegenschein follow Leinert et al. (1998) in S10 units
(1 S10 = \( 2.08 \times 10^{-11} \) u): 259 × (90 / elongation)^2.23 in the ecliptic inside 90 deg, falling
with ecliptic latitude, **minus the ecliptic pole's 77 S10**, which the natural sky already holds.

### City lights as points

The scene render holds a city's light as ground radiance, which at the horizon is far under a render
pixel. A frame therefore draws the far city lights as **point sources**, on the lattice the eye draws as
point sprites (see [Cities](../rendering/cities.md)): the same cells, occupancy and hand-off distance.
Each light carries its cell's share of the night map's light as an isotropic lamp:

\[
\text{flux (u sr)} = \frac{\text{map light} \times \text{cell area} \times 1.25 \times 10^{-5}}{r^2}
\, e^{-\text{air path}/40\,\mathrm{km}} \times \text{night} \times \text{height fade} \times \text{terrain visibility} \times T_{\text{cloud}},
\]

where a night-map value of 1.0 is 0.5 cd/m² seen from above, *night* fades the lamps in through twilight
and *height fade* is the eye's fade of the sprites with the observer's height. \( T_{\text{cloud}} \) is the
transmittance of the cloud and fog in front of the light (see [Photo mode: the GPU side](../rendering/photo-mode.md));
a light under 2 % is not drawn. The colour is one lamp
(sodium, warm LED, cool LED, metal halide) drawn from the place's lamp mix and seen directly, without the
air's scatter. While the render runs for such an exposure the ground keeps none of its glitter where the
points take over, so no light is counted twice. An isotropic lamp does not fall with the cosine as a
Lambertian surface does: toward the horizon the points carry more than the ground's radiance did.

## The sky's colour

The sky-brightness model gives V levels only. Each of its terms has its own spectrum
(`src/photo/SkySpectrum.cpp`) and reaches a band through the band's response curve as a factor
\( f_{\text{term},b} = 10^{-0.4\,(m_b - m_V)} \), each magnitude against the band's own zero-colour
reference (Vega for the Vega bands, a flat \( f_\nu \) for g and r), integrated on a 1 nm grid from 300 to
1100 nm. V's factor is exactly 1, so the V levels are untouched. A band's sky is the total plus
\( \sum (f_{\text{term},b} - 1) \times \text{term} \).

| Term | Spectrum |
|---|---|
| Natural | zodiacal light and starlight as a solar spectrum (about half of the B and V sky), the airglow continuum, and the airglow lines at their Noll et al. (2012) mean intensities: [OI] 557.7 nm 190 R, Na D 43 R, [OI] 630.0 + 636.4 nm 190 R, O₂ 864.5 nm 320 R, the OH bands |
| City | the place's lamp mix (high-pressure sodium, 4000 K and 5000 K LEDs, metal halide) scattered by the air: half Rayleigh (\( \lambda^{-4} \)), half aerosol (\( \lambda^{-1.3} \)) |
| Twilight | sunlight Rayleigh-scattered after a grazing path through the ozone layer's Chappuis band |
| Moon, beams | the Sun reddened by the lunar albedo (B−V 0.92) for the Moon, the Sun itself for the beams, scattered as the city's light |

The natural sky's colours come out at B−V 0.79, V−R 0.80, V−I 1.83, against Patat (2003) at Paranal
(1.03, 0.74, 1.90) and Benn & Ellison (1998) at La Palma (0.80, 0.90, 1.90). On a daylight-balanced colour
sensor the natural sky is warm, R : G : B = 1.35 : 1 : 0.80 (red airglow and OH); twilight is blue, an
all-sodium city orange, and an LED-lit city's skyglow close to neutral.

The scene render carries the same colours, as each term's factor over the Sun's. The diffuse Milky Way at
\( b = 18 \) has B−V about 0.80 and shows mildly warm (R : G : B about 1.14 : 1 : 0.72). A set sky
brightness (`sensor set sky=<mag>`) is a zero-colour sky: the same magnitude in every band.

## Twilight

Twilight in a frame is the render's own single and multiple scattering, not a fitted ramp. The sensor's
render marches the air in fine steps (at least 64 per 100 km) in the frames that are read back: at the
eye's coarser step a twilight sky, whose in-scatter changes about tenfold over one step's height, shows
contour rings of constant elevation once a frame is stretched.

The rendered zenith of a moonless dark site (Mauna Kea) plus the natural 22.0, against the measured
twilight of Patat, Ugolnikov & Postylyakov (2006) put on the same natural sky, in V mag/arcsec²:

| Sun elevation | −6 deg | −9 deg | −12 deg | −15 deg |
|---|---|---|---|---|
| Rendered | 13.57 | 17.28 | 19.80 | 21.60 |
| Measured | 13.30 | 17.00 | 19.73 | 21.62 |

The stars' sky model's twilight ramp is fitted to this render ([Atmosphere and sky](../rendering/atmosphere-and-sky.md)),
so frames with and without the scene agree at the zenith within the gate's 0.2 mag.

## The light meter

Two meters share one target rule and one unit: electrons per pixel per second, before noise.

### The exposure meter

A reading (`satphoto::meter()`, `SatelliteSimPhotoMeter.cpp`) is a short scene render of the target's
field, sampled by direction on a grid of target pixels (96 along the long side) with the exposure's own
conversion from u to electrons. Sharing the render and the conversion, the meter and the frame cannot
disagree about the scene: the frame the meter recommended reads +0.009 EV against the prediction at a
twilight city, +0.005 EV at a dark site and −0.018 EV in daylight.

- **Metered**: everything the scene render holds, with the Milky Way as *all* of its starlight smoothed
  over the count table's tiles. **Not metered**: stars, planets, satellites and the far city lights as
  points. A star does not move a camera's meter; the integrated starlight does.
- **Reductions**: average (the frame's mean), centre-weighted (0.75 × the middle half-width by
  half-height + 0.25 × the frame) or highlights (the 99th percentile of each pixel's brightest band).

**The target.** A camera body puts mid-grey at \( 10/78 = 12.8\ \% \) of the raw clip level: the
saturation-based speed of ISO 12232 with a reflected-light meter's \( K = 12.5 \), which leaves 2.96 EV of
highlight headroom. Highlights mode puts the 99th percentile at 80 % of the clip. An astronomy camera has
no ISO: its target is a sky-limited sub, sky electrons = 10 × read noise², unless the highlights pass
80 % first. The EV offset is \( \log_2(\text{level} / \text{target}) \); exposure compensation (thirds of
a stop, −3 to +3) moves the target.

**The program line** for a camera body. *Dark side*, wide open: base ISO and a longer shutter, up to
500 / focal length (mm) seconds on a tripod (at most 30 s) or 30 s when tracked; then ISO in thirds to
6400; then a longer shutter to 30 s (tripod) or 300 s (tracked). *Bright side*, a lens with an iris: wide
open down to 1/500 s; then stop down to f/8, where the diffraction core is still under the lens's own
blur; then the shutter to 1/8000 s; then the stop to its smallest; then the shutter to 1/32000 s. Average
mode guards the highlights: when mid-grey would clip more than 1 % of the frame, the target comes down
until the brightest 1 % sits at 98 % of the clip.

A reading takes 0.35 to 0.7 s, so it is made on request (the meter button, or the shutter with auto
exposure on); changing the stop, the shutter or the ISO afterwards moves the needle without a new one.

**The specular guard.** A metered point brighter than 8 u (three stops over a white card in full
sunlight; no diffuse surface reaches it) is a light source or its mirror image: the Sun's disc, the core of
its flare, its glitter on the sea. It counts as 8 u while such points cover under 2 % of the frame, fading
to no guard at 4 % (the Sun filling a telescope is metered as it is). Without the guard a reading would
depend on whether one grid point happens to land on the disc.

### Live View's meter

Live View meters continuously from its own picture: 768 sample points (a 32 × 24 grid, each point one
small tap of its cell). Two rules keep sparse samples honest:

- **It reads the scene only.** Stars, planets, comet heads and satellites are drawn over the picture after
  the meter has read it, so a bright point that happens to sit on a sample cannot move the reading. With
  84 reflector mirrors in the frame Live View reads within 0.06 EV of the exposure meter at each of eight
  pointings 0.4 deg apart.
- **A specular sample is left out of the average**, not counted at the cap. One sample at the cap is
  1/768 of the frame, enough to step the reading by 0.3 EV as the camera pans. A sample's weight falls
  from 1 at half the cap (4 u) to 0 at the cap; samples within 0.75 cells of the Sun's centre are out
  entirely, fading back in by 1.5 cells. A sample left out stands at the mean of the others in every
  reduction. The 2 to 4 % rule above still releases the guard.

### With a solar filter

A filter says that the Sun is the subject, so the meter then exposes the brightest part of the render, the centre of the
disc, at the highlight target, and the specular guard is off.

## Showing a frame

The electrons are linear and unbounded; a screen is neither. Three renderings (`photo.display`) share one
axis, \( x \) = daylight-balanced electrons / the raw clip level (0 = no light, 1 = the sensor clips):

- **As shot** (`camera`): the body's own JPEG. Black = 0 e⁻ above the pedestal, white = the clip level at
  the ISO in use, each band's white set by the daylight balance, then the sRGB display transfer, with no
  stretch: twice the exposure or twice the ISO is twice the linear signal (measured 2.00 ± 0.5 %). It is
  the default for a camera body (an instrument with `base_iso`).
- **Auto**: an asinh stretch, \( \operatorname{asinh}(\beta v) / \operatorname{asinh}(\beta) \) of
  \( v = (e - \text{black}) / (\text{white} - \text{black}) \) per band, \( \beta = 50 \) by default. It
  is the default for the astronomy cameras. Its white never lies above the clip level, so a clipped
  highlight is white.
- **Manual**: black, white and a midtone gamma on the same axis, starting from whatever was shown.

**Auto levels.** Black is each band's median (the sky); white is black + the larger of 4 × (99.9th
percentile − black) and 200 × √black, a photon-noise scale, so one saturated glint does not set the white
point and an empty frame is not stretched into its rounding. The camera's own images (a raw sub, the
stack, the rejected-light map) take the larger of 4 × (99.9th percentile − black) and 20 robust sigma.

- **A gradient frame.** When the background varies by more than 10 × its shot noise
  (median − 1st percentile > 10 √median: twilight, a lit horizon, a wide lens's falloff), black is the
  frame's darkest percent, so the darker half of a twilight sky and its streaks do not sit below black.
- **The sky keeps its colour.** For a colour sensor, white balance is daylight (the Sun's colour shows
  white), black is one common fraction of every band's median, and the span is one span in balanced units.
  Subtracting each band's own sky would show every sky grey.
- **Two options, both off by default.** *Linked* uses one asinh factor for the three bands (Lupton et al.
  2004); *Neutral* puts each band's black at its own background.
- **A set stretch** (auto stretch off) belongs to the setup it was made for (instrument, sensor area,
  binning, exposure time, aperture): a finished exposure on another setup seeds the levels from its own
  sky; levels set by hand stay while the setup does.

**Highlights.** A colour pixel whose largest band reaches the raw clip level is shown neutral at the
brightest band's white-balanced clip level, ramping in from 90 % of it, as a raw converter clips (without
it a sky in which only green clips shows green). The linear electrons and the FITS files are untouched.
The histogram has 256 bins on \( h = \operatorname{asinh}(1000\,x) / \operatorname{asinh}(1000) \); a
saved PNG or JPG is the frame as shown, at the frame's full resolution.

## Target lookup

The Target row searches by name and points the instrument (`SatelliteSimPhotoTargets.cpp`). The index
holds the 3358 objects of `data/dso_catalog.json`, the nebula fields whose names no catalogue object
carries, and the stars with a proper name; each search adds the bodies that move, at the sim's time: the
planets, the Moon (topocentric), the Sun and the comets in view. It is built by the first search, never
at start-up. Keys ignore case, spaces and catalogue zeros ("M 31" = "m31" = "ngc 224" = "andromeda"); an
exact name ranks over the beginning of a name, which ranks over the inside of one, brighter first, at
most 8 hits. A go-to points in the tracking's own frame (a tripod gets azimuth and altitude, a tracking
mount RA / Dec), locks the frame and turns the eye's view to the target; a target at or below the horizon
is listed but not pointed at. **Point at selected** aims at the body selected in the sky the same way.

The Moon's magnitude in the list is the selection panel's, from `moonApparentMagnitude()`: Allen's phase
law, \( m = -12.73 + 0.026\,\alpha + 4 \times 10^{-9} \alpha^4 + 5 \log_{10}(d / 384\,400\ \mathrm{km}) \)
for a phase angle \( \alpha \) in degrees and a distance \( d \). A 7 % crescent (\( \alpha = 149 \) deg)
reads −6.9.

## Files: FITS, WCS and the truth sidecar

"Export FITS" writes a folder under `<user data>/exports/photo/`, named by the sim's UTC stamp of the
first sub:

| File | Content |
|---|---|
| `sub_NNNN.fits` | one raw sub: 16-bit unsigned ADU (`BZERO` 32768); `BAYERPAT` for a mosaic |
| `stack_sigclip.fits`, `stack_mean.fits` or `stack_live.fits` | the stack, 32-bit float electrons (three planes for colour) |
| `rejected.fits` | the rejected-light map, 32-bit float electrons |
| `truth.json` | what was drawn into each sub |

The writer (`src/photo/FitsWriter.h`) writes rows bottom-up so the picture opens the right way up, and
never adds a wall-clock card: the same inputs give the same bytes. `DATE-OBS` is the UTC start of the
exposure on the sim's clock and `DATE-AVG` its middle. The WCS is a gnomonic (TAN) projection with a CD
matrix **for the pointing at mid-exposure** (`src/photo/Wcs.h`); `LONPOLE = 180` is always written, so a
boresight exactly on a celestial pole reads the same in wcslib and astropy. The instrument, site and
sensor cards follow (`EXPTIME`, `GAIN`, `RDNOISE`, `DARKCUR`, `FULLWELL`, `PEDESTAL`, `INSTRUME`,
`FOCALLEN`, `APTDIA`, `FILTER`, `SITELAT`, `SITELONG`, `POSANGLE`, `TRACKING`, `SEEING`, `SEED`, and `SOLARND` for the solar filter's density; a stack
adds `NCOMBINE`, `COMBINE`, `KAPPA`, `ALIGN`), then cards for the light the frame holds, its background
and its limit (`LSCENE`, `LMILKYWY`, `LSTARS`, `LSTARCUT`, `LSATS` and their kin, `SKYFROM`, `SKYLEVn` in
e⁻/px/s, `MAGLIMn`).

**The truth sidecar** (`truth.json`, format `satlightsim-photo-truth-1`) lists, per sub, every satellite
streak (its endpoints in FITS pixels and in RA / Dec, mean magnitude, angular rate, electrons collected,
roster id, constellation) and every drawn star and planet above a magnitude limit, in FITS pixels of the
written file (1-based, the centre of the bottom-left pixel is (1, 1)). It exists to score streak
detectors and astrometry against known answers.

## Gates and measured accuracy

Each gate launches the app once with a pinned script and compares what it measures in the dumped or
exported files with hand formulas or an independent tool; none shares code with the app.

| Gate | Checks | Measured |
|---|---|---|
| `tools/harness/sensor_gate.py` | star and sky electrons, trails, streaks, sky colour | a V = 10 star and a set sky within 0.002 % of the hand formulas; a 10 s tripod trail within 0.008 px of 15.041 arcsec/s × cos(dec); a satellite streak's electrons within 0.0004 % of flux × time and its length within 0.32 px; the dark zenith's colours within 0.0001 mag of `tools/harness/sky_spectra.py` |
| `tools/harness/sensor_export_gate.py` | FITS, WCS, noise, stacking (astropy) | star centroids against astropy's reading of the WCS 0.012 px RMS on the SCT (equatorial, and alt-az with roll), 0.18 px on the 14 mm lens's Bayer mosaic; a raw patch's variance 2.4918 e⁻² against the model's 2.490; a 20-sub stack crossed by a V 1.1 satellite: the clip leaves 1.2 σ where the mean keeps 79, and the rejected-light map holds 99.8 % of the streak's electrons; the truth list's streak line within 0.26 px |
| `tools/harness/sensor_scene_gate.py` | the scene render against the sky model and measured twilight | rendered zenith within 0.2 mag of the model at a dark site, under a full Moon, at Sun −12 deg and in Phoenix; the twilight table above; through an exposure, a dark-site zenith of 46.8 e⁻/px against the model's 45.6; a star behind terrain 0 electrons |
| `tools/harness/sensor_light_gate.py` | the starlight account, the limit | drawn + diffuse starlight against the count table within 1 % (one 0.19 deg² field +9.8 %, the fill's single Poisson draw); test stars at the reported 5-sigma limit read a matched-filter S/N of 4.2 in the exported FITS (0.18 mag optimistic: the dust layer and the sub-pixel phase) |
| `PhotoTool selftest`, `tools/photo/check_photo_tool.py` | the sensor library without the app | WCS against astropy within \( 1.3 \times 10^{-9} \) px at 0.2 arcsec/px, poles included; flat fields of 2.1 Mpx match variance = signal + dark·t + read² within 1.5 σ at 2.5, 200 and 20 000 e⁻ |

The star lists and the point-spread function have gates of their own, on
[Deep star catalogue](../rendering/deep-star-catalogue.md) and
[Telescope point-spread function](../rendering/telescope-psf.md). The satellite rows of `sensor_gate.py`
take their expected electrons from the magnitude the sensor pass itself reported: they check the
conversion and the streak's conservation; the reflectance model is the job of the
[accuracy validation](../accuracy/validation.md).

## Limits of the model

- The scene is one instant per exposure, rendered at the window's resolution (2 to 5 image pixels per
  render pixel on the wide presets) and enlarged bilinearly; a ridge line is the render's edge enlarged.
- Occlusion is all-or-nothing per source at the render's pixel: a point-spread function's wings are not
  cut by a ridge, and a galaxy is dimmed whole by its centre's value.
- Extinction is grey (a low star is dimmed, not reddened); there is no refraction or aberration for
  sources, no lens distortion and no mechanical vignetting.
- The sensor has no blooming or charge spill (a pixel clamps at its full well), and there are no
  calibration frames, cosmic rays, amplifier glow, banding or non-linearity; the stack does not reject
  hot pixels.
- Veiling glare, diffraction arms and ghosts are modelled for the Sun only, as the instrument's flare.
- Live View's 768 samples cannot follow light that sits in thin features (the Earth's limb, the glitter
  path under the Sun): its reading moves by about 0.1 EV as the camera pans across such a scene.
- The limit's background does not include the nebula layers, so a narrowband frame on an H II region
  overstates its depth.

## Settings

The Photo mode window saves its state in the `photo` block of `settings.json`. Only the keys present are
applied, so a partial block loads.

| UI label | `settings.json` key | Default |
|---|---|---|
| Instrument | `photo.instrument` | `landscape` |
| Sensor area | `photo.mode` | `binned` (Whole sensor) |
| Tracking | `photo.tracking` | `fixed` (Tripod) |
| Az / Alt, RA / Dec, Roll | `photo.pointing` | where the eye looks, roll 0 |
| Lock frame, Target | `photo.frame_locked`, `photo.target` | false (the camera follows the view), none |
| Exposure (s), f-number, ISO | `photo.exposure_s`, `photo.f_number`, `photo.iso` | the instrument's `sub_exposure_s`, wide open, 100 |
| One / Sequence, Subs, Gap (s) | `photo.sequence`, `photo.subs`, `photo.gap_s` | false, 10, 0 |
| Shutter: At once / With the clock, Show the stack as it builds | `photo.live`, `photo.live_stack` | false (At once), false |
| Metering, Compensation (EV), A (auto exposure), Live | `photo.metering`, `photo.ev_comp`, `photo.auto_exposure`, `photo.live_view` | `average`, 0, true, false |
| Seeing (arcsec), Focus offset (um), Focusing mask, Filter | `photo.seeing_arcsec`, `photo.focus_offset_um`, `photo.mask`, `photo.filter` | 2, 0, `none`, as built |
| Shot noise, Read noise, Hot pixels | `photo.shot_noise`, `photo.read_noise`, `photo.hot_pixels` | true, true, false |
| Combine, Clip threshold (sigma), Align subs on, Save each sub as it is taken | `photo.combine`, `photo.kappa`, `photo.align`, `photo.save_subs` | `sigclip`, 3, `sky`, false |
| As shot / Auto / Manual | `photo.display` | the instrument's (As shot for a camera body, Auto otherwise) |
| Auto stretch, Black / white (e-), Stretch strength | `photo.stretch_auto`, `photo.black` / `photo.white`, `photo.beta` | true, from the frame, 50 |
| (no control: linked and neutral stretch) | `photo.stretch_linked`, `photo.stretch_neutral` | false |
| Stars, Planets, Satellites, Sky background, Atmospheric extinction | `photo.stars`, `photo.planets`, `photo.satellites`, `photo.sky`, `photo.extinction` | true |
| Deep stars (Gaia), Faint-star fill, Galaxies and clusters, Nebulae, Diffuse H-alpha | `photo.deep_stars`, `photo.faint_fill`, `photo.deep_sky_objects`, `photo.nebulae`, `photo.h_alpha_underlay` | true |
| Landscape and sky scene, Milky Way glow, Zodiacal light, Hide sources behind terrain and cloud | `photo.scene`, `photo.scene_milky_way`, `photo.scene_zodiacal`, `photo.scene_occlude` | true |

Harness-only switches of `sensor set` (not saved): the sub-step length (`substep=`), the far city lights
as points (`city=`), the Milky Way's source (`scenemw=`), the two-render split (`scenesplit=`) and the
Sun's flare (`sunflare=`).

## Where in the code

| File | What |
|---|---|
| `data/instruments.json`, `src/photo/Instrument.h/.cpp` | the instrument table; band table and zero points, `pointElectronsPerSec()`, `skyElectronsPerPxSec()`, `lineElectronsPerPxSec()`, `bandMagFromV()`, `setFNumber()`, `setFilter()`, `psfSigmaPx()` |
| `src/photo/SensorModel.h/.cpp`, `Stack.h/.cpp`, `FitsWriter.h/.cpp`, `Wcs.h/.cpp` | `simulateFrame()`, `hotPixelRate()`; `stackMean()`, `stackSigmaClip()`, `LiveStack`; the FITS writer, `TruthSidecar`; the TAN projection |
| `src/photo/SkySpectrum.h/.cpp` | `skyBandFactor()`, `solarBandFactor()`, `lampMixAt()`, `cityLampRgb()`, `daylightBalance()`, `colourLevels()` |
| `src/simulations/SatelliteSimPhoto.h/.cpp` | `PhotoState`: target size, `basisAt()`, `pixelOf()`, the exposure drivers, `autoLevels()`, `liveLevels()` |
| `src/simulations/SatelliteSimPhotoSources.cpp` | the point-source providers, `addBatch()`, the flat sky grid, `starSkySplit()`, `skyLumBands()` |
| `src/simulations/SatelliteSimPhotoSceneHook.cpp` | the scene in an exposure: the tracking rule, `sceneTransmit()`, the conversion from u |
| `src/simulations/SatelliteSimPhotoSky.cpp`, `SatelliteSimPhotoStarlight.cpp`, `SatelliteSimPhotoCity.cpp` | the star list, the limiting magnitude, deep-sky objects; the diffuse starlight, its account and the light cards; city lights as points |
| `src/simulations/SatelliteSimPhotoMeter.h/.cpp`, `SatelliteSimPhotoLive.cpp` | `satphoto::meter()`, the targets, the program line, `meterSpecularGuard()`; Live View's meter (`livePoll()`) |
| `src/simulations/SatelliteSimPhotoExport.h/.cpp` | `satphoto::camera()`: the raw frame, calibration, registration, stacks, `displayResolve()`, `clipLevelFor()`, the histogram, export |
| `src/simulations/SatelliteSimPhotoWindow.cpp`, `SatelliteSimPhotoTargets.cpp`, `SatelliteSimMoonBases.cpp` | the window and the `photo` settings block (`PhotoWin::prefs()`, `applyPrefs()`); the target lookup and go-to; `moonApparentMagnitude()` |
| `tools/harness/sensor_gate.py`, `sensor_export_gate.py`, `sensor_scene_gate.py`, `sensor_light_gate.py` | the gates |
| `tools/photo_tool/`, `tools/photo/` | `PhotoTool` and the offline checks (`check_photo_tool.py`, `mw_light_check.py`) |
