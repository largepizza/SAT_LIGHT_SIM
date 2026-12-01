# Model glare, mirror reflections & sprite-to-mesh continuity (2026-11-30)

Issue: `user_data/reports/issue_20261130_193030` ("Glare bloom and sprite interaction").

## What changed

1. **Per-instance bright-region glare (`glare_find.comp` → `glare_finalize.comp`, `viewer_glare_find.comp`):**
   - Replaced the quarter-res 5×5 local-maximum peak hunter (which hugged edges/vertices and lost flux on wide panels) with a 4×4-tile per-instance reduction over full-res `meshColorImg` (`MeshGlareAccum`, 512 slots × 48 B) followed by `glare_finalize.comp` → `GpuGlintList`.
   - Accumulates pixel-direct physical radiance in exact 64-bit unsigned fixed-point (`sumLLo`/`sumLHi`, scaled ×16, independent of off-beam satellite-centre `r.intensity` — fixes `issue_20261130_203735` close-range parallax overflow where `sumWX/sumW` wrapped `uint32` and threw the glare into empty space) plus an overflow-proof bounded centroid weight (`log2(1 + min(l, 65535))^2 * glareW <= 256` per pixel, `<= 2.12e9` on a 4K solid Sun), tint, bright-region screen radius `r_bright_px`, and exact per-instance range `length(inst.origin.xyz)`.
   - Lowered specular radiance gate from `150..1500` to `1.2..6.0` (combined with `meshGlareRoughK`, 0.04→0.10): sunlit solar panels (StarMind AI1, `pi·L/E ~ 4..36`) and mirrors all glare cleanly, while diffuse paint (`<= 1.0`), Earthshine (`<= 0.30`), and rough metal (`rough >= 0.10`) never falsely glare.
   - `viewer_glare_find.comp` now runs a single-workgroup float32 reduction with the same `1.2..6.0` gate and observer display-adapted `flarePerI`, eliminating edge-hugging starburst rows in the Info Window 3D viewer.
2. **Unified HDR glare curve & extended-face profile (`include/glare.glsl`, `glare.vert`, `glare_mesh_vert.glsl`, `glare_cluster.comp`):**
   - `glareLogB(flare)` keeps exact `0.5 * log2(flare)` up to `b = 6.0` (ground view untouched) and smoothly extends up to `12.0` for close solar panels and Sun-class Reflect mirrors (`maxPointSize` cap raised to 2048 px).
   - `glareProfile(d, radius, spikeW, srcRadiusPx)` fades the artificial 1.5-px pinpoint core for bright faces wider than ~4 px and expands halo/spike reach proportionally to `r_bright_px`.
   - Clean linear-excess crossfade from sprite glare (`glare.vert`, with 5% depth margin `range *= 0.95` to prevent self-occlusion) to mesh bright-region glare (`glare_mesh_scene.vert`) over `px = 5 → 10 px`; `photometry.model_glare` scales resolved model glare smoothly past `8 → 24 px`.
3. **Crisp Reflect Orbital mirror reflections (`sat_mesh.frag`, `sat_sky.frag`):**
   - `specCosMirrorSun` renders an exact limb-darkened 0.267° solar disc + tight micro-haze for near-perfect mirrors (`rough < 0.005`, visual render only; `check` mode and photometry untouched), eliminating the 20°-wide GGX grey fog that obscured `SKY_REFL` space/Earth/star reflections.
   - `SKY_REFL` uses a tight local sun-suppression cone (`0.015..0.08 rad`) on `envStars`.
4. **Sprite-to-mesh continuity (`sat_flare.comp`, `flare_source.vert`, `glare.vert`, `sat_sky.frag`):**
   - `sat_flare.comp` packs `bloomGlareKeep` into `sat.color.a` (0 for grey diffuse/Earth-lit resolved sprites whose surface brightness `surfX < 0.8..2.5`, 1 for unresolved points/cities/stars), eliminating white bloom pillows on grey cluster sprites beside 3D models.
   - `resolvedK` ramps logarithmically over `dEff = 0.15 → 3.0 px` (ground-view StarMind at 550 km has `dEff = 0.048 px` → untouched) so `1/r²` dimming cancels the sensitivity shift during pull-out; `sat_sky.frag` skips the Earth-fitted `x^2.2` orbit grade on `meshHit` and applies a gentle dark-sky shadow toe lift to faint Earth-lit faces.

## Verification

- `cmake --build build --config Release --target accuracy-gate`: PASS (41 models, 10 benchmarks, 5000 samples).
- `harness_runs/glare_revamp_v1` & `glare_revamp_v3` (1920×1009): Shot 2 StarMind centered panel glare (`flare` GPU bucket 2.00 ms → 0.39 ms), Shot 1 Info Window viewer edge-starbursts eliminated, Shot 3 cluster bloom cliffs removed, Shot 4 Reflect Orbital crisp dark mirror + Earth limb + centered Sun-class glare (0.44 ms), Shot 5 tunable via `photometry.model_glare`, `issue_20261130_173631` ground calibration preserved.
