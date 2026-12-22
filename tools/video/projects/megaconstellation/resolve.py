"""The rough cut and the clip library as FCPXML timelines for DaVinci Resolve (File > Import > Timeline).

    python resolve.py          # check every shot against its footage, then write both timelines and captions.srt

Output: tools/video/out/megaconstellation/resolve/{megaconstellation_v3,december_library}.fcpxml + captions.srt.
Clips are linked at full length, so every cut has its handles. Hard cuts only. The captions are titles on their own lanes, never in the
footage. The track is 90 BPM: 40 frames a beat, 160 a bar, 2 frames of lead-in. Lengths are in BEATS. There are no zooms: a move that
is not in a recording is shot in the sim (D, see PLAN.md for the script behind each).
"""
import csv, os, subprocess
from urllib.parse import quote
from xml.sax.saxutils import escape, quoteattr

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, *[".."] * 4))
VID = os.path.join(REPO, "user_data", "videos")
OUT = os.path.join(REPO, "tools", "video", "out", "megaconstellation", "resolve")
MUSIC = os.path.join(VID, "fuse_upwell_merge.mp3")
MUSIC_FRAMES = int(398.0 * 60)
FPS, BEAT, LEAD = 60, 40, 2
SWELLS = set(range(4, 125, 8))
# Shots made for this video in the sim, 1280x720 drafts
DRAFT_DIR = os.path.join(REPO, "tools", "video", "out", "megaconstellation", "sim_tests")


def S(clip, beats, ss, speed=1.0, note=""):         # a December recording, from second ss of it
    return dict(clip=clip, beats=beats, ss=ss, speed=speed, note=note)


def D(draft, beats, start, note=""):                # a shot made in the sim, from frame start of it
    return dict(draft=draft, beats=beats, start=start, note=note)


