# Nebula emission layers

Photo mode draws the bright emission nebulae from calibrated images, not from a model. This page covers the
image layers in `assets/dso/nebulae/` (26 fields in up to three emission lines over one all-sky H-alpha map),
how a line's surface brightness becomes electrons in each sensor band, how the layers are composited and
faded into their surroundings, how an exposure puts them on the sensor target, the builder that makes them,
and what the data can and cannot claim.

The telescope and camera model is on [Photo mode: the telescope and camera model](../simulation/photo-mode.md),
the sensor target and its image-add pass on [Photo mode: the GPU side](photo-mode.md), the stars and the
parametric deep-sky objects on [Deep star catalogue](deep-star-catalogue.md), and the window on
[Photo mode](../using/photo-mode.md).

## Concept

A nebula layer is **linear physical surface brightness in Rayleighs**, one image per emission line, on a
tangent-plane grid with a known centre and scale. It is not a picture: nothing in it is stretched or coloured.
A frame's colour comes from which line reaches which band of the instrument, so the same layer is red and teal
on a colour camera, nearly dark through a V filter where it has no [OIII], and whole through a narrowband
filter.

Three lines are carried: H-alpha (656.28 nm), [OIII] 5007 (500.68 nm) and [SII] 6716 + 6731 (672.4 nm).

\[
1\ \mathrm{R} = \frac{10^{10}}{4\pi}\ \mathrm{photons\ m^{-2}\,s^{-1}\,sr^{-1}}
             = 0.018704\ \mathrm{photons\ s^{-1}\,m^{-2}\,arcsec^{-2}}
\]

at any wavelength (`photo::kRayleighPhotons`).

The layers sit on an **underlay**: an all-sky H-alpha map at 6 arcmin, the same map every layer's H-alpha
scale is fitted to. A layer's edge fades into the underlay, so the sky between the bright nebulae carries its
faint hydrogen glow and a layer does not end in a rectangle.

```mermaid
flowchart LR
  SRC[Survey cutouts<br/>NSNS, SHASSA, Finkbeiner] --> BUILD[make_nebula_layer.py]
  BUILD --> FILES[manifest.json<br/>16-bit log PNGs, Rayleighs]
  FILES --> LIB[NebulaLayers<br/>decode, resample, composite]
  LIB --> EPS[electrons per pixel per second<br/>per band]
  EPS --> LAY[image layers]
  LAY --> TGT[sensor target]
```

## The data

### The layers

`data/dso_nebula_layers.json` lists the fields; `assets/dso/nebulae/manifest.json` describes what was built.
Each entry carries its centre (J2000), pixel scale, size, the lines it holds and every `data/dso_catalog.json`
id it covers.

