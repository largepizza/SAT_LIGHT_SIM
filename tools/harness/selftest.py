#!/usr/bin/env python3
"""The harness's own test suite (docs/HARNESS.md "Verifying the harness"). Standard library only.

    python tools/harness/selftest.py            # ~2 min, launches the Release app ~12 times
    python tools/harness/selftest.py -k live    # only tests whose name contains "live"

Each test runs real scripts through run.py / live.py and checks the run folder: results, summary,
capture sizes, sidecars, determinism (bit-identical PNG bytes), error reporting, the watchdog.
Run it after changing src/Harness.* or SatelliteSimHarness.cpp.
"""
import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
OUT = os.path.join(REPO, "harness_runs", "selftest")
PY = sys.executable


def run(name, commands, extra=(), expect_ok=True):
    out = os.path.join(OUT, name)
    shutil.rmtree(out, ignore_errors=True)
    script = os.path.join(OUT, name + ".satcmd")
    os.makedirs(OUT, exist_ok=True)
    with open(script, "w") as f:
        f.write(commands.strip() + "\n")
    p = subprocess.run([PY, os.path.join(HERE, "run.py"), script, "--out", out, "--quiet", *extra],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    res = []
    rp = os.path.join(out, "results.jsonl")
    if os.path.exists(rp):
        res = [json.loads(l) for l in open(rp, encoding="utf-8") if l.strip()]
    summ = json.load(open(os.path.join(out, "summary.json"))) if os.path.exists(os.path.join(out, "summary.json")) else {}
    if expect_ok and summ.get("status") != "ok":
        raise AssertionError(f"run {name} status {summ.get('status')}:\n{p.stdout[-2000:]}")
    return out, res, summ


def png_size(p):
    with open(p, "rb") as f:
        b = f.read(24)
    return int.from_bytes(b[16:20], "big"), int.from_bytes(b[20:24], "big")


def png_pixels_crc(p):
    """CRC of the decompressed IDAT stream: identical pixels <=> identical value (no Pillow needed)."""
    data = open(p, "rb").read()
    i, idat = 8, b""
    while i < len(data):
        n = int.from_bytes(data[i:i + 4], "big")
        if data[i + 4:i + 8] == b"IDAT":
            idat += data[i + 8:i + 8 + n]
        i += 12 + n
    return zlib.crc32(zlib.decompress(idat))


def png_pixels(path):
    """(width, height, channels, bytes) of an 8-bit RGB/RGBA PNG, its filters undone (stdlib only; slow, so keep the
    images small)."""
    data = open(path, "rb").read()
    i, idat, w = 8, b"", 0
    while i < len(data):
        n = int.from_bytes(data[i:i + 4], "big")
        typ = data[i + 4:i + 8]
        if typ == b"IHDR":
            w, h = int.from_bytes(data[i + 8:i + 12], "big"), int.from_bytes(data[i + 12:i + 16], "big")
            ch = {2: 3, 6: 4}[data[i + 17]]
        elif typ == b"IDAT":
            idat += data[i + 8:i + 8 + n]
        i += 12 + n
    raw = zlib.decompress(idat)
    stride = w * ch
    out = bytearray(h * stride)
    prev = bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - ch] if x >= ch else 0
            b = prev[x]
            c = prev[x - ch] if x >= ch else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else (b if pb <= pc else c))) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, ch, bytes(out)


def result(res, cmd_prefix):
    for r in res:
        if r["cmd"].startswith(cmd_prefix):
            return r
    raise AssertionError(f"no result for '{cmd_prefix}'")


SCENE = """
preset Medium
set clouds_v2.auto_exposure 0
observer lat=46.55 lon=7.98 agl=50
time sun 12 rising
time pause
camera az=200 el=5 fov=60
wait settle 20
"""

TESTS = {}


def test(fn):
    TESTS[fn.__name__] = fn
    return fn