EDIT = [
    # I. 2040, then how it got there (0-20): all from the ground
    D("intro_evening", 8, 300, "the place and evening of the app's intro"),
    S("07_20-11-35", 8, 3.0, note="dusk, the swarm over the coast lights"),
    *[D(f"y{y}_lake", 4, 24, f"{y}: same camera, same stars") for y in (2026, 2028, 2029, 2031, 2032, 2034, 2037, 2039)],
    D("y2040_lake", 8, 20, "2040"),
    D("trails", 8, 0, "the same frame as one six-minute exposure (photo mode)"),
    D("patch_of_sky", 16, 60, "from 60 degrees down to one patch: points open into rings"),
    # II. Up (20-38): ground to satellite, low orbit, the whole shell, high orbit
    D("street_to_satellite", 24, 60, "one move from a mountain valley to one satellite"),
    S("10_18-35-02", 8, 46.7, note="LEO: a ring of ten against the Milky Way, hundreds more behind it"),
    D("ring_to_shell", 32, 40, "one satellite, its ring, the shell; the camera comes to rest before the cut"),
    S("19_12-45-31", 8, 2.0, note="high orbit: the lattice standing on the Earth"),
    # III. Reflect (38-44)
    S("07_19-52-58", 4, 5.9, note="a mirror comes up over a city (the beam glitches are all before 3.7 s)"),
    S("13_20-59-31", 8, 1.0, note="two trains, one lit field"),
    S("13_20-54-29", 4, 0.8, note="flying through the lit spot"),
    S("16_18-37-09", 8, 2.2, note="a train switches on"),
    # IV. What it takes to put them there (44-62)
    S("19_11-43-01", 12, 5.65, 2.0, note="ignition on the downbeat"),
    S("16_22-28-12", 8, 7.6, note="dusk launch"),
    S("20_23-16-50", 12, 12.0, 2.5, note="staging, stretched"),
    D("launches_west", 12, 100, "sixteen launches in 38 minutes, larger plume budget"),
    S("21_00-11-15", 8, 1.0, 4.0, note="and another"),
    D("launches_north", 4, 90, "the same evening from the south"),
    S("16_22-35-56", 4, 9.0, note="exhaust of a fleet"),
    S("16_22-37-04", 4, 2.0, 2.0, note="the same from orbit"),
    S("15_19-34-53", 8, 72.0, note="a ship dispensing satellites"),
    # V. The bright sites (62-68)
    S("07_19-58-09", 4, 4.0, note="one beam under the lattice"),
    S("13_20-59-07", 4, 3.0, note="noon at midnight"),
    S("20_23-40-39", 4, 3.0),
    S("07_19-58-45", 4, 0.0),
    S("06_21-49-51", 4, 6.0),
    S("07_21-20-42", 4, 1.0, note="mirrors still in formation, so probably before the storm"),
    # VI. The Sun's Fury (68-75.5)
    S("16_22-53-50", 8, 0.5, note="the storm arrives on the loudest swell"),
    S("21_15-20-01", 4, 4.0, note="the comet beside the red aurora"),
    S("21_15-09-08", 4, 2.0, note="rings of satellites over the red aurora"),
    S("16_22-50-09", 4, 3.0, note="tumbling through the aurora"),
    S("16_22-52-28", 4, 3.6),
    S("07_20-43-27", 6, 24.0, 1.8, note="pulling out of a red sky"),
    # VII. Collisions (75.5-89): the impact lands on the bar named
    S("16_18-23-17", 8, 0.887, note="impact on bar 76"),
    S("16_18-25-05", 8, 1.067, note="impact on bar 78"),
    S("21_15-10-59", 8, 1.65, note="impact on bar 80, rings in the background"),
    S("21_15-08-39", 8, 0.25, note="impact on bar 82"),
    D("the_hit", 5.5, 60, "impact on bar 84, real time"),
    D("second_hit", 4, 60, "impact on bar 85, real time"),
    S("19_12-47-01", 4.5, 0.267, note="impact on bar 86, soft"),
    D("the_chain", 8, 60, "hits on bars 87 and 88"),
    # VIII. The debris field (89-100)
    S("07_20-52-50", 16, 1.0, note="star trails, every fragment's orbit"),
    S("07_20-54-17", 8, 22.0, 4.0, note="flash after flash at dusk"),
    D("river_forwards", 20, 60, "the debris river: 07_21-00-09 without its paused start, played backwards so time runs forwards"),
    # IX. It comes down, and it stays up (100-131)
    S("17_18-06-06", 12, 1.5, note="breaking up over the horizon"),
    S("17_18-05-11", 8, 1.0, note="what is left of Reflect"),
    S("19_12-48-31", 12, 4.0, note="flares over the city lights"),
    S("07_21-05-56", 16, 7.0, 1.5, note="sunrise through the shell"),
    S("07_20-44-39", 16, 74.0, 2.0),
    D("after", 16, 60, "the camera of the buildup, June 2042"),
    S("19_18-38-47", 8, 10.0, note="a mirror adrift over the red limb"),
    S("16_18-33-07", 8, 0.6, note="Earth in its ring"),
    S("07_21-04-20", 28, 23.0, note="the last of the Sun"),
]
# lane, first beat, last beat, text. Lane 1 sits low in the frame, lane 2 (the year) in the bottom left corner.
CAPTIONS = [
    (1, 1.5, 7.5, "2040"),
    (1, 8.5, 15.5, "Every planned satellite megaconstellation\nhas been completed."),
    (1, 17, 30, "November 25, 2026. The FCC authorizes\nup to one million Starmind satellites."),
    (1, 33, 46, "Half must be in orbit by November 2038."),
    (1, 48.5, 55.5, "All of them by November 2040."),
    *[(2, 16 + 4 * i, 20 + 4 * i, str(y)) for i, y in enumerate((2026, 2028, 2029, 2031, 2032, 2034, 2037, 2039))],
]


def library():
    with open(os.path.join(HERE, "clip_dates.csv"), encoding="utf-8") as f:
        return {r["clip"]: r for r in csv.DictReader(f)}


def path_of(clip):
    return os.path.join(VID, f"satlight_2026-12-{clip}.mp4")


def url(p):
    return "file:///" + quote(p.replace("\\", "/"), safe="/:")


def t(frames):
    return f"{int(frames)}/60s" if frames else "0s"


def frames_of(p):
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=nb_frames", "-of", "csv=p=0", p],
                       capture_output=True, text=True, check=True)
    return int(r.stdout.strip().strip(","))


def size_of(p):
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=width", "-of", "csv=p=0", p], capture_output=True, text=True, check=True)
    return int(r.stdout.strip().strip(","))


def mark(name, note, start):
    return f'<marker start="{t(start)}" duration="1/60s" value={quoteattr(name)} note={quoteattr(note)}/>'


