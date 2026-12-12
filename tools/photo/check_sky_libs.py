#!/usr/bin/env python3
"""
check_sky_libs.py - the C++ sky libraries (src/photo/StarTiles.cpp, DsoModel.cpp, through SkyTool) against the
Python references (star_tiles.py, star_fill.py, dso_render.py).

    cmake --build build --config Release --target SkyTool
    python tools/photo/check_sky_libs.py --deep build/star_cache/deep [--tool build/Release/SkyTool.exe]
                                         [--only tiles,fill,borders,dso] [--keep]

  tiles  SkyTool cone = StarTiles.cone on the G 12 tier: the three fields of check_star_tiles.py, four limits,
         J2000 and epoch 2040: the same stars (tile, record), positions within 1e-6 arcsec, magnitudes equal.
  fill   SkyTool fill = StarFill.cone: a pole field, a plane field, a field on a corner where four tiles meet:
         the same stars (tile, bin, i), positions within 1e-6 arcsec, magnitudes within 1e-6; mix(1) = the
         constant of STAR_TILES_FORMAT.md. Also a border between faces, a vertex where three faces meet and the
         north pole: a tile's density takes its neighbours' counts.
  borders  the fill's density across tile borders against Poisson, in the four fields where exposures showed
         tile-shaped patches and at the galactic pole (check_borders has the statistic).
  dso    the 10 gate objects of dso_check.py at the gate's plate scale: integrated magnitude within 0.01 mag of
         the catalogue and of the reference, image RMS difference under 1 % of the peak; open clusters: the same
         star list; M13 resolved to V 16: the same star list for the same seed.

The globular star lists are compared after turning the reference's flattening by 90 degrees: dso_render.py
stretches the stars along x while its smooth profile is long along y; the C++ puts both along north.
Needs numpy and scipy. Exits non-zero on a failure.
"""
import argparse
import math
import os
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import healpix as hp  # noqa: E402
import star_fill  # noqa: E402
import star_tiles as st  # noqa: E402

DUMP = np.dtype([("ra", "<f8"), ("dec", "<f8"), ("g", "<f4"), ("v", "<f4"), ("bv", "<f4"), ("pmra", "<f4"),
                 ("pmdec", "<f4"), ("flags", "<u2"), ("pad", "<u2"), ("tile", "<i4"), ("index", "<i8")])
assert DUMP.itemsize == 52
FAILS = []


def report(name, ok, text):
    print("[%s] %-34s %s" % ("PASS" if ok else "FAIL", name, text))
    if not ok:
        FAILS.append(name)


