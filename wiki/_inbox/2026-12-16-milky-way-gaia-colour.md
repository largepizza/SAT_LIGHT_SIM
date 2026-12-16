---
pages: [rendering/atmosphere-and-sky.md, simulation/sun-moon-planets.md]
code: [src/simulations/SatelliteSim.cpp, shaders/sat_sky.frag, tools/photo/mw_colour.py, tools/make_milky_way.py, assets/textures/milky_way_gaia.bin]
---
## Now
The Milky Way texture carries Gaia's starlight colour. At load, `createMilkyWayBaked` multiplies every texel of the
ESO panorama by the colour of the starlight photo mode draws in that direction (the B-V of Gaia's star counts in
12 longitudes x 4 latitude bands, through the colour lens, daylight balanced) over the panorama's own mean colour in
the same cell, and puts the texel's luminance back exactly. A region's colour is Gaia's (the bulge about
1.4 : 1 : 0.45, the anticentre 1.1 : 1 : 0.7, the poles 1.05 : 1 : 0.75); the photograph's dust reddening and nebula
tints stay inside it; no brightness changes. Everything that reads the texture takes it: the eye's sky from the
ground and from orbit, the sea's reflection, mirrors and probes, and photo mode's old panorama path. "Milky Way
night vision" still pulls the band toward the rod grey on top. No setting and no per-frame cost.

The band's brightness from region to region is Gaia's too. The panorama is a stretched photograph: on the eye's scale
(0.05 = 21.0 mag/arcsec^2) its galactic centre is 0.55 mag brighter than Gaia's starlight and the rest of the band 0.5
to 1.6 mag fainter. A 180 x 90 ratio map (`assets/textures/milky_way_gaia.bin`, 65 KB, written by
`tools/make_milky_way.py --gaia-level`: Gaia's starlight over the panorama's glow, both smoothed over 3 degrees, 1
outside the band) multiplies the texture at load, colour and glow alike. Structure under about 5 degrees is the
photograph's; the level across regions is Gaia's to 0.16 mag rms (it was 0.97). The sky away from the band, the
galactic poles and the Magellanic Clouds are untouched. Both steps together take 75 ms at load. Photo mode's own
Milky Way (Gaia's counts) does not read the texture and is unchanged.

## History
2026-12-16 (issue_20261215_203134): before, the eye's band had the photograph's colours pulled toward the rod grey:
its core read R : G : B 1.06 : 1 : 1.01 at the reporter's settings where photo mode's frame reads 1.10 : 1 : 0.92;
now 1.104 : 1 : 0.932. The same colour looked up per pixel in the sky shader (a 12 x 4 table) cost +0.14 to +0.17 ms of the sky
pass and was not shipped; baked at load it costs nothing per frame. Switching the rod pull off on the band as well
overshoots (1.14 : 1 : 0.86). The level map: Cygnus 1.58 mag fainter than Gaia -> 0.03 brighter, Carina 1.10 -> 0.02,
Scutum 0.97 -> 0.04, the anticentre 0.86 -> 0.05; the galactic centre 0.55 brighter -> 0.44 brighter (the 3 degree
smoothing holds it). On screen at the reporter's settings the band's core over the sky goes 2.1 x -> 2.3 x, and the
outer band gains 2 to 7 levels of 255.