| Id | Field | Source | Pixel (arcsec) | Size (px) | Width (deg) | Lines |
|---|---|---|---|---|---|---|
| `orion` | M42, M43, the Running Man, the Flame, the Horsehead, IC 434 | NSNS | 6 | 3120 | 5.2 | H-alpha, [OIII], [SII] |
| `rosette` | Rosette | NSNS | 6 | 1320 | 2.2 | all three |
| `north_america` | North America and Pelican | NSNS | 8 | 1800 | 4.0 | all three |
| `veil` | Veil (Cygnus Loop) | NSNS | 8 | 1712 | 3.8 | all three |
| `heart` | Heart | NSNS | 6 | 1500 | 2.5 | all three |
| `soul` | Soul | NSNS | 6 | 1500 | 2.5 | all three |
| `california` | California | NSNS | 8 | 1528 | 3.4 | all three |
| `crescent` | Crescent | NSNS | 6 | 480 | 0.8 | all three |
| `ic1396` | IC 1396 (Elephant's Trunk) | NSNS | 8 | 1440 | 3.2 | all three |
| `m16` | Eagle | NSNS | 6 | 720 | 1.2 | all three |
| `m17` | Omega | NSNS | 6 | 600 | 1.0 | all three |
| `m27` | Dumbbell | NSNS | 6 | 240 | 0.4 | all three |
| `m1` | Crab | NSNS | 6 | 180 | 0.3 | all three |
| `m97` | Owl | NSNS | 6 | 120 | 0.2 | all three |
| `pacman` | Pacman (NGC 281) | NSNS | 6 | 600 | 1.0 | all three |
| `cone` | Cone and Christmas Tree | NSNS | 6 | 960 | 1.6 | all three |
| `jellyfish` | Jellyfish (IC 443) | NSNS | 6 | 900 | 1.5 | all three |
| `bubble` | Bubble | NSNS | 6 | 600 | 1.0 | all three |
| `cave` | Cave | NSNS | 6 | 720 | 1.2 | all three |
| `wizard` | Wizard | NSNS | 6 | 600 | 1.0 | all three |
| `flaming_star` | Flaming Star | NSNS | 6 | 960 | 1.6 | all three |
| `m8` | Lagoon and Trifid | SHASSA | 48 | 300 | 4.0 | H-alpha |
| `helix` | Helix | SHASSA | 47.4 | 76 | 1.0 | H-alpha |
| `carina` | Carina | SHASSA | 47.8 | 392 | 5.2 | H-alpha |
| `tarantula` | Tarantula | SHASSA | 48 | 120 | 1.6 | H-alpha |
| `cats_paw` | Cat's Paw | SHASSA | 48 | 120 | 1.6 | H-alpha |

- The 21 NSNS fields have 6 arcsec pixels, 8 arcsec for fields wider than 2.5 degrees; about 10 arcsec is
  usable resolution. The five SHASSA fields lie south of the NSNS survey's -16 degree limit and carry H-alpha
  only.
- **Neighbours are one field.** `orion` holds everything from M42 to the Flame and IC 434; `m8` holds the
  Lagoon and the Trifid. Two cuts that end on shared nebulosity show as a rectangle. Only the Heart and the Soul
  touch as separate layers, by 1.5 arcmin.
- The folder holds 150 files, 68 MB (the builder's cap is 80 MB): 68 lines, each with a 4 x 4 overview, the
  twelve underlay files, the manifest and the licence text.
- M57 is listed and not built (`not_built` in the manifest): the survey's point-source subtraction removed it.
  It keeps its parametric model.

### The underlay

The underlay (`underlay` in the manifest, files `underlay_halpha_<0..5>.png` and their overviews, 9.7 MB) is
the Finkbeiner (2003) composite of WHAM, VTSS and SHASSA, all sky, in its own Rayleighs. Nothing is fitted or
removed. It is stored in the layers' format as six cube faces, each a tangent-plane image 92 degrees wide and
1536 pixels across, centred on (0, 0), (90, 0), (180, 0), (270, 0), (180, +90) and (0, -90). A face reaches
1 degree (26 pixels) past the cube's edge, so neighbours overlap. A face pixel is 4.6 arcmin at the centre and
2.3 arcmin at the edge, against the composite's 6 arcmin beam.

The composite has 6 arcmin resolution where SHASSA or VTSS has a field and WHAM's 1 degree beam elsewhere,
which is most of the northern sky. It reads a median of 0.9 R at high galactic latitude and 4 R on the Orion
face. Its code step is 0.02 R at the faint end and 0.2 % above 10 R.

### Stored format

One 16-bit greyscale PNG per object per line, `<id>_<line>.png`, and `<id>_<line>_q.png`, the 4 x 4 mean of
the decoded layer. A stored value \(v = 0\) is no data; otherwise

\[
R = c + a\,\bigl(e^{\,b\,(v-1)} - 1\bigr)
\]

with the line's \(a\), \(b\), \(c\) from the manifest (\(b = 0.002\), \(a\) = 250 times the noise floor,
\(c\) = the floor). The quantisation error is at most \((e^{b/2} - 1)(R - c + a)\): half the noise floor at the
faint end, 0.1 % of the value at the bright end. The files take 0.5 to 0.6 bytes a pixel.

!!! warning "Invariant"
    Stored codes are logarithmic. Decode to linear Rayleighs first, then average. Averaging codes biases every
    minified frame low. Negative decoded values are noise about the background and are kept: clamping them
    biases the mean up.

### The grid

A layer is a gnomonic (TAN) projection about its (ra, dec), north up. The file's first pixel is the
**north-east** corner; columns run west and rows run south. For a pixel centre, with \(s\) the pixel scale in
radians,

\[
\xi = -\bigl(\mathrm{col} - (W/2 - 1)\bigr)\,s, \qquad \eta = -\bigl(\mathrm{row} - H/2\bigr)\,s
\]

are the standard coordinates east and north. The half-pixel asymmetry is the cutout service's reference pixel
at \(n/2\), kept so the grid is the one that was measured: Gaia stars against a red sky-survey plate on the
same grid sit within 0.15 px (median) for every 6 to 8 arcsec layer and 0.48 px for the 48 arcsec ones.

### The scale

The absolute scale of every layer is the Finkbeiner composite.

- **H-alpha.** The survey image is smoothed to the composite's 6 arcmin beam and fitted against it,
  `cal = slope x morph + offset`, only over pixels where the composite can be trusted (30 to 300 R, well away
  from anything much brighter). The camera-lens surveys saturate in bright cores, so totals are never matched.
  A fit is kept only where the composite resolves the field: the 20 arcmin high-pass of both maps correlates
  above 0.9 and the slopes over two brightness ranges agree within 5 %. Five NSNS fields pass (Orion 0.928,
  Rosette 0.969, Cone 1.015, M17 1.196, M16 1.332); every other NSNS field takes the survey's own scale times
  a median slope. SHASSA fields fit at 0.97 to 1.05.
- **[OIII] and [SII].** No calibrated all-sky survey exists. They take the survey's own line scale (stated
  ±30 %) times the H-alpha slope, with no offset.

