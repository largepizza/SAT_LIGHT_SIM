---
pages: [using/browser.md, rendering/hardware-tiers.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimPlumeBricks.cpp, src/VulkanContext.cpp, src/UIRenderer.cpp, web/vkwgpu/resources.cpp, web/MOBILE.md]
---
## Now
On a phone the app takes less memory; the picture is the same and a PC's version is unchanged:
- The largest list (the satellites' orbits, 150 MB) is set aside before the maps are decoded, and the roads and the Milky Way are loaded in pieces, so the start needs no more memory than playing does.
- Tables that only a PC reads (shadows between a satellite's parts, the ice crystals of the PC's clouds) are not kept; the memory for the shapes in a launch's plume is there only while a plume is.
- Buffers start small and grow when they are needed.
- The shaders' sources are let go when the graphics programs are made. This frees 54 MB in the browser's own graphics process, and up to 185 MB on a first visit.
- A satellite's record in memory is 76 bytes instead of 104, on a PC too (about 40 MB); every number sent to the graphics card is the same bit for bit.
- A mode changed without a connection waits, with a note on the screen, until the connection is back; before, the app stopped.

## History
2026-12-27: a page on the owner's phone was ended a few seconds after an Android screenshot, most likely for its memory.
