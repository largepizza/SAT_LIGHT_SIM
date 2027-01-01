# The cloud field

The volumetric clouds are a procedural extinction field \( \sigma(\mathbf{p}) \), in 1/m, defined everywhere
on the planet. This page describes that field: its inputs (a weather cube baked from a real cloud map, tiling
noise volumes, a morphology texture made from satellite imagery), how it moves and evolves, and how the low,
mid and high layers and the cumulonimbus towers are built from them. How the field is ray-marched and lit is in
[The cloud march](march.md); how the march is accumulated over frames, and the far-orbit stand-in, are in
[Temporal resolve and the far layer](temporal.md); where storms come from and how they are carried to the GPU is in
[Storms in the cloud field](storms.md); rain, lightning, fog and dust are in
[Weather, rain, lightning, fog](weather.md).

## One field for every consumer

Every pass that needs to know "is there cloud here" calls the same function, `cv2Field()` in
`shaders/include/clouds_v2.glsl`, so the clouds a Reflect beam is blocked by, the shadow on the ground, the Sun
transmittance volume and the cloud on screen are the same cloud.

```mermaid
flowchart LR
  subgraph inputs[Baked inputs]
    W[weather cube<br/>coverage, type, rain, ground]
    N[noise volumes<br/>shape, detail, meso]
    M[morphology texture<br/>MODIS imagery]
  end
  subgraph cpu[CPU, per frame]
    A[anchors, drift, flow phase]
    S[storm buffer<br/>cells, towers, shields]
  end
  W --> F["cv2Field(p, detailAmt, footprint)"]
  N --> F
  M --> F
  A --> F
  S --> F
  F --> V[view march + light march]
  F --> CDC[density clipmap bake]
  F --> L[lightning pass:<br/>Sun transmittance volume, cloud over the ground,<br/>eye rain map, flash and tornado probes]
  F --> B[Reflect-beam occlusion]
  F --> R[weather radar]
  F -.2D copy.-> FAR[far cloud layer<br/>cv2FarColumn]
```

| Consumer | Shader | `detailAmt` | Footprint |
|---|---|---|---|
| View march, fine steps | `cloud_v2_march.comp` | 1 near, fading to 0 between 8.9 and 36 km | pixel width at the sample's distance |
| View march, coarse steps | same | −1 (no erosion: an upper bound) | same |
| Light march (first two steps) | same, `lightAmbOD()` | as the view sample | the view sample's, or "Light march footprint" × its length |
| Light march (other steps, far sample, march away from the light), sky probe, beam steps | same | 0 (mean erosion) | as above |
| Density clipmap bake | `cloud_v2_cdc.comp` | −1 (occupancy); 0 (the light extinction's moments) | the march's footprint at the cell |
| Sun transmittance volume bake | `cloud_v2_lightning.comp` | 0 | max(150 m, a quarter cell) |
| Cloud over the ground map | same | −1 | max(100 m, an eighth of a cell) |
| Eye Sun ray, rain light at the eye | same | 0 | about half the step |
| Eye rain map; flash column probe; tornado column probe | same | −1; −1; 0 | 40 m; 400 m; 60-100 m |
| Reflect-beam occlusion | `beam_self_march.comp` | 0 | 60 m |
| Weather radar | `weather_radar.comp` | −1 | the radar cell |
| Far cloud layer | `cloud_v2_far.comp` | 2D column only (`cv2FarColumn()`) | pixel ground footprint |

The `detailAmt` argument decides erosion: a positive value fetches the detail volume at that strength, 0 uses
the detail volume's **mean** value without fetching it (so lighting and shadows see the same optical depth as
the eroded clouds on average), and a negative value skips erosion entirely, which only removes density and so
gives an upper bound for the march's coarse steps. The footprint is how wide the sample is in metres; every
noise read is mip-mapped at that footprint, so detail finer than a pixel averages instead of aliasing.

!!! warning "Invariant"
    Every consumer must bind the same inputs that decide **where** cloud is: the weather cube, the shape and
    meso volumes, the morphology texture (`CV2_MORPH_BINDING`) and the storm buffer (`CV2_STORM_BINDING`). A pass
    that omits the morphology texture places its clouds somewhere else; one that omits the storm buffer has no
    towers and no anvils. Only the detail volume is optional: it changes the clouds' texture, not their placement,
    and passes that omit it use the mean erosion.

