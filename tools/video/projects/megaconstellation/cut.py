"""Music-synced cut of real-time recordings (user_data/videos) to fuse_upwell_merge.mp3.

    python cut.py shots              # render every shot that changed (cached in tools/video/out/megaconstellation)
    python cut.py preview            # shots + a 960x540 cut
    python cut.py final              # shots + the 1080p60 cut -> user_data/videos/megaconstellation.mp4
    python cut.py list               # the edit as a table: time, bar, clip, source range

The track is 90 BPM: at 60 fps a beat is 40 frames and a bar 160. Its swells start at bar 4 and every 8 bars after
(4, 12, 20 ... 124), loudest at 68 and 76. Every length below is in BEATS, so an edit stays on the grid.
Zooms are done here, per frame, with sub-pixel cubic sampling: z0 -> z1 around a centre given as a fraction of the
source picture. (The source is 1920x1008; z = 1 is the widest 16:9 crop of it.)
"""
import hashlib, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, *[".."] * 4))
VID = os.path.join(REPO, "user_data", "videos")
OUT = os.path.join(REPO, "tools", "video", "out", "megaconstellation")
MUSIC = os.path.join(VID, "fuse_upwell_merge.mp3")
FPS, BEAT, LEAD = 60, 40, 2          # LEAD: the first beat is 0.04 s into the file


def S(clip, beats, ss, speed=1.0, z=(1.0, 1.0), c=(.5, .5), c1=None, x=0, lift=1.0, flash=0, ease="lin", note=""):
    """x: dissolve from the previous shot, in beats (0 = hard cut). lift: gamma. flash: white-in frames."""
    return dict(clip=clip, beats=beats, ss=ss, speed=speed, z=z, c=c, c1=c1 or c, x=x, lift=lift, flash=flash,
                ease=ease, note=note)


