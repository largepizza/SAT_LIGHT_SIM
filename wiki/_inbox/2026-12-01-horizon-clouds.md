---
pages: [rendering/clouds/temporal.md, rendering/atmosphere-and-sky.md]
code:
  - shaders/cloud_v2_resolve.comp
  - shaders/cloud_v2_march.comp
  - shaders/cloud_v2_far.comp
  - shaders/include/common.glsl
  - shaders/include/clouds_v2_samplers.glsl
  - shaders/include/clouds_v2_layers.glsl
  - shaders/include/sky_ap.glsl
  - shaders/sky_ap.comp
  - shaders/sat_sky.frag
---
## Now
- **Sparse-orbit cloud depth interpolation (`cloud_v2_resolve.comp`)**: on sparse grids (`sparse_block_orbit` 3/4), the resolve computes per-pixel bilinear opacity-weighted depth at `posS` (and position-weighted `dClsW / dClsWs` in the class-filtered path) for both temporal reprojection and `outDepth`, replacing the block-constant `dW / dWs` depth that caused 4-render-px (5-swapchain-px) horizontal banding across curved horizon clouds via `tAirFrontM`.
- **Per-ray grazing horizon far-layer handoff and limb feathering (`common.glsl`, `cloud_v2_march.comp`, `cloud_v2_far.comp`, `sat_sky.frag`)**: when the far cloud layer is active (`baseShare > 0`), `cv2FarShareAt(baseShare, mu)` ramps the per-ray far share smoothly toward 1.0 as `mu` drops from 0.28 to 0.10 (faded in over `baseShare` 0..0.12 so climbs across `far_layer_from_km` never pop). Under `CV2_FAR_KEEP`, non-storm rays skip the march once `gFarK >= 0.999` and `cv2FogDust` thins by `1.0 - gFarK`. `cloud_v2_far.comp` feathers grazing limb clouds by `smoothstep(0.0, 0.075, muRaw)`, widens the grazing footprint (`t * pixAng / max(muRaw, 0.04)`), damps limb relief, and `sat_sky.frag` composites `cloudFarImg` with 4-tap bilinear `imageLoad` (excluded from `SKY_LITE` to keep Planetarium at 205 KB / 225 KB).
- **Orbital limb AP volume tangent-centered slicing, frustum clamping, and pinned limb rows (`sky_ap.glsl`, `sky_ap.comp`, `sat_sky.frag`)**: orbital rays that miss `R_EARTH` (`obsR > R_ATMOS && tBase.x <= 0.0`) use `asinh` Z-slicing centered at the tangent point `u = 0.5` (`b = 0.10`) instead of bilateral-log, concentrating slices through the dense troposphere instead of entry/exit vacuum. `skyApLimbFrame` clamps `[z0, z1]` to the camera's visible elevation span (+6% margin) when the pole is outside the frustum cone, and `sky_ap.comp` / `skyApLimbCoord` pin the two rows straddling Earth's limb (`kG = floor(fH)`, `kS = kG + 1`) to `limbZ +- eps` with continuous remapping on the adjacent intervals and zero cross-limb bleed.

## History
- Fixes `issue_20261201_202332` (all 5 shots) and `issue_20261201_201332` shot 2 (368 km LEO banding).
- Bilateral-log slicing on grazing orbital sky chords left a 700-900 km gap between slices 15 and 16 across the tangent point (+39% blue / +15..+24 RGB levels error on grazing terrain and cloud hits, turning quarter-res `scene_depth.comp` `seedSky` transitions into 5-px horizontal stair-step cliffs along the Andes limb); `asinh` reduces max blue error from 40% to 0.4%.
- Holding ground row `ceil(fH) - 1` up to 1 full grid row below `limbZ` caused a +10..+21 level bright limb hairline; pinning `kG`/`kS` to `limbZ +- eps` removes it across LEO and 10 km airliner horizons.
- Measured on RTX 3070 Ti at 1920x1009 (`harness_runs/qa-c03-final2`): GPU frame times dropped across all three benchmark shots (shot 1 20.88 -> 16.72 ms, shot 4 17.08 -> 13.84 ms, shot 5 25.96 -> 22.45 ms).
