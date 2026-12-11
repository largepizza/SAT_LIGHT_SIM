---
pages: [development/controls-and-settings.md, development/harness.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimCamera.cpp]
---
## Now
Go to (riding with an object) moves where you look, with the same basis as free flight: W / S along the view
(`camFwd`), A / D along the camera's right (rolled with it), Q / E along `camVertMoveDir()` (straight up / down while the
horizon auto-levels, below `camera.auto_level_km`; along the screen's up when it is free). With the aim locked on the
object (T, "Aim: locked"), W flies straight at the object and S backs away; a W step never passes it. The Go
to-specific rules are unchanged: speed 0.6 x the distance to the object per second (boost x10, fine x0.1), the 100 km
distance that ends Go to, the ground floor (the camera slides along it), no movement while typing, in the console or
during a cinematic. The harness's `inertial move fwd= right= up= boost=` now drives Go to's movement too.

## History
Until 2026-12-10 (issue_20261210_183404) Go to stepped along the level heading, its right and the local up: W never
changed the height, only Q / E did, while free flight had flown where you look since the 2026-11-14 camera revamp.
Measured at the reporter's Starmind at 984 km: W looking down 30 deg flew at -0.004 deg before, -30.000 after; the
speed law held to 1.0000 per frame in both.
