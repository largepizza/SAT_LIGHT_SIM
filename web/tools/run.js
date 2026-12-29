// Run a harness script in the web app in headless Chrome and collect what it wrote.
//   node web/tools/run.js <script.satcmd | -c "cmd; cmd"> [--out dir] [--size WxH] [--timeout s] [--gpu] [--shot s,s] [--build dir]
// The commands are the desktop harness's (docs/HARNESS.md); results.jsonl and captures/ land in the out folder.
// Like run.py it names each command that failed and exits 1, also when the app left no summary; --may-fail: failed commands are
// still named but do not count (for a script that means to fail). A --live run's batches are judged by live.js.
// Chrome's software adapter is the default: slow, but it leaves the graphics card alone. --gpu uses the real one.
// (--gpu keeps its browser profile, and so the compiled shaders, from run to run; --cold starts with none.)
// --live keeps the app open for batches from `node web/tools/live.js` (its address goes to <out>/live.json). While a file <out>/offline
// is there, every file the page asks for fails as without a network (batches and logs still pass).
// --timers (with --gpu) turns on the browser's developer features: GPU times per pass for `perf`, which no visitor's browser has.
// --free runs the app as a visitor sees it (no harness), for `node web/tools/input.js`.
// --phone [WxH@density] plays a phone (CSS pixels at 0 degrees; default 360x780@2.75): touch, its name, its sensors
//   (tools/phone.js; fingers, turning and tilting: tools/input.js). The app draws W x H x density pixels: on the software
//   adapter 360x780@1 is far quicker and enough for controls. For runs that need no harness add --free.
// --mem <MB> ends the run when the browser's graphics process holds more (default 9000).
// --q "phone=1&nobc=1" adds to the page's address. --memlog writes mem.json: twice a second what the browser's page and graphics
// processes hold and the page's own account (vkwMemJson, web/vkwgpu/resources.cpp), and prints the peak and the end of it.
// --cpu <N> slows the page's own thread N times (DevTools; the workers and the graphics card keep their speed): a phone's core.
// --shot takes page screenshots at those seconds, for when the app does not get far enough to capture itself.
// --sound: a harness page plays sound (else its engine has no device; the browser itself is always muted). --probe: what reaches the
// speakers is recorded (<out>/sound, tools/sound_gaps.py), and --q block=phone holds the page's thread as a phone's frames do (sound_probe.js).
const fs = require('fs'), path = require('path'), http = require('http');
const { launch, gpuMemory } = require('./chrome.js'), { memoryLog } = require('./memory.js'), { serve } = require('./serve.js'), phone = require('./phone.js');
const opt = { out: '', size: '1280x720', timeout: 100, mem: 9000, build: path.join(__dirname, '..', 'build'), shot: '' };
let cmds = '';
for (let i = 2; i < process.argv.length; i++) {
  const a = process.argv[i];
  if (a === '-c') cmds = process.argv[++i].split(';').map(s => s.trim()).join('\n');
  else if (a === '--gpu') opt.gpu = true;
  else if (a === '--cold') opt.cold = true;
  else if (a === '--live') opt.live = true;
  else if (a === '--free') opt.free = true;
  else if (a === '--may-fail') opt.mayFail = true;
  else if (a === '--sound') opt.sound = true;
  else if (a === '--timers') opt.timers = true;
  else if (a === '--phone') opt.phone = phone.parse(/^\d+x\d+/.test(process.argv[i + 1] || '') ? process.argv[++i] : '');
  else if (a === '--probe') opt.probe = true;
  else if (a === '--memlog') opt.memlog = true;
  else if (a === '--memdetail') opt.memlog = true, opt.memdetail = +process.argv[++i];
  else if (a.startsWith('--')) opt[a.slice(2)] = process.argv[++i];
  else cmds = fs.readFileSync(a, 'utf8');
}
if (opt.phone) opt.size = `${Math.round(opt.phone.w * opt.phone.density)}x${Math.round(opt.phone.h * opt.phone.density)}`;
opt.out = path.resolve(opt.out || path.join(process.env.WEB_TMP || '.', 'web_run'));
fs.mkdirSync(opt.out, { recursive: true });
for (const f of ['results.jsonl', 'summary.json']) fs.rmSync(path.join(opt.out, f), { force: true }); // (an earlier run's)
const logf = fs.createWriteStream(path.join(opt.out, 'browser.log'));
const t0 = Date.now(), since = () => ((Date.now() - t0) / 1000).toFixed(1);
let chrome, srv, mem, files = 0, over = false, nBatch = 0;
const sent = [];                                       // what the page fetched: fetched.txt, biggest first
const queue = [], waiting = new Map(), idle = [];      // live: batches to run, clients to answer, the page's open request
const give = () => { while (queue.length && idle.length) idle.shift().end(JSON.stringify(queue.shift())); };
// The script's own verdict, as tools/harness/run.py gives it: the page's exit code is 0 however many commands failed.
const verdict = code => {
  const read = f => { try { return fs.readFileSync(path.join(opt.out, f), 'utf8'); } catch (e) { return ''; } };
  const bad = read('results.jsonl').split('\n').filter(l => l.trim()).map(l => JSON.parse(l)).filter(r => !r.ok);
  for (const r of bad) console.log(`  ERR  ${r.src}: ${r.cmd}\n       -> ${r.error}`);
  const status = JSON.parse(read('summary.json') || '{}').status || 'no summary';
  console.log(`status: ${status}, ${bad.length} failed command${bad.length === 1 ? '' : 's'}${bad.length && opt.mayFail ? ' (allowed: --may-fail)' : ''}`);
  if (code) return code;
  return status === 'ok' && !bad.length || opt.mayFail && status === 'errors' ? 0 : 1;
};
const finish = async code => {
  if (over) return; over = true;
  mem && mem.stop();
  for (const r of waiting.values()) r.end(JSON.stringify({ error: `the app ended (${code})` }));
  if (chrome) await chrome.close();
  srv && srv.server.close(); logf.end();
  const mb = n => (n / 1e6).toFixed(2);
  fs.writeFileSync(path.join(opt.out, 'fetched.txt'), [`${mb(sent.reduce((s, x) => s + x[0], 0))} MB in ${sent.length} files`,
    ...sent.sort((a, b) => b[0] - a[0]).map(([n, t, u]) => `${mb(n)} MB  ${t} s  ${u}`)].join('\n') + '\n');
  code = Number.isFinite(+code) ? +code : 1;
  if (cmds && !opt.live) try { code = verdict(code); } catch (e) { console.log('results not readable: ' + e.message); code = code || 1; }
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
// The slowdown lasts as long as the DevTools connection that asked for it: kept open.
async function slowCpu(port, rate) {
  for (let i = 0; i < 100; i++) {
    const tabs = await fetch(`http://127.0.0.1:${port}/json`).then(r => r.json()).catch(() => []), t = tabs.find(t => t.type === 'page' && t.url.startsWith('http'));
    if (!t) { await new Promise(r => setTimeout(r, 100)); continue; }
    const ws = new WebSocket(t.webSocketDebuggerUrl);
    await new Promise((r, x) => { ws.onopen = r; ws.onerror = x; });
    ws.onmessage = m => { const d = JSON.parse(m.data); console.log(d.error ? 'CPU slowdown refused: ' + d.error.message : `page thread ${rate}x slower`); };
    ws.send(JSON.stringify({ id: 1, method: 'Emulation.setCPUThrottlingRate', params: { rate } }));
    return;
  }
  throw new Error('no page');
}
(async () => {
  const keep = opt.gpu && !opt.cold;
  srv = await serve(path.resolve(opt.build), keep ? 8791 : 0, {
    log: s => logf.write(s.split('\n').map(l => `${since()} ${l}`).join('\n') + '\n'),
    file: (p, b) => { const f = path.join(opt.out, path.normalize(p).replace(/^(\.\.[\\/])+/, '')); fs.mkdirSync(path.dirname(f), { recursive: true }); fs.writeFileSync(f, b); files++; },
    exit: finish,
    cut: opt.live && (() => fs.existsSync(path.join(opt.out, 'offline'))),
    inject: (opt.probe || opt.inject) && fs.readFileSync(opt.inject || path.join(__dirname, 'sound_probe.js'), 'utf8'),
    sent: (url, n) => sent.push([n, since(), url]),
    send: (text, r) => { const id = String(++nBatch).padStart(4, '0'); waiting.set(id, r); queue.push({ id, text }); give(); },
    next: r => { idle.push(r); give(); setTimeout(() => { const i = idle.indexOf(r); if (i >= 0) { idle.splice(i, 1); r.statusCode = 204; r.end(); } }, 20000); },
    answer: (id, body) => { const r = waiting.get(id); waiting.delete(id); r && r.end(body); },
  });
  const q = new URLSearchParams({ test: 1, size: opt.phone ? `${opt.phone.w}x${opt.phone.h}` : opt.size }); // (a window's size is in CSS pixels)
  if (opt.live) q.set('live', 1);
  if (opt.free) q.set('keep', 1);       // settings stay in the browser, as for a visitor
  if (cmds) q.set('cmds', cmds);
  if (opt.args || opt.sound) q.set('args', [opt.args, opt.sound && '--sound'].filter(Boolean).join(','));
  if (opt.env) q.set('env', opt.env);
  if (opt.prewarm) q.set('prewarm', opt.prewarm);
  if (opt.trace) q.set('trace', opt.trace);
  if (opt.textures) q.set('textures', opt.textures);
  if (opt.first) q.set('first', opt.first);
  for (const [k, v] of new URLSearchParams(opt.q || '')) q.set(k, v);
  const port = 20000 + Math.floor(Math.random() * 20000);
  const live = more => { if (opt.live || opt.free) fs.writeFileSync(path.join(opt.out, 'live.json'), JSON.stringify({ url: srv.url, pid: process.pid, port, ...more })); };
  if (!opt.phone) live();
  chrome = launch(opt.phone ? 'about:blank' : srv.url + '?' + q, { software: !opt.gpu, size: opt.size.replace('x', ','), port, keep: keep ? 'satweb_gpu' : '',
    args: [...opt.timers ? ['--enable-unsafe-webgpu', '--enable-webgpu-developer-features'] : [], '--mute-audio'] });
  if (opt.phone) live({ phone: (await phone.start(port, opt.phone, srv.url + '?' + q)).control });
  for (const s of opt.shot.split(',').filter(Boolean).map(Number))
    setTimeout(async () => {
      try { const r = await cdp(port, 'Page.captureScreenshot', { format: 'png' }); fs.writeFileSync(path.join(opt.out, `page_${s}s.png`), Buffer.from(r.data, 'base64')); console.log(`screenshot at ${s} s`); }
      catch (e) { console.log(`screenshot at ${s} s failed: ${e.message}`); }
    }, s * 1000);
  if (opt.cpu) slowCpu(port, +opt.cpu).catch(e => console.log('no CPU slowdown: ' + e.message));
  if (opt.memlog) mem = memoryLog(port, path.join(opt.out, 'mem.json'), since, opt.memdetail);
  setTimeout(() => { console.log('timed out'); finish(124); }, opt.timeout * 1000);
  setInterval(async () => {
    try {
      const mb = await gpuMemory(port);
      if (mb > opt.mem) { logf.write(`${since()} E [run] the graphics process holds ${Math.round(mb)} MB: stopped\n`); console.log(`stopped: ${Math.round(mb)} MB`); finish(125); }
    } catch (e) {}
  }, 8000);
})().catch(e => { console.error(e); finish(2); });
