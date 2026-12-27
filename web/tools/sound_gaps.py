#!/usr/bin/env python3
"""Gaps and replayed pieces in what a page played: python web/tools/sound_gaps.py <out dir of run.js --probe> [from s] [to s] [--wav file]

A gap is a run of at least 1 ms of exact zeros between two sounds (sound that only is quiet is not exactly zero). A long
one (3 s and more) is a pause of the program, or the page hidden, and is named by itself. Times are of the recording.
Replayed: pieces of 128 samples that are bit for bit one of the last two seconds. A ScriptProcessorNode whose callback comes late does not
fall silent: Chrome plays its two old buffers again, and what the callback then brings is written over or never heard.
"""
import glob
import os
import sys
import wave

import numpy as np


def main():
    a = [x for x in sys.argv[1:] if not x.startswith("--")]
    out = sys.argv[sys.argv.index("--wav") + 1] if "--wav" in sys.argv else None
    a = [x for x in a if x != out]
    parts = sorted(glob.glob(os.path.join(a[0], "sound", "*.f32")))
    if not parts:
        sys.exit("no recording")
    sr = int(parts[0].rsplit("_", 1)[1][:-4])
    x = np.concatenate([np.fromfile(p, "<f4") for p in parts])
    lo, hi = float(a[1]) if len(a) > 1 else 0, float(a[2]) if len(a) > 2 else len(x) / sr
    x = x[int(lo * sr):int(hi * sr)]
    if out:
        with wave.open(out, "wb") as w:
            w.setnchannels(1), w.setsampwidth(2), w.setframerate(sr)
            w.writeframes((np.clip(x, -1, 1) * 32767).astype("<i2").tobytes())
    z = np.concatenate([[False], x == 0, [False]])
    d = np.diff(z.astype(np.int8))
    s, e = np.flatnonzero(d == 1), np.flatnonzero(d == -1)
    inside = (s > 0) & (e < len(x)) & (e - s >= sr // 1000)
    s, n = s[inside] / sr, (e - s)[inside] / sr
    short, long = n < 3, n >= 3
    t = len(x) / sr
    rms = 20 * np.log10(np.sqrt(np.mean(x ** 2)) + 1e-9)
    print(f"{t:.1f} s at {sr} Hz, {rms:.1f} dB: {short.sum()} gaps, {n[short].sum() * 1000:.0f} ms in all "
          f"({100 * n[short].sum() / t:.1f} %), the longest {n[short].max() * 1000 if short.any() else 0:.0f} ms")
    for p, k in list(zip(s[short], n[short]))[:12]:
        print(f"  gap at {p + lo:.2f} s, {k * 1000:.0f} ms")
    for p, k in zip(s[long], n[long]):
        print(f"  quiet from {p + lo:.1f} s for {k:.1f} s")
    q = x[:len(x) // 128 * 128].reshape(-1, 128)
    seen, old, starts = {}, 0, []
    for i, row in enumerate(q):
        if not row.any():
            continue
        h = row.tobytes()
        if i - seen.get(h, -10 ** 9) < 2 * sr // 128:
            old += 1
            if not starts or i - starts[-1][1] > 1:
                starts.append([i, i])
            starts[-1][1] = i
        seen[h] = i
    print(f"  replayed: {len(starts)} times, {old * 128 / sr * 1000:.0f} ms in all ({100 * old * 128 / sr / t:.1f} %), "
          f"the longest {max((b - a + 1 for a, b in starts), default=0) * 128 / sr * 1000:.0f} ms")
    print("  replays in each 10 s:", " ".join(map(str, np.histogram([a * 128 / sr for a, _ in starts], np.arange(0, t + 10, 10))[0])))
    per = np.histogram(s[short], np.arange(0, t + 10, 10))[0]
    print("  gaps in each 10 s:", " ".join(map(str, per)))


if __name__ == "__main__":
    main()
