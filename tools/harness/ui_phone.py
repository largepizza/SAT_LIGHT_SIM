#!/usr/bin/env python3
"""Phone interface check (web/MOBILE.md "The interface"): every screen of the phone's UI at the four phone sizes.

    python tools/harness/ui_phone.py run [--sizes 390x844,...] [--density 1.2] [--out DIR] [--only menu,set_]
    python tools/harness/ui_phone.py check <run dir>       # re-check a finished run (no launch)
    python tools/harness/ui_phone.py gen                   # print the .satcmd (for live.py send -f)

Sizes are CSS pixels; the window is that times the density, which SATLIGHTSIM_PHONE hands to the app. A window taller than the
desktop cannot be made: lower --density (the layout is in CSS pixels, so it is the same one).

Checks, per dump (`ui dump`, whose units are CSS pixels in phone mode):
  * everything that can be pressed is at least 44 x 44 (`targets`; one cut by a scroll view's edge is judged by its full size),
    on the screen, and no two of them overlap unless one holds the other;
  * no text is smaller than 13 px, cut sideways, off the screen or drawn over other text;
  * the views in SHOWS have what they are named for, and no command of the script failed (a click that missed leaves the
    dump of another state, which may well be in order).
Standard library only.
"""
import argparse
import glob
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ui_lowres import hidden, overlap, rect_in  # noqa: E402

SIZES = ["390x844", "360x780", "844x390", "780x360"]
MIN = 44
TABS = ["Display", "Sound", "Constellations", "Photometry", "Sky", "Launches", "Performance", "Terrain", "Attributions", "Clouds"]
SCENE = ["observer lat=34.05 lon=-118.25 agl=10", "time set 2040-12-10T02:30:00Z", "time pause", "camera az=270 el=15 fov=70"]
ISS = 'select const "International Space Station"'
# (view substring, target id): benign, each with its reason
ALLOW = []
# view -> a target that must be in its dump
SHOWS = {"placesearch": "PhPlace", "constopen": "PhConstOn", "sel": "PhSel", "follow": "PhSel", "menu": "PhTile", "chip": "PhChipX"}


def views():
    """(name, commands before the dump, scroll view to page through or None[, commands after])"""
    body = lambda p: f"PhSheetBody:{p}"
    v = [("rest", ["ui phone close", "wait 25", "ui phone show", "wait 15"], None),
         ("fly", ["ui phone fly", "wait 20"], None),
         ("flysheet", ["ui phone menu", "ui phone peek", "wait 25"], None),
         ("menu", ["ui phone nofly", "ui phone menu", "wait 25"], body(0)),
         ("menufull", ["ui phone full", "wait 25"], None),
         ("places", ["ui phone places", "wait 30"], body(1)),
         ("placesearch", ["ui phone places", "wait 30", "ui click PhPlaceField", "wait 3", "ui type san", "wait 4"], None),
         ("time", ["ui key esc", "ui phone time", "wait 30"], body(2)),
         ("view", ["ui phone view", "wait 30"], body(3)),
         ("const", ["ui phone constellations", "wait 30"], body(4)),
         ("constopen", ["ui phone constellations", "wait 30", "ui click PhConstName:4096", "wait 4"], body(4)),
         ("sel", ["ui phone constellations", "wait 30", "ui click PhConstName:4096", "ui phone close", "wait 25", ISS, "wait 30"], None),
         ("selfull", ["ui phone full", "wait 30"], body(5)),
         ("follow", ["ui phone peek", "follow offset=-60,0,20", "wait 40"], None),
         ("followfull", ["ui phone full", "wait 30"], body(5)),
         ("chip", ["ui phone close", "wait 30"], None),
         ("info", ["ui open info", "wait 10"], None),
         ("again", ["ui close all", "follow off", "select none", "wait 30"] + SCENE + ["wait 5"], None),
         ("trace", [ISS, "wait 3", "ui open trace", "wait 20"], None),
         ("setlist", ["ui close all", "select none", "wait 5", "ui open settings", "wait 6"], "SettingsTabStrip")]
    for t in TABS:
        v.append(("set_" + t.lower().replace(" ", ""), ["ui close all", "wait 2", f'ui open settings tab="{t}"', "wait 4"], "SettingsContent"))
    for w, tabs in (("missions", ["upcoming", "ongoing", "kessler", "reflectors", "mitigation"]), ("skyevents", ["events", "spaceweather"]),
                    ("satstats", ["counts", "time", "dist"]), ("bookmarks", [""])):  # (the phone's menu leads to these; not to cinematics, photo mode, reports)
        for t in tabs:
            v.append((f"{w}{'_' + t if t else ''}", ["ui close all", "wait 2", f"ui open {w}" + (f" tab={t}" if t else ""), "wait 12"], None))
    # The three modes: Full, one switch changed by hand, Potato (it has no switches), and back.
    v += [("mode_full", ["ui close all", "preset Full", "wait 2", 'ui open settings tab="Display"', "wait 4"], None),
          ("mode_custom", ["ui click PhSwitch:196608", "wait 4"], None),
          ("mode_potato", ["ui click PresetBtn:0", "wait 6"], None),
          ("mode_planetarium", ["ui click PresetBtn:1", "wait 6"], None, ["ui close all"])]
    # Weather is there with its clouds' switch on only.
    v += [("set_weather", ["ui close all", "set phone.proto_clouds true", "wait 2", 'ui open settings tab="Weather"', "wait 4"], "SettingsContent"),
          ("weather", ["ui close all", "wait 2", "ui open weather", "wait 12"], None, ["ui close all", "set phone.proto_clouds false"])]
    # What comes up by itself: the event windows, the opening's captions, the light-preset notice, the storm's banner.
    back = ["intro skip", "wait 5"] + SCENE + ["wait 5"]
    ev = ["events ack", "events off", "time pause"]
    v += [("event_fury", ["ui close all", "events on", "events fire suns_fury", "wait 4"], None, ev),
          ("event_warn", ["events on", "events fire explode_warning", "wait 4"], None, ["events ack choice=2"] + ev[1:]),
          ("intro_caption", ["intro play at=17", "wait 30"], None, back),
          ("intro_sheet", ["intro play at=17", "wait 30", "ui phone places", "wait 30"], None, ["ui phone close"] + back),
          ("light_notice", [ISS, "intro play first=1 at=52.7", "wait 60"], None, ["intro notice off", "select none"] + back),
          ("settings_search", ["ui open settings", "wait 4", "ui click SettingsSearch", "wait 2", "ui type render", "wait 6"], "SettingsTabStrip",
           ["ui key backspace"] * 6 + ["wait 2", "ui key esc", "ui close all"])]  # (the text stays: it would filter the next size's tabs)
    return v


