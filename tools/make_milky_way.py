"""Bake the Milky Way panorama's denoised glow (sky binding 13's alpha, sat_sky.frag "Milky Way skybox").

Source: assets/textures/8k_stars_milky_way.jpg ("The Milky Way panorama", eso0932a, ESO/S. Brunier, starless), a
4096 x 2048 8-bit sRGB JPEG in galactic longitude / latitude (u = 0.5 + l / 360, v = 0.5 + b / 180, row 0 = b -90).

Output: assets/textures/milky_way_glow.r16f — one channel, which the app puts in the alpha of an RGBA16F texture whose
RGB is the JPEG itself decoded to linear at load (what the old R8G8B8A8_SRGB sampler returned, so the default view is
unchanged; SatelliteSim::createMilkyWayBaked):
  A    a DENOISED linear luminance: a 3 x 3 median of log luminance where the source is noise-dominated, then a
       1.3-texel Gaussian whose share follows the texel's own 8-bit quantisation step. In the faint sky an sRGB step
       of 2 -> 3 is +50% of the light, and the JPEG's 8 x 8 blocks sit on top of it: magnified at a narrow field of
       view, or lifted by the space gain, that was the "grain" and blocking. The bright band keeps its dust detail.
       A bilateral filter was tried first and posterised (flat patches with hard steps). Totals kept per 64 x 64.
  The shader reads A as the smooth glow when zoomed in and derives sub-texel dust structure from it (sat_sky.frag
  mwZoomDetail); RGB stays the colour.

File: char[4] "SLMA" | uint32 width | uint32 height | uint32 mips | then the levels, each height x width float16
(little-endian), level 0 first; mips are 2 x 2 box means (the app box-filters the JPEG's linear RGB the same way).

    python tools/make_milky_way.py [--preview out.png]

--gaia-level writes assets/textures/milky_way_gaia.bin instead (and leaves the glow file alone): the band's LEVEL from
Gaia, a multiplier per 2 x 2 degrees that createMilkyWayBaked applies to the texture's RGB and A at load (bilinear).
The panorama is a stretched photograph: against Gaia's starlight its galactic centre stands 2 to 5 x too far over
the rest of the band (Cygnus, Carina, the anticentre). The map puts the band's large-scale level where photo mode's
Milky Way has it, on the eye's own anchor, and keeps the photograph's structure below ~5 degrees:
  S    Gaia's starlight per HEALPix tile, V, in S10: assets/stars/deep/star_counts.bin (G 8 to 21, each half-magnitude
       bin at its mean colour) + the tail past G 21 + 0.20 of it as diffuse galactic light, as
       SatelliteSimPhotoStarlight.cpp builds photo mode's (without the poles' constant and the instrument's limit);
  T    its level on screen through the eye's anchor, linear as the natural sky's veil is: 0.05 x S / S(21.0
       mag/arcsec^2) (sat_sky.frag kMwRefLum, kMwRefMag; 21.0 = 515 S10);
  P    the glow file's level 0;
  k    1 + (T* / P* - 1) x smoothstep(0.006, 0.012, T*) x (1 - smoothstep(20, 30, |b| deg)), clamped to 0.5 .. 5:
       * = a Gaussian of 3 degrees on the sphere. The mask is the band as Gaia has it: where the starlight is over
       0.3 to 0.6 of the natural sky's 22.0 mag/arcsec^2 (the eye's veil, 0.0199 on the same anchor) and within
       ~25 degrees of the plane. The sky away from the band stays as it is (the veil is that sky), and so do the
       Magellanic Clouds (b -33, -44: compact in the photograph, their peaks would pass the galactic centre's).
File: char[4] "SLMG" | uint32 columns | uint32 rows | rows x columns float32, in the panorama's own (u, v): row 0 =
b -90, column 0 = u 0, cell centres at (i + 0.5) / n.

    python tools/make_milky_way.py --gaia-level [--preview out.png]
"""
import argparse
import os
import struct

import numpy as np
from PIL import Image

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
SRC = os.path.join(REPO, "assets", "textures", "8k_stars_milky_way.jpg")
OUT = os.path.join(REPO, "assets", "textures", "milky_way_glow.r16f")
GAIA = os.path.join(REPO, "assets", "textures", "milky_way_gaia.bin")
COUNTS = os.path.join(REPO, "assets", "stars", "deep", "star_counts.bin")