EDIT = [
    # I. Starmind (bars 0-20)
    S("07_20-11-35", 16, 3.0, z=(1.0, 1.40), c=(.60, .40), lift=1.15, note="dusk, the swarm over the coast lights"),
    S("11_12-15-52", 16, 5.0, z=(1.45, 1.0), c=(.52, .38), x=3, lift=1.1, note="city grid under the shells"),
    S("07_21-29-52", 12, 5.0, z=(1.0, 1.30), c=(.52, .38), x=2, note="through a hole in the clouds"),
    S("15_20-03-29", 8, 2.5, z=(1.35, 1.10), c=(.52, .50), x=2, lift=1.1, note="shell rows over the city edge"),
    S("11_18-12-51", 12, 1.6, z=(1.0, 1.20), c=(.62, .50), x=2, lift=1.2, note="the fan, a flare and a reentry"),
    S("11_18-43-25", 16, 2.0, 1.6, z=(1.10, 1.0), c=(.52, .50), x=2, lift=1.1, note="pulling out over the night side"),
    # II. Reflect (20-36)
    S("07_19-52-58", 12, 0.45, z=(1.0, 1.25), c=(.52, .55), x=1, note="one mirror over a city"),
    S("13_20-59-31", 8, 1.0, z=(1.25, 1.0), c=(.55, .50), x=1, note="two trains, one lit field"),
    S("07_19-58-09", 12, 2.0, 1.5, z=(1.0, 1.25), c=(.55, .50), x=2, note="beam and shells"),
    S("13_20-54-29", 12, 0.8, z=(1.0, 1.0), x=2, note="flying through the lit spot"),
    S("16_18-37-09", 8, 2.2, z=(1.0, 1.10), c=(.60, .35), x=2, note="a train switches on"),
    S("10_17-59-29", 12, 2.6, z=(1.0, 1.25), c=(.48, .35), x=2, note="daylight through the clouds, at night"),
    # III. Out to orbit (36-44)
    S("11_18-44-10", 16, 1.2, 1.75, x=2, note="city lights to the whole Earth in one move"),
    S("19_12-45-31", 8, 3.0, z=(1.40, 1.0), c=(.55, .50), x=2, note="the shells from above"),
    S("19_18-40-06", 4, 2.0, z=(1.0, 1.10), c=(.45, .50), x=2, note="planes crossing"),
    S("15_19-34-53", 4, 74.0, z=(1.25, 1.10), c=(.52, .60), x=2, note="a ship dispensing satellites"),
    # IV. What it takes to put them there (44-60)
    S("19_11-43-01", 12, 5.65, 2.0, z=(1.35, 1.0), c=(.50, .75), note="ignition on the downbeat"),
    S("16_22-28-12", 8, 7.6, z=(1.0, 1.15), c=(.50, .55), note="dusk launch"),
    S("16_22-35-03", 4, 0.36, z=(1.0, 1.0), note="through the deck"),
    S("20_23-16-50", 8, 12.0, 2.5, z=(1.38, 1.55), c=(.52, .33), note="staging"),
    S("13_01-17-14", 8, 8.0, 4.0, z=(1.0, 1.12), c=(.55, .45), note="plume over plume"),
    S("20_00-05-41", 8, 36.0, 8.0, z=(1.0, 1.10), c=(.50, .45), note="one launch after another"),
    S("21_00-11-15", 8, 1.0, 4.0, z=(1.0, 1.15), c=(.50, .60), note="and another"),
    S("16_22-35-56", 4, 9.0, z=(1.0, 1.12), c=(.50, .50), note="exhaust of a fleet"),
    S("16_22-37-04", 4, 2.0, 2.0, z=(1.0, 1.15), c=(.45, .45), note="the same from orbit"),
    # V. The bright sites (60-68)
    S("11_17-56-42", 8, 2.0, z=(1.0, 1.25), c=(.45, .50), flash=6, note="night clouds lit from orbit"),
    S("13_20-59-07", 4, 3.0, z=(1.0, 1.12), c=(.50, .45), note="noon at midnight"),
    S("20_23-40-39", 4, 3.0, z=(1.10, 1.30), c=(.45, .45)),
    S("07_19-58-45", 4, 0.0, z=(1.0, 1.15), c=(.45, .40)),
    S("06_21-49-51", 4, 6.0, z=(1.20, 1.0), c=(.50, .50)),
    S("07_21-22-01", 4, 1.2, z=(1.0, 1.0)),
    S("07_21-20-42", 4, 1.0, z=(1.0, 1.60), c=(.58, .50), ease="in", note="into the brightest site"),
    # VI. The Sun's Fury (68-75.5)
    S("16_22-53-50", 8, 0.5, z=(1.0, 1.15), c=(.60, .50), flash=24, note="the storm arrives on the loudest swell"),
    S("07_20-40-23", 4, 2.0, z=(1.10, 1.25), c=(.65, .40)),
    S("16_22-53-26", 4, 2.0, z=(1.0, 1.12), c=(.45, .40)),
    S("16_22-50-09", 4, 3.0, z=(1.10, 1.20), c=(.48, .55), note="tumbling through the aurora"),
    S("16_22-52-28", 4, 3.6, z=(1.0, 1.15), c=(.50, .50)),
    S("07_20-43-27", 6, 24.0, 1.8, note="pulling out of a red sky"),
    # VII. Collisions: each enters shortly before its impact, which lands on a downbeat (76, 78, 80, 82, 84, 86, 87, 88)
    S("16_18-23-17", 8, 0.887, z=(1.05, 1.40), c=(.62, .45), note="impact at bar 76"),
    S("16_18-25-05", 8, 1.067, z=(1.0, 1.25), c=(.65, .50), note="bar 78"),
    S("11_18-57-31", 8, 0.447, z=(1.35, 1.75), c=(.50, .45), note="bar 80"),
    S("11_18-54-24", 8, 1.867, z=(1.30, 1.65), c=(.48, .55), note="bar 82"),
    S("15_20-17-13", 8, 3.967, z=(1.20, 1.60), c=(.50, .45), note="bar 84"),
    S("15_20-17-56", 1.5, 2.0, z=(1.05, 1.15), c=(.35, .50), note="a mirror, for a beat and a half"),
    S("19_12-47-01", 2.5, 0.167, z=(1.15, 1.40), c=(.50, .50), note="bar 86"),
    S("11_18-52-28", 4, 3.067, z=(1.0, 1.15), c=(.45, .50), note="bar 87"),
    S("11_18-53-07", 6, 5.217, z=(1.10, 1.40), c=(.50, .50), note="bar 88"),
    # VIII. The field (89-100)
    S("15_20-04-42", 12, 29.8, z=(1.0, 1.25), c=(.50, .45), x=1, note="clouds of fragments"),
    S("07_20-52-50", 8, 1.0, z=(1.0, 1.12), c=(.50, .50), x=1, note="every fragment's orbit"),
    S("07_20-54-17", 8, 22.0, 4.0, z=(1.0, 1.15), c=(.45, .60), x=2, note="flash after flash at dusk"),
    S("07_21-00-09", 16, 5.0, z=(1.0, 1.30), c=(.55, .45), x=2, lift=1.1, note="the debris river"),
    # IX. It comes down, and it stays up (100-131)
    S("17_18-06-06", 12, 1.5, z=(1.0, 1.25), c=(.50, .45), x=2, note="breaking up over the horizon"),
    S("13_01-21-04", 8, 28.0, 2.0, z=(1.0, 1.15), c=(.55, .45), x=1),
    S("13_20-41-29", 4, 5.0, z=(1.0, 1.10), c=(.50, .45), x=1),
    S("13_20-48-34", 8, 0.6, z=(1.0, 1.15), c=(.50, .55), x=1),
    S("07_21-05-56", 16, 7.0, 1.5, z=(1.0, 1.0), x=2, lift=1.15, note="sunrise through the shell"),
    S("07_20-44-39", 16, 74.0, 2.0, z=(1.0, 1.15), c=(.40, .50), x=3, lift=1.35),
    S("11_18-32-52", 8, 0.5, z=(1.20, 1.05), c=(.48, .55), x=1, lift=1.1),
    S("19_12-46-07", 16, 8.0, z=(1.0, 1.15), c=(.50, .60), x=2, lift=1.2, note="one more streak"),
    S("19_19-39-48", 8, 0.4, z=(1.15, 1.0), c=(.45, .50), x=1, lift=1.15, note="Earth in its ring"),
    S("07_21-04-20", 28, 23.0, z=(1.25, 1.0), c=(.50, .45), x=3, note="the last of the Sun"),
]
FADE_IN, FADE_OUT = 150, 420         # frames


