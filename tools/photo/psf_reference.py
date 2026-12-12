#!/usr/bin/env python3
"""numpy reference for the pupil PSF (src/photo/PupilPsf.cpp), and its comparison against PsfTool.

    python tools/photo/psf_reference.py                 # all checks; exit 1 if any fails
    python tools/photo/psf_reference.py --tool <PsfTool.exe> --out <dir>

Independent of the C++ in how it gets each number:
  - the pupil is a binary mask supersampled 4x4 per grid sample (the C++ uses analytic edge coverage);
  - the FFT, the Moffat convolution and the pixel sums are numpy's;
  - the annular-aperture check uses the closed form with Bessel functions (scipy.special.j1), not an FFT.
It shares only the grid plan (how many samples per pixel), which is restated in grid_plan().

Checks:
  1. Obstructed aperture (0.33): the C++ PSF against [2 J1(v)/v - e^2 2 J1(e v)/(e v)]^2 / (1 - e^2)^2,
     within 1% of the peak out to the third bright ring.
  2. C++ kernels against the numpy kernels: RMS difference under 1e-3 of the peak.
  3. Moffat (x) Airy FWHM from numpy next to the C++ value and the quadrature estimate.
"""
import argparse
import json
import math
import os
import subprocess
import sys

import numpy as np

ARCSEC = 206264.806247096
NOLL = ("defocus", "astig5", "astig6", "coma7", "coma8", "tref9", "tref10", "sph")


def odd_ceil(x):
    k = max(1, int(math.ceil(x - 1e-9)))
    return k if k % 2 else k + 1


