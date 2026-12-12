---
pages: [rendering/atmosphere-and-sky.md, rendering/cities.md]
code: [shaders/sat_sky.frag, src/photo/SkySpectrum.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp]
---
## Now
The eye view's city light-pollution dome takes the colour of the place's street-lamp mix instead of one sodium
orange. `cloud.cityGlowTint` = `photo::cityGlowRgb(photo::lampMixAt(observer))`: the regional city styles' lamp mix
(LED share, cool-white share; the same `kCsLamp` table the ground lamps use) as a spectrum of high-pressure sodium,
4000 K and 5000 K LEDs and metal halide, times the air's scattering (0.5 lambda^-4 + 0.5 lambda^-1.3), seen through a
colour sensor's R / G / B over the Sun's, at luminance 1; the shader multiplies it by 0.758, the old colour's
luminance, so the glow is exactly as bright as before. Phoenix (LED share 0.78) 0.97 : 1 : 1.05, Sao Paulo (0.48)
1.07 : 1 : 0.77, post-Soviet / sub-Saharan (0.53) 1.06 : 1 : 0.82, East Asia 0.88 : 1 : 1.29. Photo mode's colour
frames show the same hue for the same place (one source: `lampMixAt`, the same 0.25-degree cell); gated by
`sensor_gate.py` row 7f. The tint is the observer's mix, not per city.

## History
2026-12-12 (the user: "make the city glow follow the lamp mix"): the dome was `vec3(1.0, 0.72, 0.42)` (1.39 : 1 :
0.58) at every place, while photo mode's sensor showed an LED city's skyglow near neutral. Eye linear sky at 60 deg
up, before -> after (sensor): Phoenix 1.37 : 1 : 0.50 -> 1.05 : 1 : 0.86 (1.00 : 1 : 1.00); Sao Paulo 1.40 : 1 : 0.52
-> 1.15 : 1 : 0.67 (1.08 : 1 : 0.77). What still differs is the eye's natural night sky (airglow bands), 1.2-1.5 :
1 : 0.25, against the sensor's 1.35 : 1 : 0.80.
