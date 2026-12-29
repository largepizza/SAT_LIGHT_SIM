---
pages: [using/photo-mode.md]
code: [shaders/sat_sky.frag, shaders/cloud_v2_beamvol.comp]
---
## Now
Live View converts the eye's cloud image to physical light by source: the beams' factor applies only to light the beams put into the air or on a cloud, and the red airglow is
removed because the sky background already holds it. Photo renders use the real upper air's density for the shafts. Known limit: a rocket's exhaust trail in twilight is several times too bright in Live View.

## History
2026-12-28: before, Live View drew beams as solid red columns.
