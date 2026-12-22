#!/usr/bin/env python3
"""Checks web/page/warm.json against traced runs: what a run used and the list does not name, and what the browser built
that no run used. Chrome keeps 6 MB of compiled shaders for a page and drops the least recently used, so a pipeline that is
built and never drawn costs the visitor its build time twice: once now, and once for what it pushed out.

    python web/tools/warm_list.py <run dir> [<run dir> ...]
"""
import json, re, sys
from pathlib import Path

rounds = json.loads((Path(__file__).parent.parent / 'page/warm.json').read_text())


def rank(name):
    whole = re.sub(r'\[.*?\]', '', name)
    return next((i for i, r in enumerate(rounds) if name in r or whole in r), None)


used, ms = {}, {}
for run in sys.argv[1:]:
    for line in (Path(run) / 'browser.log').read_text('utf8', 'replace').splitlines():
        if m := re.search(r'^([\d.]+) .*first use: (\S+)', line):
            used.setdefault(m[2], []).append(float(m[1]))
        elif m := re.search(r'pipeline (\S+): (\d+) ms', line):
            ms[m[1]] = max(ms.get(m[1], 0), int(m[2]))

print('used (round, first at s in each run, longest build ms)')
for n, t in used.items():
    print(f'  {str(rank(n)):4} {" ".join(f"{x:6.0f}" for x in t):16} {ms.get(n, 0):7} {n}')
print('built, not used')
for n in sorted(set(ms) - set(used), key=lambda n: -ms[n]):
    print(f'  {str(rank(n)):4} {ms[n]:7} {n}')
