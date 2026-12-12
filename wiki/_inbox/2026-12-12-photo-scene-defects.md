---
pages: ["new: simulation/photo-mode.md", simulation/photometry.md, development/harness.md]
code: [shaders/sat_sky.frag, src/simulations/SatelliteSimPhotoScene.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, tools/harness/sensor_scene_gate.py, docs/subsystems/photo-mode.md]
---
## Now
Photo mode's scene render (`sat_sky.frag -DSKY_SENSOR`, linear radiance in u) lights clouds, city ground and the
Moon's disc with terms of its own where the eye's are devices for the look. The eye's picture and every other shader
variant are untouched (145 of 147 SPIR-V files byte-identical; the cloud march has no sensor variant, so the sensor
reaches it through uniforms only).

- Clouds at night: the march's city light on clouds is off in the sensor's gain set (`cloud.ambientGain = 0`) and
  the variant adds `night map (mip 3, base removed, brightness only) x 1.25e-5 u x 0.6` on a cloud base seen from
  below (0.25 on a top seen from above), x the opacity, only past an opacity of 0.15 beyond an allowance for the
  fog / dust layer (`exp(0.10 / slant)` on the transmittance). At a dark site with no Moon a
  thick cloud is 0.14 to 0.19 x the clear zenith and slightly warm; over Phoenix its base is 0.157 cd/m^2 (14.6
  mag/arcsec^2).
- City ground: lamp heads 0.25 m and glitter sources 0.1 m with no halo (the eye's 1.2 m and 0.3 m + halo), a neon
  sign's post lights its pool in the lamp's colour. The footprint's light is unchanged (Phoenix from 3 km: 0.112
  cd/m^2 against 0.116).
- The Moon's disc: the eye's disc x 2.5e-6 / (0.195 x radius^2), so its mean radiance x its solid angle / pi is the
  moonlight the gain set puts on the ground: 0.082 u (3270 cd/m^2) at 82 degrees through the air from 4.2 km.
- The transmittance left at cloud cover 0 (0.99 from Mauna Kea, 0.92 to 0.95 over Phoenix) is the clouds-v2 fog /
  dust layer: modelled extinction, reported in `sensor state` -> `scene.extinction` (`clear_sky_transmittance`,
  `clear_sky_mag`), with `sources_through_haze` beside `sources_behind_cloud`. It dims what comes from one direction
  (stars, the Milky Way, the zodiacal light); the model background is multiplied by the transmittance with the same
  allowance divided out, so haze does not darken it.
- Gate: `python tools/harness/sensor_scene_gate.py` has six more rows (cloud / clear zenith and its hue at a dark
  site, the city cloud's implied map value, the nadir city mean within 10 % of 0.116 cd/m^2, the blue share of a
  street's lit ground, the Moon disc's flux).

## History
On a moonless night every thick cloud over land rendered navy blue at 2 to 4 x the dark sky ((6.7, 6.7, 11.1) e-9 u
over Death Valley; 0.81e-9 with the term off): the march's city-light term reads the night map with its blue base
((0.006, 0.006, 0.0132), past the term's 0.002 floor) and takes its hue, and the physical gain set weighted it 36 x
heavier against the sky light than the eye's does. A first version of the variant's term without the opacity gate
lit the dust layer over Phoenix as cloud (zenith 16.96 mag/arcsec^2 against the model's 17.88). A street-level
Phoenix frame had 57 % of its lit ground saturated blue (a sign's colour on its post's pool) and 2.5-m soft discs
for porch lights. With the march's term off the sky dimmed to 0.35 x within a degree of a dark site's skyline (the
blue base had been lighting the dust there), and the variant's term gated on the ray's own opacity drew a
14.7 mag/arcsec^2 band along Phoenix's horizon: both are what the haze allowance is for. The render is still at window resolution: a tiled render (n x n sub-fields resampled into one
canvas) is described in photo-mode.md, not built.
