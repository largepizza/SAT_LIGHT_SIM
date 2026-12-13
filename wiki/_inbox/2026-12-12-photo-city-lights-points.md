---
pages: ["new: simulation/photo-mode.md", rendering/cities.md]
code: [src/simulations/SatelliteSimPhotoCity.cpp, shaders/city_sprites.comp, src/simulations/SatelliteSimPhotoScene.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, src/photo/SkySpectrum.cpp, docs/subsystems/photo-mode.md]
---
## Now
A photo-mode exposure draws the far city lights as point sources, the same lattice the eye draws as point sprites
(`city_sprites.comp` compiled with `-DCITY_SENSOR`): same cells, same occupancy, same hand-off footprint at the
scene render's pixel. Each light carries its cell's share of the night map's light (1.0 = 0.5 cd/m^2 seen from
above) as an isotropic lamp, over 1/r^2 and the slant air, times the night and the render's terrain occlusion
(the farthest surface of the 3 x 3 render pixels round it), in electrons through the instrument with the PSF. Its
colour is one lamp (sodium, warm / cool LED, metal halide) drawn from the place's lamp mix, seen directly
(`photo::cityLampRgb`, no air scatter). While the scene render runs for such an exposure the ground hands all of its
glitter to the points (the eye keeps 0.6 for display), so no light is counted twice. Only with the scene in the
exposure; `sensor set city=0|1`; `sensor state` -> `city`.

## History
Issue 20261212_174412 ("City lights do not show"): the eye's shot showed Huntsville on the horizon, the 1 s
landscape frame only a faint stepped line (the render's sub-pixel glitter), and the render kept only 60 % of the
glitter in the sprites' zone. The same report's "stripes across bright streaks" were Starmind X-ring formations:
ten satellites on a 1.5 km ring drawn as ten parallel 1-px streaks (each smooth within 0.6 % along its length).
