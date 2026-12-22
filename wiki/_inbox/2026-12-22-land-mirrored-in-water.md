---
pages: [rendering/sea.md, rendering/photo-mode.md]
code: [shaders/water_land.comp, shaders/sat_sky.frag, src/simulations/SatelliteSimWaterLand.cpp, src/simulations/SatelliteSimPhotoMirror.cpp]
---
## Now
Water mirrors the land around it. A half-resolution compute pass marches the drawn terrain from each water point along the
mirrored view ray (34 steps, 60 km) and stores the elevation angle of the skyline that point sees and the light of the land
there. The sky shader compares every pixel's own wave facet with that angle, so a silhouette is sharp on calm water, and the
share of unresolved wave facets that mirror land is a closed-form integral. Land hides the mirrored sky, clouds, aurora,
Milky Way, satellites, stars and planets behind it, in photo mode too. Fades out between 25 and 60 km of height.
`clouds.ocean_land_reflection` (0-1, default 1; 0 on the Low preset, not in Planetarium / Potato).

A lake by day has 0.15 of the open sea's wave amplitude (a short fetch); a storm or more than 5-18 km from the shore brings
the sea's waves.

## History
By day water used to mirror a sky without land; from sunset, land hid the reflected sky only where it was on screen.
