"""The rough cut and the clip library as FCPXML timelines for DaVinci Resolve (File > Import > Timeline).

    python resolve.py          # check every shot against its footage, then write both timelines and captions.srt

Output: tools/video/out/megaconstellation/resolve/{megaconstellation_v5,december_library}.fcpxml, captions.srt and years.srt.
Clips are linked at full length, so every cut has its handles. Hard cuts only. The captions are titles on their own lanes, never in the
footage. The track is 90 BPM: 40 frames a beat, 160 a bar, 2 frames of lead-in. Lengths are in BEATS. There are no zooms: a move that
is not in a recording is shot in the sim (D, see PLAN.md for the script behind each).
"""
import csv, os, subprocess
from urllib.parse import quote
from xml.sax.saxutils import escape, quoteattr

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, *[".."] * 4))
# recordings and renders are untracked and live in the main checkout, also when this file is run from a worktree
DATA = REPO if os.path.isdir(os.path.join(REPO, "user_data", "videos")) else os.path.dirname(os.path.abspath(
    subprocess.run(["git", "-C", HERE, "rev-parse", "--path-format=absolute", "--git-common-dir"], capture_output=True, text=True).stdout.strip()))
VID = os.path.join(DATA, "user_data", "videos")
OUT = os.path.join(DATA, "tools", "video", "out", "megaconstellation", "resolve")
MUSIC = os.path.join(VID, "fuse_upwell_merge.mp3")
MUSIC_FRAMES = int(398.0 * 60)
FPS, BEAT, LEAD = 60, 40, 2
SWELLS = set(range(4, 125, 8))
# Shots made for this video in the sim
DRAFT_DIR = os.path.join(DATA, "tools", "video", "out", "megaconstellation", "sim_tests")


def S(clip, beats, ss, speed=1.0, note=""):         # a December recording, from second ss of it
    return dict(clip=clip, beats=beats, ss=ss, speed=speed, note=note)


def D(draft, beats, start, note=""):                # a shot made in the sim, from frame start of it
    return dict(draft=draft, beats=beats, start=start, note=note)