The unfitted NSNS layers in the folder carry a median slope of 0.992; the manifest's present median of the
five fitted fields is 1.015. Rebuilding one unfitted layer alone moves it 2.3 % against its neighbours:
rebuild them together.

### Stars are removed twice

The app draws its own stars, so star residuals in a layer would be counted twice.

1. **By catalogue.** A compact residual at a Gaia star brighter than G 12 is refilled from its surroundings.
2. **By shape, confirmed by position.** Compact roundish outliers are detected with no catalogue and refilled
   only where a Gaia G 12 to 15 star lies within 2 px and could have left a residual that large. A compact hole
   in [OIII] or [SII] is also refilled where H-alpha has no hole at the same place: dust dims every line, so a
   hole in one line is a subtraction artifact.

The position test matters: on shape alone the detector removes real knots (14 % of M27's [SII]). As built,
the second step changes the brightest 5 arcmin of every H-alpha layer by under 0.13 % and of any [OIII] or
[SII] layer by under 1.7 %.

### The border match

A layer includes the diffuse sky around its object. Its edge would be a step unless that level comes off.
Per line, the manifest carries `border_match.surface` = \([s_0, s_1, s_2, s_3]\) in Rayleighs:

\[
S(u, v) = s_0 + s_1 u + s_2 v + s_3 u v, \qquad
u = \frac{\mathrm{col} - (W-1)/2}{W/2}, \quad v = \frac{\mathrm{row} - (H-1)/2}{H/2}
\]

\(S\) is what the line reads along the layer's border above its surroundings: above the underlay for H-alpha,
above zero for [OIII] and [SII]. It is fitted to the medians of 12 stretches of each side of a ring two feather
widths deep. When the three tilt terms sum to more than 15 R only the level \(s_0\) is kept (9 of the 68
lines): a larger tilt is the underlay not resolving the field, and bending the layer to follow it would trade a
soft edge for a wrong nebula.

The scalar `background_R` (the median of the field edge: 10 R at the Veil, 157 R at the Cone) is what comes off
when the underlay is not drawn.

### What the data cannot claim

- **H-alpha: ±20 % on the scale**, on top of WHAM's own calibration, not counting clipped cores. The survey's
  3.5 nm filter passes part of [NII], so [NII]-strong objects read high.
- **[OIII] and [SII]: ±30 %** as stated by the survey. Published line ratios agree for M27's [OIII] and for
  [SII] in the Veil and IC 443, and disagree for M27's [SII] (4 to 5 times low).
- **Cores clip.** M42's H-alpha is flat at 128 kR over 11.5 arcmin², M27, M17 and M97 have flat tops, and
  SHASSA stops near 9.5 kR (M8, Carina, Tarantula). The manifest marks these lines `clips`; such a layer is a
  lower limit in its core.
- **M42's inner 3 arcmin is not photometric in any line.** In the 97 arcsec box on theta1 Ori C the layers
  hold 1.29, 2.9 and 8.9 times a published integral-field measurement in H-alpha, [OIII] and [SII]. Star light
  the survey left in [OIII] and [SII] explains part of it; the rest is unexplained. The manifest carries this
  as the layer's `caveat` (Orion, M27 and the Jellyfish have one).

Caveats and clips are carried to the frame, not hidden: see "Reporting" below.

## From Rayleighs to electrons

`Instrument::lineElectronsPerPxSec()` converts a line's surface brightness to electrons per pixel per second
in band \(b\):

\[
e^-_b = R \times 0.018704 \times p^2 \times A_\mathrm{eff} \times \tau \times QE_b \times T_b(\lambda)
\]

with \(p\) the plate scale in arcsec per pixel, \(A_\mathrm{eff}\) the effective aperture area in m²,
\(\tau\) the throughput, \(QE_b\) the band's quantum efficiency and \(T_b(\lambda)\) the band's response at the
line relative to its peak (`photo::bandResponse()`). The composite then multiplies by \(\cos^3\) of the field
angle: a pixel off the axis sees less sky. No magnitude and no zero point are involved: a line is not a
continuum.

The band table has only an effective wavelength and a width per band, so the response curves are **assumed
shapes** tabulated in `src/photo/Instrument.cpp`, linear between knots: Bessell B, V, R, I for a mono camera's
filters, the R / G / B of a colour filter array under an IR-cut filter closing at 700 nm for a colour sensor,
L = 1 from 400 to 700 nm, and Sloan g and r as trapezoids.

| Band | H-alpha | [OIII] | [SII] | Presets |
|---|---|---|---|---|
| colour R | 0.815 | 0 | 0.738 | `landscape`, `widefield`, `smartscope` |
| colour G | 0.050 | 0.808 | 0.050 | |
| colour B | 0 | 0.505 | 0 | |
| V | 0.032 | 0.480 | 0.016 | `sct8`, `newt8`, `research1m` |
| r | 0.964 | 0 | 0.878 | `decam`, `rubin` |
| R filter | 0.829 | 0 | 0.766 | |
| B filter | 0 | 0.319 | 0 | |
| L filter | 1 | 1 | 1 | |
| g filter | 0 | 0.974 | 0 | |
| Ha / OIII / SII filter | 1 / 0 / 0 | 0 / 1 / 0 | 0 / 0 / 1 | |

So a colour camera shows H-alpha red and [OIII] teal, a V-filtered mono telescope sees a nebula almost only by
its [OIII] (M27 well, the Rosette hardly), and the r band sees H-alpha and [SII].

A colour sensor's R band keeps Cousins R's zero point (147 nm wide) while its curve integrates to about
100 nm, so its continuum (stars, sky) is about 1.4 times generous against its lines. The line side is the one
that matches the sensor.

### Filters on a mono instrument

`Instrument::setFilter()` replaces a mono instrument's one band: `B`, `V`, `R`, `I`, `L`, `g`, `r`, or the
7 nm narrowbands `Ha`, `OIII`, `SII`. The instrument's quantum efficiency is kept, the FITS `FILTER` keyword
follows, and the choice stays with that instrument. A colour sensor refuses: its filter array stays.

A narrowband's zero point is 7 nm of the continuum's photon flux per nm at the line (R's for H-alpha and
[SII]; 45 % of the way from V's to B's for [OIII]), and a star's magnitude there follows the same relations
(as R; \(V + 0.45\,(B-V)\) for [OIII]). Stars and the sky drop by the bandwidth ratio (7 / 147 against R) and
the line passes whole. A narrowband sky is the continuum plus the underlay's line light.

Not modelled: [NII] inside an H-alpha filter, a filter's own peak transmission, and the mono sensor's quantum
efficiency falling to the red.

## The loader

`photo::NebulaLayers` (`src/photo/NebulaLayers.*`) reads the manifest, decodes PNGs on demand and resamples
them onto a sensor grid. It has no Vulkan and no app state; the app's provider and `NebulaTool` make the same
calls. `tools/photo/nebula_layers.py` is the Python reference reader it is checked against.

### Resampling one layer

`renderLayer()` puts one line of one layer on a rectangle of the output grid:

1. The integer part of the scale ratio (output pixel over layer pixel) is a box pre-binning of the decoded
   image. From 4 up it starts from the `_q` overview, so a wide frame never opens the full layers.
2. Each output pixel takes \(k \times k\) bilinear samples, \(k\) = twice the remaining ratio rounded up, at
   most 8; one sample when magnifying.
3. A sample counts when it is inside the layer's footprint and on data. The result is the mean of the valid
   samples and a coverage fraction.

Both grids are central projections of one sphere, so a direction is linear in the output pixel and a layer's
footprint is a quadrilateral whose four corners bound its box. A layer whose four corners all lie behind the
view has an empty box and costs nothing.

### The composite

`NebulaLayers::composite()` builds, per line, a plane in Rayleighs and adds it into the bands through the
conversion above. Per line:

1. **The underlay's faces** the field touches (H-alpha only), in the manifest's order and in absolute
   Rayleighs: \(\mathit{out} \leftarrow \mathit{out}\,(1-\alpha) + R\,g\,\alpha\), with \(\alpha\) = coverage
   times a smoothstep over the face's fixed 8 edge pixels. Two faces share 26 pixels, so the cross-fade is
   complete and the sky has no seam at a cube edge.
2. **The layers, coarsest first:** \(\mathit{out} \leftarrow \mathit{out}\,(1-\alpha) + (R - B)\,g\,\alpha\),
   with \(\alpha\) = coverage times the feather.

\(B\) is the line's border-match surface at the layer pixel under the output pixel's centre whenever an
underlay face is drawn: an H-alpha edge fades into the underlay, an [OIII] or [SII] edge to zero. With the
underlay off, \(B\) is the scalar `background_R` in every line and the layers fade to zero from one level.

The **feather** is a smoothstep of the distance to the layer's edge over 5 % of its shorter side
(`PhotoState::nebulaFeather`), clamped to 4 to 64 layer pixels (`kNebulaFeatherMaxPx`).

\(g\) is the atmospheric extinction at the layer's centre, frozen per raster; a layer whose centre is under
the horizon is left out. The underlay takes the extinction at the field's centre and is left out when that is
under the horizon.

!!! warning "Invariant"
    Where layers overlap, the finer lies over the coarser. They are the same sky and are never summed. The
    same holds for a planetary nebula with a layer: its parametric model is left out (see below).

### The decode cache

Decoded images (full layers, overviews, pre-binned copies) are kept as float32 up to 256 MB
(`NebulaLayers::setCacheLimit()`), least recently used first out; an image in use by a render is never
dropped. An 1800 x 1800 line is 13 MB, each of Orion's 3120 x 3120 lines 39 MB, an underlay face 9.4 MB. The
Orion field alone holds 133 MB (three lines, their overviews, one face). A layer's lines are decoded in
parallel and the resampling runs on up to 16 threads.

Nothing is opened at start-up. The manifest is read by the first exposure with nebulae on, a PNG by the first
exposure whose field holds its layer.

## In an exposure

The provider is `PhotoState::NebulaSource` in `src/simulations/SatelliteSimPhotoNebula.cpp`. Subs, stacks and
FITS exports read the same target, so the nebulae are in all of them.

`nebulaBegin()` runs when an exposure begins. It finds the layers whose bounding cone meets the field at the
exposure's start, middle or end; nothing is decoded there.

### A field that stays on the sensor

When the sky does not move across the sensor (a tracked exposure), the provider makes one raster over the
frame and adds it once, times the exposure. A live exposure adds it times each batch's time.

### A moving field

Under a fixed mount, or with alt-az field rotation, the sky drifts across the sensor:

- The raster is made through the batch's middle orientation over the target **plus a margin**: the batch's own
  drift + 16 px, clamped to 64 to 768 px. The margin is why the entering edge is not dark.
- It is cut into image layers no larger than the target and added per batch as **stamps** along the path of
  the sky under the target's centre, each with its share of the batch's time.
- Stamps are a pixel apart, or half a layer pixel apart where the layers are coarser than the target, at most
  256 per batch.
- The raster is remade when the path leaves the margin or the field has turned 3 px at the target's corner.

Stamps translate only: rotation inside a batch is not drawn.

### The underlay at nodes

With the underlay on, every exposure's raster covers the whole frame, and a face magnified 20 to 100 times is
far smoother than the target's pixels. `Nebula::rasterSplit()` therefore splits the work:

- Where a face pixel spans 24 or more target pixels, the faces are composited at **nodes**
  \(s = \lfloor \tfrac{1}{12} \times \text{face pixel} / \text{target pixel} \rfloor\) pixels apart
  (`kUnderlayNodeFrac`, at most 64) and added as one scaled image layer over the whole box.
- The layers are composited at full resolution over their own union box only, as the full composite there
  less the nodes' blend. The sum is the full composite exactly inside the layers' boxes and the bilinear blend
  of the nodes outside them.
- Where a face pixel is coarser than that (`landscape`: a face pixel is 1.6 px), the nodes go 4 px apart when
  the underlay is faint against the frame: its brightest node times 2 times the exposure is under 0.2 times a
  pixel's 1-sigma noise.

Nodes a twelfth of a face pixel apart keep the blend's rounding of the faces' own bilinear kinks under the
gate's limit; at a quarter, the worst pixel of a smooth field is off by 1.07 % of the brightest.

### Image layers on the GPU

The rasters reach the sensor target as image layers: float32 textures in electrons per second per target
pixel, added times a number of seconds by `sensor_image.vert` / `.frag`, or by `sensor_image.comp` where the
target accumulates in compute. One texel is one target pixel and nothing is filtered. The underlay's nodes use
a scaled layer (`layerCreateScaled()`), whose add blends the four nodes around each pixel
(`shaders/include/sensor_image_sample.glsl`); `layerScaledSum()` sums the same weights on the CPU, so the
electrons the provider reports are what the add puts in. The mechanism, its limits (1024 layers at once) and
its video memory are on [Photo mode: the GPU side](photo-mode.md).

### Planetaries with a layer

`PhotoState::nebulaOwns()` is true for a catalogue id when the exposure draws a layer that lists it (M27, M97,
the Helix). The deep-sky provider then leaves that object's parametric model out, so the two are never summed.
With nebulae off, or the folder missing, the model is back.

The Helix's layer is H-alpha only: through V it is nearly dark where the model, placed by its V magnitude, is
bright.

### Reporting

`sensor state` lists, under `nebulae.exposure.in_field[]`, each layer in the field with its electrons per
band, its render time and box, the manifest's `caveat` and its `clips` lines. The window lists the layers
under "Nebulae in the field", brightest first, with the detail in each row's tooltip. When the folder is
missing, the provider reports a note (no emission nebulae in exposures) and exposures carry on without them.

## Settings and harness

| UI label | `settings.json` key | Default |
|---|---|---|
| Nebulae | `photo.nebulae` | on |
| Diffuse H-alpha | `photo.h_alpha_underlay` | on |
| Filter | `photo.filter` | empty (the instrument as built) |

The filter is saved only for a mono instrument.

| Harness | Effect |
|---|---|
| `sensor set nebulae=0\|1`, `sensor nebula on\|off` | the layers and the underlay in exposures |
| `sensor nebula underlay=0\|1`, `sensor set underlay=` | the all-sky H-alpha underlay |
| `sensor nebula nodes=0\|1` | the underlay composited at nodes (on) or at every pixel |
| `sensor nebula feather=<0..0.5>` | the edge fade as a fraction of a layer's shorter side (0.05) |
| `sensor nebula cache=<MB>` | the decode cache limit (256) |
| `sensor nebula flush=1` | drop the decode cache |
| `sensor nebula list` | the layers and the underlay's faces |
| `sensor use <id> filter=<name>`, `sensor set filter=<name>` | a mono instrument's filter; `none` restores its own |

## Measured accuracy

The gate `tools/harness/sensor_nebula_gate.py` compares the app's frames with the reference reader's Rayleighs
times the conversion written out by hand. All 77 rows pass.

| Check | Measured | Limit |
|---|---|---|
| Frame total, Orion on `widefield` binned 4 (two rolls), Veil on `smartscope` (two rolls), M27 on `sct8` | within 0.0001 % | 1 % |
| A 4 x 3 grid of boxes (annuli for M27) | 5e-6 of the box (annuli 4e-5) | 3 % |
| Worst pixel against the brightest | 2e-5 | 0.5 % |
| Position: least-squares offset against the reference | under 1e-6 px | 0.5 px |
| Underlay off, and a field with no layer (the lambda Orionis ring) | same limits, pass | |
| M27: stars + nebulae less stars alone = the layer over the underlay | by hand; the model is not under it | |
| Moving field: M27, 6 s fixed mount, against tracked | -0.022 % | 0.2 % |
| Narrowband star, V = 10, through the Ha filter | -0.02 % against 7 nm of R's continuum | |
| Narrowband sky, 21.8 mag/arcsec² plus the underlay | -0.002 % | |

A frame at roll 35 against the reference at roll 0 correlates at 0.000, so a wrong roll does not pass.

The loader against the reference reader (`tools/photo/check_nebula_loader.py`): 13 single-layer cases and 10
composites agree to 1.4e-7 of the value (float32 against float64), coverage exactly. The reader itself is
identity on a layer's own grid to 1e-11 and holds the integral within 0.03 % when minified 7.3 times under a
30 degree roll.

These rows test everything between the files and the target: pointing, roll, the pixel grid, the line
conversion, the layers' time, the stamps. They do not test the layers' own calibration; that is the list under
"What the data cannot claim".

**Edges.** `tools/photo/nebula_edge_check.py` measures, per layer, line and side, the step across the feather
beyond the slope on either side of it. In the evidence frames 15 of 64 borders step by more than 3 times the
line's noise; the worst is 23 R in H-alpha (the North America's south side, where the underlay is WHAM's beam)
and 12.6 R on the Rosette's east side. Orion has no side over 8.3 R. With the underlay off the same layers give
31 of 64.

## Cost and memory

Measured on an RTX 3070 Ti, Release.

| Case | Time |
|---|---|
| Reading the manifest | 1.9 ms |
| Decoding a 1200 x 1200 line / a 1712 x 1712 line | 25 ms / 51 ms (summed over threads; six files at once take 29 ms of wall time) |
| Orion, `widefield` binned 4 (1562 x 1044), first exposure | raster 237 ms (decode 139 ms, resample 86 ms) |
| The same at another roll, nothing decoded | 113 ms |
| The same field, underlay off | 75 ms |
| The underlay alone, same target | 49 ms |
| Veil on `smartscope` (1920 x 1080) | 184 ms first, 128 ms after |
| `widefield` native 4096 x 4096: Orion / Veil / Carina | 601 to 636 ms / 785 ms / 546 ms |
| M27 on `sct8` 4096 x 4096 | 619 ms |
| Fixed mount, 60 s on Orion binned 2 (box 3252 x 2216 with its margin) | 1.59 s |

The underlay's share is the resampling of one or two faces over every output pixel, about 17 ns a pixel of
wall time. A moving field pays the raster again whenever its drift leaves the margin.

## Known limits

- **Soft edges where the underlay does not resolve the field.** Nine H-alpha fields lie where the underlay is
  WHAM's 1 degree beam and keep an edge of 10 to 90 R (Flaming Star, Crescent, Heart, Bubble, North America,
  California, IC 1396, Jellyfish, Cave).
