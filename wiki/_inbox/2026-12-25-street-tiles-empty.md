---
pages: [using/browser.md, rendering/terrain.md]
code: [src/simulations/SatelliteSim.h, src/simulations/SatelliteSimStreets.cpp, src/simulations/SatelliteSimGroundImagery.cpp, src/TileFetch.cpp, web/vkwgpu/platform.cpp]
---
## Now
Streets and satellite pictures come from public servers. When a server does not answer, the app asks again with one request after 3 seconds, then
later and later, up to a minute apart, or as long as the server asks for; the first answer lets the rest follow. Map tiles without
anything in them (sea, ice, desert; for the pictures, open sea) are normal answers.

## History
2026-12-25: empty street tiles counted as failures, so streets were missing for about half a minute after every start in the browser.
On Windows, pictures of open sea counted as failures too, and near a coast the pictures stopped loading.
