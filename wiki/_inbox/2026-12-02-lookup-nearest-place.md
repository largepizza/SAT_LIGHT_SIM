---
pages: [using/features.md, development/ui.md, development/tools.md, modding/reflector-targets.md]
code: [src/simulations/SatelliteSimPlaces.cpp, src/simulations/SatelliteSimUI.cpp, tools/make_cities.py, data/cities.tsv]
---
## Now
The bottom-right bar has a Look up magnifier left of the latitude and, left of that, a nearest-place label. Typing a
city, reflector site or launch site name into the dark panel the magnifier opens and pressing Enter or its arrow
button moves the observer there (a click outside the panel or Tab cancels, so a stray click never teleports), 200 m above the ground (the CPU
DEM at once, re-based on the GPU's ground 4 frames later). Matching ignores case, Latin accents and punctuation;
whole name beats a name prefix beats a later word's prefix, and the bigger place wins a tie (a site counts as a city
of 1M); text after a comma
narrows by country, ISO code, region or region code ("Paris, Texas", "Portland, OR"). An unknown name turns the field
amber "Not found" for 3 s. The label names the nearest city / reflector site / launch site by great-circle distance
(a city's distance shortened by 10 m x sqrt(population), so the city you stand in beats its suburbs), with the
distance in the HUD's unit; it shows below 100 km MSL, within 500 km, not while following, and is the second thing the
compact (low-resolution) bar drops, after the FPS and version. Cities come from `data/cities.tsv`: GeoNames cities15000 (CC BY 4.0) filtered to places of
>= 20,000 people (25,680 rows, 1.1 MB), baked by `tools/make_cities.py`. Reflector sites are the loaded
`reflector_targets.json` names (a modded file's sites become searchable too); launch sites are `launches.json` "sites".
Harness: `ui click SBLookupBtn; ui type Lille; ui key enter`; `state` -> `observer.nearest_place`.

## History
Added 2026-12-02 (branch qa/20261202/lookup). Before it the bar had only typed coordinates; there was no city-name
data in the repository.
