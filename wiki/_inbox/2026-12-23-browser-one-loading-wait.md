---
pages: [development/building.md, using/getting-started.md]
code: [web/page/boot.js, web/page/warm.json, web/tools/build_shaders.py, web/vkwgpu/resources.cpp, src/simulations/SatelliteSimBootChooser.cpp]
---
## Now
The browser version loads once: the bar on the loading screen covers every shader the chosen mode can ask for, and no preset, storm, close-up or
photo waits later. With an empty cache a full mode takes 22-32 s (the longer with an empty driver cache too) on an RTX 3070 Ti and an i9-11900K, and the compiles already run while the
start menu is on screen. Half as many shaders compile at once as the machine has threads.
The converter gives every loop a counter with a constant limit: Chrome then adds no countdown of its own, which halved its
compiler's time for the largest shader and takes work off the graphics card.

## History
Until 2026-12-22 a full mode first showed Planetarium, and other presets, storms and close-ups brought loading bars of their own.
