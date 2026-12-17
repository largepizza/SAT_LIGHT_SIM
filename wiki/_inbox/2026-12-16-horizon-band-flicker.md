---
pages: [rendering/atmosphere-and-sky.md, rendering/clouds/temporal.md]
code: [shaders/include/sky_ap.glsl, src/simulations/SatelliteSimCloudsV2.cpp]
---
## Now
The aerial-perspective volume's horizon band (where pixels read the limb volume instead of the 160 x 90 tile
volume) is sized in tiles as the screen draws them at the view's centre, `2 tan(fovY / 2) / 90`: the limb volume
alone out to 2.5 tiles from the limb, cross-faded to the tile volume over one more tile, and the
`clouds_v2.sky_ap_band_deg` setting (2 deg) above that, capped at 6 tiles. The tile volume is read at the sky TAA's
per-frame sub-tile jitter; the limb volume is not jittered, so the twilight band right above the horizon holds still.

## History
2026-12-16, issue_20261216_224002 ("Sky horizon flicker", 27.7 km at dawn, 120-deg field): the band's inner edge was
`1.5 * fovY / 90`, the mean tile height (1.65x too small at the centre of a 120-deg field, and written for the older
320 x 180 grid), so it sat 0.9 real tile above the limb; the jittered tile volume's bilinear read across the steep
twilight profile changed with the jitter's ~3-frame cycle and the sky TAA (new-frame weight 0.42-0.49) kept ~1/3 of
it: the red band pulsed at ~10 Hz. Band sky rows, 16 frames at 10x: per-pixel std 1.13 -> 0.33 levels (jitter-free
floor 0.25), coherent row pulse 1.5 -> 0.1; colour within 1% (blue -3%); sky pass 3.81 -> 3.77 ms.