- **A change of texture at a layer's edge.** Inside a layer the picture is 6 to 48 arcsec sharp, outside it
  the underlay is 6 arcmin or 1 degree smooth, and the feather cross-fades along a straight line. A hard
  stretch shows it. The feather's 64-pixel cap is one constant for every layer.
- **No point-spread function on this light.** The layers are 10 arcsec sharp at best. On `landscape` they are
  sub-pixel and would need the star PSF ([Telescope PSF](telescope-psf.md)).
- **Magnification facets.** A layer magnified more than about 4 times shows its bilinear facets: SHASSA's
  48 arcsec pixels on anything but `landscape`.
- **Not in the noise limit.** The exposure's faint-star limit counts the sky model only, not the nebulae.
- **Extinction is one value per layer**, and one for the underlay over the whole frame.
- **Marks in the data.** Carina's SHASSA layer holds a CCD bleed trail of p Carinae, a horizontal bar about
  30 arcmin long and up to 4700 R. M27's [OIII] has a dark wedge from star removal. The underlay carries a
  bright bar west of M42, visible only where no layer covers it.
- **The Heart and the Soul** are one field on the sky and two layers.
- **Site sky brightness hides most of it.** Under an 18.5 to 19.6 mag/arcsec² sky everything but M42 and M27
  is buried in a display stretch.

