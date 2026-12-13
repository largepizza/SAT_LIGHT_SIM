---
pages: [rendering/cities.md, rendering/clouds/field.md, rendering/clouds/march.md]
code: [shaders/include/common.glsl, shaders/include/cv2_far_lit.glsl, shaders/cloud_v2_march.comp, shaders/sat_point.frag]
---
## Now
By night the clouds are lit from below by the city light of the night map at mip 3 (39 x 29 km texels at 42 N), read
through a cubic B-spline (`textureBspline` in common.glsl: four bilinear taps, C2-continuous across texel lines, weights
summing to 1). Used by the far cloud layer (`cfSlabLit`, also a Reflect mirror's orbital clouds) and the volumetric
march's city term. The sea's cloud reflection, the lightning pass and the fog / dust city term still read it bilinearly.

A city light sprite (`city_sprites.comp`, drawn by `sat_point.frag`) is tested against the cloud composite at its TRUE
range. Its 0.95 x range is only the margin of the terrain depth test (the half-res ground must not hide a lamp a few
metres above it).

## History
issue_20261212_225127 "City light clouds" (2026-12-12). (1) From 728 km at night the far layer over Spain / France was a
grid of soft squares one to two mip-3 texels wide: `cityBrightness`'s saturating curve (raw / (raw + 0.08)) turned each
texel's bilinear tent into a flat-topped square. Knockouts at the shot: the cloud's transmittance had no grid, its
radiance did, "City light on clouds" 0 removed it, a read at mip 1 shrank the squares 4x. The march showed the same
squares, softer, from 120 km. Cost of the fix: none measurable (far pass 2.106 -> 2.106 ms, march within the reps'
spread, registers unchanged). (2) From 52.7 km over Toulouse the city looked clear while from 13.9 km an overcast covered
it: the deck was there at both heights (transmittance ~0.01 over the city at 52, 30, 20 and 14 km; opaque distance 51.5 km
from 52.7 km); the sprites were tested at 0.95 x 52.4 km, in front of the deck, and drew whole through it. 5% of the range
exceeds a 1-2 km deck's height from ~20-40 km up. Numbers: docs/subsystems/clouds.md, terrain.md.
