"""Light and orbits: the drawn scenes (SCRIPT.md).

Each class is one scene with ONE line of on-screen text (LineScene.LINE), in the app's Midnight look
(vidkit/apptheme.py): black frame, white strokes, the app's white icons, amber for sunlight, cyan for the observer
and the dawn band, the HUD's red for the one thing pointed at. No headings and no sublines.

Numbers come from the files the project's data steps write (python -m vidkit data light_and_orbits):
  lobes/*.lobes.json      SatModelTool --dump-json (the spheres' facet-by-facet brightness, the Starlink facets)
  bench/*.json            SatModelTool --run-benchmark (published magnitudes against the model)
  off_terminator.json, line_profile.json   read from the running app (make_probe.py / read_probe.py)
Render one scene:  python -m vidkit render light_and_orbits Tilt
"""
from __future__ import annotations

import json
import math

import numpy as np
from manim import (
    DOWN, LEFT, ORIGIN, PI, RIGHT, UP, Arc, Arrow, Circle, Create, DashedLine, Dot, Ellipse, FadeIn, FadeOut,
    ImageMobject, LaggedStart, Line, Polygon, Rectangle, ValueTracker, VGroup, VMobject, always_redraw, linear, smooth,
)
from manim.constants import RendererType  # noqa: F401  (keeps manim's lazy imports honest on 0.19)

import vidkit
from vidkit import apptheme, theme
from vidkit.data import BenchRun, LobeDump
from vidkit.geom import mix_colors
from vidkit.plots import ChartFrame
from vidkit.theme import LineScene, text

DATA = vidkit.project_data()
WHITE = theme.TEXT
GREY = apptheme.hexc("textPrimary")
DIM = theme.MUTED
FAINT = apptheme.hexc("fieldBorderHv")
SUNC = theme.SUN          # sunlight, the dusk band
OBSC = theme.SKY          # the observer, the dawn band
RED = theme.ACCENT

RE_KM = 6371.0
ALT_KM = 565.0
INCL_OFF_DEG = 7.64       # the 565 km sun-synchronous plane's tilt from the pole (97.64 - 90)
ECLIPSE_DEG = 90.0 - math.degrees(math.asin(RE_KM / (RE_KM + ALT_KM)))  # 23.3
MONTHS = "JFMAMJJASOND"
MONTH_NAMES = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October",
               "November", "December"]
MONTH_DAYS = [31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]  # 2036


def icon(name: str, height: float = 0.6) -> ImageMobject:
    """One of the app's white pixel icons, drawn with hard pixels as the app draws them."""
    im = ImageMobject(str(apptheme.icon(name)))
    im.set_resampling_algorithm(0)  # nearest
    im.height = height
    return im


def v(x, y):
    return np.array([x, y, 0.0])


def unit(a):
    a = np.asarray(a, float)
    return a / np.linalg.norm(a)


def rot(deg):
    a = math.radians(deg)
    return np.array([[math.cos(a), -math.sin(a), 0], [math.sin(a), math.cos(a), 0], [0, 0, 1]])


def ray(a, b, color=SUNC, width=3.0, opacity=1.0, tip=True):
    if tip:
        return Arrow(a, b, buff=0, color=color, stroke_width=width, stroke_opacity=opacity,
                     max_tip_length_to_length_ratio=0.06, tip_length=0.16)
    return Line(a, b, color=color, stroke_width=width, stroke_opacity=opacity)


def mirror(center, normal, length=2.6):
    """A flat mirror seen edge-on: a white face on the side of `normal`, a dark back behind it."""
    n = unit(normal)
    t = np.array([-n[1], n[0], 0.0])
    a, b = center - t * length / 2, center + t * length / 2
    back = Line(a - n * 0.07, b - n * 0.07, color=FAINT, stroke_width=9)
    face = Line(a, b, color=WHITE, stroke_width=5)
    return VGroup(back, face)


def month_of(day):
    d = int(day) % 366
    for i, n in enumerate(MONTH_DAYS):
        if d < n:
            return i
        d -= n
    return 11


def month_start(i):
    return sum(MONTH_DAYS[:i])


# ─────────────────────────────────────────────────────────────────────────────────────────────────────────────
class Mirror(LineScene):
    LINE = "A flat mirror sends sunlight one way"

    def body(self):
        c = v(0.4, -0.9)
        sun = icon("sky-solar", 0.9).move_to(v(-5.6, 2.9))
        d_in = unit([1.0, -0.62, 0])  # the light's direction of travel
        tilt = ValueTracker(0.0)

        def scene():
            n = rot(tilt.get_value()) @ np.array([0.0, 1.0, 0.0])
            m = mirror(c, n, 3.0)
            t = np.array([-n[1], n[0], 0.0])
            r = d_in - 2 * np.dot(d_in, n) * n
            g = VGroup(m)
            for k in (-1.0, 0.0, 1.0):
                hit = c + t * 0.9 * k
                g.add(ray(hit - d_in * 5.2, hit), ray(hit, hit + r * 4.6))
            g.add(DashedLine(c, c + n * 1.7, color=DIM, stroke_width=2, dash_length=0.1))
            return g

        self.add(sun)
        self.play(FadeIn(sun), run_time=0.4)
        g = always_redraw(scene)
        self.play(FadeIn(g), run_time=1.2)
        self.wait(0.8)
        self.play(tilt.animate.set_value(13), run_time=1.8, rate_func=smooth)
        self.play(tilt.animate.set_value(-11), run_time=2.4, rate_func=smooth)
        self.play(tilt.animate.set_value(0), run_time=1.6, rate_func=smooth)


