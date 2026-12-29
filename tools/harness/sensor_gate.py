#!/usr/bin/env python3
"""Photo mode's phase-1 gate (docs/subsystems/photo-mode.md, "The gate").

One app launch runs a fixed script of `sensor` commands; this tool then measures the raw float dumps and compares
them with values worked out here, by hand formulas that share no code with the app:

  star        a V = 10 star on the 8-inch SCT gives 1.51e7 x 3640 x 0.16 x 1e-4 x A x 0.8 x 0.8 e-/s   (2 %)
  sky         a 21.8 mag/arcsec^2 sky gives the same x 10^(-0.4 x 21.8) x scale^2 e-/px/s             (2 %)
  sky model   the model background's median = the hand value of `stars skymag` in that direction      (2 %)
  equatorial  a star stays within 0.5 px over 60 s, and is not smeared                                (0.5 px)
  fixed       a star trails 15.041 arcsec/s x cos(dec)                                                (1 px in the trail)
  satellite   a streak's summed electrons = the hand value of its mean magnitude x T                  (3 %)
              and its length = its angular rate x T                                                   (1 px)
  crossing    a 30 s frame a satellite crosses: the image's electrons = the truth list's             (3 %)
  sky colour  (photo-mode.md "The sky's colour") the V level at a dark site and in Phoenix = the hand value of
              `stars skymag` (0.05 %); the dark zenith's B-V, R-V, I-V and the colour lens's R, G, B there and in
              Phoenix = sky_spectra.py's integration of the same spectra (0.01 mag, 0.5 %); the natural sky's
              colours inside Patat 2003 / Benn & Ellison 1998 (+-0.1 mag); the scene render's zenith R/G, B/G in
              Phoenix = the model's (10 %); the eye's city dome colour in Phoenix (cloud.cityGlowTint) = sky_spectra.py's
              skyglow through the colour lens over the Sun's, at luminance 1 (0.5 %); the eye's natural and moonlit
              night sky colours (cloud.nightSkyTint / moonSkyTint) the same way (0.5 %); the eye's ground lamps
              (city_lamps.glsl) at Phoenix's mix: their mean R/G, B/G = the eye's city dome's (6 %)

    python tools/harness/sensor_gate.py                    # launch, measure, print; exit 1 on a failure
    python tools/harness/sensor_gate.py --run <run dir>    # measure an existing run again (no launch)
    python tools/harness/sensor_gate.py --also more.satcmd # the same launch then runs more commands

Needs numpy. The launch goes through run.py (the launch gate spaces it).
"""
import argparse
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

