#!/usr/bin/env python3
"""Photo mode's nebula gate (docs/subsystems/photo-mode.md, "Nebula layers in exposures").

One app launch runs a fixed script; this tool then measures the raw float dumps against the reference reader
(tools/photo/nebula_layers.py: Rayleighs on the same field) pushed through the conversion written out below,
never through the app's:

  electrons   the light the nebulae add = sum over lines of R x 0.018704 x arcsec^2/px x A x tau x QE x T(line)
              x cos^3(field angle): the frame total (1 %), a 4 x 3 grid of boxes or annuli (3 %), every pixel
              the Orion field on widefield (three bands, the 3120 px layer over the underlay, minified 3.8 x),
              the eastern Veil on smartscope (three bands, magnified 3.3 x), M27 on sct8 (V, magnified 3.9 x)
  position    the app's image cross-correlated with the reference at the same centre / roll / scale: the offset
              (0.5 px), at roll 0 and at a second roll, for the M42 field and the Veil
  with-off    M27 with its stars: (stars + nebulae) - (stars alone) = the layer by hand, so the parametric
              planetary is NOT on top of it; and with the layers off the parametric model is back
  moving      M27 under a fixed mount (stamps of a raster with a margin) adds what it adds tracked (0.2 %)
  filter      sct8 + filter=ha: the layer's H-alpha alone, a V = 10 star through 7 nm of continuum (2 %),
              the sky down by the bandwidth (1 %)
  underlay    every frame above holds the all-sky H-alpha underlay under its layers (the reader's composite with
              underlay=True); the Orion field again with underlay=0 (each layer minus background_R, nothing
              between them), and a field east of Orion that holds no layer at all: the underlay alone

    build/dso_venv/Scripts/python tools/harness/sensor_nebula_gate.py                 # launch, measure, print
    build/dso_venv/Scripts/python tools/harness/sensor_nebula_gate.py --run <run dir> # measure a run again
    ... --also x.satcmd                                                               # more commands, same launch

Needs numpy, scipy, Pillow (the reference reader). The launch goes through run.py (the launch gate spaces it).
The reference reader and the C++ loader share the resampling rule by construction (tools/photo/
check_nebula_loader.py holds them together to 1e-7); what this gate adds is everything between the loader and the
target: the pointing and roll, the pixel grid, the line conversion, the layers' time, the moving-field stamps.
"""
import argparse
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools", "photo"))

OBS = "observer lat=32.2 lon=-110.9 alt=800"
T_WINTER, T_SUMMER = "2036-12-20T07:00:00Z", "2036-07-05T07:00:00Z"   # Orion / Cygnus near the meridian at local midnight
M42_FIELD = (84.3, -4.0)          # M42, M43, the Running Man, the Horsehead and the Flame in one widefield frame
UNDER_FIELD = (83.8, 9.9)         # the lambda Orionis ring (Sh2-264): 8 degrees of H-alpha and no layer within the frame
VEIL_EAST = (314.0, 31.7)         # NGC 6992 / 6995
M27 = (299.902, 22.721)
STAR_FIELD = (301.5, 22.721)      # 1.5 deg east of M27: outside its layer
FEATHER = 0.05

# ── The hand conversion ──────────────────────────────────────────────────────────────────────────────────────────
# 1 R = 1e10 / (4 pi) photons s^-1 m^-2 sr^-1.
R2P = 1.0e10 / (4.0 * math.pi) * (math.pi / 648000.0) ** 2          # photons s^-1 m^-2 arcsec^-2 per Rayleigh
LINES = ("halpha", "oiii", "sii")                                    # 656.28, 500.68, 672.4 nm
# The response of each band AT each line, interpolated by hand in the curves of src/photo/Instrument.cpp:
#   colour sensor R: 650 -> 0.84, 660 -> 0.80, 670 -> 0.75, 680 -> 0.70;  G: 500 -> 0.80, 510 -> 0.92, 650..690 -> 0.05;
#   B: 500 -> 0.52, 510 -> 0.30;  Bessell V: 500 -> 0.458, 510 -> 0.780, 650 -> 0.045, 660 -> 0.025, 670 -> 0.017, 680 -> 0.013
T = {
    ("bayer", "R"): {"halpha": 0.84 - 0.04 * 0.628, "oiii": 0.0, "sii": 0.75 - 0.05 * 0.24},
    ("bayer", "G"): {"halpha": 0.05, "oiii": 0.80 + 0.12 * 0.068, "sii": 0.05},
    ("bayer", "B"): {"halpha": 0.0, "oiii": 0.52 - 0.22 * 0.068, "sii": 0.0},
    ("mono", "V"): {"halpha": 0.045 - 0.020 * 0.628, "oiii": 0.458 + 0.322 * 0.068, "sii": 0.017 - 0.004 * 0.24},
    ("mono", "Ha"): {"halpha": 1.0, "oiii": 0.0, "sii": 0.0},
}
JY = 1.51e7
Z_R_PER_NM = JY * 3080.0 * 0.23 / (640.0 * 0.23)                     # R's magnitude-0 photons per nm: 7.27e7
Z_HA = Z_R_PER_NM * 7.0                                              # the 7 nm H-alpha filter


