#!/usr/bin/env python3
"""Bakes assets/textures/imagery_tone.png: what brings the streamed satellite pictures (EOX Sentinel-2 cloudless 2016) to the
brightness and tint of the app's day map (docs/subsystems/terrain.md, "Streamed ground colour").

    python tools/imagery_tone.py <cache dir>

Both maps at 9.8 km a pixel; the pictures (linear) to the powers GAMMA, which give them the day map's local contrast; then the
ratio of the two, each averaged over ~40 km of LAND (wider where there is little), as log2 in 8 bits: value / 255 * 8 - 4.
1024 x 512, latitude / longitude. The pictures' zoom 5 (1024 tiles, 8 MB) is fetched into the cache dir once. The result is
derived from EOxCloudless (EOX IT Services GmbH, contains modified Copernicus Sentinel data 2016), CC BY 4.0.

And assets/textures/imagery_fill.jpg, for the places where the mosaic has no picture and is white: Chukotka, Wrangel
Island and Fiji about 180 E/W (no_picture below == SatelliteSimGroundImagery.cpp giNoPicture). Real pictures from another mosaic, NASA's
Global WELD (Landsat 7, 30 m, annual, V031, doi 10.5067/MEaSUREs/GWELD/GWELDYR.031; the years from December 1999 and 2000),
from GIBS at zoom 10 (60 m a pixel, 146 in Fiji), matched to the toned pictures beside the strip: one power a channel for
the contrast, and their brightness and tint over ~10 km, carried across the strip in a straight line. Where neither year has a
picture: that colour times the day map's contrast. Written without the tone, as the mosaic would have it. The sea is a flat
land colour (the app draws its own sea, and its shore is finer than this one). Layout: three pieces of zoom 10 under each other,
FILL and FIJI below. The tone leaves the strip out.
"""
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import (binary_dilation, binary_opening, distance_transform_edt, gaussian_filter, gaussian_filter1d, label, map_coordinates,
                           median_filter, minimum_filter)

Image.MAX_IMAGE_PIXELS = None
TEX = Path(__file__).parent.parent / 'assets/textures'
URL = 'https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless_3857/default/g/{z}/{y}/{x}.jpg'
GAMMA = np.array([0.73, 0.78, 1.0], np.float32)     # SatelliteSimGroundImagery.cpp kGiGamma
W, H = 4096, 2048


def fetch(cache, xy, z=5):
    x, y = xy
    f = cache / (f'{x}-{y}.jpg' if z == 5 else f'{z}-{x}-{y}.jpg')
    if not f.exists():
        with urllib.request.urlopen(urllib.request.Request(URL.format(x=x % (1 << z), y=y, z=z), headers={'User-Agent': 'tile-client/1.0'}), timeout=60) as r:
            f.write_bytes(r.read())
    return np.asarray(Image.open(f).convert('RGB'))


def sides(lat):     # the strip without a picture: its west and east side, degrees east of 180
    x, wrangel = lat - 67.0, lat > 70.2
    return (np.where(wrangel, -1.42, (0.00465 * x + 0.10402) * x - 0.48219),
            np.where(wrangel, (-0.00222 * x - 0.12404) * x + 0.7761, (-0.00463 * x - 0.0943) * x + 0.70181))


def no_picture(lat, d, px):     # 0 .. 1 at d degrees east of 180; px = degrees a pixel (== giNoPicture)
    def sm(a, b, x):
        t = np.clip((x - a) / (b - a), 0, 1)
        return t * t * (3 - 2 * t)
    w, e = sides(lat)
    return (1 - sm(0, 0.12, np.maximum(w - d, d - e) - 0.015 - 1.5 * px)) * (sm(64.56, 64.62, lat) * (1 - sm(69.1, 69.15, lat)) + sm(70.72, 70.76, lat) * (1 - sm(71.6, 71.65, lat)))


cache = Path(sys.argv[1])
cache.mkdir(parents=True, exist_ok=True)
xy = [(x, y) for y in range(32) for x in range(32)]
merc = np.zeros((8192, 8192, 3), np.uint8)
with ThreadPoolExecutor(6) as ex:
    for (x, y), t in zip(xy, ex.map(lambda p: fetch(cache, p), xy)):
        merc[y * 256:y * 256 + 256, x * 256:x * 256 + 256] = t
