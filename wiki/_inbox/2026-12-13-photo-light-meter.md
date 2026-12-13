---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoMeter.cpp, src/simulations/SatelliteSimPhotoMeter.h, src/photo/Instrument.cpp, data/instruments.json, docs/subsystems/photo-mode.md]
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

## Now (follow-up, same day): shutter and stop
Exposures run from 1/32000 s (all instruments; the sim clock's 2.4e-7 s resolution in 2041 is the only limit: the real
duration is reported, 0.000250101 s for 1/4000). Camera lenses have an iris: `f_number_max` in instruments.json
(landscape f/1.8-16, widefield f/2-22); `PhotoState::setFNumber` / `sensor set fnum=` / `photo.f_number` set the aperture to
focal / N, so area, diffraction, pupil PSF and APTDIA follow (f/1.8 -> f/5.6 sky patch: 9.62-9.72 x vs 9.68 expected;
diffraction FWHM growth 1.04-1.08 x lambda N). The meter's program line by day: wide open to 1/500 s, stop down to f/8
(diffraction still under the lens blur), shutter to 1/8000, stop to the smallest, shutter to 1/32000. Average mode keeps
at most 1 % of the frame clipped. Daylight cloud view with the Sun in the field: 1/1600 s f/8 ISO 100, 0.13 % clipped
(was 41 % at 1 ms f/1.8).