def instrument(inst_id, bin_=1, band=None):
    with open(os.path.join(REPO, "data", "instruments.json")) as f:
        d = json.load(f)
    for i in d["instruments"]:
        if i["id"] == inst_id:
            o, s = i["optics"], i["sensor"]
            area = math.pi / 4.0 * (o["aperture_mm"] * 1e-3) ** 2 * (1.0 - o["obstruction"] ** 2)
            bands = [(b["name"], b["qe"]) for b in s["bands"]]
            if band:
                bands = [(band, bands[0][1])]
            return dict(area=area, tau=o["throughput"], bands=bands, kind="bayer" if s.get("bayer") else "mono",
                        scale=206264.80624709636 * s["pixel_um"] * 1e-3 * bin_ / o["focal_mm"])
    raise KeyError(inst_id)


def line_rate(inst, b, line):
    """Electrons per pixel per second per Rayleigh of `line` in band b."""
    name, qe = inst["bands"][b]
    return R2P * inst["scale"] ** 2 * inst["area"] * inst["tau"] * qe * T[(inst["kind"], name)][line]


def expected(L, inst, ra, dec, roll, w, h, seconds, underlay=True):
    """The nebulae on the field in electrons: bands x h x w."""
    import numpy as np
    comp = {ln: L.composite(ra, dec, roll, inst["scale"], w, h, ln, feather=FEATHER, underlay=underlay) for ln in LINES}
    f = 206264.80624709636 / inst["scale"]
    ys, xs = np.mgrid[0:h, 0:w].astype(float)
    cos3 = (1.0 + ((xs + 0.5 - 0.5 * w) / f) ** 2 + ((ys + 0.5 - 0.5 * h) / f) ** 2) ** -1.5
    out = np.zeros((len(inst["bands"]), h, w))
    for b in range(len(inst["bands"])):
        for ln in LINES:
            k = line_rate(inst, b, ln)
            if k:
                out[b] += k * comp[ln]
        out[b] *= cos3 * seconds
    return out


def offset_px(a, b):
    """Where image a sits against image b (pixels, +x right / +y down). Whole pixels from the peak of their
    cross-correlation; the fraction from a least-squares fit of a = b - d . grad(b) on the interior (exact for a
    smooth image moved by under a pixel; a parabola through the correlation peak reads 0.31 px for a 0.4 px shift
    of the Veil)."""
    import numpy as np
    fa = np.fft.rfft2(a - a.mean())
    fb = np.fft.rfft2(b - b.mean())
    cc = np.fft.irfft2(fa * np.conj(fb), s=a.shape)
    py, px = np.unravel_index(int(np.argmax(cc)), cc.shape)
    h, w = cc.shape
    iy = py - h if py > h / 2 else py
    ix = px - w if px > w / 2 else px
    bs = np.roll(np.roll(b, iy, axis=0), ix, axis=1)
    m = max(abs(ix), abs(iy)) + 2
    gy, gx = np.gradient(bs)
    sl = (slice(m, h - m), slice(m, w - m))
    d = (a - bs)[sl]
    gx, gy = gx[sl], gy[sl]
    A = np.array([[np.sum(gx * gx), np.sum(gx * gy)], [np.sum(gx * gy), np.sum(gy * gy)]])
    rhs = -np.array([np.sum(gx * d), np.sum(gy * d)])
    try:
        fx, fy = np.linalg.solve(A, rhs)
    except np.linalg.LinAlgError:
        fx, fy = 0.0, 0.0
    return ix + float(fx), iy + float(fy)


