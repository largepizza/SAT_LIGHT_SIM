// Gets a WebGPU device, then starts the app. Query parameters (testing): cmds = a harness script's text,
// size = WxH, args = extra command-line arguments separated by commas, test = report to the test server,
// trace = 1 | 2 (web/vkwgpu/internal.h, vkw_trace), phone = 0 | 1 (page/diag.js), nobc = 1, hide = feature,..., limits =
// name:number,..., earthtest = 1 (page/earthtest.js), lab = haze (page/hazelab.js), heap = MB, workers = N, prewarm = N, maps = 0 (another device's limits: web/MOBILE.md, "Memory").
// Whether a field 66,560 bytes into a storage buffer is read from there. Qualcomm's driver (Galaxy S22) keeps 16 bits of a
// field's position and reads it at byte 1,024: a satellite type's surface count came out as a billion, and the GPU hung.
const readsFarFields = async device => {
  const AT = 16640, u = GPUBufferUsage, make = (size, usage) => device.createBuffer({ size, usage });
  const from = make(AT * 4 + 16, u.STORAGE | u.COPY_DST), to = make(16, u.STORAGE | u.COPY_SRC), back = make(16, u.MAP_READ | u.COPY_DST);
  device.queue.writeBuffer(from, 0, Uint32Array.from({ length: AT + 4 }, (_, i) => i));
  const module = device.createShaderModule({ code: `struct S { near : array<vec4<u32>, ${AT / 4}>, far : vec4<u32> };
    @group(0) @binding(0) var<storage, read> s : S; @group(0) @binding(1) var<storage, read_write> o : vec4<u32>;
    @compute @workgroup_size(1) fn main() { o = s.far; }` });
  const p = await device.createComputePipelineAsync({ layout: 'auto', compute: { module, entryPoint: 'main' } });
  const e = device.createCommandEncoder(), c = e.beginComputePass();
  c.setPipeline(p), c.setBindGroup(0, device.createBindGroup({ layout: p.getBindGroupLayout(0), entries: [from, to].map((buffer, binding) => ({ binding, resource: { buffer } })) }));
  c.dispatchWorkgroups(1), c.end(), e.copyBufferToBuffer(to, 0, back, 0, 16);
  device.queue.submit([e.finish()]);
  await back.mapAsync(GPUMapMode.READ);
  const ok = new Uint32Array(back.getMappedRange())[0] === AT;
  for (const b of [from, to, back]) b.destroy();
  return ok;
};
// A phone has the memory for one copy (2 GB): the newest tab runs, an older one leaves its page, which gives its memory back.
// Resolves true in the tab that is to stay parked.
const oneCopy = async () => {
  if (!Sat.phone || !self.BroadcastChannel) return false;
  const q = new URLSearchParams(location.search), at = more => { more ? q.set('parked', 1) : q.delete('parked'); return location.pathname + '?' + q; };
  if (q.has('parked')) {
    const note = document.getElementById('note');
    note.textContent = 'Sat Light Sim is open in another tab.\nTap to use this one instead.';
    note.addEventListener('click', () => location.replace(at(false)));
    return true;
  }
  const tabs = new BroadcastChannel('satlightsim'), me = `${Date.now()} ${Math.random()}`;
  let left = 0;
  tabs.onmessage = e => {
    if (e.data === 'leaving') left++;
    else { tabs.postMessage('leaving'); console.log('another tab started: this one leaves'); setTimeout(() => location.replace(at(true).replace(/[^/]*\?/, 'again.html?wait=0&')), 50); }
  };
  tabs.postMessage(me);
  await new Promise(r => setTimeout(r, 150));
  if (left) { console.log(`${left} older tab(s) leave their memory to this one`); await new Promise(r => setTimeout(r, 1500)); }
  return false;
};
(async () => {
  if (await oneCopy()) return;
  // A reload stays in the same process, and there the last page's program is kept for a minute and more, 620 MB of it: a tab that has run the
  // program once goes by way of again.html, which ends that process. (In a frame of another page it would not.)
  try {
    if (sessionStorage.getItem('ran') && self.crossOriginIsolated && top === self) { sessionStorage.removeItem('ran'); return location.replace('again.html?wait=1' + location.search.replace('?', '&')); }
  } catch { /* no storage */ }
  // (page/diag.js: what became of the last visit, if it did not end well. One that goes on by itself asks nothing: startOver)
  const goesOn = (() => { try { return JSON.parse(sessionStorage.getItem('return')); } catch { return null; } })();
  if (goesOn) Diag.follows(goesOn.why); else await Diag.ask();
  Diag.begin();
  const q = new URLSearchParams(location.search), note = document.getElementById('note'), canvas = document.getElementById('canvas');
  const test = q.has('test') || q.has('earthtest') || q.has('lab');
  // A phone's address bar takes a quarter of a screen on its side: the first tap (a page may only ask in one) goes full screen, on the whole
  // page, for its notes lie beside the canvas. The system's Back leaves it, the next tap returns to it. ?full=0: never. Refused (an iPhone): no matter.
  if (Sat.phone && q.get('full') !== '0' && document.fullscreenEnabled) for (const k of ['pointerup', 'touchend']) addEventListener(k, () => {
    if (!document.fullscreenElement) document.documentElement.requestFullscreen({ navigationUI: 'hide' }).catch(() => {});
  }, { capture: true, passive: true });
  Error.stackTraceLimit = 60;
  const nap = ms => new Promise(r => setTimeout(r, ms));
  // What the next page of this tab is to know. (Storage may be refused: then nothing is kept, and nothing starts by itself.)
  const kept = { get(k) { try { return JSON.parse(sessionStorage.getItem(k)); } catch { return null; } },
    set(k, v) { try { v == null ? sessionStorage.removeItem(k) : sessionStorage.setItem(k, JSON.stringify(v)); return true; } catch { return false; } } };
  const post = (path, body) => fetch(path, { method: 'POST', body, keepalive: false }).catch(() => {});
  // The log's lines with their own moments: what cannot be sent now (no connection, a page put aside) goes later as "(-12.3 s) ...", from the
  // next page if this one ends. Such a gap used to hide the very thing that had ended the visit.
  let logQ = test && kept.get('unsent') || [], logT = 0, sending = null, stored = logQ.length > 0;
  const keepLog = () => { if (logQ.length || stored) kept.set('unsent', logQ.length ? logQ.slice(-1500) : null), stored = logQ.length > 0; };
  const flushLog = () => {
    clearTimeout(logT), logT = 0;
    return sending ||= (async () => {
      // (what is here now, not until it is empty: a line a frame and a slower round trip never empty it, and a batch's answer waits for this)
      for (let n = logQ.length; n > 0;) {
        const some = logQ.slice(0, Math.min(n, 500)), now = Date.now(), body = some.map(([t, s]) => now - t < 1500 ? s : s.replace(' ', ` (-${((now - t) / 1000).toFixed(1)} s) `)).join('\n');
        const ok = await fetch('__log', { method: 'POST', body, keepalive: document.hidden && body.length < 2e4 }).then(r => r.ok, () => false);
        if (!ok) { if (logQ.length > 5000) logQ.splice(1000, logQ.length - 4000); keepLog(); logT = setTimeout(flushLog, 2000); return; }
        logQ.splice(0, some.length), n -= some.length;
      }
      if (logQ.length && !logT) logT = setTimeout(flushLog, 100);
      if (stored) keepLog();
    })().finally(() => { sending = null; });
  };
  const log = (k, s) => { if (test) { logQ.push([Date.now(), k + ' ' + s]); if (!logT) logT = setTimeout(flushLog, 100); } };
  let mode;       // the start menu's answer, for a start that ends before there is more to go back to
  { const step = Diag.step; Diag.step = s => {       // the app's own log lines (Log::line), "frames:" every 10 s among them
    step(s); if (!/^launches: (pad|deployment|entry) /.test(s)) log('A', s);
    const m = /^boot chooser: running (\w+)/.exec(s); if (m) mode = m[1] === 'Potato' ? 2 : m[1] === 'Planetarium' ? 1 : 0;
  }; }
  // Whether anybody looked: the frame at which the page was last hidden or shown again.
  const frames = () => window.Module?.frames | 0;
  let turned = document.hidden ? 0 : -9;
  let left = false;       // (a page that is replaced is "hidden" after its pagehide: nobody looked away)
  addEventListener('pagehide', () => { left = true; });
  addEventListener('visibilitychange', () => { if (left) return; turned = frames(); log('A', 'page: ' + document.visibilityState); if (document.hidden) flushLog(), keepLog(); });
  if (test) for (const [on, k] of [[window, 'online'], [window, 'offline'], [window, 'pagehide'], [document, 'freeze'], [document, 'resume']]) on.addEventListener(k, () => { log('A', 'page: ' + k); keepLog(); });
  if (test) for (const k of ['log', 'warn', 'error']) {
    const f = console[k].bind(console);
    console[k] = (...a) => { f(...a); log(k[0].toUpperCase(), a.map(x => x && x.stack ? x.stack : String(x)).join(' ')); };
  }
  // The last thing the page says. again: a button that loads it anew, where that may help (over again.html: the old memory goes first).
  let said = false, lateWas = null;
  const say = (m, again) => {
    said = true, note.hidden = false, note.className = '', note.textContent = m;
    if (again) note.append(Object.assign(document.createElement('button'), { textContent: 'Start again', onclick: () => location.replace('again.html' + location.search) }));
    console.error(m);
    if (test) flushLog()?.then(() => post('__exit', '1'));
  };
  // hard: it was running or could have; the next visit shows the notes, with Safe start. (Not where the browser cannot run it at
  // all, nor when the device went while nobody looked: a phone takes it from a page in the background.)
  const fail = (m, hard) => { Diag.step('stopped: ' + m); if (hard && !document.hidden) Diag.state('stopped'); say(m, hard); };
  // A connection that breaks while the app starts: files.js and need() go on trying, and this says so. Later only for a file the picture stands
  // still for (must: a shader, when the graphics mode is changed).
  const late = (n, must) => {
    if (window.Module?.vkwStarted) n = must;
    if (said || !n === !lateWas) return;
    if (!n) { [note.hidden, note.className, note.textContent] = lateWas; lateWas = null; return; }
    lateWas = [note.hidden, note.className, note.textContent];
    note.hidden = false, note.className = frames() ? 'over' : '', note.textContent = 'No connection to the server.\nLoading goes on as soon as it is back.';
    console.warn('no connection: waiting for it');
  };
  // One of the page's own files, however long it takes; null where the server has not got it.
  const need = async (u, as = 'text') => {
    for (let i = 0; ; i++) {
      const r = await fetch(u).then(async r => r.ok ? { is: await r[as]() } : r.status < 500 ? { is: null } : null).catch(() => null);
      if (r) { late(0); return r.is; }
      if (i) late(1);
      await nap(Math.min(500 << i, 4000));
    }
  };
  // The graphics are lost: the page starts anew by itself, back to its place, time and mode. Once: another needs 60 s of good running first,
  // else the button (fail). aside: the browser took them from a page nobody looked at, or dropped them with its own graphics process, no
  // fault of the app's; otherwise it is a crash, and is written down as one.
  // -> false: not now
  const startOver = (m, aside) => {
    if (q.has('cmds') || kept.get('restarted')) return false;
    let where = mode === undefined ? {} : { mode };
    try { if (window.Module?.vkwStarted) where = JSON.parse(Module.webFiles.text(Module._satWhere())); } catch (e) { console.warn('where the app was is not known: ' + e.message); }
    where.why = aside ? 'The browser has put the graphics away.' : `The ${Sat.phone ? "phone's " : ''}graphics stopped.`;
    where.lost = !(document.hidden || frames() - turned <= 2);     // (in view: whatever was being tried out is off after it)
    if (!kept.set('restarted', 1) || !kept.set('return', where)) return false;
    said = true, note.hidden = false, note.className = '', note.textContent = `${where.why} Starting again${where.dir ? ' where you were' : ''}.`;
    if (aside) Diag.step(`put aside: the browser took the graphics (${m}), frame ${frames()}, ${document.hidden ? 'hidden' : 'in view'}: starting again`);
    else Diag.step(`stopped: The graphics device was lost: ${m}; frame ${frames()}: starting again`), Diag.state('stopped');
    Promise.race([test ? flushLog() : 0, nap(800)]).then(() => { keepLog(); location.replace('again.html' + location.search); });
    return true;
  };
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
  const back = kept.get('return');       // (startOver, in the page before this one)
  kept.set('return', null);
  if (!back) kept.set('restarted', null);
  else {
    let good = 0, last = 0;
    const t = setInterval(() => {
      if (!document.hidden && !window.vkwLost && window.Module?.vkwStarted && frames() > last && (good += 2) >= 60) kept.set('restarted', null), clearInterval(t);
      last = frames();
    }, 2000);
  }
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
  Diag.step('graphics adapter');
  try {
    adapter = await ask(() => navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }));
    if (!adapter) return fail('No graphics adapter is available to WebGPU here.');
    const want = ['float32-filterable', 'float32-blendable', 'texture-formats-tier1', 'texture-formats-tier2', 'texture-compression-bc',
      'texture-compression-astc', 'indirect-first-instance', 'depth32float-stencil8', 'timestamp-query', 'chromium-experimental-timestamp-query-inside-passes'];
    // ?hide=a,b and ?nobc=1: features this device has and another has not (a phone without BC textures, on a desktop)
    const hide = new Set((q.get('hide') || '').split(',').concat(q.has('nobc') ? 'texture-compression-bc' : []));
    const requiredLimits = {};
    for (const k in adapter.limits) if (typeof adapter.limits[k] === 'number' && !/^min|Compat/.test(k)) requiredLimits[k] = adapter.limits[k];
    // ?limits=name:number,...: less than this device has (a phone's, on a desktop)
    for (const l of (q.get('limits') || '').split(',').filter(Boolean)) { const [k, v] = l.split(':'); requiredLimits[k] = Math.min(requiredLimits[k], +v); }
    const info = adapter.info || {}, L = adapter.limits;
    Diag.device({
      graphics: [info.vendor, info.architecture, info.device, info.description].filter(Boolean).join(' / ') || 'unnamed', features: [...adapter.features].sort().join(' '),
      limits: Object.fromEntries(['maxTextureDimension2D', 'maxTextureDimension3D', 'maxSampledTexturesPerShaderStage', 'maxSamplersPerShaderStage', 'maxStorageBuffersPerShaderStage',
        'maxStorageTexturesPerShaderStage', 'maxUniformBuffersPerShaderStage', 'maxStorageBufferBindingSize', 'maxBufferSize', 'maxComputeInvocationsPerWorkgroup', 'maxComputeWorkgroupStorageSize',
        'maxColorAttachmentBytesPerSample', 'maxInterStageShaderVariables'].map(k => [k.replace(/^max|PerShaderStage/g, ''), L[k]])),
    });
    Diag.step('graphics device');
    const get = { requiredFeatures: want.filter(f => adapter.features.has(f) && !hide.has(f)), requiredLimits };
    // (an adapter gives one device: a second try starts from a new adapter)
    let tries = 0;
    device = await ask(async () => (tries++ ? await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' }) : adapter).requestDevice(get));
  } catch (e) { return fail('WebGPU did not start: ' + e.message + '\nIf it does not start again, restart the browser.', true); }
  // ?earthtest=1: every link from the elevation to the picture, checked and logged (page/earthtest.js)
  let earth = q.has('earthtest') && await import('./earthtest.js').then(m => (q.set('cmds', m.SCRIPT), m.default(device, s => console.log(s))));
  // ?lab=haze: what a device makes of the haze volume (page/hazelab.js). With ?live or ?cmds it only stands ready (window.hazeLab).
  if (q.get('lab') === 'haze') {
    const m = await import('./hazelab.js'), lab = m.default(device, s => console.log(s));
    if (!q.has('live') && !q.has('cmds')) q.set('cmds', m.SCRIPT), earth = lab;
  }
  const farFields = q.has('far') ? q.get('far') !== '0' : !await readsFarFields(device).catch(() => true);     // ?far=1: a phone's way, on a desktop
  if (farFields) console.log('storage buffers: fields past 64 KB are read by index');
  let nErr = 0, waitSince = 0, waitNote = false;
  const seen = new Set();     // each distinct mistake once: a broken pipeline repeats itself every frame
  device.addEventListener('uncapturederror', e => {
    const m = e.error.message, k = m.replace(/\d+/g, '#').slice(0, 300);
    nErr++;
    if (seen.has(k) || seen.size >= 200) return;
    seen.add(k), console.error('[webgpu] ' + m);
    const at = m.match(/submit #(\d+)/);      // (web/vkwgpu/stream.h: which passes it held)
    if (at) window.Module?._vkw_flight_say?.(+at[1]);
  });
  // Nothing the program does after this reaches the screen: it stays suspended at its next wait (web/vkwgpu/platform.cpp).
  device.lost.then(i => {
    window.vkwLost = true; window.Module?._vkw_flight_lost?.();
    // (within two frames of a return: they may be handed over before the browser says so)
    if (startOver(i.message, document.hidden || frames() - turned <= 2 || /external Instance/.test(i.message))) return;
    fail('The graphics device was lost: ' + i.message, true);
  });
  window.__gpuErrors = () => nErr;

  Diag.step('file list');
  const size = (q.get('size') || '').match(/^(\d+)x(\d+)$/);
  const args = (q.get('args') || '').split(',').filter(Boolean);
  if (q.has('live')) args.push('--live', '/run/live', '--out', '/run/out', '--window', size ? size[0] : '1280x720');
  else if (q.has('cmds')) args.push('--script', '/run/script.satcmd', '--out', '/run/out', '--window', size ? size[0] : earth ? `${innerWidth}x${innerHeight}` : '1280x720');
  const index = await need('files.json', 'json');
  if (!index) return fail('files.json did not load.', true);
  let first = q.get('first') !== '0' && await need('first.json', 'json') || [];
  // A phone's sky is one small shader of its own (SatelliteSim::phoneSkyOn), without the haze's volume, drawn without the stencil; its composite the one without the clouds' part (skyNoClouds).
  // The composite is two there: what is needed at night, and the whole of it (phoneComposite); so is the orbit pass (phoneOrbitDispatch).
  const slots = q.getAll('env').join(',').includes('SATLIGHTSIM_ORBIT_SLOTS=');   // (SatelliteSim::phoneSlotsWanted)
  const oldAurora = q.getAll('env').join(',').includes('SATLIGHTSIM_PHONE_AURORA=0');   // (SatelliteSim::phoneAuroraWay)
  const lights = !q.getAll('env').join(',').includes('SATLIGHTSIM_PHONE_LIGHTS=0');   // (SatelliteSim::phoneLightsWanted)
  const eightGlare = !q.getAll('env').join(',').includes('SATLIGHTSIM_PHONE_GLARE=0');   // (glare_phone.vert: glare.vert with its grid read eight tiles at a time)
  const bigRefl = q.getAll('env').join(',').includes('SATLIGHTSIM_PHONE_REFL=0');   // (SatelliteSim::phoneReflSmall)
  // (The engines' flames go into a small picture there: SatelliteSimPhoneFx.cpp.)
  const flames = n => n.startsWith('shaders/') ? [n.replace('orbital_fx.', 'orbital_fx_tile.'), 'shaders/phone_flames_over.frag.spv']
    : ['orbital_fx_tile.vert+orbital_fx_tile.frag 460 4,0,0,1,0,0,0,0,0,0,2,40,40,2,1,15,1,1,0,1,1,0,1,15,1,1,0,1,1,0', 'flare_composite.vert+phone_flames_over.frag 60 3,0,0,1,0,0,48,1,1,0,3,0,0,0,1,28,1,1,15,1,6,0,0,1,0'];
  // (The shimmer of the air at a grid's corners: SatelliteSimTurbulence.cpp.)
  const shimmer = n => n.startsWith('shaders/') ? ['shaders/turb_warp_grid.vert.spv', 'shaders/turb_warp_grid.frag.spv'] : 'turb_warp_grid.vert+turb_warp_grid.frag 60';
  const phoneShader = n => n.includes('orbital_fx.') ? flames(n) : n.includes('turb_warp.frag') ? shimmer(n) : n.includes('scene_depth_clip.') ? n.replace('scene_depth_clip.', 'scene_depth_phone.') : /(^|\/)(sat_point|flare_source)\.vert/.test(n) ? n.replace(/(sat_point|flare_source)\.vert/, '$1_phone.vert') : eightGlare && /(^|\/)glare\.(vert|frag)/.test(n) ? n.replace(/glare\.(vert|frag)/g, 'glare_phone.$1') : /(^|\/)glare_find\./.test(n) ? n.replace('glare_find.', 'glare_find_window.') : lights && n.includes('lightning.frag') ? (n.startsWith('shaders/') ? [n, 'shaders/phone_lights.comp.spv', 'shaders/phone_lights.frag.spv', 'shaders/phone_flame.frag.spv']
      : [n, 'phone_lights.comp 100', 'flare_composite.vert+phone_lights.frag 100 3,0,0,1,0,0,48,1,0,0,0,0,0,0,1,28,1,1,15,1,3,0,0,1,0', 'flare_composite.vert+phone_flame.frag 100 3,0,0,1,0,0,0,0,0,0,1,40,1,1,15,1,1,0,1,0,0'])
    : n.includes('cloud_march.') ? (oldAurora ? [n.replace('march.', 'march_nc_glow.')] : [n.replace('march.', 'march_nc_aurora.'), n.replace('cloud_march.', 'aurora_tab.'), n.replace('cloud_march.', 'aurora_fill.')]).concat(n.replace('march.', oldAurora ? 'march_nc.' : 'march_nc_tab.'))
    : n.includes('sat_orbit_near.') ? [n, n.replace('sat_orbit_near.', 'sat_view.')].concat(slots ? [n.replace('sat_orbit_near.', 'sat_orbit_slots.'), n.replace('sat_orbit_near.', 'sat_slots.')] : []) : n.includes('sat_flare.') ? [n.replace('sat_flare.', 'sat_flare_near.')] : /sat_sky_taa_(terrain|ocean|only)|sky_ap\./.test(n) ? [] : n.replace(/(mesh_deferred_light|(sat_mesh|mesh_refl)_gbuf)\./, '$1_window.').replace('sat_sky_taa', 'sat_sky_phone').replace(bigRefl ? '' : 'sat_sky_refl.', bigRefl ? '' : 'sat_sky_phone_refl.').replace('city_sprites_clip.', 'city_sprites_phone.').replace('kessler_fireballs.', 'kessler_fireballs_phone.').replace(/(glare_cluster|water_points|sat_rebake|sat_orbit_stats)\.comp/, '$1_phone.comp').replace(/(water_points\.vert|comet_composite\.frag)/, m => m.replace('.', '_phone.')).replace('44,1,0,0,0,1,0,0,0,2,255,0,3,0,0,0,2,255,0,3,', '44,1,0,0,0,0,');
  if (Sat.phone) first = [...new Set(first.filter(n => !/cloud_v2_(walk|light|shade)|sea_glitter|storms\.slib/.test(n)).flatMap(phoneShader).concat(['phone_list_tail.comp', 'flare_blur_two.comp', 'flare_blur_two_down.comp', 'beam_lines.vert', 'beam_lines.frag', 'sky_taa_fast.comp', 'taa_restore_colour.frag'].map(n => `shaders/${n}.spv`)))];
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
        if (c.every(f => !f.endsWith('.json') || /\.(state|layout|followlog)\.json$/.test(f) || has.has(f.replace(/json$/, 'png')))) break;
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
  // (Not the ones called hundreds of times a frame: the clock, and vkw_play, which names its own errors. The wrapper was 5 % of a test page's own work.)
  const oldClock = /VKWGPU_OLD=\S*?(clock|all)/.test(q.getAll('env').join(','));      // (every call wrapped, as before)
  const often = oldClock ? /^$/ : /^(emscripten_get_now|clock_time_get|vkw_(play|track|wake_js|trace)|emwgpuDelete|emscripten_check_blocking_allowed)$/;
  if (q.has('trace')) for (const n of ['instantiateStreaming', 'instantiate']) {
    const make = WebAssembly[n].bind(WebAssembly);
    WebAssembly[n] = (code, info) => {
      for (const m of Object.values(info || {})) for (const [k, f] of Object.entries(m)) if (typeof f === 'function' && !often.test(k))
        m[k] = function (...a) { try { return f.apply(this, a); } catch (e) { if (e !== 'unwind' && !(e instanceof WebAssembly.Exception) && e?.name !== 'ExitStatus') console.error(`in ${k}: ${e && e.stack || e}`); throw e; } };
      return make(code, info);
    };
  }
  // warm.json: what to compile and in which order, one line a pipeline: "name ms state" (web/README.md, "Pipelines").
  // Below 23 textures a shader the app has no terrain clipmap, and runs the shaders without it.
  const warmList = (text, textures) => {
    if (!text) return null;
    let rounds = JSON.parse(textures < 23 ? text.replace(/_clip(?=\.(comp|frag))/g, '') : text);
    // A phone compiles ahead what its two modes draw with: no clouds, no photo mode (they wait until they are asked for),
    // nor the shader an Adreno refuses (SatelliteSim.cpp, occHeavyPipeline).
    // The satellites' surroundings (SatEnvProbes) come behind the running app: the fourth round, asked for once the ground is there (webLateShaders). Nothing waits for it, but a
    // shader in no round counts as there: its first use holds the frame.
    if (Sat.phone) {
      const over = '3,0,0,1,0,0,48,1,0,0,7,0,0,0,1,28,';    // (the state of a picture over the screen, up to its blending)
      const env = rounds.slice(1).flat().filter(l => /sat_sky_env|env_probe|sat_sky_refl|mesh_refl_gbuf/.test(l.split(' ')[0]));
      // What only a phone draws with. Left out, these five were compiled inside the first frame of the ground, 1.1-1.3 s on an S22, and a
      // submit of one 567 KB upload stood as long behind them (2026-12-26).
      rounds[0].push('phone_list_tail.comp 60', 'flare_blur_two.comp 60', 'flare_blur_two_down.comp 60', 'beam_lines.vert+beam_lines.frag 100 3,0,0,1,0,0,0,0,0,0,1,40,1,1,15,1,1,0,0,1,0');
      rounds[1].push('sky_taa_fast.comp 170', 'taa_fullscreen.vert+taa_restore_colour.frag 60 3,0,0,1,0,0,48,1,1,1,7,0,0,0,1,28,1,0,15',
        // (the cars' lamps: compiled at their first use they stood 1.3-5 s beside the first frames of a street, an S22 2026-12-27)
        'road_cars.vert+road_cars.frag 1500 3,0,0,1,0,0,48,1,0,0,7,0,0,0,1,28,1,1,7,1,3,0,0,1,0');
      rounds = [...rounds.slice(0, 2).map(r => r.filter(l => !/sensor|cloud_(noise|warp)|sat_occlusion|sat_sky_lite|sky_tile/.test(l.split(' ')[0]))), [], env]
        .map(r => r.flatMap(phoneShader));
      // What Full adds, a round each (SatelliteSim::phoneFullTick): clouds, launch plumes, light beams, weather. Only made when their switch is on.
      rounds.push(
        ['cloud_v2_noise_phone.comp 930', 'phone_cloud_map.comp 560', 'phone_cloud_march.comp 440', 'phone_cloud_far.comp 320', 'phone_cloud_resolve.comp 170', 'phone_cloud_lut.comp 120',
          'phone_cloud_shade.comp 80', 'phone_cloud_occl.comp 80', `taa_fullscreen.vert+phone_cloud_draw.frag 100 ${over}1,1,7,1,6,0,0,1,0`, `taa_fullscreen.vert+phone_cloud_far.frag 120 ${over}1,1,7,1,6,0,0,1,0`],
        ['phone_plume.vert+phone_plume.frag 130 3,0,0,1,0,0,0,0,0,0,2,40,21,2,1,15,1,1,0,1,1,0,1,15,1,1,0,1,1,0', 'flare_composite.vert+phone_plume_lay.frag 120 3,0,0,1,0,0,48,1,1,0,3,0,0,0,1,28,1,1,15,1,6,0,0,1,0',
          'flare_composite.vert+phone_plume_lay_small.frag 60 3,0,0,1,0,0,0,0,0,0,2,40,21,2,0,15,0,15', 'flare_composite.vert+phone_over.frag 20 3,0,0,1,0,0,48,1,1,0,3,0,0,0,1,28,1,1,15,1,6,0,0,1,0',
          'flare_composite.vert+phone_flames_over.frag 20 3,0,0,1,0,0,48,1,1,0,3,0,0,0,1,28,1,1,15,1,6,0,0,1,0',
          'orbital_fx_tile.vert+orbital_fx_tile.frag 100 4,0,0,1,0,0,0,0,0,0,2,40,40,2,1,15,1,1,0,1,1,0,1,15,1,1,0,1,1,0'],
        ['phone_shafts.vert+phone_shafts.frag 110 3,0,0,1,0,0,0,0,0,0,1,40,1,1,15,1,1,0,0,1,0'],
        ['phone_cloud_storm.comp 190', 'phone_cloud_march_storms.comp 400', 'phone_rain_probe.comp 100',
          `phone_rain.vert+phone_rain.frag 160 ${over.replace('3', '4')}1,1,7,1,7,0,0,1,0`, `taa_fullscreen.vert+phone_storm_flash.frag 50 ${over}1,1,7,1,3,0,0,1,0`,
          'phone_storm_far.vert+phone_storm_far.frag 50 3,0,0,1,0,0,0,1,0,0,7,0,0,0,1,40,1,1,15,1,6,0,0,6,0', `phone_storm_far.vert+phone_storm_far.frag 50 ${over}1,1,7,1,6,0,0,1,0`]);
    }
    const rank = new Map(), key = l => { const [n, , s] = l.split(' '); return `${n}|${s || ''}`; }, seen = new Set();
    rounds = rounds.map(r => r.filter(l => !seen.has(key(l)) && seen.add(key(l))));     // (a phone's own may be a computer's too)
    rounds.forEach((r, i) => r.forEach((l, k) => rank.set(key(l), 1000 * i + k)));
    return { rounds, rank };
  };
  // A phone's page has a small part of the phone's memory (web/MOBILE.md, "Memory"): fewer workers (each is a JavaScript
  // engine of its own), fewer shaders compiled at once, and a program that starts small and grows. The memory it may grow
  // into is only address space, but a browser may refuse even that: ask for less then.
  const phone = Sat.phone, light = phone || Sat.safe, num = (k, d) => q.has(k) ? +q.get(k) : d;
  let wasmMemory;
  for (let most = 65536; !wasmMemory; most /= 2)
    try { wasmMemory = new WebAssembly.Memory({ initial: num('heap', light ? 192 : 768) * 16, maximum: most, shared: true }); }
    catch (e) { if (most <= 16384) return fail('This browser gives the app no memory: ' + e.message, true); }
  // The phone's own maps (web/tools/phone_maps.py): smaller ones, the compressed ones in ASTC, which nearly every phone has. A
  // phone without it takes the app's own BC files; with neither (WebGPU promises one of the two) a device takes the small .jpg maps.
  const has = f => device.features.has('texture-compression-' + f);
  const over = q.get('maps') === '0' ? [] : [...phone || !has('astc') && !has('bc') ? ['phone/'] : [], ...has('astc') && (phone || !has('bc')) ? ['phone.astc/'] : []];
  Diag.step('program');
  window.Module = {
    canvas, arguments: args, wasmMemory, phone, satSafe: Sat.safe, satWorkers: num('workers', light ? 22 : 36), satCores: light ? 4 : 8, preinitializedWebGPUDevice: device,
    webgpuAdapterInfo: adapter.info, vkwTrace: +q.get('trace') || 0, vkwFarFields: farFields, vkwTextures: +q.get('textures') || 0,
    vkwPrewarm: q.has('prewarm') ? +q.get('prewarm') : software ? 0 : light ? 2 : Math.min(8, Math.max(4, Math.round((navigator.hardwareConcurrency || 8) / 2))),   // (more only slow each other down: README)
    // (below 23 textures a shader the app has no terrain clipmap, and runs the shaders without it)
    vkwWarm: warmList(await need('warm.json'), device.limits.maxSampledTexturesPerShaderStage),
    webLate: late,
    vkwWaiting: (left, all) => {
      if (lateWas || said) return;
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
      /enlarge memory|out of memory|OOM/i.test(w) ? `Sat Light Sim has used all the memory this browser gives a page (${(wasmMemory.buffer.byteLength / 2 ** 30).toFixed(1)} GB).` : 'The app stopped: ' + w, true); },
    onExit: async code => {
      Diag.state('closed');
      if (test) { await sendOut(Module.FS); await flushLog(); await post('__exit', String(code)); }
      else say('Sat Light Sim has closed.', true);
    },
    preRun: [M => {
      const FS = M.FS;
      Diag.step('start');
      if (Sat.safe) M.ENV.SATLIGHTSIM_BOOT_CHOOSER = 'pick=2';
      if (earth) M.ENV.SATLIGHTSIM_BOOT_CHOOSER = 'pick=1', M.ENV.SATLIGHTSIM_GROUND_CHECK = '0';
      for (const e of q.getAll('env').join(',').split(',').filter(Boolean)) { const [k, ...v] = e.split('='); M.ENV[k] = v.length ? v.join('=') : '1'; }
      if (back?.mode !== undefined) M.ENV.SATLIGHTSIM_BOOT_CHOOSER = 'pick=' + Math.max(back.mode, phone && (back.lost || Sat.badEnd) ? 1 : 0);     // (0 on a phone is Full: not again after a loss)
      if (back?.lost || Sat.badEnd || Sat.safe) M.ENV.SATLIGHTSIM_PHONE_PROTO_LOST = '1';     // (SatelliteSim::phoneProtoStart)
      if (back?.dir) M.ENV.SATLIGHTSIM_RETURN = JSON.stringify(back);
      M.webFiles.mount('/app', index, over);
      M.webFiles.ahead('/app', first);
      FS.mkdirTree('/user');
      FS.mkdirTree('/run/out');
      if (q.has('cmds')) FS.writeFile('/run/script.satcmd', q.get('cmds'));
      if (earth) earth.watch(FS);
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
  const load = more => document.body.append(Object.assign(document.createElement('script'), {
    src: 'satlightsim.js', onload: () => Diag.step('compiling the program'),
    onerror: async () => { more && await need('satlightsim.js') ? load(more - 1) : fail('satlightsim.js did not load.', true); },
  }));
  try { sessionStorage.setItem('ran', '1'); } catch { /* no storage */ }
  load(3);
})();
