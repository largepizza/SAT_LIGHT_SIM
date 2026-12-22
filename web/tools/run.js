// Run a harness script in the web app in headless Chrome and collect what it wrote.
//   node web/tools/run.js <script.satcmd | -c "cmd; cmd"> [--out dir] [--size WxH] [--timeout s] [--gpu] [--shot s,s] [--build dir]
// The commands are the desktop harness's (docs/HARNESS.md); results.jsonl and captures/ land in the out folder.
// Chrome's software adapter is the default: slow, but it leaves the graphics card alone. --gpu uses the real one.
// --shot takes page screenshots at those seconds, for when the app does not get far enough to capture itself.
const fs = require('fs'), path = require('path'), http = require('http');
const { launch } = require('./chrome.js'), { serve } = require('./serve.js');
const opt = { out: '', size: '1280x720', timeout: 100, build: path.join(__dirname, '..', 'build'), shot: '' };
let cmds = '';
for (let i = 2; i < process.argv.length; i++) {
  const a = process.argv[i];
  if (a === '-c') cmds = process.argv[++i].split(';').map(s => s.trim()).join('\n');
  else if (a === '--gpu') opt.gpu = true;
  else if (a.startsWith('--')) opt[a.slice(2)] = process.argv[++i];
  else cmds = fs.readFileSync(a, 'utf8');
}
opt.out = path.resolve(opt.out || path.join(process.env.WEB_TMP || '.', 'web_run'));
fs.mkdirSync(opt.out, { recursive: true });
const logf = fs.createWriteStream(path.join(opt.out, 'browser.log'));
const t0 = Date.now(), since = () => ((Date.now() - t0) / 1000).toFixed(1);
let chrome, srv, files = 0, over = false;
const finish = code => {
  if (over) return; over = true;
  chrome && chrome.kill(); srv && srv.server.close(); logf.end();
  console.log(`exit ${code} after ${since()} s, ${files} files -> ${opt.out}`);
  setTimeout(() => process.exit(code), 200);
};
// one DevTools command over a WebSocket (screenshots)
async function cdp(port, method, params) {
  const tabs = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
  const ws = new WebSocket(tabs.find(t => t.type === 'page').webSocketDebuggerUrl);
  await new Promise(r => ws.onopen = r);
  const res = await new Promise((r, x) => { ws.onmessage = m => r(JSON.parse(m.data)); setTimeout(() => x(new Error('no answer')), 15000); ws.send(JSON.stringify({ id: 1, method, params })); });
  ws.close();
  return res.result;
}
(async () => {
  srv = await serve(path.resolve(opt.build), 0, {
    log: s => logf.write(s.split('\n').map(l => `${since()} ${l}`).join('\n') + '\n'),
    file: (p, b) => { const f = path.join(opt.out, path.normalize(p).replace(/^(\.\.[\\/])+/, '')); fs.mkdirSync(path.dirname(f), { recursive: true }); fs.writeFileSync(f, b); files++; },
    exit: finish,
  });
  const q = new URLSearchParams({ test: 1, size: opt.size });
  if (cmds) q.set('cmds', cmds);
  if (opt.args) q.set('args', opt.args);
  if (opt.trace) q.set('trace', opt.trace);
  const port = 20000 + Math.floor(Math.random() * 20000);
  chrome = launch(srv.url + '?' + q, { software: !opt.gpu, size: opt.size.replace('x', ','), port });
  for (const s of opt.shot.split(',').filter(Boolean).map(Number))
    setTimeout(async () => {
      try { const r = await cdp(port, 'Page.captureScreenshot', { format: 'png' }); fs.writeFileSync(path.join(opt.out, `page_${s}s.png`), Buffer.from(r.data, 'base64')); console.log(`screenshot at ${s} s`); }
      catch (e) { console.log(`screenshot at ${s} s failed: ${e.message}`); }
    }, s * 1000);
  setTimeout(() => { console.log('timed out'); finish(124); }, opt.timeout * 1000);
})().catch(e => { console.error(e); finish(2); });
