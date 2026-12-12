---
pages: ["new: simulation/photo-mode.md", development/harness.md, simulation/photometry.md]
code: [src/simulations/SatelliteSimPhotoScene.cpp, shaders/sat_sky.frag, tools/harness/sensor_scene_gate.py, docs/subsystems/photo-mode.md]
---
## Now
Photo mode has a second input beside the point sources: the extended scene (air, twilight, clouds, terrain, sea,
city lights, aurora, airglow, Moon-lit surfaces, Milky Way, zodiacal light, skyglow) rendered as linear radiance
into a float32 image at the sensor's pointing and field. The unit is u: 1 u = a white diffuser under the Sun above
the air = 1.075 mag/arcsec^2 in V = 4.0e4 cd/m^2; a 22.0 mag/arcsec^2 sky is 4.27e-9 u. It is a compile variant of
the sky shader (`sat_sky.frag -DSKY_SENSOR`) drawn with a physical gain set in place of the eye's look gains (the
eye's moonless zenith is 62,000 x the physical one), times a pre-gain so the half-float cloud targets can hold a
night sky. The sky's background (natural 22.0 + city dome + Moon + beams), the Milky Way and the zodiacal light
(Leinert et al. 1998 in S10 units, less the ecliptic pole's 77) are added as emission. The harness command is
`sensorscene` (`render`, `probe`, `dump`, `png`); `python tools/harness/sensor_scene_gate.py` checks the rendered
zenith against the stars' sky model in four cases at 0.2 mag. It is not yet part of `sensor expose`.

## History
Measured 2026-12-12 (RTX 3070 Ti, 1280 x 720): gate errors -0.021 (moonless dark site), -0.150 (full Moon; a thin
cloud left at coverage 0), -0.004 (Sun -12), +0.005 (Phoenix) mag. Moon-lit snow reads an albedo of 0.83 and a
Moon-lit cumulus top a reflectance of 0.82 under a Moon of 2.5e-6 Suns; a Kp 7 aurora 10 to 13 kR; the Milky Way's
centre 20.9 mag/arcsec^2; the zodiacal light 19.5 / 21.0 / 22.2 mag/arcsec^2 at 30 / 60 / 90 degrees from the Sun.
A render costs 16 to 18 ms per frame and settles in 8 frames (48 by default). Fields hold down to 0.01 degrees
numerically; the cloud march's per-pixel dither (16 % rms grain at 48 frames) is what limits a telescope field.
Known gaps: the drawn twilight is 10 to 30 x brighter than the real one, and clouds lit by deep twilight are
quantised by the half-float.
