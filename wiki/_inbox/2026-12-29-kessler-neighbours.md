---
pages: [simulation/kessler.md]
code: [src/simulations/SatelliteSimKessler.cpp]
---
## Now
The flat 60 % share of `World::damageCluster()` applies to the engine's own breakups only. A breakup the player causes flies its debris (1 cm and larger, NASA breakup model) against
every satellite within 100 km for 30 minutes (`World::blastChain`): expected hits N A / (4 pi r^2), large pieces singly. A hit tears off pieces of the struck part, disables the satellite
(array: half the time; radiator or body: always) and, on the body, bursts it one time in four, whose debris then flies on. The 1-cm lethal limit is the hypervelocity convention; at explosion
speeds such a fragment carries about 1 J, so the damage is generous. Each hit is announced in the toast, and the Kessler tab's "Latest breakups" counts the satellites hit.
A breakup made while the clock runs in reverse sets the clock forward at the same speed (a paused clock stays paused). Going back before a breakup undoes it.

## History
2026-12-29: before, neighbours in the formation were switched off with a fixed 60 % chance.
