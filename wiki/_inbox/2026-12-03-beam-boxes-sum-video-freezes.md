---
pages: [using/features.md]
code: [shaders/sat_sky.frag, shaders/cloud_v2_march.comp, shaders/cloud_refl.comp, shaders/include/beam_vol.glsl, src/VideoRecorder.cpp, src/simulations/SatelliteSimVideo.cpp]
---
## Now
Reflect-Orbital beam light (ground, sea, clouds) comes from the beam light volume: up to 4 busy sites each get a
box of +-200 km around them holding only that site's beams. Where boxes overlap (sites closer than ~400 km, e.g.
the Mojave's solar parks), a point's light is the sum of every box that holds it, so neighbouring sites are lit
the same whichever slot each holds.

Videos (F6) keep the sound's clock through a freeze of the app: on a wall clock the recorder measures the time
since its last frame itself (App caps a frame's dt at 1 s), so the freeze is filled with the last frame (up to
2 s, the rest skipped) and the sound stays in sync. The writer interleaves sound after every video frame, and the
file ends with the video (no sound past it). Finishing takes ~0.1 s after stop.

## History
2026-12-03 (issue_20261203_192945): each light-volume reader took the first box holding the point, so a site
inside an earlier slot's box read that site's light (near zero): Springbok dark with Ivanpah lit, or the reverse.
The same day's recording never finished: a 4-s freeze (an issue-report shot reloading a bin of 331 issues) put the
sound ~3 s ahead for good, and Media Foundation's sink writer crawled over sound written ahead of the video
(91.7 s from stop to close in the repro, tracks 26.7 s video / 30.7 s sound; after: 0.07 s, 30.27 / 30.29 s).