def build_script():
    s = [OBS, "time pause"]
    base = "sensor set track=equatorial extinction=0 sky=21.8 planets=0 sats=0 seeing=2 substep=0.5 "
    # M42 + the Horsehead on widefield (the whole sensor, binned 4): nebulae alone, at two rolls; then off
    s += ["sensor use widefield mode=binned bin=4", base + "stars=0 bg=0 nebulae=1 t=60", "time set " + T_WINTER, "wait settle",
          "sensor point ra=%.4f dec=%.4f roll=0" % M42_FIELD, "sensor expose", "sensor dump file=m42_r0",
          "sensor point ra=%.4f dec=%.4f roll=35" % M42_FIELD, "sensor expose", "sensor dump file=m42_r35",
          "sensor set nebulae=0", "sensor expose", "sensor stats", "sensor set nebulae=1",
          # the underlay off (the layers fade to zero), and a field with no layer: the underlay alone
          "sensor set underlay=0", "sensor point ra=%.4f dec=%.4f roll=0" % M42_FIELD, "sensor expose", "sensor dump file=m42_nounder",
          "sensor set underlay=1", "sensor point ra=%.4f dec=%.4f roll=20" % UNDER_FIELD, "sensor expose",
          "sensor nebula", "sensor dump file=underlay_only"]
    # the eastern Veil on smartscope (its whole sensor, native), at two rolls
    s += ["sensor use smartscope mode=window", base + "stars=0 bg=0 nebulae=1 t=10", "time set " + T_SUMMER, "wait settle",
          "sensor point ra=%.4f dec=%.4f roll=0" % VEIL_EAST, "sensor expose", "sensor dump file=veil_r0",
          "sensor point ra=%.4f dec=%.4f roll=-50" % VEIL_EAST, "sensor expose", "sensor dump file=veil_r50"]
    # M27 on sct8 (binned 4) with its stars: stars alone; stars + objects + nebulae; stars + objects, nebulae off
    s += ["sensor use sct8 mode=binned bin=4", base + "stars=1 bg=1 nebulae=0 t=30", "sensor sky deep=1 fill=1 dso=0",
          "sensor point ra=%.4f dec=%.4f roll=0" % M27, "sensor expose", "sensor dump file=m27_stars",
          "sensor set nebulae=1", "sensor sky dso=1", "sensor expose", "sensor sky objects", "sensor dump file=m27_on",
          "sensor set nebulae=0", "sensor expose", "sensor sky objects", "sensor dump file=m27_model"]
    # a moving field: M27 alone, tracked and under a fixed mount (6 s at 0.05 s sub-steps: 8 batches)
    s += [base + "stars=0 bg=0 nebulae=1 t=6 substep=0.05"]
    for track in ("equatorial", "fixed"):
        s += ["sensor point ra=%.4f dec=%.4f roll=0" % M27, "sensor set track=" + track, "sensor expose", "sensor stats", "sensor nebula"]
    # a narrowband filter: the layer's H-alpha alone; then a star and the sky through 7 nm of continuum
    s += [base + "stars=0 bg=0 nebulae=1 t=30 filter=ha", "sensor point ra=%.4f dec=%.4f roll=0" % M27, "sensor expose",
          "sensor dump file=m27_ha",
          base + "stars=0 bg=1 nebulae=1 t=10", "sensor point ra=%.4f dec=%.4f roll=0" % STAR_FIELD,
          "sensor star here mag=10 bv=0.65", "sensor expose", "sensor stats r=12", "sensor star clear",
          "sensor set filter=none", "sensor off"]
    out = []
    for c in s:
        out.append(c)
        if c.startswith("sensor use "):
            out.append("sensor psf model=gaussian")   # the star row's aperture is a Gaussian's (as sensor_sky_gate.py)
    return "\n".join(out) + "\n"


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
    return a.reshape(side["height"], side["width"], side["bands"]).astype("float64").transpose(2, 0, 1), side


