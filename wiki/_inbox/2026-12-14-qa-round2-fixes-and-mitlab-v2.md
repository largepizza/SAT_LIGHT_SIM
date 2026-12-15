---
date: 2026-12-14
topic: QA Round 2 fixes (far-cloud black edges, rain skyline blocks, orbital Live hurricane, comets in Photo/Live) & Mitigation Lab v2 (Option B + Dual Annotated Views)
area: photo-mode, clouds, satellites
---

# QA Round 2 Fixes & Mitigation Lab v2

## What changed

1. **Eye-view night far-cloud & rain-skyline artifacts (`shaders/sat_sky.frag`; `issue_20261213_204920`, `issue_20261213_205219`)**
   - Matched `sat_sky.frag`'s 5×5 joint-bilateral cloud upsample sky depth to `cloud_v2_resolve.comp`'s cloud-shell exit distance (`raySphere(..., R_EARTH + 20000.0).y`) instead of `log(kNoSurfaceT) = 69.1`, and relaxed depth sharpness on distant flat horizons (`> 25 km`) — eliminating the 4–8 px boxy blocks along bright city horizons in rain (`205219`) while preserving crisp near-ridge edges.
   - Switched `cityGlowFront` from hard-min 4-texel `tCloudFrontM` to smooth opacity-weighted `tAirFrontM` with a low-altitude `12–65 km` ramp (`40–150 km` above 20 km altitude), eliminating black caps on distant horizon clouds and dark 2×2 specks along the horizon (`204920`).

2. **Orbital night hurricane glow in Live View (`shaders/sat_sky.frag`; `issue_20261213_230951`)**
   - `gSensorLive` now computes `liveCloudScale` from each cloud point's local solar/lunar elevation (`dot(normalize(obsPos + dir * tCl), sunDir)` vs local horizon dip) and damps eye-only moonless cloud ambient (`0.015x` when moonless) plus ocean foam `moonGain`, preventing night clouds/hurricanes from glowing 1,300× too bright when viewed from a sunlit 472 km orbit.

3. **Physical comets in HQ Photo Mode & Live View + Live View planets & AE damping (`shaders/comet_composite.frag`, `SatelliteSimComets.cpp`, `SatelliteSimPhotoScene.cpp`, `SatelliteSimPhotoSources.cpp`, `SatelliteSimPhotoLive.cpp`; `issue_20261213_231603`)**
   - Added physical-`u` mode (`pc.screen.w = 1` HQ, `2` Live reprojected splat + direct Photo-ray comae) to `comet_composite.frag` (`kCometUPerLum = 2.1430386e-7`, additive RGB with alpha untouched) via `cometsRecordPhotoDraw()`.
   - Added `CometSource` to HQ Photo Mode and `kLiveDynMax = 64` persistently mapped trailing slots on `liveStarBuf` for live planets + comet heads.
   - Added EMA rate smoothing (`0.35`) and calmer Live AE cadence (`240 ms`, `0.28 EV` deadband) to damp Live View exposure jitter.

4. **Mitigation Lab v2 (`SatelliteSimMitigationLab.cpp`, `SatelliteSim.cpp`, `SatelliteSimUI.cpp`)**
   - Replaced the stretched spinning single 3D box with two fixed, unstretched, annotated views: a live 2D vector profile schematic (`UILines` + `UITextBlock` at `zIndex 11/12` showing Pitch, Tilt, Horizon Floor, Glint clearance / Reflect Min Elev & 55 m sail) beside an exact aspect-matched fixed-angle 3D `SatMeshRenderer` panel (`mitLabViewerImg`, `3/4 | Side | Nadir` angle chips, no auto-spin).
   - Added **Option B independent SSO X-Ring vs 30° shell Starmind profiles** (`starmindBusPitchDeg` / `starmindBusPitch30Deg` `0–40°`, `starmindArrayTiltSsoDeg` `0–40°` / `starmindArrayTilt30Deg` `0–15°`), applied live in `applyStarmindBusPitch()` and persisted under `photometry` in `settings.json`.
