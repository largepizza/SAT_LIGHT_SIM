#!/usr/bin/env python3
"""
star_fill.py - deterministic faint stars below the real tier, drawn from the Gaia count table ('SLSN',
build/star_cache/deep/star_counts.bin, built by tools/make_deep_star_catalog.py --counts).

    from star_fill import StarFill
    fill = StarFill("build/star_cache/deep/star_counts.bin")
    stars = fill.cone(ra_deg, dec_deg, radius_deg, bright_limit=12.0, faint_limit=20.5)

The table holds, per HEALPix level-6 tile and per half magnitude of G, how many sources Gaia DR3 has there and
the mean and scatter of their BP-RP. The fill puts exactly that many stars in the tile:

  - A star is a pure function of (seed, tile, magnitude bin, i) with i = 0 .. count-1: no state, no dependence
    on the field asked for. The same star comes back from every cone that contains it, so two fields that
    overlap, or meet at a tile edge, agree star for star, and a tile is filled the same way whichever
    neighbour is being drawn. (The density itself is the measured count of each tile: it steps from tile to
    tile exactly as the sky's does at 0.9 deg resolution; it is not smoothed.)
  - Position: uniform in the tile's HEALPix face coordinates, which is uniform on the sky (the map is
    equal-area).
  - Magnitude: inside its half-magnitude bin with the slope the neighbouring bins show (counts ~ 10^(a m)).
  - Colour: BP-RP ~ normal(mean, sigma) of the bin, clipped to -0.5 .. 4; V and B-V by the same Gaia DR3
    relations as the real tier (star_tiles.gaia_to_johnson). No proper motion. flags = FLAG_FILL.
  - No overlap with the real tier: only stars with bright_limit <= G < faint_limit are returned, and the real
    tier holds G < its limit. Pass the tier's limit (StarTiles.limit_g) as bright_limit. A limit inside a bin
    draws the whole bin and drops the part on the wrong side, so it stays deterministic.

The random numbers (so that a C++ port gives the same stars to the last bit of the integers):
    mix(z): z ^= z >> 30; z *= 0xBF58476D1CE4E5B9; z ^= z >> 27; z *= 0x94D049BB133111EB; z ^= z >> 31   (u64)
    cell  = mix(seed + 0x9E3779B97F4A7C15 * (tile * 64 + bin + 1))
    u_c   = (mix(cell + 0x9E3779B97F4A7C15 * (i * 8 + c + 1)) >> 11) * 2^-53        c = channel 0..4
    fx-in-tile = u_0, fy-in-tile = u_1, magnitude from u_2, colour = Box-Muller(u_3, u_4)

Limits: Gaia DR3 is complete to G ~ 20 at high latitude and loses stars to crowding in the densest fields from
G ~ 18; the table is what Gaia has, not the true sky. The last bin (20.5 .. 21) is incomplete everywhere.
A whole tile is generated for a cone that touches it: up to ~10^6 stars for a bulge tile to G 20.5.
"""
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import healpix as hp  # noqa: E402
import star_tiles as st  # noqa: E402

GOLD = np.uint64(0x9E3779B97F4A7C15)
M1 = np.uint64(0xBF58476D1CE4E5B9)
M2 = np.uint64(0x94D049BB133111EB)
DEFAULT_SEED = 20261211


def mix(z):
    z = np.asarray(z, np.uint64)
    with np.errstate(over="ignore"):
        z = (z ^ (z >> np.uint64(30))) * M1
        z = (z ^ (z >> np.uint64(27))) * M2
        return z ^ (z >> np.uint64(31))


def uniforms(seed, tile, mbin, n, channel):
    """u_channel for stars 0..n-1 of (tile, bin): float64 in [0, 1)."""
    with np.errstate(over="ignore"):
        cell = mix(np.array([seed], np.uint64) + GOLD * np.array([tile * 64 + mbin + 1], np.uint64))
        r = mix(cell + GOLD * (np.arange(n, dtype=np.uint64) * np.uint64(8) + np.uint64(channel + 1)))
    return (r >> np.uint64(11)).astype(np.float64) * (1.0 / 9007199254740992.0)