@test
def capture_sizes_and_sidecar():
    out, res, _ = run("capture", SCENE + """
capture full
capture half scale=0.5
capture zoom crop=100,200,50,40 scale=4
capture withui ui=on scale=0.25
set display.sky_taa false
wait 4
set display.sky_taa true
preset Planetarium
wait 4
preset Low
set display.sky_taa false
wait 4
set display.sky_taa true
preset Ultra
wait 4
""")
    # (wave 20261122 c29) the sky TAA off at a render scale < 100% draws with the low-res sky pass; a preset in the
    # frame it comes back on used to destroy that pass under the frame still in flight (a silent abort). run()
    # fails on the crash; the run must reach its last command.
    assert result(res, "preset Ultra")["ok"]
    cap = os.path.join(out, "captures")
    assert png_size(os.path.join(cap, "full.png")) == (1600, 900)
    assert png_size(os.path.join(cap, "half.png")) == (800, 450)
    assert png_size(os.path.join(cap, "zoom.png")) == (200, 160)
    assert png_size(os.path.join(cap, "withui.png")) == (400, 225)
    side = json.load(open(os.path.join(cap, "full.json")))
    assert abs(side["state"]["observer"]["lat_deg"] - 46.55) < 1e-3, side["state"]["observer"]
    assert side["state"]["render"]["preset"] == "Medium"


@test
def determinism():
    a, _, _ = run("det_a", SCENE + "capture x")
    b, _, _ = run("det_b", SCENE + "capture x")
    pa, pb = os.path.join(a, "captures", "x.png"), os.path.join(b, "captures", "x.png")
    if png_pixels_crc(pa) == png_pixels_crc(pb):
        return
    # A single pixel one level apart is the GPU's rounding (2026-12-22: 1 of 1.44 M pixels in 3 of 8 runs, streamed ground on
    # or off). A counter or an ease that a settle does not restart is a level over 1-4 % of the image.
    d = [abs(x - y) for x, y in zip(png_pixels(pa)[3], png_pixels(pb)[3])]
    n = sum(1 for v in d if v)
    assert max(d) <= 1 and n <= 16, f"two runs of the same script gave different pixels ({n} values, up to {max(d)} levels)"


@test
def knockout_changes_image():
    # Review 17: compared within a tolerance, not bit for bit. A knockout resets the temporal histories, and the
    # clouds' and the sky TAA's jitter follow the global frame count, so two settles of one view differ by ~0.1
    # level on average even without one (the bit-exact test failed since the jittered resolve).
    out, res, _ = run("knockout", SCENE + """
knockout none
wait settle 40
capture base scale=0.25
knockout +terrain_march
wait settle 5
capture noterrain scale=0.25
knockout none
wait settle 40
capture back scale=0.25
""")
    cap = os.path.join(out, "captures")
    base, nt, back = (png_pixels(os.path.join(cap, n + ".png"))[3] for n in ("base", "noterrain", "back"))
    def diff(p, q):
        d = [abs(x - y) for x, y in zip(p, q)]
        return sum(d) / len(d), sum(1 for v in d if v > 16) / len(d)
    m_nt, _ = diff(base, nt)
    m_back, f_back = diff(base, back)
    assert m_nt > 2.0, f"terrain knockout changed nothing (mean {m_nt:.2f})"
    assert m_back < 1.0 and f_back < 0.01, f"clearing the knockout did not restore the image (mean {m_back:.2f}, {f_back:.2%} > 16)"
    assert result(res, "knockout +terrain")["result"]["knockout_mask"] == 1


@test
def settings_roundtrip_and_errors():
    out, res, summ = run("settings", """
set clouds.coverage 0.2
get clouds.coverage
set photometry.extinction_coeff=0.25 clouds.density=0.5
set clouds.not_a_key 3
set clouds.coverage banana
get nope.nope
frobnicate
wait seconds 30 maxs=2
limit cmd=1
wait seconds 30
limit cmd=120
wait 3
""", expect_ok=False)
    assert summ["status"] == "errors" and summ["errors"] == 6 and summ.get("budget_failures") == 2, summ
    # (2026-11-18) the stall guard: a command still pending past its budget (maxs=, or the script's `limit cmd=`)
    # fails, naming itself, and the script runs on
    for cmd, budget in (("wait seconds 30 maxs=2", 2), ("wait seconds 30", 1)):
        r = [x for x in res if x["cmd"] == cmd][0]
        assert not r["ok"] and r["result"]["budget_exceeded"] and "still pending" in r["error"], r
        assert budget <= r["wall_ms"] / 1000.0 < budget + 1.0, r
    assert result(res, "wait 3")["ok"]
    assert abs(result(res, "get clouds.coverage")["result"]["value"] - 0.2) < 1e-6
    r = result(res, "set photometry.extinction_coeff")["result"]
    assert abs(r["photometry.extinction_coeff"] - 0.25) < 1e-6 and abs(r["clouds.density"] - 0.5) < 1e-6
    assert "no setting" in result(res, "set clouds.not_a_key")["error"]
    assert "is a number" in result(res, "set clouds.coverage banana")["error"]
    assert "unknown command" in result(res, "frobnicate")["error"]


