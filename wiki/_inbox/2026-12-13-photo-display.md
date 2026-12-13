---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoExport.cpp, src/simulations/SatelliteSimPhotoExport.h, shaders/sensor_view.frag, src/simulations/SatelliteSimPhotoDraw.cpp, src/simulations/SatelliteSimPhotoWindow.cpp, tools/make_icons.py, docs/subsystems/photo-mode.md]
---
## Now
Photo mode shows a frame in one of three renderings (`photo.display`): **as shot** (camera), **auto**, **manual**.
As shot is the body's own JPEG: black = 0 e- above the pedestal, white = the raw clip level at the ISO in use
((min(2^bits - 1, pedestal + full well / gain) - pedestal) x gain - mean dark; 377k e- for the landscape body binned 2x2
at ISO 100), each band's white set by the daylight balance, the sRGB display transfer, no asinh: twice the exposure or
the ISO is twice the linear signal (measured 2.00 +- 0.5 %). It is the default for a camera body (an instrument with
`base_iso`); auto (the asinh stretch) stays the default for the astronomy cameras, with its white never above the clip
level so a clipped highlight is white. Manual levels live on one axis for all three: x = daylight-balanced electrons /
clip level, black and white on it, a midtone gamma on the encoded value. The histogram (256 bins on asinh(1000 x) /
asinh(1000)) is computed by the camera worker over every pixel; "Save PNG / JPG" writes the frame as shown at full
resolution to `exports/photo/<sim UTC>_<instrument>_<image>.png|jpg`. Harness: `sensor cam display | hist | save`.

## History
Until 2026-12-13 the frame was only ever auto-stretched: its brightness on screen did not follow the exposure, so a
0.1 s ISO 50 night frame showed mid-grey and a clipped twilight horizon grey (auto white ~4 x the clip level).
