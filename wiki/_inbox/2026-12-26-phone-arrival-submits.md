---
pages: [using/browser.md]
code: [web/page/boot.js, src/simulations/SatEnvProbes.cpp, src/simulations/SatMeshRenderer.cpp, shaders/phone_list_tail.comp, web/MOBILE.md]
---
## Now
Coming up to a satellite on a phone, the sky around it, its shadows and its picture reach the graphics as short pieces of work, one after another.
Everything a phone draws the ground and the first satellite with is compiled on the loading screen.

## History
2026-12-26: before, all of it was one piece, 200 to 413 ms on a Galaxy S22.
2026-12-26: five of the phone's shaders were compiled inside the first frame of the ground (0.3 to 1.3 s on a Galaxy S22), and the models' shadow shader at the first model (0.6 s).
