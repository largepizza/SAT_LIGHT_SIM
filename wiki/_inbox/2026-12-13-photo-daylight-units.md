---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoScene.cpp, shaders/sat_sky.frag, shaders/cloud_v2_sunlut.comp, docs/subsystems/photo-mode.md]
---
## Now
Photo mode's physical scene render (`sat_sky.frag -DSKY_SENSOR`) has every Sun-lit term in u (1 u = E_sun / pi).
The air's in-scatter is x 1/4. The Sun / sky table is baked x G / 4 while a physical render runs
(`photoSceneLutGain`), so the clouds, the march's fog and dust, the far cloud layer and the terrain's sky light are
x 1/4 as well. Those quantities are 4 pi L / E_sun because the phase functions have a mean of 1. The sensor's ground
is Lambertian (cos, not the eye's 1.5 x cos). Its bounce light is the face's ground view (0 for flat ground), and
"Terrain sky light" is held at its physical 8. The eye's variants are byte-identical.

## History
Before 2026-12-13 (issue_20261213_014255) only the air was x 1/4. In a daylight photo the clouds were 4 x too
bright: opaque cloud 60-90 deg from a 35-degree Sun read 1.97 u, twice a white sheet facing the Sun. The sunlit
ground was about 2 x too bright: 0.356 u, now 0.199. So the sky printed dark navy between blown-out clouds. After
the fix, at Tucson in January at noon: zenith 0.042 u (1670 cd/m^2; Kittler's clear sky at Linke turbidity 2.5-3 gives
0.038-0.050), opaque cloud 0.51 u. On the metered frame, clear sky / near ground went from 0.105 to 0.167. What still
separates it from a real desert day (~0.23-0.28) is shared with the eye: the day map read as an albedo of 0.36 where
a real one is ~0.2-0.25, and the aerosol at an eighth of a clear day's.
