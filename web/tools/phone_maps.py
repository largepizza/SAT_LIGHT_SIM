#!/usr/bin/env python3
"""The phone's own maps, made from the app's: python web/tools/phone_maps.py <build dir>   (web/tools/build.py runs it)

A phone's page has a small part of the phone's memory and a screen a thousand pixels wide, so it gets the maps one mip level
smaller (web/MOBILE.md, "Memory"). Same names, same formats, in two folders of the build that page/files.js lays over the
app's own files on a phone:

  phone/       for every phone. The block-compressed files are the app's own without their largest levels (no second encoding);
               the byte maps are averaged; the .jpg maps, which a device without BC reads, are resized.
  phone.astc/  the block-compressed files in ASTC 4x4, for a device that has ASTC and not BC. Made only where Arm's encoder
               is installed (pip install astc-encoder-py archspec); without it such a phone uses phone/'s .jpg maps.

Nothing here is committed: it follows from assets/textures. A file is made again when its source or this script is newer.
"""
import os
import struct
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
T = "assets/textures/"
# file -> levels left out (src/BcTexFormat.h's files)
BLOCKS = {"8k_earth_daymap.bc7": 1, "8k_earth_nightmap.bc7": 1, "8k_earth_clouds.bc4": 2, "city_day_detail.bc7": 1,
          "city_night_detail.bc7": 1, "terrain_materials.bc7": 1, "planet_maps.bc7": 1}
HALVES = {"milky_way_glow.r16f": 2, "moon_maps.rgba16f": 8}                       # file -> bytes a texel, one level less
PICTURES = {"8k_earth_daymap.jpg": (4096, 2048), "8k_earth_nightmap.jpg": (4096, 2048), "8k_earth_clouds.jpg": (2048, 1024),
            "city_day_detail.jpg": (1024, 1024), "city_night_detail.jpg": (1024, 1024),
            "8k_stars_milky_way.jpg": (2048, 1024)}                               # (its size must be milky_way_glow's)
BC7_UNORM, BC7_SRGB, BC4, ASTC_UNORM, ASTC_SRGB = 1, 2, 3, 4, 5                    # slbc::Format


