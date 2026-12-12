#!/usr/bin/env python3
"""
gaia_tap.py - the Gaia DR3 downloads behind the deep star catalogue (tools/make_deep_star_catalog.py).

Service: the ESA Gaia Archive TAP endpoint (https://gea.esac.esa.int/tap-server/tap), anonymous, synchronous.
(VizieR's TAP mirror of I/355/gaiadr3 was tried first and did not answer from the build machine, 2026-12.)
Measured limits of an anonymous query (2026-12): 60 s of execution (sync AND async: an async job is aborted at
60 s too) and 50,000 result rows, cut off without an error. Everything here is therefore many small queries,
and every one is a *source_id range*: source_id >> 35 is the HEALPix level-12 nested pixel (ICRS), so a pixel
of any coarser level is one contiguous range of the table's primary key, which the archive scans at about
0.8 M rows/s. (Slicing by magnitude instead looks cheaper and is not: 30,000 rows scattered over the whole
table took over a minute per query.)

  counts  one GROUP BY (level-6 pixel, half magnitude of G) per level-2 pixel; a pixel that times out is split
          into its four children. The whole 1.8-billion-row sky: ~200 queries, ~10 min on 4 connections.
  stars   one SELECT ... AND phot_g_mean_mag < limit per pixel; the pixel is split when it times out or comes
          back with the row cap, so a truncated chunk never reaches the cache. When the count cube is already
          cached the split is planned from it (no wasted timeouts). G < 12: 318 queries, 9 min.

Table: gaiadr3.gaia_source_lite (the same rows as gaia_source, fewer columns, faster scans).
Cache: build/star_cache/deep/ (gitignored); every chunk is a file, so an interrupted download resumes.
Nothing identifying is sent: a generic User-Agent and the ADQL.

Licence of the data: Gaia DR3, ESA/Gaia/DPAC, CC BY-SA 3.0 IGO. Required acknowledgement:
  "This work has made use of data from the European Space Agency (ESA) mission Gaia
   (https://www.cosmos.esa.int/gaia), processed by the Gaia Data Processing and Analysis Consortium (DPAC,
   https://www.cosmos.esa.int/web/gaia/dpac/consortium). Funding for the DPAC has been provided by national
   institutions, in particular the institutions participating in the Gaia Multilateral Agreement."
"""
import gzip
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor

import numpy as np

TAP_SYNC = "https://gea.esac.esa.int/tap-server/tap/sync"
USER_AGENT = "star-tiles-builder/1.0"
ROW_CAP = 50000          # anonymous sync result cap (rows), silently applied
TABLE = "gaiadr3.gaia_source_lite"
GAIA_EPOCH = 2016.0      # DR3 reference epoch (Julian year)
WORKERS = 4

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CACHE = os.path.join(ROOT, "build", "star_cache", "deep")

COUNT_LEVEL = 6          # HEALPix level of the count table (= the tile level of the star tiles)
COUNT_MAG0 = 0.0         # lower edge of half-magnitude bin 0 of the raw count cube
COUNT_NBINS = 46         # bins of 0.5 mag: G 0 .. 23 (the faintest DR3 source is in bin 45)
SCAN_BUDGET = 2.0e7      # rows one query may scan (planned chunks): ~25 s of the 60 s limit
ROW_BUDGET = 40000       # rows one query may return (planned chunks)


class TapError(RuntimeError):
    pass


def tap_sync(query, timeout=100.0, retries=2):
    """One synchronous ADQL query, returned as CSV text. Raises TapError('timeout ...') when the archive
    cancels the statement (60 s), TapError otherwise."""
    data = urllib.parse.urlencode({"REQUEST": "doQuery", "LANG": "ADQL", "FORMAT": "csv", "QUERY": query}).encode()
    last = None
    for attempt in range(retries + 1):
        req = urllib.request.Request(TAP_SYNC, data=data,
                                     headers={"User-Agent": USER_AGENT, "Accept-Encoding": "gzip"})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                body = r.read()
                if r.headers.get("Content-Encoding", "") == "gzip":
                    body = gzip.decompress(body)
        except urllib.error.HTTPError as e:
            body = e.read()
            try:
                body = gzip.decompress(body)
            except OSError:
                pass
            text = body.decode("utf-8", "replace")
            if e.code == 408 or "statement timeout" in text or "timeout/aborted" in text:
                raise TapError(f"timeout (HTTP {e.code})")
            last = TapError(f"HTTP {e.code}: {text[:300]}")
        except (urllib.error.URLError, TimeoutError, ConnectionError, OSError) as e:
            last = TapError(f"network: {e}")
        else:
            text = body.decode("utf-8", "replace")
            if text.lstrip().startswith("<"):
                if "timeout" in text:
                    raise TapError("timeout (error document)")
                raise TapError(text[:400])
            return text
        time.sleep(3.0 * (attempt + 1))
    raise last


