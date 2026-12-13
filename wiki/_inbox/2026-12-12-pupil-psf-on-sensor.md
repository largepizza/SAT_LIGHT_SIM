---
pages: ["new: rendering/photo-mode.md", development/architecture.md]
code: [src/simulations/SatelliteSimPhotoPsf.cpp, shaders/include/sensor_psf.glsl, data/instruments.json, src/photo/Instrument.h, tools/harness/sensor_psf_gate.py]
---
## Now
Photo mode draws every point source and streak with the instrument's own point-spread function. Per instrument band
the app builds kernels from the pupil (`photo::buildPsf`: aperture, obstruction, spider vanes or struts, mask,
aberrations, iris blades, the band, seeing joined with the lens blur) on a worker thread, three samples per pixel, and
uploads them as float32 textures. A source is drawn in one of three tiers: the core kernel (every source; exact flux
at any sub-pixel position), the whole kernel out to 129 px in true fractions of the PSF (sources whose brightest wing
pixel passes 0.1 sigma of the frame's pixel noise), and beyond that an analytic halo plus spikes. A per-exposure
budget (6e8 pixel x tap evaluations) raises the wide tier's threshold when a frame has too many candidates.
`data/instruments.json` optics gain `vane_width_mm`, `vane_rotation_deg`, `struts`, `mask`, `aberrations`,
`iris_blades`, `iris_rotation_deg`; a `newt8` preset (8-inch f/5 Newtonian, 4 vanes) exists; Rubin has obstruction
0.612 and four 50 mm struts (the width is inferred). Harness: `sensor psf [model=pupil|gaussian] [defocus=]
[focus_um=] [mask=bahtinov|none] [vanes=] [blades=] [floor=] [budget=] [far=]`. Both accumulation paths (additive
blending and `sensor_accum.comp`) share one GLSL body, `shaders/include/sensor_psf.glsl`.

Measured (`sensor_psf_gate.py`, sct8, RTX 3070 Ti): image against the library's kernel 7e-6 % of peak; FWHM +0.9 %;
flux inside the wide box + the stated 0.60 % beyond it exact to 1e-5 %; centroids to 1e-11 px at a pixel centre and
corner; newt8's four spikes within 0.01 deg, Rubin's X within 0.08 deg. Kernel builds: 160-170 ms mono, 620 ms for
the three-band landscape lens.

## History
Replaces the phase-1 Gaussian (seeing + diffraction + lens blur in quadrature, integrated over the pixel by erf),
which stays selectable for A/B. A core-tier star carries its wings' light in its core (the library's contract: flux
conserved), so there is a photometric step at the tier threshold in a small aperture.
