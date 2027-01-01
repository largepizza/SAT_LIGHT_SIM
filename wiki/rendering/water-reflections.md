# Reflections in water

What lakes and the sea mirror besides the daylight sky and the Sun: the land around them, the night sky, single satellites, stars
and planets, city lights, and the glitter of very bright satellites and mirror beams. The waves themselves, the Sun's glint,
the reflected sky and the reflected clouds are on [The sea](sea.md).

All of it follows from two things: how steeply the water's facets lean, and where the light they mirror stands. Calm water shows a
picture, a light breeze stretches it into streaks, and the open sea's waves scatter it over some 25° either way until nothing is
recognisable.

## How calm the water is

The wave field describes an open sea. Smaller and sheltered waters get a share of its amplitude (`gSeaBreeze`):

| Water | By day | On a still night (Sun under -6°) |
|---|---|---|
| Open sea | 1 | 1 |
| Sheltered sea: harbours, sounds, fjords | 1 | 0.08 |
| Lakes | 0.15 (a light wind over a short fetch) | 0.005, a slope spread of about 0.1° |

A water is **sheltered** when the mean shore distance over about 30 km lies on the land's side (New York 0.4, San Francisco
0.45, against 0.56 at Nice and 0.71 at Big Sur on a scale where a straight coast is 0.5) and the shore is less than 4-14 km away.
A storm, or more than 5-18 km from a lake's shore, brings back the sea's waves.

A lake's slope spread of 0.1° matters: at 0.3° the trails of a satellite constellation already merge into one glow.

## Land

`water_land.comp` marches from each water point of the half-resolution depth grid along the mirrored view ray, over the same ground that
is drawn ([streamed](streamed-ground.md) where there is any), up to 60 km. Nothing comes from the screen but the water's own
distance, so land that is off the screen or behind a nearer ridge is mirrored too.

**A texel stores a skyline, not a picture**: the elevation angle of the land's skyline as that water point sees it in the mirrored
direction, and the light of the land there. `sat_sky.frag` then compares each full-resolution pixel's own wave facet with that angle:

- the angle varies slowly over the water while the facet's direction is exact per pixel, so a silhouette on calm water is sharp at full
  resolution;
- waves smaller than a pixel are not blurred but integrated: the share of unresolved facets that mirror land is a closed form, a Gaussian of
  the slopes below the skyline.

Land hides what it stands in front of: the mirrored sky, clouds, aurora and Milky Way, and the mirrored points below. All texels are
marched and half of them shaded, since the light varies slowly where the skyline must not. The mirrored land carries the sky pass's own light
(Sun, relief and cloud shadow, sky, Moon), without mirror beams' light, snow and wildfire overlays.

!!! warning "Invariant"
    `shadeLand()` in `water_land.comp` repeats the land's shading of `sat_sky.frag`. A change to one has to be made in the other.

"Land reflections" switches it; it is 0 on Low, Lite and Planetarium. It fades out between 25 and 60 km of height and shares the far
cloud layer's image, so it needs the volumetric clouds. Without it, land still hides the reflected night sky where it is on the screen, and by day water
mirrors a sky without land. Cost by day at 1920 × 1009 on an RTX 3070 Ti: about 1.6 ms with a mountain lake in view.

## The night sky

The Milky Way and the natural sky glow are mirrored along each facet's ray with the terms the sky's own pixels take: extinction,
night-vision colour and exposure, times the water's Fresnel reflectance (`seaNightSky()`).

!!! warning "Invariant: the mirrored night sky is added after the tone curve"
    The tone curve's toe crushes the blue of a faint colour, and the sky's own pixels are protected from that. Added to the sea's light before the
    curve, a neutral Milky Way would lie orange on the water.

It is not dimmed by the air between the water and the eye, which scatters the same sky's light back in; dimmed, the sea would show a
black band under the horizon.

## Satellites, stars and planets

`water_points.comp` runs once a frame over the satellites in view, the catalogue's stars to magnitude 4.5 and the planets.
Each source is mirrored about the local vertical **at the point that reflects it**, on that water's own level and the Earth's
curvature, and drawn as up to 16 **glints**.

- A glint is a place on the water where a facet of one slope mirrors the source. It **stays in its place**, lights up while the waves there lean
  the right way, and goes out again.
- The number of glints is continuous: about one per 4 m of the column on the water, never more than its pixels can hold. Looking down there is
  one image that leans gently with the long waves; toward the horizon it stretches without a step into a broken, twinkling column.
- The glints share the source's light times Fresnel (n = 1.333), the waves' masking and the facet's projected area. Rough water therefore
  shows a long, dim column.
- A glint is drawn only where the frame shows water, is hidden by the land's skyline and by clouds in front of its source, and by a
  [3D model](satellite-meshes.md) in front of the water.

They run from sunset, fade with height (half at 800 m, where a pixel begins to hold many facets) and are off from 40 km.

## City lights

