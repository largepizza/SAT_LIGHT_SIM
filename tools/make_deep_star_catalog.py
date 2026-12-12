#!/usr/bin/env python3
"""
make_deep_star_catalog.py - builds the deep star catalogue of the telescope / photo mode: sky tiles of real
stars ('SLST') and the star-count table that fills in the stars fainter than them ('SLSN').

    python tools/make_deep_star_catalog.py                 # G < 12 tier: 3.09 M stars, 50.8 MB
    python tools/make_deep_star_catalog.py --limit 11      # a shallower tier (reuses a deeper download)
    python tools/make_deep_star_catalog.py --counts        # the faint-star count table (star_counts.bin)
    python tools/make_deep_star_catalog.py --region "192.86,27.13,3;306.2,39.5,3"   # cones only (a test build)

Output: build/star_cache/deep/star_tiles_g<limit>.bin (+ .src.npz, the unquantised source table in file order,
for tools/photo/check_star_tiles.py) and build/star_cache/deep/star_counts.bin. Nothing here is committed: the
download cache and the products live under the gitignored build/star_cache/deep/. The first run downloads
(tools/photo/gaia_tap.py; measured 2026-12 on 4 connections: the count cube ~230 queries / 8 min, which also
plans the star download; the G < 12 stars 318 queries / 9 min, 235 MB of CSV). Then a build takes ~10 s.
Check the result with tools/photo/check_star_tiles.py.

Sources
  Gaia DR3 (ESA/Gaia/DPAC, CC BY-SA 3.0 IGO; acknowledgement text in tools/photo/gaia_tap.py), table
    gaiadr3.gaia_source_lite of the ESA Gaia Archive TAP service: source_id, ra, dec (ICRS, epoch 2016.0),
    pmra, pmdec, phot_g_mean_mag, bp_rp for every source with G < limit.
  HYG v4.1 (Astronomy Nexus, CC BY-SA 4.0; Hipparcos + Yale BSC + Gliese), the same CSV and cache
    (build/star_cache/hyg.csv) as tools/make_star_catalog.py: the bright end, where Gaia is incomplete.
    Its right ascensions carry an epoch-propagation error that load_hyg() corrects (see there).

What a star goes through
  1. Epoch. Gaia positions are moved from 2016.0 to J2000.0 with the Gaia proper motion (star_tiles.propagate:
     on the sphere, no radial velocity). A source without one (2-parameter solution) stays put, FLAG_NO_PM.
  2. Photometry. V and B-V from G and BP-RP with the Gaia DR3 relations (documentation 5.5.1, Table 5.9; quoted
     with their validity ranges in star_tiles.py). Colours outside a range are clamped and flagged.
  3. Hand-over. HYG stars are matched to Gaia at BOTH epochs: at J2000.0 (Gaia moved back with Gaia's proper
     motion) and at 2016.0 (HYG moved forward with Hipparcos' proper motion). The second is what finds the
     bright stars: Gaia has no proper motion for 906 of its G < 8 sources and a wrong one for some G < 4 stars,
     so their J2000 positions are off by up to 36 arcsec. A match is the nearest Gaia star within 3 arcsec (at
     either epoch) whose derived V is within 1 mag of HYG's, or within 1 arcsec and 3 mag (variables). A HYG
     star still unmatched takes the nearest unclaimed Gaia star within 15 arcsec (or 10 years of its own
     motion, to 40 arcsec) and 0.75 mag: Hipparcos binaries and the few stars HYG has from other lists. Then
        HYG star with V <= --handover (default 7.0)  -> kept from HYG; its Gaia match is dropped
        HYG star matched to a Gaia source that has
          no proper motion, at any magnitude         -> kept from HYG (it has the motion); the Gaia one dropped
        HYG star fainter than that, matched          -> dropped; the Gaia star carries it
        HYG star fainter than that, NOT matched      -> kept from HYG if it is a Hipparcos star with derived
                                                        G < limit (a star Gaia does not have)
        every Gaia star not dropped above            -> kept
     A HYG star whose Gaia G is just past the limit would look like "not in Gaia" and be kept beside the
     fill's copy of it; a tier cut from a deeper download (--limit 11 from the G < 12 cache) is matched
     against Gaia one magnitude past its limit, which removes those. The deepest tier has ~77 such candidates.
     so a matched pair is written once and an unmatched star from either side is never lost. A HYG star
     keeps the G of its Gaia match; one without a match gets a G from V and B-V (the inverse relation of
     Table 5.9), so that one magnitude orders the whole file and every stored G is below the limit.
  4. Tiles. HEALPix nested at --level (default 6: 49,152 tiles of 0.84 deg^2), sorted by G inside a tile.

Format 'SLST' v1 (little-endian; the full text is tools/photo/STAR_TILES_FORMAT.md)
  header, 64 bytes
     char magic[4] 'SLST'; u32 version (1); u32 level; u32 npix (12 * 4^level); u32 stars; u32 recordBytes (16)
     u32 indexBins (K); f32 indexMag0; f32 indexDmag; f32 limitG; f32 handoverV; f32 epoch (2000.0)
     f32 tileRadiusDeg (bounding radius of any tile about its centre); f32 magOffset (-2.0)
     f32 pmUnitMas (0.5); u32 reserved
  u32 first[npix + 1]      index of a tile's first star; tile t holds stars first[t] .. first[t+1]-1
  u32 cum[npix][K]         cum[t][k] = stars of tile t with G < indexMag0 + k * indexDmag  (a prefix length)
  stars x 16-byte records, tile after tile, inside a tile by increasing G (brightest first):
     u16 x, y              position in the tile: face coords fx = (ix + (x + 0.5) / 65536) / nside, same for y
                           (ix, iy = the de-interleaved even / odd bits of the nested index inside its face)
     u16 g, v              G (floored) and Johnson V (rounded): mag = count * 0.001 + magOffset
     i16 bv                Johnson B-V, 0.001 mag
     i16 pmra, pmdec       proper motion, pmUnitMas per count (pmra includes cos dec), for epochs other than J2000
     u16 flags             1 from HYG, 2 V extrapolated, 4 B-V from the giants-only range, 8 no colour,
                           16 no proper motion (32 = a filled star, never in a file)

Format 'SLSN' v1, the count table
  header, 32 bytes: 'SLSN'; u32 version (1); u32 level; u32 npix; u32 bins; f32 mag0; f32 dmag (0.5); u32 reserved
  u32 count[npix][bins]    Gaia DR3 sources of the tile with mag0 + b * dmag <= G < mag0 + (b + 1) * dmag
  u8 colMean[npix][bins]   mean BP-RP of those = value * 0.02 - 0.5
  u8 colSigma[npix][bins]  rms scatter of BP-RP = value * 0.01
"""
import argparse
import csv
import os
import struct
import sys
import time
import urllib.request

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(HERE, "photo"))
import gaia_tap  # noqa: E402
import healpix as hp  # noqa: E402
import star_tiles as st  # noqa: E402