class Cone(LineScene):
    LINE = "The beam is as wide as the Sun's disc: half a degree"

    def body(self):
        # Not to scale: the half degree is drawn as 12 so it can be seen.
        sun_c, sun_r = v(-5.4, 2.75), 0.5
        sun = Circle(radius=sun_r, color=SUNC, fill_color=SUNC, fill_opacity=1.0, stroke_width=0).move_to(sun_c)
        m_c = v(-1.4, 2.2)
        ground_y = -2.1
        ground = Line(v(-6.6, ground_y), v(6.6, ground_y), color=FAINT, stroke_width=2)
        d0 = unit(m_c - sun_c)                 # the light's direction of travel from the Sun's centre
        r0 = unit([0.55, -1.0, 0.0])           # where the mirror sends it
        n = unit(r0 - d0)
        m = mirror(m_c, n, 1.3)
        perp = np.array([-d0[1], d0[0], 0.0])
        rays_in = VGroup(*[Line(sun_c + perp * sun_r * s, m_c, color=SUNC, stroke_width=2.5) for s in (-1, 1)])
        half = 6.0
        edges = []
        for s in (-1, 1):
            r = rot(half * s) @ r0
            edges.append(m_c + r * ((ground_y - m_c[1]) / r[1]))
        cone = Polygon(m_c, edges[0], edges[1], color=SUNC, fill_color=SUNC, fill_opacity=0.22, stroke_width=2.5)
        a0 = math.atan2(r0[1], r0[0])
        arc = Arc(radius=1.7, start_angle=a0 - math.radians(half), angle=2 * math.radians(half), color=WHITE,
                  stroke_width=3).move_arc_center_to(m_c)
        lab = text("0.53°", 32, WHITE).move_to(m_c + r0 * 1.7 + v(0.95, 0.1))
        spot = Line(edges[0], edges[1], color=WHITE, stroke_width=7)
        spot_lab = text("5 km wide from 565 km up", 26, GREY).next_to(spot, UP, buff=0.3).shift(RIGHT * 2.9)
        self.play(FadeIn(sun), FadeIn(m), Create(ground), run_time=0.8)
        self.play(Create(rays_in), run_time=1.0)
        self.play(FadeIn(cone), run_time=1.2)
        self.play(Create(arc), FadeIn(lab), run_time=0.8)
        self.wait(0.8)
        self.play(Create(spot), FadeIn(spot_lab), run_time=0.9)
        self.wait(1.6)


class Tilt(LineScene):
    LINE = "Tilt the mirror and the beam moves"

    def body(self):
        sat = v(0.0, 2.35)
        ground_y = -2.1
        ground = Line(v(-6.6, ground_y), v(6.6, ground_y), color=FAINT, stroke_width=2)
        # The Sun is on the horizon to the left: its light travels to the right.
        sun = icon("sky-solar", 0.8).move_to(v(-6.2, 2.35))
        inrays = VGroup(*[ray(v(-5.4, 2.35 + dy), v(-0.5, 2.35 + dy)) for dy in (-0.18, 0.0, 0.18)])
        t = ValueTracker(30.0)  # the mirror normal's angle from nadir toward the Sun, degrees

        def beam():
            a = math.radians(t.get_value())
            n = np.array([-math.sin(a), -math.cos(a), 0.0])
            d = np.array([1.0, 0.0, 0.0])
            r = d - 2 * np.dot(d, n) * n
            k = (ground_y - sat[1]) / r[1]
            hit = sat + r * k
            w = 0.16
            g = VGroup(Polygon(sat, hit + v(-w, 0), hit + v(w, 0), color=SUNC, fill_color=SUNC, fill_opacity=0.3,
                               stroke_width=2),
                       mirror(sat, n, 1.2),
                       Line(hit + v(-0.3, 0), hit + v(0.3, 0), color=WHITE, stroke_width=7))
            g.add(text(f"{t.get_value():.0f}°", 30, WHITE).move_to(sat + v(1.15, 0.45)))
            return g

        nadir = DashedLine(sat, v(0.0, ground_y), color=DIM, stroke_width=2, dash_length=0.1)
        self.play(FadeIn(sun), Create(ground), FadeIn(nadir), run_time=0.7)
        self.play(LaggedStart(*[Create(r) for r in inrays], lag_ratio=0.15), run_time=0.9)
        b = always_redraw(beam)
        self.play(FadeIn(b), run_time=0.8)
        self.wait(0.5)
        self.play(t.animate.set_value(56), run_time=3.2, rate_func=smooth)
        self.play(t.animate.set_value(34), run_time=2.6, rate_func=smooth)
        self.play(t.animate.set_value(45), run_time=1.6, rate_func=smooth)
        self.wait(0.6)


