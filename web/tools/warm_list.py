#!/usr/bin/env python3
"""Checks web/page/warm.json against traced runs: what a run used and the list does not name, and what the browser built that
no run used (a pipeline that is built and never drawn costs every visitor its build time).

    python web/tools/warm_list.py <run dir> [<run dir> ...] [--write]

--write puts the times of the runs into the list, and the state of the render pipelines that the app made (web/README.md,
"Pipelines"): after a change to a pipeline's blending, formats or vertices, else the browser compiles it twice.
"""
import json, re, sys
from pathlib import Path

LIST = Path(__file__).parent.parent / 'page/warm.json'
rounds = [[l.split(' ') for l in r] for r in json.loads(LIST.read_text())]
whole = lambda n: re.sub(r'\[.*?\]', '', n)


def rank(name):
    return next((i for i, r in enumerate(rounds) for l in r if l[0] in (name, whole(name))), None)


used, ms, state = {}, {}, {}
runs = [a for a in sys.argv[1:] if not a.startswith('--')]
for run in runs:
    for line in (Path(run) / 'browser.log').read_text('utf8', 'replace').splitlines():
        if m := re.search(r'^([\d.]+) .*first use: (\S+) ?([-\d,]*)', line):
            used.setdefault(m[2], []).append(float(m[1]))
            if m[3] and m[3] not in state.setdefault(m[2], []):
                state[m[2]].append(m[3])
        elif m := re.search(r'pipeline (\S+): (\d+) ms', line):
            ms[m[1]] = max(ms.get(m[1], 0), int(m[2]))

print('used (round, first at s in each run, longest build ms)')
for n, t in used.items():
    print(f'  {str(rank(n)):4} {" ".join(f"{x:6.0f}" for x in t):16} {ms.get(n, 0):7} {n}')
print('built, not used')
for n in sorted(set(ms) - set(used), key=lambda n: -ms[n]):
    print(f'  {str(rank(n)):4} {ms[n]:7} {n}')

if '--write' in sys.argv:
    new, done = [], set()
    for r in rounds:
        new.append([])
        for l in r:
            same = [ms[n] for n in ms if l[0] in (n, whole(n))]
            t = str(max(same)) if same else l[1]
            for s in state.get(l[0]) or l[2:3] or ['']:
                if (l[0], s) not in done:
                    done.add((l[0], s))
                    new[-1].append(' '.join([l[0], t] + [s] * bool(s)))
    LIST.write_text('[\n' + ',\n'.join('  [' + ',\n   '.join(json.dumps(l) for l in r) + ']' for r in new) + '\n]\n', newline='\n')
