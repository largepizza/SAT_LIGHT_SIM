---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp]
---
## Now
Rain takes no part in the sky's light through thin cloud (`clouds_v2.sky_light_through`). What stands behind a rain shaft shows through it by e^-depth alone, so distant
clouds and hills are veiled. Cost: under 0.1 ms a frame.

## History
2026-12-30: the light-through term of 2026-12-29 had counted rain as thin cloud, and bright clouds shone through a shower.
