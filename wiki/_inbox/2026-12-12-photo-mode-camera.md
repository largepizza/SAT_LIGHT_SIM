---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoExport.cpp, src/simulations/SatelliteSimPhotoExport.h, src/photo/SensorModel.cpp, src/photo/Stack.cpp, src/photo/FitsWriter.cpp, src/photo/Wcs.cpp, tools/harness/sensor_export_gate.py, docs/subsystems/photo-mode.md]
---
## Now
Photo mode has a camera. A finished exposure (noise-free photoelectrons) becomes a simulated raw frame on a worker
thread: shot, dark and read noise, full well, gain, bit depth and, for a colour sensor, an RGGB Bayer mosaic, from the
instrument's entry in `data/instruments.json`; the noise stream is (seed, index of the sub), so a sequence is
reproducible. A sequence is N sub-exposures a set gap apart under any tracking mode. Subs are calibrated (pedestal,
mean dark, bilinear demosaic), registered onto the first sub's sky grid from the known pointing (one homography covers
alt-az derotation and a fixed mount's sidereal shift; equatorial needs none), added to a running stack and combined at
the end by a kappa-sigma clip (kappa 3) or a plain mean. The clip's rejected-light map is the light the satellites
cost. The viewfinder can show the noise-free electrons, the last raw sub, the stack or the rejected-light map.
Export writes `<user data>/exports/photo/<sim UTC stamp>/`: 16-bit FITS subs (`BAYERPAT` for a mosaic), a 32-bit float
stack and rejected-light map, and `truth.json` (every satellite streak's endpoints in FITS pixels and RA/Dec,
magnitude, angular rate, electrons, roster id, constellation; every star). Headers carry a TAN WCS for mid-exposure,
`DATE-OBS` = UTC start on the sim's clock, and the usual instrument, site and sensor cards. There is no window yet: the
harness / console command is `sensor cam` (`on`, `seq n= gap=`, `view`, `export`, `stats`, `png`).

Measured by `tools/harness/sensor_export_gate.py` (astropy, 30 checks): star centroids against astropy's reading of the
WCS 0.012 px RMS on the 8-inch SCT (equatorial, and alt-az with roll), 0.18 px on the 14 mm lens's Bayer mosaic (155
catalogue stars, fixed mount); a raw patch's variance 2.4918 e-^2 against the model's 2.490; in a 20-sub stack crossed
by a V 1.1 satellite the clip leaves 1.2 sigma_frame where the plain mean keeps 79, and the rejected-light map holds
99.8% of the streak's electrons; the truth list's streak line is within 0.26 px of the streak. A 4096 x 4096 sub costs
the worker about 0.35 s and the frame thread one 100-120 ms readback; a 26-Mpx frame is simulated in 0.15 s and written
in 0.06 s.

## History
Until this change the frame-complete hook fired only when the harness waited for the exposure; `SatelliteSim::photoPoll`
now finishes any exposure. The paper orientation statement of the photo-mode spine (north up, east left at roll 0, FITS
pixel = (x + 0.5, height - y + 0.5)) was checked numerically here for the first time and holds. On the three presets
tested the ADC ceiling is reached before the full well, so a saturated pixel reads 2^bits - 1.
