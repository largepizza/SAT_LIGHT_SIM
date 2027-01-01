// One headless Chrome of our own: its own profile folder, killed by its own process id. `keep` names a profile folder that
// stays: Chrome's cache of compiled shaders is in it, one per page origin (so the server's port must stay the same too).
const fs = require('fs'), path = require('path'), os = require('os');
const { spawn, execFileSync } = require('child_process');
const CANDIDATES = [process.env.CHROME, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium'];
exports.launch = (url, { software = true, headless = true, port = 0, size = '1280,720', args = [], keep = '' } = {}) => {
  const exe = CANDIDATES.find(p => p && fs.existsSync(p));
  if (!exe) throw new Error('no Chrome found: set CHROME');
  const base = process.env.WEB_TMP || os.tmpdir();
  const profile = keep ? path.join(base, keep) : fs.mkdtempSync(path.join(base, 'satweb-'));
  const flags = [`--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--disable-extensions',
    `--window-size=${size}`, '--autoplay-policy=no-user-gesture-required', ...args];
  if (headless) flags.unshift('--headless=new');
  // (a real card gets the flags of a visitor's Chrome: none)
  if (software) flags.push('--enable-unsafe-webgpu', '--enable-webgpu-developer-features', '--use-webgpu-adapter=swiftshader', '--enable-unsafe-swiftshader');
  if (process.env.CHROME_LOG_FILE) flags.push('--enable-logging');       // (why the graphics process went, when it goes)
  if (port) flags.push(`--remote-debugging-port=${port}`, '--remote-allow-origins=*');
  const child = spawn(exe, [...flags, url], { stdio: 'ignore' });
  // the software adapter takes every core: the rest of the machine goes first (Chrome's other processes inherit this)
  if (software) try { os.setPriority(child.pid, os.constants.priority.PRIORITY_BELOW_NORMAL); } catch (e) {}
  let dead = false;
  const kill = () => {
    if (dead) return; dead = true;
    // It has ended: its id may be another program's by now (seen here within two minutes), and /T would end that one's children too.
    const gone = child.exitCode !== null || child.signalCode !== null;
    try {
      if (gone) { /* nothing left to end */ }
      else if (process.platform === 'win32') execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], { stdio: 'ignore' });
      else child.kill('SIGKILL');
    } catch (e) {}
    if (!keep) for (let i = 0; i < 10; i++) try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 3, retryDelay: 100 }); break; } catch (e) {}
  };
  process.on('exit', kill);
  // Asked to close first: what it still holds for its caches is written.
  const close = async () => {
    if (keep && port && !dead) try {
      const { webSocketDebuggerUrl } = await (await fetch(`http://127.0.0.1:${port}/json/version`)).json();
      const ws = new WebSocket(webSocketDebuggerUrl);
      await new Promise((r, x) => { ws.onopen = r; ws.onerror = x; });
      ws.send('{"id":1,"method":"Browser.close"}');
      for (let i = 0; i < 50 && child.exitCode === null; i++) await new Promise(r => setTimeout(r, 100));
    } catch (e) {}
    kill();
  };
  return { child, kill, close, profile };
};
// Megabytes held by the graphics process of the browser with this DevTools port. The software adapter can take 30 GB to
// compile one large shader: whoever leaves a browser running watches this.
exports.gpuMemory = async port => {
  const { webSocketDebuggerUrl } = await (await fetch(`http://127.0.0.1:${port}/json/version`)).json();
  const ws = new WebSocket(webSocketDebuggerUrl);
  try {
    await new Promise((r, x) => { ws.onopen = r; ws.onerror = x; });
    const info = await new Promise((r, x) => { ws.onmessage = m => r(JSON.parse(m.data).result); setTimeout(() => x(new Error('no answer')), 8000); ws.send('{"id":1,"method":"SystemInfo.getProcessInfo"}'); });
    const gpu = info.processInfo.find(p => p.type === 'GPU');
    if (!gpu) return 0;
    if (process.platform !== 'win32') return +execFileSync('ps', ['-o', 'rss=', '-p', String(gpu.id)]).toString() / 1024;
    const line = execFileSync('tasklist', ['/FI', `PID eq ${gpu.id}`, '/FO', 'CSV', '/NH']).toString().trim();
    return +line.split('","')[4].replace(/\D/g, '') / 1024;
  } finally { ws.close(); }
};
