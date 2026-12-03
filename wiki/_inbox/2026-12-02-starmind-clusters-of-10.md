---
pages: [simulation/orbits.md, simulation/launches.md, modding/constellations.md]
code: [data/constellations.json, data/launches.json, src/simulations/SatelliteSim.cpp]
---
## Now
Starmind flies in formation clusters of 10 (`cluster_size` 10 in both Starmind entries), each a passive
Clohessy-Wiltshire ring of radius 0.35 km (neighbours 216 m apart). `per_plane` counts satellites, not clusters:
a plane of n satellites flies ceil(n / cluster_size) clusters. The filed Table 1 maxima (1,198,120) are scaled to
the 1,000,000 cap and rounded to whole clusters: SSO 4,180 / 4,650 / 4,820 per plane, 30 deg 280 / 280 / 270,
996,780 satellites in 99,678 clusters. One Starship carries one cluster (`payload` 10): ten stowed AI1s fill
21.63 m of the 22.04 m bay. Source for the cluster size: SpaceX's Michael Nicolls, "10-ish satellites connected
with 10 terabits or so of bandwidth" (Teslarati 2026-10-06, Spaceflight Now 2026-11-26); no spacing is published.

## History
Until 2026-12-02 clusters were rings of 8 (the user's reading of SpaceX's visualization), 988,672 satellites in
123,584 clusters, 8 a ship.
