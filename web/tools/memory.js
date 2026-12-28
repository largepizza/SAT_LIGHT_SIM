// What the web app costs in memory, sampled twice a second (run.js --memlog): the page's process and the graphics process as
// Windows counts them (private working set: what is really in memory), with the page's own account beside it: the program's
// memory, the files held in JavaScript, and every texture and buffer by name. On the software adapter the graphics process
// holds the textures too, and what its shader compiler takes besides.
const fs = require('fs'), { spawn } = require('child_process');
const PAGE = `(() => { const M = window.Module || {}; let o = {};
  if (M.satProgram) { o = JSON.parse(M.webFiles.text(M._vkwMemJson(200))); }
  if (M._vkwHeapWho && !((window.heapWho = (window.heapWho || 0) + 1) % 8)) o.who = JSON.parse(M.webFiles.text(M._vkwHeapWho()));   // (a measuring build: tools/heap_who.cpp)
  const f = M.webFiles || {};
  o.files = Math.round((f.held ? f.held() : 0) / 1048576); o.js = Math.round((performance.memory?.usedJSHeapSize || 0) / 1048576);
  o.held = [...(f.here || [])].filter(n => n.contents?.length > 2e6).map(n => n.name + ' ' + (n.contents.length / 1048576).toFixed(0) + (n.webOpen ? ' open' : '')).join(', ');
  o.step = window.Diag?.now() || ''; o.trail = window.Diag?.trail(); o.workers = f.workers?.() || null; return JSON.stringify(o); })()`;
