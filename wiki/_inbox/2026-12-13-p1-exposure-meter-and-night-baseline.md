---
date: 2026-12-13
slug: p1-exposure-meter-and-night-baseline
area: rendering, photo-mode, auto-exposure
---
# Auto-exposure pre-UI isolation, FP16 meter, and +1.0 EV night baseline

- Added `Simulation::recordPostPreUiDraw(cmd, ctx)` (`src/Simulation.h`, called in `src/App.cpp` right after `recordPreUiCopy()` and before `ui.record()`), and moved `SatelliteSim::recordPhotoView()` out of `recordDraw()` into `recordPostPreUiDraw()`.
  - Photo Mode's viewfinder panel now sits under Clay UI and appears in clean screenshots (`wantsCleanScreenshot()`), while never being seen by `recordExposureMeter()`, `recordTurbWarp()`, `recordPhotoEyeHoldGrab()`, or clean video captures.
- Upgraded `SatelliteSim::meterImg` from `VK_FORMAT_R8G8B8A8_UNORM` to `VK_FORMAT_R16G16B16A16_SFLOAT` when `BLIT_DST | TRANSFER_SRC` is supported (fallback to `R8G8B8A8_UNORM`), with exact IEEE-754 half-float decoding in `readExposureMeter()`. Eliminates 3-level quantization across the night dark-adaptation range `[0, 0.015]` linear.
- Raised `EXPOSURE_NIGHT` from `10.0` to `20.0` (+1.0 EV at night, smoothly blending to unchanged `EXPOSURE_DAY = 1.8` via `pow(dayness, 0.4)`) in `shaders/sat_sky.frag`, `SatelliteSim::skyExposure()`, and `shaders/cloud_v2_tiles.comp`. Adjusted `readExposureMeter()`'s upward dark-adaptation cap to `+0.5 EV` (`kDarkTarget = 0.015`, `clipGate` `0.02..0.08`) so default `0.0 EV` matches the previous `+1.0 EV` night/twilight look without collapsing on city lights.
