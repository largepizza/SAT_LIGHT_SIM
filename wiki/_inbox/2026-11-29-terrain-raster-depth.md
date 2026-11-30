---
pages: [rendering/terrain.md, rendering/hardware-tiers.md]
code: [shaders/terrain_raster.vert, shaders/include/terrain_raster.glsl, shaders/scene_depth.comp, src/simulations/SatelliteSimTerrainRaster.cpp]
---
## Now
The terrain's depth starts from a rasterized mesh. Each frame the ground is drawn as a GPU-displaced polar grid round
the observer's nadir (512 columns of azimuth x up to 1024 rings at radii a sinh(c k), spacing ~1.2% of the distance
from the eye, which is the march's geometry LOD) into a D32 reverse-Z depth buffer with a vertex stage only. Each
vertex is lifted to the marched surface: DEM, the height clipmap's value octaves, the erosion. The half-resolution
depth pass takes the nearest mesh depth over each texel as the start of its march, steps back if that start is inside
the true surface, and refines to the hit; the full-resolution sky pass starts from that as before. The image's terrain
is still the marched surface, never the mesh. Setting: `clouds.terrain_raster` (settings.json, default 1, no UI; 0 =
the quarter-resolution march from the eye it replaced). Only the azimuth sectors inside the frustum are drawn.

Measured on an RTX 3070 Ti at 1920x1009, depth passes then GPU frame: Alps from the ground 3.19 -> 1.26 ms (29.4 ->
27.9), Grand Canyon rim 3.72 -> 1.75 (27.8 -> 25.4), Big Sur 3.30 -> 1.90 (29.9 -> 27.6); Low preset 1.91 -> 0.70 and
2.33 -> 1.24; within noise from 30 km and from orbit.

## History
Phase 3 of the render backend rework (2026-11-29). The plan called for replacing all three terrain marches (quarter,
half and full resolution) with the mesh. Measured first: the full-resolution march already resolves in the minimum
number of steps everywhere but on silhouette lines, and the 8-9 ms the terrain adds to the sky pass on the ground is
shading, so only the depth passes had time to give. A mesh that is itself the surface would need the erosion's
pixel-scale creases in its vertices and a world-fixed lattice; it was not built. Raising the mesh so every start is
outside the surface measured slower than stepping back from an unraised one.
