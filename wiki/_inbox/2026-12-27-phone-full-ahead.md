---
pages: [using/browser.md, rendering/hardware-tiers.md]
code: [src/simulations/SatelliteSimBootChooser.cpp, web/vkwgpu/resources.cpp, web/page/boot.js, web/MOBILE.md]
---
## Now
On a phone the shaders of Full (clouds, launch plumes, light beams, weather) are prepared while the Planetarium picture goes on, with a loading line on the screen. Each effect comes on when its own are ready, the clouds first. When Full was saved, this begins 15 s after the first picture; the loading line shows from the start. Someone who never chooses Full loads none of them.

## History
2026-12-27: the first frames with the clouds took 3.2 and 0.9 s on the owner's phone, because nine shaders were made inside them.
