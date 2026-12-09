---
pages: [rendering/satellite-meshes.md, rendering/atmosphere-and-sky.md]
code: [shaders/sat_sky.frag, shaders/mesh_deferred_light.comp, shaders/include/sun_disc_taps.glsl]
---
## Now
A model in front of the Sun dims the Sun's veiling glare (glare lobes and corona) and its lens flare (glow, rays,
ghosts) by the share of the Sun's drawn disc it covers, everywhere on screen, in the sky and over the model alike.
Both passes compute that share with one function over the same 16 taps across the disc (a sunflower spiral: equal
areas), so a Sun sliding behind a panel's edge or a truss fades in 1/16 steps instead of switching. A tap counts as
covered when any of the pixel's four anti-aliasing samples is (`sat_sky.frag` reads the model distance target,
`mesh_deferred_light.comp` its G-buffer); terrain counts too. Every sky shader variant applies it, the sky TAA's
pure-sky tiles included. Cost: the sky pass +0.02 ms at 1920x1009 (RTX 3070 Ti).

## History
2026-12-09, issue_20261208_232321 "Odd rendering artifact when sun is obstructed by 3D model": riding with a Starmind
at 972 km, the Sun behind a solar panel, the sky TAA's pure-sky tiles (`-DSKY_ONLY`) had the flare's model test
compiled out and drew its glow and rays; the tiles along the limb and the model pass did not. The result was a black
rectangle on the 32-px tile grid in a warm glare: (4,6,23) inside against (80,70,58) beside it. Once every tile hid the
flare, its single centre tap made a Sun grazing a panel's edge blink the whole-screen glow on and off (5.4 <-> 14.6 mean
level between consecutive frames of the reporter's trail); the disc share replaced it (a half-covered Sun ~80% of the
glow, steps <= 8% a frame).
