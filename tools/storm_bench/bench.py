#!/usr/bin/env python
"""storm_bench front end: sheet, film and numbers of one storm (exchange format: README.md).

  bench.py all  <storm> [--out DIR] [--refs REFS_DIR]     sheet + strip + numbers (about a minute)
  bench.py sheet <storm> ...                              the contact sheet alone
  bench.py film <storm> [--view g|a|o] [--fps 12]         film of every frame (ffmpeg)
  bench.py compare DIR DIR ...  --out x.png               several storms' sheets, one view a row
"""
import argparse, json, os, subprocess, sys, glob
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
EXE = os.environ.get('STORM_BENCH_EXE') or os.path.join(HERE, 'build', 'Release', 'storm_bench.exe')
if not os.path.exists(EXE): EXE = os.path.join(HERE, 'build', 'storm_bench')
VIEWS = {'g': 'from the ground', 'a': 'from 10 km', 'o': 'from orbit'}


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
    key = {'g': 'ground', 'a': 'air', 'o': 'orbit'}[view]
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
    fr = list(range(0, m['nt'], step)); tmp = os.path.join(out, 'film'); os.makedirs(tmp, exist_ok=True)
    run('render', storm, '--out', tmp, '--frames', ','.join(map(str, fr)), '--w', a.film_w, '--h', a.film_w * 10 // 16 // 2 * 2, '--views', v, '--sun-az', a.sun_az, '--sun-el', a.sun_el)
    t = frames(tmp); f = font(18)
    for i, k in enumerate(t):
        im = Image.open(os.path.join(tmp, f'{v}_{k:04d}.ppm')); ImageDraw.Draw(im).text((10, 8), f"{t[k] / 60:.0f} min", font=f, fill=(255, 255, 255)); im.save(os.path.join(tmp, f's_{i:04d}.png'))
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
    import math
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


def numbers(storm, out, a):
    p = os.path.join(out, 'metrics.json'); run('metrics', storm, '--out', p, '--every', a.every)
    M = json.load(open(p)); s = summarise(M); B = bands(); L = [f"{M['name']}  ({storm})", f"{'number':26s} {'value':>10s}   {'band':>16s}"]
    for k, v in s.items():
        if isinstance(v, list): L.append(f"{k:26s} " + ' '.join('-' if x is None else f'{x:.0f}' for x in v) + '   (0.4 .. 12.8 km octaves)'); continue
        b = B.get(k); ok = '' if not b or v is None else ('PASS' if b[0] <= v <= b[1] else 'FAIL')
        L.append(f"{k:26s} {'-' if v is None else format(v, '10.3g'):>10s}   {'' if not b else f'{b[0]:g} .. {b[1]:g}':>16s}  {ok}")
    txt = '\n'.join(L); open(os.path.join(out, 'numbers.txt'), 'w').write(txt + '\n'); json.dump(s, open(os.path.join(out, 'summary.json'), 'w'), indent=1); print(txt)


def compare(dirs, out):
    ims = [Image.open(os.path.join(d, 'sheet.png')) for d in dirs]; w = max(i.width for i in ims); im = Image.new('RGB', (w, sum(i.height + 8 for i in ims))); y = 0
    for i in ims: im.paste(i, (0, y)); y += i.height + 8
    im.save(out); print(out)


if __name__ == '__main__':
    P = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); P.add_argument('cmd', choices=['all', 'sheet', 'film', 'numbers', 'compare']); P.add_argument('storm', nargs='+')
    P.add_argument('--out'); P.add_argument('--refs'); P.add_argument('--times', type=int, default=10); P.add_argument('--frames'); P.add_argument('--views', default='gao'); P.add_argument('--view', default='g')
    P.add_argument('--w', type=int, default=400); P.add_argument('--h', type=int, default=200); P.add_argument('--ho', type=int, default=320); P.add_argument('--sun-az', type=float, default=215); P.add_argument('--sun-el', type=float, default=38)
    P.add_argument('--every', type=int, default=1); P.add_argument('--fps', type=int, default=12); P.add_argument('--film-w', type=int, default=960); P.add_argument('--max-frames', type=int, default=240)
    a = P.parse_args()
    if a.cmd == 'compare': compare(a.storm, a.out or 'compare.png'); sys.exit()
    s = a.storm[0].rstrip('/\\'); out = a.out or s + '_bench'; os.makedirs(out, exist_ok=True)
    if a.cmd in ('all', 'sheet'): sheet(s, out, a)
    if a.cmd in ('all', 'numbers'): numbers(s, out, a)
    if a.cmd == 'film': film(s, out, a)
