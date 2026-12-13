---
pages: ["new: simulation/photo-mode.md", using/index.md]
code: [src/simulations/SatelliteSimPhotoTargets.cpp, src/simulations/SatelliteSimPhotoWindow.cpp, docs/subsystems/photo-mode.md]
---
## Now
Photo mode's window has a target lookup at the top of its Pointing section: "Target <name>" and a magnifier. The
magnifier opens the bottom bar's Look up panel (entry box and arrow; Enter or the arrow commits, a click outside
cancels), with up to 8 live matches under it, each with its kind, magnitude, size and altitude now. It searches the
3358 deep-sky objects of dso_catalog.json, 12 nebula fields (the emission layers whose names no catalogue object has),
the 417 named stars, the planets, the Moon, the Sun and the comets in view. Case, spaces and catalogue zeros are
ignored ("M 31" = "m31" = "ngc 224" = "andromeda"). The ranking is exact > beginning of a name > inside a name, brighter
first. A go-to points the camera in its tracking's frame (tripod az / alt, mount RA / Dec), locks the frame and turns
the view to the target. A target below the horizon is listed but not pointed at. The index is built on first use
(about 50 ms, 0.9 MB). The last target is saved as settings `photo.target`. Harness:
`sensor target find|goto <text> [force=1]|state`.

## History
Asked for by the user on 2026-12-13 (issue_20261213_014255), on the pattern of the bottom bar's Look up.
