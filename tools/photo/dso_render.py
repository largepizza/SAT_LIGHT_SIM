#!/usr/bin/env python3
"""
dso_render.py - the reference renderer for data/dso_catalog.json (photo mode, workstream F, 2026-12-11).

Turns one catalogue entry into a surface-brightness image at a given plate scale, and resolves a globular cluster
into a star list plus a smooth remainder. A shader / C++ port is checked against this file; the models and their
sources are documented in tools/make_dso_catalog.py.

    python tools/photo/dso_render.py M13 --scale 2 --out build/dso_check/m13.png
    python tools/photo/dso_render.py M13 --scale 1 --resolve 16
    python tools/photo/dso_check.py              # the 10-object gate + contact sheet

UNITS. An image is linear FLUX PER PIXEL in units of a magnitude-0 source in the chosen band, so
    sum(image) = 10^(-0.4 m)      and      mu [mag/arcsec^2] = -2.5 log10(image / scale^2).
Photo mode turns this into electrons with the band zero point:  e-/px/s = Z_b * image * A_eff * tau * QE.

Conventions: +x = east is to the LEFT in a sky image; here the array is plain maths (x right, y up, north up, east
right is NOT applied) - position angle is measured from +y towards +x. The port decides the sky handedness.
"""
import json
import math
import os
import sys
import zlib

import numpy as np
from scipy import special

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CATALOG = os.path.join(ROOT, "data", "dso_catalog.json")


# ------------------------------------------------------------------------------------------------ catalogue
def load_catalog(path=CATALOG):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def find(cat, name):
    key = name.replace(" ", "").upper()
    for o in cat["objects"]:
        if o["id"].upper() == key or any(n.replace(" ", "").upper() == key for n in o["names"]):
            return o
    raise KeyError(name)


def seed_of(obj, salt=0):
    return (zlib.crc32(obj["id"].encode("ascii")) + salt) & 0xFFFFFFFF


# ------------------------------------------------------------------------------------------------ profiles
def sersic_b(n):
    return 2.0 * n - 1.0 / 3.0 + 4.0 / (405.0 * n) + 46.0 / (25515.0 * n * n)


def sersic_profile(r, flux, re, n, q):
    """flux / arcsec^2 at elliptical radius r (arcsec, measured along the major axis)."""
    b = sersic_b(n)
    ie = flux / (2.0 * math.pi * n * re * re * q * math.exp(b) * b ** (-2.0 * n) * math.gamma(2.0 * n))
    return ie * np.exp(-b * ((np.maximum(r, 1e-9) / re) ** (1.0 / n) - 1.0))


def sersic_enclosed(r, re, n):
    return special.gammainc(2.0 * n, sersic_b(n) * (r / re) ** (1.0 / n))


def sersic_radius_of(frac, re, n):
    return re * (special.gammaincinv(2.0 * n, frac) / sersic_b(n)) ** n


def exp_profile(r, flux, h, q):
    return flux / (2.0 * math.pi * h * h * q) * np.exp(-r / h)


def king_norm(rc, rt):
    """Integral over the plane of [ (1+(r/rc)^2)^-1/2 - (1+(rt/rc)^2)^-1/2 ]^2 (King 1962, eq. 18)."""
    x = (rt / rc) ** 2
    return math.pi * rc * rc * (math.log(1.0 + x) - 4.0 * (math.sqrt(1.0 + x) - 1.0) / math.sqrt(1.0 + x)
                                + x / (1.0 + x))


def king_profile(r, flux, rc, rt):
    """flux / (unit of rc)^2 at radius r; zero outside rt."""
    edge = 1.0 / math.sqrt(1.0 + (rt / rc) ** 2)
    s = np.clip(1.0 / np.sqrt(1.0 + (r / rc) ** 2) - edge, 0.0, None) ** 2
    return flux / king_norm(rc, rt) * np.where(r < rt, s, 0.0)


def king_enclosed(r, rc, rt):
    """Fraction of the light inside radius r (King 1962, eq. 18 with the upper limit at r)."""
    r = np.minimum(np.asarray(r, dtype=float), rt)
    x, xt = (r / rc) ** 2, (rt / rc) ** 2
    part = math.pi * rc * rc * (np.log(1.0 + x) - 4.0 * (np.sqrt(1.0 + x) - 1.0) / math.sqrt(1.0 + xt)
                                + x / (1.0 + xt))
    return part / king_norm(rc, rt)


def shell_profile(r, flux, rad, inner, q):
    """An optically thin uniform shell (inner .. 1 of rad) in projection; integrates to flux."""
    ri = inner * rad
    los = np.sqrt(np.clip(rad * rad - r * r, 0.0, None)) - np.sqrt(np.clip(ri * ri - r * r, 0.0, None))
    return flux * los / ((2.0 * math.pi / 3.0) * (rad ** 3 - ri ** 3) * q)


