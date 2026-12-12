#!/usr/bin/env python3
"""
healpix.py - the HEALPix NESTED pixelisation in plain numpy, the part the star tiles need (no healpy).

HEALPix (Gorski et al. 2005, ApJ 622, 759) cuts the sphere into 12 base faces, each an nside x nside grid of
equal-area pixels (nside = 2^level, npix = 12 * nside^2). Everything here works in *face coordinates*:

    (face, fx, fy)    face 0..11, fx and fy in [0, 1): the position inside the base face

because that map is exactly area-preserving and continuous, so (a) a tile-relative integer position is just the
low bits of fx, fy and (b) a point drawn uniformly in (fx, fy) inside a pixel is uniform on the sky.

    pixel of a level:      ix = floor(fx * nside), iy = floor(fy * nside)
    nested index:          face * nside^2 + interleave(ix -> even bits, iy -> odd bits)
    Gaia:                  source_id >> 35 is this nested index at level 12 (ICRS), so
                           source_id >> (35 + 2 * (12 - level)) is the pixel at any coarser level.

Angles at the API are degrees (ra, dec); z = sin(dec), phi = ra.
"""
import numpy as np

JRLL = np.array([2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4], dtype=np.float64)
JPLL = np.array([1, 3, 5, 7, 0, 2, 4, 6, 1, 3, 5, 7], dtype=np.float64)
HALFPI = 0.5 * np.pi


def ang2fxy(ra_deg, dec_deg):
    """(ra, dec) in degrees -> (face int64, fx, fy float64 in [0, 1))."""
    ra = np.atleast_1d(np.asarray(ra_deg, np.float64))
    dec = np.atleast_1d(np.asarray(dec_deg, np.float64))
    z = np.sin(np.radians(dec))
    za = np.abs(z)
    tt = np.mod(np.radians(ra), 2.0 * np.pi) / HALFPI          # [0, 4)
    tt = np.where(tt >= 4.0, 0.0, tt)
    face = np.empty(ra.shape, np.int64)
    fx = np.empty(ra.shape, np.float64)
    fy = np.empty(ra.shape, np.float64)

    eq = za <= 2.0 / 3.0
    if eq.any():
        t1 = 0.5 + tt[eq]
        t2 = 0.75 * z[eq]
        jp = t1 - t2                     # ascending edge line
        jm = t1 + t2                     # descending edge line
        ifp = np.floor(jp)
        ifm = np.floor(jm)
        f = np.where(ifp == ifm, np.mod(ifp, 4) + 4, np.where(ifp < ifm, np.mod(ifp, 4), np.mod(ifm, 4) + 8))
        face[eq] = f.astype(np.int64)
        fx[eq] = jm - ifm
        fy[eq] = 1.0 - (jp - ifp)
    po = ~eq
    if po.any():
        ntt = np.minimum(3.0, np.floor(tt[po]))
        tp = tt[po] - ntt
        # sqrt(3 (1 - |z|)) without the cancellation at the pole: 1 - sin(d) = 2 sin^2((90 - d) / 2)
        tmp = np.sqrt(6.0) * np.sin(0.5 * np.radians(90.0 - np.abs(dec[po])))
        jp = tp * tmp
        jm = (1.0 - tp) * tmp
        north = z[po] >= 0
        face[po] = np.where(north, ntt, ntt + 8).astype(np.int64)
        fx[po] = np.where(north, 1.0 - jm, jp)
        fy[po] = np.where(north, 1.0 - jp, jm)
    lim = np.nextafter(1.0, 0.0)
    np.clip(fx, 0.0, lim, out=fx)
    np.clip(fy, 0.0, lim, out=fy)
    return face, fx, fy


def fxy2ang(face, fx, fy):
    """(face, fx, fy) -> (ra, dec) in degrees. The inverse of ang2fxy (HEALPix xyf2loc)."""
    face = np.atleast_1d(np.asarray(face, np.int64))
    fx = np.atleast_1d(np.asarray(fx, np.float64))
    fy = np.atleast_1d(np.asarray(fy, np.float64))
    jr = JRLL[face] - fx - fy
    north = jr < 1.0
    south = jr > 3.0
    nr = np.where(north, jr, np.where(south, 4.0 - jr, 1.0))
    cap = nr * nr / 3.0                                   # 1 - |z| in the polar caps
    z = np.where(north, 1.0 - cap, np.where(south, cap - 1.0, (2.0 - jr) * (2.0 / 3.0)))
    polar = north | south
    sth = np.where(polar, np.sqrt(np.maximum(cap * (2.0 - cap), 0.0)), np.sqrt(np.maximum(1.0 - z * z, 0.0)))
    t = JPLL[face] * nr + fx - fy
    t = np.where(t < 0.0, t + 8.0, t)
    t = np.where(t >= 8.0, t - 8.0, t)
    phi = np.where(nr < 1e-15, 0.0, 0.5 * HALFPI * t / np.maximum(nr, 1e-300))
    return np.degrees(phi), np.degrees(np.arctan2(z, sth))


