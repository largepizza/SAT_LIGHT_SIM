---
pages: [sound/ambience.md]
code: [assets/sound/ambience/ambience.json, src/simulations/Ambience.cpp, src/simulations/SatelliteSimUI.cpp]
---
## Now
The ambience has seven groups, each with a gain on the Sound tab's Ambience mix: wind, water, nature, city, space,
machines and beams. `beams` holds only the two Reflect beam layers, `beam_glare` (the pad answering flares glaring
on screen) and `beam_site_hum` (the bass pedal near converged beam sites); its slider is "Reflect beams", default
1.2, persisted as `audio.ambience_groups.beams`. 0 silences the beam sound without touching the rest of space.

## History
Until 2026-12-02 both beam layers were in the `space` group, so their only volume control was the shared "Space"
slider. The new group's default equals space's, so the default mix did not change.