HYG_URL = "https://raw.githubusercontent.com/astronexus/HYG-Database/main/hyg/CURRENT/hygdata_v41.csv"
HYG_CACHE = os.path.join(ROOT, "build", "star_cache", "hyg.csv")
DEEP = gaia_tap.CACHE

INDEX_MAG0 = 6.0
INDEX_DMAG = 1.0
COUNTS_MAG0 = 8.0        # the count table covers G 8 .. 21 in half magnitudes
COUNTS_BINS = 26
COUNTS_MAGIC = b"SLSN"

MATCH_ARCSEC = 3.0       # HYG <-> Gaia: within this and MATCH_DV mag ...
MATCH_DV = 1.0
TIGHT_ARCSEC = 1.0       # ... or within this and TIGHT_DV mag (large-amplitude variables)
TIGHT_DV = 3.0
MATCH_MARGIN = 1.0       # a shallower tier cut from a deeper download matches HYG against this much more
WIDE_ARCSEC = 15.0       # second pass, unmatched HYG stars only: this far (or 10 yr of motion, to WIDE_MAX) ...
WIDE_MAX_ARCSEC = 40.0
WIDE_DV = 0.75           # ... and this close in V, and not another HYG star's match


HIP_EPOCH = 1991.25


def load_hyg():
    """HYG as arrays: id, hip, ra, dec (deg, J2000.0), pmra, pmdec (mas/yr), v, bv, name.

    HYG's right ascensions are corrected here. HYG moved the Hipparcos positions from 1991.25 to 2000.0 by adding
    pmra * 8.75 yr to RA as if pmra were a coordinate rate, but Hipparcos' pmra is mu_alpha * cos(dec): the RA
    is short by pmra * 8.75 * (1 / cos(dec) - 1), which is pmra * 8.75 * (1 - cos(dec)) on the sky (Dec is
    right). Epsilon Indi (3.96 "/yr, dec -56.8): HYG 22h03m19.750s, ICRS epoch-2000 22h03m21.658s, the formula
    gives +1.905 s. 61 Cyg A: 8.0" predicted, 8.0" seen. With the correction the HYG-Gaia separations of the
    fastest stars drop from up to 28" to under 1" (tools/photo/check_star_tiles.py, check 2)."""
    if not os.path.exists(HYG_CACHE):
        os.makedirs(os.path.dirname(HYG_CACHE), exist_ok=True)
        print("downloading", HYG_URL)
        urllib.request.urlretrieve(HYG_URL, HYG_CACHE)
    rows = []
    with open(HYG_CACHE, encoding="utf-8") as f:
        for r in csv.DictReader(f):
            if r["id"] == "0":
                continue                         # Sol
            try:
                m = float(r["mag"])
            except ValueError:
                continue

            def num(key, default):
                try:
                    return float(r[key])
                except (ValueError, KeyError):
                    return default
            rows.append((int(r["id"]), int(r["hip"]) if r["hip"] else 0, float(r["ra"]) * 15.0, float(r["dec"]),
                         num("pmra", 0.0), num("pmdec", 0.0), m, num("ci", 0.65), r["proper"]))
    dt = np.dtype([("id", "i4"), ("hip", "i4"), ("ra", "f8"), ("dec", "f8"), ("pmra", "f4"), ("pmdec", "f4"),
                   ("v", "f4"), ("bv", "f4"), ("name", "U24")])
    h = np.array(rows, dt)
    hip = h["hip"] > 0
    h["ra"][hip] = (h["ra"][hip] + h["pmra"][hip] / 3.6e6 * (2000.0 - HIP_EPOCH) *
                    (1.0 / np.cos(np.radians(h["dec"][hip])) - 1.0)) % 360.0
    return h


