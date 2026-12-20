#!/usr/bin/env python3
"""
dso_check.py - the gate of the parametric deep-sky catalogue (photo mode, workstream F).

    python tools/photo/dso_check.py              # table on stdout, contact sheet in build/dso_check/

For 10 objects across the kinds:
  1. the rendered image sums to the catalogue magnitude within 0.05 mag;
  2. surface brightness against the catalogue's own column, within 0.3 mag:
       galaxies   mean B surface brightness inside the catalogue (D25) ellipse vs OpenNGC SurfBr (HyperLEDA bri25)
       globulars  central V surface brightness vs Harris' mu_V (the catalogue's King parameters are solved onto
                  Harris' r_h and mu_V, so this row confirms the solve and the renderer; the bracket shows what
                  Harris' own r_c and c give in the analytic profile)
     (open clusters and planetary nebulae have no surface-brightness column: n/a);
  3. M13 resolved to V 16: the star count is plausible (1000 - 3000) and stars + remainder = V_t within 0.05 mag.
Exits non-zero when a magnitude or the M13 check fails; surface-brightness misses are reported, not fatal (the
catalogue's magnitude and size columns come from different sources and are not always mutually consistent).
"""
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dso_render as dr  # noqa: E402

OBJECTS = ["M13", "NGC104", "M31", "M51", "M87", "M33", "M45", "M44", "M57", "M27"]
OUT = os.path.join(dr.ROOT, "build", "dso_check")
TILE = 320


def half_light_radius(img, scale):
    n = img.shape[0]
    c = (n - 1) / 2.0
    y, x = np.indices(img.shape)
    r = np.hypot(x - c, y - c).ravel() * scale
    o = np.argsort(r)
    cum = np.cumsum(img.ravel()[o])
    return float(r[o][np.searchsorted(cum, 0.5 * cum[-1])])


