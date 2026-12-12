"""Per-observation replay of a benchmark file whose rows carry the observing geometry.

    python tools/benchmarks/v3_replay.py [--benchmark data/benchmarks/mallama2026_starlink_v3.json]
                                         [--model data/satellite_models/starlink_v3.json]
                                         [--tool build/Release/SatModelTool.exe] [--no-occlusion]
                                         [--out replay.json] [--csv replay.csv]

Mallama et al. 2026 (arXiv:2612.15623) list, for each of 118 Starlink V3 magnitudes, the UTC, the satellite's
elevation / azimuth and height, and the Sun's elevation / azimuth. That fixes the geometry of every observation, so
the model is evaluated AT each one (SatModelTool --pass) instead of over a simulated campaign (--run-benchmark):

  * the observer is the benchmark file's site (WGS84, sea level);
  * the satellite is placed along the line of sight at its printed height above the ellipsoid;
  * its velocity is the circular orbit of the shell's inclination through that point, northbound or southbound,
    whichever matches the motion to the nearest row of the same satellite and observer (within 10 minutes).

The frame is the simulator's: Earth rotation angle and the low-accuracy Sun of SatPhotometry.cpp, seconds since
J2000. The printed magnitudes are differential against nearby stars (extinction cancels), so they are compared with
the model's magnitude above the atmosphere at the observation's range.

Importable: rows = load(benchmark); geometry(rows, incl_deg); evaluate(rows, model, tool); summary(rows).
"""
import argparse
import datetime as dt
import json
import math
import statistics as st
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PI = math.pi
DEG = PI / 180.0
GMST0 = 280.46061837 * DEG
OMEGA = 7.29211585531e-5
GM = 3.986004418e14
A_WGS, F_WGS = 6378137.0, 1.0 / 298.257223563
E2 = F_WGS * (2.0 - F_WGS)
J2000 = dt.datetime(2000, 1, 1, 12, 0, 0)


def era(t):
    days = math.floor(t / 86400.0)
    sec = t - days * 86400.0
    turns = math.fmod(days * (0.98564736629 / 360.0), 1.0)
    return math.fmod(GMST0 + turns * 2 * PI + OMEGA * sec, 2 * PI)


def sun_eci(t):
    d = t / 86400.0
    L = math.fmod(280.46 + 0.9856474 * d, 360.0)
    g = math.fmod(357.528 + 0.9856003 * d, 360.0) * DEG
    lam = (L + 1.915 * math.sin(g) + 0.020 * math.sin(2 * g)) * DEG
    eps = (23.439 - 0.0000004 * d) * DEG
    return (math.cos(lam), math.sin(lam) * math.cos(eps), math.sin(lam) * math.sin(eps))


def rotz(v, a):
    c, s = math.cos(a), math.sin(a)
    return (c * v[0] - s * v[1], s * v[0] + c * v[1], v[2])


def geodetic_ecef(lat, lon, h):
    sl, cl = math.sin(lat), math.cos(lat)
    n = A_WGS / math.sqrt(1 - E2 * sl * sl)
    return ((n + h) * cl * math.cos(lon), (n + h) * cl * math.sin(lon), (n * (1 - E2) + h) * sl)


def height_of(p):
    rho = math.hypot(p[0], p[1])
    lat = math.atan2(p[2], rho * (1 - E2))
    h = 0.0
    for _ in range(5):
        sl = math.sin(lat)
        n = A_WGS / math.sqrt(1 - E2 * sl * sl)
        h = rho / math.cos(lat) - n
        lat = math.atan2(p[2], rho * (1 - E2 * n / (n + h)))
    return h


def enu_basis(lat, lon):
    sl, cl, so, co = math.sin(lat), math.cos(lat), math.sin(lon), math.cos(lon)
    return (-so, co, 0.0), (-sl * co, -sl * so, cl), (cl * co, cl * so, sl)


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def add(a, b, k=1.0):
    return (a[0] + k * b[0], a[1] + k * b[1], a[2] + k * b[2])


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def norm(a):
    n = math.sqrt(dot(a, a))
    return (a[0] / n, a[1] / n, a[2] / n)


def elaz_dir(lat, lon, el, az):
    e, n, u = enu_basis(lat, lon)
    ce = math.cos(el)
    x, y, z = ce * math.sin(az), ce * math.cos(az), math.sin(el)
    return tuple(e[k] * x + n[k] * y + u[k] * z for k in range(3))


def sun_elaz(lat_deg, lon_deg, t):
    """The Sun's elevation and azimuth (degrees) at a site: the check on a row's printed Sol_El / Sol_Az."""
    s = rotz(sun_eci(t), -era(t))
    e, n, u = enu_basis(lat_deg * DEG, lon_deg * DEG)
    return math.asin(dot(s, u)) / DEG, math.atan2(dot(s, e), dot(s, n)) / DEG % 360.0


