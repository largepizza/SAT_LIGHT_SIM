---
pages: [rendering/clouds/weather.md]
code: [src/simulations/SatelliteSimCloudsV2.cpp, src/simulations/SatelliteSimHarness.cpp]
---
## Now

`SatelliteSim::recordWeatherEvolution` continuously updates the visible cap of the 2048-per-face weather cube
(`weatherViewRect`, `clouds_v2.weather_rect_bake`) whenever sim time advances from ground and low-altitude viewpoints.
When the sum of the visible rectangle area shares across in-view faces (`totalRectShare`) is at most `0.25` (typical
for ground through ~50 km altitude, ~8–15% of one face), all non-empty visible rectangles bake together at a `0.15 s`
sim-time cadence (`rectDue`) — every frame at `10x` and faster (~0.32 ms on RTX 3070 Ti for 15% area across two faces)
and every ~9 frames at `1x` (~0.036 ms/frame amortized, sub-LSB of 8-bit coverage). Above `totalRectShare = 0.25`,
`rectDue` ramps linearly back up to `due` (`clouds_v2.weather_tick_s`, default `10 s`) over `[0.25, 1.0]` so orbital
performance is unchanged. Background full faces and outside-rect areas continue to refresh at `4 × due` in 4-frame row
slices outside fast time warp, and `cv2WxRectT[f]` records the last write time of each face's rect (updated by both
rect and full bakes) so lag tracking works symmetrically in forward and reverse time. Harness `state` exposes
`weather.cube.rect_lag_s` alongside `face_lag_s`.

## History

Replaces the `10 s` freeze-and-slice cadence at `1x`, `10x`, and `1 min/s` (where `6 * frameDt <= due` bypassed
`weatherViewRect`), which caused clouds near the coverage threshold to pop, thin, or reshape in discrete 10-second steps
during timelapses (`issue_20261207_124735`, Topaz Solar Farm, `REV 10x`, where coastal-mountain `oro` drift and
`evo_window_h = 0.1 h` evolution accumulated up to 32–79 luminance-level jumps across 9–10 s of cube lag). Also fixes a
reverse-time bug where `std::max(cv2WxRectT[f], cv2WxBakedT[f])` ignored newer rect bakes when running backwards in
time.
