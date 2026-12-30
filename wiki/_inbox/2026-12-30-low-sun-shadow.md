---
pages: [rendering/clouds/lighting.md]
code: [shaders/cloud_v2_lightning.comp, shaders/include/cloud_lightning.glsl, shaders/cloud_v2_march.comp]
---
## Now
The clouds' shadow is kept in four nested grids of parallel rays toward the Sun. With the Sun higher than about 22 degrees each ray stores how much sunlight is left at 48 heights. Near the
horizon a ray crosses only a few hundred metres of height in tens of kilometres, so the three finer grids store it at equal distances along the ray instead, 1, 4 and 16 km apart, and count the
clouds beyond the last point to the top of the cloud layer. Each grid changes over where both ways are equally fine (about 22, 5.5 and 1.4 degrees). Compared with following every ray through the
clouds, 68 to 97 % of the false red at sunset is gone and at least 93 % of the golden light is kept. The sea under a deck with the Sun just below the horizon still receives too much light. High ice
cloud keeps its own shadow estimate (`clouds_v2.low_sun_ice` 0).

## History
2026-12-30: at sunset, clouds behind a storm were lit red as if nothing stood before them.
