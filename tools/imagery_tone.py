#!/usr/bin/env python3
"""Bakes assets/textures/imagery_tone.png: what brings the streamed satellite pictures (EOX Sentinel-2 cloudless 2016) to the
brightness and tint of the app's day map (docs/subsystems/terrain.md, "Streamed ground colour").

    python tools/imagery_tone.py <cache dir>

Both maps at 9.8 km a pixel; the pictures (linear) to the powers GAMMA, which give them the day map's local contrast; then the
ratio of the two, each averaged over ~40 km of LAND (wider where there is little), as log2 in 8 bits: value / 255 * 8 - 4.
1024 x 512, latitude / longitude. The pictures' zoom 5 (1024 tiles, 8 MB) is fetched into the cache dir once. The result is
derived from EOxCloudless (EOX IT Services GmbH, contains modified Copernicus Sentinel data 2016), CC BY 4.0.

And assets/textures/imagery_fill.png, for the one place where the mosaic has no picture and is white: Chukotka and Wrangel
Island about 180 E/W (no_picture below == SatelliteSimGroundImagery.cpp giNoPicture). 64 .. 72 N, 177.5 E .. 177.5 W, sRGB:
the colour of the pictures' land on either side, across the strip in a straight line, times the day map's local contrast
(without the day map's own step and seam at 180). It reads zoom 9 there (248 tiles, 4 MB). The tone leaves the strip out.
"""
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, gaussian_filter1d, map_coordinates, minimum_filter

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
    return (np.where(wrangel, -2.0, (0.00465 * x + 0.10402) * x - 0.48219),
            np.where(wrangel, (-0.00222 * x - 0.12404) * x + 0.7761, (-0.00463 * x - 0.0943) * x + 0.70181))


def no_picture(lat, d, px):     # 0 .. 1 at d degrees east of 180; px = degrees a pixel (== giNoPicture)
    def sm(a, b, x):
        t = np.clip((x - a) / (b - a), 0, 1)
        return t * t * (3 - 2 * t)
    w, e = sides(lat)
    return (1 - sm(0, 0.12, np.maximum(w - d, d - e) - 0.015 - 1.5 * px)) * sm(64.2, 64.4, lat) * (1 - sm(71.8, 72.0, lat))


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
enc = np.where(fill <= 0.0031308, 12.92 * fill, 1.055 * np.maximum(fill, 1e-9) ** (1 / 2.4) - 0.055)
Image.fromarray((enc * 255 + 0.5).clip(0, 255).astype(np.uint8)).save(TEX / 'imagery_fill.png', optimize=True)