def sat_ecef(lat, lon, el, az, h_m):
    o = geodetic_ecef(lat, lon, 0.0)
    d = elaz_dir(lat, lon, el, az)
    lo, hi = 0.0, 6.0e6
    for _ in range(60):
        mid = 0.5 * (lo + hi)
        if height_of(add(o, d, mid)) < h_m:
            lo = mid
        else:
            hi = mid
    return o, add(o, d, 0.5 * (lo + hi)), 0.5 * (lo + hi)


def velocity_options(pos_eci, incl):
    """The two circular-orbit velocities at inclination incl through pos_eci (northbound, southbound)."""
    r = math.sqrt(dot(pos_eci, pos_eci))
    u = norm(pos_eci)
    sb = min(1.0, math.cos(incl) / math.cos(math.asin(u[2])))  # sine of the inertial heading
    east = norm(cross((0, 0, 1), u))
    north = cross(u, east)
    v = math.sqrt(GM / r)
    cb = math.sqrt(max(0.0, 1 - sb * sb))
    ve = tuple(v * sb * x for x in east)
    return [add(ve, north, v * cb), add(ve, north, -v * cb)]


def t_j2000(utc):
    return (dt.datetime.strptime(utc, "%Y-%m-%dT%H:%M:%SZ") - J2000).total_seconds()


def load(path):
    """Rows of a benchmark file as dicts, each with its site's latitude and longitude."""
    b = json.loads(Path(path).read_text(encoding="utf-8"))
    cols = b["columns"]
    need = {"sat", "source", "utc", "sat_el_deg", "sat_az_deg", "mag", "height_km"}
    if not need <= set(cols):
        sys.exit("%s: the rows carry no observing geometry (need the columns %s)" % (path, sorted(need)))
    sites = {s["name"]: s for s in b["sampling"]["sites"]}
    rows = []
    for o in b["observations"]:
        r = dict(zip(cols, o))
        s = sites[r["source"]]
        r["lat_deg"], r["lon_deg"], r["t"] = s["lat_deg"], s["lon_deg"], t_j2000(r["utc"])
        rows.append(r)
    return rows, b


def geometry(rows, incl_deg):
    """Adds obs_eci / pos_eci / vel_eci (m, m/s), range_km, phase_deg and m1000_obs to every row."""
    for r in rows:
        o, p, rng = sat_ecef(r["lat_deg"] * DEG, r["lon_deg"] * DEG, r["sat_el_deg"] * DEG, r["sat_az_deg"] * DEG,
                             r["height_km"] * 1000.0)
        th = era(r["t"])
        r["obs_eci"], r["pos_eci"], r["range_km"] = rotz(o, th), rotz(p, th), rng / 1000.0
        to_obs = norm(add(r["obs_eci"], r["pos_eci"], -1.0))
        r["phase_deg"] = math.acos(max(-1.0, min(1.0, dot(to_obs, sun_eci(r["t"]))))) / DEG
        r["m1000_obs"] = r["mag"] - 5 * math.log10(r["range_km"] / 1000.0)
    for r in rows:
        mates = [q for q in rows if q is not r and q["sat"] == r["sat"] and q["source"] == r["source"]
                 and abs(q["t"] - r["t"]) < 600]
        opts = velocity_options(r["pos_eci"], incl_deg * DEG)
        if mates:
            q = min(mates, key=lambda m: abs(m["t"] - r["t"]))
            fd = tuple((q["pos_eci"][k] - r["pos_eci"][k]) / (q["t"] - r["t"]) for k in range(3))
            r["vel_eci"] = max(opts, key=lambda v: dot(norm(v), norm(fd)))
            r["vel_cos"] = dot(norm(r["vel_eci"]), norm(fd))
        else:
            r["vel_eci"], r["vel_cos"] = opts[0], None
    return rows


def evaluate(rows, model, tool, occlusion=True, keep=None):
    """Runs SatModelTool --pass on the rows' geometry; adds model_mag (above the atmosphere), model_m1000, lit,
    dominant, i_sun, i_earth. `keep` (a dict) receives the tool's raw samples under 'samples'."""
    spec = {"model": str(model), "occlusion": occlusion,
            "samples": [{"t_j2000": r["t"], "pos_eci_m": list(r["pos_eci"]), "vel_eci_mps": list(r["vel_eci"]),
                         "obs_eci_m": list(r["obs_eci"])} for r in rows]}
    with tempfile.TemporaryDirectory() as d:
        sp, po = Path(d) / "spec.json", Path(d) / "pass.json"
        sp.write_text(json.dumps(spec), encoding="utf-8")
        p = subprocess.run([str(tool), "--pass", str(sp), "--pass-out", str(po)], capture_output=True, text=True)
        if not po.exists():
            sys.exit("SatModelTool --pass wrote nothing:\n" + p.stdout[-3000:] + p.stderr[-2000:])
        res = json.loads(po.read_text(encoding="utf-8"))
    for r, s in zip(rows, res["samples"]):
        r["model_mag"], r["model_m1000"], r["lit"] = s["mag"], s["m1000"], s["lit"]
        r["dominant"], r["i_sun"], r["i_earth"] = s["dominant_lobe"], s["intensity_sun"], s["intensity_earth"]
    if keep is not None:
        keep["samples"] = res["samples"]
    return rows


