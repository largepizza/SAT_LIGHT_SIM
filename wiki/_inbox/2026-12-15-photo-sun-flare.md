---
pages: [using/index.md, development/architecture.md]
code: [shaders/sat_sky.frag, shaders/include/sensor_sun_flare.glsl, shaders/sensor_sun_flare.vert, shaders/sensor_sun_flare.frag, src/simulations/SatelliteSimPhotoSunFlare.cpp, src/simulations/SatelliteSimPhotoMeter.h]
---
## Now
Photo mode draws the Sun. The scene render (`sat_sky.frag -DSKY_SENSOR`) holds the limb-darkened disc in the scene
unit (centre 1.25 / r^2 u, about 5.9e4 u; the whole disc is pi u sr above the air), through the air and behind the
Earth, terrain, the Moon and cloud, so Live View and exposures both have it. On top of it each instrument adds its own
flare, a physical share of the disc's light and not a look gain: edge diffraction of the stop (a lens's iris blades
give 2 x blades arms for an odd count, blades for an even one; absent wide open, sharper as the lens stops down:
`landscape` 18 arms, `widefield` 8), a scatter wing plus a flat veil (lens 0.3 % + 0.2 %; mirrors 1 %, no veil) and,
for refracting lenses only, six faint ghosts (0.6 - 2.0e-5 of the light each) on the line through the image centre.
A reflector has no ghosts and its spider's spikes are broad bands, a few per cent of its halo, because every point of
the 0.53-degree disc throws its own. The flare's energy is measured from the disc the render drew, so a hidden Sun
has no flare. The iris star is fixed to the camera body (it keeps its angle in the picture when the camera rolls);
vane and strut spikes turn with `photo.roll`. The meter counts points over 8 u as 8 u while they cover under 2 % of
the frame (`from.specular_share`, `from.specular_guard`). Harness: `sensor set sunflare=0|1`, `sensor state` ->
`sun_flare`.

## History
Before 2026-12-15 no photo frame drew the Sun: the sensor variant of the sky shader returned before the eye's disc
and lens flare (issue_20261215_203855 shot 1, "No sun flare. Should be camera setup specific"). Measured at that
shot (landscape 14 mm f/8, 1/250 s, ISO 100, 128 km): disc peak 5.91e4 u, 99.6 % of the clear Sun's light in the
render, flare 2.0 % of the Sun's light inside the frame at f/8 (0.8 % at f/1.8, 3.4 % at f/16), meter +0.28 EV
(+0.25 with the flare off).
