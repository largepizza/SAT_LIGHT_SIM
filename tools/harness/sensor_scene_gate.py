#!/usr/bin/env python3
"""Photo mode's scene gate (docs/subsystems/photo-mode.md, "The extended scene").

The sensor's scene render (`sensorscene render`, sat_sky.frag -DSKY_SENSOR, linear radiance in u) against the sky
brightness model the faint stars' limit and the phase-1 sensor background use (`stars skymag`,
SatelliteSim::starSkyLum), at the zenith, in four cases:

  dark       a moonless night at a dark site (Mauna Kea, new Moon)
  moon       the same site under a full Moon 82 degrees up
  twilight   a clear ocean site with the Sun 12 degrees down
  city       a moonless night in a city (Phoenix)

The rendered zenith (the mean over a 16-px disc of a 21 x 12 degree frame, Milky Way and zodiacal light off, clouds
off) must be within 0.2 mag/arcsec^2 of the model, except in the twilight case, which is printed as information: the
rendered twilight scatter and the model's twilight ramp disagree by several magnitudes (photo-mode.md, "Open"), and
which of the two moves is not decided. It also prints two low directions (20 degrees up on the Sun's side and
opposite it).

    python tools/harness/sensor_scene_gate.py                  # launch, measure, print; exit 1 on a failure
    python tools/harness/sensor_scene_gate.py --run <run dir>  # measure an existing run again (no launch)
    python tools/harness/sensor_scene_gate.py --also x.satcmd  # the same launch then runs more commands

Standard library only. The launch goes through run.py (the launch gate spaces it).
"""
import argparse
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
LIMIT = 0.2          # mag/arcsec^2
INFO_CASES = {"twilight"}   # printed, not judged: the render and the model's ramp disagree there (see the docstring)
U_MAG = 1.075        # 1 u = E_sun / pi, in mag/arcsec^2 (V)
RENDER = "sensorscene render az=0 alt=90 fw=20 fh=12 mw=0 zod=0 r=16"

CASES = [
    ("dark", "moonless dark site, zenith", ["observer lat=19.82 lon=-155.47 alt=4200", "time set 2026-12-09T10:30:00Z"]),
    ("moon", "full Moon 82 deg up, zenith", ["observer lat=19.82 lon=-155.47 alt=4200", "time set 2026-12-24T10:30:00Z"]),
    ("twilight", "Sun 12 deg down, zenith", ["observer lat=20 lon=-160 agl=10", "time set 2026-12-09T03:00:00Z",
                                             "time sun -12 setting"]),
    ("city", "city (Phoenix), moonless, zenith", ["observer lat=33.45 lon=-112.07 agl=10", "time set 2026-12-09T08:00:00Z"]),
]


