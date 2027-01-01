# Cities, farms and solar parks

The built-in ground textures are 5 km per texel: from the ground or an aircraft a city is a smooth glow and farmland a
flat colour. This page covers what resolves them: city lights along real streets, the cars on them, the far city lights
drawn as point sprites, and the procedural patterns (street plans, farm fields, beaches, solar PV parks). The terrain they
sit on is described in [Terrain](terrain.md), and the street tiles and satellite pictures in
[Streamed ground](streamed-ground.md).

Cities are drawn in one of two ways, decided per pixel:

- **With real streets** (Windows and the browser, wherever the street tiles have arrived): lamps, glitter, sprites and asphalt
  lie on OpenStreetMap's roads, and satellite pictures give the day side its colour. See [Real streets](#real-streets).
- **Without them** (no connection, other systems, cards without the [streamed ground](streamed-ground.md), environment probes and
  mirrors): the procedural [city layout](#city-layout) gives both the night pattern and the day albedo.

Lamp colours, glitter and sprites are common to both.

## Two shared techniques

Every pattern here rests on two rules.

**A world-fixed 2D frame** (`cityFrame()` in `shaders/sat_sky.frag`). The ground point is projected onto the
ECEF plane perpendicular to the dominant axis of up (the erosion octaves' cube-face projection), on the
anchored lattice described in [Terrain](terrain.md#precision-the-anchored-lattice). A district cell is two
anchor cells, 4096 m. Any lattice whose cell divides 4096 m is exactly world-fixed. A rotated lattice is
measured from a fixed **area** origin (a block of 32 districts), never from a moving one, or it would jump as
the observer moves.

**A ratio to the expected mean.** A pattern multiplies the map by `pattern / E[pattern]`. As the pixel
footprint grows past the pattern's scale it is filtered to its mean, so it converges to exactly the map.
Orbit views therefore show the map unchanged, and the hand-off from pattern to map has no seam. Stripes
(streets, rows, roads) use exact box-filtered coverage (`cityBoxCover()`, `solarPulseCover()`), so they keep
their mean at any footprint without aliasing.

The **footprint** that drives each LOD fade is the ground footprint clamped at `|cos| = 0.2`,
`pixAngle x t / max(|dir . n|, 0.2)`. For filtering night streets, roads, and glitter, the shader uses the
pixel's full **elliptical footprint**—`foot` across the view and the along-view axis `footA` from the DEM normal—capped
on terrain hits by the screen-space quad step (see [Glitter](#glitter) and [Presets and temporal anti-aliasing](#presets-and-temporal-anti-aliasing)).

## Where cities are: the night map

The night map is a Black Marble composite. Its lights are taken with the blue base removed:

\[ \text{cityLights} = \max(\text{night} - (0.006,\, 0.006,\, 0.0132),\, 0) \]

(see [City light emission](terrain.md#city-light-emission)). Its luminance `lum` drives everything:

- **density** `dens = smoothstep(0.004, 0.12, lum)` (street drop-out, lamp mix, lot sizes);
- **presence** `smoothstep(0.002, 0.03, lum)` (how much of the day albedo the city replaces);
- **glitter density** `lum / 0.25`.

The procedural lights take only the map's brightness; their colour comes from the lamps. The base is not
uniform, so its subtraction leaves blue or red residue at a city's faint fringe, which sparse glitter would
amplify into coloured dots.

### Terrain-following limits

`cityTerrainLimit()` (`shaders/include/terrain.glsl`) keeps lights on the valley floor and lower slopes, instead
of letting the map's 5 km blur climb every mountainside:

- lights end at a contour \( 150 + 330\,\text{dens} \pm 90 \) m above the regional mean ground (DEM mip 4.5,
  about 40 km), over a further 120 m;
- none above 4.2-4.9 km;
- steep ground keeps only 4% (`smoothstep(0.86, 0.96, n.up)`).

The surface and the far city sprites share the same limit. Real streets need none of it: where there is no street there is
no light.

## Real streets

`cityLightStreets()` draws a city's light from the [street tiles](streamed-ground.md#streets). Hills beside a city stay dark
(Albuquerque's Sandias, Tucson's Catalinas), which the night map's 5 km texels cannot do.

**How much light, and where.** The night map says how much light a town has and the streets say where in it. Per layer of the street
window the map's blurred light is divided by the streets' blurred light, so a city keeps its brightness and its sky glow. Two limits hold this
gain: a soft cap at twice the neighbourhood's usual ratio, and no more than the brightest map texel within one texel allows.

**Which roads are lit.** Only where side streets or built-up land lie within about 300 m (500 m on the coarse zooms). The tiles do not
carry OpenStreetMap's `lit` tag, and without this rule every highway across a desert would be a string of beads from orbit.

**By day** the asphalt lies where the roads do, over the satellite picture, in one colour and without markings.

### Street lamps

Close up, each street's light is that of its lamps, and nothing stands at random on the road ("Street lamps in rows"):

- **Spacing**: one lamp every 35 m, the two sides in turn; the outer edge of a one-way carriageway. A side street has every second
  lamp at 1.5 times its light, a motorway's carriageway every second at 1.6 times. A slow wave across parallel streets keeps their rows out of
  step.
- **Colour**: main roads are white LEDs all along. Two in five of the blocks between main roads keep amber lamps. Colour goes by block, so
  no road changes colour on its way, and passes into the city's mean as the pixels grow.
- **Pools** on the ground are summed in the tile's texture, so they do not break at the line between two lamps.
- A faint window stands on one lot in four.

From about 6 m a pixel on the ground's [glitter](#glitter) comes back, and the [sprites](#city-light-sprites) begin at 30 m a pixel. With the setting
off, the lights are scattered over the streets instead.

### Cars at night

From dusk to dawn headlights and tail lights drive on the same streets, out to 3 km and up to 2,500 m above the ground ("Cars at night";
`src/simulations/SatelliteSimCars.cpp`).

- **A timetable, not a simulation.** Every run of road has an endless timetable in each direction. A slot enters at its own jittered
  time, and its car is there while the slot's hash is under the hour's traffic. Nothing is kept from frame to frame, so a pause stops the cars, time
  runs either way, and one time gives one picture.
- **How many**: by road class and the hour of the Sun's day, from about 14 a kilometre on a motorway's carriageway at the evening's busiest to
  one car in some ten minutes in a side street; 40 % of that between towns. They keep to the side of the road the country drives on.
- **At a fast clock**: a car is a stroke as long as it moves in a frame. From 10× to 60× the cars give way to a still, even stream of the
  same light.
- **Left out**: traffic lights, turning, stops and bridges. A car at a crossing drives through the others, and one on a bridge drives on the
  ground below it.

Not in photo mode's exposures, mirrors or probes, and not in Potato, which has no streets. Cost is below what two runs differ by.

!!! warning "Invariant: no sine or cosine in the cars' ground position"
    A GPU's sine is off by about 1e-7, which at the Earth's radius is up to a metre: each light would jerk on its own. `road_cars.vert` uses a series,
    good to under a millimetre at this range, and a car stands at the mean of its road's line over 12 m to both sides, so that it goes round
    the map's corners. Check changes here on moving cars; a still shows neither fault.

## City layout

Where there are no street tiles, `cityLayout()` builds one `CityLayout` per pixel, used by both the night pattern and the day
albedo.

- **Districts**: jittered Voronoi cells of 4096 m (the nearest two are kept).
- **Regions**: one street grid per region of 4 x 4 districts (16 km). Streets run straight through district
  borders; districts differ only in which streets exist. Some districts lay out their own grid (T-junctions,
  organic warps), with a probability set by the style.
- **Grid** (`cityGridOf()`): an angle per region (or north-aligned, with a style's probability), a spacing
  from the style, an arterial every 6-8 lines, an organic warp. Every random choice is per region or district
  at a fixed lattice point, so nothing changes inside a region.
- **Which streets exist** (`cityLineKind()`): arterials always; other lines by a per-region hash against keep
  probabilities that fall with density (more drop-outs in suburbs). The decision depends only on the line, so
  it cannot jump at a district border.
- **Where two different grids meet** (another region, or an independent district), the day side draws a 14 m
  road along the border, within 80 m (`kCityBlendM`).
- **Voids** (parks, dark areas): a 1024 m value noise.

### Regional styles

Nine styles, by soft continental boxes with wobbled borders (`cityStyleWeights()`). **Geometry** is one style
per region, drawn at the region's centre, so a grid never changes inside a region. **Colour and lighting**
blend per pixel.

| # | Style | Street spacing (m) | North-aligned grids | Perimeter blocks | Slab rows | Roofs | LED share bias / signs |
|---|---|---|---|---|---|---|---|
| 0 | North America, Oceania | 115-160 | 85% | - | - | mixed | +0.05 / 1.0 |
| 1 | Latin America | 95-115 | 50% | 10% | - | terracotta | -0.25 / 0.8 |
| 2 | Mediterranean Europe | 70-100 | 5% | 55% | 5% | terracotta | 0 / 0.7 |
| 3 | Northern Europe | 85-120 | 5% | 45% | 15% | slate | +0.1 / 0.6 |
| 4 | Middle East, N Africa, Central Asia | 80-115 | 20% | 30% | 5% | light flat | 0 / 1.2 |
| 5 | Sub-Saharan Africa | 60-85 | 20% | - | - | mixed, red earth | -0.2 / 0.6 |
| 6 | South and SE Asia | 55-75 | 10% | 5% | 5% | light flat | 0 / 1.3 |
| 7 | East Asia | 75-100 | 55% | 10% | 35% | light, blue-green metal | +0.2 / 2.5 |
| 8 | Russia, post-Soviet | 190-260 | 30% | 10% | 70% | mixed | -0.2 / 0.5 |

??? info "All style parameters (`kCs*` tables)"
    | Table | Fields |
    |---|---|
    | `kCsGeo` | base street spacing, random range, block aspect (long blocks drop the odd cross streets), P(north-aligned) |
    | `kCsGeo2` | organic warp, P(independent district grid), lots per side, P(perimeter block) |
    | `kCsGeo3` | P(slab rows), large-commercial multiplier |
    | `kCsRoof` | terracotta, light flat, blue-green metal, slate shares |
    | `kCsGrnd` | bare-earth redness, P(bare yard), paved bias, tree multiplier |
    | `kCsLamp` | LED share bias, cool share of LEDs, sign multiplier |

    Perimeter (courtyard) and slab blocks are chosen per **district**, not per block: scattered single rings
    read as picture frames. One block in six is an exception and keeps ordinary lots.

## The night side

### Lamp posts and streets

Without street tiles, `cityLightPattern()` draws lamp posts along the layout's streets close up: one every 35 m (30 m on arterials, 3.5 x
brighter), each a **head** (1.2 m, emission) and a **pool** on the road (6 m). Per post: brightness 0.5-1.5 x,
one in ten dark, and its own lamp type, drawn from the place's lamp mix ([Lamp colours](#lamp-colours)).
Arterials carry rare neon signs (red, blue, green) and traffic lights at their crossings, cycling with time.

The **pools light the ground**: they multiply the final day albedo's brightness (relative to a mid grey, so
streets, roofs and textures show in each pool), times the face's up-facing (lamps are overhead, so relief
shades), times the terrain AO. Brightness only: a green lawn map does not make suburbs glow green.

As posts become unresolved they merge into lines by the ellipse's width along the street, and three summed street
lines give way to their expected mean once the ellipse's width across them passes about half the spacing.
Arterial streets and commercial strips along them are brighter (`strip`), voids are dark, and a 2 km
value noise varies the brightness. The mean ramps from 0.12 of the map close up to 1 at the layout's end, so a
city core at the night exposure is not a lit sheet.

### Lamp colours

One lamp model colours every city light the eye sees. It has four lamps, defined in
`shaders/include/city_lamps.glsl`:

| Lamp | Constant | Colour (linear R, G, B) |
|---|---|---|
| high-pressure sodium | `kLampSodium` | (1.307, 0.924, 0.102) |
| warm-white LED, 4000 K | `kLampLedW` | (1.258, 0.948, 0.672) |
| cool-white LED, 5000 K | `kLampLedC` | (1.100, 0.950, 0.848) |
| metal halide, about 4200 K | `kLampHalide` | (1.241, 0.959, 0.712) |

Each colour is the lamp's spectrum seen **directly** through a colour sensor's R, G and B over the Sun's (daylight
balanced: sunlight is white), which is `photo::cityLampRgb()` in `src/photo/SkySpectrum.cpp`, at a Rec. 709
luminance of 0.946, 0.994, 0.975 and 1.001. `python tools/harness/sky_spectra.py --lamps` regenerates the four
constants from the same spectra.

**Direct and scattered light are two colours.** A lamp, a lit street or a cloud base lit from below is the lamp's
own light. The skyglow over a city is that light scattered toward the eye by the night air, half Rayleigh
(\(\lambda^{-4}\)) and half aerosol (\(\lambda^{-1.3}\)), which shifts it toward blue. The host works both out
from one lamp mix and hands them to the shaders in `GpuCloudParams`, each at luminance 1:

| Uniform | Source | Used by |
|---|---|---|
| `cloud.cityLampTint` | `photo::cityLampMixRgb()`, the mix seen directly | city light on cloud bases (the march, the far cloud layer, the clouds in the sea's and a mirror's reflection) and on the rain at the eye |
| `cloud.cityGlowTint` | `photo::cityGlowRgb()`, the mix scattered by the air | the light-pollution dome ([Atmosphere and sky](atmosphere-and-sky.md)), the dome's light on clouds from above, the city glow in fog and dust |

The ground's own lamps (`cityLampColor()`, `cityLampMean()`) and the far sprites take the four constants per
lamp, so they are direct light too. With the scattered colour on the lamps themselves, 4000 K and 5000 K LEDs
would carry the sky's blue cast.

**The lamp mix.** A place's mix is two numbers: the LED share of its light (the rest is sodium) and the
cool-white share of its LEDs. Of the LED light, 15 percent is metal halide, and the other 85 percent splits
between warm and cool white. On the ground the LED share rises from 0.25 in suburbs to 0.85 in cores (by the night
map's density), +0.25 on arterials, plus the regional style's bias (`kCsLamp`, see
[Regional styles](#regional-styles)) and a 4 km regional noise, clamped to 0.05-0.95. The host's
`photo::lampMixAt()` evaluates the same nine styles at their regional mean (LED share 0.725 plus the style's
bias) for the observer's 0.25 deg cell; that one mix sets both tints and gives the far sprites their regional
offset. The tints are therefore the observer's, not each city's.

**The LED share of the light** is `kCityLedShare` (0.8) times that style share, in every consumer
(`cityLampShares()` in GLSL, `photo::cityLampShares()` on the host):

\[
(\text{sodium},\ \text{warm},\ \text{cool},\ \text{halide}) =
\big(1 - l,\ \ l\,w,\ \ l\,(0.85 - w),\ \ 0.15\,l\big),
\qquad l = 0.8\,l_\text{style},\quad w = 0.85\,(1 - \text{cool})
\]

0.8 is the look at "City lamp colour" 0, the default. At 1 the lamps are those 2040 will have: of a style's sodium lamps one in five is left
(`kCityOldLamps`) and the rest are LEDs; in between the shares go over in a line (`cityLedShare()`). One blend serves every city light: ground, far
points, close lamps, sprites, the light-pollution dome, lit clouds and photo mode. Potato stays at 0.

`cityLedHold()` rescales the result to the mean luminance the unscaled share gives, so the constant moves a
place's colour and not its brightness (sodium is the dimmest lamp).

!!! warning "Invariant"
    `kCityLedShare` exists twice: in `shaders/include/city_lamps.glsl` and as `photo::kCityLedShare` in
    `src/photo/SkySpectrum.h`. They must hold the same number. `tools/harness/sky_spectra.py` reads the GLSL
    value, and `tools/harness/sensor_gate.py` compares the app's dome colour against it (row 7f) and the mean of
    the four GLSL lamps at Phoenix's mix against the app's `cityLampTint` (row 7h).

Photo mode draws the same lamps: its far city lights are point sources in the direct colours, one lamp per
point, and its skyglow takes the scattered mix ([Photo mode](../simulation/photo-mode.md)).

### Glitter

A real light saturates its own pixel, so a distant city glitters rather than glowing evenly. There are two patterns: the
fine one from about 5 to 10 m a pixel outward, and the plain lattice nearer than that, or everywhere with "Fine city lights" off.

**Fine city lights** (`cityGlitterFine()`) share the light out down a tree. A cell of \( 8 \cdot 2^K \) m hands all its light to its four
quarters in uneven shares, each of them to its own four, and so on.

- A point is therefore exactly the sum of the finer level's points, and stands where the brightest of them stands. A zoom splits a point into itself
  and fainter ones, and exchanges nothing.
- Thin places are shared more unevenly and further up the tree, which gives clusters with dark between them, as towns have.
- Points are about two pixel footprints apart and 0.42 of one wide, near the mean lamp colour from afar. They are read at the **jittered**
  sample: being as wide as a footprint, every jitter phase of the [sky TAA](atmosphere-and-sky.md#sky-taa) finds them.
- **The lit share goes by distance**, not by the pixel's size (`cityLitShare()`), so a city keeps its brightness when the view zooms: Toronto's light stays
  within 7 % from a 120° to a 2° field of view.
- **Along real streets** 60 % of a town's light lies on its streets, and most of that stands in points too: 75 % where a street is as bright as its
  neighbourhood, 25 % on one three times as bright. Main roads so read as lines and the rest as points.
- From orbit it is 0.4 ms cheaper than the plain lattice in narrow views and about 1 ms dearer in wide ones (RTX 3070 Ti, 1920 × 1009, 80 %
  render scale).

**The plain lattice** (`cityGlitter()`) is a world-fixed lattice of points past the lamp posts:

- cells of \( 8 \cdot 2^k \) m, \( k \) = 0-9 (8 m to 4 km), chosen so a cell spans about four pixel footprints;
  two adjacent levels cross-fade. `cityGlitterLevel()` projects the along-view footprint `footA` into cube-face
  coordinates via `clamp(lv2, 0.5, 1.0)`;
- the 2 x 2 nearest cells are tested (expanding along the stretch), so a point is never cut at a cell edge;
- a cell holds a point with probability \( 0.4 \times \) the glitter density: a suburb is fewer points at the
  same total brightness, and city edges stay crisp;
- each point has a lognormal weight (mean 1) and the result is divided by the occupancy, so the mean is 1;
- each is a 0.3 m source drawn with a star-like spread (a core plus a halo whose share grows with brightness),
  windowed to 0.55 cells;
- the spread and filtering use the pixel's ground **ellipse**: `foot` across the view (`|cos|` clamped at 0.2)
  and `footA = pixAngle * distance / max(slope, 0.01)` along it using the DEM normal (before detail octaves, so
  the shading normal's micro-relief cannot flicker the footprint), scaled by the input/output pixel ratio when
  evaluated at the jittered sample (`|cos| < 0.2`). On terrain hits, `cFootA` is capped by the rendered terrain's
  screen-space horizontal quad step `cFootQuad` (from `dFdx`/`dFdy` of the Earth-hit point in uniform control flow,
  scaled by `skyLodScreenH / skyScreenH`, applied via `min(..., max(cFootQuad, cPixAng * cT))`) so narrow DEM ridges
  do not stretch hillside lights into vertical streaks. Glitter points stretch along the view to `0.6 *` the long
  axis (coarsening a level past 4x);
- under the temporal upscale (render scale below 100%) the footprint is that of the rendered (input) pixel,
  so every point is at least an input sample wide and every jitter phase sees it;
- a slow scintillation past 15-80 m per pixel, at "City light twinkle rate";
- below 4-16 m per pixel up to 14% of points (x the style's sign multiplier) are coloured signage.

Past "Street layout to", `cityLightFar()` draws the glitter alone on the world frame, without the street layout.

### Major roads

`tools/make_city_roads.py` bakes Natural Earth 10 m roads into `assets/textures/city_roads.bin`: a header
("SLRD", grid size, segment count), a cell list on a 0.125 deg equirectangular grid (2880 x 1440), and segments
as ECEF endpoints on the sea-level sphere with a class (0 road, 1 secondary highway, 2 major highway) and a
width (12, 18, 30 m). Ferries and tracks are dropped. The app uploads the file as a storage buffer (sky binding
28); without it, the header says "no roads".

`cityRoadLight()` reads up to 64 segments of the pixel's cell. Endpoints are taken relative to the anchor cell's
origin, a multiple of 2048 m, so the subtraction of float ECEF values is exact. Each road is filtered by the
ellipse's width across the segment, dotted into posts every 40 m close up, and fades out by "Major roads to".

### Layers by footprint

The procedural night layers end at ground footprints set under *Night lights* on the Terrain tab, each fading in from about
0.4 x its value:

| Layer | Ends at (m per pixel) | Notes |
|---|---|---|
| Lamp posts | "Lamp posts to" (27) | close-up mix of streets vs glitter: "Street light share (near)" |
| Street grid | "Street grid to" (310) | past it only arterials; share "Street light share (far)" |
| Major roads | "Major roads to" (1600), capped by the layout | |
| Street layout | "Street layout to" (2000) | past it `cityLightFar()` |

### Under clouds

Seen through cloud, the city lights are not blurred: they are attenuated by the cloud composite like everything
else behind a cloud, and the volumetric clouds themselves are lit from below by the night map (mip 3, texels of
about 39 x 29 km at 42 deg N) using direct attenuation to the cloud base plus the slab's diffuse field
(`cv2.grain.y` in `cloud_v2_march.comp`, scaled by "City light on clouds"), in the direct lamp colour
`cloud.cityLampTint`. Cloud bases glow brightest and vary with viewing angle; a cloud over a city also takes the
skyglow dome's light from above ([The cloud march](clouds/march.md#night-city-light-and-reflect-beams)). The
underside of a higher cloud is lit only by what the decks below it let through (their diffuse transmission, from
the cloud-over-the-ground map; bases under 1 km are not shaded). Light
that really diffuses through a deck spreads over about the deck's thickness, a few km, which is less than one
texel of the night map. Mixing the lights toward a coarse mip of the map by the cloud's opacity would turn every
city under thin or broken cloud, seen from orbit, into a grey wash with the cloud's outline.

The march and the far cloud layer read that mip through a **cubic B-spline** (`textureBspline()` in
`shaders/include/common.glsl`: four bilinear taps, C2-continuous across texel lines, weights summing to 1). The
city term passes the map through a saturating curve, raw / (raw + 0.08), which turns a bilinear read's tent into
a flat-topped square per texel: from orbit a lit region's cloud would show the map's grid as soft squares one to
two texels wide. The B-spline has no kink at a texel line for the curve to flatten, and it costs nothing
measurable. The fog and dust city term, the sea's cloud reflection and the rain at the eye read the map
bilinearly.

What does change under cloud is the **point** structure. A glitter point carries a whole cell's light in one
pixel, hundreds of times the map's value, so it would stay a crisp dot through a deck whose transmittance is well
under 1 %. The procedural lights (glitter, street posts, road dots and the lamp pools) therefore give way to
their own local mean as the cloud and fog in front of the ground thicken (`gCityFlat`):

\[
k_\text{flat} = 1 - \operatorname{ss}(0.02,\ 0.35,\ \bar T)
\]

with \(\bar T\) the mean transmittance of the cloud composite at the pixel: all points at 0.35 and above, all
mean at 0.02 and below. The total light is unchanged; the composite then attenuates it. A cap on the points' peak
instead would leave dots at the map's value on a dark ground, which still read as points.

## City light sprites

Far city lights are drawn as satellite point sprites, so the horizon seen from the ground and from aircraft is
a packed field of crisp points where the surface can only draw the map's blobs.
`shaders/city_sprites.comp` runs after `sat_flare.comp` and **appends finished records to the satellite point
list** (see [Points, bloom and glare](points-bloom-glare.md)); the point, bloom and glare draws show them with
no pipeline of their own.

- **Levels**: seven dispatches of a world-fixed lattice whose cell grows with distance: 64 m x \( 2^k \), 125
  cells either side (250 for the last), reaching 8, 16, 32, 64, 128, 256 and 1024 km. Each level fades in over
  the last quarter of the one before, roughly one density on screen. Near levels are dispatched first, so a
  full list drops the far lights.
- **Occupancy**: a cell holds a light with probability \( 0.6 \times \) the glitter density, not on water, and
  passing `cityTerrainLimit()`. Over real streets the sprites take their light and their chance from the street map
  instead. The light stands 6-26 m above the ground; it must be above the horizon.
- **Far only**: a light is drawn only where a pixel spans more than "City sprites from (m/px)" of ground (the
  same stretched footprint the ground uses), and at least 30 m over real streets with their lamps in rows. Up close, sprites read as floating lanterns. Levels whose reach
  is inside the nearest range that can qualify are not dispatched.
- **Brightness**: `effectFlare = 8 x (cell / 64 m)^2 x w x twinkle x 10^6 / r^2 x exp(-airmass / 40 km) x gain`,
  with the air along the slant path from an 8 km scale height (40 km sea-level visibility), capped at 8 so no
  sprite reaches glare.
- **Colour**: one lamp per light, from the ground's density ramp (LED share 0.25 in suburbs to 0.85 in cores) plus
  the observer's regional offset and cool share (`CitySpritePC::lampMix`, from `photo::lampMixAt()`), through the
  shared lamp model ([Lamp colours](#lamp-colours)), so the points' mean hue is the ground's. Lamp colours only: a
  sprite stands for many lights, and a coloured sign would read as a beacon.
- **Fades**: by night only (civil twilight), and with eye altitude over 100-150 km.
- **Records**: slot index `0xFFFFFFFF` (picking skips it) and `meshPx = -1` (the trail pass skips it), recorded
  at 99.5% of the range. Up to 131072 extra slots in the visible list.
- **Depth**: a city light skips the hardware depth test (`sat_point.vert` gives it depth 0) and is tested in
  the fragment shader (`sat_point.frag`) against the half-resolution scene depth over the **3 × 3 texels** around its
  pixel, visible by the **farthest** of them with a soft edge (`smoothstep(0.92, 1.0, ...)` of 0.95 of its recorded
  range). When true-surface raster terrain (`terrain_raster` 4 or 5) runs with TAA jitter, `scene_depth.comp` holds
  static terrain depth (`quarterPass = -2`) while camera and terrain settings are unchanged, preventing horizon crests
  from strobing occluded sprites; a light more than about one depth texel (~2 px) below a crest remains hidden. The
  5% range margin keeps the filtered ground around a light (standing only a few metres above it) from hiding it.
- **3D models** in front of a light hide it: the scene depth holds no models, so `behindMesh()` reads the model pass's own
  distance as well ([Points, bloom and glare](points-bloom-glare.md#drawing-points-and-occluding-them)).
- **Water** mirrors the same lattice ([Reflections in water](water-reflections.md#city-lights)).
- **Cloud**: against the cloud composite a light is tested at its **true** range (`cloudPointVisibilityAt()`, the
  0.95 undone). The margin belongs to the terrain test alone: 5% of the range exceeds the height of a 1-2 km deck
  from about 20-40 km up, and a city under an overcast would be tested in front of the deck and draw whole
  through it.
- **Where they sit**: on the streamed ground, or on the DEM plus the water map (the terrain detail is left out). With the
  terrain knocked out (knockout bit 1) the ground is drawn as the sea-level sphere, and the lights sit on it. They are not
  drawn under Potato: their eye height comes from the terrain frame the depth
  pass writes, which Potato skips.

Where sprites carry the lights, the ground keeps "Ground glitter under sprites" of its glitter: a point's display
saturates, so sprites alone cannot carry a dense city's light per area.

!!! note "Fog hides the sprites"
    Point sources are occluded by the cloud composite, and radiation fog over a city counts as opaque to
    points while the ground glitter still shows through it. Test sprites with `clouds_v2.fog_amount 0`.

**In photo mode** an exposure draws the same lattice as point sources: `city_sprites.comp` compiled with
`-DCITY_SENSOR` (`city_sprites_sensor.comp.spv`) writes, for the same cells and occupancy, the physical light
each point stands for, and `src/simulations/SatelliteSimPhotoCity.cpp` stamps each as an isotropic lamp in
electrons through the instrument's point-spread function, one direct lamp colour per point. While that render
runs the ground hands all of its glitter to the points, so no light is counted twice. The model is on
[Photo mode](../simulation/photo-mode.md).

## Launch sites

Within a launch pad's exclusion radius (3 km, 3.2 km around a Falcon pad with its landing zone) there are no city
lights: the sky pass cuts the night map to its blue base there before the city detail texture and pattern read it,
so no street grid, glitter, detail texture or farm is drawn, and `city_sprites.comp` skips the cells inside it. The
pad's own lamps and floodlit concrete stand in for its light ([Terrain](terrain.md#launch-sites-on-the-ground)).
The exclusion fades in over the outer quarter of the radius. It follows "Launch site graphics" and the pads
standing at the current date.

## Presets and temporal anti-aliasing

The city lights and the city's day side run in the full sky shader, so every preset with it (Planetarium and up) draws
them, independent of the procedural terrain detail switch. Potato's sky shader (`sat_sky_minimal.frag`) has neither streets
nor sprites; the environment probes and mirror reflections (`SKY_ENV`) take the night map alone. The `SKY_LITE` variant, which
a Custom preset can select, compiles out the whole procedural city: its night cities are the sprites over a smooth
`LITE_CITY_GLOW` (0.04) fraction of the night map, its day cities the tiled detail texture. Farms and beaches belong to the
terrain detail (`tdEnabled()`), so they need "Terrain detail" above 0 and the full sky shader. See
[Weak-hardware tiers](hardware-tiers.md).

Under the [sky TAA](atmosphere-and-sky.md#sky-taa) a light smaller than a pixel would be caught by only some
of the sub-pixel jitter positions. Three rules keep distant city lights steady:

- **Unjittered inputs.** Where the view meets the ground at more than about 12 deg (\( |\cos| > 0.2 \) between
  the unjittered ray and the local up), the city lights read the night map, the terrain contour of
  `cityTerrainLimit()`, their **land-versus-sea decision**, and their own pattern (layout, lamp lines, glitter) at
  the pixel's **unjittered** point (the [fine glitter](#glitter) excepted, from 5-10 m a pixel): the jittered hit moved back along the hit's tangent plane (`uvTaa0`, `taaDn`).
  Past the terrain march, land vs. sea reads the water map at the unjittered UV; inside the march, where the water
  map's signed shore distance is within ~2 km plus jitter, it evaluates `tdDemAt()` at the unjittered point so
  coastal lights never flicker into sea samples. Toward a grazing horizon the tangent-plane point slides kilometres
  for half a pixel and is wrong over hills, so the jittered point is kept there (and elliptical footprint filtering
  prevents sub-pixel strobing).
- **Still history.** When nothing moved in a frame (the eye moved less than 1 cm, the view did not turn, and
  sim time advanced by at most 1.5 times the frame step since the last resolve), `sky_taa.comp` keeps its
  history unclipped, converges static pixel depth (`rg32f` `(depth, d2Best)`) to the jittered sample closest to pixel
  centre, and bases its flash rule on the neighbourhood's mean without its brightest sample. A light caught by one
  phase in 16 then averages over all phases instead of blinking, and a lone glint does not flash.
- **Sprite depth** tested against the 3 × 3 farthest half-res scene depth with a soft edge at 0.95 of the range,
  backed by static depth hold in true-surface raster modes (see [City light sprites](#city-light-sprites)).

## The day side

### City albedo

Where a [satellite picture](streamed-ground.md#ground-colour) is drawn, it is the city's day side, with the real streets' asphalt over
it close up, and none of the patterns in this section are drawn. Elsewhere `cityDayAlbedo()` and `cityDayGrid()` return a ratio to the pattern's mean, applied where the presence is high
and the footprint is below "Street layout to". The base map is greyed first (the city is the map's brightness,
not its hue), and the ratio is taken against the mean's luminance on that grey base.

- **Streets**: asphalt, 12 m (arterials 24 m), as exact box coverage.
- **Lots**: each block split into lots per side (the style's count, plus random), roofs with their own margins
  and offsets from the style's palette; big commercial lots (1-2 per side) along the arterials, where the
  night's bright strips are.
- **Perimeter blocks** (a courtyard ring about 14 m deep) and **slab rows** (2-3 long slabs), by district.
- **Yards**: lawn, paved or bare earth by style and density.
- **Trees**: individual crowns, one jittered tree per 8 m cell, 2.5-6.5 m, clustered by a 64 m field, more in
  suburbs; they become their expectation as the footprint passes 3-8 m.
- **Fields** inside low-density blocks (up to 80%), so cities thin into farmland; **parks** in the voids.

### Far structure

From aircraft or low orbit (80 m to 4 km per pixel), `cityDayFar()` adds km-scale structure: parks on the
layout's void field, bright industrial zones, and a mottle at 4096 to 512 m plus one at the footprint's own
scale. Where the procedural streets stop resolving (30-120 m), the legacy tiled city day texture comes back.

## Farms

Without a satellite picture, `farmDayAlbedo()` draws fields where the day map is cultivated: not forest, desert or snow, flat, outside cities,
below 2.5-3.5 km, more than 300-800 m from the shore, and **settled** (the night map at mip 5, about 160 km,
between 0.0015 and 0.008). The settled test keeps fields off the outback, the Amazon and the Congo, which the
colour test alone would farm.

Fields are rectangles from a recursive split of blocks (`farmRects()`). The style is chosen per area of about
130 km, by region:

| Style | Where | Layout |
|---|---|---|
| **GRID** | the Americas, Australia, some steppe | mile sections (1609.34 m), split into quarters and fields; 20 m section roads; centre pivots where dry, with fallow corners; 7 m crop rows |
| **STRIPS** | Europe, Africa, the Middle East, dry Asia | 300-700 m blocks split into long strips, orientation per 2 km cell, a track along its edge, hedges where green; 5 m rows |
| **PADDIES** | monsoon Asia where green | small bunded plots, a regional share flooded |

Flooded paddies (`farmWet`) reflect the sky (Schlick, F0 0.02) and glint the Sun in the terrain lighting.
Farms fade over 0.55-0.9 of "Ground pattern range" (800 m per pixel) and give way to solar parks.

## Beaches

`beachAt()` lays sand 40-140 m wide (a 600 m noise) on low, gentle shores: within 3-9 m of the water level
and nearly flat (`smoothstep(0.93, 0.985, n.up)`), measured from the height function's own waterline
(`shoreSignedDist()`, including the coves). The sand darkens and wets toward the water, and the waterline is
anti-aliased with the sea's ([The sea](sea.md#the-shore)). Beaches also select the close-up sand texture. They
need "Terrain materials" and fade out by a 200-350 m footprint. Where a satellite picture resolves the ground (a pixel over about
1 m), the picture's own shore stands instead.

## Solar PV parks

Reflector targets of kind `solar` ([Reflector targets](../modding/reflector-targets.md)) are drawn as PV parks.
Their area is `area_km2`, or 2.2 ha per MW of `capacity_mw` (at least 1 km^2). The mount is single-axis
north-south trackers in the Americas, India and Australia and fixed tilt elsewhere, unless `"mount"` says
otherwise.

### CPU side

`fillSolarSites()` (`src/simulations/SatelliteSim.cpp`) picks the 8 nearest solar sites within 2500 km, in
double, as `GpuSolarSite` (80 bytes) appended to the ground-beam buffer. Each centre is relative to the
observer's sea-level point, the frame of `q`, so the shader's subtraction is float-exact and the rows are
world-fixed.

- **Trackers** turn toward the Sun while it is up at the site; at night toward the strongest Reflect beam
  landing on the park; else they stow flat. The angle is eased over about 8 s and clamped to +-55 deg.
- **Fixed tilt** faces the equator at `clamp(0.8 |lat|, 10, 35)` deg.
- Row pitch and panel width: 5.8 / 2.4 m for trackers, 8 / 4 m for fixed.

### Drawing (`solarSiteAt()`)

- **Layout**: plots of 4 x 4 blocks in or out of a wobbly outline; blocks of whole rows with 6 m roads; rows and
  segments as exactly box-filtered pulse trains, so there is no aliasing at any footprint and the park is a dark
  patch from orbit.
- **Coverage as seen**: a panel of width \( W \) tilted to \( n \) covers \( W\,|n_z + n_x\,d_x/d_z| \) of ground
  along the view. Seen across the rows, the panels hide the ground. The same projection along the Sun casts
  their shadow on the visible ground.
- **Glass** (`solarGlint()`): a Beckmann lobe (F0 0.03) with Smith masking, like the sea's glint; it reflects
  the sky with Fresnel at the panel normal and glints the Sun. Per-row tilt jitter of about +-1.5 deg widens the
  lobe once unresolved. Panel backs are a grey backsheet with no glass reflection.
- **Beam glint**: in the ground-spot loop each Reflect beam's light (`GroundBeam::dirOct`) glints off the panels.
  Seen from the mirror direction, each beam's glint lands on other rows, so a park under the beam ring shows a
  glitter band. A beam spot's diffuse light also follows the surface's brightness.

### Rooftop PV

Where a park overlaps a city, ground blocks drop out block by block with the city's presence, and the park's
smooth radial density passes to the city pattern (`gCityPvK`). `cityDayGrid()` then puts panels on its own
roofs, per lot by hash: commercial, perimeter and slab roofs get rows at a 2.2 m pitch over most of the roof,
houses one array on one slope. Unresolved, the coverage is its expectation (12% of the ground at full rooftop
density), so it holds to orbit. Rooftop panels tilt about 15 deg toward the equator with +-8 deg per roof, and
join the park's glass lighting.

Toggle: "Solar parks" on the Terrain tab (`clouds.solar_arrays`, on). Harness: `debugview solar` (R panel
coverage, G park ground, B panel normal east).

## Settings

In the *Night lights* section of the Terrain tab unless noted; all under `clouds` in `settings.json`.

| UI label | Key | Default | Effect |
|---|---|---|---|
| Real streets, streamed (0/1) (Terrain tab) | `ground_streets` | 1 | 0 = the procedural layout everywhere |
| Street lamps in rows (Display tab) | `city_road_lamps` | on | off = lights scattered over the streets |
| Cars at night (Display tab) | `city_cars` | on | headlights and tail lights |
| (none) | `city_cars_gain` | 1 | x the cars' brightness (0-10) |
| Fine city lights | `city_light_detail` | on | off = the plain lattice at every distance |
| City lamp colour (0 amber, 1 real) | `city_lamp_colour` | 0 | from the amber look to the LED mix of 2040 |
| City street lights | `city_lights_strength` | 1 | the procedural lights and city layout; 0 = the legacy detail textures |
| Major road lights | `city_roads_strength` | 2 | real major roads |
| City light sprites | `city_sprite_gain` | 4 | far city points |
| City sprites from (m/px) | `city_sprite_start_footprint_m` | 8.3 | sprites only where a pixel spans more ground than this |
| Ground glitter under sprites | `city_sprite_ground` | 1 | glitter kept where sprites carry the light |
| City light twinkle rate | `city_twinkle_rate` | 4 | scintillation speed |
| Lamp posts to (m/px) | `city_posts_footprint_m` | 27 | see [Layers by footprint](#layers-by-footprint) |
| Street grid to (m/px) | `city_grid_footprint_m` | 310 | |
| Major roads to (m/px) | `city_roads_footprint_m` | 1600 | |
| Street layout to (m/px) | `city_layout_footprint_m` | 2000 | |
| Street light share (near) | `city_street_share_near` | 0.32 | streets vs glitter close up |
| Street light share (far) | `city_street_share_far` | 0.018 | streets vs glitter as the grid fades |
| City light on clouds | `ambient_gain` | 1 | the clouds' city glow ([Clouds](clouds/march.md)) |
| Night sky light | `terrain_night_sky_light` | 0.19 | see [Terrain](terrain.md#lighting) |
| Ground pattern range (m/px), Terrain tab | `ground_pattern_range_m` | 800 | where farms end |
| Solar parks (Terrain tab) | `solar_arrays` | on | solar PV parks |

## Cost

Measured on an RTX 3070 Ti with the harness, the city pattern costs about +1.1 ms over Los Angeles from 10 km by
night (pattern 0.9 ms, roads 0.2 ms) and +0.8 ms by day; the real streets up to 0.25 ms at night and nothing by day; farmland about +0.35-0.5 ms; solar parks within noise;
city sprites about 0. On the Low preset the pattern costs about +0.7 ms over Los Angeles from 1.5 km.

## Where in the code

| File | What |
|---|---|
| `shaders/sat_sky.frag` (streets and points) | `cityLightStreets()`, `cityGlitterFine()`, `cityLitShare()` |
| `src/simulations/SatelliteSimStreets.cpp`, `shaders/include/ground_streets.glsl` | the street tiles, the lamps in rows, the gain against the night map |
| `src/simulations/SatelliteSimCars.cpp`, `shaders/road_cars.vert`, `.frag` | the cars |
| `shaders/sat_sky.frag` | `cityFrame()`, `cityLayout()`, `cityGridOf()`, `cityStyleWeights()`, `cityLightPattern()`, `cityNightGrid()`, `cityLightFar()`, `cityGlitter()`, `cityLampColor()`, `cityRoadLight()`, `cityDayAlbedo()`, `cityDayGrid()`, `cityDayFar()`, `farmDayAlbedo()`, `farmRects()`, `beachAt()`, `solarSiteAt()`, `solarGlint()` |
| `shaders/include/terrain.glsl` | `cityTerrainLimit()` |
| `shaders/city_sprites.comp` | the far city sprites (and their launch-pad exclusion); with `-DCITY_SENSOR`, photo mode's city points |
| `shaders/sat_point.frag` | city sprite 3 × 3 farthest-depth test, the cloud test at the true range |
| `shaders/sky_taa.comp` | still history, flash gate, and static-depth convergence |
| `shaders/include/city_lamps.glsl` | the four lamp colours, `kCityLedShare`, `cityLampShares()`, `cityLedHold()` |
| `src/photo/SkySpectrum.cpp` | `lampMixAt()`, `cityLampRgb()`, `cityLampMixRgb()`, `cityGlowRgb()`, `cityLampShares()` |
| `src/simulations/SatelliteSimPhotoSceneHook.cpp` | `cityGlowTint()`, `cityLampTint()`, `cityLampMix()` (the observer's cell, cached) |
| `shaders/cloud_v2_march.comp`, `shaders/include/cv2_far_lit.glsl` | city light on the volumetric clouds and the far cloud layer |
| `shaders/include/common.glsl` | `textureBspline()` |
| `shaders/sat_sky.frag` (again) | `gCityFlat` (the points under cloud), `cFootQuad` elliptical cap, unjittered coast test, `padGroundAt()`'s exclusion of the night map |
| `src/simulations/SatelliteSim.cpp` | `fillSolarSites()`, the city sprite dispatch, `createCityRoads()` |
| `tools/make_city_roads.py` | the roads bake |
