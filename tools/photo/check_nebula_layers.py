#!/usr/bin/env python3
"""
check_nebula_layers.py - the gate of assets/dso/nebulae/ (photo mode, workstream N, 2026-12-12).

    python tools/photo/check_nebula_layers.py            # needs the float layers and caches of make_nebula_layer.py

Run in the venv that has numpy, scipy and Pillow (build/dso_venv). It reads the SHIPPED files through the reference
reader (tools/photo/nebula_layers.py) and compares them with what the builder left under build/:

  1. Round trip   every layer decodes to the builder's float layer within the stated quantisation,
                  |dR| <= (exp(b/2) - 1)(R - c + a); the overview equals the 4 x 4 mean of the decoded layer.
  2. WCS          Gaia stars, through the manifest's WCS, against their centroids on a star-bearing image fetched
                  on the same grid (DSS2 red): the median offset must stay below 0.5 px. The narrowband survey
                  itself has no stars left to measure, so its own registration is tested separately by
                  cross-correlating the H-alpha layer with the nebulosity of the red plate.
  3. H-alpha flux against an independent value: the extinction-free H-alpha that a published free-free radio
                  flux density implies (Dickinson, Davies & Davis 2003, eq. 11), or a published integrated
                  H-alpha flux. Ratios outside 0.3 - 1.2 are flagged, not failed: extinction is real.
  4. Line ratios  [OIII]/H-alpha and [SII]/H-alpha of the layers against published values (M42, M27, the Veil,
                  IC 443), allowing for [NII] in the survey's H-alpha band.
  5. Size on disk per object and overall.

  6. The reader   identity on a layer's own grid, a 180 degree roll, and flux conservation when minifying.
  7. Borders      per layer, line and side: what is left in the feather strip above background_R (what the edge
                  steps from with nothing under it) and, for H-alpha, above the underlay + the border surface (what
                  it steps from as drawn by default), against the line's noise. Flagged past 3 x noise, not failing.
  8. The underlay its six faces cover the sky and agree where they overlap; it matches the calibration cutout
                  every layer was fitted to (when build/dso_cache/layers has them).

Only 1, 2, 5, 6 and 8 decide the exit code.
"""
import json
import math
import os
import sys

import numpy as np
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import make_nebula_layer as mk       # noqa: E402
import nebula_layers as nl           # noqa: E402

FLOATS = os.path.join(ROOT, "build", "dso_layers")
CACHE = os.path.join(ROOT, "build", "dso_cache", "layers")
SIZE_BUDGET_MB = 80.0
R_SR_TO_ERG = mk.R_TO_ERG_SR         # erg cm^-2 s^-1 per (R sr) at H-alpha

