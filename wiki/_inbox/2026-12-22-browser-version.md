---
pages: ["new: development/web.md", rendering/atmosphere-and-sky.md, rendering/terrain.md]
code: [web/README.md, web/vkwgpu/, web/tools/build_shaders.py, shaders/sat_sky.frag, shaders/sky_ap.comp, shaders/include/terrain_stream.glsl, src/simulations/SatelliteSimTerrainStream.cpp, src/simulations/SatelliteSimGroundImagery.cpp, shaders/include/ground_imagery.glsl, src/TileFetch.cpp]
---
## Now
The app also builds for the browser: the same C++ through Emscripten, on a small implementation of Vulkan over WebGPU
(`web/vkwgpu`), with the same GLSL converted to WGSL by `slangc` (`web/tools/build_shaders.py`). There is no second
renderer: the graphics presets, settings, console commands and data files are the desktop's. It needs a browser with
WebGPU, wasm threads and JSPI. The page must be cross-origin isolated: `_headers` in the package sets that on Cloudflare
Pages and Netlify, and on a host without control of its headers a service worker (`web/page/isolate.js`) adds them after
one reload. Settings are kept by the browser and saved every few seconds, because a tab closes without telling the app.

Screenshots, photos and tables are handed over as downloads; video export uses the browser's own encoders (H.264 with
AAC or Opus, .mp4). Photo mode, Kessler, launches, weather and the volumetric clouds are the desktop's. A visitor who picks
Low or above sees Planetarium, with a count, until the browser has compiled that mode's shaders. Chrome keeps the first
6 MB of compiled shaders of a visit for the next one, which covers Planetarium and the satellite models and not Low.

A photo's longest side is at most 3200 pixels in the browser (4096 on the desktop): WebAssembly's memory ends at 4 GB and
a Kessler run already holds 2.8 GB of it.

Planetarium against the desktop at matched exposure (960x540): mean difference 2.2 (sea), 3.5 (orbit) and 4.0 (day)
levels of 255.

In the desktop app and the browser the ground within about 600 km is real elevation, streamed as the observer moves: Terrain Tiles
("terrarium" PNGs on AWS Open Data; SRTM, 3DEP, EU-DEM, ArcticDEM and others, credited under Settings, Attributions) in
seven zooms, 6x6 tiles each, about 30 MB for a place in the Alps. They are read by the bake of the terrain height
clipmap, which then holds the ground itself; where a tile is missing the global map with its procedural relief stands in
and blends over 24 pixels (so also everywhere south of 60 S, where the tiles are poor). The coast is the tiles' own. Settings, Terrain, "Real elevation, streamed" turns it off.

The ground's colour is streamed too: EOxCloudless 2016 (Sentinel-2, 10 m, CC BY 4.0, EOX) in nine zooms round the observer,
over the 5 km day map, toned to it. Where it is, invented fields and beaches are not drawn, and the invented street plan
only close up in cities. City lights do not change. Settings, Terrain, "Satellite imagery, streamed" turns it off. Both
kinds of tiles also work in the Windows app (CMake option SAT_TERRAIN_STREAM), which keeps up to 1 GB of them on disk.

The airglow gain's default is 0.25 (it was 0.77), and Planetarium draws the natural night sky in the neutral colour of the
other modes.

The sunlit part of a step of the atmosphere is computed from the lengths before and after the Earth's shadow, not as one
minus the shaded part: that rounded to about 1e-7 inside the shadow and lit the night air faintly.

## History
2026-12-22: first version. The sky was green with bright arcs at twilight until the converter's negated vector sums
(`-(a + b)` written without its parentheses) were put right.
