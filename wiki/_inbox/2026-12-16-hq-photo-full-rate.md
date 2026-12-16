---
pages: [rendering/clouds/temporal.md, development/architecture.md]
code: [src/simulations/SatelliteSimCloudsV2.cpp, src/simulations/SatelliteSim.cpp, shaders/cloud_v2_resolve.comp]
---
## Now
An HQ photo (F8) marches every cloud pixel on every one of its frames and averages the frames with equal weight:
frame n of the photo takes 1 / n of the clouds' temporal resolve and of the sky TAA (`cv2HqHistWeight`, the same
running mean an HQ cinematic export's settle frames use). "HQ photo settle frames" (`display.photo_frames`, default
48) is therefore the number of rays in each pixel's mean. The full rate applies up to 9 million cloud-grid pixels
(1920x1009 at photo scale 2 is 7.7 million); a larger photo marches the 2 x 2 sparse grid, never the still or
orbit blocks. A photo at 3840x2018 with 48 frames takes 7-10 s on an RTX 3070 Ti (2.7-3.4 s before).

In a still view the clouds' resolve treats the spike release as a ceiling: a history brighter than 4 x the brightest
of this frame's 7x7 new samples is scaled down to that level and loses age in proportion to what was cut. A new
sample counts for at most 1 + 0.3 / w times the larger of the pixel's history and its four axial neighbours' new
samples (w = the weight an own-ray pixel takes it at: 8.7 x at the still weight 0.039).

## History
Before 2026-12-16 `requestPhoto` asked for the full rate by zeroing `full_rate_above_km` and `sparse_when_still`,
which the full-res cloud grid ignores for its rate; with `full_rate_above_km` at 0 the eye counted as in orbit and
the photo went to the orbit block after 8 quiet frames (4 x 4 at the reporter's settings), blended at the still
weight. 48 frames were 4-12 rays a pixel with a ~25-visit memory, and backlit sunset cloud at a 1.2-degree field
showed rings and squares at the block's pitch (issue_20261215_192512). Measured at that view: the photo's
high-pass sd in the backlit region 6.76 -> 4.36 levels, the window's 3.99 -> 3.32. The release
used to switch the whole history clamp on and zero the pixel's age: on bright backlit bands, whose settled mean is
legitimately several times this frame's brightest sample, converged pixels restarted from single rays in step with
the sparse block and drew a dot grid.
