// ?lab=haze: which line of the haze volume (shaders/sky_ap.comp, the phone's sky_ap_nc) goes wrong on a device.
// The hooks are put on the device before the app starts. Then the app's own dispatch of the volume is copied, with the app's
// own buffers in the same pass, into private targets, by variants of the same WGSL: as it is, writing plain numbers instead
// of half floats, and with one suspected function after another replaced. Every result goes into the log as numbers;
// python web/tools/hazelab.py <log> --ref <a PC's log> gives the verdict. web/MOBILE.md, "The haze lab".
// By hand or over the live link: await hazeLab.run('name of the view'), hazeLab.ramps(), hazeLab.volume('name').
// ?fault=flush|bit|leak|average plays a faulty device on a healthy one (what the lab must find).
export const SCRIPT = `time j2000 1289388420
time pause
observer lat=37.79 lon=-122.50 agl=900
time sun 30
camera az=100 el=-14 fov=60
set clouds.terrain_raster=4
wait settle 8 ground=20 maxs=20
capture day
wait seconds 14
observer lat=33.5635 lon=-91.2891 agl=350
time sun -4
camera az=250 el=8 fov=60
wait 20 frames
capture dusk
wait seconds 14`;

const W = 160, H = 154, D = 96, COLS = 80, ROWS = 90, Z = 32;      // include/sky_ap.glsl
const SLICES = [1, 16, 31].flatMap(z => [z, z + Z, z + 2 * Z]);
const EXTRA = 3;                                                     // slices after the volume's: what the march starts from
const NAMES = i => i >= D ? ['ray', 'span', 'norm'][i - D] : ['light', 'shade', 'air'][Math.floor(i / Z)] + (i % Z);

// fn name_0(params) -> type { : the function's parameters, and the text with `body` put first in it
const inFn = (code, name, body) => {
  const m = code.match(new RegExp(`fn ${name}_\\d+\\(([^{]*?)\\)\\s*(->[^{]*)?\\{`));
  if (!m) throw new Error(`no function ${name}`);
  const p = [...m[1].matchAll(/(\w+) :/g)].map(x => x[1]), at = m.index + m[0].length;
  return code.slice(0, at) + '\n' + body(...p) + '\n' + code.slice(at);
};
const sub = (code, from, to) => { if (!code.match(from)) throw new Error(`no ${from}`); return code.replace(from, to); };
const STORE = /textureStore\(\(skyApImg_0\), \((.*?)\), \((.*)\)\);/g;
const still = c => inFn(c, 'cv2FroxJitter', () => 'return vec3<f32>(0.5f);');       // (the same rays every frame)
// The volume in plain numbers, and what the march starts from in the slices after it
const plain = c => {
  c = still(c).replace(/^.*\bskyApImg_0 :.*$/m, '@binding(0) @group(1) var<storage, read_write> labOut : array<vec4<f32>>;');
  c = c.replace(STORE, (_, at, v) => `{ let q = ${at}; labOut[(q.z * ${ROWS} + q.y) * ${COLS} + q.x] = ${v}; }`);
  c = inFn(c, 'apWrite', (g, z, ...p) => `if (${z} == 31) { labOut[(${D + 2} * ${ROWS} + ${g}.y) * ${COLS} + ${g}.x] = vec4<f32>(${p.at(-1)}, 0.0f, 0.0f); }`);
  return sub(c, /var atmTCl_0 : f32 = [^;]*;/, m => `${m}
    { let q = vec2<i32>(gl_GlobalInvocationID_0.xy); labOut[(${D} * ${ROWS} + q.y) * ${COLS} + q.x] = vec4<f32>(dir_0, atmTCl_0);
      labOut[(${D + 1} * ${ROWS} + q.y) * ${COLS} + q.x] = vec4<f32>(sh_1, L_1, tStart_0); }`);
};
const ret = (name, f) => c => plain(inFn(c, name, (...p) => `return ${f(...p)};`));
export const VARIANTS = {
  same: { tex: true, code: still, says: 'the shader as it is, into a half-float volume of its own' },
  scaled: { tex: true, code: c => still(c).replace(STORE, (m, at, v) => `textureStore(skyApImg_0, ${at}, (${v}) * 64.0f);`), says: 'the same, every value x 64' },
  plain: { code: plain, says: 'the same march, plain 32-bit numbers into a buffer' },
  noNorm: { code: ret('skyApNorm', () => 'vec2<f32>(1.0f)'), says: 'not divided by the air column' },
  noAverage: { code: ret('atmHalfAvg3', (a, b) => `0.5f * (${a} + ${b})`), says: 'a step\'s air: the mean of its ends' },
  noEarthShadow: { code: ret('earthShadowSpan', () => 'vec2<f32>(1.0e30f, -1.0e30f)'), says: 'no shadow of the Earth' },
  noPsi: { code: ret('cv2SkyPsiAt', () => 'vec3<f32>(0.01f)'), says: 'multiple scattering: one number' },
  noStepAttn: { code: ret('atmStepAttn', (...p) => `vec4<f32>(exp(-(${p[13]} * (${p[6]}.x + ${p[11]}.x) + vec3<f32>(${p[14]} * 1.1f * (${p[6]}.y + ${p[11]}.y)) + ${p[12]})), 0.2f)`), says: 'a step\'s light: its middle' },
  noSunCols: { code: ret('sunPathCols', () => 'vec2<f32>(16000.0f, 2400.0f)'), says: 'the Sun\'s way through the air: one number' },
  noOzone: { code: ret('atmOzoneTau', () => 'vec3<f32>(0.0f)'), says: 'no ozone' },
  oneStep: { code: c => plain(sub(c, /var nSub_0 : i32 = [^;]*;/, 'var nSub_0 : i32 = i32(1);')), says: 'one step a slice' },
  evenSlices: { code: ret('skyApSliceInvU', s => `${s} / 31.0f`), says: 'slices at even distances' },
};
// What a faulty device might do, played on a healthy one.
const FAULTS = {
  flush: c => c.replace(STORE, (_, at, v) => `{ let v = ${v}; textureStore(skyApImg_0, ${at}, select(v, vec4<f32>(0.0f), abs(v) < vec4<f32>(6.1035e-5f))); }`),
  bit: c => c.replace(STORE, (_, at, v) => `{ let v = ${v}; textureStore(skyApImg_0, ${at}, v * (1.0f + 0.1f * vec4<f32>((bitcast<vec4<u32>>(v) >> vec4<u32>(13u)) & vec4<u32>(1u)))); }`),
  average: c => inFn(c, 'atmHalfAvg3', (a, b, dh) => `if ((bitcast<u32>(${b}.x) & 4096u) != 0u) { return ${b}; }`),
  leak: c => c,
};

