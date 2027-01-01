#!/usr/bin/env python3
"""Make the folder to publish: python web/tools/pack.py <build dir> <out dir> [--zip]

A static site: the page, the program and the app's files. Files that shrink are stored deflated (the page unpacks them, so
any host will do) and split into parts of at most 20 MB (some hosts stop at 25). Deflated without gzip's header: a host that
recognises gzip (itch.io) would have the browser unpack them, and the page would then unpack them again. files.json holds,
per file, [size, deflated 0|1, parts, checksum]; the checksum is of the stored bytes and in each address, so a browser may
keep what it fetched for ever. Files already in the out folder are kept if their source has not changed: a second pack takes
seconds. Files in <out dir>/files that are no longer the app's go. --zip also writes <out dir>.zip, what itch.io takes; the
last line says whether the folder is within its limits. The host must send
Cross-Origin-Opener-Policy: same-origin and Cross-Origin-Embedder-Policy: require-corp (threads need them).
"""
import json
import os
import shutil
import sys
import zipfile
import zlib
from concurrent.futures import ProcessPoolExecutor

PART = 20 << 20
HERE = os.path.dirname(os.path.abspath(__file__))
LOCAL_ONLY = ("test_noise/", "test_files/")
# The maps are there as BC (the app's own), as ASTC one level smaller (phone.astc/: web/tools/phone_maps.py, with its encoder
# installed) and as small pictures (phone/*.jpg, 4 MB) for a device with neither. Left out where all three are: the full
# pictures (31 MB), and the phone's BC files (17 MB): a phone without ASTC takes the app's own.
BLOCKS = {"8k_earth_daymap.jpg": "bc7", "8k_earth_nightmap.jpg": "bc7", "8k_earth_clouds.jpg": "bc4", "city_day_detail.jpg": "bc7",
          "city_night_detail.jpg": "bc7", "planet_maps.rgba8": "bc7"}
FORMAT = "deflate-raw"                                                      # another one here packs everything anew
ITCH_MB, ITCH_FILES, ITCH_FILE_MB, ITCH_PATH = 500, 1000, 200, 240          # https://itch.io/docs/creators/html5