## Data sources

| Data | Source | Licence |
|---|---|---|
| The 21 NSNS layers | Northern Sky Narrowband Survey DR0.2, Stefan Ziegenbalg (DOI 10.3847/2515-5172/adfec7) | CC BY-NC-SA 4.0 |
| The five SHASSA layers | Southern H-Alpha Sky Survey Atlas, Gaustad, McCullough, Rosing & Van Buren 2001, PASP 113, 1326 (supported by the National Science Foundation) | the application's own terms, with the acknowledgement |
| The underlay and every layer's scale | Finkbeiner 2003, ApJS 146, 407: a composite of VTSS, SHASSA and WHAM, through the CDS HiPS `CDS/P/Finkbeiner` | ODbL-1.0 |
| Star positions for star removal | Gaia DR3 (ESA/Gaia/DPAC); no Gaia data is in the files | |
| Cutouts | CDS hips2fits service (Strasbourg) | |

- The NSNS-derived files are non-commercial and share-alike. That licence applies to those files only. A
  commercial build leaves them out; it may keep the underlay and the SHASSA layers.
- The underlay's twelve files are an adaptation of an ODbL database and are distributed under ODbL-1.0 with
  attribution to D. P. Finkbeiner and the CDS.
- The full texts and the surveys' acknowledgements are in `assets/dso/nebulae/LICENSE.txt` and
  `THIRD_PARTY_NOTICES.txt`. `assets/` ships whole, so the folder and its licence text are in every package.

