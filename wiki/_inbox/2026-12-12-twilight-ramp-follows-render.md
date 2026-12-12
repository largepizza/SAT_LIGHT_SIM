---
pages: [rendering/atmosphere-and-sky.md, simulation/visibility.md]
code: [shaders/include/darksky.glsl, src/simulations/SatelliteSim.cpp]
---
## Now
The sky-brightness model that gates the stars, the Milky Way, the zodiacal light, the aurora and the comets takes
its twilight term from the sky the app draws. The zenith goes from `Mag0` (default 5.4 mag/arcsec^2, Sun on the
horizon; `photometry.dark_sky_twilight_mag0`) to the 26.0 floor over `EndDeg` (24 degrees;
`photometry.dark_sky_twilight_end_deg`) along a 9-knot table (`kTwilightShape`), plus an anisotropy of `Aniso`
(1.0 magnitude from the antisolar point to the Sun's, zero at the zenith; `photometry.dark_sky_twilight_aniso`)
and a low-sky brightening of 1.8 x (1 - sin el)^2 magnitudes; the two directional terms fade out over the last
quarter of the ramp. The model matches the drawn zenith within 0.01 mag at Sun -3, -6, -9, -12, -15 and -18. The
naked-eye limit at the zenith is -6.4 / -2.9 / 0.8 / 2.4 / 4.7 / 6.9 at those angles.

## History
Until 2026-12-12 the ramp was a straight line from 12 mag/arcsec^2 on the horizon to pristine at 18 degrees with
3 magnitudes of anisotropy: 7.1 / 6.0 / 4.6 / 4.8 / 3.2 / 1.1 magnitudes darker than the drawn sky (measured with
photo mode's radiance probe), limits 0.7 / 3.0 / 5.2 / 7.0 / 7.7 / 7.8, so faint stars and the Milky Way showed
through a bright dusk sky. The drawn twilight is itself about 10 to 30 x brighter than the real one (5.2 cd/m^2 at
the zenith at Sun -6 where about 0.4 is expected), so the new limits are fainter-star-poor against the real sky:
the renderer's twilight scatter is the next thing to fix, after which the table is refitted.
