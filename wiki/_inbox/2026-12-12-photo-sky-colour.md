---
pages: ["new: rendering/photo-mode.md", simulation/photometry.md]
code: [src/photo/SkySpectrum.cpp, src/simulations/SatelliteSimPhotoSources.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, shaders/sat_sky.frag, tools/harness/sky_spectra.py, tools/harness/sensor_gate.py]
---
## Now
Photo mode's sky background gives each term of the stars' sky model (natural sky, city skyglow, twilight, Moon,
Reflect-Orbital beams) its own spectrum and takes it into each band through the band's response curve, against the
band's zero-colour reference; the V levels are unchanged (V factor exactly 1). Natural sky: zodiacal light +
starlight (solar), airglow continuum and lines at Noll et al. 2012 Table 2 means ([OI] 557.7 190 R, Na D 43 R, [OI]
630/636 190 R, OH 3200 R, O2 864.5 320 R): B-V 0.79, V-R 0.80, V-I 1.83 (Patat 2003 Paranal 1.03/0.74/1.90, Benn &
Ellison 1998 La Palma 0.80/0.90/1.90). City: the eye view's per-region lamp mix (sodium / 4000 K / 5000 K LED /
metal halide) x 0.5 Rayleigh + 0.5 aerosol scattering. Twilight: Rayleigh x ozone Chappuis band; Moon and beams:
the Sun (Moon reddened) x the same scattering. Daylight-balanced colour lens R:G:B (G = 1): natural 1.35:1:0.80,
Phoenix skyglow (LED 0.78) 0.97:1:1.05, Sao Paulo (LED 0.48) 1.07:1:0.77. The limit and PSF noise floor use the
band's own sky rate. The scene render's background carries the same colours (CloudParams sensorSkyTint) and its u
converts to electrons in the Sun's colour. Colour frames' auto stretch keeps the sky's hue (daylight white balance,
black a common fraction of each band's sky).

## History
Until 2026-12-12 every sky term had a zero-colour (Vega) spectrum, so the sky was white in every sensor and its
auto stretch subtracted each band's sky to black, which hid any hue (user report: skyglow whiter than the eye view's
yellowish glow). The eye view's city dome is still one sodium orange everywhere; its ground lamps (and now the
sensor) are near-neutral in LED-lit cities.