def pack(job):
    name, src, dst = job
    with open(src, "rb") as f:
        raw = f.read()
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    z = c.compress(raw) + c.flush()
    small = len(z) < 0.94 * len(raw)
    data = z if small else raw
    crc = f"{zlib.crc32(data):08x}"
    parts = max(1, -(-len(data) // PART))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    for i in range(parts):
        with open(dst + (f".{i}" if parts > 1 else ""), "wb") as f:
            f.write(data[i * PART:(i + 1) * PART])
    return name, [len(raw), int(small), parts, crc]


def stored(name, entry):
    return [f"files/{name}" + (f".{i}" if entry[2] > 1 else "") for i in range(entry[2])]


def main():
    build, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    with open(os.path.join(build, "sources.json")) as f:
        sources = {k: v for k, v in json.load(f).items() if not k.startswith(LOCAL_ONLY)}
    for f, ext in BLOCKS.items():
        other = "assets/textures/" + f.rsplit(".", 1)[0] + "." + ext
        if other in sources and "phone.astc/" + other in sources:
            sources.pop("assets/textures/" + f, None)
    for k in [k for k in sources if k.startswith("phone.astc/")]:
        sources.pop("phone/" + k[len("phone.astc/"):], None)
    if not any(k.startswith("phone.astc/") for k in sources):
        print("pack: STOPPED: the build has no maps in ASTC (phone.astc/), the ones nearly every phone takes. pip install astc-encoder-py archspec,\n"
              "      then web/tools/build.py --only files. --test packs without them: over itch.io's size, and plain pictures for phones without BC.")
        if "--test" not in sys.argv:
            return 1
    if "model_bake_cache.bin" not in sources:
        print("pack: STOPPED: the build has no baked satellite models: every first start would spend 16 s making them. Copy model_bake_cache.bin from\n"
              "      beside a desktop build's exe (it is written at that build's first start) into", build, "\n      then web/tools/build.py --only files. --test packs without it.")
        if "--test" not in sys.argv:
            return 1
    if "assets/storms/storms.slib" not in sources:
        print("pack: STOPPED: the build has no recorded storms: the storms' older, simpler shapes would draw. Put storms.slib (made by tools/storm_bake, not in git)\n"
              "      into assets/storms, then web/tools/build.py --only files. --test packs without it.")
        if "--test" not in sys.argv:
            return 1
    if not any(k.startswith("kessler_prebake/") for k in sources):
        print("pack: STOPPED: no Sun's Fury for the browser's roster (data/kessler_web): a visitor's machine would compute the cascade. python tools/make_kessler_prebake.py --web")
        if "--test" not in sys.argv:
            return 1
    if not os.path.exists(os.path.join(HERE, "..", "fonts", "ui.ttf")):
        print("pack: web/fonts/ui.ttf is missing. The font lent for local tests must not be published.")
        if "--test" not in sys.argv:
            return 1
    os.makedirs(out, exist_ok=True)
    stamp_file, stamps, old = os.path.join(out, "..", os.path.basename(out) + ".stamps.json"), {}, {}
    if os.path.exists(stamp_file) and os.path.exists(os.path.join(out, "files.json")):
        with open(stamp_file) as f:
            stamps = json.load(f)
        if stamps.pop("format", "") != FORMAT:
            stamps = {}
        with open(os.path.join(out, "files.json")) as f:
            old = json.load(f)
    index, jobs, now = {}, [], {}
    for name, src in sorted(sources.items()):
        st = os.stat(src)
        now[name] = [st.st_size, st.st_mtime_ns]
        dst = os.path.join(out, "files", *name.split("/"))
        if stamps.get(name) == now[name] and name in old and all(os.path.exists(os.path.join(out, p)) for p in stored(name, old[name])):
            index[name] = old[name]
        else:
            jobs.append((name, src, dst))
    # biggest first, so that the workers finish together
    jobs.sort(key=lambda j: -os.path.getsize(j[1]))
    with ProcessPoolExecutor(min(6, os.cpu_count() or 4)) as ex:
        for name, entry in ex.map(pack, jobs):
            index[name] = entry
    keep = {os.path.normpath(os.path.join(out, p)) for name, entry in index.items() for p in stored(name, entry)}
    for d, _, fs in os.walk(os.path.join(out, "files")):
        for f in fs:
            if os.path.normpath(os.path.join(d, f)) not in keep:
                os.remove(os.path.join(d, f))
    for f in ("index.html", "again.html", "boot.js", "diag.js", "exports.js", "isolate.js", "warm.json", "first.json", "earthtest.js", "hazelab.js", "sound.js", "earthtest.json"):
        shutil.copyfile(os.path.join(HERE, "..", "page", f), os.path.join(out, f))
    # what Cloudflare Pages and Netlify read; on a host without headers the page adds them itself (page/isolate.js)
    with open(os.path.join(out, "_headers"), "w", newline="\n") as f:
        f.write("/*\n  Cross-Origin-Opener-Policy: same-origin\n  Cross-Origin-Embedder-Policy: require-corp\n"
                "/again.html\n  Cross-Origin-Opener-Policy: unsafe-none\n  Cross-Origin-Embedder-Policy: unsafe-none\n"      # (web/MOBILE.md; joined to the above by a comma it is no policy, which is the same)
                "/files/*\n  Cache-Control: public, max-age=31536000, immutable\n")
    # the program goes as it is: hosts compress .wasm themselves, and only a plain one keeps its compiled code in the
    # browser's cache between visits
    for f in ("satlightsim.js", "satlightsim.wasm"):
        shutil.copyfile(os.path.join(build, f), os.path.join(out, f))
    with open(os.path.join(out, "files.json"), "w", newline="\n") as f:
        json.dump(dict(sorted(index.items())), f, separators=(",", ":"))
    with open(stamp_file, "w") as f:
        json.dump({"format": FORMAT, **now}, f)
    site = sorted(os.path.relpath(os.path.join(d, f), out).replace("\\", "/") for d, _, fs in os.walk(out) for f in fs)
    size = {p: os.path.getsize(os.path.join(out, p)) for p in site}
    total = sum(size.values())
    print(f"pack: {len(index)} files, {len(jobs)} packed now, {total / 1e6:.0f} MB in {out} "
          f"({sum(e[0] for e in index.values()) / 1e6:.0f} MB unpacked)")
    if "--zip" in sys.argv:
        with zipfile.ZipFile(out + ".zip", "w", zipfile.ZIP_STORED) as z:      # nothing left to gain: the files are packed
            for p in site:
                z.write(os.path.join(out, p), p)
        print(f"pack: {out}.zip, {os.path.getsize(out + '.zip') / 1e6:.0f} MB")
    over = [s for bad, s in ((total > ITCH_MB * 1e6, "size"), (len(site) > ITCH_FILES, "number of files"),
                             (max(size.values()) > ITCH_FILE_MB * 1e6, "largest file"), (max(map(len, site)) > ITCH_PATH, "longest path")) if bad]
    print(f"pack: itch.io: {total / 1e6:.0f} of {ITCH_MB} MB, {len(site)} of {ITCH_FILES} files: " + ("TOO MUCH: " + ", ".join(over) if over else "fits"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
