---
pages: [simulation/orbits.md, modding/constellations.md]
code: [data/constellations.json]
---
## Now
The shipped Reflect Orbital roster entry is a `Shells` constellation laid out like Starmind's sun-synchronous
X-ring: one sun-synchronous group, 5 shells evenly spread over 490-510 km, 2 planes per shell (the 18:00 dusk and
06:00 dawn nodes, crossing at the equator), 500 mirrors per plane. That is 2,500 mirrors in each band, 5,000 in
all. Each plane's node is spread up to +-10 deg off its terminator node (`raan_spread_deg` 10, golden-ratio even, as
Starmind), and each mirror's altitude is offset by up to +-50 m (`cluster_alt_jitter_km` 0.05). The mirrors fly
singly (no clusters), evenly spaced around each plane.

## History
Until 2026-12-02 it was a dawn-dusk `Disk` (`align_terminator`): 5,000 mirrors in three rings 10 km apart around
500 km, all in the single dusk-node plane. The user asked for it to share Starmind's two-band X layout.
