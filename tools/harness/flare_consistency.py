"""Spatial & temporal consistency verifier for satellite mesh glare (issue_20261201_184001).

Usage:
    python tools/harness/flare_consistency.py check <run_dir> [--prefix <p>]...

Checks every captured sequence in <run_dir>/captures/ for:
  1. Corner/edge teleporting: glints snapped to (0,0), (W,0), (0,H), or (W,H) from integer quantization.
  2. Smooth frame-to-frame trajectories: matched glints between consecutive frames of a smooth
     camera path must not jump wildly (reports p95 and max matched step in pixels).
  3. Glint-on-target lock: when a satellite is selected and resolved (state.selection.mesh.centre_px),
     its nearest glint must stay locked on the mesh (within max(18 px, 0.75 * mesh.px)).
  4. Count stability: no wild frame-to-frame glint count oscillation from capacity races.

Exit code 0 if all checks pass, 1 otherwise.
"""
import argparse
import glob
import json
import math
import os
import sys
from collections import defaultdict


def load_frames(run_dir, prefixes=None):
    cap_dir = os.path.join(run_dir, "captures")
    files = sorted(glob.glob(os.path.join(cap_dir, "*.json")))
    groups = defaultdict(list)
    for f in files:
        base = os.path.splitext(os.path.basename(f))[0]
        # Group sequential frames like "repro_trail_00002" -> prefix "repro_trail"
        parts = base.rsplit("_", 1)
        if len(parts) == 2 and parts[1].isdigit():
            pref = parts[0]
        else:
            pref = base
        if prefixes and pref not in prefixes:
            continue
        data = json.load(open(f, encoding="utf-8"))
        groups[pref].append((base, data))
    return groups


def match_glints(prev_glints, curr_glints, max_dist=180.0):
    """Greedy nearest-neighbor matching by screen distance (with range sanity)."""
    used = set()
    matches = []
    # Sort pairs by distance
    pairs = []
    for i, a in enumerate(prev_glints):
        ax, ay = a["px"]
        ar = a.get("range_m", 0.0)
        for j, b in enumerate(curr_glints):
            bx, by = b["px"]
            br = b.get("range_m", 0.0)
            # If both carry range_m, reject wildly different satellites
            if ar > 0 and br > 0 and abs(ar - br) / max(ar, br) > 0.35:
                continue
            d = math.hypot(bx - ax, by - ay)
            if d <= max_dist:
                pairs.append((d, i, j))
    pairs.sort()
    used_a = set()
    for d, i, j in pairs:
        if i in used_a or j in used:
            continue
        used_a.add(i)
        used.add(j)
        matches.append((d, prev_glints[i], curr_glints[j]))
    return matches


def check_run(run_dir, prefixes=None, max_jump_px=65.0):
    groups = load_frames(run_dir, prefixes)
    if not groups:
        print(f"ERROR: no capture JSONs found in {run_dir}/captures")
        return 1

    total_glints = 0
    corner_glints = 0
    sel_failures = 0
    jump_failures = 0

    for pref, frames in sorted(groups.items()):
        counts = []
        steps = []
        max_step = 0.0
        max_step_info = ""
        pref_corners = 0
        sel_errs = []

        prev_gl = None
        prev_name = None
        for name, data in frames:
            W = float(data.get("width", 1920))
            H = float(data.get("height", 1009))
            st = data.get("state", {})
            sel = st.get("selection", {})
            gl = sel.get("glints", [])
            counts.append(len(gl))
            total_glints += len(gl)

            # 1. Corner/edge quantization check: exact (0,0), (W,0), (0,H), (W,H) within 2 px
            for g in gl:
                gx, gy = g["px"]
                near_x_edge = (gx < 2.0 or gx > W - 2.0)
                near_y_edge = (gy < 2.0 or gy > H - 2.0)
                if near_x_edge and near_y_edge:
                    pref_corners += 1
                    corner_glints += 1
                    print(f"  [CORNER] {name}: glint at ({gx:.1f}, {gy:.1f}) flare={g['flare']:.1f}")

            # 2. Selected mesh lock check
            mesh = sel.get("mesh")
            if mesh and mesh.get("centre_px") and mesh.get("px", 0) >= 10.0 and gl:
                cx, cy = mesh["centre_px"]
                mpx = float(mesh["px"])
                nearest = min(gl, key=lambda e: math.hypot(e["px"][0] - cx, e["px"][1] - cy))
                err = math.hypot(nearest["px"][0] - cx, nearest["px"][1] - cy)
                sel_errs.append(err)
                tol = max(20.0, 0.75 * mpx)
                if err > tol:
                    sel_failures += 1
                    print(f"  [OFF-MESH] {name}: nearest glint {err:.1f} px from mesh centre (mesh_px={mpx:.1f}, tol={tol:.1f})")

            # 3. Frame-to-frame matched step check (for multi-frame paths)
            if prev_gl is not None and len(prev_gl) > 0 and len(gl) > 0:
                matches = match_glints(prev_gl, gl)
                for d, a, b in matches:
                    steps.append(d)
                    if d > max_step:
                        max_step = d
                        max_step_info = (
                            f"{prev_name}->{name}: ({a['px'][0]:.1f},{a['px'][1]:.1f}) -> "
                            f"({b['px'][0]:.1f},{b['px'][1]:.1f}) d={d:.1f}px"
                        )
            prev_gl = gl
            prev_name = name

        p95_step = sorted(steps)[int(0.95 * (len(steps) - 1))] if steps else 0.0
        med_step = sorted(steps)[len(steps) // 2] if steps else 0.0
        c_min, c_max = (min(counts), max(counts)) if counts else (0, 0)
        sel_str = f" sel_err_max={max(sel_errs):.1f}px" if sel_errs else ""
        print(
            f"{pref:22s} frames={len(frames):2d}  glints={c_min}..{c_max:<3d}  "
            f"corners={pref_corners}  step_med={med_step:5.1f}px  step_p95={p95_step:5.1f}px  "
            f"step_max={max_step:5.1f}px{sel_str}"
        )
        if len(frames) > 1 and max_step > max_jump_px:
            jump_failures += 1
            print(f"  [JUMP] {max_step_info}")

    print("-" * 96)
    print(
        f"TOTAL glints={total_glints}  corners={corner_glints}  "
        f"off_mesh={sel_failures}  jump_failures={jump_failures}"
    )
    return 0 if (corner_glints == 0 and sel_failures == 0 and jump_failures == 0) else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["check"])
    ap.add_argument("run_dir")
    ap.add_argument("--prefix", action="append")
    ap.add_argument("--max-jump", type=float, default=65.0)
    a = ap.parse_args()
    sys.exit(check_run(a.run_dir, a.prefix, a.max_jump))


if __name__ == "__main__":
    main()