class StarFill:
    def __init__(self, path, seed=DEFAULT_SEED):
        with open(path, "rb") as f:
            magic, ver, self.level, self.npix, self.bins, self.mag0, self.dmag, _ = struct.unpack(
                "<4s4I2fI", f.read(32))
            if magic != b"SLSN" or ver != 1:
                raise ValueError(f"{path}: not an SLSN v1 count table")
            k = self.npix * self.bins
            self.count = np.frombuffer(f.read(4 * k), "<u4").reshape(self.npix, self.bins).astype(np.int64)
            self.col_mean = np.frombuffer(f.read(k), np.uint8).reshape(self.npix, self.bins) * 0.02 - 0.5
            self.col_sigma = np.frombuffer(f.read(k), np.uint8).reshape(self.npix, self.bins) * 0.01
        self.seed = int(seed)

    def slope(self, tile, b):
        """a in counts ~ 10^(a m) across bin b, from the bins either side (per magnitude), clamped."""
        c = self.count[tile]
        lo, hi = max(b - 1, 0), min(b + 1, self.bins - 1)
        if hi == lo:
            return 0.0
        a = np.log10((c[hi] + 1.0) / (c[lo] + 1.0)) / ((hi - lo) * self.dmag)
        return float(np.clip(a, -0.5, 1.0))

    def tile_bin(self, tile, b):
        """Every fill star of one tile and magnitude bin, decoded (st.OUT records)."""
        n = int(self.count[tile, b])
        out = np.zeros(n, st.OUT)
        if n == 0:
            return out
        u = uniforms(self.seed, tile, b, n, 0)
        v = uniforms(self.seed, tile, b, n, 1)
        out["ra"], out["dec"] = hp.pix2ang(self.level, np.full(n, tile, np.int64), u, v)
        t = self.slope(tile, b) * self.dmag * np.log(10.0)
        um = uniforms(self.seed, tile, b, n, 2)
        frac = um if abs(t) < 1e-6 else np.log1p(um * np.expm1(t)) / t
        g = self.mag0 + (b + frac) * self.dmag
        z = np.sqrt(-2.0 * np.log(1.0 - uniforms(self.seed, tile, b, n, 3))) * np.cos(
            2.0 * np.pi * uniforms(self.seed, tile, b, n, 4))
        col = np.clip(self.col_mean[tile, b] + self.col_sigma[tile, b] * z, -0.5, 4.0)
        vmag, bv, _ = st.gaia_to_johnson(g, col)
        out["g"], out["v"], out["bv"] = g, vmag, bv
        out["flags"] = st.FLAG_FILL
        out["tile"] = tile
        out["index"] = b * (1 << 32) + np.arange(n)          # (bin, i): the star's identity inside its tile
        return out

    def cone(self, ra_deg, dec_deg, radius_deg, bright_limit, faint_limit=20.5):
        """Fill stars with bright_limit <= G < faint_limit within radius_deg of (ra, dec)."""
        b0 = max(0, int(np.floor((bright_limit - self.mag0) / self.dmag + 1e-9)))
        b1 = min(self.bins, int(np.ceil((faint_limit - self.mag0) / self.dmag - 1e-9)))
        if bright_limit < self.mag0:
            raise ValueError(f"the count table starts at G {self.mag0:g}")
        c = hp.unit(ra_deg, dec_deg)
        parts = []
        for tile in hp.query_disc(self.level, ra_deg, dec_deg, radius_deg):
            for b in range(b0, b1):
                s = self.tile_bin(int(tile), b)
                if len(s):
                    keep = (s["g"] >= bright_limit) & (s["g"] < faint_limit)
                    keep &= hp.sep_deg(hp.unit(s["ra"], s["dec"]), c) <= radius_deg
                    parts.append(s[keep])
        return np.concatenate(parts) if parts else np.zeros(0, st.OUT)


if __name__ == "__main__":
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    fill = StarFill(sys.argv[1])
    ra0, dec0, rad = (float(a) for a in sys.argv[2:5])
    lo = float(sys.argv[5]) if len(sys.argv) > 5 else 12.0
    hi = float(sys.argv[6]) if len(sys.argv) > 6 else 20.5
    s = fill.cone(ra0, dec0, rad, lo, hi)
    print(f"{len(s)} fill stars with {lo:g} <= G < {hi:g} within {rad:g} deg of ({ra0:g}, {dec0:g})")
