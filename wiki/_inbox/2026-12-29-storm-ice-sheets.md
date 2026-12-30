---
pages: [rendering/clouds/storms.md]
code: [shaders/include/clouds_v2_low.glsl, tools/storm_bake/bake.py]
---
## Now
Recorded storms carry a mark for thin ice, weighted by the time since that air last rose faster than 4 m/s (5 to 20 minutes) and by the distance from the nearest updraught (one
minute per km). Where it is set, the column is thinned from below by up to 45 % of its depth, loses density toward its underside and rim, and shows fibres along the outflow instead
of billows. Setting `clouds_v2.storm_ice` (0 / 1, default 1); it needs the library packed with `bake.py ice`. Known limit: some broad lit faces are still smooth.

## History
2026-12-29: anvils and arms were smooth lobes.
