---
pages: [simulation/orbits.md, simulation/reflectors.md, modding/constellations.md]
code: [web/tools/files.py, web/tools/build_shaders.py, data/constellations.json, src/simulations/SatelliteSim.h]
---
## Now
The browser and phone builds fly the desktop's whole roster, all 50,000 Reflect Orbital mirrors included. Their beam list holds 8192 beams, as on the desktop (`kMaxActiveBeams`, `BEAM_MAX_ACTIVE`).
No entry of the shipped roster uses `desktop_only`; the field still works. The Roster set "5k mirrors" is in the browser too.
Without clouds or without the beam shafts, the faint line of each beam dims when more than 120 stand over the eye (`beamLineCrowd`), so the sky under a lit site stays blue. Phones draw at most 400 lines.

## History
Until 2027-01-01 the browser's list held 2048 beams and the three bands (45,000 mirrors) were `desktop_only`.
