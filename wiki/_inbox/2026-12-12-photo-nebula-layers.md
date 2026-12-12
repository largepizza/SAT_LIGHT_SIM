---
pages: ["new: photo/nebulae.md", "new: photo/filters.md"]
code: [src/photo/NebulaLayers.cpp, src/photo/Instrument.cpp, src/simulations/SatelliteSimPhotoNebula.cpp, tools/harness/sensor_nebula_gate.py]
---
## Now
Photo-mode exposures hold the 28 calibrated emission-nebula layers of `assets/dso/nebulae` (H-alpha, [OIII] 5007,
[SII] in Rayleighs; 22 northern objects at 6-8 arcsec, 6 southern ones in H-alpha at 48 arcsec). A layer is decoded
the first time an exposure's field holds it, resampled onto the sensor's own pixel grid (box-averaged when the
sensor's pixels are larger, bilinear when smaller), its field's diffuse background subtracted and its edge feathered
over 5 % of its side; where two layers overlap the finer one lies on top. Each line becomes electrons as
`R x 0.018704 photons/s/m^2/arcsec^2 x pixel area x collecting area x throughput x QE x the band's response at the
line's wavelength`: a colour camera records H-alpha in red (response 0.82) and [OIII] in green and blue (0.81 /
0.51); a V-filtered mono telescope sees mostly [OIII] (0.48) and 3 % of H-alpha. Mono instruments take another
filter (`sensor set filter=`): B V R I L g r, or 7 nm narrowband `ha` / `oiii` / `sii`, under which stars and the sky
keep only 7 nm of their continuum and the line passes. M27, M97 and the Helix are drawn from their layers and their
parametric models are left out. Switch: `sensor set nebulae=0|1` (on by default); read-out: `sensor nebula`,
`sensor state` -> `nebulae` (layers in the field, their caveats, the lines whose cores are lower limits).

## History
Before 2026-12-12 the layers shipped but nothing loaded them. The band response curves are assumed shapes (Bessell
1990 for the Johnson-Cousins filters, a representative Sony colour filter array for colour sensors): the band table
carries only an effective wavelength and a width. M42's inner 3 arcmin, the [OIII] / [SII] scale and flat-topped
cores are limits of the data, reported in the state and not corrected.
