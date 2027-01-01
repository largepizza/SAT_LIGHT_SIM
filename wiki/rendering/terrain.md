# Terrain

The ground is a ray-marched height field: a global elevation model (DEM) plus procedural detail that adds
ridgelines, gullies and rock relief the DEM is far too coarse to hold. This page covers the height function,
the water map, the march that finds the surface, and how land is shaded. The ocean surface has its own page,
[The sea](sea.md); the patterns drawn on the ground (cities, farms, solar parks, beaches) are on
[Cities, farms and solar parks](cities.md); the real elevation, pictures and streets fetched from the internet near the eye are on
[Streamed ground](streamed-ground.md); the air in front of the ground is
[Atmosphere and sky](atmosphere-and-sky.md).

## Overview

One height function, \( H = \text{DEM} + \text{water} + \text{detail} \), is evaluated across the raster pass, the depth
passes, and the sky pass. They agree on where the surface is because they call the same height code with the same
level of detail:

```mermaid
flowchart LR
  R["terrain_raster.vert/.frag<br/>polar mesh (< 30 km)"] -->|tdRasterT| H["scene_depth.comp<br/>half-res pass"]
  Q["scene_depth.comp<br/>quarter-res pass (mode 0)"] -->|seed + eye ground| H
  H -->|sceneDepthImg| S["sat_sky.frag<br/>shading (+ march or refine)"]
  R -->|tdRasterT| S
  H -->|sceneDepthImg| C["clouds, beams,<br/>flare sources"]
```

The half-resolution result, `sceneDepthImg`, is the frame's shared depth: every volumetric march and
occlusion test stops at it. Below 30 km eye altitude, the polar raster pass (`terrain_raster.vert`/`.frag`) provides
either a conservative seed or the true surface directly, and `sat_sky.frag` resolves and shades the terrain hit.

With "Real elevation, streamed" on (the default on Windows and in the browser) fine elevation tiles take the place of the DEM
and of the procedural detail near the eye, as far as they have arrived. What this page says of the DEM and the octaves then
holds for the ground farther out, for places without tiles, and for a machine without a connection.

## The DEM

`assets/textures/earth_elevation.png` is a land-only elevation map, 14999 x 7500 texels of R8 (about
2.67 km per texel, about 35 m per 8-bit step). It is **not** ETOPO1 and holds no bathymetry.

| Pixel value | Meaning |
|---|---|
| 0 - 14 | compression noise in ocean regions; treated as sea level |
| **15** | **the ocean / sea-level baseline** |
| 16 - 255 | land, linear above sea level |
| 255 | about 8848 m |

The one decode, in `shaders/include/terrain.glsl`, is

\[ h = \max\!\left(0,\; v \cdot 9000\,\text{m} - \tfrac{15}{255} \cdot 9000\,\text{m}\right) \]

with `kElevRange` = 9000 m and `kElevOffset` = 15/255 x 9000 = about 529 m.

!!! warning "Invariant: subtract the sea baseline"
    Every elevation read must subtract `kElevOffset`. Without it, sea-level land decodes to 529 m above the
    ocean sphere (which sits at exactly `R_EARTH`), and every coastline on Earth becomes a 529 m cliff.
    Pixel value 0 does not mean sea level. Use the decode in `terrain.glsl`; don't write a second one.

`kMaxTerrain` (9000 m) is the top of the terrain shell; nothing above it can be ground.

### Raw textures

The app does not decode the big single-channel PNGs at launch. `tools/make_raw_textures.py` writes them as
raw `.r8` files: a 16-byte header (`"SLR8"`, width, total height, first row, little-endian) followed by the
rows top to bottom, one byte per texel, values identical to the PNG. The DEM is split into
`earth_elevation_0.r8` and `earth_elevation_1.r8` to stay under GitHub's 100 MB file limit;
`8k_earth_specular_map.r8` is the 8192 x 4096 water mask. `readRawR8()` in
`src/simulations/SatelliteSim.cpp` reads them. The PNGs remain the source (re-run the tool after editing one)
and the logged fallback when a `.r8` file is missing. Decoding these PNGs with stb_image at launch is a
suspect in the machine freezes described in `docs/FREEZES.md`; PIL decodes them safely offline.

## Water: the water map

The "specular" binding (`earthSpecTex`) is the **water map**, an R8G8 image baked by
`tools/make_water_map.py` and interleaved at load from `earth_water_sdf.r8` and `earth_water_level.r8`:

| Channel | Holds |
|---|---|
| R | a smoothed signed distance to the shore: \( 0.5 + d / (2 \cdot 19.5\,\text{km}) \), \( d > 0 \) in water. `r > 0.5` therefore still means "water" to any consumer of a plain mask. |
| G | the surface level of the nearest water body, in DEM units (15 = sea level, decoded like the DEM) |

The bake takes the shoreline from Natural Earth 10 m land and lakes (public domain), rasterised at 16K between
60 S and 72 N; the distance field is averaged 2 × 2 down to 8K, so the zero crossing (the coast) is
sub-texel, about 1 km accurate. Outside that latitude band (ice shelves, sea-ice coasts) it uses the 8K mask.
To preserve narrow channels (1–2 px wide fjords, sounds, and estuaries) that a 2 × 2 average would lose, water
removed by a 3 × 3 opening at 16K is detected separately; wherever the DEM's footprint reaches sea level (15/255)
and the nearest water body is the sea, the 8K field receives a smooth Gaussian bump (`K_CHANNEL` 0.12 texel,
\(\sigma = 0.8\) texel, gain 2) so the channel stays water without creasing the shore ramp along texel edges. The
bake applies the same bump (`K_DUNK` 0.25) to coastal land texels where the DEM byte is 15, the nearest body is the
sea (within 3 texels), and the 8K day map is sea blue (\((b - (r + g)/2) / \text{luminance} > 0.22\)), leaving
green polders and deltas at DEM 0 as land. Each connected water body's level is the median DEM over its interior:
the DEM stores a lake's flat surface. Land texels carry their nearest body's level, so the shore code knows what it
meets. Natural Earth zips are cached in `build/ne_cache/`.

`waterAdjustHeight()` turns a DEM height and a water-map sample into the ground height:

- **Water** (\( d > 0 \)) returns its body's level, 0 for the sea. Levels below 1 m snap to exactly 0, so the
  open ocean is never a "lake" a few microns above the sea sphere.
- **Land within 3 km of a shore** (`kShoreBankM`) is banked up to at least the level, fading over those
  3 km, so no wall of water stands above a dip.
