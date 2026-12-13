---
pages: [using/features.md, using/controls.md]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, src/simulations/SatelliteSimPhotoDraw.cpp, src/simulations/SatelliteSimPhotoExport.cpp, data/instruments.json]
---
## Now
The Photo mode window pins Start / Stop, the progress line, the sub-exposure and (for a camera body) ISO at its top,
above the scrolling groups. A frame, a stack or an exposure building shows in its own movable, resizable panel with
the live sky around it (settings `photo.viewfinder_panel`, default true); "Full screen" shows it over the whole view.
"Back to the sky", the panel's X, the full-screen bar's button or Esc put the frame away without losing it ("Show the
frame" or the next Start brings it back); Esc does not quit the app while a frame is shown. Auto stretch
(`photo.stretch_auto`) is on by default. ISO (`photo.iso`, the landscape body's base ISO 100 = `base_iso` in
data/instruments.json, 50 to 25600) divides the camera's gain in e-/ADU by ISO / base: the ADC clips at fewer
electrons, and the read noise after the amplifier (all of it but an upstream 0.4 x the base value, in quadrature) falls with the gain (3.0 e- at ISO
100, 1.21 e- at 1600). It acts on the raw frame and stack, not on the Ideal image.

## History
From the user's first-impression report (2026-12-12): no obvious way out of a finished frame, the Start button
buried in the Exposure group, frames black under a fixed stretch carried over from another instrument, no ISO.
