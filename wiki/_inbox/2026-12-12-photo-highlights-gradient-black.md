---
pages: ["new: simulation/photo-mode.md"]
code: [shaders/sensor_view.frag, src/simulations/SatelliteSimPhotoExport.cpp, src/simulations/SatelliteSimPhoto.cpp, src/simulations/SatelliteSimPhoto.h, src/photo/SkySpectrum.cpp]
---
## Now
Photo mode's display (the frame window, `sensor cam png`) clips highlights the way a raw converter does: a colour pixel
whose largest band reaches the raw clip level ((min(2^bits - 1, pedestal + full well / gain) - pedestal) x gain - dark,
in calibrated electrons) shows neutral at the brightest band's white-balanced clip level, ramping in from 90 % of it.
The linear electrons and the FITS files are untouched. The auto stretch puts black at the frame's darkest percent
instead of its median when the background varies by more than 10 x its shot noise (twilight, a lit horizon, the
ground). Two display options, both off by default: `linked` (one asinh factor for the three bands, Lupton et al.
2004; settings `photo.stretch_linked`) and `neutral` (each band's black at its own background; `photo.stretch_neutral`).

## History
issue_20261212_193019: at ISO 800, Sun -5, 1 s, 12.0 M of 16.4 M samples clipped and the sky showed green (only the
green band clipped); the median black sent the upper twilight sky and its streaks to black, and a mostly clipped frame
had black = white. Measured sky chroma (max - min RGB, 0-255) on the twilight frame: per-band 37.9, linked 79.3,
neutral + linked 90.5; dark sky 1.98 / 2.03 / 2.85: linking keeps the daylight-balanced twilight colour that each
band's own curve compresses, so it is not the default. The frame holds 33,939 satellite streaks; the brightest
(V 0.2) is ~5 % of the sky per pixel, the eye's Starmind swarm 0.1-0.5 %, and the window's panel averages the
4096-px frame ~7x, so few show in a 1-s civil-twilight frame.
