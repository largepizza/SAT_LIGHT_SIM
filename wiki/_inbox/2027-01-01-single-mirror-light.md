---
pages: [simulation/reflectors.md]
code: [src/simulations/SatelliteSim.cpp, shaders/sat_orbit.comp, shaders/include/beam_vol.glsl, shaders/cloud_v2_resolve.comp]
---
## Now
A mirror that is not locked on a target site lights what it passes over: a pool about 6 km wide on ground, water and cloud, some 23 full Moons bright, with its shaft in the air. This covers mirrors
turning from one site to the next and mirrors turning back to their idle attitude. The 48 nearest are kept; near the eye one of the light volume's four boxes holds them, farther out they are ground spots. At 10x time the
light is a quarter and from 60x it is off, because each pass would be a flash of a frame or two. Setting `clouds.passing_beams` (on, no slider). Cost 0.3 to 0.8 ms a frame (RTX 3070 Ti, 1600 x 900).
Presets without volumetric clouds show the ground spots only.

## History
Since 2026-09-28 only mirrors locked on a site lit anything, because sweeping mirrors dragged their site's light with them. Each beam is now split between its site and the place it points at (issue 20270101_173637).
