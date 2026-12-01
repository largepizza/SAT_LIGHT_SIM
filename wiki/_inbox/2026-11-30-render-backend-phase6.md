# Render Backend Rework — Phase 6 (Cross-Tier High/Medium/Low Speedups)

**Date:** 2026-11-30  
**Branch:** `render_pipeline`  
**Affects:** `render-pipeline.md`, `terrain.md`, `clouds.md`, `orbits.md`, `perf.md`, `ui.md`

## Summary of Changes

1. **4th Stencil Bucket: `TERRAIN_ONLY` (`-DSKY_TERRAIN_ONLY`)**
   - Extended `sky_tile_classify.comp`, `sky_tile.vert`, `SatelliteSimSkyTiles.cpp`, `SatelliteSim.h` (`kSkyTileBuckets = 4`), `SatelliteSim.cpp` (stencil clear `3u`), `CMakeLists.txt`, and `shaders/sat_sky.frag` so pure dry-land tiles (`BIT_LAND`) dispatch `sat_sky_taa_terrain_clip.frag.spv` (**580.5 KB SPV**, **859 KB SASS** vs 1,037 KB for `MIXED_FULL`), compiling out the 930-line ocean wave/reflection/glint block.
2. **Refined True-Surface Raster Terrain (`clouds.terrain_raster = 5`, default on `Medium` and `High`)**
   - Built on top of Phase 3/5C's un-lifted `512×448` raster mesh (`terrain_raster.vert` `pc.grid.w = 0`, `scene_depth.comp` `quarterPass = -1` skipping `terrainMarchDetailed`).
   - In `sat_sky.frag` (`tcAxE.w > 2.5`), evaluates 1 `tdDemAt + tdClipH + tdClipErosion` tap at `tR` (populating `gTdHitEro`/`gTdHitEroQ` so `terrainDetailLinEro` gets exact erosion normals) plus 1 cheap linearized-erosion secant refinement step.
   - Measured vs full marched mode 1 on Swiss Alps (`1600×900`, `High`): **mean `|diff| = 1.11 / 255` (`p95 = 4.0`, `0.61% > 16`)**, while cutting `high_day` by **-4.25 ms** (`sky 5.90 → 2.50 ms`, `depth 1.22 → 0.36 ms`) and `med_day` by **-2.52 ms** (`sky 3.45 → 1.22 ms`, `depth 1.13 → 0.24 ms`). `Ultra` retains exact marched mode `1`; `Low` retains zero-refinement mode `4`.
3. **Skip Redundant God-Ray Froxels When `sky_ap` + `sky_ap_limb` Are Active**
   - In `SatelliteSimCloudsV2.cpp`, `cv2FroxActiveNow` is gated off when `skyAp` + `skyApLimb` cover the screen (`< 1000 km`), because `-DSKY_AP_ONLY` stencil buckets never read `cv2GodFrox` and `sky_ap.comp` evaluates `cv2StvTFine` directly at `160×90` tiles (**-0.34 ms** on `High`/`Medium` with higher god-ray fidelity).
4. **Cloud Zero-Span Fast-Out & `cloud_v2_lightning.comp` Low Cadence Trims**
   - `cloud_v2_march.comp` prunes shell segments completely occluded by `tScene` before cyclone/hurricane loops and rain/ice optics setup.
   - `cloud_v2_lightning.comp` uses `cv2.grain.z > 0.5` (`Low` preset) to halve `cv2Stv` sub-rays (`2 → 1`) and cut `cv2Vt` work 3.3× (`4/2 → 2/1` sub-columns, `20 → 12` steps), trimming `lightning` by ~0.20–0.25 ms on `Low`.
5. **`sat_orbit` / `sat_flare` / `city_sprites` Exact Paused Reuse & `Low` 1× Half-Rate Stagger**
   - In `SatelliteSim.cpp`, hashes all non-camera satellite/flare/city inputs (`orbitPc`, `GpuSatTypeHeader`, flare photometry, `kFireCount`, `kPoolGpu`, observer position, cloud drift).
   - Reuses cached GPU buffers bit-identically when paused & unchanged on all tiers (`orbit` `1.0–1.35 ms → 0.00 ms`), and staggers to alternating frames on `Low` during live 1× playback (`|simDt| <= 0.05 s`, observer still, no meshes/follow/beams/selection/census: `orbit` `-50% to -68%`).

## Measured Performance (`1600×900`, RTX 3070 Ti, Unlocked FPS — `harness_runs/phase6_final2`)

| Preset / View | Phase 5 (Paused) | **Phase 6 (Paused)** | **Phase 6 (Live 1×)** |
|---|---:|---:|---:|
| `low_day` (Alps) | 5.78 ms | **5.08 ms** | **5.16 ms** |
| `low_city` (LA night) | 6.17 ms | **5.77 ms** | **5.69 ms** |
| `low_orbit` (420 km) | 7.26 ms | **6.00 ms** | **6.70 ms** |
| `low_storm` (Ocean) | 6.53 ms | **5.63 ms** | **5.36 ms** |
| `low_sky_up` (+35°) | 4.96 ms | **4.16 ms** | **4.07 ms** |
| `med_day` (Alps) | 12.31 ms | **7.45 ms** | **8.87 ms** |
| `high_day` (Alps) | 18.08 ms | **11.05 ms** | **12.69 ms** |
| `high_city` (LA night) | 18.83 ms (tr1) | **17.28 ms** | **17.43 ms** |
| `high_orbit` (420 km) | — | **14.81 ms** | **15.89 ms** |
| `high_storm` (Ocean) | — | **15.70 ms** | **16.65 ms** |
| `ultra_day` (Alps, mode 1) | — | **21.19 ms** | — |

## Verification
- `VK_LAYER_KHRONOS_validation` (`phase6_bench` 103/103 cmds + `phase6_final2` 111/111 cmds): **0 Vulkan validation errors**, **0 VMA leaks**.
- `python tools/check_cloud_params.py`: **OK** (168 fields).
- `SKY_LITE` **139.0 KB** (< 225 KB), `SKY_MINIMAL` **28.3 KB** (< 46 KB).