def measure(run):
    import numpy as np
    from nebula_layers import Layers
    L = Layers()
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]
    rows = []

    def row(check, measured, expected_, limit, unit="%", note=None):
        if unit == "%":
            err = 100.0 * (measured / expected_ - 1.0) if expected_ else (0.0 if measured == 0 else float("inf"))
        else:
            err = measured - expected_
        r = dict(check=check, measured=float(measured), expected=float(expected_), error=float(err), limit=limit, unit=unit,
                 **{"pass": bool(abs(err) <= limit)})
        if note:
            r["note"] = note
        rows.append(r)

    def flag(check, ok, note):
        rows.append({"check": check, "pass": bool(ok), "note": note})

    def frame(tag, name, inst, ra, dec, roll, annuli_at=None, underlay=True):
        img, side = load_dump(run, name)
        nb, h, w = img.shape
        exp = expected(L, inst, ra, dec, roll, w, h, side["exposure_s"], underlay)
        for b in range(nb):
            bn = inst["bands"][b][0]
            if abs(exp[b]).sum() <= 0.0:
                flag("%s: band %s holds nothing" % (tag, bn), abs(img[b]).sum() == 0.0, "no line in this band")
                continue
            row("%s: %s electrons, whole frame" % (tag, bn), img[b].sum(), exp[b].sum(), 1.0)
            worst, n = 0.0, 0
            if annuli_at is None:
                for gy in range(3):
                    for gx in range(4):
                        sl = (slice(gy * h // 3, (gy + 1) * h // 3), slice(gx * w // 4, (gx + 1) * w // 4))
                        e = exp[b][sl].sum()
                        if abs(e) > 0.01 * abs(exp[b].sum()):
                            worst = max(worst, abs(img[b][sl].sum() / e - 1.0))
                            n += 1
                what = "%d boxes of a 4 x 3 grid" % n
            else:
                ys, xs = np.mgrid[0:h, 0:w]
                rr = np.hypot(xs + 0.5 - annuli_at[0], ys + 0.5 - annuli_at[1]) * inst["scale"] / 60.0
                for r0, r1 in ((0, 1), (1, 2), (2, 3), (3, 4), (4, 6), (6, 10)):
                    m = (rr >= r0) & (rr < r1)
                    e = exp[b][m].sum()
                    if abs(e) > 0.002 * abs(exp[b].sum()):
                        worst = max(worst, abs(img[b][m].sum() / e - 1.0))
                        n += 1
                what = "%d annuli to 10 arcmin" % n
            row("%s: %s worst of %s" % (tag, bn, what), 100.0 * worst, 0.0, 3.0, unit="pt")
            row("%s: %s worst pixel / the brightest" % (tag, bn), 100.0 * float(np.max(np.abs(img[b] - exp[b])) / np.max(np.abs(exp[b]))), 0.0,
                0.5, unit="pt")
        # Position: the band that holds the most light.
        b = int(np.argmax([abs(exp[k]).sum() for k in range(nb)]))
        dx, dy = offset_px(img[b], exp[b])
        row("%s: offset against the reference" % tag, math.hypot(dx, dy), 0.0, 0.5, unit="px", note="dx %+.3f dy %+.3f" % (dx, dy))
        return img, exp, side

    # ── M42 + Horsehead on widefield, the Veil on smartscope ──
    wide = instrument("widefield", 4)
    _, _, side = frame("M42 field, widefield bin 4, roll 0", "m42_r0", wide, M42_FIELD[0], M42_FIELD[1], 0.0)
    ids = [o["id"] for o in side["nebulae"]["exposure"]["in_field"]]
    flag("M42 field: the layers in it", "orion" in ids, ", ".join(ids))
    ue = side["nebulae"]["exposure"].get("underlay", {})
    flag("M42 field: the underlay is under it", side["nebulae"].get("underlay") is True and ue.get("faces", 0) >= 1 and ue.get("e_per_s", [0])[0] > 0,
         "%s face(s), %.4g e-/s in R on its own" % (ue.get("faces"), ue.get("e_per_s", [0])[0]))
    cav = [o["id"] for o in side["nebulae"]["exposure"]["in_field"] if o.get("caveat")]
    clips = ["%s %s" % (o["id"], "+".join(o["clips"])) for o in side["nebulae"]["exposure"]["in_field"] if o.get("clips")]
    flag("M42 field: the state carries the caveat and the clipped lines", "orion" in cav and any(c.startswith("orion ") for c in clips),
         "caveat: %s; clips: %s" % (", ".join(cav), "; ".join(clips)))
    frame("M42 field, widefield bin 4, roll 35", "m42_r35", wide, M42_FIELD[0], M42_FIELD[1], 35.0)
    # A roll the app got wrong would show here: the reference at roll 0 against the frame at roll 35.
    img35, _ = load_dump(run, "m42_r35")
    exp0 = expected(L, wide, M42_FIELD[0], M42_FIELD[1], 0.0, img35.shape[2], img35.shape[1], 60.0)
    c35 = float(np.corrcoef(img35[0].ravel(), exp0[0].ravel())[0, 1])
    flag("M42 field: the roll matters to the check", c35 < 0.9, "frame at roll 35 against the reference at roll 0: r = %.3f" % c35)
    off = [r for c, r, ok, _ in res if c == "sensor stats" and ok]
    if off:
        tot = sum(abs(v) for v in off[0]["total_e"])
        flag("M42 field: nebulae=0 leaves the frame empty", tot == 0.0, "total %.3g e-" % tot)
    _, exp_off, side_off = frame("M42 field, underlay off", "m42_nounder", wide, M42_FIELD[0], M42_FIELD[1], 0.0, underlay=False)
    flag("M42 field, underlay off: the state says so", side_off["nebulae"].get("underlay") is False and
         side_off["nebulae"]["exposure"].get("underlay", {}).get("faces", 1) == 0, "underlay %s" % side_off["nebulae"].get("underlay"))
    _, exp_u, side_u = frame("Underlay alone (lambda Ori ring), roll 20", "underlay_only", wide, UNDER_FIELD[0], UNDER_FIELD[1], 20.0)
    inside = [o["id"] for o in side_u["nebulae"]["exposure"]["in_field"] if o.get("in_target")]
    flag("Underlay alone: no layer in the frame", not inside and exp_u[0].sum() > 0 and len(exp_u) > 2 and abs(exp_u[2]).sum() == 0.0,
         "layers in the target: %s; R %.4g e- in 60 s, B (only [OIII] reaches it) %.3g" % (", ".join(inside) or "none", exp_u[0].sum(), abs(exp_u[2]).sum()))
    smart = instrument("smartscope", 1)
    frame("Veil east, smartscope, roll 0", "veil_r0", smart, VEIL_EAST[0], VEIL_EAST[1], 0.0)
    frame("Veil east, smartscope, roll -50", "veil_r50", smart, VEIL_EAST[0], VEIL_EAST[1], -50.0)

    # ── M27 on sct8 with its stars: the layer, and not the model on top ──
    sct = instrument("sct8", 4)
    stars, side_s = load_dump(run, "m27_stars")
    on, side_on = load_dump(run, "m27_on")
    model, _ = load_dump(run, "m27_model")
    nb, h, w = on.shape
    exp = expected(L, sct, M27[0], M27[1], 0.0, w, h, side_on["exposure_s"])
    add = on - stars
    row("M27, sct8 bin 4: (stars + nebulae) - stars, whole frame", add[0].sum(), exp[0].sum(), 1.0)
    ys, xs = np.mgrid[0:h, 0:w]
    rr = np.hypot(xs + 0.5 - 0.5 * w, ys + 0.5 - 0.5 * h) * sct["scale"] / 60.0
    worst = 0.0
    for r0, r1 in ((0, 1), (1, 2), (2, 3), (3, 4), (4, 6), (6, 10)):
        m = (rr >= r0) & (rr < r1)
        if abs(exp[0][m].sum()) > 0.002 * abs(exp[0].sum()):
            worst = max(worst, abs(add[0][m].sum() / exp[0][m].sum() - 1.0))
    row("M27, sct8 bin 4: worst annulus to 10 arcmin", 100.0 * worst, 0.0, 3.0, unit="pt")
    dx, dy = offset_px(add[0], exp[0])
    row("M27, sct8 bin 4: offset against the reference", math.hypot(dx, dy), 0.0, 0.5, unit="px", note="dx %+.3f dy %+.3f" % (dx, dy))
    # The parametric planetary: V 7.4 by the catalogue. On top of the layer it would add this much.
    pn = (model - stars)[0].sum()
    flag("M27: with the layers off the parametric planetary is drawn", pn > 0.2 * abs(exp[0].sum()),
         "model %.4g e- against the layer's %.4g e- (V band)" % (pn, exp[0].sum()))
    objs = [r for c, r, ok, _ in res if c == "sensor sky objects" and ok]
    if len(objs) >= 2:
        def has_m27(r):
            return any("6853" in json.dumps(o) for o in r.get("objects", []))
        flag("M27: the object list drops it when its layer is drawn", (not has_m27(objs[0])) and has_m27(objs[1]),
             "listed with nebulae on: %s, off: %s" % (has_m27(objs[0]), has_m27(objs[1])))

    # ── A moving field ──
    st = [(r, n) for (c, r, ok, _), (c2, n, ok2, _) in zip(res, res[1:]) if c == "sensor stats" and c2 == "sensor nebula" and ok and ok2]
    if len(st) >= 2:
        eq, fx = st[0][0]["total_e"][0], st[1][0]["total_e"][0]
        e = st[1][1]["nebulae"]["exposure"]
        row("M27 alone, fixed mount against tracked, 6 s", fx, eq, 0.2,
            note="%d rasters, %d stamps, margin %d px, %d tiles" % (e["rasters"], e["stamps"], e["margin_px"], e["tiles"]))
        row("M27 alone, tracked 6 s against the hand value", eq, exp[0].sum() / side_on["exposure_s"] * 6.0, 1.0)
        flag("M27: the fixed mount's field is seen to move", (not e["field_static"]) and e["stamps"] > 8, "field_static %s" % e["field_static"])
    else:
        flag("moving field", False, "the tracked / fixed pair is missing from the run")

    # ── Narrowband ──
    ha = instrument("sct8", 4, band="Ha")
    img, side_ha = load_dump(run, "m27_ha")
    exp_ha = expected(L, ha, M27[0], M27[1], 0.0, w, h, side_ha["exposure_s"])
    row("M27, sct8 + Ha filter: electrons, whole frame", img[0].sum(), exp_ha[0].sum(), 1.0)
    flag("M27, sct8 + Ha filter: the state names the filter", side_ha["instrument"].get("filter") == "Ha",
         "filter %s, band %s" % (side_ha["instrument"].get("filter"), side_ha["instrument"]["bands"][0]["name"]))
    ap = [r for c, r, ok, _ in res if c == "sensor stats r=12" and ok]
    if ap:
        rate = Z_HA * 10.0 ** (-0.4 * (10.0 - 0.58 * 0.65)) * ha["area"] * ha["tau"] * ha["bands"][0][1]
        row("V = 10, B-V = 0.65 star through the Ha filter, 10 s, r = 12 px", ap[0]["aperture"]["electrons"][0], rate * 10.0, 2.0)
        sky = Z_HA * 10.0 ** (-0.4 * 21.8) * ha["area"] * ha["tau"] * ha["bands"][0][1] * ha["scale"] ** 2 * 10.0
        # The sky is not black in H-alpha: the underlay's light in this field (no layer in it) is under the model sky.
        under = float(np.median(expected(L, ha, STAR_FIELD[0], STAR_FIELD[1], 0.0, w, h, 10.0)[0]))
        row("21.8 mag/arcsec^2 sky + the H-alpha underlay through the Ha filter, 10 s", ap[0]["background_median_e"][0], sky + under, 1.0,
            note="sky %.4f + underlay %.4f e-/px" % (sky, under))
    else:
        flag("narrowband star", False, "sensor stats r=12 is missing from the run")
    return rows, bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_nebula_gate"))
    ap.add_argument("--exe")
    ap.add_argument("--json", help="also write the rows here")
    ap.add_argument("--also", help="a .satcmd file run after the gate's script in the same launch")
    ap.add_argument("--script-only", action="store_true", help="print the script and stop")
    args = ap.parse_args()
    if args.script_only:
        print(build_script())
        return 0
    run = args.run
    if not run:
        run = args.out
        os.makedirs(run, exist_ok=True)
        script = os.path.join(run, "sensor_nebula_gate.satcmd")
        with open(script, "w") as f:
            f.write(build_script())
            if args.also:
                with open(args.also) as extra:
                    f.write("\n# --also " + os.path.basename(args.also) + "\n" + extra.read())
        cmd = [sys.executable, os.path.join(HERE, "run.py"), script, "--out", run, "--timeout", "300", "--quiet"]
        if args.exe:
            cmd += ["--exe", args.exe]
        rc = subprocess.run(cmd, cwd=REPO).returncode
        if rc != 0:
            print("sensor_nebula_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, bad = measure(run)
    ok = not bad
    print("%-74s %13s %13s %10s %8s" % ("check", "measured", "expected", "error", "limit"))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            u = r["unit"]
            print("%-74s %13.6g %13.6g %+9.4f%s %7g%s  %s%s" % (r["check"], r["measured"], r["expected"], r["error"],
                  u if u == "%" else " " + u, r["limit"], u if u == "%" else " " + u, "PASS" if r["pass"] else "FAIL",
                  ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-74s %s  (%s)" % (r["check"], "PASS" if r["pass"] else "FAIL", r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    path = args.json or os.path.join(run, "sensor_nebula_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("sensor_nebula_gate: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