def gaia_at_j2000(limit, region=None):
    """Gaia stars with G < limit: J2000 position, derived V / B-V, flags."""
    g = None
    if not region:                               # a deeper cached download serves a shallower tier
        for name in sorted(os.listdir(DEEP)) if os.path.isdir(DEEP) else []:
            if name.startswith("gaia_g") and name.endswith(".npy") and "region" not in name:
                try:
                    have = float(name[6:-4])
                except ValueError:
                    continue
                if have >= limit:
                    g = np.load(os.path.join(DEEP, name))
                    g = g[g["g"] < limit + MATCH_MARGIN]     # the extra magnitude serves the match only
                    break
    if g is None:
        if not gaia_tap.counts_cached():
            gaia_tap.fetch_counts()              # the count cube plans the star chunks (no wasted timeouts)
        g = gaia_tap.fetch_stars(limit, region)
    ra, dec = st.propagate(g["ra"], g["dec"], g["pmra"], g["pmdec"], 2000.0 - gaia_tap.GAIA_EPOCH)
    v, bv, flags = st.gaia_to_johnson(g["g"], g["bp_rp"])
    nopm = ~np.isfinite(g["pmra"]) | ~np.isfinite(g["pmdec"])
    flags[nopm] |= st.FLAG_NO_PM
    out = np.zeros(len(g), GAIA_SRC)
    out["ra"], out["dec"], out["g"], out["v"], out["bv"] = ra, dec, g["g"], v, bv
    out["ra16"], out["dec16"] = g["ra"], g["dec"]
    out["pmra"] = np.nan_to_num(g["pmra"])
    out["pmdec"] = np.nan_to_num(g["pmdec"])
    out["flags"] = flags
    out["source_id"] = g["source_id"]
    return out


