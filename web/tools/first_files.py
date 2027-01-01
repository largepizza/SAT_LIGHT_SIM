#!/usr/bin/env python3
"""Writes web/page/first.json: the files a first visit opens while the app starts, in that order. The page fetches them side
by side from the start (boot.js); without it each one waits for its own round trip when the app opens it.

    node web/tools/run.js -c "wait 1 maxs=0; quit" --first 0 --out <dir>      # nothing fetched ahead: the app's own order
    python web/tools/first_files.py <dir>
"""
import json, re, sys
from pathlib import Path

run = Path(sys.argv[1])
log = (run / 'browser.log').read_text('utf8', 'replace')
start = float(re.search(r'^([\d.]+) .*\[harness\] ok', log, re.M)[1])      # the first command: start-up is over
files = []
for line in (run / 'fetched.txt').read_text('utf8').splitlines()[1:]:
    m = re.match(r'[\d.]+ MB  ([\d.]+) s  /files/(.*)', line)
    if m and float(m[1]) <= start and not m[2].startswith('test_noise/'):
        files.append((float(m[1]), re.sub(r'\?.*', '', m[2])))
files = list(dict.fromkeys(f for _, f in sorted(files, key=lambda x: x[0])))
out = Path(__file__).parent.parent / 'page/first.json'
out.write_text('[\n' + ',\n'.join(' ' + json.dumps(f) for f in files) + '\n]\n', newline='\n')
print(len(files), 'files')
