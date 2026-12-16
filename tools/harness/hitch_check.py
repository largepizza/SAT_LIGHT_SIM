#!/usr/bin/env python3
"""Frame-hitch regression check over the time-scale ladder (CLAUDE.md "Frame profile and hitches").

    python tools/harness/hitch_check.py                       # scenarios A, C, D (launches the app 3 times)
    python tools/harness/hitch_check.py --scenarios A          # right after load only (~2 min)
    python tools/harness/hitch_check.py --scenarios B --settings path/to/user_settings.json
    python tools/harness/hitch_check.py --run harness_runs/x   # check a finished run folder (no launch)

Scenarios (each is one harness run, every rate from 1x to 1 yr/s for 180 frames, then `hitches`):
    A  right after load (tools/harness/scripts/hitch_ladder.satcmd)
    B  the same with --settings (a user's settings.json; required for B)
    C  in 2031, before the deployment-era fill is done (hitch_ladder_2031.satcmd)
    D  after the Sun's Fury: day 32 of the cascade (hitch_ladder_cme.satcmd)

Every rate's wall-time p99 and max are checked against tools/harness/hitch_thresholds.json ("default", then the
scenario's and the rate's overrides), plus the first frames after load (A's / B's first step, 6 frames: the CPU's
first frame and, two frames in flight later, the GPU's; each within first_frame_max_ms) and the time
from launch to the first frame (the log's `boot: Starting`). Exits 1 if any check fails, so a change that brings a
hitch back fails here. Thresholds are for an RTX 3070 Ti class machine at the harness's 1600x900: `--scale 1.5`
loosens all of them on a slower machine. Other agents' GPU work on the same machine adds noise: a failure that does
not repeat on a second run is noise; `--retries 1` reruns a failing scenario once and keeps the better result.

The app must run ALONE on the GPU: another harness app (other agents' runs) adds 20-100 ms to frames. Before each
scenario the check waits (up to --wait-alone s) until no other SAT_LIGHT_SIM process runs, and polls while it runs;
a scenario that shared the machine is rerun (up to --alone-retries times) and otherwise reported CONTENDED (exit 3)
rather than judged.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPTS = {"A": "hitch_ladder.satcmd", "B": "hitch_ladder.satcmd", "C": "hitch_ladder_2031.satcmd",
           "D": "hitch_ladder_cme.satcmd"}
RATES = ["1x", "10x", "1m", "5m", "1h", "1d", "1w", "1mo", "1yr"]


def load_thresholds(path):
    with open(path) as f:
        return json.load(f)


def limits_for(th, scen, rate):
    lim = dict(th.get("default", {}))
    lim.update(th.get("scenarios", {}).get(scen, {}).get("all", {}))
    lim.update(th.get("rates", {}).get(rate, {}))
    lim.update(th.get("scenarios", {}).get(scen, {}).get(rate, {}))
    return lim


def parse_run(run):
    """[(rate, wall_ms dict, hitch lines)] in script order, and the boot time (ms) from the log."""
    steps = []
    rate = None
    with open(os.path.join(run, "results.jsonl")) as f:
        for line in f:
            j = json.loads(line)
            cmd = j.get("cmd", "")
            m = re.match(r"\s*time\s+scale\s+(\S+)", cmd)
            if m:
                rate = m.group(1)
            r = j.get("result") or {}
            if cmd.startswith("hitches") and "wall_ms" in r and rate is not None:
                steps.append((rate, r["wall_ms"], r.get("hitches", [])))
    boot = None
    log = os.path.join(run, "satlight_log.txt")
    if os.path.exists(log):
        with open(log, errors="replace") as f:
            for line in f:
                m = re.search(r"boot: Starting \((\d+) ms\)", line)
                if m:
                    boot = int(m.group(1))
    return steps, boot


def check_run(run, scen, th, scale):
    steps, boot = parse_run(run)
    fails = []
    rows = []
    seen = set()
    for rate, w, hitches in steps:
        key = rate
        first = scen in ("A", "B") and rate == "1x" and "1x" not in seen  # the step that holds the first frame
        seen.add(rate)
        lim = limits_for(th, scen, rate)
        p99_lim = lim.get("p99_ms", 1e9) * scale
        max_lim = (th.get("first_frame_max_ms", 1e9) if first else lim.get("max_ms", 1e9)) * scale
        # (2026-12-16) The ladder gives the load's first frames a step of their own (a dozen frames at most): every
        # one of them is judged against first_frame_max_ms, so its p99 is too. The first frame's GPU work is paid by
        # frame 3 (app.wait_fence, two frames in flight: 47-57 ms in the five runs read, 2026-11-23 .. 12-16), which
        # the 1x row's p99 of 50 counted as a hitch in play. An older run folder (the first frame inside the
        # 180-frame 1x step) is judged as before.
        if first and w.get("frames", 1e9) <= th.get("first_frames_max_n", 12):
            p99_lim = max_lim
        ok = w.get("p99", 0) <= p99_lim and w.get("max", 0) <= max_lim
        rows.append((scen, key + (" (load)" if first else ""), w, p99_lim, max_lim, ok))
        if not ok:
            fails.append("%s %s: p99 %.1f (limit %.0f), max %.1f (limit %.0f)%s" % (
                scen, key, w.get("p99", 0), p99_lim, w.get("max", 0), max_lim,
                (" - worst: " + hitches[0][:240]) if hitches else ""))
    if not steps:
        fails.append("%s: no `hitches` results in %s" % (scen, run))
    if boot is not None and "boot_max_ms" in th and boot > th["boot_max_ms"] * scale:
        fails.append("%s: launch to first frame %d ms (limit %.0f)" % (scen, boot, th["boot_max_ms"] * scale))
    return rows, fails, boot


def sat_processes():
    """Running SAT_LIGHT_SIM processes (the app under any version name). Windows: tasklist; else ps."""
    try:
        if os.name == "nt":
            out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
        else:
            out = subprocess.run(["ps", "-A", "-o", "comm="], capture_output=True, text=True).stdout
    except Exception:
        return 0
    return sum(1 for line in out.splitlines() if "sat_light_sim" in line.lower())


def wait_alone(timeout_s):
    t0 = time.time()
    while sat_processes() > 0:
        if time.time() - t0 > timeout_s:
            return False
        print("waiting for other SAT_LIGHT_SIM apps to exit ...", flush=True)
        time.sleep(15)
    return True


def run_scenario(scen, args):
    """Runs one scenario; returns (run folder, alone) - alone: no other app ran at any poll during it."""
    out = os.path.join(args.out, "hitch_%s" % scen)
    alone = wait_alone(args.wait_alone)
    peak = [0]
    done = threading.Event()

    def poll():
        while not done.wait(5.0):
            peak[0] = max(peak[0], sat_processes())

    th = threading.Thread(target=poll, daemon=True)
    cmd = [sys.executable, os.path.join(HERE, "run.py"), os.path.join(HERE, "scripts", SCRIPTS[scen]),
           "--out", out, "--timeout", "1800", "--quiet"]
    if args.exe:
        cmd += ["--exe", args.exe]
    if scen == "B":
        cmd += ["--settings", args.settings]
    print("running scenario %s ..." % scen, flush=True)
    th.start()
    subprocess.run(cmd, cwd=REPO)
    done.set()
    th.join()
    return out, alone and peak[0] <= 1  # (ours is one of them)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scenarios", default="A,C,D")
    ap.add_argument("--run", nargs="*", help="check these finished run folders instead (scenario from --scenarios, in order)")
    ap.add_argument("--settings", help="settings.json for scenario B")
    ap.add_argument("--exe")
    ap.add_argument("--out", default=os.path.join(REPO, "harness_runs", "hitch_check"))
    ap.add_argument("--thresholds", default=os.path.join(HERE, "hitch_thresholds.json"))
    ap.add_argument("--scale", type=float, default=1.0, help="multiply every limit (a slower machine)")
    ap.add_argument("--retries", type=int, default=0, help="rerun a failing scenario this many times")
    ap.add_argument("--wait-alone", type=float, default=1800.0, help="seconds to wait for other apps to exit")
    ap.add_argument("--alone-retries", type=int, default=2, help="reruns of a scenario that shared the machine")
    args = ap.parse_args()
    th = load_thresholds(args.thresholds)
    scens = [s.strip().upper() for s in args.scenarios.split(",") if s.strip()]
    if "B" in scens and not args.run and not args.settings:
        sys.exit("scenario B needs --settings <settings.json>")
    all_rows, all_fails, contended = [], [], []
    for i, scen in enumerate(scens):
        if args.run:
            if i >= len(args.run):
                break
            rows, fails, boot = check_run(args.run[i], scen, th, args.scale)
        else:
            tries = shared = 0
            while True:
                out, alone = run_scenario(scen, args)
                rows, fails, boot = check_run(out, scen, th, args.scale)
                if not alone:
                    if shared < args.alone_retries:
                        shared += 1
                        print("scenario %s shared the machine with another app; rerunning" % scen, flush=True)
                        continue
                    contended.append(scen)
                    fails = []
                    rows = [r[:5] + (None,) for r in rows]  # shown, not judged
                    break
                if not fails or tries >= args.retries:
                    break
                tries += 1
                print("scenario %s failed; retrying (%d/%d)" % (scen, tries, args.retries), flush=True)
        if boot is not None:
            print("%s: launch to first frame %.1f s" % (scen, boot / 1000.0))
        all_rows += rows
        all_fails += fails
    print("%-4s %-10s %7s %7s %7s %8s %8s  %s" % ("scen", "rate", "p50", "p99", "max", "p99 lim", "max lim", ""))
    for scen, rate, w, p99l, maxl, ok in all_rows:
        print("%-4s %-10s %7.1f %7.1f %7.1f %8.0f %8.0f  %s" % (scen, rate, w.get("p50", 0), w.get("p99", 0),
                                                              w.get("max", 0), p99l, maxl,
                                                              "contended" if ok is None else "ok" if ok else "FAIL"))
    if all_fails:
        print("\nFAILED:")
        for f in all_fails:
            print("  " + f)
        sys.exit(1)
    if contended:
        print("\nCONTENDED (another app ran during the scenario; not judged): " + ", ".join(contended))
        sys.exit(3)
    print("\nall within limits")


if __name__ == "__main__":
    main()
