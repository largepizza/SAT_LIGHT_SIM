#!/usr/bin/env python3
"""Photo mode's sky-content gate (docs/subsystems/photo-mode.md, "Sky content").

One app launch runs a fixed script; this tool then measures the star lists and the raw float dumps against values
worked out here or by the stand-alone libraries (SkyTool, tools/photo/dso_render.py), never by the app:

  counts      the stars an exposure drew inside the target = `SkyTool field` for the same rectangle, limit and
              epoch, star for star (pole, plane, mid latitude); their pixels = a gnomonic projection done here
  pairs       no more pairs of drawn stars within 2 arcsec than the tile file + fill hold alone (a star drawn by
              two providers would be such a pair)
  photometry  five isolated catalogue stars on sct8: aperture electrons = Z_V 10^(-0.4 V) A tau QE T        (2 %)
  epoch       Barnard's Star sits where Gaia's proper motion puts it at the sim's date                       (1 px)
              (a 10 px aperture: in 2036 it passes 7.4 arcsec from a G 11.9 star)
  M13         research1m: electrons of the deep-sky provider + the real-tier stars = the catalogue V         (5 %)
              and the light in annuli = the King profile of tools/photo/dso_render.py                        (10 %)
  M31, M57    widefield / sct8: the object's electrons in the image = the catalogue magnitude                (3 %)
  viewfinder  a capture of the viewfinder = the stretched CPU dump, on a frame holding a smooth image
  compute     the image add on the path without float32 blending = the blend path's frame total      (0.001 %)
  moving      M57 under a fixed mount (layers shifted per batch) adds what it adds under equatorial      (0.1 %)
  fill at M13 the count table has the cluster's own stars taken out: the fill of M13's field is the same with
              and without the cluster drawn, and at the density of the tiles around it

    python tools/harness/sensor_sky_gate.py                  # launch, measure, print; exit 1 on a failure
    python tools/harness/sensor_sky_gate.py --run <run dir>  # measure an existing run again (no launch)
    python tools/harness/sensor_sky_gate.py --also x.satcmd  # the same launch then runs more commands

Needs numpy, Pillow (the viewfinder check) and build/Release/SkyTool.exe
(cmake --build build --config Release --target SkyTool). The launch goes through run.py (the launch gate spaces it).
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools", "photo"))
import healpix as hp  # noqa: E402

RAD = math.pi / 180.0
OBS = "observer lat=32.2 lon=-110.9 alt=800"

# name, ISO time (the field near the meridian at local midnight), RA, Dec
FIELDS = [("pole", "2036-04-03T07:00:00Z", 192.8595, 27.1283),
          ("plane", "2036-08-01T07:00:00Z", 308.9712, 40.6636),
          ("mid", "2036-08-01T07:00:00Z", 234.0495, 86.1432)]

# Barnard's Star, Gaia DR3 4472832130942575872 (epoch 2016.0): the hand value of the epoch check.
BARNARD = dict(ra=269.44850252543836, dec=4.739420051112412, pmra=-801.551, pmdec=10362.394, epoch=2016.0)
T_BARNARD = "2036-06-21T07:00:00Z"
T_M13, T_M31, T_M57 = "2036-06-01T07:00:00Z", "2036-10-03T07:00:00Z", "2036-07-05T07:00:00Z"


def epoch_of(iso):
    """Julian epoch of a UTC ISO time (JD from the civil date; UTC against TT is 2e-6 yr)."""
    y, mo, d = int(iso[0:4]), int(iso[5:7]), int(iso[8:10])
    h, mi, s = int(iso[11:13]), int(iso[14:16]), int(iso[17:19])
    a = (14 - mo) // 12
    yy, mm = y + 4800 - a, mo + 12 * a - 3
    jdn = d + (153 * mm + 2) // 5 + 365 * yy + yy // 4 - yy // 100 + yy // 400 - 32045
    jd = jdn + (h - 12) / 24.0 + mi / 1440.0 + s / 86400.0
    return 2000.0 + (jd - 2451545.0) / 365.25


def barnard_at(epoch):
    dt = epoch - BARNARD["epoch"]
    dec = BARNARD["dec"] + BARNARD["pmdec"] * 1e-3 / 3600.0 * dt
    ra = BARNARD["ra"] + BARNARD["pmra"] * 1e-3 / 3600.0 * dt / math.cos(0.5 * (dec + BARNARD["dec"]) * RAD)
    return ra, dec


MOVING_MARK = "sensor sky frac=0.1 once=1"  # a no-op that marks where the moving-field exposures start


def build_script():
    bra, bdec = barnard_at(epoch_of(T_BARNARD))
    s = [OBS, "time pause"]
    # counts + photometry: sct8, a set sky, no extinction (the hand values have none)
    s += ["sensor use sct8 mode=window",
          "sensor set track=equatorial extinction=0 sky=21.8 stars=1 planets=0 sats=0 bg=1 seeing=2 substep=0.5 t=60 nebulae=0 underlay=0",
          "sensor sky deep=1 fill=1 dso=1 frac=0.1 cap=2000000"]
    for name, iso, ra, dec in FIELDS:
        s += ["time set " + iso, "wait settle", "sensor point ra=%.4f dec=%.4f roll=0" % (ra, dec), "sensor expose",
              "sensor sky stars file=cnt_" + name]
        if name == "pole":
            s += ["sensor dump file=phot_pole"]
    # epoch: Barnard's Star at the boresight, by the hand value. A 10 px aperture (4.5 sigma): in 2036 a G 11.9 star
    # sits 7.4 arcsec (19 px) from it and carries 8.6 % of its light
    s += ["time set " + T_BARNARD, "wait settle", "sensor point ra=%.7f dec=%.7f roll=0" % (bra, bdec), "sensor set t=10",
          "sensor expose", "sensor stats r=10", "sensor sky stars file=barnard"]
    # M57 on sct8, with and without the deep-sky provider; the viewfinder against the dump on the frame with it
    s += ["time set " + T_M57, "wait settle", "sensor point ra=283.3962 dec=33.0286 roll=0", "sensor set t=60",
          "sensor sky dso=0", "sensor expose", "sensor stats", "sensor dump file=m57_off",
          "sensor sky dso=1", "sensor expose", "sensor stats", "sensor sky objects", "sensor dump file=m57_on",
          "sensor png file=m57_cpu", "wait 3", "capture m57_view wait=1",
          # ... and once more with the PSF left off its smooth light (the convolution's own rows)
          "sensor psf smooth=0", "sensor expose", "sensor dump file=m57_nopsf", "sensor psf smooth=1"]
    # M13 on research1m, without the fill (the cluster alone is the difference of the two frames). Then once with
    # the fill, objects off and on, for the fill row.
    s += ["sensor use research1m mode=window", "sensor set t=60", "time set " + T_M13, "wait settle",
          "sensor point ra=250.4235 dec=36.4613 roll=0",
          "sensor sky fill=0 dso=0", "sensor expose", "sensor stats", "sensor dump file=m13_off",
          "sensor sky dso=1", "sensor expose", "sensor stats", "sensor sky objects", "sensor sky stars file=m13",
          "sensor dump file=m13_on",
          "sensor sky fill=1 dso=0", "sensor expose", "sensor sky dso=1", "sensor expose", "sensor sky stars file=m13_fill"]
    # M31 on widefield (three bands)
    s += ["sensor use widefield mode=window", "sensor set t=300 substep=0.5", "time set " + T_M31, "wait settle",
          "sensor point ra=10.6848 dec=41.2691 roll=0",
          "sensor sky dso=0", "sensor expose", "sensor stats", "sensor dump file=m31_off",
          "sensor sky dso=1", "sensor expose", "sensor stats", "sensor sky objects", "sensor dump file=m31_on"]
    # the image-add pass on the path for a device without float32 blending: M57 again
    s += ["sensor set accum=compute", "sensor use sct8 mode=window", "sensor set t=60", "time set " + T_M57, "wait settle",
          "sensor point ra=283.3962 dec=33.0286 roll=0", "sensor expose", "sensor stats", "sensor png file=m57_compute",
          "sensor set accum=auto"]
    # a moving field: M57 under a fixed mount (its layer shifted per batch, remade as it drifts) against equatorial,
    # each with and without the objects; 6 s at 0.05 s sub-steps = 8 batches, 25 px of drift per batch
    s += ["sensor use sct8 mode=window", "sensor set t=6 substep=0.05", MOVING_MARK]
    for track in ("fixed", "equatorial"):
        s += ["sensor point ra=283.3962 dec=33.0286 roll=0", "sensor set track=" + track,
              "sensor sky dso=0", "sensor expose", "sensor stats", "sensor sky dso=1", "sensor expose", "sensor stats"]
    s += ["sensor set substep=0.5", "sensor off"]
    # The gate runs on the PSF in use (the pupil PSF): an aperture's hand value is the star's electrons x the
    # model's encircled energy at that radius (`psf.bands[].ee` of the exposure's state, ee_of below).
    return "\n".join(s) + "\n"


def ee_of(psf, r_px, band=0):
    """The PSF model's encircled energy at r_px (a source at a pixel centre; 1 when the model states none)."""
    try:
        t = psf["bands"][band]["ee"]
    except (KeyError, IndexError, TypeError):
        return 1.0
    rs, fs = t["r_px"], t["fraction"]
    if r_px <= rs[0]:
        return fs[0]
    for i in range(1, len(rs)):
        if r_px <= rs[i]:
            return fs[i - 1] + (fs[i] - fs[i - 1]) * (r_px - rs[i - 1]) / (rs[i] - rs[i - 1])
    return fs[-1]


