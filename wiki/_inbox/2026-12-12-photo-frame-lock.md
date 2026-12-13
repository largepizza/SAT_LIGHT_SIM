---
pages: [using/features.md, using/controls.md]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, src/text/ui_text_en.inc]
---
## Now
Photo mode's camera follows the player's view: while the window is open and the frame is not locked, the
instrument points at the centre of the eye view every frame (in its tracking's frame: azimuth / altitude on a
tripod, RA / Dec on a tracking mount), so the field frame stays centred on what the player looks at. "Lock frame"
(beside One exposure / A sequence at the top of the window; settings `photo.frame_locked`, default false) holds the
pointing where it is, tripod or tracking as set, and the field frame then moves on screen as the view turns. A
running exposure or sequence holds the frame by itself ("Held for the run") and following resumes when it ends.
Typing a coordinate, following a satellite or Satellite tracking locks the frame; Reset unlocks it.
The window's top block now holds everything needed to take a picture: the shutter ("Take photo" / "Take
sequence", with a camera icon), Stop and the progress, One exposure / A sequence, the frame lock, a grid of the
exposure time and the camera's ISO (an astronomy camera shows its gain instead), for a sequence the number of
subs and the gap, the shutter's clock (At once / With the clock), and a sequence's total and live stack. There is
no separate Exposure group.

## History
issue_20261212_223639 (2026-12-12): the camera pointed where it was last set, so with the eye turned away the
field frame sat skewed off to the side; the Exposure group sat below Instrument and Pointing.
