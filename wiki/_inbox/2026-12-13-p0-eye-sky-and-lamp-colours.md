---
date: 2026-12-13
slug: p0-eye-sky-and-lamp-colours
area: rendering, sky-bodies, terrain, clouds
---
# Eye-view night sky colours and unscattered direct city lamps

- `photometry.eye_photo_colours` now defaults to `0.0f` (`SatelliteSim.h`), restoring the eye view's scotopic night sky palette and active Milky Way night-vision slider while keeping photo mode's colour-lens spectra untouched.
- Fixed two bugs inside `SKY_EYE_PHOTO_COLOURS` (`shaders/sat_sky.frag`):
  1. The pre-tonemap recolouring block now gates on `tSurface <= 0.0` (sky rays only), preventing tiny physical twilight/ozone `eyeAirU` chromaticity from being amplified onto Earth-hitting atmospheric haze luminance (which caused neon magenta/purple/rust Earth haze on descent in `issue_20261213_172511`).
  2. The post-AgX hue guard (`hk`) is now multiplied by `clamp(cloudBlock, 0.0, 1.0)` so clouds against the sky keep AgX contrast/saturation instead of flattening to grey.
- Separated direct city-lamp spectra (`photo::cityLampRgb` / `photo::cityLampMixRgb`, no `scatter()`) from Rayleigh-scattered skyglow dome spectra (`photo::cityGlowRgb`):
  - `shaders/include/city_lamps.glsl` (and `tools/harness/sky_spectra.py --lamps`) now use unscattered `cityLampRgb` constants (`kLampSodium` 1.307/0.924/0.102, `kLampLedW` 1.258/0.948/0.672, `kLampLedC` 1.100/0.950/0.848, `kLampHalide` 1.241/0.959/0.712), matching photo mode's direct lamps (`SatelliteSimPhotoCity.cpp`) and removing the Rayleigh blue cast from 4000 K / 5000 K LEDs.
  - Added `GpuCloudParams::cityLampTint` (12528 -> 12544, mirrored in `cloud_params.glsl`) for direct street-lamp upward lighting on cloud bases (`cloud_v2_march.comp`, `cv2_far_lit.glsl`, `cloud_refl.comp`, `cloud_v2_searefl.comp`, `cloud_v2_lightning.comp`), while keeping `cloud.cityGlowTint` (scattered) for the skyglow dome, cloud-top dome skylight (`kCityDomeUp`), and fog/dust scatter.
  - Updated `sensor_gate.py` row 7h to validate ground lamp mean colour against `eye_city_lamp_rgb` (`cityLampMixRgb`).