@test
def parse_error_is_reported():
    out, res, summ = run("parse", 'log "unterminated\ncapture x', expect_ok=False)
    assert summ.get("status") == "script_error" and "unterminated" in summ.get("message", ""), summ


@test
def settle_holds_time():
    out, res, _ = run("settle", """
time play
time set 2036-06-21T12:00:00Z
wait settle 30
state
time pause
""")
    t = result(res, "state")["result"]["time"]["j2000_s"]
    t0 = result(res, "time set")["result"]["j2000_s"]
    assert abs(t - t0) < 0.05, f"settle moved time by {t - t0} s"


@test
def time_sun_finds_elevation():
    out, res, _ = run("sun", """
observer lat=-33.9 lon=18.4
time sun -6 setting
state a
time sun 30 rising
state b
""")
    a = result(res, "state a")["result"]["sun"]["el_deg"]
    b = result(res, "state b")["result"]["sun"]["el_deg"]
    assert abs(a + 6) < 0.1 and abs(b - 30) < 0.1, (a, b)


@test
def perf_and_sweep_numbers():
    out, res, _ = run("perf", SCENE + "perf frames=20 name=selftest\nsweep", extra=("--timeout", "240"))
    p = result(res, "perf")["result"]
    assert p["gpu_total_ms"]["mean"] > 0 and p["frames"] == 20, p
    s = result(res, "sweep")["result"]["knockout_sweep"]
    assert len(s["steps"]) >= 10 and s["baseline"]["total"] > 0
    log = os.path.join(out, "perf_profiles", "profile_log.jsonl")
    kinds = [json.loads(l)["record_kind"] for l in open(log)]
    assert kinds == ["harness_sample", "knockout_sweep"], kinds


@test
def selection_follow_ui_dump():
    out, res, _ = run("select", SCENE + """
select const "Starlink Gen1"
camera look sel
follow
wait settle 10
capture follow
follow off
select planet Jupiter
ui open settings tab=Photometry
wait 3
ui dump settings
""")
    assert result(res, "select const")["result"]["constellation"] == "Starlink Gen1"
    d = json.load(open(os.path.join(out, "captures", "settings.layout.json")))
    assert len(d["items"]) > 50 and any(i.get("text") == "Photometry" for i in d["items"])


