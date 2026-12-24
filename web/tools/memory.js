// What the web app costs in memory, sampled twice a second (run.js --memlog): the page's process and the graphics process as
// Windows counts them (private working set: what is really in memory), with the page's own account beside it: the program's
// memory, the files held in JavaScript, and every texture and buffer by name. On the software adapter the graphics process
// holds the textures too, and what its shader compiler takes besides.
const fs = require('fs'), { spawn } = require('child_process');
const PAGE = `(() => { const M = window.Module || {}; let o = {};
  if (M.satProgram) { o = JSON.parse(M.webFiles.text(M._vkwMemJson(60))); }
  const f = M.webFiles || {};
  o.files = Math.round((f.held ? f.held() : 0) / 1048576); o.js = Math.round((performance.memory?.usedJSHeapSize || 0) / 1048576);
  o.step = window.Diag?.now() || ''; o.trail = window.Diag?.trail(); o.workers = f.workers?.() || null; return JSON.stringify(o); })()`;
exports.memoryLog = (port, file, since) => {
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
