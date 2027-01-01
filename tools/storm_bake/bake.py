#!/usr/bin/env python3
"""Storm volumes (tools/storm_sim, tools/storm_bench: storms/FORMAT.md) -> the storm library the app plays (storms.slib).

    python tools/storm_bake/bake.py bake  <storm folder> --class ordinary --out <work>/cell_a.stm   # one storm (minutes)
    python tools/storm_bake/bake.py pack  <a.stm> <b.stm> ... --out assets/storms/storms.slib       # the library
    python tools/storm_bake/bake.py sides <a.stm> ...                                               # straight sides? (bake and pack ask too)
    python tools/storm_bake/bake.py refit <a.stm> --out <b.stm>                                     # the motion again where clear air was lifted
    python tools/storm_bake/bake.py age   <storm folder> --out <folder>                             # minutes since each cloud's air last rose (an hour)
    python tools/storm_bake/bake.py ice   <storm folder> <a.stm> --age <folder> --out <b.stm>       # the softness by that age (a minute); then pack
    python tools/storm_bake/bake.py info  <file.stm | storms.slib>                                  # sizes, life table
    python tools/storm_bake/bake.py check <storm folder> <a.stm | storms.slib --name n>             # every key: clear air that reads as cloud?
    python tools/storm_bake/bake.py synth <storm folder>                                            # a small test storm (no simulator)

What a KEY FRAME holds, on a grid of NX x NX x NZ voxels over a box of its own (it grows with the storm, so a young tower gets
fine voxels), at three levels (full, half, quarter):
  margin  1 byte: the signed distance to the cloud's surface in metres (> 0 inside), clamped, finest near 0 (enc_margin)
  motion  RGBA8 at a quarter of the margin's grid, twice (m/s): how the SHAPE moves until the NEXT key (fitted so that frame k moved
          forward and frame k + 1 moved back agree half way: a turret's cap climbs at half its air's speed), and how the AIR moves
          (the simulation's; it carries the billows' noise) with the cloud's SOFTNESS (alpha: 0 crisp billows .. 1 thin, fibrous old ice)
  map     four more slices (the same) of the motion texture per level: the column's top and base at this key and at the next
Frame times, boxes, tops, rain core and vigour are in the JSON header. Coordinates: x downwind, z up from the ground, the storm's own
(moving) low-level axis at x = y = 0. The app reads all of it as a pure function of the storm's age (SatelliteSimStormVol.cpp).
Needs numpy and scipy.
"""
import argparse, json, os, struct, sys, time, zlib
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from scipy import ndimage as nd

NX, NZ = 192, 96                    # level 0 of the margin; the motion is a quarter of it, levels 1 and 2 are / 2 and / 4
NQ, MQ = NX // 4, NZ // 4           # the motion's grid (a quarter: 27 m of mismatch where half has 18, a fifth of the bytes)
MZ = 2 * MQ + 4                     # the motion texture's slices: MQ of the shape's motion, MQ of the air's, the map's 4 (every level divides evenly)
K_M, M_LO, M_HI = 600.0, -1000.0, 1000.0
V_MAX = 32.0                        # m/s at the ends of a motion byte
H_MAX = 20400.0                     # m at 255 in the map (80 m a step)
SIG_W, SIG_I, SIG_R = 150.0, 41.0, 1.5   # m2/kg (FORMAT.md)
THR = 6.0e-4                        # 1/m: the extinction the surface stands at


def enc_margin(m):
    m = np.clip(m, M_LO, M_HI)
    return np.clip(np.rint(255.0 * (0.5 + 0.5 * m / (np.abs(m) + K_M))), 0, 255).astype(np.uint8)


def dec_margin(c):
    t = np.clip(c / 255.0 * 2.0 - 1.0, -0.9, 0.9)
    return K_M * t / (1.0 - np.abs(t))


class Storm:
    def __init__(self, d):
        self.dir = d
        self.j = json.load(open(os.path.join(d, "storm.json")))
        for k in ("nx", "ny", "nz", "nt"):
            setattr(self, k, int(self.j[k]))
        self.dx, self.dz, self.dt, self.t0 = (float(self.j[k]) for k in ("dx_m", "dz_m", "dt_s", "t0_s"))
        while self.nt > 0 and not os.path.exists(self.path("qc", self.nt - 1)):   # (a simulation may still be running)
            self.nt -= 1

    def path(self, f, i):
        return os.path.join(self.dir, f"{f}_{i:04d}.f16")

    def has(self, f):
        return os.path.exists(self.path(f, 0))

    def read(self, f, i):
        n = self.nx * self.ny * self.nz
        if not os.path.exists(self.path(f, i)):
            return np.zeros((self.nz, self.ny, self.nx), np.float32)
        a = np.fromfile(self.path(f, i), np.float16, n)
        return a.reshape(self.nz, self.ny, self.nx).astype(np.float32)


def fields(S, i):
    """One source frame: the extinction (1/m), the ice's share of it, and what is cloud. `ex` (kg/m3, signed: the condensate inside,
    less the vapour missing outside) places the edge between the cells where the simulation wrote it."""
    qi = SIG_I * S.read("qi", i)
    tot = SIG_W * S.read("qc", i) + qi
    if S.has("ex"):
        ex = S.read("ex", i) - THR / SIG_W
        return tot, qi, ex > 0.0, ex / (np.abs(ex) + 2.0e-4)
    return tot, qi, tot > THR, None


def walls(S, z=None):
    """Metres to the domain's nearest side wall (y, x): cloud there is cut by the domain."""
    f = lambda n: np.minimum(np.arange(n) + 0.5, n - np.arange(n) - 0.5) * S.dx
    return np.minimum(f(S.ny)[:, None], f(S.nx)[None, :])


def kept(on, S, w=None):
    """The cells of the storm itself, without what is not: bits standing alone low down, and the skin of cloud a cold pool draws along the
    condensation level round the trunk (the app's own cumulus field stands there).
    w (m/s up): with it the low cloud near an updraft always stays, a piece of its own or not. Without that rule a young storm lost its
    small turrets and stood as a bare pole (0.46 of the source's cloud at 10 minutes)."""
    on = on.copy()
    if not on.any():
        return on
    z = (np.arange(S.nz) + 0.5) * S.dz
    lo, hi = np.searchsorted(z, 1600.0), np.searchsorted(z, 2100.0) + 1
    top = np.nonzero(on.any((1, 2)))[0][-1]
    if z[top] > 3000.0:
        keep = nd.binary_dilation(on[lo:hi].any(0), iterations=2)
        fed = np.zeros_like(keep)
        if w is not None:
            up = ((w > 2.0) & on)[: np.searchsorted(z, 5000.0)].sum(0) >= 2
            r = lambda m: nd.distance_transform_edt(~up) * S.dx < m if up.any() else np.zeros_like(up)
            keep, fed = (keep & r(6000.0)) | r(700.0), r(2500.0)
        on[:lo] &= keep
    else:
        fed = np.ones(on.shape[1:], bool)
    lab, n = nd.label(on)
    if n > 1:
        size = np.bincount(lab.ravel(), minlength=n + 1); size[0] = 0
        wall = np.zeros(n + 1, bool)
        wall[np.unique(lab[:, walls(S) < 2.0 * S.dx])] = True
        tops, feet = np.zeros(n + 1, int), np.zeros(n + 1, int)
        for k in range(S.nz):
            tops[np.unique(lab[k])] = k
            feet[np.unique(lab[S.nz - 1 - k])] = S.nz - 1 - k
        big = size.max()
        ok = (size >= 0.25 * big) | ((z[tops] > 5000.0) & (size >= np.where(z[feet] > 5000.0, 0.01, 0.1) * big))
        f = np.unique(lab[:, fed])                                   # (a thin stalk off to the side is not the storm, however it rises)
        ok[f[size[f] >= np.where(z[feet[f]] < 2100.0, 0.04, 0.1) * big]] = True
        ok &= size >= 6
        ok &= ~wall | (size == big)
        ok[0] = False
        on = ok[lab]
    return on


def soft(sig, on):
    """sig where `on` stands, with one cell round it."""
    return np.where(nd.binary_dilation(on, iterations=1), sig, 0.0).astype(np.float32)


KEEP_S = 100.0                      # s: how gradually a low piece comes and goes


def kept_share(S, tmp, i):
    """0..1 a cell: how much of the cloud here kept() keeps over the minutes round frame i. The choice is made piece by piece, so one
    frame's answer jumps when two pieces touch (cell250: 65 low cells in 15 s where the cloud itself changes 10); the share carries it
    over minutes. A ratio, not a mean of masks: cloud that moves and is always kept has 1 everywhere."""
    num = den = 0.0
    n = int(2.5 * KEEP_S / S.dt)
    for j in range(max(0, i - n), min(S.nt, i + n + 1)):
        w = np.exp(-0.5 * ((j - i) * S.dt / KEEP_S) ** 2)
        q = np.load(os.path.join(tmp, f"s{j:04d}.npy"))
        a = [np.unpackbits(b)[: S.nz * S.ny * S.nx].reshape(S.nz, S.ny, S.nx).astype(np.float32) for b in q]
        num, den = num + w * a[1], den + w * a[0]
    num, den = nd.gaussian_filter(num, 1.0), nd.gaussian_filter(den, 1.0)
    return np.clip((num + 1e-5) / (den + 1e-5), 0.0, 1.0)


