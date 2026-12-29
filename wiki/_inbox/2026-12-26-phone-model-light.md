---
pages: [using/browser.md, rendering/satellites.md]
code: [shaders/mesh_deferred_light.comp, src/simulations/SatMeshRenderer.cpp, web/MOBILE.md]
---
## Now
On a phone (the browser build; a PC is unchanged) a satellite's model is lit in blocks of 2 x 2 pixels, each distinct surface in a block once. Edges, albedo and
patterns stay per pixel. Shadows come from the shadow map alone, and a reflection is not hidden by the model's own parts. The light goes to the GPU in up to four short pieces.

## History
2026-12-26: on a Galaxy S22 the old lighting took 71 - 75 ms a frame beside a Starmind satellite.
