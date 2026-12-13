---
pages: [new: photo-mode (the scene in an exposure, the view's stretch)]
code: [src/simulations/SatelliteSimPhotoScene.cpp, shaders/cloud_v2_sunlut.comp, src/simulations/SatelliteSimPhoto.cpp]
---
## Now
Photo mode's scene render carries one pre-gain G on every light into the half-float cloud targets: the night gain
set x G, the air's in-scatter x G in the sensor variant, and the Sun's light x G through the clouds' Sun / sky table
(`cloud_v2_sunlut.comp` stores layers 0 to 3 and the ground's sky light x G, from `cloud.cityGlowTint.w`; the table
is re-baked when G changes). The auto G is 10^(0.5 x (-Sun elevation - 2)), clamped to 1 .. 1e6: 1 to Sun -2 deg,
1e4 at -10, 1e6 from -14 down. A twilight frame's sky is smooth (twilight is 1e-6 to 1e-8 u at the zenith).
The view's fixed stretch (auto stretch off) remembers the setup its black / white were made for (instrument,
binned / window, binning, exposure time); a finished exposure on another setup seeds them from its own sky (the auto
stretch's levels) and leaves auto off; levels set by hand stay while the setup does.

## History
Until 2026-12-12 G was 1 whenever the Sun was above -18 deg, because the Sun's light in the cloud march did not
carry G. In twilight that left the march's Sun-lit haze and cloud light (~1e-7 u at Sun -10) in the half float's
subnormals, whose 6e-8 steps drew green / magenta contours and a dither grid across the sky (issue 20261212_174412,
Huntsville 1 s landscape frame). The fixed stretch kept a 600 s frame's levels (black 32,480 e-) on a 1 s frame: black.
