---
pages: [simulation/launches.md, rendering/pipeline.md]
code: [src/simulations/SatelliteSimPlumeShell.cpp, shaders/plume_shell.comp, src/simulations/SatelliteSimLaunches.cpp]
---
## Now
Aged high-altitude launch exhaust (above ~40-60 km, older than ~75-180 s) is drawn by a dispersed plume shell, not by
3D Gaussians. launchFillVisuals hands each parcel's cross-section over continuously (shell share x + 3D share (1 - x)
= the old total), from the un-decimated parcel polyline, as ribbons. SatelliteSimPlumeShell.cpp splats them into two
128x128 eye-tangent-plane maps (band 0: 35-115 km mesospheric sheets; band 1: 92-240 km vacuum bells) of column, mid
height, vertical sigma and age. shaders/plume_shell.comp (after nlc_shell / smoke_layer) integrates curved rays through
them with exact erf vertical shares, ice Mie optics and Earth-fixed domain-warped cirrus structure from the cloud shape
volume. Young plume, jellyfish streaks and staging bricks stay 3D. Rim Gaussians fade out over 45-120 s of age.
Setting: `launches.plume_shell` (default true; false = the old Gaussians, flattened along the true vertical, max 4:1).
Cost 0.32-0.81 ms GPU, 1.7-2.3 ms CPU on the report's views; GPU totals dropped 0.7-6.0 ms. Not on Planetarium/Potato.
Harness: `state` -> plume_shell, `clouds_v2.pass_ms.plume_shell`, `shaders reload plume_shell=<spv>`.

## History
2026-12-01, issue_20261201_195523: aged trails were decimated knots (decOf up to 64) as 15-190 km Gaussians (345-375
covering 60-199 screens), flattened 30:1 along an axis perpendicular to the tilted chord (diagonal needle cores), with
line-of-sight rim sprites that rotated with the camera. GPU before/after (1920x1009): shot 5 18.55 -> 14.91 ms,
shot 6 29.78 -> 23.82, shot 7 30.52 -> 26.87.
