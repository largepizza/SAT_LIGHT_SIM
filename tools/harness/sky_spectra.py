#!/usr/bin/env python3
"""The night sky's spectra per term, as photo mode's sensor uses them (docs/subsystems/photo-mode.md, "The sky's colour").

An independent Python implementation of src/photo/SkySpectrum.cpp: the same published inputs, written again here
(numpy-free, standard library), so the sensor gate compares the app's per-band sky electrons with values worked out
without its code. Run it alone to print every term's band factors and colours:

    python tools/harness/sky_spectra.py

A band factor is 10^(-0.4 (m_band - m_V)), each magnitude against the band's own zero-colour reference (Vega for the
Vega bands, a flat f_nu for the AB bands g, r): the term's electrons in a band = its V-band level x the band's
electrons for a zero-colour source x the factor. V's factor is 1 by construction.
"""
import math
import os
import re
import sys

# ── Band response curves (src/photo/Instrument.cpp kCurve*: peak 1, linear between knots) ──
CURVES = {
    ("U", False): [(300, 0.0), (320, 0.25), (340, 0.80), (360, 1.00), (380, 0.70), (400, 0.10), (420, 0.0)],
    ("B", False): [(360, 0.0), (370, 0.030), (380, 0.134), (390, 0.567), (400, 0.920), (410, 0.978), (420, 1.000), (430, 0.978),
                   (440, 0.935), (450, 0.853), (460, 0.740), (470, 0.640), (480, 0.536), (490, 0.424), (500, 0.325), (510, 0.235),
                   (520, 0.150), (530, 0.095), (540, 0.043), (550, 0.009), (560, 0.0)],
    ("V", False): [(470, 0.0), (480, 0.030), (490, 0.163), (500, 0.458), (510, 0.780), (520, 0.967), (530, 1.000), (540, 0.973),
                   (550, 0.898), (560, 0.792), (570, 0.684), (580, 0.574), (590, 0.461), (600, 0.359), (610, 0.270), (620, 0.197),
                   (630, 0.135), (640, 0.081), (650, 0.045), (660, 0.025), (670, 0.017), (680, 0.013), (690, 0.009), (700, 0.0)],
    ("R", False): [(550, 0.0), (560, 0.23), (570, 0.74), (580, 0.91), (590, 0.98), (600, 1.00), (610, 0.98), (620, 0.96),
                   (630, 0.93), (640, 0.90), (650, 0.86), (660, 0.81), (670, 0.78), (680, 0.72), (690, 0.67), (700, 0.61),
                   (710, 0.56), (720, 0.51), (730, 0.46), (740, 0.40), (750, 0.35), (800, 0.14), (850, 0.03), (900, 0.0)],
    ("I", False): [(700, 0.0), (710, 0.024), (720, 0.232), (730, 0.555), (740, 0.785), (750, 0.910), (760, 0.965), (770, 0.985),
                   (780, 0.990), (790, 1.000), (800, 0.990), (810, 0.980), (820, 0.950), (830, 0.910), (840, 0.860), (850, 0.750),
                   (860, 0.560), (870, 0.330), (880, 0.150), (890, 0.030), (900, 0.0)],
    ("r", False): [(540, 0.0), (555, 0.50), (570, 0.95), (620, 1.00), (670, 0.95), (685, 0.50), (700, 0.0)],
    ("g", False): [(385, 0.0), (405, 0.75), (470, 1.00), (530, 0.95), (545, 0.50), (560, 0.0)],
    ("R", True): [(560, 0.0), (570, 0.05), (580, 0.40), (590, 0.85), (600, 1.00), (610, 0.98), (620, 0.95), (630, 0.92),
                  (640, 0.88), (650, 0.84), (660, 0.80), (670, 0.75), (680, 0.70), (690, 0.60), (700, 0.30), (710, 0.0)],
    ("G", True): [(460, 0.0), (470, 0.08), (480, 0.25), (490, 0.55), (500, 0.80), (510, 0.92), (520, 0.98), (530, 1.00),
                  (540, 0.98), (550, 0.93), (560, 0.85), (570, 0.72), (580, 0.55), (590, 0.35), (600, 0.20), (610, 0.12),
                  (620, 0.08), (650, 0.05), (690, 0.05), (700, 0.02), (710, 0.0)],
    ("B", True): [(390, 0.0), (400, 0.45), (420, 0.80), (440, 0.95), (460, 1.00), (480, 0.90), (490, 0.75), (500, 0.52),
                  (510, 0.30), (520, 0.15), (540, 0.05), (560, 0.0)],
}
AB_BANDS = {"g", "r"}


