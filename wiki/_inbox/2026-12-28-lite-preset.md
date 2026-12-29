---
pages: [rendering/hardware-tiers.md, using/graphics-settings.md]
code: [src/simulations/SatelliteSimUI.cpp, src/simulations/SatelliteSimPhonePicture.cpp, src/simulations/SatelliteSimPhoneClouds.cpp, src/simulations/SatelliteSimBootChooser.cpp]
---
## Now
The graphics presets are Potato, Planetarium, Lite, Low, Medium, High, Ultra.
Lite is Planetarium plus the phone version's clouds, storms, rain, rocket plumes and mirror beams.
The first-run benchmark chooses it for a weak graphics card that asks for full graphics.
Planetarium's sky uses shaders built without the clouds' code, and its mirror beams are drawn as quads that reach the ground.

## History
2026-12-28: came from the phone version. RTX 3070 Ti at 1600x900, Lite against Low: 1.1 / 5.3 ms on the ground, 3.1 / 5.9 ms at 400 km.