def id_range(level, pix):
    """The source_id range [a, b) of a nested HEALPix pixel."""
    shift = 35 + 2 * (12 - level)
    return pix << shift, (pix + 1) << shift


def _body(text):
    return text.split("\n", 1)[1] if "\n" in text else ""


def _cached(path, make):
    if os.path.exists(path):
        with open(path, encoding="ascii") as fh:
            return fh.read()
    body = make()
    with open(path + ".tmp", "w", encoding="ascii", newline="\n") as fh:
        fh.write(body)
    os.replace(path + ".tmp", path)
    return body


# ------------------------------------------------------------------------------------------------ counts

def _count_chunk(level, pix):
    a, b = id_range(level, pix)
    q = (f"SELECT GAIA_HEALPIX_INDEX({COUNT_LEVEL}, source_id) AS hpx, FLOOR(phot_g_mean_mag * 2) AS mb, "
         f"COUNT(*) AS n, COUNT(bp_rp) AS nc, AVG(bp_rp) AS c1, AVG(bp_rp * bp_rp) AS c2 "
         f"FROM {TABLE} WHERE source_id >= {a} AND source_id < {b} GROUP BY hpx, mb")
    try:
        text = tap_sync(q, retries=1)
    except TapError as e:
        if level >= COUNT_LEVEL or "timeout" not in str(e):
            raise
        return "".join(_count_chunk(level + 1, pix * 4 + c) for c in range(4))
    if text.count("\n") - 1 >= ROW_CAP:
        raise TapError("count chunk hit the row cap")
    return _body(text)


def counts_cached():
    return os.path.exists(os.path.join(CACHE, "gaia_counts_l6.npz"))


def fetch_counts(log=print):
    """The raw count cube: Gaia DR3 sources per level-6 HEALPix pixel (nested, ICRS, from source_id) per half
    magnitude of G (bin b: COUNT_MAG0 + b / 2 <= G < + 0.5). Returns dict(n, nc, c1, c2, nomag): n = sources,
    nc = those with a BP-RP, c1 / c2 = the sums of BP-RP and its square over them; nomag = sources without G."""
    path = os.path.join(CACHE, "gaia_counts_l6.npz")
    if os.path.exists(path):
        z = np.load(path)
        return {k: z[k] for k in z.files}
    chunk_dir = os.path.join(CACHE, "count_chunks")
    os.makedirs(chunk_dir, exist_ok=True)
    npix = 12 << (2 * COUNT_LEVEL)
    n = np.zeros((npix, COUNT_NBINS), np.int64)
    nc = np.zeros((npix, COUNT_NBINS), np.int64)
    c1 = np.zeros((npix, COUNT_NBINS), np.float64)
    c2 = np.zeros((npix, COUNT_NBINS), np.float64)
    t0 = time.time()
    done = [0]

    def work(p):
        body = _cached(os.path.join(chunk_dir, f"l2_{p:03d}.csv"), lambda: _count_chunk(2, p))
        done[0] += 1
        if done[0] % 8 == 0:
            log(f"  counts {done[0]}/192  {time.time() - t0:.0f} s")
        return body

    with ThreadPoolExecutor(WORKERS) as ex:
        bodies = list(ex.map(work, range(192)))
    nomag = 0
    for body in bodies:
        for line in body.splitlines():
            if not line:
                continue
            f = line.split(",")
            if not f[1]:
                nomag += int(f[2])               # sources without a G magnitude
                continue
            hpx, mb = int(f[0]), int(float(f[1]))
            if not 0 <= mb < COUNT_NBINS:
                continue
            n[hpx, mb] += int(f[2])
            k = int(f[3])
            if k:
                nc[hpx, mb] += k
                c1[hpx, mb] += float(f[4]) * k
                c2[hpx, mb] += float(f[5]) * k
    out = {"n": n, "nc": nc, "c1": c1, "c2": c2, "nomag": np.array(nomag)}
    np.savez_compressed(path, **out)
    log(f"counts: {int(n.sum())} sources (+{nomag} without G) in {time.time() - t0:.0f} s")
    return out


# ------------------------------------------------------------------------------------------------ stars

STAR_COLS = "source_id, ra, dec, pmra, pmdec, phot_g_mean_mag, bp_rp"
STAR_DTYPE = np.dtype([("source_id", "i8"), ("ra", "f8"), ("dec", "f8"), ("pmra", "f4"), ("pmdec", "f4"),
                       ("g", "f4"), ("bp_rp", "f4")])


