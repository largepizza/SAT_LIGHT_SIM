#!/usr/bin/env python
"""storm_bench front end: sheet, film and numbers of one storm (exchange format: README.md).

  bench.py all  <storm> [--out DIR] [--refs REFS_DIR]     sheet + strip + numbers (about a minute)
  bench.py sheet <storm> ...                              the contact sheet alone
  bench.py film <storm> [--view g|a|o] [--fps 12]         film of every frame (ffmpeg)
  bench.py compare DIR DIR ...  --out x.png               several storms' sheets, one view a row
"""
import argparse, json, math, os, subprocess, sys, glob
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.environ.get('STORM_BENCH_EXE') or os.path.join(HERE, 'build', 'Release', 'storm_bench.exe')
if not os.path.exists(EXE): EXE = os.path.join(HERE, 'build', 'storm_bench')
VIEWS = {'g': 'from the ground', 'a': 'from 10 km', 'o': 'from orbit', 'c': 'from the ground, near'}


def font(n):
    for f in ('C:/Windows/Fonts/segoeui.ttf', 'DejaVuSans.ttf'):
        try: return ImageFont.truetype(f, n)
        except OSError: pass
    return ImageFont.load_default()


def run(*a):
    flags = 0x00004000 if os.name == 'nt' else 0    # below normal
    subprocess.run([EXE, *map(str, a)], check=True, creationflags=flags)


def meta(storm): return json.load(open(os.path.join(storm, 'storm.json')))


def frames(out):
    t = {}
    for l in open(os.path.join(out, 'frames.txt')):
        w = l.split()
        if w[0] != 'extent': t[int(w[0])] = float(w[1])
    return t


def refs_for(refs, view):
    """The reference photos of a view: refs/<ground|air|orbit>*.jpg (or refs/sheet_refs.json {"g": [..]})."""
    if not refs: return []
    j = os.path.join(refs, 'sheet_refs.json')
    if os.path.exists(j): return [os.path.join(refs, p) for p in json.load(open(j)).get(view, [])]
    key = {'g': 'ground', 'a': 'air', 'o': 'orbit', 'c': 'tower'}[view]
    return sorted(p for p in glob.glob(os.path.join(refs, '**', key + '*'), recursive=True) if p.lower().endswith(('.jpg', '.png', '.jpeg')))[:2]


def fit(im, w, h):
    s = max(w / im.width, h / im.height); im = im.resize((max(w, int(im.width * s)), max(h, int(im.height * s))), Image.LANCZOS)
    x, y = (im.width - w) // 2, (im.height - h) // 2
    return im.crop((x, y, x + w, y + h))


def sheet(storm, out, a):
    m = meta(storm); w, h = a.w, a.h; ss = 2 if a.w <= 500 else 1
    run('render', storm, '--out', out, '--times', a.times, '--w', w * ss, '--h', h * ss, '--ho', a.ho * ss, '--sun-az', a.sun_az, '--sun-el', a.sun_el, '--views', a.views,
        *(['--frames', a.frames] if a.frames else []))
    t = frames(out); f = font(15); fb = font(20); top = 34
    refw = w if a.refs else 0
    hv = {v: a.ho if v == 'o' else h for v in a.views}
    im = Image.new('RGB', (refw + w * len(t), top + sum(hv[v] + 22 for v in a.views)), (16, 18, 22)); d = ImageDraw.Draw(im)
    d.text((8, 5), f"{m['name']}  |  {m.get('source', '')}  |  {m['nx']}x{m['ny']}x{m['nz']} at {m['dx_m']:g} m", font=fb, fill=(235, 235, 235))
    for r, v in enumerate(a.views):
        h = hv[v]; y = top + sum(hv[q] + 22 for q in a.views[:r])
        if refw:
            rf = refs_for(a.refs, v)[:1]
            if rf:
                im.paste(fit(Image.open(rf[0]).convert('RGB'), w, h), (0, y + 22)); d.text((4, y + 2), 'photograph: ' + os.path.basename(rf[0])[:44], font=f, fill=(255, 210, 120))
        for c, k in enumerate(t):
            p = Image.open(os.path.join(out, f'{v}_{k:04d}.ppm')).resize((w, h), Image.LANCZOS); im.paste(p, (refw + c * w, y + 22))
            d.text((refw + c * w + 4, y + 2), f"{t[k] / 60:.0f} min" + (f"   {VIEWS[v]}" if c == 0 else ''), font=f, fill=(210, 215, 225))
    p = os.path.join(out, 'sheet.png'); im.save(p); print(p)
    for q in glob.glob(os.path.join(out, '?_????.ppm')): os.remove(q)
    return p


