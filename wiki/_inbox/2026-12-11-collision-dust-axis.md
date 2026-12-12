---
pages: [simulation/kessler.md]
code: [src/simulations/SatelliteSimKessler.cpp, src/simulations/SatelliteSimHarness.cpp]
---
## Now
A collision's dust streams (kesslerFillDust) run along the pair's relative velocity in ECI: vrelL carried by the
target's frame to the impact (KCollVis::vrelEci), the same direction the engine moves the pieces along and the
stand-in flies in on. The streams take its components in the dust cloud's own frame at the breakup (the centre of
mass's radial / along-track / normal: the frame of the Clohessy-Wiltshire map), and their horizontal offset (along-
and cross-track) is bent onto the sphere. `kessler state` -> `dust.clouds[].major_vs_vrel_deg` is measured on the
Gaussians as uploaded against vrelEci; `kessler poscheck ev=` -> `axes` gives vrel, the drawn pieces' principal
axis, the drawn dust's major axis, their angles and screen projections (`pair=1 vmax=`, `kind=explosion` filters;
`missions watch ev=<i>` watches any event).

## History
2026-12-11 (issue_20261211_185501 "Collision momentum"): the target's components of vrel were read as the cloud's.
Same frame for a slow same-way pair, but a head-on pair's centre of mass moves mostly across the target's track, so
the streams of a 15 km/s Starmind pair were drawn 82 deg off vrel (dust vs pieces 59 deg on the reporter's screen);
the diagnostic compared in the same wrong basis and read 0.05 deg. After: dust 0.02 deg from vrel, pieces 4.8 deg
(their kick scatter), 4.4 deg apart on screen; the slow pair (1.11 km/s) moved 4.3 deg onto vrel. Render only, world
hash 439c6f9a1f13a280 unchanged.
