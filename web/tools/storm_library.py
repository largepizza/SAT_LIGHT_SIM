#!/usr/bin/env python3
"""The recorded storms for the browser: python web/tools/storm_library.py <build dir>   (web/tools/build.py runs it)

assets/storms/storms.slib (tools/storm_bake; generated, not in git) holds every key frame at three levels: 192, 96 and 48
voxels a side. The finest is 82 % of its 109 MB and does not shrink any further, and the pack has no room for it: the browser
gets the other two. Written into <build dir>/storms: the library in the same format, with length 0 for what is left out
(SatelliteSimStormVol.cpp's `finest`), and storms.slib.head, its list of storms alone, which the app reads at its start.
"""
import json
import os
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LEFT_OUT = 1        # levels, from the finest


def main():
    src, out = os.path.join(ROOT, "assets", "storms", "storms.slib"), os.path.join(os.path.abspath(sys.argv[1]), "storms", "storms.slib")
    if not os.path.exists(src):
        print("storms: assets/storms/storms.slib is missing (tools/storm_bake makes it): the storms' older shapes will draw")
        return 0
    if os.path.exists(out + ".head") and min(map(os.path.getmtime, (out, out + ".head"))) > max(map(os.path.getmtime, (src, __file__))):
        return 0
    with open(src, "rb") as f:
        raw = f.read()
    magic, ver, n = struct.unpack("<4sII", raw[:12])
    assert magic == b"SLIB" and ver == 1, src
    head, base, data = json.loads(raw[12:12 + n]), 12 + n, []
    at = 0
    for s in head["storms"]:
        d0, a0 = base + s["data"][0], at
        for q in s["frames"]:
            for k, (off, size) in enumerate(q["blob"]):     # margin and motion of the finest level, then of the next
                if k < 2 * LEFT_OUT:
                    size = 0
                data.append(raw[d0 + off:d0 + off + size])
                q["blob"][k] = [at - a0, size]
                at += size
        s["data"] = [a0, at - a0]
    text = json.dumps(head, separators=(",", ":")).encode()
    text = struct.pack("<4sII", magic, ver, len(text)) + text
    os.makedirs(os.path.dirname(out), exist_ok=True)
    for path, parts in ((out, [text] + data), (out + ".head", [text])):
        with open(path, "wb") as f:
            f.writelines(parts)
    print(f"storms: {len(raw) / 1e6:.0f} MB -> {os.path.getsize(out) / 1e6:.1f} MB, {len(data) // 6} frames without their finest level")
    return 0


if __name__ == "__main__":
    sys.exit(main())