@test
def track_toggle():
    """The selection panel's Track lock: the camera re-aims, the observer and the zoom do not.

    Everything is read back out of the run: `camera.tracking` / `selection.track` with the camera's
    own aim beside the satellite's, the four SelActBtn action buttons and the four SelReticuleTick
    bars in the `ui dump` layout, and the reticle crop's pixels (untracked vs locked).
    """
    out, res, summ = run("track", SCENE + """
select const "Starlink Gen1"
camera look sel
wait 5
ui dump untracked
capture untracked_ret crop=750,400,100,100 ui=on
state aim
track on
wait 3
ui dump locked
capture locked_ret crop=750,400,100,100 ui=on
state locked
time add 60
wait 3
state aged
camera fov=20
state zoomed
track off
state off
time add 60
wait 3
state drifted
track on
camera az=120 el=10
state camera_release
select const "International Space Station"
track on
follow
state follow_release
track on
select planet Jupiter
state planet_release
select const "Starlink Gen1"
track on
select none
state none_release
track on
""", extra=("--timeout", "240"), expect_ok=False)

    def dir_of(az, el):  # ENU unit vector, for angular separations that survive an az wrap
        az, el = math.radians(az), math.radians(el)
        return (math.cos(el) * math.sin(az), math.cos(el) * math.cos(az), math.sin(el))

    def sep(u, v):
        return math.degrees(math.acos(max(-1.0, min(1.0, sum(a * b for a, b in zip(u, v))))))

    def state(name):
        return result(res, "state " + name)["result"]

    def aim_of(s, who):
        return dir_of(s[who]["az_deg"], s[who]["el_deg"])

    # The toggle reads back, and being locked means exactly on the satellite, not merely near it.
    assert result(res, "track on")["result"]["track"] is True
    lk = state("locked")
    assert lk["camera"]["tracking"] and lk["selection"]["track"]
    assert sep(aim_of(lk, "camera"), aim_of(lk, "selection")) < 0.01, lk
    # 60 s of a LEO pass later the lock is still on it, and the camera has genuinely swung.
    aged = state("aged")
    assert aged["selection"]["above_earth"] and aged["camera"]["tracking"]
    assert sep(aim_of(aged, "camera"), aim_of(aged, "selection")) < 0.01, aged
    assert sep(aim_of(aged, "selection"), aim_of(lk, "selection")) > 5.0, (lk, aged)
    # The wheel's zoom is not look input: `camera fov=` lands without releasing the lock.
    z = state("zoomed")
    assert z["camera"]["tracking"] and abs(z["camera"]["fov_y_deg"] - 20) < 0.01, z["camera"]
    assert sep(aim_of(z, "camera"), aim_of(z, "selection")) < 0.01, z
    # Off leaves the camera where the lock had it, and it stops re-aiming while the satellite moves on.
    off, dr = state("off"), state("drifted")
    assert not off["camera"]["tracking"] and not off["selection"]["track"]
    assert sep(aim_of(off, "camera"), aim_of(z, "camera")) < 0.01, (off["camera"], z["camera"])
    assert sep(aim_of(dr, "camera"), aim_of(off, "camera")) < 0.01, (off["camera"], dr["camera"])
    assert sep(aim_of(dr, "selection"), aim_of(off, "selection")) > 5.0, (off, dr)
    # An explicit aim outranks it (and re-snapping before it proves the lock aimed on its own).
    cr = state("camera_release")
    assert not cr["camera"]["tracking"] and not cr["selection"]["track"]
    assert abs(cr["camera"]["az_deg"] - 120) < 0.01 and abs(cr["camera"]["el_deg"] - 10) < 0.01, cr["camera"]
    # Follow moves the observer, `select planet` and `select none` take the target away: all release it.
    fr = state("follow_release")
    assert fr["observer"]["following"] and not fr["camera"]["tracking"] and not fr["selection"]["track"]
    pr = state("planet_release")
    assert pr["selection"].get("planet") == "Jupiter" and not pr["camera"]["tracking"], pr["selection"]
    nr = state("none_release")
    assert nr["selection"] == {} and not nr["camera"]["tracking"], nr["selection"]

    # What is drawn: the button row has four buttons in both states (Info, Go to, Trace pass, Track),
    # and the four cardinal lock-on bars exist only while tracked, around the satellite at screen centre.
    def items(dump, want):
        d = json.load(open(os.path.join(out, "captures", dump + ".layout.json")))
        return d, [i for i in d["items"] if i.get("id") == want]

    ud, buttons = items("untracked", "SelActBtn")
    ld, locked_buttons = items("locked", "SelActBtn")
    assert len(buttons) == len(locked_buttons) == 4, (buttons, locked_buttons)
    assert len([i for i in ud["items"] if i.get("id") == "SelActIcon"]) == 4
    assert len([i for i in ld["items"] if i.get("id") == "SelActIcon"]) == 4
    assert not items("untracked", "SelReticuleTick")[1], "untracked frames have no lock-on bars"
    ticks = items("locked", "SelReticuleTick")[1]
    assert sorted((t["box"][2], t["box"][3]) for t in ticks) == [(2, 7), (2, 7), (7, 2), (7, 2)], ticks
    for t in ticks:  # all inside the crop the two PNGs share, so the difference below is the reticle
        x, y, w, h = t["box"]
        assert 750 <= x and x + w <= 850 and 400 <= y and y + h <= 500, t
    cap = os.path.join(out, "captures")
    assert png_size(os.path.join(cap, "locked_ret.png")) == (100, 100)
    assert png_pixels_crc(os.path.join(cap, "untracked_ret.png")) != png_pixels_crc(os.path.join(cap, "locked_ret.png"))

    # Only the last command was meant to fail: `track on` with nothing selected.
    bad = [r for r in res if not r["ok"]]
    assert summ["status"] == "errors" and len(bad) == 1 and bad[0]["cmd"].startswith("track on"), bad
    assert "select a satellite" in bad[0]["error"], bad[0]