def _star_chunk(level, pix, limit, chunk_dir):
    """Every source of the pixel with G < limit, as CSV rows; split into children on a timeout or the row cap."""
    def make():
        a, b = id_range(level, pix)
        q = (f"SELECT {STAR_COLS} FROM {TABLE} WHERE source_id >= {a} AND source_id < {b} "
             f"AND phot_g_mean_mag < {limit!r}")
        try:
            text = tap_sync(q, retries=1)
            split = text.count("\n") - 1 >= ROW_CAP
        except TapError as e:
            if "timeout" not in str(e):
                raise
            split = True
        if split:
            if level >= 10:
                raise TapError(f"level-{level} pixel {pix} still too big")
            return "".join(_star_chunk(level + 1, pix * 4 + c, limit, chunk_dir) for c in range(4))
        return _body(text)
    return _cached(os.path.join(chunk_dir, f"l{level}_{pix}.csv"), make)


def plan_chunks(limit, pixels2):
    """(level, pixel) chunks covering the level-2 pixels, each within the scan and row budgets when the count
    cube is cached; plain level-2 pixels otherwise (they split themselves on a timeout)."""
    if not counts_cached():
        return [(2, int(p)) for p in pixels2]
    cube = fetch_counts()["n"]
    total = cube.sum(axis=1).astype(np.float64)
    bright = cube[:, :max(1, int(np.ceil(2 * (limit - COUNT_MAG0))))].sum(axis=1).astype(np.float64)
    out = []

    def descend(level, pix):
        k = 4 ** (COUNT_LEVEL - level)
        sl = slice(pix * k, (pix + 1) * k)
        if level < COUNT_LEVEL and (total[sl].sum() > SCAN_BUDGET or bright[sl].sum() > ROW_BUDGET):
            for c in range(4):
                descend(level + 1, pix * 4 + c)
        else:
            out.append((level, pix))
    for p in pixels2:
        descend(2, int(p))
    return out


def pixels2_of_region(region):
    """Level-2 pixels touched by the cones [(raDeg, decDeg, radiusDeg), ...]; all 192 for no region."""
    if not region:
        return list(range(192))
    import healpix as hp
    pix = set()
    for ra, dec, rad in region:
        pix.update(int(p) for p in hp.query_disc(2, ra, dec, rad))
    return sorted(pix)


def fetch_stars(limit, region=None, log=print):
    """Every Gaia DR3 source with G < limit (in the level-2 pixels a region touches, if one is given) as a
    structured array, cached as .npy. Fields: source_id i8; ra, dec f8 (deg, ICRS, epoch 2016.0); pmra, pmdec f4
    (mas/yr, NaN = none); g f4; bp_rp f4 (NaN = none)."""
    tag = f"g{limit:g}" + ("_region" if region else "")
    path = os.path.join(CACHE, f"gaia_{tag}.npy")
    if os.path.exists(path) and not region:
        return np.load(path)
    chunk_dir = os.path.join(CACHE, f"star_chunks_g{limit:g}")
    os.makedirs(chunk_dir, exist_ok=True)
    chunks = plan_chunks(limit, pixels2_of_region(region))
    log(f"gaia: G < {limit:g} in {len(chunks)} chunks")
    t0 = time.time()
    done = [0]

    def work(c):
        body = _star_chunk(c[0], c[1], limit, chunk_dir)
        done[0] += 1
        if done[0] % 16 == 0:
            log(f"  stars {done[0]}/{len(chunks)}  {time.time() - t0:.0f} s")
        return body

    with ThreadPoolExecutor(WORKERS) as ex:
        bodies = list(ex.map(work, chunks))
    arr = np.zeros(sum(b.count("\n") for b in bodies), STAR_DTYPE)
    i = 0
    nan = float("nan")
    for b in bodies:
        for line in b.splitlines():
            if not line:
                continue
            f = line.split(",")
            arr[i] = (int(f[0]), float(f[1]), float(f[2]), float(f[3]) if f[3] else nan,
                      float(f[4]) if f[4] else nan, float(f[5]), float(f[6]) if f[6] else nan)
            i += 1
    arr = arr[:i]
    if len(np.unique(arr["source_id"])) != len(arr):
        raise TapError("gaia: repeated source_ids in the download")
    if not region:
        np.save(path, arr)
    log(f"gaia: {len(arr)} stars with G < {limit:g} in {time.time() - t0:.0f} s")
    return arr


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else ""
    if what == "stars":
        fetch_stars(float(sys.argv[2]) if len(sys.argv) > 2 else 12.0)
    elif what == "counts":
        fetch_counts()
    else:
        print("usage: gaia_tap.py stars [limit] | counts")
