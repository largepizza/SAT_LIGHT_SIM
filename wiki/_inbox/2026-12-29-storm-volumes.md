---
pages: [rendering/clouds/storms.md]
code: [src/simulations/SatelliteSimStormVol.cpp, tools/storm_sim/storm_sim.cpp]
---
## Now
Thunderstorms are recordings of simulated storms (docs/subsystems/weather.md "Storm volumes"; the far layer's hurricane there too). Setting `clouds_v2.storm_model` (1 recorded,
0 formula). The file `assets/storms/storms.slib` (made by tools/storm_bake, 109 MB, not in git) has to ship with a release; without it the old storms are drawn.
With model 1, tower radius, cumulus reach and cumulus top are capped at 6, 12 and 4.5 km.

## History
2026-12-29: before, storms were built from a formula. Cost against them in a storm view: +1.7 to +1.9 ms (RTX 3070 Ti, 1920x1009).
