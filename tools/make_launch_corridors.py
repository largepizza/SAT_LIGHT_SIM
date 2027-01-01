#!/usr/bin/env python3
"""Bakes data/launch_corridors.json: the Starship ranges' launch and landing corridors (docs/subsystems/launches.md
"Range safety").

For each range (a group of pads that share their airspace), orbit inclination and pass (N north-bound, S south-bound) and
the pad's distance from the orbit's plane at lift-off (the dogleg's side step), the app's own ascent is flown (the same closed
forms as Launches.cpp upperTrack + SatelliteSimLaunches.cpp rocketPos) and the people under its instantaneous impact point
are counted (tools/range_safety.py: GeoNames places + the land mask); the same for the returning ship's track from 100 km to
the catch. A corridor is one pad azimuth and its expected-casualty proxy against the side step; -1: the steering costs more
than MAX_DV over the cheapest ascent, or more than MAX_G.

  tools/harness/.venv/Scripts/python tools/make_launch_corridors.py        # ~1 min; re-run after moving a site or the ascent

Needs numpy.
"""
import json, multiprocessing as mp, os, sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import range_safety as R

# name: (lat, lon, the pads' azimuth limits). Starbase 40-115: the FAA's Boca Chica PEIS notice (Federal Register 2026-20963).
# Vandenberg 147-201: the Western Range's published orbital limits. The others are assumptions for 2040.
RANGES = {
    "louisiana": (29.573, -92.33, 95, 205), "gulf_platforms": (28.72, -91.9, 80, 210),
    "starbase": (25.995, -97.154, 40, 115), "starbase_south": (25.7, -96.67, 40, 130),
    "cape": (28.57, -80.6, 35, 200), "cape_platforms": (28.34, -80.26, 35, 200),
    "vandenberg": (34.605, -120.62, 147, 201), "pacific_platforms": (34.1, -121.28, 140, 230)}
INCL = [round(26 + 0.5 * k, 1) for k in range(15)] + [53.0, 97.4, 97.7, 98.4, 99.4]
OFF = np.arange(-240, 241, 15)          # km, + = the pad on the plane's left
MAX_DV, MAX_G = 450.0, 36.0             # m/s over the cheapest ascent, m/s^2
SPREAD_KM = 15.0                        # the impact point's and the track's dispersion: the people are smoothed by it

GM, KR, WE = 3.986004418e14, 6371000.0, 7.2921159e-5
T1, T2, H1, X1, HP, DT = 160.0, 500.0, 70e3, 75e3, 350e3, 0.5   # launches.json "starship", Starmind's parking orbit


def track():
    T = T2 - T1
    vz1, vx1, vo = 2 * H1 / T1, 3 * X1 / T1, np.sqrt(GM / (KR + HP))
    t = np.arange(0, T2 + 1e-9, DT)
    s = np.clip((t - T1) / T, 0, 1)
    h = np.where(t < T1, H1 * (t / T1) ** 2,
                 (2 * s**3 - 3 * s**2 + 1) * H1 + (s**3 - 2 * s**2 + s) * vz1 * T + (-2 * s**3 + 3 * s**2) * HP)
    vx = np.where(t < T1, 3 * X1 * (t / T1) ** 2 / T1, vx1 + (vo * KR / (KR + h) - vx1) * s * s * (3 - 2 * s))
    c = np.concatenate([[0], np.cumsum(.5 * (vx[1:] + vx[:-1]) * DT)])
    return t, np.where(t < T1, X1 * (t / T1) ** 3, X1 + c - c[int(T1 / DT)]), h


TT, XX, HH = track()


def unit(la, lo):
    a, o = np.radians(la), np.radians(lo)
    return np.array([np.cos(a) * np.cos(o), np.cos(a) * np.sin(o), np.sin(a)])