SCRIPT = """
observer lat=32.2 lon=-110.9 alt=800
time set 2036-03-20T02:00:00Z
time sun -15 setting
time pause
wait settle
# 1, 2: the star and the sky against the hand values (no extinction, a set sky)
sensor use sct8 mode=window
sensor point az=180 alt=60
sensor set track=equatorial extinction=0 sky=21.8 stars=0 planets=0 sats=0 bg=1 seeing=2 substep=0.5 t=1 scene=0 nebulae=0 underlay=0
sensor star clear
sensor star here mag=10
sensor expose t=1
sensor stats r=24
sensor psf ee=24 phase=0,0
# 2b: the model sky against `stars skymag`
sensor star clear
sensor set sky=model
sensor expose t=10
sensor stats
stars skymag az=180 el=60
# 3: equatorial, 60 s
sensor set bg=0 t=60
sensor star here mag=10
sensor expose
sensor stats r=24
sensor dump file=gate_eq60
# 4: fixed, 10 s
sensor set track=fixed t=10 substep=0.25
sensor expose
sensor dump file=gate_fixed10
# 5: a satellite. A wide frame finds a bright one; the telescope then points where it will be.
sensor star clear
sensor use landscape
sensor set track=equatorial sats=1 stars=0 bg=0 t=1 substep=0.5 extinction=1
sensor point az=250 alt=50
sensor expose
sensor sats n=5
sensor use sct8 mode=window
sensor set track=equatorial t=0.4 substep=0.05
sensor point sat=best lead=0.2
sensor expose
sensor sats n=5
sensor dump file=gate_sat
# 6: the same satellite crossing a 30 s frame
sensor set t=30 substep=0.5
sensor point sat=best lead=15
sensor expose
sensor sats n=200
sensor stats
sensor png file=gate_crossing
# 7: the sky's colour (photo-mode.md "The sky's colour"), the flat model sky at the zenith: a dark site through V, B, R,
# I on the SCT and through the colour lens; then a city (Phoenix) through both, then the scene render there
sensor star clear
observer lat=19.82 lon=-155.47 alt=4200
time set 2026-12-09T10:30:00Z
time pause
wait settle
wait 120
sensor use sct8 mode=window filter=V
sensor point az=0 alt=90
sensor set track=equatorial extinction=0 sky=model stars=0 planets=0 sats=0 bg=1 seeing=2 t=10 substep=0.5 scene=0 nebulae=0 underlay=0
stars skymag az=0 el=90
sensor expose
sensor stats
sensor state
sensor set filter=B
sensor expose
sensor stats
sensor state
sensor set filter=R
sensor expose
sensor stats
sensor state
sensor set filter=I
sensor expose
sensor stats
sensor state
sensor set filter=none
sensor use landscape mode=binned bin=4
sensor point az=0 alt=90
sensor set track=equatorial extinction=0 sky=model stars=0 planets=0 sats=0 bg=1 t=10 substep=0.5 scene=0 nebulae=0 underlay=0
sensor expose
sensor stats
sensor state
observer lat=33.45 lon=-112.07 agl=10
time set 2026-12-09T08:00:00Z
wait settle
wait 120
wait 120
stars skymag az=0 el=90
sensor expose
sensor stats
sensor state
sensor use sct8 mode=window
sensor point az=0 alt=90
sensor set track=equatorial extinction=0 sky=model stars=0 planets=0 sats=0 bg=1 t=10 substep=0.5 scene=0 nebulae=0 underlay=0
sensor expose
sensor stats
sensor use landscape mode=binned bin=4
sensor point az=0 alt=90
sensor set scene=1 scenemw=0 scenezod=0 sky=model bg=1
sensor expose
sensor state
sensor set scene=0
# (7f, 7h and the lens again at the other end of "City lamp colour": the lamps 2040 will have)
set clouds.city_lamp_colour 1
wait 4
sensor expose
sensor stats
sensor state
set clouds.city_lamp_colour 0
"""

# The hand values (plan 3.1): Bessell (1979) V zero point and the 8-inch SCT of the worked check.
JY_PHOTONS = 1.51e7
Z_V = JY_PHOTONS * 3640.0 * 0.16                       # photons / s / m^2 at V = 0
AREA = math.pi / 4.0 * 0.2032 ** 2 * (1.0 - 0.31 ** 2)  # m^2
TAU, QE = 0.8, 0.8
SCALE = 206264.80624709636 * 3.76e-3 / 2032.0           # arcsec / px
SIDEREAL = 15.041067                                     # arcsec / s


def point_rate(mag):
    return Z_V * 10.0 ** (-0.4 * mag) * AREA * TAU * QE


def sky_rate(mag):
    return point_rate(mag) * SCALE * SCALE


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def load_dump(run, name):
    import numpy as np
    with open(os.path.join(run, "captures", name + ".sensor.json")) as f:
        side = json.load(f)
    a = np.fromfile(os.path.join(run, "captures", name + ".f32"), dtype="<f4")
    return a.reshape(side["height"], side["width"], side["bands"])[:, :, 0].astype("float64"), side


def moments(img):
    """Total, centroid (x, y in pixel coordinates, a pixel's centre at +0.5) and the covariance's eigenvalues."""
    import numpy as np
    ys, xs = np.nonzero(img > 0.0)
    v = img[ys, xs]
    tot = v.sum()
    x = xs + 0.5
    y = ys + 0.5
    cx, cy = (v * x).sum() / tot, (v * y).sum() / tot
    sxx = (v * (x - cx) ** 2).sum() / tot
    syy = (v * (y - cy) ** 2).sum() / tot
    sxy = (v * (x - cx) * (y - cy)).sum() / tot
    tr, det = sxx + syy, sxx * syy - sxy * sxy
    d = math.sqrt(max(tr * tr / 4.0 - det, 0.0))
    return tot, cx, cy, tr / 2.0 + d, tr / 2.0 - d


