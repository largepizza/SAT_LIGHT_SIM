#!/usr/bin/env python3
"""Range safety and launch / catch scheduling of the simulated launches (docs/subsystems/launches.md "Range safety").

  1. dump a schedule in the app:   python tools/harness/run.py -c "time set 2040-11-25T00:00:00Z; time pause; launch range hours=1008 file=before"
  2. measure it:                   python tools/range_safety.py report <dump.json> [--vehicle starship] [--days 42]
     compare / draw the tracks:    python tools/range_safety.py map before.json after.json -o map.png
     the risk of a launch direction, from the app's own ascent: see `report --by-site`.

What is measured. Ascent: the instantaneous impact point (vacuum) every 10 s, resampled to 1 s: how long it is over land and
over populated land, and an expected-casualty PROXY: failure probability per second x casualty area x people per km2 under
it. Return: the same along the ship's own ground track from 100 km to the catch. People: GeoNames places (data/cities.tsv)
spread over a disc that grows with their size, on a uniform rural base; land: assets/textures/earth_water_sdf.r8.
The proxy's constants are assumptions (kPFail, kAreaKm2): it ranks corridors; it is not a licence calculation. The real
limit it is set beside is 1e-4 expected casualties a launch (14 CFR 450.101).
Needs numpy and Pillow (tools/harness/.venv has both).
"""
import argparse, collections, json, math, os, sys
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RES = 0.05                       # deg per cell of the people grid
RURAL = 5.0                      # people / km2 on any land (assumption)
POP_MIN = 50.0                   # "populated": at least this many people / km2
P_FAIL = 1e-3                    # an ascent's upper-stage burn, or an entry, fails this often (assumption for 2040)
AREA_KM2 = 0.005                 # casualty area of a ship's debris (assumption: 5000 m2)
PAD_KM = 8.0                     # around the pads: the controlled area
SITE_GROUPS = [("Gulf coast", ("louisiana", "gulf_p")), ("Starbase", ("starbase", "gulf_s")),
               ("Cape", ("ksc", "ccsfs", "cape")), ("Vandenberg", ("vandenberg", "pacific"))]


def group_of(site):
    for g, pre in SITE_GROUPS:
        if site.startswith(pre):
            return g
    return site


class World:
    def __init__(self):
        cache = os.path.join(ROOT, ".plans", "range_people.npy")
        raw = np.fromfile(os.path.join(ROOT, "assets", "textures", "earth_water_sdf.r8"), np.uint8)
        self.sdf = raw[-4096 * 8192:].reshape(4096, 8192)
        if os.path.exists(cache):
            self.people = np.load(cache)
            return
        h, w = int(180 / RES), int(360 / RES)
        g = np.zeros((h, w), np.float32)
        for line in open(os.path.join(ROOT, "data", "cities.tsv"), encoding="utf-8"):
            f = line.rstrip("\n").split("\t")
            if line[0] in "#" or f[0] in ("C", "A") or len(f) < 5:
                continue
            la, lo, pop = float(f[2]), float(f[3]), float(f[4])
            r = max(4.0, 4.0 * (pop / 5e4) ** 0.4)          # km
            n = int(math.ceil(2.5 * r / 111.0 / RES))
            m = int(math.ceil(n / max(0.1, math.cos(math.radians(la)))))
            i0, j0 = int((90 - la) / RES), int((lo + 180) / RES)
            ii = np.arange(max(0, i0 - n), min(h, i0 + n + 1))
            jj = np.arange(j0 - m, j0 + m + 1)
            dy = (90 - (ii + 0.5) * RES - la) * 111.2
            dx = ((jj + 0.5) * RES - 180 - lo) * 111.2 * math.cos(math.radians(la))
            k = np.exp(-(dy[:, None] ** 2 + dx[None, :] ** 2) / (r * r)) / (math.pi * r * r)
            g[np.ix_(ii, jj % w)] += (pop * k).astype(np.float32)
        self.people = g
        os.makedirs(os.path.dirname(cache), exist_ok=True)
        np.save(cache, g)

    def land(self, la, lo):
        i = np.clip(((90 - la) / 180 * 4096).astype(int), 0, 4095)
        j = ((lo + 180) / 360 * 8192).astype(int) % 8192
        return LAND_SIGN * (self.sdf[i, j].astype(int) - 127.5) > 0

    def density(self, la, lo):
        i = np.clip(((90 - la) / RES).astype(int), 0, self.people.shape[0] - 1)
        j = ((lo + 180) / RES).astype(int) % self.people.shape[1]
        return np.where(self.land(la, lo), RURAL, 0.0) + self.people[i, j]