def src(clip):
    return os.path.join(VID, f"satlight_2026-12-{clip}.mp4")


def plan():
    t = LEAD
    for i, s in enumerate(EDIT):
        s["i"], s["start"], s["n"] = i, t if i else 0, round(s["beats"] * BEAT) + (0 if i else LEAD)
        s["head"] = s["x"] * BEAT // 2
        s["tail"] = EDIT[i + 1]["x"] * BEAT // 2 if i + 1 < len(EDIT) else 0
        s["frames"] = s["head"] + s["n"] + s["tail"]
        t = s["start"] + s["n"]
        s["a"] = s["ss"] - s["head"] / FPS * s["speed"]
        s["b"] = s["a"] + s["frames"] / FPS * s["speed"]
    return t


def shot(s):
    n, z0, z1 = s["frames"], *s["z"]
    u = f"(on/{n - 1})"
    u = {"lin": u, "in": f"pow({u}\\,2.2)", "inout": f"({u}*{u}*(3-2*{u}))"}[s["ease"]]
    if z1 < z0:
        u = f"min(1\\,{u})"          # the filter sees a few frames past the end; z < 1 has no rectangle
    # rectangle in the source, placed in a 1920x1080 frame whose top 1008 rows are the picture
    q = round(z1 / z0, 6)
    q += 1e-6 * (z0 * q < 1)
    z = f"({z0}*pow({q:.6f}\\,{u}))"
    w, h = f"(1792/{z})", f"(1008/{z})"
    cx = f"(1920*({s['c'][0]}+({s['c1'][0] - s['c'][0]:.5f})*{u}))"
    cy = f"(1008*({s['c'][1]}+({s['c1'][1] - s['c'][1]:.5f})*{u}))"
    x0, y0 = f"clip({cx}-{w}/2\\,0\\,1920-{w})", f"clip({cy}-{h}/2\\,0\\,1008-{h})"
    x1, y1 = f"{x0}+{w}", f"{y0}+{h}"
    vf = []
    k = min(8, round(s["speed"]))
    if k > 1:
        vf.append(f"tmix=frames={k}")                      # speed-ups keep their motion blur
    vf += [f"setpts=(PTS-STARTPTS)/{s['speed']}", f"fps={FPS}", "pad=1920:1080:0:0",
           f"perspective=x0='{x0}':y0='{y0}':x1='{x1}':y1='{y0}':x2='{x0}':y2='{y1}':x3='{x1}':y3='{y1}'"
           ":interpolation=cubic:sense=source:eval=frame"]
    if s["lift"] != 1:
        vf.append(f"eq=gamma={s['lift']}")
    if s["flash"]:
        vf.append(f"fade=t=in:s=0:n={s['flash']}:color=white")
    vf += [f"trim=end_frame={n}", "setsar=1", "format=yuv420p"]
    cmd = ["-ss", f"{s['a']:.4f}", "-t", f"{s['b'] - s['a'] + .3:.4f}", "-i", src(s["clip"]), "-an", "-vf", ",".join(vf),
           "-c:v", "libx264", "-preset", "veryfast", "-crf", "11"]
    key = hashlib.md5(" ".join(cmd).encode()).hexdigest()[:10]
    s["file"] = os.path.join(OUT, "shots", f"{s['clip']}_{key}.mp4")
    if not os.path.exists(s["file"]):
        tmp = s["file"] + ".tmp.mp4"
        r = subprocess.run(["ffmpeg", "-v", "error", "-y", "-threads", "4", *cmd, tmp], capture_output=True, text=True)
        if r.returncode:
            return f"{s['clip']}: {r.stderr[-600:]}"
        os.replace(tmp, s["file"])
    got = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=nb_frames", "-of",
                          "csv=p=0", s["file"]], capture_output=True, text=True).stdout.strip()
    return None if got == str(n) else f"{s['clip']}: {got} frames, wanted {n}"