# ---- independent H-alpha references -------------------------------------------------------------------------
# radio: (object id, aperture centre ra/dec, aperture radius arcmin, Jy, GHz, T_e K, where the numbers come from)
# The flux densities marked P03 are the single-dish values tabulated by Paladini et al. 2003 (A&A 397, 213,
# VizieR J/A+A/397/213); T_e is 8000 K where no measurement is quoted (the prediction goes as T^-0.67: +-1000 K
# is -+8%).
RADIO = [
    ("orion", 83.82, -5.39, 30.0, 361.6, 5.0, 8500.0,
     "Orion A, mean of 342.6 / 382.2 / 351.5 / 369.9 Jy at 5 GHz (Mezger & Henderson 1967, Reifenstein+ 1970, "
     "Wilson+ 1970, Kuchar & Clark 1997; P03)"),
    ("m17", 275.11, -16.18, 15.0, 513.5, 5.0, 8000.0,
     "G15.0-0.7, mean of 554 / 534.6 / 500 / 500.4 / 478.3 Jy at 5 GHz (Altenhoff+ 1970, Reifenstein+ 1970, "
     "Downes+ 1980, Mezger & Henderson 1967, Wilson+ 1970; P03)"),
    ("m16", 274.70, -13.81, 25.0, 169.0, 2.7, 8000.0,
     "G16.9+0.8, 169 +- 28 Jy at 2.7 GHz, diameter 17' (Goss & Day 1970; P03 synthetic; a second entry gives 107)"),
    ("pacman", 13.2, 56.62, 20.0, 19.6, 1.4, 8000.0,
     "NGC 281 = S184, 19.6 Jy at 1.4 GHz (Felli & Churchwell 1972; P03)"),
    ("north_america", 313.44, 44.17, 80.0, 361.6, 2.7, 8000.0,
     "W80 = G84.8-0.4, 361.6 +- 54 Jy at 2.7 GHz, diameter 79' (P03 synthetic; identified by position)"),
    ("m8", 270.92, -24.38, 20.0, 97.0, 5.0, 8000.0,
     "G6.0-1.2, mean of 90 / 99.1 / 85.1 / 113.4 Jy at 5 GHz (Altenhoff+ 1970, Mezger & Henderson 1967, "
     "Reifenstein+ 1970, Kuchar & Clark 1997; P03)"),
]
# published integrated H-alpha: (id, ra, dec, radius arcmin, erg cm^-2 s^-1, note)
HALPHA = [
    ("rosette", 97.98, 4.95, 60.0, 5.0e-8,
     "5e-11 W m^-2 within 60' (Celnik 1983, as quoted by Roman-Zuniga & Lada 2008, arXiv:0810.0931)"),
    ("helix", 337.4107, -20.8373, 11.0, 10.0 ** -8.64,
     "log F = -8.64 in the SHASSA band, H-alpha + transmitted [NII] (Frew, Bojicic & Parker 2013, MNRAS 431, 2; "
     "H-alpha alone -8.86). Measured on SHASSA too: tests this pipeline's SHASSA route, not the survey"),
]
# line ratios: (id, line, region, expected range, source of the range)
# NII_LEAK: the 3.5 nm H-alpha filter has no measured curve; 6548 lies inside its half-power band and 6584 just
# outside. If it passes [NII] the way SHASSA's 3.2 nm filter does (0.375 of [NII]/H-alpha, Frew et al. 2013), the
# layer's "H-alpha" reads high by 1 + 0.375 [NII]/H-alpha and every ratio to it low by the same factor. Each
# expected range below therefore runs from the published value divided by that factor up to the published value.
RATIOS = [
    ("orion", "oiii", ("box", 83.82, -5.39, 2.5, 3.0), (0.833 / (1 + 0.375 * 0.252), 0.833),
     "0.833 observed, integrated over a 5' x 6' mosaic on the Trapezium, [NII]/H-alpha 0.252 (Sanchez et al. 2007, "
     "A&A 465, 207, Tables 1 and 3); 0.84 in a 97\" box (Weilbacher et al. 2015, Table 4)"),
    ("orion", "sii", ("box", 83.82, -5.39, 2.5, 3.0), (0.034 / (1 + 0.375 * 0.252), 0.034),
     "0.034 observed in the same mosaic (Sanchez et al. 2007, Table 3)"),
    ("orion", "oiii", ("annulus", 83.82, -5.39, 4.0, 10.0), (0.0, 0.833),
     "no number found for 4 - 10': the ratio falls outwards (O'Dell & Harris 2010), so below the inner 0.83"),
    ("m27", "oiii", ("disc", 299.9016, 22.721, 4.5), (11.06 / 3.07 / (1 + 0.375 * 1.29), 11.06 / 2.62),
     "one slit: 5007/H-beta 11.06, H-alpha/H-beta 2.62, [NII]6584/H-alpha 0.97 (Acker et al. 1992, VizieR V/84); "
     "mean H-alpha/H-beta 3.07 over seven positions (Barker 1984). Not an integrated value"),
    ("m27", "sii", ("disc", 299.9016, 22.721, 4.5), (0.17 / (1 + 0.375 * 1.29), 0.17),
     "the same slit: ([SII]6717 + 6731)/H-alpha 0.17, both lines flagged uncertain (Acker et al. 1992)"),
    ("veil", "oiii", ("bright", 0.5), (1.65 / (1 + 0.375 * 1.18), 2.13),
     "radiative filaments, observed: 1.65 (23 spectra, Raymond et al. 2020, Table 1) and 2.13 (XA 'cusp', Sankrit "
     "et al. 2014, Table 2); [NII]/H-alpha 1.1 - 1.2. Single bright positions, the layer value is a region mean"),
    ("veil", "sii", ("bright", 0.5), (0.76 / (1 + 0.375 * 1.18), 0.835),
     "the same spectra: 0.835 (Raymond et al. 2020) and 0.76 (Sankrit et al. 2014)"),
    ("jellyfish", "sii", ("bright", 0.25), (0.4, 1.4),
     "IC 443 filaments: 0.5 - 1.4 (Fesen 1984, as quoted in arXiv:2406.05507); above 0.4 marks shocked gas"),
    ("rosette", "sii", ("bright", 0.25), (0.02, 0.4), "photoionised gas: below 0.4 (no published value looked up)"),
    ("north_america", "sii", ("bright", 0.25), (0.02, 0.4), "photoionised gas: below 0.4 (no published value looked up)"),
]


def float_layer(obj_id, line, suffix=""):
    """The builder's float layer, flipped to the shipped orientation (row 0 = north)."""
    return np.load(os.path.join(FLOATS, obj_id, line + suffix + ".npy")).astype(np.float64)[::-1]