// had: a page that has run for a while (the live link's probe object): the shaders and pipelines made before the hooks.
export default (device, log, had) => {
  const fault = window.hazeFault ?? (new URLSearchParams(location.search).get('fault') || '');
  const say = s => log(`HAZE ${s}`), U = GPUBufferUsage, T = GPUTextureUsage;
  const made = device.createShaderModule.bind(device), texture = device.createTexture.bind(device);
  const codes = new WeakMap(), pipes = new WeakMap();
  const faulty = c => !FAULTS[fault] || fault === 'average' && !/fn atmHalfAvg3/.test(c) ? c : FAULTS[fault](c);
  let real = null, volume = null, jobs = [], sent = [];
  device.createShaderModule = d => {
    const haze = /\bskyApImg_0 : texture_storage_3d/.test(d.code || ''), code = haze ? faulty(d.code) : d.code;
    const m = made({ ...d, code });
    if (haze) codes.set(m, d.code);
    return m;
  };
  const layout = device.createPipelineLayout.bind(device);
  const known = (p, d) => { if (codes.has(d.compute.module)) pipes.set(p, { code: codes.get(d.compute.module), groups: [0, 1, 2, 3].map(i => p.getBindGroupLayout(i)), constants: d.compute.constants }); return p; };
  for (const m of had?.modules || []) if (/\bskyApImg_0 : texture_storage_3d/.test(m.code || '')) codes.set(m.module, m.code);
  for (const { desc, pipeline } of had?.pipelines || []) if (desc.compute) Promise.resolve(pipeline).then(p => known(p, desc)).catch(() => {});
  const now = device.createComputePipeline.bind(device), later = device.createComputePipelineAsync.bind(device);
  device.createComputePipeline = d => known(now(d), d);
  device.createComputePipelineAsync = d => later(d).then(p => known(p, d));
  device.createTexture = d => {
    const t = texture(d), s = d.size, a = Array.isArray(s) ? s : [s.width, s.height, s.depthOrArrayLayers];
    if (d.dimension === '3d' && d.format === 'rgba16float' && a[0] === W && a[1] === H && a[2] === D) volume = new WeakRef(t);
    return t;
  };
  // The pass's state, so that a copy of the dispatch can go in after it and leave everything as it was
  const P = GPUComputePassEncoder.prototype, state = new WeakMap(), of = p => { let s = state.get(p); if (!s) state.set(p, s = { groups: [] }); return s; };
  const { setPipeline, setBindGroup, dispatchWorkgroups } = P;
  P.setPipeline = function (p) { of(this).pipe = p; return setPipeline.call(this, p); };
  P.setBindGroup = function (i, g, o, at, n) {
    of(this).groups[i] = [g, o === undefined ? [] : at === undefined ? [...o] : [...o.subarray(at, at + n)]];
    return at === undefined ? o === undefined ? setBindGroup.call(this, i, g) : setBindGroup.call(this, i, g, o) : setBindGroup.call(this, i, g, o, at, n);
  };
  P.dispatchWorkgroups = function (x, y = 1, z = 1) {
    dispatchWorkgroups.call(this, x, y, z);
    const s = of(this), r = s.pipe && pipes.get(s.pipe);
    if (!r) return;
    real = r;
    if (!jobs.length) return;
    const [g, o] = s.groups[1];
    for (const j of jobs.splice(0, 3)) {           // (three copies a frame: a phone needs 45 ms for each)
      if (j.pipe) {
        setPipeline.call(this, j.pipe), setBindGroup.call(this, 1, j.group);
        for (const i of [0, 2, 3]) if (s.groups[i]) setBindGroup.call(this, i, ...s.groups[i]);
        dispatchWorkgroups.call(this, x, y, 1);
      }
      sent.push(j);
    }
    setPipeline.call(this, s.pipe), setBindGroup.call(this, 1, g, o);
  };
  const submit = device.queue.submit.bind(device.queue);
  device.queue.submit = b => { submit(b); for (const j of sent.splice(0)) j.done(); };

  // ---- reading
  const kept = new Map();
  const pipe = async (key, code, entries) => {
    if (!kept.has(key)) {
      const l = device.createBindGroupLayout({ entries: entries.map((e, binding) => ({ binding, visibility: GPUShaderStage.COMPUTE, ...e })) });
      kept.set(key, { l, p: await later({ layout: layout({ bindGroupLayouts: [l] }), compute: { module: made({ code }), entryPoint: 'main' } }) });
    }
    return kept.get(key);
  };
  const compute = async (k, res, groups, out, bytes) => {
    const e = device.createCommandEncoder(), c = e.beginComputePass();
    setPipeline.call(c, k.p), setBindGroup.call(c, 0, device.createBindGroup({ layout: k.l, entries: res.map((resource, binding) => ({ binding, resource })) }));
    dispatchWorkgroups.call(c, ...groups), c.end();
    if (!out) return submit([e.finish()]);
    const back = device.createBuffer({ size: bytes, usage: U.MAP_READ | U.COPY_DST });
    e.copyBufferToBuffer(out, 0, back, 0, bytes), submit([e.finish()]);
    await back.mapAsync(GPUMapMode.READ);
    const f = new Float32Array(back.getMappedRange().slice(0));
    back.destroy();
    return f;
  };
  const SAMPLER = { magFilter: 'linear', minFilter: 'linear', mipmapFilter: 'linear', addressModeU: 'repeat' };
  const leak = fault === 'leak' ? ` + 0.004 * textureLoad(t, vec3<i32>(vec2<i32>(id.xy), min(z + 1, ${D - 1})), 0)` : '';
  // The volume's slices as numbers: by textureLoad, or through a filtering sampler at the texels' own centres
  const slices = async (t, filter) => {
    const k = await pipe('read' + filter, `@group(0) @binding(0) var t : texture_3d<f32>; @group(0) @binding(1) var<storage, read_write> o : array<vec4<f32>>;
      @group(0) @binding(2) var s : sampler;
      @compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id : vec3<u32>) {
        if (id.x >= ${COLS}u || id.y >= ${ROWS}u) { return; }
        var zs = array<i32, 9>(${SLICES}); let z = zs[id.z];
        o[(id.z * ${ROWS}u + id.y) * ${COLS}u + id.x] = ${filter ? `textureSampleLevel(t, s, (vec3<f32>(vec2<f32>(id.xy), f32(z)) + 0.5) / vec3<f32>(${W}.0, ${H}.0, ${D}.0), 0.0)${leak}`
        : 'textureLoad(t, vec3<i32>(vec2<i32>(id.xy), z), 0) + 0.0 * textureSampleLevel(t, s, vec3<f32>(0.5), 0.0)'}; }`,
    [{ texture: { sampleType: 'float', viewDimension: '3d' } }, { buffer: { type: 'storage' } }, { sampler: { type: 'filtering' } }]);
    const bytes = SLICES.length * COLS * ROWS * 16, out = device.createBuffer({ size: bytes, usage: U.STORAGE | U.COPY_SRC });
    const f = await compute(k, [t.createView({ dimension: '3d' }), { buffer: out }, device.createSampler(SAMPLER)], [COLS / 8, Math.ceil(ROWS / 8), SLICES.length], out, bytes);
    out.destroy();
    return f;
  };
  const sliceOf = (f, i) => f.subarray(i * COLS * ROWS * 4, (i + 1) * COLS * ROWS * 4);
  // How uneven: a tile against the mean of its two neighbours, of its own size; the median over the tiles, a channel each
  const rough = f => [0, 1, 2, 3].map(c => {
    const r = [];
    for (let y = 1; y < ROWS - 1; y++) for (let x = 1; x < COLS - 1; x++) for (const s of [1, COLS]) {
      const i = y * COLS + x, a = f[(i - s) * 4 + c], b = f[i * 4 + c], d = f[(i + s) * 4 + c], m = (Math.abs(a) + 2 * Math.abs(b) + Math.abs(d)) / 4;
      if (m > 0) r.push(Math.abs(a - 2 * b + d) / 2 / m);
    }
    r.sort((a, b) => a - b);
    return r.length ? +r[r.length >> 1].toPrecision(2) : 0;
  });
  const bad = f => { let n = 0; for (const v of f) if (!Number.isFinite(v)) n++; return n; };
  // Numbers into the log: 16 bits of each (12 of the fraction are more than a half float has), bytes of one kind together
  const pack = async f => {
    const w = new Uint32Array(f.buffer, f.byteOffset, f.length), n = f.length, b = new Uint8Array(n * 3);
    for (let i = 0; i < n; i++) b[i] = w[i] >>> 24, b[n + i] = w[i] >>> 16, b[2 * n + i] = w[i] >>> 8;
    const z = new Uint8Array(await new Response(new Blob([b]).stream().pipeThrough(new CompressionStream('deflate'))).arrayBuffer());
    let s = '';
    for (let i = 0; i < z.length; i += 8192) s += String.fromCharCode(...z.subarray(i, i + 8192));
    return btoa(s);
  };
  const report = async (at, what, ids, f) => {
    for (let i = 0; i < ids.length; i++) {
      const s = sliceOf(f, i), n = bad(s), mean = [0, 1, 2, 3].map(c => { let m = 0; for (let k = c; k < s.length; k += 4) m += s[k]; return +(m / (s.length / 4)).toPrecision(3); });
      say(`${at} ${what} ${NAMES(ids[i])}: uneven ${rough(s).join(' ')} mean ${mean.join(' ')}${n ? ` NO NUMBER ${n}` : ''}`);
    }
    for (let i = 0; i < ids.length; i++) if (what === 'volume' || what === 'plain' || ids[i] % Z === 31) log(`HAZEDATA ${at} ${what} ${NAMES(ids[i])} ${await pack(sliceOf(f, i))}`);
  };

  // ---- the app's own volume, and copies of its dispatch
  const variant = new Map();
  const build = async name => {
    if (variant.has(name)) return variant.get(name);
    const v = VARIANTS[name], groups = [...real.groups], usage = GPUShaderStage.COMPUTE;
    if (!v.tex) groups[1] = device.createBindGroupLayout({ entries: [{ binding: 0, visibility: usage, buffer: { type: 'storage' } }] });
    device.pushErrorScope('validation');
    const t0 = performance.now();
    let p = null, why = '';
    try { p = await later({ layout: layout({ bindGroupLayouts: groups }), compute: { module: made({ code: faulty(v.code(real.code)), label: `haze ${name}` }), entryPoint: 'main', constants: real.constants } }); } catch (e) { why = e.message; }
    const e = await device.popErrorScope();
    if (!p || e) { say(`variant ${name} did not build: ${(why || e.message).slice(0, 600)}`); variant.set(name, null); return null; }
    const r = { p, l: groups[1], ms: Math.round(performance.now() - t0) };
    variant.set(name, r);
    return r;
  };
  const after = job => new Promise((done, x) => {
    const late = setTimeout(() => { jobs = jobs.filter(j => j !== job); x(new Error('the app does not draw its haze volume')); }, 25000);
    job.done = () => { clearTimeout(late); done(); };
    jobs.push(job);
  });
  const replay = async (at, name) => {
    const v = await build(name);
    if (!v) return;
    const ids = [...SLICES, ...(VARIANTS[name].tex ? [] : [D, D + 1, D + 2])], one = COLS * ROWS * 16;
    if (VARIANTS[name].tex) {
      const t = texture({ size: [W, H, D], dimension: '3d', format: 'rgba16float', usage: T.STORAGE_BINDING | T.TEXTURE_BINDING });
      await after({ pipe: v.p, group: device.createBindGroup({ layout: v.l, entries: [{ binding: 0, resource: t.createView({ dimension: '3d' }) }] }) });
      const f = await slices(t, false);
      if (name === 'same') await sampled(at, t, f);
      await report(at, name, ids, f);
      t.destroy();
      return;
    }
    const out = device.createBuffer({ size: (D + EXTRA) * one, usage: U.STORAGE | U.COPY_SRC }), back = device.createBuffer({ size: ids.length * one, usage: U.MAP_READ | U.COPY_DST });
    await after({ pipe: v.p, group: device.createBindGroup({ layout: v.l, entries: [{ binding: 0, resource: { buffer: out } }] }) });
    const e = device.createCommandEncoder();
    ids.forEach((z, i) => e.copyBufferToBuffer(out, z * one, back, i * one, one));
    submit([e.finish()]);
    await back.mapAsync(GPUMapMode.READ);
    const f = new Float32Array(back.getMappedRange().slice(0));
    out.destroy(), back.destroy();
    await report(at, name, ids, f);
  };
  // The sampler at the texels' own centres must give the texels
  const sampled = async (at, t, f) => {
    const g = await slices(t, true);
    SLICES.forEach((z, i) => {
      const a = sliceOf(f, i), b = sliceOf(g, i), off = [0, 1, 2, 3].map(c => { let m = 0; for (let k = c; k < a.length; k += 4) m = Math.max(m, Math.abs(a[k] - b[k]) / Math.max(Math.abs(a[k]), 1e-7)); return +m.toPrecision(2); });
      say(`${at} sampler ${NAMES(z)}: off by at most ${off.join(' ')} of the texel`);
    });
  };
  const readVolume = async at => {
    const t = volume && volume.deref();
    if (!t) return say(`${at} volume: not seen (made before the lab)`);
    await after({});
    await report(at, 'volume', SLICES, await slices(t, false));
  };
  // Known numbers through a volume of the same make: all 31,744 half floats there are, and the plane's edge.
  const ramps = async () => {
    const t = texture({ size: [W, H, D], dimension: '3d', format: 'rgba16float', usage: T.STORAGE_BINDING | T.TEXTURE_BINDING });
    const value = `fn half(i : u32) -> f32 { return unpack2x16float(i % 31744u).x; }
      fn want(p : vec3<u32>) -> vec4<f32> { let i = (p.y * ${W}u + p.x) * 4u + p.z * 7u;
        if (p.z == 40u) { return vec4<f32>(1.0); } if (p.z == 41u) { return vec4<f32>(600.0); }
        if (p.z > 60u) { let e = exp2(-27.0 + 37.0 * f32(p.y * ${W}u + p.x) / ${W * H}.0); return vec4<f32>(e, 3.0 * e, 0.1 * e, 7.0 * e); }
        return vec4<f32>(half(i), half(i + 1u), half(i + 2u), half(i + 3u)); }`;
    const write = `${value}\n@group(0) @binding(0) var skyApImg_0 : texture_storage_3d<rgba16float, write>;
      @compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id : vec3<u32>) {
        textureStore((skyApImg_0), (vec3<i32>(id)), (want(id))); }`;
    await compute(await pipe('ramp', faulty(write), [{ storageTexture: { access: 'write-only', format: 'rgba16float', viewDimension: '3d' } }]), [t.createView({ dimension: '3d' })], [W / 8, Math.ceil(H / 8), D]);
    // Per kind: texels that came back wrong, the first of them, what was wanted and what was there
    const check = (name, z0, z1, get, tol) => [name, `for (var z = ${z0}u; z < ${z1}u; z++) { let p = vec3<u32>(id.xy, z); let w = want(p); let g = ${get}; for (var c = 0; c < 4; c++) {
        let e = abs(g[c] - w[c]); if (!(e <= ${tol})) { if (atomicAdd(&n[k], 1u) == 0u) { o[k] = vec4<f32>(w[c], g[c], f32(p.x), f32(p.z)); } } } } k++;`];
    const load = 'textureLoad(t, vec3<i32>(p), 0)', centre = `textureSampleLevel(t, s, (vec3<f32>(p) + 0.5) / vec3<f32>(${W}.0, ${H}.0, ${D}.0), 0.0)${leak.replace('id.xy', 'p.xy').replace(/\bz\b/g, 'i32(z)')}`;
    const step = 'max(abs(w[c]) * 0.00098, 6.0e-8)';
    const checks = [check('every half float, loaded', 0, 40, load, 0), check('every half float, sampled', 0, 39, centre, 'max(abs(w[c]) * 0.01, 1.2e-7)'),
      check('smallest half floats, loaded', 0, 40, `select(w, ${load}, abs(w) < vec4<f32>(6.1035e-5))`, 0), check('1e-8 to 1e3, loaded', 61, 96, load, step), check('plane edge (1 beside 600), sampled', 40, 42, centre, 'w[c] * 0.0011'),
      check('halfway to the next plane, sampled', 40, 41, `textureSampleLevel(t, s, (vec3<f32>(p) + vec3<f32>(0.5, 0.5, 1.0)) / vec3<f32>(${W}.0, ${H}.0, ${D}.0), 0.0) - 299.5`, 3)];
    const k = await pipe('check', `${value}
      @group(0) @binding(0) var t : texture_3d<f32>; @group(0) @binding(1) var s : sampler;
      struct R { o : array<vec4<f32>, 8>, n : array<atomic<u32>, 8> }; @group(0) @binding(2) var<storage, read_write> r : R;
      @compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id : vec3<u32>) { if (id.y >= ${H}u) { return; } var k = 0; ${checks.map(c => c[1]).join('\n').replace(/&n\[/g, '&r.n[').replace(/ o\[k\]/g, ' r.o[k]')} }`,
    [{ texture: { sampleType: 'float', viewDimension: '3d' } }, { sampler: { type: 'filtering' } }, { buffer: { type: 'storage' } }]);
    const out = device.createBuffer({ size: 160, usage: U.STORAGE | U.COPY_SRC });
    const f = await compute(k, [t.createView({ dimension: '3d' }), device.createSampler(SAMPLER), { buffer: out }], [W / 8, Math.ceil(H / 8), 1], out, 160), n = new Uint32Array(f.buffer);
    checks.forEach(([name], i) => say(`ramp ${name}: ${n[32 + i] ? `WRONG ${n[32 + i]}, one of them: wanted ${f[i * 4]}, got ${f[i * 4 + 1]} (column ${f[i * 4 + 2]}, slice ${f[i * 4 + 3]})` : 'ok'}`));
    t.destroy(), out.destroy();
  };
  const run = async (at, names = Object.keys(VARIANTS)) => {
    const t0 = performance.now(), part = async (what, f) => { try { await f(); } catch (e) { say(`${at} ${what}: FAILED ${e.message}`); } };
    say(`${at} start: ${device.adapterInfo?.vendor || ''} ${device.adapterInfo?.architecture || ''}, screen ${innerWidth}x${innerHeight}@${devicePixelRatio}${fault ? `, played fault: ${fault}` : ''}`);
    if (!real) await part('dispatch', () => after({}));
    await part('volume', () => readVolume(at));
    if (real) {
      for (const n of names) await build(n);       // (one after another: each is as large as the app's own)
      say(`${at} variants: ${names.map(n => `${n} ${variant.get(n)?.ms ?? 'none'}`).join(', ')} ms to build`);
      await Promise.all(names.map(n => part(n, () => replay(at, n))));
    }
    say(`${at} done in ${((performance.now() - t0) / 1000).toFixed(1)} s`);
  };
  const lab = {
    say: f => { log = f; },
    ramps: () => ramps().catch(e => say(`ramp: FAILED ${e.message}`)), run, volume: readVolume, variants: VARIANTS, code: () => real?.code,
    watch: async FS => {
      await lab.ramps();
      for (const [, at] of SCRIPT.matchAll(/^capture (\S+)/gm)) {
        while (!FS.analyzePath(`/run/out/captures/${at}.json`).exists) await new Promise(r => setTimeout(r, 100));
        await run(at);
      }
      say('all done');
    },
  };
  return window.hazeLab = lab;
};
