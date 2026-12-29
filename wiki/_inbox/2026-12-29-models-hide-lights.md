---
pages: [rendering/points-bloom-glare.md]
code: [shaders/include/mesh_hide.glsl, shaders/sat_point.frag]
---
## Now
Points on the ground (city lights, fires, lamps) and mirrored points in water are hidden by the 3D models in front of them: they read the model pass's own per-pixel distance besides the ground's.

## History
2026-12-28: city lights shone through models since the models got their own pass on 2026-12-08.