# ------------------------------------------------------------------------------------------------ sampling
def _ell_radius(x, y, pa_deg, q, area_preserving=False):
    """Elliptical radius measured along the major axis (position angle from +y towards +x)."""
    pa = math.radians(pa_deg)
    u = x * math.sin(pa) + y * math.cos(pa)          # along the major axis
    v = x * math.cos(pa) - y * math.sin(pa)
    if area_preserving:
        return np.sqrt(u * u * q + v * v / q)
    return np.sqrt(u * u + (v / q) ** 2)


def _integrate(func, n_px, scale, fine_px=3.0, mid_px=14.0):
    """Pixel-integrated image of func(x, y) [flux / arcsec^2], x and y in arcsec from the centre.
    Pixels near the centre are supersampled (25x25 inside fine_px, 5x5 inside mid_px): a Sersic cusp or a King
    core smaller than a pixel still integrates to the right flux."""
    c = (n_px - 1) / 2.0
    ax = (np.arange(n_px) - c) * scale
    x, y = np.meshgrid(ax, ax)
    img = func(x, y) * scale * scale
    rpx = np.hypot(x, y) / scale
    for lim, ss in ((mid_px, 5), (fine_px, 25)):
        idx = np.nonzero(rpx <= lim)
        if idx[0].size == 0:
            continue
        off = ((np.arange(ss) + 0.5) / ss - 0.5) * scale
        ox, oy = np.meshgrid(off, off)
        px = x[idx][:, None] + ox.ravel()[None, :]
        py = y[idx][:, None] + oy.ravel()[None, :]
        img[idx] = func(px, py).mean(axis=1) * scale * scale
    return img


def _splat(n_px, scale, xs, ys, fluxes):
    """Bilinear splat of point sources (arcsec offsets) into an image; flux outside the field is dropped."""
    img = np.zeros((n_px, n_px))
    c = (n_px - 1) / 2.0
    fx, fy = np.asarray(xs) / scale + c, np.asarray(ys) / scale + c
    x0, y0 = np.floor(fx).astype(int), np.floor(fy).astype(int)
    wx, wy = fx - x0, fy - y0
    for dx, dy, w in ((0, 0, (1 - wx) * (1 - wy)), (1, 0, wx * (1 - wy)), (0, 1, (1 - wx) * wy), (1, 1, wx * wy)):
        xi, yi = x0 + dx, y0 + dy
        ok = (xi >= 0) & (xi < n_px) & (yi >= 0) & (yi < n_px)
        np.add.at(img, (yi[ok], xi[ok]), (np.asarray(fluxes) * w)[ok])
    return img


# ------------------------------------------------------------------------------------------------ per-kind models
def band_mag(obj, band="V"):
    if band == "V":
        return obj["v"]
    if band == "B":
        return obj["v"] + obj.get("bv", 0.7)
    raise ValueError("band must be V or B")


def field_radius(obj, frac=0.997):
    """Radius (arcsec) that holds `frac` of the model's light: the field a full-flux render needs."""
    k = obj["kind"]
    if k == "gc":
        return obj["gc"]["rt"] * 60.0
    if k == "gal":
        g = obj["gal"]
        r = 1.2 * g["maj"] * 30.0
        if g["bt"] > 0.0:
            r = max(r, sersic_radius_of(frac, g["re_b"], g["n_b"]))
        if g["bt"] < 1.0:
            r = max(r, sersic_radius_of(frac, g["h_d"] * sersic_b(1.0), 1.0))
        return r
    if k == "oc":
        return obj["oc"]["diam"] * 60.0
    if k == "pn":
        return 0.6 * obj["pn"]["maj"] * 60.0
    raise ValueError("%s (%s) has no parametric model: it needs an emission layer" % (obj["id"], k))


def surface_brightness_func(obj, band="V"):
    """func(x, y) -> flux / arcsec^2 (mag-0 units) of the SMOOTH model; x, y arcsec from the centre."""
    k = obj["kind"]
    flux = 10.0 ** (-0.4 * band_mag(obj, band))
    if k == "gc":
        g = obj["gc"]
        rc, rt, q = g["rc"] * 60.0, g["rt"] * 60.0, 1.0 - g.get("ell", 0.0)
        return lambda x, y: king_profile(_ell_radius(x, y, 0.0, q, True), flux, rc, rt)
    if k == "gal":
        g = obj["gal"]
        bt, pa = g["bt"], g["pa"]

        def f(x, y):
            out = 0.0
            if bt > 0.0:
                out = out + sersic_profile(_ell_radius(x, y, pa, g["q_b"]), flux * bt, g["re_b"], g["n_b"], g["q_b"])
            if bt < 1.0:
                out = out + exp_profile(_ell_radius(x, y, pa, g["q_d"]), flux * (1.0 - bt), g["h_d"], g["q_d"])
            return out
        return f
    if k == "pn":
        p = obj["pn"]
        rad, q = p["maj"] * 30.0, max(0.1, p["min"] / p["maj"])
        inner = 0.6 if p["model"] == "shell" else 0.0
        return lambda x, y: shell_profile(_ell_radius(x, y, p["pa"], q), flux, rad, inner, q)
    raise ValueError("%s (%s) has no smooth parametric model" % (obj["id"], k))


