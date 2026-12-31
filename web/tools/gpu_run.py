"""A browser run on the real graphics card, in turn with the desktop harness.

    python web/tools/gpu_run.py --out <dir> [run.js options]

Waits in the harness's launch queue (tools/harness/launchgate.py) like any desktop run, and keeps its place at the head
until the browser has closed: a desktop app never starts beside it, and the browser never starts beside a desktop app.
Everything after the script's name goes to run.js (--tool <name.js> first: to that one), with --gpu added. Keep a run short: others may be waiting.
Exits with that tool's code: run.js names each command that failed and exits 1, unless given --may-fail.
"""
import os
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "harness"))
import launchgate as gate  # noqa: E402


def main():
    if {"-h", "--help"} & set(sys.argv[1:]):
        print(__doc__)
        return 0
    ticket, said, ran, done = gate._take_ticket(), None, False, threading.Event()
    try:
        while True:
            ahead = gate._place(ticket)
            age = min((a for a in (gate._age(gate.STAMP), gate._age(gate.LAUNCH_STAMP)) if a is not None), default=1e9)
            n = gate.running_apps() if not ahead else 0
            if not ahead and not n and age >= gate.COOLDOWN_S:
                break
            why = f"{ahead} ahead" if ahead else "an app is running" if n else "launch spacing"
            if why != said:
                print("waiting:", why, flush=True)
                said = why
            time.sleep(2.0)

        def hold():
            while not done.wait(2.0):
                gate._place(ticket)
        threading.Thread(target=hold, daemon=True).start()
        gate._touch(gate.LAUNCH_STAMP)
        ran = True
        print("running", time.strftime("%H:%M:%S"), flush=True)
        args, tool = sys.argv[1:], "run.js"
        if args[:1] == ["--tool"]:
            tool, args = args[1], args[2:]
        rc = subprocess.call(["node", os.path.join(HERE, tool), "--gpu", *args])
        if rc not in (0, 1):  # (0xC0000005, 0xC0000409: node crashed; 0xFFFFFFFF: stopped from PowerShell. Git Bash says 127 for all of them)
            print(f"ended: code {rc & 0xFFFFFFFF:#x}", time.strftime("%H:%M:%S"), flush=True)
        return rc
    finally:
        if ran:
            gate.mark_exit()
        done.set()
        try:
            os.remove(ticket)
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
