---
pages: [rendering/atmosphere.md, rendering/render-pipeline.md, development/profiling.md]
code: [shaders/include/sky_ap.glsl, shaders/sky_ap.comp, shaders/sat_sky.frag, src/simulations/SatelliteSimCloudsV2.cpp, src/simulations/SatelliteSimTerrainClip.cpp, src/simulations/SatelliteSimSkyTiles.cpp, src/simulations/SatelliteSim.cpp, CMakeLists.txt]
---
## Now
Phase 4 of the render-backend rework replaces the 97 MB raw `uvec2[]` SSBO `skyApBuf` (and its 24-tap software trilinear loop in `sat_sky.frag`) with a single compact **18.05 MiB** hardware-filtered 3D `RGBA16F` LUT (`skyApImg`: `160 × 154 × 96`):
- **Layout:** `X = 160` (main AP tiles + limb azimuth), `Y = 154` (`0..89` main frustum AP, `90..153` horizon/orbital limb in `sin(elevation)`), `Z = 96` (`3 × 32` bilateral-log slices for `A0=(accR.rgb, accM)`, `A1=(shadow.rgb, city)`, `B=(odR, odM, airG, airS)`).
- **Zero-bleed hardware filtering:** Each plane and Main/Limb region clamps coordinates strictly to `[0.5, N-0.5]` texel centers (0% bleed across planes or across the Earth limb row `fH`); `addressModeU = REPEAT` provides seamless hardware 360° azimuth wrap for orbital nadir/zenith views while Main and non-wrapping limb clamp `U` inside.
- **Descriptor floor preserved:** `skyApTex` (`sampler3D`) binds at `tcSet` set 1 binding 4 (bumping `tcSupported` to `>= 19` samplers while keeping `skyDescLayout` set 0 at the guaranteed Vulkan floor of 16 samplers). `skyApImg` is lazily created at the top of `recordCompute` before any command-buffer descriptor bindings (`ensureSkyAp`).
- **`-DSKY_AP_ONLY` TAA stencil buckets:** `sat_sky_taa_only`, `sat_sky_taa_ocean`, and `sat_sky_taa_mixed_clip` compile out the 430-line per-pixel `N_VIEW` atmosphere raymarch loop (falling back to `skyTaaPipeline` above 1,000 km or when `sky_ap` / `sky_ap_limb` / `tcSupported` is off). `sat_sky.frag` also skips redundant `skyApRead` / `skyApNorm` calls when `tAirFrontM >= tEnd` (clear sky / foreground terrain) or daytime / clouds `< 40 km`, and reads slice `Z - 1` directly on `SKY_ONLY` (pure 2D Sky-View LUT lookup).

## Measured (RTX 3070 Ti, Low, 1600×900, unlocked FPS, `phase4_bench` vs `p3_bench_on`)
- **VRAM:** `sky_ap` allocation **97 MB → 18 MB (-79 MB)**.
- **Driver VGPR / SASS (`SATLIGHTSIM_SKY_TILE_STATS=1`):**
  - `SKY_ONLY`: **255 → 127 regs** (2× warp occupancy), SASS **273 → 177 KB**, 0 B spill.
  - `OCEAN_ONLY`: **255 → 168 regs** (+50% occupancy), SASS **482 → 387 KB**, 0 B spill.
  - `MIXED_FULL`: 168 regs, SASS **1,077 → 980 KB**, spill 2,096 → 2,000 B.
- **GPU timings (`sky_ap` / `sky` / total GPU):**
  - `low_day`: `sky_ap` **1.14 → 0.50 ms (-56%)**, `sky` **2.53 → 2.34 ms**, total **10.48 → 9.69 ms (-0.79 ms)**
  - `low_city`: `sky_ap` **0.92 → 0.29 ms (-69%)**, `sky` **2.55 → 2.32 ms**, total **9.01 → 8.12 ms (-0.89 ms)**
  - `low_orbit`: `sky_ap` **0.58 → 0.23 ms (-60%)**, `sky` **1.65 → 1.36 ms**, total **9.79 → 9.08 ms (-0.71 ms)**
  - `low_storm`: `sky_ap` **0.95 → 0.40 ms (-58%)**, `sky` **1.94 → 1.71 ms**, total **10.72 → 9.96 ms (-0.76 ms)**
  - `low_sky_up`: `sky_ap` **1.08 → 0.51 ms (-53%)**, `sky` **1.34 → 1.17 ms**, total **8.11 → 7.41 ms (-0.70 ms)**
- **Parity & Gates:** Low capture diffs vs Phase 3: `low_day` `mean|d| = 0.20/255`, `low_storm` `0.10/255` (0% > 8), `low_orbit` `0.03/255` (0% > 8); `SKY_LITE` 138 KB (budget 225 KB), `SKY_MINIMAL` 28 KB (budget 46 KB); `check_cloud_params.py` OK (168 fields); `accuracy-gate` PASS (39 models, 10 benchmarks); Vulkan validation clean (0 errors, 0 VMA leaks).