class TwoLobes(LineScene):
    LINE = "Two mirrors give two flashes, where the geometry says"

    def body(self):
        prof = json.load(open(DATA / "line_profile.json"))
        # f runs 0 (the behind mirror's predicted point) to 1 (the ahead one's) along the ground line: its length in km.
        p0, p1 = min(prof, key=lambda p: p["f"]), max(prof, key=lambda p: p["f"])
        la0, la1 = math.radians(p0["lat"]), math.radians(p1["lat"])
        dlo = math.radians(p1["lon"] - p0["lon"])
        sep = RE_KM * math.acos(min(1.0, math.sin(la0) * math.sin(la1) + math.cos(la0) * math.cos(la1) * math.cos(dlo)))
        sep /= (p1["f"] - p0["f"])
        xs = [(p["f"] - 0.5) * sep for p in prof]
        ys = [min(p["mag"], 6.0) for p in prof]

        # Above: the satellite on its track, a beam to each mirror's ground point.
        fr = ChartFrame(x=(-300, 300), y=(-13, 6), invert_y=True, width=10.5, height=2.7, at=v(0.3, -0.55), color=DIM)
        fr.add_ticks(x=[-200, -100, 0, 100, 200], y=[-12, -6, 0, 6], x_fmt="{:+.0f} km", size=18)
        ylab = text("magnitude", 20, DIM).rotate(PI / 2).next_to(fr.axes[1], LEFT, buff=0.75)
        sat = v(fr.p(0, 0)[0], 3.3)
        gy = fr.origin[1] + fr.h + 0.25
        hits = [v(fr.p(s * sep / 2, 0)[0], gy) for s in (-1, 1)]
        bus = VGroup(Line(sat + v(-0.5, 0.0), sat + v(-0.08, -0.12), color=WHITE, stroke_width=5),
                     Line(sat + v(0.08, -0.12), sat + v(0.5, 0.0), color=WHITE, stroke_width=5))
        beams = VGroup(*[Polygon(sat + v(0.29 * s, -0.06), h + v(-0.07, 0), h + v(0.07, 0), color=SUNC, fill_color=SUNC,
                                 fill_opacity=0.3, stroke_width=2) for s, h in zip((-1, 1), hits)])
        ground = Line(v(fr.origin[0], gy), v(fr.origin[0] + fr.w, gy), color=FAINT, stroke_width=2)
        marks = VGroup(*[DashedLine(h, v(h[0], fr.origin[1]), color=SUNC, stroke_width=2, dash_length=0.09) for h in hits])
        curve = fr.polyline(xs, ys, color=WHITE, width=3)
        self.play(FadeIn(bus), Create(ground), run_time=0.6)
        self.play(FadeIn(beams), run_time=1.0)
        self.play(FadeIn(fr), FadeIn(ylab), run_time=0.8)
        self.play(Create(marks), run_time=0.8)
        self.wait(0.4)
        self.play(Create(curve), run_time=2.6, rate_func=linear)
        peaks = VGroup(*[Dot(fr.p(s * sep / 2, min(ys)), radius=0.08, color=RED) for s in (-1, 1)])
        self.play(FadeIn(peaks), run_time=0.5)
        self.wait(1.8)


def _phase_curve_data(model: str, rho_or_f: float, r: float, matte: bool):
    d = LobeDump(DATA / "lobes" / f"{model}.lobes.json")
    ph, br = d.val_phase, d.val_brute
    i0 = (2.0 / 3.0) * rho_or_f * r * r if matte else rho_or_f * r * r / 4.0
    keep = br > 0
    ph, br = ph[keep], br[keep]
    order = np.argsort(ph)[::55]
    return ph[order], -2.5 * np.log10(br[order] / i0)


def lit_sphere(center, radius, phase_deg, color=WHITE):
    """A sphere seen at a phase angle: the sunlit part as the observer sees it (the Sun to the left)."""
    c = np.asarray(center, float)
    k = math.cos(math.radians(phase_deg))
    pts = [c + radius * np.array([-math.cos(a), math.sin(a), 0]) for a in np.linspace(-PI / 2, PI / 2, 40)]
    pts += [c + radius * np.array([k * math.cos(a), math.sin(a), 0]) for a in np.linspace(PI / 2, -PI / 2, 40)]
    lit = Polygon(*pts, color=color, fill_color=color, fill_opacity=0.92, stroke_width=0)
    return VGroup(Circle(radius=radius, color=FAINT, stroke_width=2).move_to(c), lit)