def measure(run):
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]

    def nth(prefix, n):
        k = 0
        for c, r, ok, _ in res:
            if c.startswith(prefix):
                if k == n:
                    return r
                k += 1
        raise SystemExit("sensor_gate: the run has no result %d for '%s'" % (n, prefix))

    rows = []

    def row(name, measured, expected, err, limit, unit):
        rows.append({"check": name, "measured": measured, "expected": expected, "error": err, "limit": limit,
                     "unit": unit, "pass": bool(abs(err) <= limit)})

    # 1: the star
    st = nth("sensor stats", 0)
    star = st["aperture"]["electrons"][0]
    # The aperture holds the PSF's encircled energy at 24 px (the star sits on a pixel corner): the model states it.
    ee = 1.0
    for c, r, ok_, _ in res:
        if c.startswith("sensor psf ee") and r.get("ee"):
            ee = r["ee"]["fraction"][0]
            break
    exp = point_rate(10.0) * 1.0 * ee
    row("star V=10, 1 s, r = 24 px = %.4f of its light (e-)" % ee, star, exp, (star / exp - 1.0) * 100.0, 0.2, "%")
    # 2: the set sky
    bg = st["background_median_e"][0]
    exp = sky_rate(21.8) * 1.0
    row("sky 21.8 mag/arcsec2, 1 s (e-/px)", bg, exp, (bg / exp - 1.0) * 100.0, 2.0, "%")
    # 2b: the model sky
    st2 = nth("sensor stats", 1)
    skymag = nth("stars skymag", 0)["sky_mag"]
    bg = st2["background_median_e"][0]
    exp = sky_rate(skymag) * 10.0
    row("model sky %.2f mag/arcsec2, 10 s (e-/px)" % skymag, bg, exp, (bg / exp - 1.0) * 100.0, 2.0, "%")
    # 3: equatorial
    img, side = load_dump(run, "gate_eq60")
    tot, cx, cy, l1, l2 = moments(img)
    c0 = side["target"]["centre_px"]
    off = math.hypot(cx - c0[0], cy - c0[1])
    row("equatorial 60 s: star's centroid from where it started (px)", off, 0.0, off, 0.5, "px")
    smear = math.sqrt(max(12.0 * (l1 - l2), 0.0))
    row("equatorial 60 s: smear, as a trail length (px)", smear, 0.0, smear, 0.5, "px")
    exp = point_rate(10.0) * 60.0
    row("equatorial 60 s: star's electrons", tot, exp, (tot / exp - 1.0) * 100.0, 2.0, "%")
    # 4: fixed
    img, side = load_dump(run, "gate_fixed10")
    tot, cx, cy, l1, l2 = moments(img)
    dec = nth("sensor point", 0)["dec"]
    trail = math.sqrt(max(12.0 * (l1 - l2), 0.0))
    exp = SIDEREAL * math.cos(math.radians(dec)) * 10.0 / SCALE
    row("fixed 10 s: trail at dec %.2f (px)" % dec, trail, exp, trail - exp, 1.0, "px")
    rows[-1]["rate_arcsec_s"] = trail * SCALE / 10.0
    rows[-1]["rate_expected_arcsec_s"] = SIDEREAL * math.cos(math.radians(dec))
    exp = point_rate(10.0) * 10.0
    row("fixed 10 s: trail's electrons", tot, exp, (tot / exp - 1.0) * 100.0, 2.0, "%")
    # 5: the satellite
    sats = nth("sensor sats", 1)
    if not sats.get("sats"):
        rows.append({"check": "satellite streak", "pass": False, "note": "no satellite crossed the telescope's frame"})
    else:
        s = sats["sats"][0]
        img, side = load_dump(run, "gate_sat")
        tot, cx, cy, l1, l2 = moments(img)
        T = side["accumulated_s"]
        whole = s["t_in"] < 1e-6 and s["t_out"] > T - 1e-6
        exp = point_rate(s["mag_v"]) * T
        row("satellite #%d V %.2f, %.2f s: streak's electrons" % (s["sat"], s["mag_v"], T), tot, exp,
            (tot / exp - 1.0) * 100.0, 3.0, "%")
        rows[-1]["whole_streak_in_frame"] = whole
        rows[-1]["others_in_frame"] = sats["count"] - 1
        length = math.sqrt(max(12.0 * (l1 - l2), 0.0))
        exp = s["omega_arcsec_s"] * T / SCALE
        row("satellite streak length at %.1f arcsec/s (px)" % s["omega_arcsec_s"], length, exp, length - exp, 1.0, "px")
        rows[-1]["whole_streak_in_frame"] = whole
        c0 = side["target"]["centre_px"]
        rows[-1]["streak_middle_from_centre_px"] = math.hypot(cx - c0[0], cy - c0[1])
        if not whole or sats["count"] != 1:
            rows[-1]["pass"] = rows[-2]["pass"] = False
            rows[-1]["note"] = rows[-2]["note"] = "the streak is not wholly in the frame, or not alone"
    # 6: the crossing
    sats = nth("sensor sats", 2)
    st3 = nth("sensor stats", 3)
    truth = sum(x["electrons"][0] for x in sats.get("sats", []))
    if truth > 0.0:
        tot = st3["total_e"][0]
        row("crossing 30 s: image electrons vs the truth list (%d streaks)" % sats["count"], tot, truth,
            (tot / truth - 1.0) * 100.0, 3.0, "%")
    else:
        rows.append({"check": "crossing 30 s", "pass": False, "note": "no satellite crossed the frame"})
    sky_colour_rows(nth, row, rows)
    return rows, bad


