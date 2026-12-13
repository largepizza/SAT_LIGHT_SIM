---
pages: [rendering/clouds.md, using/features.md]
code: [shaders/cloud_v2_march.comp, src/simulations/SatelliteSimPhotoScene.cpp]
---
## Now
In photo mode's scene render (the physical gain set), the clouds-v2 fog and dust layer takes no light from the sky
by night: its sky-light term is scaled by (1 - nightF), where nightF is 1 with the Sun below about -5.7 degrees at
the haze. The sensor adds its own sky background (natural sky, skyglow, moonlit sky) behind the haze undimmed, so
the march's sky light on the haze would count that light twice. The eye's view is unchanged (the switch is
`cloud.sensorSkyTint[0].w = 2`, set only by `photoSceneApplyGains` for the physical gain set). By day and in
twilight the haze keeps its sky light.

## History
Issue 20261212_174412 (shots 7, 8): M31 from Huntsville at 23:40 UTC on 2040-11-09 (Sun -11.9 degrees), 135 mm f/2,
10 s equatorial. The frame was split by a sharp diagonal into dark red and teal, with a grain that the stack
smeared into horizontal streaks. The haze's sky light, the Sun LUT's grazing twilight light (red), was noisy pixel
to pixel (scatter 30 % of the sky's level) and carried +5.8e-8 u in R alone under a thin cloud. After the fix the
scatter is 0.4 % of the sky and the frame and its 12-sub stack are clean.
