---
pages: [simulation/wildfires.md, development/controls-and-settings.md, development/ui.md]
code: [src/simulations/SatelliteSim.h, src/simulations/SatelliteSimUI.cpp]
---
## Now
Wildfires (and so their smoke, light, flames and burn scars) are OFF by default: `clouds_v2.wildfire_rate` = 0
(Weather window > Controls > WILDFIRES, "Wildfires x", 0-10). At 0 every wildfire path returns early
(weatherFillWildfires, smokeLayerBuild, weatherFillFireParams, recordWildfireGround, recordSmokeLayer): no GPU or CPU
cost. The opening (intro) starts at 350 m above sea level (~295 m above the Mississippi delta ground), not on the
ground; the forest/dawn bird layers (ambience.json: full at 30 m AGL, silent at 300 m) are inaudible there.

## History
2026-12-01, issue_20261201_201332: wildfires were on (rate 1) by default; one fire in reach cost ~8 ms of cloud march
at 1600x900 (report shot 1: 21.3 -> 13.0 ms cloud march, GPU 29.4 -> 20.4 ms with it off) and the smoke cut dark
blocky holes in the cloud deck. Off until the plume rework. The settings key was renamed from `clouds_v2.wildfires`
to `clouds_v2.wildfire_rate` so saved 1.0 values (settings.json, the tour's cinematic key patches) read as off once.
issue_20261201_203017: the intro started at 54.56 m (the ground), birds_dawn at gain 0.29 drowned the music.
