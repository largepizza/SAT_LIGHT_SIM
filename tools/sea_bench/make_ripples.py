"""The short waves of shaders/include/sea_ripples.glsl: writes its table (run again only to change the waves).

    python tools/sea_bench/make_ripples.py [--write]

48 sines, 5 cm .. 1.2 m, one in each of 48 equal steps of the wavelength's logarithm, spread about the wind. Each has a whole
number of waves in a cell of the wave field's first octave and a whole number of turns in kRipClock seconds, so neither shows a seam.
"""
import math, os, random, re, sys
N, CLOCK, CELL = 48, 4096.0, 17.857143           # waves; s; 1 / kSeaFreq (m, the cell's north side; its east side is / 0.75)
WIND, SPREAD = 0.6, 0.9                          # rad, its sd
F = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../shaders/include/sea_ripples.glsl')

def table():
    r = random.Random(5); out = []
    for i in range(N):
        lam = 0.05 * (1.2 / 0.05) ** ((i + r.random()) / N)
        k, a = 2 * math.pi / lam, r.gauss(WIND, SPREAD)
        nx, ny = round(k * math.cos(a) / (2 * math.pi) * CELL / 0.75), round(k * math.sin(a) / (2 * math.pi) * CELL)
        k = 2 * math.pi * math.hypot(nx * 0.75, ny) / CELL
        w = math.sqrt(9.81 * k + 7.4e-5 * k ** 3)    # gravity and surface tension
        out.append((nx, ny, r.random(), round(w * CLOCK / (2 * math.pi))))
    return ',\n'.join('    vec4(%.1f, %.1f, %.4f, %.1f)' % v for v in out)

if __name__ == '__main__':
    s = open(F, encoding='utf8').read(); t = table()
    old = re.search(r'(kRip\[kRipN\] = vec4\[kRipN\]\(\n)(.*?)(\);)', s, re.S)
    print('the same table' if old.group(2).strip() == t.strip() else 'another table than the file has')
    if '--write' in sys.argv:
        open(F, 'w', encoding='utf8', newline='').write(s[:old.start(2)] + t + s[old.end(2):])