def script():
    out = ["ui hide", "set clouds_v2.coverage 0", "time pause"]
    for key, _, setup in CASES:
        out += ["# case " + key] + setup + ["wait settle", "stars skymag az=0 el=90", RENDER]
        if key == "twilight":
            # Information: the low sky on the Sun's side (azimuth ~250 there) and opposite it.
            out += ["sensorscene render az=250 alt=45 fw=110 fh=60 mw=0 zod=0", "sensorscene probe az=250 alt=20 r=6",
                    "stars skymag az=250 el=20", "sensorscene render az=70 alt=45 fw=110 fh=60 mw=0 zod=0",
                    "sensorscene probe az=70 alt=20 r=6", "stars skymag az=70 el=20"]
    return "\n".join(out) + "\n"


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def measure(run):
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]
    rows = []
    # Each case: the `stars skymag az=0 el=90` and the zenith render after it, in script order.
    zen = [r for c, r, ok, _ in res if ok and c.startswith("stars skymag az=0 el=90")]
    ren = [r for c, r, ok, _ in res if ok and c.startswith(RENDER)]
    for i, (key, label, _) in enumerate(CASES):
        row = {"check": label, "case": key, "limit": LIMIT}
        if i >= len(zen) or i >= len(ren) or "centre" not in ren[i]:
            row.update({"pass": False, "note": "no measurement"})
            rows.append(row)
            continue
        c = ren[i]["centre"]
        model, got = zen[i]["sky_mag"], c["mag_arcsec2"]
        row.update({"measured": got, "expected": model, "error": got - model, "lum_u": c["lum_u"],
                    "model_u": 10.0 ** (-0.4 * (model - U_MAG)), "pre_gain": ren[i].get("pre_gain"),
                    "sun_el_deg": ren[i].get("sun_el_deg"), "city_ratio": zen[i].get("city_ratio"),
                    "cloud_transmittance": c.get("cloud_transmittance"), "ms_per_frame": ren[i].get("ms_per_frame"),
                    "non_finite_px": ren[i].get("non_finite_px"), "half_float_ceiling_px": ren[i].get("half_float_ceiling_px")})
        notes = []
        if c.get("cloud_transmittance", 1.0) < 0.999:
            notes.append("cloud in the zenith, transmittance %.3f" % c.get("cloud_transmittance", 0.0))
        if ren[i].get("non_finite_px"):
            notes.append("%d non-finite px" % ren[i]["non_finite_px"])
        row["pass"] = abs(got - model) <= LIMIT and not ren[i].get("non_finite_px")
        if key in INFO_CASES:
            row["info"] = True
            row["pass"] = not ren[i].get("non_finite_px")
        if notes:
            row["note"] = "; ".join(notes)
        rows.append(row)
    # Information rows: the twilight's low sky.
    probes = [(c, r) for c, r, ok, _ in res if ok and c.startswith("sensorscene probe az=")]
    lows = [(c, r) for c, r, ok, _ in res if ok and c.startswith("stars skymag az=") and "el=20" in c]
    for (pc, pr), (lc, lr), name in zip(probes, lows, ["Sun's side, 20 deg up", "opposite the Sun, 20 deg up"]):
        rows.append({"check": "twilight, " + name + " (information)", "case": "twilight_low", "limit": LIMIT, "info": True,
                     "measured": pr["mag_arcsec2"], "expected": lr["sky_mag"], "error": pr["mag_arcsec2"] - lr["sky_mag"],
                     "pass": True})
    return rows, bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_scene_gate"))
    ap.add_argument("--exe")
    ap.add_argument("--window", default="1280x720")
    ap.add_argument("--json", help="also write the rows here")
    ap.add_argument("--also", help="a .satcmd file run after the gate's script in the same launch")
    args = ap.parse_args()
    run = args.run
    if not run:
        run = args.out
        os.makedirs(run, exist_ok=True)
        path = os.path.join(run, "sensor_scene_gate.satcmd")
        with open(path, "w") as f:
            f.write(script())
            if args.also:
                with open(args.also) as extra:
                    f.write("\n# --also " + os.path.basename(args.also) + "\n" + extra.read())
        cmd = [sys.executable, os.path.join(HERE, "run.py"), path, "--out", run, "--timeout", "300", "--quiet",
               "--window", args.window]
        if args.exe:
            cmd += ["--exe", args.exe]
        rc = subprocess.run(cmd, cwd=REPO).returncode
        if rc != 0:
            print("sensor_scene_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, bad = measure(run)
    ok = not bad
    print("%-44s %10s %10s %8s %6s  %s" % ("check (mag/arcsec^2)", "rendered", "model", "error", "limit", ""))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            verdict = "info" if r.get("info") else ("PASS" if r["pass"] else "FAIL")
            print("%-44s %10.3f %10.3f %+8.3f %6.2f  %s%s" % (r["check"], r["measured"], r["expected"], r["error"], r["limit"],
                  verdict, ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-44s FAIL  (%s)" % (r["check"], r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    path = args.json or os.path.join(run, "sensor_scene_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("%s  (%s)" % ("GATE PASS" if ok else "GATE FAIL", path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