class MatteSphere(LineScene):
    LINE = "A matte sphere follows the textbook phase curve"

    def body(self):
        ph, dm = _phase_curve_data("demo_sphere_matte", 0.8, 5.0, True)
        fr = ChartFrame(x=(0, 170), y=(0, 6), invert_y=True, width=6.6, height=4.2, at=v(2.9, 0.75), color=DIM)
        fr.add_ticks(x=[0, 45, 90, 135], y=[0, 2, 4, 6], x_fmt="{:.0f}°", size=18)
        xlab = text("phase angle", 20, DIM).next_to(fr.axes[0], DOWN, buff=0.55)
        ylab = text("magnitudes fainter", 20, DIM).rotate(PI / 2).next_to(fr.axes[1], LEFT, buff=0.7)
        xa = np.linspace(0.5, 169.5, 200)
        pa = np.radians(xa)
        ya = -2.5 * np.log10((np.sin(pa) + (PI - pa) * np.cos(pa)) / PI)
        curve = fr.polyline(xa, ya, color=WHITE, width=3)
        dots = VGroup(*[Dot(fr.p(a, b), radius=0.06, color=SUNC) for a, b in zip(ph, dm) if a < 170 and b < 6])
        t = ValueTracker(8.0)
        ball = always_redraw(lambda: lit_sphere(v(-3.9, 0.75), 1.45, t.get_value()))
        mark = always_redraw(lambda: Dot(fr.p(t.get_value(), float(np.interp(t.get_value(), xa, ya))), radius=0.1, color=RED))
        sun = icon("sky-solar", 0.7).move_to(v(-6.3, 0.75))
        self.play(FadeIn(sun), FadeIn(ball), FadeIn(fr), FadeIn(xlab), FadeIn(ylab), run_time=0.9)
        self.play(Create(curve), run_time=1.3)
        self.add(mark)
        self.play(t.animate.set_value(165), LaggedStart(*[FadeIn(d) for d in dots], lag_ratio=0.02), run_time=5.0,
                  rate_func=linear)
        self.wait(1.2)


class PolishedSphere(LineScene):
    LINE = "A polished sphere is equally bright from every side"

    def body(self):
        ph, dm = _phase_curve_data("demo_sphere_mirror", 0.95, 5.0, False)
        fr = ChartFrame(x=(0, 140), y=(-2, 2), invert_y=True, width=6.6, height=4.2, at=v(2.9, 0.75), color=DIM)
        fr.add_ticks(x=[0, 45, 90, 135], y=[-2, -1, 0, 1, 2], x_fmt="{:.0f}°", y_fmt="{:+.0f}", size=18)
        xlab = text("phase angle", 20, DIM).next_to(fr.axes[0], DOWN, buff=0.55)
        ylab = text("magnitudes from constant", 20, DIM).rotate(PI / 2).next_to(fr.axes[1], LEFT, buff=0.7)
        flat = Line(fr.p(0, 0), fr.p(140, 0), color=WHITE, stroke_width=3)
        dots = VGroup(*[Dot(fr.p(a, b), radius=0.06, color=SUNC) for a, b in zip(ph, dm) if a < 140 and abs(b) < 2])
        t = ValueTracker(8.0)
        c, r = v(-3.9, 0.75), 1.45

        def ball():
            # The glint sits where the surface normal bisects the Sun (left) and the observer (toward the viewer).
            a = math.radians(t.get_value())
            g = c + r * np.array([-math.sin(a / 2), 0, 0])
            return VGroup(Circle(radius=r, color=FAINT, fill_color=apptheme.hexc("cardBgSel"), fill_opacity=1.0,
                                 stroke_width=2).move_to(c),
                          Dot(g, radius=0.2, color=WHITE, fill_opacity=0.35), Dot(g, radius=0.09, color=WHITE))

        b = always_redraw(ball)
        mark = always_redraw(lambda: Dot(fr.p(t.get_value(), 0), radius=0.1, color=RED))
        sun = icon("sky-solar", 0.7).move_to(v(-6.3, 0.75))
        self.play(FadeIn(sun), FadeIn(b), FadeIn(fr), FadeIn(xlab), FadeIn(ylab), run_time=0.9)
        self.play(Create(flat), run_time=0.9)
        self.add(mark)
        self.play(t.animate.set_value(136), LaggedStart(*[FadeIn(d) for d in dots], lag_ratio=0.02), run_time=5.0,
                  rate_func=linear)
        self.wait(1.2)


class Earthshine(LineScene):
    LINE = "Edge-on to the Sun, this plate is lit only by the Earth"

    def body(self):
        ec, er = v(0.0, -8.9), 7.6
        earth = Circle(radius=er, color=GREY, stroke_width=2.5, fill_color=apptheme.hexc("cardBgSel"),
                       fill_opacity=1.0).move_to(ec)
        # The day side is to the left (the Sun is on the horizon there).
        day = Arc(radius=er, start_angle=PI / 2, angle=0.42, color=WHITE, stroke_width=7).move_arc_center_to(ec)
        plate_y = 2.35
        plate = VGroup(Line(v(-1.3, plate_y + 0.07), v(1.3, plate_y + 0.07), color=FAINT, stroke_width=9),
                       Line(v(-1.3, plate_y), v(1.3, plate_y), color=WHITE, stroke_width=5))
        sun = icon("sky-solar", 0.8).move_to(v(-6.3, plate_y))
        skim = VGroup(*[ray(v(-5.5, plate_y + dy), v(5.9, plate_y + dy)) for dy in (0.42, -0.42)])
        up = VGroup()
        for x0 in (-2.9, -2.1, -1.3):
            a = v(x0, ec[1] + math.sqrt(er * er - x0 * x0) + 0.08)
            up.add(ray(a, v(x0 * 0.35 - 0.1, plate_y - 0.12), color=WHITE, width=2.5, opacity=0.75))
        self.play(FadeIn(earth), FadeIn(plate), FadeIn(sun), run_time=0.8)
        self.play(LaggedStart(*[Create(r) for r in skim], lag_ratio=0.2), run_time=1.5)
        self.wait(0.7)
        self.play(Create(day), run_time=0.8)
        self.play(LaggedStart(*[Create(r) for r in up], lag_ratio=0.2), run_time=1.6)
        glow = Line(v(-1.3, plate_y - 0.06), v(1.3, plate_y - 0.06), color=WHITE, stroke_width=10, stroke_opacity=0.5)
        self.play(FadeIn(glow), run_time=0.7)
        self.wait(2.2)


