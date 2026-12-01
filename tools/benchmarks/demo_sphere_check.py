#!/usr/bin/env python3
"""The demonstrator spheres against the closed-form sphere.

Reads SatModelTool's --dump-json for demo_sphere_matte and demo_sphere_mirror (4000 random Sun / observer pairs,
scored facet by facet, the reference every baked lobe set is validated against) and compares each with

    matte    I / E = (2 / (3 pi)) albedo r^2 (sin(phi) + (pi - phi) cos(phi))
    polished I / E = F r^2 / 4

by phase angle phi. Prints mean and spread of the difference in magnitudes per 20-degree bin, and fails (exit 1)
when the matte sphere is off by more than 0.05 mag below 160 degrees or the polished one by more than 0.1 mag
below 120 degrees (its facets' lobes are 5.7 degrees apart: roughness 0.1 blends them, and costs brightness
at grazing phase angles).

    SatModelTool data/satellite_models/demo_sphere_matte.json data/satellite_models/demo_sphere_mirror.json \
        --budget 2048 --out <dir> --dump-json <dir>/MODEL.json
    python tools/benchmarks/demo_sphere_check.py <dir>
"""
import json
import math
import os
import statistics as st
import sys


def check(path, kind):
    d = json.load(open(path, encoding="utf-8"))
    mat = d["model"]["materials"][d["model"]["components"][0]["material"]]
    # The radius is the source model's (the dump carries the facets, not the primitive).
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "data", "satellite_models",
                       d["model"]["id"] + ".json")
    r = json.load(open(src, encoding="utf-8"))["components"][0]["radius"]
    bins = {}
    for s in d["validation"]:
        ph = math.radians(s["phase_deg"])
        if kind == "matte":
            ana = (2.0 / (3.0 * math.pi)) * mat["albedo"] * r * r * (math.sin(ph) + (math.pi - ph) * math.cos(ph))
        else:
            ana = mat["f0"] * r * r / 4.0
        if ana <= 0.0 or s["brute"] <= 0.0:
            continue
        bins.setdefault(int(s["phase_deg"] // 20), []).append(-2.5 * math.log10(s["brute"] / ana))
    worst = 0.0
    limit_deg = 160 if kind == "matte" else 120
    print(f"{d['model']['id']}: r {r:g} m, albedo {mat['albedo']:g}, F0 {mat['f0']:g}, "
          f"roughness {mat['alpha']:g}, {len(d['triangles'])} facets")
    for b in sorted(bins):
        dm = bins[b]
        print(f"  phase {b * 20:3d}-{b * 20 + 20:3d} deg  n {len(dm):4d}  model - closed form: "
              f"mean {st.mean(dm):+.3f} mag, sd {st.pstdev(dm):.3f}, worst {max(dm, key=abs):+.3f}")
        if b * 20 + 20 <= limit_deg:
            worst = max(worst, max(abs(x) for x in dm))
    return worst, limit_deg


def main():
    base = sys.argv[1] if len(sys.argv) > 1 else "."
    ok = True
    for mid, kind, tol in (("demo_sphere_matte", "matte", 0.05), ("demo_sphere_mirror", "polished", 0.10)):
        worst, lim = check(f"{base}/{mid}.json", kind)
        good = worst <= tol
        ok = ok and good
        print(f"  -> worst below {lim} deg: {worst:.3f} mag (limit {tol}) {'ok' if good else 'FAIL'}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
