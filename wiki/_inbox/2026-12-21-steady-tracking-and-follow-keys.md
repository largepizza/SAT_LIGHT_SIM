---
pages: [development/controls-and-settings.md, development/architecture.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimCamera.cpp, src/simulations/Cinematic.cpp]
---
## Now
Track aims the camera after the frame's clock has advanced, at the satellite's double-precision direction, so a tracked
satellite stays on the screen's centre at any zoom (0.4 px of frame-to-frame movement at a 0.5-degree field). Above 100 km
the eye that satellites are drawn from is in double precision. A follow shot's cinematic keys store the camera's offset, look
(`view_sat`) and up (`up_sat`) in the satellite's frame, all three on one Catmull-Rom spline; a key without `up_sat` is level.

## History
Track aimed before the clock advanced, ~125 m behind at 1x (3.6 px rms, 21.6 px worst). The look was smoothstepped between
keys and rebuilt from an azimuth and an elevation, which pulsed at the key rate and spun near straight down.
