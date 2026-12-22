---
pages: ["new: development/web.md", rendering/atmosphere-and-sky.md]
code: [web/README.md, web/vkwgpu/, web/tools/build_shaders.py, shaders/sat_sky.frag, shaders/sky_ap.comp]
---
## Now
The app also builds for the browser: the same C++ through Emscripten, on a small implementation of Vulkan over WebGPU
(`web/vkwgpu`), with the same GLSL converted to WGSL by `slangc` (`web/tools/build_shaders.py`). There is no second
renderer: the graphics presets, settings, console commands and data files are the desktop's. It needs a browser with
WebGPU, wasm threads and JSPI, and a host that sends the two cross-origin isolation headers. Settings are kept by the
browser and saved every few seconds, because a tab closes without telling the app.

Planetarium against the desktop at matched exposure (960x540): mean difference 2.2 (sea), 3.5 (orbit) and 4.0 (day)
levels of 255.

The sunlit part of a step of the atmosphere is computed from the lengths before and after the Earth's shadow, not as one
minus the shaded part: that rounded to about 1e-7 inside the shadow and lit the night air faintly.

## History
2026-12-22: first version. The sky was green with bright arcs at twilight until the converter's negated vector sums
(`-(a + b)` written without its parentheses) were put right.