Water mirrors every light of the [city sprites' lattice](cities.md#city-light-sprites), the near ones too, which the ground draws on
land as its own glitter. Calm water shows upright streaks; waves break them up.

- **The facet is solved exactly.** A lamp is near, and often lower than the eye, so the mirror slope turns into a quadratic for the hit's distance
  (`facetLamp()`), valid at any eye height.
- **Only land nearer than the lamp hides it.** The land's skyline cannot decide this, since a lamp stands on the land and is always under it.
- **A lamp inland** is mirrored by the steeper slopes alone, and carries their share of the light.
- **Faint lamps are drawn by chance**, weighted so that the total light is kept, by a fixed number of each lamp, so the same ones show in
  every frame. A lamp has up to 24 glints.
- Seen from above, a lamp's facets lean at least as in a 3 m/s breeze, so streaks reach out from the shore instead of ending on it.

The glints stand and flash like the stars' ("City lights hold still in water"; 0 lets them swing along the column). They fade out from
300 m to 1 km above the water, where the glints lie too thinly to read as streaks. They need "Land reflections".

Water that the 5 km water map does not hold cannot mirror: Victoria Harbour and the Bosphorus are land there.

## The glitter of flares and mirror beams

On rough water a very bright satellite lights a whole patch of waves instead of a few glints. Flares brighter than about magnitude -4 to -5 and the
[Reflect Orbital beams](../simulation/reflectors.md) are mirrored through the waves that are drawn:

1. `sea_glitter.comp` draws all the sources into an equal-area map of the sky, 256 × 256 texels, each a Gaussian of 0.05 rad. Flares and
   beams have separate maps. The beams' map holds directions only; how much light falls on a point of the sea comes from the
   [beam light volume](clouds/march.md#night-city-light-and-reflect-beams), with its footprints and cloud shadows.
2. Each sea pixel takes eight facet slopes round its drawn wave normal, mirrors the view ray in each and reads the map there, times
   Fresnel, the facets' projected area and their masking.

The facets lie on the Sun sparkles' [world-fixed lattice](sea.md#the-sun-glint) and lean round slowly, so the light rides the waves. Their spread is
the slope variance the drawn normal lacks at this distance (`seaLostVar()`). Against a ray-traced sea the mean light is within 8 % from 2.5° to 50°
below the horizon. There is no loop over sources in the sky pass.

- **Calm water keeps its points**: the glitter takes over between 1.5° and 4° of slope spread, and the two shares always add up to one.
- **One display scale.** Once beams and flares together light the water with more than one full Moon, flares are drawn on the beams' display scale
  (`bvSiteScale()`). A mirror would otherwise jump in brightness at the moment its beam is listed.
- **Clouds**: a flare in the frame is hidden by the clouds in front of it; one outside takes the clouds of the beam nearest to it.

It shares the far cloud layer's image, so it needs the volumetric clouds and a frame of at least 576 × 230 pixels; otherwise the points stay.

## In photo mode

An exposure collects the same reflections as electrons: satellites to magnitude 7, stars and planets to 5.5, and the city's lamps, each as glints that
build up and streak like direct light ([Photo mode: the GPU side](photo-mode.md#reflections-in-water)).

## Settings

Terrain tab, *Ocean*; keys under `clouds`.

| UI label | Key | Default | Effect |
|---|---|---|---|
| Land reflections | `ocean_land_reflection` | 1 (0 on Low, Lite and Planetarium) | land and city lights in the water |
| (none, `settings.json` only) | `ocean_point_reflections` | true | satellites, stars, planets and city lights as glints |
| City lights hold still in water | `ocean_lamps_stand` | 1 | 0 = the lamps' glints swing along the column |
| Sea glitter (satellites) | `ocean_sea_glitter` | 1 (0-4) | 0 = round glints and a smooth lobe; above 1 brighter than computed |
| Sun glitter from far waves | `ocean_sun_lost_waves` | 0 | gives the Sun's path the same lost slopes: wider and dimmer far away |
| Milky Way ocean reflection (Sky tab) | `ocean_mw_refl_gain` | 0.4 | 0.4 is the sky's own level |

## Where in the code

| File | What |
|---|---|
| `shaders/water_land.comp`, `src/simulations/SatelliteSimWaterLand.cpp` | the land's skyline and light |
| `shaders/water_points.comp`, `src/simulations/SatelliteSimWaterPoints.cpp` | the glints of satellites, stars, planets and lamps |
| `shaders/city_sprites.comp` | the list of lamps as the water sees them |
| `shaders/sea_glitter.comp`, `shaders/include/sea_glitter.glsl` | the sky map of flares and beams |
| `shaders/sat_sky.frag` | `waterLandAt()`, `seaNightSky()`, `seaGlitter()`, `gSeaBreeze` |
| `shaders/include/terrain.glsl` | `seaShelter()`, `shelterBreeze()` |
| `src/simulations/SatelliteSimPhotoMirror.cpp`, `SatelliteSimPhotoCity.cpp` | the same in an exposure |