def gen(sizes, density, only=None, pages=3):
    L = ["# generated by tools/harness/ui_phone.py", "preset Planetarium", "set clouds_v2.coverage 0"] + SCENE + ["wait settle 20", "ui scale 1.5"]
    for s in sizes:
        w, h = (int(x) for x in s.split("x"))
        L += [f"# -- {s} --", f"window {round(w * density)}x{round(h * density)}", "wait 10", "ui close all", "select none", "ui show", "wait 3"]
        for name, pre, scroll, *after in views():
            if only and not any(name.startswith(o) for o in only):
                continue
            tag = f"{s}_{name}"
            L += pre + [f"ui dump {tag}", f"capture {tag} ui=on"]
            if scroll:
                for p in range(1, pages):
                    L += [f"ui scroll {scroll} +{int(h * 0.55)}", "wait 2", f"ui dump {tag}_p{p}", f"capture {tag}_p{p} ui=on"]
            L += after[0] if after else []
        L += ["ui close all", "ui phone close", "select none"]
    return "\n".join(L) + "\n"


def check(path):
    d = json.load(open(path))
    W, H = d["width"], d["height"]
    name = os.path.basename(path).replace(".layout.json", "")
    fail = []
    want = name.split("_")[0].split("x")
    if len(want) == 2 and (abs(int(want[0]) - W) > 1.5 or abs(int(want[1]) - H) > 1.5):
        return name, None, f"window {want[0]}x{want[1]} not reached: {W:.0f}x{H:.0f} (lower --density)"
    ok = lambda i: any(v in name and i == t for v, t in ALLOW)
    away = lambda b: b[1] >= H - 0.5 or b[1] + b[3] <= 0.5  # slid out past the upper or lower edge (the bar, a sheet's last rows)
    sliding = 0.01 < d.get("phone", {}).get("bar", 1) < 0.99  # the bar on its way in or out
    ts = [t for t in d.get("targets", []) if t["box"][2] > 1 and t["box"][3] > 1 and not ok(t["id"]) and not away(t["box"])
          and not (sliding and t["id"].startswith("PhBar"))]
    seen = set()
    for t in ts:
        k = (t["id"], t["index"])
        if k in seen:
            continue
        seen.add(k)
        w, h = t["full"]
        if w < MIN - 0.5 or h < MIN - 0.5:
            fail.append(f"target {t['id']}:{t['index']} is {w:.0f} x {h:.0f}")
        if not rect_in(t["box"], [0, 0, W, H]):
            fail.append(f"target {t['id']}:{t['index']} {[round(x) for x in t['box']]} is off screen")
    for i, a in enumerate(ts):
        for b in ts[i + 1:]:
            if (a["id"], a["index"]) == (b["id"], b["index"]):
                continue
            if overlap(a["box"], b["box"]) and not rect_in(a["box"], b["box"], 2) and not rect_in(b["box"], a["box"], 2):
                fail.append(f"targets overlap: {a['id']}:{a['index']} / {b['id']}:{b['index']}")
    want = SHOWS.get(name.split("_", 1)[1]) if "_" in name else None
    if want and not any(t["id"] == want for t in ts):
        fail.append(f"does not show {want}")
    hid = {e["i"] for e in d.get("text_clipped", []) if e.get("hidden", hidden(e))}
    for e in d.get("text_clipped", []):
        b, c = e["box"], e["clip"]
        if e["i"] in hid or (b[0] >= c[0] - 0.5 and b[0] + b[2] <= c[0] + c[2] + 0.5):
            continue
        fail.append(f"text cut: '{e['text'][:50]}' by {max(c[0] - b[0], b[0] + b[2] - c[0] - c[2]):.0f} px")
    for e in d.get("text_offscreen", []):
        if e["i"] not in hid and not (e["box"][0] >= 0 and e["box"][0] + e["box"][2] <= W and e["box"][1] >= H * 0.5):
            fail.append(f"text off screen: '{e['text'][:50]}' {[round(x) for x in e['box']]}")
    small = {}
    for it in d["items"]:
        if it["kind"] == "text" and it["i"] not in hid and it.get("font", 99) < 13:
            small.setdefault(it["font"], it["text"])
    for f, t in small.items():
        fail.append(f"text at {f} px: '{t[:50]}'")
    for e in d.get("text_overlaps", []):
        if e["a_box"] != e["b_box"]:
            fail.append(f"text overlap: '{e['a'][:30]}' / '{e['b'][:30]}'")
    return name, fail, None


