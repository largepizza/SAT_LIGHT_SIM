#!/usr/bin/env python3
"""
make_nebula_layer.py - the calibrated emission layers of the showpiece nebulae (photo mode, workstreams F and N,
2026-12-11 / 12): data/dso_nebula_layers.json -> assets/dso/nebulae/ (manifest.json + one 16-bit PNG per object
per line, plus a 4 x 4 binned overview of each).

    python tools/photo/make_nebula_layer.py                    # download what is missing, build everything
    python tools/photo/make_nebula_layer.py --only veil m42    # rebuild two objects (the manifest keeps the rest)
    python tools/photo/make_nebula_layer.py --download-only    # fill build/dso_cache/layers/ and stop
    python tools/photo/make_nebula_layer.py --no-download      # build from the cache only
    python tools/photo/make_nebula_layer.py --only --underlay  # (re)build the all-sky H-alpha underlay alone

Run it in a venv with numpy, scipy and Pillow (build/dso_venv). Resumable: every cutout and star list is a file in
build/dso_cache/layers/<id>/ (not committed); a built object's float layers and manifest entry stay in
build/dso_layers/<id>/, where tools/photo/check_nebula_layers.py finds them.

A layer is LINEAR PHYSICAL SURFACE BRIGHTNESS in Rayleighs (1 R = 1e6 / (4 pi) photons cm^-2 s^-1 sr^-1; at
H-alpha 2.409e-7 erg cm^-2 s^-1 sr^-1 = 5.661e-18 erg cm^-2 s^-1 arcsec^-2), not a picture: photo mode turns it into
electrons with  e-/px/s = I[R] * (1e10 / 4 pi) * pixel_solid_angle[sr] * A_eff[m^2] * tau * QE * T_filter(line).
The stored format, its decode formula and its WCS are written into the manifest (MANIFEST_HEAD below) and read
back by tools/photo/nebula_layers.py, the reference reader.

PIPELINE ("a calibrated survey sets the absolute scale, a higher-resolution image supplies the morphology"):
  1. Cutouts on ONE tangent-plane grid from CDS hips2fits (no reprojection code here): the calibration survey
     (Finkbeiner composite) over a wide field at 1 arcmin, the morphology H-alpha over the same wide field at
     30 arcsec, and every line of the morphology source over the layer field at the layer's pixel.
  2. Scale transfer (H-alpha). The morphology image is smoothed to the calibration survey's 6 arcmin beam and
     fitted against it, cal = slope * morph + offset, ONLY over pixels the calibration survey can be trusted in
     (30 - 300 R, else 10 - 300 R, and at least 2.5 beams away from anything brighter than 3 x that): the
     camera-lens surveys SATURATE in bright cores (SHASSA clips near 9.5 kR, the composite reads 5 kR at the
     Trapezium where the truth at its beam is ~80 kR), so totals must never be matched. The fit needs a lever arm:
     the fitted pixels must span 30 R and 6 x the scatter. A field too faint for that (a planetary nebula at high
     latitude) takes the median slope of the fitted objects of the same source, and says so in its metadata.
  3. layer = slope * morph + offset for H-alpha. [OIII] and [SII] have no calibrated all-sky survey: they take the
     source's own line scale (NSNS: reference-star photometry relative to its WHAM-calibrated H-alpha, stated
     +-30%) times the H-alpha slope, with no offset (NSNS takes their zero from the darkest sky within ~3 deg).
  4. Stars, pass 1 (catalogue): every Gaia DR3 star brighter than G 12 (the shipped star tier) is tested for a
     compact residual against its surroundings and, where one stands out, the disc is refilled from around it.
  5. Stars, pass 2 (blind detection, confirmed): the app also draws faint stars statistically below G 12, so
     residuals of fainter stars would be counted twice as well. Compact roundish outliers are detected with no
     catalogue, and refilled only where a Gaia G 12 - 15 star can have left them (see blind_point_sources: on
     shape alone the detector eats real knots), or, for a hole in [OIII] / [SII], where H-alpha has no hole.
  6. Per line the manifest records the fit (slope, offset, RMS, pixels), clipping (plateau area and its flux
     fraction), both star passes' counts, the noise floor and the background.
  7. The underlay (--underlay; kept once built): the calibration survey itself, all sky, as six cube faces (TAN,
     92 degrees, 1536 px: 4.6 arcmin at a face's centre, 2.3 at its edge; the composite is 6 arcmin FWHM on
     3.4 arcmin HEALPix pixels), in the layers' own format. Nothing is fitted or removed: it IS the scale.
  8. Border match (every run, every layer, every line): what the layer reads along its border above its
     surroundings (the underlay for H-alpha, zero for [OIII] and [SII]; segment medians in a ring two feather
     widths deep), fitted with a bilinear surface. The loader takes that surface off instead of background_R when
     it draws the underlay, so a layer's edge fades into what lies around it. See border_match().

WHAT THE BUILD SHOWS (2026-12-12; numbers in docs/subsystems/photo-mode.md, "Deep-sky objects"):
  - NSNS / Finkbeiner slopes sit near 0.9 wherever there is 30 - 300 R emission to fit.
  - NSNS clips, at a level that differs from field to field: 1.4e5 R in M42's H-alpha (but 4.4e5 R is recorded in
    its [OIII]), 6.6e3 R and 1.4e4 R in M27's H-alpha and [OIII].
  - NSNS's own point-source subtraction removes compact nebulae: M57 is a hole. Its continuum HiPS ("vc") is
    star-subtracted too, so it can neither confirm stars nor serve as the star-bearing image of the WCS check.

SOURCES AND LICENCES (nothing downloaded is committed; the built layers are):
  calibration  Finkbeiner (2003, ApJS 146, 407) all-sky H-alpha composite of WHAM + VTSS + SHASSA, 6' FWHM, Rayleighs.
               CDS HiPS "CDS/P/Finkbeiner" (ODbL-1.0). SHASSA: Gaustad et al. 2001, PASP 113, 1326 (NSF-supported);
               VTSS: Dennison et al. 1998, PASA 15, 147; WHAM: Haffner et al. 2003, ApJS 149, 405 (NSF-funded).
  morphology   Northern Sky Narrowband Survey DR0.2 (H-alpha 656.3 nm / 3.5 nm, [OIII] 500.7 / 4 nm, [SII] 671.7 +
               673.0 / 4 nm; continuum and point sources removed, linear, Rayleighs), Stefan Ziegenbalg,
               http://www.simg.de/nebulae3/dr0_2 - CC BY-NC-SA 4.0. NON-COMMERCIAL and SHARE-ALIKE: a layer built
               from it carries the same licence (assets/dso/nebulae/LICENSE.txt). The app is free, so they ship.
               The six objects south of its -16 deg limit use SHASSA's continuum-subtracted H-alpha (48" pixels).
  stars        Gaia DR3 (ESA/Gaia/DPAC; "This work has made use of data from the European Space Agency (ESA)
               mission Gaia, processed by the Gaia Data Processing and Analysis Consortium (DPAC)").
  cutouts      CDS hips2fits (Boch et al. 2020, ASPC 527, 121); HiPS: Fernique et al. 2015, A&A 578, A114.
"""
import argparse
import csv
import json
import math
import os
import sys
import time
import urllib.parse
import urllib.request

import numpy as np
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
UA = {"User-Agent": "dso-catalog-tool/1.0"}
HIPS2FITS = "https://alasky.cds.unistra.fr/hips-image-services/hips2fits"
GAIA_TAP = "https://gea.esac.esa.int/tap-server/tap/sync"

R_TO_ERG_SR = 1.0e6 / (4.0 * math.pi) * 6.62607e-27 * 2.99792458e10 / 6562.8e-8   # erg cm^-2 s^-1 sr^-1 per R
ARCMIN2_SR = (math.pi / 180.0 / 60.0) ** 2


