---
pages: [rendering/terrain.md, rendering/index.md, development/profiling.md]
code: [shaders/terrain_raster.vert, shaders/terrain_raster.frag, src/simulations/SatelliteSimTerrainRaster.cpp, shaders/scene_depth.comp, shaders/sat_sky.frag, src/simulations/SatelliteSimTerrainClip.cpp]
---
## Now
Below 30 km eye height, a polar grid round the observer (640 sinh-spaced rings x 256 bearings) is displaced in the
vertex shader by the surface the terrain marches see (DEM + the clipmap's value octaves + the erosion) and rasterized
at the sky pass's own resolution, projection and TAA jitter into an R32F distance (+ reverse-Z D32 depth). Each vertex
is lifted above the true surface (the highest of five heights round it, + the bound on the octaves its LOD leaves out,
+ 0.03 x the cell + 0.25 m), so the distance is a conservative seed: it replaces the quarter-res march as the seed of
scene_depth.comp's half-res march, and sat_sky.frag starts its full-res march at the larger of the half-res seed and its
own pixel's raster distance and skips the march where its ray misses the mesh. Both marches still finish on the true
surface; the image and the shared depth stay the marched ones. Settings: `clouds.terrain_raster` (1; 0 = the
quarter-res march, 2 / 3 debug: seed only the depth / only the sky), `clouds.terrain_raster_lift` (0.03),
`clouds.terrain_raster_samples` (5; 1 = one height a vertex, wider bound); env `SATLIGHTSIM_NO_TERRAIN_RASTER=1`. Off
with the clipmap off, any terrain debug view, knockouts 1 / 1024. Harness state: `observer.terrain_raster`.

## History
Phase 3 of the render-backend rework plan (.plans/RENDER_BACKEND_REWORK_PLAN.md), which expected the raster to delete
all three terrain marches (-6 to -11 ms). Measured instead (RTX 3070 Ti, Low, interleaved A/B): depth bucket low_day
1.44 -> 0.90 ms, low_sky_up 1.48 -> 1.05, low_city 0.90 -> 0.82, a sea-level storm 0.20 -> 0.28, 2 m in the Alps
0.48 -> 0.55; GPU frame -0.5 / -0.3 / -0.2 / +0.05 ms. The raster costs 0.18-0.23 ms, nearly all vertex heights. The
full-res march cannot go: the seed is a bound, not the surface, and that march already resolves in a step or two from
the half-res seed; the sky pass's terrain cost is shading. Parity: sky-only seeding is pixel-identical; the full raster
moves 0.6-2.7% of pixels by > 8 levels (unbiased close-up shading noise: the march's hit test lands a centimetre
elsewhere from another start), no silhouette or geometry error; tstab on <= off in all 12 motion scenarios.
