#!/usr/bin/env python3
"""
make_nebula_layer.py - a calibrated emission layer for a showpiece nebula (photo mode, workstream F, 2026-12-11).
Prototype: M42 in H-alpha.

    python tools/photo/make_nebula_layer.py                 # M42; downloads into build/dso_cache/layers/m42_halpha/
    python tools/photo/make_nebula_layer.py --name m8_halpha --ra 270.92 --dec -24.38 --fov 1.5

The layer is LINEAR PHYSICAL SURFACE BRIGHTNESS in Rayleighs (1 R = 1e6 / (4 pi) photons cm^-2 s^-1 sr^-1; at
H-alpha 2.409e-7 erg cm^-2 s^-1 sr^-1 = 5.661e-18 erg cm^-2 s^-1 arcsec^-2), not a picture: photo mode turns it into
electrons with  e-/px/s = I[R] * (1e10 / 4 pi) * pixel_solid_angle[sr] * A_eff[m^2] * tau * QE * T_filter(656.3 nm).

PIPELINE ("a calibrated survey sets the absolute scale, a higher-resolution image supplies the morphology"):
  1. Cutouts on ONE tangent-plane grid from CDS hips2fits (no reprojection code here): the calibration survey over a
     wide field, the morphology image over the same wide field (coarse) and over the layer field (fine).
  2. Scale transfer. The morphology image is smoothed to the calibration survey's beam and fitted against it,
     cal = gain * morph + offset, ONLY over pixels the calibration survey can be trusted in (--cal-range, default
     30-300 R, and at least 2.5 beams away from anything brighter than 3x that): the camera-lens surveys SATURATE in bright cores (SHASSA clips near 9.5 kR, the Finkbeiner
     composite reads 5 kR at the Trapezium where the truth at its 6' beam is ~80 kR), so totals must never be
     matched - the faint, linear skirt carries the scale and the linear high-resolution image carries it inwards.
  3. layer = gain * morph_fine + offset.
  4. Catalogue stars are removed: the app draws stars itself, so a star left in the layer is counted twice. Every
     Gaia DR3 star brighter than --star-limit (the photo mode's shipped star tier) is tested for a compact residual
     against its surroundings and, where one stands out, the disc is replaced by a smooth fill from the pixels
     around it. A continuum-subtracted narrowband image has few residuals; a broadband or unsubtracted one has all
     of them, and the same step handles both.
  5. Checks: the integrated flux in apertures, against the extinction-free H-alpha flux that the published radio
     free-free flux density of the nebula implies (the observed value must sit below it by a plausible extinction);
     a plateau test (many pixels within 3% of the peak = the morphology source itself clips); --compare prints
     every reachable calibrated survey's integrals side by side.

WHAT THE M42 BUILD SHOWS (2026-12-11): Finkbeiner and NSNS agree to 1% at 30-100 R and the transfer gain is 0.90;
above ~300 R the Finkbeiner / SHASSA / VTSS maps fall away (ratio 0.21 above 10 kR). The layer holds 0.94 R sr
(2.25e-7 erg cm^-2 s^-1) inside 30', 0.66 of the 1.41 R sr that 374 Jy at 1.42 GHz implies without extinction:
mean A(H-alpha) 0.45 mag. NSNS itself clips at ~1.4e5 R over the central 11 arcmin^2, so that total is a lower
limit and the Trapezium core needs a deeper-well source (HST mosaics, matched patch by patch).

SOURCES AND LICENCES (the trail of the default M42 build; nothing downloaded is committed):
  calibration  Finkbeiner (2003, ApJS 146, 407) all-sky H-alpha composite of WHAM + VTSS + SHASSA, 6' FWHM, Rayleighs.
               CDS HiPS "CDS/P/Finkbeiner" (ODbL-1.0). SHASSA: Gaustad et al. 2001, PASP 113, 1326 (NSF-supported);
               VTSS: Dennison et al. 1998, PASA 15, 147; WHAM: Haffner et al. 2003, ApJS 149, 405 (NSF-funded).
  morphology   Northern Sky Narrowband Survey DR0.2, H-alpha (continuum removed, linear, itself scaled to WHAM),
               Stefan Ziegenbalg, http://www.simg.de/nebulae3/dr0_2 - CC BY-NC-SA 4.0. NON-COMMERCIAL and
               SHARE-ALIKE: a layer built from it carries the same licence. That is acceptable for a prototype and
               needs the user's decision before anything ships (see the workstream's findings).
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
import urllib.parse
import urllib.request

import numpy as np
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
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
            return 0.0, 0.0, float("nan"), int(ok.sum()), [], sm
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
    return float(g), float(o), rms, int(ok.sum()), table, sm


def remove_stars(img, xs, ys, mags, glim, sigma_cut=4.0):
    """Replace compact residuals at catalogue star positions by a smooth fill. Returns (image, report)."""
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
        r_ap = float(np.clip(2.5 + 0.9 * (glim - g), 2.5, 9.0))             # px: brighter star, wider disc
        cut = img[yi - 14:yi + 15, xi - 14:xi + 15]
        ann = cut[(rr > r_ap + 1.0) & (rr <= r_ap + 5.0)]
        bg = np.median(ann)
        sig = 1.4826 * np.median(np.abs(ann - bg)) + 1e-9
        core = cut[rr <= 1.5].mean()
        # a residual: stands out of the local structure, or is a hole / spike of over half the local level
        # (continuum subtraction leaves HOLES at bright stars)
        if abs(core - bg) > sigma_cut * sig or abs(core - bg) > 0.5 * abs(bg):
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


# The calibrated H-alpha surveys reachable as CDS HiPS (label, id, factor to Rayleighs, pixels across --wide-fov).
SURVEYS = [
    ("Finkbeiner composite (6')", "CDS/P/Finkbeiner", 1.0, 1),
    ("SHASSA continuum-subtracted (0.8', dR)", "CDS/P/SHASSA/FL", 0.1, 2),
    ("SHASSA H-alpha raw (0.8', dR)", "CDS/P/SHASSA/H", 0.1, 2),
    ("VTSS continuum-corrected (1.6')", "CDS/P/VTSS/HaCC", 1.0, 1),
    ("WHAM (1 deg beam)", "ov-gso/P/WHAM", 1.0, 1),
    ("NSNS DR0.2 H-alpha (5\")", "simg.de/P/NSNS/DR0_2/halpha", 1.0, 2),
]


def compare_surveys(cache, ra, dec, fov):
    """Aperture integrals of every reachable calibrated survey on the wide field (R arcmin^2, background from the
    annulus at 0.83-0.98 of the half-field removed): how far the surveys agree, and where each one saturates."""
    half = fov * 30.0
    radii = [r for r in (3.0, 6.0, 10.0, 20.0, 30.0, 60.0) if r < 0.8 * half]
    print("  %-40s %6s %8s  %s" % ("survey", "bg R", "max R", "  ".join("r<%g'" % r for r in radii)))
    for label, hips, k, mult in SURVEYS:
        try:
            img, sc = cutout(cache, "cmp_" + hips.replace("/", "_").replace(".", "_"), hips, ra, dec, fov,
                             int(round(fov * 60.0)) * mult)
        except Exception as e:                                  # outside the survey, or the service refused
            print("  %-40s unavailable (%s)" % (label, str(e)[:60]))
            continue
        img = img * k
        n = img.shape[0]
        y, x = np.indices(img.shape)
        r = np.hypot(x - (n / 2.0 - 1.0), y - (n / 2.0 - 1.0)) * sc * 60.0
        bg = float(np.nanmedian(img[(r > 0.83 * half) & (r < 0.98 * half)]))
        ints = [float(np.nansum(img[r <= R] - bg) * (sc * 60.0) ** 2) for R in radii]
        print("  %-40s %6.0f %8.0f  %s" % (label, bg, np.nanmax(img), "  ".join("%.2e" % v for v in ints)))


def radio_to_halpha(s_jy, nu_ghz, te=9000.0):
    """Extinction-free integral of I(H-alpha) [R sr] implied by an optically thin free-free flux density.
    Dickinson, Davies & Davis (2003, MNRAS 341, 369, eq. 11): T_b / I_Ha = 8.396 mK/R a nu^-2.1 T4^0.667
    10^(0.029/T4) (1 + 0.08), with the Gaunt correction a ~ 0.98 at these frequencies and temperatures."""
    t4 = te / 1.0e4
    mk_per_r = 8.396 * 0.98 * nu_ghz ** -2.1 * t4 ** 0.667 * 10.0 ** (0.029 / t4) * 1.08
    lam = 29.9792458 / nu_ghz                                               # cm
    jy_per_r_sr = 2.0 * 1.380649e-16 * (mk_per_r * 1e-3) / lam ** 2 * 1e23   # S = 2 k T_b Omega / lambda^2
    return s_jy / jy_per_r_sr


def log_png(img, lo, hi):
    t = np.clip(np.log(np.maximum(img, lo) / lo) / math.log(hi / lo), 0.0, 1.0)
    return (255.0 * t).astype(np.uint8)[::-1]                                # north up, east left


def main(argv):
    ap = argparse.ArgumentParser(description="Calibrated H-alpha emission layer (Rayleighs) for one nebula.")
    ap.add_argument("--name", default="m42_halpha")
    ap.add_argument("--ra", type=float, default=83.8186, help="field centre, deg J2000 (default: theta1 Ori C)")
    ap.add_argument("--dec", type=float, default=-5.3897)
    ap.add_argument("--fov", type=float, default=2.0, help="layer field, deg")
    ap.add_argument("--scale", type=float, default=6.0, help="layer pixel, arcsec")
    ap.add_argument("--cal-hips", default="CDS/P/Finkbeiner")
    ap.add_argument("--cal-beam", type=float, default=6.0, help="calibration survey FWHM, arcmin")
    ap.add_argument("--cal-range", type=float, nargs=2, default=(30.0, 300.0),
                    help="Rayleighs: the range the calibration survey is trusted in")
    ap.add_argument("--morph-hips", default="simg.de/P/NSNS/DR0_2/halpha")
    ap.add_argument("--wide-fov", type=float, default=4.0, help="scale-transfer field, deg")
    ap.add_argument("--star-limit", type=float, default=12.0, help="Gaia G limit of the removed stars")
    ap.add_argument("--radio", type=float, nargs=2, default=(374.0, 1.42), metavar=("JY", "GHZ"),
                    help="published free-free flux density for the flux check (default: M42, van der Werf & "
                         "Goss 1989, 374 Jy at 1.42 GHz)")
    ap.add_argument("--aperture", type=float, default=30.0, help="arcmin: the aperture of the flux check")
    ap.add_argument("--compare", action="store_true",
                    help="also print every reachable calibrated survey's aperture integrals on the wide field")
    a = ap.parse_args(argv)

    cache = os.path.join(ROOT, "build", "dso_cache", "layers", a.name)
    out = os.path.join(ROOT, "build", "dso_layers", a.name)
    os.makedirs(cache, exist_ok=True)
    os.makedirs(out, exist_ok=True)

    # ---- 1. cutouts on one grid
    print("[1] cutouts")
    n_cal = int(round(a.wide_fov * 60.0))                 # 1 arcmin pixels
    k = 2
    cal, cal_scale = cutout(cache, "cal", a.cal_hips, a.ra, a.dec, a.wide_fov, n_cal)
    morph_wide, _ = cutout(cache, "morph_wide", a.morph_hips, a.ra, a.dec, a.wide_fov, n_cal * k)
    n = int(round(a.fov * 3600.0 / a.scale))
    morph, scale_deg = cutout(cache, "morph", a.morph_hips, a.ra, a.dec, a.fov, n)
    scale_am = scale_deg * 60.0
    print("  calibration %s: %d px at %.2f', median %.0f, max %.0f" % (
        a.cal_hips, n_cal, cal_scale * 60.0, np.nanmedian(cal), np.nanmax(cal)))
    print("  morphology %s: %d px at %.2f\", median %.0f, max %.0f" % (
        a.morph_hips, n, scale_deg * 3600.0, np.nanmedian(morph), np.nanmax(morph)))

    if a.compare:
        print("[1b] calibrated surveys on the %g deg field (integrals in R arcmin^2)" % a.wide_fov)
        compare_surveys(cache, a.ra, a.dec, a.wide_fov)

    # ---- 2. scale transfer
    print("[2] scale transfer over %g - %g R of the calibration survey" % tuple(a.cal_range))
    g, o, rms, nfit, table, sm = scale_transfer(cal, morph_wide, k, a.cal_beam / (cal_scale * 60.0),
                                                a.cal_range[0], a.cal_range[1])
    print("  calibrated = %.4f * morphology %+.2f R   (rms %.1f R over %d px)" % (g, o, rms, nfit))
    holes = 1.0 - float(np.isfinite(morph).mean())
    if nfit < 200 or g <= 0.0 or rms > 0.05 * (a.cal_range[1] - a.cal_range[0]) or holes > 0.002:
        # Seen with sky-subtracted broadband stacks (SkyMapper r, ZTF r: the surveys' own background removal takes
        # the diffuse emission out, and bright cores are masked) and with photographic plates (DSS2: density, not
        # flux). Such an image cannot carry a physical scale.
        print("  REJECTED as a morphology source: %s" % ("; ".join(w for w in (
            "too few usable pixels" if nfit < 200 else "",
            "no positive linear relation to the calibrated survey" if g <= 0.0 else "",
            "fit rms %.0f R is over 5%% of the calibration range" % rms if rms > 0.05 * (a.cal_range[1] - a.cal_range[0]) else "",
            "%.1f%% of the layer field has no data" % (100.0 * holes) if holes > 0.002 else "") if w)))
        return 2
    print("  calibration survey / smoothed morphology by brightness (a falling ratio = the survey saturates):")
    for b0, b1, cnt, ratio in table:
        print("    %6g - %-6g R: %6d px  ratio %.3f" % (b0, b1, cnt, ratio))
    print("  peak at the calibration beam: survey %.0f R, morphology %.0f R" % (cal.max(), (g * sm + o).max()))

    # ---- 3. the layer
    layer = g * morph + o

    # ---- 4. stars
    print("[3] catalogue stars (Gaia DR3 G < %g)" % a.star_limit)
    st = gaia_stars(cache, a.ra, a.dec, a.fov * 0.75, a.star_limit)
    xs, ys = sky_to_pix(st[:, 0], st[:, 1], a.ra, a.dec, scale_deg, n)
    before = layer
    layer, rep = remove_stars(layer, xs, ys, st[:, 2], a.star_limit)
    print("  %d stars in the field, %d with a compact residual above 4 sigma -> %d px refilled" % (
        rep["tested"], rep["flagged"], rep["masked_px"]))
    print("  flux removed: %.3g R arcmin^2 (%.4f%% of the field's)" % (
        rep["removed_flux_R_px"] * scale_am ** 2, 100.0 * rep["removed_flux_R_px"] / before.sum()))

    # ---- 5. checks
    print("[4] integrated flux")
    edge = np.concatenate([layer[:20].ravel(), layer[-20:].ravel(), layer[:, :20].ravel(), layer[:, -20:].ravel()])
    bg = float(np.median(edge))
    radii = [3.0, 6.0, 10.0, 20.0, 30.0, 45.0, a.fov * 30.0 - 1.0]
    radii = sorted(set(r for r in radii + [a.aperture] if r <= a.fov * 30.0))
    ints = apertures(layer, scale_am, radii, bg)
    plateau = layer >= 0.97 * layer.max()
    print("  plateau check: %d px (%.2f arcmin^2) within 3%% of the peak%s" % (
        plateau.sum(), plateau.sum() * scale_am ** 2,
        " - THE MORPHOLOGY SOURCE CLIPS THERE; the core needs a deeper-well source" if plateau.sum() > 50 else ""))
    print("  background (field edge median) %.0f R; peak %.0f R (%.2e erg cm^-2 s^-1 arcsec^-2)" % (
        bg, layer.max(), layer.max() * R_TO_ERG_SR * ARCMIN2_SR / 3600.0))
    for r, v in zip(radii, ints):
        print("    r <= %5.1f': %.3e R arcmin^2 = %.3f R sr = %.3e erg cm^-2 s^-1" % (
            r, v, v * ARCMIN2_SR, v * ARCMIN2_SR * R_TO_ERG_SR))
    obs = ints[radii.index(a.aperture)] * ARCMIN2_SR
    pred = radio_to_halpha(a.radio[0], a.radio[1])
    a_ha = -2.5 * math.log10(obs / pred)
    print("  radio check: %.0f Jy at %.2f GHz (T_e 9000 K, optically thin) -> extinction-free H-alpha %.3f R sr "
          "= %.2e erg cm^-2 s^-1" % (a.radio[0], a.radio[1], pred, pred * R_TO_ERG_SR))
    print("  layer within %.0f': %.3f R sr = %.2f of it -> mean A(H-alpha) = %.2f mag" % (a.aperture, obs, obs / pred, a_ha))

    # ---- outputs
    from PIL import Image
    np.save(os.path.join(out, "layer_R.npy"), layer.astype(np.float32))
    write_fits(os.path.join(out, "layer_R.fits"), layer, a.ra, a.dec, scale_deg,
               [("BUNIT", "'Rayleigh'"), ("LINE", "'H-alpha 656.28 nm'")])
    lo, hi = max(5.0, bg * 0.5), max(layer.max(), 100.0)
    prev = os.path.join(out, "preview_log.png")
    Image.fromarray(log_png(layer, lo, hi)).save(prev)
    Image.fromarray(log_png(before, lo, hi)).save(os.path.join(out, "preview_log_before_star_removal.png"))
    # storage estimate: 16-bit log encoding (half-float in Rayleighs would overflow above 65504 R)
    enc = np.clip(np.log2(np.maximum(layer, 1.0)) / 20.0, 0.0, 1.0)          # 1 R .. 2^20 R
    p16 = os.path.join(out, "layer_log16.png")
    Image.fromarray((enc * 65535.0).astype(np.uint16)).save(p16)
    step = 2.0 ** (20.0 / 65535.0) - 1.0
    meta = {
        "name": a.name, "line": "H-alpha 656.28 nm", "unit": "Rayleigh",
        "ra": a.ra, "dec": a.dec, "fov_deg": a.fov, "scale_arcsec": scale_deg * 3600.0, "size_px": n,
        "calibration": {"hips": a.cal_hips, "beam_arcmin": a.cal_beam, "range_R": list(a.cal_range),
                        "gain": g, "offset_R": o, "rms_R": rms, "pixels": nfit,
                        "survey_over_morphology_by_bin": table},
        "morphology": {"hips": a.morph_hips},
        "stars": {k_: v for k_, v in rep.items() if k_ != "stars"},
        "background_R": bg, "peak_R": float(layer.max()), "plateau_px": int(plateau.sum()),
        "apertures_arcmin": radii, "integrals_R_arcmin2": ints,
        "radio_check": {"jy": a.radio[0], "ghz": a.radio[1], "te_K": 9000.0, "intrinsic_R_sr": pred,
                        "observed_R_sr": obs, "aperture_arcmin": a.aperture, "implied_A_halpha_mag": a_ha},
        "encoding": {"file": "layer_log16.png", "formula": "R = 2^(20 * v / 65535)", "step_fraction": step,
                     "bytes": os.path.getsize(p16)},
    }
    with open(os.path.join(out, "layer.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(meta, f, indent=1)
    print("[5] wrote %s" % out)
    print("  layer_R.npy / layer_R.fits (float32 Rayleighs, TAN WCS), layer.json")
    print("  layer_log16.png: %d KB for %dx%d px (16-bit log2, step %.4f%%)" % (
        os.path.getsize(p16) // 1024, n, n, 100.0 * step))
    print("  preview: " + prev)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