def rotz(v, th):
    c, s = np.cos(th), np.sin(th)
    return np.stack([c * v[..., 0] - s * v[..., 1], s * v[..., 0] + c * v[..., 1], v[..., 2]], -1)


def latlon(e):
    n = e / np.linalg.norm(e, axis=-1, keepdims=True)
    return np.degrees(np.arcsin(n[..., 2])), np.degrees(np.arctan2(n[..., 1], n[..., 0]))


def normal(la, lo, incl, off_km, leg):
    """the orbit's normal (ECI with the Earth's angle 0) whose plane lies off_km to the pad's right; None: no such plane"""
    i, a = np.radians(incl), np.radians(la)
    q = (np.sin(off_km / 6371.0) - np.cos(i) * np.sin(a)) / (np.sin(i) * np.cos(a))
    if abs(q) > 1:
        return None
    w, G = np.arcsin(q), unit(la, lo)
    for O in (w + np.radians(lo), np.pi - w + np.radians(lo)):
        N = np.array([np.sin(i) * np.sin(O), -np.sin(i) * np.cos(O), np.cos(i)])
        if (np.cross(N, G - (G @ N) * N)[2] >= 0) == (leg == "N"):
            return N
    return None


def plane_az(la, lo, N):
    G = unit(la, lo)
    d = np.cross(N, G)
    E = np.cross([0, 0, 1.0], G)
    return np.degrees(np.arctan2(d @ E / np.linalg.norm(E), d @ np.cross(G, E / np.linalg.norm(E)))) % 360


def ascent(la, lo, N, az):
    G = unit(la, lo)
    E = np.cross([0, 0, 1.0], G)
    E /= np.linalg.norm(E)
    Ea = np.sin(np.radians(az)) * E + np.cos(np.radians(az)) * np.cross(G, E)
    a, r = (XX / KR)[:, None], (KR + HH)[:, None]
    U = G - (G @ N) * N
    U /= np.linalg.norm(U)
    s = np.clip((TT - T1) / (T2 - T1), 0, 1)[:, None]
    sm = s * s * (3 - 2 * s)
    P = rotz(r * (np.cos(a) * G + np.sin(a) * Ea), WE * TT) * (1 - sm) + r * (np.cos(a) * U + np.sin(a) * np.cross(N, U)) * sm
    V = np.gradient(P, DT, axis=0)
    f = np.linalg.norm(np.gradient(V, DT, axis=0) + GM / np.linalg.norm(P, axis=1)[:, None] ** 3 * P, axis=1)
    m = (TT > T1 + 3) & (TT < T2 - 3)
    return P, V, float(f[m].sum() * DT), float(f[m].max())


def impact(P, V):
    r = np.linalg.norm(P, axis=1)
    En = .5 * (V * V).sum(1) - GM / r
    a = -.5 * GM / En
    H = np.cross(P, V)
    e = np.sqrt(np.maximum(0, 1 - (H * H).sum(1) / (GM * a)))
    ok = (En < 0) & (a * (1 - e) < KR) & (r > KR + 1)
    a, e = np.where(ok, a, 1e7), np.where(ok, e, .5)
    E0 = np.arccos(np.clip((1 - r / a) / np.maximum(e, 1e-9), -1, 1))
    E0 = np.where((P * V).sum(1) < 0, -E0, E0)
    E1 = 2 * np.pi - np.arccos(np.clip((1 - KR / a) / np.maximum(e, 1e-9), -1, 1))
    n = np.sqrt(GM / a**3)
    t, dE = ((E1 - e * np.sin(E1)) - (E0 - e * np.sin(E0))) / n, E1 - E0
    I = (1 - a / r * (1 - np.cos(dE)))[:, None] * P + (t - (dE - np.sin(dE)) / n)[:, None] * V
    la, lo = latlon(rotz(I, -WE * (TT + t)))
    return la[ok], lo[ok]


