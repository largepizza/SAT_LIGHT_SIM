---
pages: [using/browser.md]
code: [src/simulations/SatelliteSim.h, src/simulations/SatelliteSimHarness.cpp, src/simulations/SatelliteSimUI.cpp, web/MOBILE.md]
---
## Now
In the browser build the very large functions that seldom run (the harness's commands, the settings and the state as JSON) are cut into pieces and compiled for size.
A browser compiles a function again, optimised, after a few calls, and needs memory by its size for it; the largest such piece of work now takes about 23 MB.

## History
2026-12-28: until then the browser needed some 110 MB more for half a second about 16 s after the first picture (the autosave), and on a test page 199 MB for 1.4 s right at the picture
(PC Chrome as a phone; the page's peak in the first two seconds went from 1,022 to 805 MB).
