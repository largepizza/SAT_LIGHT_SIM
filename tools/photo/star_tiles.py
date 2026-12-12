#!/usr/bin/env python3
"""
star_tiles.py - the reference reader of the deep star catalogue ('SLST' star tiles), and the pieces the builder
(tools/make_deep_star_catalog.py) and the faint-star fill (star_fill.py) share with it: the record layout, the
Gaia -> Johnson photometric relations and the proper-motion propagation.

The format is specified in tools/photo/STAR_TILES_FORMAT.md. The C++ reader is checked against this file.

    from star_tiles import StarTiles
    cat = StarTiles("build/star_cache/deep/star_tiles_g12.bin")
    stars = cat.cone(ra_deg, dec_deg, radius_deg, limit_mag)      # structured array, brightest first per tile
    stars = cat.cone(ra, dec, r, 11.0, epoch=2040.5)              # positions moved to an epoch by proper motion

    python tools/photo/star_tiles.py <file> <ra> <dec> <radius> [limit]     # the same from the command line

cone() selects on the J2000.0 position (the one the tiles are built on) and on G, the catalogue's sort
magnitude; it opens only the tiles whose bounding circle meets the cone and, in each, reads only the leading
records the magnitude index allows. With `epoch`, the returned ra/dec are moved by the stored proper motion; a
caller that needs every star inside a field at another epoch pads the radius by the largest motion it cares
about (Barnard's star: 10.4 arcsec/yr).
"""
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import healpix as hp  # noqa: E402

MAGIC = b"SLST"
VERSION = 1
HEADER_BYTES = 64
HEADER_FMT = "<4s6I8fI"          # magic, version, level, npix, stars, recordBytes, indexBins,
#                                  indexMag0, indexDmag, limitG, handoverV, epoch, tileRadiusDeg, magOffset,
#                                  pmUnitMas, reserved
RECORD = np.dtype([("x", "<u2"), ("y", "<u2"), ("g", "<u2"), ("v", "<u2"), ("bv", "<i2"),
                   ("pmra", "<i2"), ("pmdec", "<i2"), ("flags", "<u2")])
assert RECORD.itemsize == 16 and struct.calcsize(HEADER_FMT) == HEADER_BYTES

MAG_SCALE = 0.001                # mag per count of g, v, bv
MAG_OFFSET = -2.0                # g, v: mag = count * MAG_SCALE + MAG_OFFSET  (range -2 .. 63.5)
PM_UNIT_MAS = 0.5                # mas/yr per count of pmra (= mu_alpha * cos(dec)) and pmdec (range +-16.4 "/yr)
SUB = 65536.0                    # sub-tile steps per tile edge

FLAG_HYG = 1                     # position, V, B-V and proper motion from HYG (Hipparcos); G derived from them
FLAG_V_EXTRAP = 2                # BP-RP outside -0.5 .. 5.0: clamped to that range before the G-V relation
FLAG_BV_GIANT = 4                # BP-RP > 1.75: the G-B relation is calibrated on M giants only there
FLAG_NO_COLOUR = 8               # no BP-RP in Gaia: DEFAULT_BP_RP assumed
FLAG_NO_PM = 16                  # no proper motion in Gaia (2-parameter solution): position left at 2016.0
FLAG_FILL = 32                   # not a catalogue star: drawn by star_fill.py from the count table

DEFAULT_BP_RP = 0.85

OUT = np.dtype([("ra", "f8"), ("dec", "f8"), ("g", "f4"), ("v", "f4"), ("bv", "f4"),
                ("pmra", "f4"), ("pmdec", "f4"), ("flags", "u2"), ("tile", "i4"), ("index", "i8")])

