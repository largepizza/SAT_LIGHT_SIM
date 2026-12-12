#!/usr/bin/env python
"""Checks the photo-mode sensor library (src/photo) from the outside, with astropy.

    python -m venv build/photo_venv
    build/photo_venv/Scripts/python -m pip install astropy numpy      (bin/ instead of Scripts/ off Windows)
    cmake --build build --config Release --target PhotoTool
    build/photo_venv/Scripts/python tools/photo/check_photo_tool.py [--exe <PhotoTool>] [--out <folder>]

It runs `PhotoTool selftest`, then `PhotoTool demo` twice (the two runs must be byte-identical), and opens the demo
files: FITS structure and values, header cards, the WCS against astropy's, the sensor noise statistics, the exact
full-well / ADU chain, the Bayer mosaic, the stacks and the truth sidecar. One PASS / FAIL line per check, with the
numbers; the exit code is the number of failures.
"""
import argparse
import hashlib
import json
import math
import subprocess
import sys
import warnings
from pathlib import Path

try:
    import numpy as np
    from astropy.io import fits
    from astropy.wcs import WCS, FITSFixedWarning
except ImportError as exc:  # pragma: no cover
    sys.exit(f"{exc}\nThis script needs astropy and numpy: see the venv lines at the top of the file.")

ROOT = Path(__file__).resolve().parents[2]
FAILS = []
COUNT = [0]


def check(ok, text):
    COUNT[0] += 1
    print(("  PASS  " if ok else "  FAIL  ") + text)
    if not ok:
        FAILS.append(text)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True)


def sep_arcsec(ra0, dec0, ra1, dec1):
    r = np.radians
    h = np.sin(r(dec1 - dec0) / 2) ** 2 + np.cos(r(dec0)) * np.cos(r(dec1)) * np.sin(r(ra1 - ra0) / 2) ** 2
    return np.degrees(2 * np.arcsin(np.sqrt(np.minimum(h, 1.0)))) * 3600.0


