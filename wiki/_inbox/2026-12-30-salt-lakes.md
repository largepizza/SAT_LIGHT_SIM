---
pages: [rendering/terrain.md]
code: [shaders/include/terrain_stream.glsl, shaders/terrain_clip_bake.comp, src/simulations/SatelliteSimTerrainStream.cpp]
---
## Now
A lake is told by its flat ground (slope under 0.03). The fine elevation tiles of a salt lake are whole metres with about 2 m of noise and fail that test, so over a lake
of the water map the bake takes the ground of zoom 10 wherever zoom 10 is flat, out to the shore as drawn. The CPU's ground height follows the same rule (0.08 m at most
between the two on Lake Poopo). Reservoirs in canyons keep the water map's coarse outline.

## History
2026-12-30: up to 47 % of Lake Poopo near the eye was drawn as ground.
