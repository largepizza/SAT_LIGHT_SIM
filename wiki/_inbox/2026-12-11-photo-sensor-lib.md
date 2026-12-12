---
pages: [development/tools.md, "new: simulation/photo-mode.md"]
code: [src/photo/FitsWriter.h, src/photo/Wcs.h, src/photo/SensorModel.h, src/photo/Stack.h, tools/photo_tool/main.cpp, tools/photo/check_photo_tool.py]
---
## Now
`src/photo/` holds the CPU half of the telescope / photo mode, with no Vulkan in it: a FITS writer
(`FitsWriter`: 16-bit unsigned through BZERO 32768, signed 16-bit, 32-bit float; 2-D or 3 planes; rows written
bottom-up so the picture is the right way up; a JSON truth sidecar listing every satellite streak and drawn star
per frame), a gnomonic WCS in double with SIP polynomials (`Wcs`: boresight RA/Dec, roll = position angle of
image-up north through east, plate scale, flips; `LONPOLE = 180` is always written so a boresight on a pole reads
the same in astropy), the sensor (`SensorModel`: mean electrons to ADU with Poisson shot noise, read noise, full
well, gain, bias, bit depth, RGGB mosaic, a fixed hot-pixel map; each row has its own PRNG stream keyed by seed,
frame, plane and row, so a frame is the same for any thread count) and stacking (`Stack`: mean, kappa-sigma clip
with a median / MAD first pass, a live Welford stack that keeps four running images, and the rejected-light map =
the light the clip removed).

`PhotoTool` (`cmake --build build --config Release --target PhotoTool`) runs the library without the app:
`selftest` (61 checks), `demo <folder>` (49 files: test patterns, WCS cases, flat fields, 20 subs with a streak in
two of them, the stacks, `truth.json`), `bench`. `tools/photo/check_photo_tool.py` opens the demo files in astropy
(40 checks); it needs a venv with astropy and numpy (the lines are at the top of the script).

Measured 2026-12-11: `skyToPixel` agrees with astropy's WCS to 1.3e-9 px at 0.2 arcsec/px and 7e-12 px at
88 arcsec/px, poles and RA = 0 included; flat fields of 2.1 Mpx match variance = signal + dark x t + read^2 within
1.4 sigma of the sampling error at 2.5, 200 and 20,000 e-; in 20 subs with a 2000 e- streak in two, the plain mean
keeps 9.4 sigma of a sub's noise, the clip leaves 1.0 sigma, and the rejected-light map holds 99.2% of the streak's
flux. A 26 Mpx frame takes 1.0 s on one thread (0.12 s on 16).

## History
New on 2026-12-11 (photo mode workstream C). Nothing in the app calls it yet.
