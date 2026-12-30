---
pages: [rendering/atmosphere-and-sky.md, rendering/clouds/march.md]
code: [shaders/include/ozone.glsl, src/simulations/SatelliteSimAir.cpp]
---
## Now
Ozone's vertical depth in the three display bands is (0.039, 0.027, 0): red is taken near 610 nm, on the Chappuis band's peak. A spectral integral (380-780 nm) is the reference:
the low Sun's R/G is within 2-9 % of it. Magnitudes use their own extinction and do not change. Cirrus dims its own sunlight at a low Sun by the slant path through its layer on a
round Earth times the layer's mean ice there. Optional, off: haze by place, an aerosol optical depth by land cover, region, season, cloud and day, compared with AERONET (version 3,
level 2.0, 21 sites, accessed 2026-12-29; citation and terms in docs/subsystems/sky-bodies.md, "The colour of a low Sun"); with it on, thin clouds in heavy haze get light rims.
Settings: `clouds.sunset_colour` 1, `clouds.cirrus_self_shadow` 1, `clouds.haze_by_place` 0.

## History
2026-12-29: red was taken at 680 nm (0.019), which left sunsets too red; cirrus did not shade itself.