SRC = np.dtype([("ra", "f8"), ("dec", "f8"), ("g", "f4"), ("v", "f4"), ("bv", "f4"), ("pmra", "f4"),
                ("pmdec", "f4"), ("flags", "u2"), ("source_id", "i8"), ("hyg_id", "i4")])
GAIA_SRC = np.dtype(SRC.descr + [("ra16", "f8"), ("dec16", "f8")])


def merge(gaia, hyg, limit, handover, region=None, log=print):
    """The hand-over (module docstring, step 3). Returns (merged SRC array, statistics dict)."""
    from scipy.spatial import cKDTree
    if region:
        c = hp.unit(hyg["ra"], hyg["dec"])
        inside = np.zeros(len(hyg), bool)
        for ra, dec, rad in region:
            inside |= hp.sep_deg(c, hp.unit(ra, dec)) <= rad
        hyg = hyg[inside]
    hg = hyg["v"] + st.g_minus_v_from_bv(hyg["bv"].astype(np.float64))      # derived G of the HYG stars
    gu = hp.unit(gaia["ra"], gaia["dec"])                    # Gaia at J2000.0 (its own proper motion)
    hu = hp.unit(hyg["ra"], hyg["dec"])
    gu16 = hp.unit(gaia["ra16"], gaia["dec16"])              # Gaia as observed, 2016.0
    hu16 = hp.unit(*st.propagate(hyg["ra"], hyg["dec"], hyg["pmra"], hyg["pmdec"], gaia_tap.GAIA_EPOCH - 2000.0))
    chord = 2.0 * np.sin(np.radians(MATCH_ARCSEC / 3600.0) / 2.0)
    cand = cKDTree(gu).query_ball_point(hu, chord)
    cand16 = cKDTree(gu16).query_ball_point(hu16, chord)
    match = np.full(len(hyg), -1, np.int64)
    msep = np.full(len(hyg), np.nan)
    for i in range(len(hyg)):
        if not cand[i] and not cand16[i]:
            continue
        c = np.array(sorted(set(cand[i]) | set(cand16[i])))
        sep = np.minimum(hp.sep_deg(gu[c], hu[i]), hp.sep_deg(gu16[c], hu16[i])) * 3600.0
        dv = np.abs(gaia["v"][c] - hyg["v"][i])
        ok = (dv < MATCH_DV) | ((sep < TIGHT_ARCSEC) & (dv < TIGHT_DV))
        if ok.any():
            j = np.argmin(np.where(ok, sep, 1e9))
            match[i] = c[j]
            msep[i] = sep[j]
    # Second pass, for the HYG stars still without a match: positions that are simply worse (binaries whose
    # Hipparcos motion is an orbit, stars without a Hipparcos entry). The nearest Gaia star of the same
    # brightness (WIDE_DV) within WIDE_ARCSEC, or 10 years of the star's own motion up to WIDE_MAX_ARCSEC,
    # that no other HYG star has already claimed: a real companion that HYG also lists is not taken twice.
    taken = set(match[match >= 0].tolist())
    left = np.flatnonzero(match < 0)
    if len(left):
        pm = np.hypot(hyg["pmra"][left], hyg["pmdec"][left]).astype(np.float64) / 1000.0
        rad = np.clip(pm * 10.0, WIDE_ARCSEC, WIDE_MAX_ARCSEC)
        r = 2.0 * np.sin(np.radians(rad / 3600.0) / 2.0)
        c1 = cKDTree(gu).query_ball_point(hu[left], r)
        c2 = cKDTree(gu16).query_ball_point(hu16[left], r)
        for k in np.argsort(hyg["v"][left]):                 # brightest first: it has the least choice
            i = left[k]
            c = np.array(sorted((set(c1[k]) | set(c2[k])) - taken), dtype=np.int64)
            if not len(c):
                continue
            sep = np.minimum(hp.sep_deg(gu[c], hu[i]), hp.sep_deg(gu16[c], hu16[i])) * 3600.0
            ok = np.abs(gaia["v"][c] - hyg["v"][i]) < WIDE_DV
            if ok.any():
                j = np.argmin(np.where(ok, sep, 1e9))
                match[i] = c[j]
                msep[i] = sep[j]
                taken.add(int(c[j]))
    matched = match >= 0
    bright = hyg["v"] <= handover
    nopm = np.zeros(len(hyg), bool)
    nopm[matched] = (gaia["flags"][match[matched]] & st.FLAG_NO_PM) != 0
    in_tier = gaia["g"] < limit                              # `gaia` may reach MATCH_MARGIN deeper
    final_g = np.where(matched, gaia["g"][np.maximum(match, 0)], hg)
    keep_hyg = (bright | (matched & nopm) | (~matched & (hyg["hip"] > 0))) & (final_g < limit)
    drop_gaia = ~in_tier
    drop_gaia[match[matched & keep_hyg]] = True

    h = np.zeros(int(keep_hyg.sum()), SRC)
    k = hyg[keep_hyg]
    h["ra"], h["dec"], h["v"], h["bv"] = k["ra"], k["dec"], k["v"], k["bv"]
    km = match[keep_hyg]                                     # a matched star keeps Gaia's own G (and id):
    h["g"] = np.where(km >= 0, gaia["g"][np.maximum(km, 0)], hg[keep_hyg])       # every stored G < limit
    h["source_id"] = np.where(km >= 0, gaia["source_id"][np.maximum(km, 0)], 0)
    h["pmra"], h["pmdec"] = k["pmra"], k["pmdec"]
    h["flags"] = st.FLAG_HYG
    h["hyg_id"] = k["id"]
    g_keep = np.zeros(int((~drop_gaia).sum()), SRC)
    for name in SRC.names:
        g_keep[name] = gaia[name][~drop_gaia]
    merged = np.concatenate([h, g_keep])
    dsep = msep[matched]
    stats = {
        "hyg_total": len(hyg), "hyg_bright": int(bright.sum()), "hyg_bright_matched": int((bright & matched).sum()),
        "hyg_faint_matched": int((~bright & matched).sum()),
        "hyg_faint_kept_gaia_has_no_pm": int((~bright & matched & nopm).sum()),
        "hyg_gap_fillers": int((keep_hyg & ~bright & ~matched).sum()),
        "hyg_faint_unmatched_dropped": int((~bright & ~matched & ~keep_hyg).sum()),
        "gaia_total": int(in_tier.sum()), "gaia_dropped": int((drop_gaia & in_tier).sum()),
        "match_sep_median": float(np.median(dsep)) if len(dsep) else 0.0,
        "match_sep_p95": float(np.percentile(dsep, 95)) if len(dsep) else 0.0,
        "match_sep_max": float(dsep.max()) if len(dsep) else 0.0,
    }
    log("merge: " + ", ".join(f"{a}={b:.3f}" if isinstance(b, float) else f"{a}={b}" for a, b in stats.items()))
    # kept for the checks: every HYG star's match (Gaia row index into `gaia`, separation)
    stats["_hyg"] = hyg
    stats["_kept"] = keep_hyg
    stats["_match"] = match
    stats["_msep"] = msep
    return merged, stats


