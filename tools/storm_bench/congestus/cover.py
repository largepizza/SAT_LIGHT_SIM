"""How much of a storm is cloud at a height, for versions of the storm map's bake and for the recorded storms (model 1), without the app.
    python cover.py check <cells.json> <live outbox json> [name=value ...]   the bake here against `storms map level=0` tops"""
import json, os, subprocess, sys, tempfile
import numpy as np
EXE = os.environ.get('COVER_EXE', 'cover.exe')
KM = 600.0
def bake(cells, x=0., y=0., half=38.4, **kw):
    f = os.path.join(tempfile.gettempdir(), f'cover_{os.getpid()}.f32')
    r = subprocess.run([EXE, cells, str(x), str(y), str(half), f] + [f'{k}={v}' for k, v in kw.items()], capture_output=True, text=True)
    if r.returncode: raise SystemExit(r.stderr)
    a = np.fromfile(f, np.float32); os.remove(f)
    return a[:512 * 512 * 64].reshape(64, 512, 512), a[512 * 512 * 64:].reshape(512, 512, 4), r.stdout.strip()
def tops(M):
    """The column's stored top (cloud_v2_stormmap.comp: where the surface's reach ends, less the reach)."""
    T = np.full(M.shape[1:], -1., np.float32); up = np.full(M.shape[1:], -4000., np.float32)
    for k in range(63, -1, -1):
        m = M[k]; t = np.maximum(-480 + (k + .5 + np.clip((m + 1200) / np.maximum(m - up, 1), 0, 1)) * 240 - 1200, 0)
        T = np.where((T < 0) & (m > -1200), t, T); up = m
    return np.maximum(T, 0)
if __name__ == '__main__' and sys.argv[1] == 'check':
    kw = dict(a.split('=') for a in sys.argv[4:])
    for r in json.load(open(sys.argv[3]))['results']:
        if not r['cmd'].startswith('storms map level=0'): continue
        m = r['result']['map']; A = np.array(m['tops_m'], float).reshape(128, 128)
        M, W, s = bake(sys.argv[2], **kw); B = tops(M).reshape(128, 4, 128, 4).max((1, 3))
        print(s, '| voxels app', m['levels'][0]['voxels'], 'here', int((M > 0).sum()), '| top', m['levels'][0]['top_m'], int(B.max()))
        print('tops: correlation %.4f  mean app %.0f here %.0f  |diff| p50 %.0f p90 %.0f m' % (np.corrcoef(A.ravel(), B.ravel())[0, 1], A.mean(), B.mean(), *np.percentile(abs(A - B), [50, 90])))
        print('low part (tops under 3 km) share app %.3f here %.3f' % ((A < 3000).mean(), (B < 3000).mean()), '| eye column', A[63:65, 63:65].ravel(), B[63:65, 63:65].ravel().round())
R = 6371000.
def frame(d):
    e = np.cross([0, 0, 1], d); e /= np.linalg.norm(e); return e, np.cross(d, e)
def recorded(J, X, Y, hs, base, toph, lib=os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../assets/storms/storms.slib')):
    """Model 1's margin (m) at the places X, Y (m east and north of the eye) and heights hs (m above the sea): cv2VolWalk's union of the recordings."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../storm_bake'))
    import bake
    E = np.array(J['eye']); e, n = frame(E); best = np.full((len(hs),) + X.shape, -1e4, np.float32)
    pl = [bake.Player(lib, s, 1) for s in range(3)]
    for c in J['cells']:
        P = pl[c['rec']]; d = np.array(c['dir']); x0, y0 = d @ e * R, d @ n * R
        if max(abs(x0), abs(y0)) > abs(X).max() + 30e3 or c['share'] <= 0: continue
        sh = np.array(c['shear']); xs = sh - d * (sh @ d); xs /= np.linalg.norm(xs); ys = np.cross(d, xs)
        dx, dy = X - x0, Y - y0; sx, sy = np.array([xs @ e, xs @ n]), np.array([ys @ e, ys @ n])
        px = (dx * sx[0] + dy * sx[1]) / c['across']; py = (dx * sy[0] + dy * sy[1]) / c['across'] * (-1 if c['mirror'] else 1)
        zr = (P.h['tropo'] - P.h['base']) / max(c['up'], .1); over = np.clip((c['t'] / c['life'] - .85) / .15, 0, 1); over = over * over * (3 - 2 * over)
        z = P.h['base'] + (np.array(hs, float) - base) / (toph - base) * zr
        Z = np.broadcast_to(z[:, None, None], best.shape); f = P.h['frames']; k = int(np.clip(np.searchsorted([q['t'] for q in f], c['t'], 'right') - 1, 0, len(f) - 2)); b = f[k]['box']
        m = P.margin(c['t'], Z, np.broadcast_to(py, best.shape), np.broadcast_to(px, best.shape))
        out = (abs(px - b[0]) > b[2]) | (abs(py - b[1]) > b[2]) | (Z < b[3]) | (Z > b[4])
        best = np.maximum(best, np.where(out, -1e4, m * c['across'] - 1000 * max(over, 1 - c['share']) * c['across']))
    return best
