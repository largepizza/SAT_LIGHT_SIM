---
pages: [simulation/kessler.md, history/known-issues.md]
code: [src/simulations/SatelliteSimKessler.cpp, tools/make_kessler_prebake.py]
---
## Now
- Kessler: dead cluster members follow a closed-form drift (semi-major-axis error 3 m, drag with a tumbling factor 0.75-1.25, J2 node), within 10 % of a numerical integration to 60 days. The flat 60 % neighbour loss is gone; a breakup's fragments are flown against the mates of both clusters. Operators close a damaged cluster's ranks once, and spread a cluster to twice its radius once each member can expect 1 fragment hit a year along its plane, 3 to 30 days after the reason (limit and times are assumptions). Harness: `kessler crossings`, `kessler state` -> `clusters`.
- wiki/simulation/kessler.md, the paragraph with the dates (about lines 690-697): first collision 2041-05-29 03:01:15, 75 s after the arrival; a tenth destroyed on day 76.9 (2041-08-14 00:08:35), half on day 124.9 (2041-10-01 00:04:32); 58 % on day 139, 63 % on day 163, 66 % on day 1100. Pack suns_fury_0ffa6f34664e54f3.pak, 43.3 MB, 1,100 days, 30.1 M engine events, 18.7 min to bake.
- wiki/history/known-issues.md (about line 302): the entry that the 10 % / 50 % dates are not measured again is settled.

## History
2026-12-30: clusters stayed rigid until hit, and a hit disabled a flat 60 % of the neighbours; the old dates were 2041-07-10 and 2041-08-17.
