---
pages: [rendering/sea.md, rendering/cities.md, rendering/photo-mode.md]
code: [shaders/city_sprites.comp, shaders/water_points.comp, shaders/include/terrain.glsl, src/simulations/SatelliteSimPhotoCity.cpp]
---
## Now
Water mirrors city lights: each light of the sprite lattice, near and far, is mirrored as up to 24 glints of wave facets, so
calm water shows vertical streaks and waves break them up. The facet for a lamp is solved in closed form (a quadratic for the
hit distance), at any eye height. Faint lamps are drawn by chance, weighted so that the light is kept. Only land nearer than the lamp hides it. Photo mode draws the
same lights as electrons on the sensor (about 3,000 of them, weighted so that the total is every light's). Runs with
`clouds.ocean_land_reflection` and `clouds.ocean_point_reflections`, from sunset, fading out from 300 m to 1 km over the water.

Sheltered sea (harbours, sounds, fjords: judged by the mean shore distance over ~30 km) keeps 0.08 of the wave amplitude at
night, unless a storm is over it; by day it has the open sea's waves.

## History
Mirrored points were satellites, stars and planets only, and all sea-level water kept open-sea waves at night.
