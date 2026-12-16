---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoLive.cpp, shaders/sensor_live_star.vert, shaders/sensor_live_sat.vert]
---
## Now
Photo mode's Live View renders its scene (`liveSceneImg`: radiance, alpha = surface distance or minus the cloud
transmittance) and then its points, whose vertex shaders read that alpha to hide a source behind terrain or cloud. The
scene image is moved between the two passes with explicit image barriers (attachment write -> vertex and fragment shader
read; and in, after the previous frame's reads), and it is cleared to alpha -1 (clear sky). `areaScaleInv` (live pixels
over target pixels) conserves electrons per target pixel; Venus still saturates the live preview at 1/217 s.

## History
2026-12-15 (issue_20261215_203855): Venus (V -4.3) was missing from Live View at Centre crop and Whole sensor. The scene
pass had no barrier before the point pass, so the vertex fetches read the cleared image (alpha 0 = opaque) and culled
every star, planet and satellite while the background looked right. Before: peak 121-123/255 (noise) around Venus;
after: 255 in both modes, no stars below the horizon at night.
