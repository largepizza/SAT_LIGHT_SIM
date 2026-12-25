"""python web/tools/hazelab.py <log> [--ref <a PC's log>] [--out folder]: what ?lab=haze (page/hazelab.js) said, and the verdict.
python web/tools/hazelab.py --probe [view] [variant,...] > probe.js: the lab as one probe for the live link; its answer is a log too.

A log holds, per view and variant, slices of the haze volume as numbers. A clean slice is smooth: a tile is within a thousandth of
the mean of its neighbours. Rings make that some percent. The verdict is the first link that is uneven where the one before is
not. --ref compares every number with a PC's (the same screen size, 360x649@3, the same views). Pictures of the slices: --out."""
import base64
import collections
import os
import re
import sys
import zlib

import numpy as np

COLS, ROWS = 80, 90
CH = {"light": ["red", "green", "blue", "haze"], "shade": ["red", "green", "blue", "city"], "air": ["air column", "haze column", "green glow", "yellow glow"],
      "ray": ["dir x", "dir y", "dir z", "t closest"], "span": ["shadow from", "shadow to", "length", "start"], "norm": ["air", "haze", "-", "-"]}


def unpack(s):
    b = np.frombuffer(zlib.decompress(base64.b64decode(s)), np.uint8)
    n = len(b) // 3
    w = b[:n].astype(np.uint32) << 24 | b[n:2 * n].astype(np.uint32) << 16 | b[2 * n:].astype(np.uint32) << 8
    return w.view(np.float32).reshape(ROWS, COLS, 4)


def read(path):
    data, lines = collections.OrderedDict(), []
    for s in open(path, encoding="utf-8", errors="replace"):
        if m := re.search(r"HAZEDATA (\S+) (\S+) (\S+) (\S+)", s):
            data[m[1], m[2], m[3]] = unpack(m[4])
        elif m := re.search(r"HAZE (.*)", s):
            lines.append(m[1].rstrip())
    return data, lines


def uneven(a):      # the share of a tile's value by which it stands out of its neighbours, per channel (median, 95th percentile)
    out = []
    for c in range(4):
        v, r = a[..., c].astype(np.float64), []
        for x, y, z in ((v[:-2], v[1:-1], v[2:]), (v[:, :-2], v[:, 1:-1], v[:, 2:])):
            m = (abs(x) + 2 * abs(y) + abs(z)) / 4
            with np.errstate(all="ignore"):
                q = abs(x - 2 * y + z) / 2 / m
            r.append(q[np.isfinite(q)])
        r = np.concatenate(r)
        out.append((np.median(r), np.percentile(r, 95)) if len(r) else (0, 0))
    return out


def picture(a):
    a = np.nan_to_num(a[..., :3].astype(np.float64), posinf=0, neginf=0)
    lo, hi = np.percentile(a, 1, (0, 1)), np.percentile(a, 99, (0, 1))
    return (np.clip((a - lo) / np.maximum(hi - lo, 1e-30), 0, 1) * 255).astype(np.uint8)


def probe(args):
    here = os.path.dirname(os.path.abspath(__file__))
    js = open(os.path.join(here, "..", "page", "hazelab.js"), encoding="utf-8").read()
    js = js.replace("export default (device", "const make = (device").replace("export const", "const")
    names = f", {args[1].split(',')!r}" if len(args) > 1 else ""
    sys.stdout.write(js + f"""
const said = [], lab = window.hazeLab?.live || make(probe.device, s => said.push(s), probe);
if (window.hazeLab?.live) window.hazeLab.say(s => said.push(s));
lab.live = lab;
await lab.ramps(); await lab.run({(args[0] if args else 'live')!r}{names});
return said.join('\\n');""")


