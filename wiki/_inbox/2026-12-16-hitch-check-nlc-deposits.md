---
pages: [development/profiling.md, rendering/noctilucent-clouds.md, development/harness.md]
code: [src/simulations/SatelliteSimNLC.cpp, src/simulations/SatelliteSimLaunches.cpp, src/simulations/SatelliteSim.cpp, tools/harness/hitch_check.py, tools/harness/hitch_thresholds.json, tools/harness/scripts/hitch_ladder.satcmd, docs/subsystems/perf.md]
---
## Now
The noctilucent clouds' map needs every launch of the last 9 days as a water deposit. A launch the launch cache
does not hold is built for its deposit and not kept. At 1x to 1 hour/s the few new ones of each simulated minute
are built in place (at most 4, about 0.15 ms each). After a jump in time and at rates above 1 hour/s they are built
on a worker thread, in parallel, and the map's build keeps its time and starts when they are in, a few frames
later. The deposits are a pure function of the launch, so the map is the same either way. While time runs at
1 year/s the map on screen is 97 to 116 days behind the clock (16 to 19 frames, about 0.4 s); it is the map of the
clock's own time again once the clock stops.

The first frame after the loading screen does no lazy loading of the places index (cities.tsv, the bottom bar's
nearest-place label) or of the tiled sky TAA's four bucket pipelines: both are made during the load. It takes about
55 ms on an RTX 3070 Ti, of which the first refraction table is 14 ms.

`tools/harness/hitch_check.py` measures the load on its own: the ladder's first step is the first 6 frames after
load (the CPU's first frame and, with two frames in flight, frame 3, which waits for the first frame's GPU work),
each judged against `first_frame_max_ms` (90 ms). The 1x rate is then measured and judged like every other rate
(p99 50 ms, max 75 ms). Frame profile scopes `places.load`, `skyTaa.tilePipelines` and `uploads.ring` exist.

The first launch of a newly built exe is not a timing run: with the graphics driver's cache cold the first frame's
uploads take 29 to 41 ms (under 10 ms warm) and the tile pipelines 49 ms (4 to 5 ms warm).

## History
QA wave 20261216, cluster d06. The check had failed since 2026-11-21. Before (photo_mode 634942fa, p99 / max ms):
A 1x (load) 54.6 / 164.7, A 1 year/s 176.9 / 176.9, C 1 year/s 1265 / 1265, D 1 year/s 169.9 / 270.2. After: A 1x
(load) 55.5 / 55.5 of 90, A 1 year/s 44.2 / 52.3, C 1 year/s 41.5 / 45.0; D 1 year/s still fails at 158.2 / 252.7.
The deposits' builds ran on the main thread since the clouds were added (2026-11-16): at 1 year/s every window is
new and each map build cost 135 to 180 ms of a frame; the map then ran 18 days (3 frames) behind the clock at that
rate. D 1 year/s is the Kessler mirror: its cost per record is
unchanged, and the cascade holds 2.06 million records at day 65 where the worlds of late November held 0.60
million (the row passed then). It is open; docs/subsystems/perf.md, "Hitch pass 5", has the numbers.
