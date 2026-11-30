# Phase 2: Shader Decomposition, Safe SPIR-V Optimization, and Stencil-Masked Fullscreen Sky Buckets

Date: 2026-11-30
Branch: `1.2.2-patches`
Plan: Render Backend Reorganization & Rework — Phase 2

## Summary of Changes

1. **Modularized `shaders/include/clouds_v2.glsl` (281 KB → 4 focused headers + 28-line umbrella):**
   - `shaders/include/clouds_v2_params.glsl` — structs, `CloudParams` / `CloudsV2Params` UBOs, constants.
   - `shaders/include/clouds_v2_samplers.glsl` — descriptor bindings, lookup helpers.
   - `shaders/include/clouds_v2_low.glsl` — weather / low-level helpers (`CV2_WEATHER_ONLY`).
   - `shaders/include/clouds_v2_layers.glsl` — multi-layer field & storm evaluation (storm/Cb/fog/`cv2Field` gated by `#ifndef CV2_NO_STORM_FIELD`).
   - Fixed 5 over-including shaders:
     - `shaders/cloud_march.comp`, `shaders/cloud_v2_froxel.comp`, `shaders/cloud_v2_terrsun.comp`: `#define CV2_PARAMS_ONLY`
     - `shaders/sky_ap.comp`: `#define CV2_WEATHER_ONLY`
     - `shaders/cloud_v2_far.comp`: `#define CV2_NO_STORM_FIELD`

2. **Safe `spirv-opt` build pass (`CMakeLists.txt` `sat_add_shader`):**
   - Runs dead function/branch/code/const elimination, SSA rewrite, CCP, instruction simplification, redundancy elimination, CFG cleanup, access-chain combining, vector DCE, local single store/block, and dead variable elimination — explicitly **omitting** `--inline-entry-points-exhaustive` (which `glslc -O` / `-Os` run unconditionally and blew up `cloud_v2_lightning.comp` by +389% and `scene_depth.comp` by +175%).
   - Total compiled SPIR-V across 108 shaders dropped **11.28 MB → 8.25 MB (-27%)**; `sat_sky_lite.frag.spv` dropped **213 KB → 138 KB** (budget 225 KB), `sat_sky_minimal.frag.spv` **40 KB → 28 KB** (budget 46 KB).
   - Improved GPU frame time on every tested view (-1% to -8.5% on `sky` before tiling).

