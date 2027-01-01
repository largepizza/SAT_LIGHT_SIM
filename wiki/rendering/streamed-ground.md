# Streamed ground

Round the observer the ground is not the built-in 2.7 km elevation map and 5 km day map but real data, fetched
while the program runs: survey elevation, satellite pictures and OpenStreetMap's roads. This page covers where the
tiles come from, how they are repaired and turned into ground, and what happens when they do not arrive. How a
surface is found and lit is on [Terrain](terrain.md); what the streets look like by night and by day is on
[Cities, farms and solar parks](cities.md#real-streets).

## What is fetched

| Data | Source | Tiles | Used for |
|---|---|---|---|
| Elevation | Terrain Tiles (Mapzen / Tilezen Joerd) on AWS's open data | web mercator, 256 px, terrarium PNG, zoom 7-13 (13-19 m a pixel at the finest) | the height of the ground, its slopes and its coasts |
| Ground colour | EOxCloudless 2016 by EOX (Sentinel-2) | JPEG, 256 px, zoom 6-14 (10 m) | the land's colour |
| Streets | OpenFreeMap (OpenMapTiles schema, OpenStreetMap data) | vector tiles, zoom 14, 12, 10 and 8 | city lights and asphalt |
| Sea outlines north of 59.5° N | the same vector tiles | zoom 12, 10, 8 and 7 | the coast in the far north |

No key or account is needed. The credits are in Settings > Attributions and have to stay there. The pictures' year
follows from the licence: the 2016 mosaic is CC BY 4.0, while the worldwide mosaics from 2018 on are for
non-commercial use only.

Streaming is compiled in where there is a way to fetch tiles (`SAT_TERRAIN_STREAM`): Windows, through the system's own
HTTP client (`src/TileFetch.cpp`, 8 threads), and the browser build. What was fetched on Windows is kept in
`%LOCALAPPDATA%/SatLightSim/tile_cache`, at most 1 GB with the longest unused tiles deleted first, and every copy of
the program shares it, so a place seen before needs no network.

It needs the [height clipmap](terrain.md#height-clipmap), and with it a graphics card with at least 23 textures a shader
stage. On smaller cards, on Linux and macOS, in Potato, in the environment probes and without a connection, the
built-in maps and the procedural detail stand in. Every other preset streams, Planetarium included.

## Elevation

### One reader

Only the clipmap's bake (`terrain_clip_bake.comp`) reads the elevation tiles. The marches, the raster mesh and the sky
pass read the clipmap as they do without streaming, so the tiles cost them nothing and take none of their texture
bindings. With streaming compiled in:

- the clipmap holds the **ground's height itself**: elevation map, tiles, octaves and erosion in one number, negative
  in the sea. Its zero line is the coast, so coasts are the tiles' 30 m ones and not the water map's;
- a second image holds the whole ground's slope, from which the shading normal comes, and the streamed share;
- it has 13 levels instead of 11, which carries the tiles out to about 600 km.

A level reads the zoom whose pixel is at least 0.9 of its own texel, through a cubic B-spline (a bilinear read shows
19 m facets in the normals). The procedural octaves with cells of 128 m and more, and the gullies, fade out by the
tiles' share, since 13-19 m pixels resolve those shapes; the 64, 32 and 16 m octaves stay on top. Within 24 pixels of a
missing tile or of the window's edge the share fades to the next coarser zoom, and last to the built-in map.

!!! warning "Invariant: pixel positions are differences from the observer"
    A zoom 13 map is 2²¹ pixels wide, so an absolute pixel position in a float steps by an eighth of a pixel. The
    shader forms the longitude and mercator-latitude **difference** from the observer and adds it to the observer's own
    pixel, which the CPU computes in double.

Each zoom keeps a window of 6 × 6 tiles that wraps round as the observer moves. Near tiles are asked for before far
ones and coarse slightly before fine, 16 at a time; none finer than the clipmap reads at the present height, and none
whose window is crossed faster than about 1.5 tiles a second. An arriving tile marks its footprint in each clipmap level
that reads it, and at most 3 million texels are baked a frame.

### The ground the CPU stands on

`cpuTerrainHeightM()` reads the same tiles by the same rules (16-bit copies, the same spline, the same corrections), so
the eye, the launch pads and the picture share one ground. An eye under 5 km keeps its height above the ground when an
arriving tile changes the ground beneath it.

### False towers and pits

The public tiles contain errors no survey made: a cone of 3,639 m on a 2,000 m ridge near Ciudad Bolívar in Colombia, a
2,170 m tower beside a pit of -741 m in Sydney's suburbs. Neither the neighbouring tiles nor another zoom can be relied
on to know better (Sydney is wrong at zoom 12 and right at 13), so `terrainDropNeedles()` (`src/TerrainNeedles.cpp`)
judges each tile by itself as it is decoded, before anything reads it:

1. For windows of 3, 5, 9, 17 and 33 pixels it computes the morphological opening: the highest surface a window of that
   width can be laid on. What a point stands above that surface is too thin for the window. Pits are the same with the
   heights turned over.
2. A point is false when it stands out by more than **3 times the window's width**, and at least 250 m. Real ground does
   not: the Matterhorn, the Eiger, Nanga Parbat, Fitz Roy, the Troll Wall, Devils Tower, K2 and Kinabalu reach about 1.6
   times the width, with single walls of two to three times at zooms 11 to 13. At zoom 10 and coarser, where ground and
   errors are both blurred, the limit falls with the window's width to 1.3.
3. The foot that hangs on a false point goes with it, and the hole is filled smoothly from the ground round it.
4. A tile that has one error usually has more, lower ones. If the rest of it is gentle (under 200 m between its 5th and
   95th percentile of height), a second pass takes out what stands over 1.2 times the width and 60 m.

Known limits: a needle that a tile's edge cuts through may stay, and a real wall steeper than the limit would be lowered.
Harness `state` counts the tiles that had any (`observer.terrain_clip.stream.needles`).

### Sea and lakes

- **Sea or land.** The tile's height is compared with a threshold that the built-in water map moves: 0.3 m at the
  map's coast, 6 m far out at sea (noise in the sea's data is not an island), and -12 m from 6 km inland (a polder is not
  the sea).
- **Lakes** keep the built-in map's outline, and only where the ground is flat (slope under 0.03), because that
  outline is coarse enough to climb banks.
- **Salt lakes.** The fine tiles of a salt lake are whole metres with about 2 m of noise, and that fails the flatness test.
  Over a lake of the map the bake therefore takes zoom 10's ground wherever zoom 10 is flat (fully up to a slope of 0.0225,
  not at all from 0.03), out to the shore as drawn. Without this rule 38 % of Lake Poopó near the eye would be drawn as
  ground. Reservoirs in canyons and steep shores keep the fine tiles, since zoom 10 is steep there too; a canyon
  reservoir therefore keeps the water map's coarse outline.

