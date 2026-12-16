# Deep star catalogue

A photo-mode exposure reaches far below the naked-eye sky. This page covers what it draws there: the Gaia star tiles
(3.09 million real stars to G 12), the statistical faint-star fill that continues them to G 21, the combined field
query that serves both, and the deep-sky objects (globular and open clusters, galaxies, planetary nebulae) drawn as
physical emission. It also covers the right-ascension correction that makes the naked-eye catalogue agree with the
tiles. Emission nebulae are on [Nebula layers](nebula-layers.md); how a source becomes electrons, and how all the
light of an exposure adds up, is on [Photo mode: the physical model](../simulation/photo-mode.md); the splats and
image layers that carry it to the sensor are on [Photo mode rendering](photo-mode.md).

## What an exposure draws

The eye view's star field is the HYG catalogue: 61,816 stars to V 8.5
([Stars](../simulation/sun-moon-planets.md#stars)). A telescope sensor goes ten or more magnitudes deeper, so photo
mode has its own sky, drawn by one source provider (`PhotoState::SkySource` in
`src/simulations/SatelliteSimPhotoSky.cpp`):

| Content | Source | Range |
|---|---|---|
| Real stars | `assets/stars/deep/star_tiles_g12.bin` | every Gaia DR3 source with G < 12, with the HYG stars at the bright end |
| Fill stars | `assets/stars/deep/star_counts.bin` | G 12 to G 21, drawn from Gaia's own counts per patch of sky |
| Deep-sky objects | `data/dso_catalog.json` | 3,358 objects: clusters as stars plus a smooth remainder, galaxies and planetary nebulae as smooth images |

**Who owns which star.** The tile file holds every star of the HYG catalogue's range (HYG rows to V 7, Gaia rows
below), so while the tiles are open they are the only source of stars and the eye view's HYG provider draws nothing
(`PhotoState::deepOwnsStars`). The tiles hold G < 12 and the fill G >= 12. A deep-sky object's generated stars
brighter than the tier's limit are not drawn, because the catalogue has them. No magnitude range is drawn twice.

Both star files and the object catalogue ship with the app and are read from disk; nothing is downloaded at run
time. They are opened by the first exposure that wants stars (`Sky::load()`), never at start-up: the tiles' two
tables (1.3 MB), the fill's counts and colours (7.3 MB) plus its corner table (2.25 MB), and the object catalogue,
about 100 ms in all. Tile records are read from the file per query. A missing file is named in `sensor state` ->
`sky.note` and that part is skipped: without the tiles the stars are the HYG catalogue of the eye view, without the
counts they stop at G 12.

## The star tiles

`tools/make_deep_star_catalog.py` builds `star_tiles_g<limit>.bin` (magic `SLST`) into the gitignored
`build/star_cache/deep/`; the G < 12 tier is copied to `assets/stars/deep/` and committed. The full format is
`tools/photo/STAR_TILES_FORMAT.md`.

**Source.** Gaia DR3 `gaia_source_lite` from the ESA archive's TAP service, queried anonymously (60 s and 50,000
rows per query). Every query is a `source_id` range, which is a HEALPix pixel and scans at about 0.8 million rows
per second; slicing by magnitude is more than ten times slower. The first build downloads 235 MB of CSV in about
9 minutes; after that a build takes about 10 s.

**What a star goes through.**

1. *Epoch.* Gaia's positions are moved from epoch 2016.0 to J2000.0 with Gaia's proper motion, on the sphere, with
   no radial velocity. A source without a proper motion stays put and is flagged.
2. *Photometry.* Johnson V and B-V come from G and BP-RP by the Gaia DR3 relations (documentation section 5.5.1,
   Table 5.9), with B-V clamped at 1.70 because the B-V of M stars saturates and the polynomial does not. Against
   HYG the derived V has a median offset of +0.006 mag and a robust scatter of 0.019 mag.
3. *Hand-over.* HYG stars are matched to Gaia at both epochs: at J2000.0 with Gaia's motion and at 2016.0 with
   Hipparcos's. The second match is what finds the brightest stars, for which Gaia often has no proper motion or a
   wrong one. HYG supplies a star when its V is 7.0 or brighter, or when its Gaia source has no proper motion;
   otherwise Gaia supplies it. A Hipparcos star that Gaia does not have is kept from HYG. A matched pair is
   written once, and no star of either list is lost.
