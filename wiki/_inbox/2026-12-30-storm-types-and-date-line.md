---
pages: [rendering/clouds/storms.md, rendering/clouds/weather.md, rendering/clouds/march.md, rendering/clouds/temporal.md, rendering/terrain.md]
code: [shaders/cloud_v2_stormmap.comp, shaders/cloud_v2_march.comp, shaders/cloud_v2_resolve.comp, shaders/include/clouds_v2_low.glsl, src/simulations/SatelliteSimWeather.cpp]
---
## Now
**Storm types** (`clouds_v2.storm_model`): 1 Recorded, 2 Towers, 0 Simple, 3 Mixed. Mixed draws single large storms from recordings, with their ice shield, and lines and clusters as
towers. Rules for the towers' height, width, crown and the wisps of high cloud round them: docs/subsystems/weather.md, "Congestus storms". A tower shrinks to nothing as its storm weakens.
**Storm light.** The rule that shades low decks under a storm leaves the storm's own cloud out. The decks get a grey share of the light from the storm's base. Rain takes the cloud above it at its own height.
**Hurricanes.** The storm map's towers do not raise a hurricane's shield; recorded storms under it are drawn as trunk and cap.
**Tornadoes.** The tornado, its wall cloud and the storm's rotation share one place under a trunk of the storm; the foot follows the streamed ground.
**Cloud distance over frames.** The clouds' distance, which decides how much haze lies in front of them, is built up over frames with the same reprojection and weights as their colour while the eye
stands still, zooms or turns; in flight it is the newest frame's. Distances are averaged by ratio, since a small share of a very distant cloud would otherwise move a near one by many kilometres.
**Mountain shadows in the air.** A line of the terrain's Sun map that runs under a point gets slack where it meets level ground, so level ground does not shade the air above it.
**The date line.** The streamed satellite pictures have a gap at 180 E/W (Chukotka, Wrangel Island, Fiji); it is filled with NASA Landsat pictures of 1999-2001 matched to the colours beside it. Within
0.7 degrees of 180 the streamed ground is zoom 9 at the finest, because the finer tiles do not fit each other there.

## History
2026-12-30: one evening's reports on storms, tornadoes, hurricanes and the date line (issue_20261230_134324 to 144834).
