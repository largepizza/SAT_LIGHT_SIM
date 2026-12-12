---
pages: [accuracy/benchmarks.md, development/tools.md, development/harness.md]
code: [src/simulations/SatTrace.cpp, src/simulations/SatPhotometry.cpp, src/simulations/SatelliteSim.cpp, tools/sat_model_tool/main.cpp, src/simulations/SatelliteSimHarness.cpp]
---
## Now
The magnitude trace (Trace window, CSV export) evaluates 400 evenly spaced rows over the pass and, for a
ground-site mirror (Reflect Orbital), extra rows around every turn between targets that brings the mirror's
reflected Sun near the observer (`refineSatTraceTurns`): each lock window's turn is scanned at 0.25 deg of
reflected ray per step, the closest approach found by golden section, and within 4 deg 39 rows are added (dense
across the Sun's 0.53 deg image). The plot's x axis is by time. A Reflect retrace costs ~5 ms (was ~4); other
types are unchanged. The CSV's `# ground_target:` line carries the target's demand weight as an optional 5th
number (format stays `sat-light-sim-trace/1`). `SatModelTool --sweep-trace <csv> [--sweep-step 0.01]
[--sweep-above -5]` re-evaluates a trace every step and fails when its peak is > 0.3 mag fainter than the sweep's.
The harness command `trace [refine=0|1] [at=] [sweep=] [step=] [above=] [export=1 [tag=]]` reports a trace's
numbers.

## History
issue_20261211_182627: a Reflect mirror turning from Cestas Solar Park to Francisco Pizarro Solar Plant swept its
Sun image over an observer in Cantabria: mag -13.99 for 0.58 s brighter than -5 (0.27 s brighter than -13). The
grid (a row every 1.77 s) stepped over it: PASS peak 2.44, the curve at the instant 2.47, NOW -13.99. After:
PASS peak -13.99, curve at the instant -13.99.