4. *Tiles.* HEALPix nested level 6: 49,152 equal-area tiles of 0.84 deg\(^2\), about 0.92 degrees across, bounding
   radius 0.9552 degrees. The tile index equals Gaia's `source_id >> 47`. Inside a tile the stars are sorted
   brightest first.

**The record** is 16 bytes:

| Bytes | Field | Encoding |
|---|---|---|
| 0-3 | `x`, `y` (u16) | position inside the tile in 1/65536 of the tile edge |
| 4-5 | `g` (u16) | Gaia G, 0.001 mag steps offset by -2, floored |
| 6-7 | `v` (u16) | Johnson V, same encoding |
| 8-9 | `bv` (i16) | Johnson B-V in 0.001 mag |
| 10-13 | `pmra`, `pmdec` (i16) | proper motion in 0.5 mas/yr (pmra includes cos dec) |
| 14-15 | `flags` (u16) | 1 from HYG, 2 colour outside the G-V relation's range, 4 B-V calibrated on M giants only, 8 no Gaia colour, 16 no Gaia proper motion, 32 a fill star (never stored) |

A 64-byte header is followed by two tables: `first[tile]`, the index of each tile's first record, and
`cum[tile][k]`, the number of the tile's stars brighter than G 6 + k. A query for stars brighter than a limit reads
only that prefix of each tile it touches.

**Precision.** One position step is about 0.05 arcsec. Over the whole file a decoded position is within
0.052 arcsec of the source position at worst and 0.021 arcsec rms: a quarter and a tenth of a 0.2 arcsec pixel.
The integers are exact until the reader converts them, in double. A float32 right ascension in radians already has
steps of 0.05 to 0.10 arcsec, and that error grows in every later float operation. Magnitudes are exact to
0.001 mag, proper motions to 0.25 mas/yr with a range of 16.4 arcsec/yr.

!!! warning "Invariant"
    G is floored when it is stored, so every stored G is below the file's `limitG` and the fill starts exactly at
    `limitG`. Rounding instead would put a star on both sides of the hand-over.

**Sizes.** The G < 12 tier holds 3,088,011 stars in 50.8 MB. Shallower tiers at G 11 and G 10 are 21.1 and 8.7 MB;
deeper ones would be about 120 MB (G 13), 271 MB (G 14) and 593 MB (G 15), which is why the real tier stops at 12
and the fill takes over.

## The faint-star fill

Below the real tier the stars are statistical: the right number, magnitudes and colours for each patch of sky, at
invented positions.

### The count table

`star_counts.bin` (magic `SLSN`, 7.67 MB) holds, for every tile, the Gaia DR3 source count in 26 half-magnitude
bins from G 8 to G 21, and each bin's mean BP-RP and its scatter. The counts come from one aggregated scan over
all 1,811,709,771 DR3 sources. They stop where Gaia stops: about G 20.5 at high latitude, brighter in crowded
fields, and the last bin is incomplete everywhere.

One correction is made: the builder takes the **globular clusters' own stars** out (`remove_globulars`), because
the deep-sky object model draws those. Per catalogue globular and bin a plane is fitted to log(count + 1) of the
tiles no globular touches, from the tidal radius to 3 degrees outside it. A plane follows the Milky Way's gradient
where a ring's median would not. A tile the tidal radius touches is set to the plane where it stands above it by
3 times the ring's scatter and 3 times Poisson, and by no more than twice the stars the object model itself has in
that tile at those magnitudes. That cap matters: without it 47 Tuc and NGC 362 would lose 2.3 million stars of the
Small Magellanic Cloud behind them. The result removes 1,181,738 sources from 85 tiles for 58 of the 155 clusters
(omega Cen 230,135; 47 Tuc 188,242; M13 45,638). The other 97 show no excess that passes the test, and their tiles
are Gaia's.

### A density without tile borders

Gaia's counts differ from one tile to the next by far more than Poisson where dust is patchy at the scale of a
degree: by 31 sigma (rms) in Carina, 27 at the North America nebula, and by a factor of 6 between two tiles on the
dark cloud L935, equally in every magnitude bin. A fill that is uniform inside each tile draws those steps as
diamonds and zigzags a degree across in every wide frame of the Milky Way. `StarFill` therefore draws from a
density that is continuous across every tile border and still integrates to each tile's count.

