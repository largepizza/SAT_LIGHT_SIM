---
pages: [rendering/cities.md, rendering/clouds/march.md, rendering/atmosphere-and-sky.md]
code: [shaders/include/city_lamps.glsl, shaders/sat_sky.frag, shaders/city_sprites.comp, shaders/cloud_v2_march.comp, shaders/include/cv2_far_lit.glsl, shaders/cloud_refl.comp, shaders/cloud_v2_searefl.comp, shaders/cloud_v2_lightning.comp, src/simulations/SatelliteSimPhotoSceneHook.cpp, tools/harness/sky_spectra.py]
---
## Now
One lamp-mix model colours all of the eye's city light: the skyglow dome (`cloud.cityGlowTint` =
`photo::cityGlowRgb(photo::lampMixAt(observer))`), the ground's street lamps and the far city sprites, and the light
cities throw on cloud bases, fog, dust, the far cloud layer, cloud reflections and rain. The four lamp colours
(`kLampSodium`, `kLampLedW`, `kLampLedC`, `kLampHalide` in `shaders/include/city_lamps.glsl`) are the dome's colour
model lamp by lamp (spectrum x the night air's scatter, through the colour lens over the Sun's), each at the luminance
of the hand colour it replaced; regenerate with `python tools/harness/sky_spectra.py --lamps`. Daylight-balanced
R : G : B (G = 1): sodium 1.28 : 1 : 0.20, warm LED 0.95 : 1 : 1.16, cool LED 0.82 : 1 : 1.46, halide 0.87 : 1 : 1.19.
The lamps' shares are `photo::cityLampShares`', so at a place's regional mean the ground's mean hue is the dome's
within a few % (Phoenix 0.99 : 1 : 1.02 vs 0.97 : 1 : 1.06; Sao Paulo 1.10 : 1 : 0.71 vs 1.07 : 1 : 0.77; gated by
`sensor_gate.py` row 7h at 6 %). The cloud terms use `cloud.cityGlowTint` directly. The far sprites draw their lamp
from the ground's density ramp plus the observer's mix (`CitySpritePC::lampMix`). Brightness is unchanged everywhere.

## History
2026-12-12 (photo/qa3-colour; the user: "I see the color difference in the sky, I do not see it in the city lights
themselves nor in the cloud lighting. These all must be consistent"): the dome had just taken the place's lamp mix,
while the ground's lamps kept hand colours (sodium 1.28, 0.90, 0.42 etc.), the sprites a fixed warmer ramp, and the
clouds the night map's own hue. Photo mode's point lamps (`photo::cityLampRgb`) are lamps seen directly, with no air,
and stay warmer than the eye's (Phoenix mean 1.31 : 1 : 0.61).