- **Land near the shore** is capped by a ramp rising 0.25 m per metre from the waterline (`kShoreSlope`),
  preventing the DEM's 35 m land baseline (16/255) from turning every coast into a step. Within 800 m of the shore,
  land is never lowered below `hS` (the DEM height at that point's shore above the water level, found down the
  distance field's gradient, faded to 0 at 800 m), preserving steep fjord walls while keeping flat beaches and polders
  on the ramp. On narrow land between two shores (the distance field's ridge, where its gradient vanishes and the
  shore found would jump from one side to the other) `hS` goes over to the land's own height above the level as the
  gradient weakens, so the plain 0.25 m/m ramp applies there: a spit or a ridge between a lake's arms meets the
  water on the ramp rather than keeping the raw DEM at the waterline, which in a canyon lake such as Lake Powell is
  spikes and walls hundreds of metres high. The cap lets go between 1.5 and 3 km inland (`kShoreRampM`), so a
  mountain rising from a lake keeps its slope.
- If the map was not baked (G = 0), water appears only where the mask says water and the DEM is below 160 m, at sea
  level.

**Coves and headlands.** The baked shore is a smooth curve at km scale. `tdShoreOffset()` moves the shoreline
by one octave of anchored 1024 m value noise, up to 700 m either way, only within about 1.1 km of the shore
and only with the detail on. It runs inside `tdDemAt()`, so every pass sees the same coast.

**Cost control.** The water map is fetched only where its mip 2 is non-zero, i.e. within about 15 km of
water. Near the observer (within 4 km) and near a shore it is filtered by hand from four `texelFetch`es,
because hardware filtering's 8-bit sub-texel weights step the shoreline every ~20 m.

A water point is marked by setting the regional height `hMip3` to `kTdWaterMark` (\(-10^4\)). That mark
turns the detail amplitude off there and lets a hit tell water from land.

### Storm surge

Near a tropical cyclone the sea rises and its shore moves inland (`tdSurgeAt()`, called inside `tdDemAt()`, with the
water adjustment `waterAdjustHeightSurge()`), so every pass that finds the ground sees the flooded coast.

- **The peak at the coast** (CPU, `weatherFillSeaParams()`, two cyclones in `cloud.surgeA/B`) follows the storm's
  wind over the last ~6 h, \( v = \max(v_\text{max}(t), 0.85\,v_\text{max}(t - 3\,\text{h}), 0.7\,v_\text{max}(t - 6\,\text{h})) \),
  since the sea needs hours to pile up and to drain:
  \( H = 1.2\,\text{m} \cdot ((v - 17)/16)^{1.4} \times (r_\text{max}/40\,\text{km})^{0.3} \) (the size factor clamped to
  0.5-2), at most 9 m, times "Storm surge". That is about 1.2 m at Category 1 (33 m/s), 3.3 m at Category 3 (50 m/s)
  and 6.4 m at 70 m/s; a wide storm pushes more water.
- **The field**, in the storm's frame in units of its radius of maximum wind: across the track a Gaussian about 1
  radius on the surge side (right of the motion north of the equator, left south of it), σ = 1.8 outward and 0.9
  toward the other side; along the track about the centre, σ = 4 ahead (the sea rises over the ~12 h before landfall)
  and 2.5 behind (it drains as the storm moves on). It reaches 10 radii.
- **The shelf.** Bathymetry is not available, so the flatness of the land around stands for a shallow shelf: the
  rise is × 1 where the DEM's mip-5 mean (about 85 km) is flat, falling to 0.45 over high land (40-500 m).
- **Only the sea rises** (water of level 0): it takes the rise, tapered to zero from 0.45 to 0.95 of the water map's
  reach offshore.
- **The shore moves inland** by the rise over the coastal plain's slope (that mean height over 40 km, clamped to
  0.25-20 m/km), at most 0.7 of the water map's reach (about 14 km), and only through the DEM's lowest land class
  (below 30-60 m): the 8-bit DEM cannot tell 2 m from 30 m, so the regional mean decides which coast is low. The
  coves follow the moved shore.

How the flooded sea is drawn is on [The sea](sea.md#storm-surge); the cyclones on
[Tropical cyclones](../simulation/tropical-cyclones.md). `SatelliteSim::surgeAtDir()` is the CPU mirror of the field
(harness `state` → `weather.surge_m`, the rise at the eye, and `weather.surge`). Cost: nothing away from a cyclone
(a uniform gate, then each storm's reach; the open sea past 0.975 of the map's reach is not evaluated); about 0.2 ms
of scene depth over a large flood at Medium. Not in `SKY_LITE` or `SKY_ENV`.

## The height function

`tdDemAt()` (`shaders/include/terrain_detail.glsl`) returns two things for a point:

- `h0`, the DEM height with the water adjustment;
- `hMip3`, the DEM at mip 3 (about 21 km mean), used for roughness, or the water mark.

The procedural detail `D` is then added: \( H = h_0 + D \).

### Precision: the anchored lattice

The detail is world-fixed: it never swims as the observer moves, anywhere on the globe. That needs care,
because an absolute ECEF coordinate (6.4e6 m) has 0.5 m float steps.

- The CPU (in double) passes the observer's sea-level point as an **integer 2048 m cell**
  (`terrainAnchorCell`) plus the offset inside it (`terrainAnchorRel`).
- Every shader point is built as `q`, its offset from the observer's sea-level point in the observer's ENU
  axes. Heights use `tdAltitude(q)` and `tdSphereOffset(q)`, which are written to avoid cancellation.
- Each octave's integer lattice offset is the anchor cell shifted left by the octave index, so lattices are
  exact integers at every scale.

!!! warning "Invariant: never form an absolute ECEF position in float"
    Any new noise or pattern on the ground must use the anchored lattice (`terrainAnchorCell` /
    `terrainAnchorRel`) and observer-relative `q`. A float ECEF coordinate swims and stretches.

**Exact DEM sampling near the observer.** Within 4 km (`kTdExactDemM`) the DEM is filtered by hand:
`tdDemTexel()` forms the texel coordinate from the CPU's observer texel (integer plus fraction, double
precision) plus the point's small local offset, and `tdDemBilinear()` blends four `texelFetch`es in float.
The float UV route resolves only about 2.4 m, and hardware bilinear of an R8 texture has 8-bit sub-texel
weights; together they build metre-high shelves on a steep wall seen from 10 m. Beyond 4 km, one hardware
fetch is used; the steps are far below a pixel there. The choice depends on `q` alone, so every pass makes
the same one for the same point.

### Value octaves

Eight octaves of 3D value noise on the sea-level sphere, cells from 2048 m down to 16 m, each with an
analytic gradient (`tdNoised()`). The hash is a two-round lowbias32; a single round correlates the lattice
along one direction and streaks the detail.

\[ D = \sum_k a_k \, \frac{n_k(p)}{1 + e \, |\textstyle\sum \text{slope}|^2} \]

