// Gets a WebGPU device, then starts the app. Query parameters (testing): cmds = a harness script's text,
// size = WxH, args = extra command-line arguments separated by commas, test = report to the test server,
// trace = 1 | 2 (web/vkwgpu/internal.h, vkw_trace).
(async () => {
  const q = new URLSearchParams(location.search), note = document.getElementById('note'), canvas = document.getElementById('canvas');
  const test = q.has('test');
  const post = (path, body) => fetch(path, { method: 'POST', body, keepalive: false }).catch(() => {});
  let logQ = [], logT = 0;
  const flushLog = () => { logT = 0; const b = logQ.join('\n'); logQ = []; if (b) return post('__log', b); };
  const log = (k, s) => { if (test) { logQ.push(k + ' ' + s); if (!logT) logT = setTimeout(flushLog, 100); } };
  if (test) for (const k of ['log', 'warn', 'error']) {
    const f = console[k].bind(console);
    console[k] = (...a) => { f(...a); log(k[0].toUpperCase(), a.map(x => x && x.stack ? x.stack : String(x)).join(' ')); };
  }
  const fail = m => { note.hidden = false; note.textContent = m; console.error(m); if (test) flushLog()?.then(() => post('__exit', '1')); };
  addEventListener('error', e => log('E', `${e.message} (${e.filename}:${e.lineno})`));
  addEventListener('unhandledrejection', e => log('E', 'unhandled: ' + (e.reason && e.reason.stack || e.reason)));

  if (!navigator.gpu) return fail('This browser has no WebGPU.\nTry a current Chrome or Edge on a desktop computer.');
  if (!self.crossOriginIsolated) return fail('The server must send COOP and COEP headers (web/README.md).');
  if (!('Suspending' in WebAssembly)) return fail('This browser lacks WebAssembly promise integration.\nTry a current Chrome or Edge.');
  const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
  if (!adapter) return fail('No graphics adapter is available to WebGPU here.');
  const want = ['float32-filterable', 'float32-blendable', 'texture-formats-tier1', 'texture-formats-tier2', 'texture-compression-bc',
    'indirect-first-instance', 'depth32float-stencil8', 'timestamp-query'];
  const requiredLimits = {};
  for (const k in adapter.limits) if (typeof adapter.limits[k] === 'number' && !/^min|Compat/.test(k)) requiredLimits[k] = adapter.limits[k];
  const device = await adapter.requestDevice({ requiredFeatures: want.filter(f => adapter.features.has(f)), requiredLimits });
  let nErr = 0;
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
  if (q.has('cmds')) args.push('--script', '/run/script.satcmd', '--out', '/run/out', '--window', size ? size[0] : '1280x720');
  const index = await (await fetch('files.json')).json();
  const sendOut = async FS => {
    const walk = async d => {
      for (const n of FS.readdir(d)) if (n !== '.' && n !== '..') {
        const p = d + '/' + n, s = FS.stat(p);
        if (FS.isDir(s.mode)) await walk(p); else await post('__out' + p.slice('/run/out'.length), FS.readFile(p));
      }
    };
    try { await walk('/run/out'); } catch (e) { console.warn('no output folder: ' + e.message); }
  };
  window.Module = {
    canvas, arguments: args, preinitializedWebGPUDevice: device,
    webgpuAdapterInfo: adapter.info, vkwTrace: +q.get('trace') || 0,
    print: s => console.log(s), printErr: s => console.warn(s),
    locateFile: f => f,
    onAbort: w => fail('The app stopped: ' + w),
    onExit: async code => {
      if (test) { await sendOut(Module.FS); await flushLog(); await post('__exit', String(code)); }
      else fail('Sat Light Sim has closed. Reload the page to start it again.');
    },
    preRun: [M => {
      const FS = M.FS;
      M.webFiles.mount('/app', index);
      FS.mkdirTree('/user');
      FS.mkdirTree('/run/out');
      if (q.has('cmds')) FS.writeFile('/run/script.satcmd', q.get('cmds'));
      else {
        FS.mount(M.IDBFS, {}, '/user');     // settings, bookmarks, logs: kept by the browser
        M.addRunDependency('user');
        FS.syncfs(true, () => M.removeRunDependency('user'));
        const save = () => FS.syncfs(false, () => {});
        setInterval(save, 15000);
        addEventListener('visibilitychange', save);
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
