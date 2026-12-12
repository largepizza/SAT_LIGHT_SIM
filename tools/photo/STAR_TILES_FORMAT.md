# Star tiles (`SLST`) and the faint-star count table (`SLSN`)

The deep star catalogue of the telescope / photo mode. Two files, both little-endian, both built by
`tools/make_deep_star_catalog.py` (the same text is that tool's docstring) and read by the reference
implementations `tools/photo/star_tiles.py` and `tools/photo/star_fill.py`. Neither file is committed: they are
generated into `build/star_cache/deep/`.

| File | Holds | Reader |
|---|---|---|
| `star_tiles_g<limit>.bin` | every real star with G < limit, in sky tiles, brightest first | `star_tiles.StarTiles.cone` |
| `star_counts.bin` | how many Gaia sources each tile has per half magnitude, G 8 to 21 | `star_fill.StarFill.cone` |

Magnitudes: **G** (Gaia) orders and limits everything; **V** and **B-V** (Johnson) are stored beside it for the
app's photometry. Positions are ICRS at epoch **J2000.0**.

## 1. Tiles: HEALPix, nested, level in the header

The sky is cut into `npix = 12 * nside^2` equal-area tiles, `nside = 2^level` (default level 6: 49,152 tiles of
0.839 deg^2, about 0.92 deg across). A tile's index is the HEALPix NESTED pixel number; Gaia's `source_id >> 47`
is the same number at level 6.

Everything goes through *face coordinates* `(face, fx, fy)`: `face` 0..11 is the base face, `fx`, `fy` in
[0, 1) the position inside it. The map to the sphere is equal-area and continuous.

**Tile index to face coordinates.** `face = tile / nside^2`; in the remainder `r = tile % nside^2` the even bits
are `ix` and the odd bits are `iy` (bit `2k` of `r` is bit `k` of `ix`; bit `2k+1` is bit `k` of `iy`). The
tile covers `fx` in `[ix, ix+1) / nside`, `fy` in `[iy, iy+1) / nside`; its centre is `(ix + 0.5) / nside`,
`(iy + 0.5) / nside`.

**Face coordinates to the sky** (do this in double):

```
jrll = {2,2,2,2, 3,3,3,3, 4,4,4,4}      jpll = {1,3,5,7, 0,2,4,6, 1,3,5,7}
jr = jrll[face] - fx - fy
if      jr < 1:  nr = jr;      cap = nr*nr/3;  z = 1 - cap;  s = sqrt(cap * (2 - cap))     // north cap
else if jr > 3:  nr = 4 - jr;  cap = nr*nr/3;  z = cap - 1;  s = sqrt(cap * (2 - cap))     // south cap
else:            nr = 1;       z = (2 - jr) * 2/3;           s = sqrt(1 - z*z)             // equatorial belt
t = jpll[face] * nr + fx - fy;   if t < 0: t += 8;   if t >= 8: t -= 8
ra  = (pi/4) * t / nr            (0 when nr is 0: the pole itself)
dec = atan2(z, s)                // z = sin(dec), s = cos(dec); s from `cap` keeps the precision at the poles
```

**The sky to face coordinates** (only a writer, or a reader that wants the tile of a point, needs this):

```
z = sin(dec);  tt = ra / (pi/2), in [0, 4)
if |z| <= 2/3:
    jp = 0.5 + tt - 0.75 z;   jm = 0.5 + tt + 0.75 z;   ifp = floor(jp);   ifm = floor(jm)
    face = (ifp == ifm) ? (ifp mod 4) + 4 : (ifp < ifm) ? (ifp mod 4) : (ifm mod 4) + 8
    fx = jm - ifm;   fy = 1 - (jp - ifp)
else:
    ntt = min(3, floor(tt));   tp = tt - ntt;   tmp = sqrt(6) * sin((90 deg - |dec|) / 2)   // = sqrt(3 (1 - |z|))
    jp = tp * tmp;   jm = (1 - tp) * tmp
    north: face = ntt,      fx = 1 - jm,  fy = 1 - jp
    south: face = ntt + 8,  fx = jp,      fy = jm
```

**Tiles a cone touches.** No tile reaches farther than `tileRadiusDeg` (header) from its own centre, so a tile
can hold a star of the cone only if `angle(tile centre, cone axis) <= cone radius + tileRadiusDeg`. Test all
`npix` centres (49,152 dot products), or descend from the 12 base faces testing each level with its own radius
and splitting the survivors into `4 * p + {0,1,2,3}`, which is what the reference does. Bounding radii in
degrees for levels 0..8 (measured, rounded up): 48.24, 27.62, 14.59, 7.481, 3.787, 1.905, 0.9552, 0.4783,
0.2394. The test admits a few tiles that only come close; the per-star distance test removes their stars.

## 2. `SLST` version 1: the star tiles

```
header, 64 bytes
   0  char  magic[4]        'SLST'
   4  u32   version         1
   8  u32   level           HEALPix level of the tiles
  12  u32   npix            12 * 4^level
  16  u32   stars           number of records
  20  u32   recordBytes     16
  24  u32   indexBins       K, entries per tile in the magnitude index
  28  f32   indexMag0       G of index edge 0                                    (6.0)
  32  f32   indexDmag       step between index edges                             (1.0)
  36  f32   limitG          every Gaia source with G < limitG is in the file     (12.0)
  40  f32   handoverV       HYG stars to this V replace their Gaia entries       (7.0)
  44  f32   epoch           epoch of the positions, Julian year                  (2000.0)
  48  f32   tileRadiusDeg   bounding radius of any tile about its centre
  52  f32   magOffset       -2.0
  56  f32   pmUnitMas       0.5
  60  u32   reserved        0
64                        u32 first[npix + 1]
64 + 4 (npix + 1)         u32 cum[npix][K]
64 + 4 (npix + 1 + npix K)   records, 16 bytes each
```

- `first[t]` is the record index of tile `t`'s first star; the tile holds `first[t+1] - first[t]` stars
  (`first[npix] = stars`). Tiles follow each other in index order.
- Inside a tile the records are sorted by increasing `g`: **brightest first**.
- `cum[t][k]` is the number of stars of tile `t` with `G < indexMag0 + k * indexDmag`: a prefix length. To take
  the stars brighter than a limit `L`, read the first `cum[t][k]` records with `k = ceil((L - indexMag0) /
  indexDmag)` (the whole tile if `k >= K`), then stop at the first record whose `g` is not below `L`. With the
  defaults K = 6: edges at G 6, 7, 8, 9, 10, 11.

Record, 16 bytes:

```
 0  u16  x       sub-tile position: fx = (ix + (x + 0.5) / 65536) / nside
 2  u16  y                          fy = (iy + (y + 0.5) / 65536) / nside
 4  u16  g       Gaia G:      mag = g * 0.001 + magOffset   (floored: always below limitG)
 6  u16  v       Johnson V:   mag = v * 0.001 + magOffset
 8  i16  bv      Johnson B-V: bv * 0.001
10  i16  pmra    proper motion in RA times cos(dec), pmUnitMas per count (mas / yr)
12  i16  pmdec   proper motion in Dec, same unit
14  u16  flags
```

Flags: 1 = position, V, B-V and proper motion come from HYG (G is its Gaia match's, or derived from V and B-V
when Gaia does not have the star); 2 = BP-RP outside
the validity range of the G-V relation, clamped; 4 = BP-RP > 1.75, where the relation behind B-V is calibrated on
M giants only; 8 = Gaia has no colour, BP-RP 0.85 assumed; 16 = Gaia has no proper motion, the position is the
2016.0 one; 32 = a filled star (returned by `star_fill`, never stored).

Which catalogue a star comes from (the hand-over): a HYG star is matched to its Gaia source at both epochs
(J2000.0 with Gaia's motion, 2016.0 with Hipparcos'). HYG supplies the star when its V is at or below
`handoverV`, or when its Gaia source has no proper motion; otherwise Gaia supplies it. A Hipparcos star Gaia
does not have is kept from HYG. A matched pair is therefore written once, and no star of either list is lost.

Precision. One step of `x` or `y` is `tile edge / 65536`: about 0.05 arcsec at level 6. Measured over the
3.09 million stars of the G < 12 file, a decoded position is within 0.052 arcsec of the source position at worst
and 0.021 arcsec rms (a quarter and a tenth of a 0.2 arcsec pixel). A float32 right ascension in radians has
steps of 0.05 arcsec below 229 deg and 0.10 arcsec above, and that error grows again in every later float
operation; the integers here are exact until the reader converts them, in double. A coarser level doubles the error per level; do not go below level 6 for 0.2 arcsec / px work
(level 7 halves it and quadruples the two tables).
Magnitudes are exact to 0.001 mag; proper motions to 0.25 mas / yr (10 mas after 40 years), range
+-16.4 arcsec / yr.

Another epoch: `u' = normalize(u + (p * pmra + q * pmdec) * dt)` with `u` the unit vector of (ra, dec),
`p = (-sin ra, cos ra, 0)`, `q = (-sin dec cos ra, -sin dec sin ra, cos dec)`, the motions in radians per year
and `dt = epoch - 2000.0`. The tiles are built on the J2000.0 positions, so a reader pads its cone by the motion
it cares about before the tile test (the fastest star in the file moves 10.4 arcsec / yr).

## 3. `SLSN` version 1: the count table

```
header, 32 bytes
   0  char  magic[4]   'SLSN'
   4  u32   version    1
   8  u32   level      HEALPix level, the same tiling as above (6)
  12  u32   npix
  16  u32   bins       26
  20  f32   mag0       G at the lower edge of bin 0 (8.0)
  24  f32   dmag       0.5
  28  u32   reserved
32                     u32 count[npix][bins]     Gaia DR3 sources with mag0 + b dmag <= G < mag0 + (b+1) dmag
32 + 4 npix bins       u8  colMean[npix][bins]   mean BP-RP of them  = value * 0.02 - 0.5
32 + 5 npix bins       u8  colSigma[npix][bins]  rms scatter of BP-RP = value * 0.01
```

The counts are the archive's own (`GROUP BY source_id >> 47, FLOOR(2 G)` over all 1.8 billion rows), so they
are per tile at Gaia's epoch-2016 positions and they stop where Gaia stops: about G 20.5 at high latitude,
brighter in crowded fields. The last bin (20.5 to 21) is incomplete everywhere.

One correction is made to them: the globular clusters' own stars are taken out (`remove_globulars` in the
builder; 1,181,738 sources in 85 tiles for 58 of the 155 catalogue clusters, 0.07 % of the table), because the
deep-sky object model draws those. Per cluster and bin a plane is fitted to `log(count + 1)` of the clean tiles
around it; a tile the tidal radius touches is set to the plane where it stands above it by 3 sigma of the ring's
scatter and of Poisson, and never by more than twice the stars the object model itself has in that tile.
`--keep-globulars` writes Gaia's counts untouched.

