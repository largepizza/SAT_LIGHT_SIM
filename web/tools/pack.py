#!/usr/bin/env python3
"""Make the folder to publish: python web/tools/pack.py <build dir> <out dir>

A static site: the page, the program and the app's files. Files that shrink are stored gzipped (the page unpacks them, so
any host will do) and split into parts of at most 20 MB (some hosts stop at 25). files.json then holds, per file,
[size, gzipped 0|1, parts, checksum]; the checksum is in each address, so a browser may keep what it fetched for ever.
Files already in the out folder with the right checksum are kept: a second pack takes seconds. The host must send
Cross-Origin-Opener-Policy: same-origin and Cross-Origin-Embedder-Policy: require-corp (threads need them).
"""
import json
import os
import shutil
import sys
import zlib
from concurrent.futures import ProcessPoolExecutor

PART = 20 << 20
HERE = os.path.dirname(os.path.abspath(__file__))
LOCAL_ONLY = ("test_noise/",)


def pack(job):
    name, src, dst = job
    with open(src, "rb") as f:
        raw = f.read()
    crc = f"{zlib.crc32(raw):08x}"
    c = zlib.compressobj(9, zlib.DEFLATED, 31, 9)
    z = c.compress(raw) + c.flush()
    gz = len(z) < 0.94 * len(raw)
    data = z if gz else raw
    parts = max(1, -(-len(data) // PART))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    for i in range(parts):
        with open(dst + (f".{i}" if parts > 1 else ""), "wb") as f:
            f.write(data[i * PART:(i + 1) * PART])
    return name, [len(raw), int(gz), parts, crc], len(data)


def main():
    build, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    with open(os.path.join(build, "sources.json")) as f:
        sources = {k: v for k, v in json.load(f).items() if not k.startswith(LOCAL_ONLY)}
    if not os.path.exists(os.path.join(HERE, "..", "fonts", "ui.ttf")):
        print("pack: web/fonts/ui.ttf is missing. The font lent for local tests must not be published.")
        if "--test" not in sys.argv:
            return 1
    os.makedirs(out, exist_ok=True)
    stamp_file, stamps, old = os.path.join(out, "..", os.path.basename(out) + ".stamps.json"), {}, {}
    if os.path.exists(stamp_file) and os.path.exists(os.path.join(out, "files.json")):
        with open(stamp_file) as f:
            stamps = json.load(f)
        with open(os.path.join(out, "files.json")) as f:
            old = json.load(f)
    index, jobs, now, sent = {}, [], {}, 0
    for name, src in sorted(sources.items()):
        st = os.stat(src)
        now[name] = [st.st_size, st.st_mtime_ns]
        dst = os.path.join(out, "files", *name.split("/"))
        if stamps.get(name) == now[name] and name in old and os.path.exists(dst + (".0" if old[name][2] > 1 else "")):
            index[name] = old[name]
        else:
            jobs.append((name, src, dst))
    # biggest first, so that the workers finish together
    jobs.sort(key=lambda j: -os.path.getsize(j[1]))
    with ProcessPoolExecutor(min(6, os.cpu_count() or 4)) as ex:
        for name, entry, size in ex.map(pack, jobs):
            index[name] = entry
            sent += size
    for f in ("index.html", "boot.js", "exports.js", "isolate.js", "warm.json", "first.json"):
        shutil.copyfile(os.path.join(HERE, "..", "page", f), os.path.join(out, f))
    # what Cloudflare Pages and Netlify read; on a host without headers the page adds them itself (page/isolate.js)
    with open(os.path.join(out, "_headers"), "w", newline="\n") as f:
        f.write("/*\n  Cross-Origin-Opener-Policy: same-origin\n  Cross-Origin-Embedder-Policy: require-corp\n"
                "/files/*\n  Cache-Control: public, max-age=31536000, immutable\n")
    # the program goes as it is: hosts compress .wasm themselves, and only a plain one keeps its compiled code in the
    # browser's cache between visits
    for f in ("satlightsim.js", "satlightsim.wasm"):
        shutil.copyfile(os.path.join(build, f), os.path.join(out, f))
    with open(os.path.join(out, "files.json"), "w", newline="\n") as f:
        json.dump(dict(sorted(index.items())), f, separators=(",", ":"))
    with open(stamp_file, "w") as f:
        json.dump(now, f)
    total = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(out) for f in fs)
    print(f"pack: {len(index)} files, {len(jobs)} packed now, {total / 1e6:.0f} MB in {out} "
          f"({sum(e[0] for e in index.values()) / 1e6:.0f} MB unpacked)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
