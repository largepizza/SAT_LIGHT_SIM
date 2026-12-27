---
pages: [using/browser.md, rendering/clouds.md]
code: [src/simulations/SatelliteSimPhoneClouds.cpp, shaders/phone_cloud_map.comp, shaders/phone_cloud_march.comp, shaders/include/phone_cloud_map.glsl, web/MOBILE.md]
---
## Now
A phone's Planetarium can draw volumetric clouds: **View > Prototypes > Clouds** (`phone.proto_clouds`, off by default; it takes a few seconds to
make them, with a line that says how far it is). They stand where the desktop's do: the cover, the bases and the thickness come from the
same weather map and the same column rules, baked into five maps round the eye (512 x 512 texels of 128 m to 32 km), and the same noise
shapes the edges. At most 54,000 rays a frame walk through them; three frames in four come from the picture before,
moved with the eye. While the view turns or flies only a quarter of the rays are walked; the picture is a little softer then and sharpens within a second of standing still. Wisps, middle and high clouds are flat layers. The clouds hide stars, satellites, the Moon and the Sun, and shade the ground.

Not there: storms and cyclones as such (a thunderstorm is a tall cumulus), rain, fog, lightning, the Weather window's events.

## History
2026-12-26: a prototype asked for by the owner. The desktop's march needs indirect dispatches and too long submits for a phone; this one is made
of small passes of its own.