Per bin, in stars per tile, over the tile's own (u, v) in the unit square:

- A **node** at every tile corner: the mean count of the 3 or 4 tiles that meet there, capped at 1.8 times the
  smallest of them.
- Inside a tile, the **bilinear** interpolation of its four nodes, with mean \( g_m \).
- A **bump** or a **dip** that vanishes on the edges and restores the tile's own count n. With
  \( s = u(1-u)\,v(1-v) \):

\[
\rho(u,v) = \begin{cases}
\mathrm{bil}(u,v) + (n - g_m)\,36\,s & n \ge g_m \\[4pt]
\mathrm{bil}(u,v)\,\big(1 - k\,16\,s\big), \quad k = \min\!\big(2.25\,(g_m - n)/g_m,\ 1\big) & n < g_m
\end{cases}
\]

Both forms integrate to n and are never negative; the factor 1.8 is what keeps \( k \le 1 \). On an edge the
density is the line between that edge's two nodes, which the tile on the other side computes from the same
integers, so there is no step at any border, inside a HEALPix face or between faces. The tiles around a corner
come from HEALPix's own neighbour tables (`healpix::neighbour()`); at the 8 vertices where three faces meet there
are three.

### Drawing the stars

A fill star is a pure function of (seed, tile, bin, i) through a splitmix64 hash, so the same field always holds
the same stars, and overlapping fields agree star for star. For each (tile, bin), M = ceil(the density's largest
value) candidates are hashed. Candidate i gets a uniform position in the tile, and is a star when a sixth hash
times M falls under the density at that place. Its magnitude follows the counts' own slope inside the bin
(counts \( \propto 10^{aG} \), a from the neighbouring bins), its BP-RP is the bin's mean plus its scatter times a
normal deviate, and V and B-V follow by the same relations as the real tier. Fill stars have no proper motion.

The expected number of stars in a tile is Gaia's count; the number drawn scatters by less than Poisson. In the
median tile 13 % more candidates are hashed than stars drawn, 55 % at the 95th percentile, twice at most. A query
drops a candidate after two hashes when its 1/8-tile sub-cell cannot touch the query's bounding cone, before any
trigonometry.

!!! warning "Invariant"
    The C++ (`StarFill`, `StarTiles`) follows the Python references (`tools/photo/star_fill.py`,
    `star_tiles.py`, `healpix.py`) operation for operation: the same order of the HEALPix arithmetic, the density
    in double with `+ - * /` only in the reference's order, G compared as the stored integer for real stars and as
    float32 for fill stars. The two give the same stars to the last bit. Reordering that arithmetic breaks the
    star-for-star agreement that the gates rely on. `StarFill::mix(1)` = `0x5692161D100B05E5` is a quick check of
    a port.

**What is inside a tile is invented.** The table knows nothing below 0.9 degrees: a dark lane narrower than a tile
is a smooth dip of the right depth, and a tile much richer than its neighbours is a round bump.

The **border statistic** (`check_sky_libs.py --only borders`) measures the result. For every pair of edge-sharing
tiles in a 4.6-degree cone it counts the fill stars with 12 <= G < 17.5 in a strip 1.7 arcmin wide either side of
the shared edge and forms \( z = (N_a - N_b)/\sqrt{N_a + N_b} \); two draws of one density give an rms of 1.

| Field | Continuous fill | Uniform per tile |
|---|---|---|
| Carina | 1.06 | 5.79 |
| North America nebula | 0.96 | 4.91 |
| Veil | 1.04 | 2.08 |
| Rosette | 0.94 | 2.39 |
| Galactic pole | 1.08 | 1.01 |

## The combined field query

`src/photo/StarTiles.*` is the CPU side: no Vulkan, no dependency beyond the standard library, and every query is
`const` and thread-safe.

- `StarTiles::cone()` selects on the J2000 position, as the reference reader does, and returns positions at an
  epoch.
- `StarTiles::field()` takes a `SkyField` and selects on the position *at* the epoch, padding the tile search by
  10.5 arcsec/yr (the fastest star in the file moves 10.4).
- `StarFill::cone()` and `field()` return the fill between a bright and a faint limit; `density()` and `star()`
  expose the construction.
- `starsInField()` is what the provider calls: the real tier to its `limitG` and the fill from `limitG` down.

