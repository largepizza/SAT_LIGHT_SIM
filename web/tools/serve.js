// The development server: node web/tools/serve.js [build dir] [port] [address]
// It listens for this computer only. A phone on a USB cable reaches it all the same: `adb reverse tcp:8080 tcp:8080`, then
// http://127.0.0.1:8080/ on the phone (web/MOBILE.md, "Trying it on a phone"). Another address (a network's) only when asked
// for: everyone on that network can then read the site, and a phone's Chrome gives WebGPU and threads to https or 127.0.0.1 alone.
// Serves web/page, the build's satlightsim.js/.wasm, and the runtime files straight from the repository, with the
// headers threads need (COOP + COEP; BARE=1 in the environment leaves them out, for a plain static host). A packed site
// (web/tools/pack.py) is served as it is. ITCH=1 serves it as itch.io does: in a frame of a page on another site, below a
// folder, with that host's headers, and with files that begin like gzip announced as gzip.
// As a module it also takes what a test page reports (web/tools/run.js).
const fs = require('fs'), path = require('path'), http = require('http');
const PAGE = path.join(__dirname, '..', 'page');
const ITCH = '/html/1/';
const TYPES = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.wasm': 'application/wasm', '.json': 'application/json', '.png': 'image/png' };
exports.serve = (build, port = 0, on = {}, address = '127.0.0.1') => new Promise((ok, no) => {
  const packed = fs.existsSync(path.join(build, 'index.html'));
  const sources = packed ? {} : JSON.parse(fs.readFileSync(path.join(build, 'sources.json'), 'utf8'));
  const server = http.createServer((q, r) => {
    const itch = process.env.ITCH && packed, framed = itch && q.url.startsWith(ITCH);
    if (itch && !framed) {
      r.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
      r.setHeader('Cross-Origin-Embedder-Policy', 'credentialless');
      r.setHeader('Content-Type', 'text/html');
      const src = `http://localhost:${server.address().port}${ITCH}index.html${q.url.replace(/^[^?]*/, '')}`.replace(/"/g, '');
      return r.end(`<!doctype html><title>itch</title><meta name=viewport content="width=device-width"><style>body{margin:0}iframe{border:0;width:100vw;height:100vh;display:block}</style>` +
        `<iframe src="${src}" allow="autoplay; fullscreen *; gamepad; cross-origin-isolated"></iframe>`);
    }
    if (framed) r.setHeader('Cross-Origin-Resource-Policy', 'cross-origin');
    if (!process.env.BARE && !/^[^?]*\/again\.html/.test(q.url)) {      // (again.html without them: another process, web/MOBILE.md)
      r.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
      r.setHeader('Cross-Origin-Embedder-Policy', 'require-corp');
    }
    r.setHeader('Cache-Control', 'no-cache');
    const url = decodeURIComponent((framed ? q.url.slice(ITCH.length - 1) : q.url).split('?')[0]);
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
    if (on.cut && on.cut()) return q.socket.destroy();        // (the network is away: run.js --live)
    let f;
    if (packed) f = path.join(build, path.normalize('/' + (url === '/' ? 'index.html' : url)));
    else if (url === '/' || url === '/index.html') f = path.join(PAGE, 'index.html');
    else if (['/again.html', '/boot.js', '/diag.js', '/exports.js', '/isolate.js', '/warm.json', '/first.json', '/earthtest.js', '/hazelab.js', '/sound.js', '/earthtest.json'].includes(url)) f = path.join(PAGE, url.slice(1));
    else if (url.startsWith('/files/')) f = sources[url.slice(7)];
    else if (/^\/(satlightsim[\w.]*\.(js|wasm|map)|files\.json)$/.test(url)) f = path.join(build, url.slice(1));
    if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) { r.statusCode = 404; return r.end('not found'); }
    r.setHeader('Content-Type', TYPES[path.extname(f)] || 'application/octet-stream');
    if (on.inject && /index\.html$/.test(f)) return r.end(fs.readFileSync(f, 'utf8').replace('<head>', () => '<head><script>' + on.inject + '</script>'));
    const st = fs.statSync(f), tag = `"${st.size}-${st.mtimeMs}"`;
    r.setHeader('ETag', tag);
    if (q.headers['if-none-match'] === tag) { r.statusCode = 304; return r.end(); }
    r.setHeader('Content-Length', st.size);
    if (framed) {
      const two = Buffer.alloc(2), h = fs.openSync(f, 'r');
      fs.readSync(h, two, 0, 2, 0); fs.closeSync(h);
      if (two[0] === 0x1f && two[1] === 0x8b) r.setHeader('Content-Encoding', 'gzip');
    }
    on.sent && on.sent(url, st.size);
    fs.createReadStream(f).pipe(r);
  });
  server.on('error', no);
  server.listen(port, address, () => ok({ server, url: `http://${address === '0.0.0.0' ? '127.0.0.1' : address}:${server.address().port}/` }));
});
if (require.main === module) {
  const build = path.resolve(process.argv[2] || path.join(__dirname, '..', 'build'));
  exports.serve(build, Number(process.argv[3] || 8080), {}, process.argv[4]).then(s => {
    console.log(`Sat Light Sim: ${s.url}  (Ctrl+C stops it)`);
    if (process.argv[4]) console.log(`Others on the network of ${process.argv[4]} can open it too.`);
    else console.log(`A phone on a USB cable: adb reverse tcp:${new URL(s.url).port} tcp:${new URL(s.url).port}, then the same address on the phone.`);
  });
}
