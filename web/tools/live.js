// Send a batch of harness commands to a web app started with `node web/tools/run.js --live --out <dir>`.
//   node web/tools/live.js <dir> "observer lat=46.5 lon=8; wait settle; capture a"     (or -f file)
// Prints one line per command; captures land in <dir>/captures. `quit` ends the run.
const fs = require('fs'), path = require('path');
const [dir, a, b] = process.argv.slice(2);
const text = a === '-f' ? fs.readFileSync(b, 'utf8') : a.split(';').map(s => s.trim()).join('\n');
(async () => {
  const { url } = JSON.parse(fs.readFileSync(path.join(dir, 'live.json'), 'utf8')), t = Date.now();
  const o = await (await fetch(url + '__send', { method: 'POST', body: text })).json();
  if (o.error) { console.log(o.error); process.exit(/quit/.test(text) ? 0 : 1); }
  let bad = 0;
  for (const r of o.results || []) {
    if (!r.ok) bad++;
    const res = JSON.stringify(r.result || {});
    console.log(`${r.ok ? 'ok  ' : 'FAIL'} ${r.command || r.cmd || ''} ${r.error || ''} ${res.length < 240 ? res : `(${res.length} bytes of result)`}`);
  }
  if (process.env.LIVE_FULL) fs.writeFileSync(path.join(dir, 'last.json'), JSON.stringify(o, null, 1));
  console.log(`${((Date.now() - t) / 1000).toFixed(1)} s`);
  process.exit(bad ? 1 : 0);
})().catch(e => { console.log('no live app: ' + e.message); process.exit(2); });
