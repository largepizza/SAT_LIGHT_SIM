#!/usr/bin/env python3
"""
nebula_layers.py - the reference reader of assets/dso/nebulae/ (photo mode, workstream N, 2026-12-12).

The C++ loader is checked against this file. Given a field (centre, roll, plate scale, size) and a line, it returns
the surface brightness in Rayleighs on the field's pixel grid, resampled from the shipped layers, flux-conserving
when the field's pixels are larger than the layer's.

    from nebula_layers import Layers
    L = Layers()                                        # reads assets/dso/nebulae/manifest.json
    img, cover = L.render(ra=83.82, dec=-5.39, roll=0.0, scale=10.0, width=600, height=400, line="halpha")
    photons = img * L.R_TO_PHOTONS                      # photons s^-1 m^-2 arcsec^-2

    python tools/photo/nebula_layers.py --ra 83.82 --dec -5.39 --scale 10 --size 600 400 --line halpha --out m42.png

CONVENTIONS
  Stored value -> Rayleighs (manifest "decode"): v == 0 is no data, else R = c + a (exp(b (v - 1)) - 1).
  Layer WCS (manifest "wcs"): TAN about (ra, dec), north up; file pixel (col 0, row 0) is the NORTH-EAST corner;
      xi = -(col - (width/2 - 1)) s,  eta = -(row - height/2) s   (standard coordinates east / north, radians).
  Field: row 0 is the top, col 0 the left. `roll` is the position angle of the picture's "up", in degrees east of
      north (0: north up, east left, like the layers). The field centre is the centre of the pixel grid,
      ((width - 1)/2, (height - 1)/2). `scale` is arcsec per pixel on the tangent plane at the centre.
  Units: 1 R = 1e6/(4 pi) photons cm^-2 s^-1 sr^-1 = 1e10/(4 pi) photons m^-2 s^-1 sr^-1
             = 0.0187040 photons s^-1 m^-2 arcsec^-2, whatever the wavelength; in energy, x h c / lambda.
  Minifying: the layer is decoded to linear Rayleighs first, box-averaged by the integer part of the scale ratio
      (the shipped 4 x 4 overview is used when that is >= 4), then each field pixel is the mean of k x k bilinear
      samples spread over its area (k = 2 x the remaining ratio, rounded up). Equal scale or magnifying: one
      bilinear sample at the pixel centre. A sample counts while it lies inside the layer's footprint (to the
      pixel edges); `coverage` is the fraction of a pixel's samples that did.
  Overlap: where two layers cover the same sky, the one with the finer pixel wins (it is the same sky, never a sum).
  Negative values are noise about the background and are kept: clamp after resampling, if at all.
  Underlay (manifest "underlay"): the all-sky H-alpha map as six cube faces, each an entry like a layer (TAN about
      its centre, 92 degrees wide so neighbours overlap). With it on, composite() lays the faces down first in
      ABSOLUTE Rayleighs (edge weight over a fixed "feather_px"), then each layer's lines minus their
      "border_match" surface instead of background_R: the surface is what the line reads along the layer's border
      above the underlay (H-alpha) or above zero ([OIII], [SII]: they have no underlay), bilinear in the layer's
      pixel, so an H-alpha edge fades into the underlay and the others to zero without a step.
"""
import argparse
import json
import math
import os
import sys

import numpy as np
from scipy import ndimage

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
ARCSEC = math.pi / 648000.0
R_TO_PHOTONS = 1.0e10 / (4.0 * math.pi) * ARCSEC ** 2          # photons s^-1 m^-2 arcsec^-2 per Rayleigh
H_C = 6.62607015e-34 * 2.99792458e8                             # J m
FEATHER_MAX_PX = 64.0                                           # a layer's edge fades over at most this many of its pixels


def decode(code, a, b, c):
    """Stored uint16 -> float64 Rayleighs (NaN where no data)."""
    r = c + a * np.expm1(b * (code.astype(np.float64) - 1.0))
    return np.where(code == 0, np.nan, r)


def read_png16(path):
    from PIL import Image
    im = Image.open(path)
    if im.mode not in ("I;16", "I;16B", "I"):
        raise ValueError("%s is not a 16-bit greyscale PNG (mode %s)" % (path, im.mode))
    return np.asarray(im).astype(np.uint16)


