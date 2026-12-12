---
pages: [development/tools.md, "new: rendering/deep-star-catalogue.md"]
code: [tools/make_deep_star_catalog.py, tools/photo/STAR_TILES_FORMAT.md, tools/photo/star_tiles.py, tools/photo/star_fill.py, tools/photo/gaia_tap.py, tools/photo/healpix.py, tools/photo/check_star_tiles.py]
---
## Now
The telescope / photo mode has a deep star catalogue, built by `tools/make_deep_star_catalog.py` into the
gitignored `build/star_cache/deep/` (nothing is shipped or read by the app yet). `star_tiles_g12.bin` (`SLST`,
50.8 MB) holds 3,088,011 stars: every Gaia DR3 source with G < 12, moved from epoch 2016.0 to J2000.0 by its proper
motion, with Johnson V and B-V derived from G and BP-RP by the Gaia DR3 relations (documentation Table 5.9), merged
with HYG at the bright end (HYG supplies a star to V 7.0, and wherever Gaia has no proper motion). The stars sit in
49,152 HEALPix nested level-6 tiles (0.84 deg^2), brightest first inside a tile, 16 bytes each: tile-relative
position in 1/65536 of the tile edge (0.052 arcsec worst, 0.021 rms), G, V, B-V and proper motion as scaled integers.
`star_counts.bin` (`SLSN`, 7.7 MB) holds the Gaia source count and BP-RP mean and scatter of every tile per half
magnitude from G 8 to 21 (all 1,811,709,771 DR3 sources, one aggregated scan); `tools/photo/star_fill.py` draws
exactly that many stars per tile and bin below the real tier, each a pure function of (seed, tile, bin, index), so the
same field always gets the same stars. `tools/photo/star_tiles.py` is the reference reader (`cone(ra, dec, radius,
limit)`, 2.5 ms for a 1-degree cone) the C++ reader is checked against; `tools/photo/STAR_TILES_FORMAT.md` is the
format. `tools/photo/check_star_tiles.py` runs the acceptance checks. Tiers at G 10 and 11 are 8.7 and 21.1 MB.

## History
HYG's right ascensions are wrong for fast stars: it moved the Hipparcos positions from 1991.25 to 2000.0 with pmra
as a coordinate rate, so RA is short by pmra x 8.75 yr x (1 / cos dec - 1) (15.7 arcsec for Epsilon Indi). The deep
builder corrects it; `tools/make_star_catalog.py` (the app's naked-eye catalogue) does not yet. Slicing the Gaia
download by magnitude was tried and dropped (over a minute per 30,000 rows); source_id (HEALPix) ranges scan at
0.8 M rows/s. The anonymous Gaia archive limits measured: 60 s per query, 50,000 rows.
