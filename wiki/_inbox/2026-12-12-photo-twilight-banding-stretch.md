---
pages: [new: photo-mode (the extended scene, the view's stretch), simulation/photometry.md]
code: [shaders/sat_sky.frag, src/simulations/SatelliteSimPhotoScene.cpp, src/simulations/SatelliteSimPhoto.h, src/simulations/SatelliteSimPhoto.cpp, src/simulations/SatelliteSimPhotoExport.cpp]
---
## Now
Photo mode's scene render marches the air in fine steps (at least 64 per 100 km, 512 at most, every pixel through the
loop, no aerial-perspective volume) in the last two frames of a render, the ones read back; the settle frames before
them keep the eye's step for the clouds' history. The auto stretch's black is each band's median when what lies
under it is noise or faint structure, and the frame's 1st percentile when the lower half is a gradient (median - p1
over 5 sigma of the median's shot noise and over 20 % of the median): twilight and city skies, a wide lens's falloff.
The landscape lens's falloff is cos^3 of the field angle, 2.0 stops at the 14 mm frame's corner.

## History
Issue 20261212_193019 (Greenville, Sun -5, 14 mm at az 25 alt 21, 1 s): the frame showed contour bands and a bright
oval with black corners. The bands were the air loop's 17-km steps (rings of constant elevation, 0.3-0.45 % rms in R
and G, lifted into bands by the stretch); not the half-float targets, the pre-gain, the fog or the AP volume. Fine
steps: 0.03-0.06 %. The oval was the stretch (black 0.93 x the median, 1st percentile at 0.32 x the median), not the
lens or the render's coverage (1.0). The fine integral moves the zenith twilight 0.1-0.75 mag darker (closer to Patat
et al. at -9 / -12, further at -6). The sky model's twilight ramp (darksky.glsl / SatelliteSim.cpp kTwilightShape)
was refitted to it: knots 0, 0.128, 0.334, 0.524, 0.673, 0.834, 1, 1, 1 (were 0.121, 0.325, 0.504, 0.651, 0.812);
the model zenith at Mauna Kea -6 / -9 / -12: 13.24 / 16.62 / 19.31 -> 13.41 / 16.99 / 19.68; the naked-eye limit
there 3.48 / 4.14 / 5.33 -> 3.53 / 4.18 / 5.69 (Belokrylov et al. 2.85 / 4.40 / 4.94).
