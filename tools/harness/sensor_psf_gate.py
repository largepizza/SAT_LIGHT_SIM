#!/usr/bin/env python3
"""Photo mode's PSF gate: the sensor's point sources against the pupil PSF library's own kernels.

One launch, a fixed script, then measurements of the raw dumps (docs/subsystems/photo-mode.md, "The pupil PSF on
the sensor"):

  profile   a bright test star on sct8 at a pixel centre against `PsfTool render` with the same optics, band, seeing
            and scale (the library's kernel, phase 0): the core within 2% of the peak, the radial profile in the wings
            within 20% out to the wide kernel's edge, the FWHM within 3% of PsfResult::fwhmArcsec
  flux      the electrons inside the wide kernel's box plus the stated energy beyond it against the hand count; a
            trailed star (wide tier, far wings off) and a faint one (core tier) the same way
  sub-pixel a star at a pixel centre and at a pixel corner: the centroid within 0.05 px of where it was put
  spikes    newt8 (4 vanes) shows 4 spikes at 0 / 90 / 180 / 270 deg within 1 deg; rubin shows its X (45 / 135 / ...)
  tiers     one star at a time over V 4-21 on sct8 and newt8: the fraction of its electrons inside r = 3, 5, 10, 24 px
            is the same whatever tier drew it (0.5 %), and the frame holds all of them (0.1 %)
  roll      the spikes at sensor roll 30 and 90 are at vane angle + roll (1 deg); a star to the north says which way
  edge      a core-tier star just under the wide threshold against the whole kernel at the rim of its box (0.1 sigma
            of the frame's pixel noise); one 40 times brighter that a zero budget demotes: no jump across the edge

    python tools/harness/sensor_psf_gate.py [--out dir] [--accum compute] [--evidence]
    python tools/harness/sensor_psf_gate.py --run <dir>          # re-measure a finished run

--evidence adds the pictures (log-stretched crops in <run>/evidence/) and the landscape twilight timing A/B.
Needs numpy (and Pillow for --evidence): run it with tools/harness/.venv's python. PsfTool must be built
(cmake --build build --config Release --target PsfTool).
"""
import argparse
import glob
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
# A: a bright star at a pixel centre (the window's centre moved half a pixel), no sky: profile, FWHM, flux, centroid
sensor psf reset=1 model=pupil
sensor use sct8 mode=window dx=0.5 dy=0.5
sensor point az=180 alt=60
sensor set track=equatorial extinction=0 stars=0 planets=0 sats=0 bg=0 seeing=2 substep=0.5 t=1
sensor set scene=0 nebulae=0 underlay=0
sensor star clear
sensor star here mag=2
sensor expose t=1
sensor stats r=30
sensor dump file=psf_centre
# B: the same star at a pixel corner
sensor use sct8 mode=window dx=0 dy=0
sensor expose t=1
sensor stats r=30
# C: a faint star (core tier) at the corner and at the centre
sensor star clear
sensor star here mag=18
sensor expose t=1
sensor stats r=30
sensor use sct8 mode=window dx=0.5 dy=0.5
sensor expose t=1
sensor stats r=30
# D: trailed stars on a fixed mount, 157 px per sub-step: wide tier without the far wings, then core tier
sensor star clear
sensor star here mag=2
sensor psf far=0
sensor set track=fixed t=40 substep=4
sensor expose
sensor stats
sensor star clear
sensor star here mag=14
sensor expose
sensor stats
sensor psf far=1
# E: spikes. The Newtonian's 4 vanes, then Rubin's struts
sensor star clear
sensor use newt8 mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=1 substep=0.5 seeing=2
sensor point az=180 alt=60
sensor star here mag=2
sensor expose t=1
sensor dump file=psf_newt8
sensor star clear
sensor use rubin mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=15 substep=0.5 seeing=0.7
sensor point az=180 alt=60
sensor star here mag=7
sensor expose t=15
sensor dump file=psf_rubin
# F: the tier invariant. One star at a time over 17 magnitudes on an obstructed tube (sct8) and on one with spider
# vanes (newt8): the electrons inside r = 3, 5, 10, 24 px and in the whole frame, whatever tier drew it
sensor star clear
sensor use sct8 mode=window dx=0.5 dy=0.5
sensor point az=180 alt=60
sensor set track=equatorial extinction=0 stars=0 planets=0 sats=0 bg=0 seeing=2 substep=0.5 t=10
sensor psf ee=3,5,10,24
sensor star clear
sensor star here mag=4
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=7
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=10
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=13
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=16
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=19
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=21
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor use newt8 mode=window dx=0.5 dy=0.5
sensor point az=180 alt=60
sensor set track=equatorial extinction=0 stars=0 planets=0 sats=0 bg=0 seeing=2 substep=0.5 t=10
sensor psf ee=3,5,10,24
sensor star clear
sensor star here mag=4
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=7
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=10
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=13
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=16
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=19
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
sensor star clear
sensor star here mag=21
sensor expose t=10
sensor stats r=3
sensor stats r=5
sensor stats r=10
sensor stats r=24
# G: the spider belongs to the tube: the sensor's roll turns the sensor under the spikes. A second star 0.09 deg north
# shows which way the sky turned
sensor star clear
sensor use newt8 mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=1 substep=0.5 seeing=2
sensor star ra=150 dec=80 mag=2
sensor star ra=150 dec=80.09 mag=5
sensor point ra=150 dec=80 roll=30
sensor expose t=1
sensor dump file=psf_newt8_roll30
sensor point ra=150 dec=80 roll=90
sensor expose t=1
sensor dump file=psf_newt8_roll90
sensor star clear
sensor use rubin mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=15 substep=0.5 seeing=0.7
sensor star ra=150 dec=80 mag=7
sensor star ra=150 dec=80.09 mag=10
sensor point ra=150 dec=80 roll=30
sensor expose t=15
sensor dump file=psf_rubin_roll30
sensor point ra=150 dec=80 roll=90
sensor expose t=15
sensor dump file=psf_rubin_roll90
sensor point az=180 alt=60 roll=0
# H: no stamp edge. A core-tier star just under the wide threshold, then a star 40 times brighter that a zero budget
# demotes to the core tier: each image against the whole kernel, at the core box's rim and over the wide box
sensor star clear
sensor use sct8 mode=window dx=0.5 dy=0.5
sensor point az=180 alt=60
sensor set track=equatorial extinction=0 stars=0 planets=0 sats=0 bg=0 seeing=2 substep=0.5 t=10
sensor star here mag=15
sensor expose t=10
sensor dump file=psf_edge_threshold
sensor star clear
sensor star here mag=11
sensor psf budget=0
sensor expose t=10
sensor dump file=psf_edge_demoted
sensor psf budget=6e8
"""
LADDER = [4, 7, 10, 13, 16, 19, 21]

EVIDENCE = """
# evidence
# Bahtinov mask on sct8, in focus and defocused
sensor star clear
sensor use sct8 mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=1 substep=0.5 seeing=1
sensor point az=180 alt=60
sensor star here mag=2
sensor psf mask=bahtinov defocus=0
sensor expose t=1
sensor dump file=ev_bahtinov_focus
sensor psf mask=bahtinov focus_um=150
sensor expose t=1
sensor dump file=ev_bahtinov_defocus
sensor psf reset=1
# landscape with a magnitude -1 star: halo and iris spikes
sensor star clear
sensor use landscape mode=window dx=0.5 dy=0.5
sensor set track=equatorial t=20 substep=0.5 seeing=2 bg=1 sky=21.5 stars=1
sensor point az=180 alt=60
sensor star here mag=-1
sensor expose t=20
sensor stretch black=0 white=20000 beta=5000
sensor png file=ev_landscape_star
sensor state
# the twilight frame: ~28,000 satellite streaks, pupil / gaussian / pupil
sensor star clear
sensor use landscape mode=window dx=0 dy=0
sensor point az=250 alt=50
sensor set track=fixed sats=1 stars=1 planets=1 bg=1 sky=model extinction=1 t=30 substep=0.5
sensor expose
sensor state
sensor expose
sensor state
sensor psf model=gaussian
sensor expose
sensor state
sensor psf model=pupil
sensor expose
sensor state
sensor png file=ev_twilight_pupil
# a satellite streak across sct8: pupil, then gaussian
sensor set track=equatorial sats=1 stars=0 planets=0 bg=0 t=1 substep=0.5 extinction=1
sensor expose
sensor use sct8 mode=window dx=0 dy=0
sensor set track=equatorial t=0.4 substep=0.05 seeing=2
sensor point sat=best lead=0.2
sensor expose
sensor sats n=3
sensor state
sensor dump file=ev_streak_pupil
sensor psf model=gaussian
sensor expose
sensor dump file=ev_streak_gauss
sensor psf model=pupil
"""

JY_PHOTONS = 1.51e7
Z_V = JY_PHOTONS * 3640.0 * 0.16
AREA_SCT8 = math.pi / 4.0 * 0.2032 ** 2 * (1.0 - 0.31 ** 2)


def point_rate_sct8(mag):
    return Z_V * 10.0 ** (-0.4 * mag) * AREA_SCT8 * 0.8 * 0.8


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def load_dump(run, name, band=0):
    import numpy as np
    with open(os.path.join(run, "captures", name + ".sensor.json")) as f:
        side = json.load(f)
    a = np.memmap(os.path.join(run, "captures", name + ".f32"), dtype="<f4", mode="r")
    return a.reshape(side["height"], side["width"], side["bands"])[:, :, band], side


def psf_tool():
    c = sorted(glob.glob(os.path.join(REPO, "build", "Release", "PsfTool*")) + glob.glob(os.path.join(REPO, "build", "PsfTool*")))
    c = [p for p in c if os.path.isfile(p) and (p.endswith(".exe") or "." not in os.path.basename(p))]
    return c[0] if c else None


def reference_kernel(run, psf, inst):
    """The library's own kernel for the app's build: PsfTool render with the same numbers, phase 0, in true fractions."""
    import numpy as np
    tool = psf_tool()
    if not tool:
        return None
    b = psf["bands"][0]
    prefix = os.path.join(run, "psf_reference")
    args = [tool, "render", "out=" + prefix, "aperture=%.9g" % inst["aperture_mm"], "obstruction=%.9g" % inst["obstruction"],
            "band=%.9g:%.9g:5" % (b["band_nm"][0], b["band_nm"][1]), "seeing=%.9g" % psf["seeing_and_blur_arcsec"],
            "scale=%.12g" % psf["plate_arcsec_px"], "grid=%d" % b["grid"], "oversample=%d" % psf["oversample"], "wide=129", "kernel=full"]
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
    with open(prefix + ".json") as f:
        meta = json.load(f)
    k = np.fromfile(prefix + ".f32", dtype="<f4").reshape(meta["size"], meta["size"]).astype("float64")
    os_ = meta["oversample"]
    return k[::os_, ::os_] * (meta["coreFraction"] + meta["wingFraction"]), meta


def radial(img, cx, cy, rmax):
    import numpy as np
    h, w = img.shape
    ys, xs = np.mgrid[0:h, 0:w]
    r = np.hypot(xs + 0.5 - cx, ys + 0.5 - cy)
    idx = np.floor(r).astype(int)
    m = idx < rmax
    s = np.bincount(idx[m], weights=img[m], minlength=rmax)
    n = np.bincount(idx[m], minlength=rmax)
    return s / np.maximum(n, 1)


def fwhm_px(img, cx, cy):
    """Half-maximum width through the peak along x and y (linear crossings), a star at a pixel centre."""
    ix, iy = int(cx), int(cy)
    out = []
    for line in (img[iy, :].astype("float64"), img[:, ix].astype("float64")):
        c = ix if len(out) == 0 else iy
        half = 0.5 * line[c]
        w = 0.0
        for step in (1, -1):
            k = c
            while line[k + step] > half:
                k += step
            w += abs(k - c) + (line[k] - half) / (line[k] - line[k + step])
        out.append(w)
    return 0.5 * (out[0] + out[1])


def spike_angles(img, cx, cy, r0, r1):
    """Peaks of the azimuthal profile in the annulus [r0, r1]: each pixel weighted by r^2 (a spike falls as r^-2),
    0.5-degree bins, the annulus' median taken off; angles are from image +x towards image +y (down)."""
    import numpy as np
    x0, x1, y0, y1 = int(cx - r1), int(cx + r1) + 1, int(cy - r1), int(cy + r1) + 1
    sub = np.asarray(img[y0:y1, x0:x1], dtype="float64")
    ys, xs = np.mgrid[y0:y1, x0:x1]
    dx, dy = xs + 0.5 - cx, ys + 0.5 - cy
    r = np.hypot(dx, dy)
    m = (r >= r0) & (r <= r1)
    ang = np.degrees(np.arctan2(dy[m], dx[m])) % 360.0
    v = sub[m] * r[m] ** 2
    nb = 720
    b = np.floor(ang / 0.5).astype(int) % nb
    prof = np.bincount(b, weights=v, minlength=nb) / np.maximum(np.bincount(b, minlength=nb), 1)
    prof = prof - np.median(prof)
    sm = (np.roll(prof, 1) + prof + np.roll(prof, -1)) / 3.0
    thr = 0.25 * sm.max()
    peaks = []
    for i in range(nb):
        if sm[i] > thr and sm[i] >= sm[(i - 1) % nb] and sm[i] > sm[(i + 1) % nb]:
            # the centroid of the bins around the peak
            js = [(i + d) % nb for d in range(-4, 5)]
            wts = np.maximum(prof[js], 0.0)
            a = (sum(wt * (i + d) for wt, d in zip(wts, range(-4, 5))) / max(wts.sum(), 1e-30) + 0.5) * 0.5
            if not any(abs((a - p + 180.0) % 360.0 - 180.0) < 5.0 for p in peaks):
                peaks.append(a % 360.0)
    return sorted(peaks)


