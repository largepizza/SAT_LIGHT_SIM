"""Plays a baked storm library (tools/storm_bake, storms.slib) into a storm folder the bench can judge: what the packing loses.

    python tools/storm_bench/unpack_slib.py assets/storms/storms.slib <out folder> [--storm 0] [--dx 125] [--half 12000] [--from 0] [--to 6120] [--step 300]
    ... --source <storm folder>   writes the simulation's own frames with the same density rule beside it (<out>_source) and prints the overlap

The density is the app's rule in short: body density right up to the margin, so both pictures differ by shape alone.
"""
import argparse, json, os, sys
import numpy as np
from scipy import ndimage as nd
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'storm_bake'))
import bake


def write(out, name, fr, dx, step, t0, trop):
    os.makedirs(out, exist_ok=True); nz, ny, nx = fr[0].shape
    for i, m in enumerate(fr):
        z = (np.arange(nz) + .5)[:, None, None] * dx; ice = np.clip((z - 6000) / 2500, 0, 1); q = 7e-4 * np.clip(m / (1.3 * dx), 0, 1)
        (q * (1 - ice)).astype(np.float16).tofile(f'{out}/qc_{i:04d}.f16'); (q * 2 * ice).astype(np.float16).tofile(f'{out}/qi_{i:04d}.f16')
    json.dump(dict(name=name, source='unpack_slib', nx=nx, ny=ny, nz=nz, dx_m=dx, dz_m=dx, nt=len(fr), dt_s=step, t0_s=t0, ground_z_m=0, move=[0, 0], tropopause_m=trop, fields=['qc', 'qi']), open(f'{out}/storm.json', 'w'))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); p.add_argument('slib'); p.add_argument('out'); p.add_argument('--storm', type=int, default=0); p.add_argument('--level', type=int, default=0)
    p.add_argument('--dx', type=float, default=125); p.add_argument('--half', type=float, default=12000); p.add_argument('--top', type=float, default=15000); p.add_argument('--from', dest='a', type=float, default=0); p.add_argument('--to', dest='b', type=float, default=1e9); p.add_argument('--step', type=float, default=300)
    p.add_argument('--source'); p.add_argument('--clock', type=float, default=-1); o = p.parse_args(); P = bake.Player(o.slib, o.storm, o.level); F = P.h['frames']; T = np.arange(o.a, min(o.b, F[-1]['t'] - 1) + .5, o.step)
    n, nz = int(round(2 * o.half / o.dx)), int(round(o.top / o.dx)); c = (np.arange(n) + .5) * o.dx - o.half; z = (np.arange(nz) + .5) * o.dx; Z, Y, X = np.meshgrid(z, c, c, indexing='ij')
    fr = []
    for t in T: fr.append(P.margin(float(t), Z, Y, X).astype(np.float32)); print(f'{t:.0f} s', end=' ', flush=True)
    write(o.out, P.h['name'] + '_baked', fr, o.dx, o.step, o.a, P.h['tropo']); print('->', o.out)
    if not o.source: return
    S = bake.Storm(o.source); sig = lambda i: bake.SIG_W * S.read('qc', i) + bake.SIG_I * S.read('qi', i); C = (np.arange(S.nx) + .5) * S.dx
    # the baked clock and axis against the source's: the start with most cloud in common, the axis from the middle of the mask
    def grid(i, org):
        q = np.log(np.maximum(sig(i), 3e-5) / bake.THR); g = nd.map_coordinates(q, [Z / S.dz - .5, (Y + org[1]) / S.dx - .5, (X + org[0]) / S.dx - .5], order=1, mode='nearest')
        b = g > 0; return np.where(b, nd.distance_transform_edt(b) - .5, .5 - nd.distance_transform_edt(~b)).astype(np.float32) * o.dx
    com = lambda m: np.array([(m.sum(ax) * c).sum() / max(1, m.sum()) for ax in ((0, 1), (0, 2))]); i0 = 0
    def axis(i, a):      # the axis at one time: the middles of both masks laid on each other, then once more on the resampled one
        s = sig(i) > bake.THR; org = np.array([(s.sum((0, 1)) * C).sum(), (s.sum((0, 2)) * C).sum()]) / max(1, s.sum()) - com(a); return org + com(grid(i, org) > 0) - com(a)
    while i0 < S.nt and not (sig(i0) > bake.THR).any(): i0 += 1      # the baked clock starts with the first cloud
    if o.clock >= 0: i0 = int(round(o.clock / S.dt))
    ks = [j for j, m in enumerate(fr) if (m > 0).sum() > 200 and i0 + T[j] / S.dt < S.nt]; ax = np.array([axis(int(round(i0 + T[j] / S.dt)), fr[j] > 0) for j in ks])
    fit = [np.polyfit(T[ks], ax[:, q], 1) for q in (0, 1)]; best = (0, i0 * S.dt, None)      # one steady drift for the whole life, as the baker stores it
    print('source clock +%.0f s, axis %.0f %.0f, drift %.2f %.2f m/s, scatter round it %.0f m' % (best[1], fit[0][1], fit[1][1], fit[0][0], fit[1][0], np.abs(ax - np.stack([np.polyval(f, T[ks]) for f in fit], 1)).mean())); sr = []
    for t, m in zip(T, fr):
        i = min(S.nt - 1, int(round((t + best[1]) / S.dt))); g = grid(i, np.array([np.polyval(f, t) for f in fit])); sr.append(g); a, b = m > 0, g > 0; e = np.abs(np.clip(m, -400, 400) - np.clip(g, -400, 400))[np.abs(g) < 300]
        print('%5.0f s  overlap %.3f  size %.2f  surface off by %.0f m' % (t, (a & b).sum() / max(1, (a | b).sum()), a.sum() / max(1, b.sum()), e.mean() if e.size else 0), flush=True)
    write(o.out + '_source', P.h['name'] + '_source', sr, o.dx, o.step, o.a, P.h['tropo'])


main()
