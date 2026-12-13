---
pages: [new: features/photo-mode.md]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, tools/harness/ui_lowres.py, tools/harness/scripts/photo_window.satcmd]
---
## Now
Photo mode has a camera bar: the HUD's black rounded panel, centred under the sensor's field frame on the eye view
while the photo window is open (docked at the bottom centre above the HUD's bottom bars when the rectangle is off
screen, partly off, wider than the view, or the frame is full screen; never over the photo window or the frame's
panel). It holds the shutter (camera icon; Stop while a run goes, with its progress), the exposure in seconds, the ISO
of a camera body or the gain of an astronomy camera, One / Sequence and a sequence's subs, the frame lock (pin icon)
and "Show the last frame" (eye icon). The photo window is the setup: a two-row top (instrument with Change, one status
line), then Instrument (one-line summary; Details folds the read-outs), Target and pointing, Capture (shutter clock, a
sequence's gap, total and running stack), Sky content, This frame (the five brightest nebulae, "+ N more"), Optics and
seeing, Sensor, View, Export ("Nothing is saved until you export or save the picture", Export FITS), Reset. A new
window opens Instrument and Capture only; the open sections persist in settings.json `photo.groups_open` (nine
booleans) and `photo.instrument_details`.

## History
2026-12-13 (issue_20261213_014255): the pinned top block (shutter, Stop, one / sequence, lock, a grid of exposure /
ISO / subs / gap, shutter clock, back to the sky, full screen) moved onto the bar and into the Capture section; "Back
to the sky" and "Full screen" left the window (the frame's panel has X and Full screen, Esc still works).