def write_tiles(src, path, level, limit, handover, log=print):
    """Quantise, sort into tiles and write the SLST file. Returns src in file order."""
    nside = 1 << level
    npix = 12 * nside * nside
    face, fx, fy = hp.ang2fxy(src["ra"], src["dec"])
    big = nside * 65536
    X = np.minimum(np.floor(fx * big).astype(np.int64), big - 1)
    Y = np.minimum(np.floor(fy * big).astype(np.int64), big - 1)
    pix = face * (nside * nside) + hp._spread(X >> 16, level) + 2 * hp._spread(Y >> 16, level)
    # G is floored, not rounded: a stored G is never at or above the tier's limit (the fill starts there)
    gq = np.clip(np.floor((src["g"].astype(np.float64) - st.MAG_OFFSET) / st.MAG_SCALE + 1e-6), 0, 65535).astype(
        np.int64)
    order = np.lexsort((src["source_id"], src["hyg_id"], gq, pix))
    src, pix, gq, X, Y = src[order], pix[order], gq[order], X[order], Y[order]

    rec = np.zeros(len(src), st.RECORD)
    rec["x"] = X & 0xFFFF
    rec["y"] = Y & 0xFFFF
    rec["g"] = gq
    rec["v"] = np.clip(np.rint((src["v"].astype(np.float64) - st.MAG_OFFSET) / st.MAG_SCALE), 0, 65535)
    rec["bv"] = np.clip(np.rint(src["bv"].astype(np.float64) / st.MAG_SCALE), -32768, 32767)
    rec["pmra"] = np.clip(np.rint(src["pmra"].astype(np.float64) / st.PM_UNIT_MAS), -32768, 32767)
    rec["pmdec"] = np.clip(np.rint(src["pmdec"].astype(np.float64) / st.PM_UNIT_MAS), -32768, 32767)
    rec["flags"] = src["flags"]

    first = np.searchsorted(pix, np.arange(npix + 1)).astype(np.int64)
    bins = max(1, int(np.ceil((limit - INDEX_MAG0) / INDEX_DMAG - 1e-9)))
    cum = np.zeros((npix, bins), np.int64)
    key = pix * 65536 + gq                                   # sorted: (tile, g)
    for k in range(bins):
        edge = int(np.floor((INDEX_MAG0 + k * INDEX_DMAG - st.MAG_OFFSET) / st.MAG_SCALE + 0.5))
        cum[:, k] = np.searchsorted(key, np.arange(npix, dtype=np.int64) * 65536 + edge) - first[:-1]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(struct.pack(st.HEADER_FMT, st.MAGIC, st.VERSION, level, npix, len(src), st.RECORD.itemsize, bins,
                            INDEX_MAG0, INDEX_DMAG, limit, handover, 2000.0, hp.tile_radius(level),
                            st.MAG_OFFSET, st.PM_UNIT_MAS, 0))
        f.write(first.astype("<u4").tobytes())
        f.write(cum.astype("<u4").tobytes())
        f.write(rec.tobytes())
    per = np.diff(first)
    log(f"{os.path.relpath(path, ROOT)}: {len(src)} stars, level {level} ({npix} tiles, {per.mean():.1f} stars "
        f"per tile, max {per.max()}, {int((per == 0).sum())} empty), {os.path.getsize(path) / 1e6:.2f} MB")
    return src