# The natural sky's broadband colours at two dark sites (zenith, dark time): Patat 2003, A&A 400, 1183, Table 4
# (Paranal: U 22.28, B 22.64, V 21.61, R 20.87, I 19.71) and Benn & Ellison 1998, La Palma Tech. Note 115 (U 22.0,
# B 22.7, V 21.9, R 21.0, I 20.0). The model's natural term must fall inside their range, widened by 0.1 mag.
NATURAL_COLOURS = {"B": (0.80, 1.03), "R": (-0.90, -0.74), "I": (-1.90, -1.90)}   # m_band - m_V
COLOUR_TOL = 0.01        # mag: the app's band colour against sky_spectra.py's
BAND_TOL = 0.5           # %: a colour sensor's band level against sky_spectra.py's
SCENE_HUE_TOL = 10.0     # %: the scene render's band ratios at the zenith against the model's
LAMP_MEAN_TOL = 6.0      # %: the eye's ground lamps' mean colour against its city dome's (per ratio)


def sky_terms(sk):
    """starSkyLum's terms (natural, city, twilight, moon, beam) from a `stars skymag` result, linear 10^(-0.4 B)."""
    L = 10.0 ** (-0.4 * sk["sky_mag"])
    Lp = 10.0 ** (-0.4 * 22.0)
    moon = 10.0 ** (-0.4 * sk["moon_mag"]) if sk["moon_mag"] < 90.0 else 0.0
    beam = L - 10.0 ** (-0.4 * sk["sky_mag_no_beams"])
    city = Lp * sk["city_ratio"]
    tw = max(L - Lp - city - moon - beam, 0.0)
    return L, {"natural": Lp, "city": city, "twilight": tw, "moon": moon, "beam": beam}


