// ?earthtest=1: where the ground is lost on a device. The app goes through the views in SCRIPT by itself; at each one this
// reads a few texels of every texture on the way from the elevation to the picture, the way a shader reads them, and logs one
// line per link: ok, or what is there and what a PC had there (earthtest.json; ?earthtest=save prints a new one). A small
// picture of each view goes into the log too: python web/tools/earthtest.py <log>. web/MOBILE.md, "The ground".
const VIEW = 'time pause\nobserver lat=37.79 lon=-122.50 agl=900\ntime sun 30\ncamera az=100 el=-14 fov=60\nset clouds.terrain_raster=4\n';
export const SCRIPT = `time j2000 1289388420
time pause
observer lat=33.5635 lon=-91.2891 agl=350
camera az=3.2 el=-5 fov=60
wait 6 frames
capture opening
wait seconds 3
${VIEW}wait 14 frames
wait settle 8 ground=20 maxs=20
capture day
wait seconds 3
set clouds.terrain_raster=0
wait 14 frames
capture day_march
wait seconds 3
set clouds.terrain_raster=4
knockout +terrain_march
wait 14 frames
capture day_flat
wait seconds 3
knockout none
preset Planetarium
observer lat=42 lon=12 alt=500000
time sun 20
camera az=0 el=-35 fov=70
wait 20 frames
capture orbit
wait seconds 3
preset Potato
${VIEW}wait 10 frames
capture day_potato
wait 60 frames maxs=20
wait seconds 6`;

// Which textures, by what they are made of. n = the nth of that kind in the order they were made. net = streamed, so
// only DIFFERS where its means are further from the PC's than 0.3 of the spread there (else WRONG, from 0.05).
// drawn: as large as a part of the screen. SCREEN: the sky pass's two outputs and what sky_taa.comp makes of them, all of one size and made one after the other.
const LINKS = [
  { name: 'elevation', format: 'r8unorm', size: [7500, 3750], at: ['opening'] },
  { name: 'water map', format: 'rg8unorm', size: [4096, 2048], at: ['opening'] },
  { name: 'day map', format: 'bc7-rgba-unorm-srgb', size: [4096, 2048], n: 0, at: ['opening'] },
  { name: 'night map', format: 'bc7-rgba-unorm-srgb', size: [4096, 2048], n: 1, at: ['opening'] },
  { name: 'elevation tiles', format: 'r32float', size: [1536, 1536], at: ['day'], net: true },
  { name: 'pictures of the ground', format: 'bc7-rgba-unorm-srgb', size: [2048, 2048], at: ['day'], net: true },
  { name: 'height clipmap', format: 'r32float', size: [1024, 1024], at: ['day', 'orbit'], net: true, from: 2 },   // (from 900 m the two finest layers may be another view's: not in use)
  { name: 'slope clipmap', format: 'rgba16float', size: [1024, 1024], at: ['day', 'orbit'], net: true },
  { name: 'raster', format: 'r32float', drawn: true, at: ['opening', 'day', 'orbit'], net: true },
  { name: 'scene depth', format: 'rg32float', drawn: true, at: ['opening', 'day', 'orbit'], net: true },
];
const SCREEN = ['sky colour', 'sky depth', 'history colour', 'history depth', 'history colour 2', 'history depth 2'];
const STAGES = ['', 'eye height', 'way to the ground', 'air', 'city glow, airglow', 'ground, sea', 'half-size composite', 'exposure', 'Milky Way, moonlight', 'Sun, Moon, lens', 'sunlit ground black'];   // SKY_STAGE, sat_sky.frag
const G = 24;       // texels read each way

