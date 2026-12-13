#!/usr/bin/env python3
"""Photo mode's light-accounting gate (docs/subsystems/photo-mode.md, "What an exposure's light adds up to").

An exposure adds light from independent sources (the star tiles and fill, deep-sky objects, nebula layers and the
H-alpha underlay, the rendered scene with the Milky Way's diffuse light). This gate checks the SUM, with everything
on (the defaults), in two launches through run.py:

  starlight    three fields (galactic pole, b = 30, the plane) x two instruments (sct8, landscape): over the star
               list's field, stars drawn + diffuse Milky Way + the poles' offset (held by the natural sky) against
               the real tier's own stars (drawn or not) + Gaia's counts from the tier's end + tail + DGL
               (`sensor state` -> scene.starlight.field.ratio)                                          (5 %)
  diffuse      the diffuse light reaches the frame: the background median with scenemw=counts less with scenemw=0,
               against the starlight's boresight e-/px/s x the air's and the dust layer's transmittance   (10 %)
  limit        sct8 30 s on a dark field (the pole) and a Milky Way field (the plane): 8 test stars each at the
               reported 5-sigma limit and +-0.5 mag (`sensor star maglim=`), a noisy sub exported: the matched-
               filter S/N with the frame's own PSF from the noise-free target (5 at the limit, 20 %), the S/N
               measured in the FITS against it (3 standard errors), and the filter's scatter at blank places
               against the noise model (10 %)
  export       with the scene on: WCS of the test stars (0.5 px RMS), the raw sub's pixel noise against the scene's
               light as signal (z: mean, std), the light / background / limit cards in the header; a fixed
               landscape frame (Bayer) with its pixel noise and the truth streak on its streak
  pushInst dt  a tracked (equatorial) sct8 frame with each provider alone (deep stars, the HYG fallback, test
               stars, satellites with city=0 on the landscape lens): psf.tiers.threshold_scale stays 1; the far
               city lights alone on the same frame are a note (their scale is the wide tier's budget at work)

    build/photo_venv/Scripts/python tools/harness/sensor_light_gate.py               # two launches, measure, print
    build/photo_venv/Scripts/python tools/harness/sensor_light_gate.py --run A --run2 B   # measure finished runs

Needs astropy and numpy (build/photo_venv, as sensor_export_gate.py).
"""
import argparse
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

try:
    import numpy as np
    from astropy.io import fits
    from sensor_export_gate import wcs_case, check_files, REQUIRED, streak_measure
except ImportError as exc:  # pragma: no cover
    sys.exit(f"{exc}\nsensor_light_gate needs astropy and numpy: build/photo_venv (see sensor_export_gate.py).")

SITE = ["observer lat=32.2 lon=-110.9 alt=800", "time set 2026-05-16T08:30:00Z", "time pause", "set clouds_v2.coverage 0",
        "wait settle"]
# (name, RA, Dec): b = 90, 29.8, 0.0 (l 108, 96, 67); 40, 54, 48 degrees up at the gate's moment (new Moon, Sun -36).
FIELDS = [("pole", 192.86, 27.13), ("mid", 270.0, 66.56), ("plane", 300.0, 30.0)]
INSTS = [("sct8", "sct8 mode=window", 30), ("landscape", "landscape mode=binned", 10)]
DEFAULTS = "extinction=1 sky=model stars=1 planets=1 sats=0 bg=1 seeing=2 substep=0.5 scene=1 scenemw=counts scenezod=1 occlude=1 nebulae=1 underlay=1"
LIMIT_SUM = 0.05
LIMIT_DIFFUSE = 0.10
# Test stars: a 6 x 4 grid, 4 arcmin apart, the magnitude offsets cycling (-0.5, 0, +0.5) from the reported limit.
GRID = [(dx, dy) for dy in (-6, -2, 2, 6) for dx in (-10, -6, -2, 2, 6, 10)]
OFFS = (-0.5, 0.0, 0.5)
SNR_LIMIT = 0.20


