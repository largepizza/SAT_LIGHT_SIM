---
pages: [using/getting-started.md, using/graphics-settings.md, rendering/hardware-tiers.md, development/building.md]
code: [src/simulations/SatelliteSimUI.cpp, src/simulations/SatelliteSim.h, src/simulations/SatelliteSimCloudsV2.cpp, src/simulations/SatelliteSimBootChooser.cpp, web/page/warm.json]
---
## Now
Planetarium is the Low preset without the clouds: streamed terrain and imagery, cities on their real streets, waves, the aurora, the
Milky Way, reflector beams, environment reflections on satellites, all at a 50% render scale with temporal upscaling. It leaves out the
volumetric clouds, the weather, launch plumes and wildfire smoke, which Low adds. RTX 3070 Ti at 1600x900: 3.1-3.8 ms of GPU
a frame, against 4.8-7.4 on Low; the processor's part stays under 1 ms. Potato is the only mode with a sky shader of its own.
In the browser each mode waits for its own shaders at the start, in rounds: Potato's, Planetarium's, the clouds' and weather's.
A heavier mode picked later runs once its shaders are ready; the mode before it (or Potato) stays until then.

## History
Until 2026-12-23 Planetarium was a cut-down sky shader over a flat Earth with the day map on it, without aurora, beams or terrain
(2.3-3.7 ms in the same views).
