#!/usr/bin/env python3
"""
nebula_evidence_sheets.py - contact sheets of the nebula evidence exposures (photo mode, 2026-12-12).

    build/dso_venv/Scripts/python tools/harness/sensor_nebula_gate.py --also tools/harness/scripts/sensor_nebula_evidence.satcmd
    build/dso_venv/Scripts/python tools/photo/nebula_evidence_sheets.py harness_runs/sensor_nebula_gate [--out <dir>]

Reads the float dumps `captures/ev_*.f32` (+ `.sensor.json`) of that run and writes, into <run>/evidence:

    sheet_overview.png   every frame whole, one asinh stretch per frame (the same for its three bands)
    sheet_deep.png       every frame whole, 4 x 4 binned, hard stretch to 3 % of the overview's range: what shows
                         a layer's rectangle, a seam between two layers or a feather that ends too soon
    sheet_crops_N.png    native-scale crops (1 pixel = 1 target pixel): each layer's centre, its north-east
                         corner and its east edge where the frame holds them (the edge and the feather)

Stretch: per band black = the band's 2nd percentile (the sky), v = asinh(beta (e - black) / span) / asinh(beta) with one
span per frame (the 99.9th percentile above black of its brightest band) and beta = 300. No noise is added: these
are the electrons the exposure holds, not a simulated read-out.
"""
import argparse
import glob
import json
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from nebula_layers import Layers  # noqa: E402

RAD = math.pi / 180.0


def load(path):
    with open(path[:-4] + ".sensor.json") as f:
        side = json.load(f)
    a = np.fromfile(path, dtype="<f4").reshape(side["height"], side["width"], side["bands"])
    return a, side


def stretch(a, black, span, beta):
    v = np.clip((a - black) / span, 0.0, None)
    v = np.arcsinh(beta * v) / math.asinh(beta)
    v = np.clip(v, 0.0, 1.0)
    if v.shape[2] == 1:
        v = np.repeat(v, 3, axis=2)
    return (255.0 * v + 0.5).astype(np.uint8)


def levels(a):
    sub = a[::7, ::7, :]
    # the 2nd percentile, not the median: a nebula that fills the frame (Carina on a small sensor) holds the median
    black = np.percentile(sub.reshape(-1, sub.shape[2]), 2.0, axis=0)
    span = max(float(np.percentile(sub[:, :, b], 99.9) - black[b]) for b in range(sub.shape[2]))
    return black, max(span, 1.0)


def project(side, ra, dec):
    """Sky -> target pixel of a dump (equatorial frames at roll 0: north up, east left)."""
    p = side["pointing"]
    if "ra" not in p:
        return None
    f = side["target"]["focal_px"]
    cx, cy = side["target"]["centre_px"]

    def unit(r, d):
        return np.array([math.cos(d * RAD) * math.cos(r * RAD), math.cos(d * RAD) * math.sin(r * RAD), math.sin(d * RAD)])
    z = unit(p["ra"], p["dec"])
    east = np.cross([0.0, 0.0, 1.0], z)
    east /= np.linalg.norm(east)
    north = np.cross(z, east)
    e = unit(ra, dec)
    w = float(e @ z)
    if w < 0.2:
        return None
    return cx - f * float(e @ east) / w, cy - f * float(e @ north) / w


def label(img, text):
    out = Image.new("RGB", (img.width, img.height + 16), (16, 16, 16))
    out.paste(img, (0, 16))
    ImageDraw.Draw(out).text((3, 2), text, fill=(255, 255, 255))
    return out


def sheet(tiles, cols, path):
    if not tiles:
        return
    w = max(t.width for t in tiles) + 6
    h = max(t.height for t in tiles) + 6
    rows = (len(tiles) + cols - 1) // cols
    out = Image.new("RGB", (cols * w, rows * h), (16, 16, 16))
    for i, t in enumerate(tiles):
        out.paste(t, ((i % cols) * w + 3, (i // cols) * h + 3))
    out.save(path)
    print("wrote %s (%d x %d)" % (path, out.width, out.height))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("run")
    ap.add_argument("--out")
    ap.add_argument("--crop", type=int, default=640, help="the side of a native crop, pixels")
    a = ap.parse_args()
    out = a.out or os.path.join(a.run, "evidence")
    os.makedirs(out, exist_ok=True)
    L = Layers()
    over, deep, crops = [], [], []
    for path in sorted(glob.glob(os.path.join(a.run, "captures", "ev_*.f32"))):
        name = os.path.basename(path)[:-4]
        img, side = load(path)
        h, w, nb = img.shape
        black, span = levels(img)
        scale = side["target"]["scale_arcsec_px"]
        ids = [o["id"] for o in side.get("nebulae", {}).get("exposure", {}).get("in_field", []) if o.get("in_target", True)]
        tag = "%s  %s %s  %.2f\"/px  %g s  %s" % (name, side["instrument"]["id"], side["instrument"].get("filter", ""), scale,
                                                 side["exposure_s"], side["tracking"])
        full = Image.fromarray(stretch(img, black, span, 300.0))
        t = full.copy()
        t.thumbnail((900, 900), Image.LANCZOS)
        over.append(label(t, tag))
        # deep: 4 x 4 means (the linear electrons), then a hard stretch
        hb, wb = h // 4 * 4, w // 4 * 4
        binned = img[:hb, :wb].reshape(hb // 4, 4, wb // 4, 4, nb).mean(axis=(1, 3))
        d = Image.fromarray(stretch(binned, black, 0.03 * span, 10.0))
        d.thumbnail((900, 900), Image.LANCZOS)
        deep.append(label(d, tag + "  deep: white = sky + %.3g e-" % (0.03 * span)))
        # native crops
        spots = [("centre of frame", 0.5 * w, 0.5 * h)]
        for i in ids:
            e = L.entries[i]
            c = project(side, e["ra"], e["dec"])
            if c:
                spots.append((i + " centre", c[0], c[1]))
                half = 0.5 * e["width"] * e["scale_arcsec"] / scale      # the layer's half side in target pixels
                spots.append((i + " north-east corner", c[0] - half, c[1] - half))
                spots.append((i + " east edge", c[0] - half, c[1]))
        seen = 0
        for what, x, y in spots:
            x0, y0 = int(round(x - a.crop / 2)), int(round(y - a.crop / 2))
            if x0 < -a.crop / 4 or y0 < -a.crop / 4 or x0 + a.crop > w + a.crop / 4 or y0 + a.crop > h + a.crop / 4:
                continue
            x0, y0 = min(max(x0, 0), max(w - a.crop, 0)), min(max(y0, 0), max(h - a.crop, 0))
            c = img[y0:y0 + a.crop, x0:x0 + a.crop]
            hard = "edge" in what or "corner" in what
            im = Image.fromarray(stretch(c, black, (0.03 if hard else 1.0) * span, 10.0 if hard else 300.0))
            crops.append(label(im, "%s: %s @ (%d, %d)%s" % (name, what, x0, y0, "  deep" if hard else "")))
            seen += 1
            if seen >= 5:
                break
        print("%-26s %d x %d x %d  black %s  span %.4g e-  layers: %s" % (name, w, h, nb, np.round(black, 1), span, ", ".join(ids)))
    sheet(over, 4, os.path.join(out, "sheet_overview.png"))
    sheet(deep, 4, os.path.join(out, "sheet_deep.png"))
    for k in range(0, len(crops), 12):
        sheet(crops[k:k + 12], 4, os.path.join(out, "sheet_crops_%d.png" % (k // 12 + 1)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