def script_a():
    out = ["ui hide"] + SITE
    for key, use, t in INSTS:
        out += ["# starlight " + key, "sensor use " + use, "sensor set track=equatorial t=%d " % t + DEFAULTS, "sensor star clear"]
        for name, ra, dec in FIELDS:
            out += ["sensor point ra=%.5f dec=%.5f roll=0" % (ra, dec), "sensor expose", "sensor stats"]
    # the diffuse light reaches the frame: sct8 on the plane, counts against off
    out += ["# diffuse", "sensor use sct8 mode=window", "sensor set track=equatorial t=30 " + DEFAULTS,
            "sensor point ra=%.5f dec=%.5f roll=0" % FIELDS[2][1:], "sensor expose", "sensor stats", "sensor set scenemw=0",
            "sensor expose", "sensor stats", "sensor set scenemw=counts"]
    # pushInst dt: each provider alone on a tracked frame
    out += ["# pushinst", "sensor set t=60 stars=1 planets=0 sats=0", "sensor point ra=%.5f dec=%.5f roll=0" % FIELDS[1][1:],
            "sensor expose", "sensor sky deep=0", "sensor expose", "sensor sky deep=1", "sensor set stars=0",
            "sensor star here mag=3", "sensor star here mag=6", "sensor expose", "sensor star clear",
            "sensor use landscape mode=binned", "sensor set track=equatorial t=20 stars=0 planets=0 sats=1 city=0",
            "sensor point az=0 alt=35 roll=0", "sensor expose",
            # the far city lights alone (photo-mode.md "City lights as points"): the frame's foot is 5.6 deg under the
            # horizon over Tucson, so with city=1 (the default) the satellites' row was theirs too (2026-12-13)
            "sensor set sats=0 city=1", "sensor expose", "sensor set city=1", "sensor off"]
    return "\n".join(out) + "\n"


def star_cmds(ra0, dec0):
    out = ["sensor star clear"]
    for i, (dx, dy) in enumerate(GRID):
        out.append("sensor star ra=%.7f dec=%.7f maglim=%+.2f" % (ra0 + dx / 60.0 / math.cos(math.radians(dec0)), dec0 + dy / 60.0, OFFS[i % 3]))
    return out


def script_b():
    out = ["ui hide"] + SITE
    for name, ra, dec in (FIELDS[0], FIELDS[2]):
        out += ["# limit " + name, "sensor use sct8 mode=window", "sensor set track=equatorial t=30 " + DEFAULTS.replace("planets=1", "planets=0"),
                "sensor point ra=%.5f dec=%.5f roll=0" % (ra, dec), "sensor star clear", "sensor expose", "sensor dump file=lim_%s_base" % name]
        out += star_cmds(ra, dec)
        out += ["sensor cam on", "sensor cam set seed=11 save=1 combine=mean", "sensor expose", "sensor dump file=lim_%s_stars" % name, "sensor cam export", "sensor cam off"]
    # a fixed landscape frame with the scene, satellites on (a Bayer mosaic)
    out += ["# landscape", "sensor star clear", "sensor use landscape mode=binned", "sensor set track=fixed t=20 " + DEFAULTS.replace("sats=0", "sats=1"),
            "sensor point az=0 alt=25 roll=0", "sensor cam on", "sensor cam set seed=12 save=1", "sensor expose", "sensor dump file=land_fixed", "sensor cam export",
            "sensor cam off", "sensor off"]
    return "\n".join(out) + "\n"


def load_truth(path):
    with open(path) as f:
        t = json.load(f)
    for fr in t["frames"]:   # flat names, as sensor_export_gate.py's truth_of
        for st in fr["stars"]:
            st["x"], st["y"] = st["px"]
            st["ra"], st["dec"] = st["radec_deg"]
        for st in fr["streaks"]:
            st["x0"], st["y0"], st["x1"], st["y1"] = st["px"]
    return t