def entry(la, lo, N):
    """the ship's ground track every 5 s from 100 km to the catch, in plane N at the catch: the entry in the plane, then the
    descent, which leaves the plane at the entry's speed and heading and bends onto the pad (shipDescentEcef: a cubic with no
    speed left at the end), so it swings wide of a pad beside the plane"""
    v0, v1, T, tDesc = 7900.0, 1200.0, 480.0, 430.0
    tt = np.arange(0, T + 1, 5.0)
    s = np.clip((tt / T - .35) / .65, 0, 1)
    v = v0 - (v0 - v1) * s * s * (3 - 2 * s)
    x = np.concatenate([[0], np.cumsum(.5 * (v[1:] + v[:-1]) * 5)]) / (KR + 1e5)
    G = unit(la, lo)
    E = np.cross([0, 0, 1.0], G)
    E /= np.linalg.norm(E)
    No = np.cross(G, E)
    for _ in range(4):
        Gh = rotz(G, -WE * tDesc)
        U = Gh - (Gh @ N) * N
        U /= np.linalg.norm(U)
        th = x - x[-1] - 260e3 / KR
        e = rotz(np.cos(th)[:, None] * U + np.sin(th)[:, None] * np.cross(N, U), -WE * (tt - T - tDesc))
        p0 = np.array([e[-1] @ E, e[-1] @ No]) * KR
        d = (e[-1] - e[-2]) * KR / 5
        v0g = np.array([d @ E, d @ No])
        T1 = np.clip(2 * np.linalg.norm(p0) / max(np.linalg.norm(v0g), 200), 150, 1000)
        tDesc = T1 + 30
    f = (np.arange(5, T1, 5.0) / T1)[:, None]
    q = (2 * f**3 - 3 * f**2 + 1) * p0 + (f**3 - 2 * f**2 + f) * v0g * T1
    a, o = latlon(e)
    a2, o2 = latlon(G + (q[:, :1] * E + q[:, 1:] * No) / KR)
    return np.concatenate([a, a2]), np.concatenate([o, o2])


_W = None


def world():
    global _W
    if _W is None:
        _W = R.World()
        d = np.where(_W.land(*np.meshgrid(90 - (np.arange(3600) + .5) * .05, -180 + (np.arange(7200) + .5) * .05, indexing="ij")), R.RURAL, 0) + _W.people
        for _ in range(3):                      # three box passes ~ a Gaussian of SPREAD_KM
            n = max(1, int(round(SPREAD_KM / 5.56)))
            c = np.cumsum(np.pad(d, ((n + 1, n), (0, 0)), mode="edge"), 0)
            d = (c[2 * n + 1:] - c[:-2 * n - 1]) / (2 * n + 1)
            c = np.cumsum(np.pad(d, ((0, 0), (n + 1, n)), mode="wrap"), 1)
            d = (c[:, 2 * n + 1:] - c[:, :-2 * n - 1]) / (2 * n + 1)
        _W.smooth = d
    return _W


def people(la, lo, pad):
    d = world().smooth[np.clip(((90 - la) / .05).astype(int), 0, 3599), ((lo + 180) / .05).astype(int) % 7200]
    return d * (R.km(la, lo, *pad) > 25.0)


def job(k):
    name, incl, leg = k
    la, lo, a0, a1 = RANGES[name]
    rows, planes = [], [(o, normal(la, lo, incl, o, leg)) for o in OFF]
    # Landing: any side step the descent can bend (SatelliteSimLaunches.cpp planTower: 200 km).
    ec = []
    for o, N in planes:
        if N is None or abs(o) > 195:
            ec.append(-1)
            continue
        ec.append(float(people(*entry(la, lo, N), (la, lo)).sum()) * 5 * R.AREA_KM2 * R.P_FAIL / 900)
    if max(ec) >= 0:
        rows.append({"range": name, "kind": "land", "incl": incl, "pass": leg, "ec": ec})
    # Launch: one azimuth for the corridor, the one that opens the widest safe window; a second if it adds one.
    tab = {}
    for o, N in planes:
        if N is None:
            continue
        s = plane_az(la, lo, N)
        for az in np.arange(a0, a1 + .1, 2.5):
            if abs((az - s + 180) % 360 - 180) > 50:
                continue
            P, V, dv, g = ascent(la, lo, N, az)
            if g > MAX_G:
                continue
            tab[(az, o)] = (dv, float(people(*impact(P, V), (la, lo)).sum()) * DT * R.AREA_KM2 * R.P_FAIL / T2)
    return k, rows, tab


