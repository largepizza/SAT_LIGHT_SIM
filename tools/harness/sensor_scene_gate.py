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

The same launch then checks the scene INSIDE an exposure (`sensor expose` with `scene=1`, the default; photo-mode.md
"The scene in an exposure"), through `sensor stats` and `sensor dump`:

  exposure, dark zenith     the background electrons per pixel at the target's centre against the model's
                            (`background_expected_e`), Milky Way and zodiacal light off: within 0.2 mag, so not
                            doubled either; the same with the scene off (the flat background) beside it
  exposure, star flux       a V = 8 test star's aperture electrons with the scene on against the scene off (2 %)
  exposure, terrain         a fixed-mount frame over a mountain horizon: the row where the sky ends, per column,
                            against the terrain mask (alpha) of a separate `sensorscene render` of the same field
  exposure, occlusion       a test star behind the terrain lands no light (and does with `occlude=0`)

    python tools/harness/sensor_scene_gate.py                  # launch, measure, print; exit 1 on a failure
    python tools/harness/sensor_scene_gate.py --run <run dir>  # measure an existing run again (no launch)
    python tools/harness/sensor_scene_gate.py --also x.satcmd  # the same launch then runs more commands

Standard library only. The launch goes through run.py (the launch gate spaces it).
"""
import argparse
import array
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


# ── The scene inside an exposure ──
STAR_LIMIT = 0.02    # a star's flux with the scene on / off
EXP_INST = "widefield mode=binned"     # 3124 x 2088 at 11.5 arcsec/px
EXP_CX, EXP_CY, EXP_OFF, EXP_R = 1562, 1044, 300, 12
TERRAIN_SITE = ["observer lat=36.60 lon=-118.06 agl=2", "time set 2026-12-09T08:00:00Z"]   # Owens Valley, the Sierra to the west
TERRAIN_AZ, TERRAIN_ALT, TERRAIN_STAR_ALT = 265, 10, 2
TAG_BG = "x=%d y=%d r=%d" % (EXP_CX + EXP_OFF, EXP_CY, EXP_R)


def exposure_script():
    out = ["# exposure rows"] + CASES[0][2] + ["wait settle", "sensor use " + EXP_INST, "sensor point az=0 alt=90 roll=0",
           "sensor set track=equatorial extinction=1 sky=model stars=0 planets=0 sats=0 bg=1 seeing=2 substep=0.5 t=10 "
           "scene=1 scenemw=0 scenezod=0 occlude=1 scenesplit=auto nebulae=0 underlay=0",
           "sensor star clear", "sensor star here mag=8"]
    for setting in ["scene=1 scenemw=0 scenezod=0", "scene=0", "scene=1 scenemw=1 scenezod=1"]:
        out += ["sensor set " + setting, "sensor expose", "sensor stats r=%d" % EXP_R, "sensor stats " + TAG_BG]
    out += ["sensor star clear"] + TERRAIN_SITE + ["wait settle", "sensor use landscape mode=binned bin=4",
            "sensor point az=%d alt=%d roll=0" % (TERRAIN_AZ, TERRAIN_ALT), "sensor set track=fixed t=10", "sensor expose",
            "sensor dump file=gate_terrain",
            "sensorscene render id=landscape az=%d alt=%d" % (TERRAIN_AZ, TERRAIN_ALT), "sensorscene dump file=gate_terrain_scene",
            "sensorscene probe az=%d alt=%d r=2" % (TERRAIN_AZ, TERRAIN_STAR_ALT),
            "sensor point az=%d alt=%d roll=0" % (TERRAIN_AZ, TERRAIN_STAR_ALT), "sensor set t=2",
            "sensor expose", "sensor stats r=10", "sensor star here mag=2",
            "sensor expose", "sensor stats r=10", "sensor set occlude=0", "sensor expose", "sensor stats r=10",
            "sensor set occlude=1", "sensor star clear", "sensor off"]
    return out


def script():
    out = ["ui hide", "set clouds_v2.coverage 0", "time pause"]
    for key, _, setup in CASES:
        out += ["# case " + key] + setup + ["wait settle", "stars skymag az=0 el=90", RENDER]
        if key == "twilight":
            # Information: the low sky on the Sun's side (azimuth ~250 there) and opposite it.
            out += ["sensorscene render az=250 alt=45 fw=110 fh=60 mw=0 zod=0", "sensorscene probe az=250 alt=20 r=6",
                    "stars skymag az=250 el=20", "sensorscene render az=70 alt=45 fw=110 fh=60 mw=0 zod=0",
                    "sensorscene probe az=70 alt=20 r=6", "stars skymag az=70 el=20"]
    out += exposure_script()
    return "\n".join(out) + "\n"


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def read_f32(path):
    a = array.array("f")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    return a


def horizon_rows(run):
    """The terrain row of the exposure against the scene render's mask, per column: (differences in target px, tolerance)."""
    cap = os.path.join(run, "captures")
    with open(os.path.join(cap, "gate_terrain.sensor.json")) as f:
        sj = json.load(f)
    with open(os.path.join(cap, "gate_terrain_scene.scene.json")) as f:
        cj = json.load(f)
    W, H, nb, focal = sj["width"], sj["height"], sj["bands"], sj["target"]["focal_px"]
    cx, cy = sj["target"]["centre_px"]
    e = read_f32(os.path.join(cap, "gate_terrain.f32"))
    SW, SH = cj["width"], cj["height"]
    s = read_f32(os.path.join(cap, "gate_terrain_scene.f32"))
    tan_x, tan_y = math.tan(math.radians(cj["fov_x_deg"]) / 2), math.tan(math.radians(cj["fov_y_deg"]) / 2)
    tol = 1.5 * (2 * tan_y / SH) * focal + 2.0       # one and a half render pixels in target pixels, + 2
    diffs = []
    for x in range(20, W - 20, max(1, W // 60)):
        col = [sum(e[(y * W + x) * nb + b] for b in range(nb)) for y in range(H)]
        sky = sorted(col[: H // 5])[H // 10]
        ground = sorted(col[-(H // 20):])[H // 40]
        if not (sky > 0 and ground < 0.6 * sky):
            continue        # no dark ground at the bottom of this column
        thr = 0.5 * (sky + ground)
        ye = next((y for y in range(H - 3) if all(col[y + k] < thr for k in range(3))), None)
        xs = int(((x + 0.5 - cx) / focal / tan_x * 0.5 + 0.5) * SW)
        if ye is None or not 0 <= xs < SW:
            continue
        ys = next((y for y in range(SH) if s[(y * SW + xs) * 4 + 3] > 0.0), None)
        if ys is None:
            continue
        diffs.append(ye - (((ys / SH) - 0.5) * 2 * tan_y * focal + cy))
    return diffs, tol


def measure_exposures(run, res, rows):
    exp = [i for i, (c, _, ok, _) in enumerate(res) if c == "# exposure rows" or c.startswith("sensor use " + EXP_INST)]
    if not exp:
        return
    tail = res[exp[0]:]
    stats = [r for c, r, ok, _ in tail if ok and c.startswith("sensor stats")]
    exps = [r["sensor"] for c, r, ok, _ in tail if ok and c.startswith("sensor expose")]

    def fail(label, note):
        rows.append({"check": label, "case": "exposure", "limit": LIMIT, "pass": False, "note": note})

    if len(stats) < 9 or len(exps) < 7:
        fail("exposure rows", "the exposures did not run (%d stats, %d exposures)" % (len(stats), len(exps)))
        return

    def centre_bg(st):       # the mean electrons per pixel in the offset aperture, band 0 .. n
        a = st["aperture"]
        return [m + el / a["pixels"] for m, el in zip(st["background_median_e"], a["electrons"])]

    def star(st_c, st_bg):   # the star's electrons: the centre aperture less the offset one (same size)
        return st_c["aperture"]["electrons"][1] - st_bg["aperture"]["electrons"][1] * st_c["aperture"]["pixels"] / st_bg["aperture"]["pixels"]

    names = ["scene on (Milky Way, zodiacal off)", "scene off (flat model)", "scene on, all of it (information)"]
    flux = []
    for k, name in enumerate(names):
        st_c, st_bg, sc = stats[2 * k], stats[2 * k + 1], exps[k].get("scene", {})
        got, want = centre_bg(st_bg)[1], st_bg["background_expected_e"][1]       # the green band
        if not (got > 0 and want > 0):
            fail("exposure, dark zenith, " + name, "no background (%.3g e-, expected %.3g)" % (got, want))
            continue
        model = st_bg["sky_mag_centre"]
        err = -2.5 * math.log10(got / want)
        row = {"check": "exposure, dark zenith, " + name, "case": "exposure_bg_%d" % k, "limit": LIMIT, "measured": model + err,
               "expected": model, "error": err, "e_per_px": got, "e_per_px_expected": want, "scene": sc.get("status"),
               "renders": sc.get("renders"), "render_ms": sc.get("render_ms"), "wall_ms": exps[k].get("wall_ms"),
               "pass": abs(err) <= LIMIT}
        want_scene = k != 1
        if bool(sc.get("in_exposure")) != want_scene:
            row["pass"] = False
            row["note"] = "the scene was %sin the exposure (%s)" % ("" if sc.get("in_exposure") else "not ", sc.get("status"))
        if k == 2:
            row["info"] = True
            row["pass"] = True
        rows.append(row)
        flux.append(star(st_c, st_bg))
    if len(flux) >= 2 and flux[1] > 0:
        ratio = flux[0] / flux[1]
        rows.append({"check": "exposure, V = 8 star, scene on / off (ratio)", "case": "exposure_star", "limit": STAR_LIMIT,
                     "measured": ratio, "expected": 1.0, "error": ratio - 1.0, "electrons": flux[:2],
                     "pass": abs(ratio - 1.0) <= STAR_LIMIT})
    else:
        fail("exposure, V = 8 star, scene on / off", "no star flux")
    # Terrain: where the sky ends, against the scene render's mask.
    try:
        diffs, tol = horizon_rows(run)
    except (OSError, KeyError, ValueError) as ex:
        diffs, tol = [], 0.0
        fail("exposure, terrain horizon", "could not read the dumps: %s" % ex)
    else:
        if len(diffs) < 20:
            fail("exposure, terrain horizon", "terrain found in %d columns only" % len(diffs))
        else:
            ad = sorted(abs(d) for d in diffs)
            med, p90 = ad[len(ad) // 2], ad[int(len(ad) * 0.9)]
            sc = exps[3].get("scene", {})
            rows.append({"check": "exposure, terrain horizon row (px, median)", "case": "exposure_terrain", "limit": tol,
                         "measured": med, "expected": 0.0, "error": med, "p90_px": p90, "columns": len(diffs),
                         "mean_signed_px": sum(diffs) / len(diffs), "coverage": sc.get("coverage"),
                         "target_px_per_render_px": sc.get("target_px_per_render_px"),
                         "pass": med <= tol and p90 <= 2 * tol and sc.get("coverage", 0) >= 0.999})
    # Occlusion: a V = 2 star behind the terrain. The aperture also holds the terrain's own light (the same in the
    # three exposures: no star, the star, the star with occlude=0), so the star is each one less the first.
    probe = [r for c, r, ok, _ in tail if ok and c.startswith("sensorscene probe az=%d alt=%d" % (TERRAIN_AZ, TERRAIN_STAR_ALT))]
    base = stats[6]["aperture"]["electrons"][1]
    on, off = stats[7]["aperture"]["electrons"][1] - base, stats[8]["aperture"]["electrons"][1] - base
    row = {"check": "exposure, star behind terrain (e-, occlude on)", "case": "exposure_occlusion", "limit": 0.01 * max(off, 1.0),
           "measured": on, "expected": 0.0, "error": on, "electrons_without_occlusion": off, "terrain_light_e": base,
           "pass": off > 1000.0 and abs(on) <= 0.01 * off}
    if not probe or "surface_m" not in probe[0]:
        row["pass"] = False
        row["note"] = "the test direction is not behind terrain in the scene render"
    else:
        row["surface_m"] = probe[0]["surface_m"]
    rows.append(row)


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
    measure_exposures(run, res, rows)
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
    print("%-52s %10s %10s %8s %6s  %s" % ("check (mag/arcsec^2 unless said)", "measured", "expected", "error", "limit", ""))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            verdict = "info" if r.get("info") else ("PASS" if r["pass"] else "FAIL")
            print("%-52s %10.3f %10.3f %+8.3f %6.2f  %s%s" % (r["check"], r["measured"], r["expected"], r["error"], r["limit"],
                  verdict, ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-52s FAIL  (%s)" % (r["check"], r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    path = args.json or os.path.join(run, "sensor_scene_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("%s  (%s)" % ("GATE PASS" if ok else "GATE FAIL", path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
