#!/usr/bin/env python3
"""
check_nebula_loader.py - the C++ nebula layer loader (src/photo/NebulaLayers.cpp, through NebulaTool) against the
Python reference reader (tools/photo/nebula_layers.py). Needs numpy, scipy, Pillow (build/dso_venv).

    cmake --build build --config Release --target NebulaTool
    build/dso_venv/Scripts/python tools/photo/check_nebula_loader.py [--tool build/Release/NebulaTool.exe]

Each case renders one layer (render_one) or the whole composite (composite) on a field both ways and compares
pixel by pixel. The loader works in float32 from a float32 decode, the reference in float64: values agree to a few
1e-6 of the value plus 1e-4 of the line's noise floor; coverage is exact.
"""
import argparse
import os
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
from nebula_layers import Layers  # noqa: E402

FAIL = 0


def check(name, ok, text):
    global FAIL
    print("[%s] %-34s %s" % ("PASS" if ok else "FAIL", name, text))
    if not ok:
        FAIL += 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", default=None)
    a = ap.parse_args()
    tool = a.tool
    if not tool:
        for c in ("build/Release/NebulaTool.exe", "build/NebulaTool", "build/Release/NebulaTool"):
            if os.path.exists(os.path.join(ROOT, c)):
                tool = os.path.join(ROOT, c)
                break
    if not tool:
        print("NebulaTool is not built: cmake --build build --config Release --target NebulaTool")
        return 2
    L = Layers()
    folder = L.folder
    tmp = tempfile.mkdtemp(prefix="nebload_")

    # id, line, ra, dec, roll, scale, w, h, what it exercises
    ones = [
        ("m27", "oiii", 299.902, 22.721, 0.0, 6.00002436951288, 240, 240, "own scale"),
        ("orion", "halpha", 83.82, -5.15, 30.0, 43.8, 240, 200, "overview, k 4"),
        ("orion", "oiii", 83.9, -5.3, -75.0, 15.0, 400, 300, "bin 2, k 3"),
        ("orion", "sii", 83.82, -5.39, 0.0, 100.0, 120, 90, "overview binned 4"),
        ("orion", "halpha", 86.9, -1.4, 20.0, 6.0, 500, 400, "the 3120 px layer's corner"),
        ("veil", "oiii", 312.75, 30.9, 200.0, 2.0, 500, 400, "magnified 4 x"),
        ("veil", "halpha", 313.4, 31.6, 10.0, 11.0, 900, 700, "bin 1, k 3, edge"),
        ("carina", "halpha", 161.26, -59.87, 45.0, 20.0, 300, 300, "SHASSA magnified"),
        ("north_america", "halpha", 313.9, 44.3, 123.0, 30.0, 500, 400, "bin 3, k 3"),
        ("rosette", "halpha", 98.6, 5.5, 0.0, 6.5, 600, 500, "ratio 1.08, corner"),
        ("underlay_1", "halpha", 84.0, -3.0, 10.0, 60.0, 500, 400, "underlay face magnified 4.6 x"),
        ("underlay_4", "halpha", 40.0, 61.0, 0.0, 1200.0, 300, 300, "north face, overview, 100 degrees"),
        ("underlay_5", "halpha", 161.0, -60.0, 77.0, 300.0, 400, 300, "south face, bin 1, k 3"),
    ]
    for (oid, line, ra, dec, roll, scale, w, h, what) in ones:
        out = os.path.join(tmp, "one.f32")
        r = subprocess.run([tool, "render-one", folder, oid, line, repr(ra), repr(dec), repr(roll), repr(scale), str(w), str(h), out],
                           capture_output=True, text=True)
        if r.returncode != 0:
            check("%s %s" % (oid, line), False, r.stderr.strip())
            continue
        d = np.fromfile(out, "<f4").reshape(2, h, w).astype(np.float64)
        ref, cov = L.render_one(oid, line, ra, dec, roll, scale, w, h)
        noise = L.entry(oid)["lines"][line]["noise_R"]
        same_mask = np.array_equal(np.isfinite(d[0]), np.isfinite(ref))
        fin = np.isfinite(ref) & np.isfinite(d[0])
        err = np.abs(d[0][fin] - ref[fin]) / (np.abs(ref[fin]) * 1.0 + 100.0 * noise) if fin.any() else np.zeros(1)
        dc = float(np.max(np.abs(d[1] - cov)))
        tot = float(np.sum(d[0][fin] * d[1][fin]) / max(np.sum(ref[fin] * cov[fin]), 1e-30) - 1.0) if fin.any() else 0.0
        check("%s %s (%s)" % (oid, line, what), same_mask and err.max() < 2e-5 and dc < 1e-6 and abs(tot) < 1e-5,
              "%s; covered %.0f%%; max |dR| / (R + 100 noise) %.1e; coverage %.1e; total %+.1e"
              % (r.stdout.strip(), 100.0 * fin.mean(), err.max(), dc, tot))

    # The composite: backgrounds off, edges feathered, the finer layer over the coarser; with the underlay (its
    # faces first, absolute, each layer's H-alpha minus its border surface) and without (minus background_R).
    comps = [
        (84.5, -3.7, 15.0, 12.0, 1000, 800, 0.05, True, "Orion, underlay"),
        (84.5, -3.7, 0.0, 60.0, 400, 300, 0.05, False, "the same from the overviews, no underlay"),
        (87.2, -1.2, 40.0, 8.0, 900, 700, 0.05, True, "Orion's corner over the underlay"),
        (312.75, 30.9, 90.0, 10.0, 900, 900, 0.05, True, "Veil, edges inside the field"),
        (312.75, 30.9, 90.0, 10.0, 900, 900, 0.05, False, "Veil, no underlay"),
        (337.411, -20.837, 0.0, 8.0, 500, 500, 0.05, True, "Helix, H-alpha only"),
        (271.0, -23.8, -20.0, 30.0, 700, 600, 0.1, True, "Lagoon + Trifid (SHASSA), feather 0.1"),
        (45.0, 35.26, 0.0, 600.0, 300, 300, 0.05, True, "three faces meet (cube corner), 50 degrees"),
        (0.0, 89.0, 0.0, 900.0, 360, 360, 0.05, True, "the north pole, 90 degrees, five faces"),
        (79.2, 34.3, 0.0, 14.0, 500, 500, 0.05, True, "Flaming Star, a level-only border match"),
    ]
    for (ra, dec, roll, scale, w, h, fe, under, what) in comps:
        out = os.path.join(tmp, "comp.f32")
        r = subprocess.run([tool, "composite", folder, repr(ra), repr(dec), repr(roll), repr(scale), str(w), str(h), out, repr(fe),
                            "1", "1" if under else "0"], capture_output=True, text=True)
        if r.returncode != 0:
            check("composite %s" % what, False, r.stderr.strip())
            continue
        d = np.fromfile(out, "<f4").reshape(3, h, w).astype(np.float64)
        worst, tots = 0.0, []
        for b, line in enumerate(("halpha", "oiii", "sii")):
            ref = L.composite(ra, dec, roll, scale, w, h, line, feather=fe, underlay=under)
            scale_r = max(float(np.max(np.abs(ref))), 1e-9)
            worst = max(worst, float(np.max(np.abs(d[b] - ref))) / scale_r)
            tots.append(float(d[b].sum() / ref.sum() - 1.0) if abs(ref.sum()) > 0 else float(abs(d[b]).sum()))
        check("composite: %s" % what, worst < 2e-5 and max(abs(t) for t in tots) < 2e-5,
              "max |dR| / max R %.1e; totals %+.1e %+.1e %+.1e; %d layers" % (worst, tots[0], tots[1], tots[2], len(r.stdout.strip().splitlines())))

    print("%d failed" % FAIL if FAIL else "all passed")
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
