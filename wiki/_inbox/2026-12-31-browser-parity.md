---
pages: [development/building.md, rendering/clouds.md]
code: [web/tools/check.py, web/tools/storm_library.py, src/simulations/SatelliteSimStormVol.cpp, src/simulations/SatelliteSimBootChooser.cpp]
---
## Now
The browser version on a computer draws the desktop's storm types (`clouds_v2.storm_model` 0 to 3), the low Sun's shadow volume, sea glitter and the northern shores
from OpenStreetMap. The recorded storms come without their finest level (19.5 MB instead of 109; twice the cell size) and are fetched when the first one is near.
Towers and Mixed need the WebGPU feature `texture-formats-tier1`. A storm type that is not the default compiles when it is picked; the one before it stays on screen
meanwhile. Phones keep their own storms. `python web/tools/check.py` tests every shader, binding, Vulkan call and buffer layout for the browser without a build.

The Kessler cascade in the browser ends 60 days after the CME (memory: 4 GB a page); the debris keeps its orbits.

## History
2026-12-31: the browser version had been without the desktop changes since 2026-12-28; recorded storms were left out of it.