def srgb_to_lin(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def box_down(a):
    return 0.25 * (a[0::2, 0::2] + a[1::2, 0::2] + a[0::2, 1::2] + a[1::2, 1::2])


def gaia_level(preview):
    """The band's level from Gaia's counts -> assets/textures/milky_way_gaia.bin (the module docstring)."""
    import sys
    from scipy.ndimage import gaussian_filter, gaussian_filter1d
    sys.path.insert(0, os.path.join(REPO, "tools", "photo"))
    from star_fill import StarFill
    from star_tiles import gaia_to_johnson
    import healpix as hp
    CELL, SIG, DGL, REF_LUM, REF_MAG = 2.0, 3.0, 0.20, 0.05, 21.0
    f = StarFill(COUNTS)
    # V light per tile x bin, in 10th-magnitude stars, each bin at its middle and its mean colour
    g = f.mag0 + f.dmag * (np.arange(f.bins) + 0.5)
    v, _, _ = gaia_to_johnson(g[None, :] + 0 * f.col_mean, f.col_mean)
    L = f.count * 10.0 ** (-0.4 * (v - 10.0))
    # the tail past the table (SatelliteSimPhotoStarlight.cpp: a geometric series from the G 18 bin at the counts' own
    # ratio, at most 0.8 a half magnitude, less what the table holds past G 18.5)
    bt = int(round((18.0 - f.mag0) / f.dmag))
    lR, lP, past = L[:, bt], L[:, bt - 2], L[:, bt + 1:].sum(1)
    rho = np.clip(np.sqrt(np.where(lP > 0, lR / np.maximum(lP, 1e-30), 0.0)), 0.0, 0.8)
    tail = np.where((lR > 0) & (lP > 0), np.maximum(0.0, lR * rho / (1.0 - rho) - past), 0.0)
    s10 = (1.0 + DGL) * (L.sum(1) + tail) / (41252.96124941928 / f.npix)
    ra, dec = hp.pix2ang(f.level, np.arange(f.npix))
    R = np.array([[-0.0548755604, -0.8734370902, -0.4838350155], [0.4941094279, -0.4448296300, 0.7469822445],
                  [-0.8676661490, -0.1980763734, 0.4559837762]])   # J2000 equatorial -> galactic
    gv = hp.unit(ra, dec).reshape(-1, 3) @ R.T
    gb = np.degrees(np.arcsin(np.clip(gv[:, 2], -1, 1)))
    lon = -np.degrees(np.arctan2(gv[:, 1], gv[:, 0]))               # the panorama's longitude is -l
    nl, nb = int(round(360 / CELL)), int(round(180 / CELL))
    gi = np.minimum((((lon + 180.0) % 360.0) / CELL).astype(int), nl - 1)
    gj = np.minimum(((gb + 90.0) / CELL).astype(int), nb - 1)
    G = np.zeros((nb, nl)); C = np.zeros((nb, nl))
    np.add.at(G, (gj, gi), s10); np.add.at(C, (gj, gi), 1.0)
    with open(OUT, "rb") as fh:
        assert fh.read(4) == b"SLMA"
        W, H, _ = struct.unpack("<III", fh.read(12))
        glow = np.frombuffer(fh.read(W * H * 2), "<f2").astype(np.float64).reshape(H, W)
    P = glow.reshape(nb, H // nb, nl, W // nl).mean(axis=(1, 3)) if H % nb == 0 and W % nl == 0 else None
    if P is None:
        ix = np.minimum(((np.arange(W) + 0.5) / W * nl).astype(int), nl - 1)
        iy = np.minimum(((np.arange(H) + 0.5) / H * nb).astype(int), nb - 1)
        P = np.zeros((nb, nl)); N = np.zeros((nb, nl))
        np.add.at(P, (iy[:, None], ix[None, :]), glow); np.add.at(N, (iy[:, None], ix[None, :]), 1.0)
        P /= N
    bc = np.radians((np.arange(nb) + 0.5) * CELL - 90.0)

    def smooth(num, den):
        # A Gaussian of SIG degrees on the sphere: along a row SIG / cos b (wrapped), then across the rows; cells
        # with no tile centre (the rows by the poles) carry no weight.
        num = np.array(num, float); den = np.array(den, float)
        for j in range(nb):
            sl = min(SIG / CELL / max(np.cos(bc[j]), 1e-3), float(nl))
            num[j] = gaussian_filter1d(num[j], sl, mode="wrap"); den[j] = gaussian_filter1d(den[j], sl, mode="wrap")
        num = gaussian_filter(num, [SIG / CELL, 0], mode="nearest"); den = gaussian_filter(den, [SIG / CELL, 0], mode="nearest")
        return num / np.maximum(den, 1e-9)

    T = REF_LUM * smooth(G, C) / 10.0 ** (-0.4 * (REF_MAG - 27.78))
    Ps = smooth(P, np.ones_like(P))
    def sstep(e0, e1, x):
        t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
        return t * t * (3.0 - 2.0 * t)

    mask = sstep(0.006, 0.012, T) * (1.0 - sstep(20.0, 30.0, np.abs(np.degrees(bc))))[:, None]
    k = np.clip(1.0 + (T / np.maximum(Ps, 1e-7) - 1.0) * mask, 0.5, 5.0).astype(np.float32)
    with open(GAIA, "wb") as fh:
        fh.write(b"SLMG" + struct.pack("<II", nl, nb))
        fh.write(k.astype("<f4").tobytes())
    print("Gaia: all-sky mean %.1f S10(V), |b| > 80: %.1f, |b| < 2: %.1f" % (s10.mean(), s10[np.abs(gb) > 80].mean(), s10[np.abs(gb) < 2].mean()))
    print("level map %d x %d: k %.2f .. %.2f, over 10 %% off 1 on %.1f %% of the cells" % (nl, nb, k.min(), k.max(), 100 * (np.abs(k - 1) > 0.1).mean()))
    lc = (-((np.arange(nl) + 0.5) * CELL - 180.0)) % 360.0
    for name, l, b in (("galactic centre", 0, 0), ("Sagittarius cloud", 2, -3), ("Scutum", 27, -2), ("Cygnus", 73, 1), ("Cassiopeia", 120, 0),
                       ("anticentre", 180, 0), ("Vela", 265, 0), ("Carina", 287, 0), ("Crux", 305, 0), ("Norma", 330, -1),
                       ("bulge, b -12", 0, -12), ("b -31, l 333", 333, -31), ("LMC", 280, -33), ("north pole", 0, 88), ("south pole", 0, -88)):
        j = min(int((b + 90) / CELL), nb - 1); i = int(np.argmin(np.abs((lc - l + 180) % 360 - 180)))
        print("  %-18s l %3d b %3d: panorama %.4f, Gaia %.4f (%.0f S10), k %.2f" % (name, l, b, Ps[j, i], T[j, i], T[j, i] / REF_LUM * 10.0 ** (-0.4 * (REF_MAG - 27.78)), k[j, i]))
    print("wrote", GAIA, os.path.getsize(GAIA), "bytes")
    if preview:
        # Before over after, |b| < 45: the band over the natural sky's veil (0.0199), the veil at 21 / 255.
        xs = (np.arange(W) + 0.5) / W * nl - 0.5; ys = (np.arange(H) + 0.5) / H * nb - 0.5
        x0 = np.floor(xs).astype(int); fx = xs - x0
        y0 = np.clip(np.floor(ys).astype(int), 0, nb - 2); fy = np.clip(ys - y0, 0.0, 1.0)
        kx = k[:, x0 % nl] * (1 - fx) + k[:, (x0 + 1) % nl] * fx
        K = kx[y0] * (1 - fy)[:, None] + kx[y0 + 1] * fy[:, None]
        def scr(a):
            return (np.clip((0.0199 + a) * (21 / 255) ** 2.2 / 0.0199, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
        Image.fromarray(np.concatenate([scr(glow)[H // 4:3 * H // 4:3, ::3], scr(glow * K)[H // 4:3 * H // 4:3, ::3]], 0)).save(preview)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview", default=None)
    ap.add_argument("--gaia-level", action="store_true", help="write milky_way_gaia.bin (the band's level from Gaia's counts) and stop")
    args = ap.parse_args()
    if args.gaia_level:
        gaia_level(args.preview)
        return
    im = Image.open(SRC).convert("RGB")
    s8 = np.asarray(im).astype(np.float32)
    H, W = s8.shape[:2]
    lin = srgb_to_lin(s8 / 255.0).astype(np.float32)
    lum = lin @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    # Relative step of the source's 8-bit encoding at each texel: (lin(v + 1) - lin(v)) / lin(v), on the green
    # (luminance-dominant) value, floored at v = 1.
    g = np.maximum(s8[..., 1], 1.0)
    rel = (srgb_to_lin((g + 1.0) / 255.0) - srgb_to_lin(g / 255.0)) / np.maximum(srgb_to_lin(g / 255.0), 1e-6)
    print("source", W, "x", H, "lum mean %.5f max %.4f" % (lum.mean(), lum.max()))
    # Noise removal without the bilateral filter's posterising (tried first: flat cartoon patches with hard steps).
    # A 3 x 3 median of log luminance takes out isolated 8-bit/JPEG speckles; then a Gaussian (1.3 texels) whose
    # share follows the texel's own quantisation noise: the faint, noise-dominated sky is smoothed fully, the bright
    # band (rel step ~1-3%) keeps the median's detail. The dust lanes there are several texels wide and survive.
    from scipy.ndimage import median_filter, gaussian_filter
    Lg = np.log(lum + 1e-5)
    m = median_filter(Lg, size=3, mode="wrap")  # the wrap at the poles is a row of the same latitude: harmless
    # ...but only where the source is noisy: on the bright band (8-bit steps of 1-3%) a dark speck a texel or two
    # wide is a real dust globule, kept.
    m = Lg + (m - Lg) * np.clip((rel - 0.02) / 0.08, 0.0, 1.0)
    gsm = gaussian_filter(m, sigma=1.3, mode=["nearest", "wrap"])
    k = np.clip((rel - 0.04) / 0.25, 0.0, 1.0) ** 0.5
    k = np.maximum(k, 0.35)   # a little smoothing everywhere: the 8 x 8 JPEG blocks show on the band too
    den = np.exp(m + (gsm - m) * k) - 1e-5
    den = np.maximum(den, 0.0).astype(np.float32)
    # Conserve the light: the filter is a weighted mean of neighbours, so its total is the source's to ~1e-3; keep it
    # exact over 64 x 64 blocks anyway (the band's mean is what the default view shows at a wide field of view).
    b = 64
    sb = lum.reshape(H // b, b, W // b, b).mean(axis=(1, 3))
    db = den.reshape(H // b, b, W // b, b).mean(axis=(1, 3))
    corr = np.repeat(np.repeat(sb / np.maximum(db, 1e-7), b, 0), b, 1)
    # Smooth the block correction (bilinear-ish) so it cannot itself make 64-px steps.
    corr = np.exp(gaussian_filter(np.log(np.clip(corr, 0.5, 2.0)), sigma=24, mode=["nearest", "wrap"]))
    den = den * corr
    print("denoised: total / source %.5f" % (den.mean() / lum.mean()))
    levels = [den.astype(np.float32)]
    while min(levels[-1].shape[:2]) > 1:
        levels.append(box_down(levels[-1]))
    with open(OUT, "wb") as f:
        f.write(b"SLMA" + struct.pack("<III", W, H, len(levels)))
        for l in levels:
            f.write(l.astype("<f2").tobytes())
    print("wrote", OUT, os.path.getsize(OUT) // (1 << 20), "MB,", len(levels), "levels")
    if args.preview:
        # Side by side: the source's luminance and the denoised A, a crop on the Galactic Centre, stretched.
        y0, x0 = H // 2 - 160, W // 2 - 240
        def st(a):
            return np.clip((a / 0.08) ** (1 / 2.2) * 255, 0, 255).astype(np.uint8)
        c = np.concatenate([st(lum[y0:y0 + 320, x0:x0 + 480]), st(den[y0:y0 + 320, x0:x0 + 480])], axis=1)
        Image.fromarray(c).resize((c.shape[1] * 2, c.shape[0] * 2), Image.NEAREST).save(args.preview)


if __name__ == "__main__":
    main()