## 4. The fill: stars fainter than the tier, from the counts

The fill draws from a density that is continuous over the sky and integrates to `count[tile][bin]` over each
tile. Per bin, in stars per tile, over the tile's own `(u, v)` in `[0, 1)^2`:

```
node at a tile corner   g = min(sum of the counts of the 3 or 4 tiles that meet there / their number,
                                1.8 * the smallest of those counts)                  // integers in: the same from every tile
g00, g10, g01, g11      the nodes at (u, v) = (0, 0), (1, 0), (0, 1), (1, 1);   gm = (g00 + g10 + g01 + g11) * 0.25
bil(u, v) = (g00 (1-u) + g10 u) (1-v) + (g01 (1-u) + g11 u) v;        s = (u (1-u)) (v (1-v))
n = count[tile][bin]
n >= gm:   rho = bil + (n - gm) * (36 s)                      M = ceil(max(g) + 2.25 (n - gm))
n <  gm:   rho = bil * (1 - k * (16 s)),  k = min(2.25 (gm - n) / gm, 1)       M = ceil(max(g))
```

Both forms integrate to `n` (the bilinear part to `gm`, `36 s` to 1, `bil * 16 s` to `gm * 4/9`), both are `>= 0`
(the 1.8 keeps `k <= 1`), and on an edge both are the line between that edge's two nodes, which the tile on the
other side computes from the same integers: the density has no step at any tile border, inside a face or
between faces. The tiles around a corner come from HEALPix's neighbour tables (`healpix.neighbour`); at the 8
vertices where three faces meet there are three.