LAND_SIGN = -1


def km(la1, lo1, la2, lo2):
    a, b = np.radians(la1), np.radians(la2)
    c = np.sin(a) * np.sin(b) + np.cos(a) * np.cos(b) * np.cos(np.radians(lo1 - lo2))
    return 6371.0 * np.arccos(np.clip(c, -1, 1))


def resample(t, la, lo, dt=1.0):
    t, la, lo = np.asarray(t, float), np.asarray(la, float), np.asarray(lo, float)
    if len(t) < 2:
        return t, la, lo
    lo = np.degrees(np.unwrap(np.radians(lo)))
    q = np.arange(t[0], t[-1], dt)
    return q, np.interp(q, t, la), (np.interp(q, t, lo) + 180) % 360 - 180


def exposure(w, t, la, lo, pad, t_total):
    """seconds over land, seconds over populated land, the expected-casualty proxy, peak density"""
    q, la, lo = resample(t, la, lo)
    if not len(q):
        return 0.0, 0.0, 0.0, 0.0
    d = w.density(la, lo) * (km(la, lo, pad[0], pad[1]) > PAD_KM)
    return float((d > 0).sum()), float((d >= POP_MIN).sum()), float(d.sum() * AREA_KM2 * P_FAIL / t_total), float(d.max())


def analyse(w, rows):
    for r in rows:
        a = [x for x in r.get("ascent", []) if len(x) >= 6]
        if a:
            pad = (r["ascent"][0][1], r["ascent"][0][2])
            r["asc"] = exposure(w, [x[0] for x in a], [x[4] for x in a], [x[5] for x in a], pad, r["ascent"][-1][0])
        s = r.get("ship_return")
        if s and len(s) > 1:
            r["ret"] = exposure(w, [x[0] for x in s], [x[1] for x in s], [x[2] for x in s], (s[-1][1], s[-1][2]), s[-1][0])


def worst(ts, win):
    ts, best, at, b = sorted(ts), 0, 0, 0
    for a in range(len(ts)):
        while b < len(ts) and ts[b] - ts[a] < win:
            b += 1
        if b - a > best:
            best, at = b - a, ts[a]
    return best, at


def pct(v, p):
    return float(np.percentile(v, p)) if len(v) else float("nan")


def utc(t):
    import datetime
    return (datetime.datetime(2000, 1, 1, 12) + datetime.timedelta(seconds=t)).strftime("%Y-%m-%d %H:%M")


