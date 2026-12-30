"""Launch spacing for the harness (docs/HARNESS.md, "Launch spacing").

Relaunching the app right after it exits is the pattern the machine freezes cluster on
(docs/FREEZES.md: selftest's det_a exited and det_b, launched 2 s later, froze the machine).
Every launch waits until COOLDOWN_S have passed since the last app exit AND since the last
launch, and until fewer than MAX_APPS app processes are running; run.py and live.py record the
exit here. Standard library only.

The state is MACHINE-WIDE (not per checkout), so agents working in separate git worktrees share
one gate: %LOCALAPPDATA%/SatLightSimHarness (override with SATLIGHT_HARNESS_STATE). The running
count comes from the process list (any SAT_LIGHT_SIM* / SatLightSim* exe, the user's own
included), so a crashed run never leaves a stale slot behind. A crash records no exit: the first
launcher that finds no app and no exit since the last launch records one and waits the full time. SATLIGHT_HARNESS_MAX_APPS sets the
cap (default 1). Waiting launchers are served in arrival order (a ticket queue, see wait()).
"""
import os
import re
import subprocess
import tempfile
import time

STATE_DIR = os.environ.get("SATLIGHT_HARNESS_STATE") or os.path.join(
    os.environ.get("LOCALAPPDATA") or tempfile.gettempdir(), "SatLightSimHarness")
STAMP = os.path.join(STATE_DIR, ".last_app_exit")
LAUNCH_STAMP = os.path.join(STATE_DIR, ".last_app_launch")
LOCK = os.path.join(STATE_DIR, ".launch.lock")
QUEUE_DIR = os.path.join(STATE_DIR, "queue")   # one ticket per waiting launcher, served oldest first
TICKET_STALE_S = 20.0                           # a waiter refreshes its ticket every 2 s; older = its launcher died
COOLDOWN_S = 30.0
MAX_APPS = int(os.environ.get("SATLIGHT_HARNESS_MAX_APPS", "1"))   # 1 since 2026-11-10 (user: two apps sharing the GPU made every run slower)
UNKNOWN = 999                                   # running_apps() when the process list cannot be read: wait, never launch
_APP_RE = re.compile(r"^sat_?light_?sim", re.IGNORECASE)


def _process_names():
    """Every process's file name. Windows: a Toolhelp snapshot (about a millisecond; tasklist took 15 s, its timeout, while
    two builds ran, 2026-12-22)."""
    if os.name != "nt":
        out = subprocess.run(["ps", "-eo", "comm="], capture_output=True, text=True, timeout=15).stdout
        return [os.path.basename(line.strip()) for line in out.splitlines()]
    import ctypes
    from ctypes import wintypes

    class Entry(ctypes.Structure):                       # PROCESSENTRY32W
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                    ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                    ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", wintypes.LONG), ("dwFlags", wintypes.DWORD),
                    ("szExeFile", wintypes.WCHAR * 260)]

    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    k.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    for f in (k.Process32FirstW, k.Process32NextW):
        f.argtypes, f.restype = [wintypes.HANDLE, ctypes.POINTER(Entry)], wintypes.BOOL
    k.CloseHandle.argtypes = [wintypes.HANDLE]
    snap = k.CreateToolhelp32Snapshot(2, 0)              # TH32CS_SNAPPROCESS
    if snap in (None, ctypes.c_void_p(-1).value):
        raise OSError("no process snapshot")
    names, e = [], Entry()
    e.dwSize = ctypes.sizeof(Entry)
    try:
        more = k.Process32FirstW(snap, ctypes.byref(e))
        while more:
            names.append(e.szExeFile)
            more = k.Process32NextW(snap, ctypes.byref(e))
    finally:
        k.CloseHandle(snap)
    return names


