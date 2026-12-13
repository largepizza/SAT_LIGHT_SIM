---
pages: ["new: simulation/photo-mode.md", development/harness.md, simulation/photometry.md]
code: [src/simulations/SatelliteSimPhoto.cpp, src/photo/Instrument.h, data/instruments.json, shaders/sensor_splat.frag, shaders/sensor_accum.comp, shaders/sat_orbit.comp, tools/harness/sensor_gate.py, docs/subsystems/photo-mode.md]
---
## Now
Photo mode (phase 1) is a second, scene-referred output beside the eye view: a float32 target holding
photoelectrons per pixel per band, built by an exposure on an instrument from `data/instruments.json` (seven
presets: `landscape`, `widefield`, `smartscope`, `sct8`, `research1m`, `decam`, `rubin`; target capped at 4096 px,
window or binned). A point source of magnitude m gives `Z_b 10^(-0.4 m) A_eff tau QE_b` e-/s with the Bessell
(1979) zero points (V: 8.79e9 photons/s/m^2); a V = 10 star on the 8-inch SCT preset is 16498 e-/s and a
21.8 mag/arcsec^2 sky 0.0458 e-/px/s. Stars, planets and satellites are flux-conserving Gaussian splats swept
along each sub-step's segment (0.5 s by default), with positions from a gnomonic projection in double on the CPU
(satellites: both ends from the GPU orbit math, flux = the physical flare, never the eye's point-source path).
Tracking is fixed, alt-az (field rotates), equatorial or satellite-rate; an exposure is stepped (deterministic, sim
time does not move) or live. The only interface is the harness / console command `sensor` (`use`, `point`, `set`,
`star`, `expose`, `view`, `stretch`, `sats`, `stats`, `dump`, `png`); the view is a letterboxed linear + asinh
stretch. `python tools/harness/sensor_gate.py` is its gate.

## History
Measured 2026-12-12 (RTX 3070 Ti): star and sky electrons within 0.002 % of the hand formulas, a 10 s fixed trail
within 0.008 px of 15.041 arcsec/s x cos(dec), a satellite streak's electrons within 0.0004 % of flux x time and
its length within 0.32 px of rate x time. A 30 s exposure on the 8-inch SCT takes ~95 ms; a 14 mm full-frame exposure in
twilight with 27,844 satellite streaks 419 ms. The plan's from-memory instrument numbers were corrected against
the makers' pages: DECam is f/3.0 at the focal plane (11.77 m), Rubin's effective aperture is 6.49 m. A device without
float32 blending accumulates in a compute pass instead (`sensor_accum.comp`; forced with `sensor set accum=compute`,
it matches the blend path to 2.4e-6 per pixel and passes the same gate). No noise,
FITS, pupil PSF, terrain / clouds or Settings UI yet (later phases).
