"""Compare web captures with desktop captures of the same views.
  python web/tools/compare.py <web captures dir> <desktop captures dir> web_name=desktop_name ... [-o sheet.png]
Prints mean colour and mean / 95th percentile difference per pair (8-bit levels, at the web capture's size, both
blurred to ~1/100 of the height so that noise and sub-pixel shifts do not count); the sheet has web left, desktop right."""
import sys
import numpy as np
from PIL import Image, ImageFilter

args = sys.argv[1:]
out = args.pop(args.index('-o') + 1) if '-o' in args else ''
if out: args.remove('-o')
web, desk, pairs = args[0], args[1], [a.split('=') for a in args[2:]]
rows = []
for w, d in pairs:
    a = Image.open(f'{web}/{w}.png').convert('RGB')
    b = Image.open(f'{desk}/{d}.png').convert('RGB').resize(a.size, Image.LANCZOS)
    r = a.height / 100
    x, y = (np.asarray(i.filter(ImageFilter.GaussianBlur(r)), float) for i in (a, b))
    e = np.abs(x - y).max(axis=2)
    f = lambda v: '(' + ' '.join(f'{c:5.1f}' for c in v.reshape(-1, 3).mean(0)) + ')'
    print(f'{w:14s} web {f(x)}  desktop {f(y)}  diff mean {e.mean():5.1f}  p95 {np.percentile(e, 95):5.1f}')
    rows.append((a, b))
if out:
    W, H = 800, 800 * rows[0][0].height // rows[0][0].width
    s = Image.new('RGB', (2 * W + 6, (H + 6) * len(rows)))
    for i, r in enumerate(rows):
        for k in (0, 1): s.paste(r[k].resize((W, H), Image.LANCZOS), (k * (W + 6), i * (H + 6)))
    s.save(out)