def response(band, bayer, lam):
    k = CURVES.get((band, bayer)) or CURVES.get((band, False))
    if not k or lam <= k[0][0] or lam >= k[-1][0]:
        return 0.0
    for i in range(1, len(k)):
        if lam <= k[i][0]:
            u = (lam - k[i - 1][0]) / (k[i][0] - k[i - 1][0])
            return k[i - 1][1] + (k[i][1] - k[i - 1][1]) * u
    return 0.0


# ── The grid and the references ──
L0, L1 = 300, 1100
GRID = [float(l) for l in range(L0, L1 + 1)]          # 1 nm
JY = 1.51e7
# Vega's photon flux per nm at the Bessell (1979) band centres, 1.51e7 x F_nu / lambda (Instrument.cpp kBands).
VEGA_PTS = [(360.0, 1810.0), (440.0, 4260.0), (550.0, 3640.0), (640.0, 3080.0), (790.0, 2550.0)]


def interp_log(pts, lam):
    """Log-linear interpolation, extrapolated with the end slopes."""
    if lam <= pts[0][0]:
        a, b = pts[0], pts[1]
    elif lam >= pts[-1][0]:
        a, b = pts[-2], pts[-1]
    else:
        i = next(i for i in range(1, len(pts)) if lam <= pts[i][0])
        a, b = pts[i - 1], pts[i]
    u = (lam - a[0]) / (b[0] - a[0])
    return math.exp(math.log(a[1]) + (math.log(b[1]) - math.log(a[1])) * u)


def interp_lin(pts, lam):
    if lam <= pts[0][0]:
        a, b = pts[0], pts[1]
    elif lam >= pts[-1][0]:
        a, b = pts[-2], pts[-1]
    else:
        i = next(i for i in range(1, len(pts)) if lam <= pts[i][0])
        a, b = pts[i - 1], pts[i]
    u = (lam - a[0]) / (b[0] - a[0])
    return a[1] + (b[1] - a[1]) * u


def vega(lam):
    return interp_log([(l, JY * f / l) for l, f in VEGA_PTS], lam)


def ab_flat(lam):
    return JY * 3631.0 / lam


# The Sun's colours against Vega (Ramirez et al. 2012, ApJ 752, 5: U-B 0.166, B-V 0.653, V-Rc 0.356, V-Ic 0.702), as
# m_band - m_V at the band centres, linear in wavelength between them.
SUN_COLOUR = [(360.0, 0.166 + 0.653), (440.0, 0.653), (550.0, 0.0), (640.0, -0.356), (790.0, -0.702)]


def sun(lam):
    return vega(lam) * 10.0 ** (-0.4 * interp_lin(SUN_COLOUR, lam))


def gauss(lam, c, s):
    return math.exp(-0.5 * ((lam - c) / s) ** 2)


def scatter(lam):
    """The night air's scattering of a source's light toward the eye: half Rayleigh (lambda^-4), half aerosol
    (Angstrom exponent 1.3) at 550 nm."""
    x = lam / 550.0
    return 0.5 * x ** -4.0 + 0.5 * x ** -1.3


# ── The terms. Each: (continuum(lam) in photons / nm, [(line nm, photons)]) in one consistent unit per term. ──
R_PHOT = 0.018704231524287653      # photons s^-1 m^-2 arcsec^-2 per Rayleigh (Instrument.h kRayleighPhotons)


