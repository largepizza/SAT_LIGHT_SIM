---
pages: ["new: rendering/photo-mode.md", "new: rendering/deep-star-catalogue.md", development/tools.md]
code: [src/photo/StarTiles.cpp, src/photo/StarTiles.h, src/photo/DsoModel.cpp, src/simulations/SatelliteSimPhotoSky.cpp, tools/photo/star_fill.py, tools/photo/healpix.py, tools/photo/STAR_TILES_FORMAT.md, tools/make_deep_star_catalog.py, tools/make_dso_catalog.py, tools/photo/check_sky_libs.py, tools/photo/dso_check.py, assets/stars/deep/star_counts.bin, data/dso_catalog.json, docs/subsystems/photo-mode.md]
---
## Now
The faint-star fill of photo-mode exposures (Gaia's counts per HEALPix level-6 tile and half magnitude, G 12 to 21)
draws from a density that is continuous across tile borders and integrates to each tile's count: a node at every
tile corner (the mean count of the 3 or 4 tiles that meet there, at most 1.8 x the smallest), bilinear between a
tile's four nodes, plus a bump or times a dip that vanishes on the edges and restores the tile's count. Stars are
candidates thinned against that density; a star is still a pure function of (seed, tile, bin, i), the C++
(`StarFill`) and the Python reference (`star_fill.py`) give the same stars bit for bit, and the expected number per
tile is Gaia's count. `star_counts.bin` (same format, 7.67 MB) has the globular clusters' own stars taken out by the
builder (1,181,738 sources in 85 tiles, 58 of 155 clusters), so the provider no longer thins the fill at a globular.
A cluster's light budget is the catalogue V less its members in the real G < 12 tier (measured in the tile file, the
field's share subtracted). A globular's fitted tidal radius in `data/dso_catalog.json` is bounded by 3 x Harris's
own (`"fit": "rh+rt"` for 19 clusters). The smooth raster of deep-sky objects uses the true tangent point for a
window off the optical axis, stamps objects of 8 px of support or less on rings about their own centre (0.43 ms
against 7.3 ms each, totals within 0.11 %), rasterises a pixel box of 65,536 pixels or more on the machine's cores
(rows in parallel, the same picture bit for bit: M31 in 2048 px 258 ms -> 29 ms), and skips an object whose smooth
light is under 0.1 sigma over its own footprint. Where a cluster has no smooth remainder left to take the members'
light (an open cluster, or a globular resolved to its last star), its generated stars are dimmed by
(total - members) / drawn: M13 on `research1m` 60 s, object light plus the real-tier stars drawn inside 8.4 arcmin
less the field's share, is the catalogue V to -0.0007 % (`sensor_sky_gate.py`, limit 0.5 %).

## History
Until 2026-12-12 the fill was uniform inside each tile with exactly Gaia's count, and wide exposures of the Milky
Way (Carina, North America, the Veil, the Rosette on `widefield` 300 s) showed diamond and zigzag patches a degree
across. The steps were Gaia's own: neighbouring tiles differ by 31 sigma of Poisson (rms) in Carina and 27 at the
North America nebula over G 12 to 17.5, by a factor 6 across the dark cloud L935, equally in every magnitude bin
(dust, not crowding incompleteness, and not the provider's limit or count cap, which act on the whole field).
Border statistic (`check_sky_libs.py --only borders`; z of the star counts in 1.7 arcmin strips either side of a
shared edge, 1 = Poisson): Carina 5.79 -> 1.06, North America 4.91 -> 0.96, Veil 2.08 -> 1.04, Rosette 2.39 -> 0.94,
galactic pole 1.01 -> 1.08. A first version of the globular removal fitted the excess alone and took 2.3 million
stars of the Small Magellanic Cloud out of the tiles of 47 Tuc and NGC 362; the removal is now capped at twice the
stars the object model itself has in a tile. M13 read +2.3 % with the real tier's stars counted, because the budget
subtracted the model's own generated bright stars instead of the real ones. Terzan 1's catalogue radius was 335
arcmin (the King fit paid for inconsistent Harris values with the tidal radius).
