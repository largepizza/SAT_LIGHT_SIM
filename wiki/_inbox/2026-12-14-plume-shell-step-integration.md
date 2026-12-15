---
pages: [simulation/launches.md, rendering/atmosphere-and-sky.md]
code: [shaders/plume_shell.comp]
---
## Now
The dispersed high-altitude plume shell (`plume_shell.comp`) marches each ray segment in a fixed number of steps
(24 for band 0, 14 for band 1; a band-1 step holding tau is integrated in 4 pieces). Each step reads the shell map at its two ends and treats the map as linear along the
step, so the height above the sheet's middle is linear too: the step's share of the Gaussian sheet is an erf and its
centroid is closed-form. Optical depth, the Earth's shadow, the Sun's transmittance and the 3D structure are taken at
that centroid. The step grid does not move with the ray's Earth-tangent point.
Cost of the pass at 1920x1009 on an RTX 3070 Ti: 1.6-2.4 ms at the two reports' views (0.7-1.1 ms before).

## History
Until 2026-12-14 each step read the map at its midpoint. A thin (2-4 km) sheet falls in one step, so the read sat up to
half a step (~75 km) from the crossing and jumped a step whenever a step boundary passed the sheet's height: regular
horizontal bands 14-22 px apart in grazing views from 90-130 km (issue_20261213_123117, issue_20261214_195320). A dark straight-edged
region seen from inside band 1 (92-240 km) needed the 4 band-1 pieces; their cost (+0.9-1.3 ms) is still open.
