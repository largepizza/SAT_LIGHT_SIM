---
pages: [constellations, satellite types, launches]
code: [data/constellations.json, data/launches.json, tools/make_starcloud_model.py, src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimLaunches.cpp]
---
## Now
**Starcloud** (FCC DA 26-1400, file SAT-LOA-20260202-00073): 88,000 satellites in five sun-synchronous rings of one plane each, 17,600 evenly spaced satellites a ring (one every ~2.5 km), at 620, 660, 710, 740 and 830 km, ascending node 06:00.
**The satellite**: a flat plate 6 x 220 m, 2,000 kg, 200 kW. Filed: the footprint, two 5 x 107 m arrays, edge-on to the flight direction. Estimated: the 6.0 x 2.7 x 0.5 m body, the 1 m radiator strips (optical solar reflectors) beside the arrays, the vertical span.
**From the ground**: at dusk (east) and before dawn (west) the rings are five unbroken arcs; single satellites reach magnitude 1.3 to 1.8 at 35 N in December (assumed solar-cell reflectance; nothing filed).
**Launches**: 50 to a Starship, two to a layer, 1,760 flights from mid-2028 to 2040-12-30 and 352 a year to replace five-year-old satellites. The wings run out 1.5 h (+-15%) after release.
**Settings files**: `ltan_h` works for sun-synchronous Shells entries (local time of the first plane's ascending node, default 18); a `pez` stack takes `per_tier` 2 with `offset_m`; a launch program with `manifest_last` takes the day's Starship slots left over by the others, so adding it moves no other launch.

## History
2026-12-31: added on the day of the FCC's authorisation. Sources and their status: the `sources` list of data/satellite_models/starcloud3.json.
