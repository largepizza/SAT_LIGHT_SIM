---
pages: [sound]
code: [assets/sound/ambience/ambience.json, src/simulations/SatelliteSimAmbience.cpp, src/AmbientSynth.cpp, tools/make_ambience.py]
---
## Now
The ambience follows the place and the hour: 64 layers, gated by the biome map (shares of grassland, savanna, shrubland,
boreal, temperate and tropical forest and tundra in the ~60 km around), by latitude / longitude, the Sun's elevation, city
brightness and the distance to the drawn shoreline (`shore_m`: surf is full to 150 m inland and gone at 900 m). A slow
random field (`variety`, ~150 km, ~3 days) picks between recordings of the same thing. Samples are CC0 or public domain:
Freesound, the radio aporee maps on archive.org, the US National Park Service (CREDITS.txt).
In orbit the comms drone and the datacenter hum count only working satellites: they stop under the Sun's Fury's storm and
fade from 85% to 35% of their shell still working, or
from 30 to 150 pieces of debris within 300 km. Wreckage has its own voice (`debris_field`): a low beating drone with
rattles, one per tumbling piece, whose rate follows the debris within 300 km; in the Earth's shadow only the drone is left.

## History
Surf was gated by the ocean's share of a 3-km ring on a coarse mask and was heard kilometres inland. The shells' drones
knew launches and retirements but not kills, so they played on over a dead shell.
