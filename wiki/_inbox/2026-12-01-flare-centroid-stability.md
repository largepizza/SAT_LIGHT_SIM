---
date: 2026-12-01
slug: flare-centroid-stability
area: photometry
---

# Mesh glare centroid quantization and cluster capacity fix (`issue_20261201_184001`)

- **Root cause 1 (catastrophic centroid quantization):** Commit `178c63d7` switched `sumL` in `glare_find.comp` to 64-bit fixed-point and dropped `kAccumScale`, casting `w`, `w * uv.x`, and `w * uv.y` directly to `uint32` (`uint(clamp(wx, 0.0, 4096.0) + 0.5)`). Distant resolved meshes with small tile weights (`w ~ 1..20`) quantized `sumWX / sumW` to coarse fractions (`0/1`, `2/5`, `1/1`), teleporting starbursts to screen corners `(0, 0)` and empty space hundreds of pixels off-satellite.
- **Root cause 2 (dense cluster capacity race):** `kMaxGlints` was `64` while `kMaxMeshGlareSlots` was `512` (`kMaxMeshInstances = 256`), so dense clusters with >64 glaring meshes raced on `atomicAdd(glints.count, 1u)` and dropped different satellites each frame.
- **Fix:**
  - `shaders/glare_find.comp` & `shaders/glare_finalize.comp`: expanded `MeshGlareSlot` to 16 `uint`s (64 B) with 64-bit `lo/hi` accumulation for `sumW`, `sumWX`, `sumWY`, `sumR`, `sumG`, `sumB` at `kWeightScale = 65536.0` (2^16). Gives `< 0.02 px` centroid precision on a 1-pixel mesh and stays `< 1.4e14 << 2^64` on a 4K solid Sun.
  - `shaders/include/glint_list.glsl`, `src/simulations/SatelliteSim.h`, `src/simulations/SatMeshRenderer.cpp`, `shaders/glare_cluster.comp`: raised `kMaxGlints` from `64` to `512` and updated `glare_cluster.comp` to loop over `glints.vertexCount` with stride 64.
  - `src/simulations/SatelliteSimHarness.cpp`: emit `selection.glints` (with `range_m`) even when no satellite is selected.
- **Verification:** Added `scripts/flare_consistency.satcmd` and `tools/harness/flare_consistency.py` covering the repro views, forward dolly, oblique quadrant pans, tight few-sat zoom, wide high-sat-count view, and single-sat lock (110 glints across 31 captures: 0 corners, 0 off-mesh, 0 jumps).