def level_bytes(fmt, w, h, m):
    return ((max(1, w >> m) + 3) // 4) * ((max(1, h >> m) + 3) // 4) * (8 if fmt == BC4 else 16)


def read_blocks(src, skip):
    b = open(src, "rb").read()
    magic, ver, fmt, w, h, layers, mips, pw, ph, pc, size = struct.unpack("<4s9IQ", b[:48])
    assert magic == b"SLBC" and ver == 1, src
    at = 48 + pw * ph * pc
    head = b[48:at]
    at += sum(level_bytes(fmt, w, h, m) * layers for m in range(skip))
    return fmt, w >> skip, h >> skip, layers, mips - skip, (pw, ph, pc), head, b[at:]


def write_blocks(dst, fmt, w, h, layers, mips, prev, head, data):
    assert len(data) == sum(level_bytes(fmt, w, h, m) * layers for m in range(mips)), dst
    with open(dst, "wb") as f:
        f.write(struct.pack("<4s9IQ", b"SLBC", 1, fmt, w, h, layers, mips, *prev, len(data)) + head + data)


def blocks(src, dst, name):
    write_blocks(dst, *read_blocks(src, BLOCKS[name]))


def halves(src, dst, name):
    b = open(src, "rb").read()
    w, h, mips = struct.unpack("<3I", b[4:16])
    with open(dst, "wb") as f:
        f.write(b[:4] + struct.pack("<3I", w // 2, h // 2, mips - 1) + b[16 + w * h * HALVES[name]:])


def picture(src, dst, name):
    Image.open(src).convert("RGB").resize(PICTURES[name], Image.BOX).save(dst, quality=93)


def slr8(path):
    b = open(path, "rb").read()
    w, h, y0 = struct.unpack("<3I", b[4:16])
    return np.frombuffer(b, np.uint8, offset=16).reshape(-1, w), h, y0


def write_slr8(path, a, total, y0):
    with open(path, "wb") as f:
        f.write(b"SLR8" + struct.pack("<3I", a.shape[1], total, y0) + a.tobytes())


def elevation(srcs, dsts):
    a = np.concatenate([slr8(s)[0] for s in srcs])
    a = np.asarray(Image.fromarray(a).resize((7500, 3750), Image.BOX))
    write_slr8(dsts[0], a[:1875], 3750, 0)
    write_slr8(dsts[1], a[1875:], 3750, 1875)


def water(src, dst, name):
    a, _, _ = slr8(src)
    if name == "earth_water_level.r8":      # each water body's own level: no levels between two of them
        a = np.ascontiguousarray(a[::2, ::2])
    else:                                   # (the distance keeps its unit: texels of the full map)
        a = np.asarray(Image.fromarray(a).resize((a.shape[1] // 2, a.shape[0] // 2), Image.BOX))
    write_slr8(dst, a, a.shape[0], 0)


def astc(src, dst, name):
    import astc_encoder as ae
    fmt, w, h, layers, mips, prev, head, data = read_blocks(src, BLOCKS[name])
    srgb = fmt == BC7_SRGB
    cfg = ae.ASTCConfig(ae.ASTCProfile.LDR_SRGB if srgb else ae.ASTCProfile.LDR, 4, 4, 1, 60.0 if w <= 2048 else 30.0)
    ctx = ae.ASTCContext(cfg)
    swz = ae.ASTCSwizzle.from_str("RGBA")
    out, at = [], 0
    for m in range(mips):
        lw, lh, n = max(1, w >> m), max(1, h >> m), level_bytes(fmt, w, h, m)
        bw, bh = (lw + 3) // 4 * 4, (lh + 3) // 4 * 4
        for _ in range(layers):
            im = Image.frombytes("L" if fmt == BC4 else "RGBA", (bw, bh), data[at:at + n], "bcn", (4 if fmt == BC4 else 7,))
            at += n
            px = np.asarray(im.convert("RGBA"))[:lh, :lw]
            out.append(ctx.compress(ae.ASTCImage(ae.ASTCType.U8, lw, lh, data=np.ascontiguousarray(px).tobytes()), swz))
    write_blocks(dst, ASTC_SRGB if srgb else ASTC_UNORM, w, h, layers, mips, prev, head, b"".join(out))


def main():
    build = os.path.abspath(sys.argv[1])
    try:
        import astc_encoder  # noqa: F401
        have = True
    except ImportError:
        have = False
        print("phone maps: no ASTC encoder (pip install astc-encoder-py archspec): phones without BC textures take the .jpg maps")
    me = os.path.getmtime(os.path.abspath(__file__))
    jobs = []

    def job(folder, fn, names):
        srcs = [os.path.join(ROOT, T + n) for n in names]
        dsts = [os.path.join(build, folder, T + n) for n in names]
        if not all(os.path.exists(s) for s in srcs):
            print("phone maps: missing", names)
            return
        newest = max([me] + [os.path.getmtime(s) for s in srcs])
        if all(os.path.exists(d) and os.path.getmtime(d) >= newest for d in dsts):
            return
        os.makedirs(os.path.dirname(dsts[0]), exist_ok=True)

        def run():
            tmp = [d + ".part" for d in dsts]
            fn(srcs, tmp) if len(names) > 1 else fn(srcs[0], tmp[0], names[0])
            for t, d in zip(tmp, dsts):
                os.replace(t, d)
            return folder + "/" + names[0]
        jobs.append(run)

    def save_picture(s, d, n):          # (Pillow takes the format from the name)
        picture(s, d + ".jpg", n)
        os.replace(d + ".jpg", d)

    for n in BLOCKS:
        job("phone", blocks, [n])
        if have:
            job("phone.astc", astc, [n])
    for n in HALVES:
        job("phone", halves, [n])
    for n in PICTURES:
        job("phone", save_picture, [n])
    for n in ("earth_water_sdf.r8", "earth_water_level.r8"):
        job("phone", water, [n])
    job("phone", elevation, ["earth_elevation_0.r8", "earth_elevation_1.r8"])
    with ThreadPoolExecutor(4) as pool:
        for name in pool.map(lambda r: r(), jobs):
            print("phone maps:", name)


if __name__ == "__main__":
    main()