A `SkyField` is a rectangle on the tangent plane in the orientation of `photo::Wcs`: at roll 0 north is up and
west is to the right (the sky seen looking out), and the roll is the position angle of picture-up, north through
east.

Positions are asked for at the simulation's date as a Julian epoch, 2000 + t / (365.25 x 86400 s). The tile reader
moves each star by its proper motion in double: Barnard's Star lands within 0.06 px of the hand-computed place,
993 px from where its J2000 position would put it on the gate's sensor.

Timings (Release, one thread, `SkyTool time`):

| Query | Galactic pole | Galactic plane (l = 80) |
|---|---|---|
| 0.66 x 0.44 degree field to G 12 | 0.05 ms (12 stars) | 0.23 ms (46) |
| The same field to G 20.5 | 0.18 ms (12 real + 569 fill) | 1.26 ms (46 + 4,204) |
| 3.5 degree field to G 12 | 0.21 ms (260) | 0.69 ms (1,801) |

In a full exposure the query costs 0.27 to 0.29 microseconds per fill star: 648 ms for the 2.28 million stars of a
300 s wide-field frame on Carina.

## Stars in an exposure

### The limit

Each exposure has a limiting magnitude (`PhotoState::skyBegin()`). A source is skipped when its electrons over the
exposure are under `limitFraction` (0.1) of the 1-sigma noise inside its own footprint, where the footprint is
\( 4\pi(\sigma^2 + 1/12) \) pixels (the noise-equivalent area of a Gaussian on the pixel grid) and the noise per
pixel is (sky + dark) x t + read noise\(^2\). With three bands a star is kept when any band passes. A tenth of a
sigma is about four magnitudes below the 5-sigma detection limit. The background is the flat sky model at the boresight, or, when the
exposure renders the scene, the lowest tenth of the rendered sky over the field, so that no star the darkest part
of the frame would show is dropped.

The star list is cut at the brightest of three limits, reported in `sky.limit.cut_by`:

| `cut_by` | Meaning |
|---|---|
| `noise` | the 0.1-sigma rule above |
| `catalogue` | the fill ends at G 21 (the tiles at G 12 without it) |
| `count` | the list may hold `skyStarCap` stars (2,000,000); Gaia's own counts over the field's tiles say what a limit asks for, and the cut steps brighter by half magnitudes until it fits |

The tile query is in Gaia G, so the noise limit is turned into the G that holds every star above it in some band
whatever its colour, and each star is then tested on its own rate.

Every telescope preset runs out of catalogue before it runs out of sensitivity: the frame is complete to G 21
only. The two camera-lens presets are cut by the count instead, in rich fields.

| Preset, exposure | 0.1-sigma limit | Cut at | Stars drawn |
|---|---|---|---|
| `sct8` 60 s | V 24.3 | G 21 (catalogue) | 51 real + 143,552 fill |
| `research1m` 60 s | V 26.2 | G 21 (catalogue) | 52 + 147,415 |
| `rubin` window 30 s | r 28.1 | G 21 (catalogue) | 24 + 79,250 |
| `widefield` 300 s | G 22.7 | G 17.5 (count) | 8,897 + 1,932,479 |
| `landscape` 30 s, fixed | G 16.0 | G 12.5 (count) | 898,793 + 546,549 |

(Scutum, a 21.8 mag/arcsec\(^2\) sky, 2 arcsec seeing.)

What the cut and the limit leave undrawn is not lost. The same count table supplies the unresolved starlight as
diffuse light, with the same limit and cut applied per bin, and it is made continuous across tile borders by the
fill's own construction (`StarFill::smoothAt()`). Stars and glow therefore meet without a gap or a double count.
The light account is on [Photo mode: the physical model](../simulation/photo-mode.md).

### Drawn once

A source whose pixel at the exposure's start, middle and end agrees within 0.05 px is static on the sensor. In a
stepped exposure it is one splat carrying rate x exposure, queued with the first batch. Under equatorial tracking
that is every star; under alt-az the stars near the boresight; under a fixed mount the stars at the celestial pole.
A moving star of a stepped exposure is drawn by its whole path, cut into as few swept segments as are straight and
uniform. A live exposure accumulates per batch so that the viewfinder shows it building. `sensor sky once=0` and
`path=0` are the per-batch behaviours, kept for comparison: a 300 s wide-field frame takes 1.4 s drawn once
against 10.0 s per batch.

## Deep-sky objects