def main():
    from PIL import Image, ImageDraw
    cat = dr.load_catalog()
    os.makedirs(OUT, exist_ok=True)
    sheet = Image.new("L", (TILE * 5, TILE * 2), 0)
    draw = ImageDraw.Draw(sheet)
    fails = 0
    print("%-8s %-4s %6s %8s %9s %9s %7s  %-11s %8s %8s %7s" % (
        "object", "kind", "px", "\"/px", "cat mag", "render", "d mag", "SB check", "cat SB", "render", "d SB"))
    for i, name in enumerate(OBJECTS):
        obj = dr.find(cat, name)
        k = obj["kind"]
        scale = 2.0 * dr.field_radius(obj) / 700.0
        r = dr.render(cat, obj, scale)
        dmag = r["mag"] - obj["v"]
        ok = abs(dmag) <= 0.05
        fails += 0 if ok else 1
        sb_name, sb_cat, sb_ren, extra = "n/a", None, None, ""
        if k == "gal":
            g = obj["gal"]
            rb = dr.render(cat, obj, scale, band="B")
            n = rb["n_px"]
            ax = (np.arange(n) - (n - 1) / 2.0) * scale
            x, y = np.meshgrid(ax, ax)
            q = g["min"] / g["maj"]
            r25 = g["maj"] * 30.0
            inside = dr._ell_radius(x, y, g["pa"], q) <= r25
            sb_ren = -2.5 * math.log10(rb["flux"][inside].sum() / (math.pi * r25 * r25 * q))
            sb_cat = g.get("sb25")
            sb_name = "B <mu>(D25)"
            extra = "  in D25: %.0f%%  [cat B + 2.5 log(area) = %.2f]" % (
                100.0 * rb["flux"][inside].sum() / rb["flux"].sum(),
                dr.band_mag(obj, "B") + 2.5 * math.log10(math.pi * r25 * r25 * q))
        elif k == "gc":
            g = obj["gc"]
            fs = g["rc"] * 60.0 / 40.0
            core = dr.render(cat, obj, fs, n_px=21)
            c = 10
            sb_ren = float(core["mu"][c, c])
            sb_cat = g.get("mu0")
            sb_name = "V mu(0)"
            extra = "  r_h render %.2f' vs Harris %.2f'" % (half_light_radius(r["flux"], scale) / 60.0, g["rh"])
            if g.get("fit") == "rh+mu0":
                # the same checks with Harris' own (King 1966) r_c and c fed straight into the analytic profile
                raw = dict(obj, gc=dict(g, rc=g["rc_h"], c=g["c_h"], rt=g["rc_h"] * 10.0 ** g["c_h"]))
                rr = dr.render(cat, raw, 2.0 * raw["gc"]["rt"] * 60.0 / 700.0)
                rc_ = dr.render(cat, raw, g["rc_h"] * 60.0 / 40.0, n_px=21)
                extra += "  [unfitted Harris r_c, c: d mu0 %+.2f, r_h %.2f']" % (
                    float(rc_["mu"][10, 10]) - g["mu0"], half_light_radius(rr["flux"], rr["scale"]) / 60.0)
        dsb = (sb_ren - sb_cat) if (sb_cat is not None and sb_ren is not None) else None
        print("%-8s %-4s %6d %8.3f %9.3f %9.3f %+7.3f  %-11s %8s %8s %7s%s%s" % (
            name, k, r["n_px"], scale, obj["v"], r["mag"], dmag, sb_name,
            "%.2f" % sb_cat if sb_cat is not None else "-", "%.2f" % sb_ren if sb_ren is not None else "-",
            ("%+.2f" % dsb + ("" if abs(dsb) <= 0.3 else " MISS")) if dsb is not None else "-", extra,
            "" if ok else "  MAG FAIL"))
        # contact-sheet tile: the central part, resolved for globulars so the stars show
        if k == "gc":
            tr = dr.render(cat, obj, 4.0 * g["rh"] * 60.0 * 2.0 / TILE, n_px=TILE, resolve_vlim=16.0)
        elif k == "gal":
            tr = dr.render(cat, obj, 1.3 * obj["gal"]["maj"] * 60.0 / TILE, n_px=TILE)
        elif k == "oc":
            tr = dr.render(cat, obj, 1.2 * obj["oc"]["diam"] * 60.0 / TILE, n_px=TILE)
        else:
            tr = dr.render(cat, obj, 2.0 * obj["pn"]["maj"] * 60.0 / TILE, n_px=TILE)
        img = tr["flux"]
        if k == "oc":                      # give the point stars a visible footprint on the sheet
            from scipy.ndimage import gaussian_filter
            img = gaussian_filter(img, 1.2)
        pos = img[img > 0]
        mu_b = -2.5 * math.log10(np.percentile(pos, 99.9) / tr["scale"] ** 2)
        mu_f = mu_b + (7.5 if k != "pn" else 4.0)
        tile = Image.fromarray(dr.log_stretch(img, tr["scale"], mu_b, mu_f)[::-1])
        ox, oy = (i % 5) * TILE, (i // 5) * TILE
        sheet.paste(tile, (ox, oy))
        draw.text((ox + 6, oy + 4), "%s  %s  V %.2f  %.1f\"/px" % (name, k, obj["v"], tr["scale"]), fill=255)
        draw.text((ox + 6, oy + 16), "log stretch %.1f - %.1f mag/arcsec2" % (mu_b, mu_f), fill=200)

    # ---- extents: a globular's tidal radius is its footprint in every renderer (the field query, the raster box,
    # the star list); the two-parameter King fit once put it at 335' for Terzan 1. Bounds: 3 x Harris' own
    # rc 10^c where the profile was fitted, 2 deg in any case, and 2 .. 45 half-light radii (Harris' own table
    # reaches 36).
    bad, worst = [], None
    for o in cat["objects"]:
        if o["kind"] != "gc":
            continue
        g = o["gc"]
        rt_h = g["rc_h"] * 10.0 ** g["c_h"]
        why = []
        if g["fit"] != "harris" and g["rt"] > 3.0 * rt_h * 1.01:      # rc and c are stored rounded
            why.append("rt %.1f' > 3 x Harris %.1f'" % (g["rt"], rt_h))
        if g["rt"] > 120.0:
            why.append("rt %.1f' > 120'" % g["rt"])
        if g.get("rh") and not (2.0 <= g["rt"] / g["rh"] <= 45.0):
            why.append("rt / r_h = %.1f" % (g["rt"] / g["rh"]))
        if abs(g["rt"] - g["rc"] * 10.0 ** g["c"]) > 0.01 * g["rt"]:
            why.append("rt is not rc 10^c")
        if why:
            bad.append("%s: %s" % (o["id"], "; ".join(why)))
        if worst is None or g["rt"] > worst[1]:
            worst = (o["id"], g["rt"])
    ngc = sum(1 for o in cat["objects"] if o["kind"] == "gc")
    print("\nglobular extents: %d clusters, largest rt %.1f' (%s), %d capped at 3 x Harris; %d out of bounds" % (
        ngc, worst[1], worst[0], sum(1 for o in cat["objects"] if o["kind"] == "gc" and o["gc"]["fit"] == "rh+rt"),
        len(bad)))
    for line in bad:
        print("  EXTENT FAIL " + line)
    fails += len(bad)

    # ---- M13 resolved to V 16
    m13 = dr.find(cat, "M13")
    res = dr.resolve_globular(cat, m13, 16.0)
    total = 10.0 ** (-0.4 * m13["v"])
    forced = -2.5 * math.log10(res["star_flux"] + res["remainder_flux"])
    free = -2.5 * math.log10(res["star_flux"] + res["expected_remainder_fraction"] * total)
    n = res["v"].size
    print("\nM13 resolved to V 16 (M_V < %.2f): %d stars (LF expectation %.0f), brightest V %.2f" % (
        res["mlim"], n, res["expected_count"], res["v"].min()))
    print("  stars carry %.1f%% of the light; remainder %.1f%% (LF expectation %.1f%%)" % (
        100.0 * res["star_flux"] / total, 100.0 * res["remainder_flux"] / total,
        100.0 * res["expected_remainder_fraction"]))
    print("  stars + remainder (remainder = total - stars): V %.3f vs %.3f  (%+.3f mag)" % (forced, m13["v"], forced - m13["v"]))
    print("  stars + LF-expected remainder (unforced):      V %.3f  (%+.3f mag: this draw's Poisson noise)" % (
        free, free - m13["v"]))
    r = dr.render(cat, m13, 2.0, resolve_vlim=16.0)
    print("  resolved image (2\"/px, %d px) sums to V %.3f" % (r["n_px"], r["mag"]))
    devs = []
    for salt in range(1, 21):
        rs = dr.resolve_globular(cat, m13, 16.0, seed_salt=salt)
        devs.append(-2.5 * math.log10(rs["star_flux"] / total + rs["expected_remainder_fraction"]))
    print("  20 other seeds, unforced sum: mean %+.3f, rms %.3f, worst %+.3f mag; counts %d - %d" % (
        np.mean(devs), np.std(devs), max(devs, key=abs),
        min(dr.resolve_globular(cat, m13, 16.0, s)["v"].size for s in range(1, 21)),
        max(dr.resolve_globular(cat, m13, 16.0, s)["v"].size for s in range(1, 21))))
    if not (1000 <= n <= 3000) or abs(forced - m13["v"]) > 0.05 or abs(r["mag"] - m13["v"]) > 0.05:
        fails += 1
        print("  M13 CHECK FAIL")
    path = os.path.join(OUT, "contact_sheet.png")
    sheet.save(path)
    print("\ncontact sheet: " + path)
    print("FAIL (%d)" % fails if fails else "PASS (magnitudes + extents + M13); surface-brightness rows as listed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