def measure(run):
    import numpy as np
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]

    def nth(prefix, n):
        k = 0
        for c, r, ok, _ in res:
            if c.startswith(prefix):
                if k == n:
                    return r
                k += 1
        raise SystemExit("sensor_psf_gate: the run has no result %d for '%s'" % (n, prefix))

    rows = []

    def row(name, measured, expected, err, limit, unit, **extra):
        rows.append(dict({"check": name, "measured": measured, "expected": expected, "error": err, "limit": limit,
                          "unit": unit, "pass": bool(abs(err) <= limit)}, **extra))

    # A: the bright star at a pixel centre
    img, side = load_dump(run, "psf_centre")
    psf = side["psf"]
    b0 = psf["bands"][0]
    cx, cy = side["target"]["centre_px"]
    F = point_rate_sct8(2.0) * 1.0
    hw = b0["wide_px"] // 2
    ix, iy = int(cx), int(cy)
    box = np.asarray(img[iy - hw:iy + hw + 1, ix - hw:ix + hw + 1], dtype="float64")
    ref = reference_kernel(run, psf, side["instrument"])
    if ref is None:
        rows.append({"check": "profile against PsfTool", "pass": False, "note": "PsfTool is not built"})
    else:
        k, meta = ref
        if k.shape != box.shape:
            rows.append({"check": "profile against PsfTool", "pass": False, "note": "kernel %s against box %s" % (k.shape, box.shape)})
        else:
            got = box / F
            hc = b0["core_px"] // 2
            core = (slice(hw - hc, hw + hc + 1), slice(hw - hc, hw + hc + 1))
            d = np.abs(got[core] - k[core]).max() / k.max()
            row("core: largest pixel difference from the library's kernel (%% of peak)", d * 100.0, 0.0, d * 100.0, 2.0, "%")
            pr, kr = radial(got, hw + 0.5, hw + 0.5, hw), radial(k, hw + 0.5, hw + 0.5, hw)
            rel = np.abs(pr[hc + 1:] / kr[hc + 1:] - 1.0).max()
            row("wings: radial profile to the wide kernel's edge, worst ring (%)", rel * 100.0, 0.0, rel * 100.0, 20.0, "%")
            pk = (got.max() / k.max() - 1.0) * 100.0
            row("peak pixel against the library's (%)", got.max(), k.max(), pk, 2.0, "%")
    fw = fwhm_px(img, cx, cy) * psf["plate_arcsec_px"]
    row("FWHM (arcsec) against PsfResult::fwhmArcsec", fw, b0["fwhm_arcsec"], (fw / b0["fwhm_arcsec"] - 1.0) * 100.0, 3.0, "%")
    inbox = box.sum()
    beyond = b0["energy_beyond_wide"]
    row("flux: wide box + the stated %.4f%% beyond it (e-)" % (beyond * 100.0), inbox + F * beyond, F,
        ((inbox + F * beyond) / F - 1.0) * 100.0, 0.5, "%", whole_image_over_expected=float(np.asarray(img, dtype="float64").sum() / F),
        tiers=psf["tiers"])
    # A, B, C: centroids
    for n, (label, mag) in enumerate((("bright star at a pixel centre", 2), ("bright star at a pixel corner", 2),
                                      ("faint star (core tier) at a pixel corner", 18), ("faint star (core tier) at a pixel centre", 18))):
        st = nth("sensor stats", n)
        ex = nth("sensor expose", n)["sensor"]
        c0 = ex["target"]["centre_px"]
        c = st["aperture"]["centroid"]
        off = math.hypot(c[0] - c0[0], c[1] - c0[1])
        row("centroid: %s (px)" % label, off, 0.0, off, 0.05, "px", put=c0, found=c, tiers=ex["psf"]["tiers"])
        if mag == 18:
            Fm = point_rate_sct8(18.0)
            e = st["total_e"][0]
            row("flux: %s, the whole frame (e-)" % label, e, Fm, (e / Fm - 1.0) * 100.0, 0.1, "%")
    # D: the trails
    for n, (label, mag) in enumerate((("trail 40 s, 157 px per sub-step, wide tier, far wings off", 2), ("trail 40 s, core tier", 14))):
        st = nth("sensor stats", 4 + n)
        ex = nth("sensor expose", 4 + n)["sensor"]
        t = ex["psf"]["tiers"]
        Fm = point_rate_sct8(mag) * 40.0
        e = st["total_e"][0]
        row("flux: %s, the whole frame (e-)" % label, e, Fm, (e / Fm - 1.0) * 100.0, 0.1, "%", tiers=t, wing=ex["psf"].get("wing"))
    # E: spikes
    for name, want in (("psf_newt8", [0.0, 90.0, 180.0, 270.0]), ("psf_rubin", [45.0, 135.0, 225.0, 315.0])):
        img, side = load_dump(run, name)
        cx, cy = side["target"]["centre_px"]
        hwk = side["psf"]["bands"][0]["wide_px"] // 2
        found = spike_angles(img, cx, cy, hwk + 16, hwk + 240)
        worst = max((min(abs((a - w + 180.0) % 360.0 - 180.0) for a in found) if found else 999.0) for w in want)
        row("spikes: %s, %d found, worst angle from %s (deg)" % (name[4:], len(found), "/".join("%g" % w for w in want)),
            worst, 0.0, worst, 1.0, "deg", found=found, library=side["psf"]["bands"][0]["spikes_deg"])
        if len(found) != len(want):
            rows[-1]["pass"] = False
            rows[-1]["note"] = "%d spikes, expected %d" % (len(found), len(want))
    # F: the tier invariant
    radii = (3, 5, 10, 24)
    n_exp, n_st, n_ee = 8, 6, 0
    for inst_id, area in (("sct8", 1.0), ("newt8", (1.0 - 0.30 ** 2) / (1.0 - 0.31 ** 2))):
        ees = [r for c, r, ok_, _ in res if c.startswith("sensor psf ee")]
        if len(ees) <= n_ee:
            rows.append({"check": "tier invariant: " + inst_id, "pass": False, "note": "no `sensor psf ee` result"})
            break
        model = ees[n_ee]["ee"]["fraction"]
        n_ee += 1
        frac, tot, tier, stated = {r: [] for r in radii}, [], [], []
        for mag in LADDER:
            F = point_rate_sct8(mag) * area * 10.0
            ex = nth("sensor expose", n_exp)["sensor"]
            n_exp += 1
            t = ex["psf"]["tiers"]
            tier.append("far" if t["far"] else ("wide" if t["wide"] else "core"))
            for r in radii:
                st = nth("sensor stats", n_st)
                n_st += 1
                frac[r].append(st["aperture"]["electrons"][0] / F)
            tot.append(st["total_e"][0] / F)
            stated.append(ex["psf"].get("wing", {}).get("beyond_far_reach_e", 0.0) / F)
        for k, r in enumerate(radii):
            worst = max(abs(f - model[k]) for f in frac[r]) * 100.0
            spread = (max(frac[r]) - min(frac[r])) * 100.0
            row("tiers, %s V %d-%d: fraction inside r = %d px, largest tier-to-tier difference" % (inst_id, LADDER[0], LADDER[-1], r),
                spread, 0.0, spread, 0.5, "%", fractions=frac[r], tiers=tier, model=model[k], worst_from_model_pct=worst)
        worst = max(tot, key=lambda v: abs(v - 1.0))
        row("tiers, %s: frame total / catalogue electrons, worst star" % inst_id, worst, 1.0, (worst - 1.0) * 100.0, 0.1, "%",
            totals=tot, tiers=tier, stated_beyond_far_reach=stated)
        if len(set(tier)) < 2:
            rows[-1]["pass"] = False
            rows[-1]["note"] = "the ladder has one tier only (%s)" % tier[0]
    # G: spikes under a rolled sensor. Kernel angles run from image +x towards +y (down): +roll.
    for name, want0, rin in (("psf_newt8", [0.0, 90.0, 180.0, 270.0], 350), ("psf_rubin", [45.0, 135.0, 225.0, 315.0], 1400)):
        for roll in (30, 90):
            try:
                img, side = load_dump(run, "%s_roll%d" % (name, roll))
            except OSError:
                rows.append({"check": "spikes: %s at roll %d" % (name[4:], roll), "pass": False, "note": "no dump"})
                continue
            cx, cy = side["target"]["centre_px"]
            hwk = side["psf"]["bands"][0]["wide_px"] // 2
            found = spike_angles(img, cx, cy, hwk + 16, hwk + 240)
            want = [(w + roll) % 360.0 for w in want0]
            worst = max((min(abs((a - w + 180.0) % 360.0 - 180.0) for a in found) if found else 999.0) for w in want)
            row("spikes: %s at roll %d, %d found, worst angle from %s (deg)" % (name[4:], roll, len(found), "/".join("%g" % w for w in want)),
                worst, 0.0, worst, 1.0, "deg", found=found, library=side["psf"]["bands"][0]["spikes_deg"])
            if len(found) != len(want):
                rows[-1]["pass"] = False
                rows[-1]["note"] = "%d spikes, expected %d" % (len(found), len(want))
            # the star 0.09 deg north: north is at kernel angle roll - 90
            a = np.array(img, dtype="float64")
            ys, xs = np.mgrid[0:a.shape[0], 0:a.shape[1]]
            a[np.hypot(xs + 0.5 - cx, ys + 0.5 - cy) < rin] = 0.0
            py, px = np.unravel_index(int(np.argmax(a)), a.shape)
            sub = a[py - 6:py + 7, px - 6:px + 7]
            sy, sx = np.mgrid[py - 6:py + 7, px - 6:px + 7]
            nx, ny = (sub * (sx + 0.5)).sum() / sub.sum(), (sub * (sy + 0.5)).sum() / sub.sum()
            north = math.degrees(math.atan2(ny - cy, nx - cx)) % 360.0
            err = (north - (roll - 90.0) + 180.0) % 360.0 - 180.0
            row("sky under roll %d on %s: north found at %.2f deg, expected roll - 90 (deg)" % (roll, name[4:], north), north, (roll - 90.0) % 360.0,
                err, 0.3, "deg")
    # H: no stamp edge. What the core tier and the smooth wing put down against the whole kernel, in units of the
    # frame's pixel noise: at the rim of the core box (2 px either side of its edge) and over the wide box. The
    # threshold star is the brightest the core tier draws by choice (limit: the floor, 0.1 sigma); the demoted one
    # is 40 times brighter (limit: 0.5 sigma, under the noise). `step` is the mean jump across the box's edge.
    for name, mag, label, limit in (("psf_edge_threshold", 15, "core tier at the wide threshold", 0.1),
                                    ("psf_edge_demoted", 11, "demoted to the core tier (budget 0)", 0.5)):
        try:
            img, side = load_dump(run, name)
        except OSError:
            rows.append({"check": "stamp edge: " + label, "pass": False, "note": "no dump"})
            continue
        psf_h = side["psf"]
        t = psf_h["tiers"]
        if ref is None or t["wide"] or t["far"] or not t["core"]:
            rows.append({"check": "stamp edge: " + label, "pass": False, "tiers": t,
                         "note": "PsfTool is not built" if ref is None else "the star is not in the core tier"})
            continue
        k = ref[0]
        cx, cy = side["target"]["centre_px"]
        ix, iy = int(cx), int(cy)
        Fm = point_rate_sct8(mag) * 10.0
        d = np.asarray(img[iy - hw:iy + hw + 1, ix - hw:ix + hw + 1], dtype="float64") - Fm * k
        ch = psf_h["bands"][0]["core_box_px"] // 2
        yy, xx = np.mgrid[-hw:hw + 1, -hw:hw + 1]
        cheb = np.maximum(np.abs(xx), np.abs(yy))
        rim = (cheb >= ch - 1) & (cheb <= ch + 2)
        sig = t["noise_e"]
        step = (d[(cheb >= ch - 1) & (cheb <= ch)].mean() - d[(cheb >= ch + 1) & (cheb <= ch + 2)].mean()) / sig
        worst_rim, worst_box = np.abs(d[rim]).max() / sig, np.abs(d[cheb > ch]).max() / sig
        at_rim = float(Fm * k[rim].max() / sig)
        info = dict(step_sigma=step, worst_rim_sigma=worst_rim, worst_outside_box_sigma=worst_box, kernel_at_rim_sigma=at_rim,
                    inside_box_sigma=float(np.abs(d[cheb <= ch]).max() / sig), noise_e=sig, floor_e=t["floor_e"],
                    wide_threshold_e=t["wide_threshold_e"], tiers=t)
        head = "stamp edge: %s, V %d = %.0f e-, %d px box: " % (label, mag, Fm, 2 * ch + 1)
        if mag == 15:
            row(head + "image - kernel at the rim, worst pixel (sigma)", worst_rim, 0.0, worst_rim, limit, "sig", **info)
            row(head + "the same from the box to the wide kernel's edge (sigma)", worst_box, 0.0, worst_box, limit, "sig")
        else:
            # 40 times over the threshold the wing's 4-px cells show against the kernel (a few % of the wing there):
            # what must not be there is an edge, so the row is the mean jump across the box's side
            row(head + "mean jump across the box's edge (sigma)", step, 0.0, step, 0.25, "sig", **info)
            row(head + "image - kernel outside the box, worst pixel (% of the kernel at the rim)", 100.0 * worst_box / at_rim, 0.0,
                100.0 * worst_box / at_rim, 20.0, "%")
    return rows, bad