def _spread(v, level):
    """Bits of v moved to the even bit positions."""
    out = np.zeros(v.shape, np.int64)
    for b in range(level):
        out |= ((v >> b) & 1) << (2 * b)
    return out


def _squeeze(v, level):
    out = np.zeros(v.shape, np.int64)
    for b in range(level):
        out |= ((v >> (2 * b)) & 1) << b
    return out


def fxy2nest(level, face, fx, fy):
    """-> (pix, u, v): the nested pixel and the position inside it, u and v in [0, 1)."""
    nside = 1 << level
    x = np.asarray(fx, np.float64) * nside
    y = np.asarray(fy, np.float64) * nside
    ix = np.minimum(np.floor(x).astype(np.int64), nside - 1)
    iy = np.minimum(np.floor(y).astype(np.int64), nside - 1)
    pix = np.asarray(face, np.int64) * (nside * nside) + _spread(ix, level) + 2 * _spread(iy, level)
    return pix, x - ix, y - iy


def nest2fxy(level, pix, u=0.5, v=0.5):
    """Nested pixel (+ a position inside it, default the centre) -> (face, fx, fy)."""
    nside = 1 << level
    pix = np.atleast_1d(np.asarray(pix, np.int64))
    face = pix // (nside * nside)
    r = pix % (nside * nside)
    ix = _squeeze(r, level)
    iy = _squeeze(r >> 1, level)
    return face, (ix + u) / nside, (iy + v) / nside


# Neighbours across face borders (the tables of HEALPix's neighbors(): Gorski et al. 2005, healpix_base). A step
# off a face lands on the face NB_FACE[k][face] with k = 4 + (x off: -1 / +1) + 3 * (y off: -1 / +1), -1 where no
# face is there (the eight vertices where three faces meet); NB_SWAP[k][face // 4] says how the coordinates turn:
# bit 0 mirrors x, bit 1 mirrors y, bit 2 swaps them.
NB_FACE = np.array([
    [8, 9, 10, 11, -1, -1, -1, -1, 10, 11, 8, 9],
    [5, 6, 7, 4, 8, 9, 10, 11, 9, 10, 11, 8],
    [-1, -1, -1, -1, 5, 6, 7, 4, -1, -1, -1, -1],
    [4, 5, 6, 7, 11, 8, 9, 10, 11, 8, 9, 10],
    [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11],
    [1, 2, 3, 0, 0, 1, 2, 3, 5, 6, 7, 4],
    [-1, -1, -1, -1, 7, 4, 5, 6, -1, -1, -1, -1],
    [3, 0, 1, 2, 3, 0, 1, 2, 4, 5, 6, 7],
    [2, 3, 0, 1, -1, -1, -1, -1, 0, 1, 2, 3]], dtype=np.int64)
NB_SWAP = np.array([[0, 0, 3], [0, 0, 6], [0, 0, 0], [0, 0, 5], [0, 0, 0], [5, 0, 0], [0, 0, 0], [6, 0, 0],
                    [3, 0, 0]], dtype=np.int64)