### The far north

North of 59.5° N the fine elevation tiles come from stereo satellite pairs (ArcticDEM), which match nothing over water.
Uncorrected, 28 % of the water round Nuuk would be land, with spikes of 600 m. There OpenStreetMap's water polygons decide
what is sea (`SatelliteSimShoreMask.cpp`, `clouds.shore_mask`). Each elevation tile is corrected on the CPU before
anything reads it:

- **Sea lies below zero, land above it**, as deep beside the shore as the land is high, so the interpolated zero stays on the
  shoreline.
- **The cliff at the shore is let down over about 400 m.** ArcticDEM's heights are over the ellipsoid, so the shore stands at
  the geoid's height (28 m at Nuuk, 66 m at Reykjavik). Farther inland the ground keeps its height over the ellipsoid, some tens
  of metres too high in Greenland and Iceland: lowering the whole tile would part it from the coarser zooms.
- **A tile waits up to 10 s for its outline.** Until then the next coarser ground stands there. If none comes, fine heights
  that disagree with zoom 10 over the sea give way to zoom 10's.
- **Coarse zooms too.** From about 10 km up zooms 9 to 7 are drawn, whose sea floor is kilometres coarse. A pixel there is
  land from 30, 25 and 18 % of land on, so narrow skerries survive and the land keeps its area.

OpenStreetMap's coastline is the high-water line, so tidal flats, as at Anchorage, are drawn as water. Against an aerial
photograph of Nuuk at zoom 13, 2.4 % of the water is drawn as land and 1.0 % of the land as water.

### Where no fine tiles are used

- **Within 0.7° of 180° E/W** nothing finer than zoom 9 is read: the finer tiles do not fit each other there, with steps of
  50-290 m at their edges.
- **South of 60° S** none is asked for. The tiles hold a coarse sea-floor model there, with the ice shelves under the sea.

## Ground colour

The satellite pictures lie over the day map, on land only; the sea and the lakes are the program's own. The sky shader reads
them directly (`giGround()` in `shaders/include/ground_imagery.glsl`) instead of through the clipmap, because 8× anisotropic
filtering on the original pixels is crisper at grazing angles than a resampled level. Each zoom has one 2048 × 2048 layer of
8 × 8 tiles, compressed to BC7 as the tiles arrive, about 50 MB in all.

