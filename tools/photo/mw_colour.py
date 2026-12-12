#!/usr/bin/env python3
"""mw_colour.py - the colour of the Gaia starlight photo mode draws as the Milky Way (star_counts.bin), as a daylight-
balanced colour lens shows it: per tile and half-magnitude bin, count x flux of a star of the bin's mean BP-RP
(star_tiles.gaia_to_johnson -> V, B-V; photo::bandMagFromV: B = V + (B-V), R = V - 0.58 (B-V), G = V), each band over
the Sun's own factor through the colour lens (sky_spectra.py: the balance photo mode's frames use), summed over tiles.
The colour is given as R : G : B (G = 1) and as the B-V of one star of that light (by its B/G).

    python tools/photo/mw_colour.py [--bmin 0 --bmax 20]   # one band of galactic latitude
    python tools/photo/mw_colour.py --table                # sat_sky.frag kMwBV: 12 longitudes x 4 latitudes

The eye's Milky Way takes the table (sat_sky.frag kMwBV, sky-bodies.md "The eye's night colours")."""
import argparse, os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, "tools", "harness"))
from star_fill import StarFill  # noqa: E402
import healpix as hp  # noqa: E402
import star_tiles as st  # noqa: E402
import sky_spectra as ss  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--counts", default=os.path.join(REPO, "assets", "stars", "deep", "star_counts.bin"))
ap.add_argument("--bmax", type=float, default=20.0)
ap.add_argument("--bmin", type=float, default=0.0)
ap.add_argument("--table", action="store_true")
a = ap.parse_args()
f = StarFill(a.counts)
ra, dec = hp.pix2ang(f.level, np.arange(f.npix))
u = hp.unit(ra, dec).reshape(-1, 3)
# J2000 equatorial -> galactic
R = np.array([[-0.0548755604, -0.8734370902, -0.4838350155], [0.4941094279, -0.4448296300, 0.7469822445],
              [-0.8676661490, -0.1980763734, 0.4559837762]])
gv = u @ R.T
b = np.degrees(np.arcsin(np.clip(gv[:, 2], -1, 1)))
l = np.degrees(np.arctan2(gv[:, 1], gv[:, 0])) % 360.0
g = f.mag0 + f.dmag * (np.arange(f.bins) + 0.5)
v, bv, _ = st.gaia_to_johnson(g[None, :] + 0 * f.col_mean, f.col_mean)
fl = f.count * 10.0 ** (-0.4 * v)                         # V flux per tile x bin
sf = [ss.band_factor((ss.sun, []), c, True) for c in "RGB"]
RGB = np.stack([(fl * 10.0 ** (0.4 * 0.58 * bv)).sum(1) / sf[0], fl.sum(1) / sf[1], (fl * 10.0 ** (-0.4 * bv)).sum(1) / sf[2]], -1)


def colour(sel):
    c = RGB[sel].sum(0)
    return c[0] / c[1], c[2] / c[1], -2.5 * np.log10(c[2] / c[1] * sf[2] / sf[1])


if a.table:
    bb = [(0, 5), (5, 15), (15, 30), (30, 90)]
    print("// tools/photo/mw_colour.py --table: B-V of the Gaia starlight, l = 15 + 30 i deg (rows), |b| 0-5 / 5-15 / 15-30 / 30-90")
    print("const float kMwBV[48] = float[48](")
    rows = []
    for i in range(12):
        sel_l = (l >= 30 * i) & (l < 30 * (i + 1))
        rows.append("    " + ", ".join("%.2f" % colour(sel_l & (np.abs(b) >= b0) & (np.abs(b) < b1))[2] for b0, b1 in bb))
    print(",\n".join(rows) + ");")
else:
    sel = (np.abs(b) <= a.bmax) & (np.abs(b) >= a.bmin)
    rg, bg, bvE = colour(sel)
    print("tiles %d (|b| %.0f-%.0f deg)  R:G:B %.3f : 1 : %.3f  (B/G as one star: B-V %.2f)" % (sel.sum(), a.bmin, a.bmax, rg, bg, bvE))