YEARS = (2026, 2028, 2029, 2031, 2032, 2034, 2037, 2039, 2040)
YEAR_BEATS = (2, 2, 2, 2, 3, 3, 3, 3, 8)              # every cut on a beat, 2040 on the swell of bar 76
EDIT = [
    # I. 2040 (bars 0-12): the finished swarm at dusk, wide and still, then what the dots are
    S("07_20-11-35", 12, 1.0, note="dusk, the swarm over the coast lights"),
    S("15_20-01-40", 12, 1.0, note="the swarm over a red horizon"),
    S("07_20-09-53", 8, 0.05, note="the lattice at dusk; the clock drops to 1x at 5.5 s, the shot ends before it"),
    D("ring_dots", 16, 60, "a still, narrow frame: the dots are rings of ten"),
    # II. Starmind (12-36): one satellite, its ring, once round, the shell
    D("street_to_satellite", 22, 60, "one move from a mountain valley to one satellite"),
    S("10_18-35-02", 10, 40.8, note="a ring of ten against the Milky Way (steady from 40.5 to 50 s; it reverses at 50.5)"),
    S("21_20-04-52", 16, 15.0, 7.0, note="once round the Earth beside one satellite"),
    S("21_20-04-13", 8, 2.0, note="clusters over the airglow"),
    S("21_19-45-23", 8, 2.0, note="the shell over the terminator"),
    D("ring_to_shell", 32, 40, "one satellite, its ring, the shell; the camera comes to rest before the cut"),
    # III. Reflect (36-64): one mirror, its beam, the place it lights, the turn to the next place, the flash on the way
    D("mirror_to_site", 32, 60, "ORBIT beside one mirror, then down its own beam to the ground: it lands on bar 44"),
    D("hami_out", 12, 60, "AIR the same place from outside, mirror after mirror: day in the middle of the night"),
    D("beams_exposure", 8, 60, "AIR one exposure of it (photo mode): each streak is a mirror swinging in, holding still on the site, and swinging away"),
    D("mirror_turn", 12, 36, "ORBIT a mirror turning to its next site"),
    S("21_20-01-50", 5, 3.32, note="ORBIT the flash as the beam passes, on bar 52"),
    S("07_19-52-58", 7, 4.0, note="AIR the same flash from the ground side: a mirror flares over a city"),
    S("21_19-56-20", 8, 1.0, note="GROUND mirrors arriving over a city"),
    S("13_20-59-07", 6, 3.0, note="GROUND noon at midnight"),
    S("06_21-49-51", 6, 5.45, note="GROUND trains overhead (5.4 to 10.0 s is free of hitches)"),
    S("11_17-51-44", 10, 0.5, note="GROUND the brightest site, on the cymbals"),
    S("16_22-44-56", 6, 1.2, note="GROUND a train at dusk; a rocket climbs under it"),
    # IV. What it takes to keep them there (64-71): the pulse starts on bar 64
    S("19_11-43-01", 8, 5.65, 2.0, note="ignition on the downbeat"),
    S("16_20-43-40", 4, 0.1, note="riding with it"),
    S("21_00-11-15", 4, 1.0, 4.0, note="and another behind it"),
    D("launches_dawn", 8, 210, "one launch after another over the Gulf at dawn, 240x, on the loudest swell so far"),
    S("15_19-34-53", 4, 72.0, note="a ship dispensing satellites"),
    # V. How the sky filled up (71-78): one frame, year by year; 2040 lands on the swell of bar 76
    *[D(f"trail_{y}_balanced", n, 0, f"{y}: same camera, same exposure (photo mode video)") for y, n in zip(YEARS, YEAR_BEATS)],
    # VI. The omen (78-84): the Sun
    D("eclipse_wide", 6, 40, "totality over the sea off Somalia, 30 April 2041: the light goes out; the cut comes in totality"),
    D("eclipse_comet", 8, 205, "from totality to the Sun coming back: the corona and the Great Comet in one exposure"),
    D("sunspot_turn", 10, 60, "the largest group on record comes round to face the Earth"),
    # VII. The Sun's Fury (84-91)
    S("16_22-53-50", 8, 0.5, note="GROUND the storm arrives on the swell"),
    S("21_15-20-01", 4, 4.0, note="GROUND the comet beside the red aurora"),
    S("16_23-00-39", 4, 1.0, note="GROUND aurora over a city"),
    S("16_22-50-09", 4, 3.0, note="tumbling through the aurora"),
    S("16_22-55-09", 4, 14.5, note="GROUND satellites flashing through the aurora as they tumble"),
    S("21_15-09-08", 5, 2.0, note="rings of satellites over the red aurora"),
    # VIII. Collisions (91-103.5): the first impact lands on the swell of bar 92
    D("earth_hit_day", 6, 0, "SPACE through the next satellite's camera (photo mode), real time: impact on bar 92"),
    D("sky_hits_close", 7, 20, "GROUND hits through a long lens"),
    D("engineering_hit", 6, 40, "SPACE a monochrome camera on the next satellite, real time"),
    S("16_22-56-56", 6, 4.633, note="SPACE, far off, above the aurora"),
    D("sky_hits_wide", 8, 40, "GROUND the lake: a hit on every beat"),
    D("tracker_hit", 6, 40, "GROUND a ring of ten through an 8-inch telescope: impact on bar 100, real time"),
    D("second_hit", 4, 0, "SPACE real time: the impact is frame 80, on the third beat"),
    D("the_chain", 6, 60, "SPACE one after another"),
    # IX. The debris field (103.5-116)
    S("07_20-52-50", 9.5, 1.1, note="star trails, every fragment's orbit (they are switched off at 7.8 s)"),
    S("17_18-06-06", 8.5, 1.5, note="breaking up over the horizon"),
    D("river_forwards", 16, 60, "the debris river, on the swell of bar 108: 07_21-00-09 without its paused start, played so that time runs forwards"),
    D("debris_lake", 16, 0, "the lake again, one exposure (photo mode) five days in: every line is a satellite or a piece of one"),
    # X. It stays up (116-131)
    D("sunrise_shell", 11, 0, "17 August 2041: half are gone, and their dust lights up around the Earth; the cut comes as the Sun breaks out"),
    S("07_20-44-39", 9, 73.0, 2.0, note="the shell over the night side"),
    D("last_sun", 24, 60, "the same evening from 24,000 km; the Sun comes out on the last swell, bar 124"),
    D("after", 16, 60, "the camera of the buildup, June 2042"),
]
# lane, first beat, last beat, text. Lane 1 = narration, in the lower third; lane 2 = the year, at the top. Every line is under 540 of
# the 1920 pixels, so both survive a centre crop to 9:16 (608 pixels wide) and to anything wider. Every number is the sim's own
# (PLAN.md, "Where the captions' numbers come from").
CAPTIONS = [
    (1, 1.5, 10.5, "2040"),
    (1, 13, 23, "Every planned satellite\nmegaconstellation\nhad been completed."),
    (1, 25, 34, "In November 2026, the FCC\nauthorized up to one million\nStarmind space datacenter\nsatellites."),
    (1, 37, 46, "They flew in rings of ten."),
    (1, 71.5, 79, "Each ring circled the Earth\nevery 105 minutes."),
    (1, 132.5, 142, "996,780 of them\nwere in orbit."),
    (1, 145.5, 152.5, "5,000 more satellites\nwere mirrors."),
    (1, 154, 162, "Each one turned sunlight\nonto a place in the dark."),
    (1, 177.5, 186.5, "This was night\nin the Gobi Desert."),
    (1, 197.5, 206.5, "Then they turned\nto the next site,", "low"),
    (1, 209, 219, "and their beams swept\neverything in between.", "bold"),
    (1, 240.5, 248.5, "Together they turned\nnight into day.", "low"),
    (1, 250.5, 255.5, "Every one of them\noutshone the full Moon."),
    (1, 264.5, 274.5, "In one week of January 2041,\n264 Starships launched\nto keep them all flying."),
    (1, 285, 299, "The same lake,\none exposure a year."),
    (1, 314.4, 317.9, "On April 30, 2041,\nthe Moon covered the Sun."),
    (1, 319, 325, "It uncovered a comet.", "low"),
    (1, 327, 335, "The largest sunspots on record\nturned toward the Earth."),
    (1, 337.5, 343.5, "May 29, 2041"),
    (1, 348.5, 357.5, "The storm left thousands\nof satellites adrift."),
    (1, 359.3, 363.9, "The first collision came\n21 minutes later."),
    (1, 415, 422.5, "Within a week, 48,000\nsatellites were dead."),
    (1, 424.5, 431, "Some of the wreckage fell."),
    (1, 449, 461, "The rest filled the sky."),
    (1, 465, 475, "By August, half of them\nhad been destroyed."),
    (1, 497.5, 506, "Their dust glowed\nat every sunrise."),
    (1, 508.5, 511.5, "June 2042"),
    (1, 512, 516, "The sky looked empty."),
    (1, 517, 523, "3.5 million large pieces\nwere still up there."),
    *[(2, 284 + sum(YEAR_BEATS[:i]), 284 + sum(YEAR_BEATS[:i + 1]), str(y), "bold") for i, y in enumerate(YEARS)],
]


