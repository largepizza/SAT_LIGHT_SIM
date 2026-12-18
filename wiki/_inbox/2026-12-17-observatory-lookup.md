---
pages: [using/features.md, development/ui.md, modding/reflector-targets.md]
code: [src/simulations/SatelliteSimPlaces.cpp, data/observatories.json]
---
## Now
The bottom bar's Look up index holds a fourth kind of place, observatories, from `data/observatories.json`
(61 ground-based sites, optical and radio; each entry `name`, `lat`, `lon` in WGS84 degrees east-positive, `elev_m`
above sea level, and `aliases`: its telescopes, surveys and mountain). A name or an alias matches like a site name
(a site counts as 1M people in a tie); an alias hit toasts "Alias (Site)", e.g. "Subaru Telescope (Mauna Kea
Observatories)". The look-up stands the observer at max(rendered ground, `elev_m`) + 5 m (`kObservatoryAglM`), not
the 200 m over the ground other places use: the DEM sits hundreds of metres under a summit and the site's altitude
sets its sky. The nearest-place label names an observatory within its 2 km site credit, tooltip kind "observatory".
Search folding now reads the word "mt" as "mount" on both sides ("Mt. Lemmon" finds Mount Lemmon). The file is
moddable like launches.json and ships next to the exe.

## History
Asked for on 2026-12-17 after a report shot from Mount Lemmon near the Catalina Sky Survey telescope. Coordinates
were checked against Wikipedia's page coordinates; where Wikipedia points at a head office (SAAO: Cape Town), a town
(Lenghu) or a park (Greenwich), the file keeps the telescopes (Sutherland, Saishiteng, the Airy transit circle).
