---
pages: [rendering/points-bloom-glare.md, simulation/visibility.md]
code: [shaders/sat_orbit.comp, src/simulations/SatelliteSim.h, src/simulations/SatelliteSim.cpp]
---
## Now
The naked-eye gate (the stars' limit, applied to satellites in sat_flare.comp) judges a satellite formation by what the
eye sums, not by screen pixels. A cluster within the eye's summation diameter (Ricco's area) is one point gated on all
C members' light; one 3x wider is C separate points, each gated on its own light x C^(1/3) (the gate's (I / Ilim)^3
slope: C chances to see one). The diameter is 3 arcmin where the cones set the limit (the darkest sky brighter than
17.3 mag/arcsec^2: twilight, a city, moonlight), 8 arcmin under a dark sky, linear in between to 19.3; a zoom of
magnification M makes a cluster M x wider to the eye. Measured at Sun -4.75 (issue_20261212_223232, a 14 mm field at
az 116.5 alt 23, naked-eye limit 2.75): 4,352 Starmind rings in the field, median 6.2' wide; 1,034 have a combined V
above the limit, 138 single members do. The photo frame shows few of them because a V 2.5 point is ~15-25 % of a
pixel's sky at 88"/px in 0.1 s and the window's panel averages ~7 pixels into one.

## History
Until 2026-12-12 the cluster factor was 1 + (C - 1)(1 - smoothstep(2, 6 px)) on the screen: 8'-23' at fov 70 on
1080 px but 26'-79' at fov 120 on 900 px, so the same sky showed more rings in a wider or smaller window. Eye points
in the report's field: 917 -> 844 (fov 120), 1598 -> 1212 (fov 40).
