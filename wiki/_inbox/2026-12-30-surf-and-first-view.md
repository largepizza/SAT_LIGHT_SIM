---
pages: [rendering/sea.md, rendering/clouds.md, simulation/weather.md]
code: [shaders/sat_sky.frag, src/simulations/SatelliteSimCloudsV2.cpp, src/simulations/SatelliteSimWeather.cpp]
---
## Now
Breakers stand only where the swell runs onto the shore: weighed by the angle between the swell and the direction to the shore, by land upwind up to 5 km out, and none
where land lies on opposite bearings within 150 m. They run in at about 3 m/s in pieces of 30 to 150 m; the sea state sets how far out (30 to 75 m) and how wide. The
swell's direction is an estimate from the open side of the water map and the wind belts, because the drawn waves have none. At night foam is never darker than the water
under it. The distance to the shore is searched along the bearing that meets land (streamed ground).

The weather cube is baked once more when its storm index arrives late, paused or not. The Sun volume's running mean starts over when the clouds change while the clock
stands, so a view looks the same whatever the way to it.

## History
2026-12-30: the shore's distance was guessed from two heights and read 15 m over half of the near sea, which drew loops. The first paused view after the start showed
storms without the cloud round them and a sea lit through clouds that were no longer there.