# The second timeline: what photo mode can do, one instrument after another
PHOTO_MUSIC_BAR = 64                                  # the track from its pulse on
PHOTO = [
    D("trail_2040_unmitigated", 8, 0, "Lake Wakatipu, 14 mm"),
    D("orion", 8, 0, "a 135 mm lens on a tracking mount: 640 exposures of 4 s"),
    D("rubin", 8, 0, "a survey telescope, one 30 s visit after another"),
    D("moon_ring", 8, 0, "an 8-inch telescope in real time: earthshine, and satellites passing"),
    D("beams_exposure", 8, 60, "the Gobi site"),
    D("climb", 8, 40, "tracking camera, 1.1 degrees"),
    D("ship", 16, 80, "the same camera on a ship coming home, 2x"),
    D("deploy", 8, 60, "an engineering camera beside an upper stage, 4x"),
    D("sunspot_close", 8, 30, "the group that let go of the Fury, through a solar filter"),
    D("eclipse_wide", 10, 0, "a 14 mm lens over the sea: the light goes out and comes back"),
    D("eclipse_comet", 10, 110, "totality and the Great Comet"),
    D("orbit_trails", 9, 0, "from beside the International Space Station: stars above, cities below"),
    D("engineering_hit", 7, 0, "the camera on the next satellite, real time; impact on bar 92"),
    D("earth_hit", 6, 0, "the same hit from above it"),
    D("tracker_hit", 8, 0, "from the ground, 8-inch telescope, real time"),
    D("debris_lake", 17, 0, "the lake five days later"),
]
PHOTO_CAPTIONS = [
    (1, 0.5, 6.5, "One exposure.\nLake Wakatipu, 2040", "bold"),
    (1, 8.5, 14, "The Orion Nebula,\n40 minutes, 135 mm", "bold"),
    (1, 17, 23, "A survey telescope,\n30 seconds a frame"),
    (1, 25, 31, "The Moon through an\n8-inch telescope", "bold"),
    (1, 33, 39, "Mirrors over the Gobi,\nthree minutes", "bold"),
    (1, 41, 47, "A tracking camera,\n14 km from the pad", "black"),
    (1, 49, 57, "And on the way home", "black"),
    (1, 65, 71, "An engineering camera\nin orbit", "black"),
    (1, 73, 79, "A sunspot group\nthrough a solar filter", "black"),
    (1, 83.4, 87.2, "A total eclipse, 14 mm"),
    (1, 93, 99, "The Great Comet of 2041", "low"),
    (1, 100.2, 103.5, "Six minutes from the\nInternational Space Station", "bold"),
    (1, 131.5, 142, "One exposure.\nThe same lake, June 2041"),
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


def fit_of(p):                          # a sim shot's format and transform, by its size: every one fills the 1080 lines
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "stream=width,height", "-of", "csv=p=0", p], capture_output=True, text=True, check=True)
    w, h = map(int, r.stdout.strip().strip(",").split(","))
    fmt = {720: "r3", 1080: "r1", 1072: "r4", 1008: "r2"}[h]
    return fmt, "" if w * 9 == h * 16 else f'<adjust-transform scale="{w * 9 / 16 / h:.4f} {w * 9 / 16 / h:.4f}"/>'


