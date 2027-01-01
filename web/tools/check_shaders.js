// Compile converted shaders in headless Chrome on its SOFTWARE adapter and print the browser's own errors.
//   node web/tools/check_shaders.js <shader dir> [part/parts]     (CHROME overrides the browser's path)
const fs = require('fs'), path = require('path'), http = require('http'), os = require('os');
const { launch } = require('./chrome.js');
const [dir, part = '0/1'] = process.argv.slice(2);
const [k, n] = part.split('/').map(Number);
const names = fs.readdirSync(dir).filter(f => f.endsWith('.spv')).sort().filter((_, i) => i % n === k);
const page = `<!doctype html><script type=module>
const out={results:[]};
try{
 const a=await navigator.gpu.requestAdapter();
 out.adapter=a.info.vendor+' '+a.info.architecture; out.features=[...a.features];
 out.limits={}; for(const k in a.limits) if(typeof a.limits[k]==='number') out.limits[k]=a.limits[k];
 const dev=await a.requestDevice({requiredFeatures:[...a.features].filter(f=>/float32-filterable|texture-formats/.test(f))});
 for(const n of await (await fetch('/list')).json()){
  const code=await (await fetch('/s/'+n)).text();
  dev.pushErrorScope('validation');const m=dev.createShaderModule({code});const i=await m.getCompilationInfo();await dev.popErrorScope();
  out.results.push({n,err:i.messages.filter(x=>x.type==='error').map(x=>x.lineNum+': '+x.message).slice(0,4)});}
}catch(e){out.fatal=String(e);}
await fetch('/done',{method:'POST',body:JSON.stringify(out)});
</script>`;
const server = http.createServer((q, r) => {
  if (q.url === '/list') return r.end(JSON.stringify(names));
  if (q.url.startsWith('/s/')) return r.end(fs.readFileSync(path.join(dir, path.basename(q.url))));
  if (q.url === '/done') { let b = ''; q.on('data', c => b += c); q.on('end', () => { r.end(); report(JSON.parse(b)); }); return; }
  r.setHeader('content-type', 'text/html'); r.end(q.url === '/' ? page : '');
});
let chrome;
const stop = code => { chrome.kill(); server.close(); setTimeout(() => process.exit(code), 100); };
function report(o) {
  if (o.fatal) { console.log('FATAL', o.fatal); return stop(2); }
  const bad = o.results.filter(x => x.err.length);
  if (k === 0) console.log(o.adapter, '|', o.features.join(' '), '\n', JSON.stringify(o.limits));
  console.log(`part ${part}: browser accepts ${o.results.length - bad.length} of ${o.results.length}`);
  for (const x of bad) console.log(`  ${x.n}: ${x.err.join(' || ').slice(0, 420)}`);
  stop(bad.length ? 1 : 0);
}
server.listen(0, '127.0.0.1', () => {
  chrome = launch(`http://127.0.0.1:${server.address().port}/`, { software: true });
  setTimeout(() => { console.log(`part ${part}: timed out`); stop(3); }, 100000);
});
