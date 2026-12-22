// The development server: node web/tools/serve.js [build dir] [port]
// Serves web/page, the build's satlightsim.js/.wasm, and the runtime files straight from the repository, with the
// headers threads need (COOP + COEP; BARE=1 in the environment leaves them out, for a plain static host). A packed site
// (web/tools/pack.py) is served as it is.
// As a module it also takes what a test page reports (web/tools/run.js).
const fs = require('fs'), path = require('path'), http = require('http');
const PAGE = path.join(__dirname, '..', 'page');
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json', '.png': 'image/png' };
exports.serve = (build, port = 0, on = {}) => new Promise((ok, no) => {
  const packed = fs.existsSync(path.join(build, 'index.html'));
  const sources = packed ? {} : JSON.parse(fs.readFileSync(path.join(build, 'sources.json'), 'utf8'));
  const server = http.createServer((q, r) => {
    if (!process.env.BARE) {
      r.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
      r.setHeader('Cross-Origin-Embedder-Policy', 'require-corp');
    }
    r.setHeader('Cache-Control', 'no-cache');
    const url = decodeURIComponent(q.url.split('?')[0]);
    if (q.method === 'POST') {
      const parts = [];
      q.on('data', c => parts.push(c));
      q.on('end', () => {
        const body = Buffer.concat(parts);
        if (url === '/__send' && on.send) return on.send(body.toString(), r);     // a client's batch: answered when it has run
        r.end();
        if (url === '/__log') on.log && on.log(body.toString());
        else if (url.startsWith('/__answer/')) on.answer && on.answer(url.slice(10), body.toString());
        else if (url === '/__exit') on.exit && on.exit(Number(body.toString()));
        else if (url.startsWith('/__out/')) on.file && on.file(url.slice(7), body);
      });
      return;
    }
    if (url === '/__next' && on.next) return on.next(r);      // the page asks for the next batch
    let f;
    if (packed) f = path.join(build, path.normalize('/' + (url === '/' ? 'index.html' : url)));
    else if (url === '/' || url === '/index.html') f = path.join(PAGE, 'index.html');
    else if (['/boot.js', '/exports.js', '/isolate.js', '/warm.json', '/first.json'].includes(url)) f = path.join(PAGE, url.slice(1));
    else if (url.startsWith('/files/')) f = sources[url.slice(7)];
    else if (/^\/(satlightsim[\w.]*\.(js|wasm|map)|files\.json)$/.test(url)) f = path.join(build, url.slice(1));
    if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) { r.statusCode = 404; return r.end('not found'); }
    r.setHeader('Content-Type', TYPES[path.extname(f)] || 'application/octet-stream');
    const st = fs.statSync(f), tag = `"${st.size}-${st.mtimeMs}"`;
    r.setHeader('ETag', tag);
    if (q.headers['if-none-match'] === tag) { r.statusCode = 304; return r.end(); }
    r.setHeader('Content-Length', st.size);
    on.sent && on.sent(url, st.size);
    fs.createReadStream(f).pipe(r);
  });
  server.on('error', no);
  server.listen(port, '127.0.0.1', () => ok({ server, url: `http://127.0.0.1:${server.address().port}/` }));
});
if (require.main === module) {
  const build = path.resolve(process.argv[2] || path.join(__dirname, '..', 'build'));
  exports.serve(build, Number(process.argv[3] || 8080)).then(s => console.log(`Sat Light Sim: ${s.url}  (Ctrl+C stops it)`));
}