- **Tone.** The pictures are made for screens: steep and saturated. The lighting is tuned to the day map. Each pixel is
  therefore passed through a power per channel and multiplied by the ratio of the two maps over about 40 km of land
  (`assets/textures/imagery_tone.png`, made by `tools/imagery_tone.py`), so the change-over to the day map does not show from
  orbit.
- **What steps back.** Invented farm fields, the procedural city plans and the tiled city textures are not drawn where there
  is a picture, and beaches not where the picture resolves the ground. Rock and snow by slope, the fine mottle and the
  [close-up textures](terrain.md#close-up-material-textures) stay, and the real streets' asphalt lies over the picture.
- **Holes in the mosaic.** It has no picture in a strip of 1-1.5° about 180° through Chukotka and Wrangel Island and one of 0.3°
  through Fiji. `assets/textures/imagery_fill.jpg` fills both with Landsat 7 pictures matched in tone. The holes are filled by
  **place**, not by whiteness, since Greenland's ice is as white.

Limits: the pictures carry their own mid-morning sunlight and shadows, and south-west China and parts of the tropics are
hazy or cloudy in the 2016 mosaic.

## Streets

The street tiles are read by the program's own vector-tile decoder on the elevation's decoder thread and drawn into three textures:

| Texture | Holds |
|---|---|
| light, 4 layers of 2048² with mips | lit metres of street per square metre, by road class |
| gain, 128² a layer | how much light one unit of street is worth here, and the mean light round here |
| near, 4 × 4 tiles of zoom 14 at about 4 m | the offset to the nearest lamp, the distance to the asphalt's edge, the sum of the lamps' pools |

The night map still says **how much** light a town has, and the streets say **where** in it
([Real streets](cities.md#real-streets)).

## When a tile does not come

**Empty is not failed.** A street tile with nothing in it (sea, ice, desert) and a picture of open sea are normal answers.

**When a server does not answer**, everything that failed together counts once. The program then sends a single request to
ask whether the server is back, after 3 s, then 6, 12, 24, 48 and at most 60 s, or as long as the server's `Retry-After` asks for.
The first answer lets all the others follow. A single tile that arrives broken makes only itself wait (20 s, and longer each
time). This patience (`TilePatience`) is shared by the pictures and the streets; an elevation tile asks again after 20 s by
itself.

Wherever a tile is missing the next coarser one stands in, and in the end the built-in maps.

## Settings

Terrain tab; `settings.json` keys under `clouds`.

| UI label | Key | Default | Effect |
|---|---|---|---|
| Real elevation, streamed (0/1) | `terrain_stream` | 1 | 0 = the built-in elevation and procedural detail |
| Satellite imagery, streamed (0/1) | `ground_imagery` | 1 | 0 = the day map |
| Real streets, streamed (0/1) | `ground_streets` | 1 | 0 = the procedural street plans |
| (none, `settings.json` only) | `shore_mask` | 1 | OpenStreetMap's sea north of 59.5° N |

`-DSAT_TERRAIN_STREAM=OFF` builds the Windows program without streaming.

## Cost and measuring

On an RTX 3070 Ti at 1600 × 900 the pictures cost nothing measurable, and the streets up to 0.25 ms at night and nothing by day.
A full set is about 250 elevation tiles, roughly 31 MB in the Alps.

Captures and timings have to wait for the tiles: `wait terrain` returns when every tile the view wants is here and baked, and
`wait settle` waits for them as well, 15 s at most by default. `state` has the counts under `observer.terrain_clip.stream`
(loaded, missing, failed, and for the streets and pictures the current pause in `patience_s`). See
[Automation harness](../development/harness.md).

The clouds' terrain shadow (`cloud_v2_terrsun.comp`) and the ground under the weather map read the built-in elevation map.

## Where in the code

| File | What |
|---|---|
| `src/simulations/SatelliteSimTerrainStream.cpp`, `shaders/include/terrain_stream.glsl` | the elevation windows, the decoder thread, the CPU's ground; `tsSample()` in the bake |
| `src/TerrainNeedles.cpp` | `terrainDropNeedles()` |
| `src/simulations/SatelliteSimShoreMask.cpp` | the far north's sea |
| `src/simulations/SatelliteSimGroundImagery.cpp`, `shaders/include/ground_imagery.glsl` | the pictures |
| `src/simulations/SatelliteSimStreets.cpp`, `shaders/include/ground_streets.glsl` | the streets, the lamps, the gain |
| `src/TileFetch.cpp` | fetching and the disk cache on Windows |
| `tools/imagery_tone.py`, `tools/night_light.py` | the tone map and the fill; the night map the streets are solved against |
