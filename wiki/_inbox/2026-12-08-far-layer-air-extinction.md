---
pages: [rendering/clouds/march.md, history/known-issues.md]
code: [shaders/cloud_v2_far.comp, shaders/sat_sky.frag]
---
## Now
The far cloud layer (cloud_v2_far.comp, which draws the low clouds from orbit from `far_layer_from_km` to
`far_layer_full_km`) sees its light through the air between the eye and the layer, as each volumetric march sample
does: x e^-(Rayleigh + Mie column, eye to the 1.5-km sphere), the curved Chapman column of atmosphere.glsl.
sat_sky.frag adds the haze in front of the layer up to that same sphere, so the layer's light and the haze over it
are no longer counted twice. Known issue: over an overcast or near-overcast deck the far layer is a translucent,
broken quarter of the march's optical depth (`far_layer_density` 0.26, fitted 2026-11-30 on broken cumulus), so a
deck seen from above ~400 km reads blue-grey and dimmer than the same deck drawn by the march below that height.

## History
Issue_20261208_232440 "Day clouds read as blue" (tropical Pacific deck, Sun 75 deg): the brightest tops' display
R/B 0.985 at 273 km (march), 0.84 from 400 km (far layer) to 0.81 at 9,259 km. The march alone stays 0.97-0.98 at
every altitude. Adding the extinction: 0.834 -> 0.861 at 600 km, the reporter's shots 0.836 -> 0.864 (9,259 km) and
0.907 -> 0.930 (2,277 km). Far layer density 1.0 would bring the deck to 0.971 but worsens the fit on broken cumulus
(far_fit score 1.05 -> 1.43): open, needs a deck-aware opacity and a refit.