The slope damping (after Inigo Quilez's "Elevated") keeps steep flanks smooth and lets fine detail gather on
ridges and in valleys: the look of eroded terrain without a simulation. `e` is "Detail erosion".

The octave-0 amplitude (`tdAmp0()`) is "Detail height" x "Terrain detail" x **roughness** x a coast fade
(`smoothstep(0, 80 m, h0)`), and zero on water. Near a lake the relief also fades in over the first 80 m above the
lake's own level, letting go over the 3 km bank (`kShoreBankM`), so the noise never digs a lake's bank below the
water beside it. `tdDemAt()` leaves that share in `gTdShoreK` and `tdAmp0()` reads it, so the two are called in that
order at the same point. Detail is skipped altogether on low, flat land such as deltas and
coastal plains where the octave-0 amplitude falls below about 4 cm (zero below 2 cm, eased in to 4 cm). Each further
octave is scaled by "Detail roughness" (the gain, default 0.5).

### Height clipmap

The value octaves for the terrain marches and raster pass are cached in a toroidal height clipmap
(`shaders/include/terrain_clip.glsl`, `shaders/terrain_clip_bake.comp`): 11 nested 1024 × 1024 levels around the
observer (level `j` stores the octaves at geometry LOD \(1\,\text{m} \cdot 2^j\), texel spacing `lod / 3`, on the
tangent plane at an anchor point). As the observer moves, only newly entered strips are baked; jumps and terrain or
launch-pad changes re-bake the full clipmap. Readers blend two levels with each octave's LOD weight, matching the
procedural height up to bilinear texel interpolation. Erosion octaves stay unbaked because their gullies crease at
pixel scale, and the shading normal's fine octaves stay procedural. In a build with streamed elevation the levels hold the
ground's height itself, erosion included, and there are 13 of them ([One reader](streamed-ground.md#one-reader)).

`clouds.terrain_clipmap` (default 1, no UI; 0 forces procedural shaders) controls the clipmap, which occupies 113 MB of
VRAM (46 MB R32F heights and 67 MB RGBA16F coarse surface and gradient for terrain shadows), or 317 MB with streamed elevation,
the stores for tiles and pictures included. The shader
variants with the clipmap bind 23 samplers and sampled images a stage (the clipmap's two, the 3D aerial-perspective LUT, the
pictures of the ground and the streets' three on top of 16) and, with the raster, 5 storage images (`tdRasterT`). GPUs below those
limits run the procedural shaders instead. Harness `state` reports
`observer.terrain_clip`.

**Roughness** (`tdRoughness()`) is the DEM's *signed* relief against the 21 km mean, plus elevation:

\[ r = \text{clamp}\big(0.12 + 0.88\,\text{ss}(-250, 450, h_0 - h_{\text{mip3}}) \cdot (0.35 + 0.65\,\text{ss}(400, 2500, h_0)),\; 0.06,\; 1\big) \]

Ridges and peaks, above their surroundings, are rugged; valley floors, below them, are the flattest ground.
Using the absolute relief instead would dig pits into every valley floor, where the observer usually stands.

### Erosion octaves

Between the coarse and fine value octaves, two octaves of slope-aligned stripe noise cut gullies that run
downhill and branch (`tdErosion()`, after clayjohn 2018 and Fewes 2023, "eroded terrain noise"). They are part
of the marched surface, so they notch ridgelines and change silhouettes.

- **Cells**: 512 m and 256 m, times "Erosion size" (0.5, 1, 2 or 4). Only powers of two keep the lattice
  exactly world-fixed on the 2048 m anchor cells; cells larger than 2048 m carry the anchor's remainder.
- **Domain**: the ECEF plane perpendicular to the dominant axis of up (dropping one coordinate keeps the
  anchor's integer cell exact), blended between two faces within a narrow band of a cube-face edge. The
  stripes vary across the *projected* slope, and the projection is linear on the tangent plane, so grooves
  run exactly downhill whatever the stretch.
- **Kernel**: a 3 x 3 neighbourhood of points jittered within the middle half of their cell, each weighted by
  the compact \( (1 - d^2/R^2)^3 \), \( R \) = 1.25 cells. Every point that can reach a pixel is in the 3 x 3,
  so there is no seam at cell borders. Each point draws a cosine stripe at its own frequency (0.75-1.25 per
  cell), so a far slope does not read as regular ripples.
- **Steering**: the DEM slope by central differences over one texel each side (continuous across texel
  borders), plus the two largest value octaves' gradient. Each erosion octave also follows the gullies of the
  octave before it, scaled by "Erosion branching": tributaries run down the walls of the gully they feed.
  Where the slope is gentler than about 0.03-0.25 there are no gullies (`smoothstep(0.03, 0.25, |g|)`).
- **Amplitude**: "Erosion strength" x the octave-0 amplitude; octave weights 0.5 and 0.25, so the bound is
  0.75 x that (`tdErosionBound()`).
- **LOD**: an erosion octave needs a cell of twice the value octaves' margin (it fades in over 2-4 LODs): a
  stripe pattern at the resolution limit reads as ripples.

**Evaluation order** (`tdOctaves()`): the four coarse value octaves, then the erosion once, then the four
fine value octaves. The erosion has exactly one call site, outside the octave loop, and its loops are
`[[dont_unroll]]`.

!!! note "Why the code is shaped around one erosion call site"
    GLSL inlines everything, and a shader's registers are sized for its largest path. Erosion code that is
    duplicated (inside an unrolled octave loop, or at a second face-evaluation site) slows every terrain
    pixel even when the erosion is switched off. Coarse-only paths pass `allowEro` as a literal `false` so
    they compile without it.

### Level of detail

\[ \text{lod}_{\text{geom}} = \max(2 \cdot \text{pixAngle} \cdot t,\; 0.012\,t) \qquad
   \text{lod}_{\text{shade}} = \max(3 \cdot \text{pixAngle} \cdot t,\; 0.25\,\text{m}) \]

An octave contributes to the geometry while its cell is above the geometry LOD, faded in over
`smoothstep(lod, 2 lod, cell)`. At any normal field of view the 1.2%-of-distance term dominates, so the
geometry LOD depends on distance alone. **That is what makes the quarter-, half- and full-resolution passes
march the same surface.** Finer octaves still reach the shading normal down to the shading LOD.

### Shading-only extras

Not part of the marched surface:

- `tdMicroBump()`: gradient-noise octaves from 8 m to 0.25 m cells at a constant slope, solid in 3D (so a
  steep face seen edge-on is not a vertical smear), perturbing the normal. Gradient noise, because value
  noise's lattice shows as sheared boxes in the lighting at pebble scale. Reduced to 0.3 x on day-map snow
  and floored at 0.25 of the rough value on smooth ground, since a snowfield under a low Sun otherwise turns
  half its metre-scale facets black.
- `tdMicro()`: a world-fixed albedo mottle, four octaves at 32, 8, 2 and 0.5 m, each faded out as the pixel
  footprint reaches its cell.

### The observer's ground

`observerEffHeightDetailed()` evaluates the full height function under the eye and takes the maximum with
the user's height offset. A one-workgroup frame pass in `scene_depth.comp` (`quarterPass = 2`) computes it once per
frame into `terrainFrameBuf` (`.x`; `.y` is the same without the user offset), and the raster, sky, and cloud passes
read it. The eye is 2 m above it (`observerPos()`), so the eye can never sit inside a detail bump.

!!! warning "Invariant: one eye height"
    Every pass that produces or consumes a distance must use the same eye height. A pass with its own idea of
    the eye computes distances that disagree with the shared depth buffer.

## The terrain march

`terrainMarchDetailed()` in `terrain_detail.glsl` is the one march; every pass calls it.

### Bounds

- **Gate**: the ray must point below `dir.z < 0.7` (about 44 deg above the horizontal) and cross the terrain
  shell \( R + 9\,\text{km} \).
- **End**: `tExit` is the sea-sphere hit, else the shell exit, capped by
  `mix(250 km, 3600 km, eyeAlt / 400 km)` so terrain is visible from low orbit.
- **Range**: if `tExit` is beyond "Terrain fade end" (default 900 km), the march is skipped and the sea
  sphere stands in (the relief is sub-pixel there). See [Past the march's range](#past-the-marchs-range).

### Stepping

Each step reads the DEM, then works from cheapest to dearest:

1. **Over open water.** Away from coast patches, launch pads, and storm surges, the march advances up to the water
   map's distance to any land minus 4.5 km, capped at 12 km per step.
2. **Far above everything.** If the ray is above `DEM + tail bound + erosion bound`, step on that gap. Only
   the DEM was fetched.
3. **Near.** Evaluate the coarse octaves; take the gap against `coarse height + tdRemainingBound()`, the most
   the octaves not yet run can add.
4. **Close.** Only if that gap is not positive, evaluate the full height with the erosion and take the true
   gap.

A step is `clamp(0.6 * gap, minStep, maxStep)` with

\[ \text{minStep} = \max(0.5\,\text{m},\; t \cdot \text{mix}(1.5\%, 5\%, (i/N)^2)), \qquad
   \text{maxStep} = \text{clamp}(0.3\,t, 20\,\text{m}, 12\,\text{km}) \]

- **Hit**: \( 0 \le \text{gap} < \text{pixAngle} \cdot t \): within one pixel footprint of the surface. A ray
  skimming a slope would otherwise creep along it in ever-smaller steps.
- **Bracket**: a negative gap brackets the crossing, refined by three regula-falsi steps on
  `terrainHeightLinEro()`. Inside a bracket a few metres long the 256-512 m gullies are flat to centimetres,
  so the erosion is taken as the plane the last full evaluation left (height and gradient), which saves an
  erosion evaluation per refinement step.
- **Landing on the exit**: a step that would pass `tExit` lands on it once (`atExit`), so a crossing in the
  final step is still bracketed. The step floor is about 1 km at 70 km, and without this a steep ray over low
  land jumps past the sea sphere and reports a miss.
- **Out of budget is not a miss**: if the step budget runs out before `tExit` (long grazing rays), a tail
  march of at most 48 steps on the DEM plus coarse octaves, then a bisection, finishes the ray. A miss there
  would tell the depth pass "sky" and punch holes through distant hills.

The shading pass keeps the hit's erosion plane in `gTdHitEro`, so the shading normal reuses it
(`terrainDetailLinEro()`).

### The seed pyramid and polar raster terrain

The march is the most expensive per-pixel work at ground level. Each pass avoids marching from the eye by starting
from a coarser or rasterized surface (`clouds.terrain_raster`, modes 0–5):

- **Polar raster terrain (`terrain_raster.vert`/`.frag`, `SatelliteSimTerrainRaster.cpp`).** Below 30 km eye
  altitude (when the height clipmap and detail are active, and outside terrain debug views, knockouts 1/1024, or
  `SATLIGHTSIM_NO_TERRAIN_RASTER=1`), a polar grid around the observer (512 bearings × 448 `sinh`-spaced rings) is
  displaced in the vertex shader by the DEM + clipmap value octaves + erosion and rasterized at the sky pass's own
  resolution, projection, and TAA jitter into `tdRasterT` (R32F distance + reverse-Z D32 depth). Harness `state`
  reports `observer.terrain_raster`.
  - **Mode 0**: raster off; uses the quarter-res march seed in `scene_depth.comp`.
  - **Mode 1 (Ultra default)**: conservative lifted seed. Each vertex takes the highest of 5 samples around it
    (`terrain_raster_samples` 5 or 1), plus missing-octave and erosion bounds, plus `terrain_raster_lift` (0.03) ×
    cell + 0.25 m. Replaces the quarter-res march as the half-res depth seed, and `sat_sky.frag` starts from
    `max(halfSeed, rasterSeed * 0.9995 - 0.25)` and skips the march when the ray misses the raster mesh. Modes `2` and
    `3` are debug modes seeding only depth or only sky.
  - **Mode 4 (Low default)**: un-lifted true-surface raster. Evaluates 1 un-lifted height sample per vertex at
    ground-referenced slant distance. Both `scene_depth.comp` (`quarterPass = -1`) and `sat_sky.frag` skip
    `terrainMarchDetailed()` completely: `scene_depth.comp` reads the 2 × 2 `tdRasterT` minimum, voids open-ocean hits,
    and runs terrain sun shadows; `sat_sky.frag` shades directly at `tR` with full procedural detail normals.
  - **Mode 5 (Medium and High default)**: refined true-surface raster. `scene_depth.comp` skips the march
    (`quarterPass = -1`), and `sat_sky.frag` evaluates one `tdDemAt` + clipmap + erosion tap at `tR` (populating
    `gTdHitEro`/`gTdHitEroQ` for exact erosion normals) plus one linearized-erosion secant refinement step when the
    gap exceeds `0.25 * lod`.
- **Static depth hold.** In true-surface raster modes (4 and 5), `tdRasterT` carries TAA jitter, so
  `scene_depth.comp` runs with `quarterPass = -2` whenever `sceneDepthHoldHash` (camera, observer, resolution, and
  terrain settings) is unchanged, holding static terrain/sea/sky depth steady while still updating sun shadows and
  dynamic meshes.

| Pass | Resolution | Max steps | Starts from | Writes |
|---|---|---|---|---|
| `terrain_raster.vert`/`.frag` | sky pass | — | polar grid (< 30 km) | `tdRasterT` (R32F) |
| `scene_depth.comp`, frame | 1 workgroup | — | observer | `terrainFrameBuf` (the eye's ground) |
| `scene_depth.comp`, quarter (mode 0) | 1/4 of the swap extent | 192 | the eye | `sceneDepthQImg` |
| `scene_depth.comp`, half | 1/2 | 192 (0 in modes 4–5) | minimum of 2 × 2 `sceneDepthQImg` or `tdRasterT` | `sceneDepthImg` = min(terrain or sea, satellite mesh distance) |
| `sat_sky.frag` | full (or render scale) | 224 (0 in modes 4–5) | `max(halfSeed, rasterSeed)` (or `tdRasterT` directly) | its own hit, for shading |

**Why seeding is conservative.** In marched modes, a coarser pass's hit tolerance is one of *its* pixels, so it is
wider: it stops early and counts near misses of a crest as hits. A seed is therefore never past the surface the finer
pass will find, and the 0.5% slack covers only float error. Each pass's descriptor set samples the *other*
image (binding 7), so neither is read in the layout it is being written in. Pure dry-land tiles dispatch the
`SKY_TERRAIN_ONLY` sky-shader variant (`sat_sky_taa_terrain_clip.frag.spv`), compiling out the ocean block.

`sceneDepthImg` is RG32F: R is linear metres along the view ray, `kNoSurfaceT` (1e30) for sky; G is the
terrain's sun shadow at the hit (below). Its size is half the
swap extent (half the render-scaled extent when "Clouds follow render scale" is on), always matching the cloud
march targets, so `cloud_march.comp` can read it 1:1 with `texelFetch`. Knockout bit
1024 fills it with "nothing" (meshes only) and skips both depth passes. See
[GPU conventions](../development/gpu-conventions.md) for the shared-depth contract.

### Silhouette edge coverage

When sky TAA (`-DSKY_TAA`) is on and the sky pass runs the terrain march (`terrain_raster` modes 0–3), rays that
miss or hit more than 15% farther than the half-res seed `tNear` measure how closely they grazed a crest:
`tdEdgeCoverage()` scans 32 points two footprints apart past `tNear` plus a golden-section search around the closest
approach, recording the minimum gap `e` in pixel footprints. Because the march treats `e <= 1` as a hit, the
silhouette is the `e = 1` line; where `e - 1 < 1` (scaled to render pixels when upscaling), the sky pass writes `e - 1`
into colour alpha `0.98..0.995` (the Moon marker uses `0.96..0.978`). `sky_taa.comp` blends those edge samples
toward their world-down neighbour (projected ENU up) by `1 - e` before neighbourhood statistics, giving a 1-px
anti-aliased edge on every frame even in motion. Not active with TAA off, in `SKY_LITE`, or in modes 4 and 5.

### Classifying the hit

After the full-resolution march (or raster hit), `sat_sky.frag` decides what the pixel's surface is:

1. **A hit on water** (`hMip3 <= kTdWaterMark`):
    - a **lake** (its level above 0) becomes water at its own level: `tSeaLvl` is the hit distance and
      `waterLevelM` the level, and the pixel takes the ocean path;
    - the **sea** voids the hit.
2. **A miss that ends on the sea sphere over land** becomes a terrain hit there—unless it sits at sea level and the
   day map paints it sea blue amidst relief (`seaLevelDayDunk()`), in which case it becomes sea. Land can read 0 m
   (river deltas), and whether the march landed on the sphere or passed it is step-size luck.
3. **Any other miss that meets the sea sphere** is tested once with `tdDemAt()` at that point, so water or
   land follows the march's own shoreline (with the coves), not the raw map's.
4. **Sea-blue land texels amidst relief**: where land above sea level (with DEM ~20 km mean above 100–200 m) lands on
   a day-map texel painted sea blue, the sky shader takes the least-blue of eight neighbouring texels (2 and 4 texels
   away), keeping flat coasts untouched.

!!! warning "Invariant: the sea is not terrain"
    Over water, the height function returns exactly the sea sphere, which also bounds the march. Whether a ray
    lands on it is step-size luck that flips with distance, drawing rings about the nadir. A hit on the water
    mark must be voided (sea) or turned into the water path (lake); it must never be shaded as land. Test the
    water mark (`hMip3`), which is the march's own height function, not a separate mask.

### Past the march's range

Beyond the march (no `tdDemAt` decision, `waterPx` = -1), land would otherwise sit on the sea-level sphere
under the whole atmosphere column; from orbit a plateau inside the march range would look clear and the same
plateau past it hazy. Instead, two fixed-point re-intersections place the ground on the sphere
\( R + h_{\text{DEM}} \) (not in environment probes, and only with the detail on). Water there is decided by the
water map directly.

A satellite mesh nearer than all of this becomes the pixel's surface ([Satellite meshes](satellite-meshes.md)).

### Terrain sun shadow

`terrainSunShadow()` marches 16 steps toward the Sun over the DEM plus the first three octaves:

- **Start**: biased off the surface along the normal by \( 1 + 1.5\,\text{lod} \), and lifted onto the coarse
  surface where that is higher than the hit. The shadow's surface is coarser than the drawn one; starting on
  the drawn surface shadows sun-facing facets in texel-sized blocks (acne) and dark blobs on gentle slopes.
- **Penumbra**: the minimum of \( 6 \cdot \text{gap} / t \) along the ray, so it widens with distance.
- **Steps**: \( \text{clamp}(0.7\,\text{gap}, \max(6\,\text{m}, 0.08\,t), 5\,\text{km}) \); stop above 9.6 km or
  past 50 km.
- Only where the Sun is up at the point and the face can see it, and not where the clouds' shadow already takes the
  direct Sun (cloud transmittance toward the Sun below 0.1 %): every use of the terrain shadow is multiplied by the
  cloud shadow, so under an overcast the march would change the pixel by less than a thousandth of the sunlit
  ground's light. Not in `SKY_LITE` or `SKY_ENV`.
- **At half resolution** ("Terrain shadows at half resolution", on by default): the half-res depth pass computes the
  shadow once per texel at its own hit—covering all land the sky pass shades as terrain, including 0 m land—and
  stores it in `sceneDepthImg.g`. The sky pass takes the bilinear mean of the four half-res texels around the pixel
  whose surface is the pixel's own (distance within 2 % + 5 m) and marches per pixel only where none is (a
  silhouette, a mesh).

The terrain also shadows the **air** and **clouds**: its Sun-horizon map (`cloud_v2_terrsun.comp`, `cv2TerrSunT`) joins
the clouds' Sun transmittance in the god rays ("Terrain god rays"; see
[Atmosphere and sky](atmosphere-and-sky.md#god-rays-shadows-on-the-air)), and `cloud_v2_march.comp` multiplies a cloud
sample's sunlight by it when the Sun is below 20 deg (while the map is active: Sun up at the eye, below 60 km,
terrain in reach; moonlight is unshadowed).

## Land shading

### The normal

The shading normal combines, in ECEF:

1. the DEM gradient by central differences over one texel each side (bilinear, so continuous);
2. the detail gradient at the shading LOD, with the hit's erosion plane;
3. the micro bump, smoothed on day-map snow;
4. the close-up texture's normal, where those textures are active.

### Albedo

In order of application:

1. **The day map** (8K), sampled with `textureGrad` and derivatives corrected across the antimeridian (where
   the longitude wraps, `dFdx` would jump by a whole texture width and select the blurriest mip).
2. **City, farm, solar-park and beach patterns**, each a ratio to its own expected mean, so it converges to
   exactly the map once unresolved. See [Cities, farms and solar parks](cities.md).
3. **Procedural material** ("Terrain materials"): the day map stays the authority on what the ground is (its
   colour is the biome, its white is snow), and this adds what 5 km texels cannot hold:
    - the `tdMicro` mottle;
    - **rock** on steep faces (`smoothstep(0.30, 0.62, 1 - n.up)`), dark rock where the map says snow;
    - **snow** shed from steep faces with a noisy edge;
    - crevice darkening from the detail height, as an AO term scaled by roughness.

    Snow is detected in the map as bright (luminance 0.40-0.62) and unsaturated (saturation below 0.10-0.28).
    All of it fades out as the pixel footprint passes 60-400 m, so orbit views show the day map untouched.
4. **Close-up material textures** ("Close-up textures"): see below.
5. **Wildfire burn scars** (`fireScarAt()`): the burnt ellipses of the 8 nearest fires (`FIRE_MAX`, filled by
   `weatherFillFireParams()` into the UBO's `fire*` block), with the same radial fingers as the fire's front. Behind
   the front the day map goes to charcoal (0.028) with grey-white ash patches (about 110 m) and unburnt islands (about
   300 m), averaged to their means as the footprint passes them; never on lit ground (the night map's lights there),
   and faded over the last 15 % of the fire's life. From orbit by day a fire is a dark scar with smoke leaving its
   active edge. See [Wildfires](../simulation/wildfires.md). Not in `SKY_LITE` or `SKY_ENV`.

### Close-up material textures

Within a few metres per pixel, six CC0 texture sets from ambientCG take over the ground's structure: grass,
forest floor, rock, snow, sand and dirt. `tools/make_terrain_materials.py` bakes them into
`assets/textures/terrain_materials.rgba8` ("SLTA" header, then raw RGBA8 layers; mips are box-filtered at
load). Two layers per material:

| Layer | Holds |
|---|---|
| 2m | albedo as a linear ratio to the set's own mean colour, x 0.4; A = height |
| 2m + 1 | normal XY (OpenGL convention), roughness, AO |

The array is binding 27 of the sky pass, a `sampler2DArray`: the stage's 16th and last sampled image (see
[GPU conventions](../development/gpu-conventions.md)).

- **Selection** from the day map: green is grass (dark green forest floor), bright and unvegetated is sand,
  else dirt; steep (`smoothstep(0.28, 0.55, 1 - n.up)`) is rock; the map's white is snow; a beach
  ([Cities](cities.md#beaches)) is sand. The two strongest are sampled and blended by their height maps over a
  narrow band, so rock pokes through grass rather than cross-fading.
- **Sampling** (`tmSample()`): biplanar in ECEF on the anchored lattice with 4 m tiles (`kTmTileM`; 2048 is a
  multiple, so the tiles are world-fixed), the two projections along the normal's two largest axes. The
  weights have a +0.02 floor, so near the cube diagonal (all three components about 0.58) they tend to an
  even blend instead of zero. The LOD is explicit from the footprint, since derivatives are undefined in this
  divergent branch. A second read of the main material at 16 m, multiplied in, breaks the 4 m repeat.
- **Application**: the ratio multiplies the day map's colour, so the hue at a distance is unchanged; the
  normal perturbs the shading normal; the AO joins the terrain AO.
- **Fade**: in below a 0.6-3 m pixel footprint, and off inside cities (the city layout owns that ground).

### Lighting

| Term | Form |
|---|---|
| Day gate (`dayFrac`) | the Sun's elevation at the point's **geographic** horizon, `smoothstep(-0.03, 0.02, up.sun)`. Independent of the shading normal: a detail facet turned away from the Sun still sees the sky. |
| Twilight gate (`twilightFrac`) | `smoothstep(sin(-6 deg), 0.02, up.sun)`: civil twilight. Albedo is dimmed by light, not replaced by the night map, all the way down. |
| Sun visibility (`sunDiscVis`) | the Sun's disc above this point's own **dipped** horizon (\( \sin \text{dip} = \sqrt{1 - (R/|p|)^2} \)), with a soft edge of the solar radius, times the eclipse factor ([Moon and eclipses](moon-and-eclipses.md)) |
| Sun colour | the transmittance toward the Sun, hue-normalised (`sunSpecTint`), with the direction clamped to the local horizon so ground below the shadow line keeps the sunset's red. With the multiple-scattering sky model it is the exact Chapman path with ozone (`sunPathTauExact()`), the sky's own Sun; otherwise `optDepth()`. Its brightness is kept separately (`sunTransMax`) for glints. Under wildfire smoke it is also multiplied by the smoke's spectral transmittance toward the Sun (`smokeSunTransmit()`: the columns of the first 96 smoke Gaussians, the nearest fires first), so the ground and sea under a plume are dimmed and reddened; skipped at night and under full cloud shadow. |
| Direct sun | `albedo x sunSpecTint x (sunLit x mix(0.15, 1, terrainShadow) + bounce) x cloudShadow x dayFrac x sunDiscVis`. `sunLit` is 1.5 x Lambert reaching a 0.05 floor smoothly (a hard clamp draws contour rims around facets). |
| Ground bounce | `0.3 x "Terrain materials" x day-map luminance x the Sun's local height`: light off the sunlit ground around a face. Snow (about 0.8) lifts its shaded faces; forest barely moves. It is the albedo's light, not the relief's, so all land takes it, inside the terrain march's range and past it (with terrain detail on); otherwise the march's range ("Terrain fade end") would show from orbit as a brighter disc round the nadir over snow and ice. |
| Cloud shadow | `cloudMarchTargetB.a`, read through a [1 2 1] x [1 2 1] tent at one half-res texel, which averages the cloud march's 2 x 2 ordered shadow jitter exactly. Direct sun only. |
| Sky light | `albedo x skyAmbientTerrain x 0.4 x "Terrain sky light" x skyView`, `skyView = 0.5 + 0.5 n.up` (1 flat, 1/2 vertical). See [The sky's light on the ground](#the-skys-light-on-the-ground). |
| Moon | `albedo x max(n.moon, 0) x horizon gate x the Moon's phase-law brightness x moon gain` |
| Night sky | `albedo x (moonlit sky + "Night sky light") x moon gain x skyView`, slightly cool. The moonlit sky is 0.15 of the direct Moon; "Night sky light" is the moonless sky (starlight and airglow) as a fraction of the full Moon overhead. |
| City lights | emission from the night map, see below |

\[ \text{surface} = (\text{direct} + \text{sky} + \text{night sky}) \cdot \text{AO} + \text{city} + \text{moon} \]

Flooded paddies and solar-park glass add their own sky reflection and Sun glint
([Cities](cities.md)). Reflect-Orbital beams light the ground from the per-site beam light volume
(`cloud_v2_beamvol.comp`, `clouds_v2.beam_volume` = 1; 0 uses the legacy flat spot) using albedo × irradiance ×
cosine with cloud shadows and mountain occlusion at the "Beam light on cloud" scale
([Reflectors and beams](../simulation/reflectors.md)).

### The sky's light on the ground

With the multiple-scattering sky model ("Sky model", the default), `skyAmbientTerrain` is the **cosine-weighted mean
radiance of the upper sky hemisphere** at the point's height and Sun cosine (`cv2GroundSkyAt()`, a table the clouds'
Sun and sky bake writes into the flash buffer: single plus multiple scattering plus ozone), divided by 3.2. Every use
multiplies by 0.4 × "Terrain sky light", so at the default of 8 the ground takes the physical irradiance (albedo ×
that mean, in the sky's units). The light follows the sky the eye sees: whiter by day than the zenith alone (whose
blue is about 1.5 times too strong for a face that sees the whole sky), blue-violet rather than olive at twilight, and
with no cut-off at civil twilight.

**Under cloud** ("Ground light under cloud", on, needs the sky model) the sky's light comes through the cloud over the
point. The lightning pass keeps a map of the cloud over the ground round the eye (`cv2VtAt()`: five nested 32 × 32
levels on the plane tangent at the eye's sea-level point, cells of 1, 4, 16, 64 and 256 km, one level baked a frame
from two jittered vertical columns per cell, as running means). Each cell stores the **means over its columns** of
the sky light's diffuse transmission \(1/(1 + 0.11\tau)\) and of the sunlight the cloud scatters down (Eddington's
\( (1/2 + 3/4\,\mu)\,/\,(1 + 0.11\tau) \) less the direct beam), not of \(\tau\) itself: scattered cumulus would
otherwise read as a uniform thin sheet that turns all of the Sun diffuse. The sky part is multiplied by the first, and
the scattered Sun is added in the direct term's units (1.5 μ, its colour). Under a thick deck the shadowed ground is
neutral grey at about 20-30 % of the sunlit ground, not the clear sky's blue. Cost about 0.1-0.15 ms.

With the single-scattering model, `skyAmbientTerrain` is a 4-step single-scatter integral up the local zenith (2 steps
in `SKY_LITE`), each step taking its exact sunlit share outside the Earth's shadow (`earthShadowLit()`), times a
civil-twilight gate. Either way it takes the eclipse sky light during a solar eclipse.

### City light emission

The night map is a Black Marble composite with a blue base under every texel (land about sRGB (12, 13, 25)).
Used directly as emission, that base out-shines full-moon terrain and turns the night side into a flat blue
texture. The terrain takes only the lights:

\[ \text{cityLights} = \max(\text{night} - (0.006, 0.006, 0.0132), 0) \]

A plain subtraction in linear light, with no knee: it is linear above the base, so subtracting after the
texture filter equals subtracting before it, while a knee on the filtered value would draw every 5 km texel
as a hard square from orbit. The lights are limited to a terrain contour above the regional ground
(`cityTerrainLimit()`), multiplied by the procedural pattern, joined by the street lamps' pools on the final
albedo, scaled by 0.12 and faded in as twilight closes. Under thick cloud the procedural points give way to their
own local mean (the same total light), and the cloud composite then attenuates it. All of this is described on
[Cities](cities.md).

Other consumers of the night map (the light-pollution dome, ambience, the clouds' city glow) read it with their
own response curves; only the terrain emission subtracts the base. Where [real streets](cities.md#real-streets) are streamed, the
night map says how much light a district has and the streets say where it stands. The aurora puts no light on the ground: its
light reaches the terrain through the sky ambient.

### Aerial perspective

The surface is not lit through a separate fog. The atmosphere's integral from the atmosphere entry up to the surface
distance (from the aerial-perspective volume, or the per-pixel loop near the horizon) attenuates the surface by the
camera-side optical depth and adds the air's light; see [Atmosphere and sky](atmosphere-and-sky.md).

## Launch sites on the ground

Each distinct launch pad in `data/launches.json` that stands at the current date is drawn into the terrain:
graded ground, its apron and roads, and the real coastline around coastal sites. The towers and tanks standing on
it are meshes, and its lights are point sprites; both are on [Launch visuals](launch-visuals.md), and the schedule
that uses the pads is on [Launches](../simulation/launches.md). All of it is off with "Launch site graphics".

The CPU (`launchFillPadParams()`) puts the nearest 12 pads within 2500 km (`PAD_MAX`) into the `CloudParams` UBO
as `padQ` (centre in the observer's ENU from its sea-level point, the `q` frame, plus the city exclusion radius),
`padU` (the layout's heading and the pad's kind: 2 a Starship catch tower, 1 a Falcon pad with a service structure,
0 any other) and `padAux` (plateau height from the DEM, seed, graded radius, landing-zone angle). Each pad's
heading is the middle of its launch azimuths, turned so its back (the access road and tanks) faces the most land.

### Grading

`tdPadFlat()`, inside `tdDemAt()`, grades the ground under each of the pads within 300 km (`padInfo.w`) flat to
the plateau height: fully within the graded radius (450 m for a Starship pad, 350 m otherwise), blending back to
the terrain over the same distance again. The detail relief is off there (`tdAmp0()` × (1 − k)), so the tower, the
mount and a rocket on it stand on the same height every pass marches. Water, and land at the sea's level (marsh,
sand bars, which draw as sea), are left alone except the apron itself (within about 0.35 of the graded radius),
which is always land: grading the whole disc would turn every coastal pad into a round island and fill lagoons.

### Coasts around launch sites

The water map's ~5 km texels cannot hold the narrow land and water around most coastal pads (Boca Chica's strip
between the Gulf and its bay, the Cape's barrier island), and the DEM reads 0 m on that land. `tools/make_pad_coasts.py`
bakes the Natural Earth 10 m coastline around each group of coastal sites (sites within 6 km merged) into a
48 × 48 signed distance grid over 12-20 km (250-420 m cells, bytes of ±3000 m), with every pad's graded disc forced
to land, plus a ground colour per patch from a hand table (Boca Chica's sand flats, the Cape's scrub, the Louisiana
marsh), into `data/launch_coasts.json`. The nearest four patches within 400 km (`COAST_MAX`) go into the UBO whole
(`coastC/E/N/Col/G`).

Inside a patch (`tdCoastPatch()`, C1 bilinear so the shore is not drawn as straight chords):

- the water map's shore distance is the patch's (`tdCoastWm()`), blended back over the patch's outer quarter, at the
  sea's level, and the coves' noise is cut to 0.3 of its amplitude, so the march, the depth passes, the beaches
  (`shoreSignedDist()`) and the sea all see one coast;
- its land is never lower than the patch's floor (2.5 m): land at 0 m would be drawn like the sea;
- `sat_sky.frag` draws its land in the patch's ground colour, varied by value noise at about 420 m and 90 m, where
  the 5 km day map is blue over its luminance (and at least 75 % elsewhere in the patch, since the map is a guess
  there).

The CPU side mixes the same patches into the pads' heading and landing-zone choice and the Go to land test. The
coastlines are Natural Earth's, accurate to about 1 km. Re-run the tool after editing the sites.

### The ground pattern

`padGroundAt()` (`sat_sky.frag`) draws each pad's flat parts over the day map, in the pad's own (u, v) frame:

- a graded patch (an irregular, squarish outline, a 55 % tint of compacted sand and gravel rather than paint);
- the concrete apron with 10 m expansion joints, each slab with its own shade (±8 %) and a weathered mottle at
  about 7 m, both fading to their mean once the footprint passes them;
- a Starship pad's water-cooled steel deflector with soot around it and the tower's base; on other pads the flame
  trench (a dark channel along −u), the service structure's base;
- tank slabs with their roads, and the access road out along −u to the exclusion edge with sodium lamps every
  40 m and their lit band;
- a Falcon pad's landing zone 2.3 km out on the driest land: a graded patch, an 86 m concrete disc with a painted
  ring and cross, and its road;
- the shadows of the tower (a lattice, so half) and of the mount, along the Sun.

Every element is an exact box filter of the pixel footprint (`cityBoxCover()`, `solarPulseCover()`, and
`padDisk()`, which keeps a disc's area past the footprint), so from orbit a pad is a pale speck. It is drawn only on
dry ground (a terrain hit above 0.5 m), and the graded core turns off the close-up materials, micro relief and
beaches there (`padCoreAt()`). It is lit like the rest of the ground; at night the pad's lamps and its **floodlit
apron** are added to the night term. The apron is lit by the pad's floods (`padFlood()`: the masts' and the tower's
floods, each aimed at the centre in a cos⁶ lobe, Lambert on the ground, \(1/(d^2 + 30^2)\), normalised to 1 at the
centre and capped at 2.2), at 0.2 of the albedo, so it is brightest toward the mount and under the masts' aim and
falls off to its corners.

Inside a pad's exclusion radius (3 km, 3.2 km for a Falcon pad) the night map is cut to its base, so there is no
city grid, glitter, detail texture or farm; see [Cities](cities.md#launch-sites). Debug view 28 (`debugview pads`):
R the pattern's cover, G the exclusion, B the lamps and floods. None of this is in `SKY_LITE` or `SKY_ENV` (the
pads are in the main observer's frame).

Cost (RTX 3070 Ti, 1600 × 900, Starbase from 900 m): the sky pass within noise, the scene depth passes about
+0.18 ms.

## Variants

| Variant | Terrain |
|---|---|
| Full sky shader | everything on this page |
| Planetarium (`SKY_NO_CLOUDS`) | the same, without the clouds' shadow and overcast light |
| `SKY_LITE` (no preset) | DEM only (`tdEnabled()` is false); no terrain shadow; 2-step sky integral |
| `SKY_ENV` (environment probes, mirror reflections) | DEM only, its own eye height (the probe's), no seed from the shared depth |
| Potato (`sat_sky_minimal.frag`) | no march: the flat textured Earth |
| Phone, Lite (`sat_sky_phone.frag`) | the raster's distance with the clipmap's slopes and coasts, no march ([The phone's picture](phone.md)) |

The presets turn detail, shadows, materials and close-up textures on for every tier but Potato
(`applyGraphicsPreset()`). See [Weak-hardware tiers](hardware-tiers.md).

## Cost

Measured on an RTX 3070 Ti at 1600 x 900 with the harness's `perf` command, clouds off:

| Situation | Extra cost of the detail |
|---|---|
| On the ground in mountains, High | +4 to 6 ms (of which the depth passes take 1.5-2.1 ms and the sky pass about 4-5 ms, shadows included) |
| Of that, the erosion octaves | +2.5 to 3 ms on the ground, about 0 from 10 km up |
| From aircraft altitude | about +1 ms |
| From orbit | about 0 |
| Water map near shores (Geneva, Big Sur from 1.5 km) | +0.5 to 0.7 ms; 0 inland |
| Close-up textures (Alpine meadow from 2 m) | +0.27 ms |

Two optimisations that measure *slower* and are not used: an empty-space-skipping max-mip chain of the DEM
(the rays that cost are those just above the horizon, which stay within the local maximum's bound for tens of
km), and a per-cell erosion cull (divergence).

## Settings

All on the Terrain tab, stored in `settings.json` under `clouds`. "Night sky light" is in the tab's Night lights section. The switches
of the streamed elevation, pictures and streets are on [Streamed ground](streamed-ground.md#settings).

| UI label | Key | Default | Effect |
|---|---|---|---|
| Terrain detail | `terrain_detail_strength` | 1 | master for the detail; 0 = the plain DEM |
| Detail height (m) | `terrain_detail_amp_m` | 160 | octave-0 amplitude before roughness |
| Detail roughness | `terrain_detail_gain` | 0.5 | amplitude ratio between octaves |
| Detail erosion | `terrain_detail_erode` | 0.7 | value octaves' slope damping |
| Erosion strength | `terrain_erosion_strength` | 0.6 | gully octaves, fraction of the detail amplitude |
| Erosion size (x, 0.5/1/2/4) | `terrain_erosion_size` | 1 | gully cell scale |
| Erosion branching | `terrain_erosion_branch` | 1 | how much each gully octave follows the one before |
| Terrain fade end (m) | `terrain_dist_fade_end_m` | 900000 | beyond this march reach, no terrain march |
| Terrain materials | `terrain_material_strength` | 1 | rock, snow, mottle, AO, ground bounce |
| Close-up textures | `terrain_texture_strength` | 1 | the six texture sets |
| Terrain shadows | `terrain_shadow_strength` | 1 | the terrain sun shadow |
| Terrain sky light | `terrain_sky_light` | 8 | x the sky ambient on the ground (0-20) |
| Night sky light | `terrain_night_sky_light` | 0.19 | moonless night sky on the albedo, fraction of the full Moon |
| Terrain shadows at half resolution (0/1) (Weather tab, Rebuild experiments) | `terrain_shadow_half_res` | 1 | the sun shadow from the half-res depth pass; 0 = marched per pixel |
| (none, `settings.json` only) | `terrain_clipmap` | 1 | height clipmap cache for value octaves (0 = procedural shaders) |
| (none, `settings.json` only) | `terrain_raster` | 5 (Med/High), 4 (Low, Lite, Planetarium), 1 (Ultra) | polar raster mode: 0 off, 1–3 conservative seed, 4 un-lifted surface, 5 refined surface |
| (none, `settings.json` only) | `terrain_raster_lift` | 0.03 | conservative seed lift fraction of cell size (modes 1–3) |
| (none, `settings.json` only) | `terrain_raster_samples` | 5 | vertex neighbourhood samples for conservative seed (1 or 5) |

Two `clouds_v2` keys on the Clouds tab change the ground's sky light: "Sky model (0 single / 1 multi-scatter +
ozone)" (`sky_multiple_scattering`, 1) and "Ground light under cloud (0/1)" (`ground_overcast`, 1; needs the sky
model). "Storm surge" (`clouds_v2.storm_surge`, 1, 0-2, no UI row) scales the surge.

The presets override the four strengths and the fade distances. "Launch site graphics"
(`launches.pad_graphics`, on; the launch controls in the [Missions window](../using/missions.md), independent of
launches being on) switches
the pads' grading, ground pattern and coast patches, with their meshes and lights.

!!! question "Unverified"
    "Terrain fade start (m)" (`terrain_dist_fade_start_m`) is persisted and sent to the GPU, but no shader in
    the current code reads it; only the end distance gates the march.

## Debugging

Harness `debugview <name>` (see [Automation harness](../development/harness.md)) overrides terrain pixels:

| Name | Shows |
|---|---|
| `normals` | the shading normal |
| `detail` | the detail height relative to its amplitude |
| `steps` | march steps, blue (few) to red (the budget) |
| `albedo` | the final day colour |
| `shadow` | terrain shadow x Lambert |
| `rough` | R roughness, G rock, B snow |
| `elevzebra`, `distzebra` | stripes every 25 m of elevation / 100 m of hit distance: broken stripes are height or distance instability |
| `erosion` | the gully octaves alone (blue where too flat for any) |
| `terms`, `direct`, `skyamb`, `night`, `moon`, `nightsky`, `citylights` | lighting terms as linear radiance x 100 (x 20 for the maps), so a capture's pixels are the numbers |
| `gates`, `factors`, `aofactors`, `geodot`, `sunvis`, `suntint`, `skyambraw`, `day`, `nightmap` | the gates and factors behind them |
| `solar` | solar-park coverage |
| `skyambhemi` | the sky hemisphere's light on a horizontal face (× 2) |
| `groundtau` | the cloud map over the ground: R \( \log_2(1 + \tau)/10 \), G the sky light's transmission, B the Sun scattered down |

The harness's `probe x y` runs the march for one pixel in `shaders/terrain_probe.comp` and reports seed, steps
and hit. Note that it does not run the fragment shader's classification step.

## Where in the code

| File | What |
|---|---|
| `shaders/include/terrain.glsl` | DEM decode, `waterAdjustHeight()`, `cityTerrainLimit()`, `observerEffHeight()`, ENU basis |
| `shaders/include/terrain_detail.glsl` | `tdDemAt()`, `tdSurgeAt()`, value and erosion octaves, LODs, `terrainMarchDetailed()`, `terrainSunShadow()`, `tdEdgeCoverage()`, `observerEffHeightDetailed()` |
| `shaders/include/terrain_clip.glsl`, `shaders/terrain_clip_bake.comp` | toroidal height clipmap bake and lookup (`tdClipH()`) |
| `shaders/terrain_raster.vert`, `shaders/terrain_raster.frag` | polar raster terrain mesh into `tdRasterT` |
| `shaders/scene_depth.comp` | the frame, quarter, and half depth passes, `terrainFrameBuf`, static depth hold, the half-res sun shadow |
| `shaders/sat_sky.frag` | seeded march or raster hit/refinement, hit classification, `seaLevelDayDunk()`, `tmSample()`, land shading, `fireScarAt()`, `smokeSunTransmit()` |
| `shaders/sky_taa.comp` | analytic terrain silhouette edge blending |
| `shaders/include/cloud_lightning.glsl` | `cv2GroundSkyAt()`, `cv2VtAt()`: the ground's sky light and the cloud over it |
| `src/simulations/SatelliteSimWeather.cpp` | `weatherFillSeaParams()`, `surgeAtDir()`: the surge's parameters and CPU mirror |
| `shaders/terrain_probe.comp` | the harness probe |
| `src/simulations/SatelliteSim.cpp`, `SatelliteSimTerrainClip.cpp`, `SatelliteSimTerrainRaster.cpp` | texture loading (`readRawR8()`), clipmap and polar raster passes, anchor cell and observer texel in `CloudParams` |
| `shaders/include/terrain_detail.glsl` (again) | `tdPadFlat()` (pad grading), `tdCoastPatch()`, `tdCoastWm()` (coast patches) |
| `shaders/sat_sky.frag` (again) | `padGroundAt()`, `padFlood()`, `padCoreAt()`, the coast patches' ground colour |
| `src/simulations/SatelliteSimLaunches.cpp` | `launchFillPadParams()`: the pads and coast patches into the UBO |
| `tools/make_raw_textures.py`, `tools/make_water_map.py`, `tools/make_terrain_materials.py`, `tools/make_pad_coasts.py` | the offline bakes |
