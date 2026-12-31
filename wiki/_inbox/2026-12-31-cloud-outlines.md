---
pages: [rendering/clouds/march.md, rendering/clouds/storms.md, rendering/clouds/weather.md]
code: [shaders/cloud_v2_march.comp, shaders/lightning.frag, shaders/include/cloud_lightning.glsl]
---
## Now
**What lies behind a cloud.** The sky light that passes through a cloud depends on what is behind it. The march looks 7.75 km past the point where it stops through the clipmap, and on to 72 km
through the coarse map, so a cloud in front of a storm is as dark in its body as along its edge.
**Lightning on clouds in front.** On a soft edge between two clouds the flash's light is worked out at both clouds' distances, taken ~7 texels round the pixel, and mixed by the share of each.
**Hurricanes at a low Sun.** The towers under the shield lose the storm's own sunlight below a Sun of 20 degrees (wholly below 6): the shield stands in the way for hundreds of kilometres. With the Sun
near the horizon the Sun volume's levels blend over most of their windows.
**Low clouds under a storm** get 0.85 of the open sky's light as a grey floor (was 0.45).

## History
2026-12-31: leftovers of the 2026-12-30 round (issue_20261230_140141, 20261229_194728, 20261230_143204, 20261230_135023, 20261229_210055).