class Lobes(LineScene):
    LINE = "A real satellite is a few dozen of these"

    def body(self):
        # OneWeb: 276 facets, 42 lobes once the facets facing the same way are merged (the Starlink models have ~10).
        d = LobeDump(DATA / "lobes" / "oneweb.lobes.json")
        lv = d.levels[0]
        from vidkit.geom import _rgb
        order = np.argsort(-lv.area)
        ranked = {int(li): r for r, li in enumerate(order)}
        tri_lobe = [np.array(_rgb(theme.cat(ranked[int(i)]))) for i in lv.tri_lobe]
        grey = [np.array(_rgb(GREY)) * (0.5 + 0.5 * abs(n[2])) for n in d.normals]
        yaw, mixv = ValueTracker(25.0), ValueTracker(0.0)
        mesh = always_redraw(lambda: d.mesh.draw(mix_colors(grey, tri_lobe, mixv.get_value()), yaw=yaw.get_value(),
                                                 pitch=-24.0, size=9.5, at=v(0, 0.55)))
        count = always_redraw(lambda: text(f"{len(d.area):,} facets" if mixv.get_value() < 0.5 else f"{len(lv.area)} lobes",
                                           34, WHITE).move_to(v(0, 3.45)))
        self.add(mesh)
        self.play(FadeIn(count), yaw.animate(rate_func=linear).set_value(70), run_time=2.6)
        self.play(mixv.animate.set_value(1.0), yaw.animate(rate_func=linear).set_value(120), run_time=2.8)
        self.play(yaw.animate(rate_func=linear).set_value(185), run_time=3.2)


class Benchmarks(LineScene):
    LINE = "Checked against published observations"

    ROWS = [("mallama2020a_original", "Starlink V1.0"), ("mallama2021_visorsat", "Starlink VisorSat"),
            ("mallama2025_starlink_v15", "Starlink V1.5"), ("mallama2023_v2mini", "Starlink V2 Mini"),
            ("mallama2025_dtc", "Starlink Direct-to-Cell"), ("mallama2020b_oneweb", "OneWeb"),
            ("mallama2026_amazon_leo", "Amazon Leo")]

    def body(self):
        rows = []
        for bid, name in self.ROWS:
            hits = sorted((DATA / "bench").glob(f"{bid}__*.json"))
            if not hits:
                continue
            c = BenchRun(hits[0]).metric("mean_m1000")
            if c:
                rows.append((name, float(c["reference"]), float(c["model"])))
        x0, x1 = -0.6, 5.9
        lo, hi = 4.5, 8.5

        def px(m):
            return x0 + (m - lo) / (hi - lo) * (x1 - x0)

        top = 3.2
        axis = Line(v(x0, top - 0.55), v(x1, top - 0.55), color=DIM, stroke_width=2)
        ticks = VGroup()
        for m in range(5, 9):
            p = v(px(m), top - 0.55)
            ticks.add(Line(p, p + v(0, 0.1), color=DIM, stroke_width=2), text(f"mag {m}", 18, DIM).next_to(p, UP, buff=0.16))
        legend = VGroup(Dot(radius=0.09, color=OBSC), text("observed", 20, GREY), Dot(radius=0.09, color=SUNC),
                        text("simulated", 20, GREY)).arrange(RIGHT, buff=0.18).move_to(v(-4.1, top - 0.2))
        legend[2].shift(RIGHT * 0.25)
        legend[3].shift(RIGHT * 0.25)
        g = VGroup()
        for i, (name, ref, mod) in enumerate(rows):
            y = top - 1.25 - i * 0.62
            g.add(VGroup(text(name, 24, WHITE).move_to(v(-4.1, y)).align_to(v(-6.2, 0), LEFT),
                         Line(v(x0, y), v(x1, y), color=apptheme.hexc("cardBorder"), stroke_width=1),
                         Line(v(px(ref), y), v(px(mod), y), color=GREY, stroke_width=3),
                         Dot(v(px(ref), y), radius=0.1, color=OBSC), Dot(v(px(mod), y), radius=0.1, color=SUNC)))
        self.play(FadeIn(axis), FadeIn(ticks), FadeIn(legend), run_time=0.8)
        self.play(LaggedStart(*[FadeIn(r, shift=RIGHT * 0.15) for r in g], lag_ratio=0.22), run_time=3.2)
        self.wait(3.0)