def report(w, path, vehicle, by_site):
    rows = json.load(open(path))
    rows = rows.get("launches", rows) if isinstance(rows, dict) else rows
    rows = [r for r in rows if not vehicle or r["vehicle"] == vehicle]
    rows.sort(key=lambda r: r["t"])
    analyse(w, rows)
    days = (rows[-1]["t"] - rows[0]["t"]) / 86400
    out = {"launches": len(rows), "days": round(days, 1), "per_day": round(len(rows) / days, 1)}
    for k, lab in (("asc", "ascent"), ("ret", "return")):
        v = np.array([r[k] for r in rows if k in r])
        if len(v):
            out[lab] = {"n": len(v), "over_land_pct": round(100 * float((v[:, 0] > 0).mean()), 1),
                        "over_populated_pct": round(100 * float((v[:, 1] > 0).mean()), 1),
                        "populated_s_mean": round(float(v[:, 1].mean()), 2), "land_s_mean": round(float(v[:, 0].mean()), 2),
                        "ec_mean": float("%.3g" % v[:, 2].mean()), "ec_p95": float("%.3g" % pct(v[:, 2], 95)),
                        "ec_max": float("%.3g" % v[:, 2].max()), "ec_over_1e-4_pct": round(100 * float((v[:, 2] > 1e-4).mean()), 1)}
    lift = [r["t"] for r in rows]
    n60, at = worst(lift, 3600)
    out["worst_60min_all"] = [n60, utc(at)]
    g = collections.defaultdict(list)
    pads = collections.defaultdict(list)
    for r in rows:
        g[group_of(r["site"])].append(r["t"])
        pads[r["site"]].append(r["t"])
    out["worst_60min_range"] = {k: worst(v, 3600)[0] for k, v in g.items()}
    out["gap_min_range"] = {k: {"n": len(v), "median": round(pct(np.diff(v) / 60, 50), 1), "p10": round(pct(np.diff(v) / 60, 10), 1),
                                "p90": round(pct(np.diff(v) / 60, 90), 1), "min": round(float(np.diff(v).min() / 60), 2)}
                            for k, v in g.items() if len(v) > 1}
    allg = np.diff(lift) / 60
    out["gap_min_all"] = {"median": round(pct(allg, 50), 1), "p10": round(pct(allg, 10), 1), "p90": round(pct(allg, 90), 1),
                          "max": round(float(allg.max()), 1), "cv": round(float(allg.std() / allg.mean()), 2)}
    out["gap_min_one_pad_h"] = round(min(float(np.diff(v).min()) for v in pads.values() if len(v) > 1) / 3600, 2)
    out["launches_per_day"] = [int(x) for x in (np.bincount(((np.array(lift) - lift[0]) // 86400).astype(int))[:-1].min(),
                                                np.bincount(((np.array(lift) - lift[0]) // 86400).astype(int))[:-1].max())]
    hod = np.bincount([int(((t + 43200) % 86400) // 3600) for t in lift], minlength=24)
    out["launches_by_utc_hour"] = hod.tolist()
    # Catches: ships (their own time) and boosters (minutes after lift-off, on their launch tower).
    tower, ship = collections.defaultdict(list), []
    gc = collections.defaultdict(list)
    lo_pad = collections.defaultdict(list)
    for r in rows:
        lo_pad[r["site"]].append(r["t"])
        if r.get("booster_catch_t", -1) > 0:
            tower[r["site"]].append((r["booster_catch_t"], "b"))
        if r.get("ship_pad", "sea") != "sea":
            tower[r["ship_pad"]].append((r["ship_catch_t"], "s"))
            ship.append(r["ship_catch_t"])
            gc[group_of(r["ship_pad"])].append(r["ship_catch_t"])
    out["ships_to_sea"] = sum(1 for r in rows if r.get("ship_pad") == "sea")
    inner = [t for t in ship if lift[0] + 3 * 86400 < t < lift[-1]]
    out["ship_worst_60min_all"] = [worst(inner, 3600)[0], utc(worst(inner, 3600)[1])]
    out["ship_worst_60min_range"] = {k: worst(v, 3600)[0] for k, v in gc.items()}
    out["ship_gap_min_range"] = {}
    for k, v in gc.items():
        v = sorted(v)
        if len(v) > 1:
            out["ship_gap_min_range"][k] = {"n": len(v), "median": round(pct(np.diff(v) / 60, 50), 1), "min": round(float(np.diff(v).min() / 60), 2)}
    cl = []
    for v in tower.values():
        v.sort()
        cl += [(b[0] - a[0]) / 60 for a, b in zip(v, v[1:])]
    out["closest_catches_one_tower_min"] = round(min(cl), 1) if cl else None
    # A catch while the pad next door (within 2 km) lifts off: +-5 min.
    pos = {}
    for r in rows:
        if r.get("ascent"):
            pos[r["site"]] = (r["ascent"][0][1], r["ascent"][0][2])
    near = {a: [b for b in pos if b != a and km(*pos[a], *pos[b]) < 2.0] for a in pos}
    nb, nbs = 0, 0
    for p, v in tower.items():
        for t, kind in v:
            hit = any(abs(t - x) < 300 for q in near.get(p, []) for x in lo_pad[q])
            nb += hit
            nbs += hit and kind == "s"
    out["catch_within_5min_of_neighbour_liftoff"] = {"all": nb, "ships": nbs}
    shut = [r["upper_dv_mps"] for r in rows if "upper_dv_mps" in r]
    out["upper_dv_mps"] = {"mean": round(float(np.mean(shut))), "max": round(float(np.max(shut)))}
    out["upper_amax"] = round(max(r["upper_amax"] for r in rows), 1)
    if by_site:
        b = collections.defaultdict(list)
        for r in rows:
            b[(group_of(r["site"]), r["constellation"].split(" (")[0][:26], int(round(r["incl_deg"] / 10) * 10), "S" if 90 < r["azimuth_deg"] < 270 else "N")].append(r)
        out["by_site"] = {" | ".join(map(str, k)): {"n": len(v), "az": [round(min(r["azimuth_deg"] for r in v)), round(max(r["azimuth_deg"] for r in v))],
                                                     "asc_pop_s": round(float(np.mean([r["asc"][1] for r in v if "asc" in r])), 1),
                                                     "asc_ec": float("%.2g" % np.mean([r["asc"][2] for r in v if "asc" in r]))} for k, v in sorted(b.items())}
        b = collections.defaultdict(list)
        for r in rows:
            if "ret" in r:
                b[(group_of(r["ship_pad"]), int(round(r["incl_deg"] / 10) * 10))].append(r["ret"])
        out["by_tower"] = {" | ".join(map(str, k)): {"n": len(v), "pop_s": round(float(np.mean([x[1] for x in v])), 1),
                                                      "ec": float("%.2g" % np.mean([x[2] for x in v]))} for k, v in sorted(b.items())}
    return rows, out


def draw(w, sets, out, box=(-135, -5, -60, 52), scale=14):
    from PIL import Image, ImageDraw
    lo0, la0, lo1, la1 = box
    W, H = int((lo1 - lo0) * scale), int((la1 - la0) * scale)
    lo, la = np.meshgrid(lo0 + (np.arange(W) + 0.5) / scale, la1 - (np.arange(H) + 0.5) / scale)
    land = w.land(la, lo)
    d = w.density(la, lo)
    base = np.zeros((H, W, 3), np.uint8)
    base[...] = (10, 14, 24)
    base[land] = (34, 40, 52)
    k = np.clip(np.log10(np.maximum(d, 1) / POP_MIN) / 2.0, 0, 1)[..., None] * land[..., None]
    base = (base * (1 - k) + np.array([230, 190, 90]) * k).astype(np.uint8)
    panels = []
    for name, rows in sets:
        im = Image.fromarray(base).convert("RGBA")
        lay = Image.new("RGBA", im.size)
        dr = ImageDraw.Draw(lay)

        def line(pts, col):
            p = [((x - lo0) * scale, (la1 - y) * scale) for y, x in pts]
            for a, b in zip(p, p[1:]):
                if abs(a[0] - b[0]) < W / 2:
                    dr.line([a, b], fill=col, width=1)
        for r in rows:
            if "ship_return" in r:
                line([(x[1], x[2]) for x in r["ship_return"]], (90, 220, 150, 60))
        for r in rows:
            line([(x[1], x[2]) for x in r.get("ascent", [])], (90, 170, 255, 60))
        for r in rows:
            line([(x[4], x[5]) for x in r.get("ascent", []) if len(x) >= 6], (255, 110, 90, 70))
        im = Image.alpha_composite(im, lay).convert("RGB")
        ImageDraw.Draw(im).text((12, 10), "%s: %d launches. Blue: ascent. Red: impact point. Green: ship's return below 100 km" % (name, len(rows)), fill=(235, 235, 235))
        panels.append(np.asarray(im))
    from PIL import Image as I
    I.fromarray(np.concatenate(panels, 1 if len(panels) < 3 else 0)).save(out)
    print(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["report", "map"])
    ap.add_argument("files", nargs="+")
    ap.add_argument("--vehicle", default="starship")
    ap.add_argument("--by-site", action="store_true")
    ap.add_argument("--max", type=int, default=600, help="map: at most this many launches a panel")
    ap.add_argument("-o", default="range_map.png")
    a = ap.parse_args()
    w = World()
    if a.cmd == "report":
        for f in a.files:
            print(json.dumps({os.path.basename(f): report(w, f, a.vehicle, a.by_site)[1]}, indent=1))
    else:
        sets = []
        for f in a.files:
            rows = [r for r in json.load(open(f)) if not a.vehicle or r["vehicle"] == a.vehicle]
            sets.append((os.path.splitext(os.path.basename(f))[0], rows[:: max(1, len(rows) // a.max)]))
        draw(w, sets, a.o)


if __name__ == "__main__":
    main()
