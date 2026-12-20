#!/usr/bin/env python3
"""Photo mode's camera gate (docs/subsystems/photo-mode.md, "The camera: frames, stacks, export").

One app launch runs a fixed script of `sensor` / `sensor cam` commands; this tool then opens what the app exported
(FITS subs, stacks, rejected-light maps, truth sidecars) with astropy and measures it. No code is shared with the app:
the WCS is astropy's reading of the header, the noise model is written out here.

  wcs      star centroids in an exported frame against astropy's WCS of the truth list's RA/Dec     (0.5 px RMS, no offset)
           on sct8 equatorial, sct8 alt-az with roll, landscape fixed (a Bayer mosaic, short exposure)
  noise    a star-free patch of a raw sub: mean and variance against signal + dark x t + read^2       (sampling error)
           and a saturated star reads the ADC ceiling / the full well
  stack    20 subs, a satellite crossing some: the clip leaves < 3 sigma_frame on the streak, the mean does not,
           and the rejected-light map over the streak's footprint = the truth list's electrons        (10 %)
  truth    the sidecar's streak endpoints lie on the streak in the image                              (reported, px)
  register the registered stack of an alt-az sequence / a fixed-mount sequence keeps its stars on the WCS
  files    every exported FITS opens with verify('exception') and carries the required keys

    build/photo_venv/Scripts/python tools/harness/sensor_export_gate.py                 # launch, measure, print
    build/photo_venv/Scripts/python tools/harness/sensor_export_gate.py --run <run dir>  # measure a finished run

Needs astropy and numpy in a venv under build/ (never the global Python):
    python -m venv build/photo_venv && build/photo_venv/Scripts/python -m pip install astropy numpy
"""
import argparse
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))

try:
    import numpy as np
    from astropy.io import fits
    from astropy.wcs import WCS
except ImportError as exc:  # pragma: no cover
    sys.exit(f"{exc}\nsensor_export_gate needs astropy and numpy: see the venv lines at the top of the file.")

RA0, DEC0 = 100.0, 25.0
# Test stars: (east arcmin, north arcmin, V). An asymmetric pattern: a flip or a wrong roll cannot map it onto itself.
TESTS = [(0, 0, 9.0), (8, 9, 9.5), (-10, 4, 10.0), (3, -11, 9.0), (-6, -7, 10.5), (11, -2, 9.5), (-2, 6, 8.5)]
BRIGHT = (5, 4, 2.0)  # saturates the 8-inch SCT in 5 s


def star_cmds():
    out = ["sensor star clear"]
    for dx, dy, mag in TESTS + [BRIGHT]:
        out.append("sensor star ra=%.7f dec=%.7f mag=%.1f" % (RA0 + dx / 60.0 / math.cos(math.radians(DEC0)), DEC0 + dy / 60.0, mag))
    return "\n".join(out)