def main():
    args = sys.argv[1:]
    if args[:1] == ["--probe"]:
        return probe(args[1:])
    opt = {k: args[args.index(k) + 1] for k in ("--ref", "--out") if k in args}
    data, lines = read(args[0])
    ref = read(opt["--ref"])[0] if "--ref" in opt else {}
    for s in lines:
        if not re.search(r": uneven ", s):
            print(s[:400])
    print(f"\n{'view':8}{'variant':15}{'slice':9}{'uneven, % (median) per channel':38}" + ("off the PC's, % (median)" if ref else ""))
    bad, wrong = {}, {}     # (wrong: against the reference alone)
    for (at, what, name), a in data.items():
        u, off = uneven(a), ""
        b = ref.get((at, what, name))
        if b is not None:
            r = uneven(b)
            with np.errstate(all="ignore"):
                d = [float(np.nanmedian(np.where(abs(b[..., c]) > 0, abs(a[..., c] - b[..., c]) / abs(b[..., c]), np.nan))) if abs(b[..., c]).max() > 0 else float(abs(a[..., c]).max() > 0) for c in range(4)]
            off = " ".join(f"{100 * x:7.2f}" for x in d)
            bad[at, what, name] = [c for c in range(4) if u[c][0] > 0.004 and u[c][0] > 3 * r[c][0]]
            if not re.match("ray|span|norm", name):
                holes = [float(np.mean((a[..., c] == 0) & (abs(b[..., c]) > 1e-3 * abs(b[..., c]).max()))) if abs(b[..., c]).max() > 0 else 0 for c in range(4)]
                wrong[at, what, name] = [f"{CH[re.sub(chr(92) + 'd', '', name)][c]} " + (f"0 in {100 * holes[c]:.0f}% of the tiles" if holes[c] > 0.01 else f"off by {100 * d[c]:.1f}%")
                                         for c in range(4) if holes[c] > 0.01 or d[c] > 0.003]   # (an S22's right numbers: within 0.1%)
        else:
            bad[at, what, name] = [c for c in range(4) if u[c][0] > 0.02]
        print(f"{at:8}{what:15}{name:9}" + " ".join(f"{100 * m:8.3f}" for m, _ in u) + "   " + off
              + ("   UNEVEN: " + ", ".join(CH[re.sub(r"\d", "", name)][c] for c in bad[at, what, name]) if bad[at, what, name] else ""))
    if "--out" in opt:
        from PIL import Image
        os.makedirs(opt["--out"], exist_ok=True)
        for (at, what, name), a in data.items():
            Image.fromarray(picture(a)).resize((COLS * 4, ROWS * 4), 0).save(os.path.join(opt["--out"], f"{at}_{what}_{name}.png"))
    print()
    ramps = [s for s in lines if s.startswith("ramp") and not s.endswith(": ok")]
    if any(s.startswith("ramp") for s in lines):
        print("VERDICT ramp: " + ("THE TEXTURES: known numbers do not come back: " + "; ".join(s[5:].split(":")[0] for s in ramps) if ramps else "clean: every half float comes back"))
    for at in dict.fromkeys(k[0] for k in data):
        has = lambda what: any(v for k, v in bad.items() if k[0] == at and k[1] == what and not re.match("ray|span|norm", k[2]))
        ran = [w for w in dict.fromkeys(k[1] for k in data if k[0] == at) if w not in ("volume", "same", "scaled", "plain")]
        first = next((f"{n}: {', '.join(CH[n][c] for c in bad[at, 'plain', n])}" for n in ("ray", "span", "norm") if bad.get((at, "plain", n))), None)
        if not (has("volume") or has("same")):
            v = "clean: the volume is smooth"
        elif not has("plain"):
            v = "THE STORE OR THE COMPILER: a copy of the march into plain numbers is smooth, what the shader itself stores is not" + ("" if has("scaled") else "; x 64 they are smooth: SMALL half floats")
        else:
            cure = [w for w in ran if not has(w)]
            v = "THE MARCH: its own numbers are uneven" + (f"; already where it starts: {first}" if first else "") + (f"; smooth without: {', '.join(cure)}" if cure else "; no variant cures it")
        far = [f"{n} {x}" for w in ("same", "volume", "plain") for (k, what, n), l in wrong.items() if k == at and what == w for x in l]
        if v.startswith("clean") and far:
            v = "NOT THE PC'S NUMBERS: " + "; ".join(far[:4])
        print(f"VERDICT {at}: {v}" + ("" if ref or not v.startswith("clean") else " (compared with nothing: --ref <a PC's log of the same view>)"))


if __name__ == "__main__":
    sys.exit(main())
