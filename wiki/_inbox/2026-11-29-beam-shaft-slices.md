---
pages: [rendering/clouds/march.md, simulation/reflectors.md]
code: [shaders/cloud_v2_beamvol.comp, shaders/cloud_v2_march.comp, shaders/include/beam_vol.glsl]
---
## Now
The Reflect beams' shaft volume (160 x 90 screen tiles x 64 log-spaced depth slices, `cloud_v2_beamvol.comp` kMode 3)
stores, per texel, the beams' light scattered toward the eye integrated to the slice's FAR end (rgb), and in alpha the
centroid of that slice's own light as a fraction of the slice's length. The march's `bvShaftAt` reads the two slice
ends around a depth (no filtering in depth) and rebuilds the inside of the slice as x^p whose mean is that centroid
(its mirror below 0.5; 0.5 = linear). This follows how the light piles up toward the ground on a descending ray. No
measurable cost (3070 Ti, 1920x1009: GPU 24.77 -> 24.74 ms; the march stays at 128 registers).

## History
Until 2026-11-29 a texel held the integral to its slice's middle and the read was linear between middles. With four
boxes the range runs 50 m to ~2000 km, so a slice is ~18% of its depth (5-10 km at a ground 50-70 km away), and the
air's density (the haze's above all) rises several-fold across one on a descending ray: the error repeated slice by
slice, giving bands of constant distance across the beams that slid as the eye moved (issue_20261129_180513, 19 km over
Virginia). Measured band spacing 1.17-1.20x = the slices' 1.18x; denser bake samples (150 m, up to 48 a slice) and
dropping the past-box term changed neither, which is how the read was found to be the cause.