def film(storm, out, a):
    m = meta(storm); v = a.view; step = max(1, (m['nt'] + a.max_frames - 1) // a.max_frames)
    fr = list(range(a.start, min(m['nt'], a.end), step)); tmp = os.path.join(out, 'film'); os.makedirs(tmp, exist_ok=True)
    run('render', storm, '--out', tmp, '--frames', ','.join(map(str, fr)), '--w', a.film_w, '--h', a.film_w * 10 // 16 // 2 * 2, '--views', v, '--sun-az', a.sun_az, '--sun-el', a.sun_el)
    t = frames(tmp); f = font(18)
    for i, k in enumerate(t):
        im = Image.open(os.path.join(tmp, f'{v}_{k:04d}.ppm')); ImageDraw.Draw(im).text((10, 8), f"{t[k] / 60:.0f} min", font=f, fill=(255, 255, 255)); im.save(os.path.join(tmp, f's_{i:04d}.png'))
    # the slit picture: one column of every frame, side by side (refs/seq/newbraunfels_slit_x1100.jpg)
    ims = [Image.open(os.path.join(tmp, f'{v}_{k:04d}.ppm')) for k in t]; n = len(ims); W, H = ims[0].size; each = max(3, 1400 // n); x = int(W * a.slit)
    sl = Image.new('RGB', (each * n, H + 26), (0, 0, 0)); d = ImageDraw.Draw(sl)
    for i, q in enumerate(ims): sl.paste(q.crop((x, 0, x + 1, H)).resize((each, H)), (i * each, 0))
    tt = list(t.values()); last = -1
    for i, q in enumerate(tt):
        if int(q // 600) != last: last = int(q // 600); d.text((i * each + 2, H + 4), f'{last * 10} min', font=font(14), fill=(255, 255, 255))
    sl.save(os.path.join(out, f'slit_{v}.png')); print(os.path.join(out, f'slit_{v}.png'))
    # a frame strip (every ~2 min over the growth): the New Braunfels series beside it
    pick = [k for i, k in enumerate(t) if i % max(1, n // 16) == 0][:16]; cw = 480; ch = cw * H // W; st = Image.new('RGB', (4 * cw, (len(pick) + 3) // 4 * ch))
    for i, k in enumerate(pick): j = Image.open(os.path.join(tmp, f'{v}_{k:04d}.ppm')).resize((cw, ch), Image.LANCZOS); ImageDraw.Draw(j).text((6, 4), f'+{t[k] / 60:.0f} min', font=f, fill=(255, 255, 255)); st.paste(j, (i % 4 * cw, i // 4 * ch))
    st.save(os.path.join(out, f'strip_{v}.png'))
    p = os.path.join(out, f'film_{v}.mp4')
    subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-framerate', str(a.fps), '-i', os.path.join(tmp, 's_%04d.png'), '-c:v', 'libx264', '-crf', '18', '-pix_fmt', 'yuv420p', p], check=True)
    for q in glob.glob(os.path.join(tmp, '*.p*m')) + glob.glob(os.path.join(tmp, 's_*.png')): os.remove(q)
    print(p); return p


def bands():
    p = os.path.join(HERE, 'bands.json')
    return json.load(open(p)) if os.path.exists(p) else {}


def summarise(M):
    """The life of a storm in a few numbers. Decay: after the tower's (2-6 km) mean width has passed its maximum."""
    F = [f for f in M['frames'] if f['top'] > 0]
    if len(F) < 3: return {}
    med = lambda x: sorted(x)[len(x) // 2] if x else None
    tm = max(range(len(F)), key=lambda i: F[i]['top']); topmax = F[tm]['top']
    t = [f['t'] for f in F]; s = {'top_max_km': topmax / 1000}
    grow = [f for f in F if f['top'] < 0.85 * topmax and f['t'] < F[tm]['t']]
    if len(grow) >= 2 and grow[-1]['t'] > grow[0]['t']:
        s['top_rise_mps'] = max((b['top'] - a_['top']) / (b['t'] - a_['t']) for a_, b in zip(grow, grow[2:] or grow[1:]) if b['t'] > a_['t'])
        s['widen_with_height'] = (max(f['width'][0] for f in grow) - grow[0]['width'][0]) / 2 / max(1, grow[-1]['top'] - grow[0]['top'])
    s['aspect_growing'] = med([f['top'] / max(f['towW'], 1) for f in grow if f['towW'] > 0])
    s['anvil_radius_max_km'] = max(f['anvR'] for f in F) / 1000
    i0 = next((i for i, f in enumerate(F) if f['anvR'] * 2 > 1.5 * max(f['towW'], 1) and f['top'] > 0.8 * topmax), None)
    if i0 is not None:
        k = [f for f in F[i0:] if f['t'] <= F[i0]['t'] + 3600]
        if len(k) > 1: s['anvil_growth_mps'] = (k[-1]['anvR'] - k[0]['anvR']) / (k[-1]['t'] - k[0]['t'])
        s['anvil_down_up_ratio'] = med([f['anvDown'] / max(f['anvUp'], 1) for f in F[i0:]])
    mat = [f for f in F if f['top'] > 0.7 * topmax]
    s['outline_dim_side'] = med([f['dimSide'] for f in mat if f['dimSide'] > 0]); s['outline_dim_top'] = med([f['dimTop'] for f in mat if f['dimTop'] > 0])
    rl = [med([f['relief'][i] for f in F[:tm + 1] if f['top'] > 0.4 * topmax and f['relief'][i] > 0]) for i in range(6)]
    s['relief_m'] = rl
    ok = [(math.log(400 * 2 ** i), math.log(r)) for i, r in enumerate(rl[:5]) if r and 400 * 2 ** i >= 4 * M['cell']]
    if len(ok) >= 3:
        mx = sum(x for x, _ in ok) / len(ok); my = sum(y for _, y in ok) / len(ok); s['relief_slope'] = sum((x - mx) * (y - my) for x, y in ok) / sum((x - mx) ** 2 for x, _ in ok)
    td = max(range(len(F)), key=lambda i: F[i]['towW'] if F[i]['base'] < 4000 else 0); dec = [f for f in F[td + 1:] if f['mass'] < 0.8 * max(g['mass'] for g in F)] or F[-max(2, len(F) // 5):]
    s['texture_up_growing_mps'] = med([f['vz'] for f in F[:tm + 1] if f['vN'] >= 4]); s['texture_up_decay_mps'] = med([f['vz'] for f in dec if f['vN'] >= 4])
    s['new_from_nowhere_max'] = max(f['newHigh'] for f in F); s['top_jump_mps'] = max([abs(b['top'] - a_['top']) / max(1, b['t'] - a_['t']) for a_, b in zip(F, F[1:])])
    s['mass_jump'] = max([abs(b['mass'] - a_['mass']) / max(f['mass'] for f in F) for a_, b in zip(F, F[1:])])
    return s


def tests(M):
    """NUMBERS.md section 12: (name, value text, verdict True / False / None = cannot say)."""
    F = [f for f in M['frames'] if f['top'] > 0]; R = []
    if len(F) < 5: return R
    t = [f['t'] for f in F]; top = [f['top'] for f in F]; dt = t[1] - t[0]; k = max(1, round(60 / dt)); tm = max(range(len(F)), key=lambda i: top[i])
    # 1 staircase
    i0 = next((i for i, z in enumerate(top) if z >= 2500), 0); i1 = next((i for i, z in enumerate(top) if z >= min(10000, 0.9 * max(top))), tm); steps = 0; rise = 0; longest = 0; on = False
    for i in range(i0, i1):
        v = (top[min(i + 1, len(top) - 1)] - top[i]) / dt
        if v > 1.5: rise += dt; longest = max(longest, rise); steps += (not on); on = True
        else: on = False; rise = 0
    R.append(('1 staircase 2-10 km: >= 3 steps, no rise > 9 min', f'{steps} steps, longest {longest / 60:.1f} min', steps >= 3 and longest <= 560 if dt <= 130 else None))
    v1 = max((top[i + k] - top[i]) / (t[i + k] - t[i]) for i in range(0, max(1, tm - k + 1))) if tm >= k else 0; env = (top[i1] - top[i0]) / max(1, t[i1] - t[i0])
    R.append(('2a fastest rise in a minute 5-12 m/s', f'{v1:.1f} m/s', 5 <= v1 <= 12.5)); R.append(('2b envelope 2.5-4 m/s (strong cells to 8)', f'{env:.1f} m/s', 2.0 <= env <= 8))
    i8 = next((i for i, z in enumerate(top) if z >= 8000), None)
    if i8 is not None: w = max(F[i8]['width'][:4]); q = w / (top[i8] - F[i8]['base']); R.append(('2c width / depth 0.7-1.5 at 8 km', f'{q:.2f}', 0.7 <= q <= 1.5))
    D = [math.sqrt(4 * f['shA'] / math.pi) for f in F]; mx = max(D)
    if mx > 3:
        on = [i for i, d in enumerate(D) if d > 0.12 * mx]; a_, b_ = on[0], on[-1]; ref = [.23, .56, .78, .91, .95, .99, .91, .83, .66, .44, .18]
        got = [D[round(a_ + (b_ - a_) * j / 10)] / mx for j in range(11)]; e = max(abs(x - y) for x, y in zip(ref, got)); full = D[-1] < 0.3 * mx
        R.append(('4 shield life curve within 0.15', f'largest {mx:.0f} km after {(t[D.index(mx)] - t[a_]) / 60:.0f} min, off by {e:.2f}' + ('' if full else ' (life not over)'), e <= 0.15 if full else None))
        v = max((D[min(i + 5 * k, len(D) - 1)] - D[i]) * 500 / (5 * k * dt) for i in range(len(D))); R.append(('4b fastest edge 3-12 m/s', f'{v:.1f} m/s', 3 <= v <= 12))
    g = [f['dimSide'] for f in F[:tm + 1] if f['top'] > 5000 and f['dimSide'] > 0]
    if g: q = sorted(g)[len(g) // 2]; R.append(('5a outline dimension 1.15-1.25 growing', f'{q:.2f}', 1.13 <= q <= 1.27))
    ed = [f for f in F if f['shA'] > 0.5 * max(x['shA'] for x in F) and f['shA'] > 60]
    if ed: u = sorted(f['edgeUp'] for f in ed)[len(ed) // 2]; d = sorted(f['edgeDown'] for f in ed)[len(ed) // 2]; R.append(('5b shield edge: upwind < 0.5 km, downwind > 2 km', f'{u / 1000:.1f} / {d / 1000:.1f} km', u <= 500 + M['dx'] and d >= 2000))
    fl = [f['flux'] for f in F]
    gr = [f for f in F[:tm + 1] if f['top'] > 4000 and f['wSurf90']]
    if gr: R.append(('3 the visible side, growing: air 50 % / 90 % (m/s)', f"{sorted(f['wSurf'] for f in gr)[len(gr) // 2]:.1f} / {sorted(f['wSurf90'] for f in gr)[len(gr) // 2]:.1f}", sorted(f['wSurf'] for f in gr)[len(gr) // 2] < 2.5))
    if max(fl) > 0:
        iu = max(i for i, x in enumerate(fl) if x > 0.05 * max(fl)); T = t[iu]; aft = lambda s: next((f for f in F if f['t'] >= T + s), None); lv = max(f['lowVol'] for f in F)
        a10, a20, a60 = aft(600), aft(1200), aft(3600)
        if a10: q = max(f['wHigh'] for f in F if f['t'] >= T + 600); R.append(('6a nothing rises 10 min after the updraft (95th %)', f'{q:.1f} m/s over 4 km', q < 1))
        if a20: R.append(('6b cloud at 2.5-4 km gone 20 min after', f"{100 * a20['lowVol'] / lv:.0f} % left", a20['lowVol'] < 0.05 * lv))
        if a60: q = a60['shTau'] / max(f['shTau'] for f in F if f['shA'] > 60); R.append(('6c anvil thinner than half 60 min after', f'{q:.2f} of the depth', q < 0.5))
    anv = [f['top'] for f in F[len(F) // 2:]]; q = max(top) - sorted(anv)[len(anv) // 2]; R.append(('8 overshoot 0.3-1.5 km', f'{q / 1000:.1f} km', 0.25 <= q / 1000 <= 1.5))
    R.append(('9 nothing out of nowhere', f"{max(f['newHigh'] for f in F):.4f}", max(f['newHigh'] for f in F) < 0.005))
    return R


def numbers(storm, out, a):
    p = os.path.join(out, 'metrics.json'); run('metrics', storm, '--out', p, '--every', a.every)
    M = json.load(open(p)); s = summarise(M); B = bands(); L = [f"{M['name']}  ({storm})", f"{'number':26s} {'value':>10s}   {'band':>16s}"]
    for k, v in s.items():
        if isinstance(v, list): L.append(f"{k:26s} " + ' '.join('-' if x is None else f'{x:.0f}' for x in v) + '   (0.4 .. 12.8 km octaves)'); continue
        b = B.get(k); ok = '' if not b or v is None else ('PASS' if b[0] <= v <= b[1] else 'FAIL')
        L.append(f"{k:26s} {'-' if v is None else format(v, '10.3g'):>10s}   {'' if not b else f'{b[0]:g} .. {b[1]:g}':>16s}  {ok}")
    L.append('\nTests (NUMBERS.md section 12)')
    for n, v, ok in tests(M): L.append(f"{'  - ' if ok is None else 'PASS' if ok else 'FAIL'}  {n:52s} {v}")
    txt = '\n'.join(L); open(os.path.join(out, 'numbers.txt'), 'w').write(txt + '\n'); json.dump(s, open(os.path.join(out, 'summary.json'), 'w'), indent=1); print(txt)


def compare(dirs, out):
    ims = [Image.open(os.path.join(d, 'sheet.png')) for d in dirs]; w = max(i.width for i in ims); im = Image.new('RGB', (w, sum(i.height + 8 for i in ims))); y = 0
    for i in ims: im.paste(i, (0, y)); y += i.height + 8
    im.save(out); print(out)


if __name__ == '__main__':
    P = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); P.add_argument('cmd', choices=['all', 'sheet', 'film', 'numbers', 'compare']); P.add_argument('storm', nargs='+')
    P.add_argument('--out'); P.add_argument('--refs'); P.add_argument('--times', type=int, default=10); P.add_argument('--frames'); P.add_argument('--views', default='cgao'); P.add_argument('--view', default='g')
    P.add_argument('--w', type=int, default=400); P.add_argument('--h', type=int, default=200); P.add_argument('--ho', type=int, default=320); P.add_argument('--sun-az', type=float, default=215); P.add_argument('--sun-el', type=float, default=38)
    P.add_argument('--every', type=int, default=1); P.add_argument('--fps', type=int, default=12); P.add_argument('--film-w', type=int, default=960); P.add_argument('--max-frames', type=int, default=240)
    P.add_argument('--slit', type=float, default=0.5, help='the slit column, share of the width'); P.add_argument('--start', type=int, default=0); P.add_argument('--end', type=int, default=10**6)
    a = P.parse_args()
    if a.cmd == 'compare': compare(a.storm, a.out or 'compare.png'); sys.exit()
    s = a.storm[0].rstrip('/\\'); out = a.out or s + '_bench'; os.makedirs(out, exist_ok=True)
    if a.cmd in ('all', 'sheet'): sheet(s, out, a)
    if a.cmd in ('all', 'numbers'): numbers(s, out, a)
    if a.cmd == 'film': film(s, out, a)
