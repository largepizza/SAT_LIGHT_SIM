---
pages: [rendering/terrain.md]
code: [src/simulations/SatelliteSimShoreMask.cpp, src/simulations/SatelliteSimTerrainStream.cpp, shaders/include/terrain_stream.glsl]
---
## Now
North of 59.5 N OpenStreetMap's water polygons decide what is sea (their zoom 12 for elevation zooms 13 and 12, zoom 10 for 11 and 10). Each elevation tile is corrected
on the CPU before use: sea below 0, land above, the cliff at the shore let down over about 400 m. The picture and the CPU's ground read the same tile. OSM's coastline is
the high-water line, so tidal flats are water. Setting `clouds.shore_mask`, default 1. Against an aerial photo at Nuuk, zoom 13: 2.4 % of the water drawn as land, 1.0 % of
the land as water. Ground more than about 400 m inland keeps its height over the ellipsoid, some tens of metres too high in Greenland and Iceland.

## History
2026-12-30: the fine elevation tiles there hold no sea; at Nuuk 28 % of the water was drawn as land, with a false tower of about 210 m.