// Chrome's own account of its processes (the tracing of chrome://tracing's "memory-infra"), by allocator: [MB, process, name].
async function detail(ws) {
  const b = new WebSocket(ws), wait = new Map(), events = [];
  let id = 0, done;
  const all = new Promise(r => done = r);
  await new Promise(r => b.onopen = r);
  b.onmessage = m => { const o = JSON.parse(m.data); if (o.id) wait.get(o.id)?.(o.result || o.error); else if (o.method === 'Tracing.dataCollected') events.push(...o.params.value); else if (o.method === 'Tracing.tracingComplete') done(); };
  const call = (method, params) => new Promise(r => { wait.set(++id, r); b.send(JSON.stringify({ id, method, params })); });
  await call('Tracing.start', { transferMode: 'ReportEvents', traceConfig: { includedCategories: ['disabled-by-default-memory-infra'], excludedCategories: ['*'], memoryDumpConfig: { triggers: [] } } });
  const got = await Promise.race([call('Tracing.requestMemoryDump', { levelOfDetail: 'detailed' }), new Promise(r => setTimeout(r, 30000, 'no answer'))]);
  console.log('memory detail: ' + JSON.stringify(got));
  await call('Tracing.end', {});
  await all;
  b.close();
  const names = {}, rows = [];
  for (const e of events) if (e.name === 'process_name') names[e.pid] = e.args.name;
  for (const e of events) {
    const d = e.args?.dumps;
    if (d?.process_totals) for (const [k, v] of Object.entries(d.process_totals)) rows.push([parseInt(v, 16) / 1048576, names[e.pid] || e.pid, 'total ' + k]);
    for (const [k, v] of Object.entries(d?.allocators || {})) if (v.attrs?.size && !k.startsWith('global/')) rows.push([parseInt(v.attrs.size.value, 16) / 1048576, names[e.pid] || e.pid, k]);
  }
  return rows.filter(r => r[0] >= 4).sort((x, y) => y[0] - x[0]);
}
exports.memoryLog = (port, file, since, detailAt) => {
  const rows = [];
  let stop = false, ws, id = 0, ps;
  const waiting = new Map();
  const call = (method, params) => new Promise((r, x) => { waiting.set(++id, r); ws.send(JSON.stringify({ id, method, params })); setTimeout(() => x(new Error('late')), 20000); });
  const last = {};
  (async () => {
    let tab;
    while (!tab && !stop) try { tab = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(t => t.type === 'page' && /^http/.test(t.url)); } catch (e) { await new Promise(r => setTimeout(r, 200)); }
    ws = new WebSocket(tab.webSocketDebuggerUrl);
    await new Promise(r => ws.onopen = r);
    ws.onmessage = m => { const o = JSON.parse(m.data); waiting.get(o.id)?.(o.result); waiting.delete(o.id); };
    const ver = await (await fetch(`http://127.0.0.1:${port}/json/version`)).json();
    const b = new WebSocket(ver.webSocketDebuggerUrl);
    await new Promise(r => b.onopen = r);
    const info = await new Promise(r => { b.onmessage = m => r(JSON.parse(m.data).result); b.send('{"id":1,"method":"SystemInfo.getProcessInfo"}'); });
    b.close();
    const gpu = info.processInfo.find(p => p.type === 'GPU')?.id, pages = info.processInfo.filter(p => p.type === 'renderer').map(p => p.id);
    // (one PowerShell for the whole run: starting one takes longer than a sample)
    ps = spawn('powershell', ['-NoProfile', '-Command', `while ($true) { $a = Get-Process -Id ${[gpu, ...pages].filter(Boolean).join(',')} -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Id):$($_.WorkingSet64):$($_.PrivateMemorySize64)" }; [Console]::Out.WriteLine($a -join ' '); Start-Sleep -Milliseconds 400 }`], { stdio: ['ignore', 'pipe', 'ignore'] });
    ps.stdout.on('data', d => {
      const line = d.toString().trim().split(/\r?\n/).pop();
      for (const w of line.split(' ')) { const [p, set, priv] = w.split(':').map(Number); if (p) last[p] = [set / 1048576, priv / 1048576]; }
    });
    while (!stop) {
      if (detailAt && since() > detailAt) {
        detailAt = 0;
        const use = async () => JSON.stringify(await call('Runtime.getHeapUsage')) + ' page ' + pages.map(p => Math.round(last[p]?.[0] || 0));
        console.log('JavaScript before a collection: ' + await use());
        await call('HeapProfiler.collectGarbage'); await new Promise(r => setTimeout(r, 1500));
        console.log('and after it: ' + await use());
        fs.writeFileSync(file.replace('.json', '_detail.txt'), (await detail(ver.webSocketDebuggerUrl)).map(r => `${r[0].toFixed(1).padStart(8)}  ${r[1]}  ${r[2]}`).join('\n')); }
      let o = {};
      try { const r = await call('Runtime.evaluate', { expression: PAGE }); if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description); o = JSON.parse(r.result.value || '{}'); } catch (e) { o = { error: e.message }; }
      if (o.trail) rows.trail = o.trail, delete o.trail;
      const page = pages.map(p => last[p]).filter(Boolean).sort((x, y) => y[0] - x[0])[0] || [0, 0], g = last[gpu] || [0, 0];
      rows.push({ t: +since(), page: Math.round(page[0]), page_commit: Math.round(page[1]), gfx: Math.round(g[0]), gfx_commit: Math.round(g[1]), ...o });
      await new Promise(r => setTimeout(r, 450));
    }
  })().catch(e => console.log('memory log: ' + e.message));
  return {
    stop() {
      stop = true; ps && ps.kill(); try { ws.close(); } catch (e) {}
      fs.writeFileSync(file, JSON.stringify(rows));
      fs.writeFileSync(file.replace(/json$/, 'txt'), rows.trail || '');
      const sum = r => r.page + (r.gpu || 0), top = rows.reduce((a, r) => sum(r) > sum(a) ? r : a, rows[0] || { page: 0 }), end = rows.filter(r => r.gpu).pop() || {};
      const say = (n, r) => console.log(`${n} at ${r.t} s: page ${r.page} MB (program ${r.sbrk} of ${r.heap}, files ${r.files}, js ${r.js}), graphics ${r.gpu} MB (textures ${r.textures}), graphics process ${r.gfx} MB; ${r.step || ''}`);
      if (rows.length) say('peak', top), say('end ', end);
    },
  };
};
