---
pages: [development/gpu-conventions.md, development/harness.md, rendering/hardware-tiers.md, "new: using/photo-mode.md (if the photo-mode page is written in this pass)"]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimPhoto.h, src/simulations/SatelliteSimPhotoSky.cpp, src/simulations/SatelliteSimPhotoExport.cpp, src/simulations/SatelliteSimPhotoWindow.cpp, src/simulations/SatelliteSimPhotoDraw.cpp, src/simulations/SatelliteSimPhotoScene.cpp, src/VulkanContext.cpp, src/simulations/SatelliteSimHarness.cpp]
---
## Now
On Windows a device-local image created while the process is at its video-memory budget is placed in system memory
and stays there; freeing memory later does not move it back, rebuilding it does. The OS budget (VK_EXT_memory_budget)
moves with other apps: 7.4 GB idle on the RTX 3070 Ti, 3.7-3.9 GB with Resolve / Chrome / Steam open. The eye's
frame-size targets (cloud march / clouds-v2 / combine images, scene depth, plume bricks) are rebuilt on every render-
scale change; a rebuild within 512 MB of the budget is flagged, and every 30 frames a flagged rebuild is redone once
usage is 768 MB clear of the budget (log: "VRAM: frame-size targets rebuilt after pressure").
Photo mode keeps its video memory small: a finished exposure drops its image layers at once (~790 MB of RGBA32F for
the 135 mm IMX571 4096^2 window with the scene on), and closing the photo window with nothing running frees the
sensor target (256 MB), the camera's display image, the scene render's target and the eye-hold image; the last frame
waits in host memory and is put back on the next open (the scene render's pipeline is kept: its first build takes
seconds).
Harness: `vram [replace=0|1] [margin_mb=] [rebuild=1]` reports `usage_mb` / `budget_mb` / `vma_alloc_mb` /
`pressured` / `scaled_targets_rebuilt`; `state` -> `vram` carries the usage, budget and rebuild count.
Where the device offers VK_EXT_pageable_device_local_memory and VK_EXT_memory_priority (the 3070 Ti does), both are
enabled at device creation (log: "pageable video memory: yes"). The driver then moves device-local memory between
video and system memory by priority, both ways. Photo mode's big images (target, layers, camera view, scene render)
have priority 0.25, below the default 0.5, so they leave video memory first. `SATLIGHT_NO_PAGEABLE_VRAM=1` turns it off.

## History
issue_20261212_204114 (2026-12-12): after a 10 x 20 s photo-mode sequence the eye ran at 10-15 fps, open or closed.
The exposure layers were held until the next exposure, the process sat at its budget, and photo mode's scene render
(which rebuilds the eye's targets twice a render) left them in system memory: GPU 13 -> 50-60 ms (cloud march
7 -> 34, composite 1.1 -> 13, orbit compute 3.8 -> 12.7). Freeing the layers alone left 58.8 ms; the re-placement
rebuild brought it to 15.2. With both fixes the eye after a sequence is 12.7-14.9 ms against 13.0-13.9 before photo
mode.
Even then, with the photo window open after the sequence (the user's case: the frame stays on screen) the eye
stayed slow (GPU 23.9 / 33 ms against 13.3 / 14.3; sun_horizon 1.0 -> 10.8, or orbit / points): allocations moved to
system memory while over budget never came back. With pageable memory the first ~4 s after the sequence are slow
while memory comes back (23.2 ms over the first 120 frames), then 13.5 ms against 13.3 before opening.
