---
pages: [rendering/cities.md]
code: [shaders/sat_sky.frag]
---
## Now
The night city pattern (street posts and lines, the major roads from `city_roads.bin`, the glitter points) is filtered
by the pixel's ground footprint as an ELLIPSE: `foot` across the view (the slope clamped at |cos| 0.2, which still
drives every LOD choice) and the real along-view footprint (pixel angle x distance / the slope of the DEM's own normal,
floor 0.01) along it, times the input/output pixel ratio where the pattern is evaluated at the jittered sample
(|cos| < 0.2). Roads and street lines take the ellipse's width across them; posts merge into lines by its width along
the street; three summed street lines give way to their expected mean once the width passes ~half the spacing.
Glitter points stretch along the view to 0.6 x the long axis (window and cell scan stretched with them; past 4x the
level coarsens instead). The slope comes from the DEM normal before the detail octaves: the shading normal, read at the
jittered sample, made the footprint itself flicker. Not in Planetarium (SKY_LITE: no jitter, SPIR-V budget).

## History
2026-12-02, issue_20261202_183246 (Lille from 420 m through a 1.2-degree telephoto): whole roadways flashed with time
paused. The pattern used the clamped `foot` in every direction, 5-50x narrower than the pixel along a grazing view, so
lines across the view and every glitter point were ~0.1 px tall and hit or missed by each TAA jitter phase. Paused,
51 frames, city rows of shot 3: std 0.87 -> 0.15, p99 11.3 -> 1.5, pixels past 8 levels 1.80% -> 0.04% (shot 1:
1.89% -> 0.05%); the lights-off floor of the same frame is std 0.07. Light is conserved within the point process's
variance (fixed exposure, no tonemap: -6..+1%); with the tonemap's contrast the far band reads ~15% darker. Cost
+0.8-1.3 ms GPU at 3 km over Lille (RTX 3070 Ti). The earlier "far light flicker" fix (003f9bfc) was the sprites' depth
test, not this ground pattern.