def scan(a):
    """Pass 1, one source frame: extents, the low trunk's centre, top, volume."""
    d, i, tmp = a
    S = Storm(d)
    sig, _, raw, _ = fields(S, i)
    up = S.read("w", i) if S.has("w") else None
    on = kept(raw, S, up)
    np.save(os.path.join(tmp, f"s{i:04d}.npy"), np.stack([np.packbits(raw), np.packbits(on)]))
    sig = soft(sig, on)
    if S.has("ex"):
        sig = np.where(on, np.maximum(sig, 2.0 * THR), 0.0)
    r = dict(i=i, t=S.t0 + i * S.dt, any=bool(on.any()), up=0.0 if up is None or not on.any() else float(np.quantile(up[on], 0.995)))
    if not r["any"]:
        return r
    zz = np.nonzero(on.any((1, 2)))[0]; yy = np.nonzero(on.any((0, 2)))[0]; xx = np.nonzero(on.any((0, 1)))[0]
    r.update(x0=(xx[0]) * S.dx, x1=(xx[-1] + 1) * S.dx, y0=yy[0] * S.dx, y1=(yy[-1] + 1) * S.dx,
             base=zz[0] * S.dz, top=(zz[-1] + 1) * S.dz, vol=float(on.sum()) * S.dx * S.dx * S.dz)
    # the trunk: the cloud under 6 km (or under 60% of the top)
    kz = max(1, int(min(6000.0, 0.6 * r["top"]) / S.dz))
    w = np.minimum(sig[:kz], 0.05).sum(0)
    s = float(w.sum())
    if s > 0.0:
        r.update(cx=float((w.sum(0) * (np.arange(S.nx) + 0.5)).sum() / s) * S.dx,
                 cy=float((w.sum(1) * (np.arange(S.ny) + 0.5)).sum() / s) * S.dx, low=s * S.dx * S.dx * S.dz)
    else:
        r.update(cx=None, cy=None, low=0.0)
    if S.has("qr"):
        q = SIG_R * S.read("qr", i)[: max(1, int(2500.0 / S.dz))].mean(0)
        qs = float(q.sum())
        if qs > 0.0:
            X, Y = np.meshgrid((np.arange(S.nx) + 0.5) * S.dx, (np.arange(S.ny) + 0.5) * S.dx)
            rx, ry = float((q * X).sum() / qs), float((q * Y).sum() / qs)
            rr = float(np.sqrt((q * ((X - rx) ** 2 + (Y - ry) ** 2)).sum() / qs))
            r["rain"] = [rx, ry, 1.4 * rr, float(np.quantile(q[q > q.max() * 0.05], 0.8))]
    return r


def sample(a, z, y, x, h, smooth=False):
    """a on cell centres (origin o, spacing d): trilinear at world z, y, x (1-D axes, a separable resample).
    smooth: a cubic B-spline instead, which rounds the source's cells off (no facets where the box is finer than the source)."""
    for ax, c in ((0, z), (1, y), (2, x)):
        o, d = h[ax]
        f = np.clip((c - o) / d - 0.5, 0.0, a.shape[ax] - 1.0)
        i0 = np.minimum(f.astype(int), a.shape[ax] - 2) if a.shape[ax] > 1 else np.zeros(len(c), int)
        w = (f - i0).astype(np.float32)
        sh = [1, 1, 1]; sh[ax] = len(c)
        if smooth:
            i0 = np.floor(f).astype(int); t = (f - i0).astype(np.float32)
            b = ((1 - t) ** 3 / 6, (3 * t ** 3 - 6 * t ** 2 + 4) / 6, (-3 * t ** 3 + 3 * t ** 2 + 3 * t + 1) / 6, t ** 3 / 6)
            a = sum(np.take(a, np.clip(i0 + q - 1, 0, a.shape[ax] - 1), ax) * b[q].reshape(sh) for q in range(4))
            continue
        w = w.reshape(sh)
        a = np.take(a, i0, ax) * (1.0 - w) + np.take(a, np.minimum(i0 + 1, a.shape[ax] - 1), ax) * w
    return a


def axes(box, nx, nz):
    cx, cy, half, z0, z1 = box
    s = (np.arange(nx) + 0.5) / nx * 2.0 - 1.0
    return z0 + (np.arange(nz) + 0.5) / nz * (z1 - z0), cy + s * half, cx + s * half


def signed_distance(phi, d):
    """phi > 0 inside (a smooth level function), spacing d = (dz, dy, dx): metres, exact to a fraction of a voxel at the surface."""
    ins = phi > 0.0
    if not ins.any():
        return np.full(phi.shape, M_LO, np.float32)
    h = 0.5 * min(d)
    di = nd.distance_transform_edt(ins, sampling=d).astype(np.float32)
    do = nd.distance_transform_edt(~ins, sampling=d).astype(np.float32)
    m = np.where(ins, di - h, -(do - h))
    g = np.gradient(phi, *d)
    near = phi / np.maximum(np.sqrt(g[0] ** 2 + g[1] ** 2 + g[2] ** 2), 1e-6)
    r = 2.0 * max(d)
    w = np.clip(np.abs(m) / r, 0.0, 1.0)
    near = np.clip(near, -r, r)
    return (m * w + near * (1.0 - w)).astype(np.float32)


def close_low(m, z, base, dx, r0=2500.0, depth=6500.0):
    """The gaps between towers of one storm, closed low down (r0 at the base, nothing `depth` m above it): a coarse simulation stands on
    separate legs with sky between them where a real trunk is solid. Level by level: grown by r, then shrunk by r (on a level widened
    past the box, or the shrinking has nothing to work from there and a slab stands to the box's side). What the growing does not reach
    keeps its own distance: taken from the shrinking it is -r, near 0 where r runs out, and the billows made a box of glass of it."""
    out = m.copy()
    for k in range(len(z)):
        r = r0 * float(np.clip(1.0 - (z[k] - base) / depth, 0.0, 1.0))
        if r < 0.5 * dx or not (m[k] > 0.0).any():
            continue
        p = int(np.ceil(r / dx)) + 2
        a = np.pad(m[k], p, mode="edge") - dx * np.sqrt(sum(np.square(np.maximum(np.maximum(p - i, i - (n + p - 1)), 0))
                                                             for n, i in zip(m[k].shape, np.ogrid[: m.shape[1] + 2 * p, : m.shape[2] + 2 * p])))
        d = (nd.distance_transform_edt(a > -r) * dx - 0.5 * dx)[p:-p, p:-p]
        out[k] = np.where(d > 0.0, np.maximum(m[k], np.minimum(d - r, 400.0)), m[k])
    w = np.clip((base + depth + 500.0 - z) / 500.0, 0.0, 1.0)[:, None, None]
    return (m * (1.0 - w) + np.maximum(m, nd.gaussian_filter(out, (1.0, 1.0, 1.0))) * w).astype(np.float32)


def clear_air(m, d):
    """Margins outside the cloud no nearer to 0 than the cloud is (one voxel of grace): the march strides by them, the billows cut +-300 m."""
    on = m > 0.0
    if not on.any():
        return np.full(m.shape, M_LO, np.float32)
    far = nd.distance_transform_edt(~on, sampling=d).astype(np.float32)
    return np.where(on, m, np.minimum(m, max(d) - far)).astype(np.float32)


def clear_codes(c, box):
    """clear_air on a baked key's bytes."""
    return np.minimum(c, enc_margin(clear_air(dec_margin(c), ((box[4] - box[3]) / NZ, 2 * box[2] / NX, 2 * box[2] / NX))))


