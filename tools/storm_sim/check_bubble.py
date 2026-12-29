"""Dry thermal against theory: python check_bubble.py out/dry_bubble
A turbulent thermal widens in proportion to the height it gains (dr/dz 0.12-0.16 simulated, 0.17-0.25 laboratory)
and climbs like sqrt(t)."""
import json, sys
import numpy as np
d = sys.argv[1]; m = json.load(open(d + "/storm.json")); nx, ny, nz, dx = m["nx"], m["ny"], m["nz"], m["dx_m"]
rows = []
for f in range(m["nt"]):
    t = np.fromfile(f"{d}/th_{f:04d}.f16", "<f2").reshape(nz, ny, nx).astype("f4")
    w = np.fromfile(f"{d}/w_{f:04d}.f16", "<f2").reshape(nz, ny, nx).astype("f4")
    prof = t.max((1, 2)); on = np.where(prof > 0.15 * prof.max())[0]
    z = (np.arange(nz) + .5) * dx
    b = np.where(t > 0.1 * prof.max(), t, 0); hz = b.sum((1, 2)); zc = (hz * z).sum() / hz.sum()
    # radius of the widest level: area where the bubble is over a tenth of its peak
    r = np.sqrt((b > 0).sum((1, 2)).max() * dx * dx / np.pi)
    rows.append((f * m["dt_s"], (on[-1] + 1) * dx, zc, r, prof.max(), w.max(), b.sum() * dx ** 3))
    print("t %5.0f s  top %5.0f  centre %5.0f  radius %5.0f  dth max %.2f  w max %.1f  heat %.3e" % rows[-1])
a = np.array(rows); k = slice(3, None)
print("widening dr/dz(top): %.3f" % np.polyfit(a[k, 1], a[k, 3], 1)[0])
print("rise exponent (1/2 expected late): %.2f" % np.polyfit(np.log(a[-5:, 0]), np.log(a[-5:, 2]), 1)[0])
