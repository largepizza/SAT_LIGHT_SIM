---
pages: [rendering/launch-visuals.md, simulation/kessler.md]
code: [src/simulations/SatelliteSim.h, shaders/cloud_march.comp, shaders/cloud_refl.comp, shaders/include/smoke.glsl]
---
## Now
The dust buffer shared by plumes, flames, wildfire smoke, tornadoes and Kessler dust holds 2,048 Gaussians a frame
(`kMaxDustClouds` == `kDustMax`). The engine lights, smoke layers and their side data follow it at 2048 +. With sixteen
launches in 38 minutes (20 February 2041, 12:20 UTC, from Texas) plumes and flames have 1,723 places for 3,003 pieces, and
most launches keep 27-87 pieces. The diagram's and the budget paragraph's "1024 entries" are now 2048.

## History
1,024 entries left 642 places there: two older launches were drawn with 2 of 53 and 16 of 58 pieces, so plumes went out as
new ones lit.