def open_cluster_stars(obj):
    """Deterministic star list of an open cluster: (x, y arcsec, V mag). Fluxes f_i = f_1 i^-p sum to V."""
    oc = obj["oc"]
    n = int(oc["n"])
    ratio = 10.0 ** (0.4 * (oc["v1"] - obj["v"]))      # total flux / brightest star's flux
    ratio = min(max(ratio, 1.2), float(n))             # p >= 0 and the brightest star below the total
    i = np.arange(1, n + 1, dtype=float)
    lo, hi = 0.0, 8.0
    for _ in range(80):
        p = 0.5 * (lo + hi)
        if np.sum(i ** -p) > ratio:
            lo = p
        else:
            hi = p
    w = i ** -p
    flux = 10.0 ** (-0.4 * obj["v"]) * w / w.sum()
    rng = np.random.default_rng(seed_of(obj))
    a = 0.3 * oc["diam"] * 60.0                        # Plummer scale = projected half-number radius
    u = rng.uniform(0.0, 0.9, n)                       # truncated at 3 a = 0.9 diameters
    r = a * np.sqrt(u / (1.0 - u))
    th = rng.uniform(0.0, 2.0 * math.pi, n)
    return r * np.cos(th), r * np.sin(th), -2.5 * np.log10(flux)


def gc_lf(cat, obj):
    """The cluster's luminosity function: (M_V bin edges lo, hi, expected star count per bin, kind).
    Normalised so the bins' light sums to the cluster's V_t."""
    lf, g = cat["gc_lf"], obj["gc"]
    dm = g.get("dm")
    if dm is None:
        raise ValueError("%s has no distance modulus" % obj["id"])
    mhb = (g["vhb"] - dm) if g.get("vhb") is not None else lf["hb_mv_ref"]
    lo = lf["mv0"] + lf["dmv"] * np.arange(len(lf["phi"]))
    hi = lo + lf["dmv"]
    cnt = np.array(lf["phi"], dtype=float)
    # HB: a Gaussian folded onto the same bins; AGB: uniform over its range.
    cdf = lambda m: 0.5 * (1.0 + special.erf((m - mhb) / (lf["hb_sigma"] * math.sqrt(2.0))))
    hb = lf["hb_n"] * (cdf(hi) - cdf(lo))
    a0, a1 = lf["agb_mv"]
    agb = lf["agb_n"] * np.clip(np.minimum(hi, a1) - np.maximum(lo, a0), 0.0, None) / (a1 - a0)
    per_l = cnt + hb + agb
    mid = 0.5 * (lo + hi)
    light = np.sum(per_l * 10.0 ** (-0.4 * (mid - lf["mv_sun"])))          # L_V,sun per unit: ~1
    l_cluster = 10.0 ** (-0.4 * ((obj["v"] - dm) - lf["mv_sun"]))
    return lo, hi, per_l * l_cluster / light, dm


def resolve_globular(cat, obj, vlim, seed_salt=0):
    """Stars brighter than vlim as (x, y arcsec, V) plus the smooth remainder.
    Returns dict: x, y, v, remainder_flux (mag-0 units; total - stars, so stars + remainder = V_t exactly),
    expected_remainder_fraction (the LF's light fainter than vlim), expected_count."""
    lo, hi, n_exp, dm = gc_lf(cat, obj)
    g = obj["gc"]
    rng = np.random.default_rng(seed_of(obj, seed_salt))
    mlim = vlim - dm
    frac = np.clip((mlim - lo) / (hi - lo), 0.0, 1.0)           # part of each bin brighter than the limit
    mid = 0.5 * (lo + hi)
    flux_bin = n_exp * 10.0 ** (-0.4 * (mid + dm))
    expected_bright = float(np.sum(flux_bin * frac))
    total = 10.0 ** (-0.4 * obj["v"])
    mags = []
    for l, f, n in zip(lo, frac, n_exp):
        k = rng.poisson(n * f)
        if k:
            mags.append(l + rng.uniform(0.0, f * (hi[0] - lo[0]), k) + dm)
    v = np.concatenate(mags) if mags else np.zeros(0)
    # positions follow the King light profile (no mass segregation): inverse CDF on a radius table
    rc, rt, q = g["rc"] * 60.0, g["rt"] * 60.0, 1.0 - g.get("ell", 0.0)
    rr = np.concatenate(([0.0], np.geomspace(rc * 1e-3, rt, 2000)))
    r = np.interp(rng.uniform(0.0, 1.0, v.size), king_enclosed(rr, rc, rt), rr)
    th = rng.uniform(0.0, 2.0 * math.pi, v.size)
    x, y = r * np.cos(th) / math.sqrt(q), r * np.sin(th) * math.sqrt(q)   # area-preserving flattening
    star_flux = float(np.sum(10.0 ** (-0.4 * v)))
    return {"x": x, "y": y, "v": v, "star_flux": star_flux,
            "remainder_flux": max(0.0, total - star_flux),
            "expected_remainder_fraction": 1.0 - expected_bright / total,
            "expected_count": float(np.sum(n_exp * frac)), "mlim": mlim}


