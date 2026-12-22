#!/usr/bin/env python3
"""Bakes assets/textures/imagery_tone.png: what brings the streamed satellite pictures (EOX Sentinel-2 cloudless 2016) to the
brightness and tint of the app's day map (docs/subsystems/terrain.md, "Streamed ground colour").

    python tools/imagery_tone.py <cache dir>

Both maps at 9.8 km a pixel; the pictures (linear) to the powers GAMMA, which give them the day map's local contrast; then the
ratio of the two, each averaged over ~40 km of LAND (wider where there is little), as log2 in 8 bits: value / 255 * 8 - 4.
1024 x 512, latitude / longitude. The pictures' zoom 5 (1024 tiles, 8 MB) is fetched into the cache dir once. The result is
derived from EOxCloudless (EOX IT Services GmbH, contains modified Copernicus Sentinel data 2016), CC BY 4.0.
"""
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

Image.MAX_IMAGE_PIXELS = None
TEX = Path(__file__).parent.parent / 'assets/textures'
URL = 'https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless_3857/default/g/5/{y}/{x}.jpg'
GAMMA = np.array([0.73, 0.78, 1.0], np.float32)     # SatelliteSimGroundImagery.cpp kGiGamma
W, H = 4096, 2048


def fetch(cache, xy):
    x, y = xy
    f = cache / f'{x}-{y}.jpg'
    if not f.exists():
        with urllib.request.urlopen(URL.format(x=x, y=y), timeout=30) as r:
            f.write_bytes(r.read())
    return np.asarray(Image.open(f).convert('RGB'))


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


def mean(a):
    return sum(k * gaussian_filter(a * land, s, mode=('nearest', 'wrap')) for k, s in ((1, 4), (0.03, 16), (1e-3, 64)))


out = []
for c in range(3):
    a, b = mean(day[..., c]), mean(sat[..., c])
    r = np.where(b > 1e-9, a / np.maximum(b, 1e-9), 1.0)
    out.append(np.asarray(Image.fromarray(np.log2(np.clip(r, 2**-3.5, 2**3.5)).astype(np.float32)).resize((1024, 512), Image.BOX)))
Image.fromarray(((np.stack(out, -1) + 4) / 8 * 255 + 0.5).clip(0, 255).astype(np.uint8)).save(TEX / 'imagery_tone.png', optimize=True)