3. **Hardware Stencil-Masked Fullscreen `sat_sky.frag` Decomposition (`SatelliteSimSkyTiles.cpp`):**
   - `shaders/scene_depth.comp` encodes surface material into `sceneDepth.g` with zero extra VRAM: `[0, 1]` = lit dry land shadow, `[-2, -1]` = coastal shadow `-(sh+1)`, `1.75` = unshadowed dry land, `2.0` = sky / coast / lake, `2.25` = pure open ocean (`tHit < 0 && earthSpecTex.r > 0.70`), `3.0` = mesh.
   - `shaders/sky_tile_classify.comp` classifies each 32×32 target-pixel tile (+ 2-texel safety halo) from half-res `sceneDepthTex` into 3 disjoint buckets:
     - `0 = SKY_ONLY` (`sat_sky_taa_only.frag.spv`, **283 KB** SPV, **273 KB** SASS, **0 B** local-memory spill — down from 1,077 KB SASS / 2,096 B spill!)
     - `1 = OCEAN_ONLY` (`sat_sky_taa_ocean.frag.spv`, **454 KB** SPV, **482 KB** SASS, **0 B** local-memory spill)
     - `2 = MIXED_FULL` (`sat_sky_taa{_clip}.frag.spv`, 168 regs, 3 warps/SM)
   - Added a 1-byte `VK_FORMAT_S8_UINT` (fallback `D24_S8` / `D32_S8`) stencil attachment to `skyTaaRenderPass` (`LOAD_OP_CLEAR` to `2 = MIXED_FULL`, `STORE_OP_DONT_CARE`).
   - A vertex-only double-rate stencil pass (`shaders/sky_tile.vert`) stamps `0` (`SKY_ONLY`) and `1` (`OCEAN_ONLY`) tiles; each non-empty bucket then draws **one single fullscreen triangle** (`sat_sky.vert`) with `layout(early_fragment_tests) in;` and `VK_COMPARE_OP_EQUAL`. Hardware Coarse Stencil (ZCULL/Hi-S) rejects non-matching tiles before fragment warp launch, avoiding 32×32 diagonal quad overdraw and preserving native Morton scanline texture cache locality.
   - Lazy per-pass creation builds the 3 TAA bucket pipelines in parallel on first TAA use (~4.5 s cold, ~3–5 ms warm).
   - Escape hatches: `SATLIGHTSIM_NO_SKY_TILES=1` disables stencil-tiled dispatch; `SATLIGHTSIM_SKY_TILE_STATS=1` logs `VK_KHR_pipeline_executable_properties` VGPR/spill stats.
   - Key empirical lesson: a 4th `TERRAIN_ONLY` (`-DSKY_NO_OCEAN`) bucket was tested and removed because stripping only ocean left 892 KB SASS and pushed NVVM across its register-allocator heuristic cliff from 168 regs (3 warps/SM) to 255 regs (2 warps/SM) + 1,696 B spill, regressing land views by +42%. Direct 32×32 fragment quads also regressed land views by +24% due to atomic tile-order cache thrashing and diagonal quad overdraw; stencil-masked fullscreen triangles eliminated both.

4. **Bug fix (Phase 1A deferral edge case):**
   - Moved the `cv2FullDeferred` early return in `SatelliteSim::recordCloudsV2` below the `cloudsV2Off()` Sun LUT bake check so Planetarium (`SKY_LITE`) always bakes `cv2SkyPsi`/`cv2GroundSky` twilight tables even when booted directly on a light tier.

## Verification

- **Unlocked-FPS A/B (`Low` preset, 120 frames/view, `harness_runs/phase2_stencil_on` vs `phase2_ab_off` vs `phase1b_val1`):**
  - `low_sky_up` (`sky`): `2.28 ms` (`ab_off`) → **`1.31 ms` (-42.5%)**
  - `low_day` (`sky`): `3.48 ms` (Phase 1B) → `3.30 ms` (`spirv-opt`) → **`2.56 ms` (-26.4% vs Phase 1B / -22.4% vs `ab_off`)**
  - `low_city` (`sky`): `2.94 ms` (Phase 1B) → `2.91 ms` (`spirv-opt`) → **`2.70 ms` (-8.2% vs Phase 1B / -7.2% vs `ab_off`)**
  - `low_storm` (`sky`): `2.35 ms` (Phase 1B) → `2.24 ms` (`spirv-opt`) → **`1.99 ms` (-15.3% vs Phase 1B / -11.2% vs `ab_off`)**
  - `low_orbit` (`sky`): `1.89 ms` (Phase 1B) → `1.73 ms` (`spirv-opt`) → **`1.76 ms` (-6.9% vs Phase 1B)**
- **Validation (`harness_runs/phase2_final_val`, `low_tiers.satcmd` with `VK_LAYER_KHRONOS_validation`):**
  - 90/90 commands OK, **0 Vulkan validation errors**, **0 VMA leaks**.
  - Pixel diffs vs Phase 1B on Low captures: `low_city` `mean|d|=0.014/255`, `low_orbit` `0.060/255`, `low_storm` `0.099/255`, `low_day` `0.726/255`.
- **Gates:**
  - `python tools/check_cloud_params.py`: `OK - 168 fields, identical order`
  - `cmake --build build --config Release --target accuracy-gate`: PASS (39 models, 10 benchmarks)
  - `SKY_LITE` 138 KB (budget 225 KB), `SKY_MINIMAL` 28 KB (budget 46 KB).
