# Render Backend Rework — Phase 5 & True-Surface Raster Terrain (`Low` Fast Path)

**Date:** 2026-11-30  
**Branch:** `render_pipeline`  
**Affects:** `render-pipeline.md`, `clouds.md`, `terrain.md`, `perf.md`, `ui.md`

## Summary of Changes

### 1. Phase 5A — Cross-Tier Atmospheric & Cloud Compute Trims (Zero Visual Loss)
- **`sky_ap` frustum limb culling (`src/simulations/SatelliteSimCloudsV2.cpp`):** Computes the camera frustum's `[minZ, maxZ]` in ENU against the limb band `[limbZ - band - 0.035, max(limbZ, limbAtm) + band + 0.035]`. When the Earth/atmosphere limb is completely off-screen (e.g. looking up at the sky or nadir from orbit), `sky_ap.comp` dispatches `z = 1` instead of `z = 2` (halving `sky_ap` ray count: `low_sky_up` `sky_ap 0.51 → 0.20 ms`, `-60%`), while keeping `skyApLimbRanThisFrame = true` so the `-DSKY_AP_ONLY` stencil buckets stay active.
- **4× lighter rain-zone sweep (`shaders/cloud_v2_lightning.comp`, `src/simulations/SatelliteSimCloudsV2.cpp`):** Changed `kCv2RzG` `96 → 24` and `kCv2RzF` `16 → 64` (exact same `24 × 64 × 16 = 24,576` globe regions, 1.0 s full-globe refresh instead of 0.26 s, `-72` workgroups/frame across all tiers). Disabled `cv2StvBoost` extra 64 STV catch-up workgroups on `Low`.
- **Orbit/shadow froxel gating (`src/simulations/SatelliteSimCloudsV2.cpp`, `src/simulations/SatelliteSim.h`):** Added `cv2FroxActiveNow`, gating `cloud_v2_froxel.comp` dispatch on `eyeH < 60000.0 && (p.stvH.z > 0.5f || cv2TshOnNow)`. Eliminates `~0.44 ms/frame` of pure-vacuum froxel work from orbit across all tiers; `sky_ap.comp` reads `cv2StvTFine` directly for the ~1 slice below 23 km.

### 2. Phase 5B — Rebalanced `Low` Preset (`src/simulations/SatelliteSimUI.cpp`)
- Kept `Medium`, `High`, and `Ultra` visually and algorithmically faithful (explicitly restoring all per-preset fields so switching `Low → High` never leaks `Low` settings).
- Rebalanced `GraphicsPreset::Low` while keeping every planetary effect ON (volumetric clouds, detailed terrain + shadows, ocean octaves 3/5/6, aurora, beams, fog, physical atmosphere, god rays):
  - `cv2MaxIters = 180` (was 300), `cv2LightSteps = 4` (was 6), `cv2StepGrowth = 0.024` (was 0.015).
  - `cv2DeepLightT = 0.30f` (was 0.10f), `cv2OpacityStopT = 0.06f` (was 0.0f) — reuses `cloud_v2_march.comp`'s existing 128-register deep-light and early-opacity-stop paths.
  - `cv2GodrayFroxels = 0.0f`, `cv2GodrayReads = 2.0f` — skips the 3.68M-thread `cloud_v2_froxel.comp` pass (`-0.45 ms`) while retaining direct god-ray integration in `sky_ap.comp`.
  - `cv2CdcSkip = 0.0f` — avoids both the 96 MB CDC clipmap allocation (lazy `ensureCv2CdcBuf`) and `0.9–1.8 ms/frame` CDC cell-check/bake overhead on half-res sparse clouds (`-0.6 to -1.4 ms`, `-1.5 to -2.0 ms p90`).
  - `terrainDistFadeEndM = 400 km` (was 600 km), `cloudDistFadeEndM = 160 km` (was 200 km).
  - `terrainRaster = 4.0f` (true-surface raster mode below).