class Doc:
    def __init__(self):
        self.res, self.ids = [], {}
        self.res.append('<format id="r1" name="FFVideoFormat1080p60" frameDuration="1/60s" width="1920" height="1080"/>')
        self.res.append('<format id="r3" frameDuration="1/60s" width="1280" height="720"/>')
        self.res.append('<format id="r2" frameDuration="1/60s" width="1920" height="1008"/>')

    def asset(self, p, frames, kind):
        if p not in self.ids:
            i = self.ids[p] = f"a{len(self.ids) + 1}"
            attr = {"video": 'hasVideo="1" format="r2"', "draft": 'hasVideo="1" format="r3"',
                    "audio": 'hasAudio="1" audioSources="1" audioChannels="2" audioRate="48000"'}[kind]
            self.res.append(f'<asset id="{i}" name={quoteattr(os.path.basename(p))} start="0s" duration="{t(frames)}" {attr}>'
                            f'<media-rep kind="original-media" src={quoteattr(url(p))}/></asset>')
        return self.ids[p]

    def write(self, name, spine, frames):
        os.makedirs(OUT, exist_ok=True)
        p = os.path.join(OUT, name + ".fcpxml")
        with open(p, "w", encoding="utf-8") as f:
            f.write('<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE fcpxml>\n<fcpxml version="1.9">\n<resources>\n' + "\n".join(self.res) +
                    f'\n</resources>\n<library><event name={quoteattr(name)}><project name={quoteattr(name)}>\n'
                    f'<sequence format="r1" duration="{t(frames)}" tcStart="0s" tcFormat="NDF" audioLayout="stereo" audioRate="48k">\n<spine>\n'
                    + "\n".join(spine) + '\n</spine>\n</sequence>\n</project></event></library>\n</fcpxml>\n')
        return p


# 1920x1008 in a 1080 frame: fill the height, as in the first cut (7% off the sides, no other scaling)
FILL = '<adjust-transform scale="1.0714 1.0714"/>'


def clip_xml(doc, label, clip, total, off, dur, ss, speed, marks):
    a = doc.asset(path_of(clip), total, "video")
    start = round(ss * FPS / speed)
    long = int(total / speed)
    tm = "" if speed == 1 else (f'<timeMap><timept time="0s" value="0s" interp="linear"/>'
                                f'<timept time="{t(long)}" value="{t(total)}" interp="linear"/></timeMap>')
    return (f'<clip name={quoteattr(label)} offset="{t(off)}" start="{t(start)}" duration="{t(dur)}" format="r2" tcFormat="NDF">'
            f'{tm}{FILL}<video ref="{a}" offset="0s" start="0s" duration="{t(total)}"/>{marks}</clip>')


def titles(first, start, dur):
    """The captions that begin inside the shot covering frames first .. first + dur, as titles connected to it."""
    out = []
    for k, (lane, b0, b1, text) in enumerate(CAPTIONS):
        f0, f1 = (LEAD + round(b * BEAT) for b in (b0, b1))
        if first <= f0 < first + dur:
            size, pos, align = ("54", "0 -330", "center") if lane == 1 else ("40", "-760 -450", "left")
            if text == "2040":
                size, pos = "150", "0 0"
            out.append(f'<title name={quoteattr(text.replace(chr(10), " "))} lane="{lane}" ref="r9" offset="{t(start + f0 - first)}" start="0s" duration="{t(f1 - f0)}">'
                       f'<param name="Position" key="9999/999166631/999166633/1/100/101" value="{pos}"/>'
                       f'<text><text-style ref="ts{k}">{escape(text)}</text-style></text>'
                       f'<text-style-def id="ts{k}"><text-style font="Segoe UI" fontFace="Light" fontSize="{size}" fontColor="1 1 1 1" alignment="{align}"/></text-style-def></title>')
    return "".join(out)


def srt():
    c = lambda b: (lambda ms: f"{ms // 3600000:02}:{ms // 60000 % 60:02}:{ms // 1000 % 60:02},{ms % 1000:03}")(round((LEAD + b * BEAT) / FPS * 1000))
    p = os.path.join(OUT, "captions.srt")
    with open(p, "w", encoding="utf-8") as f:
        f.write("\n".join(f"{i + 1}\n{c(b0)} --> {c(b1)}\n{text}\n" for i, (_, b0, b1, text) in enumerate(x for x in CAPTIONS if x[0] == 1)))
    return p