def check_structure(d, man):
    print("FITS structure and values (astropy.io.fits)")
    bad_size = [p.name for p in d.rglob("*.fits") if p.stat().st_size % 2880]
    n_files = len(list(d.rglob("*.fits")))
    check(not bad_size, f"{n_files} FITS files, every size a multiple of 2880 bytes {bad_size if bad_size else ''}")
    problems = []
    for p in sorted(d.rglob("*.fits")):
        with warnings.catch_warnings():
            warnings.simplefilter("error")
            try:
                with fits.open(p) as hdul:
                    hdul.verify("exception")
            except Exception as exc:  # noqa: BLE001
                problems.append(f"{p.name}: {exc}")
    check(not problems, f"astropy verify('exception') with warnings as errors: {len(problems)} files with problems "
          + "; ".join(problems[:3]))

    # Unsigned 16-bit pattern.
    m = man["pattern_u16"]
    w, h = m["width"], m["height"]
    with fits.open(d / m["file"]) as hdul:
        data = hdul[0].data
        hdr = hdul[0].header
    yy, xx = np.mgrid[0:h, 0:w]
    raster = ((xx * m["mul_x"] + yy * m["mul_y"]) & 0xFFFF).astype(np.uint16)
    c = m["corners_raster"]
    raster[0, 0], raster[0, w - 1], raster[h - 1, 0], raster[h - 1, w - 1] = (
        c["top_left"], c["top_right"], c["bottom_left"], c["bottom_right"])
    check(data.shape == (h, w) and data.dtype == np.uint16,
          f"pattern_u16: shape {data.shape} (rows, columns), dtype {data.dtype}; BITPIX {hdr['BITPIX']}, "
          f"BZERO {hdr.get('BZERO')}")
    check(np.array_equal(data, raster[::-1]),
          f"pattern_u16: all {w * h} pixels equal the pattern with rows bottom-up "
          f"({int(np.count_nonzero(data != raster[::-1]))} differ)")
    check(int(data[h - 1, 0]) == 0 and int(data[h - 1, w - 1]) == 65535 and int(data[0, 0]) == 32768
          and int(data[0, w - 1]) == 32767 and int(data[5, 7]) == int(raster[h - 6, 7]),
          f"pattern_u16 chosen pixels: raster top-left {data[h - 1, 0]}, top-right {data[h - 1, w - 1]}, "
          f"bottom-left {data[0, 0]}, bottom-right {data[0, w - 1]}; FITS (8, 6) = {data[5, 7]}")
    want = m["header"]
    got = {k: hdr[k] for k in want}
    types_ok = (isinstance(hdr["EXPTIME"], float) and isinstance(hdr["NFRAMES"], int) and hdr["TRACKING"] is True
                and hdr["FLIPPED"] is False and isinstance(hdr["OBJECT"], str) and isinstance(hdr["BIGNUM"], float))
    check(got == want and types_ok, f"pattern_u16 header values and types: {got}")
    check(hdr.comments["EXPTIME"] == "[s]" and len(hdr["COMMENT"]) == 2 and len(hdr["HISTORY"]) == 1
          and "".join(hdr["COMMENT"]).startswith("Raster rows are written bottom-up"),
          f"card comment '{hdr.comments['EXPTIME']}', {len(hdr['COMMENT'])} COMMENT cards, "
          f"{len(hdr['HISTORY'])} HISTORY card")

    m = man["pattern_i16"]
    data = fits.getdata(d / m["file"])
    raster = (xx * 100 - yy * 1000).astype(np.int16)
    check(data.dtype == np.dtype(">i2") and np.array_equal(data, raster[::-1]),
          f"pattern_i16: dtype {data.dtype}, min {data.min()}, max {data.max()}, all pixels equal")

    m = man["pattern_f32_rgb"]
    w, h = m["width"], m["height"]
    data = fits.getdata(d / m["file"])
    pp, yy, xx = np.mgrid[0:3, 0:h, 0:w]
    raster = (1000.0 * pp + 10.0 * yy + 0.25 * xx).astype(np.float32)
    for plane, x, y, value in m["specials_raster"]:
        raster[plane, y, x] = np.float32(value)
    check(data.shape == (3, h, w) and data.dtype == np.dtype(">f4"),
          f"pattern_f32_rgb: shape {data.shape} (planes, rows, columns), dtype {data.dtype}")
    check(np.array_equal(data, raster[:, ::-1, :]),
          f"pattern_f32_rgb: all {raster.size} values bit-equal; 2e-8 reads {data[0, h - 1, 0]:.9e}, "
          f"plane 1 (x 1, top row) {data[1, h - 1, 1]}, plane 2 bottom-right {data[2, 0, w - 1]:.3e}")


    m = man["rgb_u16"]
    data = fits.getdata(d / m["file"])
    means = [float(((data[k].astype(np.float64) - m["bias"]) * m["gain"]).mean()) for k in range(3)]
    check(data.shape == (3, m["height"], m["width"]) and data.dtype == np.uint16
          and all(abs(a - b) < 3.0 for a, b in zip(means, m["plane_means_e"])),
          f"sub_rgb_u16: shape {data.shape}, dtype {data.dtype}, plane means "
          f"{means[0]:.1f} / {means[1]:.1f} / {means[2]:.1f} e- (R / G / B = 1000 / 2000 / 3000)")


def check_wcs(d, man):
    print("WCS against astropy.wcs (tolerance 1e-3 px)")
    for case in man["wcs"]:
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", FITSFixedWarning)
            hdr = fits.getheader(d / case["file"])
            w = WCS(hdr)
        pts = np.array(case["points"])
        ra, dec, x, y = pts[:, 0], pts[:, 1], pts[:, 2], pts[:, 3]
        if case["sip"]:
            ax, ay = w.all_world2pix(ra, dec, 1, tolerance=1e-10, maxiter=100)
            bra, bdec = w.all_pix2world(x, y, 1)
        else:
            ax, ay = w.wcs_world2pix(ra, dec, 1)
            bra, bdec = w.wcs_pix2world(x, y, 1)
        fwd = float(np.max(np.hypot(ax - x, ay - y)))
        back = float(np.max(sep_arcsec(ra, dec, bra, bdec))) / case["arcsec_per_px"]
        ra_span = (ra.min(), ra.max())
        note = ""
        if abs(case["dec"]) > 89.9:
            note = "  [pole in the field]"
        elif ra_span[0] < 5 and ra_span[1] > 355:
            note = "  [spans RA 0]"
        check(fwd < 1e-3 and back < 1e-3 and len(pts) >= 60,
              f"{case['name']:<22} {case['arcsec_per_px']:5.2f}\"/px {case['width']}x{case['height']}: "
              f"{len(pts)} points, skyToPixel vs astropy max {fwd:.2e} px, pixelToSky vs astropy max {back:.2e} px"
              f"{note}")


