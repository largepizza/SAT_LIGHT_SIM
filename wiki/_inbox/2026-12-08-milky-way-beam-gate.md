---
pages: [rendering/atmosphere-and-sky.md, development/harness.md]
code: [shaders/sat_sky.frag, src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimStars.cpp]
---
## Now
The Milky Way, the zodiacal light and the sea's Milky Way reflection take the Reflect-Orbital beams' sky glow as SKY
BRIGHTNESS, the same term the faint stars' naked-eye limit sums (`SatelliteSim::starSkyLum`; its GPU twin
`beamSkyRatio` in sat_sky.frag): the beam glow dome's sector hugging the low sky (0.25 / (el + 0.25))^2, or the
isotropic glow near a lit site (the brightest sector x 0.25 x exp(-d / 12 km), `beamSkyIsoRaw`, carried in
`cloud.mwStar2.w`), as 4 x raw x an 18 mag/arcsec^2 sky, faded out over 10-25 km of eye height. It is added to the
background in linear light before `darkSkyVis` (as the Moon is) and to the contrast loss as the city glow is:
visibility x 1 / (1 + city ratio + beam ratio). With no beam lit the ratio is 0 and the sky is unchanged. Probes and
mirror reflections (SKY_ENV) keep no beam term. Harness: `stars skymag [az= el=]` (the stars' sky in one direction) and
`debugview mwskymag` (52: the Milky Way's background, decode the capture with the sRGB curve) agree within 0.02 mag.

## History
Until 2026-12-08 (issue_20261208_232622 "Milky way brightness gating") the beams dimmed the band by a separate linear
factor, 1 - 0.99 x a compressed R / (R + 1) dome with its own elevation shape (0.35 / (el + 0.35)) and its own
proximity term, while the stars' limit took the beams in the sky's brightness: at the report's Garissa view (1.75 km,
~22 km from a lit solar site, Sun -18.9) the stars' sky read 13.3-16.1 mag/arcsec^2 everywhere (naked-eye limit 2.3 at
the zenith) while the band's background read 21.9-22.0, and the band showed through the lit beam column.
