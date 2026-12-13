---
pages: [new: features/photo-mode.md]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, tools/harness/ui_lowres.py, tools/harness/scripts/photo_window.satcmd]
---
## Now
Photo mode has a camera bar: the HUD's black rounded panel, centred under the sensor's field frame on the eye view
while the photo window is open (docked at the bottom centre above the HUD's bottom bars when the rectangle is off
screen, partly off, wider than the view, or the frame is full screen; never over the photo window or the frame's
panel; in two rows when one row does not fit the screen, or beside the window when the window reaches down to it).
It holds the shutter (camera icon; Stop while a run goes, with its progress, "Metering the light..." while an auto
shot meters), the exposure time (the shutter speeds 1/32000 s ... 30 s and on in thirds of a stop, typed as "1/4000"
or seconds), a camera lens's stop (f/1.8 ... f/16 in thirds, typed as "8" or "f/8"; no cell for a telescope), the
ISO of a camera body or the gain of an astronomy camera, One / Sequence and a sequence's subs, the frame lock (pin
icon), the light meter (an EV scale -3 ... +3 with a marker where the current settings land, an arrow past the ends,
"no reading" until clicked, "stale" when the camera has turned more than max(2 deg, a quarter of the field) or the
sim clock has moved 2 min from the reading; a click meters, nothing else does; its tooltip gives the recommended
shutter, stop and ISO and what limited them), "A" (auto exposure: the shutter meters, applies the recommendation,
then shoots; on for a new settings file) and "Show the last frame" (eye icon). The photo window is the setup: a
two-row top (instrument with Change, one status line), then Instrument (one-line summary; Details folds the
read-outs), Target and pointing, Capture (shutter clock, metering mode average / centre / highlights, exposure
compensation in thirds of a stop, a sequence's gap, total and running stack), Sky content, This frame (the five
brightest nebulae, "+ N more"), Optics and seeing, Sensor, View, Export ("Nothing is saved until you export or save
the picture", Export FITS), Reset. A new window opens Instrument and Capture only; the open sections persist in
settings.json `photo.groups_open` (nine booleans) and `photo.instrument_details`; the meter's choices in
`photo.metering`, `photo.ev_comp`, `photo.auto_exposure`, the stop in `photo.f_number`.

## History
2026-12-13 (issue_20261213_014255): the pinned top block (shutter, Stop, one / sequence, lock, a grid of exposure /
ISO / subs / gap, shutter clock, back to the sky, full screen) moved onto the bar and into the Capture section; "Back
to the sky" and "Full screen" left the window (the frame's panel has X and Full screen, Esc still works). The same
day the bar gained the meter, the stop and auto exposure, and the exposure cell went from 0.1 s steps to shutter
speeds.