def sky_colour_rows(nth, row, rows):
    sys.path.insert(0, HERE)
    import sky_spectra as ss

    def expected_lum(terms, band, bayer, lat, lon):
        led, cool = ss.city_style_led(lat, lon)
        return sum(v * ss.band_factor(ss.term_spec(t, led, cool), band, bayer) for t, v in terms.items())

    def lum_of(stats, state, b=0, T=10.0):
        return stats["background_expected_e"][b] / (state["sensor"]["instrument"]["bands"][b]["sky_e_per_px_s_mag0"] * T)

    DARK, CITY = (19.82, -155.47), (33.45, -112.07)
    sk_d, sk_c = nth("stars skymag", 1), nth("stars skymag", 2)
    Ld, terms_d = sky_terms(sk_d)
    Lc, terms_c = sky_terms(sk_c)
    # 7a: V levels unchanged (the hand value of `stars skymag`, the colour is not in V)
    for name, st, sk in (("dark site", nth("sensor stats", 4), sk_d), ("Phoenix", nth("sensor stats", 10), sk_c)):
        bg = st["background_expected_e"][0]
        exp = sky_rate(sk["sky_mag"]) * 10.0
        row("sky colour: V level at the %s zenith, %.3f mag/arcsec2 (e-/px)" % (name, sk["sky_mag"]), bg, exp,
            (bg / exp - 1.0) * 100.0, 0.05, "%")
    # 7b: the dark site through B, R, I: the band's colour against V, app vs sky_spectra.py
    lv = lum_of(nth("sensor stats", 4), nth("sensor state", 0))
    for k, band in enumerate(["B", "R", "I"]):
        lb = lum_of(nth("sensor stats", 5 + k), nth("sensor state", 1 + k))
        app = -2.5 * math.log10(lb / lv)
        exp = -2.5 * math.log10(expected_lum(terms_d, band, False, *DARK) / Ld)
        row("sky colour: dark zenith %s - V (mag)" % band, app, exp, app - exp, COLOUR_TOL, "mag")
    # 7c: the natural term's colours against the two sites' measured dark skies
    for k, band in enumerate(["B", "R", "I"]):
        f = nth("sensor state", 1 + k)["sensor"]["sky_colour"]["terms"]["natural"][0]
        c = -2.5 * math.log10(f)
        lo, hi = NATURAL_COLOURS[band]
        mid = 0.5 * (lo + hi)
        err = 0.0 if lo - 0.1 <= c <= hi + 0.1 else (c - mid)
        row("sky colour: natural sky %s - V vs Patat 2003 / Benn & Ellison 1998 [%.2f, %.2f] (mag)" % (band, lo, hi),
            c, mid, err, 1e-9, "mag")
    # 7d: the colour lens, per band, at the dark site and in Phoenix
    for name, st, sta, terms, place in (("dark site", nth("sensor stats", 8), nth("sensor state", 4), terms_d, DARK),
                                        ("Phoenix", nth("sensor stats", 9), nth("sensor state", 5), terms_c, CITY)):
        got = []
        for b, band in enumerate(["R", "G", "B"]):
            lb = lum_of(st, sta, b)
            exp = expected_lum(terms, band, True, *place)
            got.append(lb)
            row("sky colour: %s zenith, colour lens %s (x zero-colour rate)" % (name, band), lb, exp,
                (lb / exp - 1.0) * 100.0, BAND_TOL, "%")
        sun = [ss.band_factor((ss.sun, []), band, True) for band in ["R", "G", "B"]]
        bal = [got[i] / sun[i] for i in range(3)]
        rows[-1]["daylight_balanced_rgb_g1"] = [bal[0] / bal[1], 1.0, bal[2] / bal[1]]
        rows[-1]["lamp_mix_app"] = [sta["sensor"]["sky_colour"]["lamp_led"], sta["sensor"]["sky_colour"]["lamp_cool"]]
        rows[-1]["lamp_mix_ref"] = list(ss.city_style_led(*place))
    # 7f: the eye's city dome colour in Phoenix (cloud.cityGlowTint, `sensor state` -> sky_colour.eye_city_rgb) against
    # sky_spectra.py's skyglow through the colour lens over the Sun's, at luminance 1: the eye and a colour frame agree
    eye = nth("sensor state", 5)["sensor"]["sky_colour"].get("eye_city_rgb")
    led, cool = ss.city_style_led(*CITY)
    f = [ss.band_factor(ss.term_spec("city", led, cool), b, True) / ss.band_factor((ss.sun, []), b, True) for b in "RGB"]
    y = 0.2126 * f[0] + 0.7152 * f[1] + 0.0722 * f[2]
    if not eye:
        rows.append({"check": "sky colour: the eye's city dome colour in Phoenix", "pass": False, "note": "no eye_city_rgb"})
    else:
        for b, band in enumerate("RGB"):
            row("sky colour: eye's city dome %s in Phoenix (luminance 1)" % band, eye[b], f[b] / y,
                (eye[b] / (f[b] / y) - 1.0) * 100.0, BAND_TOL, "%")
    # 7g: the eye's natural and moonlit night sky colours (cloud.nightSkyTint / moonSkyTint, `sensor state` ->
    # sky_colour.eye_natural_rgb / eye_moon_rgb) against sky_spectra.py the same way (sky-bodies.md "The eye's night
    # colours")
    sc = nth("sensor state", 5)["sensor"]["sky_colour"]
    for term, key in (("natural", "eye_natural_rgb"), ("moon", "eye_moon_rgb")):
        e = sc.get(key)
        f = [ss.band_factor(ss.term_spec(term), b, True) / ss.band_factor((ss.sun, []), b, True) for b in "RGB"]
        y = 0.2126 * f[0] + 0.7152 * f[1] + 0.0722 * f[2]
        if not e:
            rows.append({"check": "sky colour: the eye's %s sky colour" % term, "pass": False, "note": "no " + key})
            continue
        for b, band in enumerate("RGB"):
            row("sky colour: eye's %s sky %s (luminance 1)" % (term, band), e[b], f[b] / y,
                (e[b] / (f[b] / y) - 1.0) * 100.0, BAND_TOL, "%")
    # 7h: the eye's direct street lamps (shaders/include/city_lamps.glsl, terrain.md "City lamp colours") use the
    # unscattered lamp spectra (photo::cityLampRgb, no Rayleigh scatter() blue-shift): their mean at Phoenix's mix
    # matches the app's eye_city_lamp_rgb (photo::cityLampMixRgb, cloud.cityLampTint) within LAMP_MEAN_TOL.
    import re
    src = open(os.path.join(REPO, "shaders", "include", "city_lamps.glsl"), encoding="utf-8").read()
    lamps = [[float(x) for x in re.search(r"%s\s*=\s*vec3\(([^)]*)\)" % n, src).group(1).split(",")]
             for n in ("kLampSodium", "kLampLedW", "kLampLedC", "kLampHalide")]
    w = ss.lamp_shares(*ss.city_style_led(*CITY))   # x kCityLedShare (the luminance hold scales all four alike)
    m = [sum(w[j] * lamps[j][b] for j in range(4)) for b in range(3)]
    eye_lamp = nth("sensor state", 5)["sensor"]["sky_colour"].get("eye_city_lamp_rgb")
    if eye_lamp:
        for b, pair in ((0, "R/G"), (2, "B/G")):
            got, exp = m[b] / m[1], eye_lamp[b] / eye_lamp[1]
            row("sky colour: eye's ground lamps' mean %s in Phoenix vs direct mix" % pair, got, exp,
                (got / exp - 1.0) * 100.0, LAMP_MEAN_TOL, "%")
    else:
        rows.append({"check": "sky colour: eye's ground lamps' mean in Phoenix vs direct mix", "pass": False, "note": "no eye_city_lamp_rgb"})
    # 7f, 7h and 7d once more with "City lamp colour" at 1 (clouds.city_lamp_colour): the eye's dome, its ground lamps' mean and the
    # colour lens's sky all follow the 2040 lamps (city_lamps.glsl cityLedShare, photo::cityLampShares).
    st1, sta1 = nth("sensor stats", 11), nth("sensor state", 7)
    sc1 = sta1["sensor"]["sky_colour"]
    row("sky colour: City lamp colour at the real end", sc1.get("lamp_real", 0.0), 1.0, (sc1.get("lamp_real", 0.0) - 1.0) * 100.0, 0.01, "%")
    f = [ss.band_factor(ss.term_spec("city", led, cool, 1.0), b, True) / ss.band_factor((ss.sun, []), b, True) for b in "RGB"]
    y = 0.2126 * f[0] + 0.7152 * f[1] + 0.0722 * f[2]
    for b, band in enumerate("RGB"):
        row("sky colour: real lamps, eye's city dome %s in Phoenix (luminance 1)" % band, sc1["eye_city_rgb"][b], f[b] / y,
            (sc1["eye_city_rgb"][b] / (f[b] / y) - 1.0) * 100.0, BAND_TOL, "%")
    w = ss.lamp_shares(led, cool, 1.0)
    m = [sum(w[j] * lamps[j][b] for j in range(4)) for b in range(3)]
    for b, pair in ((0, "R/G"), (2, "B/G")):
        got, exp = m[b] / m[1], sc1["eye_city_lamp_rgb"][b] / sc1["eye_city_lamp_rgb"][1]
        row("sky colour: real lamps, eye's ground lamps' mean %s in Phoenix vs direct mix" % pair, got, exp, (got / exp - 1.0) * 100.0, LAMP_MEAN_TOL, "%")
    for b, band in enumerate("RGB"):
        lb = lum_of(st1, sta1, b, st1["exposure_s"])   # ("sensor use" set its own time)
        exp = sum(v * ss.band_factor(ss.term_spec(t, led, cool, 1.0), band, True) for t, v in terms_c.items())
        row("sky colour: real lamps, Phoenix zenith, colour lens %s" % band, lb, exp, (lb / exp - 1.0) * 100.0, BAND_TOL, "%")
    # 7e: the scene render in Phoenix: its zenith's band ratios against the model's
    scn = nth("sensor state", 6)["sensor"].get("scene", {})
    rate = scn.get("centre_e_per_px_s")
    st, sta = nth("sensor stats", 9), nth("sensor state", 5)
    model = [st["background_expected_e"][b] / 10.0 for b in range(3)]
    if not rate or min(rate) <= 0.0:
        rows.append({"check": "sky colour: scene render's zenith colour in Phoenix", "pass": False,
                     "note": "no scene centre rate (status %s)" % scn.get("status")})
    else:
        for b, pair in ((0, "R/G"), (2, "B/G")):
            got, exp = rate[b] / rate[1], model[b] / model[1]
            row("sky colour: scene render, Phoenix zenith %s (electrons)" % pair, got, exp, (got / exp - 1.0) * 100.0,
                SCENE_HUE_TOL, "%")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_gate"))
    ap.add_argument("--exe")
    ap.add_argument("--json", help="also write the rows here")
    ap.add_argument("--accum", choices=["auto", "compute"], default="auto",
                    help="compute = run the gate on the path for a device without float32 blending (sensor_accum.comp)")
    ap.add_argument("--also", help="a .satcmd file run after the gate's script in the same launch (more exposures, captures)")
    args = ap.parse_args()
    run = args.run
    if not run:
        run = args.out
        os.makedirs(run, exist_ok=True)
        script = os.path.join(run, "sensor_gate.satcmd")
        with open(script, "w") as f:
            f.write(SCRIPT if args.accum == "auto" else SCRIPT.replace("wait settle\n", "wait settle\nsensor set accum=compute\n", 1))
            if args.also:
                with open(args.also) as extra:
                    f.write("\n# --also " + os.path.basename(args.also) + "\n" + extra.read())
        cmd = [sys.executable, os.path.join(HERE, "run.py"), script, "--out", run, "--timeout", "300", "--quiet"]
        if args.exe:
            cmd += ["--exe", args.exe]
        rc = subprocess.run(cmd, cwd=REPO).returncode
        if rc != 0:
            print("sensor_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, bad = measure(run)
    ok = not bad
    print("%-66s %14s %14s %10s %8s  %s" % ("check", "measured", "expected", "error", "limit", ""))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            print("%-66s %14.6g %14.6g %+9.4f%s %7g%s  %s%s" % (r["check"], r["measured"], r["expected"], r["error"],
                  r["unit"] if r["unit"] == "%" else " " + r["unit"], r["limit"], r["unit"] if r["unit"] == "%" else " " + r["unit"],
                  "PASS" if r["pass"] else "FAIL", ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-66s %s  (%s)" % (r["check"], "FAIL", r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    path = args.json or os.path.join(run, "sensor_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("%s  (%s)" % ("GATE PASS" if ok else "GATE FAIL", path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