### 3. Phase 5C — True-Surface Raster Terrain Mode (`clouds.terrain_raster = 4`)
- Built directly on top of Phase 3's polar raster pass (`SatelliteSimTerrainRaster.cpp`, `shaders/terrain_raster.vert`, `shaders/scene_depth.comp`, `shaders/sat_sky.frag`):
  - **Isotropic polar grid (`SatelliteSim.h`, `SatelliteSimTerrainRaster.cpp`):** Rebalanced grid from `256 × 640` to `512 × 448` (`cellT = 1.23%`, `cellR = 1.65%`, matching `tdGeomLodM = 1.2%` isotropically).
  - **Mode `4` un-lifted surface (`terrain_raster.vert`):** When `pc.grid.w < 0.5`, evaluates 1 un-lifted `rasterHeight` per vertex using ground-referenced slant distance `length(q0 + terrainFrame.y * up - vec3(0, 0, hEye))` (`H = max(hC, 0.0)`, 5× fewer height fetches, 0 lift).
  - **Zero-march depth pass (`scene_depth.comp`, `SatelliteSim.cpp`):** `dpc.quarterPass = -1.0f` skips `terrainMarchDetailed` completely, reading the 2×2 `trDistImg` minimum, voiding open-ocean hits (`hM3 <= kTdWaterMark && h0d <= 0.0`) so `OCEAN_ONLY` stencil classification (`2.25`) stays intact, and still running terrain sun shadows (`low_day` `depth 0.97 → 0.20 ms`).
  - **Zero-march sky pass (`sat_sky.frag`):** `tcAxE.w = 2.0f` skips `terrainMarchDetailed` and `tdEdgeCoverage` completely, reading `tR = imageLoad(tdRasterT, ivec2(gl_FragCoord.xy)).r` directly and running full procedural detail normals (`terrainDetailLinEro`, `tdMicroBump`, `tmSample`) once at the visible pixel (`low_day` `sky 2.30 → 0.67 ms`).
  - Raised settings clamp in `SatelliteSimUI.cpp` for `clouds.terrain_raster` from `3.0f` to `4.0f`. Modes `1`/`2`/`3` remain unchanged for `Medium`/`High`/`Ultra`.

## Measured Performance (`1600×900`, RTX 3070 Ti, `Low` Preset, Unlocked FPS)

| View | Phase 1B | Phase 2 | Phase 3 | Phase 4 | **Phase 5 Final** | Total Change |
|---|---:|---:|---:|---:|---:|---:|
| `low_day` (Alps) | 13.52 ms | 11.03 ms | 10.48 ms | 9.69 ms | **5.78 ms** (p90 6.26) | **-57.2% (2.34×)** |
| `low_city` (LA night) | 9.84 ms | 9.01 ms | 9.01 ms | 8.12 ms | **6.17 ms** (p90 6.82) | **-37.3% (1.59×)** |
| `low_orbit` (420 km) | 9.79 ms | — | 9.79 ms | 9.08 ms | **7.26 ms** (p90 7.84) | **-25.8% (1.35×)** |
| `low_storm` (Ocean) | 12.23 ms | 10.72 ms | 10.72 ms | 9.96 ms | **6.53 ms** (p90 7.40) | **-46.6% (1.87×)** |
| `low_sky_up` (+35°) | 8.11 ms | — | 8.11 ms | 7.41 ms | **4.96 ms** (p90 5.55) | **-38.8% (1.64×)** |

## Verification Gates
- `VK_LAYER_KHRONOS_validation` (`harness_runs/phase5_val` 90/90 cmds + `harness_runs/phase5_val2` 59/59 cmds covering `Potato`, `Planetarium`, `Low`, `Medium`, `High` + pan/flight motion): **0 Vulkan validation errors**, **0 VMA leaks**.
- `python tools/check_cloud_params.py`: **OK** (168 fields, identical order).
- `cmake --build build --config Release --target accuracy-gate`: **PASS** (39 models self-tested, 10 benchmarks, 5000 samples).
- SPIR-V budgets: `sat_sky_lite.frag.spv` **139.0 KB** (budget 225 KB), `sat_sky_minimal.frag.spv` **28.3 KB** (budget 46 KB).
- `VMA[init_done]` VRAM: **1,431.4 MB** on High boot (down from ~2,850 MB pre-rework; `-96 MB` further on Low boot with CDC disabled).
