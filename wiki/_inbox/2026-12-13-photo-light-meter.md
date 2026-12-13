---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoMeter.cpp, src/simulations/SatelliteSimPhotoMeter.h, docs/subsystems/photo-mode.md]
---
## Now
Photo mode has a light meter (`satphoto::meter()`, harness `sensor meter`). A reading is a scene render of the target's
field (8 frames, ~0.4-0.7 s) sampled into electrons per pixel per second with the exposure's own conversion, so the
meter agrees with the frame: +0.009 EV at a twilight city, +0.005 EV at a dark site, -0.018 EV in daylight. It meters
average, centre-weighted (0.75 middle half x half + 0.25 frame) or highlights (99th percentile of the brightest band),
and puts mid-grey at 10/78 = 12.8 % of the raw clip (ISO 12232 saturation speed, K = 12.5); highlights at 80 %.
The program line for a camera body: base ISO and a longer shutter up to 500 / focal mm (tripod, max 30 s) or 30 s
(tracked), then ISO in thirds to 6400, then a longer shutter to 30 / 300 s; an astronomy camera gets a sky-limited
sub (sky = 10 x read noise^2, highlights under 80 %). Stars, planets and satellites are not metered; the Milky Way's
integrated starlight is. Settings: `photo.metering`, `photo.ev_comp`, `photo.auto_exposure`.

## History
Asked for in issue_20261213_014255 ("exposure at day is extraordinarily bright"). In daylight the 14 mm f/1.8 lens
needs ~1/17,500 s at ISO 100, past the 1 ms shutter floor: 41 % of a sunlit cloud frame clips at 1 ms.
A reading costs a 100-160 ms frame (the scene render's drain + read-back), so it is on request, not continuous.
