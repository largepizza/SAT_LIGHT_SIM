"""assets/textures/night_light.png: the night map's light for the streets' brightness (SatelliteSimStreets.cpp).

The luminance the sky shader takes from 8k_earth_nightmap.jpg (its base removed), averaged linearly to 4096 x 2048
(~10 km) and stored as the square root of it. Run after a change of the night map:

    python tools/night_light.py
"""
import pathlib
import numpy as np
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
TEX = pathlib.Path(__file__).resolve().parent.parent / "assets" / "textures"
a = np.asarray(Image.open(TEX / "8k_earth_nightmap.jpg").convert("RGB")).astype(np.float32) / 255.0
a = np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
lum = np.maximum(a - np.array([0.006, 0.006, 0.0132]), 0.0) @ np.array([0.2126, 0.7152, 0.0722])
h, w = lum.shape
lum = lum.reshape(h // 2, 2, w // 2, 2).mean((1, 3))
Image.fromarray(np.rint(np.sqrt(np.clip(lum, 0.0, 1.0)) * 255.0).astype(np.uint8)).save(TEX / "night_light.png", optimize=True)
print("night_light.png", lum.shape, (TEX / "night_light.png").stat().st_size // 1024, "KB")