export default (device, log) => {
  const all = [], made = device.createTexture.bind(device);
  device.createTexture = d => {
    const t = made(d), s = d.size, [w, h = 1, n = 1] = Array.isArray(s) ? s : [s.width, s.height, s.depthOrArrayLayers];
    if (d.usage & GPUTextureUsage.TEXTURE_BINDING && (d.sampleCount || 1) === 1 && w >= 64) {
      const r = { t: new WeakRef(t), id: all.length, format: d.format, w, h, n, dim: d.dimension || '2d', usage: d.usage };
      all.push(r);
      const kill = t.destroy.bind(t);
      t.destroy = () => { r.t = null; kill(); };
    }
    return t;
  };
  const pipes = new Map();
  const pipeline = async (kind, part) => {
    const key = kind + part;
    if (pipes.has(key)) return pipes.get(key);
    const type = { '2d': 'texture_2d_array<f32>', '3d': 'texture_3d<f32>', depth: 'texture_depth_2d_array' }[kind];
    const load = kind === '3d' ? 'textureLoad(t, vec3<u32>(p, l), 0)' : kind === 'depth' ? 'vec4<f32>(textureLoad(t, p, l, 0))' : 'textureLoad(t, p, l, 0)';
    const module = device.createShaderModule({ code: `@group(0) @binding(0) var t : ${type};
      @group(0) @binding(1) var<storage, read_write> o : array<vec4<u32>>;
      override part = 1u;
      @compute @workgroup_size(${G}, ${G}) fn main(@builtin(global_invocation_id) id : vec3<u32>) {
        let s = textureDimensions(t).xy; let l = id.z; let p = ((2u * id.xy + 1u) * s) / ${2 * G}u / part;
        o[(id.z * ${G}u + id.y) * ${G}u + id.x] = bitcast<vec4<u32>>(${load}); }` });
    const layout = device.createBindGroupLayout({ entries: [
      { binding: 0, visibility: GPUShaderStage.COMPUTE, texture: { sampleType: kind === 'depth' ? 'depth' : 'unfilterable-float', viewDimension: kind === '3d' ? '3d' : '2d-array' } },
      { binding: 1, visibility: GPUShaderStage.COMPUTE, buffer: { type: 'storage' } }] });
    const p = await device.createComputePipelineAsync({ layout: device.createPipelineLayout({ bindGroupLayouts: [layout] }), compute: { module, entryPoint: 'main', constants: { part } } });
    pipes.set(key, { p, layout });
    return pipes.get(key);
  };
  // Per layer and channel: least, mean, greatest of the finite ones; and how many are none, or nought in every channel.
  // part: only the top left 1 / part of it each way (the sky is drawn smaller than its image).
  const read = async (r, part = 1) => {
    const t = r.t && r.t.deref();
    if (!t) return null;
    const depth = r.format.startsWith('depth'), kind = depth ? 'depth' : r.dim === '3d' ? '3d' : '2d';
    const { p, layout } = await pipeline(kind, part), bytes = G * G * 16 * r.n;
    const out = device.createBuffer({ size: bytes, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC });
    const back = device.createBuffer({ size: bytes, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
    const e = device.createCommandEncoder(), c = e.beginComputePass();
    c.setPipeline(p);
    c.setBindGroup(0, device.createBindGroup({ layout, entries: [{ binding: 0, resource: t.createView({ dimension: kind === '3d' ? '3d' : '2d-array', mipLevelCount: 1, aspect: depth ? 'depth-only' : 'all' }) },
      { binding: 1, resource: { buffer: out } }] }));
    c.dispatchWorkgroups(1, 1, r.n), c.end(), e.copyBufferToBuffer(out, 0, back, 0, bytes);
    device.queue.submit([e.finish()]);
    await back.mapAsync(GPUMapMode.READ);
    const f = new Float32Array(back.getMappedRange().slice(0)), res = [];
    out.destroy(), back.destroy();
    for (let l = 0; l < r.n; l++) {
      const lo = [1e38, 1e38, 1e38, 1e38], hi = lo.map(v => -v), sum = [0, 0, 0, 0];
      let none = 0, nought = 0;
      const stages = {};
      for (let i = 0; i < G * G; i++) {
        const v = f.subarray((l * G * G + i) * 4, (l * G * G + i) * 4 + 4);
        if (![...v].every(Number.isFinite)) { none++; continue; }
        if (!v[0] && !v[1] && !v[2]) nought++;
        if (v[3] >= 2) stages[Math.round(v[3]) - 1] = (stages[Math.round(v[3]) - 1] || 0) + 1;
        for (let k = 0; k < 4; k++) lo[k] = Math.min(lo[k], v[k]), hi[k] = Math.max(hi[k], v[k]), sum[k] += v[k];
      }
      const ch = /^(r8|r16|r32|depth)/.test(r.format) ? 1 : /^rg(8|16|32)/.test(r.format) ? 2 : 4, m = Math.max(1, G * G - none), n3 = v => +v.toPrecision(3);
      res.push({ lo: lo.slice(0, ch).map(n3), mean: sum.slice(0, ch).map(s => n3(s / m)), hi: hi.slice(0, ch).map(n3), none, nought, stages });
    }
    return res;
  };
  const find = k => all.filter(r => r.t && r.format === k.format && (k.size ? r.w === k.size[0] && r.h === k.size[1] : r.usage === 31 && r.n === 1 && !screen().includes(r)))[k.n || 0];
  const text = s => `${s.lo}..${s.hi} mean ${s.mean}${s.none ? `, ${s.none} of ${G * G} no number` : ''}${s.nought ? `, ${s.nought} nought` : ''}`;
  const screen = () => {
    const i = all.findIndex((r, i) => r.t && r.format === 'r32float' && r.usage & GPUTextureUsage.RENDER_ATTACHMENT && i && all[i - 1].t && all[i - 1].format === 'rgba16float' && all[i - 1].w === r.w && all[i - 1].h === r.h);
    return i < 0 ? [] : all.slice(i - 1, i + 5);
  };
  const probeScreen = async at => {
    const s = screen();
    if (!s.length) log(`EARTH ${at} screen: MISSING`);
    const got = await Promise.all(s.map((r, i) => read(r, i < 2 ? 3 : 1).catch(e => (log(`EARTH ${at} ${SCREEN[i]}: UNREADABLE ${e.message}`), []))));
    for (let i = 0; i < s.length; i++) {
      const [x] = got[i] || [];
      if (!x) continue;
      const st = i ? [] : Object.entries(x.stages).map(([k, n]) => `${n} pixels lost in: ${STAGES[k] || k}`);
      log(`EARTH ${at} ${SCREEN[i]} (${s[i].format} ${s[i].w}x${s[i].h}): ${x.none || x.nought > 0.95 * G * G || st.length ? 'WRONG' : 'ok'} ${text(x)}${st.length ? '; ' + st.join(', ') : ''}`);
    }
  };
  // The sky pass's target combination and sky_taa.comp's two writes, with nothing in them: does this device keep them at all.
  const targets = async () => {
    const U = GPUTextureUsage, mk = (format, usage) => { const t = made({ size: [64, 64], format, usage }); return { t: { deref: () => t }, format, w: 64, h: 64, n: 1, dim: '2d' }; };
    const say = async (name, rs) => {
      const got = [];
      for (const r of rs) got.push((await read(r))[0]);
      const ok = got[0].lo.concat(got[0].hi).every((v, i) => Math.abs(v - [0.25, 0.5, 0.75, 1][i % 4]) < 0.01) && Math.abs(got[1].lo[0] - 0.3) < 1e-4 && Math.abs(got[1].hi[0] - 0.3) < 1e-4;
      log(`EARTH device ${name}: ${ok ? 'ok' : `WRONG ${got.map(text).join(' / ')}`}`);
    };
    const stencil = made({ size: [64, 64], format: 'stencil8', usage: U.RENDER_ATTACHMENT });
    for (const spare of [false, true]) {
      const module = device.createShaderModule({ code: `struct O { @location(0) c : vec4<f32>, @location(1) d : f32${spare ? ', @location(7) z : f32' : ''} }
        @vertex fn vs(@builtin(vertex_index) i : u32) -> @builtin(position) vec4<f32> { return vec4<f32>(f32(i & 1u) * 4.0 - 1.0, f32(i >> 1u) * 4.0 - 1.0, 0.0, 1.0); }
        @fragment fn fs() -> O { return O(vec4<f32>(0.25, 0.5, 0.75, 1.0), 0.3${spare ? ', 0.9' : ''}); }` });
      const c = mk('rgba16float', U.RENDER_ATTACHMENT | U.TEXTURE_BINDING), d = mk('r32float', U.RENDER_ATTACHMENT | U.TEXTURE_BINDING);
      const face = { compare: 'equal', passOp: 'keep' };
      const p = await device.createRenderPipelineAsync({ layout: 'auto', vertex: { module, entryPoint: 'vs' }, fragment: { module, entryPoint: 'fs', targets: [{ format: 'rgba16float' }, { format: 'r32float' }] },
        depthStencil: { format: 'stencil8', stencilFront: face, stencilBack: face } });
      const e = device.createCommandEncoder(), at = x => ({ view: x.t.deref().createView(), loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 0, 0] });
      const r = e.beginRenderPass({ colorAttachments: [at(c), at(d)], depthStencilAttachment: { view: stencil.createView(), stencilLoadOp: 'clear', stencilStoreOp: 'store', stencilClearValue: 1 } });
      r.setPipeline(p), r.setStencilReference(1), r.draw(3), r.end();
      device.queue.submit([e.finish()]);
      await say(`sky's targets${spare ? ' with an output that has no target' : ''}`, [c, d]);
    }
    const c = mk('rgba16float', U.STORAGE_BINDING | U.TEXTURE_BINDING), d = mk('rg32float', U.STORAGE_BINDING | U.TEXTURE_BINDING);
    const p = await device.createComputePipelineAsync({ layout: 'auto', compute: { entryPoint: 'main', module: device.createShaderModule({ code: `@group(0) @binding(0) var c : texture_storage_2d<rgba16float, write>;
      @group(0) @binding(1) var d : texture_storage_2d<rg32float, write>;
      @compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) i : vec3<u32>) { textureStore(c, i.xy, vec4<f32>(0.25, 0.5, 0.75, 1.0)); textureStore(d, i.xy, vec4<f32>(0.3)); }` }) } });
    const e = device.createCommandEncoder(), r = e.beginComputePass();
    r.setPipeline(p), r.setBindGroup(0, device.createBindGroup({ layout: p.getBindGroupLayout(0), entries: [c, d].map((x, binding) => ({ binding, resource: x.t.deref().createView() })) }));
    r.dispatchWorkgroups(8, 8), r.end(), device.queue.submit([e.finish()]);
    await say("history's writes", [c, d]);
  };
  let want = null;
  const saved = {}, save = new URLSearchParams(location.search).get('earthtest') === 'save';
  const probe = async at => {
    want ||= await fetch('earthtest.json').then(r => r.json()).catch(() => ({}));
    if (save) for (const r of all) if (r.t && r.t.deref()) log(`EARTH ${at} texture ${r.id} ${r.format} ${r.w}x${r.h}x${r.n} ${r.dim} usage ${r.usage}`);
    await Promise.all(LINKS.filter(k => k.at.includes(at)).map(async k => {
      const r = find(k), id = `${at}/${k.name}`;
      if (!r) return log(`EARTH ${at} ${k.name}: MISSING`);
      let s; try { s = await read(r); } catch (e) { return log(`EARTH ${at} ${k.name}: UNREADABLE ${e.message}`); }
      saved[id] = s.map(x => [x.lo, x.mean, x.hi, x.nought]);
      const w = want[id], bad = [];
      s.forEach((x, l) => {
        if (l < (k.from || 0)) return;
        const p = w && w[l], off = p && x.mean.some((m, c) => Math.abs(m - p[1][c]) > (k.net ? 0.3 : 0.05) * (p[2][c] - p[0][c]) + 0.01);
        const lost = p && x.nought > p[3] + G * G / 4;
        if (x.none || off || lost) bad.push(`layer ${l}: ${text(x)}${p ? ` (PC ${p[0]}..${p[2]} mean ${p[1]}, ${p[3]} nought)` : ''}`);
      });
      log(`EARTH ${at} ${k.name} (${r.format} ${r.w}x${r.h}x${r.n}): ${bad.length ? `${k.net ? 'DIFFERS' : 'WRONG'} in ${bad.length} of ${s.length}: ${bad.slice(0, 5).join('; ')}` : w ? 'ok' : text(s[0])}`);
    }));
  };
  // What a view looks like: its light in 6 x 10 parts, and a picture of 270 pixels across.
  const picture = async (at, png) => {
    const m = await createImageBitmap(new Blob([png], { type: 'image/png' })), w = 270, h = Math.round(w * m.height / m.width);
    const c = new OffscreenCanvas(w, h), g = c.getContext('2d', { willReadFrequently: true });
    g.drawImage(m, 0, 0, w, h);
    const px = g.getImageData(0, 0, w, h).data, rows = [];
    for (let y = 0; y < 10; y++) rows.push(Array.from({ length: 6 }, (_, x) => {
      let s = 0, n = 0;
      for (let j = Math.floor(y * h / 10); j < Math.floor((y + 1) * h / 10); j += 2) for (let i = x * 45; i < x * 45 + 45; i += 2, n++) { const a = (j * w + i) * 4; s += (px[a] + px[a + 1] + px[a + 2]) / 3; }
      return Math.round(s / n);
    }).join(' '));
    log(`EARTH ${at} light: ${rows.join(' | ')}`);
    saved[`${at}/light`] = rows;
    const b = new Uint8Array(await (await c.convertToBlob({ type: 'image/jpeg', quality: 0.7 })).arrayBuffer());
    log(`EARTHPIC ${at} ${btoa(String.fromCharCode(...b))}`);
  };
  return {
    // (each view's capture is written by a worker, after its sidecar; the app stands at that view meanwhile)
    watch: async FS => {
      const dir = '/run/out/captures', done = new Set();
      let eyeSaid = '';
      log(`EARTH start: ${device.adapterInfo?.vendor || ''} ${device.adapterInfo?.architecture || ''}, screen ${innerWidth}x${innerHeight}@${devicePixelRatio}`);
      await targets().catch(e => log(`EARTH device: ${e.message}`));
      for (const names = [...SCRIPT.matchAll(/^capture (\S+)/gm)].map(m => m[1]); done.size < names.length;) {
        await new Promise(r => setTimeout(r, 100));
        const at = names[done.size];
        if (!FS.analyzePath(`${dir}/${at}.json`).exists) continue;
        done.add(at);
        try {
          await Promise.all([at.includes('potato') || probeScreen(at), probe(at)]);
          for (let i = 0, n = -1; i < 300; i++) {      // (until the file has stopped growing)
            await new Promise(r => setTimeout(r, 100));
            const s = FS.analyzePath(`${dir}/${at}.png`).exists ? FS.stat(`${dir}/${at}.png`).size : 0;
            if (s && s === n) { await picture(at, FS.readFile(`${dir}/${at}.png`)); break; }
            n = s;
          }
          const eye = !eyeSaid && FS.analyzePath('/run/out/satlight_log.txt').exists && FS.readFile('/run/out/satlight_log.txt', { encoding: 'utf8' }).match(/ground under the eye:.*/);
          if (eye) log(`EARTH ${eyeSaid = eye[0]}`);     // (phoneGroundCheck: the height every pass stands on)
        } catch (e) { log(`EARTH ${at}: ${e.message}`); }
      }
      if (save) log(`EARTHSAVE ${JSON.stringify(saved)}`);
      log('EARTH done');
    },
  };
};