SCRIPT = """
observer lat=32.2 lon=-110.9 alt=800
time set 2036-03-20T02:00:00Z
time sun -15 setting
time pause
wait settle
sensor cam on
sensor cam set seed=7 combine=sigclip kappa=3 align=sky save=1
# A. WCS + noise + saturation: the 8-inch SCT, equatorial
sensor use sct8 mode=window
sensor point ra=%(ra)s dec=%(dec)s roll=0
sensor set track=equatorial extinction=1 sky=21.8 stars=1 planets=1 sats=0 bg=1 seeing=2 substep=0.5 t=5 scene=0 nebulae=0 underlay=0
%(stars)s
sensor expose
sensor dump file=wcs_eq
sensor cam export
sensor cam stats what=raw x=100 y=100 w=400 h=400
# B. WCS: alt-az with roll
sensor point ra=%(ra)s dec=%(dec)s roll=37
sensor set track=altaz
sensor expose
sensor cam export
# C. WCS: the landscape lens on a fixed mount (a Bayer mosaic), 2 s
sensor star clear
sensor use landscape
sensor point az=180 alt=60 roll=0
sensor set track=fixed sky=model t=2 substep=0.25
sensor expose
sensor cam export
# C2. registration: the fixed mount, 4 subs 40 s apart (a sidereal shift of several pixels)
sensor cam seq n=4 t=2 gap=40 save=0 maxs=200
sensor cam export
# D. registration: the smart telescope (alt-az, colour), the field rotates
sensor use smartscope
sensor point ra=56.75 dec=24.12 roll=0
sensor set track=altaz sky=model sats=1 t=10 substep=0.5
sensor cam seq n=20 gap=20 save=0 maxs=250
sensor cam export
# E. the stack: find a bright satellite with the wide lens, then 20 subs on the 8-inch SCT it crosses
sensor cam off
sensor use landscape
sensor set track=equatorial sats=1 stars=0 bg=0 t=1 substep=0.5 extinction=1
sensor point az=250 alt=50
sensor expose
sensor sats n=5
sensor cam on
sensor use sct8 mode=window
sensor set track=equatorial sats=1 stars=1 bg=1 sky=21.8 seeing=2 t=5 substep=0.1
sensor point sat=best lead=32.5
sensor cam set combine=sigclip
sensor cam seq n=20 gap=1 save=1 maxs=280
sensor cam export
sensor cam state
sensor cam png what=raw file=evidence_raw_last black=-4 white=60 beta=10
sensor cam png what=stack file=evidence_stack_sigclip black=-4 white=60 beta=10
sensor cam png what=rejected file=evidence_rejected black=-4 white=60 beta=10
# E2. the same 20 subs, plain mean
sensor cam recombine combine=mean
sensor cam export
sensor cam png what=stack file=evidence_stack_mean black=-4 white=60 beta=10
# F. timing: a 26-Mpx frame simulated and written
sensor cam bench w=6248 h=4176
""" % {"ra": RA0, "dec": DEC0, "stars": star_cmds()}

REQUIRED = ["DATE-OBS", "EXPTIME", "GAIN", "INSTRUME", "TELESCOP", "FOCALLEN", "APTDIA", "XPIXSZ", "YPIXSZ", "XBINNING",
            "FILTER", "SITELAT", "SITELONG", "SITEELEV", "OBJCTRA", "OBJCTDEC", "TRACKING", "SWCREATE", "SIMVER", "SEED",
            "CTYPE1", "CTYPE2", "CRVAL1", "CRVAL2", "CRPIX1", "CRPIX2", "CD1_1", "CD2_2"]


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def centroid(img, x, y, half=7, mask=None):
    """Background-subtracted centroid near array index (x, y) (0-based, pixel centres at integers). Two passes."""
    h, w = img.shape
    cx, cy = x, y
    peak = 0.0
    for _ in range(3):
        ix, iy = int(round(cx)), int(round(cy))
        if ix - half - 6 < 0 or iy - half - 6 < 0 or ix + half + 7 > w or iy + half + 7 > h:
            return None
        big = img[iy - half - 6:iy + half + 7, ix - half - 6:ix + half + 7].astype("float64")
        mbig = None if mask is None else mask[iy - half - 6:iy + half + 7, ix - half - 6:ix + half + 7]
        yy, xx = np.mgrid[iy - half - 6:iy + half + 7, ix - half - 6:ix + half + 7]
        r = np.hypot(xx - cx, yy - cy)
        ring = (r > half + 2) & (r <= half + 6)
        core = r <= half
        if mbig is not None:
            ring &= mbig
            core &= mbig
        bg = np.median(big[ring])
        v = np.clip(big[core] - bg, 0.0, None)
        tot = v.sum()
        if tot <= 0:
            return None
        cx, cy = (v * xx[core]).sum() / tot, (v * yy[core]).sum() / tot
        peak = big[core].max()
    return cx, cy, tot, peak, bg


