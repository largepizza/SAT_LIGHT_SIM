// How long the browser takes to build each converted shader's pipeline on the REAL card, one at a time, in a fresh
// profile (nothing cached). Nothing is drawn. Run it through the queue: python web/tools/gpu_run.py --tool pipe_time.js ...
//   node web/tools/pipe_time.js <shader dir> <name.spv ...> [--out <dir>] [--timeout s] [--gpu]
// --out: also write what Dawn hands to the shader compiler (HLSL on Windows) as <out>/<name>.hlsl.
const fs = require('fs'), path = require('path'), http = require('http');
const { launch } = require('./chrome.js');
const opt = { out: '', timeout: 900 };
const names = []; let dir = '', gpu = false;
for (let i = 2; i < process.argv.length; i++) {
  const a = process.argv[i];
  if (a === '--gpu') gpu = true; else if (a.startsWith('--')) opt[a.slice(2)] = process.argv[++i]; else if (!dir) dir = a; else names.push(a.replace(/\.spv$/, ''));
}
const log = path.join(path.resolve(opt.out || process.env.WEB_TMP || '.'), 'pipe_time_chrome.log');
if (opt.out) { fs.mkdirSync(opt.out, { recursive: true }); process.env.CHROME_LOG_FILE = log; }
const page = `<!doctype html><script type=module>
const say=o=>fetch('/say',{method:'POST',body:JSON.stringify(o)});
try{
 const a=await navigator.gpu.requestAdapter({powerPreference:'high-performance'});
 const lim={};for(const k in a.limits)if(typeof a.limits[k]==='number'&&!/Alignment/.test(k))lim[k]=a.limits[k];
 const dev=await a.requestDevice({requiredFeatures:[...a.features].filter(f=>/float32|texture-formats/.test(f)),requiredLimits:lim});
 dev.lost.then(i=>say({fatal:'device lost: '+i.message}));
 await say({info:a.info.vendor+' '+a.info.architecture+' '+a.info.description});
 for(const n of await (await fetch('/list')).json()){
  const code=await (await fetch('/s/'+n)).text();
  await say({start:n});
  const t0=performance.now();let err='';
  try{
   const m=dev.createShaderModule({code,label:n});
   if(n.endsWith('.frag')){
    const v=dev.createShaderModule({code:await (await fetch('/s/sat_sky.vert')).text()});
    const outs=(code.match(/^\\/\\/!out (.*)$/m)||[,'0'])[1].split(' ').map(l=>({format:[...code.matchAll(/@location.(\\d+). out\\w+ : (.*),/g)].some(x=>x[1]===l&&x[2]==='f32')?'r32float':'rgba16float'}));
    const deep=/builtin\\(frag_depth\\)/.test(code);
    await dev.createRenderPipelineAsync({layout:'auto',vertex:{module:v},fragment:{module:m,targets:outs},...(deep?{depthStencil:{format:'depth32float',depthWriteEnabled:true,depthCompare:'always'}}:{})});
   }else await dev.createComputePipelineAsync({layout:'auto',compute:{module:m}});
  }catch(e){err=String(e.message||e).slice(0,300);}
  await say({n,ms:Math.round(performance.now()-t0),err});
 }
 await say({end:1});
}catch(e){await say({fatal:String(e)});}
</script>`;
let chrome, over = false;
const stop = (code, why) => {
  if (over) return; over = true; if (why) console.log(why);
  chrome.kill(); server.close();
  setTimeout(() => process.exit(code), 400);
};
const server = http.createServer((q, r) => {
  if (q.url === '/list') return r.end(JSON.stringify(names));
  if (q.url.startsWith('/s/')) return r.end(fs.readFileSync(path.join(dir, path.basename(q.url) + '.spv')));
  if (q.url === '/say') { let b = ''; q.on('data', c => b += c); q.on('end', () => { r.end(); const o = JSON.parse(b);
    if (o.end) stop(0); else if (o.fatal) stop(1, o.fatal); else if (o.info) console.log(o.info); else if (o.n) console.log(`${String(o.ms).padStart(7)} ms  ${o.n} ${o.err}`); }); return; }
  r.setHeader('content-type', 'text/html'); r.end(q.url === '/' ? page : '');
});
server.listen(0, '127.0.0.1', () => {
  chrome = launch(`http://127.0.0.1:${server.address().port}/`, { software: !gpu, args: opt.out ? ['--enable-dawn-features=dump_shaders'] : [] });
  setTimeout(() => stop(3, 'timed out'), opt.timeout * 1000);
});