def project(p, yaw_deg=0.0, pitch_deg=18.0):
    """A point in (x east, y north-in-plane, z up) -> the frame, seen from slightly above the equator."""
    a, b = math.radians(yaw_deg), math.radians(pitch_deg)
    x, y, z = p
    x, y = x * math.cos(a) - y * math.sin(a), x * math.sin(a) + y * math.cos(a)
    return np.array([x, z * math.cos(b) + y * math.sin(b), 0.0]), -y * math.cos(b) + z * math.sin(b)


def orbit_ring(raan_deg, incl_deg, radius, center, color, width=3.5):
    """An orbit drawn in perspective-free 3D: the half toward the viewer solid, the far half faint."""
    O, i = math.radians(raan_deg), math.radians(incl_deg)
    P = np.array([math.cos(O), math.sin(O), 0.0])
    Q = np.array([-math.cos(i) * math.sin(O), math.cos(i) * math.cos(O), math.sin(i)])
    front, back, run, was = VGroup(), VGroup(), [], None
    for u in np.linspace(0, 2 * PI, 181):
        p3 = radius * (math.cos(u) * P + math.sin(u) * Q)
        p2, depth = project(p3)
        near = depth >= 0
        if was is not None and near != was and len(run) >= 2:
            (front if was else back).add(VMobject(stroke_color=color, stroke_width=width if was else width * 0.6,
                                                  stroke_opacity=1.0 if was else 0.35).set_points_as_corners(run))
            run = [run[-1]]
        run.append(np.asarray(center) + p2)
        was = near
    if len(run) >= 2:
        (front if was else back).add(VMobject(stroke_color=color, stroke_width=width if was else width * 0.6,
                                              stroke_opacity=1.0 if was else 0.35).set_points_as_corners(run))
    return back, front


class Bulge(LineScene):
    LINE = "Earth's bulge turns the orbit once a year"

    def body(self):
        c = v(0.0, 0.6)
        # The bulge drawn 60 times too large (the real one is 21 km in 6,378).
        earth = Ellipse(width=3.9, height=3.25, color=GREY, stroke_width=2.5, fill_color=apptheme.hexc("cardBgSel"),
                        fill_opacity=1.0).move_to(c)
        axis = DashedLine(c + v(0, -2.6), c + v(0, 2.6), color=DIM, stroke_width=2, dash_length=0.1)
        day = ValueTracker(0.0)

        def rings():
            b, f = orbit_ring(day.get_value() / 366.0 * 360.0 + 20.0, 97.64, 2.45, c, SUNC)
            return b, f

        back = always_redraw(lambda: rings()[0])
        front = always_redraw(lambda: rings()[1])
        month = always_redraw(lambda: text(MONTH_NAMES[month_of(day.get_value())], 30, WHITE).move_to(v(4.9, 3.1)))
        self.add(back)
        self.play(FadeIn(earth), FadeIn(axis), FadeIn(back), run_time=0.8)
        self.add(front)
        self.play(FadeIn(front), FadeIn(month), run_time=0.6)
        self.play(day.animate.set_value(365.0), run_time=7.5, rate_func=linear)
        self.wait(0.6)


class Hour(LineScene):
    LINE = "So it keeps its hour: here, dawn and dusk"

    def body(self):
        # Seen from above the north pole: the Earth goes round the Sun; the orbit plane is seen edge-on.
        s = v(0.0, 0.55)
        sun = icon("sky-solar", 0.95).move_to(s)
        R = 2.75
        path = Circle(radius=R, color=apptheme.hexc("cardBorder"), stroke_width=2).move_to(s)
        day = ValueTracker(0.0)

        def earth():
            a = day.get_value() / 366.0 * 2 * PI + PI
            e = s + R * np.array([math.cos(a), math.sin(a), 0])
            to_sun = unit(s - e)
            perp = np.array([-to_sun[1], to_sun[0], 0])
            r = 0.5
            disc = Circle(radius=r, color=GREY, stroke_width=2, fill_color=apptheme.hexc("cardBgSel"), fill_opacity=1).move_to(e)
            a0 = math.atan2(to_sun[1], to_sun[0])
            lit = Arc(radius=r, start_angle=a0 - PI / 2, angle=PI, color=WHITE, stroke_width=5).move_arc_center_to(e)
            plane = Line(e - perp * 0.95, e + perp * 0.95, color=SUNC, stroke_width=4)
            dusk = text("dusk", 22, GREY).move_to(e + perp * 1.35)
            dawn = text("dawn", 22, GREY).move_to(e - perp * 1.35)
            return VGroup(disc, lit, plane, dusk, dawn)

        g = always_redraw(earth)
        month = always_redraw(lambda: text(MONTH_NAMES[month_of(day.get_value())], 30, WHITE).move_to(v(4.9, 3.1)))
        self.play(FadeIn(sun), Create(path), run_time=0.8)
        self.play(FadeIn(g), FadeIn(month), run_time=0.6)
        self.play(day.animate.set_value(365.0), run_time=7.5, rate_func=linear)
        self.wait(0.6)


def sun_dec_deg(day):
    return 23.44 * math.sin(2 * PI * (day - 80.0) / 365.25)


