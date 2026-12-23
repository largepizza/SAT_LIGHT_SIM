// Gets a WebGPU device, then starts the app. Query parameters (testing): cmds = a harness script's text,
// size = WxH, args = extra command-line arguments separated by commas, test = report to the test server,
// trace = 1 | 2 (web/vkwgpu/internal.h, vkw_trace).
(async () => {
  const q = new URLSearchParams(location.search), note = document.getElementById('note'), canvas = document.getElementById('canvas');
  const test = q.has('test');
  Error.stackTraceLimit = 60;
  const post = (path, body) => fetch(path, { method: 'POST', body, keepalive: false }).catch(() => {});
  let logQ = [], logT = 0;
  const flushLog = () => { logT = 0; const b = logQ.join('\n'); logQ = []; if (b) return post('__log', b); };
  const log = (k, s) => { if (test) { logQ.push(k + ' ' + s); if (!logT) logT = setTimeout(flushLog, 100); } };
  if (test) for (const k of ['log', 'warn', 'error']) {
    const f = console[k].bind(console);
    console[k] = (...a) => { f(...a); log(k[0].toUpperCase(), a.map(x => x && x.stack ? x.stack : String(x)).join(' ')); };
  }
  const fail = m => { note.hidden = false; note.className = ''; note.textContent = m; console.error(m); if (test) flushLog()?.then(() => post('__exit', '1')); };
  addEventListener('error', e => log('E', `${e.message} (${e.filename}:${e.lineno})`));
  addEventListener('unhandledrejection', e => log('E', 'unhandled: ' + (e.reason && e.reason.stack || e.reason)));

  if (!navigator.gpu) return fail('This browser has no WebGPU.\nTry a current Chrome or Edge on a desktop computer.');
  if (!self.crossOriginIsolated) {
    // The host does not send the headers: a service worker does, from the next load on.
    const sw = self.isSecureContext && navigator.serviceWorker, tried = sessionStorage.getItem('isolate');
    const on = sw && !tried && await sw.register('isolate.js').then(() => sw.ready).catch(() => null);
    if (!on) return fail('The server must send COOP and COEP headers (web/README.md).');
    sessionStorage.setItem('isolate', 1);
    if (!sw.controller) await new Promise(r => { sw.addEventListener('controllerchange', r); setTimeout(r, 3000); });
    return location.reload();
  }
  sessionStorage.removeItem('isolate');
  if (!('Suspending' in WebAssembly)) return fail('This browser lacks WebAssembly promise integration.\nTry a current Chrome or Edge.');
  // Now and then Chrome never answers one of these (seen once on a busy machine): ask again rather than load forever.
  const ask = async (f, n = 4) => {
    for (; ; n--) {
      const r = await Promise.race([f(), new Promise(t => setTimeout(t, 15000, 'late'))]);
      if (r !== 'late') return r;
      if (n <= 1) throw new Error('the browser does not answer');
      console.warn('no answer from WebGPU after 15 s: asking again');
    }
  };
  let adapter, device;
  try {
    adapter = await ask(() => navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }));
    if (!adapter) return fail('No graphics adapter is available to WebGPU here.');
    const want = ['float32-filterable', 'float32-blendable', 'texture-formats-tier1', 'texture-formats-tier2', 'texture-compression-bc',
      'indirect-first-instance', 'depth32float-stencil8', 'timestamp-query', 'chromium-experimental-timestamp-query-inside-passes'];
    const requiredLimits = {};
    for (const k in adapter.limits) if (typeof adapter.limits[k] === 'number' && !/^min|Compat/.test(k)) requiredLimits[k] = adapter.limits[k];
    const get = { requiredFeatures: want.filter(f => adapter.features.has(f)), requiredLimits };
    // (an adapter gives one device: a second try starts from a new adapter)
    let tries = 0;
    device = await ask(async () => (tries++ ? await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }) : adapter).requestDevice(get));
  } catch (e) { return fail('WebGPU did not start: ' + e.message + '\nReload the page, or restart the browser.'); }
  let nErr = 0, waitSince = 0, waitNote = false;
  const seen = new Set();     // each distinct mistake once: a broken pipeline repeats itself every frame
  device.addEventListener('uncapturederror', e => {
    const m = e.error.message, k = m.replace(/\d+/g, '#').slice(0, 300);
    nErr++;
    if (!seen.has(k) && seen.size < 200) { seen.add(k); console.error('[webgpu] ' + m); }
  });
  device.lost.then(i => fail('The graphics device was lost: ' + i.message));
  window.__gpuErrors = () => nErr;

  const size = (q.get('size') || '').match(/^(\d+)x(\d+)$/);
  const args = (q.get('args') || '').split(',').filter(Boolean);
  if (q.has('live')) args.push('--live', '/run/live', '--out', '/run/out', '--window', size ? size[0] : '1280x720');
  else if (q.has('cmds')) args.push('--script', '/run/script.satcmd', '--out', '/run/out', '--window', size ? size[0] : '1280x720');
  const index = await (await fetch('files.json')).json();
  const first = q.get('first') === '0' ? [] : await fetch('first.json').then(r => r.ok ? r.json() : []).catch(() => []);
  const sent = new Map();     // output files already sent: live runs send each batch's own
  // Live tests (web/tools/live.js): each batch goes into the harness's inbox, its captures and answer go back.
  const again = [];
  const live = async M => {
    const FS = M.FS, sleep = ms => new Promise(r => setTimeout(r, ms));
    for (;;) {
      const r = await fetch('__next').catch(() => null);
      if (!r || r.status !== 200) { await sleep(200); continue; }
      const { id, text } = await r.json(), out = `/run/live/outbox/${id}.json`;
      while (!FS.analyzePath('/run/live/inbox').exists) await sleep(200);
      if (/shaders\s+reload/.test(text)) M.webFiles.forget('/app/shaders');
      // `web reload a.frag [b.frag ...]`: these shaders again from the server, in every pipeline that uses them
      const cmds = text.replace(/\bweb reload ([^;\n]*)/g, (_, names) => { names.trim().split(/\s+/).forEach(n => again.push(n)); return ''; });
      for (const n of again.splice(0)) {
        const f = await fetch(`${M.webFiles.base}shaders/${n}.spv?${Date.now()}`);
        if (f.ok) (M.vkwReload = M.vkwReload || []).push(await f.text());
        else console.error(`web reload: no shader ${n}`);
      }
      FS.writeFile(`/run/live/inbox/${id}.satcmd`, cmds.replace(/(^|\n)[\s;]+/g, '$1'));
      for (let i = 1; !FS.analyzePath(out).exists; i++) {
        await sleep(30);
        if (i % 60 === 0) await sendOut(FS), await flushLog();     // captures as they come
      }
      // a capture's picture is written by a worker, after its sidecar
      const caps = () => { try { return FS.readdir('/run/out/captures'); } catch (e) { return []; } };
      for (let i = 0; i < 200; i++) {
        const c = caps(), has = new Set(c);
        if (c.every(f => !f.endsWith('.json') || f.endsWith('.state.json') || has.has(f.replace(/json$/, 'png')))) break;
        await sleep(50);
      }
      await sleep(50);
      await sendOut(FS);
      await flushLog();
      await post('__answer/' + id, FS.readFile(out));
    }
  };
  const sendOut = async FS => {
    const walk = async d => {
      for (const n of FS.readdir(d)) if (n !== '.' && n !== '..') {
        const p = d + '/' + n, s = FS.stat(p);
        if (FS.isDir(s.mode)) { await walk(p); continue; }
        const k = s.size + '@' + +s.mtime;
        if (sent.get(p) !== k) sent.set(p, k), await post('__out' + p.slice('/run/out'.length), FS.readFile(p));
      }
    };
    try { await walk('/run/out'); } catch (e) { console.warn('no output folder: ' + e.message); }
  };
  // Pipelines compiled ahead of use, this many at a time (web/vkwgpu, startQueued). A software adapter has no idle cores.
  const info = adapter.info || {};
  const software = info.isFallbackAdapter || info.architecture === 'swiftshader' || info.vendor === 'swiftshader';
  // A JavaScript error inside the program unwinds it like one of its own exceptions, message lost: traced runs name it.
  if (q.has('trace')) for (const n of ['instantiateStreaming', 'instantiate']) {
    const make = WebAssembly[n].bind(WebAssembly);
    WebAssembly[n] = (code, info) => {
      for (const m of Object.values(info || {})) for (const [k, f] of Object.entries(m)) if (typeof f === 'function')
        m[k] = function (...a) { try { return f.apply(this, a); } catch (e) { if (e !== 'unwind' && !(e instanceof WebAssembly.Exception) && e?.name !== 'ExitStatus') console.error(`in ${k}: ${e && e.stack || e}`); throw e; } };
      return make(code, info);
    };
  }
  // warm.json: what to compile and in which order, one line a pipeline: "name ms state" (web/README.md, "Pipelines").
  // Below 23 textures a shader the app has no terrain clipmap, and runs the shaders without it.
  const warmList = (text, textures) => {
    if (!text) return null;
    const rounds = JSON.parse(textures < 23 ? text.replace(/_clip(?=\.(comp|frag))/g, '') : text), rank = new Map();
    rounds.forEach((r, i) => r.forEach((l, k) => { const [n, , s] = l.split(' '); rank.set(`${n}|${s || ''}`, 1000 * i + k); }));
    return { rounds, rank };
  };
  window.Module = {
    canvas, arguments: args, preinitializedWebGPUDevice: device,
    webgpuAdapterInfo: adapter.info, vkwTrace: +q.get('trace') || 0, vkwTextures: +q.get('textures') || 0,
    vkwPrewarm: q.has('prewarm') ? +q.get('prewarm') : software ? 0 : Math.min(8, Math.max(4, Math.round((navigator.hardwareConcurrency || 8) / 2))),   // (more only slow each other down: README)
    // (below 23 textures a shader the app has no terrain clipmap, and runs the shaders without it)
    vkwWarm: warmList(await fetch('warm.json').then(r => r.ok ? r.text() : null).catch(() => null), device.limits.maxSampledTexturesPerShaderStage),
    vkwWaiting: (left, all) => {
      if (!left) { if (waitNote) note.hidden = true, waitNote = false; waitSince = 0; return; }
      if (Module.frames && !Module.vkwStarted) return;     // (the app's own loading screen is up)
      waitSince ||= performance.now();
      if (performance.now() - waitSince < 1000) return;
      waitNote = true; note.hidden = false; note.className = Module.frames ? 'over' : '';
      note.textContent = `Preparing the graphics for this computer: ${all - left} of ${all} parts done.\nOnly the first time; it can take a few minutes.`;
    },
    print: s => console.log(s), printErr: s => console.warn(s),
    locateFile: f => f,
    onAbort: async w => { if (test) await sendOut(Module.FS); fail(
      /enlarge memory|out of memory|OOM/i.test(w) ? 'Sat Light Sim has used all the memory a web page may have (4 GB).\nReload the page to go on.' : 'The app stopped: ' + w); },
    onExit: async code => {
      if (test) { await sendOut(Module.FS); await flushLog(); await post('__exit', String(code)); }
      else fail('Sat Light Sim has closed. Reload the page to start it again.');
    },
    preRun: [M => {
      const FS = M.FS;
      for (const e of (q.get('env') || '').split(',').filter(Boolean)) { const [k, ...v] = e.split('='); M.ENV[k] = v.length ? v.join('=') : '1'; }
      M.webFiles.mount('/app', index);
      M.webFiles.ahead('/app', first);
      FS.mkdirTree('/user');
      FS.mkdirTree('/run/out');
      if (q.has('cmds')) FS.writeFile('/run/script.satcmd', q.get('cmds'));
      if (q.has('live')) live(M);
      else if (test) setInterval(() => sendOut(FS), 5000);     // captures as they come: a run that ends badly keeps them
      if (!test || q.has('keep')) {
        FS.mount(M.IDBFS, {}, '/user');     // settings, bookmarks, logs: kept by the browser
        M.addRunDependency('user');
        FS.syncfs(true, () => {
          // The last visit left the page itself: a clean exit, so the app must not find its crash mark (session.lock).
          try {
            if (localStorage.getItem('left')) FS.unlink('/user/session.lock');
            localStorage.removeItem('left');
          } catch { /* no mark, or no storage */ }
          M.removeRunDependency('user');
        });
        handOverExports(FS);
        let saving = false;
        const save = () => { if (!saving) { saving = true; FS.syncfs(false, () => { saving = false; }); } };
        setInterval(save, 5000);
        addEventListener('visibilitychange', save);
        // (localStorage: written before the page goes, which the browser's database is not.)
        addEventListener('pagehide', () => { try { localStorage.setItem('left', '1'); } catch { /* no storage */ } save(); });
      }
      FS.chdir('/app');
      note.hidden = true;
    }],
  };
  const s = document.createElement('script');
  s.src = 'satlightsim.js';
  s.onerror = () => fail('satlightsim.js did not load.');
  document.body.append(s);
})();