merc = np.asarray(Image.fromarray(merc).resize((4096, 4096), Image.BOX))
v = np.arange(256) / 255.0
lin = np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4).astype(np.float32)
day = lin[np.asarray(Image.open(TEX / '8k_earth_daymap.jpg').convert('RGB').resize((W, H), Image.BOX))]
water = np.asarray(Image.open(TEX / '8k_earth_specular_map.png').convert('L').resize((W, H), Image.BOX))
lat = np.pi / 2 - (np.arange(H) + 0.5) / H * np.pi
row = (np.pi - np.arcsinh(np.tan(np.clip(lat, -1.48, 1.48)))) / (2 * np.pi) * 4096 - 0.5
r0 = np.clip(np.floor(row).astype(int), 0, 4094)
f = (row - r0)[:, None, None].clip(0, 1).astype(np.float32)
sat = lin[merc]
sat = np.maximum(sat[r0] * (1 - f) + sat[r0 + 1] * f, 1e-4) ** GAMMA
land = (water < 8).astype(np.float32)
lo = (np.arange(W) + 0.5) / W * 360 - 180
east = np.where(lo > 0, lo - 180, lo + 180)[None]
north = np.degrees(lat)[:, None]
land *= (no_picture(north, east, 0.1) <= 0) & ~((np.abs(east + 2.79) < 0.07) & (north > 63.8) & (north < 69.7))    # (and the white column of 177.21 E)


def mean(a):
    return sum(k * gaussian_filter(a * land, s, mode=('nearest', 'wrap')) for k, s in ((1, 4), (0.03, 16), (1e-3, 64)))


out = []
for c in range(3):
    a, b = mean(day[..., c]), mean(sat[..., c])
    r = np.where(b > 1e-9, a / np.maximum(b, 1e-9), 1.0)
    out.append(np.asarray(Image.fromarray(np.log2(np.clip(r, 2**-3.5, 2**3.5)).astype(np.float32)).resize((1024, 512), Image.BOX)))
tone = ((np.stack(out, -1) + 4) / 8 * 255 + 0.5).clip(0, 255).astype(np.uint8)
Image.fromarray(tone).save(TEX / 'imagery_tone.png', optimize=True)

# The fill
Z, X0, NX, Y0, NY = 9, -5, 8, 106, 31            # zoom 9's tiles, x from 180
LUM = np.array([0.2126, 0.7152, 0.0722])
xy = [(x, y) for y in range(Y0, Y0 + NY) for x in range(X0, X0 + NX)]
pic = np.zeros((NY * 256, NX * 256, 3), np.uint8)
with ThreadPoolExecutor(4) as ex:
    for (x, y), t in zip(xy, ex.map(lambda p: fetch(cache, p, Z), xy)):
        pic[(y - Y0) * 256:(y - Y0) * 256 + 256, (x - X0) * 256:(x - X0) * 256 + 256] = t
la = np.degrees(np.arctan(np.sinh(np.pi * (1 - 2 * ((np.arange(NY * 256) + 0.5) / 256 + Y0) / (1 << Z)))))[:, None]
d = (((np.arange(NX * 256) + 0.5) / 256 + X0) * 360 / (1 << Z))[None]
# The pictures as the app shows them at zoom 9 (giDecode).
gy, gx = np.broadcast_arrays((90 - la) / 180 * 512 - 0.5, d / 360 * 1024 + 1024 - 0.5)
a, b = [], []
for c in range(3):
    v2 = map_coordinates(np.concatenate([tone[..., c], tone[..., c]], 1).astype(np.float32), [gy, gx], order=1) / 255 * 8 - 4
    s = lin[pic[..., c]] ** GAMMA[c]
    a.append(s * 2 ** v2)
    b.append(s * 2 ** (v2 * 0.7))
a, b = np.stack(a, -1), np.stack(b, -1)
shown = np.minimum(b * ((a @ LUM) / np.maximum(b @ LUM, 1e-6))[..., None], 0.95)
# The day map, 63 .. 73 N, 228 texels each side of 180.
T = 180 / 4096
r0, r1 = int(17 / T), int(27 / T)


def about180(name, mode):
    m = np.asarray(Image.open(TEX / name).convert(mode).resize((8192, 4096), Image.BOX))[r0:r1]
    return np.concatenate([m[:, -228:], m[:, :228]], 1)


dm, wet = lin[about180('8k_earth_daymap.jpg', 'RGB')].astype(np.float64), about180('8k_earth_specular_map.png', 'L')
top = 90 - r0 * T
s = pic.astype(int)
ok = (s.min(2) < 235) & ~((s[..., 2] > s[..., 0] + 12) & (s[..., 0] < 70))     # neither white nor the sea's flat blue
ok &= map_coordinates(wet.astype(float), np.broadcast_arrays((top - la) / T - 0.5, d / T + 227.5), order=1, mode='nearest') < 2
west, eastS = sides(la[:, 0])


