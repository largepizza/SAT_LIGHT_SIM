# 2026-12-11 — Generalized Interactive Plotting & Standardized UI Readouts

## Summary
Modernized the UI plotting and tabular data readout layer across Trace, Satellite Light Statistics, Satellite Info, Kessler Tracker, Space Weather, Performance, Constellations roster, and Lobe Explorer.

## Key Changes
- **Vulkan UI Renderer (`src/UIRenderer.h/.cpp`, `shaders/ui.frag`, `src/UIPlot.h`):**
  - Added `ui.frag` mode 4 for subpixel-antialiased oriented capsule line segments with seamless arc-length periodic dashes.
  - Added `pushQuadGradV` vertical gradient fills and hardware scissor clipping inside `pushPlotCanvas` (`UIPlotCanvas`, magic `'PLT2'`).
  - Added tabular-digit font slot (`ui.tabularFontId() = 1`) sharing the existing SDF font atlas so live numbers, tables, and axis ticks align cleanly without horizontal jitter.
  - Added `UIInput` fields (`scrollX`, `shiftDown`, `ctrlDown`, `lmbDoubleClicked`), `UIRenderer::holdWheelScroll()`, and structured multi-line `UIRenderer::tooltipKV`.
- **Generalized Interactive Plot Widget (`src/simulations/UIPlotWidget.h/.cpp`):**
  - Shared `PlotViewState` + `buildPlotWidget` supporting cursor-centered wheel zoom, left-drag pan, right-drag/Shift-drag box-zoom, double-click reset, dynamic nice ticks, shaded bands, inline-labeled (and optionally draggable) reference lines, zero-lag crosshair readout card, clickable legend, and translucent top-right corner controls.
  - Generated 7 crisp 16 px icons via `tools/make_icons.py` (`zoom-in`, `zoom-out`, `reset-view`, `export`, `retrace`, `chevron-right`, `chevron-down`, indices 48..54) and added theme-aware palette tokens to `UIPalette.h` across all four themes.
- **Standardized Data Readout Kit (`src/simulations/UIKitTypes.h`, `src/simulations/SatelliteSimUIKit.cpp`):**
  - Added `uiMetricStrip`, `uiTabs`, `uiSegmented`, `uiTableHeader`/`uiTableRow`, `uiDataList`, and `uiGroup`.
  - Bumped `uiKitStr` ring buffer from 160 to 1024 slots to prevent mid-frame wrap-around on long multi-column tables.
  - Replaced button-style `uiStatTile` readouts, `" | "` pipe-delimited metadata strings, and redundant ALL-CAPS section headers across Trace, SatStats, Kessler Tracker, Satellite Info, Space Weather, Performance, and Lobe Explorer.
