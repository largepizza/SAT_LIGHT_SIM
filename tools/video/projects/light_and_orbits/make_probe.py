#!/usr/bin/env python3
"""Writes the probe script: the numbers the drawn scenes plot, read from the app.

    python make_probe.py <out.satcmd> [pred.json]

One harness run (no captures), in the Demonstrators roster set:
  * `orbits state` at noon UTC every 2nd day of 2036 -> the off-terminator angle of both sun-synchronous bands;
  * three satellites of each mirror ring at two dates -> each ring's orbit in the observer's frame (find_spots.py
    turns them into the ground points where a reflection lands under a dark sky);
  * with pred.json (harness_runs/edu/geo_a/pred.json: the two-lobe satellite's two predicted ground points), the
    two-lobe satellite's magnitude at observers along the line through them.
read_probe.py turns the run's results.jsonl into the JSON files the scenes read.
"""
import datetime as dt
import json
import sys

RINGS = ["Demo: flat mirror ring", "Demo: 45 degree mirror ring", "Demo: two-lobe mirror ring"]
SPOT_DATES = ["2036-04-15T03:00:00Z", "2036-05-10T03:00:00Z"]


def main():
    out = sys.argv[1]
    L = ["roster set demo", "time pause", "set clouds_v2.coverage 0", "wait 4"]
    d0 = dt.datetime(2036, 1, 1, 12)
    for day in range(0, 367, 2):
        t = d0 + dt.timedelta(days=day)
        L += [f"time set {t:%Y-%m-%dT%H:%M:%S}Z", "orbits state"]
    for date in SPOT_DATES:
        L += [f"time set {date}", "observer lat=0 lon=-133 agl=2", "wait 4"]
        for ri, ring in enumerate(RINGS):
            for n in (0, 90, 180):
                L += [f'select const "{ring}" n={n}', "wait 2", f"state name=ring{ri}_n{n}_{date[:10]}"]
    if len(sys.argv) > 2:
        p = json.load(open(sys.argv[2]))["b"]
        a, b = p["points"]  # ahead, behind
        L += ["time set 2036-03-02T03:00:00Z", "wait 4", f"select sat {p['sat']}", "wait 2"]
        fr = []
        k = -0.25
        while k <= 1.2501:  # 0 = the behind point, 1 = the ahead point
            near = min(abs(k), abs(k - 1.0))
            fr.append(round(k, 5))
            k += 0.0015 if near < 0.03 else 0.05 if near > 0.1 else 0.01
        for i, f in enumerate(fr):
            lat = b[0] + f * (a[0] - b[0])
            lon = b[1] + f * (a[1] - b[1])
            L += [f"observer lat={lat:.6f} lon={lon:.6f} agl=2", "wait 2", f"state name=line_{i:03d}_{f:+.5f}"]
        # Six ring places apart: the neighbours whose other mirror lights the ahead point at the same instant.
        L += [f"observer lat={a[0]:.6f} lon={a[1]:.6f} agl=2", "wait 2"]
        for dk in (-7, -6, -5, 5, 6, 7):
            L += [f"select sat {p['sat'] + dk}", "wait 2", f"state name=nbr_{dk:+d}"]
    open(out, "w", encoding="utf-8", newline="\n").write("\n".join(L) + "\n")
    print(f"{len(L)} commands -> {out}")


if __name__ == "__main__":
    main()