def beside(lo, hi):     # sums and counts of the pictures' land in a band beside the strip, smoothed along the latitude
    m = ok & (d > lo[:, None]) & (d < hi[:, None])
    q = np.concatenate([np.einsum('ij,ijk->ik', m, shown), m.sum(1, keepdims=True)], 1)
    return sum(k * gaussian_filter1d(q.astype(float), g, axis=0, mode='nearest') for g, k in ((40, 1), (120, 0.03), (400, 1e-3)))


bw, be = beside(west - 0.45, west - 0.06), beside(eastS + 0.06, eastS + 0.45)
FW, FH = 342, 546
fl, fd = 72 - (np.arange(FH) + 0.5) * 8 / FH, (np.arange(FW) + 0.5) * 5 / FW - 2.5
p, q = (np.stack([np.interp(-fl, -la[:, 0], k[:, c]) for c in range(4)], 1) for k in (bw, be))
w0, w1 = sides(fl)
t = np.clip((fd[None] - w0[:, None]) / (w1 - w0)[:, None], 0, 1)
kw, ke = (1 - t) * np.minimum(p[:, 3:] / 8, 1), t * np.minimum(q[:, 3:] / 8, 1) + 1e-6
base = (kw[..., None] * (p[:, :3] / np.maximum(p[:, 3:], 1e-6))[:, None] + ke[..., None] * (q[:, :3] / np.maximum(q[:, 3:], 1e-6))[:, None]) / (kw + ke)[..., None]
# The day map's contrast: land over its mean on its own side of 180, most of its tint left out; its seam is bridged.
use = minimum_filter((wet < 4) & (dm[..., 2] <= dm[..., 0] * 1.25) | (np.abs(np.arange(456) - 227.5) < 2), 3).astype(float)    # (a texel off the water)
use[:, 226:230] = 0
det = np.ones_like(dm)
for half in (slice(0, 228), slice(228, 456)):
    u, m = use[:, half], dm[:, half]
    mean_ = gaussian_filter(m * u[..., None], (9, 9, 0), mode='nearest') / np.maximum(gaussian_filter(u, 9, mode='nearest'), 1e-6)[..., None]
    det[:, half] = np.clip(m / np.maximum(mean_, 1e-4), 0.55, 1.8)
det = 1 + (det - 1) * use[..., None]
for i in range(4):
    det[:, 226 + i] = det[:, 225] + (det[:, 230] - det[:, 225]) * (i + 1) / 5
use[:, 226:230] = np.minimum(use[:, 225:226], use[:, 230:231])
lum = (det @ LUM)[..., None]
det = lum + (det - lum) * 0.35
det = 1 + gaussian_filter(det - 1, (0.5, 0.5, 0)) / np.maximum(gaussian_filter(use, 0.6), 0.3)[..., None]
at = np.meshgrid((top - fl) / T - 0.5, fd / T + 227.5, indexing='ij')
fill = base * np.stack([map_coordinates(det[..., c], at, order=3) for c in range(3)], -1)
soft = fill

# Landsat over it. FILL: first column, first row, rows of zoom 10's pixels, column 0 at 180 (== giFillHole).
FW, FILL, FIJI = 1504, ((-656, 60416, 8576), (-1168, 54976, 2160)), (-656, 142592, 2816)
WELD = ('https://gibs.earthdata.nasa.gov/wmts/epsg3857/best/Landsat_WELD_CorrectedReflectance_TrueColor_Global_Annual/default/'
        '{t}/GoogleMapsCompatible_Level12/10/{y}/{x}.jpeg')
DEG = 360 / 1024 / 256
LAKE = lin[[45, 65, 80]]


def weld(year, x, y):
    f = cache / f'weld{year}-{x}-{y}.jpg'
    if not f.exists():
        with urllib.request.urlopen(urllib.request.Request(WELD.format(t=f'{year}-12-01', x=x % 1024, y=y), headers={'User-Agent': 'tile-client/1.0'}), timeout=60) as r:
            f.write_bytes(r.read())
    return np.asarray(Image.open(f).convert('RGB'))


def lat_of(row):
    return np.degrees(np.arctan(np.sinh(np.pi * (1 - 2 * (row + 0.5) / 262144))))