A fill star is a pure function of `(seed, tile, bin, i)`. Candidate `i = 0 .. M - 1`:

```
mix(z):  z ^= z >> 30;  z *= 0xBF58476D1CE4E5B9;  z ^= z >> 27;  z *= 0x94D049BB133111EB;  z ^= z >> 31   (u64)
cell = mix(seed + 0x9E3779B97F4A7C15 * (tile * 64 + bin + 1))
u_c  = (mix(cell + 0x9E3779B97F4A7C15 * (i * 8 + c + 1)) >> 11) * 2^-53          // channel c = 0..5, in [0, 1)

u = u_0, v = u_1;   the candidate is a star when  u_5 * M < rho(u, v)
fx = (ix + u) / nside,  fy = (iy + v) / nside                     // face coordinates are equal-area
a  = clamp(log10((count[b+1] + 1) / (count[b-1] + 1)) / ((hi - lo) * dmag), -0.5, 1)   // b-1, b+1 clamped to the table
t  = a * dmag * ln 10
G  = mag0 + (bin + (t == 0 ? u_2 : ln(1 + u_2 * (e^t - 1)) / t)) * dmag             // counts ~ 10^(a G) inside the bin
BP-RP = clamp(colMean + colSigma * sqrt(-2 ln(1 - u_3)) * cos(2 pi u_4), -0.5, 4)
V, B-V from G and BP-RP by the relations below; no proper motion; flags = 32
```

