// What a frame of a running test page asks of the graphics card, counted where the page calls WebGPU: the numbers that hold on a
// phone too (submits, passes, dispatches, groups, bytes sent and copied, what the passes' targets load and store), and the
// page thread's work per frame with the processor slowed down. Works on any build: nothing in the app takes part.
// That time holds everything the thread does and this file's own wrappers: compare the app's own work with `gpu time` (own_ms) in a
// page started with --cpu 4 instead (2026-12-25: here 2.9 -> 4.6 ms, there 24.6 -> 18.3 for the same two builds).
//   node web/tools/count.js <DevTools port> [frames=60] [slowdown=4] [out.json]
//   node web/tools/count.js <DevTools port> install      first, then have the app make its images again (set display.render_scale):
//                                                        the size of a target is known from the view made of it
const [port, frames = 60, rate = 4, out] = process.argv.slice(2);
function install() {
  if (globalThis.__gc) return;
  const C = globalThis.__gc = { on: false, n: {}, by: {} };
  const add = (k, v = 1) => { if (C.on) C.n[k] = (C.n[k] || 0) + v; };
  const pass = (name, k, v = 1) => { if (C.on) { const p = C.by[name] || (C.by[name] = {}); p[k] = (p[k] || 0) + v; } };
  const wrap = (cls, name, f) => {
    const P = globalThis[cls] && globalThis[cls].prototype, old = P && P[name];
    if (old) P[name] = function (...a) { f(this, a); return old.apply(this, a); };
  };
  const wrapRet = (cls, name, f) => {
    const P = globalThis[cls] && globalThis[cls].prototype, old = P && P[name];
    if (old) P[name] = function (...a) { const r = old.apply(this, a); f(this, a, r); return r; };
  };
  const bytes = f => /^(r8|stencil8)/.test(f) ? 1 : /^(rg8|r16|depth16)/.test(f) ? 2 : /^(rgba16|rg32)/.test(f) ? 8 : /^rgba32/.test(f) ? 16
    : /^bc[1-7]/.test(f) ? (/^bc[14]/.test(f) ? 0.5 : 1) : 4;
  const MB = 1 / 1048576, extent = e => Array.isArray(e) ? [e[0], e[1] || 1, e[2] || 1] : [e.width, e.height || 1, e.depthOrArrayLayers || 1];
  const texOf = new WeakMap(), pipe = new WeakMap(), isCompute = new WeakSet();
  wrapRet('GPUTexture', 'createView', (t, a, r) => texOf.set(r, [t, a[0] || {}]));
  wrap('GPUQueue', 'submit', () => add('submits'));
  wrap('GPUQueue', 'writeBuffer', (q, a) => {
    const d = a[2], n = a[4] !== undefined ? a[4] * (ArrayBuffer.isView(d) ? d.BYTES_PER_ELEMENT || 1 : 1) : d.byteLength - (a[3] || 0);
    add('writeBuffer'), add('buffer MB', n * MB);
  });
  wrap('GPUQueue', 'writeTexture', (q, a) => { const e = extent(a[3]); add('writeTexture'), add('texture MB', e[0] * e[1] * e[2] * bytes(a[0].texture.format) * MB); });
  wrap('GPUCommandEncoder', 'copyBufferToBuffer', (c, a) => { add('buffer copies'), add('buffer copy MB', (typeof a[2] === 'object' ? a[4] : a[2] || 0) * MB); });
  wrap('GPUCommandEncoder', 'copyTextureToTexture', (c, a) => { const e = extent(a[2]); add('image copies'), add('image copy MB (read + written)', 2 * e[0] * e[1] * e[2] * bytes(a[0].texture.format) * MB); });
  wrapRet('GPUCommandEncoder', 'beginComputePass', (c, a, r) => { add('compute passes'), isCompute.add(r); });
  wrapRet('GPUCommandEncoder', 'beginRenderPass', (c, a, r) => {
    add('render passes');
    let mb = 0;
    const d = a[0], one = (view, l, s) => {
      const [t, v] = texOf.get(view) || [];
      if (!t) return add('targets of unknown size');
      const m = v.baseMipLevel || 0, px = Math.max(1, t.width >> m) * Math.max(1, t.height >> m) * MB;
      mb += px * bytes(t.format) * ((l === 'load') + (s === 'store'));
    };
    for (const x of d.colorAttachments || []) if (x) one(x.view, x.loadOp, x.storeOp);
    const z = d.depthStencilAttachment;
    if (z) one(z.view, z.depthLoadOp, z.depthStoreOp);
    add('target MB (loads + stores)', mb), pipe.set(r, { mb });
  });
  wrap('GPUComputePassEncoder', 'setPipeline', (p, a) => pipe.set(p, a[0].label || '?'));
  wrap('GPUComputePassEncoder', 'dispatchWorkgroups', (p, a) => {
    const n = a[0] * (a[1] ?? 1) * (a[2] ?? 1), k = pipe.get(p) || '?';
    add('dispatches'), add('groups', n), pass(k, 'dispatches'), pass(k, 'groups', n);
  });
  wrap('GPUComputePassEncoder', 'dispatchWorkgroupsIndirect', p => { add('dispatches'), add('dispatches with a count of the GPU'); pass(pipe.get(p) || '?', 'dispatches'); });
  for (const n of ['draw', 'drawIndexed', 'drawIndirect', 'drawIndexedIndirect']) wrap('GPURenderPassEncoder', n, p => { add('draws'); const q = pipe.get(p); if (q && q.name) pass(q.name, 'draws'); });
  wrap('GPURenderPassEncoder', 'setPipeline', (p, a) => { const q = pipe.get(p); if (q) q.name = a[0].label || '?'; });
}
(async () => {
  const page = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(p => p.type === 'page' && p.url.startsWith('http'));
  const ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((r, x) => { ws.onopen = r; ws.onerror = x; });
  let id = 0; const wait = new Map();
  ws.onmessage = m => { const d = JSON.parse(m.data); if (wait.has(d.id)) wait.get(d.id)(d.result || d), wait.delete(d.id); };
  const send = (method, params = {}) => new Promise(r => { wait.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
  const run = async e => { const r = await send('Runtime.evaluate', { expression: e, returnByValue: true, awaitPromise: true }); if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails).slice(0, 400)); return r.result.value; };
  await run(`(${install})()`);
  if (frames === 'install') process.exit(0);
  const count = async () => JSON.parse(await run(`new Promise(r => { const C = __gc, f0 = Module.frames | 0; C.n = {}, C.by = {}, C.on = true;
    const t = setInterval(() => { const f = (Module.frames | 0) - f0; if (f >= ${frames}) { clearInterval(t), C.on = false, r(JSON.stringify({ f, n: C.n, by: C.by })); } }, 1); })`));
  const c = await count(), per = {};
  for (const [k, v] of Object.entries(c.n)) per[k] = +(v / c.f).toFixed(3);
  await send('Performance.enable', { timeDomain: 'threadTicks' });
  const work = async () => {
    const m = async () => Object.fromEntries((await send('Performance.getMetrics')).metrics.map(x => [x.name, x.value]));
    const a = await m(), f = await run('Module.frames | 0'); await new Promise(r => setTimeout(r, 4000));
    const b = await m(), g = await run('Module.frames | 0');
    return +((b.TaskDuration - a.TaskDuration) * 1000 / Math.max(1, g - f)).toFixed(2);
  };
  per['page thread ms'] = await work();
  await send('Emulation.setCPUThrottlingRate', { rate: +rate }), await new Promise(r => setTimeout(r, 1000));
  // (by the wall: the slowdown is pauses, which the thread's own clock does not count)
  await send('Performance.disable'), await send('Performance.enable', { timeDomain: 'timeTicks' });
  per[`page thread ms at 1/${rate} speed`] = await work();
  await send('Emulation.setCPUThrottlingRate', { rate: 1 });
  const by = Object.entries(c.by).map(([k, v]) => [k, ...['dispatches', 'groups', 'draws'].map(x => +((v[x] || 0) / c.f).toFixed(2))]).sort((a, b) => b[2] - a[2]);
  if (out) require('fs').writeFileSync(out, JSON.stringify({ per, by }, null, 1));
  for (const [k, v] of Object.entries(per)) console.log(`${String(v).padStart(10)}  ${k}`);
  for (const [k, d, g, w] of by.slice(0, 40)) console.log(`${String(d).padStart(6)} dispatches ${String(g).padStart(9)} groups ${String(w).padStart(6)} draws  ${k}`);
  process.exit(0);
})().catch(e => { console.log(e.message); process.exit(1); });
