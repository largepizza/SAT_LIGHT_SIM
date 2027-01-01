"""Bake the shipped Sun's Fury: data/kessler/suns_fury_<hash>.pak (CLAUDE.md "Kessler syndrome" > The prebake).

Runs the app through the harness with the built-in default settings (the shipped roster and the default Sun's Fury
settings: the world hash the app computes at launch), lets the engine simulate DAYS days past the CME and writes the
compact event log with `kessler savecache out=data/kessler`. Any other suns_fury_*.pak in data/kessler is removed (a
roster, a model mass, a Kessler setting or kCacheVersion changed the hash: the old file can never match again).

    python tools/make_kessler_prebake.py [--days 1100] [--exe build/Release/SAT_LIGHT_SIM_V_*.exe]
    python tools/make_kessler_prebake.py --web      # the browser's: data/kessler_web

The browser flies another roster (web/tools/files.py web_roster: no "desktop_only" entries), so its world is another one, and its
cascade ends 60 days after the CME (SatelliteSimKessler.cpp, __EMSCRIPTEN__): --web bakes 62 days in a linked copy of the app's
folder that has that roster.

Re-run it after any change that moves the world hash (the app logs "kessler: no cache suns_fury_<hash>.pak - simulating
from the storm" when the shipped file does not match). One run is ~20-40 min (the engine sampling the cascade); the
harness's launch spacing applies (tools/harness/launchgate.py).
"""
import argparse
import glob
import json
import os
import subprocess
import sys
import shutil
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def web_app(a):
    """The app's folder again, hard-linked, with the browser's roster."""
    sys.path.insert(0, os.path.join(REPO, "web", "tools"))
    from files import web_roster
    exe = a.exe or max(glob.glob(os.path.join(REPO, "build", "Release", "SAT_LIGHT_SIM_V_*.exe")), key=os.path.getmtime)
    src = os.path.dirname(os.path.abspath(exe))
    app = os.path.join(REPO, "build", "web_roster_app")
    shutil.rmtree(app, ignore_errors=True)
    for d in ("assets", "shaders", "satellite_models", "default_bookmarks"):
        shutil.copytree(os.path.join(src, d), os.path.join(app, d), copy_function=os.link)
    for f in os.listdir(src):
        if f == os.path.basename(exe) or f.endswith((".json", ".tsv", ".dll", ".txt")) and f != "constellations.json":
            shutil.copyfile(os.path.join(src, f), os.path.join(app, f))
    for f in ("model_bake_cache.bin", "pipeline_cache.bin"):
        if os.path.exists(os.path.join(src, f)):
            shutil.copyfile(os.path.join(src, f), os.path.join(app, f))
    web_roster(os.path.join(REPO, "data", "constellations.json"), os.path.join(app, "constellations.json"))
    a.exe = os.path.join(app, os.path.basename(exe))
    a.days = min(a.days, 62.0)
    return app


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--days", type=float, default=1100.0, help="days past the CME to bake (default 1100: ~3 years)")
    ap.add_argument("--marks", default="30,45,100,163", help="days at which the live history's fingerprint is taken on the way "
                    "(results.jsonl of the run folder), to hold a replay of the pack against; \"\" = none")
    ap.add_argument("--exe", help="the app to run (default: run.py's choice, build/Release)")
    ap.add_argument("--out", help="harness run folder (default harness_runs/<stamp>_kessler_prebake)")
    ap.add_argument("--web", action="store_true", help="the browser's roster and length, into data/kessler_web")
    a = ap.parse_args()

    dest = os.path.join(REPO, "data", "kessler_web" if a.web else "kessler")
    app = web_app(a) if a.web else None
    os.makedirs(dest, exist_ok=True)
    before = set(glob.glob(os.path.join(dest, "suns_fury_*.pak")))
    # Sim time at the bake's end (held there until the cascade arrives): the engine then takes every core, and the
    # mirror keeps no history ahead of "now" (at the default start it would keep every generation of every slot).
    cme = 1306681200.0  # 2041-05-29 03:00 UTC, J2000 s (SatelliteSimKessler.cpp kFuryArriveT)
    marks = []
    for d in sorted(float(x) for x in a.marks.split(",") if x.strip()):
        if 0.0 < d < a.days - 2.0:
            marks += [f"time j2000 {cme + d * 86400.0:.0f}", f"kessler wait days={d + 2.0:g} maxs=0", "wait 80", "kessler fingerprint"]
    script = "\n".join([
        "# made by tools/make_kessler_prebake.py",
        "wait 30",
        "time pause",
        *marks,
        f"time j2000 {cme + a.days * 86400.0:.0f}",
        # maxs=0: the bake is the one wait that legitimately runs past the stall guard (~1 s per simulated day)
        f"kessler wait days={a.days:g} maxs=0",
        "kessler prebake",
        "kessler savecache out=" + dest.replace("\\", "/"),
        "",
    ])
    fd, path = tempfile.mkstemp(suffix=".satcmd", prefix="kessler_prebake_")
    with os.fdopen(fd, "w") as f:
        f.write(script)
    cmd = [sys.executable, os.path.join(REPO, "tools", "harness", "run.py"), path,
           "--timeout", str(int(6 * 3600)), "--quiet"]
    if a.exe:
        cmd += ["--exe", a.exe]
    out = a.out or os.path.join(REPO, "harness_runs", "kessler_prebake")
    cmd += ["--out", out]
    r = subprocess.run(cmd)
    os.unlink(path)
    if r.returncode != 0:
        print("make_kessler_prebake: the harness run failed", file=sys.stderr)
        return 1
    written = None
    with open(os.path.join(out, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            if j["cmd"].startswith("kessler savecache"):
                if not j.get("ok"):
                    print("make_kessler_prebake: savecache failed: " + j.get("error", "?"), file=sys.stderr)
                    return 1
                written = j["result"]["path"]
    if not written:
        print("make_kessler_prebake: no savecache result", file=sys.stderr)
        return 1
    written = os.path.abspath(written)
    with open(os.path.join(out, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            if j["cmd"] == "kessler fingerprint" and j.get("ok"):
                q = j["result"]
                print("live day %g: events %s pool %s roster %s laws %s" % (
                    q["day"], q["event_hash"], q["pool_hash"], q["roster_hash"], q["law_hash"]))
    for old in before:
        if os.path.abspath(old) != written:
            os.remove(old)
            print("removed " + os.path.relpath(old, REPO))
    print("wrote %s (%.1f MB)" % (os.path.relpath(written, REPO), os.path.getsize(written) / 1e6))
    return 0


if __name__ == "__main__":
    sys.exit(main())
