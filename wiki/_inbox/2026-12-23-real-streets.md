---
pages: [rendering/cities.md, rendering/terrain.md, using/graphics-settings.md]
code: [src/simulations/SatelliteSimStreets.cpp, shaders/include/ground_streets.glsl, shaders/sat_sky.frag, shaders/city_sprites.comp, tools/night_light.py]
---
## Now
Cities stand on OpenStreetMap's streets, streamed as vector tiles from OpenFreeMap (zoom 14, 12, 10, 8 round the observer; no key; the credit
OpenFreeMap / OpenMapTiles / OpenStreetMap contributors, ODbL, is in Settings > Attributions). By night the light lies along the
real roads and stands in points on them, from 2 m to orbit; close up each lamp (one every 35 m) has a head and a pool on the ground. By day the
asphalt runs where the roads do. The night map still says how much light a city has, the streets say where in it: hills beside
a city stay dark (Albuquerque's Sandias, Tucson's Catalinas). A road is lit only near side streets or built-up land.
Settings > Terrain "Real streets, streamed" (`clouds.ground_streets`, on). Without a connection, in Planetarium and on cards with
fewer than 23 textures a stage the older layout of our own draws. Cost on an RTX 3070 Ti at 1600x900: up to 0.25 ms at night.

## History
Until 2026-12-22 the lights were the night map's 5-km texels with a street plan of our own drawn into them.