def load_results(run):
    out = []
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            out.append((j.get("cmd", "").strip(), j.get("result") or {}, j.get("ok", True), j.get("error")))
    return out


def exposes(res):
    return [r.get("sensor", {}) for c, r, ok, _ in res if ok and c.startswith("sensor expose")]


def dig(j, path, default=None):
    for k in path.split("."):
        if not isinstance(j, dict) or k not in j:
            return default
        j = j[k]
    return j


def measure_a(run, rows, notes):
    res = load_results(run)
    ex = exposes(res)
    stats = [r for c, r, ok, _ in res if ok and c.startswith("sensor stats")]
    if len(ex) < 12:
        rows.append(("run A: exposures", len(ex), ">= 12", False, ""))
        return
    k = 0
    for key, _, _ in INSTS:
        for name, ra, dec in FIELDS:
            s = ex[k]
            k += 1
            sl = dig(s, "scene.starlight", {})
            f = sl.get("field")
            if not f:
                rows.append(("starlight %s %s: the account" % (key, name), str(sl.get("note", sl.get("source"))), "field present", False, ""))
                continue
            nb = int(dig(s, "instrument.bands_n", 0) or len(dig(s, "sky.limit.mag_5sigma", [0])))
            ratios = [r for r in f["ratio"] if r > 0]
            sig = max(f.get("ratio_sigma_one_draw", [0.0])[:max(len(ratios), 1)] or [0.0])
            worst = max(abs(r - 1.0) for r in ratios) if ratios else 9.0
            tol = max(LIMIT_SUM, 3.0 * sig)
            # A small field's fill stars are one Poisson draw of Gaia's counts: the limit is 5 % or 3 sigma of that draw.
            rows.append(("starlight %s %s (b %.1f): (drawn + diffuse + pole) / (real tier + table), worst band (one draw: sigma %.3f)"
                         % (key, name, sl.get("boresight_galactic_lat_deg", 0.0), sig),
                         1.0 + (worst if ratios and max(ratios) - 1 >= 1 - min(ratios) else -worst), "1 +- %.3f" % tol, worst <= tol, "ratio"))
            lim = dig(s, "sky.limit", {})
            notes.append("starlight %s %s: %d stars listed, g_cut %.2f (%s), field %.3f deg^2; drawn %.4g, diffuse %.4g, pole %.4g e-/s (band 0) = "
                         "%.1f %% diffuse; total %.1f S10(V)/deg^2 = %.2f mag/arcsec^2 (G 8 up: real tier exact + counts + tail + DGL); "
                         "boresight diffuse %.2f mag/arcsec^2; sky from %s, mag_5sigma %s (model %s)"
                         % (key, name, f["stars_listed"], lim.get("g_cut", 0), lim.get("cut_by", "?"), f["deg2"], f["resolved_e_s"][0], f["diffuse_e_s"][0],
                            f["pole_offset_e_s"][0], 100.0 * f["diffuse_e_s"][0] / max(f["sum_e_s"][0], 1e-30), f["total_s10_v_per_deg2"],
                            f["total_mag_arcsec2"], sl.get("boresight_diffuse_mag_arcsec2", 99), lim.get("sky_from", "?"),
                            ["%.2f" % v for v in lim.get("mag_5sigma", [])[:nb]], ["%.2f" % v for v in lim.get("mag_5sigma_model", [])[:nb]]))
            if key == "sct8" and name == "pole":
                notes.append("all-sky mean (S10 V): %s; pole offset (in the natural sky) %s"
                             % (json.dumps(sl.get("all_sky_s10_v")), json.dumps(sl.get("pole_in_natural_sky"))))
    # diffuse into the frame
    on, off = ex[6], ex[7]
    st_on, st_off = stats[6], stats[7]
    T = 30.0
    got = (st_on["background_median_e"][0] - st_off["background_median_e"][0]) / T
    e_px = dig(on, "scene.starlight.boresight_e_px_s", [0])[0]
    tr = dig(on, "sky.limit.transmission", 1.0) * dig(on, "scene.extinction.clear_sky_transmittance", 1.0)
    want = e_px * tr
    err = got / want - 1.0 if want > 0 else 9.0
    rows.append(("diffuse Milky Way in the frame, sct8 plane: median(counts) - median(off), e-/px/s", got, "%.4g +- %d %%" % (want, 100 * LIMIT_DIFFUSE),
                 abs(err) <= LIMIT_DIFFUSE, "e-/px/s"))
    notes.append("diffuse: boresight %.4g e-/px/s above the air x transmission %.3f; the limit with it %s, without %s"
                 % (e_px, tr, dig(on, "sky.limit.mag_5sigma"), dig(off, "sky.limit.mag_5sigma")))
    # pushInst dt
    names = ["deep stars + fill + DSO (sky provider)", "HYG fallback (deep=0)", "test stars (V 3, 6)", "satellites (landscape, equatorial)"]
    for i, name in enumerate(names):
        s = ex[8 + i] if 8 + i < len(ex) else {}
        tiers = dig(s, "psf.tiers", {}) or {}
        sc = tiers.get("threshold_scale")
        rows.append(("pushInst dt, tracked 60 s, alone: %s; threshold scale (wide %s, demoted %s)" % (name, tiers.get("wide"), tiers.get("demoted")),
                     sc if sc is not None else -1, "1", sc == 1 or sc == 1.0, ""))
    # The far city lights alone: a note, not a row. Thousands of lamps 1-30 km off at the frame's foot have wings above
    # the floor for the whole exposure (rho = the exposure's light, dt right), so the wide tier's budget, not a wrong
    # dt, is what raises the threshold here (2026-12-13: scale 16, wide 37,880, demoted 0, with the lights per sub-step;
    # queued as one chord per batch instead, the longer segments cost more stamps and it rose to 16384).
    s = ex[12] if len(ex) > 12 else {}
    tiers = dig(s, "psf.tiers", {}) or {}
    notes.append("pushInst, far city lights alone (landscape, equatorial): threshold scale %s, wide %s, core %s, demoted %s, far %s; city %s lights, "
                 "%s instances, brightest V %s" % (tiers.get("threshold_scale"), tiers.get("wide"), tiers.get("core"), tiers.get("demoted"),
                                                    tiers.get("far"), dig(s, "city.lights"), dig(s, "city.instances"), dig(s, "city.brightest_mag")))