def rough():
    lib, doc, spine, bad, flags = library(), Doc(), [], [], []
    doc.res.append('<effect id="r9" name="Basic Title" uid=".../Titles.localized/Bumper:Opener.localized/Basic Title.localized/Basic Title.moti"/>')
    lens = [round(s["beats"] * BEAT) + (LEAD if i == 0 else 0) for i, s in enumerate(EDIT)]
    off, storm_from = 0, next(i for i, s in enumerate(EDIT) if s.get("clip") == "16_22-53-50")
    for i, s in enumerate(EDIT):
        bar, dur = (off - LEAD) / 160 if i else 0, lens[i]
        if "draft" in s:
            p, st = os.path.join(DRAFT_DIR, f"draft_{s['draft']}.mp4"), s["start"]
            long = frames_of(p)
            if st + dur > long:
                bad.append(f"bar {bar:.2f} {s['draft']}: draft is {long} frames, needs {st + dur}")
            a, w = doc.asset(p, long, "draft"), size_of(p)
            fmt, fit = ("r2", FILL) if w == 1920 else ("r3", "")
            music = ""
            if i == 0:
                m = doc.asset(MUSIC, MUSIC_FRAMES, "audio")
                beats = "".join(mark(f"SWELL bar {b}" if b in SWELLS else f"bar {b}", "", LEAD + 160 * b) for b in range(132))
                music = (f'<clip name="fuse_upwell_merge" lane="-1" offset="{t(st)}" start="0s" duration="{t(sum(lens))}" tcFormat="NDF">'
                         f'<audio ref="{m}" offset="0s" start="0s" duration="{t(MUSIC_FRAMES)}" role="music"/>{beats}</clip>')
            spine.append(f'<clip name={quoteattr("SIM " + s["draft"] + ": " + s["note"])} offset="{t(off)}" start="{t(st)}" duration="{t(dur)}" format="{fmt}" tcFormat="NDF">'
                         f'{fit}<video ref="{a}" offset="0s" start="0s" duration="{t(long)}"/>{music}{titles(off, st, dur)}{mark(f"bar {bar:g}: {s['draft']}", s["note"], st)}</clip>')
        else:
            r = lib[s["clip"]]
            total = int(r["frames"])
            first, last = s["ss"] * 60, s["ss"] * 60 + dur * s["speed"]
            if first < 0 or last > total:
                bad.append(f"bar {bar:.2f} {s['clip']}: needs {first / 60:.2f}..{last / 60:.2f} s of {total / 60:.1f}")
            proven = r["confidence"] in ("high", "good")
            if proven and r["era"] != ("after Fury" if i >= storm_from else "before Fury"):
                bad.append(f"bar {bar:.2f} {s['clip']}: {r['era']}")
            if 75.4 < bar < 88.9 and r["collision_fx"] == "old":
                bad.append(f"bar {bar:.2f} {s['clip']}: old collision effects")
            era = r["era"] if proven else "ERA NOT PROVEN"
            if not proven:
                flags.append(f"bar {bar:.1f} {s['clip']} {s['note']}")
            st = round(s["ss"] * 60 / s["speed"])
            spine.append(clip_xml(doc, f"{s['clip']} {s['note']}".strip(), s["clip"], total, off, dur, s["ss"], s["speed"],
                                  titles(off, st, dur) + mark(f"bar {bar:g}: {s['note'] or s['clip']}", f"{era}. Sim date near {r['sim_date_before']} / {r['sim_date_after']}.", st)))
        off += dur
    if bad:
        raise SystemExit("PROBLEMS\n  " + "\n  ".join(bad))
    print(f"{doc.write('megaconstellation_v3', spine, off)}\n  {len(EDIT)} shots, {off} frames = {off / 60:.2f} s ({(off - LEAD) / 160:g} bars)\n{srt()}")
    print("  era not proven:\n    " + "\n    ".join(flags))


def lib_timeline():
    doc, spine, off = Doc(), [], 0
    rows = [r for r in library().values() if int(r["frames"]) >= 120]
    group = lambda r: r["era"] if r["confidence"] in ("high", "good") else "unsure"
    for era in ("before Fury", "after Fury", "unsure"):
        for r in (r for r in rows if group(r) == era):
            total = int(r["frames"])
            fx = " OLD COLLISION FX" if era == "after Fury" and r["collision_fx"] == "old" else ""
            spine.append(clip_xml(doc, f"[{era}] {r['clip']}{fx}", r["clip"], total, off, total, 0, 1,
                                  mark(f"{era}{fx}", f"Sim date {r['sim_date_before']} ({r['minutes_since']} min before), {r['sim_date_after']} ({r['minutes_until']} min after)", 0)))
            off += total
    print(f"{doc.write('december_library', spine, off)}\n  {len(spine)} clips, {off / 3600:.0f} min")


if __name__ == "__main__":
    rough()
    lib_timeline()
