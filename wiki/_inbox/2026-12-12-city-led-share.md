---
pages: [rendering/cities.md, rendering/atmosphere-and-sky.md]
code: [shaders/include/city_lamps.glsl, src/photo/SkySpectrum.h, src/photo/SkySpectrum.cpp, shaders/sat_sky.frag, shaders/city_sprites.comp, tools/harness/sky_spectra.py]
---
## Now
Every city light's LED share of the light is `kCityLedShare` (0.8) x the place's regional style share; the rest is
high-pressure sodium. The constant lives in `shaders/include/city_lamps.glsl` (`cityLampShares`, used by the ground's
lamps in sat_sky.frag and the far sprites in city_sprites.comp) and as `photo::kCityLedShare` in SkySpectrum.h
(`photo::cityLampShares`, which feeds the city skyglow dome `cloud.cityGlowTint`, the city light on clouds / fog /
dust, photo mode's skyglow colour and its city points). `tools/harness/sky_spectra.py` reads the GLSL value, so a
C++ / GLSL mismatch fails `sensor_gate.py` row 7f. Each place keeps its mean lamp luminance (`cityLedHold`), so the
blend changes colour only. Phoenix's dome is 1.02 : 1 : 0.91 (daylight balanced), its ground lamps' mean 1.04 : 1 : 0.86.

## History
2026-12-12 (issue_20261212_224459, "LED City lights"): the user found the lamps too white after 20078bc2 and asked for
"a value between our old and new". The style shares were scaled by 0.8 rather than retuning the four lamp colours.
Measured city-pixel R/B old (pre-0e98dfb2) -> 99ed4197 -> 0.8: SE US from 260 km 1.227 -> 1.069 -> 1.203, Tehran
from 28 km 1.560 -> 0.977 -> 1.204; luminance within 2 %. One factor cannot put both views at half (20078bc2 moved
the sprites more than the ground, and the new sodium colour is yellower than the old hand colour). 0.75 fails
sensor_gate row 7h (ground vs dome B/G -6.4 %, limit 6 %).
