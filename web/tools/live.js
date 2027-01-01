// Send a batch of harness commands to a web app started with `node web/tools/run.js --live --out <dir>`.
//   node web/tools/live.js <dir> "observer lat=46.5 lon=8; wait settle; capture a"     (or -f file)
// Prints one line per command; captures land in <dir>/captures. `quit` ends the run. Exits 1 when a command failed.
const fs = require('fs'), path = require('path'), http = require('http');
const [dir, a, b] = process.argv.slice(2);
const text = a === '-f' ? fs.readFileSync(b, 'utf8') : a.split(';').map(s => s.trim()).join('\n');
(async () => {
  // (a batch that quits gets no answer: its results are what the run wrote past this point)
  const log = () => { try { return fs.readFileSync(path.join(dir, 'results.jsonl'), 'utf8'); } catch (e) { return ''; } }, before = log().length;
  const { url } = JSON.parse(fs.readFileSync(path.join(dir, 'live.json'), 'utf8')), t = Date.now();
  // (not fetch: it gives up after five minutes, and a batch on the software adapter may take longer)
  const o = JSON.parse(await new Promise((ok, no) => {
    const q = http.request(url + '__send', { method: 'POST' }, r => { const b = []; r.on('data', d => b.push(d)); r.on('end', () => ok(Buffer.concat(b).toString())); });
    q.on('error', no); q.end(text);
  }));
  let bad = 0;
  if (o.error) {
    console.log(o.error);
    if (!/quit/.test(text) || !/\(0\)/.test(o.error)) process.exit(1);
    o.results = log().slice(before).split('\n').filter(l => l.trim()).map(l => JSON.parse(l));
  }
  for (const r of o.results || []) {
    if (!r.ok) bad++;
    const res = JSON.stringify(r.result || {});
    console.log(`${r.ok ? 'ok  ' : 'FAIL'} ${r.command || r.cmd || ''} ${r.error || ''} ${res.length < 240 ? res : `(${res.length} bytes of result)`}`);
  }
  if (process.env.LIVE_FULL) fs.writeFileSync(path.join(dir, 'last.json'), JSON.stringify(o, null, 1));
  console.log(`${((Date.now() - t) / 1000).toFixed(1)} s`);
  process.exit(bad ? 1 : 0);
})().catch(e => { console.log('no live app: ' + e.message); process.exit(2); });