!!! warning "Invariant"
    `cv2FarColumn()` is a hand-kept 2D copy of `cv2FieldLow()`: the same flowed weather lookup, coarse fraction,
    cell and imagery blend, zero-coverage lift (`cv2ZeroCoverLift()`), base-height shift (`cv2BaseShift()`), and a
    bisection that finds where the low layer's **eroded** density at the cloud's widest point survives (the
    small-cumulus lift, the convective profile's cap and minimum, the surface ramp, the sub-pixel share, the mean
    erosion with billow and wisps). Change the low layer's placement, profile or erosion in both, or the far layer
    and the march disagree across their cross-fade
    ([Temporal: the far cloud layer](temporal.md#the-far-cloud-layer)).

## Coordinates and anchors

No absolute ECEF position is ever formed in float. Everything is measured from the observer's **sea-level
point**, and each sample carries only a small offset from it. `cv2Pos(relENU, eyeH, enuToEcef)` turns an
offset from the eye into the forms the field needs:

| `CV2Pos` member | Meaning |
|---|---|
| `h` | altitude above sea level, computed as \( (|s_{xy}|^2 + s_z(2R + s_z)) / (|p| + R) \), which does not cancel |
| `rSeaE` | offset from the sea-level point, ECEF axes (m) |
| `seaProjE` | its radial projection onto the sea-level sphere (m), also cancellation-free |
| `dirE` | unit ECEF direction from the Earth's centre |

Each noise volume is read through an **anchor**: the CPU computes, in double precision, the observer's
drifted sea-level point divided by the volume's period, adds a wind offset, and passes the fractional part.
A sample then adds `offset / period`. This is the terrain detail's scheme too (see
[Terrain](../terrain.md)), and it is why nothing swims or pixelates however far the observer is from the origin.

| Anchor | Default period | Wind multiple (of "Wind", 8 m/s) |
|---|---|---|
| shape ("Lobe size") | 3099.55 m | 1.0 |
| detail ("Erosion size") | 341.18 m | 1.6 |
| cell (meso) | 32 km | 0.85 |
| cluster (meso) | 256 km | 0.6 |
| storm / storm detail | shape / detail period × "Storm feature size" (30) | 1.0 / 1.6 |
| towers' storm shape and detail | as storm / storm detail | none: two-phase updraft/outflow flow |
| mid layer | 5300 m | 1.0 |
| mid-level wisps | shape period | none: ground-fixed, Earth z squeezed ×0.4 |
| morphology | 320 km | 0.6 |

Each volume moves at its own rate, so the shape slides through the cells and the detail through the shape:
clouds evolve on top of the map's drift instead of sliding as one rigid sheet.

!!! warning "Invariant"
    A different scale of the same volume always gets its **own** anchor (hence the separate storm anchors), or
    is read at an **integer** multiple of an anchored coordinate. Scaling an anchored coordinate by a
    non-integer, `fract(a) × k`, jumps whenever the observer crosses a period.

### Drift: the map moves with the wind

The source cloud map drifts in longitude. One angle drives every consumer (the volumetric field, the flat
layers, cirrus, beam occlusion, the storms' frame, the ambience's cloud driver):

\[
\phi_\text{drift} = \text{rate} \times (t - t_\text{epoch}) + \text{offset} \pmod{2\pi}
\]

computed by `SatelliteSim::cloudDriftPhase()`. The rate is "Map drift" (`clouds.drift_rate`, default
6.5e-6 rad/s, about 16 deg of longitude in 12 h); the epoch is a fixed start-of-scenario instant; the offset
is session state (a snapshot or a cinematic shot restores it). Measuring from a nearby epoch rather than from
J2000 keeps the phase small, so a change of rate does not throw the map to an unrelated longitude.

The **whole field** is read in the drifted frame: `cv2Drift()` rotates an Earth-fixed vector about the pole
by the drift, and both the weather cube and the noise anchors are read through it, so the clouds move with the
map as one body and the temporal resolve can reproject that motion exactly. The one exception is the ground
height (`cv2Ground()`), read at the Earth-fixed direction, because the terrain does not drift.

!!! tip
    Because the map drifts, the clouds over a place depend on the time. Pick benchmark views at a fixed time
    (`tools/harness/find_cloud_spots.py <ISO time>`), and hand over locations as snapshots, which carry the
    drift phase. The bookmarks that frame weather depend on the cloud **defaults** as well as the drift phase,
    so audit them after changing a cloud default.

## The weather cube

`cv2WeatherTex` is a cube map, 2048 × 2048 RGBA8 per face with 9 mips, baked by `cloud_v2_weather.comp` from
the 8K equirectangular cloud map, the water map and the DEM, with the storms' own cloud stamped in
([Storms: the weather bake's storm stamp](storms.md#the-weather-bakes-storm-stamp)). A cube rather than the
equirect source means no `atan`/`asin` per sample, no seam at the antimeridian and no pinching at the poles. Mip 0
is about 6 km per texel at a face centre and about 3 km near the corners, matching the source map's own ~5 km
texels at the equator.

| Channel | Meaning | How it is made |
|---|---|---|
| R | coverage, stored as map brightness | Mip 0: the map's brightness through both advected copies (below), 2 × 2 supersampled, with the storm stamp and the growth terms. Coarser mips: a brightness chosen so that the coverage formula below returns the **true mean coverage** of the N × N fine taps under the texel |
| G | cloud type, 0..1 across the type table | classified (below); mip 0 takes mip 1's |
| B | precipitation, 0..1 | deep cloud × convective-to-Cb type, plus some from deep stratiform; computed at mip 0 from its own coverage |
| A | ground height / 8 km | the DEM at the mip's scale; mip 0 takes mip 1's; read Earth-fixed |

**Logical mips.** Every read except the low layer's fine placement names the mip of a 1024-texel cube it was tuned
against, `CV2_WX_LOD(l)` = l + 1, so types, rain, ground and the coarse lookups keep their scale; only
`cv2WeatherSmooth()`'s fine read uses the 2048 level. On this page "mip n" means logical mip n.

**Coverage.** Every consumer turns R into a cloud fraction the same way:

\[
\text{cov} = \operatorname{clamp}\!\left(\frac{r \cdot \text{gain} - \text{clear}}{\text{full} - \text{clear}}, 0, 1\right)
\]

with "Map coverage gain" 0.75, "Map clear below" 0.0 and "Map overcast above" 0.54. Raising "clear" or lowering "full"
remaps the raw brightness, because thin cloud is grey in the imagery and an overcast is not pure white. These three
values decide where storms stand, so a change moves every weather-framed view.

**Why the coarse mips store a remapped brightness.** If a coarse texel held the mean brightness, its coverage
would be the coverage *of the mean*, which is wrong wherever a field is broken (half clear, half bright texels
average to a brightness near the threshold). Storing the brightness whose coverage equals the mean coverage
makes a coarse read a real cloud fraction, which the low layer's placement and the far layer rely on.

**Type classification.** The imagery carries no cloud type, so the bake infers one. Starting at 0.25
(stratocumulus), the type rises with convective texture (the local standard deviation of brightness), with deep
(bright) convective cloud, more so in the tropics and over land, and falls for smooth cloud over cold ocean
(stratus). The result is rough by construction, which is why the type is always interpolated across the table
rather than switched. With storm objects on, the map's own bright broken regions stop at congestus: cumulonimbus
comes from the storms.

**Read paths.** The cube is read four ways, chosen by what the read feeds:

| Function | Filtering | Used for |
|---|---|---|
| `textureLod` | hardware | early-outs; mid, high, anvil and fog lookups |
| `cv2WeatherSmooth()` | C1-smooth: the fractional texel coordinate is smoothstep-remapped before one fetch | the low layer's mip-0 lookup (linear filtering draws flat facets with straight creases, which tall clouds extrude into walls) |
| `cv2WeatherBilinear()` | four texel-centre fetches blended in float | reads scaled up by a large factor |
| `cv2Ground()` | alpha × 8000 at mip 1.5, cached once per field sample | terrain-relative bases |

A compile-time option, `CV2_WX_BSPLINE`, reads the fine level as a cubic B-spline from four bilinear fetches:
smoother outlines from orbit for about 0.3 ms, but it thins a hurricane's narrow arms.

!!! warning "Invariant"
    Never read a displacement, or anything multiplied up by a large factor, through a hardware-filtered 8-bit
    texture. Hardware bilinear uses 8-bit sub-texel weights, so a mip-3 read (~40 km texels) moves in ~150 m
    steps; scaled to a 15 km radius that draws vertical flutes up a tower wall. This is why such reads use
    `cv2WeatherBilinear()` and why the flow field is analytic.

### Weather evolution

The cube is re-baked as sim time advances (`SatelliteSim::recordWeatherEvolution()`). At ground and low-altitude
viewpoints (where the sum of visible rectangle area shares across in-view faces is at most 0.25), all non-empty
visible rectangles bake continuously on a 0.15 s sim-time cadence; at higher altitudes the cadence ramps linearly up
to "Weather cube tick" (10 s), while outside-rect areas and out-of-view faces refresh at a quarter of that rate. The
full schedule is described on [Weather: re-baking the weather cube](weather.md#re-baking-the-weather-cube) and
[Storms: when faces are re-baked](storms.md#when-faces-are-re-baked). Inside the bake:

- **Advection.** The map is read through **two copies** advected backward along a slow analytic curl wind
  (eight waves of about 4000 km, turning over a day). Each copy lives over its own window P ("Weather evolution
  window", 0.1 h); the two are offset by P/2 and weighted by \( \sin^2 \) of their phase, so the weights sum to
  1 and each copy fades out before it resets. This is the flow-map double-phase technique: the map moves
  locally but never drifts away from itself (the displacement is at most wind × P).
- **Growth and decay.** Coverage is raised or lowered by a smooth field of about 1500 km whose waves cycle over
  10 to 30 h, scaled by "Weather growth / decay" (0.043). The type and precipitation are classified from the new
  coverage, so convection strengthens and weakens.
- **Afternoon land convection.** Over land where the Sun stood high three hours ago and the map has cloud
  nearby, coverage rises by up to 0.2 and the type is pushed toward congestus. The map is one moment's clouds;
  this supplies the diurnal cycle it cannot carry.

Setting the evolution wind, growth and diurnal terms to 0 reproduces the static map. The rigid drift above
applies on top. A face costs about 0.7 to 1.3 ms to bake on an RTX 3070 Ti (level 0 about 0.4 ms plus the storm
stamp).

## Noise volumes

Three RGBA8 volumes, 128³ with 8 mips, baked once at start-up by `cloud_v2_noise.comp`. Every cell count is
a power of two and wraps with a bit mask, so each volume tiles exactly.

| Volume | R | G | B | A |
|---|---|---|---|---|
| shape (cones/caps) | Perlin-Worley | Worley cones (0) or rounded caps (1), 4/8/16 cells | same, 8/16/32 | Perlin fBm |
| shape (billows, default) | cumulus bubbles: smooth-unioned signed distance to a heavy-tailed union of spheres (~200 / ~1400 / ~8200 per period cubed) | billows: union of flattened hemispheres \( \max_i (R_i^2 - d_i^2)^{0.3} \), 4/8/16/32 cells | billows, 8/16/32 | Perlin fBm |
| detail (default billows) | smooth-F1 inverted-Worley fBm 4/8/16, or billow erosion 4/8/16/32 (log-sum-exp, k = 8) | same, 16/32/64 | Perlin fBm | Perlin fBm |
| meso | cluster: Worley lifted by Perlin | cumulus cells: four octaves of domed blobs (including a rare fourth octave of large masses, 8 km at a 32 km period), blob radii down to 0.3 of a cell, height following size | closed cells: Voronoi rims (0 on the rim, 1 inside) | Perlin fBm |

The shape volume's lobe channels (G, B) come from one of three bakes, chosen by `"Lobe noise (0 cones, 1 caps,
2 billows)"` (`shape_lobes`, default 2) via a descriptor swap: `0` inverted-Worley cones \(1 - F_1\), `1` rounded
caps \(x / \sqrt{x + 0.04}\) with \(x = 1 - (F_1 / 0.7)^2\), and `2` **billows** (union of flattened hemispheres
with \(R\) 0.7–1.0 cells, amplitude ×0.6 per octave, remapped to the caps' mean and spread so placement holds).
Every billow level set forms round-topped lobes meeting in sharp V creases; the billow bake also swaps the detail
volume to billow erosion (noise mode 5), keeping carved creases soft via log-sum-exp smooth union. The third bake
uses +9 MB of video memory and matches the Disney WDAS cumulus reference on mean-curvature skew, lobe radius and
surface-per-volume ratio.

The meso volume is read on the sea-level sphere, so it is constant along a vertical: it decides where clouds
are, the shape and detail volumes decide their 3D form.

!!! note "The baked Perlin is narrow"
    The meso volume's Perlin channel is 0.50 ± 0.057 (1 to 99 percent: 0.37 to 0.63). Every threshold on it
    is set against that spread; a threshold chosen for a 0..1 range draws nothing.

**The rotated shape frame.** A tiling volume sliced by the sphere repeats wherever the local horizontal plane
contains a short lattice direction of the tile (an axis or a face or body diagonal): the same lobes and cell rows
then recur converging on the horizon, as on the equator and, with the drift, along every 45th meridian. The low
layer's shape reads (lobes and storm-scale lobes) and the 32 km **cumulus cell volume** therefore go through one of
four fixed rotations of the tile, chosen once per frame on the CPU: the identity wherever its clearance (the smallest
\(|\hat u \cdot \hat v|\) over the tile's axes and diagonals, diagonals weighted ×1.3 and ×1.6) is at least 0.05,
else the clearest of three rotations picked offline so that one is always clear (`shapeRotA`, `anchorShapeA`,
`anchorStormA`; harness `state` → `clouds_v2.shape_frame`). A switch cross-fades per ray over 90 frames (`shapeB`)
and never moves where the clouds are. Per-sample warps would also break the rows but push the march over its
register budget. The detail erosion and the mid layer still tile in the unrotated drifted frame.

**Level of detail.** `cv2Lod(footprint, 1/period) = max(0, log2(footprint · 128 / period))` is the mip whose
texel equals the footprint.

## Morphology texture

`assets/textures/cloud_morph.rgba8`, made by `tools/make_cloud_morph.py` from four MODIS scenes, holds one
real-world cloud organisation per channel: R closed cells (stratocumulus decks), G open cells (cold-air
outbreaks), B cloud streets (convective rolls), A clustered cumulus. Each channel is made seamless (Moisan's
periodic component) and rank-equalised to a uniform distribution, so thresholding at \(1 - c\) covers exactly
the fraction \(c\).

`cv2MorphZ()` reads it triplanar through a cube projection of the drifted sphere and returns a normal deviate,
weighting the channels by regime: stratiform cloud takes the closed cells, convective cloud over sea poleward of
about 30 deg the open cells, some convective regions the streets, and the rest clustered cumulus. A fine term
(the cumulus channel at a quarter of the period) adds structure below about 10 km. Without the file a mid-grey
texel is used and the imagery contributes nothing.

## Flow

`cv2FlowDisp()` is a smooth displacement field: the curl of eight smooth waves on the drifted unit sphere,
period "Flow scale" (6693.21 km), slowly evolving. A curl field is divergence-free, so it swirls the clouds without
bunching them into folds. Its amplitude is "Flow warp" (0.073 of the period, capped at 0.1).

- It bends the **weather lookup** and the **cluster field**, so weather systems curve into bands and swirls.
- It **never** bends the cells or the lobes: any displacement stretches every field read through it by its
  shear, and stretched cells extrude into fins. Local convection is placed by the flow, not deformed by it.
- `cv2Field()` evaluates it once per sample (`gCv2FlowSet`); every layer that follows the low cloud's weather
  reads the same flowed direction (`cv2FlowWeatherDirAt()`), or it would sit up to ~100 km from its systems.
- The storms' weather stamp is placed at each tower's **flowed** position through a double-precision CPU copy of
  this function ([Storms: the envelope index](storms.md#the-envelope-index)).

**Cyclone flow map.** Around each tropical cyclone, `cv2CycFlowAt()` rotates the cloud texture about the storm's
centre as a modified Rankine vortex—\( v_\text{max}/r_\text{mw} \times \) "Hurricane rotation" (0.6) inside the radius
of maximum wind and \( \propto (r/r_\text{mw})^{-1.5} \) outside, fading to zero over the outer half of the spiral
bands' reach, counter-clockwise in the north—combined with storm lock (dragging the noise with the storm's velocity
through the drifted frame). The weather cube's stamp stays quasi-stationary as the storm's envelope while cloud
elements stream through it. To avoid unbounded winding, it uses a two-phase flow map renewed every "Hurricane flow
winding" (0.93 turn at the RMW; window 5 min to 2 h integrated per cyclone on the CPU) with per-ray dithered
cross-fade over "Hurricane flow blend" (0.11 of the window). The march evaluates the displacement once per main
sample (folded into sample coordinates across every layer's noise reads and reused by the light march), and the
resolve reprojects both rotation and storm lock for the cyclone the eye is deepest in. Under time-lapse past ~2 deg
of turn per frame at the RMW, the rotation fades out while storm lock remains.

!!! warning "Invariant"
    Keep a warp's shear (\( |\nabla D| \approx A \cdot 2\pi/\lambda \)) well under 1. Above 1 the warp folds the
    field, and folded coverage extrudes into planar walls.

## Structure of `cv2Field`

```text
cv2Field(q, detailAmt, footprint):
    flow   = cv2FlowDisp(drifted dir)          once per sample (gCv2FlowD)
    ground = cv2Ground(dirE)                   once per sample (gCv2Ground)
    storm  = cv2StormGeom(q)                   Cb towers + anvil plate margin (with storm_unified 1)
    f      = cv2FieldLow(q, ..., storm)        low layer, storm mass, unified towers/plates, rain shafts
    f     += cv2MidSigma(q) × (1 − storm)      altocumulus / altostratus; f.soft = its share
    f     += col                               standalone towers (when storm_unified 0)
    f     += cv2AnvilSigmaP(q)                 thin anvil veil (plus full shield when storm_unified 0)
    f     += cv2HighSigma(q) × (1 − anvil)     cirrus family; f.thin = its share
```

When `storm_unified` is `1` (the default; specialization constant 4 in the march, uniform `cv2.stormU` elsewhere),
storm towers and anvil plates are not separate density functions with their own noise fetches. `cv2StormGeom()`
walks the tower bin and strongest anvil shield for a surface **margin in metres** (and sets storm proximity and the
rain core `gCv2RainCore`) with no noise fetches; `cv2FieldLow()` (split into `cv2LowA()` and the carve) divides it by
`storm_unified_scale_m` (4000 m per margin unit), joins it to the cumulus margin via smooth max, and blends the carve
scalars toward the storm's where it dominates (Cb density and erosion, storm-scale lobes, and a surface ramp of
`storm_unified_ramp_m` 250 m or 1.5 footprints). One set of billow-lobe and billow-erosion fetches therefore shapes
cumulus, towers, heads and continuous anvil plates alike, leaving only the thin ice veil beyond the plate in
`cv2AnvilSigmaP()`. Terrain-driven orographic modifiers (`cv2OroField()`) are computed once per ray sample at the
march's main sample rather than inside every inlined `cv2Field()` call, keeping the march within its register budget.
The result is a `CV2Field`; layers combine through `cv2Add()`, where extinctions sum, `topH` takes the maximum and `deck` is
a density-weighted mean.

| Member | Meaning | Read by |
|---|---|---|
| `sigma` | extinction, 1/m | everyone |
| `hf` | height fraction within this cloud, 0 base to 1 top | ambient, light from below, ground bounce, the diffuse field's far side |
| `msBright`, `ambient` | per-type multiple-scattering and ambient multipliers (dimmed in lobe creases) | march lighting |
| `deck`, `topH` | stratiform share; the cloud top's altitude | the march's grazing-light shadow on decks |
| `thin` | share of extinction that is high-layer ice | cheap lighting, ice phase, delta scaling, shadow bakes |
| `soft` | share of extinction that is the mid layer | "Mid layer shadow", silver lining, shadow bakes |
| `rain` | share of extinction that is rain | rain phase, the eye's rain map, shadow bakes (at 15 percent) |

!!! warning "Invariant"
    The march inlines `cv2Field()` at each call site, and its speed is set by register allocation (see
    [The cloud march](march.md#design-constraints)). Adding anything to `cv2Field()` or `CV2Field`, even an
    unused struct member, can push the march from 128 to about 220 registers and cost 20 to 60 percent. This
    is why fog and dust are a separate function with their own march. Removing code is often what brings the march back to 128 registers; folding maths into fewer
    variables usually does not.

## The low layer

`cv2FieldLow()` draws everything from stratus to the cumulus around storms, plus nimbostratus and rain shafts.

### Cloud types

A five-row table (`cv2Types` in `SatelliteSim.h`), interpolated linearly by the weather cube's G channel:

| Type | base / top (m) | flatness | extinction (1/m) | erosion | billow | convective | precip loading |
|---|---|---|---|---|---|---|---|
| stratus | 400 / 1300 | 1 | 0.030 | 0.35 | 0.3 | 0 | 0.5 |
| stratocumulus | 900 / 2200 | 0.7 | 0.040 | 0.55 | 0.6 | 0.5 | 0.5 |
| cumulus | 1000 / 3200 | 0 | 0.050 | 0.75 | 1 | 1 | 0.5 |
| congestus | 1000 / 7000 | 0 | 0.060 | 0.8 | 1 | 1 | 1 |
| cumulonimbus | 900 / 11500 | 0.15 | 0.080 | 0.7 | 0.9 | 0.9 | 2 |

The vertical span is scaled by `cv2Tropo()`, the tropopause height by latitude: ×1.35 in the tropics down to
×0.8 at the poles. Nimbostratus is a stratiform deck thickened by up to 3.5 km where the map rains.

### Early outs

Most samples in a storm view lie above any low cloud (in the anvil and cirrus band), so the function returns before
its texture reads wherever that can be known:

- **The exact top bound.** The CPU computes, each frame, the largest top any mix of two adjacent types can reach at
  the tropopause factor's two ends (`anvil3.zw`; the bound is convex in the factor, so the shader interpolates
  between them). A sample above it, plus the ground, returns at once unless a tower is within reach.
- **Near a tower** the bound is the storm cumulus target ("Storm cumulus top" × its regional variation), first at
  its largest value, then with its real value here once the cluster field has been read; a tropical cyclone's
  dense overcast mass is not cut by this bound.
- **The coarse weather read.** A 20 km read at the flowed position returns where it holds less than a sixteenth
  of one cloudy texel.

### Terrain-relative heights, base spread and orographic clearing

Bases and tops follow the ground, smoothed over tens of km. The regional ground (mip 4, about 80 km, never
above the local value) lifts the clouds in full; only the relief above it lifts them partially, by 0.6 for
decks to 0.9 for convective cloud. A plateau is the ground its boundary layer rides on, so decks over Tibet sit
above the plateau, while a single ridge still pokes into a deck. Tops rise with the base but not past the
cumulonimbus top.

`cv2BaseShift()` varies low bases across a field and is shared between `cv2FieldLow()` and `cv2FarColumn()` so
bases agree at every distance:

- **Regional spread:** cluster Perlin normalised to ±1.5 × the type's base variation (8 to 64 km), scaled by
  "Cloud base regional spread" (1.0).
- **Lifting condensation level:** "Cloud base condensation level" (1.0) lowers bases over sea and in rain and raises
  them over dry land by day (up to ~1.7 km for convective types).
- **Cell spread:** each cumulus cell shifts its base by its own strength × "Cloud base cell spread" (120 m).

A cloud's top moves down with a lowered base and rises half as far as a raised one. On top of these regional terms
comes each cloud's own condition ([Natural cloud bases](#natural-cloud-bases)). Around mountains,
`cv2OroField()` computes an envelope of the mip-1 relief + 1.5 × its excess over the ~19 km mip-2.8 massif:
below relief + 900 m, low cloud parts round prominent massifs ("Orographic clouds", 1.0) so decks sit in valleys
and peaks stand clear. Around storms the low layer's tops are adjusted by the towers (see [Storm cumulus](#storm-cumulus)).

### Placement: where cloud is

One placement serves every distance; a wider footprint only filters it.

1. **Weather lookup.** The flowed direction, plus a warp from the smooth Perlin channels ("Weather warp", 100 km)
   that hides the cube's texels, read C1-smooth: this gives `cov`. A coarse fraction `covF` is read at mip 2 (about
   20 km), and the threshold uses `covT = max(cov, 0.5·covF)`, so scattered cloud can appear inside a clear 5 km
   texel of a broken region.
2. **Field value.** A convective field built from the cumulus cells (the coarse cells for deep cloud, giving
   wider towers), gathered into groups (next paragraph); a stratiform field built from the closed-cell rims and
   cells; mixed by the type's convective weight. Where the map rains on a convective type, "Showers as cells" (0.19)
   shapes showers as cells rather than a continuous sheet.
3. **Mesoscale term.** The cluster Perlin at 1×, 4× and 16× (a normal deviate `fz`) is mixed with the imagery
   (`cv2MorphZ()`) by "Morphology (orbit)" (0.8) and added as `0.3 · Imagery share · clamp(z, ±2.5)`
   ("Imagery share" 0.5). The share is fixed, so the cumulus masses seen up close and the imagery's structure
   seen from orbit are one placement.
4. **Threshold and zero-coverage fade.** `thr = 1 − covT`, and the cloud strength is
   `e = clamp((field − thr) / 0.55, 0, 1)`: 0 at a cloud's edge, 1 well inside. Everything vertical is expressed in
   the **same units as e**, which is what lets noise move a cloud's side outward: noise added to a top height
   barely moves a steep wall. `cv2ZeroCoverLift()` raises `thr` by 0.75 and lowers the margin by 2.7× that at zero
   coverage, fading both back over `zero_cover_fade` (0.02, also in `cv2FarColumn()`) so regions below the map's
   noise floor remain clear sky without flickering. "Small cumulus" (0.0 default) lifts the field at the threshold,
   tapering to nothing three times higher, to make low puffs in marginal coverage while formed cloud is unchanged.
5. **Sub-pixel cells.** Where the cells are smaller than the footprint, thresholding the mip-averaged field
   would erase them, so presence becomes partial cover,
   `presFar = clamp(0.5 + (field − thr) / (2.5 σ_U))`, where σ_U is the cell variance the mip averaged
   away. This is a haze of the right opacity at the same place, never a second placement.

**Groups and lanes.** Cells alone would spread fair-weather cumulus evenly, as separate clouds of one size. With
"Cumulus clustering" (`cumulus_clustering`, 1) 45 percent of the cells' contrast gives way to a fractal noise of 0.5
to 64 km (`cv2Clump()`: the cluster Perlin at 1×, 4× and 16×, already read for the mesoscale term), which makes many
scraps, a few large clouds of several domes on one base, and groups of them. Between the groups the margin itself is
lowered (`lane`), and this is what clears the air: the strength `e` stops at 0, so however far the field lies under the
threshold, the bubbles' crests would still lift the margin over 0 and leave round puffs everywhere. The effect is full up
to 65 percent coverage and gone at 95 percent, so a closed deck stays closed.

**Deep cells.** A cloud uses the coarse (several-km) cells, read two mips coarser and four for the cell scale,
wherever its type is deep (congestus and up) **or** its own height span passes about 3.5 to 8 km. The storm cumulus
round a tower is raised to "Storm cumulus top" on a cumulus-typed map; built on the fine 1-2 km cells it would stand
as rows of narrow spires, where a tall cloud is about as wide as it is deep.

### Shape: a 3D margin, not a heightfield

A heightfield cannot bulge or undercut, so a cloud built as "2D presence under a top height" is a can with
vertical sides and a flat bottom. Here cloud exists where a margin is positive:

\[
m = m_0(e, z) + 2(A + A_\text{sh}) \cdot \text{lobes}(x, y, z) - \frac{g_\text{base}(h)^2}{0.3} > 0
\]

- **Convective profile** (cumulus to Cb). Each **cell** is one cloud. Its top T comes from the cell-scale
  strength, at most "Tower top" (0.43) of the span, and varies across a field: by region and, on shallow types, by
  fine cell, by "Cumulus height variation" (0.0), with a floor that falls from 0.25 to 0.12 of the span as the
  variation rises, so a weak cell is a small puff. "Cumulus tower spread" (0.045; not in `SKY_LITE`) adds a
  km-scale field variation to each cell's height factor and lets tops reach up to 1.7 × "Tower top" (capped at the
  type's span), giving one cloud mass a skyline of separate heads at varied heights. "Cumulus head width" (0.52)
  flattens each cell's top toward a plateau so towers carry heads wider than their stems. The strength a column
  needs to reach height \( \zeta = z/T \) is parabolic about the cloud's widest point (0.55 to 0.65 of T): more at
  the base (scaled by "Top-heavy", 0.0, for tall cells only) and \( 1 + 0.5 \) × "Cumulus top headroom" (0.6) at
  the top, past what a column has, so tops are shaped by the field and lobes rather than cut flat. Shallow cells
  (thinner than ~350 m in full, fading out by ~900 m; convective, not deep convection, a deck or a storm mass) use
  **shallow cumulus heaps** ("Shallow cumulus heaps", 1.0): their widest point sits at 0.12 of height for a flat,
  crisp base, their strength requirement scales to 0.5 at the top so outlines slope inward upward, and they deepen
  by "Shallow cumulus depth" (0.8: ×1.8). The column's strength is capped by the cells' own dome with a smooth
  minimum.
- **Turrets, thermal bubbles and core.** Every convective low cloud (cumulus fully, stratocumulus by half) adds a 3D
  turret field from the storm shape volume read at 2× ("Cumulus turrets", 0.41), stretched upward by
  \( 1 / (1 - \text{stretch}) \) ("Turret stretch", 0.25), leaned downwind ("Turret lean", 0.0), with positive
  excursions grown ("Turret skew", 0.5). Thermal **bubbles** (the billow shape volume's R channel, read with the
  turret fetch and warped by "Cumulus bubble warp", 130 m) replace single-dome clouds with clusters of stacked
  sub-cells: the margin becomes \( (\text{dome} + x \cdot \text{bubbles}) / (1 + x) \) ("Cumulus bubbles", 0.63;
  "Bubble relief", 0.22), fading out past a ~1 km footprint. A finer read 4× smaller (used at 3× distance scale)
  adds small bubbles over the big ones' surfaces ("Bubble hierarchy", 2.7), with big bubbles giving way to fine
  ones on clouds under ~1.8 km thick ("Bubbles follow cloud size", 0.51) and fading toward the base ("Bubble base
  flatness", 0.24). "Cumulus core" (0.49) blends the margin back toward the envelope deep inside a mass so big
  cumulus keep solid cores while their skins keep the bubbles.
- **Stratiform profile.** `e − 1.2 · smoothstep(0.3, 1, z / zTop)`: a flat base and a lumpy top. A deck's
  thickness and base follow a km-scale variation (`deckVar`, from the closed cells and Perlin), so a thicker
  part hangs lower and an overcast seen from below shows texture in the light it transmits. A deck type other
  than stratus is shaped as cells where coverage is low (fading over 0.25 to 0.65), so a broken deck is shallow
  cumulus rather than a smooth lens a few hundred metres thick; placement is unchanged.
- **Lobes.** Worley/billow octaves of the shape volume, in field units: cauliflower lobes, overhangs and necks.
  Decks use "Lobes (3D)" (0.2), × 2.4 on stratocumulus. On convective types the strength runs with height from
  "Cumulus lobes (bottom)" (0.39) to "(top)" (0.14), multiplied by 2.5, and varies by region by "Lobe variation"
  (0.29). Lobes fade at large footprints and are damped near the base by "Base flatness" (1.0).
- **Lobe lift.** As a margin alone the lobes move a dome's top by tens of metres, because the profile is steep
  there. To first order they also **lift** a convective cloud's upper surface by 900 m × their strength, at most
  0.7 of the cell's own thickness (a small cloud has small lobes), and a deck's top by up to about 100 m.
- **Big lobes.** Deep convection, and at 0.7 any convective cloud thicker than about 1.2 to 3.5 km, reads the
  storm-scale volume at twice its coordinates ("Storm feature size", 30), × 2.5, carrying cumulus-scale lobes on
  their crowns at "Storm billow lobes" (1.8) for deep convection (fading back to "Storm cumulus fine lobes", 0.33,
  25–100 km away), while non-deep clouds keep "Storm cumulus fine lobes".
- **Break-up.** In a cloud's lowest part the lobes are read at one fixed height above the base, extruded straight
  down, so they can cut a shallow cloud through to its base into flat-bottomed puffs; and a shallow cloud is
  carved in proportion to its own strength. Both scale with "Cumulus break-up" (0.33).
- **Storm mass and cloud inside storms.** Where the map types deep convection past congestus (a tropical cyclone's
  central dense overcast), the low field draws one **storm mass** ("Storm mass", 0.62) reaching up to its
  tropopause top under the high ice sheet; within ~1 radius of maximum wind of a hurricane eye, every cell becomes a
  tower rising 4 km higher around a fluted stadium eye widening upward from 0.85 to 1.2 eye radii ("Hurricane
  eyewall", 0.56; "Hurricane fill", 1.0; "Hurricane smoothing", 0.77; "Hurricane eye cloud", 0.51). The cumulus
  inside a storm object (within tower radius + half "Storm cumulus reach") and a tropical storm's mass are shaped
  by "Storm tower height" (0.28), "Storm fullness" (0.28), "Storm overhang" (0.43) and "Storm puffiness" (0.41).
- **Base.** \( g_\text{base} \) curls the base up toward the cloud's edge, so there is no square corner. The
  underside's relief is the [natural base's](#natural-cloud-bases); "Base roughness" (0.0) adds bumps by the lobes of
  up to about 2.2 × an amplitude of 40 m (cumulus) to 220 m (stratus), one value for the whole globe.
- **Surface.** `Ph = clamp(m · k + p) · smoothstep(0, 60 m, height above the bumped base)`. The ramp's slope k is
  "Surface hardness" (0.5) × "Cumulus edge" (1.6) divided by the cell's strength on convective cloud, so a small
  cell reaches full density over its own smaller margin, as white and hard-edged as a large one; it steepens about
  the level the erosion cuts at (offset p), so the cloud's outline stays where it was.

### Natural cloud bases

"Natural cloud bases" (`natural_bases`, 0 to 1, default 1) makes a low cloud's underside follow the cloud's condition.
Three parts, all part of the field, so the view march, the light march, the clipmap and the shadow volumes agree:

- **Level** (`cv2NatLevel()`, shared by `cv2LowA()` and `cv2FarColumn()`). A convective cloud stands up to 68 m above
  or below its region's level, base and top together, varying over 1 to 8 km so that neighbours share a level. Where it
  rains the base alone sinks by up to 180 m: rain cools and moistens the air under a cloud.
- **Relief.** The underside is raised, never lowered: about 130 m on a fresh cumulus, 300 m on a deck, 450 m under
  rain, varied by region, and at most 0.35 of the cloud's depth. There is none on weak cells and none at a cloud's thin
  rim, where it would move the outline inward and lose cover. A deck takes smooth Perlin waves only; Worley lumps would
  hang from it as round pouches. Because the relief only raises, the base height stays the cloud's lowest point, which
  the density clipmap's base band relies on.
- **Patchy water.** The extinction is multiplied by a lognormal factor over 200 to 800 m with its mean kept, fading out
  by a 1 km footprint. Most of the light and dark seen on an underside comes from this, not from the relief: brightness
  under a deck follows the optical depth overhead, and relief alone leaves the plates smooth.

Storm clouds and the light tiers do not have it. Clouds lit from high above at midday change little.

!!! warning "Invariant"
    The CPU's bounds on the low field (`shell.x`, the top bound) carry the level's numbers by hand. A larger spread in
    `cv2NatLevel()` needs the same change in `fillCloudsV2Params()`, or clouds are cut flat at the bound.

### Density, erosion and edges

- **Base density:** `d = Ph · mix(0.75, 1, shape.r)`.
- **Erosion** (when `detailAmt ≥ 0`): the detail volume is read through a small distortion by the shape
  volume (and blended with the storm-scale detail for deep types). Its value fades with distance **toward its
  mean (0.45)**, not toward zero, so erosion keeps its average strength at every distance and only its texture
  fades. The fine octave's share rises close to the eye (below an 80 m footprint). Near the base it bites lumps
  (wispy); higher up it bites the cracks between them (billows). The strength is the type's erosion × "Erosion
  detail" (0.17), varied by region by "Erosion variation" (0.24), reduced to "Interior erosion" (0.41) deep inside
  dense cloud (full erosion holes the interior), and × "Storm erosion" (0.054) on deep convection. Cumulus bases keep
  less of it, so bases read flat.
- **Wisps.** "Cumulus wisps" (0.21) raises the erosion 1.7× and releases the edge sharpening on weak cells (`e`
  under 0.05 to 0.3) and on the parts of formed clouds the shape volume's Perlin channel picks (a flank, a
  trailing shelf): evaporating edges are ragged, growing ones hard.
- **Shreds.** "Cumulus shreds" (`cumulus_shreds`, 1) tears weak cells (`e` under 0.3; at 2, under 0.8) with lumps of 17 to
  340 m from the shape and detail volumes, after a density boost that keeps the cover. The bubbles of a weak cell
  stand outside its dome and the ordinary erosion takes about 12 percent, so without the shreds a small or dissolving
  cumulus is a smooth egg. A storm's own cloud is left alone.
- **Edge sharpness:** after erosion, `d` is multiplied by "Edge sharpness" (2.3) and clamped at 1; the gain
  rises up to 3× as the footprint falls from 80 to 8 m (a near cloud is otherwise a soft, out-of-focus blob) and
  relaxes toward 1 as the footprint grows past 150 m, so unresolved surfaces are not hard cut-outs.
- **Final:** `d` grows with height (cloud water, plus an adiabatic profile `×(1 + 2 body (h/1 km)^(2/3))` from
  "Cumulus body", 0.81) and with precipitation loading at the base, then
  \( \sigma = d \cdot \text{type extinction} \cdot \) "Density" (1.0). Density decides how dark an underside can be: at
  half of it a small cumulus is too thin to have a dark base, and above 1.5 nothing more is gained.
- **Lobe occlusion.** The lobe value is also kept for the lighting: `ambient` (and toward the base `msBright`)
  is scaled by "Lobe occlusion (sky light)" ([march](march.md#sky-light)).

### Rain shafts

Below a cloud's base, where the map precipitates and a cloud body is drawn over the column, the low layer returns
rain instead of cloud:

```text
rate    = max(rain · smoothstep(0, 0.08, mBase) · coreShare · smoothstep(0.3, 0.8, e) · mix(0.4, 1, convective),  rainCore)
σ_rain  = rate · shaft · 0.0012 · (1 + rainCore)
```

`mBase` is the cloud body's margin at its base before the lobes (sub-pixel footprints of 300–2000 m keep the mean),
so rain falls only under drawn cloud bodies rather than in clear gaps between cells; on convective types, "Showers
from cores" (0.34) concentrates weather-map rain under strong cells. `shaft` is the shape volume read in a frame
compressed 85 percent vertically (streaks that fall) and slanted downwind below the base, read 1.5 mips coarser so
curtains are soft; sub-pixel curtains fade to a mean of 0.45. There is no fractus (scud) band below raining bases.
`rainCore` (`gCv2RainCore`) is heavy rain under each dominant tower's body, set by the tower search up to
`kCv2RainCoreUpM` (6000 m) over the Cb type base and terminated in `cv2LowA()` at the 400-m rain floor over the
field's drawn base (`gCv2BaseLow`), so rain meets the drawn cloud bottom with no clear gap. Rain carries its share
in `f.rain`. The shell floor drops to 0 m whenever rain, fog or ice fog is enabled, so rain reaches the ground.
How rain is seen is in [Weather](weather.md#rain-shafts).

## The mid layer: altocumulus and altostratus

`cv2MidSigma()` adds an independent layer so clouds overlap in altitude.

- **Lens.** Base 3.0 to 5.6 km plus 0.8 × the ground, thickness 450 to 1200 m × "Mid layer thickness" (1.0),
  from the cluster Perlin stretched to ±2 σ (read raw it would be one flat sheet). The base and top **wander** by up
  to ±450 m over a few km (the shape volume at the layer's own period, already read for the cloudlets): with only
  the cluster-scale height the sheet is flat over the tens of km a view along it crosses, and seen edge-on from near
  its height its top and base line up into a straight strip across a storm.
- **Mid-level wisps.** "Mid-level wisps" (1.0) adds a lower mode at 1.5–2.5 km AGL where low cover is broken,
  reading the shape volume on a ground-fixed anchor with Earth's axis squeezed ×0.4 (~2.5× longer east-west at the
  equator).
- **Orographic wave lenses.** `cv2OroField()` modifies the mid layer over terrain relief ("Orographic clouds", 1.0;
  "Ridge wind", 0 = 2.5 × evolution wind; "Ridge wind from", -1 = auto; key `oro_moist`, 0.75): streamlines lift
  over ridges (mip 1.2 over mip-2.8 massif) and form standing lee waves (wavelength \(2\pi U / N\)), lifting cloud
  over crests and thinning it in troughs. Where two slow ~1500 km regional waves open the condensation gate (about
  a fifth to a third of land at a time) and lift passes the threshold, the layer condenses into separate 10–20 km
  almond-shaped lenses (modulated by cluster Perlin, mid shape volume, and closed-cell Perlin, density ×3.5 Ac). A
  lens sample flags itself with a negative deck share so lighting marches its own top/base path.
- **Regime.** Where the cluster field (blended with the closed-cell morphology) crosses a threshold biased by
  coverage over about 80 km ("Layer spread", 0.42: 0 ties it to the low cloud below, 1 spreads it over whole
  systems) and by "Mid layer cover bias" (0, in standard deviations of the regime noise), scaled by "Mid layer
  (Ac/As)" (0.6). "Mid layer field size" (2470.59 km) replaces most of the cluster field with the regime's own noise
  at that size on the flowed sphere (0 = patches). It fades in with coverage and is never switched on by `cov > 0`
  alone, because the source map is a JPEG whose 8 × 8 blocks hover around the clear threshold.
- **Forms.** Altocumulus cloudlets (the shape volume at "Mid layer period", 5300 m) where the low cloud is
  broken; a translucent altostratus sheet where it is stratiform. On the altostratus share "Altostratus veil"
  (`altostratus_veil`, 1) reduces the shaping noise to a fifth, so the sheet is one smooth, faintly fibrous veil; the
  cloudlets' noise at full strength would cut it into a field of broken cloudlets. Past a 400 to 3000 m footprint cloudlets
  become a haze of their area fraction, drawn from the closed-cell morphology.
- **Storms and moats.** It gives way wherever towers stand (1.15 × tower radius) and over any clear moat ring
  ("Storm clear moat", 0.0; width 12 km, feather 0.6, frequency 0.5), where both the weather bake lowers low
  coverage and the mid layer clears.
- Extinction 0.035 (Ac) or 0.004 × "Altostratus density" (2.5) (As), × "Mid layer density" (0.72).
- **Shadow.** The layer's share of the extinction is `f.soft`. The shadow it casts on other cloud (in the light
  march and the Sun transmittance volume) counts only "Mid layer shadow" (0.3) of it: a sheet crossed at a grazing
  Sun is an optical depth of tens along a light march, which draws a hard horizontal shadow line across every
  cumulus rising through it.

## The high layer: cirrus, cirrostratus, cirrocumulus

`cv2HighSigma()` draws optically thin ice (\( \tau \) about 0.1 to 3) at about 0.74 of the local tropopause.

- **Regime.** Two octaves of Perlin at "Cirrus field size" (3700 km), in a frame displaced by the low flow ×
  "Cirrus flow" (3.3), biased toward the coverage of the surrounding weather systems (mips 2 and 4): cirrus
  lives with fronts and convective outflow. "High layer amount (Ci/Cs/Cc)" (1.3) scales it; above 1 it widens
  the regime.
- **Fibres and hooks.** `cv2IceFibres()` builds cirrus from tufts (Perlin fBm stretched ~3:1 along the jet and
  thresholded into patches with clear gaps) carrying ridged filaments (the same fBm stretched ~40:1 and ridged
  across its median, "Cirrus fibres", 1.0), deflected round each tuft's head into uncinus hooks with dense heads
  and quadratically sheared fall streaks ("Cirrus hooks", 1.0). The along-wind period ("Cirrus fibre period",
  23438.9 m, stretched by "Cirrus stretch", 13) divides the equator a whole number of times so there is no
  antimeridian seam.
- **Cirrus flow map.** Fibres move eastward at "Cirrus wind" (30 m/s) and ride a two-phase flow map driven by an
  analytic jet-level wind (`shaders/include/wind_field.glsl`: zonal belts, Rossby waves, mesoscale eddies). Each
  phase renews every "Cirrus flow window" (2.0 h; 0 = off) with cross-fade share `cirrus_flow_blend` (0.15).
- **Direction warp.** "Cirrus direction warp" (0.5) displaces the across-wind coordinate by five waves of whole
  counts round the globe (no seam), so the streaks' heading swings (rms slope about 0.7 × the value) over 600 to
  5700 km, their spacing breathes, and the bundles break into patches. Without it every streak runs along the
  flowed parallels, one set of stripes from orbit.
- **Other forms and hurricane CDO sheet.** Cirrostratus veils where the map is stratiform; cirrocumulus patches
  by a cluster channel. Over a tropical cyclone's CDO, the ice sheet follows the spiral arms out to ~1.45 CDO radii,
  notched between them and fraying into spiral streaks with a ±200 m top spiral ripple ("Hurricane sheet swirl",
  0.67).
- **Distance and inside views.** Fibres far below a pixel become a banded haze; from inside the layer (view
  footprint under 20 m) they become the layer's mean haze, since an observer in cirrus sees a soft veil.
- **Interactions.** It gives way under anvil shields, which are the high cloud around a storm. No erosion is
  applied, and it sets `thin`, which makes the march light it cheaply. In shadow bakes and the light march it
  counts at 20 percent of its extinction (delta-scaled ice, [march](march.md#phase-functions)).
- Extinction 0.0008 (Ci), 0.0003 (Cs) or 0.0016 (Cc) × "High layer density" (0.32).

## Cumulonimbus towers

Deep convection is drawn from discrete **storm objects**. "Storm type" decides what gives a storm its shape: a recording
of a simulated storm (the default), a map of growing cumulus towers, both, or the formula shapes described here
([Storms: storm types](storms.md#storm-types)). Whatever the type, the storm is a surface margin that joins the low
layer's, and the lobes, erosion and light are the low layer's own. The formula shapes are what "Simple" draws, what a
computer without the storm library falls back to, and what the anvil plates of squall lines and the towers around a
cyclone's eye are made of.

Towers and anvil plates are carried in the GPU storm
buffer and binned so a sample loops only over towers whose reach touches it ([Storms: towers](storms.md#towers)).
With `storm_unified` at 1 (default), `cv2StormGeom()` computes a surface margin for towers and anvil plates so
`cv2FieldLow()` shapes them through the same billow lobes and erosion as cumulus; with `storm_unified` at 0,
`cv2ColumnSigma()` draws towers directly. With "Cb columns" at 0 the tower layer is off and a storm is tall congestus.
Around a hurricane eye, the storm mass draws the eyewall while the ring of eyewall tower objects remains for rain,
lightning and the weather bake.

```text
 lid (tropopause − 250 m)  ┌───────── flared head = the anvil ─────────┐   ← overshooting dome (some towers)
                           └───┐                                     ┌──┘
                               │   waist (Cb waist × radius)        │
                               │                                      │
 base (900 m + ground)     ────┴──── base radius (Cb tower radius) ──┴────   storm cumulus around it
```

**Shape of a tower.**

- **Radius.** "Cb tower radius" (20 km) × 0.7 to 1.3 by the tower's size, × 0.8 to 1 by its strength, × 0.75 to 1
  by its role (the dominant tower of a storm cell 1, its flanking towers 0.7 and 0.5).
- **Height.** A weaker tower is shorter, not thinner: its top sinks from 300 m under the lid at full strength to
  its base, so a tower rising or decaying through its lifecycle grows or settles into the cumulus.
- **Anvil-reaching towers only** (the dominant tower at full strength) get the waist ("Cb waist", 0.89), the head
  flare under the lid ("Cb head flare", 1.1, × the storm's own anvil factor, flared over a band
  \(1.5 \times \text{"Anvil thickness"} + \text{"Anvil hang"}\) under its top and joined to adjacent heads by smooth
  union), downwind head drift ("Cb head drift", 7.9 km, × the storm's drift factor) and, on about a third of them,
  an overshooting dome up to "Cb overshoot" (0.0 km default) above the lid.
- **Outline.** It bulges into turrets (3rd and 5th angular orders, turning with height, within about 23 percent so
  the reach still covers it). The top rounds off over 1.5 km (anvil-reaching) to 3 km (others), and a head stays
  about 300 m inside the lid unless it overshoots. The tower leans downwind by "Tower lean" (0.15 m per m of height).
- **Lobes.** Storm-scale lobes ("Cb lobes", 0.068), with the head's own strength "Cb head lobes" (0.12) × (1 + 1.5 ×
  "Anvil puffiness"), plus the cumulus-scale lobes on their crowns as a displacement of up to 500 m × "Cb tower
  fine lobes" (0.5). The surface ramps in over about 250–300 m whatever the tower's size; a head's edge over up to
  another 500 m × puffiness, since its ice thins out over a few hundred metres.
- **Anvil puffiness.** "Anvil puffiness" (0.47) keeps the flared head's lobes and raises its top by them,
  "Anvil top lift (m)" (430) × the lobes, upward only: troughs dug into the top read as holes. The erosion stays
  faded on the head's top, where its cracks read as rock. At 0 the heads are smooth plates.
- **Erosion.** Storm-scale detail × "Storm erosion" (0.054), biting the cracks between lumps on the surface.
- **The lobes flow with the tower.** The towers read the storm shape volume at a wind-free anchor, displaced
  against a flow that runs up the stalk and, in an anvil-reaching tower's head, outward from its axis: the
  updraft spreading under the lid. Two phases half a cycle apart are cross-faded (the flow-map trick), so the
  displacement never exceeds 0.35 of the volume's period and never pops. The flow runs at 1.5 × "Wind": a cycle
  is about 28 minutes at 8 m/s and a 93 km storm period. Read at the global wind's anchor instead, the lobes
  would slide along one fixed direction through towers that stand still, and sink down the columns wherever that
  direction points downward. The towers' erosion detail is wind-free too; the low layer's lobes still slide along
  the wind.
- **Height share for lighting.** `hf` counts from the field's drawn base (`gCv2BaseLow`; negated in the rain core
  below it, `abs` in the body). In an anvil-reaching tower's head it restarts in the head's own band (0 at 70
  percent of the tower's height), so the overhang's underside is lit from below as a cloud's base is: by city
  light, the ground bounce and the ambient from below. The restart is weighted by how far the head has flared
  out past its trunk at that height, `smoothstep(0.02 Rc, 0.1 Rc, dF)` with `Rc` the tower's radius and `dF` the
  trumpet's added radius (0.4 to 2 km at the default 20 km radius). The flare starts above 70 percent of the
  height (at about 73 to 77 percent for a 12–14 km tower at the default anvil hang), and the trunk under it keeps
  the tower's own height fraction: with `hf` 0 there, the lighting would take a band of the trunk for a cloud base
  with nothing under it, and a city would light a flat ring right round every tower at night.

**Outputs** (`CV2Col`): `sigma` (× "Cb columns", 1.7), `topH` (the tower's top over this point, so the deck shadow
term is local), `prox` (proximity to a tower's edge), `near` (under a dominant head, where the anvil hangs lower),
`storm` (tower strength, used by the mid and high layers to give way), and the rain core.

### Storm cumulus

Away from towers a region the map types as deep convection is capped at the ordinary cumulus top. Within "Storm
cumulus reach" (31 km) of a tower's edge, the low layer's tops rise toward "Storm cumulus top" (12 km), varied by
region by ± "Storm cumulus variation" (0.62). With any storm type but Simple these are smaller: the tower radius is
taken as 6 km, the reach is at most 12 km and the top at most 4.5 km, because such a storm brings its own trunk and only a
field of growing cumulus leads up to it. The proximity is computed at every height, including below the tower
base, so the low tops do not step there. Such tall cumulus uses the coarse cells ([deep cells](#placement-where-cloud-is)).

### Anvil shields

With `storm_unified` at 1, `cv2StormGeom()` includes each storm's anvil **shield** (a lens under the lid where
presence passes 0.5, thickness `"Anvil thickness"` × `(presence - 0.5) / 0.5` + `"Anvil hang"` under a head) as a
continuous, hole-free plate carved through the cumulus field (keeping 40% of lobes at the lid), while
`cv2AnvilSigmaP()` draws the thin ice veil beyond the plate (frayed outline and cyclone outflow cirrus) at coarse
steps without a light march. A storm's shield forms once as its first tower reaches the lid, holds while fed and
lingers after ([Storms: anvil shields](storms.md#anvil-shields)); single-cell anvils are controlled by
"Single-storm anvils" (2: all cells). Density × "Anvils" (0.42), thickness "Anvil thickness" (0.05 km), hang
"Anvil hang" (2.8 km). The cirrus layer gives way under it.

## Debug views

Set `clouds_v2.debug_view` (Clouds tab, or harness `set`). The field-related views:

| View | Shows |
|---|---|
| 4 | the weather cube where the ray enters the shell: R coverage, G type, B precipitation |
| 7 | optical depth per layer: red low (with rain), green mid, blue anvils and towers, white high |

View 7 is the first thing to check when a cloud artifact has an unknown owner. The march and temporal views are
listed on their pages.

## Settings

All keys are under `clouds_v2` unless shown otherwise. The Clouds tab holds the field; the Weather tab holds
storms and weather evolution.

**Clouds tab, "Coverage & layers"**

| Label | Key | Default |
|---|---|---|
| Map coverage gain | `coverage` | 0.75 |
| Map clear below | `cover_clear` | 0.0 |
| Map overcast above | `cover_full` | 0.54 |
| Density | `density` | 1.0 |
| Weather warp (km) | `weather_warp_km` | 100 |
| Flow warp (curved systems) | `flow_warp` | 0.073 |
| Flow scale (km) | `flow_period_km` | 6693.213 |
| Layer spread (mid/high) | `layer_spread` | 0.42 |
| Mid layer (Ac/As) | `mid_amount` | 0.6 |
| Mid layer density | `mid_density` | 0.72 |
| Altostratus density (x) | `altostratus_density` | 2.5 |
| Mid layer thickness (x) | `mid_thickness` | 1.0 |
| Mid layer field size (km, 0 = patches) | `mid_field_km` | 2470.5884 |
| Mid layer cover bias | `mid_cover_bias` | 0 |
| Mid layer shadow | `mid_shadow` | 0.3 |
| Altostratus veil | `altostratus_veil` | 1 (0–1) |
| Small cumulus | `small_cumulus` | 0.0 (0-0.3) |
| Map drift (1e-6) | `clouds.drift_rate` | 6.5e-6 |
| Wind (m/s) | `wind_mps` | 8 |
| Cloud base condensation level | `base_lcl` | 1.0 |
| Cloud base cell spread (m) | `base_cell_m` | 120 |
| Cloud base regional spread | `base_regional` | 1.0 |
| Mid-level wisps | `mid_wisps` | 1.0 |
| Orographic clouds | `oro_amount` | 1.0 |
| Ridge wind (m/s, 0 = auto) | `oro_wind_mps` | 0 |
| Ridge wind from (deg, -1 = auto) | `oro_wind_dir_deg` | -1 |

**Clouds tab, "Shape"**

| Label | Key | Default |
|---|---|---|
| Erosion detail | `detail` | 0.17 |
| Edge sharpness | `edge_sharpness` | 2.3 |
| Lobes (3D) | `wobble` | 0.2 |
| Tower lean | `lean` | 0.15 |
| Surface hardness | `column_edge` | 0.5 |
| Interior erosion | `interior_erosion` | 0.41 |
| Erosion size (m) | `detail_period_m` | 552.94116 |
| Erosion variation | `erosion_variation` | 0.24 |
| Lobe size (m) | `shape_period_m` | 2700 |
| Lobe variation | `lobe_variation` | 0.29 |
| Base roughness | `base_roughness` | 0.0 |
| Top-heavy (cumulus) | `top_heavy` | 0.0 |
| Tower top | `tower_top` | 0.43 (0.3-0.95) |
| Base flatness (cumulus) | `base_flatness` | 1.0 |
| Cumulus lobes (bottom) / (top) | `cumulus_lobes_bottom` / `_top` | 0.39 / 0.14 |
| Cumulus height variation | `cumulus_height_variation` | 0.0 |
| Cumulus break-up | `cumulus_breakup` | 0.33 |
| Cumulus top headroom | `cumulus_top_headroom` | 0.6 |
| Storm cumulus fine lobes | `storm_cumulus_fine_lobes` | 0.33 |
| Cb tower fine lobes | `cb_fine_lobes` | 0.5 |
| Cumulus wisps | `cumulus_wisps` | 0.21 |
| Cumulus shreds | `cumulus_shreds` | 1 (0–2) |
| Natural cloud bases | `natural_bases` | 1 (0–1) |
| Cumulus clustering | `cumulus_clustering` | 1 (0–1) |
| Cumulus turrets / stretch / lean / skew | `cumulus_turrets` / `_turret_stretch` / `_turret_lean` / `_turret_skew` | 0.41 / 0.25 / 0.0 / 0.5 |
| Cumulus body / edge | `cumulus_body` / `cumulus_edge` | 0.81 / 1.6 |
| Showers as cells / from cores | `showers_as_cells` / `showers_from_cores` | 0.19 / 0.34 |
| Cumulus bubbles / relief / warp | `cumulus_bubbles` / `_bubble_relief` / `_bubble_warp` | 0.63 / 0.22 / 130 |
| Bubble hierarchy / cloud size / base flatness | `cumulus_bubble_hierarchy` / `_size` / `_base` | 2.7 / 0.51 / 0.24 |
| Cumulus tower spread / core / head width | `cumulus_tower_spread` / `cumulus_core` / `cumulus_head_width` | 0.045 / 0.49 / 0.52 |
| Shallow cumulus heaps / depth | `cumulus_heaps` / `cumulus_heap_depth` | 1.0 / 0.8 |

**Clouds tab, "Cirrus (high layer)"**

| Label | Key | Default |
|---|---|---|
| High layer amount (Ci/Cs/Cc) | `high_amount` | 1.3 |
| High layer density | `high_density` | 0.32 |
| Cirrus field size (km) | `cirrus_field_km` | 3700 |
| Cirrus flow (x low flow) | `cirrus_flow` | 3.3 |
| Cirrus stretch | `cirrus_stretch` | 13 |
| Cirrus direction warp | `cirrus_direction_warp` | 0.5 (0-1.2) |
| Cirrus wind (m/s) | `cirrus_wind_mps` | 30 |
| Cirrus fibre period (m) | `cirrus_period_m` | 23438.914 |
| Cirrus fibres / hooks | `cirrus_fibres` / `cirrus_hooks` | 1.0 / 1.0 |
| Cirrus flow window (h) | `cirrus_flow_window_h` | 2.0 |

**Clouds tab, "Noise scales"** (the far-layer rows are on [the temporal page](temporal.md#settings))

| Label | Key | Default |
|---|---|---|
| Mid layer period (m) | `mid_period_m` | 5300 |
| Cell period (m) | `cell_period_m` | 32000 |
| Cluster period (m) | `cluster_period_m` | 256000 |
| Morphology (orbit) | `morph_orbit` | 0.8 |
| Imagery share | `imagery_share` | 0.5 |
| Morphology period (km) | `morph_period_km` | 320 |
| Far-field sharpness | `far_sharpness` | 0 |

**Weather tab, "Storms (cumulonimbus)" & "Storm objects"** (other storm-object rows, "Anvils", "Anvil thickness" and "Anvil hang" are on [the storms page](storms.md#settings))

| Label | Key | Default |
|---|---|---|
| Cb columns (0 = none) | `cb_columns` | 1.7 |
| Cb tower radius (km) | `cb_radius_km` | 20 |
| Cb waist (x radius) | `cb_waist` | 0.89 |
| Cb head flare (x radius) | `cb_flare` | 1.1 |
| Cb head drift (km) | `cb_head_drift_km` | 7.9 |
| Cb lobes / Cb head lobes | `cb_lobes` / `cb_head_lobes` | 0.068 / 0.12 |
| Anvil puffiness | `anvil_puffiness` | 0.47 |
| Anvil top lift (m) | `anvil_lift_m` | 430 |
| Cb overshoot (km) | `cb_overshoot_km` | 0.0 |
| Storm cumulus top (km) | `cb_cumulus_top_km` | 12 |
| Storm cumulus variation | `cb_cumulus_variation` | 0.62 |
| Storm cumulus reach (km) | `cb_cumulus_reach_km` | 31 |
| Storm feature size | `storm_scale` | 30 |
| Storm erosion | `storm_erosion` | 0.054 |
| Storm billow lobes | `storm_billow_lobes` | 1.8 |
| Storm clear moat / width (km) / feather / freq | `storm_moat` / `_width_km` / `_feather` / `_frequency` | 0.0 / 12 / 0.6 / 0.5 |
| Storm mass / tower height / fullness / overhang / puffiness | `storm_mass` / `_tower_height` / `_fullness` / `_overhang` / `_puffiness` | 0.62 / 0.28 / 0.28 / 0.43 / 0.41 |
| Hurricane rotation / winding / blend | `hurricane_rotation` / `hurricane_flow_turns` / `hurricane_flow_blend` | 0.6 / 0.93 / 0.11 |
| Hurricane sheet swirl / eyewall / fill / smoothing / eye cloud | `hurricane_sheet_swirl` / `_eyewall` / `_fill` / `_smoothing` / `_eye_cloud` | 0.67 / 0.56 / 1.0 / 0.77 / 0.51 |

**Weather tab, "Weather evolution"**

| Label | Key | Default |
|---|---|---|
| Weather evolution wind (m/s) | `evo_wind_mps` | 8 |
| Weather growth / decay | `evo_growth` | 0.043 |
| Weather evolution window (h) | `evo_window_h` | 0.1 |
| Afternoon land convection | `evo_diurnal` | 0.6 |

**Weather tab, "Rebuild experiments"** (the field's row): "Lobe noise (0 cones, 1 caps, 2 billows)" `shape_lobes` 2.

"Cumulus shreds", "Cumulus clustering", "Natural cloud bases" and "Altostratus veil" are off on a phone, and the light
tiers' shaders (`SKY_LITE`) have none of them.

Without UI: `zero_cover_fade` (0.02), `oro_moist` (0.75), `cirrus_flow_blend` (0.15), `storm_unified` (1),
`storm_unified_scale_m` (4000), `storm_unified_ramp_m` (250), `storm_unified_lobes` (1), `far_keep_storms` (1),
`weather_tick_s` (10), `weather_one_face` (false: the A/B of the time-warp schedule), `weather_rect_bake` (true),
`weather_rect_levels` (5), `weather_rect_max_share` (0.5), `weather_rect_margin_deg` (12).

Every setting that changes what a pixel shows also invalidates the temporal history for a frame.

## Where in the code

- `shaders/include/clouds_v2.glsl` pulls the field together from four files:
    - `clouds_v2_params.glsl`: the `CloudV2Params` UBO (mirrored by `GpuCloudV2Params` in
      `src/simulations/SatelliteSim.h`, with `offsetof` asserts; keep the order);
    - `clouds_v2_samplers.glsl`: `cv2Pos()`, `cv2FlowDisp()`, `cv2MorphZ()`, `cv2BaseShift()`, `cv2ZeroCoverLift()`,
      `cv2OroField()`, `cv2CycFlowAt()` and the weather read helpers;
    - `clouds_v2_low.glsl`: `cv2LowA()`, `cv2FieldLow()`, `cv2FarColumn()`, `cv2NatLevel()` (natural bases),
      `cv2ClumpZ()`, `cv2Clump()`, `cv2ClumpK()` (cumulus groups);
    - `clouds_v2_layers.glsl`: `cv2Field()`, `cv2MidSigma()`, `cv2HighSigma()`, `cv2IceFibres()`, `cv2StormGeom()`,
      `cv2ColumnSigma()`, `cv2AnvilSigmaP()`, `cv2HighSelfSun()`.
- `shaders/include/cv2_storms.glsl`: the storm buffer the cells, towers and shields are read from.
- `shaders/include/wind_field.glsl`: analytic jet-level wind for the cirrus flow map.
- `shaders/cloud_v2_weather.comp`: the weather cube bake, its evolution and the storm stamp.
- `shaders/cloud_v2_noise.comp`: the noise volumes (modes 0, 3, 4, 5 for cones, caps, billows and billow erosion).
- `tools/make_cloud_morph.py`: the morphology texture.
- `src/simulations/SatelliteSimCloudsV2.cpp`: `createCloudsV2()`, `fillCloudsV2Params()` (anchors, drift, the low
  field's top bound, per-frame UBO), `weatherEvoPC()`, `recordWeatherEvolution()`, `createCloudMorph()`,
  `cv2SyncShapeVolume()`.
- `src/simulations/SatelliteSim.cpp`: `cloudDriftPhase()`.
