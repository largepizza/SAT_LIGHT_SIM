---
pages: ["new: rendering/photo-mode.md", development/architecture.md]
code: [src/simulations/SatelliteSimPhotoPsf.cpp, src/simulations/SatelliteSimPhoto.cpp, src/simulations/SatelliteSimPhoto.h, src/simulations/SatelliteSimPhotoSky.cpp, tools/harness/sensor_psf_gate.py, tools/harness/sensor_sky_gate.py, tools/harness/sensor_gate.py]
---
## Now
Every point source of a photo-mode frame has the same encircled-energy curve and all of its electrons, whatever its
brightness. A faint (core-tier) source is drawn per source only inside a box of 1.75 FWHM (`sct8` 23 px, `newt8`
13 px), as the true kernel less a smooth wing; the smooth wing of all such sources is summed on a grid of 4-px cells
while they are queued and added once, when the exposure's last source is in, as one image layer (stamped directly for
up to 1024 occupied cells, else one FFT per band). A bright (wide-tier) source draws the true kernel out to 129 px
itself; its light beyond that box goes through the same layer, or through the far-wing tier when it shows above the
floor, whose own remainder past its reach is added on 16-px cells. A source is wide-tier when the brightest pixel the
core tier would leave to the smooth wing passes 0.1 sigma of the frame's pixel noise.
No source shows the edge of its stamp: a core-tier star just under the threshold differs from the whole kernel by at
most 0.023 sigma at the rim of its box (limit 0.1 sigma), at any stretch.

The tier test counts how many instances of a source pile onto one pixel from the time each instance covers. A sky
provider that draws a tracked star once for the whole exposure says so (`pushInst(..., dt)` = the exposure), and such
an instance is charged its per-batch share of the tier budget, so a deep tracked frame gives every star over the
threshold its wide kernel (an M27 field on `sct8`, 300 s: 2,771 wide, 19 with far wings, none demoted).

The model's encircled energy is exposed: `PsfModel::encircledEnergy(radiusPx, band, fracX, fracY)`, the harness
`sensor psf ee=3,5,10,24 [phase=fx,fy] [band=i]`, and `psf.bands[].ee` in `sensor state` and in every dump's sidecar
(r = 1 ... 256 px). `sct8` at 2 arcsec seeing: 0.416 / 0.722 / 0.939 / 0.982 of a star's light inside 3 / 5 / 10 /
24 px, 0.9933 inside 64 px. An aperture correction is 1 / that fraction.

Diffraction spikes and masks belong to the tube: `sensor point roll=` turns the sensor under them, so spike angles on
the sensor are the instrument's plus the roll (the same way the sky turns); a camera lens's iris turns with the body
and keeps its sunstar. On an alt-az mount spikes stay fixed on the sensor while the field rotates.

Smooth light (deep-sky rasters) is convolved with the PSF's core kernel before it becomes an image layer
(`PhotoState::psfConvolveImage`; `sensor psf smooth=0|1`, default on): sum 1, so an object's electrons are unchanged.

Measured (`sensor_psf_gate.py`, 10 s, V 4 to 21 one star at a time): the fraction inside r = 3 / 5 / 10 / 24 px
differs between tiers by at most 0.26 % on `sct8` and 0.44 % on `newt8` (limit 0.5 %); frame totals within 0.006 % /
0.07 % of the hand count (limit 0.1 %). Spikes at roll 30 and 90: within 0.04 deg (`newt8`) and 0.08 deg (`rubin`)
of vane angle + roll.

## History
Before, the core tier put all of a star's light inside the library's 90 % core box (15 px on `sct8`): a V 18 star
read +12 % in a 3-px aperture and +8.7 % in 5 px against a V 14 star, a step at the tier threshold in any calibration
plot; wide-tier stars lost the 0.6 % beyond the 129-px box. `sensor_sky_gate.py` therefore ran on the Gaussian PSF;
it now runs on the pupil PSF with its aperture rows multiplied by the model's encircled energy. Spikes did not respond
to roll. The sky provider did not pass the time its instances cover: a tracked 300 s frame judged every star 600
times too bright, the tier budget ran out, and 45,363 of 47,172 stars of an M27 field were drawn as bare 15-px core
stamps, cut at 2-7 % of their peak (white squares at a deep stretch). A 4-px wing grid needs the core box at 1.75 FWHM: with the 15-px box the cells moved 0.8 % of the light
across r = 10 px.
