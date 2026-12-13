---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoStarlight.cpp, src/simulations/SatelliteSimPhotoSceneHook.cpp, src/simulations/SatelliteSimPhotoSky.cpp, src/simulations/SatelliteSimPhotoExport.cpp, tools/harness/sensor_light_gate.py, docs/subsystems/photo-mode.md]
---
## Now
A photo-mode exposure counts every star's light once. The diffuse Milky Way in an exposure (`sensor set scenemw=counts`,
the default) is Gaia's integrated starlight from `assets/stars/deep/star_counts.bin` (G 8 to 21 per HEALPix tile) LESS
the stars this exposure draws one by one (the same limit and cut the star list uses, per half-magnitude bin with the
fill's own slope inside the bin), plus the counts' tail past G 21 and the diffuse galactic light (0.20 x the
starlight, Leinert et al. 1998 as remembered), less the galactic poles' share of those two (3.7 S10, 26.4
mag/arcsec^2), which the natural sky constant (22.0 mag/arcsec^2, a sky measured between the stars of deep images)
already holds. It is smooth across tile borders and is added at the scene render's sky directions x extinction, behind
terrain and clouds; the eye's Milky Way panorama (a stretched photograph through a magnitude anchor, 22.5
mag/arcsec^2 at the galactic poles where Gaia's stars give 24.6) is left out of the render. `scenemw=panorama` keeps
the old way (stars counted twice) for an A/B.

With the scene on, the star list waits for the render: the skip rule then uses the lowest tenth of the background the
render holds over the field, and the reported 5-sigma limit its median (`sensor state` -> `sky.limit.sky_from`,
`mag_5sigma`, `mag_5sigma_model`). Exported FITS carry what light a frame holds and its background and limit:
`LIGHTVER`, `LSKYSRC`, `LSCENE`, `LMILKYWY`, `LDGLFRAC`, `LZODI`, `LOCCLUDE`, `LSTARS`, `LSTARCUT`, `LDSO`, `LNEBULA`,
`LHAUNDER`, `LPLANETS`, `LSATS`, `LTESTSRC`, `SKYFROM`, `SKYLEVn` (e-/px/s), `SKYFRAC`, `MAGLIMn`, `MAGLIMMn`.
`sensor star ... maglim=<offset>` puts a test star at the last exposure's reported limit + offset.
The reported 5-sigma limit uses the pupil PSF core's noise-equivalent area (`sky.limit.psf_noise_area_px`, 116.5 px on
`sct8` at 2 arcsec against the Gaussian's 78): test stars at the reported limit read a matched-filter S/N of 4.2 in the
exported FITS (3.5 before: the limit was 0.38 mag too faint; 0.18 mag remains, the dust layer and the sub-pixel phase).

Measured (2026-12-12, gate `tools/harness/sensor_light_gate.py`): total starlight G 8 up per field = 42.5 S10(V)/deg^2
(23.7 mag/arcsec^2) at the north galactic pole on `sct8`, 52 over the `landscape` field centred there, 506 S10 (21.0)
at l 67 b 0; drawn + diffuse against the table within 1 % except a 0.19 deg^2 field at b 30 (+9.8 %, the fill's one
Poisson draw); the diffuse share is 2 % (sct8, pole) to 39 % (landscape, plane, cut at G 13).

## History
Until 2026-12-12 the scene's Milky Way was the eye's panorama under stars drawn to G 21: every drawn star's light was
in the frame twice, and the galactic poles sat about 2 mag too bright. The limit and skip rule used the flat model sky
at the boresight whatever the scene added.