def running_apps():
    """Number of app processes running on this machine (any build, any checkout). An unreadable process list counts as
    full: answering 0 let four apps run at once (2026-12-21). wait() asks again every 2 s."""
    try:
        names = _process_names()
    except (OSError, subprocess.SubprocessError):
        return UNKNOWN
    if not names:                         # an empty list is a failed query, never a machine without processes
        return UNKNOWN
    return sum(1 for n in names if _APP_RE.match(n))


def _age(path):
    try:
        return time.time() - os.path.getmtime(path)
    except OSError:
        return None


def _touch(path):
    try:
        os.makedirs(STATE_DIR, exist_ok=True)
        with open(path, "w") as f:
            f.write(str(time.time()))
    except OSError:
        pass


def _try_lock():
    os.makedirs(STATE_DIR, exist_ok=True)
    age = _age(LOCK)
    if age is not None and age > 60:      # a waiter died holding it
        try:
            os.remove(LOCK)
        except OSError:
            pass
    try:
        os.close(os.open(LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY))
        return True
    except OSError:
        return False


def _take_ticket():
    os.makedirs(QUEUE_DIR, exist_ok=True)
    path = os.path.join(QUEUE_DIR, f"{time.time_ns():020d}_{os.getpid()}.tkt")
    with open(path, "w") as f:
        f.write(str(os.getpid()))
    return path


def _place(ticket):
    """How many live tickets are ahead of ours (0 = our turn). A ticket whose waiter has not refreshed it
    for TICKET_STALE_S died (killed launcher) and is removed, so a crash never blocks the queue."""
    try:
        os.utime(ticket, None)
    except OSError:                       # someone reaped it (e.g. after a long suspend): recreate it, same place
        open(ticket, "w").close()
    mine = os.path.basename(ticket)
    ahead = 0
    for name in sorted(os.listdir(QUEUE_DIR)):
        if name >= mine:
            break
        age = _age(os.path.join(QUEUE_DIR, name))
        if age is not None and age > TICKET_STALE_S:
            try:
                os.remove(os.path.join(QUEUE_DIR, name))
            except OSError:
                pass
            continue
        ahead += 1
    return ahead


def wait(cooldown=COOLDOWN_S):
    """Block until a launch is allowed, then record the launch. Call right before starting the app.

    Launchers are served FIRST COME, FIRST SERVED (2026-11-11): each takes a ticket in QUEUE_DIR and only
    the oldest live ticket may launch. Before this every waiter polled the gate every 2 s and the first to
    poll after a slot freed won, so one agent waited ~1 h 45 min while two others took turns."""
    said = None
    ticket = _take_ticket()
    try:
        while True:
            ahead = _place(ticket)
            if ahead:
                why = f"queued: {ahead} launcher(s) ahead"
            elif _try_lock():
                try:
                    e, l, n = _age(STAMP), _age(LAUNCH_STAMP), running_apps()
                    if n == 0 and l is not None and (e is None or e > l):
                        # No app runs, yet no exit was recorded since the last launch: it crashed or was killed, at an
                        # unknown moment. The spacing counts from now (2026-12-30: an app started 1 s after a driver fault).
                        _touch(STAMP)
                        e = 0.0
                    left = max(cooldown - e if e is not None else 0.0, cooldown - l if l is not None else 0.0, 0.0)
                    if left <= 0 and n < MAX_APPS:
                        _touch(LAUNCH_STAMP)
                        return
                    why = ("the process list cannot be read" if n == UNKNOWN
                           else f"{n} app(s) running (max {MAX_APPS})" if n >= MAX_APPS
                           else f"spacing: {left:.0f} s since the last app launch/exit")
                finally:
                    try:
                        os.remove(LOCK)
                    except OSError:
                        pass
            else:
                why = "another launcher holds the gate"
            if why != said:
                print(f"launch gate: waiting ({why})", flush=True)
                said = why
            time.sleep(2.0)
    finally:
        try:
            os.remove(ticket)
        except OSError:
            pass


def mark_exit():
    """Record that an app process has just exited."""
    _touch(STAMP)
