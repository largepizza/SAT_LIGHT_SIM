#!/usr/bin/env python3
"""
nebula_contact_sheet.py - look at the shipped nebula layers (photo mode, workstream N).

    python tools/photo/nebula_contact_sheet.py            # writes build/dso_evidence/

  halpha_contact_sheet.png   every H-alpha layer, log stretch, labelled with name, field, pixel, peak in kR
  oiii_contact_sheet.png, sii_contact_sheet.png   the same for the other lines
  <id>_sho.png               three-line composites (red [SII], green H-alpha, blue [OIII]) of --composites

Everything is read back from assets/dso/nebulae/ through the reference reader, so the sheet shows what ships.
"""
import argparse
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import nebula_layers as nl           # noqa: E402

TILE = 384


def shrink(img, size):
    """Box-average down to at most `size` pixels a side (flux-preserving), never up."""
    h, w = img.shape
    k = max(1, int(math.ceil(max(h, w) / size)))
    hp, wp = (h // k) * k, (w // k) * k
    return np.nanmean(img[:hp, :wp].reshape(hp // k, k, wp // k, k), axis=(1, 3)) if k > 1 else img


def log_stretch(a, lo, hi):
    t = np.log(np.maximum(np.nan_to_num(a, nan=lo), lo) / lo) / math.log(max(hi / lo, 1.0001))
    return np.clip(t, 0.0, 1.0)


def sheet(L, line, path, cols=6):
    ents = [e for e in L.manifest["layers"] if line in e["lines"]]
    rows = int(math.ceil(len(ents) / cols))
    canvas = Image.new("L", (cols * TILE, rows * (TILE + 30)), 0)
    d = ImageDraw.Draw(canvas)
    for i, e in enumerate(ents):
        ln = e["lines"][line]
        img = L.image(e["id"], line)
        s = shrink(img, TILE)
        lo = max(ln["background_R"] * 0.6, 3.0 * ln["noise_R"], 1.0)
        t = log_stretch(s, lo, max(ln["peak_R"], lo * 10.0))
        x, y = (i % cols) * TILE, (i // cols) * (TILE + 30)
        tile = Image.fromarray((255 * t).astype(np.uint8))
        canvas.paste(tile.resize((TILE - 4, TILE - 4), Image.NEAREST if t.shape[0] * 2 <= TILE else Image.BILINEAR),
                     (x + 2, y + 30))
        fov = e["width"] * e["scale_arcsec"] / 3600.0
        d.text((x + 4, y + 2), "%s  [%s]" % (e["name"][:40], e["source"]), fill=255)
        d.text((x + 4, y + 15), "%.1f deg, %.0f\"/px, peak %.2f kR%s" % (
            fov, e["scale_arcsec"], ln["peak_R"] / 1000.0, "  CLIPS" if ln["clips"] else ""), fill=200)
    canvas.save(path)
    return path


def composite(L, obj_id, path, size=1200):
    e = L.entries[obj_id]
    chans = []
    for line in ("sii", "halpha", "oiii"):
        ln = e["lines"][line]
        img = L.image(obj_id, line)
        k = max(1, int(math.ceil(max(img.shape) / size)))
        h, w = (img.shape[0] // k) * k, (img.shape[1] // k) * k
        a = np.nanmean(img[:h, :w].reshape(h // k, k, w // k, k), axis=(1, 3)) if k > 1 else img
        a = a - ln["background_R"]
        hi = float(np.nanpercentile(a, 99.9))
        lo = max(3.0 * ln["noise_R"], hi / 3000.0)
        chans.append(log_stretch(a, lo, hi))
    rgb = (255 * np.dstack(chans)).astype(np.uint8)
    Image.fromarray(rgb, "RGB").save(path)
    return path


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--composites", nargs="*", default=["veil", "orion"])
    a = ap.parse_args(argv)
    out = os.path.join(ROOT, "build", "dso_evidence")
    os.makedirs(out, exist_ok=True)
    L = nl.Layers()
    for line in ("halpha", "oiii", "sii"):
        print(sheet(L, line, os.path.join(out, "%s_contact_sheet.png" % line)))
    for oid in a.composites:
        if oid in L.entries and len(L.entries[oid]["lines"]) == 3:
            print(composite(L, oid, os.path.join(out, "%s_sho.png" % oid)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