# ---------------------------------------------------------------------------------------------------------
# Photometric relations. Source: Gaia DR3 documentation, section 5.5.1 "Photometric relationships with other
# photometric systems", Table 5.9 (Johnson-Cousins, fitted on Stetson's standards) with the validity ranges of
# Table 5.10; the same fits as Riello et al. 2021, A&A 649, A3, Appendix C. x = G_BP - G_RP.
#   G - V = -0.02704 + 0.01424 x - 0.2156 x^2 + 0.01426 x^3                    sigma 0.030   -0.5 < x < 5.0
#   G - B =  0.01448 - 0.6874 x - 0.3604 x^2 + 0.06718 x^3 - 0.006061 x^4      sigma 0.063   -0.5 < x < 4.0
#                                                                 (M giants only for x > 1.75)
#   G - V = -0.04749 - 0.0124 c - 0.2901 c^2 + 0.02008 c^3,  c = B - V         sigma 0.048   -0.4 < c < 3.3
#                                                                 (M giants only for c > 1.3)
# B - V = (G - V) - (G - B), clamped at BV_MAX: the B - V of M stars saturates near 1.6 (TiO) while the polynomial
# keeps rising (2.0 at BP-RP 2.5); against HYG's B - V it is +0.7 mag too red beyond BP-RP 2.5 without the clamp.
# Not applied: the G-band saturation correction for G < 8 (Riello et al. 2021,
# Appendix C.1; a few 0.01 mag) - stars that bright come from HYG up to the hand-over magnitude.
GV_RANGE = (-0.5, 5.0)
GB_RANGE = (-0.5, 4.0)
GB_DWARF_MAX = 1.75
BV_MAX = 1.70


def g_minus_v(x):
    return -0.02704 + x * (0.01424 + x * (-0.2156 + x * 0.01426))


def g_minus_b(x):
    return 0.01448 + x * (-0.6874 + x * (-0.3604 + x * (0.06718 + x * -0.006061)))


def g_minus_v_from_bv(c):
    c = np.clip(c, -0.4, 3.3)
    return -0.04749 + c * (-0.0124 + c * (-0.2901 + c * 0.02008))


def gaia_to_johnson(g, bp_rp):
    """(G, BP-RP) -> (V, B-V, flags). NaN colours take DEFAULT_BP_RP; out-of-range colours are clamped."""
    g = np.asarray(g, np.float64)
    x = np.asarray(bp_rp, np.float64).copy()
    flags = np.zeros(x.shape, np.uint16)
    nocol = ~np.isfinite(x)
    x[nocol] = DEFAULT_BP_RP
    flags[nocol] |= FLAG_NO_COLOUR
    flags[(x < GV_RANGE[0]) | (x > GV_RANGE[1])] |= FLAG_V_EXTRAP
    flags[x > GB_DWARF_MAX] |= FLAG_BV_GIANT
    xv = np.clip(x, *GV_RANGE)
    xb = np.clip(x, *GB_RANGE)
    v = g - g_minus_v(xv)
    bv = np.minimum(g_minus_v(xb) - g_minus_b(xb), BV_MAX)
    return v, bv, flags


def propagate(ra_deg, dec_deg, pmra_mas, pmdec_mas, dt_years):
    """Move positions by proper motion (pmra = mu_alpha * cos(dec), mas/yr) over dt_years, on the sphere: the
    unit vector plus the tangent-plane velocity, renormalised. Radial velocity (perspective acceleration) is
    ignored: at most 0.16 arcsec over 16 years, for Barnard's star."""
    ra = np.radians(np.asarray(ra_deg, np.float64))
    dec = np.radians(np.asarray(dec_deg, np.float64))
    k = np.radians(1.0 / 3.6e6) * dt_years
    ma = np.nan_to_num(np.asarray(pmra_mas, np.float64)) * k
    md = np.nan_to_num(np.asarray(pmdec_mas, np.float64)) * k
    sa, ca, sd, cd = np.sin(ra), np.cos(ra), np.sin(dec), np.cos(dec)
    x = cd * ca + (-sa) * ma + (-sd * ca) * md
    y = cd * sa + ca * ma + (-sd * sa) * md
    z = sd + cd * md
    return np.degrees(np.arctan2(y, x)) % 360.0, np.degrees(np.arctan2(z, np.hypot(x, y)))


def decode_positions(level, tile, x, y):
    """Tile index + sub-tile counts -> (ra, dec) in degrees, J2000.0."""
    face, fx, fy = hp.nest2fxy(level, tile, (np.asarray(x, np.float64) + 0.5) / SUB,
                               (np.asarray(y, np.float64) + 0.5) / SUB)
    return hp.fxy2ang(face, fx, fy)