def wcs_case(name, fits_path, truth_frame, rows, mag_max, plane=None, min_snr_e=400.0, limit=0.5):
    """Star centroids against astropy's WCS of the truth RA/Dec. Returns the per-star table."""
    with fits.open(fits_path) as hdul:
        hdr = hdul[0].header
        data = hdul[0].data.astype("float64")
    mask = None
    if data.ndim == 3:
        data = data[1 if plane is None else plane]
    elif "BAYERPAT" in hdr:
        pat = hdr["BAYERPAT"]
        rr, cc = np.mgrid[0:data.shape[0], 0:data.shape[1]]
        mask = np.zeros(data.shape, bool)
        for k, ch in enumerate(pat):
            if ch == "G":
                mask |= ((rr % 2) == k // 2) & ((cc % 2) == k % 2)
    w = WCS(hdr, naxis=2)
    ceiling = None
    if hdr.get("BUNIT", "") == "adu":
        ceiling = min(2 ** hdr["BITDEPTH"] - 1, hdr["PEDESTAL"] + hdr["FULLWELL"] / hdr["GAIN"])
    stars = [s for s in truth_frame["stars"] if s["mag"] <= mag_max]
    dx, dy, used = [], [], []
    pos = [(s, w.all_world2pix([[s["ra"], s["dec"]]], 1)[0]) for s in stars]
    for s, (fx, fy) in pos:
        # crowded: another listed star within 12 px
        if any(o is not s and abs(ox - fx) < 12 and abs(oy - fy) < 12 and o["mag"] < s["mag"] + 2.5 for o, (ox, oy) in pos):
            continue
        c = centroid(data, fx - 1.0, fy - 1.0, mask=mask)
        if c is None:
            continue
        cx, cy, tot, peak, bg = c
        if ceiling is not None and peak >= 0.9 * ceiling:
            continue
        if tot < min_snr_e:
            continue
        dx.append(cx + 1.0 - fx)
        dy.append(cy + 1.0 - fy)
        used.append((s["id"], s["mag"], fx, fy, cx + 1.0 - fx, cy + 1.0 - fy, abs(s["x"] - fx), abs(s["y"] - fy)))
    if len(dx) < 3:
        rows.append((name + " stars", len(dx), ">= 3", False, "count"))
        return used
    dx, dy = np.array(dx), np.array(dy)
    rms = math.sqrt(float(np.mean(dx * dx + dy * dy)))
    mx, my = float(dx.mean()), float(dy.mean())
    # A systematic offset: the mean against its own standard error and against 0.25 px.
    rows.append((name + " RMS (%d stars)" % len(dx), rms, "< %.2f px" % limit, rms < limit, "px"))
    rows.append((name + " mean dx, dy", "%+.3f, %+.3f" % (mx, my), "|mean| < 0.25 px", abs(mx) < 0.25 and abs(my) < 0.25, "px"))
    side = max(abs(u[6]) for u in used), max(abs(u[7]) for u in used)
    rows.append((name + " sidecar x, y against astropy", "%.4f, %.4f" % side, "< 0.01 px", max(side) < 0.01, "px"))
    return used


def check_files(folder, rows, names):
    ok = True
    missing = []
    for n in names:
        if not n.endswith(".fits"):
            continue
        try:
            with fits.open(os.path.join(folder, n)) as hdul:
                hdul.verify("exception")
                hdr = hdul[0].header
                for k in REQUIRED:
                    if k not in hdr:
                        missing.append("%s:%s" % (n, k))
                if hdul[0].data is None:
                    missing.append("%s:no data" % n)
        except Exception as exc:  # noqa: BLE001
            ok = False
            missing.append("%s: %s" % (n, exc))
    return ok and not missing, missing


def line_points(x0, y0, x1, y1, w, h):
    """The part of the line through the two points inside the image (array coordinates)."""
    d = np.array([x1 - x0, y1 - y0], float)
    L = np.hypot(*d)
    d /= L
    return np.array([x0, y0], float), d, L


def streak_measure(img, x0, y0, x1, y1, R, others=()):
    """Along the truth line (array coords): the footprint sum above the flanks, and the ridge's perpendicular offset."""
    h, w = img.shape
    yy, xx = np.mgrid[0:h, 0:w]
    p0, d, L = line_points(x0, y0, x1, y1, w, h)
    n = np.array([-d[1], d[0]])
    along = (xx - p0[0]) * d[0] + (yy - p0[1]) * d[1]
    perp = (xx - p0[0]) * n[0] + (yy - p0[1]) * n[1]
    inseg = (along >= 0) & (along <= L)
    # Where another streak of the sequence crosses this one, neither the footprint nor the flanks are used.
    clear = np.ones(img.shape, bool)
    for ox0, oy0, ox1, oy1 in others:
        q0, dd, LL = line_points(ox0, oy0, ox1, oy1, w, h)
        nn = np.array([-dd[1], dd[0]])
        clear &= np.abs((xx - q0[0]) * nn[0] + (yy - q0[1]) * nn[1]) > 5 * R
    foot_all = inseg & (np.abs(perp) <= R)
    foot = foot_all & clear
    flank = inseg & (np.abs(perp) > 2 * R) & (np.abs(perp) <= 4 * R) & clear
    level = float(np.median(img[flank])) if flank.any() else 0.0
    level_mean = float(img[flank].mean()) if flank.any() else 0.0
    total = float(img[foot].sum() - level_mean * foot.sum())
    # The ridge: perpendicular centroid in 9 stations along the line, each +-150 px of track.
    offs = []
    for f in np.linspace(0.1, 0.9, 9):
        st = foot & (np.abs(along - f * L) <= 150)
        v = np.clip(img[st] - level, 0.0, None)
        if v.sum() > 0:
            offs.append(float((v * perp[st]).sum() / v.sum()))
    return total, level, level_mean, foot, offs, float(foot.sum()) / max(float(foot_all.sum()), 1.0)


def measure(run):
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]
    rows = []
    notes = []

    def results(prefix):
        return [r for c, r, ok, _ in res if c.startswith(prefix) and ok]

    exports = results("sensor cam export")
    if len(exports) < 7:
        raise SystemExit("sensor_export_gate: the run has %d of 7 exports (errors: %s)" % (len(exports), bad[:3]))
    ex_eq, ex_altaz, ex_land, ex_landseq, ex_smart, ex_clip, ex_mean = exports[:7]

    def truth_of(ex):
        with open(os.path.join(ex["dir"], ex["truth"])) as f:
            t = json.load(f)
        for fr in t["frames"]:  # flat names for the lists below
            for s in fr["stars"]:
                s["x"], s["y"] = s["px"]
                s["ra"], s["dec"] = s["radec_deg"]
            for s in fr["streaks"]:
                s["x0"], s["y0"], s["x1"], s["y1"] = s["px"]
                s["ra0"], s["dec0"], s["ra1"], s["dec1"] = s["radec_deg"]
        return t

    all_files_ok, missing = True, []
    for ex in exports[:7]:
        ok, miss = check_files(ex["dir"], rows, ex["files"])
        all_files_ok &= ok
        missing += miss

    # ── A. WCS, equatorial ──
    t_eq = truth_of(ex_eq)
    sub_eq = os.path.join(ex_eq["dir"], "sub_0000.fits")
    used = wcs_case("WCS sct8 equatorial", sub_eq, t_eq["frames"][0], rows, mag_max=11.0)
    # the test stars are where they were commanded
    want = {i: (RA0 + dx / 60.0 / math.cos(math.radians(DEC0)), DEC0 + dy / 60.0) for i, (dx, dy, _) in enumerate(TESTS + [BRIGHT])}
    worst = 0.0
    for s in t_eq["frames"][0]["stars"]:
        if s["id"].startswith("test:"):
            i = int(s["id"].split(":")[1])
            worst = max(worst, abs(s["ra"] - want[i][0]) * math.cos(math.radians(DEC0)), abs(s["dec"] - want[i][1]))
    rows.append(("truth RA/Dec of the test stars against the commanded", worst * 3600.0, "< 0.01 arcsec", worst * 3600.0 < 0.01, "arcsec"))

    # ── Noise: the raw sub against the noise-free dump ──
    with open(os.path.join(run, "captures", "wcs_eq.sensor.json")) as f:
        side = json.load(f)
    clean = np.fromfile(os.path.join(run, "captures", "wcs_eq.f32"), dtype="<f4").reshape(side["height"], side["width"], side["bands"])[:, :, 0]
    with fits.open(sub_eq) as hdul:
        hdr = hdul[0].header
        raw = hdul[0].data.astype("float64")
    raw_td = raw[::-1, :]  # FITS rows are bottom-up; the dump is top-down
    gain, read, dark, bias, t = hdr["GAIN"], hdr["RDNOISE"], hdr["DARKCUR"], hdr["PEDESTAL"], hdr["EXPTIME"]
    # the flattest 512 x 512 block of the noise-free frame
    best = None
    for by in range(0, clean.shape[0] - 512, 256):
        for bx in range(0, clean.shape[1] - 512, 256):
            blk = clean[by:by + 512, bx:bx + 512]
            spread = float(blk.max() - blk.min())
            if best is None or spread < best[0]:
                best = (spread, bx, by)
    spread, bx, by = best
    sig = clean[by:by + 512, bx:bx + 512].astype("float64")
    adu = raw_td[by:by + 512, bx:bx + 512]
    n = adu.size
    mean_e = sig + dark * t
    exp_mean = bias + float(mean_e.mean()) / gain
    exp_var = (float(mean_e.mean()) + read * read) / (gain * gain) + 1.0 / 12.0 + float(sig.var()) / (gain * gain)
    m_mean, m_var = float(adu.mean()), float(adu.var(ddof=1))
    se_mean = math.sqrt(exp_var / n)
    se_var = exp_var * math.sqrt(2.0 / (n - 1))
    rows.append(("noise: patch mean (ADU), %d px at (%d, %d)" % (n, bx, by), m_mean, "%.4f +- %.4f (4 se)" % (exp_mean, 4 * se_mean),
                 abs(m_mean - exp_mean) < 4 * se_mean, "ADU"))
    rows.append(("noise: patch variance (ADU^2)", m_var, "%.4f +- %.4f (4 se)" % (exp_var, 4 * se_var), abs(m_var - exp_var) < 4 * se_var, "ADU^2"))
    rows.append(("noise: variance in electrons^2 (model signal + dark t + read^2 = %.3f)" % (float(mean_e.mean()) + read * read),
                 (m_var - 1.0 / 12.0) * gain * gain, "informative", True, "e-^2"))
    ceiling = min(2 ** hdr["BITDEPTH"] - 1, math.floor(bias + hdr["FULLWELL"] / gain + 0.5))
    sat = int((raw >= ceiling).sum())
    rows.append(("saturation: max ADU of the frame (V = %.0f star), %d px at it" % (BRIGHT[2], sat), float(raw.max()),
                 "= %d (min of 2^bits - 1 and bias + full well / gain)" % ceiling, raw.max() == ceiling and sat >= 4, "ADU"))
    notes.append("saturation: on sct8 the ADC ceiling (65535) is below bias + full well / gain (%.0f), so the ceiling binds"
                 % (bias + hdr["FULLWELL"] / gain))

    # ── B. alt-az with roll ──
    t_aa = truth_of(ex_altaz)
    with fits.open(os.path.join(ex_altaz["dir"], "sub_0000.fits")) as hdul:
        pa = hdul[0].header["POSANGLE"]
    wcs_case("WCS sct8 alt-az roll 37 (PA %.2f)" % pa, os.path.join(ex_altaz["dir"], "sub_0000.fits"), t_aa["frames"][0], rows, mag_max=11.0)

    # ── C. landscape, fixed, Bayer ──
    t_l = truth_of(ex_land)
    wcs_case("WCS landscape fixed 2 s (green sites of the mosaic)", os.path.join(ex_land["dir"], "sub_0000.fits"), t_l["frames"][0], rows,
             mag_max=4.5, min_snr_e=150.0)
    # C2: the registered stack of 4 subs 42 s apart, on the first sub's WCS
    t_ls = truth_of(ex_landseq)
    wcs_case("registered stack, landscape fixed, 4 subs over 126 s (G plane)", os.path.join(ex_landseq["dir"], ex_landseq["stack"]),
             t_ls["frames"][0], rows, mag_max=4.5, min_snr_e=600.0, plane=1)
    # ── D. smartscope alt-az, 20 subs ──
    t_s = truth_of(ex_smart)
    wcs_case("registered stack, smartscope alt-az, 20 subs over 10 min (G plane)", os.path.join(ex_smart["dir"], ex_smart["stack"]),
             t_s["frames"][0], rows, mag_max=9.5, min_snr_e=600.0, plane=1)
    with fits.open(os.path.join(ex_smart["dir"], ex_smart["stack"])) as hdul:
        pa0 = hdul[0].header["POSANGLE"]
    notes.append("smartscope: position angle of the reference sub %.3f deg (the field rotates during the sequence)" % pa0)

    # ── E. the stack ──
    t_c = truth_of(ex_clip)
    frames = t_c["frames"]
    with_streak = [f for f in frames if f["streaks"]]
    if not with_streak:
        rows.append(("stack: a satellite crossed the sequence", 0, ">= 1 sub", False, "subs"))
    else:
        # the brightest streak of the sequence
        fr = max(with_streak, key=lambda f: max(s["electrons"] for s in f["streaks"]))
        st = max(fr["streaks"], key=lambda s: s["electrons"])
        with fits.open(os.path.join(ex_clip["dir"], ex_clip["stack"])) as hdul:
            shdr = hdul[0].header
            clip = hdul[0].data.astype("float64")
        with fits.open(os.path.join(ex_clip["dir"], ex_clip["rejected"])) as hdul:
            rej = hdul[0].data.astype("float64")
        with fits.open(os.path.join(ex_mean["dir"], ex_mean["stack"])) as hdul:
            mean = hdul[0].data.astype("float64")
        with fits.open(os.path.join(ex_clip["dir"], fr["file"])) as hdul:
            h1 = hdul[0].header
            sub = (hdul[0].data.astype("float64") - h1["PEDESTAL"]) * h1["GAIN"] - h1["DARKCUR"] * h1["EXPTIME"]
        clean_idx = min(frames, key=lambda f: sum(o["electrons"] for o in f["streaks"]))
        with fits.open(os.path.join(ex_clip["dir"], clean_idx["file"])) as hdul:
            h0 = hdul[0].header
            sub0 = (hdul[0].data.astype("float64") - h0["PEDESTAL"]) * h0["GAIN"] - h0["DARKCUR"] * h0["EXPTIME"]
        sigma_psf = math.hypot(shdr["SEEING"] / 2.355, 0.42 * 550e-9 / (shdr["APTDIA"] * 1e-3) * 206264.8) / shdr["PIXSCALE"]
        R = 4.0 * sigma_psf + 2.0
        a = (st["x0"] - 1.0, st["y0"] - 1.0, st["x1"] - 1.0, st["y1"] - 1.0)
        # sigma_frame: a clean sub against the clipped stack, away from stars (robust)
        diff = sub0 - clip
        sigma_frame = 1.4826 * float(np.median(np.abs(diff - np.median(diff))))
        others = [(o["x0"] - 1.0, o["y0"] - 1.0, o["x1"] - 1.0, o["y1"] - 1.0) for f in frames for o in f["streaks"] if o is not st]
        tot_rej, lvl, lvl_mean, foot, offs, kept = streak_measure(rej, *a, R, others)
        # Listed sources (every star and planet drawn is in the truth list) are masked: 25 px around each.
        yy, xx = np.mgrid[0:clip.shape[0], 0:clip.shape[1]]
        nostar = np.ones(clip.shape, bool)
        for s in fr["stars"]:
            nostar &= np.hypot(xx - (s["x"] - 1.0), yy - (s["y"] - 1.0)) > 25.0
        core = foot & nostar
        # What the plain mean keeps: mean - clip (= rejected / N on the streak), its ridge as the 99.9th percentile.
        peak_mean = float(np.percentile((mean - clip)[core], 99.9))
        # What the clip leaves: the clipped stack on the footprint against its own flanks.
        _, lvl_c, _, _, _, _ = streak_measure(np.where(nostar, clip, np.median(clip)), *a, R, others)
        peak_clip = float(np.max(np.abs(clip[core] - lvl_c)))
        mean_clip = float(np.mean(clip[core] - lvl_c))
        peak_truth = st["electrons"] / (math.hypot(a[2] - a[0], a[3] - a[1]) * sigma_psf * math.sqrt(2 * math.pi))
        notes.append("stack: streak sat %s (%s), V %.2f, %.0f arcsec/s, %.3g e- in sub %d of %d; %d subs carry a streak; "
                     "sigma_frame %.3f e-, PSF sigma %.2f px, predicted ridge %.1f e-/px = %.1f sigma_frame"
                     % (st["id"], st["constellation"], st["mag"], st["rate_arcsec_s"], st["electrons"], fr["index"], len(frames),
                        len(with_streak), sigma_frame, sigma_psf, peak_truth, peak_truth / sigma_frame))
        rows.append(("stack: sigma-clip, max |residual| on the streak's footprint", peak_clip / sigma_frame, "< 3 sigma_frame",
                     peak_clip / sigma_frame < 3.0, "sigma_frame"))
        rows.append(("stack: sigma-clip, mean residual on the footprint", mean_clip / sigma_frame, "informative", True, "sigma_frame"))
        rows.append(("stack: plain mean keeps on the streak (99.9th pct of mean - clip)", peak_mean / sigma_frame, ">= 3 sigma_frame",
                     peak_mean / sigma_frame >= 3.0, "sigma_frame"))
        rows.append(("stack: predicted ridge of the plain mean (truth / 20)", peak_truth / len(frames) / sigma_frame, "informative", True, "sigma_frame"))
        # every streak of the sequence that lies in the footprint sub: the map sums all subs, so add the truth of all
        truth_e = st["electrons"] * kept  # the part of the footprint no other streak crosses (%d others in the sequence)
        notes.append("stack: %d other streaks cross the sequence; %.1f %% of the main streak's footprint is clear of them" % (len(others), 100.0 * kept))
        rows.append(("rejected-light map over the footprint (flank mean %.3f e- subtracted) / truth electrons" % lvl_mean,
                     tot_rej / truth_e, "1 +- 0.10", abs(tot_rej / truth_e - 1.0) < 0.10, "ratio"))
        # the raw sub's own count of the streak, the same footprint
        tot_sub, _, _, _, offs_sub, kept1 = streak_measure(sub - clip, *a, R, [(o["x0"] - 1.0, o["y0"] - 1.0, o["x1"] - 1.0, o["y1"] - 1.0) for o in fr["streaks"] if o is not st])
        rows.append(("streak electrons in its raw sub (sub - clipped stack, footprint) / truth electrons", tot_sub / (st["electrons"] * kept1), "1 +- 0.05",
                     abs(tot_sub / (st["electrons"] * kept1) - 1.0) < 0.05, "ratio"))
        # ── Truth: the endpoints on the streak ──
        if offs_sub:
            o = np.array(offs_sub)
            rows.append(("truth: streak ridge from the sidecar's line, 9 stations (mean, max |offset|)",
                         "%+.3f, %.3f" % (float(o.mean()), float(np.abs(o).max())), "< 2 px", float(np.abs(o).max()) < 2.0, "px"))
        w = WCS(h1, naxis=2)
        sky = w.all_pix2world([[st["x0"], st["y0"]], [st["x1"], st["y1"]]], 1)
        err = 0.0
        for (ra, dec), (tra, tdec) in zip(sky, [(st["ra0"], st["dec0"]), (st["ra1"], st["dec1"])]):
            err = max(err, math.hypot((ra - tra) * math.cos(math.radians(dec)), dec - tdec) * 3600.0)
        rows.append(("truth: endpoint RA/Dec against astropy's WCS of the endpoint pixels", err, "< 0.2 arcsec", err < 0.2, "arcsec"))
        edge = max(min(st["x0"] - 0.5, h1["NAXIS1"] + 0.5 - st["x0"], st["y0"] - 0.5, h1["NAXIS2"] + 0.5 - st["y0"]),
                   min(st["x1"] - 0.5, h1["NAXIS1"] + 0.5 - st["x1"], st["y1"] - 0.5, h1["NAXIS2"] + 0.5 - st["y1"]))
        rows.append(("truth: endpoints' distance from the frame's edge (a full crossing)", edge, "informative", True, "px"))

    rows.append(("files: every exported FITS passes verify('exception') and has the required keys (%d folders)" % 7,
                 "ok" if all_files_ok else "; ".join(missing[:6]), "ok", all_files_ok, ""))

    # ── Timings ──
    state = results("sensor cam state")
    bench = results("sensor cam bench")
    if state:
        c = state[0]["camera"]
        notes.append("timing, 20 subs of %d x %d (worker, ms, last sub): simulate %.0f, write sub %.0f, calibrate %.0f, register %.0f, "
                     "live stack %.0f; batch sigma-clip %.0f; export (stack + map + sidecar) %.0f"
                     % (c["raw"]["width"], c["raw"]["height"], c["worker_ms"]["simulate"], c["worker_ms"]["write_sub"], c["worker_ms"]["calibrate"],
                        c["worker_ms"]["register"], c["worker_ms"]["live_stack"], c["worker_ms"]["combine"], c["worker_ms"]["export"]))
        notes.append("frame thread during that sequence (ms): frame deliver (readback + copy) worst %.0f, display upload worst %.0f, "
                     "worst gap between two frames %.0f"
                     % (c["frame_thread_ms"]["deliver_max"], c["frame_thread_ms"]["upload_max"], c["frame_thread_ms"]["frame_gap_max"]))
    if bench:
        b = bench[-1]
        notes.append("timing, a %d x %d frame (%.1f Mpx): simulate %.0f ms on %d threads, write 16-bit FITS %.0f ms; worst frame gap meanwhile %.0f ms"
                     % (b["width"], b["height"], b["width"] * b["height"] / 1e6, b["simulate_ms"], b["threads"], b["write_ms"], b.get("frame_gap_max_ms", 0.0)))
    return rows, notes, bad, {"eq": ex_eq, "altaz": ex_altaz, "landscape": ex_land, "smart": ex_smart, "clip": ex_clip, "mean": ex_mean}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this finished run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_export_gate"))
    ap.add_argument("--json", help="also write the rows to this file")
    ap.add_argument("--also", help="a .satcmd file whose commands run after the gate's, in the same launch")
    args = ap.parse_args()
    run = args.run
    if not run:
        run = os.path.join(REPO, args.out)
        os.makedirs(run, exist_ok=True)
        script = os.path.join(run, "sensor_export_gate.satcmd")
        text = SCRIPT
        if args.also:
            with open(args.also) as f:
                text += "\n" + f.read()
        with open(script, "w") as f:
            f.write(text)
        cmd = [sys.executable, os.path.join(HERE, "run.py"), script, "--out", run, "--timeout", "300", "--quiet"]
        print("sensor_export_gate: " + " ".join(cmd))
        rc = subprocess.run(cmd, cwd=REPO).returncode
        if rc != 0:
            print("sensor_export_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, notes, bad, folders = measure(run)
    fails = 0
    print("\n%-88s %-24s %-44s %s" % ("check", "measured", "expected", ""))
    for name, measured, expected, ok, unit in rows:
        ms = measured if isinstance(measured, str) else ("%.4f" % measured if isinstance(measured, float) else str(measured))
        print("%-88s %-24s %-44s %s" % (name, ms + (" " + unit if unit and not isinstance(measured, str) else ""), expected, "ok" if ok else "FAIL"))
        fails += 0 if ok else 1
    for n in notes:
        print("  note: " + n)
    for c, e in bad:
        print("  command failed: %s -> %s" % (c, e))
    for k, ex in folders.items():
        print("  %s: %s" % (k, ex["dir"]))
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"rows": [[r[0], r[1], r[2], bool(r[3]), r[4]] for r in rows], "notes": notes, "folders": {k: v["dir"] for k, v in folders.items()}}, f, indent=1)
    print("\nsensor_export_gate: %d checks, %d failed" % (len(rows), fails))
    sys.exit(1 if fails or bad else 0)


if __name__ == "__main__":
    main()
