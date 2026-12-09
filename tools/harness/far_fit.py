"""Fit the far cloud layer's free constants to the volumetric march (the reference), in ONE live app.

    python tools/harness/live.py start --window 1920x1009
    tools/harness/.venv/Scripts/python tools/harness/far_fit.py <out dir> [--report <issue dir>]
    python tools/harness/live.py stop

The far layer (cloud_v2_far.comp, cloud_refl.comp Part B) is lit by the march's own source terms on a slab
(shaders/include/cv2_far_lit.glsl); what a slab cannot know (the 3D tops' self-shadow, the cells' sides, a deck's
opacity) is in seven settings: "Far cloud layer sunlight / sky light / density / slant coverage / coverage bias /
edge softness / low-Sun light". This renders the march alone (far layer off) at five views 300-1500 km once (four
under a 6-deg Sun, one high-Sun tropical deck; `--iters N` coordinate rounds, default 4), then the far layer alone
for each candidate, and scores tile STATISTICS (never pixel-aligned tiles: two renderers'
cells do not coincide, and a per-tile error rewards a grey blur). Coordinate search, ~60 evaluations, ~20 min.
Bake the result (2 significant figures) into SatelliteSim.h. docs/subsystems/clouds.md "The far layer lit by the
march's terms" has the 2026-11-30 run. Re-run it after a change to the march's lighting.
"""
import json, subprocess, sys, time, os, glob, numpy as np
from PIL import Image
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
LIVE = [sys.executable, ROOT + "/tools/harness/live.py"]
VIEWS = [("A510obl", None), ("B510nadir", "camera az=90 el=-89 fov=60"),
         ("C1500", "observer lat=-38.17 lon=-73.40 alt=1500000; camera az=90 el=-60 fov=50"),
         ("D300", "observer lat=-38.17 lon=-73.40 alt=300000; camera az=90 el=-35 fov=60"),
         # (2026-12-08, issue_20261208_232440) a near-overcast tropical deck under a 75-deg Sun, nadir from 600 km: the four
         # views above all have the Sun 6 deg up, and a fit on them alone left a high-Sun deck a translucent blue-grey.
         ("E600deck", "@user_data/reports/issue_20261208_232440 shot=1; observer lat=8.7718 lon=149.1373 alt=600000; "
                      "camera az=48.4 el=-88.66 fov=53.76")]
REPORT = "user_data/reports/issue_20261130_225726"
HEAD = ['report load "{report}" shot=2 trail=off', 'select none',
        'set clouds_v2.far_keep_storms 0']
PARAMS = [  # key, lo, hi, start
    ("clouds_v2.far_layer_sun_gain", 0.3, 1.5, 0.46),
    ("clouds_v2.far_layer_sky_gain", 0.4, 2.0, 0.75),
    ("clouds_v2.far_layer_density", 0.05, 3.0, 0.26),
    ("clouds_v2.far_layer_slant", 0.0, 3.0, 0.0),
    ("clouds_v2.far_layer_cover_bias", -0.3, 0.3, -0.19),
    ("clouds_v2.far_layer_softness", 0.2, 4.0, 1.7),
    ("clouds_v2.far_layer_low_sun", 0.0, 3.0, 0.21),
]
def send(cmds):
    p = subprocess.run(LIVE + ["send", "; ".join(cmds)], capture_output=True, text=True, cwd=ROOT, timeout=600)
    return p.stdout
def livedir():
    st = json.loads(subprocess.run(LIVE + ["status"], capture_output=True, text=True, cwd=ROOT).stdout)
    return st.get("run_dir") or st.get("dir") or st
def lin(p):
    a = np.asarray(Image.open(p).convert('RGB')).astype(np.float64) / 255.0
    return np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
def tiles(a, k):
    h, w, _ = a.shape; h -= h % k; w -= w % k
    return a[:h, :w].reshape(h // k, k, w // k, k, 3).mean(axis=(1, 3))
LW = np.array([0.2126, 0.7152, 0.0722])
def score(m, f, verbose=False):
    # Statistics, not pixel-aligned tiles: two renderers' cloud patterns never coincide cell for cell, and a per-tile error
    # rewards a blurred grey average. e1: 96-px tile means (the large-scale look); e2: the distribution of 8-px tile
    # luminance; e3: the colour of the cloudy (top 20%) 8-px tiles.
    tm, tf = tiles(m, 96), tiles(f, 96)
    earth = (tm @ LW > 0.01) | (tf @ LW > 0.01)
    e1 = np.abs(np.log((tm + 0.01) / (tf + 0.01)))[earth].mean()
    am, af = tiles(m, 8), tiles(f, 8)
    sm, sf = am @ LW, af @ LW
    ea = (sm > 0.01) | (sf > 0.01)
    qs = [0.25, 0.5, 0.75, 0.9, 0.97]
    qm, qf = np.quantile(sm[ea], qs), np.quantile(sf[ea], qs)
    e2 = np.abs(np.log((qm + 0.01) / (qf + 0.01))).mean()
    cm = am[ea & (sm >= np.quantile(sm[ea], 0.8))].mean(0); cf = af[ea & (sf >= np.quantile(sf[ea], 0.8))].mean(0)
    e3 = np.abs(np.log((cm + 0.01) / (cf + 0.01))).mean()
    if verbose: print(f"   e1 {e1:.3f} e2 {e2:.3f} e3 {e3:.3f}  q march {np.round(qm,3)} far {np.round(qf,3)}  cloudRGB march {np.round(cm,3)} far {np.round(cf,3)}")
    return e1 + e2 + e3
def repo_path(rel):
    """A path in the repository's user data: this checkout's, else the main checkout's (user_data/ is gitignored, so a
    worktree has none: the reports live in the main checkout)."""
    for base in (ROOT, os.path.dirname(subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                                      capture_output=True, text=True, cwd=ROOT).stdout.strip())):
        q = os.path.abspath(os.path.join(base, rel))
        if os.path.exists(q): return q.replace("\\", "/")
    sys.exit(f"far_fit: {rel} not found (this checkout or the main one)")
