# Satellite Light Statistics Profiling Panel (2026-12-07)

- Added a compact **Satellite Light Statistics** window (`winId = 15`, `SatelliteSimSatStats.cpp`), opened from a new Hubble-style satellite icon on the bottom-right HUD bar (`TimeSatStatsBtn`, `assets/icons/ui/pixel--satstats.png` generated via `tools/make_icons.py satstats`).
- Added a read-only GPU compute variant of `shaders/sat_orbit.comp` compiled with `-DSAT_STATS` (`sat_orbit_stats.comp.spv`), mirroring `SAT_CENSUS`. Uses a 5-slot buffer (`GpuSatStatsSlot`, 84,544 B/slot) indexed by `SatOrbitPC::padMask0` so slot 0 collects live telemetry (even while paused) and slots 1..4 run fast 4-sample-per-frame headless GPU time-window sweeps without touching live rendering buffers or `simTime`.
- Per-slot histograms (64 constellations × 5 elevation bands × 32 half-mag bins from `-3.5` to `+11.5`, for both **Physical V** and **Sky-Gated** brightness) plus summed linear flux (total and `mag ≥ 6` unresolved fog) and summed transverse angular speeds (`v_perp / range`) power instant CPU re-slicing for:
  - Per-constellation & per-category tables (visible, sunlit, peak/median/P90 mag, flux share, click-to-highlight, A/B **Pin Baseline** deltas).
  - Integrated diffuse sky brightening (NSB % over 22.0 mag/arcsec², Δmag/arcsec², μcd/m², unresolved fog share).
  - Survey/astrophotography expected trails per exposure and contamination probability across 4 presets (Rubin/LSST, Wide-field Astro, Deep-sky Scope, All-sky Camera).
  - Multi-series time curves (**Live tape**, **Night** sunset→sunrise, **24h**, **June vs December Solstices**) with Civil/Nautical/Astronomical twilight shading and optional Solar-Elevation X-axis.
  - Magnitude CDF/Histogram plot with threshold & IAU Mag 7 markers and 3-zone elevation breakdown (`0–20°`, `20–45°`, `45–90°`).
  - Self-describing CSV (`sat-light-sim-stats-curve/1`) and JSON (`sat-light-sim-stats/1`) exports to `user_data/exports/`.
- Added harness command `satstats` and `ui open satstats [tab=counts|time|dist]` (`SatelliteSimHarness.cpp`, `docs/HARNESS.md`).