def mean_sd(xs):
    return st.mean(xs), (st.stdev(xs) if len(xs) > 1 else 0.0)


def summary(rows):
    """Residual statistics, model - observed (positive = the model is fainter)."""
    ok = [r for r in rows if r.get("model_mag") is not None]
    res = [r["model_mag"] - r["mag"] for r in ok]
    out = {"n": len(ok), "mean_residual": st.mean(res), "median_residual": st.median(res),
           "rms": math.sqrt(st.mean(x * x for x in res)), "sd_residual": st.stdev(res),
           "model_mean_m1000": st.mean(r["model_m1000"] for r in ok),
           "observed_mean_m1000": st.mean(r["m1000_obs"] for r in ok),
           "model_mean_above_30": st.mean(r["model_mag"] for r in ok if r["sat_el_deg"] > 30.0),
           "observed_mean_above_30": st.mean(r["mag"] for r in ok if r["sat_el_deg"] > 30.0)}
    out["by_source"] = {}
    for name in sorted({r["source"] for r in ok}):
        rr = [r["model_mag"] - r["mag"] for r in ok if r["source"] == name]
        out["by_source"][name] = {"n": len(rr), "mean_residual": st.mean(rr),
                                  "rms": math.sqrt(st.mean(x * x for x in rr))}
    out["phase_bins"] = []
    for lo in range(0, 180, 20):
        b = [r for r in ok if lo <= r["phase_deg"] < lo + 20]
        if b:
            out["phase_bins"].append({"phase_lo": lo, "n": len(b), "observed_m1000": st.mean(r["m1000_obs"] for r in b),
                                      "model_m1000": st.mean(r["model_m1000"] for r in b)})
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--benchmark", default=str(ROOT / "data/benchmarks/mallama2026_starlink_v3.json"))
    ap.add_argument("--model", default=None, help="a model file (default: the benchmark's satellite.model)")
    ap.add_argument("--tool", default=str(ROOT / "build/Release/SatModelTool.exe"))
    ap.add_argument("--no-occlusion", action="store_true")
    ap.add_argument("--out", default=None, help="write the rows and the summary as JSON")
    ap.add_argument("--csv", default=None, help="write one line per observation")
    a = ap.parse_args()
    rows, b = load(a.benchmark)
    model = a.model or str(ROOT / "data/satellite_models" / (b["satellite"]["model"] + ".json"))
    geometry(rows, b["sampling"]["shell"]["incl_deg"])
    evaluate(rows, Path(model).resolve(), a.tool, occlusion=not a.no_occlusion)
    s = summary(rows)
    print("%s vs %s: %d observations" % (Path(model).name, b["id"], s["n"]))
    print("  mean 1000-km magnitude   observed %.2f   model %.2f" % (s["observed_mean_m1000"], s["model_mean_m1000"]))
    print("  mean above 30 deg        observed %.2f   model %.2f" % (s["observed_mean_above_30"],
                                                                     s["model_mean_above_30"]))
    print("  residual (model - observed): mean %+.2f  median %+.2f  rms %.2f  sd %.2f" % (
        s["mean_residual"], s["median_residual"], s["rms"], s["sd_residual"]))
    for name, v in s["by_source"].items():
        print("    %-12s n=%-3d mean %+.2f  rms %.2f" % (name, v["n"], v["mean_residual"], v["rms"]))
    print("  phase bin   n   observed  model   (1000-km magnitudes)")
    for pb in s["phase_bins"]:
        print("  %3d-%-3d   %3d   %6.2f   %6.2f" % (pb["phase_lo"], pb["phase_lo"] + 20, pb["n"],
                                                   pb["observed_m1000"], pb["model_m1000"]))
    keys = ["source", "sat", "utc", "sat_el_deg", "sat_az_deg", "height_km", "range_km", "phase_deg", "mag",
            "m1000_obs", "model_mag", "model_m1000", "lit", "dominant", "i_sun", "i_earth"]
    if a.out:
        Path(a.out).write_text(json.dumps({"benchmark": b["id"], "model": str(model), "summary": s,
                                           "rows": [{k: r[k] for k in keys} for r in rows]}, indent=1),
                               encoding="utf-8")
    if a.csv:
        with open(a.csv, "w", encoding="utf-8", newline="\n") as f:
            f.write(",".join(keys) + "\n")
            for r in rows:
                f.write(",".join(("%.4f" % r[k]) if isinstance(r[k], float) else str(r[k]) for k in keys) + "\n")


if __name__ == "__main__":
    main()