def check_noise(d, man):
    print("Sensor noise (flat fields, numpy on the FITS data)")
    for m in man["noise"]:
        with fits.open(d / m["file"]) as hdul:
            adu = hdul[0].data.astype(np.float64)
            hdr = hdul[0].header
        e = (adu - m["bias"]) * m["gain"]
        n = e.size
        lam = m["signal_e"] + m["dark_e_per_s"] * m["exposure_s"]
        var = lam + m["read_e"] ** 2 + m["gain"] ** 2 / 12.0 + (1.0 / 12.0 if m["gaussian_branch"] else 0.0)
        se_mean = math.sqrt(var / n)
        se_var = math.sqrt((2.0 * var * var + lam) / n)
        mean, v = float(e.mean()), float(e.var(ddof=1))
        z_mean, z_var = (mean - lam) / se_mean, (v - var) / se_var
        check(n >= 1_000_000 and abs(z_mean) < 4 and abs(z_var) < 4 and hdr["GAIN"] == m["gain"],
              f"{m['file']}: N {n}, mean {mean:.5f} e- (model {lam:.5f}, {z_mean:+.2f} sigma), variance {v:.5f} "
              f"(model {var:.5f} = signal + dark x t + read^2 + rounding, {z_var:+.2f} sigma), "
              f"{'Gaussian branch' if m['gaussian_branch'] else 'exact Poisson'}")