Deep-sky objects are stored as physical emission, never as pictures.

### The catalogue

`data/dso_catalog.json` (0.8 MB, one object per line) is generated by `tools/make_dso_catalog.py`: 2,321 galaxies
(to B 13.5), 486 open clusters, 155 globular clusters, 129 planetary nebulae and 267 nebulae. Nebula
entries carry a position and an extent only (`"layer": true`); their light is an [emission layer](nebula-layers.md).

Flux is in units of a magnitude-0 source: an object of magnitude m has flux \(10^{-0.4m}\), and a reference image
holds flux per pixel, so it sums to that number.

!!! warning "Invariant"
    Every parametric profile integrates to the entry's V magnitude, and a cluster's star list obeys
    drawn + skipped + remainder = total exactly. The smooth remainder of a globular is the total minus the stars
    drawn, so stars plus remainder conserve V whatever the limit.

| Kind | Model |
|---|---|
| Globular cluster | the analytic King (1962) profile. The core radius and concentration are solved per cluster onto Harris's half-light radius and central V surface brightness, because Harris's own values are King (1966) parameters and are 0.45 mag off in the analytic profile for 47 Tuc. Flattened by the catalogue's ellipticity, major axis north |
| Galaxy | a Sersic bulge plus an exponential disc. The bulge fraction comes from the Hubble stage; the disc scale is solved so that the B surface brightness at the catalogue radius is 25 mag/arcsec\(^2\) (456 of the 2,321 have no root and use h = R25 / 3.2) |
| Open cluster | N stars with fluxes \( f_1\,i^{-p} \) summing to V, in a Plummer cloud of the catalogue's diameter |
| Planetary nebula | a projected thin shell (inner radius 0.6) or a filled disc |

A globular's fitted tidal radius is bounded by 3 times Harris's own. Where the total magnitude, the half-light
radius and the central brightness disagree (reddened or core-collapsed clusters), a two-parameter fit pays with
the tidal radius, which is the object's footprint everywhere. Nineteen clusters therefore keep the half-light
radius, take the capped tidal radius and give up the central brightness (`"fit": "rh+rt"`); the largest tidal
radius is 47 Tuc's 101 arcmin.

### Resolved clusters

`DsoCatalog::resolveGlobular()` turns a globular into stars brighter than a V limit through the luminosity
function in the catalogue's header (`gc_lf`). M13 to V 16 is 1,682 stars; to V 22, 126,712. `dsoOpenClusterStars()` returns an open cluster's list.

The star lists are the Python reference's own: numpy's `default_rng` (SeedSequence, PCG64, its uniform and Poisson
draws) is reproduced in `DsoModel.cpp`, so M13 at V 16 is the same 1,682 stars with offsets within
\(10^{-13}\) arcsec. The seed is the CRC-32 of the object's id.

In an exposure a globular is resolved to the exposure's limit, never past the star list's cut, and its smooth
image is scaled by remainder / total. Open clusters are their star list with the same two cuts.

**A cluster's light budget is the catalogue's V less its members in the real tier.** The real tier draws a
cluster's bright stars at their true places, so the model owes the rest. The members are the tier's stars within
min(tidal radius, 5 half-light radii) of a globular, or 0.9 of the diameter of an open cluster, that are no
brighter than a member can be, less the field's share measured in an annulus of 4.5 square degrees outside the
cluster. A globular's smooth remainder is total minus drawn stars minus members. Where no remainder is left to
take the difference (an open cluster has no smooth part; a globular resolved to its last star), the generated
stars are dimmed by (total - members) / drawn, never brightened. For M13, 22 tier stars inside 8.4 arcmin carry
5.77 % of V and the field's share is 0.57 %; the cluster as drawn is the catalogue's V to -0.0007 %.

### The smooth rasteriser

`dsoRasterizeSmooth()` adds an object's smooth component to a float image, top-down, in the sensor's own gnomonic
grid: tangent at the boresight, the roll as the position angle of image-up, pixels weighted by their true solid
angle (cos\(^3\) of the field angle). `DsoRaster::boresightX` / `boresightY` give the boresight's pixel, which lies
outside the picture for a window off the optical axis.

- **Subdivision.** Each pixel is subdivided 5 x 5 towards the object's centre until a cell is small against the
  profile there (0.15 of the minor-axis distance, bounded by the core radius, the Sersic scale or the disc scale
  length). The same flux lands at any plate scale: within 0.002 mag of V from 30 px to 0.002 px per object radius.
