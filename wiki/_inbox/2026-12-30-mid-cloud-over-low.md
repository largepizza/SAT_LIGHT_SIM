---
pages: [rendering/clouds/march.md]
code: [shaders/include/cv2_far_lit.glsl, shaders/cloud_v2_far.comp, shaders/cloud_refl.comp]
---
## Now
In the far cloud layer, middle cloud over lower cloud is never darker than the lower cloud alone (`cfOver`): the light one cloud passes down to another comes back from it.
Over open ground a middle cloud attenuates as before. The clouds seen in a satellite's mirror (`cloud_refl.comp` Part B) use the same rule; those mirrored in water do not have the term. No measurable cost.

## History
2026-12-30: the middle layer's cloudlets covered the low cloud by e^-depth alone and showed as grey-blue patches on hurricane shields and fronts from orbit.
