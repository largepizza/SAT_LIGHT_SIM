"""How often the storms flash in both storm models (cloud_v2_lightning.comp: the cells' own flashes and the storm regions'), and how many of
storm_model 2's stand in a tower, from the same cells, without the app.
    python flashes.py <cells.json> [boxes] [name=value ...]   COVER_EXE as for cover.py; cells.json from cells.exe (a radius of ~500 km)
The cloud is the margin over 0 (no lobes, no erosion), so the numbers are good for the ratio of the models, not for the rate itself."""
import json, os, struct, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cover as cv
CU = 12000.   # stormCumulusReachKm
V = dict(rt=3.6652, rr=3.0317, hT=.42, Rt=9., Rr=5., m0=400., k=.9, n=20, base=450., span=14330.)
KIND, AREA = np.array([1, 2, 12, 3, 3, .35]), np.array([.15, .3, 1, 1, 1, .3])
ss = lambda a, b, x: (lambda q: q * q * (3 - 2 * q))(np.clip((x - a) / (b - a), 0, 1))
def reach1(c, lib):
    f = lib[c['rec']]['frames']; k = int(np.clip(np.searchsorted([q['t'] for q in f], c['t'], 'right') - 1, 0, len(f) - 2)); r = 0.
    for F in f[k:k + 2]:
        lz = max(F['low'][2], 1200.); r = max(r, F['rmax'] + 1200, np.hypot(*F['low'][:2]) + lz + min(CU, 2.5 * lz) + 500, np.hypot(*F['rain'][:2]) + 1.5 * max(F['rain'][2], 800) + 2000 / c['across'] if F.get('rain') else 0)
    return 1.02 * (r * c['across'] + 300) + 500
def column(M, zs, z):
    """Cloud in the pass' 16 samples of a column: base and top of all of it, base of the run under the top."""
    b = np.full(M.shape[1:], -1.); t = b.copy(); run = b.copy(); prev = np.zeros(b.shape, bool)
    for h in zs:
        m = z(h) > 0; b = np.where((b < 0) & m, h, b); run = np.where(m & ~prev, h, run); t = np.where(m, h, t); prev = m
    return b, t, run
