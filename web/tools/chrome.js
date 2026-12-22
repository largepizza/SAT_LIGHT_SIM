// One headless Chrome of our own: its own profile folder, killed by its own process id.
const fs = require('fs'), path = require('path'), os = require('os');
const { spawn, execFileSync } = require('child_process');
const CANDIDATES = [process.env.CHROME, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium'];
exports.launch = (url, { software = true, headless = true, port = 0, size = '1280,720', args = [] } = {}) => {
  const exe = CANDIDATES.find(p => p && fs.existsSync(p));
  if (!exe) throw new Error('no Chrome found: set CHROME');
  const profile = fs.mkdtempSync(path.join(process.env.WEB_TMP || os.tmpdir(), 'satweb-'));
  const flags = [`--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--disable-extensions',
    '--enable-unsafe-webgpu', `--window-size=${size}`, '--autoplay-policy=no-user-gesture-required', ...args];
  if (headless) flags.unshift('--headless=new');
  if (software) flags.push('--use-webgpu-adapter=swiftshader', '--enable-unsafe-swiftshader');
  if (port) flags.push(`--remote-debugging-port=${port}`, '--remote-allow-origins=*');
  const child = spawn(exe, [...flags, url], { stdio: 'ignore' });
  // the software adapter takes every core: the rest of the machine goes first (Chrome's other processes inherit this)
  if (software) try { os.setPriority(child.pid, os.constants.priority.PRIORITY_BELOW_NORMAL); } catch (e) {}
  let dead = false;
  const kill = () => {
    if (dead) return; dead = true;
    try {
      if (process.platform === 'win32') execFileSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], { stdio: 'ignore' });
      else child.kill('SIGKILL');
    } catch (e) {}
    for (let i = 0; i < 10; i++) try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 3, retryDelay: 100 }); break; } catch (e) {}
  };
  process.on('exit', kill);
  return { child, kill, profile };
};
