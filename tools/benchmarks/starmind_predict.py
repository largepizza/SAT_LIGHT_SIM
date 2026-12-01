"""Predicted brightness of Starmind AI1, as filed and brightness-mitigated, from the shipped models.

    python tools/benchmarks/starmind_predict.py [--samples 3000] [--tool build/Release/SatModelTool.exe]

There are no observations of Starmind: this writes prediction "benchmarks" (no published values) into a scratch
folder, runs SatModelTool --run-benchmark on each (the same evalSatPhotometry the app uses), and prints one table.
Shells: the sun-synchronous X-ring at 565 km and 985 km (dawn and dusk planes, nodes +-10 deg, sampling.shell.ltan_h)
and the 30 deg shell at 559 km. Sites: Rubin (Cerro Pachon), Kitt Peak, 50 N and 60 N, equally weighted, through 2036,
the Sun 6 deg or more below the horizon, the satellite >= 20 deg up and fully sunlit.
Reported: mean m1000 (reduced to 1000 km), median apparent magnitude, and the share brighter than 5, 6 and 7.
Reference: Rubin's prediction (Jangid et al. 2026, arXiv:2610.31772) ~6 AB mag diffuse, 2-4 in array glints;
Starlink V2 Mini mitigated 7.87 at 1000 km (Mallama et al. 2023), the NSF agreement's target 7.
"""
import argparse
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GM, RE, J2 = 3.986004418e14, 6371000.0, 1.08263e-3
SSO_RATE = 2.0 * math.pi / (365.25 * 86400.0)


def sso_incl(alt_km):  # SatelliteSim.cpp computeSSOInclination
    a = RE + alt_km * 1000.0
    n = math.sqrt(GM / a**3)
    return math.degrees(math.acos(-SSO_RATE / (1.5 * n * J2 * (RE / a) ** 2)))


SITES = [
    {"name": "Rubin (Cerro Pachon)", "lat_deg": -30.24, "lon_deg": -70.74, "instrument": "camera"},
    {"name": "Kitt Peak", "lat_deg": 31.96, "lon_deg": -111.60, "instrument": "camera"},
    {"name": "50 N", "lat_deg": 50.0, "lon_deg": 10.0, "instrument": "camera"},
    {"name": "60 N", "lat_deg": 60.2, "lon_deg": 25.0, "instrument": "camera"},
]
CASES = [
    ("SSO 565 km", {"alt_km": 565.0, "incl_deg": round(sso_incl(565.0), 3), "ltan_h": [6.0, 18.0],
                    "ltan_spread_deg": 10.0}, "sso", SITES),
    ("SSO 985 km", {"alt_km": 985.0, "incl_deg": round(sso_incl(985.0), 3), "ltan_h": [6.0, 18.0],
                    "ltan_spread_deg": 10.0}, "sso", SITES),
    # The 30 deg shells never reach 20 deg of elevation from 50 N or 60 N: the low-latitude sites only.
    ("30 deg 559 km", {"alt_km": 559.0, "incl_deg": 29.0}, "30", SITES[:2]),
]
MODELS = {"as filed": {"sso": "spacex_ai_sat", "30": "spacex_ai_sat"},
          "mitigated": {"sso": "spacex_ai_sat_mitigated_sso", "30": "spacex_ai_sat_mitigated_30"}}


def bench(case, shell, model, sites):
    return {
        "format": "sat-light-sim-benchmark/1",
        "id": "predict_starmind",
        "title": "PREDICTION (no observations): Starmind %s, %s" % (case, model),
        "kind": "distribution",
        "citation": {"authors": "prediction", "year": 2026, "title": "tools/benchmarks/starmind_predict.py", "url": "https://arxiv.org/abs/2610.31772"},
        "satellite": {"name": "Starmind AI1", "model": model},
        "magnitudes": {"band": "V", "atmosphere": "above", "reduction": "1000 km"},
        "published": {},
        "sampling": {
            "shell": shell,
            "period": {"start": "2036-01-01", "end": "2036-12-31"},
            "sites": sites,
            "constraints": {"sun_altitude_deg": [-90.0, -6.0], "min_elevation_deg": 20.0},
        },
        "columns": [],
        "observations": [],
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--samples", type=int, default=3000)
    ap.add_argument("--only", default="", help="run only the cases whose name contains this")
    ap.add_argument("--tool", default=str(ROOT / "build" / "Release" / "SatModelTool.exe"))
    a = ap.parse_args()
    out = Path(tempfile.mkdtemp(prefix="starmind_predict_"))
    rows = []
    for case, shell, orbit, sites in CASES:
        if a.only and a.only not in case:
            continue
        for label, by in MODELS.items():
            model = by[orbit]
            bf = out / ("%s_%s.json" % (case.replace(" ", "_"), label.replace(" ", "_")))
            bf.write_text(json.dumps(bench(case, shell, model, sites), indent=2), encoding="utf-8")
            rd = out / bf.stem
            p = subprocess.run([a.tool, "--run-benchmark", str(bf), "--samples", str(a.samples), "--report-dir", str(rd), "--models-dir", str(ROOT / "data" / "satellite_models")],
                               cwd=ROOT, capture_output=True, text=True)
            reps = sorted(rd.glob("*.json")) if rd.exists() else []
            if not reps:
                print(p.stdout[-2000:], p.stderr[-2000:])
                sys.exit("no report for %s / %s" % (case, label))
            r = json.loads(reps[-1].read_text(encoding="utf-8"))
            cols = r["samples"]["columns"]
            im, i1, ip = cols.index("mag"), cols.index("m1000"), cols.index("phase_deg")
            mags = sorted(x[im] for x in r["samples"]["rows"])
            m1 = [x[i1] for x in r["samples"]["rows"]]
            n = len(mags)
            # Front-lit sightings (phase < 90 deg): where a Sun-facing array shows its lit cell face.
            front = sorted(x[im] for x in r["samples"]["rows"] if x[ip] < 90.0)
            rows.append((case, label, n, sum(m1) / n, mags[n // 2], *(sum(m < lim for m in mags) / n for lim in (5, 6, 7)),
                         len(front) / n, front[len(front) // 2] if front else float("nan")))
    print("%-14s %-10s %6s %8s %10s %7s %7s %7s %9s %10s" % ("shell", "model", "n", "m1000", "median V", "<5", "<6", "<7",
                                                           "phase<90", "its median"))
    for c, l, n, mm, med, f5, f6, f7, ff, fm in rows:
        print("%-14s %-10s %6d %8.2f %10.2f %6.0f%% %6.0f%% %6.0f%% %8.0f%% %10.2f" % (c, l, n, mm, med, 100 * f5, 100 * f6,
                                                                                 100 * f7, 100 * ff, fm))
    print("(reports in %s)" % out)


if __name__ == "__main__":
    main()
