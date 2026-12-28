---
pages: [rendering/moon-and-eclipses.md, rendering/refraction.md]
code: [shaders/sat_sky_phone.frag, shaders/turb_warp_grid.vert, shaders/turb_warp_grid.frag, src/simulations/SatelliteSimTurbulence.cpp]
---
## Now
A phone draws the Moon from the same map and lunar frame as the desktop: libration, relief, phase law, lunar eclipses, refraction near the horizon, a limb one pixel wide.
It leaves out the shadows that mountains cast. The disc's overall level is limited so that a full Moon's seas stay readable at the night exposure.
The shimmer of the air is worked out at the corners of an 8-pixel grid on a phone and in every pixel on the desktop.

## History
2026-12-28: until then a phone pressed the whole map, far side included, into the disc, turned it by the celestial pole, blurred the limb over 17% of the radius and had no
lunar eclipse.