def natural():
    """The moonless natural sky at the zenith: zodiacal light + integrated starlight (a solar spectrum, ~half of the
    B and V sky: Noll et al. 2012, A&A 543, A92, Sect. 3.3) + the airglow continuum (80 photons s^-1 m^-2 um^-1
    arcsec^-2 at 543 nm, Noll et al. Table 2) + the airglow lines at their Table 2 means (solar cycles 19-23):
    [OI] 557.7 nm 190 R, Na I D 43 R, [OI] 630.0 + 636.4 nm 190 R (3:1), OH (6-1)..(6-2) 3200 R over 642-858 nm,
    O2 b-X(0-1) 864.5 nm 320 R. Units: photons s^-1 m^-2 nm^-1 arcsec^-2."""
    zl = 0.10 / sun(550.0)
    cont_pts = [(300.0, 0.040), (400.0, 0.050), (500.0, 0.070), (543.0, 0.080), (700.0, 0.080), (850.0, 0.140), (1100.0, 0.140)]

    def cont(lam):
        return zl * sun(lam) + interp_lin(cont_pts, lam)
    lines = [(557.7, 190.0), (589.0, 21.5), (589.6, 21.5), (630.0, 142.5), (636.4, 47.5), (864.5, 320.0)]
    # The OH Meinel bands in 642-858 nm (3200 R), each spread over ~10 nm (its P / Q / R branches); the (7-3) band at
    # 882 nm beyond that range at the (6-2) band's strength.
    oh = [(650.0, 350.0), (690.0, 300.0), (728.0, 400.0), (772.0, 350.0), (791.0, 600.0), (834.0, 1200.0), (882.0, 1100.0)]
    for c, r in oh:
        for d, w in ((-4.0, 0.35), (0.0, 0.3), (4.0, 0.35)):
            lines.append((c + d, r * w))
    return cont, [(l, r * R_PHOT) for l, r in lines]


def lamp_hps():
    """High-pressure sodium (energy spectrum: the pressure-broadened, self-reversed D band, the 568.8 / 615.4 / 498.3 /
    466.7 / 819.5 nm Na lines), after published HPS spectra (e.g. Elvidge et al. 2010, Sensors 10, 3961, Fig. 2)."""
    def e(lam):
        return (1.0 * gauss(lam, 582.0, 7.0) + 0.9 * gauss(lam, 597.0, 7.0) + 0.25 * gauss(lam, 590.0, 25.0)
                - 0.6 * gauss(lam, 589.3, 2.0) + 0.6 * gauss(lam, 568.5, 1.5) + 0.45 * gauss(lam, 615.7, 1.5)
                + 0.12 * gauss(lam, 498.2, 1.5) + 0.06 * gauss(lam, 466.7, 1.5) + 0.5 * gauss(lam, 819.5, 2.0)
                + (0.02 if 400.0 <= lam <= 560.0 else 0.0))
    return lambda lam: max(e(lam), 0.0) * lam


def lamp_led(blue):
    """Phosphor-converted white LED: a 450 nm InGaN pump (sigma 10 nm) + a broad phosphor (sigma 75 nm), energy. The
    pump's height and the phosphor's peak are set so the lamp's colour in the colour sensor's bands is the Planckian
    locus's at its CCT (street LEDs are binned on it, ANSI C78.377): warm 4000 K pump 1.1 x the phosphor's peak at
    600 nm; cool 5000 K pump 1.6, phosphor at 590 nm."""
    if blue == "warm":
        return lambda lam: (1.1 * gauss(lam, 450.0, 10.0) + gauss(lam, 600.0, 75.0)) * lam
    return lambda lam: (1.6 * gauss(lam, 450.0, 10.0) + gauss(lam, 590.0, 75.0)) * lam


def planck_photons(T):
    return lambda lam: (lam * 1e-9) ** -4 / (math.exp(1.4388e7 / (lam * T)) - 1.0)


def city_style_led(lat, lon):
    """The city lights' lamp mix at a place (sat_sky.frag cityStyleWeights + kCsLamp, at the regional mean: density
    0.5, the noise's mean 0.5): (LED share, cool-white share of the LEDs)."""
    ux, uy, uz = math.cos(math.radians(lat)) * math.cos(math.radians(lon)), math.cos(math.radians(lat)) * math.sin(math.radians(lon)), math.sin(math.radians(lat))
    la = math.degrees(math.asin(max(-1.0, min(1.0, uz)))) + 2.5 * math.sin(3.1 * ux + 4.3 * uy + 1.1) + 1.5 * math.sin(7.9 * uy - 5.3 * uz)
    lo = math.degrees(math.atan2(uy, ux)) + 3.0 * math.sin(2.7 * uz + 5.1 * ux + 0.4) + 1.5 * math.sin(8.3 * ux + 6.1 * uz)

    def ss(a, b, x):
        t = max(0.0, min(1.0, (x - a) / (b - a)))
        return t * t * (3.0 - 2.0 * t)

    def box(b, s=3.0):
        return ss(b[0] - s, b[0] + s, la) * (1.0 - ss(b[1] - s, b[1] + s, la)) * ss(b[2] - s, b[2] + s, lo) * (1.0 - ss(b[3] - s, b[3] + s, lo))
    w = [box((24, 72, -170, -52)) + box((-48, -9, 112, 180)), box((-56, 24, -118, -34)), box((34, 46.5, -10, 42)),
         box((46.5, 72, -25, 30)) + 0.5 * box((46.5, 60, 30, 42)), box((12, 34, -18, 62)) + box((34, 46, 42, 75)),
         box((-36, 12, -20, 52)), box((5, 34, 62, 97)) + 0.6 * box((-11, 21, 95, 130)),
         box((21, 46, 97, 146)) + 0.4 * box((-11, 21, 95, 130)), box((46, 75, 42, 180)) + 0.5 * box((46.5, 60, 30, 42))]
    s = sum(w)
    w = [x / s for x in w] if s >= 1e-3 else [1.0 / 9.0] * 9
    lamp = [(0.05, 0.3), (-0.25, 0.3), (0.0, 0.25), (0.1, 0.4), (0.0, 0.5), (-0.2, 0.3), (0.0, 0.5), (0.2, 0.75), (-0.2, 0.3)]
    lx = sum(wi * l[0] for wi, l in zip(w, lamp))
    ly = sum(wi * l[1] for wi, l in zip(w, lamp))
    led = max(0.05, min(0.95, 0.55 + lx + 0.35 * 0.5))
    return led, ly


