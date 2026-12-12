#!/usr/bin/env python3
"""
check_sky_libs.py - the C++ sky libraries (src/photo/StarTiles.cpp, DsoModel.cpp, through SkyTool) against the
Python references (star_tiles.py, star_fill.py, dso_render.py).

    cmake --build build --config Release --target SkyTool
    python tools/photo/check_sky_libs.py --deep build/star_cache/deep [--tool build/Release/SkyTool.exe]
                                         [--only tiles,fill,dso] [--keep]

  tiles  SkyTool cone = StarTiles.cone on the G 12 tier: the three fields of check_star_tiles.py, four limits,
         J2000 and epoch 2040: the same stars (tile, record), positions within 1e-6 arcsec, magnitudes equal.
  fill   SkyTool fill = StarFill.cone: a pole field, a plane field, a field on a corner where four tiles meet:
         the same stars (tile, bin, i), positions within 1e-6 arcsec, magnitudes within 1e-6; mix(1) = the
         constant of STAR_TILES_FORMAT.md.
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
    cases = [("pole", FIELDS[0][1], 0.40, 12.0, 20.5), ("plane", FIELDS[1][1], 0.25, 12.0, 20.5),
             ("4-tile corner", (cra, cdec), 0.30, 12.0, 20.5), ("plane, limits inside bins", FIELDS[1][1], 0.2, 13.2, 17.3)]
    for name, (ra, dec), rad, lo, hi in cases:
        ref = fill.cone(ra, dec, rad, lo, hi)
        run(tool, "fill", path, repr(ra), repr(dec), rad, lo, hi, out)
        got = np.fromfile(out, DUMP)
        same, pos, mag = compare_stars(ref, got, 1e-6)
        extra = " (%d tiles around the corner)" % len(around) if "corner" in name else ""
        tiles = len(np.unique(got["tile"]))
        report("fill %s" % name, same and pos <= 1e-6 and mag <= 1e-6,
               "%d / %d stars (C++/ref) in %d tiles%s, G %.3f - %.3f, worst position %.2e arcsec, magnitude %.1e" % (
                   len(got), len(ref), tiles, extra, got["g"].min() if len(got) else 0, got["g"].max() if len(got) else 0,
                   pos, mag))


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
    ap.add_argument("--only", default="tiles,fill,dso")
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
