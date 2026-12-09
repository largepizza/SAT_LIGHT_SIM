---
pages: [rendering/atmosphere-and-sky.md]
code: [shaders/sky_ap.comp, shaders/include/sky_atmos.glsl]
---

## Now

The atmosphere integration rescales the Sun's optical columns with one bounded exponential of the height difference. This keeps the aerial-perspective volume's scattering samples finite when the shader compiler reassociates multiplications, so faulty samples no longer spread through the volume's texture filtering as black patches.