def mark(name, note, start):
    return f'<marker start="{t(start)}" duration="1/60s" value={quoteattr(name)} note={quoteattr(note)}/>'


class Doc:
    def __init__(self):
        self.res, self.ids = [], {}
        self.res.append('<format id="r1" name="FFVideoFormat1080p60" frameDuration="1/60s" width="1920" height="1080"/>')
        self.res.append('<format id="r3" frameDuration="1/60s" width="1280" height="720"/>')
        self.res.append('<format id="r4" frameDuration="1/60s" width="1920" height="1072"/>')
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


def titles(first, start, dur, caps=None):
    """The captions that begin inside the shot covering frames first .. first + dur, as titles connected to it."""
    out = []
    for k, (lane, b0, b1, text, *look) in enumerate(CAPTIONS if caps is None else caps):      # look: "black" on a bright picture, "bold" on a busy one, "low" under something in the lower third
        f0, f1 = (LEAD + round(b * BEAT) for b in (b0, b1))
        if first <= f0 < first + dur:
            size, y = ("42", -30) if lane == 1 else ("64", 38)      # y: percent of the frame's height above the middle
            if "low" in look:
                y = -42
            if text == "2040" and lane == 1:
                size = "96"
            out.append(f'<title name={quoteattr(text.replace(chr(10), " "))} lane="{lane}" ref="r9" offset="{t(start + f0 - first)}" start="0s" duration="{t(f1 - f0)}">'
                       f'<text><text-style ref="ts{k}">{escape(text)}</text-style></text>'
                       f'<text-style-def id="ts{k}"><text-style font="Segoe UI" fontFace="{"Semibold" if {"bold", "black"} & set(look) else "Light"}" fontSize="{size}" fontColor="{"0 0 0 1" if "black" in look else "1 1 1 1"}" alignment="center"/></text-style-def><adjust-transform position="0 {y}"/></title>')
    return "".join(out)


def srt(name, lane):
    c = lambda b: (lambda ms: f"{ms // 3600000:02}:{ms // 60000 % 60:02}:{ms // 1000 % 60:02},{ms % 1000:03}")(round((LEAD + b * BEAT) / FPS * 1000))
    p = os.path.join(OUT, name + ".srt")
    with open(p, "w", encoding="utf-8") as f:
        f.write("\n".join(f"{i + 1}\n{c(b0)} --> {c(b1)}\n{text}\n" for i, (_, b0, b1, text, *_look) in enumerate(x for x in CAPTIONS if x[0] == lane)))
    return p


