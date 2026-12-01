#!/usr/bin/env python3
"""Turns the probe run (make_probe.py) into the JSON files the scenes and the recording script read.

    python read_probe.py <probe run dir> <data dir>

Writes:
  off_terminator.json  [{day, utc, dusk_deg, dawn_deg}]        both bands' angle off the terminator through 2036
  line_profile.json    [{f, lat, lon, mag, lobes}]             the two-lobe satellite seen along its ground line
                                                               (f = 0 at the behind mirror's point, 1 at the ahead one)
  neighbours.json      {"-6": mag, ...}                        ring neighbours seen from the ahead point
  ring_spots.json      {date: {ring: {sat, lat, lon, sun_el_deg, sat_el...}}}   a ground point under a dark sky
                                                               where each mirror ring's reflection lands

Geometry is done in the probe observer's East / North / Up frame: a satellite from its azimuth, elevation and range,
the Sun from its azimuth and elevation, the Earth's centre straight down.
"""
import json
import math
import os
import sys

RE = 6371000.0
RING_N = 720
T35 = math.radians(35.0)
NORMALS = {  # mirror normals in the body frame: +Z nadir, +X the Sun's part across nadir, +Y = Z x X
    0: [(math.sin(T35), 0.0, math.cos(T35))],
    1: ["down"],
    2: [(0.5781, 0.2112, 0.7882), (0.5781, -0.2112, 0.7882)],
}
RING_NAMES = ["flat_mirror", "mirror_45", "two_lobe"]


def dir_enu(az_deg, el_deg):
    az, el = math.radians(az_deg), math.radians(el_deg)
    return (math.sin(az) * math.cos(el), math.cos(az) * math.cos(el), math.sin(el))


def add(a, b, k=1.0): return tuple(a[i] + k * b[i] for i in range(3))
def dot(a, b): return sum(a[i] * b[i] for i in range(3))
def mul(a, k): return tuple(c * k for c in a)
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a): return mul(a, 1.0 / math.sqrt(dot(a, a)))


def enu_to_latlon(p, lat0, lon0, alt0):
    la, lo = math.radians(lat0), math.radians(lon0)
    e = (-math.sin(lo), math.cos(lo), 0.0)
    n = (-math.sin(la) * math.cos(lo), -math.sin(la) * math.sin(lo), math.cos(la))
    u = (math.cos(la) * math.cos(lo), math.cos(la) * math.sin(lo), math.sin(la))
    ecef = add(add(add(mul(u, RE + alt0), e, p[0]), n, p[1]), u, p[2])
    r = math.sqrt(dot(ecef, ecef))
    return math.degrees(math.asin(ecef[2] / r)), math.degrees(math.atan2(ecef[1], ecef[0]))


def ground_hit(sat, ray, centre):
    oc = add(sat, centre, -1.0)
    b = dot(oc, ray)
    disc = b * b - (dot(oc, oc) - RE * RE)
    if disc < 0:
        return None
    t = -b - math.sqrt(disc)
    return add(sat, ray, t) if t > 0 else None


def reflection_points(sat, s, centre, normals):
    z = norm(add(centre, sat, -1.0))
    x = norm(add(s, z, -dot(s, z)))
    y = cross(z, x)
    out = []
    for nb in normals:
        n = norm(add(s, z)) if nb == "down" else norm(add(add(mul(x, nb[0]), y, nb[1]), z, nb[2]))
        r = norm(add(mul(n, 2.0 * dot(n, s)), s, -1.0))
        out.append(ground_hit(sat, r, centre))
    return out


def state_of(row):
    res = row["result"]
    return res.get("state", res)


