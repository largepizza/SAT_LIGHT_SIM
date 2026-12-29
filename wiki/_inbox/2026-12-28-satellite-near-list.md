---
pages: [simulation/orbits.md]
code: [shaders/sat_near.comp, shaders/sat_orbit.comp, src/simulations/SatelliteSimPhonePicture.cpp]
---
## Now
From an eye below 100 km the orbit pass works through a list of the satellites that can stand above the horizon in the next 15 seconds, not through the whole roster.
On the Low preset the satellites are worked out every second frame at up to real time while the observer stands still near the ground and is not zoomed in.

## History
2026-12-28: both came from the phone version. At San Francisco at night the list saves about 0.6 ms of 3.0 (RTX 3070 Ti, 1600x900).