def main():
    a = dict(q.split('=') for q in sys.argv[2:] if '=' in q); V.update({k: float(v) for k, v in a.items()}); nb = int(next((q for q in sys.argv[2:] if '=' not in q), 4))
    J = json.load(open(sys.argv[1])); C = J['cells']; fl = open(os.path.join(os.path.dirname(cv.__file__), '../../../assets/storms/storms.slib'), 'rb'); n = struct.unpack('3I', fl.read(12))[2]; lib = [r for r in json.loads(fl.read(n))['storms'] if len(r['frames']) > 1]
    E = np.array(J['eye']); e, nn = cv.frame(E); rng = np.random.default_rng(1)
    P = np.array([c['dir'] for c in C]); s = np.array([c['peak'] * c['vig'] * c['share'] for c in C]); act = ss(.35, .75, s); kd = np.array([c['kind'] for c in C]); role = np.array([c['role'] for c in C]); fk = np.array([c['flash'] for c in C]); size = np.array([c['size'] for c in C])
    x, y = P @ e * cv.R, P @ nn * cv.R; rate = V['rt'] * act * (role >= 1) * KIND[kd] * fk
    R1 = np.array([reach1(c, lib) for c in C])
    R2 = 1.9 * (6000 * (1 + .9 * size) * (.7 + .3 * role) + 1500)
    base, span = V['base'], V['span']; zs = [150 + (base + span + 250 + 1350 ) * (k + .5) / 16 for k in range(16)]; hT = V['hT'] * (base + span + 250)
    live = [i for i in range(len(C)) if rate[i] > .5]; tot = np.zeros(8); print('%d cells, %.0f flashes a minute from their towers within the list' % (len(C), rate.sum()))
    c = (np.arange(512) + .5) * 150 - 38400; sl = slice(1, None, 4)
    for i in rng.choice(live, min(nb, len(live)), replace=False):
        cx, cy = x[i], y[i]; M, W, _ = cv.bake(sys.argv[1], cx / 1000, cy / 1000); X, Y = np.meshgrid(c[sl] + cx, c[sl] + cy)
        def z2(h, M=M[:, sl, sl]):
            q = np.clip((h - base + 480) / 240 - .5, 0, 62.99); k = int(q); return (M[k] * (1 - q + k) + M[k + 1] * (q - k)) if h - base > -480 else np.full(X.shape, -4000.)
        A = cv.recorded(J, X, Y, zs, base, base + span); z1 = lambda h: A[int(np.argmin(abs(np.array(zs) - h)))]
        out = []
        for m, z, Rk in ((1, z1, R1), (2, z2, R2)):
            b, t, run = column(np.zeros((1,) + X.shape), zs, z); tw = (b > 0) & (t - b >= 1500); rg = tw & (t - run >= 1500) & (t >= .55 * (base + span + 250))
            near = np.zeros(X.shape); ka = np.zeros(X.shape)
            for j in range(len(C)):
                d = np.hypot(X - x[j], Y - y[j]); v = ss(.2, .6, s[j]) * (1 - ss(.3 * Rk[j], Rk[j], d)); ka = np.where(v > near, AREA[kd[j]], ka); near = np.maximum(near, v)
            out.append((tw, rg, ss(.05, .5, near) * ka))
        hi = z2(hT); px = 600.
        def spiral(x0, y0, Rk):      # the pass' search: the first place with 400 m of margin, or the best
            n = int(V['n']); k = np.arange(n); an = 2.399963 * k + rng.random() * 6.2832; r = Rk * 1000 * np.sqrt(k / n)
            u, w = ((x0 - cx + r * np.cos(an) + 38400) / px).astype(int), ((y0 - cy + r * np.sin(an) + 38400) / px).astype(int); ok = (u >= 0) & (w >= 0) & (u < 128) & (w < 128); m = np.where(ok, hi[np.clip(w, 0, 127), np.clip(u, 0, 127)], -4000.)
            g = np.where(m > V['m0'])[0]; j = g[0] if len(g) else int(np.argmax(m)); return m[j] > 0
        T = np.zeros(3); inb = [j for j in range(len(C)) if rate[j] > 0 and max(abs(x[j] - cx), abs(y[j] - cy)) < 30e3]
        for j in inb:
            w = 6000 * (.7 + .6 * size[j]); u = ((x[j] - cx + (rng.random(200) - .5) * w + 38400) / px).astype(int); v = ((y[j] - cy + (rng.random(200) - .5) * w + 38400) / px).astype(int)
            T += rate[j] * np.array([out[0][0][v, u].mean(), out[1][0][v, u].mean(), V['k'] * np.mean([spiral(x[j] + (rng.random() - .5) * w, y[j] + (rng.random() - .5) * w, V['Rt']) for _ in range(60)])])
        dA = V['rr'] * (.6 * .6) / 400.; mid = (abs(X - cx) < 30e3) & (abs(Y - cy) < 30e3); G = np.zeros(3)
        G[0] = (out[0][2] * out[0][1])[mid].sum() * dA; G[1] = (out[1][2] * out[1][1])[mid].sum() * dA
        sel = np.argwhere(mid & (out[1][2] > 0)); sel = sel[rng.permutation(len(sel))[:3000]]; ntot = (mid & (out[1][2] > 0)).sum()
        G[2] = V['k'] * np.mean([out[1][2][q, r] * spiral(X[q, r], Y[q, r], V['Rr']) for q, r in sel]) * ntot * dA if len(sel) else 0
        print('box %4.0f %4.0f km  possible %5.1f | towers: model 1 %5.1f, model 2 before %5.1f, now %5.1f | regions: %5.1f, %5.1f, %5.1f' % (cx / 1000, cy / 1000, sum(rate[j] for j in inb), *T, *G)); tot += [*T, *G, 0, 0]
    print('all            towers %5.1f %5.1f %5.1f | regions %5.1f %5.1f %5.1f | model 2 over model 1: before %.2f, now %.2f (towers %.2f, regions %.2f)' % (*tot[:6], (tot[1] + tot[4]) / (tot[0] + tot[3]), (tot[2] + tot[5]) / (tot[0] + tot[3]), tot[2] / tot[0], tot[5] / max(tot[3], 1e-9)))
main()
