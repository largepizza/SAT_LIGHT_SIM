---
pages: [using/browser.md, rendering/satellites.md]
code: [shaders/sat_view.comp, shaders/sat_orbit.comp, src/simulations/SatelliteSimPhonePicture.cpp, src/simulations/SatMeshRenderer.cpp, web/MOBILE.md]
---
## Now
On a phone (the browser build; a PC is unchanged) the satellites' positions and light are worked out for those that can come into the picture, not for the whole sky. A second list, made from the
one of all satellites near the sky, holds them with a margin for turning and moving; when the view turns faster than the margin, the longer list is used for a few frames, so
none comes in late. Mirrors that light the ground, the selected satellite and the one the camera rides are always worked out. At night below 40 km
the longer list stays, because the sea mirrors the whole sky.

Potato, too, works out the satellites every second frame when it is over its time, and a selected satellite no longer holds that off.

With no 3D model in the picture, none of the models' passes run.

## History
2026-12-26: beside a satellite 730 km up a phone walked 390,000 satellites a frame, of which a third could be seen.