def layer_pixel_to_sky(entry, col, row):
    """Layer pixel centres (0-based; row 0 = north) -> (ra, dec) degrees."""
    s = entry["scale_arcsec"] * ARCSEC
    xi = -(np.asarray(col, float) - (entry["width"] / 2.0 - 1.0)) * s
    eta = -(np.asarray(row, float) - entry["height"] / 2.0) * s
    return _tan_to_sky(xi, eta, entry["ra"], entry["dec"])


def sky_to_layer_pixel(entry, ra, dec):
    """(ra, dec) degrees -> layer pixel (col, row), 0-based, row 0 = north. NaN behind the tangent plane."""
    xi, eta = _sky_to_tan(ra, dec, entry["ra"], entry["dec"])
    s = entry["scale_arcsec"] * ARCSEC
    return (entry["width"] / 2.0 - 1.0) - xi / s, entry["height"] / 2.0 - eta / s


def _sky_to_tan(ra, dec, ra0, dec0):
    a, d, a0, d0 = np.radians(ra), np.radians(dec), math.radians(ra0), math.radians(dec0)
    den = math.sin(d0) * np.sin(d) + math.cos(d0) * np.cos(d) * np.cos(a - a0)
    den = np.where(den > 1e-6, den, np.nan)
    xi = np.cos(d) * np.sin(a - a0) / den
    eta = (math.cos(d0) * np.sin(d) - math.sin(d0) * np.cos(d) * np.cos(a - a0)) / den
    return xi, eta


def _tan_to_sky(xi, eta, ra0, dec0):
    d0 = math.radians(dec0)
    den = math.cos(d0) - eta * math.sin(d0)
    ra = ra0 + np.degrees(np.arctan2(xi, den))
    dec = np.degrees(np.arctan2(math.sin(d0) + eta * math.cos(d0), np.hypot(xi, den)))
    return np.mod(ra, 360.0), dec


def field_to_sky(ra0, dec0, roll, scale, width, height, x, y):
    """Field pixel coordinates (x right, y down, 0-based, may be fractional) -> (ra, dec) degrees."""
    s = scale * ARCSEC
    u = (np.asarray(x, float) - (width - 1) / 2.0) * s            # right
    v = -(np.asarray(y, float) - (height - 1) / 2.0) * s          # up
    t = math.radians(roll)
    xi = -u * math.cos(t) + v * math.sin(t)                       # east
    eta = u * math.sin(t) + v * math.cos(t)                       # north
    return _tan_to_sky(xi, eta, ra0, dec0)


