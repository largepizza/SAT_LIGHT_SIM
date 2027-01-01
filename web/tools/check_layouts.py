"""Compare the memory layout of every buffer in the converted shaders with the desktop build's SPIR-V.
  python web/tools/check_layouts.py <web shader dir> <desktop shader dir> [names ...]
A member at another offset, or an array with another stride, reads the wrong data without any error in the browser."""
import json, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

SC = shutil.which('spirv-cross') or os.path.join(os.environ.get('VULKAN_SDK', ''), 'Bin', 'spirv-cross')
base = lambda n: re.sub(r'_\d+$', '', n)
up = lambda v, a: (v + a - 1) // a * a


def split(s):
    out, d, cur = [], 0, ''
    for c in s:
        d += c in '<(' ; d -= c in '>)'
        if c == ',' and d == 0: out.append(cur); cur = ''
        else: cur += c
    return [x.strip() for x in out + [cur] if x.strip()]


class Wgsl:
    def __init__(self, text):
        self.st = {}
        for m in re.finditer(r'^struct (\w+)\s*\{(.*?)^\}', text, re.S | re.M):
            self.st[m[1]] = [(base(a[2]), a[3].strip(), int(a[1] or 0)) for a in
                             (re.match(r'(?:@align\((\d+)\)\s*)?(?:@\w+\([^)]*\)\s*)*(\w+)\s*:\s*(.*)$', x, re.S) for x in split(m[2])) if a]
        self.vars = [(int(g or h), int(b or c), n, t) for b, g, h, c, n, t in
                     re.findall(r'(?:@binding\((\d+)\) @group\((\d+)\)|@group\((\d+)\) @binding\((\d+)\)) var<(?:uniform|storage[^>]*)> (\w+)\s*:\s*(.*?);', text)]

    def size(self, t):      # (align, size)
        t = t.strip()
        if t in ('f32', 'i32', 'u32') or t.startswith('atomic<'): return 4, 4
        m = re.match(r'vec(\d)<', t)
        if m: return {'2': (8, 8), '3': (16, 12), '4': (16, 16)}[m[1]]
        m = re.match(r'mat(\d)x(\d)<', t)
        if m: a = 8 if m[2] == '2' else 16; return a, a * int(m[1])
        if t.startswith('array<'):
            p = split(t[6:-1]); a, s = self.size(p[0]); n = int(re.sub(r'\D', '', p[1].replace('i32', '').replace('u32', '')) or 0) if len(p) > 1 else 0
            return a, up(s, a) * n
        o = al = 0
        for _, mt, ma in self.st[t]:
            a, s = self.size(mt); a = max(a, ma); al = max(al, a); o = up(o, a) + s
        return al, up(o, al)

    def leaves(self, t, off, path, out):
        t = t.strip()
        if t in self.st:
            if t.startswith('_MatrixStorage'): out[path] = (off, 'mat', ()); return
            o = 0
            for n, mt, ma in self.st[t]:
                a, s = self.size(mt); o = up(o, max(a, ma)); self.leaves(mt, off + o, path if t.startswith('_Array_') else path + '.' + n, out); o += s
        elif t.startswith('array<'):
            el = split(t[6:-1])[0]; a, s = self.size(el); k = {}
            self.leaves(el, off, path, k)
            for p, (o, ty, st) in k.items(): out[p] = (o, ty, (up(s, a),) + st)
        else: out[path] = (off, re.sub(r'atomic<(\w+)>', r'\1', t), ())


GL = {'float': 'f32', 'int': 'i32', 'uint': 'u32', 'vec': 'f32', 'ivec': 'i32', 'uvec': 'u32'}


def spirv(js):
    ty, out = js.get('types', {}), {}
    def go(t, off, path, st, dst):
        if t in ty:
            for m in ty[t]['members']:
                ar = m.get('array', [])
                s = st + ((m['array_stride'],) if ar and 'array_stride' in m else ())
                go(m['type'], off + m.get('offset', 0), path + '.' + m['name'], s, dst)
        elif t.startswith('mat'): dst[path] = (off, 'mat', st)
        else:
            m = re.match(r'([iu]?vec)(\d)$', t)
            dst[path] = (off, f'vec{m[2]}<{GL[m[1]]}>' if m else GL.get(t, t), st)
    for kind in ('ubos', 'ssbos', 'push_constants'):
        for b in js.get(kind, []):
            d = {}; go(b['type'], 0, '', (), d)
            out[(3, 0) if kind == 'push_constants' else (b.get('set', 0), b['binding'])] = (b['name'], d)
    return out


def check(name):
    w = os.path.join(sys.argv[1], name); d = os.path.join(sys.argv[2], name)
    if not os.path.exists(d): return name, None, 0
    r = subprocess.run([SC, d, '--reflect'], capture_output=True, text=True)
    if r.returncode: return name, ['spirv-cross: ' + r.stderr[:100]], 0
    sp, g = spirv(json.loads(r.stdout)), Wgsl(open(w, encoding='utf-8').read())
    bad, n = [], 0
    for gr, bi, var, t in g.vars:
        ref = sp.get((gr, bi))
        if not ref: 
            if gr != 3: bad.append(f'{gr}.{bi} {var}: not in the desktop shader')
            continue
        lv = {}
        m = re.fullmatch(r'array<(SLANG_ParameterGroup\w+)>', t)
        g.leaves(m[1] if m else t, 0, '', lv)
        want = ref[1]
        if m is None and len(want) >= 1 and not any(p in want for p in lv):      # Slang drops a block whose only member is an array
            first = os.path.commonprefix([p for p in want]).split('.')[1] if want else ''
            lv = {('.' + first + p): v for p, v in lv.items()}
        if want and all(re.search(r'\._m\d+$', p) for p in want):
            by = {v[0]: v for v in lv.values()}       # a stripped shader, without the members it does not use: by offset
            lv, want = {k: by.get(v[0], (-1, 'nothing', ())) for k, v in want.items()}, want
        for p, (o, ty, st) in lv.items():
            v = re.match(r'(vec([24]))<(\w+)>$', want[p][1]) if p in want else None
            if v and (ty, tuple(st[-1:])) == (v[3], (4,)): ty, st = want[p][1], st[:-1]      # a vector of atomics is an array of them
            if p not in want and p + '_' in want: p += '_'      # (spirv-cross renames GLSL's keywords)
            if p not in want:
                if not p.startswith('.web') and '_pad' not in p: bad.append(f'{gr}.{bi} {ref[0]}{p}: no such member on the desktop')
                continue
            n += 1
            wo, wt, ws = want[p]
            if (o, ty, tuple(st)) != (wo, wt, tuple(ws)): bad.append(f'{gr}.{bi} {ref[0]}{p}: web offset {o} {ty} strides {st}, desktop {wo} {wt} {ws}')
    return name, bad, n


if __name__ == '__main__':
    names = [n + '.spv' for n in sys.argv[3:]] or sorted(f for f in os.listdir(sys.argv[1]) if f.endswith('.spv'))
    with ThreadPoolExecutor(8) as ex: res = list(ex.map(check, names))
    miss = [n for n, b, _ in res if b is None]
    for n, b, _ in res:
        if b:
            print(n); [print('   ', x) for x in b[:8]]; len(b) > 8 and print(f'    ... {len(b)} in all')
    print(f'{len(res) - len(miss)} shaders, {sum(k for _, b, k in res)} members compared, {sum(bool(b) for _, b, _ in res)} shaders with differences; no desktop file for {len(miss)}: {" ".join(miss)}')