def check_chain(d, man):
    print("Full-well clip, ADU conversion, Bayer (exact)")
    for m in man["ramps"]:
        data = fits.getdata(d / m["file"]).astype(np.int64)
        w, h = m["width"], m["height"]
        yy, xx = np.mgrid[0:h, 0:w]
        e = (np.float32(m["e_per_x"]) * xx.astype(np.float32)
             + np.float32(m["e_per_raster_y"]) * yy.astype(np.float32)).astype(np.float64)
        ceiling = (1 << m["bit_depth"]) - 1
        want = np.floor(m["bias"] + np.minimum(e, m["full_well_e"]) * (1.0 / m["gain"]) + 0.5)
        want = np.clip(want, 0, ceiling).astype(np.int64)[::-1]
        diff = int(np.count_nonzero(data != want))
        well_adu = int(min(math.floor(m["bias"] + m["full_well_e"] / m["gain"] + 0.5), ceiling))
        check(diff == 0 and int(data.max()) == well_adu,
              f"{m['file']}: gain {m['gain']} e-/ADU, {m['bit_depth']} bit: {diff} of {data.size} pixels differ from "
              f"clip(floor(bias + min(e, full well) / gain + 0.5)); max {data.max()} ADU (full well -> {well_adu}), "
              f"{int(np.count_nonzero(e >= m['full_well_e']))} px at the well")

    m = man["bayer"]
    with fits.open(d / m["file"]) as hdul:
        data = hdul[0].data.astype(np.int64)
        hdr = hdul[0].header
    w, h = m["width"], m["height"]
    yy, xx = np.mgrid[0:h, 0:w]
    plane = np.where((yy % 2 == 0) & (xx % 2 == 0), 0, np.where((yy % 2 == 1) & (xx % 2 == 1), 2, 1))
    raster = 1000 * (plane + 1) + xx + 10 * yy
    stored = raster[::-1]
    letters = "RGB"
    seen = "".join(letters[int((data[r, c] - c - 10 * (h - 1 - r)) // 1000 - 1)] for r, c in ((0, 0), (0, 1), (1, 0), (1, 1)))
    check(np.array_equal(data, stored) and hdr["BAYERPAT"] == seen == m["bayerpat"],
          f"bayer_noiseless: {int(np.count_nonzero(data != stored))} of {data.size} pixels differ from RGGB at the raster's "
          f"top-left; the stored 2x2 from FITS (1, 1) reads {seen}, BAYERPAT = '{hdr['BAYERPAT']}'")


def check_stack(d, man):
    print("Stack (numpy on the FITS data)")
    m = man["stack"]
    n = m["frames"]
    subs = []
    hdr = None
    for f in range(n):
        with fits.open(d / "subs" / f"sub_{f:02d}.fits") as hdul:
            subs.append((hdul[0].data.astype(np.float64) - m["bias"]) * m["gain"])
            hdr = hdul[0].header if f == 0 else hdr
            if f == 0:
                check(hdul[0].data.dtype == np.uint16 and hdul[0].data.shape == (m["height"], m["width"])
                      and hdr["CTYPE1"] == "RA---TAN" and hdr["DATE-OBS"].startswith("2040-12-08T")
                      and hdr["EXPTIME"] == 10.0,
                      f"subs: uint16 {hdul[0].data.shape}, CTYPE1 {hdr['CTYPE1']}, DATE-OBS {hdr['DATE-OBS']}, "
                      f"EXPTIME {hdr['EXPTIME']}, GAIN {hdr['GAIN']}")
    cube = np.stack(subs)
    get = lambda name: fits.getdata(d / name).astype(np.float64)  # noqa: E731
    bg, streaks = get("truth_background.fits"), get("truth_streaks.fits")
    mean, clip, rej = get("stack_mean.fits"), get("stack_sigclip.fits"), get("stack_sigclip_rejected.fits")
    live, live_rej = get("stack_live.fits"), get("stack_live_rejected.fits")
    check(fits.getdata(d / "stack_mean.fits").dtype == np.dtype(">f4"), "stacks are 32-bit float")

    d_mean = float(np.max(np.abs(cube.mean(axis=0) - mean)))
    check(d_mean < 2e-3, f"stack_mean.fits equals numpy's mean of the 20 calibrated subs, max difference {d_mean:.2e} e-")

    foot = streaks > 1.0
    quiet = (streaks < 1e-6) & (bg - bg.min() < 0.01)
    sigma_frame = float(np.std(subs[0][quiet] - bg[quiet]))
    sigma_stack = float(np.std(clip[quiet] - bg[quiet]))
    truth_flux = float(streaks.sum())
    peak_mean = float(np.max(np.abs(mean - bg)[foot]))
    peak_clip = float(np.max(np.abs(clip - bg)[foot]))
    peak_live = float(np.max(np.abs(live - bg)[foot]))
    mean_clip = float(np.mean((clip - bg)[foot]))
    check(abs(sigma_frame / m["sigma_frame_model"] - 1) < 0.01,
          f"background noise of one sub {sigma_frame:.3f} e- (sensor model {m['sigma_frame_model']:.3f}); "
          f"streak flux {truth_flux:.0f} e- on {int(foot.sum())} px")
    check(peak_mean > 3 * sigma_frame,
          f"plain mean keeps the streak: peak residual {peak_mean:.1f} e- = {peak_mean / sigma_frame:.2f} sigma_frame")
    check(peak_clip < 3 * sigma_frame and abs(mean_clip) < 3 * sigma_stack,
          f"sigma clip removes it: peak residual {peak_clip:.1f} e- = {peak_clip / sigma_frame:.2f} sigma_frame "
          f"({peak_clip / sigma_stack:.2f} sigma of the stack's own noise {sigma_stack:.3f} e-), mean residual on the "
          f"streak {mean_clip:+.3f} e-")
    ratio = float(rej[foot].sum()) / truth_flux
    check(abs(ratio - 1) < 0.05,
          f"rejected-light map: {rej[foot].sum():.0f} e- on the streak footprint = {ratio:.4f} of the streak flux "
          f"(whole image {rej.sum() / truth_flux:.4f}, off-streak mean {rej[~foot].mean():+.3f} e-/px)")
    identity = float(np.max(np.abs(cube.sum(axis=0) - n * clip - rej)))
    check(identity < 0.05, f"sum of subs = N x stack + rejected, worst pixel {identity:.4f} e-")
    live_ratio = float(live_rej[foot].sum()) / truth_flux
    check(peak_live < 3 * sigma_frame and abs(live_ratio - 1) < 0.05,
          f"live stack: peak residual {peak_live / sigma_frame:.2f} sigma_frame, rejected flux {live_ratio:.4f} of the streak")
    cpp = m["cpp"]
    check(abs(cpp["clip_peak_residual"] - peak_clip) < 0.01 and abs(cpp["clip_rejected_flux"] / truth_flux - ratio) < 1e-4
          and abs(cpp["truth_flux"] - truth_flux) < 1.0,
          f"PhotoTool's own numbers agree: peak {cpp['clip_peak_residual']:.2f} e-, rejected {cpp['clip_rejected_flux']:.0f} e-")

    # Not a gate: how a textbook clip (astropy, median / MAD) on the same subs compares.
    try:
        from astropy.stats import sigma_clip
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            ref = sigma_clip(cube, sigma=3, maxiters=3, cenfunc="median", stdfunc="mad_std", axis=0).mean(axis=0)
        ref = np.asarray(ref)
        print(f"  info  astropy sigma_clip(3 sigma, median / mad_std, 3 passes): rms difference from ours "
              f"{float(np.std(ref - clip)):.3f} e-, its peak streak residual {float(np.max(np.abs(ref - bg)[foot])):.1f} e-, "
              f"its noise {float(np.std(ref[quiet] - bg[quiet])):.3f} e- (ours {sigma_stack:.3f})")
    except Exception as exc:  # noqa: BLE001
        print(f"  info  astropy sigma_clip comparison skipped: {exc}")

    # Truth sidecar.
    truth = json.loads((d / "truth.json").read_text())
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", FITSFixedWarning)
        w = WCS(hdr)
    with_streaks = [f["index"] for f in truth["frames"] if f["streaks"]]
    worst_px, worst_rate, on_streak = 0.0, 0.0, True
    scale = 2.4
    for f in truth["frames"]:
        for s in f["streaks"]:
            x0, y0, x1, y1 = s["px"]
            ra0, dec0, ra1, dec1 = s["radec_deg"]
            a0, b0 = w.wcs_pix2world(x0, y0, 1)
            a1, b1 = w.wcs_pix2world(x1, y1, 1)
            worst_px = max(worst_px, float(sep_arcsec(ra0, dec0, a0, b0)) / scale, float(sep_arcsec(ra1, dec1, a1, b1)) / scale)
            rate = float(sep_arcsec(ra0, dec0, ra1, dec1)) / f["exposure_s"]
            worst_rate = max(worst_rate, abs(rate - s["rate_arcsec_s"]))
            # The midpoint of the listed endpoints must sit on the drawn streak (FITS px -> array index).
            xm, ym = 0.5 * (x0 + x1), 0.5 * (y0 + y1)
            # (0.4 of the maximum: the maximum is where the two streaks cross, twice one streak's peak.)
            on_streak = on_streak and bool(streaks[int(round(ym)) - 1, int(round(xm)) - 1] > 0.4 * streaks.max())
        for s in f["stars"]:
            a, b = w.wcs_pix2world(s["px"][0], s["px"][1], 1)
            worst_px = max(worst_px, float(sep_arcsec(s["radec_deg"][0], s["radec_deg"][1], a, b)) / scale)
    star0 = truth["frames"][0]["stars"][0]
    peak_at_star = float(bg[int(round(star0["px"][1])) - 1, int(round(star0["px"][0])) - 1])
    check(len(truth["frames"]) == n and with_streaks == m["streak_frames"] and worst_px < 1e-3 and worst_rate < 1e-3
          and on_streak and peak_at_star > 0.8 * bg.max(),
          f"truth.json: {len(truth['frames'])} frames, streaks in frames {with_streaks}, RA/Dec vs astropy WCS of the sub "
          f"max {worst_px:.2e} px, rate consistent to {worst_rate:.1e} arcsec/s, streak midpoints lie on the drawn streaks, "
          f"star 1 sits on the brightest pixel ({peak_at_star:.0f} e-); ids "
          f"{[s['id'] + '/' + s['constellation'] for f in truth['frames'] for s in f['streaks']]}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    exe_name = "PhotoTool.exe" if sys.platform == "win32" else "PhotoTool"
    ap.add_argument("--exe", type=Path, default=ROOT / "build" / "Release" / exe_name)
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "photo_check")
    args = ap.parse_args()
    if not args.exe.exists():
        sys.exit(f"{args.exe} not found: cmake --build build --config Release --target PhotoTool")

    print("PhotoTool selftest")
    r = run([args.exe, "selftest"])
    tail = r.stdout.strip().splitlines()[-1] if r.stdout.strip() else "(no output)"
    for line in r.stdout.splitlines():
        if "FAIL" in line:
            print("  " + line.strip())
    check(r.returncode == 0, f"selftest exit code {r.returncode}: {tail}")

    print("Demo, twice (same inputs, same seed)")
    a, b = args.out / "a", args.out / "b"
    for folder in (a, b):
        r = run([args.exe, "demo", folder])
        if r.returncode != 0:
            check(False, f"demo into {folder.name} failed: {r.stdout} {r.stderr}")
            return len(FAILS)
    files = sorted(p.relative_to(a) for p in a.rglob("*") if p.is_file())
    differ = [str(p) for p in files if not (b / p).exists() or sha(a / p) != sha(b / p)]
    total = sum((a / p).stat().st_size for p in files)
    check(not differ and len(files) > 30, f"{len(files)} files, {total / 1e6:.1f} MB: the two runs are byte-identical "
          f"(SHA-256){' EXCEPT ' + ', '.join(differ[:5]) if differ else ''}")

    man = json.loads((a / "manifest.json").read_text())
    check_structure(a, man)
    check_wcs(a, man)
    check_noise(a, man)
    check_chain(a, man)
    check_stack(a, man)
    print(f"{COUNT[0]} checks, {len(FAILS)} failed")
    return len(FAILS)


if __name__ == "__main__":
    sys.exit(main())
