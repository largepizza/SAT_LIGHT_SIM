---
pages: [rendering/satellite-meshes.md]
code: [data/satellite_models, src/simulations/SatelliteSim.cpp, shaders/cloud_v2_march.comp]
---
## Now
The film's back is matte black (albedo 0.04, F0 0.04; an engineering estimate), a median 0.41 mag fainter from behind (max 0.86).
`photometry.reflect_matte_booms` (default off) paints every Reflect mirror's booms matte black (albedo 0.05, F0 0.04, roughness 0.40) instead of aluminium. The booms stand in the
open gaps between the quadrants and give 44 % of the light 26.5 deg off the beam. The wide 0.8 % scatter is an estimate; wrinkles would add a haze about 5 deg wide (one sigma), not modelled.
Halos and sundogs are computed per mirror, around the direction to the satellite. Snow halos, rainbows and the water-cloud corona use the site's mean beam direction.

## History
2026-12-29: before, all mirrors over a site shared one halo.
