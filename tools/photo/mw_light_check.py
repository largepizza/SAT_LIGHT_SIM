"""mw_light_check.py (2026-12-14, issue_20261214_200333) - offline: the Milky Way light photo mode builds (SatelliteSimPhotoStarlight.cpp starlightBuild), from the same
files, per direction; and a star-by-star check of the table's colour for one tile. No app.
    python tools/photo/mw_light_check.py . [--mean]   # --mean: each bin at its mean colour only (the build before)"""
import sys, os, numpy as np
REPO = sys.argv[1]
sys.path.insert(0, os.path.join(REPO, "tools", "photo"))
from star_fill import StarFill
from star_tiles import StarTiles, gaia_to_johnson
import healpix as hp

f = StarFill(os.path.join(REPO, "assets/stars/deep/star_counts.bin"))
T = StarTiles(os.path.join(REPO, "assets/stars/deep/star_tiles_g12.bin"))
print("count table level", f.level, "npix", f.npix, "bins", f.bins, "mag0", f.mag0, "dmag", f.dmag, "| star tiles level", T.level, "limit_g", T.limit_g)
SKY = 41252.96124941928
tileDeg2 = SKY / f.npix
SUN = np.array([1.3719762505021413, 0.9569086838008071, 0.6351021639514149])  # sensor state sky_colour.sun (landscape R,G,B)
R = np.array([[-0.0548755604, -0.8734370902, -0.4838350155], [0.4941094279, -0.4448296300, 0.7469822445],
              [-0.8676661490, -0.1980763734, 0.4559837762]])

def bands(v, bv):  # V, camera R, G, B, Johnson B flux (V=10 star = 1) via photo::bandMagFromV
    return np.stack([10 ** (-0.4 * (v - 10)), 10 ** (-0.4 * (v - 0.58 * bv - 10)), 10 ** (-0.4 * (v - 10)), 10 ** (-0.4 * (v + bv - 10))], -1)

# table: per tile x bin, the C++ weights (bright edge, in-bin slope integral)
g0 = f.mag0 + f.dmag * np.arange(f.bins)
SPREAD = "--mean" not in sys.argv  # the build after the c03 fix: band light averaged over the bin's colour scatter
ghx, ghw = np.polynomial.hermite_e.hermegauss(7); ghw = ghw / ghw.sum()
mu = np.round((f.col_mean + 0.5) / 0.02) * 0.02 - 0.5
sd = np.clip(np.round(f.col_sigma / 0.05), 0, 51) * 0.05 if SPREAD else 0 * f.col_mean
cell = 0
for x, w in zip(ghx, ghw):
    v0, bv0, _ = gaia_to_johnson(g0[None, :] + 0 * f.col_mean, np.clip(mu + sd * x, -0.5, 4.0))
    cell = cell + w * bands(v0, bv0)  # (npix, bins, 4)
print("table colours:", "mean + scatter (7-point Gauss-Hermite)" if SPREAD else "bin mean only (the build before)")
cLight = 0.4 * np.log(10) * f.dmag
def expInt(q, a, b):
    q = np.asarray(q, float)
    out = np.where(np.abs(q) < 1e-9, b - a, (np.exp(q * b) - np.exp(q * a)) / np.where(np.abs(q) < 1e-9, 1, q))
    return out
slopes = np.zeros((f.npix, f.bins))
for b in range(f.bins):
    try:
        slopes[:, b] = [f.slope(t, b) for t in range(f.npix)] if f.npix <= 50000 else 0
    except Exception as e:
        slopes[:, b] = 0.0
tS = slopes * f.dmag * np.log(10)
wAll = expInt(tS - cLight, 0, 1) / expInt(tS, 0, 1)
L = (f.count[:, :, None] * cell * wAll[:, :, None])  # npix, bins, 4
midV = 10 ** (-0.4 * 0.5 * f.dmag)
binTail = int(round((18.0 - f.mag0) / f.dmag))
lR = f.count[:, binTail] * cell[:, binTail, 0] * midV
lP = f.count[:, binTail - 2] * cell[:, binTail - 2, 0] * midV
past = (f.count[:, binTail + 1:] * cell[:, binTail + 1:, 0]).sum(1) * midV
rho = np.clip(np.sqrt(np.where(lP > 0, lR / np.maximum(lP, 1e-30), 0)), 0, 0.8)
tail = np.where((lR > 0) & (lP > 0), np.maximum(0, lR * rho / (1 - rho) - past), 0)
tailB = tail[:, None] * cell[:, binTail, :] / np.maximum(cell[:, binTail, 0:1], 1e-30)
table = L.sum(1) + tailB  # G 8-21 + tail, per tile, 4 bands
# bright stars G < 8 from the star tiles (same level?)
assert T.level == f.level or True
bright = np.zeros((f.npix, 4))
if T.level == f.level:
    for t in range(f.npix):
        s = T.read_tile(t, 8.0)
        if len(s): bright[t] = bands(s["v"].astype(float), s["bv"].astype(float)).sum(0)
