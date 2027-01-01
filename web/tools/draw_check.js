// Draw one pixel with a converted fragment shader (or dispatch a compute one) in headless Chrome on its SOFTWARE adapter:
// that adapter compiles a shader for real only when it is first used, and a large one can take minutes or end the
// graphics process. Resources are blank, made from the shader's own //!b records.
//   node web/tools/draw_check.js <file.spv> [--vert <file.vert.spv>] [--mem MB] [--timeout s]
const fs = require('fs'), path = require('path'), http = require('http');
const { launch, gpuMemory } = require('./chrome.js');
const opt = { mem: 12000, timeout: 600, vert: '' };
let file = '';
for (let i = 2; i < process.argv.length; i++) if (process.argv[i].startsWith('--')) opt[process.argv[i].slice(2)] = process.argv[++i]; else file = process.argv[i];
const frag = file.includes('.frag'), vert = opt.vert || path.join(path.dirname(file), 'sat_sky.vert.spv');
const page = `<!doctype html><script type=module>
const say=o=>fetch('/say',{method:'POST',body:JSON.stringify(o)});
try{
 const a=await navigator.gpu.requestAdapter(),t0=performance.now();
 const lim={};for(const k of ['maxStorageBuffersPerShaderStage','maxStorageTexturesPerShaderStage','maxColorAttachmentBytesPerSample','maxStorageBufferBindingSize','maxBufferSize','maxUniformBufferBindingSize','maxBindingsPerBindGroup'])lim[k]=a.limits[k];
 const dev=await a.requestDevice({requiredFeatures:[...a.features].filter(f=>/float32|texture-formats/.test(f)),requiredLimits:lim});
 dev.lost.then(i=>say({lost:i.message,ms:performance.now()-t0}));
 dev.onuncapturederror=e=>say({error:e.error.message.slice(0,900)});
 const code=await (await fetch('/code')).text();
 const m=dev.createShaderModule({code});
 const S=GPUTextureUsage.STORAGE_BINDING|GPUTextureUsage.TEXTURE_BINDING;
 const groups={};
 for(const l of code.matchAll(/^\\/\\/!b (\\d+) (\\d+) (.*)$/gm)){
  const g=+l[1],b=+l[2],w=l[3].split(' ');let r;
  if(w[0]==='storage')r={buffer:dev.createBuffer({size:1<<25,usage:GPUBufferUsage.STORAGE})};
  else if(w[0]==='uniform')r={buffer:dev.createBuffer({size:65536,usage:GPUBufferUsage.UNIFORM})};
  else if(w[0]==='sampler')r=dev.createSampler({magFilter:'linear',minFilter:'linear',mipmapFilter:'linear'});
  else{const img=w[0]==='image',dim=w[1].replace('_array','-array').replace('cube-array','cube-array');
   const n=dim==='cube'?6:dim==='cube-array'?12:dim==='3d'?4:dim==='2d-array'?16:1;
   const f=img?w[2]:w[2]==='f32'?'rgba8unorm':w[2]==='u32'?'rgba8uint':w[2]==='depth'?'depth32float':'rgba8sint';
   r=dev.createTexture({size:[8,8,n],dimension:dim==='3d'?'3d':'2d',format:f,usage:img?S:GPUTextureUsage.TEXTURE_BINDING}).createView({dimension:dim});}
  (groups[g]??=[]).push({binding:b,resource:r});
 }
 const enc=dev.createCommandEncoder();let pipe;
 if(${frag}){
  const v=dev.createShaderModule({code:await (await fetch('/vert')).text()});
  const deep=/builtin\\(frag_depth\\)/.test(code);
  const outs=(code.match(/^\\/\\/!out (.*)$/m)||[,'0'])[1].split(' ').map(l=>({format:[...code.matchAll(/@location.(\\d+). out\\w+ : (.*),/g)].some(x=>x[1]===l&&x[2]==='f32')?'r32float':'rgba16float'}));
  pipe=dev.createRenderPipeline({layout:'auto',vertex:{module:v},fragment:{module:m,targets:outs},...(deep?{depthStencil:{format:'depth32float',depthWriteEnabled:true,depthCompare:'always'}}:{})});
  const p=enc.beginRenderPass({colorAttachments:outs.map(o=>({view:dev.createTexture({size:[2,2],format:o.format,usage:16}).createView(),loadOp:'clear',storeOp:'store'})),...(deep?{depthStencilAttachment:{view:dev.createTexture({size:[2,2],format:'depth32float',usage:16}).createView(),depthLoadOp:'clear',depthStoreOp:'store',depthClearValue:0}}:{})});
  p.setPipeline(pipe);for(const g in groups){p.setBindGroup(+g,dev.createBindGroup({layout:pipe.getBindGroupLayout(+g),entries:groups[g]}));}
  p.draw(3);p.end();
 }else{
  pipe=dev.createComputePipeline({layout:'auto',compute:{module:m}});
  const p=enc.beginComputePass();p.setPipeline(pipe);for(const g in groups)p.setBindGroup(+g,dev.createBindGroup({layout:pipe.getBindGroupLayout(+g),entries:groups[g]}));
  p.dispatchWorkgroups(1);p.end();
 }
 await say({submitted:Math.round(performance.now()-t0)});
 dev.queue.submit([enc.finish()]);await dev.queue.onSubmittedWorkDone();
 await say({done:Math.round(performance.now()-t0)});
}catch(e){await say({fatal:String(e)});}
</script>`;
let chrome, peak = 0;
let over = false;
const stop = (code, why) => { if (over) return; over = true; console.log(`${path.basename(file)}: ${why}; peak ${Math.round(peak)} MB`); chrome.kill(); server.close(); setTimeout(() => process.exit(code), 400); };
const server = http.createServer((q, r) => {
  if (q.url === '/code') return r.end(fs.readFileSync(file));
  if (q.url === '/vert') return r.end(fs.readFileSync(vert));
  if (q.url === '/say') { let b = ''; q.on('data', c => b += c); q.on('end', () => { r.end(); const o = JSON.parse(b); if (o.error) return stop(1, o.error); if (o.done) stop(0, `drawn after ${o.done} ms`); else if (o.lost || o.fatal) stop(1, o.lost ? `device lost after ${Math.round(o.ms)} ms (${o.lost})` : o.fatal); }); return; }
  r.setHeader('content-type', 'text/html'); r.end(q.url === '/' ? page : '');
});
server.listen(0, '127.0.0.1', () => {
  const port = 20000 + Math.floor(Math.random() * 20000);
  chrome = launch(`http://127.0.0.1:${server.address().port}/`, { software: true, port });
  setTimeout(() => stop(3, 'timed out'), opt.timeout * 1000);
  setInterval(async () => { try { const mb = await gpuMemory(port); peak = Math.max(peak, mb); if (mb > opt.mem) stop(4, `over ${opt.mem} MB`); } catch (e) {} }, 3000);
});
