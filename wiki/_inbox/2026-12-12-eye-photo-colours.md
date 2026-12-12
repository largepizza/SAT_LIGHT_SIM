---
pages: [rendering/atmosphere-and-sky.md, rendering/aurora-airglow.md]
code: [shaders/sat_sky.frag, shaders/cloud_march.comp, src/photo/SkySpectrum.cpp, src/simulations/SatelliteSim.cpp, tools/photo/mw_colour.py]
---
## Now
The eye's night and twilight sky uses the colours of Photo mode's colour lens, which is daylight-balanced (the Sun is
white). These come from `skyTermRgb` and `starlightBalance` in SkySpectrum.cpp and are uploaded as
`CloudParams.nightSkyTint` / `moonSkyTint` / `mwStarlightTint` / `zenithSkyTint`. The pre-tonemap night sky is
recoloured to the luminance-weighted mix of the natural, city, moonlit and air terms:
- The 630 nm airglow band in cloud_march.comp takes the zenith term mix. Twilight uses measured tables, every 2 deg
  of Sun depression.
- AgX's toe no longer exaggerates the hue: below the horizon the sky keeps the pre-tonemap hue at AgX's luminance.
- The night floor and the moonlit-sky floor take the natural and moon tints.
- The Milky Way takes the Gaia starlight colour per galactic longitude x |b|: B-V 1.40 at the bulge, 0.76 toward the
  anticentre, 0.97 over |b| < 20. The table comes from `tools/photo/mw_colour.py --table`.

Linear ratios agree with Photo mode's scene render within 2 %: Mauna Kea night 1.36 : 1 : 0.80, Sun -6
1.08 : 1 : 2.29, Moon up 0.84 : 1 : 1.28. Brightness and the naked-eye limit are unchanged. Twilight on screen is
5-7 % darker. The setting is `photometry.eye_photo_colours` (0-1, default 1), with no slider. SKY_LITE and SKY_ENV
keep the old colours. Gate: `sensor_gate.py` rows "eye's natural sky" and "eye's moon sky" (0.5 %).

## History
Until 2026-12-12 the eye's colours were set by hand, and they differed from Photo mode's:
- The night floor and moonlit sky were blue: (0.0008, 0.001, 0.002) and (0.0025, 0.003, 0.004).
- The airglow green and red set the twilight hue, so Mauna Kea at Sun -12 was 1.62 : 1 : 0.46 linear.
- AgX's toe pushed the hue apart: 1.35 : 1 : 0.8 came out 2.7 : 1 : 0.41.
- The Milky Way was pulled toward a rod blue (0.90, 1, 1.24).

The user asked for the eye to look like Photo mode. Evidence: harness_runs/eyelook_evidence.