def calib(path):
    with fits.open(path) as hdul:
        h = hdul[0].header
        d = hdul[0].data.astype("float64")
    e = (d - h["PEDESTAL"]) * h["GAIN"] - h["DARKCUR"] * h["EXPTIME"]
    return e, h


def load_dump(run, name):
    cap = os.path.join(run, "captures")
    with open(os.path.join(cap, name + ".sensor.json")) as f:
        side = json.load(f)
    a = np.fromfile(os.path.join(cap, name + ".f32"), dtype="<f4").reshape(side["height"], side["width"], side["bands"])
    return a[::-1].astype("float64"), side   # bottom-up, as the FITS array


def mosaic(clean, h):
    """The noise-free image at each pixel's own Bayer site (FITS array order), or band 0."""
    if clean.shape[2] == 1 or "BAYERPAT" not in h:
        return clean[:, :, 0]
    pat = h["BAYERPAT"]
    rr, cc = np.mgrid[0:clean.shape[0], 0:clean.shape[1]]
    out = np.zeros(clean.shape[:2])
    for k, ch in enumerate(pat):
        sel = ((rr % 2) == k // 2) & ((cc % 2) == k % 2)
        out[sel] = clean[:, :, "RGB".index(ch)][sel]
    return out


def noise_rows(label, e, model, h, rows, mask=None):
    var = model + h["DARKCUR"] * h["EXPTIME"] + h["RDNOISE"] ** 2 + h["GAIN"] ** 2 / 12.0
    z = (e - model) / np.sqrt(np.maximum(var, 1e-9))
    ok = (model < 0.5 * h["FULLWELL"]) if mask is None else mask & (model < 0.5 * h["FULLWELL"])
    zz = z[ok]
    m, s = float(zz.mean()), float(zz.std())
    rows.append((label + ": pixel noise z = (raw - noise-free) / sqrt(signal + dark t + read^2), mean", m, "|mean| < 0.02", abs(m) < 0.02, ""))
    rows.append((label + ": pixel noise z, std (%d px; median signal %.1f e-)" % (zz.size, float(np.median(model[ok]))), s, "1 +- 0.03", abs(s - 1.0) < 0.03, ""))


def measure_b(run, rows, notes):
    res = load_results(run)
    ex = exposes(res)
    exports = [r for c, r, ok, _ in res if ok and c.startswith("sensor cam export")]
    if len(exports) < 3 or len(ex) < 5:
        rows.append(("run B: exports / exposures", "%d / %d" % (len(exports), len(ex)), ">= 3 / 5", False, ""))
        return
    for fi, name in enumerate(("pole", "plane")):
        exs = exports[fi]
        state = ex[2 * fi + 1]
        lim = dig(state, "sky.limit", {})
        m5 = lim.get("mag_5sigma", [99])[0]
        base, _ = load_dump(run, "lim_%s_base" % name)
        withs, _ = load_dump(run, "lim_%s_stars" % name)
        sub = [f for f in exs["files"] if f.startswith("sub_")][0]
        e, h = calib(os.path.join(exs["dir"], sub))
        truth = load_truth(os.path.join(exs["dir"], exs["truth"]))
        m0, m1 = base[:, :, 0], withs[:, :, 0]
        V = m1 + h["DARKCUR"] * h["EXPTIME"] + h["RDNOISE"] ** 2 + h["GAIN"] ** 2 / 12.0
        R = 14
        tests = sorted([s for s in truth["frames"][0]["stars"] if str(s["id"]).startswith("test:")], key=lambda s: int(str(s["id"]).split(":")[1]))
        per = {o: [] for o in OFFS}
        temps = []
        for s in tests:
            i = int(str(s["id"]).split(":")[1])
            x, y = int(round(s["px"][0] - 1.0)), int(round(s["px"][1] - 1.0))
            if not (R <= x < m0.shape[1] - R and R <= y < m0.shape[0] - R):
                continue
            box = (slice(y - R, y + R + 1), slice(x - R, x + R + 1))
            p = m1[box] - m0[box]
            if p.sum() <= 0:
                continue
            q = p / p.sum()
            w2 = float((q * q).sum())
            sig = math.sqrt(float((q * q * V[box]).sum())) / w2
            F = float(p.sum())
            Fh = float((q * (e[box] - m0[box])).sum()) / w2
            per[OFFS[i % 3]].append((F / sig, Fh / sig, F))
            temps.append(q)
        for o in OFFS:
            v = per[o]
            if not v:
                rows.append(("limit %s: test stars at %+.1f" % (name, o), 0, ">= 1", False, ""))
                continue
            true_snr = float(np.mean([a for a, _, _ in v]))
            meas = float(np.mean([b for _, b, _ in v]))
            want = 5.0 * 10 ** (-0.4 * o)
            rows.append(("limit %s (V %.2f%+.1f, %d stars): matched-filter S/N with the frame's PSF, noise-free" % (name, m5, o, len(v)), true_snr,
                         "%.2f +- %d %%" % (want, 100 * SNR_LIMIT), abs(true_snr / want - 1.0) <= SNR_LIMIT, "S/N"))
            se = 1.0 / math.sqrt(len(v))
            rows.append(("limit %s %+.1f: S/N measured in the exported sub" % (name, o), meas, "%.2f +- %.2f (3 se)" % (true_snr, 3 * se),
                         abs(meas - true_snr) <= 3 * se, "S/N"))
        # the filter at blank places: d - m0 is noise there (the base holds every real star)
        rng = np.random.default_rng(5)
        q = np.mean(temps, axis=0) if temps else None
        if q is not None:
            q = q / q.sum()
            w2 = float((q * q).sum())
            zs = []
            H, W = m0.shape
            txy = [(int(round(s["px"][0] - 1)), int(round(s["px"][1] - 1))) for s in tests]
            while len(zs) < 400:
                x, y = int(rng.integers(R, W - R)), int(rng.integers(R, H - R))
                if any(abs(x - a) < 3 * R and abs(y - b) < 3 * R for a, b in txy):
                    continue
                box = (slice(y - R, y + R + 1), slice(x - R, x + R + 1))
                if m1[box].max() > 0.3 * h["FULLWELL"]:
                    continue
                sig = math.sqrt(float((q * q * V[box]).sum())) / w2
                zs.append(float((q * (e[box] - m0[box])).sum()) / w2 / sig)
            zs = np.array(zs)
            rows.append(("limit %s: matched filter at 400 blank places, std of F/sigma (noise model)" % name, float(zs.std()), "1 +- 0.10",
                         abs(float(zs.std()) - 1.0) <= 0.10, ""))
        notes.append("limit %s: sky from %s; sky_e_px_s %s (lowest tenth), median %s, model %s; mag_5sigma %s, over the model sky %s; footprint %.1f px, PSF noise area %s px"
                     % (name, lim.get("sky_from"), lim.get("sky_e_px_s"), lim.get("sky_median_e_px_s"), lim.get("sky_model_e_px_s"),
                        lim.get("mag_5sigma"), lim.get("mag_5sigma_model"), lim.get("footprint_px", 0), lim.get("psf_noise_area_px")))
        # export rows on the scene-on sub
        if fi == 0:
            wcs_case("export sct8 equatorial, scene on: WCS (stars to V 14)", os.path.join(exs["dir"], sub), truth["frames"][0], rows,
                     mag_max=14.0, min_snr_e=400.0)
            noise_rows("export sct8 equatorial, scene on", e, m1, h, rows)
            cards(h, lim, rows, "sct8")
        ok, miss = check_files(exs["dir"], rows, exs["files"])
        rows.append(("export %s: files verify and carry the required keys" % name, "ok" if ok else "; ".join(miss[:4]), "ok", ok, ""))
    # the fixed landscape frame
    exs = exports[2]
    st = ex[4]
    sub = [f for f in exs["files"] if f.startswith("sub_")][0]
    e, h = calib(os.path.join(exs["dir"], sub))
    clean, _ = load_dump(run, "land_fixed")
    model = np.moveaxis(clean, 2, 0) if e.ndim == 3 else mosaic(clean, h)   # a binned colour sub is three planes
    noise_rows("export landscape fixed (Bayer), scene on", e, model, h, rows)
    cards(h, dig(st, "sky.limit", {}), rows, "landscape")
    truth = load_truth(os.path.join(exs["dir"], exs["truth"]))
    streaks = truth["frames"][0]["streaks"]
    if not streaks:
        rows.append(("export landscape fixed: a satellite streak to check the truth on", 0, ">= 1", False, "streaks"))
    else:
        s = max(streaks, key=lambda q: q["electrons"])
        x0, y0, x1, y1 = [v - 1.0 for v in s["px"]]
        img = clean[:, :, 1] if clean.shape[2] > 1 else clean[:, :, 0]
        _, _, _, _, offs, _ = streak_measure(img, x0, y0, x1, y1, 4.0)
        worst = max(abs(o) for o in offs) if offs else 99.0
        rows.append(("export landscape fixed: truth streak (V %.1f, %.0f px) on its ridge in the noise-free frame, max |offset|" % (s["mag"], math.hypot(x1 - x0, y1 - y0)),
                     worst, "< 2 px", worst < 2.0, "px"))
    wcs_case("export landscape fixed, scene on: WCS (green sites)", os.path.join(exs["dir"], sub), truth["frames"][0], rows, mag_max=4.5, min_snr_e=2000.0)


def cards(h, lim, rows, label):
    need = {"LIGHTVER": 1, "LSCENE": True, "LMILKYWY": "counts", "LZODI": True, "LNEBULA": True, "LHAUNDER": True}
    bad = ["%s=%r" % (k, h.get(k)) for k, v in need.items() if h.get(k) != v]
    for k in ("SKYFROM", "SKYLEV0", "MAGLIM0", "MAGLIMM0", "LSTARS", "LSTARCUT", "LDGLFRAC"):
        if k not in h:
            bad.append(k + " missing")
    if "MAGLIM0" in h and lim.get("mag_5sigma") and abs(h["MAGLIM0"] - lim["mag_5sigma"][0]) > 1e-3:
        bad.append("MAGLIM0 %.3f != state %.3f" % (h["MAGLIM0"], lim["mag_5sigma"][0]))
    if "SKYLEV0" in h and not h["SKYLEV0"] > 0:
        bad.append("SKYLEV0 <= 0")
    rows.append(("export %s: light / background / limit cards (%s, SKYLEV0 %s, MAGLIM0 %s)" % (label, h.get("SKYFROM"), h.get("SKYLEV0"), h.get("MAGLIM0")),
                 "ok" if not bad else "; ".join(bad), "ok", not bad, ""))


def launch(name, text, timeout):
    run = os.path.join(REPO, "harness_runs", name)
    os.makedirs(run, exist_ok=True)
    path = os.path.join(run, name + ".satcmd")
    with open(path, "w") as f:
        f.write(text)
    cmd = [sys.executable, os.path.join(HERE, "run.py"), path, "--out", run, "--timeout", str(timeout), "--quiet"]
    print("sensor_light_gate: " + " ".join(cmd))
    rc = subprocess.run(cmd, cwd=REPO).returncode
    if rc != 0:
        print("sensor_light_gate: %s failed (run.py exit %d); measuring what it wrote" % (name, rc))
    return run


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="part A (starlight, diffuse, pushInst): measure this finished run")
    ap.add_argument("--run2", help="part B (limit, export): measure this finished run")
    ap.add_argument("--only", choices=["a", "b"], help="launch one part only")
    ap.add_argument("--json", help="also write the rows to this file")
    args = ap.parse_args()
    rows, notes = [], []
    ra, rb = args.run, args.run2
    if not ra and not rb:
        if args.only != "b":
            ra = launch("sensor_light_gate_a", script_a(), 300)
        if args.only != "a":
            rb = launch("sensor_light_gate_b", script_b(), 300)
    if ra:
        measure_a(ra, rows, notes)
    if rb:
        measure_b(rb, rows, notes)
    fails = 0
    print("\n%-110s %-22s %-28s %s" % ("check", "measured", "expected", ""))
    for name, measured, expected, ok, unit in rows:
        ms = measured if isinstance(measured, str) else ("%.4f" % measured if isinstance(measured, float) else str(measured))
        print("%-110s %-22s %-28s %s" % (name, ms + (" " + unit if unit and not isinstance(measured, str) else ""), expected, "ok" if ok else "FAIL"))
        fails += 0 if ok else 1
    for n in notes:
        print("  note: " + n)
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"rows": [[r[0], r[1], r[2], bool(r[3]), r[4]] for r in rows], "notes": notes}, f, indent=1)
    print("\nsensor_light_gate: %d checks, %d failed" % (len(rows), fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