- **Stamp.** An object with 8 px of support or less (`kDsoStampSupportPx`) is integrated on rings about its own
  centre in its own tangent plane, 5 % apart and at most a quarter pixel, each sample shared by area among the
  pixels its small square covers. It costs 0.43 ms an object against 7.3 ms subdivided, with totals within 0.11 %.
- **Point.** An object under 0.01 px in radius goes in as a bilinear point.
- **Threads.** A pixel box of 65,536 pixels or more (`kDsoRasterThreadPixels`) is rasterised on the machine's
  cores, rows handed out eight at a time on at most 16 threads. Pixels are independent and each row keeps its own
  sum, added in row order, so the picture and the reported flux are the single-thread ones bit for bit. M31 at
  5.76 arcsec/px in a 2048 px frame takes 29 ms against 258 ms on one thread.
- Galaxies are cut at a circle of 1.5 times their 99.7 % radius; globulars and planetaries are drawn to their edge.

In an exposure the rasters become [image layers](photo-mode.md) in electrons per second:

- A field that is **static** on the sky (the target's corners within 0.05 px over the exposure) gets one raster
  over the objects' union box, one layer, added once times the exposure.
- A **moving** field (a fixed mount, alt-az rotation) rasters each object once, packs the boxes into atlas layers
  as wide as the target, and per batch adds each box as stamps one pixel apart along the path of its centre, at
  most 256, each with its share of the batch's time. A trailed galaxy is smeared like the stars beside it. The
  atlas is remade when an object's centre is 64 px from where it was rastered or the field has turned so far that
  a point at an object's radius is 3 px off. Extinction is frozen at each raster.
- Smooth light whose electrons over the exposure are under 0.1 sigma of the noise of the pixels it covers
  (including its trail on a moving field) is not rastered at all.
- An object smaller than 1.5 sigma of the PSF is drawn as a point source.
- Each raster is convolved with the PSF's core kernel before it becomes a layer
  ([Telescope PSF](telescope-psf.md)).

Each object's colour turns V flux into the sensor's bands at its B-V (0.7 when the catalogue has none, 0.3 for an
open cluster), and extinction is taken at the object's centre. A planetary nebula that has an emission layer in
the field (M27, M97, the Helix) leaves its parametric model out, so the two are never summed.

## The naked-eye catalogue's right ascensions

HYG's right ascensions are wrong for fast stars away from the equator. HYG moves the Hipparcos positions from
epoch 1991.25 to 2000.0 by adding pmra x 8.75 yr to RA as if pmra were a coordinate rate, but Hipparcos's pmra is
\( \mu_\alpha \cos\delta \). The RA is short by

\[
\Delta\alpha = \mu_{\alpha*} \times 8.75\ \mathrm{yr} \times \left( \frac{1}{\cos\delta} - 1 \right)
\]

which is 15.67 arcsec for Epsilon Indi, 7.93 arcsec for 61 Cyg A and 16.52 arcsec for Alpha Cen B, the largest.
Both builders correct it (`hyg_ra_j2000()` in `tools/make_star_catalog.py`, `load_hyg()` in
`tools/make_deep_star_catalog.py`), so `assets/stars/star_catalog.bin` holds true J2000 positions and agrees with
the tiles. Against Gaia DR3 moved back to J2000, Epsilon Indi is 0.03 arcsec off and 61 Cyg A 0.04 arcsec. Of the
61,816 stars, 350 move by more than 1 arcsec. Only Hipparcos stars carry the error, and only RA values differ from
an uncorrected file: the count, order and record format are the same.

## Settings and harness

The Photo mode window's "Sky content" group holds the switches, read at the next exposure's start:

| UI label | `settings.json` key | Default |
|---|---|---|
| Stars | `photo.stars` | on |
| Deep stars (Gaia) | `photo.deep_stars` | on |
| Faint-star fill | `photo.faint_fill` | on |
| Galaxies and clusters | `photo.deep_sky_objects` | on |

"Stars" off leaves out every star, galaxy and cluster; the other three are indented under it.

| Harness command | Effect |
|---|---|
| `sensor sky [deep=0\|1] [fill=0\|1] [dso=0\|1]` | the three parts one by one (`sensor set stars=0` turns all of it off) |
| `sensor sky frac=<f> cap=<n>` | the limit fraction (0.1) and the star cap (2,000,000) |
| `sensor sky once=0\|1 path=0\|1` | static sources once per exposure; moving sources by their whole path |
| `sensor sky stars [file=]` | the list of stars the exposure drew |
| `sensor sky objects` | the deep-sky objects in the field with their flux budget (`members_flux`, `star_scale`, ...) |
| `sensor sky reload [dir=]` | open the star files again, from another folder if given |

`sensor state` -> `sky` reports where the stars come from (`stars_from`), the load time and `note`, the limit
(`mag_noise_limit`, `mag_5sigma`, `g_cut`, `cut_by`, `expected_stars`) and the exposure's counts and timings.

## Measured accuracy

`tools/harness/sensor_sky_gate.py` (one launch, about 60 s) measures the app's frames against values worked out by
the stand-alone libraries or by hand:

| Check | Measured | Limit |
|---|---|---|
| Stars drawn at the galactic pole, in the plane and at mid latitude against `SkyTool field` | 470, 3,603 and 1,160 stars, identical lists, positions within \(10^{-10}\) px | equal |
| Pairs within 2 arcsec | 0 / 44 / 1, the files' own | no more |
| Five isolated stars, V 10.4 to 11.2, aperture electrons against rate x time | -0.0008 to +0.0060 % | 2 % |
| Barnard's Star at the simulation's epoch: centroid and electrons | 0.061 px, -0.009 % | 1 px, 2 % |
| M13: the real tier's members the provider found against `star_tiles.py` | equal to 5 digits | 0.01 % of V |
| M13: object light plus the real-tier stars, less the field's share, against catalogue V | -0.0007 % | 0.5 % |
| M13 profile in six annuli to 10 arcmin against `dso_render.py` | -4.7 to +4.8 % | 10 % |
| M31 (wide field, 300 s) and M57 (`sct8`, 60 s) against catalogue magnitude | -0.14 % and +0.0008 % | 3 % |
| M57 under a fixed mount against equatorial | -0.0010 % | 0.1 % |
| Fill in M13's field with and without the cluster drawn | 1,255 stars both ways | equal |

The libraries against their Python references (`tools/photo/check_sky_libs.py`): the tile reader and the fill
return the reference's stars exactly over 24 cones and 7 fill fields (including a four-tile corner, a border
between faces, a three-face vertex and the north pole); the deep-sky models agree within 0.003 mag of the
catalogue for the smooth gate objects, with an image RMS difference of \(3\times10^{-8}\) to
\(4\times10^{-5}\) of the peak.