def cmd_check(run, only=None):
    n = bad = 0
    for p in sorted(glob.glob(os.path.join(run, "captures", "*.layout.json"))):
        if only and not any(os.path.basename(p).split("_", 1)[1].startswith(o) for o in only):
            continue
        name, fail, skip = check(p)
        n += 1
        if skip:
            bad += 1
            print(f"SKIP {name}: {skip}")
            continue
        bad += bool(fail)
        if fail:
            print(f"FAIL {name}")
            for f in fail[:12]:
                print("       - " + f)
            if len(fail) > 12:
                print(f"       ... {len(fail) - 12} more")
    lost = 0
    log = os.path.join(run, "results.jsonl")
    for r in map(json.loads, open(log, encoding="utf-8")) if os.path.exists(log) else ():
        if not r.get("ok", True):
            lost += 1
            print(f"FAIL {r.get('src', '')}: {r.get('cmd', '')}: {r.get('error', '')}")
    print(f"{n} views, {bad} with failures, {lost} commands failed")
    return 1 if bad or lost or not n else 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("cmd", choices=["run", "check", "gen"])
    p.add_argument("dir", nargs="?")
    p.add_argument("--sizes", default=",".join(SIZES))
    p.add_argument("--density", type=float, default=1.2)
    p.add_argument("--out", default=os.path.join("harness_runs", "ui_phone"))
    p.add_argument("--only", help="comma-separated view-name prefixes")
    a = p.parse_args()
    only = a.only.split(",") if a.only else None
    sizes = a.sizes.split(",")
    if a.cmd == "gen":
        print(gen(sizes, a.density, only), end="")
        return 0
    if a.cmd == "check":
        return cmd_check(a.dir, only)
    os.makedirs(a.out, exist_ok=True)
    script = os.path.join(a.out, "ui_phone.satcmd")
    with open(script, "w", encoding="utf-8") as f:
        f.write(gen(sizes, a.density, only))
    w, h = (round(int(x) * a.density) for x in sizes[0].split("x"))
    env = dict(os.environ, SATLIGHTSIM_PHONE=str(a.density))
    rc = subprocess.call([sys.executable, os.path.join(HERE, "run.py"), script, "--out", os.path.join(a.out, "run"), "--window", f"{w}x{h}",
                          "--quiet", "--timeout", "1800"], env=env)
    return cmd_check(os.path.join(a.out, "run"), only) or (1 if rc else 0)


if __name__ == "__main__":
    sys.exit(main())