def grid_plan(aperture_mm, lam_min_nm, plate, seeing, n=1024, oversample=1):
    """(S, M, d_fine): seeing-grid samples per pixel, fine samples per seeing sample, fine scale in arcsec."""
    t_diff = 0.5 * lam_min_nm * 1e-6 / aperture_mm * ARCSEC
    target = max(t_diff, seeing / 6.0) if seeing > 0 else t_diff
    s = oversample * max(1, min(odd_ceil(plate / (target * oversample)), ((n // 16) // oversample) | 1))
    d_det = plate / s
    m = odd_ceil(d_det / t_diff)
    return s, m, d_det / m


def pupil_open(o, x, y):
    """Binary pupil: True where light passes. x, y in mm."""
    big_r = 0.5 * o["aperture"]
    r = np.hypot(x, y)
    ok = (r < big_r) & (r >= o.get("obstruction", 0.0) * big_r)
    n_v, w_v = int(o.get("vanes", 0)), o.get("vanewidth", 0.0)
    for k in range(n_v if w_v > 0 else 0):
        a = math.radians(o.get("vanerot", 0.0)) + 2 * math.pi * k / n_v
        along = x * math.cos(a) + y * math.sin(a)
        perp = -x * math.sin(a) + y * math.cos(a)
        ok &= ~((np.abs(perp) < 0.5 * w_v) & (along > 0))
    for normal_deg, offset, width in o.get("struts", []):
        a = math.radians(normal_deg)
        ok &= np.abs(x * math.cos(a) + y * math.sin(a) - offset) >= 0.5 * width
    if o.get("mask") == "bahtinov":
        a = math.radians(o.get("maskrot", 0.0))
        mx = x * math.cos(a) + y * math.sin(a)
        my = -x * math.sin(a) + y * math.cos(a)
        t = math.radians(o.get("bangle", 20.0))
        s = np.where(mx < 0, my, np.where(my >= 0, -mx * math.sin(t) + my * math.cos(t), mx * math.sin(t) + my * math.cos(t)))
        p = o["period"]
        ok &= np.mod((s + 0.25 * p) / p, 1.0) < 0.5
    return ok


def wavefront_waves(o, x, y):
    big_r = 0.5 * o["aperture"]
    rho2 = (x * x + y * y) / (big_r * big_r)
    rho = np.sqrt(rho2)
    t = np.arctan2(y, x)
    c = [o.get(k, 0.0) for k in NOLL]
    w = c[0] * math.sqrt(3) * (2 * rho2 - 1)
    w = w + c[1] * math.sqrt(6) * rho2 * np.sin(2 * t) + c[2] * math.sqrt(6) * rho2 * np.cos(2 * t)
    coma = math.sqrt(8) * (3 * rho2 * rho - 2 * rho)
    w = w + c[3] * coma * np.sin(t) + c[4] * coma * np.cos(t)
    w = w + c[5] * math.sqrt(8) * rho2 * rho * np.sin(3 * t) + c[6] * math.sqrt(8) * rho2 * rho * np.cos(3 * t)
    return w + c[7] * math.sqrt(5) * (6 * rho2 * rho2 - 6 * rho2 + 1)


def diffraction_grid(o, wavelengths, weights, d_fine, n, ss=4):
    """Diffraction PSF on an n x n grid of scale d_fine arcsec, as fractions of the energy through the pupil."""
    c = n // 2
    out = np.zeros((n, n))
    wsum = float(sum(weights))
    aberrated = any(o.get(k, 0.0) != 0.0 for k in NOLL)
    for lam, wt in zip(wavelengths, weights):
        dx = lam * 1e-6 / (n * d_fine / ARCSEC)  # mm per pupil sample
        hw = min(c - 1, int(math.ceil(0.5 * o["aperture"] / dx)) + 2)
        idx = np.arange(c - hw, c + hw + 1)
        xc, yc = np.meshgrid((idx - c) * dx, (idx - c) * dx)
        cov = np.zeros_like(xc)
        for a in range(ss):
            for b in range(ss):
                cov += pupil_open(o, xc + ((a + 0.5) / ss - 0.5) * dx, yc + ((b + 0.5) / ss - 0.5) * dx)
        cov /= ss * ss
        field = cov.astype(complex)
        if aberrated:
            field = cov * np.exp(2j * math.pi * o.get("zref", 550.0) / lam * wavefront_waves(o, xc, yc))
        buf = np.zeros((n, n), dtype=complex)
        buf[c - hw:c + hw + 1, c - hw:c + hw + 1] = field
        inten = np.fft.fftshift(np.abs(np.fft.fft2(buf)) ** 2) / (n * n * cov.sum())
        out += inten * wt / wsum
    # The supersampled mask is the true pupil box-filtered over one sample: undo the sinc^2 it puts on the image.
    k = np.arange(n) - c
    g = 1.0 / np.sinc(k / n) ** 2
    return out * g[None, :] * g[:, None]


def moffat_kernel(n, fwhm_samples, beta):
    """Sample-integrated Moffat on an n x n grid, wrapped around index 0, sum 1."""
    alpha = fwhm_samples / (2.0 * math.sqrt(2.0 ** (1.0 / beta) - 1.0))
    k = np.fft.fftfreq(n, 1.0 / n)
    dx, dy = np.meshgrid(k, k)
    m = (1.0 + (dx * dx + dy * dy) / alpha ** 2) ** (-beta)
    ns = 1 if fwhm_samples >= 6 else min(33, int(math.ceil(8.0 / fwhm_samples)) | 1)
    if ns > 1:
        near = (dx * dx + dy * dy) <= max(4.0, 4.0 * fwhm_samples) ** 2
        acc = np.zeros(int(near.sum()))
        for a in range(ns):
            for b in range(ns):
                xx = dx[near] + (a + 0.5) / ns - 0.5
                yy = dy[near] + (b + 0.5) / ns - 0.5
                acc += (1.0 + (xx * xx + yy * yy) / alpha ** 2) ** (-beta)
        m[near] = acc / (ns * ns)
    return m / m.sum()


def reference_psf(o, n=1024, ss=4):
    """The seeing-convolved grid and its plan: (det, d_det, S, M)."""
    if "band" in o:
        lo, hi, cnt = o["band"]
        lams = [lo + (hi - lo) * (i + 0.5) / cnt for i in range(cnt)]
    else:
        lams = [o.get("lambda", 550.0)]
    seeing = o.get("seeing", 0.0)
    s, m, d_fine = grid_plan(o["aperture"], min(lams), o["scale"], seeing, n, int(o.get("oversample", 1)))
    fine = diffraction_grid(o, lams, [1.0] * len(lams), d_fine, n, ss)
    c = n // 2
    if m == 1:
        det = fine
    else:  # bin m x m; outside the fine field the reference leaves zero (the C++ fills from its wing model)
        hm = (m - 1) // 2
        j = (n // 2 - 1 - hm) // m
        blk = fine[c - j * m - hm:c + j * m + hm + 1, c - j * m - hm:c + j * m + hm + 1]
        det = np.zeros((n, n))
        det[c - j:c + j + 1, c - j:c + j + 1] = blk.reshape(2 * j + 1, m, 2 * j + 1, m).sum(axis=(1, 3))
    d_det = d_fine * m
    if seeing / d_det > 0.05:
        mk = moffat_kernel(n, seeing / d_det, o.get("beta", 4.765))
        det = np.maximum(np.real(np.fft.ifft2(np.fft.fft2(det) * np.fft.fft2(mk))), 0.0)
    return det, d_det, s, m


def reference_kernel(o, size, n=1024, ss=4):
    """The size x size pixel kernel, sum 1, plus the fraction of the energy it holds and the FWHM in arcsec."""
    det, d_det, s, _ = reference_psf(o, n, ss)
    c = n // 2
    os_ = int(o.get("oversample", 1))
    if os_ == 1:
        h = (size * s - 1) // 2
        pix = det[c - h:c + h + 1, c - h:c + h + 1].reshape(size, s, size, s).sum(axis=(1, 3))
        return pix / pix.sum(), float(pix.sum()), fwhm_radial(det, c) * d_det
    # Oversampled: a whole-pixel box sum every s / os samples, from an integral image; normalised by the centred phase.
    hs, step, hk = (s - 1) // 2, s // os_, (size // 2) * os_
    integral = np.zeros((n + 1, n + 1))
    integral[1:, 1:] = det.cumsum(axis=0).cumsum(axis=1)
    pos = c + np.arange(-hk, hk + 1) * step
    lo, hi = pos - hs, pos + hs + 1
    pix = integral[np.ix_(hi, hi)] - integral[np.ix_(lo, hi)] - integral[np.ix_(hi, lo)] + integral[np.ix_(lo, lo)]
    energy = float(pix[::os_, ::os_].sum())
    return pix / energy, energy, fwhm_radial(det, c) * d_det


def fwhm_radial(img, c):
    """FWHM in samples from the four axis cuts, ln(v) linear in r^2 across the half maximum."""
    peak = img[c, c]
    out = []
    for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        prev = peak
        for k in range(1, c):
            v = img[c + dy * k, c + dx * k]
            if v < 0.5 * peak:
                f = (math.log(prev) - math.log(0.5 * peak)) / (math.log(prev) - math.log(max(v, 1e-300)))
                out.append(math.sqrt((k - 1) ** 2 + (k * k - (k - 1) ** 2) * f))
                break
            prev = v
    return 2.0 * float(np.mean(out))


def annular_analytic(v, eps):
    """Normalised intensity of an annular aperture (obstruction eps) at v = pi D theta / lambda."""
    from scipy.special import j1
    v = np.where(v == 0, 1e-12, v)
    amp = 2 * j1(v) / v - (eps * eps * 2 * j1(eps * v) / (eps * v) if eps > 0 else 0.0)
    return (amp / (1 - eps * eps)) ** 2


# ---- the C++ side ----

def run_tool(tool, out_prefix, o, size, extra=()):
    args = [tool, "render", "out=" + out_prefix, "kernel=core", "core=%d" % size, "wide=0"]
    for k, v in o.items():
        if k == "struts":
            args += ["strut=%g:%g:%g" % tuple(s) for s in v]
        elif k == "band":
            args.append("band=%g:%g:%d" % tuple(v))
        else:
            args.append("%s=%s" % (k, v if isinstance(v, str) else repr(float(v)) if isinstance(v, float) else v))
    args += list(extra)
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
    with open(out_prefix + ".json") as f:
        meta = json.load(f)
    data = np.fromfile(out_prefix + ".f32", dtype="<f4").astype(float)
    return data.reshape(meta["size"], meta["size"]), meta


FAILS = []


def report(name, ok, text):
    print("[%s] %-30s %s" % ("PASS" if ok else "FAIL", name, text))
    if not ok:
        FAILS.append(name)


def check_annular(tool, out_dir):
    from scipy.optimize import brentq
    eps, aperture, lam, q, size = 0.33, 200.0, 550.0, 8, 129
    lam_over_d = lam * 1e-6 / aperture * ARCSEC
    o = {"aperture": aperture, "obstruction": eps, "lambda": lam, "scale": lam_over_d / q}
    cpp, meta = run_tool(tool, os.path.join(out_dir, "ref_annular"), o, size, ["grid=2048"])
    c = size // 2
    yy, xx = np.mgrid[0:size, 0:size]
    r = np.hypot(xx - c, yy - c) / q  # lambda / D
    exact = annular_analytic(math.pi * r, eps)
    # The third bright ring ends at the fourth zero of the amplitude.
    from scipy.special import j1
    amp = lambda v: 2 * j1(v) / v - eps * eps * 2 * j1(eps * v) / (eps * v)
    vs = np.linspace(0.5, 30, 3000)
    zeros = [brentq(amp, a, b) for a, b in zip(vs[:-1], vs[1:]) if amp(a) * amp(b) < 0][:4]
    r_end = zeros[3] / math.pi
    sel = r <= r_end
    err_cpp = np.abs(cpp / cpp[c, c] - exact)[sel].max()
    report("annular 0.33 vs Bessel (C++)", err_cpp < 0.01,
           "max |diff| %.5f of peak over r <= %.2f lambda/D (nulls at %s lambda/D), %d pixels"
           % (err_cpp, r_end, ", ".join("%.3f" % (z / math.pi) for z in zeros), int(sel.sum())))
    ref, _, _ = reference_kernel(o, size, 2048)
    err_ref = np.abs(ref / ref[c, c] - exact)[sel].max()
    report("annular 0.33 vs Bessel (numpy)", err_ref < 0.01, "max |diff| %.5f of peak" % err_ref)
    # The peak itself, in absolute units: (pi / 4) (1 - eps^2) (D / lambda)^2 per steradian, times the sample.
    peak_exact = math.pi / 4 * (1 - eps * eps) / (q * q)
    peak_cpp = cpp[c, c] * meta["coreFraction"]
    report("annular peak, absolute", abs(peak_cpp / peak_exact - 1) < 0.005,
           "C++ %.6e vs analytic %.6e energy per sample (err %+.3f%%)" % (peak_cpp, peak_exact, (peak_cpp / peak_exact - 1) * 100))


CASES = [
    ("sct mono", {"aperture": 203.0, "obstruction": 0.31, "lambda": 550.0, "scale": 0.382}, 15),
    ("sct band + seeing 2", {"aperture": 203.0, "obstruction": 0.31, "band": (450.0, 650.0, 5), "scale": 0.382, "seeing": 2.0}, 21),
    ("newt 4 vanes aberrated", {"aperture": 200.0, "obstruction": 0.25, "vanes": 4, "vanewidth": 2.0, "vanerot": 15.0,
                                "band": (500.0, 600.0, 3), "scale": 0.25, "coma8": 0.08, "astig5": 0.05, "sph": 0.04, "defocus": 0.1}, 31),
    ("newt 3 vanes seeing 1.5", {"aperture": 200.0, "obstruction": 0.25, "vanes": 3, "vanewidth": 2.0, "vanerot": 10.0,
                                 "lambda": 550.0, "scale": 0.3, "seeing": 1.5}, 25),
    ("bahtinov defocused", {"aperture": 203.0, "obstruction": 0.31, "mask": "bahtinov", "period": 8.0, "bangle": 20.0,
                            "lambda": 550.0, "scale": 0.382, "defocus": 0.4}, 61),
    ("offset struts (rubin-like)", {"aperture": 8360.0, "obstruction": 0.612, "struts": [(45.0, 400.0, 50.0), (45.0, -400.0, 50.0),
                                    (135.0, 400.0, 50.0), (135.0, -400.0, 50.0)], "lambda": 620.0, "scale": 0.2, "seeing": 0.7}, 25),
    ("landscape 88 arcsec/px", {"aperture": 7.78, "band": (450.0, 650.0, 5), "scale": 88.0, "seeing": 3.0}, 9),
    ("landscape, 5x oversampled", {"aperture": 7.78, "band": (450.0, 650.0, 5), "scale": 88.0, "seeing": 3.0, "oversample": 5}, 9),
    ("newt 4 vanes, 3x oversampled", {"aperture": 200.0, "obstruction": 0.25, "vanes": 4, "vanewidth": 2.0, "vanerot": 15.0,
                                      "lambda": 550.0, "scale": 0.4, "seeing": 1.0, "coma8": 0.1, "oversample": 3}, 15),
]


def check_kernels(tool, out_dir):
    for name, o, size in CASES:
        cpp, meta = run_tool(tool, os.path.join(out_dir, "ref_case"), o, size)
        # A grating has ~40x the edge length of a plain aperture: 4x4 supersampling is not converged for it.
        ref, energy, fwhm = reference_kernel(o, size, 1024, 12 if o.get("mask") else 4)
        peak = ref.max()
        rms = math.sqrt(np.mean((cpp - ref) ** 2)) / peak
        worst = np.abs(cpp - ref).max() / peak
        report("C++ vs numpy: " + name, rms < 1e-3,
               "RMS %.2e, max %.2e of peak (%dx%d); energy in kernel %.5f vs %.5f; FWHM %.4f\" vs %.4f\""
               % (rms, worst, size, size, meta["coreFraction"], energy, meta["fwhmArcsec"], fwhm))


def check_seeing(tool, out_dir):
    for name, aperture, eps, scale, seeing in (("1 m, e=0.40, seeing 2\"", 1000.0, 0.40, 0.39, 2.0),
                                               ("203 mm clear, seeing 3\"", 203.0, 0.0, 0.382, 3.0),
                                               ("203 mm, e=0.31, seeing 3\"", 203.0, 0.31, 0.382, 3.0)):
        o = {"aperture": aperture, "obstruction": eps, "lambda": 550.0, "scale": scale}
        _, _, d = reference_kernel(o, 9)
        o["seeing"] = seeing
        _, meta = run_tool(tool, os.path.join(out_dir, "ref_case"), o, 9)
        _, _, f = reference_kernel(o, 9)
        quad = math.hypot(seeing, d)
        report("seeing FWHM: " + name, abs(meta["fwhmArcsec"] / f - 1) < 0.01,
               "C++ %.4f\", numpy %.4f\" (diff %+.2f%%); quadrature %.4f\" (numpy is %+.2f%% over it)"
               % (meta["fwhmArcsec"], f, (meta["fwhmArcsec"] / f - 1) * 100, quad, (f / quad - 1) * 100))


def main():
    root = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tool", default=os.path.join(root, "build", "Release", "PsfTool.exe"))
    ap.add_argument("--out", default=os.path.join(root, "build", "psf_evidence", "reference"))
    a = ap.parse_args()
    if not os.path.exists(a.tool):
        sys.exit("PsfTool not found at %s: cmake --build build --config Release --target PsfTool" % a.tool)
    os.makedirs(a.out, exist_ok=True)
    check_annular(a.tool, a.out)
    check_kernels(a.tool, a.out)
    check_seeing(a.tool, a.out)
    print("REFERENCE %s (%d failed)" % ("FAILED" if FAILS else "OK", len(FAILS)))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