def neighbour(level, pix, dx, dy):
    """The nested pixel one step (dx, dy) in {-1, 0, 1}^2 from `pix` in face coordinates (x = even bits, y = odd
    bits), across face borders; -1 where there is none (a diagonal step at a three-face vertex)."""
    nside = 1 << level
    pix = np.atleast_1d(np.asarray(pix, np.int64))
    face = pix // (nside * nside)
    r = pix % (nside * nside)
    x = _squeeze(r, level) + dx
    y = _squeeze(r >> 1, level) + dy
    k = np.full(pix.shape, 4, np.int64)
    k = np.where(x < 0, k - 1, np.where(x >= nside, k + 1, k))
    k = np.where(y < 0, k - 3, np.where(y >= nside, k + 3, k))
    x = np.where(x < 0, x + nside, np.where(x >= nside, x - nside, x))
    y = np.where(y < 0, y + nside, np.where(y >= nside, y - nside, y))
    f = NB_FACE[k, face]
    bits = NB_SWAP[k, face // 4]
    x = np.where(bits & 1, nside - 1 - x, x)
    y = np.where(bits & 2, nside - 1 - y, y)
    x, y = np.where(bits & 4, y, x), np.where(bits & 4, x, y)
    return np.where(f >= 0, f * (nside * nside) + _spread(x, level) + 2 * _spread(y, level), -1)


def ang2pix(level, ra_deg, dec_deg):
    face, fx, fy = ang2fxy(ra_deg, dec_deg)
    return fxy2nest(level, face, fx, fy)[0]


def pix2ang(level, pix, u=0.5, v=0.5):
    return fxy2ang(*nest2fxy(level, pix, u, v))


def unit(ra_deg, dec_deg):
    ra = np.radians(np.asarray(ra_deg, np.float64))
    dec = np.radians(np.asarray(dec_deg, np.float64))
    c = np.cos(dec)
    return np.stack([c * np.cos(ra), c * np.sin(ra), np.sin(dec)], axis=-1)


def sep_deg(u1, u2):
    """Angle between unit vectors, accurate at small separations."""
    d = np.linalg.norm(np.asarray(u1) - np.asarray(u2), axis=-1)
    return np.degrees(2.0 * np.arcsin(np.clip(0.5 * d, 0.0, 1.0)))


# Bounding radius (deg) of a pixel about its centre, the largest over the sphere, per level: the distance from a
# pixel's centre to the farthest point of its boundary. Measured by tile_radius_measure() (33 points per edge,
# every pixel: 48.190, 27.586, 14.572, 7.4728, 3.7824, 1.9026, 0.95415, 0.47778, 0.23907 for levels 0..8) and
# rounded UP by 0.1 %; the star-tile header carries the value for its level.
TILE_RADIUS_DEG = {0: 48.24, 1: 27.62, 2: 14.59, 3: 7.481, 4: 3.787, 5: 1.905, 6: 0.9552, 7: 0.4783, 8: 0.2394}


def tile_radius_measure(level, per_edge=33):
    npix = 12 << (2 * level)
    pix = np.arange(npix, dtype=np.int64)
    c = unit(*pix2ang(level, pix))
    t = np.linspace(0.0, 1.0, per_edge)
    worst = 0.0
    for u, v in ((t, 0.0 * t), (t, 0.0 * t + 1.0), (0.0 * t, t), (0.0 * t + 1.0, t)):
        for k in range(per_edge):
            b = unit(*pix2ang(level, pix, u[k], v[k]))
            worst = max(worst, float(sep_deg(c, b).max()))
    return worst


def tile_radius(level):
    if level not in TILE_RADIUS_DEG:
        TILE_RADIUS_DEG[level] = tile_radius_measure(level) * 1.001
    return TILE_RADIUS_DEG[level]


def query_disc(level, ra_deg, dec_deg, radius_deg):
    """Nested pixels of `level` that can touch the cone: every pixel whose bounding circle meets it (a superset
    of the exact answer, never a subset). Descends from the 12 base faces, so the cost follows the answer."""
    c = unit(ra_deg, dec_deg)
    pix = np.arange(12, dtype=np.int64)
    for lv in range(0, level + 1):
        if lv > 0:
            pix = (pix[:, None] * 4 + np.arange(4, dtype=np.int64)[None, :]).ravel()
        centre = unit(*pix2ang(lv, pix))
        pix = pix[sep_deg(centre, c) <= radius_deg + tile_radius(lv)]
    return np.sort(pix)


if __name__ == "__main__":
    rng = np.random.default_rng(1)
    n = 200000
    ra = rng.uniform(0, 360, n)
    dec = np.degrees(np.arcsin(rng.uniform(-1, 1, n)))
    ra[:8] = [0, 0, 90, 180, 270, 359.999999, 45, 123.4]
    dec[:8] = [90, -90, 0, 41.8103149, -41.8103149, 89.9999, -89.99999, 0]
    f, x, y = ang2fxy(ra, dec)
    ra2, dec2 = fxy2ang(f, x, y)
    print("round trip max error (arcsec):", float(sep_deg(unit(ra, dec), unit(ra2, dec2)).max() * 3600))
    for lv in (0, 3, 6):
        p = ang2pix(lv, ra, dec)
        cnt = np.bincount(p, minlength=12 << (2 * lv))
        print(f"level {lv}: pixels hit {np.count_nonzero(cnt)}/{len(cnt)}, radius {tile_radius(lv):.4f} deg")
    # Gaia's own index as a cross-check: source_id 196944217825405184 is at ra 89.98371736, dec 45.93670032
    print("gaia level-6 pixel:", 196944217825405184 >> 47, "ours:", int(ang2pix(6, 89.98371736337808, 45.936700316237285)[0]))
    for lv in range(0, 7):
        print(lv, f"measured {tile_radius_measure(lv):.5f}  table {tile_radius(lv):.5f}")