class StarTiles:
    def __init__(self, path):
        self.path = path
        self.f = open(path, "rb")
        h = struct.unpack(HEADER_FMT, self.f.read(HEADER_BYTES))
        if h[0] != MAGIC or h[1] != VERSION:
            raise ValueError(f"{path}: not an SLST v{VERSION} star-tile file")
        (_, _, self.level, self.npix, self.count, self.record_bytes, self.index_bins, self.index_mag0,
         self.index_dmag, self.limit_g, self.handover_v, self.epoch, self.tile_radius, self.mag_offset,
         self.pm_unit, _) = h
        if self.record_bytes != RECORD.itemsize or self.npix != 12 << (2 * self.level):
            raise ValueError(f"{path}: unexpected record size or tile count")
        self.first = np.frombuffer(self.f.read(4 * (self.npix + 1)), "<u4").astype(np.int64)
        self.cum = np.frombuffer(self.f.read(4 * self.npix * self.index_bins), "<u4").reshape(
            self.npix, self.index_bins).astype(np.int64)
        self.data_offset = HEADER_BYTES + 4 * (self.npix + 1) + 4 * self.npix * self.index_bins
        self.records_read = 0            # statistics of the last cone()
        self.tiles_read = 0

    def close(self):
        self.f.close()

    def _count_brighter(self, tile, limit_mag):
        """How many leading records of the tile to read to hold every star with G < limit_mag."""
        n = int(self.first[tile + 1] - self.first[tile])
        k = int(np.ceil((limit_mag - self.index_mag0) / self.index_dmag - 1e-9))   # first index edge >= limit
        if k < 0:
            k = 0
        return n if k >= self.index_bins else min(n, int(self.cum[tile, k]))

    def read_tile(self, tile, limit_mag=99.0):
        """The tile's stars with G < limit_mag, brightest first, decoded."""
        n = self._count_brighter(tile, limit_mag)
        out = np.zeros(0, OUT)
        if n == 0:
            return out
        self.f.seek(self.data_offset + int(self.first[tile]) * RECORD.itemsize)
        rec = np.frombuffer(self.f.read(n * RECORD.itemsize), RECORD)
        self.records_read += n
        self.tiles_read += 1
        gq = int(np.floor((min(limit_mag, 60.0) - self.mag_offset) / MAG_SCALE + 0.5))
        rec = rec[: int(np.searchsorted(rec["g"], gq, side="left"))]      # sorted by g: a prefix again
        out = np.zeros(len(rec), OUT)
        out["ra"], out["dec"] = decode_positions(self.level, np.full(len(rec), tile, np.int64), rec["x"], rec["y"])
        out["g"] = rec["g"] * MAG_SCALE + self.mag_offset
        out["v"] = rec["v"] * MAG_SCALE + self.mag_offset
        out["bv"] = rec["bv"] * MAG_SCALE
        out["pmra"] = rec["pmra"] * self.pm_unit
        out["pmdec"] = rec["pmdec"] * self.pm_unit
        out["flags"] = rec["flags"]
        out["tile"] = tile
        out["index"] = self.first[tile] + np.arange(len(rec))
        return out

    def cone(self, ra_deg, dec_deg, radius_deg, limit_mag=99.0, epoch=None):
        """Stars with G < limit_mag within radius_deg of (ra, dec), by their J2000.0 position."""
        self.records_read = 0
        self.tiles_read = 0
        c = hp.unit(ra_deg, dec_deg)
        parts = []
        for tile in hp.query_disc(self.level, ra_deg, dec_deg, radius_deg):
            s = self.read_tile(int(tile), limit_mag)
            if len(s):
                s = s[hp.sep_deg(hp.unit(s["ra"], s["dec"]), c) <= radius_deg]
                parts.append(s)
        out = np.concatenate(parts) if parts else np.zeros(0, OUT)
        if epoch is not None and len(out):
            out["ra"], out["dec"] = propagate(out["ra"], out["dec"], out["pmra"], out["pmdec"], epoch - self.epoch)
        return out


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    cat = StarTiles(sys.argv[1])
    ra0, dec0, rad = (float(a) for a in sys.argv[2:5])
    lim = float(sys.argv[5]) if len(sys.argv) > 5 else 99.0
    st = cat.cone(ra0, dec0, rad, lim)
    print(f"{len(st)} stars with G < {lim:g} within {rad:g} deg of ({ra0:g}, {dec0:g}); "
          f"{cat.tiles_read} tiles, {cat.records_read} records read")
    for s in st[np.argsort(st["g"])][:20]:
        print(f"  {s['ra']:11.6f} {s['dec']:+11.6f}  G {s['g']:6.3f}  V {s['v']:6.3f}  B-V {s['bv']:+.3f}  "
              f"pm {s['pmra']:+8.1f} {s['pmdec']:+8.1f}  flags {int(s['flags']):#04x}")