def band_view(center, radius, day, show_night=True):
    """The view the app's year clip has: from over the dusk terminator, north up, the day side to the left.
    The terminator swings with the Sun's declination; the two bands are fixed, 7.6 deg either side of the pole."""
    c = np.asarray(center, float)
    dec = sun_dec_deg(day)
    g = VGroup()
    g.add(Circle(radius=radius, color=GREY, stroke_width=2.5, fill_color=apptheme.hexc("cardBgSel"), fill_opacity=1).move_to(c))
    up_t = rot(-dec) @ np.array([0.0, 1.0, 0.0])
    if show_night:
        # The night half: right of the terminator.
        pts = [c + radius * (rot(-dec) @ np.array([math.sin(a), math.cos(a), 0])) for a in np.linspace(0, PI, 40)]
        g.add(Polygon(*pts, color="#000000", fill_color="#000000", fill_opacity=0.72, stroke_width=0))
    g.add(DashedLine(c + v(0, -radius * 1.18), c + v(0, radius * 1.18), color=DIM, stroke_width=1.5, dash_length=0.08))
    g.add(Line(c + v(-radius, 0), c + v(radius, 0), color=DIM, stroke_width=1.5))
    ro = radius * (RE_KM + ALT_KM) / RE_KM
    for tilt, col in ((INCL_OFF_DEG, SUNC), (-INCL_OFF_DEG, OBSC)):
        d = rot(tilt) @ np.array([0.0, 1.0, 0.0])
        g.add(Line(c - d * ro, c + d * ro, color=col, stroke_width=4))
    g.add(Line(c - up_t * radius * 1.12, c + up_t * radius * 1.12, color=WHITE, stroke_width=4))
    return g


class Season(LineScene):
    LINE = "It keeps the hour, not the season"

    def body(self):
        day = ValueTracker(0.0)
        c = v(-0.9, 0.7)
        g = always_redraw(lambda: band_view(c, 2.15, day.get_value()))
        month = always_redraw(lambda: text(MONTH_NAMES[month_of(day.get_value())], 30, WHITE).move_to(v(4.9, 3.1)))
        key = VGroup(
            VGroup(Line(ORIGIN, RIGHT * 0.5, color=WHITE, stroke_width=4), text("terminator", 22, GREY)).arrange(RIGHT, buff=0.2),
            VGroup(Line(ORIGIN, RIGHT * 0.5, color=SUNC, stroke_width=4), text("dusk band", 22, GREY)).arrange(RIGHT, buff=0.2),
            VGroup(Line(ORIGIN, RIGHT * 0.5, color=OBSC, stroke_width=4), text("dawn band", 22, GREY)).arrange(RIGHT, buff=0.2),
        ).arrange(DOWN, buff=0.22, aligned_edge=LEFT).move_to(v(4.9, 0.9))
        self.play(FadeIn(g), FadeIn(month), FadeIn(key), run_time=0.9)
        self.play(day.animate.set_value(365.0), run_time=8.0, rate_func=linear)
        self.wait(0.5)


def _series():
    s = json.load(open(DATA / "off_terminator.json"))
    return (np.array([p["day"] for p in s], float), np.array([p["dusk_deg"] for p in s]),
            np.array([p["dawn_deg"] for p in s]))


def year_frame(height=3.9, at=(0.2, 0.7, 0), ymax=35):
    fr = ChartFrame(x=(0, 366), y=(0, ymax), width=11.0, height=height, at=at, color=DIM)
    fr.add_ticks(y=[0, 10, 20, 30], y_fmt="{:.0f}°", size=18)
    for i in range(12):
        mid = month_start(i) + MONTH_DAYS[i] / 2
        fr.ticks.add(text(MONTHS[i], 18, DIM).move_to(fr.p(mid, 0) + v(0, -0.32)))
        if i:
            pt = fr.p(month_start(i), 0)
            fr.ticks.add(Line(pt, pt + v(0, -0.1), color=DIM, stroke_width=2))
    return fr


class Swing(LineScene):
    LINE = "Each band swings 31 degrees off the terminator"

    def body(self):
        day, dusk, dawn = _series()
        fr = year_frame()
        ylab = text("angle off the terminator", 20, DIM).rotate(PI / 2).next_to(fr.axes[1], LEFT, buff=0.75)
        a = fr.polyline(day, dusk, color=SUNC, width=4)
        b = fr.polyline(day, dawn, color=OBSC, width=4)
        ia, ib = int(np.argmax(dusk)), int(np.argmax(dawn))
        pa, pb = Dot(fr.p(day[ia], dusk[ia]), radius=0.09, color=RED), Dot(fr.p(day[ib], dawn[ib]), radius=0.09, color=RED)
        la = text(f"{dusk[ia]:.1f}°", 26, WHITE).next_to(pa, UP, buff=0.15)
        lb = text(f"{dawn[ib]:.1f}°", 26, WHITE).next_to(pb, UP, buff=0.15).shift(LEFT * 0.45)
        self.play(FadeIn(fr), FadeIn(ylab), run_time=0.8)
        self.play(Create(a), run_time=2.4, rate_func=linear)
        self.play(FadeIn(pa), FadeIn(la), run_time=0.5)
        self.play(Create(b), run_time=2.4, rate_func=linear)
        self.play(FadeIn(pb), FadeIn(lb), run_time=0.5)
        self.wait(1.8)


