#!/usr/bin/env python3
"""
check_star_tiles.py - the acceptance checks of the deep star catalogue. Prints numbers; exits 1 if a hard check
(cone == brute force, quantisation, named-star positions, fill determinism) fails.

    python tools/photo/check_star_tiles.py [--tiles build/star_cache/deep/star_tiles_g12.bin]
                                           [--counts build/star_cache/deep/star_counts.bin] [--no-network]

Needs the builder's products (tools/make_deep_star_catalog.py, then --counts). With the network it also asks the
Gaia archive for the direct per-magnitude counts of the three test fields (one cone query each, cached).

  1  totals and counts per magnitude against the archive's own counts
  2  20 bright named stars: Gaia position moved to J2000 against HYG, and the tile position against HYG
  3  three fields (galactic pole, plane, mid latitude): cone() == brute force over the source table;
     real + filled stars per half magnitude against the direct Gaia counts
  4  derived V and B-V against HYG's for the stars in both
  5  sizes and the read time of a 1-degree cone
  6  quantisation error, duplicates across the hand-over, fill determinism
"""
import argparse
import os
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import gaia_tap  # noqa: E402
import healpix as hp  # noqa: E402
import star_fill  # noqa: E402
import star_tiles as st  # noqa: E402

DEEP = gaia_tap.CACHE
FIELD_RADIUS = 1.5           # deg; the three test fields (--radius)
FAINT = 20.5


def gal2equ(l_deg, b_deg):
    """Galactic -> ICRS (deg): pole 192.85948, +27.12825, l of the celestial pole 122.93192."""
    l, b = np.radians(l_deg), np.radians(b_deg)
    ap, dp, lp = np.radians(192.85948), np.radians(27.12825), np.radians(122.93192)
    sd = np.sin(dp) * np.sin(b) + np.cos(dp) * np.cos(b) * np.cos(lp - l)
    a = ap + np.arctan2(np.cos(b) * np.sin(lp - l), np.cos(dp) * np.sin(b) - np.sin(dp) * np.cos(b) * np.cos(lp - l))
    return float(np.degrees(a) % 360.0), float(np.degrees(np.arcsin(sd)))


FIELDS = [("galactic pole  (b = +90)", gal2equ(0.0, 90.0)),
          ("galactic plane (l = 80, b = 0)", gal2equ(80.0, 0.0)),
          ("mid latitude   (l = 120, b = +30)", gal2equ(120.0, 30.0))]