@test
def launches_schedule_and_phasing():
    # Launches (2026-10-18): the schedule finds lift-offs, the phasing lands every train member on its slot and
    # starts every retiree on its own, and the schedule is a pure function of time (a day forward and back again).
    # (Batches are built at most ~100 a frame (buildCap) and the deployment era's window holds ~5000: the waits let the
    # whole window build. 30 frames left the first state at ~4000 of its 16,422 train satellites, 2026-10-21.)
    out, res, summ = run("launches", """
wait 150 maxs=0
launch list hours=24
launch check
launch state
time add 86400
wait 150 maxs=0
time add -86400
wait 150 maxs=0
launch list hours=24
launch state
kessler prebake require=1
""", expect_ok=False)
    # (2026-11-18, h01) The staleness check, in this launch (no extra one): at the built-in defaults the shipped
    # prebake must be this world's, else every Sun's Fury past the user's cache computes live (~1 s per simulated day;
    # event_windows.satcmd sat 16 min in one `kessler wait`). Rebuild: python tools/make_kessler_prebake.py.
    pb = result(res, "kessler prebake")
    assert pb["ok"], "STALE PREBAKE: " + pb.get("error", "?")
    assert summ.get("status") == "ok", f"launches run status {summ.get('status')}"
    lists = [r["result"]["launches"] for r in res if r["cmd"].startswith("launch list")]
    assert len(lists[0]) >= 3, f"only {len(lists[0])} launches in 24 h"
    key = lambda l: [(o["utc"], o["site"], o["vehicle"], o["payload"]) for o in l]
    assert key(lists[0]) == key(lists[1]), "the schedule changed after a day forward and back"
    chk = result(res, "launch check")["result"]["check"]
    assert chk["members"] > 1000, chk
    assert chk["arrival_err_m_max"] < 50.0, chk          # 7.5 m = the 1 ms the check evaluates before arrival
    assert chk["retiree_start_err_m_max"] < 1.0, chk
    assert chk["deploy_err_km_max"] < 8.0, chk           # the 120 m release spacing along a 60-satellite train
    states = [r["result"]["launches"] for r in res if r["cmd"] == "launch state"]
    assert states[0]["train_satellites"] > 1000 and states[0]["retiring_satellites"] > 1000, states[0]
    assert states[0]["train_satellites"] == states[1]["train_satellites"], (states[0], states[1])
    for st in states:  # every satellite up has its record on the GPU (no ghosts, none missing)
        assert st["slots_shown"] == st["train_satellites"] + st["retiring_satellites"], st


@test
def mission_ops_trace():
    # The mission-operations suite's numeric half (2026-10-20, tools/harness/mission_ops.py): every vehicle / program
    # pair at the default start traced through its phases, judged by mission_ops.THRESHOLDS (WARN = the booster
    # landing physics, owned elsewhere; SKIP = docking, not modelled), and the Starmind rings of 8 holding together.
    sys.path.insert(0, HERE)
    import mission_ops
    out, res, _ = run("mission_ops", """
time set 2040-12-08T00:00:00Z
time pause
launch trace from=2040-12-08 days=400
""")
    tr = result(res, "launch trace")["result"]["trace"]
    found = [c for c in tr["combos"] if c.get("found")]
    assert len(found) >= 20, f"only {len(found)} vehicle / program pairs found"
    fails = []
    for c in found:
        for ph, ev in mission_ops.evaluate_trace(c["trace"]).items():
            fails += [f"{c['vehicle']}/{c['program']} {ph}.{k['metric']}={k['value']}" for k in ev["checks"] if k["status"] == "FAIL"]
    assert not fails, fails[:10]
    star = next(c for c in found if c["program"] == "Starmind")
    out, res, _ = run("mission_ops_formation", f"launch trace key={star['key']}\nlaunch formation key={star['key']}")
    f = result(res, "launch formation")["result"]["formation"]
    assert mission_ops.evaluate_formation(f)["status"] == "PASS", f.get("ring_shape_err_after_2d_m_max")


