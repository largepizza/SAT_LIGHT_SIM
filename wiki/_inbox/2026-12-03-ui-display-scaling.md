# UI follows Windows display scaling; Text scale to 4x; skyglow label

- Page: wiki/using/graphics-settings.md ("Text scale and Scale with window", the settings table row for
  `display.ui_scale`, range now 0.75 to 4).
- The interface is drawn at *Text scale* x the monitor's display scaling (Windows' 100/125/150/200%,
  read per frame from the window's monitor; 1 on macOS) x the window-height factor. The window-height factor now
  uses the logical height (pixels / display scaling): clamp(logical height / 1000, 0.7, 1). A 4K screen at 150%
  lays out like a 1440p screen at 100%, at 1.5x the pixels.
- *Text scale* range 0.75-4 (was 0.75-2).
- Settings → Photometry → Sky dimming: the slider is now "Skyglow (Light Pollution), x calibrated" (was
  "Skyglow (x calibrated)"), so the Settings search finds it under "light pollution". Key unchanged:
  `photometry.skyglow_gain`.
- Harness: `ui scale <x> [auto=] [dpi=<x>]` (dpi pins the factor, 0 follows the monitor); `state` ->
  `render.ui_dpi_scale`.