## Tools and gates

| Tool | What it does |
|---|---|
| `tools/photo/make_nebula_layer.py` | the builder: cutouts, scale transfer, star removal, the underlay (`--only --underlay`), the border match, the manifest. `--only <ids>` rebuilds some objects, `--download-only` and `--no-download` split fetching from building. Runs in `build/dso_venv`; downloads are cached under `build/dso_cache/layers/` and are not committed |
| `tools/photo/nebula_layers.py` | the reference reader: field centre, roll, plate scale and size to Rayleighs and coverage |
| `tools/photo/check_nebula_layers.py` | the data gate: round trip, grid registration, size, the reader and the underlay's faces decide the exit code; flux, line ratios and borders are reported |
| `tools/photo/check_nebula_loader.py` | the C++ loader against the reference reader |
| `NebulaTool` (`tools/nebula_tool/`) | the loader without the app: `list`, `render-one`, `composite`, `time` |
| `tools/harness/sensor_nebula_gate.py` | the in-app gate (one launch): electrons, position, underlay, moving field, narrowband |
| `tools/photo/nebula_contact_sheet.py`, `nebula_evidence_sheets.py`, `nebula_edge_check.py` | contact sheets of the layers, sheets of the app's frames, and the edge-step measurement |

## Where in the code

| What | Where |
|---|---|
| The field list | `data/dso_nebula_layers.json` |
| The layers, manifest and licence | `assets/dso/nebulae/` |
| Loader, resampling, composite, decode cache | `src/photo/NebulaLayers.h`, `src/photo/NebulaLayers.cpp` |
| Line conversion, band curves, filters | `src/photo/Instrument.h`, `src/photo/Instrument.cpp` (`lineElectronsPerPxSec()`, `bandResponse()`, `setFilter()`) |
| Provider, static and moving fields, nodes, harness command | `src/simulations/SatelliteSimPhotoNebula.cpp` (`nebulaBegin()`, `rasterSplit()`, `nebulaOwns()`) |
| Switches and defaults | `src/simulations/SatelliteSimPhoto.h` (`wantNebulae`, `nebulaUnderlay`, `nebulaUnderlayNodes`, `nebulaFeather`) |
| Settings load and save | `src/simulations/SatelliteSimPhotoWindow.cpp` |
| Image-layer adds | `shaders/sensor_image.vert`, `.frag`, `.comp`, `shaders/include/sensor_image_sample.glsl` |
| Builder, reference reader, checks | `tools/photo/` |
| Subsystem notes | `docs/subsystems/photo-mode.md`, "Nebula emission layers" and "Nebula layers in exposures" |