def write_counts(path, log=print):
    raw = gaia_tap.fetch_counts(log=log)
    b0 = int(round((COUNTS_MAG0 - gaia_tap.COUNT_MAG0) * 2))
    sl = slice(b0, b0 + COUNTS_BINS)
    n, nc = raw["n"][:, sl], raw["nc"][:, sl]
    with np.errstate(invalid="ignore", divide="ignore"):
        mean = raw["c1"][:, sl] / nc
        sig = np.sqrt(np.maximum(raw["c2"][:, sl] / nc - mean * mean, 0.0))
    mean = np.where(nc > 0, mean, st.DEFAULT_BP_RP)
    sig = np.where(nc > 1, sig, 0.3)
    level = gaia_tap.COUNT_LEVEL
    with open(path, "wb") as f:
        f.write(struct.pack("<4s4I2fI", COUNTS_MAGIC, 1, level, n.shape[0], COUNTS_BINS, COUNTS_MAG0, 0.5, 0))
        f.write(n.astype("<u4").tobytes())
        f.write(np.clip(np.rint((mean + 0.5) / 0.02), 0, 255).astype(np.uint8).tobytes())
        f.write(np.clip(np.rint(sig / 0.01), 0, 255).astype(np.uint8).tobytes())
    tot = raw["n"].sum(axis=0)
    log(f"{os.path.relpath(path, ROOT)}: level {level}, {COUNTS_BINS} bins from G {COUNTS_MAG0:g}, "
        f"{int(n.sum())} sources, {os.path.getsize(path) / 1e6:.2f} MB")
    log("all-sky Gaia DR3 counts per half magnitude (G lower edge: n): " +
        ", ".join(f"{gaia_tap.COUNT_MAG0 + 0.5 * b:g}: {int(tot[b])}" for b in range(len(tot)) if tot[b]))


