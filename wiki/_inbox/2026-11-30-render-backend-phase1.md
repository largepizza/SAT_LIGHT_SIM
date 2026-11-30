# Render Backend Rework — Phase 1A & 1B (2026-11-30)

## Summary
Completed Phase 1 (1A + 1B) of the rendering backend rework: zero-visual-change startup, VRAM, and Vulkan memory-management wins.

## Changes
- **VMA sub-allocation (`VulkanContext`, `src/VmaImpl.cpp`):** Integrated VulkanMemoryAllocator v3.3.0 (`VK_EXT_memory_budget` when supported). Migrated all GPU image and buffer allocations across `src/` to VMA (`VmaAllocation`, persistently mapped host-visible buffers, zero raw `vkAllocateMemory` calls). Packs ~174 allocations into ~34 Vulkan blocks and logs `VMA[init_done]` stats.
- **Offline BC7/BC4 texture baking (`TexBakeTool`, `src/BcTexFormat.h`):** Added `TexBakeTool` (`EXCLUDE_FROM_ALL`, multithreaded `bc7enc_rdo`) baking 7 static textures into pre-mipped `.slbc` (`.bc7`/`.bc4`) files with embedded CPU previews (`earthDayCpu`, `earthNightCpu`, `earthCloudsCpu`): `8k_earth_daymap.bc7`, `8k_earth_nightmap.bc7`, `8k_earth_clouds.bc4`, `city_day_detail.bc7`, `city_night_detail.bc7`, `terrain_materials.bc7`, `planet_maps.bc7`. Kept `earth_elevation` (R8, sea level 15/255), `earth_water_*` (RG8), `moon_maps` (RGBA16F), and `milky_way` (RGBA16F) lossless. Runtime `VulkanContext::loadSlbcTexture` checks `bcCompressionSupported` and falls back cleanly to `.jpg`/`.rgba8`.
- **Lazy targets & volumes:**
  - Deferred volumetric cloud pipelines, 3D noise bakes, cloud targets, and 96 MB `cv2CdcBuf` on light tiers (`ensureCloudsV2Full`).
  - Lazy 96 MB Beam Light Volumes (`ensureCv2BeamVol`), lazy 3x dust march pipelines (`ensureCv2DustPipelines`), lazy 3D noise lobe variants (`ensureCv2ActiveNoiseVolumes`).
  - Lazy `SatMeshRenderer` full-res scene targets (95 MB at 1080p; 1x1 placeholder until meshes appear, skipping empty render-pass clears).
  - Lazy `trailAccumImg` (16.6 MB; 1x1 placeholder until `trailEnabled`).
  - Lazy `turbFrameImg` (8.3 MB; allocated on demand only when seeing turbulence warp runs).
- **Startup & per-frame plumbing:** Parallel compute pipeline creation (`makeComputePipelinesBatch`), binary disk cache for 181 baked satellite models (`model_bake_cache.bin`, bypassable via `SATLIGHTSIM_NO_MODEL_CACHE=1`), zero-copy cloud history ping-pong (`cv2HistParity`).

## Verification
- `low_tiers.satcmd` with `VK_LAYER_KHRONOS_validation`: 90/90 commands OK, **0 Vulkan validation errors**, 0 VMA leaks.
- VRAM at `VMA[init_done]`: **1,281.8 MB** dedicated + **92.0 MB** host (down from ~2,258 MB dedicated + 221 MB host).
- Texture load time: 1,622 ms → 743 ms (`8k_earth_daymap` 306 → 29 ms, `8k_earth_nightmap` 282 → 26 ms, `8k_earth_clouds` 300 → 15 ms). Total validation-layered boot: 12,069 ms → 7,100 ms.
- Visual diff vs Phase 1A across all 13 captures: `mean |diff| = 0.095–0.400 / 255` on all `Low` and `Planetarium` views.
- `accuracy-gate`: PASS (39 models self-tested, 10 benchmarks within tolerance). `check_cloud_params.py`: OK (168 fields).