def city_led_share():
    """kCityLedShare (shaders/include/city_lamps.glsl; photo::kCityLedShare holds the same number): the light's LED
    share is this x the place's style share."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "shaders", "include", "city_lamps.glsl")
    src = open(path, encoding="utf-8").read()
    return float(re.search(r"const float kCityLedShare\s*=\s*([0-9.]+)", src).group(1))


def city_old_lamps():
    """kCityOldLamps (city_lamps.glsl; photo::kCityOldLamps): the share left of a style's sodium lamps in the real 2040 mix."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "shaders", "include", "city_lamps.glsl")
    return float(re.search(r"const float kCityOldLamps\s*=\s*([0-9.]+)", open(path, encoding="utf-8").read()).group(1))


def lamp_shares(led, cool, real=0.0):
    """The four lamps' shares of a place's light (photo::cityLampShares, city_lamps.glsl cityLampShares): sodium,
    warm LED, cool LED, metal halide, at the style's LED share `led` x kCityLedShare; toward the lamps 2040 will have by
    `real` ("City lamp colour", clouds.city_lamp_colour)."""
    led = led * city_led_share() * (1.0 - real) + (1.0 - city_old_lamps() * (1.0 - led)) * real
    wS = 0.85 * (1.0 - cool)
    return [1.0 - led, led * wS, led * (0.85 - wS), led * 0.15]


def city(led, cool, real=0.0):
    """The skyglow: the place's lamp mix (lamp_shares: the luminance shares of sodium, warm LED, cool LED and metal
    halide ~ a 4200 K continuum, at the style's LED share x kCityLedShare) x scatter()."""
    w = lamp_shares(led, cool, real)
    parts = [(w[0], lamp_hps()), (w[1], lamp_led("warm")), (w[2], lamp_led("cool")), (w[3], planck_photons(4200.0))]
    norm = []
    for w, f in parts:
        v = sum(f(l) * response("V", False, l) for l in GRID)
        norm.append((w / v, f))
    return (lambda lam: scatter(lam) * sum(k * f(lam) for k, f in norm)), []


def moon():
    """The moonlit sky: the Moon's light (the Sun's, reddened by the lunar albedo's slope: B-V 0.92 against the Sun's
    0.65, Allen's Astrophysical Quantities) x scatter()."""
    return (lambda lam: sun(lam) * max(1.0 + 0.0022 * (lam - 550.0), 0.05) * scatter(lam)), []


CHAPPUIS_PEAK, CHAPPUIS_NM, CHAPPUIS_SIG = 5.2e-21, 602.0, 55.0   # cm^2 (Burrows et al. 1999; Serdyuchenko et al. 2014)
OZONE_COLUMN = 8.07e18          # molecules / cm^2 (300 DU)
TWILIGHT_SLANT = 10.0           # the sunlight's ozone air mass on its grazing path to the scattering layer


def twilight():
    """The twilight sky: sunlight Rayleigh-scattered high up (lambda^-4) after a grazing path through the ozone layer,
    whose Chappuis band takes the yellow-orange out (Hulburt 1953, JOSA 43, 113: why the zenith stays blue)."""
    def f(lam):
        tau = CHAPPUIS_PEAK * gauss(lam, CHAPPUIS_NM, CHAPPUIS_SIG) * OZONE_COLUMN * TWILIGHT_SLANT
        return sun(lam) * (lam / 550.0) ** -4.0 * math.exp(-tau)
    return f, []


