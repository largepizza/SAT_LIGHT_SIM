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
off) must be within 0.2 mag/arcsec^2 of the model in every case (the twilight one since 2026-12-12: the render was
fixed against measured twilight and the model's ramp fitted to it; sky-bodies.md "Twilight"). Two low directions at
Sun -12 (20 degrees up on the Sun's side and opposite it) must be within 0.75 mag of the model.

Then the rendered twilight against MEASURED twilight (`twilight measured` rows): the zenith of a moonless dark site
(Mauna Kea, 4.2 km) at Sun -6 / -9 / -12 / -15, the scatter alone (bg=0) on the model's natural 22.0 mag/arcsec^2
sky, against Patat, Ugolnikov & Postylyakov (2006, A&A 455, 385; Paranal, 2.6 km) V = 11.84 + 1.518 (z - 95)
- 0.057 (z - 95)^2 (z the Sun's zenith distance), less Paranal's own night (21.6 V) plus the same 22.0: within
0.5 mag. At Sun -18 the scatter must be under 0.25 x the natural sky (astronomical night). At Sun -12 the naked-eye
limit at the zenith (`stars state` nelm_zenith, a 100-deg field) within 0.6 of 4.94 (Belokrylov, Belokrylov &
Nickiforov 2011, Bulg. Astron. J. 16, 50: m = 2.78 + 0.18 x depression; Schaefer's 1990 model gives 5.3).

The same launch then checks the scene INSIDE an exposure (`sensor expose` with `scene=1`, the default; photo-mode.md
"The scene in an exposure"), through `sensor stats` and `sensor dump`:

  exposure, dark zenith     the background electrons per pixel at the target's centre against the model's
                            (`background_expected_e`), Milky Way and zodiacal light off: within 0.2 mag, so not
                            doubled either; the same with the scene off (the flat background) beside it
  exposure, star flux       a V = 8 test star's aperture electrons with the scene on against the scene off (2 %)
  exposure, terrain         a fixed-mount frame over a mountain horizon: the row where the sky ends, per column,
                            against the terrain mask (alpha) of a separate `sensorscene render` of the same field
  exposure, occlusion       a test star behind the terrain lands no light (and does with `occlude=0`)

Last, the render's own light on clouds and city ground (2026-12-12, "scene render defects"), from `sensorscene dump`s:

  cloud, dark site          a moonless night over Death Valley, cover 0.6: the thick clouds' (transmittance < 0.05)
                            median radiance per band is 0.1 to 0.5 x the model's clear zenith sky, and their B/R is
                            within 0.7 to 1.4 of the clear sky's in the same frame (they were 2 to 4 x the sky and blue)
  cloud, city               the same cover over Phoenix: the thick clouds' luminance over the full return of a map
                            value of 1 (0.6 x 1.25e-5 u) is a night-map value between 0.05 and 1, and they are warm
  city, nadir               the mean upward luminance of Phoenix from 3 km (a 6 x 3.5 km footprint) within 10 % of
                            0.116 cd/m^2
  city, foreground          from 5 m over a Phoenix street: of the lit ground within 60 m (> 0.02 cd/m^2) under 5 %
                            is saturated blue (B > 1.6 R; it was 57 %: a sign's colour on its post's pool)
  Moon, disc                the full Moon's disc: its mean radiance x its solid angle / pi against the light the
                            gain set puts on the ground (2.5e-6 x the phase law), less the air: 0.80 to 1.0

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
INFO_CASES = set()          # cases printed, not judged (the twilight case was until 2026-12-12)
LOW_LIMIT = 0.75             # the twilight's low sky (20 degrees up), model against render
TW_LIMIT = 0.5               # the rendered twilight against the measured curve
TW_RENDER = "sensorscene render az=0 alt=90 fw=20 fh=12 mw=0 zod=0 bg=0 r=16"
TW_SITE = ["observer lat=19.82 lon=-155.47 alt=4200", "time set 2026-12-10T03:00:00Z"]   # Mauna Kea, moonless dusk
TW_DEPS = [6, 9, 12, 15, 18]
PARANAL_NIGHT_V = 21.6       # Patat (2003, A&A 400, 1183): Paranal's dark zenith in V
NATURAL = 22.0               # the model's natural sky (darksky.glsl kSkyMagPristine)
NELM_DEP, NELM_TARGET, NELM_LIMIT = 12, 4.94, 0.6   # the naked-eye limit at Sun -12 (docstring)


def patat_v(dep):
    """Patat et al. (2006) Table 1, V: the zenith at Paranal for a Sun `dep` degrees down (fit valid 5 to 15)."""
    x = dep - 5.0
    return 11.84 + 1.518 * x - 0.057 * x * x


def twilight_target(dep):
    """The measured twilight on this model's natural sky: Patat's V less Paranal's night, plus NATURAL."""
    tw = 10 ** (-0.4 * patat_v(dep)) - 10 ** (-0.4 * PARANAL_NIGHT_V)
    return -2.5 * math.log10(max(tw, 0.0) + 10 ** (-0.4 * NATURAL))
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


# ── The render's own light: clouds at night, city ground, the Moon's disc (2026-12-12) ──
DV_SITE = ["observer lat=36.23 lon=-116.77 agl=2", "time set 2026-06-15T08:00:00Z"]       # Death Valley, new Moon
PHX_STREET = ["observer lat=33.335 lon=-112.06 agl=5", "time set 2026-06-15T08:00:00Z"]   # a street in south Phoenix
PHX_NADIR = ["observer lat=33.45 lon=-112.07 agl=3000", "time set 2026-12-09T08:00:00Z"]
MOON_SITE = ["observer lat=19.82 lon=-155.47 alt=4200", "time set 2026-12-24T10:30:00Z"]  # the Moon 82 degrees up
CLOUD_SKY = (0.1, 0.5)        # thick cloud / the model's clear zenith, per band
CLOUD_HUE = (0.7, 1.4)        # (B/R of the cloud) / (B/R of the clear sky)
CITY_U, CLOUD_REFL = 1.25e-5, 0.6     # sat_sky.frag kSensorCityU, kSensorCloudRefl
# The mean of the nadir frame BEFORE the sensor's lamp sizes and pool colours (photo/scenefix, 2026-12-12: 0.1159;
# photo-mode.md has 0.11 for the same view): the footprint's upward light must not move with how a lamp is drawn.
NADIR_CD, NADIR_TOL = 0.116, 0.10
BLUE_LIMIT = 0.05
MOON_FLUX, MOON_RANGE = 2.5e-6, (0.80, 1.0)   # SatelliteSimPhotoScene.cpp kMoonOverSun; the air takes 6.5 % at 82 degrees from 4.2 km
CD_PER_U = 4.01e4


DEFECT_FIRST = "stars skymag az=10 el=90"      # the first command only the defect rows send (comments are not in the results)


def defect_script():
    settle = ["wait settle", "wait 120", "wait 120"]
    out = ["# scene defect rows", "set clouds_v2.coverage 0.6"] + DV_SITE + settle + [
        "stars skymag az=10 el=90", "sensorscene render id=landscape az=215 alt=22 mw=0 zod=0", "sensorscene dump file=gate_cloud_dark"]
    out += PHX_STREET + settle + ["sensorscene render id=landscape az=0 alt=40 mw=0 zod=0", "sensorscene dump file=gate_cloud_city"]
    out += ["set clouds_v2.coverage 0"] + settle + ["sensorscene render id=landscape az=0 alt=15", "sensorscene dump file=gate_city_street"]
    out += PHX_NADIR + settle + ["sensorscene render az=0 alt=-90 fw=90 fh=60", "sensorscene dump file=gate_city_nadir"]
    out += MOON_SITE + settle + ["camera look moon", "wait 20", "state", "sensorscene render fw=1.2 fh=0.7 frames=8",
                                 "sensorscene dump file=gate_moon_disc"]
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
    out += ["# twilight measured"] + TW_SITE
    for dep in TW_DEPS:
        out += ["time sun -%d setting" % dep, "wait settle", TW_RENDER]
        if dep == NELM_DEP:   # the naked-eye limit at the zenith, at the eye's own field (no zoom gain)
            out += ["camera az=70 el=45 fov=100", "wait 10", "stars state"]
    out += exposure_script()
    out += defect_script()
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


def read_scene(run, name):
    cap = os.path.join(run, "captures")
    with open(os.path.join(cap, name + ".scene.json")) as f:
        j = json.load(f)
    return read_f32(os.path.join(cap, name + ".f32")), j["width"], j["height"], j


def median3(px):
    px = list(px)
    return [sorted(p[k] for p in px)[len(px) // 2] for k in range(3)] if px else None


def measure_defects(run, res, rows):
    start = [i for i, (c, _, _, _) in enumerate(res) if c == "# scene defect rows" or c == DEFECT_FIRST]
    if not start:
        return
    tail = res[start[0]:]

    def fail(label, note):
        rows.append({"check": label, "case": "defect", "limit": 0.0, "pass": False, "note": note})

    lum = lambda p: 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]
    # Clouds: the thick ones (sky rays, transmittance < 0.05) and the clear sky (> 0.93) of the same frame.
    def cloud_px(name):
        a, W, H, _ = read_scene(run, name)
        thick, clear = [], []
        for i in range(0, W * H * 4, 4):
            al = a[i + 3]
            if al <= 0.0:
                if al > -0.05:
                    thick.append((a[i], a[i + 1], a[i + 2]))
                elif al < -0.93 and i % 16 == 0:
                    clear.append((a[i], a[i + 1], a[i + 2]))
        return thick, clear

    zen = [r for c, r, ok, _ in tail if ok and c.startswith("stars skymag az=10 el=90")]
    try:
        thick, clear = cloud_px("gate_cloud_dark")
        if len(thick) < 500 or len(clear) < 500 or not zen:
            fail("cloud, dark site", "thick cloud in %d px, clear sky in %d" % (len(thick), len(clear)))
        else:
            model_u = 10.0 ** (-0.4 * (zen[0]["sky_mag"] - U_MAG))
            mt, mc = median3(thick), median3(clear)
            ratio = [v / model_u for v in mt]
            worst = min(ratio, key=lambda v: min(v - CLOUD_SKY[0], CLOUD_SKY[1] - v))
            rows.append({"check": "cloud, dark site: thick cloud / clear zenith (ratio)", "case": "cloud_dark", "limit": CLOUD_SKY[1],
                         "measured": worst, "expected": 0.3, "error": worst - 0.3, "per_band": ratio, "cloud_u": mt,
                         "zenith_model_u": model_u, "px": len(thick), "pass": all(CLOUD_SKY[0] <= v <= CLOUD_SKY[1] for v in ratio)})
            hue = (mt[2] / mt[0]) / (mc[2] / mc[0])
            rows.append({"check": "cloud, dark site: B/R against the clear sky's (ratio)", "case": "cloud_dark_hue", "limit": CLOUD_HUE[1],
                         "measured": hue, "expected": 1.0, "error": hue - 1.0, "pass": CLOUD_HUE[0] <= hue <= CLOUD_HUE[1]})
        thick, _ = cloud_px("gate_cloud_city")
        if len(thick) < 500:
            fail("cloud, city", "thick cloud in %d px" % len(thick))
        else:
            mt = median3(thick)
            implied = lum(mt) / (CLOUD_REFL * CITY_U)
            rows.append({"check": "cloud, city: implied night-map value (0.05 to 1)", "case": "cloud_city", "limit": 1.0,
                         "measured": implied, "expected": 0.5, "error": implied - 0.5, "cloud_u": mt, "cd_m2": lum(mt) * CD_PER_U,
                         "r_over_b": mt[0] / mt[2], "pass": 0.05 <= implied <= 1.0 and mt[0] > 1.5 * mt[2]})
        # City ground: the nadir mean, and the blue share of the lit foreground.
        a, W, H, _ = read_scene(run, "gate_city_nadir")
        tot, n = 0.0, 0
        for i in range(0, W * H * 4, 4):
            if a[i + 3] > 0.0:
                tot += lum((a[i], a[i + 1], a[i + 2]))
                n += 1
        mean = tot / max(n, 1) * CD_PER_U
        rows.append({"check": "city, nadir from 3 km: mean luminance (cd/m^2)", "case": "city_nadir", "limit": NADIR_TOL * NADIR_CD,
                     "measured": mean, "expected": NADIR_CD, "error": mean - NADIR_CD, "ground_px": n,
                     "pass": n > 0.9 * W * H and abs(mean - NADIR_CD) <= NADIR_TOL * NADIR_CD})
        a, W, H, _ = read_scene(run, "gate_city_street")
        lit = blue = 0
        for i in range(0, W * H * 4, 4):
            if 0.0 < a[i + 3] < 60.0 and lum((a[i], a[i + 1], a[i + 2])) * CD_PER_U > 0.02:
                lit += 1
                blue += a[i + 2] > 1.6 * a[i]
        share = blue / max(lit, 1)
        rows.append({"check": "city, street: blue share of the lit ground (ratio)", "case": "city_street", "limit": BLUE_LIMIT,
                     "measured": share, "expected": 0.0, "error": share, "lit_px": lit, "pass": lit > 5000 and share <= BLUE_LIMIT})
        # The Moon's disc: its flux against the gain set's moonlight.
        st = [r for c, r, ok, _ in tail if ok and c == "state"]
        a, W, H, j = read_scene(run, "gate_moon_disc")
        vals = [lum((a[i], a[i + 1], a[i + 2])) for i in range(0, W * H * 4, 4)]
        peak = max(vals)
        disc = [v for v in vals if v > 0.02 * peak]
        moon = (st[0].get("moon") or {}) if st else {}
        w, rad = moon.get("brightness_vs_full"), moon.get("drawn_radius_deg")
        if not (w and rad and disc):
            fail("Moon, disc", "no Moon state or no disc")
        else:
            omega = math.pi * math.radians(rad) ** 2
            ratio = (sum(disc) / len(disc)) * omega / math.pi / (MOON_FLUX * w)
            px_r = math.sqrt(len(disc) / math.pi) * j["arcsec_per_px"] / 3600.0
            rows.append({"check": "Moon, disc: flux / the gain set's moonlight (ratio)", "case": "moon_disc", "limit": MOON_RANGE[1],
                         "measured": ratio, "expected": 0.93, "error": ratio - 0.93, "mean_u": sum(disc) / len(disc),
                         "mean_cd_m2": sum(disc) / len(disc) * CD_PER_U, "phase_law": w, "radius_deg": rad, "radius_measured_deg": px_r,
                         "pass": MOON_RANGE[0] <= ratio <= MOON_RANGE[1] and abs(px_r - rad) < 0.05 * rad})
    except (OSError, KeyError, ValueError, ZeroDivisionError) as ex:
        fail("scene defect rows", "could not measure: %s" % ex)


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
        err = pr["mag_arcsec2"] - lr["sky_mag"]
        rows.append({"check": "twilight, " + name, "case": "twilight_low", "limit": LOW_LIMIT,
                     "measured": pr["mag_arcsec2"], "expected": lr["sky_mag"], "error": err, "pass": abs(err) <= LOW_LIMIT})
    # The rendered twilight against the measured curve (Patat et al. 2006), the scatter alone on the natural sky.
    tw = [r for c, r, ok, _ in res if ok and c.startswith(TW_RENDER)]
    for i, dep in enumerate(TW_DEPS):
        label = "twilight measured, Sun -%d, zenith" % dep
        if i >= len(tw) or "centre" not in tw[i]:
            rows.append({"check": label, "case": "twilight_measured", "pass": False, "note": "no measurement"})
            continue
        lum = max(tw[i]["centre"]["lum_u"], 0.0)
        nat_u = 10 ** (-0.4 * (NATURAL - U_MAG))
        if dep >= 18:   # astronomical night: the scatter under a quarter of the natural sky
            ratio = lum / nat_u
            rows.append({"check": label + " (scatter / natural)", "case": "twilight_measured", "limit": 0.25,
                         "measured": ratio, "expected": 0.0, "error": ratio,
                         "pass": ratio <= 0.25 and not tw[i].get("non_finite_px")})
            continue
        tot = -2.5 * math.log10(lum + nat_u) + U_MAG
        want = twilight_target(dep)
        rows.append({"check": label, "case": "twilight_measured", "limit": TW_LIMIT, "measured": tot, "expected": want,
                     "error": tot - want, "pass": abs(tot - want) <= TW_LIMIT and not tw[i].get("non_finite_px")})
    # The naked-eye limit at the end of nautical twilight against observers' (Belokrylov et al. 2011).
    st = [r for c, r, ok, _ in res if ok and c.startswith("stars state") and "nelm_zenith" in r]
    label = "twilight NELM, Sun -%d, zenith (fov 100)" % NELM_DEP
    if not st:
        rows.append({"check": label, "case": "twilight_measured", "pass": False, "note": "no stars state"})
    else:
        v = st[-1]["nelm_zenith"]
        rows.append({"check": label, "case": "twilight_measured", "limit": NELM_LIMIT, "measured": v,
                     "expected": NELM_TARGET, "error": v - NELM_TARGET, "pass": abs(v - NELM_TARGET) <= NELM_LIMIT})
    measure_exposures(run, res, rows)
    measure_defects(run, res, rows)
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
