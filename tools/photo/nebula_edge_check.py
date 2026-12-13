#!/usr/bin/env python3
"""
nebula_edge_check.py - does a layer's border show in a frame? (photo mode, 2026-12-12)

    build/dso_venv/Scripts/python tools/photo/nebula_edge_check.py <dir with *.sensor.json> [--folder <nebulae>]
                                                                  [--underlay 0|1] [--prefix ev_] [--crops <dir>]

Offline: for every dump sidecar in the directory (a harness run's captures/, e.g. the evidence script's ev_*) it
composites the frame's field with the reference reader (tools/photo/nebula_layers.py, the rule the app's loader is
held to) and measures, per layer in the field, per line and per side of the layer, the STEP across the border:

    zones by distance d from the side, in layer pixels, F = the feather's width (positive = inside the layer):
        outer2 [-2F, -F)   outer [-F, 0)   (the feather [0, F) is skipped)   inner [F, 2F)   inner2 [2F, 3F)
    step = (inner - outer) - ((inner2 - inner) + (outer - outer2))

i.e. what the level changes by across the feather beyond the slope the picture has on either side of it. Each zone
is the median of the composite over the side's length (corners left out), so the step is a level, not a noise
sample; "local" is the same thing in six stretches of the side (the worst of them). A side is measured when every
zone has pixels in the frame. Flagged: |step| > 3 x the line's noise_R. The frame is rendered binned (at most
--max-px on its longer side): a level is not a matter of resolution.

--crops writes, per frame, an H-alpha PNG of the composite at the frame's binned scale with the hard stretch of the
evidence sheets (white = 3 % of the frame's 99.9th percentile above its 2nd).
"""
import argparse
import glob
import json
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nebula_layers as nl  # noqa: E402

LINES = ("halpha", "oiii", "sii")
FLAG = 3.0


def steps(L, lid, line, comp, ra, dec, roll, scale, w, h, fraction=0.05):
    """{side: (step, worst local step)} for one layer and line on a composited field."""
    e = L.entries[lid]
    W, H = e["width"], e["height"]
    F = min(max(fraction * min(W, H), 4.0), nl.FEATHER_MAX_PX)
    col, row = L.pixel_centres(lid, ra, dec, roll, scale, w, h)
    d = {"N": row + 0.5, "S": H - 0.5 - row, "E": col + 0.5, "W": W - 0.5 - col}
    along = {"N": (col, W), "S": (col, W), "E": (row, H), "W": (row, H)}
    out = {}
    for side in "NSEW":
        a, n = along[side]
        body = (a > 3.0 * F) & (a < n - 3.0 * F)

        def level(mask):
            zs = []
            for lo, hi in ((-2 * F, -F), (-F, 0.0), (F, 2 * F), (2 * F, 3 * F)):
                m = mask & (d[side] >= lo) & (d[side] < hi)
                if m.sum() < 30:
                    return None
                zs.append(float(np.median(comp[m])))
            o2, o1, i1, i2 = zs
            return (i1 - o1) - ((i2 - i1) + (o1 - o2))
        whole = level(body)
        if whole is None:
            continue
        local = []
        for g in range(6):
            lo, hi = 3.0 * F + (n - 6.0 * F) * g / 6.0, 3.0 * F + (n - 6.0 * F) * (g + 1) / 6.0
            v = level((a >= lo) & (a < hi))
            if v is not None:
                local.append(v)
        out[side] = (whole, max(local, key=abs) if local else whole)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("sidecars", help="a directory holding <prefix>*.sensor.json (a run's captures/)")
    ap.add_argument("--folder", help="the layer folder (default: assets/dso/nebulae)")
    ap.add_argument("--underlay", type=int, default=1)
    ap.add_argument("--prefix", default="ev_")
    ap.add_argument("--max-px", type=int, default=1100)
    ap.add_argument("--crops", help="write hard-stretched H-alpha PNGs of each frame here")
    ap.add_argument("--tag", default="")
    a = ap.parse_args()
    L = nl.Layers(a.folder)
    under = bool(a.underlay) and bool(L.faces)
    print("layers: %s; underlay %s" % (L.folder, "on" if under else ("off" if L.faces else "none in the manifest")))
    print("%-26s %-14s %-6s %6s  %s" % ("frame", "layer", "line", "noise", "step across each border, R (side: whole side / worst sixth); * = |whole| > %g x noise" % FLAG))
    seen, nflag, nsides, worst = set(), 0, 0, (0.0, "")
    for path in sorted(glob.glob(os.path.join(a.sidecars, a.prefix + "*.sensor.json"))):
        with open(path) as f:
            side = json.load(f)
        p, t = side.get("pointing", {}), side.get("target", {})
        if "ra" not in p or side.get("tracking") != "equatorial":
            continue
        key = (p["ra"], p["dec"], p.get("roll", 0.0), t["scale_arcsec_px"], side["width"], side["height"])
        if key in seen:                                    # the same field through another filter
            continue
        seen.add(key)
        name = os.path.basename(path)[:-len(".sensor.json")]
        k = max(1, int(math.ceil(max(side["width"], side["height"]) / float(a.max_px))))
        w, h, scale = side["width"] // k, side["height"] // k, t["scale_arcsec_px"] * k
        radius = 0.7072 * max(w, h) * scale / 3600.0
        for line in LINES:
            ids = L.covering(p["ra"], p["dec"], radius, line)
            if not ids and not (line == "halpha" and a.crops):
                continue
            comp = L.composite(p["ra"], p["dec"], p.get("roll", 0.0), scale, w, h, line, underlay=under)
            if line == "halpha" and a.crops:
                from PIL import Image
                os.makedirs(a.crops, exist_ok=True)
                black, top = np.percentile(comp, 2.0), np.percentile(comp, 99.9)
                v = np.clip((comp - black) / max(0.03 * (top - black), 1e-6), 0.0, None)
                v = np.clip(np.arcsinh(10.0 * v) / math.asinh(10.0), 0.0, 1.0)
                out = os.path.join(a.crops, "%s%s_halpha_deep.png" % (name, a.tag))
                Image.fromarray((255.0 * v + 0.5).astype(np.uint8)).save(out)
            for lid in ids:
                st = steps(L, lid, line, comp, p["ra"], p["dec"], p.get("roll", 0.0), scale, w, h)
                if not st:
                    continue
                noise = L.entries[lid]["lines"][line]["noise_R"]
                cells = []
                for s_, (whole, local) in st.items():
                    bad = abs(whole) > FLAG * noise
                    nflag += bad
                    nsides += 1
                    if abs(whole) / noise > worst[0]:
                        worst = (abs(whole) / noise, "%s %s %s %s" % (name, lid, line, s_))
                    cells.append("%s %+7.1f /%+7.1f%s" % (s_, whole, local, "*" if bad else " "))
                print("%-26s %-14s %-6s %6.2f  %s" % (name, lid, line, noise, "  ".join(cells)))
    print("%d of %d borders step by more than %g x noise; the worst %.1f x (%s)" % (nflag, nsides, FLAG, worst[0], worst[1]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
