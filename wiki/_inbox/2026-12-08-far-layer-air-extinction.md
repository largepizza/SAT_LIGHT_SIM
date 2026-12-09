---
pages: [rendering/clouds/march.md, history/known-issues.md]
code: [shaders/cloud_v2_far.comp, shaders/include/cv2_far_lit.glsl, shaders/cloud_refl.comp, shaders/sat_sky.frag, tools/harness/far_fit.py]
---
## Now
The far cloud layer (cloud_v2_far.comp, which draws the low clouds from orbit from `far_layer_from_km` to
`far_layer_full_km`) sees its light through the air between the eye and the layer, as each volumetric march sample
does: x e^-(Rayleigh + Mie column, eye to the 1.5-km sphere), the curved Chapman column of atmosphere.glsl.
sat_sky.frag adds the haze in front of the layer up to that same sphere, so the layer's light and the haze over it
are not counted twice.

The slab's optical depth follows the Sun. "Far cloud layer density" (`far_layer_density`, default 0.26, fitted on
views with the Sun 6 deg up) stands in for the 3D tops' self-shadow, which a uniform slab cannot cast. Turrets of
aspect ~1 shade a share 1 - e^-(tan zenith) of the field, so the setting is applied in that share of its log:
tau x density^(1 - e^-(tan zenith)) (`cfDensityScale`, cv2_far_lit.glsl; the far pass and a mirror's far clouds both).
A grazing Sun, night, and the fit views keep the fitted factor; a high Sun gets the column's own depth, so an overcast
deck is as opaque and white from 9,000 km as the march draws it from 300 km. tools/harness/far_fit.py fits against
five views: four broken-cumulus views at a 6-deg Sun and a near-overcast tropical deck under a 75-deg Sun, nadir from
600 km (loaded from issue_20261208_232440), with `--iters N` rounds.

## History
Issue_20261208_232440 "Day clouds read as blue" (tropical Pacific deck, Sun 75 deg): the brightest tops' display
R/B 0.985 at 273 km (march), 0.84 from 400 km (far layer) to 0.81 at 9,259 km; the march alone 0.97-0.98 at every
altitude. Two causes: no air in front of the far layer (fixed first: shot 1 0.836 -> 0.855) and a density fitted
under a grazing Sun that made a noon deck a translucent quarter of its depth. With the Sun-dependent density: shot 1
0.964, shot 2 0.980 (was 0.907), shot 3 (273 km) 0.980 unchanged; the 350 -> 400 km hand-over step -0.100 -> -0.001,
every step <= 0.014; far_fit score of the four fit views unchanged (1.107), the deck 1.19 -> 0.45; far pass +0.003 ms.
A constant density could not fit both (0.26: deck 1.36; 1.0: fit views 1.05 -> 1.43). Still open: the deck's darker
half is bluer than the march's (top-50% R/B 0.89 vs 0.97).