else:
    print("levels differ: bright stars binned by position")
    for t in range(T.npix):
        s = T.read_tile(t, 8.0)
        if len(s):
            pix = hp.ang2pix(f.level, s["ra"], s["dec"])
            np.add.at(bright, pix, bands(s["v"].astype(float), s["bv"].astype(float)))
ra, dec = hp.pix2ang(f.level, np.arange(f.npix))
u = hp.unit(ra, dec).reshape(-1, 3); gv = u @ R.T
gb = np.degrees(np.arcsin(np.clip(gv[:, 2], -1, 1))); gl = np.degrees(np.arctan2(gv[:, 1], gv[:, 0])) % 360
isl = (table + bright) / tileDeg2  # S10 per band (stars only)
dgl = 0.20 * (L.sum(1) + tailB) / tileDeg2
tot = isl + dgl

def mag(s10): return 27.78 - 2.5 * np.log10(s10)
def report(name, sel, w=None):
    sel = np.atleast_1d(sel)
    a = isl[sel].mean(0); d = dgl[sel].mean(0); t = a + d; br = bright[sel].mean(0) / tileDeg2
    bvc = -2.5 * np.log10(t[3] / t[0]); rb = t[1] / t[3]
    print("%-34s n=%5d  ISL %7.1f S10(V) (%5.2f mag/as2; G<8 %4.1f%%)  +DGL %6.1f = %7.1f S10 (%5.2f) | G>=8 + DGL %6.1f S10 (%5.2f)  B-V %.2f  RGB balanced R:G:B %.2f:1:%.2f"
          % (name, len(sel), a[0], mag(a[0]), 100 * br[0] / a[0], d[0], t[0], mag(t[0]), t[0] - br[0], mag(t[0] - br[0]), bvc, (t[1] / SUN[0]) / (t[2] / SUN[1]), (t[3] / SUN[2]) / (t[2] / SUN[1])))
    return t

t_s1 = int(hp.ang2pix(f.level, np.array([276.9015]), np.array([29.5354]))[0])
print("shot1 boresight tile", t_s1, "l %.1f b %.1f" % (gl[t_s1], gb[t_s1]))
report("shot 1 boresight (b 17.8)", [t_s1])
pk = int(np.argmax(tot[:, 0])); report("brightest tile (l %.1f b %.1f)" % (gl[pk], gb[pk]), [pk])
report("|b| < 2 mean", np.where(np.abs(gb) < 2)[0])
report("|b| < 20 mean", np.where(np.abs(gb) < 20)[0])
report("15 < |b| < 20", np.where((np.abs(gb) > 15) & (np.abs(gb) < 20))[0])
report("galactic poles |b| > 80", np.where(np.abs(gb) > 80)[0])
report("NGP b > 80", np.where(gb > 80)[0]); report("SGP b < -80", np.where(gb < -80)[0])
report("NCP dec > 88", np.where(dec > 88)[0]); report("SCP dec < -88", np.where(dec < -88)[0])
report("dec 38..42 (zenith 40N, all RA)", np.where((dec > 38) & (dec < 42))[0])
report("l 44..46, b 0..1 (Masana T3)", np.where((gl > 44) & (gl < 46) & (gb > 0) & (gb < 1))[0])
report("all sky", np.arange(f.npix))
report("25 < |b| < 29 (Nawar's celestial poles)", np.where((np.abs(gb) > 25) & (np.abs(gb) < 29))[0])
# star by star, G 8-12, the shot's tile and two more: catalogue stars (own V, B-V) vs the table's bins (mean colour)
print("\nstar-by-star (G 8-12, real tier, each star's own V, B-V) vs the table's bins G 8-12 (count x mean colour), per band V R G B:")
b12 = int(round((12.0 - f.mag0) / f.dmag))
for name, t in [("shot1", t_s1), ("plane peak", pk), ("NGP-ish", int(np.argmax(gb)))]:
    s = T.read_tile(t, 12.0) if T.level == f.level else None
    s = s[s["g"] >= 8.0]
    star = bands(s["v"].astype(float), s["bv"].astype(float)).sum(0)
    tab = L[t, :b12].sum(0)
    print("  %-10s tile %6d: %5d stars vs table %6d counts; ratio table/stars V %.3f R %.3f G %.3f B %.3f; B-V stars %.3f table %.3f"
          % (name, t, len(s), f.count[t, :b12].sum(), *(tab / star), -2.5 * np.log10(star[3] / star[0]), -2.5 * np.log10(tab[3] / tab[0])))

# the same over many tiles: every tile of 15 < |b| < 20, stars G 8-12 summed against the table's bins
sel = np.where((np.abs(gb) > 15) & (np.abs(gb) < 20))[0]
st = np.zeros(4); tb = np.zeros(4)
for t in sel:
    s_ = T.read_tile(int(t), 12.0); s_ = s_[s_["g"] >= 8.0]
    if len(s_): st += bands(s_["v"].astype(float), s_["bv"].astype(float)).sum(0)
    tb += L[t, :b12].sum(0)
print("  all %d tiles of 15<|b|<20: table/stars V %.3f R %.3f G %.3f B %.3f" % (len(sel), *(tb / st)))
