---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimPhotoScene.cpp, docs/subsystems/photo-mode.md]
---
## Now
Photo mode's scene render (the air, clouds, terrain, sea and city lights in an exposure) runs at any eye height. It
draws only at the full render scale. While it runs:
- the orbit render scale's cap (latched on above 30 km of eye height, off below 25 km) is ignored, and the latch is
  kept for after the render;
- the dynamic resolution stands still.

What a sensor frame can and cannot spread sideways:
- The pupil PSF spreads points. An isolated star keeps ~98 % of its light within 2 px (landscape lens, binned); its
  halo holds ~1.4 % past 20 px.
- The render is bilinearly enlarged.
- The display box-averages to the screen.
- There is no blooming, charge spill, veiling glare or ghosting.

A Reflect site's column in a sensor frame is the stars' background model's beam term (16 azimuth sectors with a
low-sky falloff), not the beams' light volume, which is not yet in the physical gain set.

## History
Until 2026-12-13 a climb past 30 km left the cap on down to 25 km. An exposure between those heights never rendered
its scene and fell back to the flat sky model: sky in every direction, no ground, horizon or limb, and below the
horizon a neutral grey clipped half-disc (issue_20261213_014255 shots 2-3).