@test
def probe_and_debugview():
    out, res, _ = run("probe", SCENE + """
observer lat=46.55 lon=7.98 alt=6000
camera az=200 el=-10 fov=60
wait settle 10
probe 800 700
probe 800 50
capture shaded scale=0.25
debugview normals
wait 2
capture normals scale=0.25
debugview off
""")
    ground = result(res, "probe 800 700")["result"]
    sky = result(res, "probe 800 50")["result"]
    assert ground["t_hit_seeded"] > 0 and ground["hit"]["dem_h"] > 0, ground["message"]
    # the seeded march must agree with the march from the eye (the seed is conservative)
    assert abs(ground["t_hit_seeded"] - ground["t_hit_from_eye"]) < 0.02 * ground["t_hit_from_eye"] + 1.0, ground["message"]
    assert len(ground["profile_t_rayalt_dem_H"]) == 64
    assert sky["seed_sky"] or sky["t_hit_seeded"] < 0, sky["message"]
    cap = os.path.join(out, "captures")
    assert png_pixels_crc(os.path.join(cap, "shaded.png")) != png_pixels_crc(os.path.join(cap, "normals.png"))


@test
def camera_path_record():
    out, res, _ = run("path", SCENE + """
overlay text t "TEST" y=0.1 size=30
path clear
path key 0 az=180 el=5 fov=60
path key 1 az=220 el=10 fov=40
path goto 0.5
state mid
path play fps=10 record=clip scale=0.25
""")
    mid = result(res, "state mid")["result"]["camera"]
    assert 195 < (mid["az_deg"] % 360) < 205 and 7 < mid["el_deg"] < 8.5, mid  # spline midpoint
    frames = sorted(f for f in os.listdir(os.path.join(out, "captures")) if f.startswith("clip_") and f.endswith(".png"))
    assert len(frames) == 11, frames                                          # 1 s at 10 fps, both ends
    assert png_size(os.path.join(out, "captures", frames[0])) == (400, 225)
    c0, c10 = (png_pixels_crc(os.path.join(out, "captures", f)) for f in (frames[0], frames[10]))
    assert c0 != c10, "the camera did not move"


@test
def watchdog_timeout():
    out, res, summ = run("timeout", "wait seconds 120", extra=("--timeout", "8"), expect_ok=False)
    assert summ.get("status") == "timeout", summ


@test
def live_mode():
    d = os.path.join(OUT, "live")
    shutil.rmtree(d, ignore_errors=True)
    live = os.path.join(HERE, "live.py")
    subprocess.run([PY, live, "--dir", d, "start"], check=True, stdout=subprocess.PIPE)
    try:
        p = subprocess.run([PY, live, "--dir", d, "send", "observer lat=10 lon=20; state", "--json"],
                           stdout=subprocess.PIPE, text=True)
        assert p.returncode == 0, p.stdout
        p2 = subprocess.run([PY, live, "--dir", d, "send", "bogus"], stdout=subprocess.PIPE, text=True)
        assert p2.returncode == 1 and "unknown command" in p2.stdout, p2.stdout
    finally:
        subprocess.run([PY, live, "--dir", d, "stop"], stdout=subprocess.PIPE)
    time.sleep(2)
    assert not os.path.exists(os.path.join(d, "status.json")), "status.json left behind after quit"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", default="")
    a = ap.parse_args()
    passed = failed = 0
    for name, fn in TESTS.items():
        if a.k not in name:
            continue
        t0 = time.time()
        try:
            fn()
            passed += 1
            print(f"PASS {name} ({time.time() - t0:.1f}s)", flush=True)
        except Exception as e:  # noqa: BLE001 - report every failure, keep going
            failed += 1
            print(f"FAIL {name} ({time.time() - t0:.1f}s): {e}", flush=True)
    print(f"{passed} passed, {failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