def parse_region(text):
    return [tuple(float(v) for v in part.split(",")) for part in text.split(";") if part.strip()]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--limit", type=float, default=12.0, help="G limit of the tier (default 12)")
    ap.add_argument("--level", type=int, default=6, help="HEALPix level of the tiles (default 6)")
    ap.add_argument("--handover", type=float, default=7.0, help="HYG stars to this V replace Gaia's (default 7)")
    ap.add_argument("--region", default="", help='"ra,dec,radiusDeg;..." cones instead of the whole sky')
    ap.add_argument("--counts", action="store_true", help="build the faint-star count table instead")
    ap.add_argument("--out", default="", help="output file (default build/star_cache/deep/star_tiles_g<limit>.bin)")
    a = ap.parse_args()
    os.makedirs(DEEP, exist_ok=True)
    if a.counts:
        write_counts(a.out or os.path.join(DEEP, "star_counts.bin"))
        return 0
    t0 = time.time()
    region = parse_region(a.region)
    out = a.out or os.path.join(DEEP, f"star_tiles_g{a.limit:g}{'_region' if region else ''}.bin")
    gaia = gaia_at_j2000(a.limit, region)
    hyg = load_hyg()
    merged, stats = merge(gaia, hyg, a.limit, a.handover, region)
    src = write_tiles(merged, out, a.level, a.limit, a.handover)
    hy, match, msep, kept = stats.pop("_hyg"), stats.pop("_match"), stats.pop("_msep"), stats.pop("_kept")
    gm = np.where(match >= 0, match, 0)
    np.savez(os.path.splitext(out)[0] + ".src.npz", src=src,
             hyg=hy, hyg_kept=kept, hyg_match_sep=msep, hyg_match_v=np.where(match >= 0, gaia["v"][gm], np.nan),
             hyg_match_bv=np.where(match >= 0, gaia["bv"][gm], np.nan),
             hyg_match_g=np.where(match >= 0, gaia["g"][gm], np.nan),
             hyg_match_ra=np.where(match >= 0, gaia["ra"][gm], np.nan),
             hyg_match_dec=np.where(match >= 0, gaia["dec"][gm], np.nan),
             hyg_match_flags=np.where(match >= 0, gaia["flags"][gm], 0),
             stats=np.array([f"{k}={v}" for k, v in stats.items()]),
             args=np.array([a.limit, a.level, a.handover]))
    print(f"done in {time.time() - t0:.0f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