parts = []
for x0, y0, rows in FILL:
    fl, fd = lat_of(y0 + np.arange(rows)), (x0 + np.arange(FW) + 0.5) * DEG
    w0, w1 = sides(fl)
    need = (fd[None] > w0[:, None] - 0.2) & (fd[None] < w1[:, None] + 0.2)
    pics = {}
    for year in (1999, 2000):
        m = np.zeros((rows, FW, 3), np.uint8)
        for ty in range(y0 // 256, (y0 + rows - 1) // 256 + 1):
            for tx in range(x0 // 256, (x0 + FW - 1) // 256 + 1):
                r, c = ty * 256 - y0, tx * 256 - x0
                sl = (slice(max(r, 0), min(r + 256, rows)), slice(max(c, 0), min(c + 256, FW)))
                if need[sl].any():
                    m[sl] = weld(year, tx, ty)[sl[0].start - r:sl[0].stop - r, sl[1].start - c:sl[1].stop - c]
        pics[year] = m
    # The first year, the second in its gaps and south of 65.7 N, where scenes of two seasons meet in the first.
    m, o = pics[1999].astype(np.float32), pics[2000].astype(np.float32)
    k = np.clip((65.75 - fl) / 0.1, 0, 1)[:, None, None].astype(np.float32)
    m = m * (1 - k) + o * k

    def gap(a):     # black squares and their orange rims, not a dark lake
        g = binary_opening(a.max(2) < 10, np.ones((9, 9)))
        return (gaussian_filter(g.astype(np.float32), 5) > 0.02) | (a[..., 0] > 60) & (a[..., 0] > 2.3 * a[..., 2])
    g = gap(m)
    m[g] = o[g]
    g = gap(m)
    # The sensor's specks (dots along the scenes' sides, black and white ones on the lakes): the median of 5 x 5 stands in.
    med = np.stack([median_filter(m[..., c], 5) for c in range(3)], -1)
    ll, lm = m @ LUM, med @ LUM
    bad = (ll < 0.6 * lm) & (lm > 25) | (m[..., 0] > 1.25 * m[..., 1] + 12) & (m[..., 0] > 1.15 * med[..., 0])
    bad |= (ll > 1.3 * lm + 5) & (binary_dilation(bad, np.ones((5, 5))) | (lm < 30))
    m[bad] = med[bad]
    # The sea and its ice, large pieces only: the lakes stay.
    r, b = m[..., 0], m[..., 2]
    seaK = binary_opening((b > r + 2) | (m.max(2) < 12) | (m.min(2) > 175), np.ones((3, 3)))
    lb, cnt = label(seaK)
    seaK = (np.bincount(lb.ravel()) > 40000)[lb] & (lb > 0)
    lb, cnt = label(~seaK)
    seaK |= (np.bincount(lb.ravel()) < 3000)[lb]
    seaK = gaussian_filter(seaK.astype(np.float32), 3) > 0.05
    l = lin[m.astype(np.uint8)]
    # Its colour to the shown pictures': both at zoom 9, land beside the strip.
    half = lambda q: q.reshape(rows // 2, 2, FW // 2, 2, -1).mean((1, 3))
    l9, good = half(l), half((~(g | seaK) & need).astype(np.float32))[..., 0] > 0.99
    rr, cc = y0 // 2 - Y0 * 256, x0 // 2 - X0 * 256
    e9, okk = shown[rr:rr + rows // 2, cc:cc + FW // 2], ok[rr:rr + rows // 2, cc:cc + FW // 2] & good
    f9, d9 = fl[::2], fd[::2]
    w9, x9 = w0[::2][:, None], w1[::2][:, None]
    bands = [okk & (d9[None] > w9 - 0.2) & (d9[None] < w9 - 0.03), okk & (d9[None] > x9 + 0.03) & (d9[None] < x9 + 0.2)]

    def rowmean(a, b):      # along the latitude, ~5 km, wider where there is little; and how much there is
        q = np.concatenate([np.einsum('ij,ijk->ik', b, a), b.sum(1, keepdims=True)], 1).astype(np.float64)
        q = sum(kk * gaussian_filter1d(q, sg, axis=0, mode='nearest') for sg, kk in ((40, 1), (160, 0.02), (600, 5e-4)))
        return q[:, :3] / np.maximum(q[:, 3:], 1e-9), q[:, 3:]
    al = np.log(np.maximum(l9, 2e-3))
    ae = np.log(np.maximum(e9, 2e-3))
    pw = []
    for c in range(3):
        va = vb = 0.0
        for bnd in bands:
            va += ((ae[..., c] - rowmean(ae, bnd)[0][:, None, c])[bnd] ** 2).sum()
            vb += ((al[..., c] - rowmean(al, bnd)[0][:, None, c])[bnd] ** 2).sum()
        pw.append(np.sqrt(va / vb))
    pw = np.clip(np.array(pw), 0.5, 1.5)
    q9 = l9 ** pw
    ratio, amount = [], []
    for bnd in bands:
        (em, n0), (lm, _) = rowmean(e9, bnd), rowmean(q9, bnd)
        ratio.append(np.log(np.maximum(em, 1e-4) / np.maximum(lm, 1e-4)))
        amount.append(np.minimum(n0 / 8, 1))
    up = lambda q: np.stack([np.interp(np.arange(rows), np.arange(rows // 2) * 2 + 0.5, q[:, c]) for c in range(q.shape[1])], 1)
    ratio, amount = [up(q) for q in ratio], [up(q) for q in amount]
    print('piece', x0, y0, 'power', pw.round(3), 'gain west', np.exp(ratio[0]).mean(0).round(2), 'east', np.exp(ratio[1]).mean(0).round(2), 'gaps %.4f' % (g & need).mean())
    out = np.zeros((rows, FW, 3), np.uint8)
    far = np.where(seaK | ~need, np.clip(distance_transform_edt(seaK | ~need) / 24 - 0.5, 0, 1), 0).astype(np.float32)
    # The tint over ~10 km goes most of the way to that of the sides (the seasons differ by scene): on every eighth pixel.
    c8 = lambda q: q[:rows // 16 * 8, :].reshape(rows // 16, 8, FW // 16, 8, -1).mean((1, 3))
    y8, x8 = np.arange(rows // 16) * 16 + 7.5, np.arange(FW // 16) * 16 + 7.5
    tt = np.clip((np.interp(x8, np.arange(FW), fd)[None] - np.interp(y8, np.arange(rows), w0)[:, None]) / np.interp(y8, np.arange(rows), w1 - w0)[:, None], 0, 1)[..., None]
    pick = lambda q: np.stack([np.interp(y8, np.arange(rows), q[:, c]) for c in range(q.shape[1])], 1)[:, None]
    kw, ke = (1 - tt) * pick(amount[0]), tt * pick(amount[1]) + 1e-6
    side = np.log(np.maximum(np.stack([up(rowmean(e9, bnd)[0]) for bnd in bands]), 1e-4))
    goal = (kw * pick(side[0]) + ke * pick(side[1])) / (kw + ke)
    u8 = c8(good.astype(np.float32))
    here = c8(q9 * good[..., None]) / np.maximum(u8, 1e-6)
    blurU = gaussian_filter(u8, (10, 10, 0), mode='nearest')
    here = np.log(np.maximum(gaussian_filter(here * u8, (10, 10, 0), mode='nearest') / np.maximum(blurU, 1e-6), 1e-4)) + (kw * pick(ratio[0]) + ke * pick(ratio[1])) / (kw + ke)
    off = goal - here
    off = 0.9 * (off - (off @ LUM)[..., None]) * np.clip(blurU * 10, 0, 1)
    sy, sx = (72 - fl) / 8 * soft.shape[0] - 0.5, (fd + 2.5) / 5 * soft.shape[1] - 0.5
    for y in range(0, rows, 512):
        z = slice(y, min(y + 512, rows))
        t = np.clip((fd[None] - w0[z, None]) / (w1 - w0)[z, None], 0, 1)[..., None]
        kw, ke = (1 - t) * amount[0][z, None], t * amount[1][z, None] + 1e-6
        v2 = l[z] ** pw * np.exp((kw * ratio[0][z, None] + ke * ratio[1][z, None]) / (kw + ke))
        a8 = np.meshgrid((np.arange(rows)[z] - 7.5) / 16, (np.arange(FW) - 7.5) / 16, indexing='ij')
        v2 *= np.exp(np.stack([map_coordinates(off[..., c], a8, order=1, mode='nearest') for c in range(3)], -1))
        at = np.meshgrid(sy[z], sx, indexing='ij')
        w = np.maximum(np.clip(gaussian_filter(g[z].astype(np.float32), 3) * 2, 0, 1), far[z])[..., None]
        v2 = v2 * (1 - w) + np.stack([map_coordinates(soft[..., c], at, order=1, mode='nearest') for c in range(3)], -1) * w
        # Water and deep shadow as dark as the shown pictures have them, not black.
        k = np.clip((v2 @ LUM) / (LAKE @ LUM), 0, 1)[..., None]
        v2 = v2 + (LAKE - v2) * (1 - k * k * (3 - 2 * k))
        # Kept as the pictures come, before the tone: the app tones a tile and its fill alike, by the zoom.
        ty, tx = np.meshgrid((90 - fl[z]) / 180 * tone.shape[0] - 0.5, fd / 360 * tone.shape[1] + tone.shape[1] - 0.5, indexing='ij')
        two = np.concatenate([tone, tone], 1).astype(np.float32)
        t2 = np.stack([map_coordinates(two[..., c], [ty, tx], order=1) / 255 * 8 - 4 for c in range(3)], -1)
        v2 = np.clip(v2, 0, 0.95) * 2 ** (-0.7 * t2)        # (== shown above, solved for the picture)
        v2 = (v2 * ((v2 * 2 ** (0.7 * t2)) @ LUM / np.maximum((v2 * 2 ** t2) @ LUM, 1e-6))[..., None]) ** (1 / GAMMA)
        v2 = np.clip(v2, 0, 1)
        out[z] = (np.where(v2 <= 0.0031308, 12.92 * v2, 1.055 * np.maximum(v2, 1e-9) ** (1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)
    # The coast: the land behind it, blurred, over the first pixels of the sea.
    land = (~seaK & need).astype(np.float32)
    ws = gaussian_filter(land, 10)
    rim = seaK & (far < 1) & (ws > 1e-3)
    for c in range(3):
        out[..., c][rim] = (gaussian_filter(out[..., c] * land, 10)[rim] / ws[rim] + 0.5).astype(np.uint8)
    parts.append(out)
# Fiji (Taveuni, Rabi, the end of Vanua Levu): the darker of the two years, which is the one without a cloud; the pictures' own colours at once,
# by one power and one gain a channel from the land 0.13 .. 0.6 degrees beside the gap.
x0, y0, rows = FIJI
grid = [(tx, ty) for ty in range(y0 // 256, (y0 + rows) // 256) for tx in range(-3, 4)]
join = lambda get: np.concatenate([np.concatenate([get(tx, ty) for tx in range(-3, 4)], 1) for ty in range(y0 // 256, (y0 + rows) // 256)], 0)
with ThreadPoolExecutor(4) as ex:
    eox = dict(zip(grid, ex.map(lambda p: fetch(cache, p, 10), grid)))
m, e = np.minimum(join(lambda tx, ty: weld(1999, tx, ty)), join(lambda tx, ty: weld(2000, tx, ty))), join(lambda tx, ty: eox[(tx, ty)])
fd = (np.arange(-768, 1024) + 0.5) * DEG
isle = lambda q: (q[..., 1].astype(int) > q[..., 2].astype(int) + 8) & (q.max(2) < 160)
land = binary_opening(isle(m), np.ones((3, 3)))
k = land & isle(e) & ((fd < -0.13) & (fd > -0.6) | (fd > 0.23) & (fd < 0.6))[None]
al, ae = np.log(np.maximum(lin[m], 2e-3)), np.log(np.maximum(lin[e], 2e-3))
pw = np.clip(ae[k].std(0) / al[k].std(0), 0.5, 1.5)
v2 = np.clip(np.exp((al - al[k].mean(0)) * pw + ae[k].mean(0)), 0, 1)
print('Fiji power', pw.round(3), 'land beside', int(k.sum()), 'colour', np.exp(ae[k].mean(0)).round(3))
lf = land.astype(np.float32)
ws = gaussian_filter(lf, 6)
rim = ~land & (ws > 2e-2)
for c in range(3):
    v2[..., c][rim] = gaussian_filter(v2[..., c] * lf, 6)[rim] / ws[rim]
v2[~land & ~rim] = lin[[24, 42, 76]]      # (the mosaic's own sea)
v2 = np.where(v2 <= 0.0031308, 12.92 * v2, 1.055 * np.maximum(v2, 1e-9) ** (1 / 2.4) - 0.055) * 255 + 0.5
out = np.zeros((rows, FW, 3), np.uint8)
out[:, 400:912] = v2[:, 400 + x0 + 768:912 + x0 + 768].astype(np.uint8)       # (-0.35 .. 0.35 degrees)
parts.append(out)
Image.fromarray(np.concatenate(parts)).save(TEX / 'imagery_fill.jpg', quality=88, subsampling=0, optimize=True)