# ── The hand values: the band zero points of photo-mode.md "Units" and the presets of data/instruments.json ──
JY = 1.51e7
Z = {"V": JY * 3640.0 * 0.16, "G": JY * 3640.0 * 0.16, "R": JY * 3080.0 * 0.23, "B": JY * 4260.0 * 0.22}


def band_mag(band, v, bv):
    return {"V": v, "G": v, "B": v + bv, "R": v - 0.58 * bv}[band]


def instrument(inst_id):
    with open(os.path.join(REPO, "data", "instruments.json")) as f:
        d = json.load(f)
    for i in d["instruments"] if isinstance(d, dict) else d:
        if i["id"] == inst_id:
            o, s = i["optics"], i["sensor"]
            area = math.pi / 4.0 * (o["aperture_mm"] * 1e-3) ** 2 * (1.0 - o["obstruction"] ** 2)
            return dict(area=area, tau=o["throughput"], bands=[(b["name"], b["qe"]) for b in s["bands"]],
                        scale=206264.80624709636 * s["pixel_um"] * 1e-3 / o["focal_mm"])
    raise KeyError(inst_id)


def point_rate(inst, band_index, v, bv=0.0):
    name, qe = inst["bands"][band_index]
    return Z[name] * 10.0 ** (-0.4 * band_mag(name, v, bv)) * inst["area"] * inst["tau"] * qe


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
    return a.reshape(side["height"], side["width"], side["bands"]).astype("float64"), side


