---
pages: [using/controls.md, using/features.md, rendering/moon-and-eclipses.md, development/harness.md]
code: [src/simulations/SatelliteSimMoonBases.cpp, src/simulations/SatelliteSimUI.cpp, src/simulations/SatelliteSimPhotoTargets.cpp, src/simulations/SatelliteSimPhotoWindow.cpp]
---
## Now
A left click on the Moon's drawn disc selects the Moon, the same way a click selects a satellite. A small Moon also
counts within a few pixels of its disc, but only when nothing else is there. A Moon-base glint on the disc keeps
priority, and so does a satellite drawn in front of it. The selection shows corner brackets round the disc and a
readout panel beside it: the phase name, the share that is lit and the phase angle, the magnitude (Allen's phase law
at the current distance), the true angular diameter, the topocentric distance and alt / az. The panel has a Track
button (also the T key), which keeps the camera on the Moon. Clicking empty sky deselects it, and any other selection
replaces it.

In photo mode, while the Moon, a planet, a comet or a star is selected, the Pointing group's "Follow selected
satellite" row becomes "Point at selected". It aims the instrument at that body through the target go-to (the same
frame lock and tracking as a looked-up target). Harness: `select moon`; `state` -> `selection.moon`, `moon_lines`,
`moon_screen`, `moon_disc_px`.

## History
Added 2026-12-15 from issue_20261215_203855 ("An in-sim way to select the moon would be nice. Just like clicking on a
satellite"). Before this, the only way to aim photo mode at the Moon was the Target lookup.