def _bin_nanmean(a, m):
    h, w = a.shape
    hp, wp = -(-h // m) * m, -(-w // m) * m
    p = np.full((hp, wp), np.nan)
    p[:h, :w] = a
    blk = p.reshape(hp // m, m, wp // m, m)
    cnt = np.isfinite(blk).sum(axis=(1, 3))
    return np.where(cnt > 0, np.nansum(blk, axis=(1, 3)) / np.maximum(cnt, 1), np.nan)


class Layers:
    R_TO_PHOTONS = R_TO_PHOTONS

    def __init__(self, folder=None):
        self.folder = folder or os.path.join(ROOT, "assets", "dso", "nebulae")
        with open(os.path.join(self.folder, "manifest.json"), encoding="utf-8") as f:
            self.manifest = json.load(f)
        self.entries = {e["id"]: e for e in self.manifest["layers"]}
        self.underlay = self.manifest.get("underlay") or {}
        self.faces = {e["id"]: e for e in self.underlay.get("faces", [])}
        self._cache = {}

    def entry(self, obj_id):
        """A layer's manifest entry, or an underlay face's."""
        return self.entries[obj_id] if obj_id in self.entries else self.faces[obj_id]

    def wavelength_nm(self, line):
        return self.manifest["lines"][line]["wavelength_nm"]

    def rayleigh_to_photons(self):
        """photons s^-1 m^-2 arcsec^-2 per Rayleigh (the same for every line)."""
        return R_TO_PHOTONS

    def rayleigh_to_watts(self, line):
        """W m^-2 arcsec^-2 per Rayleigh at the line's wavelength."""
        return R_TO_PHOTONS * H_C / (self.wavelength_nm(line) * 1e-9)

    def image(self, obj_id, line, overview=False):
        """The decoded layer (float64 Rayleighs, NaN = no data; row 0 = north, col 0 = east)."""
        key = (obj_id, line, overview)
        if key not in self._cache:
            ln = self.entry(obj_id)["lines"][line]
            code = read_png16(os.path.join(self.folder, ln["overview" if overview else "file"]))
            self._cache[key] = decode(code, ln["a"], ln["b"], ln["c"])
        return self._cache[key]

    def covering(self, ra, dec, radius_deg, line):
        """Ids of the layers within radius of a point that carry the line, finest pixel first."""
        out = []
        for e in self.entries.values():
            if line not in e["lines"]:
                continue
            c = (math.sin(math.radians(dec)) * math.sin(math.radians(e["dec"])) + math.cos(math.radians(dec)) *
                 math.cos(math.radians(e["dec"])) * math.cos(math.radians(ra - e["ra"])))
            sep = math.degrees(math.acos(max(-1.0, min(1.0, c))))
            half_diag = 0.7072 * max(e["width"], e["height"]) * e["scale_arcsec"] / 3600.0
            if sep <= radius_deg + half_diag:
                out.append(e)
        return [e["id"] for e in sorted(out, key=lambda e: e["scale_arcsec"])]

    def underlay_covering(self, ra, dec, radius_deg, line="halpha"):
        """Ids of the underlay's faces within radius of a point, in the manifest's order (none for another line)."""
        out = []
        for e in self.faces.values():
            if line not in e["lines"]:
                continue
            c = (math.sin(math.radians(dec)) * math.sin(math.radians(e["dec"])) + math.cos(math.radians(dec)) *
                 math.cos(math.radians(e["dec"])) * math.cos(math.radians(ra - e["ra"])))
            sep = math.acos(max(-1.0, min(1.0, c)))
            hx = 0.5 * e["width"] * e["scale_arcsec"] * ARCSEC
            hy = 0.5 * e["height"] * e["scale_arcsec"] * ARCSEC
            if sep <= math.radians(radius_deg) + math.atan(math.hypot(hx, hy)) + e["scale_arcsec"] * ARCSEC:
                out.append(e["id"])
        return out

    def underlay_at(self, ra, dec, line="halpha"):
        """The underlay at sky positions (degrees), Rayleighs: one bilinear sample of the face the point lies
        deepest inside (the composite's cross-fade between faces is not reproduced: the faces agree where they
        overlap to the interpolation). NaN where there is no underlay."""
        ra, dec = np.asarray(ra, float), np.asarray(dec, float)
        out = np.full(ra.shape, np.nan)
        best = np.full(ra.shape, 0.0)
        for i, e in self.faces.items():
            if line not in e["lines"]:
                continue
            col, row = sky_to_layer_pixel(e, ra, dec)
            inside = np.minimum(np.minimum(col + 0.5, e["width"] - 0.5 - col), np.minimum(row + 0.5, e["height"] - 0.5 - row))
            take = np.nan_to_num(inside, nan=-1.0) > best
            if take.any():
                img = self.image(i, line)
                out[take] = ndimage.map_coordinates(np.nan_to_num(img, nan=0.0), [row[take], col[take]], order=1, mode="nearest")
                best[take] = inside[take]
        return out

    def render_one(self, obj_id, line, ra, dec, roll, scale, width, height):
        """One layer onto the field. Returns (Rayleighs with NaN outside the layer, coverage 0..1)."""
        e = self.entry(obj_id)
        ratio = scale / e["scale_arcsec"]
        m = max(1, int(math.floor(ratio)))
        if m >= 4:                                               # the shipped overview, then the rest
            src = self.image(obj_id, line, overview=True)
            m2 = max(1, m // 4)
            src = _bin_nanmean(src, m2) if m2 > 1 else src
            m = 4 * m2
        else:
            src = self.image(obj_id, line)
            src = _bin_nanmean(src, m) if m > 1 else src
        k = max(1, min(8, int(math.ceil(2.0 * ratio / m)))) if ratio > 1.0 + 1e-9 else 1
        good = np.isfinite(src)
        filled = np.where(good, src, 0.0)
        whole = bool(good.all())
        sh, sw = src.shape
        acc = np.zeros((height, width))
        cnt = np.zeros((height, width))
        ys, xs = np.mgrid[0:height, 0:width].astype(float)
        for sy in range(k):
            for sx in range(k):
                fx = xs + (sx + 0.5) / k - 0.5
                fy = ys + (sy + 0.5) / k - 0.5
                r_, d_ = field_to_sky(ra, dec, roll, scale, width, height, fx, fy)
                col, row = sky_to_layer_pixel(e, r_, d_)
                cb, rb = (col - (m - 1) / 2.0) / m, (row - (m - 1) / 2.0) / m    # binned pixel centres
                # bilinear, normalised by the valid weight; a sample counts while it is inside the layer's
                # footprint (pixel edges, not pixel centres) and on data
                val = ndimage.map_coordinates(filled, [rb, cb], order=1, mode="nearest")
                ok = (rb >= -0.5) & (rb <= sh - 0.5) & (cb >= -0.5) & (cb <= sw - 0.5)
                if not whole:
                    wgt = ndimage.map_coordinates(good.astype(float), [rb, cb], order=1, mode="nearest")
                    ok &= wgt > 0.5
                    val = val / np.maximum(wgt, 0.5)
                acc[ok] += val[ok]
                cnt += ok
        return np.where(cnt > 0, acc / np.maximum(cnt, 1), np.nan), cnt / float(k * k)

    def render(self, ra, dec, roll, scale, width, height, line, ids=None):
        """Every layer that covers the field, finest pixel first. Returns (Rayleighs, coverage); NaN and 0 where
        no layer has data."""
        radius = 0.7072 * max(width, height) * scale / 3600.0
        ids = ids if ids is not None else self.covering(ra, dec, radius, line)
        img = np.full((height, width), np.nan)
        cover = np.zeros((height, width))
        for i in ids:
            one, c = self.render_one(i, line, ra, dec, roll, scale, width, height)
            take = np.isfinite(one) & (c > cover)
            img[take] = one[take]
            cover[take] = c[take]
        return img, cover

    def feather(self, obj_id, ra, dec, roll, scale, width, height, fraction=0.05):
        """The app's edge weight of one layer on the field (src/photo/NebulaLayers.cpp): a smoothstep of the
        distance from the layer's edge, in layer pixels, over clamp(fraction x the shorter side, 4, 64) pixels,
        taken at each field pixel's centre."""
        e = self.entry(obj_id)
        if obj_id in self.faces:                                  # an underlay face: a fixed width, whatever is asked
            px = float(self.underlay.get("feather_px", 0.0))
        else:
            px = min(max(fraction * min(e["width"], e["height"]), 4.0), FEATHER_MAX_PX) if fraction > 0.0 else 0.0
        if px <= 0.0:
            return np.ones((height, width))
        col, row = self.pixel_centres(obj_id, ra, dec, roll, scale, width, height)
        edge = np.minimum(np.minimum(col + 0.5, e["width"] - 0.5 - col), np.minimum(row + 0.5, e["height"] - 0.5 - row))
        t = np.clip(np.nan_to_num(edge, nan=0.0) / px, 0.0, 1.0)
        return t * t * (3.0 - 2.0 * t)

    def pixel_centres(self, obj_id, ra, dec, roll, scale, width, height):
        """The layer pixel (col, row) under each field pixel's centre."""
        ys, xs = np.mgrid[0:height, 0:width].astype(float)
        r_, d_ = field_to_sky(ra, dec, roll, scale, width, height, xs, ys)
        return sky_to_layer_pixel(self.entry(obj_id), r_, d_)

    def border_surface(self, obj_id, line, col, row):
        """A layer line's "border_match" surface at layer pixels (col, row), in Rayleighs: s0 + s1 u + s2 v + s3 u v
        with u = (col - (width - 1)/2) / (width/2) and v = (row - (height - 1)/2) / (height/2). None: no surface."""
        e = self.entry(obj_id)
        m = e["lines"][line].get("border_match")
        if not m:
            return None
        s = m["surface"]
        u = (np.asarray(col, float) - (e["width"] - 1) / 2.0) / (e["width"] / 2.0)
        v = (np.asarray(row, float) - (e["height"] - 1) / 2.0) / (e["height"] / 2.0)
        return s[0] + s[1] * u + s[2] * v + s[3] * u * v

    def composite(self, ra, dec, roll, scale, width, height, line, feather=0.05, subtract_background=True, ids=None,
                  gains=None, underlay=True, underlay_gain=1.0):
        """What the app's exposure holds of a line, in Rayleighs (0 where nothing reaches). With the underlay (H-alpha
        only, when the manifest has one): its faces first in absolute Rayleighs, out = out (1 - alpha) + R gain alpha
        with alpha = coverage x the faces' fixed edge weight. Then the layers coarsest first,
        out = out (1 - alpha) + (R - B) gain alpha, alpha = coverage x feather: the finer layer lies over the
        coarser and its edge fades out. B is the line's border_match surface when the underlay is drawn (so an
        H-alpha edge meets the underlay, an [OIII] or [SII] edge meets zero along a tilted plane) and
        background_R otherwise (the edge meets zero from one level)."""
        radius = 0.7072 * max(width, height) * scale / 3600.0
        ids = ids if ids is not None else self.covering(ra, dec, radius, line)
        ids = sorted([i for i in ids if line in self.entries[i]["lines"]],
                     key=lambda i: (-self.entries[i]["scale_arcsec"], list(self.entries).index(i)))
        out = np.zeros((height, width))
        match = bool(underlay and underlay_gain > 0.0 and self.underlay_covering(ra, dec, radius, "halpha"))
        faces = self.underlay_covering(ra, dec, radius, line) if match else []
        for i in faces:
            one, c = self.render_one(i, line, ra, dec, roll, scale, width, height)
            alpha = c * self.feather(i, ra, dec, roll, scale, width, height)
            out = np.where(alpha > 0, out * (1.0 - alpha) + np.nan_to_num(one, nan=0.0) * underlay_gain * alpha, out)
        for i in ids:
            one, c = self.render_one(i, line, ra, dec, roll, scale, width, height)
            alpha = c * self.feather(i, ra, dec, roll, scale, width, height, feather)
            bg = self.entries[i]["lines"][line]["background_R"] if subtract_background else 0.0
            if match and subtract_background:
                col, row = self.pixel_centres(i, ra, dec, roll, scale, width, height)
                surf = self.border_surface(i, line, col, row)
                bg = bg if surf is None else np.nan_to_num(surf, nan=0.0)
            val = (np.nan_to_num(one, nan=0.0) - bg) * (1.0 if gains is None else gains.get(i, 1.0))
            out = np.where(alpha > 0, out * (1.0 - alpha) + val * alpha, out)
        return out


def main(argv):
    ap = argparse.ArgumentParser(description="Render a field from the shipped nebula layers (Rayleighs).")
    ap.add_argument("--ra", type=float, required=True)
    ap.add_argument("--dec", type=float, required=True)
    ap.add_argument("--roll", type=float, default=0.0, help="position angle of the picture's up, deg east of north")
    ap.add_argument("--scale", type=float, required=True, help="arcsec per pixel")
    ap.add_argument("--size", type=int, nargs=2, default=(512, 512), metavar=("W", "H"))
    ap.add_argument("--line", default="halpha")
    ap.add_argument("--out", help="write a log-stretched 8-bit PNG preview here")
    a = ap.parse_args(argv)
    L = Layers()
    img, cover = L.render(a.ra, a.dec, a.roll, a.scale, a.size[0], a.size[1], a.line)
    fin = np.isfinite(img)
    print("layers: %s" % ", ".join(L.covering(a.ra, a.dec, 0.7072 * max(a.size) * a.scale / 3600.0, a.line)))
    if fin.any():
        print("covered %.1f%% of the field; %s min %.1f R, median %.1f R, max %.0f R = %.3g photons s^-1 m^-2 arcsec^-2"
              % (100.0 * fin.mean(), a.line, np.nanmin(img), np.nanmedian(img), np.nanmax(img),
                 np.nanmax(img) * R_TO_PHOTONS))
    if a.out and fin.any():
        from PIL import Image
        lo, hi = max(1.0, float(np.nanpercentile(img, 5))), float(np.nanmax(img))
        t = np.clip(np.log(np.maximum(np.nan_to_num(img, nan=lo), lo) / lo) / math.log(max(hi / lo, 1.001)), 0, 1)
        Image.fromarray((255 * t).astype(np.uint8)).save(a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