def beam():
    """The Reflect-Orbital beams' glow: sunlight off the mirrors, scattered by the air (sun x scatter())."""
    return (lambda lam: sun(lam) * scatter(lam)), []


def band_signal(spec, band, bayer):
    cont, lines = spec
    s = sum(cont(l) * response(band, bayer, l) for l in GRID)
    return s + sum(p * response(band, bayer, l) for l, p in lines)


def ref_signal(band, bayer):
    ref = ab_flat if band in AB_BANDS else vega
    return sum(ref(l) * response(band, bayer, l) for l in GRID)


def band_factor(spec, band, bayer):
    if band == "V" and not bayer:
        return 1.0
    v = band_signal(spec, "V", False) / ref_signal("V", False)
    return band_signal(spec, band, bayer) / ref_signal(band, bayer) / v


TERMS = ["natural", "city", "twilight", "moon", "beam"]


def term_spec(name, led=0.7, cool=0.3, real=0.0):
    return {"natural": natural, "twilight": twilight, "moon": moon, "beam": beam}[name]() if name != "city" else city(led, cool, real)


def lamp_glsl():
    """shaders/include/city_lamps.glsl: each lamp seen directly (no scatter(), through the colour lens over the Sun's:
    photo::cityLampRgb's basis), at the luminance of the hand colour it replaced."""
    old = [("kLampSodium", lamp_hps(), (1.28, 0.90, 0.42)), ("kLampLedW", lamp_led("warm"), (1.04, 0.99, 0.90)),
           ("kLampLedC", lamp_led("cool"), (0.90, 0.98, 1.14)), ("kLampHalide", planck_photons(4200.0), (1.02, 1.00, 0.96))]
    sunf = [band_factor((sun, []), b, True) for b in "RGB"]
    lum = lambda c: 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]
    for name, f, was in old:
        v = sum(f(l) * response("V", False, l) for l in GRID)
        c = [sum(f(l) / v * response(b, True, l) for l in GRID) / ref_signal(b, True) / sunf[i]
             for i, b in enumerate("RGB")]
        k = lum(was) / lum(c)
        print("const vec3 %-11s = vec3(%.3f, %.3f, %.3f);" % (name, c[0] * k, c[1] * k, c[2] * k))
    return 0


def main():
    if "--lamps" in sys.argv:
        return lamp_glsl()
    sites =[("Phoenix", 33.45, -112.07), ("Tokyo", 35.68, 139.69), ("Sao Paulo", -23.55, -46.63), ("London", 51.5, -0.12)]
    bands = [("U", False), ("B", False), ("V", False), ("R", False), ("I", False), ("g", False), ("r", False),
             ("R", True), ("G", True), ("B", True)]
    sunf = {b: band_factor((sun, []), *b) for b in bands}
    print("%-22s" % "term" + "".join("%9s" % (b + ("*" if y else "")) for b, y in bands) + "   (* = colour sensor)")
    print("%-22s" % "sun" + "".join("%9.4f" % sunf[b] for b in bands))
    rows = [(t, term_spec(t)) for t in TERMS if t != "city"]
    for name, la, lo in sites:
        led, cool = city_style_led(la, lo)
        rows.append(("city %s %.2f/%.2f" % (name, led, cool), city(led, cool)))
    for name, spec in rows:
        f = {b: band_factor(spec, *b) for b in bands}
        print("%-22s" % name + "".join("%9.4f" % f[b] for b in bands))
        mags = {b: -2.5 * math.log10(f[b]) for b in bands}
        wb = [f[("R", True)] / sunf[("R", True)], f[("G", True)] / sunf[("G", True)], f[("B", True)] / sunf[("B", True)]]
        print("%-22s  B-V %.2f  V-R %.2f  V-I %.2f   colour camera / Sun (R G B, G = 1): %.3f %.3f %.3f"
              % ("", mags[("B", False)], -mags[("R", False)], -mags[("I", False)], wb[0] / wb[1], 1.0, wb[2] / wb[1]))
    nat = natural()
    v = band_signal(nat, "V", False) / ref_signal("V", False)
    print("natural sky V = %.2f mag/arcsec^2 (the model's own level; the app keeps its 22.0)" % (-2.5 * math.log10(v)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