# ------------------------------------------------------------------------------------------------ FITS (minimal)
def read_fits(path):
    """Primary-HDU 2-D image -> (float64 array [row 0 = first FITS row = south], header dict)."""
    with open(path, "rb") as f:
        b = f.read()
    h, i = {}, 0
    while True:
        card = b[i:i + 80].decode("ascii", "replace")
        i += 80
        key = card[:8].strip()
        if key == "END":
            break
        if card[8:10] == "= ":
            h[key] = card[10:].split("/")[0].strip().strip("'").strip()
    off = ((i + 2879) // 2880) * 2880
    n1, n2 = int(h["NAXIS1"]), int(h["NAXIS2"])
    dt = {-32: ">f4", -64: ">f8", 16: ">i2", 32: ">i4", 8: "u1"}[int(h["BITPIX"])]
    a = np.frombuffer(b, dtype=dt, count=n1 * n2, offset=off).reshape(n2, n1).astype(np.float64)
    return a * float(h.get("BSCALE", 1.0)) + float(h.get("BZERO", 0.0)), h


def write_fits(path, a, ra, dec, scale_deg, extra):
    cards = [("SIMPLE", "T"), ("BITPIX", "-32"), ("NAXIS", "2"), ("NAXIS1", str(a.shape[1])),
             ("NAXIS2", str(a.shape[0])), ("CTYPE1", "'RA---TAN'"), ("CTYPE2", "'DEC--TAN'"),
             ("CRVAL1", repr(ra)), ("CRVAL2", repr(dec)), ("CRPIX1", repr(a.shape[1] / 2.0)),
             ("CRPIX2", repr(a.shape[0] / 2.0)), ("CDELT1", repr(-scale_deg)), ("CDELT2", repr(scale_deg)),
             ("CUNIT1", "'deg     '"), ("CUNIT2", "'deg     '"), ("RADESYS", "'ICRS    '")] + extra
    hdr = "".join(("%-8s= %20s" % (k, v)).ljust(80) if not v.startswith("'") else ("%-8s= %s" % (k, v)).ljust(80)
                  for k, v in cards) + "END".ljust(80)
    hdr += " " * ((2880 - len(hdr) % 2880) % 2880)
    data = a.astype(">f4").tobytes()
    data += b"\0" * ((2880 - len(data) % 2880) % 2880)
    with open(path, "wb") as f:
        f.write(hdr.encode("ascii") + data)


# ------------------------------------------------------------------------------------------------ downloads
def cutout(cache, tag, hips, ra, dec, fov, n):
    path = os.path.join(cache, "%s_%gdeg_%d.fits" % (tag, fov, n))
    if not os.path.isfile(path):
        q = urllib.parse.urlencode({"hips": hips, "width": n, "height": n, "fov": fov, "projection": "TAN",
                                    "coordsys": "icrs", "ra": ra, "dec": dec, "format": "fits"})
        print("  downloading %s (%g deg, %d px)" % (hips, fov, n))
        with urllib.request.urlopen(urllib.request.Request(HIPS2FITS + "?" + q, headers=UA), timeout=300) as r:
            body = r.read()
        if body[:6] != b"SIMPLE":
            raise RuntimeError("hips2fits did not return FITS for %s: %r" % (hips, body[:120]))
        with open(path, "wb") as f:
            f.write(body)
    a, h = read_fits(path)
    return a, abs(float(h["CDELT1"]))


def gaia_stars(cache, ra, dec, radius, glim):
    path = os.path.join(cache, "gaia_dr3_g%g_r%g.csv" % (glim, radius))
    if not os.path.isfile(path):
        adql = ("SELECT ra,dec,phot_g_mean_mag FROM gaiadr3.gaia_source WHERE phot_g_mean_mag<%g AND "
                "1=CONTAINS(POINT('ICRS',ra,dec),CIRCLE('ICRS',%.6f,%.6f,%.4f))" % (glim, ra, dec, radius))
        data = urllib.parse.urlencode({"REQUEST": "doQuery", "LANG": "ADQL", "FORMAT": "csv", "QUERY": adql})
        print("  downloading Gaia DR3 G < %g within %.2f deg" % (glim, radius))
        with urllib.request.urlopen(urllib.request.Request(GAIA_TAP, data=data.encode("ascii"), headers=UA),
                                    timeout=300) as r, open(path, "wb") as f:
            f.write(r.read())
    with open(path, encoding="ascii") as f:
        rows = [(float(r["ra"]), float(r["dec"]), float(r["phot_g_mean_mag"])) for r in csv.DictReader(f)]
    return np.array(rows).reshape(-1, 3)


def gaia_field(cache, ra, dec, fov, glim):
    """Gaia DR3 stars brighter than glim over the square field. One query per HEALPix level-6 pixel, as a
    source_id range: that is the archive table's primary key and scans at about 1 M rows/s, where a cone or a
    box with a magnitude cut runs into the anonymous 60 s limit in the Milky Way (tools/photo/gaia_tap.py).
    Cached. Returns rows of (ra, dec, G)."""
    import gaia_tap
    import healpix
    path = os.path.join(cache, "gaia_dr3_field_g%g_%g.csv" % (glim, fov))
    if not os.path.isfile(path):
        rows = []
        for pix in healpix.query_disc(6, ra, dec, fov * 0.7072 + 0.05):
            lo, hi = gaia_tap.id_range(6, int(pix))
            text = gaia_tap.tap_sync("SELECT ra,dec,phot_g_mean_mag FROM gaiadr3.gaia_source_lite WHERE "
                                     "source_id>=%d AND source_id<%d AND phot_g_mean_mag<%g" % (lo, hi, glim))
            got = [r for r in text.strip().split("\n")[1:] if r]
            if len(got) >= gaia_tap.ROW_CAP - 1:
                raise RuntimeError("Gaia query hit the row cap (%d rows)" % len(got))
            rows += got
        with open(path + ".part", "w", encoding="ascii", newline="\n") as f:
            f.write("ra,dec,phot_g_mean_mag" + "\n" + "\n".join(rows) + "\n")
        os.replace(path + ".part", path)
    with open(path, encoding="ascii") as f:
        rows = [(float(r["ra"]), float(r["dec"]), float(r["phot_g_mean_mag"])) for r in csv.DictReader(f)
                if r["phot_g_mean_mag"]]
    a = np.array(rows).reshape(-1, 3)
    if len(a):                                                    # keep the square field plus a small margin
        x, y = sky_to_pix(a[:, 0], a[:, 1], ra, dec, 1.0 / 3600.0, 2)
        a = a[(np.abs(x) < (fov / 2.0 + 0.03) * 3600.0) & (np.abs(y) < (fov / 2.0 + 0.03) * 3600.0)]
    return a


def sky_to_pix(ra, dec, ra0, dec0, scale_deg, n):
    """Gnomonic (TAN) projection onto the hips2fits grid: 0-based (x, y), y up = north, x right = WEST."""
    a, d, a0, d0 = np.radians(ra), np.radians(dec), math.radians(ra0), math.radians(dec0)
    den = math.sin(d0) * np.sin(d) + math.cos(d0) * np.cos(d) * np.cos(a - a0)
    xi = np.cos(d) * np.sin(a - a0) / den
    eta = (math.cos(d0) * np.sin(d) - math.sin(d0) * np.cos(d) * np.cos(a - a0)) / den
    c = n / 2.0 - 1.0                      # hips2fits puts CRPIX at n/2 (1-based), checked against PS1 stars
    return c - np.degrees(xi) / scale_deg, c + np.degrees(eta) / scale_deg


# ------------------------------------------------------------------------------------------------ steps
def rebin(a, k):
    n = (a.shape[0] // k) * k
    return a[:n, :n].reshape(n // k, k, n // k, k).mean(axis=(1, 3))


def scale_transfer(cal, morph_wide, k, beam_fwhm_px, lo, hi):
    """Fit cal = g * smooth(morph) + o over lo <= cal < hi (3 passes of 3-sigma clipping). morph_wide is k times
    finer than cal. Returns g, o, rms, n, and the per-brightness-bin ratio table that exposes saturation."""
    good = np.isfinite(morph_wide).astype(float)                  # gaps (masked, saturated) stay out of the beam
    sig = beam_fwhm_px * k / 2.3548
    wsum = ndimage.gaussian_filter(good, sig)
    sm = ndimage.gaussian_filter(np.where(good > 0, morph_wide, 0.0), sig) / np.maximum(wsum, 1e-6)
    sm = rebin(np.where(wsum > 0.9, sm, np.nan), k)
    ok = (cal >= lo) & (cal < hi) & np.isfinite(sm)
    # keep clear of the bright core: the survey clips it, so its beam wings are wrong too (2.5 beams of margin)
    core = sm > 3.0 * hi
    if core.any():
        ok &= ndimage.distance_transform_edt(~core) > 2.5 * beam_fwhm_px
    g, o = 1.0, 0.0
    for _ in range(4):
        if ok.sum() < 200:
            return 0.0, 0.0, float("nan"), int(ok.sum()), [], sm, ok
        x, y = sm[ok], cal[ok]
        A = np.vstack([x, np.ones_like(x)]).T
        (g, o), *_ = np.linalg.lstsq(A, y, rcond=None)
        res = cal - (g * sm + o)
        rms = float(np.std(res[ok]))
        ok = ok & (np.abs(res) < 3.0 * rms)
    table = []
    for b0, b1 in ((30, 100), (100, 300), (300, 1000), (1000, 3000), (3000, 1e4), (1e4, 1e9)):
        m = (sm >= b0) & (sm < b1)
        if m.sum() >= 5:
            table.append((b0, b1, int(m.sum()), float(np.median(cal[m] / sm[m]))))
    return float(g), float(o), rms, int(ok.sum()), table, sm, ok


def remove_stars(img, xs, ys, mags, glim, sigma_cut=4.0, floor=0.0, px_arcsec=6.0, holes_only=False):
    """Replace compact residuals at catalogue star positions by a smooth fill. Returns (image, report).
    The disc is sized on the sky (15 - 54 arcsec radius, at least 1.5 px). holes_only: refill only residuals
    BELOW their surroundings. That is for coarse pixels (SHASSA, 48 arcsec), where the exciting star sits on the
    one pixel that is also the nebula's peak: with both signs the pass replaced the core of the Trifid and
    punched discs into Carina and the Cat's Paw (2026-12-12). A subtraction hole is never the nebula."""
    out = img.copy()
    n = img.shape[0]
    mask = np.zeros(img.shape, bool)
    yy, xx = np.mgrid[-14:15, -14:15]
    rr = np.hypot(xx, yy)
    flagged, removed_flux, tested = [], 0.0, 0
    for x, y, g in zip(xs, ys, mags):
        xi, yi = int(round(x)), int(round(y))
        if not (14 <= xi < n - 14 and 14 <= yi < n - 14):
            continue
        tested += 1
        r_ap = float(np.clip((2.5 + 0.9 * (glim - g)) * 6.0 / max(px_arcsec, 6.0), 1.5, 9.0))   # px
        cut = img[yi - 14:yi + 15, xi - 14:xi + 15]
        ann = cut[(rr > r_ap + 1.0) & (rr <= r_ap + 5.0)]
        bg = np.median(ann)
        sig = max(1.4826 * np.median(np.abs(ann - bg)), floor) + 1e-9
        core = cut[rr <= 1.5].mean()
        # a residual: stands out of the local structure, or is a hole / spike of over half the local level
        # (continuum subtraction leaves HOLES at bright stars)
        if holes_only and core >= bg:
            continue
        if abs(core - bg) > sigma_cut * sig or (abs(core - bg) > 0.5 * abs(bg) and abs(core - bg) > 2.0 * sig):
            disc = rr <= r_ap
            mask[yi - 14:yi + 15, xi - 14:xi + 15] |= disc
            flagged.append((float(x), float(y), float(g), float((core - bg) / sig)))
    if mask.any():
        valid = (~mask).astype(float)
        fill = out.copy()
        for s in (3.0, 6.0, 12.0):                                           # normalised convolution, widening
            w = ndimage.gaussian_filter(valid, s)
            f = ndimage.gaussian_filter(out * valid, s) / np.maximum(w, 1e-6)
            todo = mask & (w > 0.05)
            fill[todo] = f[todo]
            mask_left = mask & ~todo
            if not mask_left.any():
                break
        removed_flux = float((out - fill)[mask].sum())
        out = np.where(mask, fill, out)
    return out, {"tested": tested, "flagged": len(flagged), "masked_px": int(mask.sum()),
                 "removed_flux_R_px": removed_flux, "stars": flagged}


def apertures(img, scale_arcmin, radii, bg):
    n = img.shape[0]
    c = n / 2.0 - 1.0
    y, x = np.indices(img.shape)
    r = np.hypot(x - c, y - c) * scale_arcmin
    return [float((img[r <= R] - bg).sum() * scale_arcmin ** 2) for R in radii]


def noise_floor(img):
    """The fluctuation at 10 - 50 arcsec scales in the quietest tenth of the field (32 px blocks): a band-pass,
    because the surveys' pixels are smoothed and the pixel-to-pixel difference understates the noise."""
    d = ndimage.gaussian_filter(img, 1.5) - ndimage.gaussian_filter(img, 8.0)
    h, w = img.shape
    bs = 32
    nby, nbx = max(1, h // bs), max(1, w // bs)
    blk = np.abs(d[:nby * bs, :nbx * bs]).reshape(nby, bs, nbx, bs).transpose(0, 2, 1, 3).reshape(nby, nbx, -1)
    return float(np.percentile(1.4826 * np.median(blk, axis=2), 10.0))


def compact_mask(img, floor, sigma_cut, max_area, max_extent, positive_only=False):
    """Compact, roundish outliers of a 7x7 median (the shape of a star or its subtraction residual)."""
    res = img - ndimage.median_filter(img, size=7, mode="nearest")
    h, w = img.shape
    bs = 32
    nby, nbx = max(1, h // bs), max(1, w // bs)
    blk = np.abs(res[:nby * bs, :nbx * bs]).reshape(nby, bs, nbx, bs).transpose(0, 2, 1, 3).reshape(nby, nbx, -1)
    sig_b = np.maximum(1.4826 * np.median(blk, axis=2), floor) + 1e-9
    sig = ndimage.zoom(sig_b, (h / nby, w / nbx), order=1, mode="nearest")[:h, :w]
    if sig.shape != img.shape:
        sig = np.pad(sig, ((0, h - sig.shape[0]), (0, w - sig.shape[1])), mode="edge")
    det = (res if positive_only else np.abs(res)) > sigma_cut * sig
    lab, nlab = ndimage.label(det)
    keep = np.zeros(nlab + 1, bool)
    if nlab:
        area = ndimage.sum(det, lab, index=np.arange(1, nlab + 1))
        for idx, sl in enumerate(ndimage.find_objects(lab)):
            bh, bw = sl[0].stop - sl[0].start, sl[1].stop - sl[1].start
            keep[idx + 1] = (area[idx] <= max_area and max(bh, bw) <= max_extent
                             and min(bh, bw) * 2 >= max(bh, bw) and area[idx] >= 0.45 * bh * bw)
    return lab, keep, res


STAR_PEAK_R_G13 = 900.0     # an UNSUBTRACTED G = 13 star in a 3.5 - 4 nm filter at 9 arcsec FWHM: about 460 photons
                            # s^-1 m^-2 nm^-1 x 3.5 nm over 92 arcsec^2, in Rayleighs. A residual is a fraction of it.


def star_limit_map(shape, xs, ys, mags, radius=2):
    """Per pixel, the largest residual a faint star there can have left: half its unsubtracted peak (0 = no star).
    A compact feature brighter than that on a star's position is a knot of the nebula, not the star."""
    lim = np.zeros(shape)
    xi, yi = np.rint(xs).astype(int), np.rint(ys).astype(int)
    val = 0.5 * STAR_PEAK_R_G13 * 10.0 ** (-0.4 * (np.asarray(mags) - 13.0))
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            if dx * dx + dy * dy > radius * radius:
                continue
            x, y = xi + dx, yi + dy
            ok = (x >= 0) & (x < shape[1]) & (y >= 0) & (y < shape[0])
            np.maximum.at(lim, (y[ok], x[ok]), val[ok])
    return lim


def blind_point_sources(img, floor, star_lim, sigma_cut=6.0, max_area=24, max_extent=7, halpha_holes=None):
    """Blind pass: the detection uses no catalogue (a compact, roundish residual of either sign that stands out
    of a 7x7 median by sigma_cut local sigmas; 'local sigma' is the MAD of the residual in 32 px blocks, never
    below `floor`), but a detection is refilled only where a faint star (Gaia G 12 - 15) can have left it: its
    peak sits within 2 px of the star and is no larger than half the star's own unsubtracted peak (`star_lim`).
    That confirmation is what keeps real knots: on shape alone the detector takes 14% of M27's [SII] and 1.4%
    of its H-alpha (2026-12-12), because a planetary's knots look exactly like star residuals; position alone
    still takes 1.2% (a tenth of that field lies within 2 px of a G < 15 star); and the survey's continuum
    image cannot confirm either (it is star-subtracted and contains the nebula).
    Holes in [OIII] and [SII] have a second way in (`halpha_holes`, the mask of H-alpha's own compact holes):
    a compact HOLE with no hole in H-alpha at the same place is refilled without a star. Dust dims every line, so
    a real globule shows in H-alpha too, at the best signal; a hole in one line only is a subtraction artifact
    of a star too red for Gaia G < 15 (three quarters of the holes of M16's [SII]).
    Returns (image, report, mask of this image's compact holes)."""
    lab, keep, res = compact_mask(img, floor, sigma_cut, max_area, max_extent)
    nlab = int(keep.sum())
    on_star = np.zeros(len(keep), bool)
    n_lone = 0
    if nlab:
        idx = np.arange(1, len(keep))
        pos = ndimage.maximum_position(np.abs(res), lab, idx)           # each detection's peak pixel
        py, px = np.array(pos, int).T
        amp = np.abs(res[py, px])
        on_star[1:] = (star_lim[py, px] > 0.0) & (amp <= star_lim[py, px])
        hole = np.zeros(len(keep), bool)
        hole[1:] = res[py, px] < 0.0
        hole &= keep
        hole_mask = ndimage.binary_dilation(hole[lab], iterations=2)
        if halpha_holes is not None:
            lone = np.zeros(len(keep), bool)
            lone[1:] = ~halpha_holes[py, px]
            lone &= hole & ~on_star
            n_lone = int(lone.sum())
            on_star |= lone
    else:
        hole_mask = np.zeros(img.shape, bool)
    on_star &= keep
    mask = on_star[lab]
    kept = int(on_star.sum())
    out = img
    rep = {"compact_detections": nlab, "removed": kept, "kept_no_star": nlab - kept,
           "holes_without_halpha_hole": n_lone, "masked_px": 0, "flux_removed_fraction": 0.0,
           "abs_flux_changed_fraction": 0.0}
    if kept:
        mask = ndimage.binary_dilation(mask, iterations=1)
        valid = (~mask).astype(float)
        fill = img.copy()
        left = mask.copy()
        for s in (2.0, 4.0, 8.0):
            wgt = ndimage.gaussian_filter(valid, s)
            f = ndimage.gaussian_filter(img * valid, s) / np.maximum(wgt, 1e-6)
            todo = left & (wgt > 0.05)
            fill[todo] = f[todo]
            left &= ~todo
            if not left.any():
                break
        out = np.where(mask, fill, img)
        tot = float(np.abs(img).sum()) + 1e-9
        rep.update(masked_px=int(mask.sum()), flux_removed_fraction=float((img - out).sum() / tot),
                   abs_flux_changed_fraction=float(np.abs(img - out).sum() / tot))
    return out, rep, hole_mask


def radio_to_halpha(s_jy, nu_ghz, te=9000.0):
    """Extinction-free integral of I(H-alpha) [R sr] implied by an optically thin free-free flux density.
    Dickinson, Davies & Davis (2003, MNRAS 341, 369, eq. 11): T_b / I_Ha = 8.396 mK/R a nu^-2.1 T4^0.667
    10^(0.029/T4) (1 + 0.08), with the Gaunt correction a ~ 0.98 at these frequencies and temperatures."""
    t4 = te / 1.0e4
    mk_per_r = 8.396 * 0.98 * nu_ghz ** -2.1 * t4 ** 0.667 * 10.0 ** (0.029 / t4) * 1.08
    lam = 29.9792458 / nu_ghz                                               # cm
    jy_per_r_sr = 2.0 * 1.380649e-16 * (mk_per_r * 1e-3) / lam ** 2 * 1e23   # S = 2 k T_b Omega / lambda^2
    return s_jy / jy_per_r_sr


# ------------------------------------------------------------------------------------------------ the batch
LINES = {                                   # line -> (label, wavelength nm)
    "halpha": ("H-alpha", 656.28),
    "oiii": ("[OIII] 5007", 500.68),
    "sii": ("[SII] 6716+6731", 672.4),
}
SOURCES = {
    # morphology HiPS per line, factor to the source's own Rayleighs, usable resolution (arcsec), the Gaia G
    # limit of the blind pass's confirmation (12 = none below the catalogue pass: at 48 arcsec pixels a G < 15
    # mask would cover the field), licence tag
    "nsns": {"hips": {"halpha": "simg.de/P/NSNS/DR0_2/halpha", "oiii": "simg.de/P/NSNS/DR0_2/oiii",
                      "sii": "simg.de/P/NSNS/DR0_2/sii"},
             "unit": 1.0, "resolution": 10.0, "blind_g": 15.0, "licence": "CC BY-NC-SA 4.0"},
    "shassa": {"hips": {"halpha": "CDS/P/SHASSA/FL"},
               "unit": 0.1, "resolution": 48.0, "blind_g": 12.0, "clip_raw": 9500.0, "holes_only": True, "licence": "SHASSA terms (see LICENSE.txt)"},
}
CAL_HIPS, CAL_BEAM = "CDS/P/Finkbeiner", 6.0
ENC_B, ENC_Q = 0.002, 0.5                    # log step (fraction) and faint-end step in units of the noise floor
OVERVIEW = 4                                 # the overview image is the layer binned by this factor


def grid_n(fov, scale):
    return int(round(fov * 3600.0 / scale / 4.0)) * 4


def wide_fov(fov):
    return max(4.0, fov + 2.0)


def fetch(cache, tag, hips, ra, dec, fov, n, tries=3):
    """One cached hips2fits cutout: (array [row 0 = south], CDELT deg, (CRPIX1, CRPIX2) 1-based)."""
    path = os.path.join(cache, "%s_%.5fdeg_%d.fits" % (tag, fov, n))
    if not os.path.isfile(path):
        q = urllib.parse.urlencode({"hips": hips, "width": n, "height": n, "fov": "%.7f" % fov, "projection": "TAN",
                                    "coordsys": "icrs", "ra": ra, "dec": dec, "format": "fits"})
        for attempt in range(tries):
            try:
                with urllib.request.urlopen(urllib.request.Request(HIPS2FITS + "?" + q, headers=UA), timeout=600) as r:
                    body = r.read()
                if body[:6] != b"SIMPLE":
                    raise RuntimeError("hips2fits did not return FITS for %s: %r" % (hips, body[:120]))
                break
            except Exception as e:                                  # noqa: BLE001 - retried, then reported
                if attempt == tries - 1:
                    raise
                time.sleep(5.0 * (attempt + 1))
        with open(path + ".part", "wb") as f:
            f.write(body)
        os.replace(path + ".part", path)
    a, h = read_fits(path)
    return a, abs(float(h["CDELT1"])), (float(h["CRPIX1"]), float(h["CRPIX2"]))


def star_fov(fov, n, n_sub):
    """The field of an n_sub-pixel cutout on the SAME pixel grid as the n-pixel layer (TAN: scale = 2 tan(fov/2)/n)."""
    return 2.0 * math.degrees(math.atan(n_sub / n * math.tan(math.radians(fov / 2.0))))


STAR_HIPS = "CDS/P/DSS2/red"                # a star-bearing image on the layer's grid, for the WCS check only


def star_sub(n):
    return min(n, 640)


def jobs_for(obj):
    """Every download an object needs: (tag, hips, fov, n)."""
    src = SOURCES[obj["source"]]
    n = grid_n(obj["fov"], obj["scale"])
    wf = wide_fov(obj["fov"])
    ncal = int(round(wf * 60.0))
    jobs = [("cal", CAL_HIPS, wf, ncal), ("halpha_wide", src["hips"]["halpha"], wf, ncal * 2)]
    for line, hips in src["hips"].items():
        jobs.append((line, hips, obj["fov"], n))
    ns = star_sub(n)
    jobs.append(("dss", STAR_HIPS, star_fov(obj["fov"], n, ns), ns))
    return jobs


def download_all(objs, cache_root, workers=3):
    from concurrent.futures import ThreadPoolExecutor
    todo = []
    for o in objs:
        cache = os.path.join(cache_root, o["id"])
        os.makedirs(cache, exist_ok=True)
        for tag, hips, fov, n in jobs_for(o):
            todo.append((o, cache, tag, hips, fov, n))

    def one(t):
        o, cache, tag, hips, fov, n = t
        try:
            fetch(cache, tag, hips, o["ra"], o["dec"], fov, n)
            return "%s/%s ok" % (o["id"], tag)
        except Exception as e:                                      # noqa: BLE001
            return "%s/%s FAILED: %s" % (o["id"], tag, str(e)[:100])
    with ThreadPoolExecutor(workers) as ex:
        for msg in ex.map(one, todo):
            print("  " + msg, flush=True)

    def stars(o):
        try:
            gaia_field(os.path.join(cache_root, o["id"]), o["ra"], o["dec"], o["fov"], SOURCES[o["source"]]["blind_g"])
            return "%s/gaia ok" % o["id"]
        except Exception as e:                                      # noqa: BLE001
            return "%s/gaia FAILED: %s" % (o["id"], str(e)[:100])
    with ThreadPoolExecutor(workers) as ex:
        for msg in ex.map(stars, objs):
            print("  " + msg, flush=True)


def encode(img, noise):
    """Float Rayleighs -> uint16 codes. v = 0 is 'no data'; R = c + a (exp(b (v - 1)) - 1) for v >= 1."""
    fin = np.isfinite(img)
    c = float(np.floor(np.percentile(img[fin], 0.001) * 100.0) / 100.0)
    a = float("%.6g" % (ENC_Q * max(noise, 1e-3) / ENC_B))
    v = np.log1p(np.maximum(np.where(fin, img, c) - c, 0.0) / a) / ENC_B
    code = np.clip(np.rint(v) + 1.0, 1.0, 65535.0)
    code = np.where(fin, code, 0.0).astype(np.uint16)
    return code, a, ENC_B, c, int((img[fin] < c).sum())


def decode(code, a, b, c):
    r = c + a * np.expm1(b * (code.astype(np.float64) - 1.0))
    return np.where(code == 0, np.nan, r)


def save_png16(path, code):
    from PIL import Image
    Image.fromarray(code[::-1].copy()).save(path, optimize=True)            # row 0 of the file = north


def bin_mean(a, k):
    h, w = a.shape
    return a.reshape(h // k, k, w // k, k).mean(axis=(1, 3))


UNDERLAY_FACES = ((0.0, 0.0), (90.0, 0.0), (180.0, 0.0), (270.0, 0.0), (0.0, 90.0), (0.0, -90.0))
UNDERLAY_FOV, UNDERLAY_N = 92.0, 1536        # each face reaches 1 degree (26 px) past the cube's edge
UNDERLAY_STEP_R = 0.02                       # the code's step at the faint end, Rayleighs (2 % of the 1 R sky)
UNDERLAY_FEATHER_PX = 8                      # a face's edge weight: inside the 26 px two faces share
BORDER_TILT_MAX_R = 15.0                     # |s1| + |s2| + |s3| above this: match the level only (border_match)


def build_underlay(cache_root, out_dir, download=True):
    """The all-sky H-alpha underlay: the Finkbeiner composite on six cube faces, in the layers' format."""
    cache = os.path.join(cache_root, "_underlay")
    os.makedirs(cache, exist_ok=True)
    faces, total = [], 0
    for k, (ra, dec) in enumerate(UNDERLAY_FACES):
        path = os.path.join(cache, "face%d_%.5fdeg_%d.fits" % (k, UNDERLAY_FOV, UNDERLAY_N))
        if not download and not os.path.isfile(path):
            raise RuntimeError("underlay face %d is not in the cache" % k)
        img, scale_deg, crpix = fetch(cache, "face%d" % k, CAL_HIPS, ra, dec, UNDERLAY_FOV, UNDERLAY_N)
        n = UNDERLAY_N
        if abs(crpix[0] - n / 2.0) > 1e-6 or abs(crpix[1] - n / 2.0) > 1e-6:
            raise RuntimeError("unexpected CRPIX %r from hips2fits" % (crpix,))
        if not np.isfinite(img).all():
            raise RuntimeError("underlay face %d has no-data pixels" % k)
        code, a_, b_, c_, _ = encode(img, UNDERLAY_STEP_R / ENC_Q)
        fname, oname = "underlay_halpha_%d.png" % k, "underlay_halpha_%d_q.png" % k
        save_png16(os.path.join(out_dir, fname), code)
        dec_l0 = decode(code, a_, b_, c_)
        ov = bin_mean(dec_l0, OVERVIEW)
        v = np.log1p(np.maximum(ov - c_, 0.0) / a_) / b_
        save_png16(os.path.join(out_dir, oname), np.clip(np.rint(v) + 1.0, 1.0, 65535.0).astype(np.uint16))
        nbytes = os.path.getsize(os.path.join(out_dir, fname)) + os.path.getsize(os.path.join(out_dir, oname))
        total += nbytes
        # hips2fits writes a TAN about Dec = +90 with FITS's default LONPOLE for that one case (0, not 180): the
        # image it returns for (ra, +90) is the usual north-up TAN about (ra + 180, +90). Measured: against the
        # per-field cutouts the north face correlates at -0.10 as (0, 90) and 0.9999 as (180, 90). The south
        # pole and every other centre follow the usual convention. check_nebula_layers.py holds this.
        if dec == 90.0:
            ra = (ra + 180.0) % 360.0
        faces.append({"id": "underlay_%d" % k, "ra": ra, "dec": dec, "width": n, "height": n,
                      "scale_arcsec": scale_deg * 3600.0,
                      "lines": {"halpha": {"file": fname, "overview": oname, "a": a_, "b": b_, "c": c_,
                                           "wavelength_nm": LINES["halpha"][1], "peak_R": float(img.max()),
                                           "median_R": float(np.median(img)), "background_R": 0.0,
                                           "noise_R": UNDERLAY_STEP_R / ENC_Q, "bytes": nbytes}}})
        print("  underlay face %d (%5.1f, %5.1f)  median %.2f R  peak %.0f R  %d KB" % (
            k, ra, dec, np.median(img), img.max(), nbytes // 1024), flush=True)
    return {
        "id": "halpha_allsky", "name": "All-sky H-alpha (Finkbeiner 2003 composite of WHAM, VTSS and SHASSA)",
        "source": "finkbeiner", "licence": "ODbL-1.0 (the CDS HiPS CDS/P/Finkbeiner; see LICENSE.txt)",
        "line": "halpha", "resolution_arcmin": CAL_BEAM,
        "projection": "six cube faces, each a layer entry: TAN about its (ra, dec), %g degrees wide, so a face "
                      "reaches 1 degree past the cube's edge and neighbours overlap" % UNDERLAY_FOV,
        "composite": "absolute Rayleighs under every layer: out = out (1 - alpha) + R alpha per face in this "
                     "order, alpha = coverage x smoothstep(distance to the face's edge / feather_px). No "
                     "background is subtracted. A layer's H-alpha then goes over it minus its border_match "
                     "surface instead of its background_R",
        "calibration": "the composite's own Rayleighs, unchanged (it is the scale every layer's H-alpha is fitted "
                       "to): WHAM's 1 degree beam north of Dec -30 where VTSS has no field, SHASSA and VTSS at "
                       "6 arcmin elsewhere; continuum-subtracted, geocoronal line removed, [NII] partly inside the "
                       "wide-field surveys' filters; bright cores clip (SHASSA near 9.5 kR)",
        "feather_px": UNDERLAY_FEATHER_PX, "bytes": total, "faces": faces,
    }


def border_match(L, e, line="halpha", segments=12):
    """What a layer's line reads above its surroundings along its border, as a bilinear surface in the layer's
    pixel: S = s0 + s1 u + s2 v + s3 u v, u = (col - (W - 1)/2) / (W/2), v = (row - (H - 1)/2) / (H/2) (row 0 =
    north). The surroundings are the underlay for H-alpha and zero for [OIII] and [SII] (no survey of them exists).
    Fitted to the medians of (layer - surroundings) in `segments` stretches of each side of a ring two feather
    widths deep: a median, so a filament that crosses the border does not pull it; four numbers, so it cannot
    follow one. L: nebula_layers.Layers on the built folder (the shipped codes are what the loader will see)."""
    import nebula_layers as nl
    img = L.image(e["id"], line)
    H, W = img.shape
    feather = min(max(0.05 * min(W, H), 4.0), nl.FEATHER_MAX_PX)
    ring = int(min(math.ceil(2.0 * feather), min(W, H) // 4))
    st = max(1, min(W, H) // 600)
    rows, cols = np.mgrid[0:H:st, 0:W:st]
    d4 = np.stack([rows, H - 1 - rows, cols, W - 1 - cols])               # distance to N, S, E, W
    keep = d4.min(axis=0) < ring
    rows, cols, side = rows[keep], cols[keep], d4.argmin(axis=0)[keep]
    diff = img[rows, cols]
    if line == "halpha":
        ra, dec = nl.layer_pixel_to_sky(e, cols, rows)
        diff = diff - L.underlay_at(ra, dec)
    against = "underlay" if line == "halpha" else "zero"
    u = (cols - (W - 1) / 2.0) / (W / 2.0)
    v = (rows - (H - 1) / 2.0) / (H / 2.0)
    seg = np.floor(np.where(side < 2, cols / float(W), rows / float(H)) * segments).astype(int)
    pts = []
    for s_ in range(4):
        for g_ in range(segments):
            m = (side == s_) & (seg == g_) & np.isfinite(diff)
            if m.sum() >= 10:
                pts.append((u[m].mean(), v[m].mean(), float(np.median(diff[m]))))
    if len(pts) < 8:
        return None
    pts = np.array(pts)
    A = np.stack([np.ones(len(pts)), pts[:, 0], pts[:, 1], pts[:, 0] * pts[:, 1]], axis=1)
    coef, *_ = np.linalg.lstsq(A, pts[:, 2], rcond=None)
    method = "bilinear fit to segment medians of (layer - %s) along the border" % against
    tilt = float(np.abs(coef[1:]).sum())
    if tilt > BORDER_TILT_MAX_R:
        # More tilt than a zero-level error can be: the underlay does not resolve this field (WHAM's 1 degree
        # beam smears a neighbour into one side), or the nebula itself runs off one side. Bending the layer to
        # follow it would trade a soft edge for a wrong nebula, and measured it buys little (2026-12-12: the
        # bilinear term lowers the H-alpha border's rms by under 20 % in every field but the Flaming Star).
        # Only the level is matched.
        coef = np.array([float(np.median(pts[:, 2])), 0.0, 0.0, 0.0])
        method = "median of (layer - %s) along the border (the bilinear fit tilts %.0f R: not used)" % (against, tilt)
    res = pts[:, 2] - A @ coef
    return {"against": against, "surface": [float("%.6g" % c) for c in coef], "rms_R": float(np.sqrt(np.mean(res ** 2))),
            "max_R": float(np.abs(res).max()), "points": len(pts), "ring_px": ring, "method": method}


def build_object(obj, cache_root, float_root, out_dir, median_gain=None):
    """Build every line of one object. Returns its manifest entry, or raises."""
    src = SOURCES[obj["source"]]
    cache = os.path.join(cache_root, obj["id"])
    n = grid_n(obj["fov"], obj["scale"])
    wf = wide_fov(obj["fov"])
    ncal = int(round(wf * 60.0))
    ra, dec = obj["ra"], obj["dec"]
    cal, cal_scale, _ = fetch(cache, "cal", CAL_HIPS, ra, dec, wf, ncal)
    mw, _, _ = fetch(cache, "halpha_wide", src["hips"]["halpha"], ra, dec, wf, ncal * 2)
    mw = mw * src["unit"]
    # The fit, over 30 - 300 R. Three things must hold besides the scatter and the lever arm:
    #  - the composite RESOLVES the field. It is SHASSA (or VTSS) at 6' where they exist and WHAM's 1 degree beam
    #    elsewhere (most of the northern sky), and there a 6' fit is biased low (slopes 0.3 - 0.8) and means
    #    nothing. Test: the 20' high-pass of both maps, taken over the fitted pixels only, must correlate
    #    (0.97 - 0.99 where resolved, 0.1 - 0.8 where not; 2026-12-12).
    #  - the slope is the same over 10 - 300 R, within 5%: a beam mismatch or partial coverage gives a slope
    #    that depends on the range (Soul 0.69 / 0.82, Pacman 0.78 / 0.89, Wizard 0.77 / 0.93, IC 443 0.66 / 0.83).
    fit, corr, fits = None, 0.0, []
    beam_px = CAL_BEAM / (cal_scale * 60.0)
    for lo, hi in ((30.0, 300.0), (10.0, 300.0)):
        fits.append(scale_transfer(cal, mw, 2, beam_px, lo, hi))
    g, o, rms, nfit, table, sm, used = fits[0]
    if nfit >= 200 and g > 0.0 and rms <= 0.05 * 270.0:
        s20 = 20.0 / (cal_scale * 60.0) / 2.3548
        w = ndimage.gaussian_filter(used.astype(float), s20)
        hc = cal - ndimage.gaussian_filter(np.where(used, cal, 0.0), s20) / np.maximum(w, 1e-3)
        hs = sm - ndimage.gaussian_filter(np.where(used, sm, 0.0), s20) / np.maximum(w, 1e-3)
        k = used & (w > 0.3)
        corr = float(np.corrcoef(hc[k], hs[k])[0, 1]) if k.sum() > 100 else 0.0
        span = float(np.percentile(sm[used], 98) - np.percentile(sm[used], 2)) * g
        stable = fits[1][3] >= 200 and abs(fits[1][0] / g - 1.0) <= 0.05
        if corr >= 0.9 and stable and span > max(6.0 * rms, 30.0):
            fit = {"method": "linear fit to the Finkbeiner composite", "range_R": [30.0, 300.0], "slope": g,
                   "offset_R": o, "rms_R": rms, "pixels": nfit, "span_R": span, "highpass_corr": corr,
                   "slope_10_300": fits[1][0],
                   "survey_over_morphology_by_bin": [[b0, b1, cnt, round(r, 4)] for b0, b1, cnt, r in table]}
    if fit is None:
        if median_gain is None:
            raise RuntimeError("no usable scale fit in the %g deg field" % wf)
        # No slope of its own: too little 10 - 300 R emission for a lever arm, or the composite is WHAM's 1 degree
        # beam here. The source's own scale (NSNS is itself calibrated on WHAM) times the median slope of the
        # fields the composite does resolve, with the offset that matches the composite's median.
        g = median_gain
        o = float(np.nanmedian(cal) - g * np.nanmedian(sm))
        fit = {"method": "median slope of the fields the composite resolves (no fit here: too faint, or the "
                         "composite does not resolve it)", "range_R": None, "highpass_corr": corr,
               "rejected_slope_30_300": fits[0][0], "rejected_slope_10_300": fits[1][0],
               "slope": g, "offset_R": o, "rms_R": float(np.nanstd(cal - (g * sm + o))), "pixels": 0}
    g, o = fit["slope"], fit["offset_R"]

    deep = gaia_field(cache, ra, dec, obj["fov"], src["blind_g"])
    st = deep[deep[:, 2] < 12.0]
    faint = deep[:, 2] >= 12.0
    entry = {"id": obj["id"], "name": obj["name"], "catalog": obj["catalog"], "source": obj["source"],
             "licence": src["licence"], "resolution_arcsec": max(src["resolution"], obj["scale"]),
             "ra": ra, "dec": dec, "width": n, "height": n, "lines": {}}
    if obj.get("caveat"):                                  # a known defect of this object, from the list
        entry["caveat"] = obj["caveat"]
    os.makedirs(os.path.join(float_root, obj["id"]), exist_ok=True)
    ha_holes = None
    for line, hips in src["hips"].items():
        morph, scale_deg, crpix = fetch(cache, line, hips, ra, dec, obj["fov"], n)
        if abs(crpix[0] - n / 2.0) > 1e-6 or abs(crpix[1] - n / 2.0) > 1e-6:
            raise RuntimeError("unexpected CRPIX %r from hips2fits" % (crpix,))
        nodata = 1.0 - float(np.isfinite(morph).mean())
        if nodata > 0.25:
            raise RuntimeError("%s: %.0f%% of the field has no data" % (line, 100.0 * nodata))
        hole = ~np.isfinite(morph)
        raw = g * morph * src["unit"] + (o if line == "halpha" else 0.0)
        work = np.where(hole, np.nanmedian(raw), raw)
        xs, ys = sky_to_pix(st[:, 0], st[:, 1], ra, dec, scale_deg, n)
        fx, fy = sky_to_pix(deep[faint, 0], deep[faint, 1], ra, dec, scale_deg, n)
        star_lim = star_limit_map(morph.shape, fx, fy, deep[faint, 2]) * g
        noise = noise_floor(work)
        cat, rep_cat = remove_stars(work, xs, ys, st[:, 2], 12.0, floor=noise, px_arcsec=scale_deg * 3600.0,
                                    holes_only=bool(src.get("holes_only")))
        out, rep_blind, holes = blind_point_sources(cat, noise, star_lim,
                                                    halpha_holes=None if line == "halpha" else ha_holes)
        if line == "halpha":
            ha_holes = holes
        rep_blind["faint_stars"] = int(faint.sum())
        rep_blind["star_mask_fraction"] = float((star_lim > 0).mean())
        # what the blind pass did to the brightest compact structure (planetaries, M42's core)
        smo = ndimage.gaussian_filter(cat, 3.0)
        py, px = np.unravel_index(int(np.argmax(smo)), smo.shape)
        yy, xx = np.ogrid[:n, :n]
        r_core = min(5.0, 0.25 * obj["fov"] * 60.0) * 60.0 / (scale_deg * 3600.0)
        core = (xx - px) ** 2 + (yy - py) ** 2 <= r_core ** 2
        rep_blind["core_radius_arcmin"] = r_core * scale_deg * 60.0
        rep_blind["core_flux_change_fraction"] = float((out[core].sum() - cat[core].sum()) / (abs(cat[core].sum()) + 1e-9))
        rep_blind["core_masked_px"] = int((out[core] != cat[core]).sum())
        layer = np.where(hole, np.nan, out)

        fin = np.isfinite(layer)
        peak = float(np.nanmax(layer))
        plateau = fin & (layer >= 0.97 * peak)
        edge = np.concatenate([layer[:20].ravel(), layer[-20:].ravel(), layer[:, :20].ravel(), layer[:, -20:].ravel()])
        bg = float(np.nanmedian(edge))
        total = float(np.nansum(layer - bg))
        px_am2 = (scale_deg * 60.0) ** 2
        top = np.sort(layer[fin], axis=None)[-20:]
        clips = bool((top[-1] - top[0]) < 0.002 * top[-1] or plateau.sum() > 500)   # 20 brightest px within 0.2%
        if src.get("clip_raw") and np.nanmax(morph) * src["unit"] >= 0.9 * src["clip_raw"]:
            clips = True                                          # a known ceiling of the source (SHASSA: 9.5 kR)

        code, a_, b_, c_, nlow = encode(layer, noise)
        fname = "%s_%s.png" % (obj["id"], line)
        save_png16(os.path.join(out_dir, fname), code)
        dec_l0 = decode(code, a_, b_, c_)
        ov = bin_mean(np.where(np.isfinite(dec_l0), dec_l0, c_), OVERVIEW)
        ov_valid = bin_mean(np.isfinite(dec_l0).astype(float), OVERVIEW) > 0.5
        v = np.log1p(np.maximum(ov - c_, 0.0) / a_) / b_
        ov_code = np.where(ov_valid, np.clip(np.rint(v) + 1.0, 1.0, 65535.0), 0.0).astype(np.uint16)
        oname = "%s_%s_q.png" % (obj["id"], line)
        save_png16(os.path.join(out_dir, oname), ov_code)
        np.save(os.path.join(float_root, obj["id"], line + ".npy"), layer.astype(np.float32))
        np.save(os.path.join(float_root, obj["id"], line + "_before_blind.npy"), cat.astype(np.float32))
        np.save(os.path.join(float_root, obj["id"], line + "_before_stars.npy"), work.astype(np.float32))

        entry["scale_arcsec"] = scale_deg * 3600.0
        entry["lines"][line] = {
            "file": fname, "overview": oname, "a": a_, "b": b_, "c": c_,
            "wavelength_nm": LINES[line][1], "peak_R": peak, "background_R": bg, "noise_R": noise,
            "sum_R_arcmin2": total * px_am2,
            "clips": clips, "plateau_arcmin2": float(plateau.sum() * px_am2) if clips else 0.0,
            "plateau_flux_fraction": float(np.nansum(layer[plateau] - bg) / total) if clips and total > 0 else 0.0,
            "nodata_fraction": nodata, "clipped_low_px": nlow,
            "scale": fit if line == "halpha" else {"method": "the source's own line scale times the H-alpha slope, no offset",
                                                    "slope": g, "offset_R": 0.0},
            "stars_catalogue": {k_: (round(v_, 3) if isinstance(v_, float) else v_) for k_, v_ in rep_cat.items()
                                if k_ != "stars"},
            "stars_blind": rep_blind,
            "bytes": os.path.getsize(os.path.join(out_dir, fname)) + os.path.getsize(os.path.join(out_dir, oname)),
        }
        entry["lines"][line]["stars_catalogue"]["flux_removed_fraction"] = \
            float(rep_cat["removed_flux_R_px"] / (np.abs(work).sum() + 1e-9))
        print("  %-13s %-6s peak %8.0f R  bg %6.1f  noise %5.2f  slope %.3f  cat %d/%d  blind %d (%.3f%% |flux|)%s  %d KB" % (
            obj["id"], line, peak, bg, noise, g, rep_cat["flagged"], rep_cat["tested"], rep_blind["removed"],
            100.0 * rep_blind["abs_flux_changed_fraction"], "  CLIPS" if clips else "",
            entry["lines"][line]["bytes"] // 1024), flush=True)
    return entry


MANIFEST_HEAD = {
    "format": "sat-light-sim nebula layers",
    "version": 1,
    "generated_by": "tools/photo/make_nebula_layer.py from data/dso_nebula_layers.json",
    "licence": "CC BY-NC-SA 4.0 for every layer with source 'nsns' (derived from the Northern Sky Narrowband Survey "
               "DR0.2, Stefan Ziegenbalg); see LICENSE.txt in this folder",
    "unit": "Rayleigh: 1 R = 1e6 / (4 pi) photons cm^-2 s^-1 sr^-1 = 0.0187040 photons s^-1 m^-2 arcsec^-2 "
            "(any wavelength); energy = photons x h c / wavelength",
    "image": "16-bit greyscale PNG, one per object per line; '<file>' at the layer's scale and '<overview>' binned "
             "4 x 4 (mean of the decoded values, same constants)",
    "decode": "v = stored 16-bit value; v == 0: no data; else R = c + a * (exp(b * (v - 1)) - 1), with the "
              "line's a, b, c from this manifest. Quantisation: |R_decoded - R_true| <= (exp(b / 2) - 1) * (R - c + a), i.e. "
              "0.5 x the noise floor at the faint end and 0.1% of the value at the bright end",
    "wcs": "gnomonic (TAN) about (ra, dec) J2000 / ICRS, north up, no rotation. The FIRST pixel of the file (col 0, "
           "row 0) is the NORTH-EAST corner: +col is west, +row is south. For a pixel centre (col, row), 0-based: "
           "xi = -(col - (width/2 - 1)) * s, eta = -(row - height/2) * s, with s = scale_arcsec in radians and "
           "(xi, eta) the standard coordinates (east, north) on the tangent plane. The overview maps as "
           "col = 4 * col_q + 1.5, row = 4 * row_q + 1.5",
    "minification": "decode to linear Rayleighs FIRST, then average (2 x 2 box mips of the decoded image, or the "
                    "overview for a field coarser than 4 layer pixels per output pixel); never average stored values. "
                    "Do not clamp negative values before averaging: the noise is zero-mean about the background",
    "lines": {k: {"label": v[0], "wavelength_nm": v[1]} for k, v in LINES.items()},
    "border_match": "per line, when the manifest has an underlay: surface = [s0, s1, s2, s3], the bilinear "
                    "surface S = s0 + s1 u + s2 v + s3 u v in Rayleighs, u = (col - (width - 1)/2) / (width/2), "
                    "v = (row - (height - 1)/2) / (height/2), evaluated at the layer pixel under an output "
                    "pixel's centre: what the layer reads along its border above the underlay (H-alpha) or above "
                    "zero ([OIII], [SII]: 'against'). A reader that draws the underlay subtracts S where it would "
                    "subtract background_R, in every line; rms_R / max_R are the misfit of the border's segment medians",
    "fields": "per line: peak_R, background_R (median of the field edge: the layer includes the diffuse sky around "
              "the object), noise_R (fluctuation at 10-50 arcsec scales in the quietest tenth of the field), clips (the "
              "source saturates: its 20 brightest pixels agree to 0.2%; "
              "plateau_arcmin2 within 3% of the peak carrying plateau_flux_fraction of the field's flux above "
              "background; the true core is brighter), scale (how the Rayleigh scale was set), stars_catalogue / "
              "stars_blind (what the two star-removal passes changed)",
}


def main(argv):
    ap = argparse.ArgumentParser(description="Build the calibrated nebula emission layers (Rayleighs) of "
                                             "data/dso_nebula_layers.json into assets/dso/nebulae/.")
    ap.add_argument("--only", nargs="*", help="object ids (default: every object of the list; none: no object)")
    ap.add_argument("--underlay", action="store_true", help="(re)build the all-sky H-alpha underlay")
    ap.add_argument("--download-only", action="store_true", help="fill build/dso_cache/layers/ and stop")
    ap.add_argument("--no-download", action="store_true", help="build from the cache only")
    ap.add_argument("--workers", type=int, default=3, help="simultaneous requests while downloading")
    a = ap.parse_args(argv)

    with open(os.path.join(ROOT, "data", "dso_nebula_layers.json"), encoding="utf-8") as f:
        objs = json.load(f)["objects"]
    skipped = {o["id"]: o["skip"] for o in objs if o.get("skip")}
    todo = [o for o in objs if (a.only is None or o["id"] in a.only) and o["id"] not in skipped]
    cache_root = os.path.join(ROOT, "build", "dso_cache", "layers")
    float_root = os.path.join(ROOT, "build", "dso_layers")
    out_dir = os.path.join(ROOT, "assets", "dso", "nebulae")
    os.makedirs(out_dir, exist_ok=True)

    if not a.no_download:
        print("[1] downloads (cached in build/dso_cache/layers/)")
        download_all(todo, cache_root, a.workers)
    if a.download_only:
        return 0

    # resumable: a built object's entry is kept in build/dso_layers/<id>/entry.json
    print("[2] layers")
    entries, failed, faint = {}, {}, []
    for o in todo:
        stale = os.path.join(float_root, o["id"], "entry.json")     # a rebuilt object never keeps its old entry
        if os.path.isfile(stale):
            os.remove(stale)
        try:
            entries[o["id"]] = build_object(o, cache_root, float_root, out_dir)
        except RuntimeError as e:
            if "no usable scale fit" in str(e):
                faint.append(o)
            else:
                failed[o["id"]] = str(e)
                print("  %-13s NOT BUILT: %s" % (o["id"], e), flush=True)
        except Exception as e:                                      # noqa: BLE001 - a missing download, mostly
            failed[o["id"]] = "%s: %s" % (type(e).__name__, str(e)[:200])
            print("  %-13s NOT BUILT: %s" % (o["id"], failed[o["id"]]), flush=True)
    for o in todo:
        if o["id"] in entries:
            with open(os.path.join(float_root, o["id"], "entry.json"), "w", encoding="utf-8", newline="\n") as f:
                json.dump(entries[o["id"]], f)
    # every object ever built counts towards the median slope and the manifest
    built = {}
    for o in objs:
        p = os.path.join(float_root, o["id"], "entry.json")
        if os.path.isfile(p) and o["id"] not in skipped:
            with open(p, encoding="utf-8") as f:
                built[o["id"]] = json.load(f)
    by_src = {}
    for e in built.values():
        sc = e["lines"]["halpha"]["scale"]
        if sc.get("range_R"):
            by_src.setdefault(e["source"], []).append(sc["slope"])
    for o in faint:
        gs = by_src.get(o["source"], [])
        try:
            if len(gs) < 3:
                raise RuntimeError("no usable scale fit and fewer than 3 fitted objects of source '%s'" % o["source"])
            built[o["id"]] = build_object(o, cache_root, float_root, out_dir, float(np.median(gs)))
            with open(os.path.join(float_root, o["id"], "entry.json"), "w", encoding="utf-8", newline="\n") as f:
                json.dump(built[o["id"]], f)
        except Exception as e:                                      # noqa: BLE001
            failed[o["id"]] = "%s: %s" % (type(e).__name__, str(e)[:200])
            print("  %-13s NOT BUILT: %s" % (o["id"], failed[o["id"]]), flush=True)

    # the underlay: built on request, kept (like an object) in build/dso_layers/_underlay/entry.json
    upath = os.path.join(float_root, "_underlay", "entry.json")
    if a.underlay:
        print("[2b] underlay")
        os.makedirs(os.path.dirname(upath), exist_ok=True)
        with open(upath, "w", encoding="utf-8", newline="\n") as f:
            json.dump(build_underlay(cache_root, out_dir, not a.no_download), f)
    underlay = None
    if os.path.isfile(upath):
        with open(upath, encoding="utf-8") as f:
            underlay = json.load(f)

    man = dict(MANIFEST_HEAD)
    man["slope_summary"] = {s: {"n": len(g), "median": float(np.median(g)), "min": float(min(g)), "max": float(max(g))}
                            for s, g in by_src.items()}
    man["layers"] = [built[o["id"]] for o in objs if o["id"] in built]
    man["not_built"] = [{"id": o["id"], "name": o["name"], "reason": skipped.get(o["id"]) or failed.get(o["id"], "not attempted")}
                        for o in objs if o["id"] not in built]
    tot = sum(l["bytes"] for e in man["layers"] for l in e["lines"].values()) + (underlay["bytes"] if underlay else 0)

    def write_manifest():
        with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
            f.write("{\n")
            for k, v in man.items():
                if k in ("layers", "not_built"):
                    f.write(' "%s": [\n%s\n ],\n' % (k, ",\n".join("  " + json.dumps(e) for e in v)))
                elif k == "underlay":
                    head = {k_: v_ for k_, v_ in v.items() if k_ != "faces"}
                    f.write(' "underlay": {%s, "faces": [\n%s\n ]},\n' % (
                        json.dumps(head)[1:-1], ",\n".join("  " + json.dumps(e) for e in v["faces"])))
                else:
                    f.write(' "%s": %s,\n' % (k, json.dumps(v)))
            f.write(' "bytes_total": %d\n}\n' % tot)

    for e in man["layers"]:
        for ln in e["lines"].values():
            ln.pop("border_match", None)
    if underlay:
        man["underlay"] = underlay
        write_manifest()                                        # the reader needs the faces to fit against
        import nebula_layers
        L = nebula_layers.Layers(out_dir)
        print("[3] border match (layer - underlay along each border for H-alpha, layer - 0 for the others; bilinear surface)")
        for e in man["layers"]:
            for line in e["lines"]:
                bm = border_match(L, e, line)
                if bm:
                    e["lines"][line]["border_match"] = bm
                    print("  %-13s %-6s surface %s  rms %.1f R  max %.1f R (noise %.2f R)%s" % (
                        e["id"], line, " ".join("%7.1f" % c for c in bm["surface"]), bm["rms_R"], bm["max_R"],
                        e["lines"][line]["noise_R"], "" if bm["method"].startswith("bilinear") else "  level only"), flush=True)
    write_manifest()
    print("[4] manifest: %d objects, %d images%s, %.1f MB; not built: %s" % (
        len(man["layers"]), 2 * sum(len(e["lines"]) for e in man["layers"]),
        " + the underlay's 12" if underlay else "", tot / 1e6,
        ", ".join(e["id"] for e in man["not_built"]) or "none"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
