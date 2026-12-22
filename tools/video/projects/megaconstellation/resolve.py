"""The rough cut and the clip library as FCPXML timelines for DaVinci Resolve (File > Import > Timeline).

    python resolve.py          # check every shot against its footage, then write both timelines and captions.srt

Output: tools/video/out/megaconstellation/resolve/{megaconstellation_v4,december_library}.fcpxml, captions.srt and years.srt.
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


YEARS = (2026, 2028, 2029, 2031, 2032, 2034, 2037, 2039, 2040)
EDIT = [
    # I. 2040 (bars 0-12): the finished swarm at dusk, wide and still
    S("07_20-11-35", 12, 1.0, note="dusk, the swarm over the coast lights"),
    S("15_20-01-40", 12, 1.0, note="the swarm over a red horizon"),
    S("07_20-09-53", 16, 0.5, note="the lattice at dusk"),
    D("ring_dots", 8, 60, "a still, narrow frame: the dots are rings of ten"),
    # II. The clusters (12-40): up to one satellite, its ring, the shell
    D("street_to_satellite", 24, 60, "one move from a mountain valley to one satellite"),
    S("10_18-35-02", 8, 46.7, note="LEO: a ring of ten against the Milky Way, hundreds more behind it"),
    S("21_20-04-52", 16, 15.0, 7.0, note="once round the Earth beside one satellite"),
    S("21_19-41-10", 8, 14.0, note="looking along the rings: they fan out"),
    S("21_20-04-13", 8, 2.0, note="clusters over the airglow"),
    D("ring_to_shell", 32, 40, "one satellite, its ring, the shell; the camera comes to rest before the cut"),
    S("19_12-45-31", 8, 2.0, note="high orbit: the lattice standing on the Earth"),
    S("21_19-45-23", 8, 2.0, note="the shell over the terminator"),
    # III. Reflect (40-64): from orbit, from the air, from the ground
    S("13_20-48-34", 8, 0.9, note="ORBIT a train of mirrors over the limb"),
    S("21_20-02-24", 4, 0.2, note="ORBIT one mirror against the sunrise"),
    S("21_19-54-53", 8, 8.7, note="AIR two trains above the clouds, on the cymbals"),
    S("07_19-52-58", 4, 5.9, note="AIR a mirror comes up over a city (the beam glitches are all before 3.7 s)"),
    S("16_18-37-09", 8, 2.2, note="AIR a train switches on"),
    S("13_20-54-29", 4, 0.8, note="AIR flying through the lit spot"),
    S("21_20-01-50", 4, 3.0, note="ORBIT the glint"),
    S("13_20-59-07", 4, 3.0, note="GROUND noon at midnight"),
    S("21_19-54-24", 8, 0.3, note="AIR over a city in daylight at night"),
    S("21_19-56-20", 8, 1.0, note="GROUND mirrors arriving over a city"),
    S("21_15-13-36", 8, 13.0, note="GROUND two sites at dusk"),
    S("13_20-59-31", 8, 1.0, note="GROUND two trains, one lit field"),
    S("11_17-51-44", 8, 0.5, note="GROUND the brightest site, on the cymbals"),
    S("06_21-49-51", 4, 6.0, note="GROUND"),
    S("16_22-44-56", 8, 0.1, note="GROUND a train at dusk; a rocket climbs under it"),
    # IV. What it takes to put them there (64-75): the pulse starts on bar 64
    S("19_11-43-01", 8, 5.65, 2.0, note="ignition on the downbeat"),
    S("16_20-43-40", 4, 0.1, note="riding with it"),
    S("20_23-16-50", 8, 12.0, 2.5, note="staging, on the loudest swell so far"),
    D("launches_dawn", 8, 210, "one launch after another over the Gulf at dawn, 240x, on the range-safety schedule"),
    S("16_20-46-05", 4, 7.0, note="the next one, at night"),
    S("21_00-11-15", 4, 1.0, 4.0, note="and another"),
    S("15_19-34-53", 8, 72.0, note="a ship dispensing satellites"),
    # V. How the sky filled up (75-83): one frame, year by year, faster and faster into the storm
    *[D(f"trail_{y}_balanced", 8 if y == 2040 else 3, 0, f"{y}: same camera, same exposure (photo mode video)") for y in YEARS],
    # VI. The Sun's Fury (83-90.5)
    S("16_22-53-50", 8, 0.5, note="GROUND the storm arrives on the swell"),
    S("21_15-20-01", 4, 4.0, note="GROUND the comet beside the red aurora"),
    S("16_23-00-39", 4, 1.0, note="GROUND aurora over a city"),
    S("16_22-50-09", 4, 3.0, note="tumbling through the aurora"),
    S("16_22-55-09", 4, 14.5, note="GROUND satellites flashing through the aurora as they tumble"),
    S("21_15-09-08", 6, 2.0, note="rings of satellites over the red aurora"),
    # VII. Collisions (90.5-103): the impact lands on the bar named; no two neighbours from the same kind of place
    S("16_18-23-17", 8, 0.887, note="SPACE impact on bar 91"),
    D("sky_hits_close", 6, 20, "GROUND hits through a long lens, the first half a beat before bar 93"),
    S("16_22-56-56", 6, 4.633, note="SPACE, far off, above the aurora: impact on bar 94.5"),
    D("engineering_hit", 5.5, 40, "SPACE a monochrome camera on the next satellite: impact on bar 96, real time"),
    D("second_hit", 4, 60, "SPACE impact on bar 97, real time"),
    D("sky_hits_wide", 8.5, 40, "GROUND the lake of the buildup: a hit on every beat from bar 98"),
    D("tracker_hit", 6, 40, "GROUND a ring of ten through an 8-inch telescope: impact on bar 100.5, real time"),
    D("the_chain", 6, 60, "SPACE one after another"),
    # VIII. The debris field (103-114)
    S("07_20-52-50", 16, 1.0, note="star trails, every fragment's orbit"),
    D("river_forwards", 16, 60, "the debris river: 07_21-00-09 without its paused start, played backwards so time runs forwards"),
    S("17_18-06-06", 12, 1.5, note="breaking up over the horizon"),
    # IX. It stays up (114-131)
    S("19_12-48-31", 8, 4.0, note="flares over the city lights"),
    S("07_21-05-56", 12, 7.0, 1.5, note="sunrise through the shell"),
    S("07_20-44-39", 12, 74.0, 2.0),
    D("after", 12, 60, "the camera of the buildup, June 2042"),
    S("07_21-04-20", 24, 23.0, note="the last of the Sun"),
]
# lane, first beat, last beat, text. Lane 1 = narration, in the lower third; lane 2 = the year, at the top. Every line is under 540 of
# the 1920 pixels, so both survive a centre crop to 9:16 (608 pixels wide) and to anything wider.
CAPTIONS = [
    (1, 1.5, 10.5, "2040"),
    (1, 13, 23, "Every planned satellite\nmegaconstellation\nhas been completed."),
    (1, 25, 39, "In November 2026, the FCC\nauthorized up to one million\nStarmind space datacenter\nsatellites."),
    *[(2, 300 + 3 * i, 300 + 3 * i + (8 if y == 2040 else 3), str(y)) for i, y in enumerate(YEARS)],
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


def fit_of(p):                          # a sim shot's format and transform, by its size: 1080p, the app's 1008-line window, or 720p
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=width,height", "-of", "csv=p=0", p], capture_output=True, text=True, check=True)
    w, h = map(int, r.stdout.strip().strip(",").split(","))
    return ("r3", "") if w == 1280 else ("r1", "") if h == 1080 else ("r2", FILL)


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
            attr = {"video": 'hasVideo="1" format="r2"', "draft": f'hasVideo="1" format="{fit_of(p)[0]}"' if kind == "draft" else "",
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
            size, y = ("42", -30) if lane == 1 else ("64", 38)      # y: percent of the frame's height above the middle
            if text == "2040" and lane == 1:
                size = "96"
            out.append(f'<title name={quoteattr(text.replace(chr(10), " "))} lane="{lane}" ref="r9" offset="{t(start + f0 - first)}" start="0s" duration="{t(f1 - f0)}">'
                       f'<text><text-style ref="ts{k}">{escape(text)}</text-style></text>'
                       f'<text-style-def id="ts{k}"><text-style font="Segoe UI" fontFace="Light" fontSize="{size}" fontColor="1 1 1 1" alignment="center"/></text-style-def><adjust-transform position="0 {y}"/></title>')
    return "".join(out)


def srt(name, lane):
    c = lambda b: (lambda ms: f"{ms // 3600000:02}:{ms // 60000 % 60:02}:{ms // 1000 % 60:02},{ms % 1000:03}")(round((LEAD + b * BEAT) / FPS * 1000))
    p = os.path.join(OUT, name + ".srt")
    with open(p, "w", encoding="utf-8") as f:
        f.write("\n".join(f"{i + 1}\n{c(b0)} --> {c(b1)}\n{text}\n" for i, (_, b0, b1, text) in enumerate(x for x in CAPTIONS if x[0] == lane)))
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
            a, (fmt, fit) = doc.asset(p, long, "draft"), fit_of(p)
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
            if 90.4 < bar < 102.9 and r["collision_fx"] == "old":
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
    print(f"{doc.write('megaconstellation_v4', spine, off)}\n  {len(EDIT)} shots, {off} frames = {off / 60:.2f} s ({(off - LEAD) / 160:g} bars)\n{srt('captions', 1)}\n{srt('years', 2)}")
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
    for y in YEARS:                         # the years with Starmind as filed: not in the cut, here to drag in
        p = os.path.join(DRAFT_DIR, f"draft_trail_{y}_unmitigated.mp4")
        total = frames_of(p)
        spine.append(f'<clip name="[unmitigated] trails {y}" offset="{t(off)}" start="0s" duration="{t(total)}" format="{fit_of(p)[0]}" tcFormat="NDF">'
                     f'<video ref="{doc.asset(p, total, "draft")}" offset="0s" start="0s" duration="{t(total)}"/></clip>')
        off += total
    print(f"{doc.write('december_library', spine, off)}\n  {len(spine)} clips, {off / 3600:.0f} min")


if __name__ == "__main__":
    rough()
    lib_timeline()