def view_cmds(cam, params):
    """A view's commands. '@<issue dir> shot=N' first loads that report (its time and settings), then re-applies the
    fit's settings (params: the candidate's `set` lines and the far layer's share)."""
    if not cam: return []
    parts = cam.split("; ")
    if parts[0].startswith("@"):
        rep, shot = parts[0][1:].split(" ")
        path = repo_path(rep)
        return [f'report load "{path}" {shot} trail=off', 'time pause', 'select none', 'set clouds_v2.far_keep_storms 0']                + params + parts[1:]
    return parts
def main():
    global HEAD
    out = sys.argv[1]
    rep = sys.argv[sys.argv.index("--report") + 1] if "--report" in sys.argv else REPORT
    HEAD = [h.replace("{report}", repo_path(rep)) for h in HEAD]
    os.makedirs(out, exist_ok=True)
    rd = None
    # references (the march), captured once in this app
    cmds = list(HEAD)
    for v, cam in VIEWS:
        cmds += view_cmds(cam, [])
        cmds += ['set clouds_v2.far_layer_from_km 100000', 'set clouds_v2.far_layer_full_km 100001',
                 'wait settle', 'wait 300' if (cam or "").startswith("@") else 'wait 160', f'capture ref_{v}']
    send(cmds)
    st = livedir(); print("live:", st)
    rdir = st if isinstance(st, str) else None
    cap = lambda name: sorted(glob.glob(os.path.join(rdir, "captures", name + ".png")))[-1]
    refs = {v: lin(cap(f"ref_{v}")) for v, _ in VIEWS}
    n_eval = [0]
    def evaluate(x, verbose=False):
        n_eval[0] += 1; tag = f"e{n_eval[0]:03d}"
        sets = [f"set {k} {val:.4f}" for (k, *_), val in zip(PARAMS, x)]
        sets += ['set clouds_v2.far_layer_from_km 1', 'set clouds_v2.far_layer_full_km 2']
        cmds = list(HEAD) + sets
        for v, cam in VIEWS:
            cmds += view_cmds(cam, sets)
            cmds += ['wait settle', 'wait 20', f'capture {tag}_{v}']
        send(cmds)
        s = 0.0
        for v, _ in VIEWS:
            f = lin(cap(f"{tag}_{v}"))
            sv = score(refs[v], f, verbose); s += sv
            if verbose: print(f"  {v} {sv:.4f}")
        print(f"{tag} {s:.4f} " + " ".join(f"{val:.3f}" for val in x), flush=True)
        return s
    lo = np.array([p[1] for p in PARAMS]); hi = np.array([p[2] for p in PARAMS])
    x = np.array([p[3] for p in PARAMS], dtype=float)
    best = evaluate(x, True)
    step = (hi - lo) * 0.15
    # coordinate search with shrinking steps
    iters = int(sys.argv[sys.argv.index("--iters") + 1]) if "--iters" in sys.argv else 4
    for it in range(iters):
        for i in range(len(x)):
            for sgn in (+1, -1):
                y = x.copy(); y[i] = np.clip(y[i] + sgn * step[i], lo[i], hi[i])
                if y[i] == x[i]: continue
                s = evaluate(y)
                if s < best:
                    best, x = s, y
                    # keep going in that direction
                    while True:
                        z = x.copy(); z[i] = np.clip(z[i] + sgn * step[i], lo[i], hi[i])
                        if z[i] == x[i]: break
                        sz = evaluate(z)
                        if sz < best: best, x = sz, z
                        else: break
                    break
        step *= 0.5
        print(f"--- iter {it} best {best:.4f} " + " ".join(f"{k.split('.')[-1]}={v:.3f}" for (k, *_), v in zip(PARAMS, x)), flush=True)
    evaluate(x, True)
    json.dump({k: float(v) for (k, *_), v in zip(PARAMS, x)} | {"score": best}, open(os.path.join(out, "best.json"), "w"), indent=1)
main()