def cut(name, EDIT, CAPTIONS, music_from=0):          # music_from: the bar of the track the timeline starts on
    lib, doc, spine, bad, flags = library(), Doc(), [], [], []
    doc.res.append('<effect id="r9" name="Basic Title" uid=".../Titles.localized/Bumper:Opener.localized/Basic Title.localized/Basic Title.moti"/>')
    lens = [round(s["beats"] * BEAT) + (LEAD if i == 0 else 0) for i, s in enumerate(EDIT)]
    off, storm_from = 0, next((i for i, s in enumerate(EDIT) if s.get("clip") == "16_22-53-50"), None)
    for i, s in enumerate(EDIT):
        bar, dur = (off - LEAD) / 160 if i else 0, lens[i]

        def music(st):                  # the track hangs under the first shot, on whose clock its offset is
            if i:
                return ""
            m, m0 = doc.asset(MUSIC, MUSIC_FRAMES, "audio"), 160 * music_from
            beats = "".join(mark(f"SWELL bar {b}" if b in SWELLS else f"bar {b}", "", LEAD + 160 * b) for b in range(132))
            return (f'<clip name="fuse_upwell_merge" lane="-1" offset="{t(st)}" start="{t(m0)}" duration="{t(min(sum(lens), MUSIC_FRAMES - m0))}" tcFormat="NDF">'
                    f'<audio ref="{m}" offset="0s" start="0s" duration="{t(MUSIC_FRAMES)}" role="music"/>{beats}</clip>')

        if "draft" in s:
            p, st = os.path.join(DRAFT_DIR, f"draft_{s['draft']}.mp4"), s["start"]
            long = frames_of(p)
            if st + dur > long:
                bad.append(f"bar {bar:.2f} {s['draft']}: draft is {long} frames, needs {st + dur}")
            a, (fmt, fit) = doc.asset(p, long, "draft"), fit_of(p)
            spine.append(f'<clip name={quoteattr("SIM " + s["draft"] + ": " + s["note"])} offset="{t(off)}" start="{t(st)}" duration="{t(dur)}" format="{fmt}" tcFormat="NDF">'
                         f'{fit}<video ref="{a}" offset="0s" start="0s" duration="{t(long)}"/>{music(st)}{titles(off, st, dur, CAPTIONS)}{mark(f"bar {bar:g}: {s['draft']}", s["note"], st)}</clip>')
        else:
            r = lib[s["clip"]]
            total = int(r["frames"])
            first, last = s["ss"] * 60, s["ss"] * 60 + dur * s["speed"]
            if first < 0 or last > total:
                bad.append(f"bar {bar:.2f} {s['clip']}: needs {first / 60:.2f}..{last / 60:.2f} s of {total / 60:.1f}")
            proven = r["confidence"] in ("high", "good")
            if proven and storm_from is not None and r["era"] != ("after Fury" if i >= storm_from else "before Fury"):
                bad.append(f"bar {bar:.2f} {s['clip']}: {r['era']}")
            if 90.9 < bar < 103.4 and r["collision_fx"] == "old":
                bad.append(f"bar {bar:.2f} {s['clip']}: old collision effects")
            era = r["era"] if proven else "ERA NOT PROVEN"
            if not proven:
                flags.append(f"bar {bar:.1f} {s['clip']} {s['note']}")
            st = round(s["ss"] * 60 / s["speed"])
            spine.append(clip_xml(doc, f"{s['clip']} {s['note']}".strip(), s["clip"], total, off, dur, s["ss"], s["speed"],
                                  music(st) + titles(off, st, dur, CAPTIONS) + mark(f"bar {bar:g}: {s['note'] or s['clip']}", f"{era}. Sim date near {r['sim_date_before']} / {r['sim_date_after']}.", st)))
        off += dur
    if bad:
        raise SystemExit("PROBLEMS\n  " + "\n  ".join(bad))
    print(f"{doc.write(name, spine, off)}\n  {len(EDIT)} shots, {off} frames = {off / 60:.2f} s ({(off - LEAD) / 160:g} bars)")
    if flags:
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
    cut("megaconstellation_v5", EDIT, CAPTIONS)
    print(srt("captions", 1), srt("years", 2))
    if PHOTO:
        cut("photo_mode", PHOTO, PHOTO_CAPTIONS, PHOTO_MUSIC_BAR)
    lib_timeline()
