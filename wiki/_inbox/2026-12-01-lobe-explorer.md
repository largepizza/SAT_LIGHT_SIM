---
pages: [simulation/photometry.md, modding/satellite-models.md]
code: [src/simulations/SatLobeMap.cpp, src/simulations/SatelliteSimLobeExplorer.cpp, src/simulations/SatPhotometry.cpp, tools/make_demo_models.py]
---
## Now
The lobe explorer (Info window ACTIONS "Lobes"; harness `lobex`) shows the selected model satellite's brightness map
beside its lobe list. The map gives the satellite's standard magnitude (1000 km) toward every direction around it,
in its body frame (equirectangular, 1 degree cells, -Z at the top, +X in the centre), for its Sun, earthshine and
pose at that moment. The observer is a dot on it, since the map does not depend on where they stand. Colour by lobe
(each lobe's share tints the cell, brightness shades it, lines where the brightest lobe changes) or by magnitude
(heat scale, fixed -4 to 12 or auto). Overlays: 30-degree grid, Sun, each lit lobe's mirror direction, the observer,
the Earth's disc. The list names each lobe (material, components, which way it faces) with its share of the
observer's light. Sun and earthshine toggle separately. The map at the observer's direction equals the selection
panel's magnitude (same code: `satPhotGeometry` + the per-lobe functions; measured difference ~1e-15 mag).
"Demo: boxes with wings" (`demo_box_wings`, Demonstrators roster) is its teaching
case: a box's six face lobes plus two Sun-tracking wings that are two lobes (cells, backs). The window can turn on part
occlusion for itself (the readouts exact, the map's grid 1 degree for simple models and coarser for a station) and
colour what it removes; it stipples the night side of the Earth's disc and draws the observer's path over the pass.
Its 3D view (the Info window's render) colours each pixel by the lobe its surface belongs to.

## History
Built 2026-12-01 to make the explainer videos' lobe maps readable and to check model hunches in the sim. The first
finding: on the Starlink V2 Mini with part occlusion off, the black bus face under the nadir mirror film supplies
91% of an observer's light, the film 6%: the buried face still counts as a lobe. With part occlusion on, the
same view goes from magnitude 6.57 to 9.22 (2026-12-01).
