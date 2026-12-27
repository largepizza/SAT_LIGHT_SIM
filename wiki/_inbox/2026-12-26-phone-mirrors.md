---
pages: [using/browser.md, rendering/satellites.md]
code: [shaders/sat_sky_phone.frag, src/simulations/SatMeshRenderer.cpp, web/MOBILE.md]
---
## Now
On a phone (the browser build; a PC is unchanged) the sharp picture in a mirror satellite is drawn from the phone's own small sky: sky, ground, sea, Moon, Milky Way, stars, city lights.
Light spots of beams on the ground, the aurora, plumes and the terrain's relief are not in it.

## History
2026-12-26: before, a phone drew the mirror's picture with the desktop's sky shader, in one long submit.