STAR_DT = [("ra", "<f8"), ("dec", "<f8"), ("g", "<f4"), ("v", "<f4"), ("bv", "<f4"), ("pmra", "<f4"), ("pmdec", "<f4"),
           ("flags", "<u2"), ("kind", "<u2"), ("tile", "<i4"), ("index", "<i8")]


def load_app_stars(run, name):
    import numpy as np
    dt = np.dtype(STAR_DT + [("x", "<f8"), ("y", "<f8"), ("rate", "<f4")])
    assert dt.itemsize == 72
    return np.fromfile(os.path.join(run, "captures", name + ".stars"), dtype=dt)


def load_tool_stars(path):
    import numpy as np
    dt = np.dtype(STAR_DT)
    assert dt.itemsize == 52
    return np.fromfile(path, dtype=dt)


def unit(ra, dec):
    import numpy as np
    ra, dec = np.asarray(ra) * RAD, np.asarray(dec) * RAD
    return np.stack([np.cos(dec) * np.cos(ra), np.cos(dec) * np.sin(ra), np.sin(dec)], axis=-1)


def project(ra0, dec0, f, cx, cy, ra, dec):
    """Gnomonic, north up, east left (photo mode at roll 0, equatorial): target pixels."""
    import numpy as np
    z = unit(ra0, dec0)
    east = np.cross([0.0, 0.0, 1.0], z)
    east /= np.linalg.norm(east)
    north = np.cross(z, east)
    e = unit(ra, dec)
    w = e @ z
    return cx - f * (e @ east) / w, cy - f * (e @ north) / w


def close_pairs(ra, dec, sep_arcsec):
    """Pairs closer than sep on the sky (a grid on the tangent plane of the mean direction)."""
    import numpy as np
    if len(ra) < 2:
        return 0
    u = unit(ra, dec)
    c = u.mean(axis=0)
    c /= np.linalg.norm(c)
    a = np.cross([0.0, 0.0, 1.0], c)
    a /= np.linalg.norm(a)
    b = np.cross(c, a)
    x = (u @ a) / (u @ c) / RAD * 3600.0
    y = (u @ b) / (u @ c) / RAD * 3600.0
    order = np.argsort(x)
    x, y = x[order], y[order]
    n = 0
    j0 = 0
    for i in range(len(x)):
        while x[i] - x[j0] > sep_arcsec:
            j0 += 1
        if i > j0:
            d2 = (x[j0:i] - x[i]) ** 2 + (y[j0:i] - y[i]) ** 2
            n += int((d2 < sep_arcsec * sep_arcsec).sum())
    return n


