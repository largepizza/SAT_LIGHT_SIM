---
pages: [using/features.md, using/controls.md, using/index.md, development/controls-and-settings.md, rendering/index.md, rendering/points-bloom-glare.md, "new: using/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, src/simulations/SatelliteSimPhoto.h, src/simulations/SatelliteSimUI.cpp, src/UIRenderer.h, docs/subsystems/photo-mode.md]
---
## Now
Photo mode has a window. The telescope button in the bottom-left panel's picture group (after Screenshot and HQ
photo) and the Photo Mode key (F by default, rebindable in Settings > Controls) open and close it; `ui open photo`
does the same for a script. Opened for the first time with nothing configured it chooses the Landscape instrument
(14 mm f/1.8, full frame) on a fixed tripod, pointed where the player is looking, the whole sensor binned to
3000 x 2000.

The window's groups, top to bottom: Instrument (the instruments of `data/instruments.json`, with aperture, focal
length, field of view, pixel scale, sensor and image size; "Centre crop" or "Whole sensor" when the sensor is larger
than 4096 px a side), Pointing and tracking (RA / Dec and azimuth / altitude, typed either way; roll; "Point where I
am looking"; "Follow selected satellite"; Tripod / Alt-az / Equatorial / Satellite tracking; the field frame), Exposure
(sub-exposure length; one exposure or a sequence with its number of subs and the gap between them; the shutter "At
once" or "With the clock"; Start, Stop and the progress "Sub k of n"), Sky content (stars, planets, satellites, sky
background, atmospheric extinction), Optics and seeing (seeing in arcseconds, focus offset in micrometres, a Bahtinov mask, the
resulting star image width), Sensor (shot noise, read noise, hot pixels, combine by mean / sigma clip / live, the
clip threshold, alignment on the sky or the sensor, "Combine again"), View (viewfinder on / off; the image shown:
Ideal, Raw, Stack, Rejected, Live; auto stretch or black / white levels in electrons; stretch strength) and Export
(one button: the stack, the rejected-light map, the last raw sub and the truth list as FITS / JSON under
`exports/photo/<UTC stamp>/` in the user data folder; "Save each sub as it is taken" writes every sub of a sequence).

While the viewfinder is not shown, the sensor's field is drawn on the sky as a thin rectangle with a cross at its
centre and a tick towards the top of the image. Stop ends the sub in progress and keeps what was collected. What
defines the frame (instrument, pointing, tracking, exposure) is locked while an exposure runs.

The window's choices persist in `settings.json` under `photo` (`instrument`, `mode`, `tracking`, `pointing`,
`exposure_s`, `sequence`, `subs`, `gap_s`, `live`, `live_stack`, `seeing_arcsec`, `focus_offset_um`, `mask`,
`shot_noise`, `read_noise`, `hot_pixels`, `combine`, `kappa`, `align`, `save_subs`, `view`, `viewfinder`,
`field_frame`, `stretch_auto`, `black`, `white`, `beta`, `stars`, `planets`, `satellites`, `sky`, `extinction`). The
block appears once the window has been opened and closed. Photo mode costs nothing until the window is opened.

Star trails are a photograph now: the Landscape instrument on Tripod tracking, exposed for a minute, trails the stars
and streaks the satellites in electrons. The eye view has no trail overlay.

## History
The eye view's "Star Trails" mode is removed (2026-12-12, the user's decision): the HUD toggle and its icon, the F
key's old action, Settings > Photometry > Star trails (decay time, composite gain), the settings keys
`display.trail_enabled`, `photometry.trail_decay_seconds`, `photometry.trail_composite_gain`, the shaders
`trail_fade.comp` and `trail_composite.vert/.frag`, the trail accumulator image and its passes. A settings file that
still has those keys loads without complaint (they are ignored), and a saved "Star Trails" key binding becomes the
Photo Mode binding. It was a display effect on tonemapped point sprites with an exponential decay, not an exposure:
no sensor, no noise, no units.