# ------------------------------------------------------------------------------------------------ render
def render(cat, obj, scale, n_px=None, band="V", resolve_vlim=None):
    """Render `obj` at `scale` arcsec/px. Returns dict: flux (2-D, mag-0 units per pixel), mu (mag/arcsec^2, inf
    where empty), scale, mag (of the pixels' sum), stars (x, y, V) or None, n_px."""
    if n_px is None:
        n_px = int(math.ceil(2.0 * field_radius(obj) / scale)) | 1
    stars = None
    k = obj["kind"]
    if k == "oc":
        x, y, v = open_cluster_stars(obj)
        off = 0.0 if band == "V" else obj.get("bv", 0.3)
        img = _splat(n_px, scale, x, y, 10.0 ** (-0.4 * (v + off)))
        stars = (x, y, v)
    else:
        img = _integrate(surface_brightness_func(obj, band), n_px, scale)
        if k == "gc" and resolve_vlim is not None:
            res = resolve_globular(cat, obj, resolve_vlim)
            total = 10.0 ** (-0.4 * obj["v"])
            off = 0.0 if band == "V" else obj.get("bv", 0.7)
            img = img * (res["remainder_flux"] / total) + \
                _splat(n_px, scale, res["x"], res["y"], 10.0 ** (-0.4 * (res["v"] + off)))
            stars = (res["x"], res["y"], res["v"])
    with np.errstate(divide="ignore"):
        mu = -2.5 * np.log10(img / (scale * scale))
    s = float(img.sum())
    return {"flux": img, "mu": mu, "scale": scale, "n_px": n_px, "stars": stars,
            "mag": -2.5 * math.log10(s) if s > 0 else float("inf")}


def log_stretch(img, scale, mu_bright=None, mu_faint=27.0):
    """8-bit log stretch of a flux image between two surface brightnesses (mag/arcsec^2)."""
    with np.errstate(divide="ignore"):
        mu = -2.5 * np.log10(np.maximum(img, 1e-300) / (scale * scale))
    if mu_bright is None:
        mu_bright = float(np.percentile(mu[np.isfinite(mu)], 0.05))
    t = np.clip((mu_faint - mu) / (mu_faint - mu_bright), 0.0, 1.0)
    return (255.0 * t).astype(np.uint8)


def main(argv):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("name")
    ap.add_argument("--scale", type=float, default=2.0, help="arcsec per pixel")
    ap.add_argument("--size", type=int, default=None, help="image side in pixels (default: holds 99.7%% of the light)")
    ap.add_argument("--band", default="V", choices=("V", "B"))
    ap.add_argument("--resolve", type=float, default=None, help="globulars: resolve stars brighter than this V")
    ap.add_argument("--out", default=None, help="PNG (log stretch) to write")
    ap.add_argument("--npy", default=None, help="write the linear flux image as .npy")
    a = ap.parse_args(argv)
    cat = load_catalog()
    obj = find(cat, a.name)
    r = render(cat, obj, a.scale, a.size, a.band, a.resolve)
    print("%s (%s): %dx%d px at %.3f arcsec/px, rendered %s = %.3f (catalogue %.3f)" % (
        obj["id"], obj["kind"], r["n_px"], r["n_px"], a.scale, a.band, r["mag"], band_mag(obj, a.band)))
    if obj["kind"] == "gc" and a.resolve is not None:
        res = resolve_globular(cat, obj, a.resolve)
        print("  resolved to V %.1f: %d stars (expected %.0f), remainder %.1f%% of the light (LF: %.1f%%)" % (
            a.resolve, res["v"].size, res["expected_count"],
            100.0 * res["remainder_flux"] / 10.0 ** (-0.4 * obj["v"]), 100.0 * res["expected_remainder_fraction"]))
    if a.npy:
        np.save(a.npy, r["flux"].astype(np.float32))
    if a.out:
        from PIL import Image
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        Image.fromarray(log_stretch(r["flux"], a.scale)[::-1]).save(a.out)
        print("  wrote " + a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
