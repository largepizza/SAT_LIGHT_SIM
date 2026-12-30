---
pages: [rendering/clouds/field.md]
code: [shaders/include/clouds_v2_low.glsl]
---
## Now
The low cloud base varies with the cloud's condition. Convective clouds sit up to 68 m above or below the region's level over 1-8 km, clouds in rain up to 180 m lower. The
underside has relief that only raises it: about 130 m on a fresh cumulus, 300 m on a deck, 450 m under rain, at most 0.35 of the cloud's depth, none at its thin edge. Cloud water is
patchy over 200-800 m (lognormal, mean kept), and this patchiness, not the relief, makes most of the visible light and dark on an underside. The same field feeds the view, the light
march and the shadows. Setting "Natural cloud bases" (`clouds_v2.natural_bases`, default 1). Storm clouds and the light tiers do not have it. Midday clouds change little.

## History
2026-12-29: bases were one flat level per region.
