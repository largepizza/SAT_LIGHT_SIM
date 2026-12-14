---
date: 2026-12-13
topic: Photo Mode Live Viewfinder, peak-preserving PiP streaks, and physical Reflect beams (P2)
area: photo-mode
---

# Photo Mode Live Viewfinder, Peak-Preserving Streaks, and Physical Reflect Beams

## What changed

1. **Peak-preserving downsampling & GPU live noise (`shaders/sensor_view.frag`)**
   - When downsampling (`max(pc.tex.z, pc.tex.w) > 1.0`), the 4x4 footprint blends up to `0.45 * down` toward the peak tap gated by positive outlier asymmetry `(peakLum - meanLum) / max(meanLum - minLum, 1e-12)` (`smoothstep(2.0, 3.0, asym)`), preserving 1-px satellite streaks and stars in the PiP panel without lifting symmetric sky noise or ringing cloud edges. Untouched at 1:1.
   - `pc.curve.zw` carries `(readNoiseE, frameSeed)` for GPU Live View shot + read noise when `pc.curve.w > 0.0`.

2. **Physical Reflect-Orbital beam volume & shafts in Photo Mode (`cloud_v2_beamvol.comp`, `SatelliteSimCloudsV2.cpp`, `sat_sky.frag`; `issue_20261213_005916`)**
   - Physical `SKY_SENSOR` renders (`cloud.sensorSkyTint[0].w > 1.5`) disable `bvSiteScale` / `bvDisplayScale` compression in `cloud_v2_beamvol.comp`, drive `cv2.beam.x = 1.0` and `cv2.beam.z = 0.25 * G` via `SatelliteSim::photoSceneBeamGain()`, scale `bvGroundLight` on terrain/sea by `4.0` into `G * u`, and suppress the coarse 16-sector `beamSkyRatio` background band whenever `bvAnySite()` is true.

3. **GPU-resident 30–60 fps Live Viewfinder & continuous aperture/ISO metering (`SatelliteSimPhotoLive.cpp`, `shaders/sensor_live_*.vert/.frag`, `SatelliteSimPhotoWindow.cpp`, `SatelliteSimPhotoHarness.cpp`)**
   - Added **Live** toggle button (`PhotoLive`, persisted as `photo.live_view`, default off) on the camera bar and `sensor live [on|off]` harness command.
   - Copies pre-flare `satVisibleBuf` -> `liveSatSnapBuf` and `satListBuf.count` -> `liveSatIndirectBuf.instanceCount` on the GPU in `recordCompute` before `sat_flare.comp`.
   - Reuses `PhotoSceneState::pipe` (now dynamic viewport/scissor) with `SKY_SENSOR` flag `64` (`gSensorLive`) into a `<= 960 px` `RGBA32F` `liveSceneImg` using `GpuCloudParams::eyeCamX/Y/Z` (`12544 -> 12592`) for eye-cloud reprojection and physical unit conversion (suppressing eye airglow/beam-proximity bleed, zero bytes added to `SKY_LITE`).
   - Composites background (`sensor_live_bg.frag`), ~62k HYG stars (`sensor_live_star.vert`), and indirect visible satellites (`sensor_live_sat.vert`) with flux-conserving swept Gaussians (`sensor_live_point.frag`), then blits to a 32x24 host-mapped meter buffer feeding `satphoto::meter()` (`source = "live"`) and smooth aperture/ISO/fast-shutter auto-exposure.

## Verification

- `python tools/check_cloud_params.py`: `OK - 178 fields, identical order`.
- Release build (`SAT_LIGHT_SIM_V_1_2_7.exe`): clean; Planetarium SPIR-V unchanged at 214 KB / 225 KB, Potato 28 KB / 46 KB.
- `python tools/harness/sensor_gate.py --also p2_verify.satcmd`: **37/37 GATE PASS**, 127 commands, 0 errors.
  - Night Live View (`issue_20261213_013924` shot 1): Starmind trains + stars + Tucson skyglow dome cleanly exposed at `f/1.8, ISO 25000, 1/4 s` (`49.42 e-/px/s`, 0% clipped), +3.6–5.5 ms GPU sky cost, zero CPU overhead.
  - Daylight Live View (`2041-01-08T19:30:00Z`): Live AE automatically stopped down to `f/8, ISO 100, 1/100 s` (`ev_offset = -0.046 EV`, 0% clipped) with blue sky, cirrus, and 22° solar halo.
  - Reflect Photo Mode (`issue_20261213_005916` shot 1): real per-beam shafts match eye view silhouette.
