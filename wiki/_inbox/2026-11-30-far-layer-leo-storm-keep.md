---
pages: [rendering/clouds/temporal.md, rendering/clouds/field.md]
code: [shaders/include/cv2_far_lit.glsl, tools/harness/far_fit.py, shaders/cloud_refl.comp, shaders/include/clouds_v2_layers.glsl, shaders/cloud_v2_march.comp, shaders/cloud_v2_cdc.comp, shaders/cloud_v2_combine.comp, shaders/cloud_march.comp, shaders/sat_sky.frag, src/simulations/SatelliteSim.h]
---
## Now
The far cloud layer (full-resolution 2D, `cloud_v2_far.comp`) fades in from 200 km of eye height and is complete at
600 km ("Far cloud layer from / full at (km)", `clouds_v2.far_layer_from_km` 200 / `far_layer_full_km` 600). It has no
storm towers or anvil shields, so with `clouds_v2.far_keep_storms` 1 (default) the volumetric march keeps them: inside
the field it thins every other cloud by the far share and keeps the storm body, and past full share it runs for the
storms alone, skipping rays whose path meets no storm bin. The far layer is hidden by any satellite model nearer than it.
The far layer (and a Reflect mirror's orbital clouds, which share the code) is lit by the volumetric march's own terms on a
slab: the Sun / sky table, the droplets' Mie phase, the low orders and diffuse field (with the face leak), the sky's two
hemispheres; low, mid (water) and high (thin ice) slabs, each integrated over 6 depth samples. Its seven settings absorb
what a slab cannot know and are fitted to the march by `tools/harness/far_fit.py`: sunlight 0.46, sky light 0.75,
density 0.26, slant coverage 0, coverage bias -0.19, edge softness 1.7, low-Sun light 0.21.

## History
Issue 20261130_225726: Reflect mirrors from orbit (which always draw the far layer) looked sharper than the view, which
drew the march up to 600 km. The march's softness is its field's, not its sample rate (orbit block 4x4 / 3x3 / 2x2 and
render scale 0.8 / 1.0 looked alike). Was 600 / 8900 km with the march's output cross-faded (towers faded with it).
GPU ms old -> new: 510 km 20.5 -> 22.0, 1500 km 28.6 -> 21.7, 5000 km 26.7 -> 20.3. The far layer used to draw over
mesh pixels (a dark crescent across a mirror once its share was above 0).
The old far layer was lit by stale copies of the march's pre-table sky model (zenith sky, analytic Sun), a two-stream slab
x a gain and 70% forward-peak transmission: ~1.5x darker, blue-grey and translucent beside the march; its sliders had no
visible effect because its share stayed under the 3% floor below ~2000 km.