def measure(run, skytool):
    import numpy as np
    res = load_results(run)
    bad = [(c, e) for c, _, ok, e in res if not ok]
    rows = []

    def row(check, measured, expected, limit, unit_, rel=True, note=None):
        err = (measured / expected - 1.0) * 100.0 if rel else measured - expected
        r = {"check": check, "measured": measured, "expected": expected, "error": err, "limit": limit,
             "unit": "%" if rel else unit_, "pass": bool(abs(err) <= limit)}
        if note:
            r["note"] = note
        rows.append(r)

    def before(pred, what):
        """The result of the last `what` command before the first command matching pred."""
        last = None
        for c, r, ok, _ in res:
            if pred(c):
                return last
            if c.startswith(what) and ok:
                last = r
        return None

    deep = os.path.join(REPO, "assets", "stars", "deep")
    tmp = os.path.join(run, "sky_gate_tmp")
    os.makedirs(tmp, exist_ok=True)

    # ── counts, pixels, pairs ──
    for name, iso, ra0, dec0 in FIELDS:
        ex = before(lambda c: "file=cnt_" + name in c, "sensor expose")
        if not ex:
            rows.append({"check": "counts %s" % name, "pass": False, "note": "no exposure"})
            continue
        st = ex["sensor"]
        sky = st["sky"]
        W, H, f = st["target"]["width"], st["target"]["height"], st["target"]["focal_px"]
        cx, cy = st["target"]["centre_px"]
        app = load_app_stars(run, "cnt_" + name)
        cat = app[(app["kind"] == 3) | (app["kind"] == 4)]
        inside = cat[(cat["x"] >= 0) & (cat["x"] <= W) & (cat["y"] >= 0) & (cat["y"] <= H)]
        out = os.path.join(tmp, name + ".bin")
        g_cut, epoch = sky["limit"]["g_cut"], sky["exposure"]["epoch_year"]
        cmd = [skytool, "field", os.path.join(deep, "star_tiles_g12.bin"), os.path.join(deep, "star_counts.bin"),
               repr(ra0), repr(dec0), "0", repr(W / f / RAD), repr(H / f / RAD), repr(g_cut), repr(epoch), out]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
        tool = load_tool_stars(out)
        ka = set(zip(inside["tile"].tolist(), inside["index"].tolist(), (inside["kind"] == 4).tolist()))
        kt = set(zip(tool["tile"].tolist(), tool["index"].tolist(), ((tool["flags"] & 32) != 0).tolist()))
        row("counts %s: stars drawn in the target (G < %.2f, %d real + %d fill)" % (name, g_cut, int((inside["kind"] == 3).sum()),
            int((inside["kind"] == 4).sum())), float(len(ka)), float(len(kt)), 0.0, "stars", rel=False,
            note="limit cut by %s; epoch %.4f (gate's own %.4f)" % (sky["limit"]["cut_by"], epoch, epoch_of(iso)))
        row("counts %s: stars in one list only" % name, float(len(ka ^ kt)), 0.0, 0.0, "stars", rel=False)
        # the same star at the same place: SkyTool's RA / Dec through this file's projection against the app's pixels
        ti = {(t, i, k): n for n, (t, i, k) in enumerate(zip(tool["tile"].tolist(), tool["index"].tolist(), ((tool["flags"] & 32) != 0).tolist()))}
        idx = np.array([ti.get((t, i, k), -1) for t, i, k in zip(inside["tile"].tolist(), inside["index"].tolist(), (inside["kind"] == 4).tolist())])
        okm = idx >= 0
        px, py = project(ra0, dec0, f, cx, cy, tool["ra"][idx[okm]], tool["dec"][idx[okm]])
        dpx = np.hypot(px - inside["x"][okm], py - inside["y"][okm])
        row("counts %s: largest pixel offset from SkyTool's position" % name, float(dpx.max()) if dpx.size else 0.0, 0.0, 0.01, "px", rel=False)
        dv = np.abs(tool["v"][idx[okm]] - inside["v"][okm])
        row("counts %s: largest V difference" % name, float(dv.max()) if dv.size else 0.0, 0.0, 1e-6, "mag", rel=False)
        # pairs: every fixed source the exposure drew (catalogue + fill + deep-sky stars) against the files alone
        allin = app[(app["x"] >= 0) & (app["x"] <= W) & (app["y"] >= 0) & (app["y"] <= H) & (app["kind"] != 5)]
        row("pairs %s: drawn stars within 2 arcsec of another" % name, float(close_pairs(allin["ra"], allin["dec"], 2.0)),
            float(close_pairs(tool["ra"], tool["dec"], 2.0)), 0.0, "pairs", rel=False,
            note="stars from: %s" % sky["stars_from"])

    # ── photometry: isolated catalogue stars in the pole field ──
    try:
        img, side = load_dump(run, "phot_pole")
        img = img[:, :, 0]
        T = side["accumulated_s"]
        inst = instrument("sct8")
        app = load_app_stars(run, "cnt_pole")
        H, W = img.shape
        ok = (app["x"] > 80) & (app["x"] < W - 80) & (app["y"] > 80) & (app["y"] < H - 80)
        cand = app[ok & (app["kind"] == 3) & (app["v"] > 7.5) & (app["v"] < 12.5)]
        picked = []
        for s in cand[np.argsort(cand["v"])]:
            d = np.hypot(app["x"] - s["x"], app["y"] - s["y"])
            near = app[(d < 60.0) & (d > 0.0)]
            # isolated: nothing within 60 px carrying more than 0.2 % of its light
            if near.size == 0 or near["rate"].max() < 0.002 * s["rate"]:
                picked.append(s)
            if len(picked) == 5:
                break
        yy, xx = np.mgrid[0:H, 0:W]
        for s in picked:
            x0, x1 = int(s["x"]) - 60, int(s["x"]) + 61
            y0, y1 = int(s["y"]) - 60, int(s["y"]) + 61
            sub = img[y0:y1, x0:x1]
            r = np.hypot(xx[y0:y1, x0:x1] + 0.5 - s["x"], yy[y0:y1, x0:x1] + 0.5 - s["y"])
            bg = np.median(sub[(r > 40) & (r < 58)])
            e = (sub[r <= 24] - bg).sum()
            # r = 24 px holds ee(24) of the star; the ring the background is taken from (40-58 px) holds some of its
            # halo too, which the subtraction removes from every aperture pixel
            ee24 = ee_of(side.get("psf"), 24.0)
            ring = (ee_of(side.get("psf"), 58.0) - ee_of(side.get("psf"), 40.0)) / (58.0 ** 2 - 40.0 ** 2) * 24.0 ** 2
            row("photometry: V %.3f, B-V %+.2f star at (%.0f, %.0f), 60 s, r = 24 px = %.4f of it" % (s["v"], s["bv"], s["x"], s["y"], ee24 - ring),
                float(e), point_rate(inst, 0, float(s["v"]), float(s["bv"])) * T * (ee24 - ring), 0.5, "%")
        if len(picked) < 5:
            rows.append({"check": "photometry: five isolated stars", "pass": False, "note": "only %d found" % len(picked)})
    except Exception as ex:  # noqa: BLE001
        rows.append({"check": "photometry", "pass": False, "note": repr(ex)})

    # ── epoch: Barnard's Star at the boresight ──
    ex = before(lambda c: "file=barnard" in c, "sensor expose")
    stt = before(lambda c: "file=barnard" in c, "sensor stats")
    if ex and stt and "aperture" in stt:
        st = ex["sensor"]
        cx, cy = st["target"]["centre_px"]
        mx, my = stt["aperture"]["centroid"]
        bra, bdec = barnard_at(epoch_of(T_BARNARD))
        app = load_app_stars(run, "barnard")
        d = np.hypot(app["x"] - cx, app["y"] - cy)
        k = int(np.argmin(d + 1e3 * (app["kind"] != 3)))
        row("epoch: Barnard's Star, centroid from the hand position (2036.47)", float(math.hypot(mx - cx, my - cy)), 0.0, 1.0, "px",
            rel=False, note="list: V %.2f at %.2f px from the centre; J2000 place is %.0f px away" % (
                app["v"][k], d[k], 3600.0 * math.hypot(bdec - 4.693391, (bra - 269.452077) * math.cos(bdec * RAD)) / st["target"]["scale_arcsec_px"]))
        ee10 = ee_of(st.get("psf"), 10.0)
        row("epoch: Barnard's Star, electrons in a 10 px aperture = %.4f of it (V from the list)" % ee10, float(stt["aperture"]["electrons"][0]),
            point_rate(instrument("sct8"), 0, float(app["v"][k])) * st["accumulated_s"] * ee10, 2.0, "%")
    else:
        rows.append({"check": "epoch: Barnard's Star", "pass": False, "note": "no exposure"})

    # ── deep-sky objects: the image with the provider minus the image without it ──
    def dso_case(tag, inst_id, obj_id, limit, band):
        try:
            on, side = load_dump(run, tag + "_on")
            off, _ = load_dump(run, tag + "_off")
        except Exception as ex:  # noqa: BLE001
            rows.append({"check": "%s" % tag, "pass": False, "note": repr(ex)})
            return None
        objs = before(lambda c: "file=%s_on" % tag in c, "sensor sky objects")["objects"]
        T = side["accumulated_s"]
        inst = instrument(inst_id)
        diff = on - off
        me = [o for o in objs if o["id"].lower() == obj_id.lower() or obj_id.lower() in o["id"].lower()]
        if not me:
            rows.append({"check": "%s: %s in the field" % (tag, obj_id), "pass": False, "note": "objects: " + ", ".join(o["id"] for o in objs)})
            return None
        me = me[0]
        H, W, _ = diff.shape
        yy, xx = np.mgrid[0:H, 0:W]
        r = np.hypot(xx + 0.5 - me["x"], yy + 0.5 - me["y"]) * inst["scale"]
        return dict(diff=diff, r=r, me=me, objs=objs, T=T, inst=inst, side=side, band=band, limit=limit)

    c = dso_case("m13", "research1m", "NGC6205", 5.0, 0)
    if c:
        import dso_render
        me, T, inst = c["me"], c["T"], c["inst"]
        cat = dso_render.load_catalog()
        obj = dso_render.find(cat, "M13")
        g = obj["gc"]
        rt = g["rt"] * 60.0
        inside = c["r"] <= rt
        e_dso = float(c["diff"][:, :, 0][inside].sum())
        stars = load_app_stars(run, "m13")
        sep = np.hypot(stars["x"] - me["x"], stars["y"] - me["y"]) * inst["scale"]
        real = stars[(stars["kind"] == 3) & (sep < g["rh"] * 60.0 * 2.0)]
        e_real = float(sum(point_rate(inst, 0, float(v)) for v in real["v"]) * T)
        e_cat = point_rate(inst, 0, obj["v"]) * T
        # The cluster's members in the real tier, by the reference reader: the tier's stars within min(r_t, 5 r_h)
        # no brighter than a member can be (V >= the distance modulus - 3), less the field's share from an annulus
        # of 4.5 deg^2 outside the cluster. The model owes the catalogue's light less these.
        import star_tiles
        tiles = star_tiles.StarTiles(os.path.join(REPO, "assets", "stars", "deep", "star_tiles_g12.bin"))
        r_in = min(g["rt"], 5.0 * g["rh"]) / 60.0
        r_a = max(1.5 * r_in, g["rt"] / 60.0)
        r_b = math.sqrt(r_a * r_a + 1.44)
        near = tiles.cone(obj["ra"], obj["dec"], r_b, 12.0, epoch=epoch_of(T_M13))
        sep_n = hp.sep_deg(hp.unit(near["ra"], near["dec"]), hp.unit(obj["ra"], obj["dec"]))
        ok_v = near["v"] >= g["dm"] - 3.0
        f_n = 10.0 ** (-0.4 * near["v"].astype("float64"))
        f_in = float(f_n[ok_v & (sep_n <= r_in)].sum())
        f_field = float(f_n[ok_v & (sep_n >= r_a) & (sep_n <= r_b)].sum()) * r_in * r_in / (r_b * r_b - r_a * r_a)
        members = max(0.0, f_in - f_field)
        total_flux = 10.0 ** (-0.4 * obj["v"])
        row("M13: the real tier's members the provider found (%d stars inside %.1f arcmin)" % (me.get("members_stars", -1), r_in * 60.0),
            me.get("members_flux", 0.0) / total_flux * 100.0, members / total_flux * 100.0, 0.01, "% of V", rel=False,
            note="field share %.3f %% of the cluster's light; the generated stars above the tier were %.2f %%" % (
                100.0 * f_field / total_flux, 100.0 * me["skipped_flux"] / me["total_flux"]))
        # the part of the King profile inside the target (the tidal radius is wider than the sensor)
        fr = float((dso_render.king_enclosed(np.array([min(rt, 0.5 * c["side"]["width"] * inst["scale"])]), g["rc"] * 60.0, rt))[0])
        row("M13 research1m 60 s: deep-sky stars + smooth light (%d stars, %.0f %% smooth)" % (me["stars"], 100.0 * me["smooth_fraction"]),
            e_dso, e_cat * (1.0 - members / total_flux), 0.5, "%",
            note="expected = V %.2f less its members in the real tier (reference reader); %.4f of the King light is inside the inscribed circle" % (
                obj["v"], fr))
        # The cluster as drawn: the object's light in the picture + the real-tier stars the app drew inside the
        # members' cone (the app's own list, no brighter than a member can be), less the field's share.
        cone = stars[(stars["kind"] == 3) & (sep <= r_in * 3600.0) & (stars["v"] >= g["dm"] - 3.0)]
        e_cone = float(sum(point_rate(inst, 0, float(v)) for v in cone["v"]) * T)
        e_field = e_cat * f_field / total_flux
        row("M13: + the real-tier stars drawn inside %.1f arcmin, against the whole catalogue V" % (r_in * 60.0),
            e_dso + e_cone - e_field, e_cat, 0.5, "%",
            note="%d real-tier stars drawn there carry %.0f e- (%.2f %% of V; the field's share %.2f %%); inside 2 r_h: %d stars, %.2f %%" % (
                len(cone), e_cone, 100.0 * e_cone / e_cat, 100.0 * e_field / e_cat, len(real), 100.0 * e_real / e_cat))
        row("M13: real-tier stars drawn inside the members' cone", len(cone), me.get("members_stars", -1), 0, "stars", rel=False)
        # The profile of the cluster as drawn: the object's light and those real-tier stars, per annulus (the
        # field's share by area).
        edges = np.array([0.0, 0.5, 1.0, 2.0, 3.5, 6.0, 10.0]) * 60.0
        enc = dso_render.king_enclosed(edges, g["rc"] * 60.0, rt)
        sep_c = np.hypot(cone["x"] - me["x"], cone["y"] - me["y"]) * inst["scale"]
        e_c = np.array([point_rate(inst, 0, float(v)) for v in cone["v"]]) * T
        for i in range(len(edges) - 1):
            m = (c["r"] >= edges[i]) & (c["r"] < edges[i + 1])
            hi = min(edges[i + 1], r_in * 3600.0)
            share = e_field * max(0.0, hi * hi - edges[i] * edges[i]) / (r_in * 3600.0) ** 2
            meas = float(c["diff"][:, :, 0][m].sum()) + float(e_c[(sep_c >= edges[i]) & (sep_c < edges[i + 1])].sum()) - share
            row("M13 profile: %.1f - %.1f arcmin" % (edges[i] / 60.0, edges[i + 1] / 60.0), meas,
                float(enc[i + 1] - enc[i]) * e_cat, 10.0, "%")

    for tag, inst_id, obj_id, band, name in (("m31", "widefield", "NGC0224", 1, "M31 widefield 300 s"), ("m57", "sct8", "NGC6720", 0, "M57 sct8 60 s")):
        c = dso_case(tag, inst_id, obj_id, 3.0, band)
        if not c:
            continue
        me, T, inst, objs = c["me"], c["T"], c["inst"], c["objs"]
        others = [o for o in objs if o is not me and not o["below_horizon"]]
        # everything the provider drew, against what it says it drew (GPU add = CPU raster + star rates)
        said = sum(o["smooth_e_per_s"][band] for o in objs) * T
        tot = float(c["diff"][:, :, band].sum())
        # the object alone: an aperture of 1.6 radii, less the other objects' reported light inside it
        ap = c["r"] <= 1.6 * me["radius_arcsec"]
        e_ap = float(c["diff"][:, :, band][ap].sum())
        scale = inst["scale"]
        contam = sum(o["smooth_e_per_s"][band] * T for o in others
                     if math.hypot(o["x"] - me["x"], o["y"] - me["y"]) * scale < 1.6 * me["radius_arcsec"])
        bname = inst["bands"][band][0]
        e_cat = point_rate(inst, band, me["v"], me["bv"]) * T
        row("%s: electrons in 1.6 radii, band %s (V %.2f, B-V %.2f)" % (name, bname, me["v"], me["bv"]), e_ap - contam, e_cat, 3.0, "%",
            note="%d other objects in the field, %.3g e- of theirs inside the aperture removed" % (len(others), contam))
        stars_e = tot - said
        row("%s: image total against the rasters the provider reported" % name, tot, said, 0.5, "%",
            note="the difference (%.3g e-) is the provider's stars" % stars_e)

    # ── the compute path's image add against the blend path's, M57 ──
    # ── the PSF on smooth light: M57's raster as the app convolved it against the unconvolved one convolved here ──
    try:
        import sensor_psf_gate
        on, side = load_dump(run, "m57_on")
        off, _ = load_dump(run, "m57_off")
        raw, _ = load_dump(run, "m57_nopsf")
        objs = before(lambda c: "file=m57_on" in c, "sensor sky objects")["objects"]
        me = [o for o in objs if "6720" in o["id"]][0]
        scale = side["target"]["scale_arcsec_px"]
        half = int(1.6 * me["radius_arcsec"] / scale) + 48
        x0, y0 = int(me["x"]) - half, int(me["y"]) - half
        a = np.asarray(on[y0:y0 + 2 * half, x0:x0 + 2 * half, 0], dtype="float64") - off[y0:y0 + 2 * half, x0:x0 + 2 * half, 0]
        b = np.asarray(raw[y0:y0 + 2 * half, x0:x0 + 2 * half, 0], dtype="float64") - off[y0:y0 + 2 * half, x0:x0 + 2 * half, 0]
        ta = float((on[:, :, 0].astype("float64") - off[:, :, 0]).sum())
        tb = float((raw[:, :, 0].astype("float64") - off[:, :, 0]).sum())
        row("smooth light: M57 frame's deep-sky electrons with the PSF against without", ta, tb, 0.01, "%")
        ref = sensor_psf_gate.reference_kernel(run, side["psf"], side["instrument"])
        if ref is None:
            rows.append({"check": "smooth light: M57 against the model convolved here", "pass": False, "note": "PsfTool is not built"})
        else:
            k, _meta = ref
            H = (side["psf"]["bands"][0]["core_box_px"] - 1) // 2
            c0 = k.shape[0] // 2
            ker = k[c0 - H:c0 + H + 1, c0 - H:c0 + H + 1].copy()
            ker /= ker.sum()
            pad = np.pad(b, H, mode="symmetric")
            model = np.zeros_like(b)
            n = b.shape[0]
            for j in range(-H, H + 1):
                for i in range(-H, H + 1):
                    model += ker[j + H, i + H] * pad[H - j:H - j + n, H - i:H - i + n]
            yy, xx = np.mgrid[0:n, 0:n]
            rr = np.hypot(xx + 0.5 - (me["x"] - x0), yy + 0.5 - (me["y"] - y0)) * scale
            inside = rr <= 1.3 * me["radius_arcsec"]
            worst = float(np.abs(a - model)[inside].max() / model.max() * 100.0)
            unconv = float(np.abs(a - b)[inside].max() / b.max() * 100.0)
            # the steepest part of the edge, per pixel, as a fraction of the peak
            ga, gb = np.hypot(*np.gradient(a)), np.hypot(*np.gradient(b))
            row("smooth light: M57 against the unconvolved raster convolved here with PsfTool's kernel (%d px), worst pixel" % (2 * H + 1),
                worst, 0.0, 0.5, "% of peak", rel=False,
                note="the PSF changes it by up to %.1f %% of the peak; steepest edge %.2f -> %.2f %% of the peak per px; peak %.4g -> %.4g e-" % (
                    unconv, 100.0 * gb[inside].max() / b.max(), 100.0 * ga[inside].max() / a.max(), b.max(), a.max()))
            if unconv < 1.0:
                rows[-1]["pass"] = False
                rows[-1]["note"] = "the PSF did not change the raster"
    except Exception as ex:  # noqa: BLE001
        rows.append({"check": "smooth light: M57", "pass": False, "note": repr(ex)})

    # ── PSF tiers: a static star is judged once for the exposure. When the provider's instances did not say what time
    #    they cover, every catalogue star of a tracked frame was a candidate for the wide kernel, the budget's
    #    threshold scale went to 16,384 and half a million were drawn as bare core stamps ──
    tiers = [r["sensor"]["psf"]["tiers"] for c, r, ok, _ in res
             if c.startswith("sensor expose") and ok and r.get("sensor", {}).get("tracking") == "equatorial"
             and "tiers" in r["sensor"].get("psf", {})]
    if tiers:
        worst = max(tiers, key=lambda t: t["threshold_scale"])
        row("PSF tiers: the budget's threshold scale, worst of %d tracked frames (%d demoted there)" % (len(tiers), worst["demoted"]),
            worst["threshold_scale"], 1.0, 7.0, "x", rel=False, note="%d wide, %d with far wings, %d far wings skipped" %
            (worst["wide"], worst["far"], worst["far_skipped"]))
    else:
        rows.append({"check": "PSF tiers: threshold scale", "pass": False, "note": "no tracked exposure with the pupil PSF"})

    # ── finite frames: the PSF wing flush drops (and logs) any non-finite halo value it meets, and every dump is free
    #    of NaN / inf. An M13 frame once carried 52 NaN far-remainder cells, intermittently ──
    wings = [r["sensor"]["psf"]["wing"] for c, r, ok, _ in res
             if c.startswith("sensor expose") and ok and "wing" in r.get("sensor", {}).get("psf", {})]
    nf = sum(int(w.get("nonfinite", 0)) for w in wings)
    row("PSF wing flush: non-finite values met over %d exposures (the app log names the first)" % len(wings),
        nf, 0, 0, "values", rel=False)
    bad_px, dumps = 0, 0
    for fn in sorted(os.listdir(os.path.join(run, "captures"))):
        if fn.endswith(".f32"):
            bad_px += int((~np.isfinite(np.fromfile(os.path.join(run, "captures", fn), dtype="<f4"))).sum())
            dumps += 1
    row("non-finite pixels over %d dumps" % dumps, bad_px, 0, 0, "px", rel=False)

    blend = before(lambda c: "file=m57_on" in c, "sensor stats")
    comp = before(lambda c: "file=m57_compute" in c, "sensor stats")
    if blend and comp:
        row("image add, compute path: M57 frame total against the blend path", comp["total_e"][0], blend["total_e"][0], 0.001, "%")
    else:
        rows.append({"check": "image add, compute path", "pass": False, "note": "no exposure"})

    # ── a moving field: the shifted layers put in what the static layer does ──
    try:
        at = [i for i, (c, r, ok, _) in enumerate(res) if c == MOVING_MARK][0]
        tail = res[at:]
        tot = [r["total_e"][0] for c, r, ok, _ in tail if c.startswith("sensor stats") and ok][:4]
        exps = [r["sensor"]["sky"]["exposure"] for c, r, ok, _ in tail if c.startswith("sensor expose") and ok][:4]
        row("moving field: M57 6 s under a fixed mount against equatorial (electrons the objects added)", tot[1] - tot[0], tot[3] - tot[2],
            0.1, "%", note="%d rasters over the fixed exposure, %d layers failed" % (exps[1].get("rasters", 0), exps[1].get("layers_failed", 0)))
    except Exception as ex:  # noqa: BLE001
        rows.append({"check": "moving field: shifted layers", "pass": False, "note": repr(ex)})

    # ── the fill where a cluster is drawn: the count table has the cluster's own stars taken out (the builder), so
    # the provider thins nothing: the same fill with and without the cluster, at the density of the tiles around it ──
    at = [i for i, (c, r, ok, _) in enumerate(res) if "file=m13_fill" in c]
    if at:
        two = [r["sensor"]["sky"] for c, r, ok, _ in res[:at[0]] if c.startswith("sensor expose") and ok][-2:]
        e_off, e_on = two[0]["exposure"], two[1]["exposure"]
        row("fill stars in M13's field: with the cluster drawn = without it", e_on.get("fill", 0), e_off.get("fill", 0), 0.0, "stars",
            rel=False, note="%d dropped by the provider (it thins nothing)" % e_on.get("fill_thinned", 0))
        try:
            import star_fill
            fill = star_fill.StarFill(os.path.join(REPO, "assets", "stars", "deep", "star_counts.bin"))
            c0 = hp.unit(250.4235, 36.4613)
            cen = hp.unit(*hp.pix2ang(fill.level, np.arange(fill.npix)))
            d = hp.sep_deg(cen, c0)
            ring = (d > 2.0) & (d < 4.5)
            b1 = int(round((two[1]["limit"]["g_cut"] - fill.mag0) / fill.dmag))
            b0 = int(round((12.0 - fill.mag0) / fill.dmag))
            tile_deg2 = 4.0 * math.pi * (180.0 / math.pi) ** 2 / fill.npix
            dens = float(fill.count[ring, b0:b1].sum()) / (int(ring.sum()) * tile_deg2)
            area = two[1]["limit"]["field_deg2"]
            row("fill stars in M13's field against the density of the tiles 2 to 4.5 deg around it", e_on.get("fill", 0), dens * area,
                25.0, "%", note="%.0f stars / deg^2 to G %.1f over %d tiles x %.3f deg^2 of field; Gaia's own count of M13's tile is 9x that" % (
                    dens, two[1]["limit"]["g_cut"], int(ring.sum()), area))
        except Exception as ex:  # noqa: BLE001
            rows.append({"check": "fill in M13's field against its surroundings", "pass": False, "note": repr(ex)})
    else:
        rows.append({"check": "fill in M13's field", "pass": False, "note": "no exposure"})

    # ── the viewfinder against the CPU dump, on the M57 frame ──
    try:
        from PIL import Image
        view = np.asarray(Image.open(os.path.join(run, "captures", "m57_view.png")).convert("RGB")).astype("float64")
        cpu = Image.open(os.path.join(run, "captures", "m57_cpu.png")).convert("RGB")
        vh, vw, _ = view.shape
        k = min(vw / cpu.width, vh / cpu.height)
        w, h = int(math.floor(cpu.width * k)), int(math.floor(cpu.height * k))
        x0, y0 = int(math.floor(0.5 * (vw - w))), int(math.floor(0.5 * (vh - h)))
        small = np.asarray(cpu.resize((w, h), Image.BOX)).astype("float64")
        crop = view[y0:y0 + h, x0:x0 + w]
        # the nebula's box in the view
        objs = before(lambda c: "file=m57_on" in c, "sensor sky objects")["objects"]
        me = [o for o in objs if "6720" in o["id"]][0]
        rpx = me["radius_arcsec"] / instrument("sct8")["scale"] * k
        bx, by = me["x"] * k, me["y"] * k
        sl = (slice(int(by - rpx), int(by + rpx) + 1), slice(int(bx - rpx), int(bx + rpx) + 1))
        dv, dc = crop[sl].mean(axis=2), small[sl].mean(axis=2)
        row("viewfinder: mean level over M57 (0-255), capture against the CPU dump", float(dv.mean()), float(dc.mean()), 3.0, "levels", rel=False,
            note="sky level outside it %.1f; RMS difference over the frame %.2f levels" % (float(np.median(small)), float(np.sqrt(((crop - small) ** 2).mean()))))
        row("viewfinder: M57 above the sky in the capture (levels)", float(dv.mean() - np.median(crop)), float(dc.mean() - np.median(small)), 3.0, "levels", rel=False)
    except Exception as ex:  # noqa: BLE001
        rows.append({"check": "viewfinder against the dump", "pass": False, "note": repr(ex)})
    return rows, bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--run", help="measure this run folder instead of launching")
    ap.add_argument("--out", default=os.path.join("harness_runs", "sensor_sky_gate"))
    ap.add_argument("--exe")
    ap.add_argument("--skytool", default=os.path.join(REPO, "build", "Release", "SkyTool.exe"))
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
        script = os.path.join(run, "sensor_sky_gate.satcmd")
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
            print("sensor_sky_gate: the run failed (run.py exit %d); measuring what it wrote" % rc)
    rows, bad = measure(run, args.skytool)
    ok = not bad
    print("%-86s %13s %13s %10s %8s" % ("check", "measured", "expected", "error", "limit"))
    for r in rows:
        ok = ok and r["pass"]
        if "measured" in r:
            u = r["unit"]
            print("%-86s %13.6g %13.6g %+9.4f%s %7g%s  %s%s" % (r["check"], r["measured"], r["expected"], r["error"],
                  u if u == "%" else " " + u, r["limit"], u if u == "%" else " " + u, "PASS" if r["pass"] else "FAIL",
                  ("  (" + r["note"] + ")") if "note" in r else ""))
        else:
            print("%-86s %s  (%s)" % (r["check"], "PASS" if r["pass"] else "FAIL", r.get("note", "")))
    for c, e in bad:
        print("command failed: %s -> %s" % (c, e))
    path = args.json or os.path.join(run, "sensor_sky_gate.json")
    with open(path, "w") as f:
        json.dump({"run": run, "pass": ok, "rows": rows}, f, indent=1)
    print("%s  (%s)" % ("GATE PASS" if ok else "GATE FAIL", path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
