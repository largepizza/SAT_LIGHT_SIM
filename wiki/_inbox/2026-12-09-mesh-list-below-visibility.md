---
pages: [rendering/satellite-meshes.md]
code: [shaders/sat_flare.comp]
---
## Now
`sat_flare.comp` puts a satellite on the mesh draw list whenever its model is wider on screen than the nomination
size, however faint its point would be. The point's visibility cull still decides only the sprite: a satellite
below the threshold gets an invisible point, glow and ocean-glint record, as before. The list holds on average
0.7 more instances in a Starmind cluster near sunset (87.3 -> 88.0).

## History
2026-12-09, QA wave 20261208 c04 (a finding, not a report). Riding with Starmind 397487 at 10x towards sunset, the
Sun flashed through on 30-40% of frames, and at 1x on most frames. The model that blocked the Sun was not the
followed satellite, whose origin is behind the camera at that offset. It was cluster neighbour 397486, 113 m away
and backlit. Its reflected flux toward the eye hovered around `visThresh`. The cull returned before the mesh
listing, so the neighbour left the draw list on each frame the flux dipped under the threshold.
Correlation over 104 captures: every flash frame lacked 397486, and every normal frame had it.
