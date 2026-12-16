---
pages: [simulation/kessler.md, simulation/attitude.md]
code: [src/simulations/SatModel.cpp, src/simulations/SatModel.h, src/simulations/SatPhotometry.h, shaders/sat_orbit.comp, src/simulations/SatelliteSimKessler.cpp, src/simulations/SatelliteSim.cpp]
---
## Now
A dead roster satellite keeps the pose its attitude law gave it at the whole second it is drawn dead from (the orbit
turned back to that second, joints included, so sun-tracking arrays freeze where they were) and that pose turns about
its tumble axis by rate x tau plus the absolute tumble phase at death eased in over 30 s (`deadTumbleAngle`, GPU
`DEAD_SPINUP_S`). After the spin-up the angle is the absolute tumble phase, the same whether the death was watched or
jumped over. CPU `evalGroupPoses` (AttGeometry::deadOp) and `sat_orbit.comp` agree, so the mesh, the point and the
occlusion job match.

Formation mates a breakup kills (Kessler `damageCluster`, at the event's time) are drawn dead from the whole second the
debris front reaches them, ceil(te + distance / 300 m/s), at most 10 s after the impact (`kesslerRosterHold`), and held
there until they have spun up. The followed and the selected satellite's "(dead)" follows the time (`refreshDeadLabels`).

## History
2026-12-15 (issue_20261215_200601): the root's frame was replaced by an unrelated tumble frame the instant the dead word
flipped, a 60-180 deg jump in one frame (the report: -13.4 to -20.2 mag); every formation mate died at the impact
instant, up to ~3 km away; and "(dead)" stayed on a label after a rewind past the death.
