// The three noise volumes the app bakes on the graphics card at startup, baked once on Chrome's software adapter (minutes)
// and saved: tests on that adapter load them instead of baking (web/vkwgpu/commands.cpp, softBake).
//   node web/tools/bake_noise.js [shader dir] [out dir]
const fs = require('fs'), path = require('path'), http = require('http');
const { launch } = require('./chrome.js');
const dir = process.argv[2] || path.join(__dirname, '../build/shaders'), out = process.argv[3] || path.join(__dirname, '../build/test_noise');
const JOBS = { 'cloud_noise.comp': [192, 192, 192], 'cloud_warp_noise.comp': [192, 192, 192], 'aurora_noise.comp': [1024, 16, 256] };
const page = `<!doctype html><script type=module>
const say=t=>fetch('/log',{method:'POST',body:t});
try{
 const a=await navigator.gpu.requestAdapter(),dev=await a.requestDevice();
 dev.addEventListener('uncapturederror',e=>say('error '+e.error.message));
 for(const [n,s] of Object.entries(${JSON.stringify(JOBS)})){
  const t0=performance.now(),code=await (await fetch('/s/'+n)).text(),wg=code.match(/@workgroup_size\\((\\d+), (\\d+), (\\d+)\\)/).slice(1).map(Number);
  const tex=dev.createTexture({size:s,dimension:'3d',format:'rgba8unorm',usage:GPUTextureUsage.STORAGE_BINDING|GPUTextureUsage.COPY_SRC});
  const p=await dev.createComputePipelineAsync({layout:'auto',compute:{module:dev.createShaderModule({code}),entryPoint:'main'}});
  const g=dev.createBindGroup({layout:p.getBindGroupLayout(0),entries:[{binding:0,resource:tex.createView()}]});
  const buf=dev.createBuffer({size:s[0]*s[1]*s[2]*4,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
  const e=dev.createCommandEncoder(),c=e.beginComputePass();
  c.setPipeline(p);c.setBindGroup(0,g);c.dispatchWorkgroups(...s.map((v,i)=>Math.ceil(v/wg[i])));c.end();
  e.copyTextureToBuffer({texture:tex},{buffer:buf,bytesPerRow:s[0]*4,rowsPerImage:s[1]},s);
  dev.queue.submit([e.finish()]);await buf.mapAsync(GPUMapMode.READ);
  await fetch('/out/'+n,{method:'POST',body:buf.getMappedRange().slice(0)});
  await say(n+' '+((performance.now()-t0)/1000).toFixed(1)+' s');
 }
 fetch('/done');
}catch(e){await say('error '+e);fetch('/done');}
</script>`;
fs.mkdirSync(out, { recursive: true });
let chrome;
const server = http.createServer((q, r) => {
  const body = f => { const b = []; q.on('data', c => b.push(c)); q.on('end', () => { f(Buffer.concat(b)); r.end(); }); };
  if (q.url.startsWith('/s/')) return r.end(fs.readFileSync(path.join(dir, path.basename(q.url) + '.spv')));
  if (q.url === '/log') return body(b => console.log(b.toString()));
  if (q.url.startsWith('/out/')) return body(b => fs.writeFileSync(path.join(out, path.basename(q.url) + '.rgba8'), b));
  if (q.url === '/done') { r.end(); chrome.kill(); server.close(); setTimeout(() => process.exit(0), 100); return; }
  r.setHeader('content-type', 'text/html'); r.end(q.url === '/' ? page : '');
});
server.listen(0, '127.0.0.1', () => { chrome = launch(`http://127.0.0.1:${server.address().port}/`, { software: true }); });
