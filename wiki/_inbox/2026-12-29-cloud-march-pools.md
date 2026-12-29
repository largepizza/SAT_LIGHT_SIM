---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp, shaders/include/cv2_rays.glsl, src/simulations/SatelliteSimCloudsV2.cpp]
---
## Now
Each ray of the staged march owns its first four samples; further ones come from a shared pool sized by an earlier frame.
When the pool is full, the ray's last two samples stand for all that follow, one for thin ice and one for other cloud, each chosen in proportion to its weight.
The room between samples and light entries is split by fixed proportions. Cost: +0.25 ms of march at 1920x1009 (RTX 3070 Ti).

## History
2026-12-28: before, all samples came from the pool. A fast dive into a layer drew dark 32-pixel squares for a frame, and HQ photos had dark strips.