def part(k, shots, total, size, enc):
    """One run of shots between hard cuts, as a finished silent file (the parts are concatenated without re-encoding)."""
    ins, fc, prev, done = [], [], None, 0
    for i, s in enumerate(shots):
        ins += ["-i", s["file"]]
        fc.append(f"[{i}:v]settb=1/60,setpts=N[v{i}]")
        if prev is None:
            prev, done = f"v{i}", s["frames"]
        elif s["x"]:
            d = s["x"] * BEAT
            fc.append(f"[{prev}][v{i}]xfade=transition=fade:duration={d / FPS:.6f}:offset={(done - d) / FPS:.6f}[j{i}]")
            prev, done = f"j{i}", done - d + s["frames"]
        else:
            fc.append(f"[{prev}][v{i}]concat=n=2:v=1:a=0,settb=1/60[j{i}]")
            prev, done = f"j{i}", done + s["frames"]
    first, last = shots[0], shots[-1]
    assert done == last["start"] + last["n"] - first["start"], (k, done)
    fx = []
    if first["start"] == 0:
        fx.append(f"fade=t=in:s=0:n={FADE_IN}")
    if last["start"] + last["n"] == total:
        fx.append(f"fade=t=out:s={done - FADE_OUT}:n={FADE_OUT}")
    if size:
        fx.append(f"scale={size}")
    fc.append(f"[{prev}]{','.join(fx + ['format=yuv420p'])}[v]")
    dst = os.path.join(OUT, f"part{k}.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", *ins, "-filter_complex", ";".join(fc), "-map", "[v]", *enc, dst], check=True)
    return dst


def join(total, dst, size=None, enc=()):
    cuts = [s["i"] for s in EDIT if s["i"] and not s["x"]]
    at = [min(cuts, key=lambda i: abs(EDIT[i]["start"] - total * f)) for f in (.34, .68)]
    runs = [EDIT[a:b] for a, b in zip([0, *at], [*at, len(EDIT)])]
    with ThreadPoolExecutor(3) as ex:
        parts = list(ex.map(lambda kr: part(*kr, total, size, enc), enumerate(runs)))
    lst = os.path.join(OUT, "parts.txt")
    with open(lst, "w") as f:
        f.writelines(f"file '{p.replace(os.sep, '/')}'\n" for p in parts)
    sec = total / FPS
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "concat", "-safe", "0", "-i", lst, "-i", MUSIC, "-map", "0:v", "-map",
                    "1:a", "-c:v", "copy", "-af", f"atrim=0:{sec:.4f},afade=t=out:st={sec - 5:.3f}:d=5", "-c:a", "aac",
                    "-b:a", "256k", "-movflags", "+faststart", dst], check=True)
    print(dst)


def main():
    what = sys.argv[1] if len(sys.argv) > 1 else "list"
    total = plan()
    dur = lambda s: float(subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0",
                                          src(s["clip"])], capture_output=True, text=True).stdout or 0)
    with ThreadPoolExecutor(8) as ex:
        D = list(ex.map(dur, EDIT))
    bad = [f"{s['clip']}: needs {s['a']:.2f}-{s['b']:.2f} of {d:.2f}" for s, d in zip(EDIT, D)
           if s["a"] < -1e-6 or s["b"] > d - .03]
    if what == "list" or bad:
        for s in EDIT:
            t = s["start"] / FPS
            print(f"{int(t // 60)}:{t % 60:05.2f}  bar {(s['start'] - LEAD) / 160 if s['i'] else 0:6.1f}  {s['clip']}  "
                  f"{s['a']:6.1f}-{s['b']:6.1f}  x{s['speed']:g}  {s['note']}")
        print("total", total / FPS, "s", *bad, sep="\n")
        return bool(bad)
    os.makedirs(os.path.join(OUT, "shots"), exist_ok=True)
    with ThreadPoolExecutor(4) as ex:
        err = [e for e in ex.map(shot, EDIT) if e]
    if err:
        print(*err, sep="\n")
        return 1
    print(len(EDIT), "shots ready")
    if what == "preview":
        join(total, os.path.join(OUT, "preview.mp4"), "960:540", ["-c:v", "libx264", "-preset", "veryfast", "-crf", "23"])
    elif what == "final":
        join(total, os.path.join(VID, "megaconstellation.mp4"), None,
             ["-c:v", "libx264", "-preset", "medium", "-crf", "17", "-profile:v", "high", "-color_primaries", "bt709",
              "-color_trc", "bt709", "-colorspace", "bt709"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
