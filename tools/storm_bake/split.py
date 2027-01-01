#!/usr/bin/env python3
"""The recorded storms for git: python tools/storm_bake/split.py

assets/storms/storms.slib (bake.py; 109 MB, not in git, for GitHub takes no file over 100 MB) -> data/storms/storms.slib.part0..
and its SHA-256. cmake/JoinStorms.cmake puts them together in a fresh clone. Run it after every new bake that is to ship.
"""
import glob
import hashlib
import os

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
PART = 40_000_000


def main():
    with open(os.path.join(ROOT, "assets", "storms", "storms.slib"), "rb") as f:
        raw = f.read()
    out = os.path.join(ROOT, "data", "storms", "storms.slib")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    for p in glob.glob(out + ".part*"):
        os.remove(p)
    for i in range(0, len(raw), PART):
        with open(f"{out}.part{i // PART}", "wb") as f:
            f.write(raw[i:i + PART])
    with open(out + ".sha256", "w") as f:
        f.write(hashlib.sha256(raw).hexdigest())
    print(f"split: {len(raw) / 1e6:.0f} MB into {(len(raw) + PART - 1) // PART} parts")


if __name__ == "__main__":
    main()
