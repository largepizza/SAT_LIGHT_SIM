---
pages: [rendering/satellite-meshes.md, rendering/atmosphere-and-sky.md]
code: [shaders/sat_sky.frag, shaders/mesh_deferred_light.comp]
---
## Now
A model in front of the Sun hides the Sun's veiling glare (glare lobes and corona) and its lens flare (glow, rays,
ghosts) everywhere on screen, in the sky and over the model alike. Both passes use one rule: the veil follows the share
of 5 taps across the Sun's drawn disc with nothing in front, the flare the tap at its centre; a model is at a tap when
any of the pixel's four anti-aliasing samples covers it (`sat_sky.frag` reads the model distance target,
`mesh_deferred_light.comp` its G-buffer). Every sky shader variant applies it, the sky TAA's pure-sky tiles included.

## History
2026-12-09, issue_20261208_232321 "Odd rendering artifact when sun is obstructed by 3D model": riding with a Starmind
at 972 km, the Sun behind a solar panel, the sky TAA's pure-sky tiles (`-DSKY_ONLY`) had the flare's model test
compiled out and drew its glow and rays; the tiles along the limb (other variants) and the model pass did not. The
result was a black rectangle on the 32-px tile grid in a warm glare: (4,6,23) inside against (80,70,58) beside it. The
mesh pass also tested only the first of a pixel's four samples, which disagreed with the sky on a lattice truss.