def direct_counts(name, ra, dec, radius, network):
    """Half-magnitude histogram of G (bin b = floor(2 G)) of the Gaia sources in a cone, from the archive."""
    path = os.path.join(DEEP, f"check_cone_{ra:.4f}_{dec:+.4f}_{radius:g}.csv")
    if not os.path.exists(path):
        if not network:
            return None
        q = (f"SELECT FLOOR(phot_g_mean_mag * 2) AS mb, COUNT(*) AS n FROM {gaia_tap.TABLE} WHERE "
             f"1 = CONTAINS(POINT('ICRS', ra, dec), CIRCLE('ICRS', {ra!r}, {dec!r}, {radius!r})) GROUP BY mb")
        text = gaia_tap.tap_sync(q)
        with open(path, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
    h = np.zeros(64, np.int64)
    with open(path, encoding="ascii") as f:
        for line in f.read().splitlines()[1:]:
            k, n = line.split(",")
            if k:
                h[int(float(k))] = int(n)
    return h


def main():
    global FIELD_RADIUS
    ap = argparse.ArgumentParser()
    ap.add_argument("--tiles", default=os.path.join(DEEP, "star_tiles_g12.bin"))
    ap.add_argument("--counts", default=os.path.join(DEEP, "star_counts.bin"))
    ap.add_argument("--no-network", action="store_true")
    ap.add_argument("--radius", type=float, default=FIELD_RADIUS, help="radius of the test fields, deg")
    a = ap.parse_args()
    FIELD_RADIUS = a.radius
    fails = []
    cat = st.StarTiles(a.tiles)
    z = np.load(os.path.splitext(a.tiles)[0] + ".src.npz", allow_pickle=False)
    src, hyg = z["src"], z["hyg"]
    lim = cat.limit_g
    print(f"== {os.path.relpath(a.tiles, ROOT)}: {cat.count} stars, G < {lim:g}, level {cat.level}, "
          f"hand-over V {cat.handover_v:g}")
    print("merge:", ", ".join(z["stats"]))

    # ---------------------------------------------------------------- 1 totals
    print("\n== 1. counts per magnitude (G), tier against the Gaia archive")
    raw_path = os.path.join(DEEP, "gaia_counts_l6.npz")
    raw = np.load(raw_path) if os.path.exists(raw_path) else None
    is_hyg = (src["flags"] & st.FLAG_HYG) != 0
    print("   G bin     tier   of which HYG   Gaia archive (all sources, count cube)")
    for m in range(-2, int(np.ceil(lim))):
        sel = (src["g"] >= m) & (src["g"] < m + 1)
        if not sel.any():
            continue
        ref = ""
        if raw is not None and m >= 0:
            ref = str(int(raw["n"][:, 2 * m:2 * m + 2].sum()))
        print(f"   {m:3d}..{m + 1:<3d} {int(sel.sum()):8d} {int((sel & is_hyg).sum()):8d}        {ref}")
    if raw is not None:
        tot = int(raw["n"].sum()) + int(raw["nomag"])
        print(f"   count cube: {int(raw['n'].sum())} sources with G + {int(raw['nomag'])} without = {tot} "
              f"(Gaia DR3 published: 1,811,709,771 sources, 1,806,254,432 with G)")
        print(f"   count cube, G < {lim:g}: {int(raw['n'][:, :int(2 * lim)].sum())};  tier: {cat.count} "
              f"({int(is_hyg.sum())} from HYG)")
    print("   cumulative V of the tier: " + ", ".join(
        f"V<{m}: {int((src['v'] < m).sum())}" for m in range(6, int(lim) + 1)))
    print("   published: Hipparcos 118,218 stars (complete to V 7.3-9); Tycho-2 2,539,913 stars (99 % complete "
          "to V ~11.0, 90 % to V ~11.5)")

    # ---------------------------------------------------------------- 2 named stars
    print("\n== 2. named stars: tile position against HYG (J2000.0), and Gaia moved 2016.0 -> J2000.0 against HYG")
    matched = np.isfinite(z["hyg_match_sep"])
    kept = z["hyg_kept"]
    nopm_match = (z["hyg_match_flags"] & st.FLAG_NO_PM) != 0
    pm_tot = np.hypot(hyg["pmra"], hyg["pmdec"])

    def star_table(title, rows):
        print(f"   -- {title}")
        worst_t, worst_g = 0.0, 0.0
        for i in rows:
            h = hyg[i]
            near = cat.cone(float(h["ra"]), float(h["dec"]), 5.0 / 3600.0)
            hu = hp.unit(h["ra"], h["dec"])
            ts = float((hp.sep_deg(hp.unit(near["ra"], near["dec"]), hu) * 3600.0).min()) if len(near) else 99.0
            gs = float(hp.sep_deg(hp.unit(z["hyg_match_ra"][i], z["hyg_match_dec"][i]), hu) * 3600.0)
            worst_t = max(worst_t, ts)
            if not nopm_match[i]:
                worst_g = max(worst_g, gs)
            label = h["name"] if h["name"] else f"HIP {h['hip']}"
            print(f"      {label:<20s} V {h['v']:5.2f}  pm {pm_tot[i]:7.1f} mas/yr   tile-HYG {ts:6.3f}\"   "
                  f"Gaia-HYG {gs:6.3f}\"{'  (Gaia has no proper motion)' if nopm_match[i] else ''}   "
                  f"tile takes {'HYG' if kept[i] else 'Gaia'}")
        print(f"      worst: tile-HYG {worst_t:.3f}\" (limit 1\"); Gaia-HYG where Gaia has a proper motion "
              f"{worst_g:.3f}\"")
        return worst_t

    named = np.flatnonzero((hyg["name"] != "") & matched)
    w1 = star_table("the 20 brightest named stars Gaia also has (the tile takes them from HYG)",
                    named[np.argsort(hyg["v"][named])][:20])
    with np.errstate(invalid="ignore"):
        in_tier = z["hyg_match_g"] < lim
    from_gaia = np.flatnonzero(matched & ~kept & in_tier & (hyg["hip"] > 0))   # Hipparcos only: HYG's other
    #                                                          positions (Gliese) are 5-15" off, no reference
    ng = from_gaia[hyg["name"][from_gaia] != ""]
    ng = ng[np.argsort(-pm_tot[ng])][:10]
    fast = from_gaia[np.argsort(-pm_tot[from_gaia])]
    fast = [i for i in fast if i not in set(ng.tolist())][:20 - len(ng)]
    w2 = star_table("20 Hipparcos stars the tile takes from Gaia: named ones, then the fastest",
                    list(ng) + list(fast))
    if w1 > 1.0 or w2 > 1.0:
        fails.append("named-star positions")
    ms = z["hyg_match_sep"]
    ms = ms[np.isfinite(ms)]
    print(f"   all {len(ms)} HYG-Gaia matches: median {np.median(ms):.4f}\", 95 % {np.percentile(ms, 95):.3f}\", "
          f"99 % {np.percentile(ms, 99):.3f}\", over 1\": {int((ms > 1.0).sum())}")

    # ---------------------------------------------------------------- 3 fields
    print(f"\n== 3. test fields, radius {FIELD_RADIUS:g} deg")
    su = hp.unit(src["ra"], src["dec"])
    fill = star_fill.StarFill(a.counts) if os.path.exists(a.counts) else None
    edge_tol = 0.1 / 3600.0
    for name, (ra, dec) in FIELDS:
        print(f"   -- {name}: ra {ra:.4f}, dec {dec:+.4f}")
        sep = hp.sep_deg(su, hp.unit(ra, dec))
        for limit in (99.0, 11.0, 9.3, 7.0):
            got = cat.cone(ra, dec, FIELD_RADIUS, limit)
            gq = np.floor((src["g"].astype(np.float64) - st.MAG_OFFSET) / st.MAG_SCALE + 1e-6)
            lq = np.floor((min(limit, 60.0) - st.MAG_OFFSET) / st.MAG_SCALE + 0.5)
            want = np.flatnonzero((sep <= FIELD_RADIUS) & (gq < lq))
            diff = np.setxor1d(got["index"], want)
            at_edge = int((np.abs(sep[diff] - FIELD_RADIUS) < edge_tol).sum()) if len(diff) else 0
            ok = len(diff) == at_edge
            print(f"      G < {limit:5.1f}: cone {len(got):6d}, brute force {len(want):6d}, differ {len(diff)} "
                  f"(all within 0.1\" of the edge: {at_edge}); {cat.tiles_read} tiles, {cat.records_read} "
                  f"records read  {'OK' if ok else 'FAIL'}")
            if not ok:
                fails.append(f"cone vs brute force, {name}")
        if fill is None:
            print("      (no count table: fill check skipped)")
            continue
        direct = direct_counts(name, ra, dec, FIELD_RADIUS, not a.no_network)
        real = cat.cone(ra, dec, FIELD_RADIUS)
        real = real[src["source_id"][real["index"]] != 0]    # stars with a Gaia G (not the HYG-only ones)
        t0 = time.perf_counter()
        fs = fill.cone(ra, dec, FIELD_RADIUS, lim, FAINT)
        tfill = time.perf_counter() - t0
        if len(fs) and (fs["g"].min() < lim or len(real) and real["g"].max() >= lim):
            fails.append(f"magnitude overlap, {name}")
        area = 2.0 * np.pi * (1.0 - np.cos(np.radians(FIELD_RADIUS))) * (180.0 / np.pi) ** 2
        print(f"      real {len(real)} (max G {real['g'].max():.3f}) + fill {len(fs)} (min G {fs['g'].min():.3f}, "
              f"{tfill:.2f} s to generate), area {area:.3f} deg^2")
        if direct is None:
            print("      (no direct counts: --no-network and no cache)")
            continue
        print("      G bin        real  fill   model/deg^2   Gaia/deg^2   ratio   (1/sqrt(N))")
        worst, wbin, nbad = 0.0, "", 0
        for b in range(int(2 * 8), int(2 * FAINT)):
            lo = 0.5 * b
            nr = int(((real["g"] >= lo) & (real["g"] < lo + 0.5)).sum())
            nf = int(((fs["g"] >= lo) & (fs["g"] < lo + 0.5)).sum())
            nd = int(direct[b])
            ratio = (nr + nf) / nd if nd else float("nan")
            print(f"      {lo:4.1f}..{lo + 0.5:<4.1f} {nr:7d} {nf:7d} {(nr + nf) / area:11.2f} {nd / area:11.2f} "
                  f"{ratio:8.3f}   ({1.0 / np.sqrt(max(nd, 1)):.3f})")
            if nd and abs(ratio - 1.0) > 0.10:
                nbad += 1
            if nd and abs(ratio - 1.0) > worst:
                worst, wbin = abs(ratio - 1.0), f"{lo:g}"
        tot_m = len(real[real["g"] >= 8.0]) + len(fs)
        tot_d = int(direct[16:int(2 * FAINT)].sum())
        print(f"      worst bin: {worst * 100:.1f} % at G {wbin}; bins beyond 10 %: {nbad}; "
              f"total 8..{FAINT:g}: model {tot_m}, Gaia {tot_d}, ratio {tot_m / max(tot_d, 1):.4f}")

    # ---------------------------------------------------------------- 4 photometry
    print("\n== 4. derived V (from G, BP-RP) against HYG's V, stars in both")
    dv = z["hyg_match_v"] - hyg["v"]
    dbv = z["hyg_match_bv"] - hyg["bv"]
    mf = z["hyg_match_flags"]
    okc = np.isfinite(dv) & ((mf & (st.FLAG_NO_COLOUR | st.FLAG_V_EXTRAP)) == 0)

    def line(label, sel, d):
        d = d[sel]
        if len(d) == 0:
            return
        med = np.median(d)
        print(f"   {label:<34s} n {len(d):6d}  mean {d.mean():+.4f}  median {med:+.4f}  rms {d.std():.4f}  "
              f"robust sigma {1.4826 * np.median(np.abs(d - med)):.4f}")
    line("V, all matches", okc, dv)
    for lo, hi in ((-2, 4), (4, 6), (6, 8), (8, 10), (10, 13)):
        line(f"V, HYG V {lo}..{hi}", okc & (hyg["v"] >= lo) & (hyg["v"] < hi), dv)
    line("V, Gaia G < 6 (saturated)", okc & (z["hyg_match_g"] < 6.0), dv)
    line("B-V, all matches", okc & (hyg["bv"] != 0.65), dbv)
    line("B-V, BP-RP in the dwarf range", okc & (hyg["bv"] != 0.65) & ((mf & st.FLAG_BV_GIANT) == 0), dbv)
    line("B-V, giants-only range (flag 4)", okc & (hyg["bv"] != 0.65) & ((mf & st.FLAG_BV_GIANT) != 0), dbv)
    fl = src["flags"]
    print("   flags in the tier: " + ", ".join(f"{n} {int((fl & b != 0).sum())}" for n, b in (
        ("HYG", 1), ("V extrapolated", 2), ("B-V giants-only", 4), ("no colour", 8), ("no proper motion", 16))))

    # ---------------------------------------------------------------- 5 sizes, timing
    print("\n== 5. sizes and read time")
    for name in sorted(os.listdir(DEEP)):
        if name.startswith("star_tiles_g") and name.endswith(".bin") or name == "star_counts.bin":
            print(f"   {name:<28s} {os.path.getsize(os.path.join(DEEP, name)) / 1e6:8.2f} MB")
    if raw is not None:
        cumn = np.cumsum(raw["n"].sum(axis=0))
        table = 64 + 4 * (cat.npix + 1)
        for m in (10, 11, 12, 13, 14, 15, 16):
            n = int(cumn[2 * m - 1])
            bins = max(1, m - 6)
            print(f"   estimate G < {m}: {n:10d} Gaia sources x 16 B + tables = "
                  f"{(n * 16 + table + 4 * cat.npix * bins) / 1e6:8.1f} MB")
    for name, (ra, dec) in FIELDS:
        ts = []
        for _ in range(20):
            t0 = time.perf_counter()
            got = cat.cone(ra, dec, 1.0)
            ts.append(time.perf_counter() - t0)
        t0 = time.perf_counter()
        fresh = st.StarTiles(a.tiles)
        topen = time.perf_counter() - t0
        fresh.close()
        print(f"   1-deg cone, {name}: {len(got)} stars, {cat.tiles_read} tiles, {cat.records_read} records "
              f"({cat.records_read * 16 / 1024:.0f} KB); median {np.median(ts) * 1e3:.2f} ms, min "
              f"{np.min(ts) * 1e3:.2f} ms (numpy reference; open + tables {topen * 1e3:.1f} ms)")

    # ---------------------------------------------------------------- 6 quantisation, duplicates, determinism
    print("\n== 6. quantisation, duplicates, fill determinism")
    pix = hp.ang2pix(cat.level, src["ra"], src["dec"])
    cat.f.seek(cat.data_offset)
    rec = np.frombuffer(cat.f.read(cat.count * 16), st.RECORD)
    tile = np.repeat(np.arange(cat.npix), np.diff(cat.first))
    ra, dec = st.decode_positions(cat.level, tile, rec["x"], rec["y"])
    err = hp.sep_deg(hp.unit(ra, dec), su) * 3600.0
    print(f"   position round trip: max {err.max():.4f}\", rms {np.sqrt((err ** 2).mean()):.4f}\"; "
          f"tile index agrees with ang2pix for {int((pix == tile).sum())}/{cat.count}")
    if err.max() > 0.06 or (pix != tile).any():
        fails.append("quantisation")
    order_ok = bool(np.all((np.diff(rec["g"].astype(np.int64)) >= 0) | (np.diff(tile) > 0)))
    print(f"   brightest-first inside every tile: {order_ok};  G error max "
          f"{np.abs(rec['g'] * st.MAG_SCALE + st.MAG_OFFSET - src['g']).max():.5f} mag (floored); "
          f"stored G max {rec['g'].max() * st.MAG_SCALE + st.MAG_OFFSET:.3f} < {lim:g}")
    if rec["g"].max() * st.MAG_SCALE + st.MAG_OFFSET >= lim:
        fails.append("a stored G at or above the limit")
    if not order_ok:
        fails.append("tile order")
    # Duplicates across the hand-over. A matched HYG star's Gaia entry is written once by construction, so a
    # duplicate can only be an HYG star kept as "not in Gaia" whose Gaia entry is in the tier after all: a Gaia
    # star of the same brightness close by. True pairs of near-equal stars show up here too; they are listed.
    from scipy.spatial import cKDTree
    lone = np.flatnonzero(kept & ~matched)
    gaia_rows = np.flatnonzero((src["flags"] & st.FLAG_HYG) == 0)
    tree = cKDTree(su[gaia_rows])
    hu = hp.unit(hyg["ra"][lone], hyg["dec"][lone])
    claimed = cKDTree(hp.unit(z["hyg_match_ra"][matched], z["hyg_match_dec"][matched]))
    sus, partners = [], 0
    for k, c in enumerate(tree.query_ball_point(hu, 2.0 * np.sin(np.radians(40.0 / 3600.0) / 2.0))):
        for j in c:
            r = gaia_rows[j]
            dv = float(src["v"][r] - hyg["v"][lone[k]])
            if abs(dv) < 0.75:
                if claimed.query(su[r])[0] < 1e-8:           # that Gaia star is another HYG star's match
                    partners += 1
                else:
                    sus.append((float(hp.sep_deg(su[r], hu[k]) * 3600.0), dv, lone[k]))
    print(f"   HYG stars kept as 'not in Gaia': {len(lone)} ({int((hyg['v'][lone] <= cat.handover_v).sum())} to V "
          f"{cat.handover_v:g}, {int((hyg['v'][lone] > cat.handover_v).sum())} fainter). With a Gaia star within "
          f"40\" and 0.75 mag in V: {partners} where that star is another HYG star's match (a real pair), "
          f"{len(sus)} otherwise (duplicate suspects)")
    for sep, dv, i in sorted(sus)[:12]:
        h = hyg[i]
        print(f"      {(h['name'] or 'HIP ' + str(h['hip'])):<18s} V {h['v']:5.2f}  pm {pm_tot[i]:7.1f} mas/yr  "
              f"Gaia star at {sep:5.1f}\", dV {dv:+.2f}")
    if len(sus) > 12:
        fails.append("duplicates across the hand-over")
    b = np.flatnonzero(src["g"] < 9.5)
    pairs = cKDTree(su[b]).query_pairs(2.0 * np.sin(np.radians(3.0 / 3600.0) / 2.0), output_type="ndarray")
    mixed = ((src["flags"][b[pairs[:, 0]]] ^ src["flags"][b[pairs[:, 1]]]) & st.FLAG_HYG) != 0 if len(pairs) else []
    print(f"   pairs within 3\" among stars with G < 9.5: {len(pairs)} (binaries Gaia resolves), "
          f"{int(np.sum(mixed))} of them one HYG star + the Gaia companion of its (dropped) match")
    if fill is not None:
        ra, dec = FIELDS[2][1]
        f1 = fill.cone(ra, dec, 0.6, lim, 18.0)
        f2 = fill.cone(ra, dec, 0.6, lim, 18.0)
        same = len(f1) == len(f2) and bool(np.all(f1 == f2))
        # a field centred on a tile corner (four tiles meet), against a wider field around a point nearby
        cra, cdec = hp.pix2ang(fill.level, hp.ang2pix(fill.level, ra, dec), 0.0, 0.0)
        cra, cdec = float(cra[0]), float(cdec[0])
        fa = fill.cone(cra, cdec, 0.3, lim, 18.0)
        fb = fill.cone(cra + 0.2, cdec + 0.1, 0.8, lim, 18.0)
        fb = fb[hp.sep_deg(hp.unit(fb["ra"], fb["dec"]), hp.unit(cra, cdec)) <= 0.3]
        ka = np.sort(fa, order=["tile", "index"])
        kb = np.sort(fb, order=["tile", "index"])
        agree = len(ka) == len(kb) and bool(np.all(ka == kb))
        print(f"   fill: same call twice identical: {same} ({len(f1)} stars); field on a tile corner "
              f"({len(np.unique(fa['tile']))} tiles, {len(fa)} stars) identical inside a wider, offset field: {agree}")
        if not (same and agree):
            fails.append("fill determinism")
    print("\nRESULT:", "all hard checks pass" if not fails else "FAILED: " + "; ".join(fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
