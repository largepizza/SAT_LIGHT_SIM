---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoStarlight.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, src/simulations/SatelliteSimPhotoMeter.cpp, src/photo/StarTiles.h, tools/photo/mw_light_check.py]
---
## Now
The diffuse Milky Way in a photo-mode exposure is added in the scene render's unit u, whose white is the Sun's
spectrum: a band's electrons = u x the band's zero-colour rate x the Sun's colour factor in that band, the same for the
render, the starlight, the light meter and the limit's sky background. Each half-magnitude bin of Gaia's count table
contributes the mean band light over its own colour scatter (the table's BP-RP sigma, the distribution the fill draws
its stars from; 7-point Gauss-Hermite), so the table's light matches the real G < 12 stars star by star within 0.5 %
in V, R, G and B over the 4048 tiles of 15 < |b| < 20. The diffuse light at b = 18 (the Hercules / Lyra field) has
B-V about 0.80 and shows mildly warm on a daylight-balanced colour camera (R : G : B about 1.14 : 1 : 0.72), as its
stars drawn as points do. `tools/photo/mw_light_check.py .` gives the light per direction without the app.

## History
Until 2026-12-14 the starlight left the Sun's factor out of u, so it reached the frame with that factor twice: R / B
2.16x too high on the landscape lens, an orange-brown band (issue_20261214_200333). Bins at their mean colour alone
were B 11 % low and R 5.5 % high against their own stars.