Real plus fill stars agree with direct Gaia cone counts within 10 % per half magnitude in three test fields (up to
7 % high in a patchy galactic-plane field), measured with a per-tile uniform fill.

## Cost and memory

| What | Time |
|---|---|
| First exposure of a session: opening the files | 95 to 104 ms (74 ms of it the object catalogue's JSON) |
| `sct8` 60 s, 143,000 stars | 225 ms for the whole exposure |
| `widefield` 300 s on Carina, 2.28 million stars | 1.86 s (query 648 ms, emit 224 ms) |
| M13 on `research1m`, 84,834 object stars | 672 ms (raster 384 ms) |
| M31 on `widefield`, 300 s | 1.68 s (raster 433 ms) |
| `landscape` 30 s fixed, 758 objects (396 stamped) | 1.47 s (raster 512 ms) |

Between exposures the tile tables hold 1.3 MB and the fill tables 9.6 MB. An exposure's star list is 64 bytes a
source (10 MB for the `sct8` frame, 136 MB at the 2,000,000 cap) and is freed when the next exposure starts. The
raster's CPU buffers are freed after each raster.

## Known limits

- The catalogue ends at G 21. For the 1 m and Rubin presets the 5-sigma limit itself passes G 21; the stars beyond
  it exist only as diffuse light.
- Nothing below a tile (0.9 degrees) is known to the fill: no dark lanes, no star clouds, no open-cluster
  over-densities other than the catalogue's own objects.
- Fill stars and deep-sky objects do not move with epoch.
- Extinction is one value per deep-sky object, and frozen per raster on a moving field.
- A moving field's stamps translate only; rotation inside a batch is not drawn.
- The smooth light gets the PSF's core kernel only, not its wide wings or spikes.

## Data sources

| Data | Source | Licence |
|---|---|---|
| Star tiles and counts | Gaia Data Release 3 (Gaia Collaboration, Vallenari et al. 2023), table `gaia_source_lite`, ESA Gaia Archive | CC BY-SA 3.0 IGO, (c) ESA/Gaia/DPAC |
| Bright end of the tiles; the naked-eye catalogue | HYG database v4.1, Astronomy Nexus (David Nash): Hipparcos, the Yale Bright Star Catalogue and Gliese | CC BY-SA 4.0 |
| Photometric relations | Gaia DR3 documentation 5.5.1; Riello et al. 2021, A&A 649, A3 | |
| Tiling | HEALPix (Gorski et al. 2005, ApJ 622, 759), reimplemented from the published scheme; no HEALPix library code ships | |
| Deep-sky positions, sizes, magnitudes | OpenNGC, Mattia Verga | CC BY-SA 4.0 |
| Globular-cluster parameters | Harris, W.E. 1996, AJ 112, 1487 (2010 edition) | free of charge; name the source, charge no fee |
| Open-cluster distances, ages, member counts | Dias et al. 2002, A&A 389, 871 (B/ocl v3.5, through VizieR) | VizieR terms |

Gaia's acknowledgement: "This work has made use of data from the European Space Agency (ESA) mission Gaia
(https://www.cosmos.esa.int/gaia), processed by the Gaia Data Processing and Analysis Consortium (DPAC,
https://www.cosmos.esa.int/web/gaia/dpac/consortium). Funding for the DPAC has been provided by national
institutions, in particular the institutions participating in the Gaia Multilateral Agreement."

Both star licences are share-alike. The shipped tile and count files are derived databases and are distributed
under the same terms with both attributions; `THIRD_PARTY_NOTICES.txt` carries the full text.

## Tools and gates

| Tool | What it does |
|---|---|
| `tools/make_deep_star_catalog.py` | builds the tiles (`--limit`), the count table (`--counts`, `--keep-globulars`) or a test region (`--region`) |
| `tools/photo/star_tiles.py`, `star_fill.py`, `healpix.py` | the Python reference readers (`cone(ra, dec, radius, limit)`) |
| `tools/photo/gaia_tap.py` | the Gaia archive download |
| `tools/photo/check_star_tiles.py` | the catalogue's acceptance checks: totals against the archive, named stars, cone against brute force, photometry against HYG, quantisation, fill determinism |
| `tools/make_dso_catalog.py`, `tools/photo/dso_render.py`, `dso_check.py` | the object catalogue's builder, reference renderer and gate |
| `SkyTool` (`cmake --build build --config Release --target SkyTool`) | the C++ libraries without the app: `selftest <deep-dir> [dso_catalog.json]`, `time`, `cone`, `fill`, `field`, `dso-render`, `dso-stars`, `dso-list`, `mix1` |
| `tools/photo/check_sky_libs.py --deep <deep-dir>` | `SkyTool` against the Python references (`--only tiles,fill,borders,dso`) |
| `tools/harness/sensor_sky_gate.py` | the app's frames against `SkyTool` and hand values |

## Where in the code

| File | What |
|---|---|
| `src/photo/StarTiles.h`, `StarTiles.cpp` | `StarTiles` (`cone()`, `field()`), `StarFill` (`density()`, `star()`, `smoothAt()`), `starsInField()`, `healpix::`, `gaiaToJohnson()`, `propagateStar()` |
| `src/photo/DsoModel.h`, `DsoModel.cpp` | `DsoCatalog`, `resolveGlobular()`, `dsoOpenClusterStars()`, `dsoSurfaceBrightness()`, `dsoRasterizeSmooth()` |
| `src/simulations/SatelliteSimPhotoSky.cpp` | `Sky::load()`, `skyBegin()` (limit, cut, star list, cluster budget), `Sky::rasterSmooth()`, `SkySource`, `harnessSky()` |
| `src/simulations/SatelliteSimPhotoStarlight.cpp` | the unresolved starlight from the count table |
| `tools/photo/STAR_TILES_FORMAT.md` | the two file formats and the fill's specification |
| `tools/make_star_catalog.py` | the naked-eye catalogue, `hyg_ra_j2000()` |
| `assets/stars/deep/`, `data/dso_catalog.json` | the shipped data |