def main():
    ks = [(r, i, l) for r in RANGES for i in INCL for l in "SN"]
    with mp.Pool() as p:
        res = p.map(job, ks, chunksize=1)
    base = {}
    for (r, i, l), _, tab in res:
        for (dv, _e) in tab.values():
            base[i] = min(base.get(i, 1e9), dv)
    out = []
    for (r, i, l), rows, tab in res:
        out += rows
        left, used = {o: 1.0 for o in OFF}, set()
        for _ in range(2):
            best = None
            for az in sorted({a for a, _o in tab} - used):
                sc = sum(left[o] * np.exp(-tab[(az, o)][1] / 2e-6) * (1 - .5 * max(0, tab[(az, o)][0] - base[i]) / MAX_DV)
                         for o in OFF if (az, o) in tab and tab[(az, o)][0] <= base[i] + MAX_DV)
                if best is None or sc > best[0] * 1.02:
                    best = (sc, az)
            if best is None:
                break
            ok = [(az, o) for (az, o) in tab if az == best[1] and tab[(az, o)][0] <= base[i] + MAX_DV]
            if not ok or (_ and best[0] < 3.0):
                break
            d = dict((o, tab[(best[1], o)]) for _a, o in ok)
            if min(e for _d, e in d.values()) > 1e-4:
                break
            out.append({"range": r, "kind": "launch", "incl": i, "pass": l, "az": float(best[1]),
                        "ec": [d[o][1] if o in d else -1 for o in OFF], "dv": [round(d[o][0] - base[i]) if o in d else -1 for o in OFF]})
            used.add(best[1])
            for o in d:
                left[o] = max(0.0, left[o] - np.exp(-d[o][1] / 2e-6))
    for c in out:
        c["ec"] = [-1 if e < 0 else int(round(e * 1e7)) for e in c["ec"]]
    path = os.path.join(R.ROOT, "data", "launch_corridors.json")
    with open(path, "w", newline="\n") as f:
        f.write('{\n"_comment": "Baked by tools/make_launch_corridors.py: do not edit. Each corridor: a range (launches.json sites\' range), launch or land, '
                'the orbit\'s inclination and pass (N north-bound, S south-bound), the pad azimuth (launch), and against the pad\'s distance from the '
                'orbit\'s plane (off_km_0 + k step_km, + = the pad left of the plane) the expected-casualty proxy (1e-7 a flight; -1 = not flown) and the '
                'steering\'s extra speed (m/s).",\n"off_km_0": %d, "step_km": %d,\n"corridors": [\n' % (OFF[0], OFF[1] - OFF[0]))
        f.write(",\n".join(json.dumps(c, separators=(",", ":")) for c in out))
        f.write("\n]\n}\n")
    print(path, len(out), "corridors,", os.path.getsize(path) // 1024, "KB")
    for c in out:
        if c["kind"] == "launch" and (c["incl"] in (27.0, 28.0, 29.0, 30.0, 31.0, 32.0, 53.0, 97.7, 99.4)):
            good = [(int(o), e) for o, e in zip(OFF, c["ec"]) if 0 <= e <= 30]
            print(c["range"], c["incl"], c["pass"], "az", c["az"], "best", min(e for e in c["ec"] if e >= 0), "ok offs", len(good), [good[0][0], good[-1][0]] if good else "")


if __name__ == "__main__":
    main()
