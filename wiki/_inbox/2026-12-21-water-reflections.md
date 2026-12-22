---
pages: [rendering/sea.md, rendering/photo-mode.md]
code: [shaders/sat_sky.frag, shaders/water_points.comp, src/simulations/SatelliteSimWaterPoints.cpp, src/simulations/SatelliteSimPhotoMirror.cpp]
---
## Now
At night water mirrors the sky as the sky's own pixels show it: the Milky Way and the natural sky glow go through the same
extinction, night-vision colour and exposure, times Fresnel, and are added after the tone curve. From sunset, land in the
mirrored direction hides the reflected sky (0.15 of the light is left, the land's own). Lakes lie calm at night: slope
spread ~0.1 degree against the open sea's ~14 degrees; a storm or more than 5-18 km from the shore brings the sea's waves.

Satellites, stars (to V 4.5) and planets are mirrored about the local water plane at the point that reflects them (each
water body's own level, the Earth's curvature) and drawn as up to 16 glints of wave facets that share the source's light x
Fresnel x wave masking. `clouds.ocean_point_reflections` (default on) switches them. Single glints fade with height
(half at 800 m) and the pass is off from 40 km. Photo mode's exposures collect the same images with satellites to V 7
(`sensor set mirror=0` turns them off).

## History
The band used to be added before the tone curve, whose toe crushes a faint colour's blue: a neutral Milky Way lay orange on
the water (10.9 / 7.9 / 7.2 levels, 3 / 3 / 7 without it). A lake with a 0.3-degree slope spread already merges satellite
trails into one glow; 0.1 degree keeps them apart.