class Shadow(LineScene):
    LINE = "Past 23 degrees it crosses Earth's shadow"

    def body(self):
        c, R = v(-1.6, 0.6), 1.75
        ro = R * (RE_KM + ALT_KM) / RE_KM
        earth = Circle(radius=R, color=GREY, stroke_width=2.5, fill_color=apptheme.hexc("cardBgSel"), fill_opacity=1).move_to(c)
        lit = Arc(radius=R, start_angle=PI / 2, angle=PI, color=WHITE, stroke_width=6).move_arc_center_to(c)
        shadow = Rectangle(width=6.6, height=2 * R, color=FAINT, stroke_width=0, fill_color=apptheme.hexc("fieldBorder"),
                           fill_opacity=0.55).move_to(c + v(3.3, 0))
        edges = VGroup(DashedLine(c + v(0, R), c + v(6.6, R), color=DIM, stroke_width=1.5, dash_length=0.08),
                       DashedLine(c + v(0, -R), c + v(6.6, -R), color=DIM, stroke_width=1.5, dash_length=0.08))
        sun = icon("sky-solar", 0.8).move_to(v(-6.3, 0.6))
        rays_in = VGroup(*[ray(v(-5.6, 0.6 + dy), v(-3.75, 0.6 + dy)) for dy in (-1.3, 0.0, 1.3)])
        term = DashedLine(c + v(0, -ro * 1.12), c + v(0, ro * 1.12), color=WHITE, stroke_width=2, dash_length=0.1)
        ang, u = ValueTracker(3.0), ValueTracker(0.0)

        def band():
            a = math.radians(ang.get_value())
            d = np.array([math.sin(a), math.cos(a), 0.0])  # the top of the orbit leans toward the night side
            g = VGroup(Line(c - d * ro, c + d * ro, color=SUNC, stroke_width=4))
            p = c + d * ro * math.cos(u.get_value())
            dark = (p[0] - c[0]) > 0 and abs(p[1] - c[1]) < R
            hidden = np.linalg.norm(p - c) < R
            if not hidden:
                g.add(Dot(p, radius=0.11, color=DIM if dark else WHITE))
            g.add(text(f"{ang.get_value():.0f}°", 30, WHITE).move_to(c + d * (ro + 0.45)))
            return g

        b = always_redraw(band)
        self.play(FadeIn(sun), FadeIn(rays_in), FadeIn(shadow), FadeIn(edges), FadeIn(earth), FadeIn(lit), FadeIn(term),
                  run_time=0.9)
        self.play(FadeIn(b), run_time=0.5)
        self.play(u.animate.set_value(2 * PI), run_time=2.0, rate_func=linear)
        self.play(ang.animate.set_value(31.0), u.animate.set_value(6 * PI), run_time=4.6, rate_func=linear)
        self.play(u.animate.set_value(10 * PI), run_time=2.6, rate_func=linear)


class Calendar(LineScene):
    LINE = "Dusk band: May to August. Dawn band: November to February"

    def body(self):
        day, dusk, dawn = _series()
        x0, w = -5.6, 11.2
        cell = w / 366.0

        def px(d):
            return x0 + d * cell

        y_m = 2.2
        months = VGroup()
        for i in range(12):
            a, b = px(month_start(i)), px(month_start(i) + MONTH_DAYS[i])
            months.add(Rectangle(width=b - a - 0.04, height=0.62, color=apptheme.hexc("cardBorder"), stroke_width=1,
                                 fill_color=apptheme.hexc("cardBgSel"), fill_opacity=1).move_to(v((a + b) / 2, y_m)),
                       text(MONTH_NAMES[i][:3], 20, GREY).move_to(v((a + b) / 2, y_m)))

        def spans(series, limit):
            fine = np.arange(0, 366.0, 0.25)
            on = np.interp(fine, day, series) > limit
            out, start = [], None
            for d, f in zip(fine, on):
                if f and start is None:
                    start = d
                if not f and start is not None:
                    out.append((start, d))
                    start = None
            if start is not None:
                out.append((start, 366.0))
            return out

        rows = VGroup()
        for k, (series, col, name, limit) in enumerate(((dusk, SUNC, "dusk band", ECLIPSE_DEG),
                                                       (dawn, OBSC, "dawn band", ECLIPSE_DEG))):
            y = y_m - 1.35 - k * 1.15
            r = VGroup(Line(v(x0, y), v(x0 + w, y), color=apptheme.hexc("cardBorder"), stroke_width=1),
                       text(name, 22, GREY).move_to(v(x0 + 0.75, y + 0.42)))
            for a, b in spans(series, limit):
                r.add(Line(v(px(a), y), v(px(b), y), color=col, stroke_width=16))
            rows.add(r)
        self.play(LaggedStart(*[FadeIn(m) for m in months], lag_ratio=0.04), run_time=1.2)
        self.play(FadeIn(rows[0]), run_time=1.0)
        self.wait(1.4)
        self.play(FadeIn(rows[1]), run_time=1.0)
        self.wait(3.6)
