---
pages: [using/graphics-settings.md, development/architecture.md]
code: [web/MOBILE.md, web/vkwgpu/commands.cpp, src/simulations/SatelliteSimPhonePicture.cpp]
---
## Now
The browser build on a phone keeps one frame on the graphics card at a time and sleeps while it waits. Launch batches, the Kessler world and
the Earthshine tables are computed on worker threads; faint stars are updated in six turns while the sky turns under a quarter pixel in that time.
Every loading step has a name on the screen. A page that logs writes a "frames:" line every 10 s (median and worst frame, GPU, wait, memory).

## History
Two frames in flight showed in pairs on a Galaxy S22 (900 ms, then 30-60 ms). On a PC with the page's thread 4 times slower: 26 -> 17 ms of own
work a frame over San Francisco, 12.5 -> 7.6 s from "Buffers" to "Starting". Not measured on a phone.
