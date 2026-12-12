---
pages: [rendering/stars.md, development/tools.md]
code: [tools/make_star_catalog.py, assets/stars/star_catalog.bin, src/photo/StarTiles.cpp, src/photo/DsoModel.cpp, tools/sky_tool/main.cpp, tools/photo/check_sky_libs.py]
---
## Now
`tools/make_star_catalog.py` corrects the right ascensions it takes from HYG: RA gains
pmra x 8.75 yr x (1 / cos dec - 1), so the positions in `assets/stars/star_catalog.bin` are true J2000 positions.
Against Gaia DR3 moved back to J2000, Epsilon Indi is 0.03 arcsec off and 61 Cyg A 0.04 arcsec. The file's star
count (61,816), order, size and record format are what they were; only RA values differ.

The photo mode's sky libraries are C++ (`src/photo/StarTiles.*`: the deep star tile reader, the faint-star fill and
the combined "all stars in this field to a limit" query; `src/photo/DsoModel.*`: the deep-sky catalogue, King /
Sersic + disc / shell profiles, resolved globular and open-cluster star lists, a flux-conserving smooth rasteriser).
`SkyTool selftest <deep-dir>` and `tools/photo/check_sky_libs.py --deep <deep-dir>` check them against the Python
references: the tile reader and the fill return the reference's stars exactly, the deep-sky models agree within
0.002 mag, and a 0.66 x 0.44 degree field to G 20.5 takes 0.25 ms at the galactic pole and 1.5 ms in the plane.

## History
HYG moved the Hipparcos positions from 1991.25 to 2000.0 with pmra as a coordinate rate, which left RA short for
fast stars away from the equator: 15.67 arcsec for Epsilon Indi, 7.93 arcsec for 61 Cyg A, 16.52 arcsec for Alpha
Cen B (the largest). 350 of the 61,816 stars were off by more than 1 arcsec. Found on 2026-12-12 while matching HYG
to Gaia for the deep star tiles.
