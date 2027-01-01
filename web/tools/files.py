#!/usr/bin/env python3
"""List the app's runtime files for the web build: python web/tools/files.py <build dir>

Writes files.json (path in the app's folder -> size, what the page mounts) and sources.json (path -> file on this
machine, for the dev server and web/tools/pack.py). The layout is the desktop build's: CMakeLists.txt copies the same
files beside the exe.
"""
import json
import os
import sys
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SINGLE = ["data/constellations.json", "data/constellations.schema.json", "data/reflector_targets.json", "data/launches.json",
          "data/launch_coasts.json", "data/launch_corridors.json", "data/geo_satellites.json", "data/lunar_bases.json", "data/cities.tsv",
          "data/instruments.json", "data/dso_catalog.json", "data/observatories.json", "THIRD_PARTY_NOTICES.txt"]
TREES = {"assets": "assets", "data/satellite_models": "satellite_models", "data/constellation_sets": "constellation_sets",
         "data/bookmarks": "default_bookmarks", "data/kessler_web": "kessler_prebake", "web/music_analysis": "music_analysis"}
# Files the browser never needs (75 MB packed), and the one the app opens in their place: left out where that one exists.
# terrain_materials.rgba8 is for a device without BC textures (no desktop): there the close-up ground is plain. The .jpg
# maps stay, because without BC the app does not start without them.
T = "assets/textures/"
UNUSED = {T + "terrain_materials.rgba8": T + "terrain_materials.bc7", T + "earth_elevation.png": T + "earth_elevation_1.r8",
          T + "8k_earth_specular_map.png": T + "earth_water_sdf.r8", T + "8k_earth_specular_map.r8": T + "earth_water_sdf.r8",
          T + "city_day_detail.png": T + "city_day_detail.bc7", T + "city_night_detail.png": T + "city_night_detail.bc7"}
STORMS = "assets/storms/storms.slib"


def web_roster(path, out):
    """The roster without its "desktop_only" entries (Reflect Orbital's bands: ~4,000 beams at once; the browser's list holds 2,048)."""
    with open(path, encoding="utf-8") as f:
        roster = json.load(f)
    roster["constellations"] = [c for c in roster["constellations"] if not c.get("desktop_only")]
    with open(out, "w", encoding="utf-8") as f:
        json.dump(roster, f, ensure_ascii=False, indent=1)
    return out


def main():
    build = os.path.abspath(sys.argv[1])
    src = {}
    for f in SINGLE:
        p = os.path.join(ROOT, f)
        if os.path.exists(p):
            src[os.path.basename(f)] = p
    src["constellations.json"] = web_roster(src["constellations.json"], os.path.join(build, "constellations_web.json"))
    for tree, dest in TREES.items():
        base = os.path.join(ROOT, tree)
        for d, _, fs in os.walk(base):
            for f in fs:
                p = os.path.join(d, f)
                src[dest + "/" + os.path.relpath(p, base).replace("\\", "/")] = p
    src.pop("constellation_sets/reflect_5k.json", None)      # (the browser's roster is that one)
    for f in [f for f, used in UNUSED.items() if used in src]:
        src.pop(f, None)
    # The UI's font (src/UIRenderer.cpp looks for fonts/ui.ttf in the browser). A page cannot read the visitor's fonts, so
    # a published build needs a redistributable one in web/fonts/ui.ttf; without it a local server lends this machine's.
    fonts = [os.path.join(ROOT, "web", "fonts", "ui.ttf"), "C:/Windows/Fonts/segoeui.ttf", "/System/Library/Fonts/SFNS.ttf",
             "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"]
    font = next((f for f in fonts if os.path.exists(f)), None)
    if font:
        src["fonts/ui.ttf"] = font
        if font == fonts[0]:     # Selawik (SIL Open Font License 1.1): Segoe UI's metrics, so the UI is laid out as on Windows
            src["fonts/LICENSE.txt"] = os.path.join(ROOT, "web", "fonts", "LICENSE.txt")
        if font != fonts[0]:
            print("files: web/fonts/ui.ttf is missing: lending", os.path.basename(font), "(local testing only)")
    # The satellite models' bake (16 s of a first start in the browser): the cache any desktop build writes beside its exe,
    # copied into the build folder by hand. The app checks it against the models and bakes what differs.
    bake = os.path.join(build, "model_bake_cache.bin")
    if os.path.exists(bake):
        src["model_bake_cache.bin"] = bake
    # The Kessler logs' first bytes: the app asks which log is this world's long before it needs one (readCacheHead).
    for k, p in [(k, p) for k, p in src.items() if k.startswith("kessler_prebake/") and k.endswith(".pak")]:
        head = os.path.join(build, "heads", os.path.basename(k) + ".head")
        os.makedirs(os.path.dirname(head), exist_ok=True)
        with open(p, "rb") as f, open(head, "wb") as g:
            g.write(f.read(64))
        src[k + ".head"] = head
    # For tests, never packed: test_noise (web/tools/bake_noise.py, the software adapter) and test_files, whatever a harness script
    # reads (a report's folder with its report.json: `report load "test_files/issue_..." shot=1`).
    for folder in ("test_noise", "test_files"):
        for d, _, fs in os.walk(os.path.join(build, folder)):
            for f in sorted(fs):
                src[os.path.relpath(os.path.join(d, f), build).replace("\\", "/")] = os.path.join(d, f)
    for k in [k for k in src if k.startswith("music_analysis/")]:      # made for another version of the track: leave it out
        track = src.get("assets/sound/music/" + os.path.basename(k).replace(".analysis.json", ".mp3"))
        with open(src[k]) as f:
            a = json.load(f)
        raw = open(track, "rb").read() if track else b""
        if a["file_size"] != len(raw) or a["track_crc"] != f"{zlib.crc32(raw):08x}":
            print("files:", k, "is not this track's: remake it (web/README.md)")
            del src[k]
    sh = os.path.join(build, "shaders")
    for f in sorted(os.listdir(sh)) if os.path.isdir(sh) else []:
        if f.endswith(".spv"):
            src["shaders/" + f] = os.path.join(sh, f)
    for folder in ("phone", "phone.astc"):          # web/tools/phone_maps.py: the page lays them over the app's own
        base = os.path.join(build, folder)
        for d, _, fs in os.walk(base):
            for f in fs:
                if not f.endswith(".part"):
                    src[folder + "/" + os.path.relpath(os.path.join(d, f), base).replace("\\", "/")] = os.path.join(d, f)
    # The recorded storms, without their finest level (web/tools/storm_library.py), and their list by itself.
    src.pop(STORMS, None)
    small = os.path.join(build, "storms", "storms.slib")
    if os.path.exists(small):
        src[STORMS], src[STORMS + ".head"] = small, small + ".head"
    sizes = {k: os.path.getsize(v) for k, v in sorted(src.items())}
    with open(os.path.join(build, "files.json"), "w", newline="\n") as f:
        json.dump(sizes, f, separators=(",", ":"))
    with open(os.path.join(build, "sources.json"), "w", newline="\n") as f:
        json.dump(src, f)
    print(f"files: {len(sizes)}, {sum(sizes.values()) / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