def aperture_sum(L, e, line, ra, dec, radius_arcmin):
    """Sum of (I - background) dOmega inside a circle, in R sr; and the fraction of the circle inside the layer."""
    img = L.image(e["id"], line)
    col, row = nl.sky_to_layer_pixel(e, ra, dec)
    yy, xx = np.ogrid[:e["height"], :e["width"]]
    rpx = radius_arcmin * 60.0 / e["scale_arcsec"]
    m = (xx - col) ** 2 + (yy - row) ** 2 <= rpx ** 2
    px_sr = (e["scale_arcsec"] * nl.ARCSEC) ** 2
    val = np.nansum(img[m] - e["lines"][line]["background_R"]) * px_sr
    return float(val), float(m.sum() / (math.pi * rpx ** 2))


def check_roundtrip(L):
    print("[1] round trip through the stored format (worst |dR| in units of the stated bound, must be <= 1)")
    worst, bad = 0.0, 0
    for e in L.manifest["layers"]:
        for line, ln in e["lines"].items():
            f = float_layer(e["id"], line)
            d = L.image(e["id"], line)
            fin = np.isfinite(f)
            if (np.isfinite(d) != fin).any():
                print("  FAIL %s %s: no-data mask differs" % (e["id"], line))
                bad += 1
                continue
            ok = fin & (f >= ln["c"])
            half = math.expm1(0.5 * ln["b"])                        # half a code, in units of (R - c + a)
            bound = half * (np.abs(f[ok] - ln["c"]) + ln["a"]) + 2e-6 * np.abs(f[ok]) + 1e-6
            r = float(np.max(np.abs(d[ok] - f[ok]) / bound))
            low = int((fin & (f < ln["c"])).sum())
            # the overview: 4 x 4 mean of the decoded layer, re-quantised
            q = L.image(e["id"], line, overview=True)
            ref = np.where(np.isfinite(d), d, ln["c"]).reshape(e["height"] // 4, 4, e["width"] // 4, 4).mean(axis=(1, 3))
            okq = np.isfinite(q)
            rq = float(np.max(np.abs(q[okq] - ref[okq]) / (half * (np.abs(ref[okq] - ln["c"]) + ln["a"]) + 1e-6)))
            worst = max(worst, r, rq)
            if r > 1.0 or rq > 1.0 or low != ln["clipped_low_px"]:
                bad += 1
                print("  FAIL %s %s: layer %.3f, overview %.3f, clipped low %d (manifest %d)" % (
                    e["id"], line, r, rq, low, ln["clipped_low_px"]))
    n = sum(len(e["lines"]) for e in L.manifest["layers"])
    print("  %d layers, worst ratio %.3f, %d failed" % (n, worst, bad))
    return bad == 0


def centroid_offsets(img, xs, ys, half=3):
    out = []
    h, w = img.shape
    for x, y in zip(xs, ys):
        xi, yi = int(round(x)), int(round(y))
        if not (half + 3 <= xi < w - half - 3 and half + 3 <= yi < h - half - 3):
            continue
        cut = img[yi - half - 3:yi + half + 4, xi - half - 3:xi + half + 4]
        if not np.isfinite(cut).all():
            continue
        bg = np.median(np.concatenate([cut[0], cut[-1], cut[:, 0], cut[:, -1]]))
        sig = 1.4826 * np.median(np.abs(cut - np.median(cut))) + 1e-9
        c = cut[3:-3, 3:-3] - bg
        if c.max() < 8.0 * sig or np.unravel_index(int(np.argmax(c)), c.shape) not in (
                (half, half), (half - 1, half), (half + 1, half), (half, half - 1), (half, half + 1),
                (half - 1, half - 1), (half + 1, half + 1), (half - 1, half + 1), (half + 1, half - 1)):
            continue
        c = np.maximum(c, 0.0)
        gy, gx = np.mgrid[-half:half + 1, -half:half + 1]
        out.append((xi + (c * gx).sum() / c.sum() - x, yi + (c * gy).sum() / c.sum() - y))
    return np.array(out).reshape(-1, 2)


def check_wcs(L, objs):
    print("[2] WCS: Gaia stars through the manifest's WCS against DSS2 red on the same grid (offsets in layer px)")
    print("    %-14s %5s %6s %7s %7s %6s | nebula vs red plate: dx, dy (px), correlation" % (
        "object", "\"/px", "stars", "med dx", "med dy", "rms"))
    ok_all = True
    for e in L.manifest["layers"]:
        o = objs[e["id"]]
        n = e["width"]
        ns = mk.star_sub(n)
        try:
            dss, _, _ = mk.fetch(os.path.join(CACHE, e["id"]), "dss", mk.STAR_HIPS, o["ra"], o["dec"],
                                 mk.star_fov(o["fov"], n, ns), ns, tries=1)
            deep = mk.gaia_field(os.path.join(CACHE, e["id"]), o["ra"], o["dec"], o["fov"],
                                 mk.SOURCES[o["source"]]["blind_g"])
        except Exception as ex:                                     # noqa: BLE001
            print("    %-14s no star image / star list in the cache (%s)" % (e["id"], str(ex)[:60]))
            ok_all = False
            continue
        g = deep[:, 2]
        off = (n - ns) / 2.0
        top = dss[::-1]                                             # row 0 = north, like the shipped file
        d = np.zeros((0, 2))
        for faint in ((9.5, 11.5) if e["scale_arcsec"] > 30.0 else (12.5, 15.0)):   # deeper if too few stars
            sel = (g < faint) if e["scale_arcsec"] > 30.0 else ((g > 9.0) & (g < faint))
            col, row = nl.sky_to_layer_pixel(e, deep[sel, 0], deep[sel, 1])  # THE manifest WCS
            d = centroid_offsets(top, col - off, row - off)
            if len(d) >= 5:
                break
        if len(d) < 3:
            # the same code and convention place every layer; a field with no usable star is reported, not failed
            print("    %-14s %5.1f %6d  too few isolated stars to measure (not counted)" % (
                e["id"], e["scale_arcsec"], len(d)))
            continue
        mdx, mdy = np.median(d[:, 0]), np.median(d[:, 1])
        rms = float(np.sqrt(np.mean((d - [mdx, mdy]) ** 2)))
        good = abs(mdx) < 0.5 and abs(mdy) < 0.5
        ok_all &= good
        # the survey's own registration: nebulosity of the layer against the red plate (stars medianed out)
        reg = ""
        ha = L.image(e["id"], "halpha")
        i0 = int(off)
        a = np.nan_to_num(ha[i0:i0 + ns, i0:i0 + ns], nan=0.0)
        b = ndimage.median_filter(np.nan_to_num(top, nan=np.nanmedian(top)), size=5)
        fa = ndimage.gaussian_filter(a, 2.0) - ndimage.gaussian_filter(a, 12.0)
        fb = ndimage.gaussian_filter(b, 2.0) - ndimage.gaussian_filter(b, 12.0)
        fa -= fa.mean()
        fb -= fb.mean()
        cc = np.fft.irfft2(np.fft.rfft2(fa) * np.conj(np.fft.rfft2(fb)), s=fa.shape)
        cc /= (np.sqrt((fa ** 2).sum() * (fb ** 2).sum()) + 1e-30)
        cc = np.fft.fftshift(cc)
        py, px = np.unravel_index(int(np.argmax(cc)), cc.shape)
        if 1 <= py < ns - 1 and 1 <= px < ns - 1:
            def sub(m1, m0, p1):
                den = m1 - 2.0 * m0 + p1
                return 0.0 if den == 0 else 0.5 * (m1 - p1) / den
            sx = px - ns // 2 + sub(cc[py, px - 1], cc[py, px], cc[py, px + 1])
            sy = py - ns // 2 + sub(cc[py - 1, px], cc[py, px], cc[py + 1, px])
            reg = "%+.2f %+.2f  r=%.2f%s" % (sx, sy, cc[py, px], "" if cc[py, px] > 0.3 else " (too weak to read)")
        print("    %-14s %5.1f %6d %+7.2f %+7.2f %6.2f %s | %s" % (
            e["id"], e["scale_arcsec"], len(d), mdx, mdy, rms, "ok  " if good else "FAIL", reg))
    return ok_all


def check_flux(L):
    print("[3] H-alpha flux against independent values (ratio = layer / reference; flagged outside 0.3 - 1.2)")
    rows = []
    for oid, ra, dec, rad, jy, ghz, te, note in RADIO:
        if oid not in L.entries:
            print("    %-14s not built" % oid)
            continue
        e = L.entries[oid]
        obs, frac = aperture_sum(L, e, "halpha", ra, dec, rad)
        pred = mk.radio_to_halpha(jy, ghz, te)
        ratio = obs / pred
        ln = e["lines"]["halpha"]
        print("    %-14s r<%3.0f' layer %.4f R sr = %.2e erg cm^-2 s^-1; %.1f Jy at %.1f GHz, T_e %.0f K -> "
              "%.4f R sr; ratio %.2f, A(H-alpha) %.2f mag%s%s%s" % (
                  oid, rad, obs, obs * R_SR_TO_ERG, jy, ghz, te, pred, ratio, -2.5 * math.log10(max(ratio, 1e-9)),
                  "  FLAG" if not 0.3 <= ratio <= 1.2 else "", "  (layer clips: lower limit)" if ln["clips"] else "",
                  "  (%.0f%% of the aperture is inside the layer)" % (100 * frac) if frac < 0.98 else ""))
        print("        %s" % note)
        rows.append((oid, ratio))
    for oid, ra, dec, rad, erg, note in HALPHA:
        if oid not in L.entries:
            print("    %-14s not built" % oid)
            continue
        e = L.entries[oid]
        obs, frac = aperture_sum(L, e, "halpha", ra, dec, rad)
        ratio = obs * R_SR_TO_ERG / erg
        print("    %-14s r<%3.0f' layer %.2e erg cm^-2 s^-1 against %.2e published: ratio %.2f%s%s" % (
            oid, rad, obs * R_SR_TO_ERG, erg, ratio, "  FLAG" if not 0.3 <= ratio <= 1.2 else "",
            "  (%.0f%% of the aperture is inside the layer)" % (100 * frac) if frac < 0.98 else ""))
        print("        %s" % note)
        rows.append((oid, ratio))
    return rows


def region_mask(L, e, region):
    ha = L.image(e["id"], "halpha") - e["lines"]["halpha"]["background_R"]
    yy, xx = np.ogrid[:e["height"], :e["width"]]
    if region[0] == "bright":                         # the brightest H-alpha structure: above a fraction of p99.5
        sm = ndimage.gaussian_filter(np.nan_to_num(ha), 1.5)
        return sm > region[1] * np.percentile(sm, 99.5)
    col, row = nl.sky_to_layer_pixel(e, region[1], region[2])
    r = np.hypot(xx - col, yy - row) * e["scale_arcsec"] / 60.0
    if region[0] == "disc":
        return r <= region[3]
    if region[0] == "box":                            # half-widths in arcmin along RA and Dec
        return (np.abs(xx - col) * e["scale_arcsec"] / 60.0 <= region[3]) & \
               (np.abs(yy - row) * e["scale_arcsec"] / 60.0 <= region[4])
    return (r >= region[3]) & (r <= region[4])


def check_ratios(L):
    print("[4] line ratios of the layers, in ENERGY as the spectra are published (the Rayleigh ratio times "
          "lambda(H-alpha) / lambda(line): x %.3f for [OIII], x %.3f for [SII]); sum of line / sum of H-alpha above "
          "each line's background; 16-50-84%% of the per-pixel ratio after 3 px smoothing" % (
              L.rayleigh_to_watts("oiii") / L.rayleigh_to_watts("halpha"),
              L.rayleigh_to_watts("sii") / L.rayleigh_to_watts("halpha")))
    for oid, line, region, (lo, hi), note in RATIOS:
        if oid not in L.entries or line not in L.entries[oid]["lines"]:
            print("    %-14s %s not built" % (oid, line))
            continue
        e = L.entries[oid]
        m = region_mask(L, e, region)
        k = L.rayleigh_to_watts(line) / L.rayleigh_to_watts("halpha")
        ha = L.image(oid, "halpha") - e["lines"]["halpha"]["background_R"]
        ln = (L.image(oid, line) - e["lines"][line]["background_R"]) * k
        clip = ""
        with_clip = float(np.nansum(ln[m]) / np.nansum(ha[m]))
        if e["lines"]["halpha"]["clips"] or e["lines"][line]["clips"]:
            pk = max(np.nanmax(L.image(oid, "halpha")) * 0.97 if e["lines"]["halpha"]["clips"] else np.inf, 0)
            pl = np.nanmax(L.image(oid, line)) * 0.97 if e["lines"][line]["clips"] else np.inf
            sat = (L.image(oid, "halpha") >= pk) | (L.image(oid, line) >= pl)
            m &= ~ndimage.binary_dilation(sat, iterations=2)
            clip = " (clipped pixels left out; %.2f with them)" % with_clip
        ratio = float(np.nansum(ln[m]) / np.nansum(ha[m]))
        pr = ndimage.gaussian_filter(np.nan_to_num(ln), 3.0)[m] / np.maximum(ndimage.gaussian_filter(np.nan_to_num(ha), 3.0)[m], 1e-6)
        p16, p50, p84 = np.percentile(pr, [16, 50, 84])
        label = {"oiii": "[OIII]/Ha", "sii": "[SII]/Ha"}[line]
        print("    %-14s %-9s %-8s %.3f  (pixels %.2f / %.2f / %.2f; %d px)  expected %.3f - %.3f  %s%s" % (
            oid, label, region[0], ratio, p16, p50, p84, int(m.sum()), lo, hi,
            "ok" if lo <= ratio <= hi else "OUTSIDE", clip))
        print("        %s" % note)
    check_apertures(L)


# Surface brightness in a published aperture, erg s^-1 cm^-2 arcsec^-2: (object, RA, Dec, half-width arcsec,
# {line: value}, citation). Weilbacher et al. (2015, A&A 582, A114) Table 4, MUSE: H-beta 1.623e-13 in a 96.8"
# box 4" south of theta1 Ori C, H-alpha 3.358, [OIII] 5007 2.813, [SII] 6716 0.057 and 6731 0.071 of H-beta
# (observed, not dereddened). Baldwin et al. 1991 and O'Dell & Harris 2010 give 1.73e-13 and 1.90e-13 for H-beta.
APERTURES = [
    ("orion", 83.8186, -5.3897 - 4.0 / 3600.0, 48.4,
     {"halpha": 1.623e-13 * 3.358, "oiii": 1.623e-13 * 2.813, "sii": 1.623e-13 * (0.057 + 0.071)},
     "Weilbacher et al. 2015, Table 4 (MUSE, 96.8\" box 4\" south of theta1 Ori C, observed)"),
]


def check_apertures(L):
    print("    surface brightness in a published aperture (layer / published; the layer's H-alpha includes part of [NII])")
    for oid, ra, dec, half, ref, note in APERTURES:
        if oid not in L.entries:
            continue
        e = L.entries[oid]
        col, row = nl.sky_to_layer_pixel(e, ra, dec)
        h = int(round(half / e["scale_arcsec"]))
        r, c = int(round(float(row))), int(round(float(col)))
        for line, sb in ref.items():
            if line not in e["lines"]:
                continue
            img = L.image(oid, line)
            box = img[r - h:r + h + 1, c - h:c + h + 1]
            pub = sb * 1e-3 / L.rayleigh_to_watts(line)                    # erg s^-1 cm^-2 -> W m^-2 -> Rayleighs
            flat = float((box >= 0.97 * np.nanmax(img)).mean()) if e["lines"][line]["clips"] else 0.0
            print("    %-14s %-7s layer %7.1f kR  published %6.1f kR  ratio %5.2f%s" % (
                oid, line, np.nanmean(box) / 1e3, pub / 1e3, np.nanmean(box) / pub,
                "  (%.0f%% of the box on the layer's plateau)" % (100 * flat) if flat else ""))
        print("        %s" % note)


def check_size(L):
    print("[5] size on disk")
    total = 0
    for e in L.manifest["layers"]:
        sz = 0
        for ln in e["lines"].values():
            sz += os.path.getsize(os.path.join(L.folder, ln["file"])) + os.path.getsize(os.path.join(L.folder, ln["overview"]))
        total += sz
        print("    %-14s %4d x %-4d %5.1f\"/px  %-18s %7.2f MB" % (
            e["id"], e["width"], e["height"], e["scale_arcsec"], "+".join(e["lines"]), sz / 1e6))
    if L.faces:
        sz = sum(os.path.getsize(os.path.join(L.folder, e["lines"]["halpha"][k])) for e in L.faces.values() for k in ("file", "overview"))
        total += sz
        e = next(iter(L.faces.values()))
        print("    %-14s %d faces of %d x %-4d %5.1f'/px at the centre  halpha  %7.2f MB" % (
            "underlay", len(L.faces), e["width"], e["height"], e["scale_arcsec"] / 60.0, sz / 1e6))
    total += os.path.getsize(os.path.join(L.folder, "manifest.json"))
    print("    total %.2f MB (budget %.0f MB)" % (total / 1e6, SIZE_BUDGET_MB))
    return total / 1e6 <= SIZE_BUDGET_MB


def check_reader(L):
    """The reference reader against itself: identity, rotation, flux conservation when minifying."""
    print("[6] reference reader")
    ok = True
    for oid in ("veil", "m27"):
        if oid not in L.entries:
            continue
        e = L.entries[oid]
        img = L.image(oid, "halpha")
        w, h, s = e["width"], e["height"], e["scale_arcsec"]
        # the layer's own grid: a field of (w - 1) x (h + 1) pixels about the layer's tangent point has its
        # centre on layer pixel (w/2 - 1, h/2), so field pixel (i, j) IS layer pixel (i, j)
        ra0, dec0 = e["ra"], e["dec"]
        same, _ = L.render_one(oid, "halpha", ra0, dec0, 0.0, s, w - 1, h + 1)
        d_id = float(np.nanmax(np.abs(same[:h] - img[:, :w - 1])) / np.nanmax(img))
        rot, _ = L.render_one(oid, "halpha", ra0, dec0, 180.0, s, w - 1, h + 1)
        d_rot = float(np.nanmax(np.abs(rot[::-1, ::-1][:h] - img[:, :w - 1])) / np.nanmax(img))
        # minify by 7.3 into a field that holds the whole layer: the integral must survive
        k = 7.3
        n = int(1.45 * w / k) + 8
        small, cover = L.render_one(oid, "halpha", ra0, dec0, 30.0, s * k, n, n)
        tot_layer = float(np.nansum(img)) * s ** 2
        tot_small = float(np.nansum(small * cover)) * (s * k) ** 2
        d_flux = tot_small / tot_layer - 1.0
        # a 2 x 2 box-mipped field, the way the app is told to minify
        half, _ = L.render_one(oid, "halpha", ra0, dec0, 0.0, 2.0 * s, w // 2, h // 2)
        mip = img.reshape(h // 2, 2, w // 2, 2).mean(axis=(1, 3))
        # the field centre sits half a layer pixel off the mip's grid: compare means over the interior
        d_mip = float(np.nanmean(half[4:-4, 4:-4]) / np.nanmean(mip[4:-4, 4:-4]) - 1.0)
        good = d_id < 1e-6 and d_rot < 1e-6 and abs(d_flux) < 0.005 and abs(d_mip) < 0.005
        ok &= good
        print("    %-6s identity %.1e, 180 deg roll %.1e (of peak); x%.1f minified at 30 deg roll: integral %+.2f%%; "
              "x2 field against the 2 x 2 box mip: mean %+.3f%%  %s" % (
                  oid, d_id, d_rot, k, 100 * d_flux, 100 * d_mip, "ok" if good else "FAIL"))
    print("    1 R = %.6f photons s^-1 m^-2 arcsec^-2; H-alpha %.4e, [OIII] %.4e, [SII] %.4e W m^-2 arcsec^-2" % (
        L.rayleigh_to_photons(), L.rayleigh_to_watts("halpha"), L.rayleigh_to_watts("oiii"), L.rayleigh_to_watts("sii")))
    return ok


BORDER_FLAG = 3.0        # a border whose median residual exceeds this many noise_R is flagged (reported, not failing)


def check_borders(L):
    """Every layer's four borders: what is left where the composite's feather takes the layer to its surroundings.
    The strip is the feather's own width (5 % of the shorter side, 4 to 64 px), corners left out. Two readings:
      underlay off  R - background_R: what the edge steps down from when it fades to zero from one level
      as drawn      R - border surface - underlay (H-alpha) or R - border surface ([OIII], [SII]): what it steps
                    from with the underlay on, the default
    med / p90 are over the strip's pixels, in Rayleighs. Reported, not failing: a flag says the edge will show."""
    print("[7] borders: residual in the feather strip, Rayleighs (median / 90th percentile per side); "
          "* = |median| > %g x noise_R" % BORDER_FLAG)
    flagged = {"zero": [], "underlay": []}
    rows_out = []
    for e in L.manifest["layers"]:
        W, H = e["width"], e["height"]
        F = int(min(max(0.05 * min(W, H), 4.0), nl.FEATHER_MAX_PX))
        st = max(1, min(W, H) // 800)
        rr, cc = np.mgrid[0:H:st, 0:W:st]
        sides = {"N": (rr < F) & (cc >= F) & (cc < W - F), "S": (rr >= H - F) & (cc >= F) & (cc < W - F),
                 "E": (cc < F) & (rr >= F) & (rr < H - F), "W": (cc >= W - F) & (rr >= F) & (rr < H - F)}
        for line, ln in e["lines"].items():
            img = L.image(e["id"], line)[::st, ::st]
            modes = [("zero", img - ln["background_R"])]
            if L.faces and ln.get("border_match"):
                ring = sides["N"] | sides["S"] | sides["E"] | sides["W"]
                res = np.full(img.shape, np.nan)
                res[ring] = img[ring] - L.border_surface(e["id"], line, cc[ring], rr[ring])
                if line == "halpha":
                    ra, dec = nl.layer_pixel_to_sky(e, cc[ring], rr[ring])
                    res[ring] -= L.underlay_at(ra, dec)
                modes.append(("underlay", res))
            for mode, res in modes:
                cells, worst = [], 0.0
                for k in "NSEW":
                    v = res[sides[k]]
                    v = v[np.isfinite(v)]
                    med, p90 = (float(np.median(v)), float(np.percentile(v, 90))) if v.size else (0.0, 0.0)
                    worst = max(worst, abs(med) / max(ln["noise_R"], 1e-6))
                    cells.append("%s %6.1f /%6.1f" % (k, med, p90))
                flag = worst > BORDER_FLAG
                if flag:
                    flagged[mode].append("%s %s" % (e["id"], line))
                rows_out.append((mode, "    %-14s %-6s noise %5.2f  %s  worst %5.1f x%s" % (
                    e["id"], line, ln["noise_R"], "  ".join(cells), worst, " *" if flag else "")))
    for mode in ("zero", "underlay"):
        print("  -- %s --" % ("underlay off: R - background_R (the edge fades to zero from one level)" if mode == "zero" else
                              "as drawn by default: R - border surface - underlay for H-alpha, R - border surface for [OIII] and [SII]"))
        for m, text in rows_out:
            if m == mode:
                print(text)
    cnt = {ln: sum(1 for e in L.manifest["layers"] if ln in e["lines"]) for ln in ("halpha", "oiii", "sii")}
    for mode, what in (("zero", "underlay off"), ("underlay", "as drawn")):
        print("    flagged, %-12s: %s" % (what, ", ".join("%s %d of %d" % (
            ln, sum(f.endswith(" " + ln) for f in flagged[mode]), cnt[ln]) for ln in ("halpha", "oiii", "sii"))))
    if flagged["underlay"]:
        print("    still flagged as drawn: %s" % ", ".join(flagged["underlay"]))


def check_underlay(L, objs):
    """The underlay's six faces: they agree with each other where they overlap (a face mislabelled or turned would
    not), and with the calibration cutout each layer was fitted to (the same survey, fetched separately)."""
    print("[8] the all-sky H-alpha underlay")
    if not L.faces:
        print("    none in the manifest")
        return True
    ok = True
    faces = list(L.faces.values())
    rng = np.random.default_rng(7)
    v = rng.normal(size=(200000, 3))
    v /= np.linalg.norm(v, axis=1)[:, None]
    ra, dec = np.degrees(np.arctan2(v[:, 1], v[:, 0])) % 360.0, np.degrees(np.arcsin(v[:, 2]))
    vals, inside = [], []
    for e in faces:
        col, row = nl.sky_to_layer_pixel(e, ra, dec)
        ins = np.nan_to_num(np.minimum(np.minimum(col + 0.5, e["width"] - 0.5 - col), np.minimum(row + 0.5, e["height"] - 0.5 - row)), nan=-1.0)
        img = L.image(e["id"], "halpha")
        vals.append(ndimage.map_coordinates(img, [np.nan_to_num(row), np.nan_to_num(col)], order=1, mode="nearest"))
        inside.append(ins)
    vals, inside = np.array(vals), np.array(inside)
    covered = (inside > 0).sum(axis=0)
    print("    sky covered by at least one face: %.4f%% (200,000 random directions); by two or more: %.2f%%" % (
        100.0 * (covered >= 1).mean(), 100.0 * (covered >= 2).mean()))
    ok &= bool((covered >= 1).all())
    worst = 0.0
    for i in range(len(faces)):
        for j in range(i + 1, len(faces)):
            m = (inside[i] > 2) & (inside[j] > 2)
            if m.sum() < 50:
                continue
            a, b = vals[i][m], vals[j][m]
            r = float(np.corrcoef(np.log(a), np.log(b))[0, 1])
            d = float(np.median(np.abs(a - b) / (0.5 * (a + b))))
            worst = max(worst, d)
            good = r > 0.98 and d < 0.03
            ok &= good
            print("    %s / %s overlap: %5d points, log-correlation %.4f, median |difference| %.2f%%  %s" % (
                faces[i]["id"], faces[j]["id"], int(m.sum()), r, 100 * d, "ok" if good else "FAIL"))
    cache_root = os.path.join(ROOT, "build", "dso_cache", "layers")
    n = 0
    for e in L.manifest["layers"]:
        o = objs.get(e["id"])
        wf = mk.wide_fov(o["fov"]) if o else 0.0
        ncal = int(round(wf * 60.0))
        path = os.path.join(cache_root, e["id"], "cal_%.5fdeg_%d.fits" % (wf, ncal))
        if not o or not os.path.isfile(path):
            continue
        cal, _ = mk.read_fits(path)
        cs = math.degrees(2.0 * math.tan(math.radians(wf / 2.0)) / ncal)
        yy, xx = np.mgrid[10:ncal - 10:6, 10:ncal - 10:6]
        c = ncal / 2.0 - 1.0
        ra_, dec_ = nl._tan_to_sky(-np.radians((xx - c) * cs), np.radians((yy - c) * cs), o["ra"], o["dec"])
        u, t = L.underlay_at(ra_, dec_), cal[yy, xx]
        r = float(np.corrcoef(np.log(np.maximum(u.ravel(), 0.05)), np.log(np.maximum(t.ravel(), 0.05)))[0, 1])
        d = float(np.median(u - t))
        good = r > 0.98 or float(np.std(t)) < 0.05
        ok &= good
        n += 1
        print("    %-14s underlay against its calibration cutout: log-correlation %.4f, median difference %+.2f R  %s" % (
            e["id"], r, d, "ok" if good else "FAIL"))
    if not n:
        print("    (no calibration cutouts in build/dso_cache/layers: the comparison with them is skipped)")
    return ok


def main():
    L = nl.Layers()
    with open(os.path.join(ROOT, "data", "dso_nebula_layers.json"), encoding="utf-8") as f:
        objs = {o["id"]: o for o in json.load(f)["objects"]}
    print("%d objects built, %d not built (%s)" % (len(L.manifest["layers"]), len(L.manifest["not_built"]),
                                                    ", ".join(e["id"] for e in L.manifest["not_built"]) or "-"))
    import re
    with open(os.path.join(ROOT, "data", "dso_catalog.json"), encoding="utf-8") as f:
        cat_ids = set(re.findall(r'\{"id":"([^"]+)"', f.read()))
    missing = [(o["id"], c) for o in objs.values() for c in o["catalog"] if c not in cat_ids]
    print("[0] the list: %d objects, catalogue ids missing from data/dso_catalog.json: %s" % (len(objs), missing or "none"))
    ok = not missing
    ok &= check_roundtrip(L)
    ok &= check_wcs(L, objs)
    check_flux(L)
    check_ratios(L)
    ok &= check_size(L)
    ok &= check_reader(L)
    check_borders(L)
    ok &= check_underlay(L, objs)
    print("RESULT: %s" % ("PASS (round trip, WCS, size, reader, underlay)" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
