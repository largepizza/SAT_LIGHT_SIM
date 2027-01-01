---
pages: [rendering/water-reflections.md, rendering/sea.md, rendering/cities.md, rendering/points-bloom-glare.md]
code: [shaders/sea_slopes.comp, shaders/sea_lights.frag, shaders/sea_lamps.frag, shaders/sea_map.comp, src/simulations/SatelliteSimWaterPoints.cpp]
---
## Now
Satellite flares, Reflect-Orbital beams and city lamps in water are computed per pixel from the drawn waves. A first pass stores each water pixel's wave slope, the variance of the waves too small to
see, and its distance. Flares and beams are read from a 1024 x 1024 map of the sky's lights along the mirrored ray; each city lamp is a strip of water shaded by the slopes that mirror it. 48 short ripples
(5 cm to 1.2 m) lie under the wave field. Setting: "Sea glitter (satellites)" (`clouds.ocean_sea_glitter`, default 1, 0 = the old images). Presets without volumetric clouds, phones and photo mode keep
the images. GPU frame at Anchorage 61.1 -> 49.5 ms, Murmansk 26.3 -> 23.3 ms, Lausanne about +1 ms (RTX 3070 Ti, 2560 x 1369). "Glare cluster merge" (`photometry.glare_cluster_merge`) defaults to 0.93 (was 0.72).

## History
Replaces round images at a calm mirror's places and a 256 x 256 map blurred by 3 degrees (issues 20270101_142645, 20270101_143604, 20261230_190814), which flickered and ignored the waves. Compared
with a path-traced sea in `tools/sea_bench`. The older flicker checks had passed on recordings in which time stood still.