def key_frame(a):
    """Pass 2, one key: the margin on its own box, the thinness, the maps (saved beside the work file)."""
    d, tmp, k, i, box, org, top, rim, fine, close = a
    S = Storm(d)
    F = Storm(fine) if fine else S                                  # (the cloud itself from a finer run's frames of the same storm)
    tot, qi, raw, edge = fields(F, i)
    z, y, x = axes(box, NX, NZ)
    h = ((0.0, F.dz), (0.0, F.dx), (0.0, F.dx)); hS = ((0.0, S.dz), (0.0, S.dx), (0.0, S.dx))
    dv = ((box[4] - box[3]) / NZ, 2 * box[2] / NX, 2 * box[2] / NX)
    # averaged first where the box's voxels are coarser than the source's
    f = [max(0.0, dv[0] / F.dz - 1.0) * 0.5, max(0.0, dv[1] / F.dx - 1.0) * 0.5, max(0.0, dv[2] / F.dx - 1.0) * 0.5]
    share = kept_share(S, tmp, i)
    if fine:
        n = int(round(S.dx / F.dx))
        share = nd.gaussian_filter(share.repeat(n, 0).repeat(n, 1).repeat(n, 2)[: F.nz, : F.ny, : F.nx], 0.4 * n)
    on = raw & (share > 0.05)
    tot = soft(tot, on)
    # The surface: a level set of the log of the extinction (its gradient does not depend on how dense the cloud is), smoothed by a
    # voxel's half so a cell-wide step does not terrace.
    # (With `ex` the zero crossing between the cells is the simulation's own.)
    phi = np.clip(np.log(np.maximum(tot, THR * 0.05) / THR), -3.0, 3.0) if edge is None else np.where(on | ~raw, edge, -1.0)
    if max(f) > 0.0:
        phi = nd.gaussian_filter(phi, f, mode="nearest")
        tot = nd.gaussian_filter(tot, f, mode="nearest"); qi = nd.gaussian_filter(qi, f, mode="nearest")
    phi = sample(phi, z, y + org[1], x + org[0], h, True)
    phi = nd.gaussian_filter(phi, 0.6)
    m = signed_distance(phi, dv)
    # (a piece on its way in or out grows from its middle or shrinks to it)
    m -= 1000.0 * (1.0 - np.clip((sample(share, z, y + org[1], x + org[0], h) - 0.05) / 0.85, 0.0, 1.0))
    # (Not while it is young: turrets on one base are separate, closed they are one slab.)
    m = close_low(m, z, box[3] + 400.0, dv[1], close * float(np.clip((top - 5000.0) / 4000.0, 0.0, 1.0)))
    dw = np.minimum(np.minimum(x + org[0], S.nx * S.dx - x - org[0])[None, :], np.minimum(y + org[1], S.ny * S.dx - y - org[1])[:, None])
    if rim > 0.0:                                                   # (an anvil that ran into the wall thins out before it, in an uneven line)
        nx = np.random.default_rng(7).standard_normal((S.ny // 8 + 2, S.nx // 8 + 2))
        nx = nd.gaussian_filter(nx, 1.2); nx *= 0.25 * rim / nx.std()
        ny, wx = (y + org[1]) / (8 * S.dx), (x + org[0]) / (8 * S.dx)
        dw = dw + nd.map_coordinates(nx, np.stack(np.meshgrid(ny, wx, indexing="ij")), order=1, mode="nearest") * np.clip(1.5 - dw / rim, 0.0, 1.0)
        m = np.minimum(m, (1000.0 / rim) * (dw - 0.2 * rim)[None])
    m = np.minimum(m, 0.7 * (dw - 1500.0)[None])                    # (the domain's wall cuts nothing square)
    z2, y2, x2 = axes(box, NX // 2, NZ // 2)
    t2 = sample(nd.gaussian_filter(tot, 1.0), z2, y2 + org[1], x2 + org[0], h)
    i2 = sample(nd.gaussian_filter(qi, 1.0), z2, y2 + org[1], x2 + org[0], h)
    ice = i2 / np.maximum(t2, 1e-9)
    thin = 1.0 - np.clip((np.log(np.maximum(t2, 1e-6)) - np.log(2.5e-3)) / (np.log(2.0e-2) - np.log(2.5e-3)), 0.0, 1.0)
    # Soft: ice that no longer rises. A turret's head stays crisp while its air climbs; the old anvil is fibrous, dense or not.
    if S.has("w"):
        up = nd.gaussian_filter(nd.maximum_filter(S.read("w", i), size=5), 1.0)
        thin = (0.55 + 0.45 * thin) * (1.0 - np.clip((sample(up, z2, y2 + org[1], x2 + org[0], hS) - 2.0) / 4.0, 0.0, 1.0))
    thin = ice * thin
    # (outside the cloud: the nearest cloud's, so the value does not run to 0 across the surface)
    ins = t2 > THR
    if ins.any():
        idx = nd.distance_transform_edt(~ins, sampling=[2 * v for v in dv], return_distances=False, return_indices=True)
        thin = nd.gaussian_filter(thin[tuple(idx)], 1.0)
    # The maps: top and base of the cloud in each column, carried outward from the nearest column that has any.
    mm = m[:, ::2, ::2]
    on = mm > 0.0
    col = on.any(0)
    top = np.zeros(col.shape, np.float32); base = np.zeros(col.shape, np.float32)
    if col.any():
        zc = z.astype(np.float32)
        kt = NZ - 1 - np.argmax(on[::-1], 0); kb = np.argmax(on, 0)
        top = zc[kt] + np.clip(np.take_along_axis(mm, kt[None], 0)[0], 0.0, dv[0]); base = zc[kb]
        idx = nd.distance_transform_edt(~col, return_distances=False, return_indices=True)
        top, base = top[tuple(idx)], base[tuple(idx)]
        top, base = nd.gaussian_filter(top, 1.0), nd.gaussian_filter(base, 1.0)
    np.savez(os.path.join(tmp, f"k{k:04d}.npz"), m=m.astype(np.float16), thin=thin.astype(np.float16), top=top, base=base)
    # The trunk's reach round the axis under 60% of the top (the app's early out)
    kz = z < box[3] + 0.6 * (box[4] - box[3])
    Y, X = np.meshgrid(y, x, indexing="ij")
    R = np.sqrt(X * X + Y * Y)
    lo = (m[kz] > 0.0).any(0)
    return k, float(R[lo].max()) if lo.any() else 0.0, float(R[(m > 0.0).any(0)].max()) if (m > 0).any() else 0.0


def at(vol, box, z, y, x):
    """vol on box's grid at world points (fields), linear; outside: the edge value less the distance to the box."""
    n = vol.shape
    fz = (z - box[3]) / (box[4] - box[3]) * n[0] - 0.5
    fy = ((y - box[1]) / box[2] * 0.5 + 0.5) * n[1] - 0.5
    fx = ((x - box[0]) / box[2] * 0.5 + 0.5) * n[2] - 0.5
    return nd.map_coordinates(vol, np.stack([fz, fy, fx]), order=1, mode="nearest", prefilter=False)


def q4(a):
    """The half grid -> the quarter grid the app reads the motion from."""
    return a.reshape(MQ, 2, NQ, 2, NQ, 2).mean((1, 3, 5))


def fit(mA, mB, boxA, boxB, dt, U):
    """The shape's motion between two margins (motion), from a first guess U (w, v, u at half the margin's grid): it on the quarter grid,
    the weights of the surface, the distance to it, and the rms mismatch half way before and after, m."""
    z, y, x = axes(boxA, NX // 2, NZ // 2)
    Z, Y, X = (v.astype(np.float32) for v in np.meshgrid(z, y, x, indexing="ij"))
    dv = [(boxA[4] - boxA[3]) / (NZ // 2), 2 * boxA[2] / (NX // 2), 2 * boxA[2] / (NX // 2)]
    lim = 25.0
    e0 = e1 = 0.0
    for lev, (sg, it) in enumerate(((6.0, 6), (3.0, 8), (1.5, 8))):
        a_ = nd.gaussian_filter(mA, sg * 0.7) if sg > 2 else mA
        b_ = nd.gaussian_filter(mB, sg * 0.7) if sg > 2 else mB
        for n in range(it):
            h2 = 0.5 * dt
            rA = at(a_, boxA, Z - U[0] * h2, Y - U[1] * h2, X - U[2] * h2)
            rB = at(b_, boxB, Z + U[0] * h2, Y + U[1] * h2, X + U[2] * h2)
            m = 0.5 * (rA + rB)
            e = rB - rA
            w = np.exp(-(m / 900.0) ** 2)
            if lev == 2 and n == 0:
                e0 = float(np.sqrt((e * e * (np.abs(m) < 400)).sum() / max((np.abs(m) < 400).sum(), 1)))
            g = np.gradient(m, *dv)
            g2 = g[0] ** 2 + g[1] ** 2 + g[2] ** 2
            f = -np.clip(e, -600, 600) * w / (g2 + 0.08) / dt
            wS = nd.gaussian_filter(w, sg) + 1e-3
            for c in range(3):
                U[c] += nd.gaussian_filter(f * g[c], sg) / wS
            np.clip(U, -lim, lim, out=U)
    h2 = 0.5 * dt
    rA = at(mA, boxA, Z - U[0] * h2, Y - U[1] * h2, X - U[2] * h2); rB = at(mB, boxB, Z + U[0] * h2, Y + U[1] * h2, X + U[2] * h2)
    s = np.abs(0.5 * (rA + rB)) < 400
    e1 = float(np.sqrt((((rB - rA) ** 2) * s).sum() / max(s.sum(), 1)))
    # Down to the quarter grid the app reads, the surface's own motion weighing most.
    w = np.exp(-(0.5 * (rA + rB) / 500.0) ** 2) + 1e-3
    U = np.stack([q4(U[c] * w) / q4(w) for c in range(3)])
    away = np.abs(0.5 * (rA + rB)).reshape(MQ, 2, NQ, 2, NQ, 2).min((1, 3, 5))
    return U, w, away, e0, e1


def refit_key(a):
    """One interval of a baked file again, from its (repaired) margins: only the shape's motion changes."""
    bA, bB, bV, boxA, boxB, dt = a
    clear = lambda b, box: dec_margin(clear_codes(unsqueeze(b, (NZ, NX, NX)), box)).astype(np.float32)
    v = unsqueeze(bV, (MZ, NQ, NQ, 4)).copy()
    if np.array_equal(v[:MQ, ..., :3], v[MQ: 2 * MQ, ..., :3]):       # (`ending` wrote it: the spreading alone, in both)
        return None
    far = lifted(dec_margin(unsqueeze(bA, (NZ, NX, NX))), boxA), lifted(dec_margin(unsqueeze(bB, (NZ, NX, NX))), boxB)
    if max(far) < 0.002:
        return None
    up = lambda q: (np.repeat(np.repeat(np.repeat(q, 2, 0), 2, 1), 2, 2).astype(np.float32) / 255.0 * 2.0 - 1.0) * V_MAX
    U = np.stack([0.5 * up(v[MQ: 2 * MQ, ..., c]) for c in (2, 1, 0)])                          # (as motion starts: half the air's)
    U, _, away, e0, e1 = fit(clear(bA, boxA), clear(bB, boxB), boxA, boxB, dt, U)
    U *= np.clip((1000.0 - away) / 300.0, 0.0, 1.0)
    for c in range(3):
        v[:MQ, ..., c] = np.clip(np.rint((U[2 - c] / V_MAX * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
    out, nz = [], 2 * MQ
    for l in range(3):
        out.append(squeeze(v))
        if l < 2:
            v, nz = half_motion(v, nz), nz // 2
    return out, e1


def cmd_refit(o):
    """The motion of a file baked while close_low lifted the clear air (close_low): the flow was fitted to margins that jumped by 700 m from
    one key to the next, and tore the small towers it moved."""
    j, at0 = read(o.src)
    h, = j["storms"]
    fr = h["frames"]
    with open(o.src, "rb") as f:
        f.seek(at0 + h["data"][0]); d = f.read(h["data"][1])
    g = lambda k, q: d[fr[k]["blob"][q][0]: sum(fr[k]["blob"][q])]
    blobs = [[g(k, q) for q in range(6)] for k in range(len(fr))]
    n = 0
    with ProcessPoolExecutor(o.jobs) as ex:
        for k, e in enumerate(ex.map(refit_key, [(g(k, 0), g(k + 1, 0), g(k, 1), fr[k]["box"], fr[k + 1]["box"], fr[k + 1]["t"] - fr[k]["t"]) for k in range(len(fr) - 1)])):
            if e:
                n += 1
                for l in range(3):
                    blobs[k][2 * l + 1] = e[0][l]
                print(f"  {fr[k]['t'] / 60:6.1f} min: {e[1]:.0f} m between the two keys half way"); sys.stdout.flush()
    out = bytearray()
    for q, bl in zip(fr, blobs):
        for i, b in enumerate(bl):
            q["blob"][i] = [len(out), len(b)]; out += b
    write(o.out, [h], [bytes(out)])
    print(f"{h['name']}: {n} of {len(fr) - 1} intervals fitted again")


def motion(a):
    """Pass 3, the interval k -> k + 1, on A's box at half the margin's grid, in the storm's own frame: the shape's motion, the field u
    for which A(x - u dt / 2) and B(x + u dt / 2) agree (from half the source's wind, then coarse to fine, an optical flow on
    distances), and the air's (the source's wind; the shape's where it has none)."""
    d, tmp, k, boxA, boxB, dt, i, org, vel = a
    S = Storm(d)
    A = np.load(os.path.join(tmp, f"k{k:04d}.npz")); B = np.load(os.path.join(tmp, f"k{k + 1:04d}.npz"))
    z, y, x = axes(boxA, NX // 2, NZ // 2)
    Z, Y, X = np.meshgrid(z, y, x, indexing="ij")
    Z, Y, X = Z.astype(np.float32), Y.astype(np.float32), X.astype(np.float32)
    U = np.zeros((3,) + Z.shape, np.float32)                       # w, v, u (axis order)
    air = S.has("u") and S.has("v") and S.has("w")
    mv = S.j.get("move", [0.0, 0.0])                               # (the source's box moves with the storm, its winds are over the ground)
    if air:
        h = ((0.0, S.dz), (0.0, S.dx), (0.0, S.dx))
        for c, f in enumerate(("w", "v", "u")):
            q = nd.gaussian_filter(S.read(f, i), 1.0)
            U[c] = sample(q, z, y + org[1], x + org[0], h) - (0.0, vel[1] + mv[1], vel[0] + mv[0])[c]
        np.clip(U, -V_MAX, V_MAX, out=U)
        V = U.copy()
        U *= 0.5
    U, w, away, e0, e1 = fit(A["m"].astype(np.float32), B["m"].astype(np.float32), boxA, boxB, dt, U)
    V = np.stack([q4(V[c] * w) / q4(w) for c in range(3)]) if air else U.copy()
    # Only near the surface does it move anything one can see: faded to 0 away from it (and it packs to nothing there).
    keep = np.clip((1000.0 - away) / 300.0, 0.0, 1.0)
    U *= keep; V *= keep
    thin = q4(0.5 * (A["thin"].astype(np.float32) + at(B["thin"].astype(np.float32), boxB, Z, Y, X)))
    mot = np.zeros((MZ, NQ, NQ, 4), np.uint8)
    q = lambda v: np.clip(np.rint((v / V_MAX * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
    nz2 = MQ
    mot[:nz2, ..., 0], mot[:nz2, ..., 1], mot[:nz2, ..., 2] = q(U[2]), q(U[1]), q(U[0])
    thin = np.where(keep > 0.0, thin, 0.0)
    mot[nz2: 2 * nz2, ..., 0], mot[nz2: 2 * nz2, ..., 1], mot[nz2: 2 * nz2, ..., 2] = q(V[2]), q(V[1]), q(V[0])
    mot[nz2: 2 * nz2, ..., 3] = np.clip(np.rint(thin * 255.0), 0, 255).astype(np.uint8)
    nz2 *= 2
    # The next key's maps on this key's box.
    hq = lambda v: np.clip(np.rint(v / H_MAX * 255.0), 0, 255).astype(np.uint8)
    Y2, X2 = np.meshgrid(y, x, indexing="ij")
    f2 = [((Y2 - boxB[1]) / boxB[2] * 0.5 + 0.5) * (NX // 2) - 0.5, ((X2 - boxB[0]) / boxB[2] * 0.5 + 0.5) * (NX // 2) - 0.5]
    tb, bb = (nd.map_coordinates(B[n], f2, order=1, mode="nearest") for n in ("top", "base"))
    mot[nz2:, ..., 0], mot[nz2:, ..., 1], mot[nz2:, ..., 2], mot[nz2:, ..., 3] = [hq(v.reshape(NQ, 2, NQ, 2).mean((1, 3))) for v in (A["top"], A["base"], tb, bb)]
    np.save(os.path.join(tmp, f"v{k:04d}.npy"), mot)
    return k, e0, e1


def ending(tmp, keys, base, trunk_s, veil_s):
    """An end for a recording that stops before its storm does: from the last key on its trunk dissolves from below over trunk_s, the
    anvil thins and spreads a little until nothing is left after veil_s. Adds the keys (their files as pass 2 and 3 write them)."""
    n, last = len(keys), keys[-1]
    A = dict(np.load(os.path.join(tmp, f"k{n - 1:04d}.npz")))
    m0, thin0 = A["m"].astype(np.float32), A["thin"].astype(np.float32)
    box = last["box"]
    z, y, x = axes(box, NX, NZ)
    ice = float(np.median(A["base"][A["top"] > base + 6000.0])) if (A["top"] > base + 6000.0).any() else base + 6000.0
    r = np.random.default_rng(11).standard_normal((12, 24, 24)); r = nd.gaussian_filter(r, 1.0); r /= r.std()
    rag = nd.zoom(r, (NZ / 12, NX / 24, NX / 24), order=1)                                      # (lumps of about a twentieth of the box)
    ts = [t for t in np.arange(240.0, trunk_s + 1.0, 240.0)] + [t for t in np.arange(trunk_s + 600.0, veil_s + 1.0, 600.0)]
    def write_motion(k, thinA, ga, gb, dt, topA, botA, topB, botB):
        """key k -> k + 1: the spreading alone moves it."""
        mot = np.zeros((MZ, NQ, NQ, 4), np.uint8)
        c = (np.arange(NQ) + 0.5) / NQ * 2.0 - 1.0
        v = np.clip(np.rint((c * box[2] * (gb - ga) / dt / V_MAX * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
        for q in (0, MQ):
            mot[q: q + MQ, ..., 0] = v[None, None, :]; mot[q: q + MQ, ..., 1] = v[None, :, None]; mot[q: q + MQ, ..., 2] = 128
        mot[MQ: 2 * MQ, ..., 3] = np.clip(np.rint(thinA.reshape(MQ, 2, NQ, 2, NQ, 2).mean((1, 3, 5)) * 255.0), 0, 255).astype(np.uint8)
        for q, v in enumerate((topA, botA, topB, botB)):
            mot[2 * MQ:, ..., q] = np.clip(np.rint(v.reshape(NQ, 2, NQ, 2).mean((1, 3)) / H_MAX * 255.0), 0, 255).astype(np.uint8)
        np.save(os.path.join(tmp, f"v{k:04d}.npy"), mot)
    tA, gA, thA, mapsA = 0.0, 1.0, thin0, (A["top"], A["base"])
    for j, t in enumerate(ts):
        a, b = min(t / trunk_s, 1.0), t / veil_s
        front = base - 1500.0 + a * (ice + 500.0 - base + 1500.0)                              # where the clear air under it has got to
        under = np.clip((front - z[:, None, None] + 700.0 * rag) / 1500.0, 0.0, 1.0)
        m = m0 - 1600.0 * under - 1000.0 * b ** 1.3 * (1.0 + 0.35 * rag)
        g = 1.0 + 0.18 * b                                                                       # (it goes on spreading as it thins)
        th = np.maximum(thin0, 0.55 + 0.45 * b)
        k = n + j
        np.savez(os.path.join(tmp, f"k{k:04d}.npz"), m=m.astype(np.float16), thin=th.astype(np.float16), top=A["top"], base=A["base"])
        write_motion(k - 1, 0.5 * (thA + th), gA, g, t - tA, *mapsA, *mapsA)
        nb = [box[0], box[1], round(box[2] * g, 1), box[3], box[4]]
        Y, X = np.meshgrid(y, x, indexing="ij"); R = np.sqrt(X * X + Y * Y) * g
        any_, lo = (m > 0.0).any(0), (m[z < box[3] + 0.6 * (box[4] - box[3])] > 0.0).any(0)
        zt = z[(m > 0.0).any((1, 2))]
        keys.append(dict(last, t=last["t"] + t, box=nb, rain=None, low=0.0, top=float(zt[-1]) if len(zt) else last["top"],
                         rlow=round(float(R[lo].max())) if lo.any() else 0, rmax=round(float(R[any_].max())) if any_.any() else 0))
        tA, gA, thA = t, g, th
    np.save(os.path.join(tmp, f"v{len(keys) - 1:04d}.npy"), np.load(os.path.join(tmp, f"v{len(keys) - 2:04d}.npy")))


def half(a):
    """The next level: 2 x 2 x 2 means (bytes)."""
    s = a.astype(np.uint16)
    s = s[0::2] + s[1::2]; s = s[:, 0::2] + s[:, 1::2]; s = s[:, :, 0::2] + s[:, :, 1::2]
    return ((s + 4) >> 3).astype(np.uint8)


def half_motion(m, nz):
    v, q = m[:nz], m[nz:]
    return np.concatenate([half(v), half(q)], 0)


def squeeze(a):
    """Bytes -> zlib after a delta along x, then along y (channels apart): the app undoes it with two running sums."""
    if a.ndim == 4:
        a = np.moveaxis(a, 3, 0)
    d = a.copy()
    d[..., 1:] = a[..., 1:] - a[..., :-1]
    e = d.copy()
    e[..., 1:, :] = d[..., 1:, :] - d[..., :-1, :]
    return deflate(e.tobytes())


def deflate(b):
    """zlib, the smaller of two ways to look for repeats: the differences are noise with runs in it, and there runs alone are 12 % shorter."""
    out = [zlib.compress(b, 9)]
    for s in (zlib.Z_RLE, zlib.Z_FILTERED):
        c = zlib.compressobj(9, zlib.DEFLATED, 15, 9, s)
        out.append(c.compress(b) + c.flush())
    return min(out, key=len)


def far_steps(c, k=48, st=4):
    """Margin codes beyond k from the surface (48: 360 m) in steps of st (50 .. 140 m there, not 12 .. 35): nothing is drawn from them but the march's stride."""
    d = c.astype(np.int16) - 128
    a = np.abs(d)
    return np.clip(128 + np.sign(d) * np.where(a <= k, a, k + ((a - k + st // 2) // st) * st), 0, 255).astype(np.uint8)


def repack(b, box, far):
    """One key of a baked file, its six blobs pressed again: clear air at its true distance (files baked before close_low kept it), and
    coarser codes far from the surface."""
    c = clear_codes(unsqueeze(b[0], (NZ, NX, NX)), box)
    out = []
    for l in range(3):
        out += [squeeze(far_steps(c, 48, far) if far else c), deflate(zlib.decompress(b[2 * l + 1]))]
        c = half(c)
    return out


def pack_key(a):
    tmp, k, last = a
    m = enc_margin(np.load(os.path.join(tmp, f"k{k:04d}.npz"))["m"].astype(np.float32))
    v = np.load(os.path.join(tmp, f"v{(k - 1 if last else k):04d}.npy"))
    if last:   # nothing after the last key: no motion, its own maps twice
        v[:2 * MQ, ..., :3] = 128
        v[2 * MQ:, ..., 0:2] = v[2 * MQ:, ..., 2:4]
    out = []
    nz = 2 * MQ
    for l in range(3):
        out += [squeeze(m), squeeze(v)]
        if l < 2:
            m, v, nz = half(m), half_motion(v, nz), nz // 2
    return k, out


def smooth_track(t, x, w):
    """The storm's own path: a straight line through the trunk's centre while there is one (metres, metres a second)."""
    t, x, w = map(np.asarray, (t, x, w))
    A = np.stack([np.ones_like(t), t], 1)
    W = np.sqrt(w)[:, None]
    c, *_ = np.linalg.lstsq(A * W, x * W[:, 0], rcond=None)
    return float(c[0]), float(c[1])


def keys_of(rows, dt_grow, dt_late, t_split):
    out, t = [], rows[0]["t"]
    ts = np.array([r["t"] for r in rows])
    while t <= rows[-1]["t"] + 1.0:
        i = int(np.argmin(np.abs(ts - t)))
        if not out or i > out[-1]:
            out.append(i)
        t += dt_grow if t < t_split else dt_late
    return out


def cmd_bake(o):
    t0 = time.time()
    S = Storm(o.storm)
    os.makedirs(os.path.dirname(os.path.abspath(o.out)), exist_ok=True)
    tmp = o.out + ".tmp"
    os.makedirs(tmp, exist_ok=True)
    with ProcessPoolExecutor(o.jobs) as ex:
        rows = [r for r in ex.map(scan, [(o.storm, i, tmp) for i in range(S.nt)]) if r["any"]]
        rows = [r for r in rows if (o.t_from is None or r["t"] >= o.t_from) and (o.t_to is None or r["t"] <= o.t_to)]
        if len(rows) < 3:
            sys.exit("bake: no cloud in this storm")
        top_max = max(r["top"] for r in rows)
        grown = next(r["t"] for r in rows if r["top"] >= 0.93 * top_max)
        fed = [r["t"] for r in rows if r["up"] > 5.0]                # (close keys as long as anything rises, wide ones for the anvil alone)
        split = o.t_split if o.t_split is not None else max(grown + 900.0, fed[-1] + 300.0 if fed else 0.0)
        lows = [r for r in rows if r.get("cx") is not None and r["t"] <= grown + 1200.0]
        (ax, vx), (ay, vy) = (smooth_track([r["t"] for r in lows], [r[c] for r in lows], [r["low"] for r in lows]) for c in ("cx", "cy"))
        vx, vy = (0.0, 0.0) if o.still else (vx, vy)
        if o.still:
            ax, ay = (float(np.average([r[c] for r in lows], weights=[r["low"] for r in lows])) for c in ("cx", "cy"))
        ki = keys_of(rows, o.dt_grow, o.dt_late, split)
        base = float(np.median([r["base"] for r in rows[: max(3, len(rows) // 3)]]))
        keys = []
        for k, i in enumerate(ki):
            r = rows[i]
            org = (ax + vx * r["t"], ay + vy * r["t"])
            nxt = rows[ki[min(k + 1, len(ki) - 1)]]           # the box holds this key's cloud and where the next one's will be
            on = (ax + vx * nxt["t"], ay + vy * nxt["t"])
            pad = 900.0
            x0 = min(r["x0"] - org[0], nxt["x0"] - on[0]) - pad; x1 = max(r["x1"] - org[0], nxt["x1"] - on[0]) + pad
            y0 = min(r["y0"] - org[1], nxt["y0"] - on[1]) - pad; y1 = max(r["y1"] - org[1], nxt["y1"] - on[1]) + pad
            hf = max(0.5 * (x1 - x0), 0.5 * (y1 - y0), 3000.0)
            box = (0.5 * (x0 + x1), 0.5 * (y0 + y1), hf, max(0.0, base - 400.0), max(r["top"], nxt["top"]) + 700.0)
            keys.append(dict(t=r["t"], i=r["i"], box=[round(float(v), 1) for v in box], org=org, top=r["top"], vol=r["vol"], rain=r.get("rain")))
        n = len(keys)
        print(f"{S.j['name']}: {S.nt} frames of {S.nx} x {S.ny} x {S.nz}; {n} keys, {keys[0]['t']:.0f} .. {keys[-1]['t']:.0f} s "
              f"(every {o.dt_grow:.0f} s to {split:.0f} s, then {o.dt_late:.0f} s); base {base:.0f} m, top {top_max:.0f} m, track {vx:.1f}, {vy:.1f} m/s")
        for k, rl, ra in ex.map(key_frame, [(o.storm, tmp, k, q["i"], q["box"], q["org"], q["top"], o.rim, o.fine, o.close) for k, q in enumerate(keys)]):
            keys[k].update(rlow=round(rl), rmax=round(ra))
        print(f"  axis at the first frame: --org {ax + vx * rows[0]['t']:.0f} {ay + vy * rows[0]['t']:.0f}")
        sys.stdout.flush()
        print(f"  margins {time.time() - t0:.0f} s")
        e = []
        for k, e0, e1 in ex.map(motion, [(o.storm, tmp, k, keys[k]["box"], keys[k + 1]["box"], keys[k + 1]["t"] - keys[k]["t"], keys[k]["i"],
                                          keys[k]["org"], (vx, vy)) for k in range(n - 1)]):
            e.append((e0, e1))
        print(f"  motion {time.time() - t0:.0f} s; the two keys carried to the middle differ {np.mean([b for _, b in e]):.0f} m rms at the surface")
        if o.end:
            ending(tmp, keys, base, 60.0 * o.end[0], 60.0 * o.end[1])
            n = len(keys)
        blobs, table, off = [], [], 0
        for k, bl in ex.map(pack_key, [(tmp, k, k == n - 1) for k in range(n)]):
            table.append([[off + sum(map(len, bl[:q])), len(bl[q])] for q in range(6)])
            blobs += bl
            off += sum(map(len, bl))
    fr = []
    for k, q in enumerate(keys):
        dts = max(keys[min(k + 1, n - 1)]["t"] - keys[max(k - 1, 0)]["t"], 1.0)
        rise = (keys[min(k + 1, n - 1)]["top"] - keys[max(k - 1, 0)]["top"]) / dts
        # Vigour 0..1: what the lightning, the rain and the weather map read as the storm's strength: how high its top stands, held up only
        # while the trunk under it lives.
        z01 = np.clip((q["top"] - base) / max(top_max - base, 1.0), 0.0, 1.0)
        low = q.get("low", next(r for r in rows if r["i"] == q["i"])["low"])
        lk = np.clip(low / max(0.35 * max(r["low"] for r in rows), 1.0), 0.0, 1.0)
        fr.append(dict(t=round(q["t"] - keys[0]["t"], 1), box=q["box"], top=round(q["top"]), rlow=q["rlow"], rmax=q["rmax"],
                       vig=round(float(z01 * lk), 3), rise=round(float(rise), 2), blob=table[k],
                       rain=None if q["rain"] is None else [round(float(q["rain"][0] - q["org"][0])), round(float(q["rain"][1] - q["org"][1])), round(float(q["rain"][2])),
                                                            round(float(q["rain"][3]), 6)]))
    hdr = dict(name=o.name or S.j["name"], cls=o.cls, source=S.j.get("source", ""), base=base, tropo=float(o.tropo or S.j.get("tropopause_m", top_max)),
               life=fr[-1]["t"], NX=NX, NZ=NZ, MZ=MZ, frames=fr)
    write(o.out, [hdr], [b"".join(blobs)])
    if not o.keep:
        for f in os.listdir(tmp):
            os.remove(os.path.join(tmp, f))
        os.rmdir(tmp)
    info(o.out)
    print(f"  {time.time() - t0:.0f} s")
    cmd_sides(argparse.Namespace(files=[o.out]))


MAGIC = b"SLIB"


def write(path, hdrs, datas):
    """SLIB, u32 version, u32 json bytes, json {NX, NZ, MZ, storms}, padding to 16, then the blobs (offsets from the blobs' start)."""
    off = 0
    hs = []
    for h, d in zip(hdrs, datas):
        h = dict(h); h["data"] = [off, len(d)]
        off += len(d)
        hs.append(h)
    j = json.dumps(dict(NX=NX, NZ=NZ, MZ=MZ, kM=K_M, vMax=V_MAX, hMax=H_MAX, storms=hs), separators=(",", ":")).encode()
    j += b" " * (-(12 + len(j)) % 16)
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path + ".part", "wb") as f:
        f.write(MAGIC + struct.pack("<II", 1, len(j)) + j)
        for d in datas:
            f.write(d)
    os.replace(path + ".part", path)


def read(path):
    with open(path, "rb") as f:
        mg, ver, n = struct.unpack("<4sII", f.read(12))
        if mg != MAGIC or ver != 1:
            sys.exit(f"{path}: not a storm library")
        return json.loads(f.read(n)), 12 + n


def straight(m, box):
    """What no cloud has, from one key's margins (m): the cloud in the outermost cells of its box (count), and the widest flat wall seen
    from the four sides, m: a patch at least 1 km high (and 2 km, 6 voxels wide) whose surface stays within 40 m of a plane square to the
    box, or, seen from above, 15 km of outline that keeps to one line within a voxel (an anvil that ran into the simulation's wall)."""
    nz, ny, nx = m.shape
    on = m > 0.0
    edge = int(on[:, :2].sum() + on[:, -2:].sum() + on[:, :, :2].sum() + on[:, :, -2:].sum() + on[-1:].sum())
    dx, dz = 2 * box[2] / nx, (box[4] - box[3]) / nz
    wide = 0.0
    for v in (m, m[:, :, ::-1], m.transpose(0, 2, 1), m.transpose(0, 2, 1)[:, :, ::-1]):
        o = v > 0.0
        k = np.argmax(o, 2)                                          # the first cell inside, coming from this side
        ok = o.any(2) & (k > 0)
        a = np.take_along_axis(v, k[..., None], 2)[..., 0]
        b = np.take_along_axis(v, np.maximum(k - 1, 0)[..., None], 2)[..., 0]
        p = np.where(ok, (k - a / np.maximum(a - b, 1e-3)) * dx, np.nan)
        hz = max(2, int(np.ceil(1000.0 / dz)))
        lo, hi = np.where(ok, p, -1e9), np.where(ok, p, 1e9)
        for w in range(max(6, int(round(2000.0 / dx))), ny + 1):
            if not ((nd.maximum_filter(hi, (hz, w), mode="constant", cval=1e9) - nd.minimum_filter(lo, (hz, w), mode="constant", cval=-1e9)) < 40.0).any():
                break
            wide = max(wide, w * dx)
        c = o.any(0)
        s, r = np.where(c.any(1), np.argmax(c, 1) * dx, np.nan), int(round(15000.0 / dx))
        for i in range(ny - r + 1 if r > 8 else 0):
            if np.ptp(s[i: i + r]) <= max(1.01 * dx, 500.0):         # (nan: no)
                wide = max(wide, r * dx)
    return edge, wide


def cmd_sides(o):
    """Straight sides in baked storms: exits 1 if any key has one."""
    bad = 0
    for path in o.files:
        j, at0 = read(path)
        for h in j["storms"]:
            with open(path, "rb") as f:
                for q in h["frames"]:
                    f.seek(at0 + h["data"][0] + q["blob"][0][0])
                    m = dec_margin(unsqueeze(f.read(q["blob"][0][1]), (NZ, NX, NX)))
                    g = lifted(m, q["box"]) if getattr(o, "glass", True) else 0.0
                    if g > 0.002:
                        bad += 1
                        print(f"  {h['name']} {q['t'] / 60:.1f} min: {100 * g:.1f} % of the box is clear air that reads as the cloud's edge")
                    e, w = straight(m, q["box"])
                    if e or w:
                        bad += 1
                        print(f"  {h['name']} {q['t'] / 60:.1f} min: {e} cloud cells at the box's side, a flat wall {w / 1000:.1f} km wide (box {2 * q['box'][2] / 1000:.0f} km)")
        print(f"{path}: {'STRAIGHT SIDES or lifted air in ' + str(bad) + ' keys' if bad else 'no straight side, no lifted air'}")
    if bad:
        sys.exit(1)


def trunks(path, h, at0):
    """The trunk low down (the cloud up to 2 km over the base), read from the packed margins: its middle, its radius (a disc of its
    area) and the vigour that follows from it. What lies under an anvil is not a trunk: `rlow` (60% of the top) holds the low anvil too."""
    lo = []
    with open(path, "rb") as f:
        for q in h["frames"]:
            f.seek(at0 + h["data"][0] + q["blob"][2][0])
            m = unsqueeze(f.read(q["blob"][2][1]), (NZ // 2, NX // 2, NX // 2)) > 128
            z, y, x = axes(q["box"], NX // 2, NZ // 2)
            a = m[(z > h["base"]) & (z < h["base"] + 2000.0)].mean(0) if ((z > h["base"]) & (z < h["base"] + 2000.0)).any() else m[0] * 0.0
            s = float(a.sum())
            dx = 2 * q["box"][2] / (NX // 2)
            lo.append((float((a.sum(0) * x).sum() / s), float((a.sum(1) * y).sum() / s), s * dx * dx) if s > 0 else None)
    big = max([v[2] for v in lo if v] or [1.0])
    top = max(q["top"] for q in h["frames"])
    last = next((v for v in lo if v), (0.0, 0.0, 0.0))
    for q, v in zip(h["frames"], lo):
        last = v if v else (last[0], last[1], 0.0)
        z01 = np.clip((q["top"] - h["base"]) / max(top - h["base"], 1.0), 0.0, 1.0)
        q["low"] = [round(last[0]), round(last[1]), round(1.15 * float(np.sqrt(last[2] / np.pi)))]
        q["vig"] = round(float(z01 * np.clip(last[2] / (0.3 * big), 0.0, 1.0)), 3)


def cmd_pack(o):
    cmd_sides(argparse.Namespace(files=o.files, glass=False))       # (a storm with a straight side does not go in)
    hs, ds = [], []
    with ProcessPoolExecutor(o.jobs) as ex:
        for p in o.files:
            j, at0 = read(p)
            with open(p, "rb") as f:
                for h in j["storms"]:
                    trunks(p, h, at0)
                    f.seek(at0 + h["data"][0]); d = f.read(h["data"][1])
                    got = [ex.submit(repack, [d[a:a + n] for a, n in fr["blob"]], fr["box"], o.far) for fr in h["frames"]]
                    out = bytearray()
                    for fr, g in zip(h["frames"], got):
                        for q, b in enumerate(g.result()):
                            fr["blob"][q] = [len(out), len(b)]; out += b
                    ds.append(bytes(out)); hs.append(h)
    write(o.out, hs, ds)
    info(o.out)
    cmd_sides(argparse.Namespace(files=[o.out], glass=True))


def lifted(m, box):
    """The share of the box's clear air that says it is much nearer to the cloud than it is (300 m and more): 0, or the billows find
    cloud there."""
    on = m > 0.0
    if not on.any():
        return 0.0
    dx, dz = 2 * box[2] / m.shape[2], (box[4] - box[3]) / m.shape[0]
    far = nd.distance_transform_edt(~on, sampling=(dz, dx, dx))
    return float(((far > 900.0) & (m > -500.0)).mean())


def info(path):
    j, at0 = read(path)
    print(f"{path}: {os.path.getsize(path) / 1e6:.1f} MB, {len(j['storms'])} storms, grid {j['NX']}^2 x {j['NZ']}")
    raw0 = j["NX"] ** 2 * j["NZ"]; rawv = (j["NX"] // 4) ** 2 * j["MZ"] * 4
    for h in j["storms"]:
        fr = h["frames"]
        s = [sum(f["blob"][q][1] for f in fr) / 1e6 for q in range(6)]
        print(f"  {h['name']} ({h['cls']}): {len(fr)} keys, {h['life'] / 60:.0f} min, {h['data'][1] / 1e6:.1f} MB = margin {s[0]:.1f} + {s[2]:.1f} + {s[4]:.1f}, "
              f"motion {s[1]:.1f} + {s[3]:.1f} + {s[5]:.1f} (raw level 0: {len(fr) * (raw0 + rawv) / 1e6:.0f} MB, x{len(fr) * (raw0 + rawv) / 1e6 / max(s[0] + s[1], 1e-9):.1f})")
        for f in fr[:: max(1, len(fr) // 10)]:
            b = f["box"]
            print(f"    {f['t'] / 60:5.1f} min  top {f['top'] / 1000:5.1f} km  box {2 * b[2] / 1000:5.1f} km ({2 * b[2] / j['NX']:3.0f} m)  trunk {f.get('low', [0, 0, 0])[2] / 1000:4.1f}  "
                  f"reach {f['rmax'] / 1000:4.1f}  vigour {f['vig']:.2f}  {(f['blob'][0][1] + f['blob'][1][1]) / 1e3:.0f} KB")


def unsqueeze(b, shape):
    a = np.frombuffer(zlib.decompress(b), np.uint8)
    if len(shape) == 4:
        a = a.reshape(shape[3], *shape[:3])
        return np.moveaxis(np.cumsum(np.cumsum(a, -2, dtype=np.uint8), -1, dtype=np.uint8), 0, 3)
    return np.cumsum(np.cumsum(a.reshape(shape), -2, dtype=np.uint8), -1, dtype=np.uint8)


class Player:
    """What the app's shader computes, in numpy: the margin of a storm at an age, at points (the check's reference)."""
    def __init__(self, path, s=0, level=0):
        self.j, self.at0 = read(path); self.h = self.j["storms"][s]; self.path = path; self.l = level; self.c = {}

    def key(self, k):
        if k not in self.c:
            f = self.h["frames"][k]["blob"]
            n, nz, mz = NX >> self.l, NZ >> self.l, MZ >> self.l
            with open(self.path, "rb") as fp:
                o = self.at0 + self.h["data"][0]
                fp.seek(o + f[2 * self.l][0]); a = fp.read(f[2 * self.l][1])
                fp.seek(o + f[2 * self.l + 1][0]); b = fp.read(f[2 * self.l + 1][1])
            self.c = {q: v for q, v in self.c.items() if abs(q - k) < 2}
            self.c[k] = (unsqueeze(a, (nz, n, n)).astype(np.float32), unsqueeze(b, (mz, n // 4, n // 4, 4)).astype(np.float32), nz // 4)
        return self.c[k]

    def margin(self, t, Z, Y, X, flow=True):
        fr = self.h["frames"]
        k = int(np.clip(np.searchsorted([f["t"] for f in fr], t, "right") - 1, 0, len(fr) - 2))
        dt = fr[k + 1]["t"] - fr[k]["t"]; s = (t - fr[k]["t"]) / dt
        a, v, nz2 = self.key(k); b, _, _ = self.key(k + 1)
        A, B = fr[k]["box"], fr[k + 1]["box"]
        u = [(at(v[:nz2, ..., c], A, Z, Y, X) / 255.0 - 0.5) * 2 * V_MAX if flow else 0.0 for c in (0, 1, 2)]
        mA = dec_margin(at(a, A, Z - u[2] * s * dt, Y - u[1] * s * dt, X - u[0] * s * dt))
        g = (1 - s) * dt
        mB = dec_margin(at(b, B, Z + u[2] * g, Y + u[1] * g, X + u[0] * g))
        return mA * (1 - s) + mB * s


def on_ground(a):
    """Where the storm's box stood in its source at one key (x, y of the storm's axis, m): the two outlines from above laid over each other."""
    d, i, c, box = a
    S = Storm(d)
    on = fields(S, i)[2]
    lo = int(2200.0 / S.dz)                                          # (the skin of low cloud kept() leaves out stands under this)
    z, y, x = axes(box, NX, NZ)
    P = (dec_margin(c) > 0.0)[z > 2200.0].any(0).astype(np.float32)
    n = max(1, int(round(2 * box[2] / S.dx)))
    q = np.clip(((np.arange(n) + 0.5) * S.dx / (2 * box[2]) * NX).astype(int), 0, NX - 1)
    P = 2.0 * P[np.ix_(q, q)] - 1.0
    A = on[lo:].any(0).astype(np.float32)
    f = np.fft.rfft2(A, [S.ny + n, S.nx + n]) * np.conj(np.fft.rfft2(P, [S.ny + n, S.nx + n]))
    c = np.fft.irfft2(f, [S.ny + n, S.nx + n])
    iy, ix = np.unravel_index(np.argmax(c), c.shape)
    iy, ix = iy - (S.ny + n) * (iy >= S.ny), ix - (S.nx + n) * (ix >= S.nx)
    return ix * S.dx + box[2] - box[0], iy * S.dx + box[2] - box[1], float(A.sum())


def air_key(a):
    """One key against its source frame: shares of the box (of all its voxels) that are clear air there, 1200 m and more from any cloud of
    the source, and that the packed margin calls inside, or near (over -300 m, the billows' reach). And the farthest such voxel, m."""
    d, i, c, box, org = a
    S = Storm(d)
    on = fields(S, i)[2]
    far = nd.distance_transform_edt(~np.pad(on, ((0, 0), (4, 4), (4, 4))), sampling=(S.dz, S.dx, S.dx)).astype(np.float32) if on.any() else np.full(on.shape, 1e5, np.float32)
    if on.any():
        far = far[:, 4:-4, 4:-4]
    z, y, x = axes(box, NX, NZ)
    e = sample(far, z, y + org[1], x + org[0], ((0.0, S.dz), (0.0, S.dx), (0.0, S.dx)))
    m = dec_margin(c)
    own = nd.distance_transform_edt(m <= 0.0, sampling=((box[4] - box[3]) / NZ, 2 * box[2] / NX, 2 * box[2] / NX)) if (m > 0.0).any() else e
    clear = e > 1200.0
    ins, near = clear & (m > 0.0), clear & (m > -300.0) & (own > 600.0)   # (beside a gap closed on purpose is not lifted air)
    hi = z > box[3] + 400.0 + 6500.0                                  # above what close_low fills
    return float(ins.mean()), float(ins[hi].sum() / ins.size), float(near.mean()), float(e[ins | near].max()) if (ins | near).any() else 0.0


def half_way(a):
    """Two neighbouring keys brought together half way by their motion, as the app does: how far apart they are at the surface, m rms.
    A flow that failed tears what it moves (50 m is usual, 700 m was seen where clear air had been lifted in one key and not the next)."""
    path, s, k = a
    P = Player(path, s, 0)
    A, B = (P.h["frames"][q] for q in (k, k + 1))
    (a, v, nz), (b, _, _) = P.key(k), P.key(k + 1)
    Z, Y, X = np.meshgrid(*axes(A["box"], NX // 2, NZ // 2), indexing="ij")
    h2 = 0.5 * (B["t"] - A["t"])
    U = [(at(v[:nz, ..., c], A["box"], Z, Y, X) / 255.0 - 0.5) * 2 * V_MAX * h2 for c in (0, 1, 2)]
    mA = dec_margin(at(a, A["box"], Z - U[2], Y - U[1], X - U[0])); mB = dec_margin(at(b, B["box"], Z + U[2], Y + U[1], X + U[0]))
    on = np.minimum(np.abs(mA), np.abs(mB)) < 300.0
    return float(np.sqrt(((mA - mB)[on] ** 2).mean())) if on.any() else 0.0


def laid_on(ex, d, path, at_, until=None):
    """Where every key of a storm stands in its simulation: the source frame's number and the storm's axis there (x, y, m), and the last key
    that is the source's own. The axis moves in a straight line: the line most keys agree on."""
    S = Storm(d)
    j, at0 = read(path); h = j["storms"][at_]; fr = h["frames"]
    first = next(i for i in range(S.nt) if kept(fields(S, i)[2], S, S.read("w", i) if S.has("w") else None).any())
    with open(path, "rb") as f:
        cs = []
        for q in fr:
            f.seek(at0 + h["data"][0] + q["blob"][0][0]); cs.append(unsqueeze(f.read(q["blob"][0][1]), (NZ, NX, NX)))
    # (the keys `ending` added hold the last real key's shape, thinning on a box that spreads: laid on that key's frame and box)
    end = min(S.dt * (S.nt - 1 - first), 60.0 * until if until else 1e9)
    last = max(k for k, q in enumerate(fr) if q["t"] <= end + 1.0)
    kk = [min(k, last) for k in range(len(fr))]
    ii = [first + int(round(fr[k]["t"] / S.dt)) for k in kk]
    g = np.array(list(ex.map(on_ground, [(d, i, c, fr[k]["box"]) for i, c, k in zip(ii, cs, kk)])))
    t = np.array([S.dt * (i - first) for i in ii]); w = np.sqrt(g[:, 2]) * (np.arange(len(fr)) <= last)
    best = -1.0
    for p, q in ((p, q) for p in range(len(t)) for q in range(p + 1, len(t)) if t[q] - t[p] > 900.0):
        v = (g[q, :2] - g[p, :2]) / (t[q] - t[p])
        n = float((w * (np.hypot(*(g[:, :2] - g[p, :2] - v * (t - t[p])[:, None]).T) < 500.0)).sum())
        if n > best and np.hypot(*v) < 40.0:
            best, fit = n, [(v[c], g[p, c] - v[c] * t[p]) for c in (0, 1)]
    off = np.hypot(g[:, 0] - np.polyval(fit[0], t), g[:, 1] - np.polyval(fit[1], t))
    fit = [np.polyfit(t, g[:, c], 1, w=w * (off < 600.0) + 1e-9) for c in (0, 1)]
    off = np.hypot(g[:, 0] - np.polyval(fit[0], t), g[:, 1] - np.polyval(fit[1], t))
    print(f"{h['name']}: laid on the source within {np.median(off):.0f} m (median; {int((off < 600.0).sum())} of {len(off)} keys agree), track {fit[0][0]:.1f}, {fit[1][0]:.1f} m/s")
    return h, cs, kk, ii, last, [(float(np.polyval(fit[0], v)), float(np.polyval(fit[1], v))) for v in t]


def cmd_air(o):
    """Every key of a storm, baked or in the library, against the simulation: clear air there that reads as cloud, or as near it, here."""
    j, _ = read(o.stm)
    at_ = next((n for n, h in enumerate(j["storms"]) if o.name in (None, h["name"])), None)
    if at_ is None:
        sys.exit("check: no storm of that name in the file")
    bad = 0
    with ProcessPoolExecutor(o.jobs) as ex:
        h, cs, kk, ii, last, orgs = laid_on(ex, o.storm, o.stm, at_, o.until)
        fr = h["frames"]
        for q, a in zip(fr, ex.map(air_key, [(o.storm, i, c, fr[k]["box"], org) for i, c, k, org in zip(ii, cs, kk, orgs)])):
            ng = a[1] > 0.002 or a[2] > 0.002
            bad += ng
            if ng or o.all:
                print(f"  {q['t'] / 60:6.1f} min: of the box, clear in the source but inside here {100 * a[0]:5.2f} % (above the closed gaps {100 * a[1]:5.2f} %), "
                      f"near the cloud here {100 * a[2]:5.2f} %, up to {a[3]:5.0f} m off")
        e = list(ex.map(half_way, [(o.stm, at_, k) for k in range(len(fr) - 1)]))
    torn = [(fr[k]["t"] / 60, v) for k, v in enumerate(e) if v > 300.0 and k < last and fr[k]["top"] > h["base"] + 2000.0]   # (before that new turrets still appear out of nothing)
    print(f"  {len(fr)} keys, {bad} with clear air that reads as cloud; neighbours half way apart {np.median(e):.0f} m (median), worst "
          + ", ".join(f"{e[k]:.0f} at {fr[k]['t'] / 60:.0f} min" for k in np.argsort(e)[:-4:-1]) + (f"; {len(torn)} TORN (over 300 m)" if torn else ""))
    if bad or torn:
        sys.exit(1)


UP = 4.0                            # m/s: air that rises faster makes turrets


def cmd_age(o):
    """Minutes since the air of each cloudy cell last rose faster than UP, one file a source frame: carried by the simulation's own wind,
    weighted by the cloud's water. The air's place a quarter of a step back at a time; new cloud begins at 0. An hour for 156 frames."""
    S = Storm(o.storm); os.makedirs(o.out, exist_ok=True)
    mv = S.j.get("move", [0, 0]); ns = 4; h = S.dt / ns
    K = np.stack(np.meshgrid(np.arange(S.nz), np.arange(S.ny), np.arange(S.nx), indexing="ij")).astype(np.float32)
    M = A = pv = None
    for i in range(S.nt):
        q = np.minimum(SIG_W * S.read("qc", i) + SIG_I * S.read("qi", i), 0.02); w = S.read("w", i)
        v = np.stack([w / S.dz, (S.read("v", i) - mv[1]) / S.dx, (S.read("u", i) - mv[0]) / S.dx]).astype(np.float32)
        if M is None:
            A = np.zeros_like(q)
        else:
            for s in range(ns):
                f = (s + 0.5) / ns; P = K - (pv * (1 - f) + v * f) * h
                m = nd.map_coordinates(M, P, order=1, mode="nearest")
                A = nd.map_coordinates(M * A, P, order=1, mode="nearest") / np.maximum(m, 1e-9)
                A = np.where(m > 1e-7, A + h / 60.0, 0.0); M = m
        pv = v; M = q; A = np.where(w > UP, 0.0, A) * (q > 1e-5)
        a = np.clip(A, 0, 250)
        if (q > THR / 2).any():     # (clear air holds the nearest cloud's, so that nothing fades at the surface)
            a = a[tuple(nd.distance_transform_edt(q <= THR / 2, return_distances=False, return_indices=True))]
        np.save(os.path.join(o.out, f"a{i:04d}.npy"), np.rint(a).astype(np.uint8))


ICE_AGE = (5.0, 20.0)               # minutes: outflow ice keeps its billows until the first and has lost them by the second (photo series: 10 to 15)
ICE_FAR = 1.0                       # minutes of age a kilometre from the nearest updraught counts for


def ice_key(a):
    """One key's softness by the ice's age, its three motion blobs pressed again."""
    d, ages, i, late, box, org, b = a
    S = Storm(d)
    g = nd.gaussian_filter(np.load(os.path.join(ages, f"a{i:04d}.npy")).astype(np.float32), 0.7) + late
    up = (S.read("w", i)[int(2000.0 / S.dz):] > UP).any(0)
    far = nd.distance_transform_edt(~up, sampling=S.dx).astype(np.float32) / 1000.0 if up.any() else np.full(up.shape, 30.0, np.float32)
    g += ICE_FAR * np.minimum(far, 30.0)[None]
    z, y, x = axes(box, NQ, MQ)
    f = np.clip((sample(g, z, y + org[1], x + org[0], ((0.0, S.dz), (0.0, S.dx), (0.0, S.dx))) - ICE_AGE[0]) / (ICE_AGE[1] - ICE_AGE[0]), 0.0, 1.0)
    v = unsqueeze(b, (MZ, NQ, NQ, 4)).copy(); nz = 2 * MQ
    v[MQ:nz, ..., 3] = np.rint(v[MQ:nz, ..., 3] * (f * f * (3.0 - 2.0 * f)))
    out = []
    for l in range(3):
        out.append(squeeze(v))
        if l < 2:
            v, nz = half_motion(v, nz), nz // 2
    return out


def cmd_ice(o):
    """Young ice stays crisp: a baked storm's softness (the air's slices' alpha: thin ice in air at rest) x how long ago that air last rose."""
    j, at0 = read(o.src); h = j["storms"][0]
    with ProcessPoolExecutor(o.jobs) as ex:
        _, _, kk, ii, last, orgs = laid_on(ex, o.storm, o.src, 0, o.until)
        with open(o.src, "rb") as f:
            f.seek(at0 + h["data"][0]); d = f.read(h["data"][1])
        fr = h["frames"]
        jobs = [(o.storm, o.age, i, (q["t"] - fr[k]["t"]) / 60.0, fr[k]["box"], org, d[q["blob"][1][0]:sum(q["blob"][1])]) for q, i, k, org in zip(fr, ii, kk, orgs)]
        out = bytearray()
        for q, v in zip(fr, ex.map(ice_key, jobs)):
            for l in range(3):
                for n, b in ((2 * l, d[q["blob"][2 * l][0]:sum(q["blob"][2 * l])]), (2 * l + 1, v[l])):
                    q["blob"][n] = [len(out), len(b)]; out += b
    h["ice"] = [*ICE_AGE, ICE_FAR]
    write(o.out, [h], [bytes(out)])
    print(f"{h['name']}: softness by age in {len(fr)} keys, {len(d) / 1e6:.1f} -> {len(out) / 1e6:.1f} MB")


def cmd_check(o):
    if not o.org:
        return cmd_air(o)
    cmd_play(o)


def cmd_play(o):
    """Plays the packed storm about half way between keys and compares with the source's own frame there, with and without the motion."""
    S = Storm(o.storm)
    P = {l: Player(o.stm, 0, l) for l in (0, 1, 2)}
    fr = P[0].h["frames"]
    j0 = json.load(open(o.stm + ".json")) if os.path.exists(o.stm + ".json") else None
    res = []
    tmp = o.stm + ".chk"; os.makedirs(tmp, exist_ok=True)
    rows = [scan((o.storm, i, tmp)) for i in range(0, S.nt)]
    first = next(r["t"] for r in rows if r["any"])
    for k in range(2, len(fr) - 1, max(1, len(fr) // o.n)):
        # (the source frame nearest the middle, if there is one between the two keys)
        i = int(round((0.5 * (fr[k]["t"] + fr[k + 1]["t"]) + first - S.t0) / S.dt - 0.01))
        tm = S.t0 + i * S.dt
        if not fr[k]["t"] + 1.0 < tm - first < fr[k + 1]["t"] - 1.0 or i >= S.nt:
            continue
        # (the source's own margin on key k's box, through the same path)
        box = fr[k]["box"]
        org = o.org
        key_frame((o.storm, tmp, 0, i, box, org, fr[k]["top"], 0.0, None, 2500.0))
        m = np.load(os.path.join(tmp, "k0000.npz"))["m"].astype(np.float32)[::2, ::2, ::2]
        z, y, x = axes(box, NX, NZ)
        Z, Y, X = np.meshgrid(z[::2], y[::2], x[::2], indexing="ij")
        sh = np.abs(m) < 300
        rr = [tm / 60]
        for l, fl in ((0, True), (0, False), (1, True), (2, True)):
            p = P[l].margin(tm - first, Z, Y, X, fl)
            rr.append(float(np.sqrt(((p - m) ** 2)[sh].mean())))
        vox = 2 * box[2] / NX
        res.append(rr + [vox])
        print(f"  {rr[0]:6.1f} min: error at the surface {rr[1]:4.0f} m with motion, {rr[2]:4.0f} m cross-faded, half level {rr[3]:4.0f}, quarter {rr[4]:4.0f} (voxel {vox:.0f} m)")
    if res:
        a = np.mean(res, 0)
        print(f"  mean: {a[1]:.0f} m with motion, {a[2]:.0f} m cross-faded, {a[3]:.0f} half, {a[4]:.0f} quarter")


def cmd_synth(o):
    """A test storm without a simulator: a stack of rising, widening spheres and a spreading lens."""
    os.makedirs(o.storm, exist_ok=True)
    nx, nz, dx, dz, nt, dt = 128, 64, 300.0, 250.0, 40, 180.0
    rng = np.random.default_rng(3)
    Z, Y, X = np.meshgrid((np.arange(nz) + .5) * dz, (np.arange(nx) + .5) * dx, (np.arange(nx) + .5) * dx, indexing="ij")
    c = nx * dx / 2
    th = [(rng.uniform(0, 3600), c + rng.normal(0, 900), c + rng.normal(0, 900), rng.uniform(600, 1300)) for _ in range(60)]
    for i in range(nt):
        t = i * dt
        q = np.zeros(X.shape, np.float32); ice = np.zeros(X.shape, np.float32)
        for b, x0, y0, r0 in th:
            s = t - b
            if s < 0 or s > 1500: continue
            zc = 1500 + min(b / 3600, 1) * 8500 + 2500 * (1 - np.exp(-s / 400)); r = r0 + .14 * (zc - 1500) * .4
            r *= 1 - max(0, (s - 900) / 600)
            q = np.maximum(q, np.clip((r - np.sqrt((X - x0) ** 2 + (Y - y0) ** 2 + (Z - zc) ** 2)) / 300, 0, 1))
        if t > 3000:
            R = 2500 + 9000 * np.sqrt(min((t - 3000) / 2400, 1)); f = max(0, 1 - max(0, t - 5400) / 1800)
            ice = np.clip((1 - np.sqrt(((X - c - .5 * R) / (1.5 * R)) ** 2 + ((Y - c) / R) ** 2) - np.abs(Z - 11500) / 5000) * 4, 0, 1) * f
        (q * 1e-3).astype(np.float16).tofile(f"{o.storm}/qc_{i:04d}.f16"); (ice * 2e-4).astype(np.float16).tofile(f"{o.storm}/qi_{i:04d}.f16")
    json.dump(dict(name="synth", source="bake.py synth", nx=nx, ny=nx, nz=nz, dx_m=dx, dz_m=dz, nt=nt, dt_s=dt, t0_s=0, ground_z_m=0, tropopause_m=12000, fields=["qc", "qi"]),
              open(f"{o.storm}/storm.json", "w"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("bake"); p.add_argument("storm"); p.add_argument("--out", required=True); p.add_argument("--name")
    p.add_argument("--class", dest="cls", default="ordinary", choices=["congestus", "ordinary", "multicell", "supercell", "cap"])
    p.add_argument("--dt-grow", type=float, default=60.0); p.add_argument("--dt-late", type=float, default=180.0)
    p.add_argument("--t-split", type=float); p.add_argument("--t-from", type=float); p.add_argument("--t-to", type=float)
    p.add_argument("--tropo", type=float, help="the level (m) the app stretches to its own tropopause; default the storm's tropopause_m, else its top")
    p.add_argument("--rim", type=float, default=0.0, help="thin the cloud over this far (m) toward the domain's side walls: an anvil that ran into them")
    p.add_argument("--end", type=float, nargs=2, metavar=("TRUNK", "VEIL"), help="minutes: end the storm after its last frame, the trunk dissolving from below, the anvil thinning")
    p.add_argument("--fine", help="a folder with the same storm's qc, qi, ex on a finer grid (same frames, same ground): the margin is drawn from it")
    p.add_argument("--close", type=float, default=2500.0, help="gaps in the trunk narrower than twice this (m) are closed at its base, none 6.5 km up")
    p.add_argument("--still", action="store_true", help="the storm does not drift through its box (a formula's)")
    p.add_argument("--jobs", type=int, default=5); p.add_argument("--keep", action="store_true"); p.set_defaults(f=cmd_bake)
    p = sp.add_parser("sides"); p.add_argument("files", nargs="+"); p.set_defaults(f=cmd_sides)
    p = sp.add_parser("pack"); p.add_argument("files", nargs="+"); p.add_argument("--out", required=True); 
    p.add_argument("--jobs", type=int, default=5); p.add_argument("--far", type=int, default=0, help="coarser margin codes beyond 360 m from the surface, in steps of this many (4: 8 % smaller)"); p.set_defaults(f=cmd_pack)
    p = sp.add_parser("info"); p.add_argument("file"); p.set_defaults(f=lambda o: info(o.file))
    p = sp.add_parser("check"); p.add_argument("storm"); p.add_argument("stm"); p.add_argument("--n", type=int, default=8)
    p.add_argument("--name", help="which storm of a library"); p.add_argument("--until", type=float, help="minutes: the last key that is the source's own (bake --t-to with --end)"); p.add_argument("--all", action="store_true", help="print the good keys too")
    p.add_argument("--jobs", type=int, default=5)
    p.add_argument("--org", type=float, nargs=2, help="instead: the error of playback between keys; the storm's axis in the source (m), as bake --still printed it"); p.set_defaults(f=cmd_check)
    p = sp.add_parser("refit"); p.add_argument("src"); p.add_argument("--out", required=True); p.add_argument("--jobs", type=int, default=5); p.set_defaults(f=cmd_refit)
    p = sp.add_parser("age"); p.add_argument("storm"); p.add_argument("--out", required=True); p.set_defaults(f=cmd_age)
    p = sp.add_parser("ice"); p.add_argument("storm"); p.add_argument("src"); p.add_argument("--age", required=True); p.add_argument("--out", required=True)
    p.add_argument("--until", type=float, help="as for check"); p.add_argument("--jobs", type=int, default=5); p.set_defaults(f=cmd_ice)
    p = sp.add_parser("synth"); p.add_argument("storm"); p.set_defaults(f=cmd_synth)
    o = ap.parse_args()
    o.f(o)


if __name__ == "__main__":
    main()
