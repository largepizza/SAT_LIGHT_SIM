---
pages: [rendering/clouds.md, development/performance.md, development/build-and-run.md]
code: [shaders/cloud_v2_march.comp, shaders/include/cv2_rays.glsl, shaders/cloud_v2_resolve.comp, src/simulations/SatelliteSimCloudsV2.cpp, src/VulkanContext.cpp, src/VulkanContext.h]
---
## Now
The clouds' view march is three compute shaders over one buffer: the walk (a ray through the field, keeping its samples),
the light march (one thread for each sample that needs one, indirect), the shading (light, fog, the output texels). All are
compiled from `cloud_v2_march.comp` by `CV2_STAGE`. The buffer follows what the last frame's rays kept, up to 256 MB (128 MB
in the browser); a larger grid goes through it in bands of rows. GPU ms at 1600x900 on an RTX 3070 Ti, one shader | staged:
hurricane from 164 km 31.0 | 21.3, inside rain 18.3 | 12.9, city at night 17.1 | 12.9, cumulus 15.0 | 13.0, no cloud 10.7 | 10.5.
The image is the same within what two captures differ by.

Allocations have a residency priority: what a frame writes 0.9, other buffers 0.6, big read-only maps 0.35, photo mode's
images 0.25. With 5.4 GB taken by another program a storm view takes 17-18 ms (16.5 alone; 112 without priorities).

## History
One shader at 255 registers until 2026-12-22; the stages compile to 128, so twice as many groups run on a GPU partition.
From v1.2.6 to 2026-12-22 the sea's reflection of volumetric clouds and the adaptive cloud rate were off: they tested for the
dust march's pipelines, which nothing built any more.