def log_png(img, path, cx, cy, half, decades=5.0, zoom=1, peak=None):
    import numpy as np
    from PIL import Image
    x0, y0 = int(cx - half), int(cy - half)
    sub = np.asarray(img[max(y0, 0):y0 + 2 * half, max(x0, 0):x0 + 2 * half], dtype="float64")
    pk = peak or sub.max()
    v = np.clip(1.0 + np.log10(np.maximum(sub, 1e-30) / pk) / decades, 0.0, 1.0)
    im = Image.fromarray((v * 255.0 + 0.5).astype("uint8"))
    if zoom != 1:
        im = im.resize((im.width * zoom, im.height * zoom), Image.NEAREST)
    im.save(path)
    return path


def evidence(run):
    import numpy as np
    out = os.path.join(run, "evidence")
    os.makedirs(out, exist_ok=True)
    made = []
    for name, half, dec in (("psf_newt8", 400, 6.0), ("ev_bahtinov_focus", 100, 4.0), ("ev_bahtinov_defocus", 100, 4.0), ("psf_rubin", 400, 6.0)):
        try:
            img, side = load_dump(run, name)
        except OSError:
            continue
        cx, cy = side["target"]["centre_px"]
        made.append(log_png(img, os.path.join(out, name + "_log.png"), cx, cy, half, dec, 2 if half <= 100 else 1))
    try:
        a, sa = load_dump(run, "ev_streak_pupil")
        b, _ = load_dump(run, "ev_streak_gauss")
        cx, cy = sa["target"]["centre_px"]
        pk = float(np.asarray(a[int(cy) - 60:int(cy) + 60, int(cx) - 60:int(cx) + 60]).max())
        made.append(log_png(a, os.path.join(out, "streak_pupil_x5_log.png"), cx, cy, 60, 3.0, 5, pk))
        made.append(log_png(b, os.path.join(out, "streak_gauss_x5_log.png"), cx, cy, 60, 3.0, 5, pk))
    except OSError:
        pass
    return made


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_psf_gate"))
    ap.add_argument("--exe")
    ap.add_argument("--json", help="also write the rows here")
    ap.add_argument("--accum", choices=["auto", "compute"], default="auto", help="compute = the path without float32 blending")
    ap.add_argument("--evidence", action="store_true", help="add the evidence exposures and write log-stretched crops")
    args = ap.parse_args()
    run = args.run
    if not run:
        run = args.out
        os.makedirs(run, exist_ok=True)
        script = os.path.join(run, "sensor_psf_gate.satcmd")
        text = SCRIPT + (EVIDENCE if args.evidence else "")
        if args.accum == "compute":
            text = text.replace("wait settle\n", "wait settle\nsensor set accum=compute\n", 1)
        with open(script, "w", encoding="ascii") as f:
            f.write(text)
        cmd = [sys.executable, os.path.join(HERE, "run.py"), script, "--out", run, "--timeout", "300", "--quiet"]
        if args.exe:
            cmd += ["--exe", args.exe]
        rc = subprocess.run(cmd, cwd=REPO).returncode
        if rc != 0:
            print("sensor_psf_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, bad = measure(run)
    ok = not bad
    print("%-78s %13s %13s %10s %7s" % ("check", "measured", "expected", "error", "limit"))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            u = r["unit"] if r["unit"] == "%" else " " + r["unit"]
            print("%-78s %13.6g %13.6g %+9.4f%s %6g%s  %s%s" % (r["check"], r["measured"], r["expected"], r["error"], u, r["limit"], u,
                  "PASS" if r["pass"] else "FAIL", ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-78s FAIL  (%s)" % (r["check"], r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    if args.evidence or (args.run and os.path.exists(os.path.join(run, "captures", "ev_streak_pupil.f32"))):
        for p in evidence(run):
            print("evidence: " + p)
    path = args.json or os.path.join(run, "sensor_psf_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("%s  (%s)" % ("GATE PASS" if ok else "GATE FAIL", path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