def run(tool, *args):
    r = subprocess.run([tool] + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("SkyTool %s: %s%s" % (args[0], r.stdout, r.stderr))
    return r.stdout.strip()


def gal2equ(l_deg, b_deg):
    l, b = np.radians(l_deg), np.radians(b_deg)
    ap, dp, lp = np.radians(192.85948), np.radians(27.12825), np.radians(122.93192)
    sd = np.sin(dp) * np.sin(b) + np.cos(dp) * np.cos(b) * np.cos(lp - l)
    a = ap + np.arctan2(np.cos(b) * np.sin(lp - l), np.cos(dp) * np.sin(b) - np.sin(dp) * np.cos(b) * np.cos(lp - l))
    return float(np.degrees(a) % 360.0), float(np.degrees(np.arcsin(sd)))


FIELDS = [("pole", gal2equ(0.0, 90.0)), ("plane", gal2equ(80.0, 0.0)), ("mid", gal2equ(120.0, 30.0))]


def compare_stars(ref, got, mag_tol):
    """-> (same set, worst position error arcsec, worst magnitude error) for two star arrays keyed (tile, index)."""
    kr = np.lexsort((ref["index"], ref["tile"]))
    kg = np.lexsort((got["index"], got["tile"]))
    ref, got = ref[kr], got[kg]
    same = len(ref) == len(got) and bool(np.all(ref["tile"] == got["tile"]) and np.all(ref["index"] == got["index"]))
    if not same or len(ref) == 0:
        return same, 0.0, 0.0
    pos = float(hp.sep_deg(hp.unit(ref["ra"], ref["dec"]), hp.unit(got["ra"], got["dec"])).max() * 3600.0)
    mag = max(float(np.abs(ref[k].astype(np.float64) - got[k].astype(np.float64)).max()) for k in ("g", "v", "bv"))
    same = same and bool(np.all(ref["flags"] == got["flags"]))
    return same, pos, mag


def check_tiles(tool, deep, tmp):
    path = os.path.join(deep, "star_tiles_g12.bin")
    cat = st.StarTiles(path)
    out = os.path.join(tmp, "cone.bin")
    for name, (ra, dec) in FIELDS:
        for epoch in (2000.0, 2040.0):
            worst_pos, worst_mag, n_tot, ok = 0.0, 0.0, [], True
            for limit in (6.5, 9.0, 11.0, 12.0):
                ref = cat.cone(ra, dec, 1.5, limit, epoch=None if epoch == 2000.0 else epoch)
                run(tool, "cone", path, repr(ra), repr(dec), 1.5, limit, epoch, out)
                got = np.fromfile(out, DUMP)
                same, pos, mag = compare_stars(ref, got, 0.0)
                pm = bool(np.all(ref["pmra"][np.lexsort((ref["index"], ref["tile"]))] ==
                                 got["pmra"][np.lexsort((got["index"], got["tile"]))])) if same else False
                ok = ok and same and pm and pos <= 1e-6 and mag == 0.0
                worst_pos, worst_mag = max(worst_pos, pos), max(worst_mag, mag)
                n_tot.append("%d/%d" % (len(got), len(ref)))
            report("cone %s, epoch %.0f" % (name, epoch), ok,
                   "G 6.5 / 9 / 11 / 12: %s stars (C++/ref), worst position %.2e arcsec, magnitude %.1e" % (
                       ", ".join(n_tot), worst_pos, worst_mag))


def check_fill(tool, deep, tmp):
    spec = "5692161D100B05E5"
    got = run(tool, "mix1")
    ref = "%016X" % int(star_fill.mix(1))
    report("fill mix(1)", got == spec == ref, "C++ %s, Python %s, spec %s" % (got, ref, spec))
    path = os.path.join(deep, "star_counts.bin")
    fill = star_fill.StarFill(path)
    out = os.path.join(tmp, "fill.bin")
    # a corner where four tiles meet: the (0, 0) corner of a tile in the equatorial belt
    cra, cdec = (float(v[0]) for v in hp.pix2ang(fill.level, 20000, 0.0, 0.0))
    around = {int(hp.ang2pix(fill.level, cra + dx, cdec + dy)[0]) for dx in (-0.02, 0.02) for dy in (-0.02, 0.02)}
    around |= {int(hp.ang2pix(fill.level, cra + dx, cdec + dy)[0]) for dx, dy in ((0, 0.03), (0, -0.03), (0.03, 0), (-0.03, 0))}
    # the density of a tile takes the counts of its neighbours, across faces too: a border between two faces (the
    # (0, 0) corner of face 5's first tile touches faces 5, 8, 9), one of the 8 vertices where only three faces
    # meet (the east corner of face 0: faces 0, 1, 5), and the north pole (faces 0 to 3)
    per_face = 1 << (2 * fill.level)
    fra, fdec = (float(v[0]) for v in hp.pix2ang(fill.level, 5 * per_face, 0.0, 0.0))
    tra, tdec = (float(v[0]) for v in hp.pix2ang(fill.level, per_face - 1 - 2 * (per_face - 1) // 3, 1.0, 0.0))
    cases = [("pole", FIELDS[0][1], 0.40, 12.0, 20.5), ("plane", FIELDS[1][1], 0.25, 12.0, 20.5),
             ("4-tile corner", (cra, cdec), 0.30, 12.0, 20.5), ("plane, limits inside bins", FIELDS[1][1], 0.2, 13.2, 17.3),
             ("face border", (fra, fdec), 0.5, 12.0, 19.0), ("3-face vertex", (tra, tdec), 0.5, 12.0, 19.0),
             ("north pole", (0.0, 90.0), 0.6, 12.0, 20.0)]
    for name, (ra, dec), rad, lo, hi in cases:
        ref = fill.cone(ra, dec, rad, lo, hi)
        run(tool, "fill", path, repr(ra), repr(dec), rad, lo, hi, out)
        got = np.fromfile(out, DUMP)
        same, pos, mag = compare_stars(ref, got, 1e-6)
        extra = " (%d tiles around the corner)" % len(around) if "corner" in name else ""
        tiles = len(np.unique(got["tile"]))
        if name in ("face border", "3-face vertex", "north pole"):
            faces = sorted(set(int(t) // per_face for t in np.unique(got["tile"])))
            extra = " (faces %s)" % ", ".join(str(f) for f in faces)
            same = same and len(faces) >= (4 if name == "north pole" else 3)
        report("fill %s" % name, same and pos <= 1e-6 and mag <= 1e-6,
               "%d / %d stars (C++/ref) in %d tiles%s, G %.3f - %.3f, worst position %.2e arcsec, magnitude %.1e" % (
                   len(got), len(ref), tiles, extra, got["g"].min() if len(got) else 0, got["g"].max() if len(got) else 0,
                   pos, mag))


# Fields where exposures showed the tiles (Carina, North America, the Veil, the Rosette: dust at the scale of a
# tile) and one at the galactic pole.
BORDER_FIELDS = [("Carina", (161.265, -59.684)), ("North America", (314.75, 44.37)), ("Veil", (312.75, 30.67)),
                 ("Rosette", (97.98, 4.95)), ("galactic pole", gal2equ(0.0, 90.0))]


def check_borders(tool, deep, tmp):
    """The density step across tile borders against Poisson. For every pair of edge-sharing tiles of one face
    inside a 4.6 deg cone (a `widefield` frame), the fill stars with 12 <= G < 17.5 in the strip of width w (in
    tile widths) either side of the shared edge: z = (N_a - N_b) / sqrt(N_a + N_b), 1 in the rms for two draws of
    one density. `uniform` is what a fill uniform inside each tile gives from the same table (binomial draws of
    the two counts: the fill before 2026-12-12); `mid` is the same statistic on the two sides of each tile's own
    centre line, where nothing can step. A narrow strip (1/32 tile, 1.7 arcmin) sees only a step; a wide one
    (1/8) also sees the gradient the continuous density has there."""
    path = os.path.join(deep, "star_counts.bin")
    fill = star_fill.StarFill(path)
    out = os.path.join(tmp, "border.bin")
    nside = 1 << fill.level
    per_face = nside * nside
    rng = np.random.default_rng(20261212)
    lo, hi, rad = 12.0, 17.5, 4.6
    b0, b1 = int(round((lo - fill.mag0) / fill.dmag)), int(round((hi - fill.mag0) / fill.dmag))
    for name, (ra, dec) in BORDER_FIELDS:
        run(tool, "fill", path, repr(ra), repr(dec), rad, lo, hi, out)
        got = np.fromfile(out, DUMP)
        tile = got["tile"].astype(np.int64)
        face, fx, fy = hp.ang2fxy(got["ra"], got["dec"])
        _, fx0, fy0 = hp.nest2fxy(fill.level, tile, 0.0, 0.0)
        u = np.clip(fx * nside - fx0 * nside, 0.0, 1.0)
        v = np.clip(fy * nside - fy0 * nside, 0.0, 1.0)
        inside = hp.query_disc(fill.level, ra, dec, rad)
        cen = hp.unit(*hp.pix2ang(fill.level, inside))
        inside = inside[hp.sep_deg(cen, hp.unit(ra, dec)) <= rad - hp.tile_radius(fill.level)]   # whole in the cone
        slot = np.full(fill.npix, -1, np.int64)
        slot[inside] = np.arange(len(inside))
        table = fill.count[inside, b0:b1].sum(axis=1)
        text, ok = [], True
        for w in (1.0 / 32.0, 1.0 / 8.0):
            def strip(coord, a0, a1):
                m = (coord >= a0) & (coord < a1) & (slot[tile] >= 0)
                return np.bincount(slot[tile[m]], minlength=len(inside)).astype(np.float64)
            z_edge, z_uni, z_mid, step = [], [], [], []
            for coord, d in ((u, (1, 0)), (v, (0, 1))):
                nb = hp.neighbour(fill.level, inside, d[0], d[1])
                pair = (nb >= 0) & (nb // per_face == inside // per_face)
                pair &= slot[np.where(nb >= 0, nb, 0)] >= 0
                ia, ib = np.nonzero(pair)[0], slot[nb[pair]]
                na, nb_ = strip(coord, 1.0 - w, 1.0001)[ia], strip(coord, 0.0, w)[ib]
                z_edge.append((na - nb_) / np.sqrt(np.maximum(na + nb_, 1.0)))
                step.append(np.abs(na - nb_) / np.maximum(0.5 * (na + nb_), 1.0))
                ua, ub = rng.binomial(table[ia], w).astype(np.float64), rng.binomial(table[ib], w).astype(np.float64)
                z_uni.append((ua - ub) / np.sqrt(np.maximum(ua + ub, 1.0)))
                ma, mb = strip(coord, 0.5 - w, 0.5), strip(coord, 0.5, 0.5 + w)
                z_mid.append((ma - mb) / np.sqrt(np.maximum(ma + mb, 1.0)))
            z_edge, z_uni, z_mid, step = (np.concatenate(x) for x in (z_edge, z_uni, z_mid, step))
            r_edge, r_uni, r_mid = (float(np.sqrt(np.mean(x * x))) for x in (z_edge, z_uni, z_mid))
            text.append("w 1/%d: rms z %.2f (uniform %.2f, mid-tile %.2f), median step %.1f %%" % (
                round(1.0 / w), r_edge, r_uni, r_mid, 100.0 * float(np.median(step))))
            if w < 0.05:
                # 1 is Poisson; the limit leaves room for the gradient across a 1.7 arcmin strip and for the
                # scatter of the rms over ~140 pairs (0.06)
                ok = ok and r_edge < 1.3 and len(z_edge) >= 60
            else:
                ok = ok and r_edge < max(2.0, 0.35 * r_uni)
        report("fill borders %s" % name, ok, "%d stars, %d tiles, %d pairs; %s" % (
            len(got), len(inside), len(z_edge), "; ".join(text)))


def read_stars(path):
    with open(path) as f:
        head = f.readline().split()
        info = {head[i]: float(head[i + 1]) for i in range(1, len(head), 2)}
    a = np.loadtxt(path, ndmin=2) if os.path.getsize(path) > len(" ".join(head)) + 2 else np.zeros((0, 3))
    return info, a.reshape(-1, 3)


def check_dso(tool, tmp):
    import dso_check
    import dso_render as dr
    catalog = dr.CATALOG
    cat = dr.load_catalog()
    out = os.path.join(tmp, "dso.f32")
    txt = os.path.join(tmp, "stars.txt")
    for name in dso_check.OBJECTS:
        obj = dr.find(cat, name)
        k = obj["kind"]
        scale = float(2.0 * dr.field_radius(obj) / 700.0)
        r = dr.render(cat, obj, scale)
        if k == "oc":
            x, y, v = dr.open_cluster_stars(obj)
            run(tool, "dso-stars", catalog, name, 99, "-", 0, txt)
            info, a = read_stars(txt)
            same = len(a) == len(v)
            dpos = float(np.hypot(a[:, 0] - x, a[:, 1] - y).max()) if same else float("nan")
            dv = float(np.abs(a[:, 2] - v).max()) if same else float("nan")
            mag = -2.5 * math.log10(np.sum(10.0 ** (-0.4 * a[:, 2])))
            report("dso %s (oc)" % name, same and dpos < 1e-6 and dv < 1e-9 and abs(mag - obj["v"]) < 0.01,
                   "%d / %d stars, worst offset %.1e arcsec, V %.1e; sum V %.4f (catalogue %.2f; reference image %.4f)" % (
                       len(a), len(v), dpos, dv, mag, obj["v"], r["mag"]))
            continue
        n = r["n_px"]
        run(tool, "dso-render", catalog, name, repr(scale), n, out)
        # C++: row 0 at the top, west right. Reference: row 0 at the bottom (y up), x = east to the right.
        img = np.fromfile(out, "<f4").reshape(n, n)[::-1, ::-1].astype(np.float64)
        ref = r["flux"]
        mag = -2.5 * math.log10(img.sum())
        rms = float(np.sqrt(np.mean((img - ref) ** 2)) / ref.max())
        worst = float(np.abs(img - ref).max() / ref.max())
        report("dso %s (%s)" % (name, k), abs(mag - obj["v"]) <= 0.01 and abs(mag - r["mag"]) <= 0.01 and rms < 0.01,
               "%d px at %.3f\"/px: V %.4f (catalogue %.2f, reference %.4f), image RMS %.2e of peak, worst pixel %.2e" % (
                   n, scale, mag, obj["v"], r["mag"], rms, worst))
    # M13 resolved
    m13 = dr.find(cat, "M13")
    q = 1.0 - m13["gc"].get("ell", 0.0)
    for salt in (0, 3):
        res = dr.resolve_globular(cat, m13, 16.0, seed_salt=salt)
        run(tool, "dso-stars", catalog, "M13", 16, "-", salt, txt)
        info, a = read_stars(txt)
        same = len(a) == res["v"].size
        if same:
            # the reference's flattening turned by 90 degrees (see the docstring): east = x q, north = y / q
            dpos = float(np.hypot(a[:, 0] - res["x"] * q, a[:, 1] - res["y"] / q).max())
            dv = float(np.abs(a[:, 2] - res["v"]).max())
        else:
            dpos = dv = float("nan")
        total = 10.0 ** (-0.4 * m13["v"])
        drem = abs(info["remainder"] - res["remainder_flux"]) / total
        budget = abs(info["drawn"] + info["skipped"] + info["remainder"] - total) / total
        report("M13 resolved to V 16, salt %d" % salt, same and dpos < 1e-6 and dv < 1e-9 and drem < 1e-12 and budget < 1e-12,
               "%d / %d stars (LF %.0f), worst offset %.1e arcsec, V %.1e; remainder %.4f %% (ref %.4f %%); "
               "stars + remainder - total %.1e" % (len(a), res["v"].size, res["expected_count"], dpos, dv,
                                                    100 * info["remainder"] / total, 100 * res["remainder_flux"] / total,
                                                    budget))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--tool", default=os.path.join(ROOT, "build", "Release", "SkyTool.exe"))
    ap.add_argument("--deep", default=os.path.join(ROOT, "build", "star_cache", "deep"))
    ap.add_argument("--only", default="tiles,fill,borders,dso")
    ap.add_argument("--keep", action="store_true", help="keep the dump folder")
    a = ap.parse_args()
    if not os.path.exists(a.tool):
        sys.exit("build SkyTool first: cmake --build build --config Release --target SkyTool")
    tmp = tempfile.mkdtemp(prefix="sky_libs_")
    only = a.only.split(",")
    if "tiles" in only:
        check_tiles(a.tool, a.deep, tmp)
    if "fill" in only:
        check_fill(a.tool, a.deep, tmp)
    if "borders" in only:
        check_borders(a.tool, a.deep, tmp)
    if "dso" in only:
        check_dso(a.tool, tmp)
    if a.keep:
        print("dumps: " + tmp)
    else:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)
    print("FAIL: " + ", ".join(FAILS) if FAILS else "PASS")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