def main():
    run, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    rows = [json.loads(l) for l in open(os.path.join(run, "results.jsonl"), encoding="utf-8")]

    # ── the off-terminator angle through the year ──
    series, utc = [], None
    for r in rows:
        if r["cmd"].startswith("time set"):
            utc = r["cmd"].split()[2]
        elif r["cmd"] == "orbits state" and utc:
            cs = {c["name"]: c for c in r["result"]["orbits"]["constellations"]}
            dusk = next(v for k, v in cs.items() if "dusk node" in k)["off_terminator_deg"]
            dawn = next(v for k, v in cs.items() if "dawn node" in k)["off_terminator_deg"]
            series.append({"day": len(series) * 2, "utc": utc, "dusk_deg": dusk, "dawn_deg": dawn})
    json.dump(series, open(os.path.join(out, "off_terminator.json"), "w"), indent=1)
    print(f"off_terminator.json: {len(series)} days; dusk {min(s['dusk_deg'] for s in series):.2f}-"
          f"{max(s['dusk_deg'] for s in series):.2f} deg, dawn {min(s['dawn_deg'] for s in series):.2f}-"
          f"{max(s['dawn_deg'] for s in series):.2f} deg")

    # ── the two-lobe satellite along its ground line, and its ring neighbours ──
    line, nbr = [], {}
    for r in rows:
        if not r["cmd"].startswith("state name="):
            continue
        name = r["cmd"].split("name=")[1]
        st = state_of(r)
        ph = st["selection"]["photometry"]
        if name.startswith("line_"):
            line.append({"f": float(name.split("_")[2]), "lat": st["observer"]["lat_deg"], "lon": st["observer"]["lon_deg"],
                         "mag": ph["mag"], "el_deg": st["selection"]["el_deg"], "lobes": [l["I"] for l in ph["lobes"]]})
        elif name.startswith("nbr_"):
            nbr[name[4:]] = {"mag": ph["mag"], "el_deg": st["selection"]["el_deg"], "az_deg": st["selection"]["az_deg"]}
    if line:
        json.dump(line, open(os.path.join(out, "line_profile.json"), "w"), indent=1)
        best = sorted(line, key=lambda p: p["mag"])[:2]
        print(f"line_profile.json: {len(line)} points; brightest {best[0]['mag']:.2f} at f={best[0]['f']:+.4f}, "
              f"{best[1]['mag']:.2f} at f={best[1]['f']:+.4f}")
        json.dump(nbr, open(os.path.join(out, "neighbours.json"), "w"), indent=1)
        print("neighbours.json:", {k: round(v["mag"], 2) for k, v in nbr.items()})

    # ── each mirror ring's orbit from three of its satellites, and a reflection point under a dark sky ──
    spots = {}
    for r in rows:
        if not r["cmd"].startswith("state name=ring"):
            continue
        name = r["cmd"].split("name=")[1]
        ring, n, date = name.split("_")
        st = state_of(r)
        sel, ob = st["selection"], st["observer"]
        d = spots.setdefault(date, {}).setdefault(int(ring[4:]), {"obs": (ob["lat_deg"], ob["lon_deg"], ob["alt_m"]),
                                                                    "sun": dir_enu(st["sun"]["az_deg"], st["sun"]["el_deg"]),
                                                                    "first": sel["sat"] - int(n[1:]), "p": {}})
        d["p"][int(n[1:])] = mul(dir_enu(sel["az_deg"], sel["el_deg"]), sel["photometry"]["range_m"])
    result = {}
    for date, rings in spots.items():
        for ri, d in rings.items():
            lat0, lon0, alt0 = d["obs"]
            centre = (0.0, 0.0, -(RE + alt0))
            s = d["sun"]
            c0, c90, c180 = (add(d["p"][k], centre, -1.0) for k in (0, 90, 180))
            R = math.sqrt(dot(c0, c0))
            e1 = norm(c0)
            e2 = norm(add(c90, e1, -dot(c90, e1)))
            step = math.radians(360.0 / RING_N)
            # (check: satellite 180 is a quarter turn from satellite 0 along +e2)
            chk = add(mul(e1, R * math.cos(180 * step)), e2, R * math.sin(180 * step))
            err = math.sqrt(dot(add(chk, c180, -1.0), add(chk, c180, -1.0)))
            cands = []
            for k in range(RING_N):
                c = add(mul(e1, R * math.cos(k * step)), e2, R * math.sin(k * step))
                sunlit = not (dot(c, s) < 0.0 and dot(add(c, s, -dot(c, s)), add(c, s, -dot(c, s))) < RE * RE)
                if not sunlit:
                    continue
                sat = add(c, centre)
                for li, hit in enumerate(reflection_points(sat, s, centre, NORMALS[ri])):
                    if hit is None:
                        continue
                    up = norm(add(hit, centre, -1.0))
                    sun_el = math.degrees(math.asin(max(-1.0, min(1.0, dot(up, s)))))
                    lat, lon = enu_to_latlon(hit, lat0, lon0, alt0)
                    cands.append({"sat": d["first"] + k, "lobe": li, "lat": lat, "lon": lon, "sun_el_deg": sun_el})
            # The darkest sky the reflection reaches, short of polar latitudes (the ground is ice and ocean there).
            usable = [c for c in cands if abs(c["lat"]) < 60.0] or cands
            pick = min(usable, key=lambda c: abs(c["sun_el_deg"] + 9.0)) if usable else None
            darkest = min(cands, key=lambda c: c["sun_el_deg"]) if cands else None
            result.setdefault(date, {})[RING_NAMES[ri]] = {"pick": pick, "darkest": darkest, "ring_fit_err_m": err,
                                                         "candidates": len(cands)}
            print(f"{date} {RING_NAMES[ri]:12s} fit err {err:8.0f} m  pick {pick}")
    json.dump(result, open(os.path.join(out, "ring_spots.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
