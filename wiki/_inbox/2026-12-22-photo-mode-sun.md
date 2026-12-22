---
pages: [rendering/photo-mode.md]
code: [shaders/sat_sky.frag, shaders/include/eclipse.glsl, shaders/comet_composite.frag, src/photo/Instrument.h, src/simulations/SatelliteSimPhotoMeter.cpp]
---
## Now
Photo mode photographs the Sun. A solar filter (none, ND 3.8, ND 5: 10^-3.8 or 10^-5 of all the light) fits every
instrument, is saved with the photo settings and written to the FITS header (`SOLARND`); with it on the meter exposes the
disc's centre (1/556 s at the 8-inch f/5 Newtonian through ND 5). A fifth tracking mode, Sun, holds the disc centred with
the ecliptic's north up. The disc carries the eye's sunspot groups with penumbral threads and granulation (1.4 arcsec
cells) where the telescope resolves them.

In a total solar eclipse the corona is drawn in radiance: electrons on Baumbach's profile with the simulation's streamers
and CMEs, dust as the inner end of the zodiacal light; 1.3e-6 of the disc's centre at 1.1 solar radii. The sky of totality
is ~11.5 mag/arcsec^2 beside the Sun. No rule switches the corona on: the sky's light decides. The Moon's limb hides disc,
corona and comet alike.

## History
Photo mode's Sun was a plain limb-darkened disc, unrefracted; the shadow's sky was the eye's, 7.4 mag/arcsec^2.
