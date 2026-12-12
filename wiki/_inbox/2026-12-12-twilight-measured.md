---
pages: [rendering/atmosphere-and-sky.md, "new: simulation/photo-mode.md", simulation/photometry.md]
code: [shaders/cloud_v2_sunlut.comp, shaders/include/cloud_lightning.glsl, shaders/include/common.glsl, shaders/sat_sky.frag, shaders/sky_ap.comp, shaders/include/sky_atmos.glsl, shaders/include/darksky.glsl, src/simulations/SatelliteSim.cpp, tools/harness/sensor_scene_gate.py, docs/subsystems/sky-bodies.md]
---
## Now
The rendered twilight is checked against measured twilight: the zenith of a moonless dark site (Mauna Kea, photo
mode's sensor, `sensorscene render bg=0`, + the natural 22.0) reads 13.19 / 16.60 / 19.60 / 21.52 mag/arcsec^2 at Sun
-6 / -9 / -12 / -15 against Patat, Ugolnikov & Postylyakov (2006, A&A 455, 385) 13.30 / 17.00 / 19.73 / 21.62 (his V
less Paranal's night, + 22.0); at -18 the twilight is 2 % of the natural sky. Four parts make it so: the sensor takes
the air x 1/4 into u (the phase functions have a mean of 1, so the air is 4 pi L / E_sun); the multiple-scattering
table Psi is baked per texel by a workgroup (32 azimuths x 64 elevations x 40 steps, exact Earth-shadow shares),
stored as ln Psi with 24 of its 32 Sun-angle columns on mu -0.4 .. 0.2 and interpolated in the log; Rayleigh
scattering above 12 km takes `atmRayScatK(h)` (the exponential air's excess over the US Standard Atmosphere 1976);
and the sky loop keeps a fixed step length (the last step the remainder) with its two Sun-transmittance forms
cross-faded, so no rings of constant elevation. The stars' sky model (darkSkyTwilightMag / starSkyLum) is a 9-knot
table fitted to the render: Mag0 7.1, EndDeg 24, Aniso 1.1, horizon term 1.7 (settings keys
`dark_sky_twilight_zenith_mag0`, `dark_sky_twilight_table_deg`, `dark_sky_twilight_aniso_zenith`). The naked-eye
limit takes the lower of Schaefer's (1990) rod and cone thresholds: 3.5 / 4.1 / 5.3 at Sun -6 / -9 / -12 (observers:
~2.9 / 4.4 / 4.9, Belokrylov et al. 2011). `sensor_scene_gate.py` has PASS/FAIL rows for all of it.

## History
Before: the sensor's twilight zenith was 2.3-3.3 mag too bright (11.0 / 14.7 / 16.5 / 18.5) and showed contour
rings in a stretched frame; the stars' ramp was 1.3-3.5 mag too dark (16.8 / 19.2 / 21.1 / 21.9), so the zenith
limit at Sun -12 was 7.0 (the Milky Way out at the end of nautical twilight). A GPU-only NaN in the new bake (a
lit-part sliver whose middle fell underground) was found and fixed on the way.