Default seed 20261211; `mix(1) = 0x5692161D100B05E5` is a quick check of a port. `rho` is evaluated in double
with `+ - * /` only, in the order written, so two implementations accept the same candidates. A field takes,
from every tile it touches and every bin, the stars with `tierLimit <= G < faintLimit` inside it. Because a star
depends on nothing but its own tile, bin and number (and the counts of the tiles around its own), overlapping
fields and fields that meet at a tile edge agree star for star. The real tier holds `G < limitG` and the fill
`G >= limitG`: no star is drawn twice. The EXPECTED number of stars of a tile and bin is the table's count; the
number drawn scatters about it by less than a Poisson draw (a tile whose neighbours hold the same count draws
exactly its count). What is inside a tile is invented: the table knows nothing below 0.9 degrees. Until
2026-12-12 the fill was uniform inside each tile and Gaia's own tile-to-tile differences (dust: a factor 6
between neighbours in Cygnus) showed as tile-shaped patches in wide exposures.

## 5. Photometry

Gaia DR3 documentation, section 5.5.1, Table 5.9 (Johnson-Cousins; validity ranges in Table 5.10; the fits of
Riello et al. 2021, A&A 649, A3, Appendix C). `x = BP - RP`:

```
G - V = -0.02704 + 0.01424 x - 0.2156 x^2 + 0.01426 x^3                    sigma 0.030,  -0.5 < x < 5.0
G - B =  0.01448 - 0.6874 x - 0.3604 x^2 + 0.06718 x^3 - 0.006061 x^4      sigma 0.063,  -0.5 < x < 4.0
                                                                            (M giants only for x > 1.75)
B - V = min((G - V) - (G - B), 1.70)      (the B - V of M stars saturates; the polynomial does not)
G - V = -0.04749 - 0.0124 c - 0.2901 c^2 + 0.02008 c^3,  c = B - V          sigma 0.048,  -0.4 < c < 3.3
                                                         (HYG stars: G from V and B-V)
```

## 6. Sources and licences

- **Gaia DR3**, ESA / Gaia / DPAC, CC BY-SA 3.0 IGO. Acknowledgement: "This work has made use of data from the
  European Space Agency (ESA) mission Gaia (https://www.cosmos.esa.int/gaia), processed by the Gaia Data
  Processing and Analysis Consortium (DPAC, https://www.cosmos.esa.int/web/gaia/dpac/consortium). Funding for
  the DPAC has been provided by national institutions, in particular the institutions participating in the Gaia
  Multilateral Agreement."
- **HYG database v4.1**, Astronomy Nexus (David Nash), CC BY-SA 4.0; a compilation of Hipparcos, the Yale Bright
  Star Catalogue and Gliese.
- **HEALPix**: Gorski et al. 2005, ApJ 622, 759. The pixelisation is reimplemented here in numpy from the
  published scheme; no HEALPix library code is shipped.

Both data licences are share-alike: a shipped tile file is a derived database and carries the same terms and
both attributions.
