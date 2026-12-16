---
pages: [rendering/atmosphere-and-sky.md, simulation/sun-moon-planets.md]
code: [src/simulations/SatelliteSim.cpp, shaders/sat_sky.frag, tools/photo/mw_colour.py]
---
## Now
The Milky Way texture carries Gaia's starlight colour. At load, `createMilkyWayBaked` multiplies every texel of the
ESO panorama by the colour of the starlight photo mode draws in that direction (the B-V of Gaia's star counts in
12 longitudes x 4 latitude bands, through the colour lens, daylight balanced) over the panorama's own mean colour in
the same cell, and puts the texel's luminance back exactly. A region's colour is Gaia's (the bulge about
1.4 : 1 : 0.45, the anticentre 1.1 : 1 : 0.7, the poles 1.05 : 1 : 0.75); the photograph's dust reddening and nebula
tints stay inside it; no brightness changes. Everything that reads the texture takes it: the eye's sky from the
ground and from orbit, the sea's reflection, mirrors and probes, and photo mode's old panorama path. "Milky Way
night vision" still pulls the band toward the rod grey on top. No setting, no new file, no per-frame cost (the load
takes 54 ms).

## History
2026-12-16 (issue_20261215_203134): before, the eye's band had the photograph's colours pulled toward the rod grey:
its core read R : G : B 1.06 : 1 : 1.01 at the reporter's settings where photo mode's frame reads 1.10 : 1 : 0.92;
now 1.104 : 1 : 0.932. The same colour looked up per pixel in the sky shader (a 12 x 4 table) cost +0.14 to +0.17 ms of the sky
pass and was not shipped; baked at load it costs nothing per frame. Switching the rod pull off on the band as well
overshoots (1.14 : 1 : 0.86).
