---
pages: [rendering/launch-visuals.md, rendering/cities.md, rendering/points-bloom-glare.md]
code: [src/simulations/SatelliteSimLaunches.cpp, shaders/sat_point.frag, shaders/sat_point.vert]
---
## Now
A launch pad at night lights nothing in the air: no engine light on cloud, fog or rain. Its floods and beacons are
point sprites (launchFillPadLights), its apron is lit in sat_sky.frag (padFlood / padGround), and its tower and
mount meshes take each flood as a mesh light within 6 km. Only burning engines (launchFillVisuals), droneship deck
floods and meteors are engine lights (engineLightAdd, baked into the engine-light volume).

A far city light (city_sprites.comp, drawn by sat_point) is tested against the half-res scene depth over the 3x3
texels round its pixel: visible by the FARTHEST of them, with a soft edge (smoothstep 0.92..1 of 0.95 x its range).
The scene depth is not jitter-free under the true-surface terrain raster (terrain_raster 4/5, the Low and Medium
presets): it is the raster's distance, drawn with the sky TAA jitter. A light more than about one depth texel
(~2 px) below a crest is still hidden.

## History
- 2026-10-20 .. 2026-12-01 each pad within 300 km was one engine light (~5e4 cd upward, r0 80 m). The light
  volume's radial steps drew concentric bands in rain and low cloud over the Gulf pads and blotches that swam in
  motion (issue_20261201_194841); removed.
- Until 2026-12-01 the city-light test was binary against one filtered depth sample. Under the raster, whole
  stretches of horizon lights blinked between ~200 and ~6 levels with time paused (issue_20261201_195336). Measured
  at its shot 1 (10 paused frames, crop 836x87): per-pixel std 0.82 -> 0.19, p99 23.6 -> 3.6, pixels over 8
  levels 2.68% -> 0.28%.
