# Mirror Raymarched Reflections (Tier 1 + Tier 2)

Date: 2026-11-30
Area: Satellite sharp reflections (`SKY_REFL`), Clouds v2 (`cloud_refl.comp`)
Related issues: `issue_20261130_203735`, `issue_20261130_193030`

## What changed
- **Deferred reflection execution (`SatelliteSim::recordDeferredReflections`):** Moved `SatMeshRenderer::recordReflections` out of `recordMeshScene()` to run right after `recordCloudsV2()` (and before `sat_flare` / `mesh_bloom` / `glare_find` / `sat_sky.frag`). `scene_depth.comp` reads only `meshDistImg`, so deferring reflection shading introduces zero hazard while ensuring both `cloud_refl.comp` and `SKY_REFL` read the current frame's freshly baked Cloud v2 state and Sun/multiple-scattering LUT.
- **Tier 1 (`SKY_REFL` atmosphere parity, `shaders/sat_sky.frag`):** Enabled `skyMsOn` inside `SKY_REFL` using offset-declared `CloudsV2Refl` (`amb.w` at offset 1760 in binding 31, verified by `static_assert` in `SatelliteSim.h`) and `CV2FlashRefl` (`cv2SkyPsi` / `cv2GroundSky` in binding 30). Reflected Earth limbs and terminators now have ozone absorption (`atmOzoneTau`), multiple scattering (`cv2SkyPsiAt` with piece-height `hPF` for `airFront`), exact Sun path (`sunPathCols` / `sunPathTauExact`), and hemispherical twilight terrain sky ambient. `SKY_LITE` SPIR-V is completely untouched (138 KB / 225 KB budget).
- **Tier 2 (`shaders/cloud_refl.comp`):** New compute shader dispatched only over sharp-mirror screen rectangles (`pendingCloudReflPcs`) and active only on pixels matching `reflGbuf.w == slotId`. Uses a dedicated lean `cloudReflDescLayout` (2 storage images, 8 sampled images, 4 SSBOs, 2 UBOs — well under MoltenVK's 8-storage-image ceiling). Traces bounced rays from the satellite's position in the main camera's ENU frame (`satRelObs = ecefToEnu * (satEcef - obsEcef)`) so `cv2Pos`, `cv2.anchor*`, storm towers, and cyclones align 1:1 with the main view. Runs a 28-step volumetric Cloud v2 march (short 3-tap Sun light march + `cv2StvT`, `cv2SunLutTex` ozone sunlight, delta-Eddington MS, hemispherical sky ambient, ground bounce, night Moon/city upwelling, curved Chapman `reflAirOD`) for LEO/low-altitude satellites (`farBlend < 0.999`) and/or the Cloud v2 far orbital multi-layer field for MEO/GEO (`farBlend > 0`). Packs radiance (RGB half), transmittance (half), exact float32 mean cloud distance (m), and `slotId` into `SatMeshRenderer::reflCloud` (`RGBA32UI`, `skyDescSet` binding 34 — 5th storage image in `skyDescLayout`).
- **`SKY_REFL` composite (`shaders/sat_sky.frag`):** Unpacks binding 34 into `cloudA`/`cloudB` with signed cloud distance (giving exact `airFront` aerial perspective and opaque-cloud Moon occlusion automatically) and skips the legacy flat 2D `evalCloudLayer` (`li < 2`) when `reflCloudUsed` is true.

## Verification
- Build: Release `SatLightSim` clean; `SKY_LITE` 138 KB / 225 KB.
- Harness run `harness_runs/tier12_refl_v2` (26 commands, 0 errors, 1920×1009):
  - `issue_20261130_203735` Shot 2 (`s2_203735_tier12.png` vs `s2_203735_clouds_off.png`): deep ozone-blue limb + twilight violet gradient + real 3D orange-lit volumetric clouds over the Gulf/Florida terminator matching the main sky; GPU cost of `cloud_refl.comp` = ~0.89 ms (flare bucket 1.24 → 2.13 ms); 0.00 ms when no sharp mirror is visible (`mirror_closeup_r1` flare 0.43 ms).
  - `issue_20261130_203735` Shot 1 (`s1_203735_tier12.png`) and `issue_20261130_193030` Shot 4 (`s4_193030_tier12.png`): crisp ozone limb + volumetric cumulus bands + centered solar disc glare preserved.
- `accuracy-gate` and `tools/doc_budget.py` verified.
