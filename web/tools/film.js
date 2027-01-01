// Films a web app started with `node web/tools/run.js --free --out <dir>` (gpu_run.py on the real card), as a visitor sees it:
//   node web/tools/film.js <dir> <seconds> [step] ["8 click 480 300; 12 key Tab; 13 moveby 200 0; 15 type a line and Enter; 20 shot <name>; 21 eval <expression>"]
// Writes <dir>/film/<ms>.jpg, one every <step> s (default 0.5) of what the page showed, and the answers of `eval` to the console.
// Times are seconds from the film's start (the page's, when film.js is started first: it waits for the browser).
const fs = require('fs'), path = require('path');
const [dir, secs, step, text] = process.argv.slice(2);
const sleep = s => new Promise(r => setTimeout(r, s * 1000));
(async () => {
  const film = path.join(dir, 'film');
  fs.rmSync(film, { recursive: true, force: true });
  let tab;
  for (let i = 0; i < 2400 && !tab; i++) {
    try {
      const { port } = JSON.parse(fs.readFileSync(path.join(dir, 'live.json'), 'utf8'));
      tab = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(t => t.type === 'page' && t.url.startsWith('http'));
    } catch (e) {}
    if (!tab) await sleep(0.25);
  }
  if (!tab) throw new Error('no page');
  fs.mkdirSync(film, { recursive: true });
  const ws = new WebSocket(tab.webSocketDebuggerUrl), waits = new Map();
  await new Promise(r => ws.onopen = r);
  let n = 0, last = -1e9, x = 0, y = 0, frames = 0;
  const t0 = Date.now(), gap = (+step || 0.5) * 1000;
  const send = (method, params) => new Promise(ok => { const id = ++n; waits.set(id, ok); ws.send(JSON.stringify({ id, method, params })); });
  ws.onmessage = m => {
    const d = JSON.parse(m.data);
    if (d.id) { waits.get(d.id)?.(d.result); waits.delete(d.id); return; }
    if (d.method !== 'Page.screencastFrame') return;
    send('Page.screencastFrameAck', { sessionId: d.params.sessionId });
    const t = Date.now() - t0;
    if (t - last < gap) return;
    last = t; frames++;
    fs.writeFileSync(path.join(film, String(t).padStart(6, '0') + '.jpg'), Buffer.from(d.params.data, 'base64'));
  };
  await send('Page.startScreencast', { format: 'jpeg', quality: 70, maxWidth: 960, maxHeight: 960 });
  const mouse = (type, more) => send('Input.dispatchMouseEvent', { type, x, y, button: 'none', ...more });
  const key = async (code, k, text) => {
    const vk = { Tab: 9, Enter: 13, Escape: 27, Space: 32, Backquote: 192 }[code] || k.toUpperCase().charCodeAt(0);
    await send('Input.dispatchKeyEvent', { type: text ? 'keyDown' : 'rawKeyDown', code, key: k, text, windowsVirtualKeyCode: vk });
    await sleep(0.05);
    await send('Input.dispatchKeyEvent', { type: 'keyUp', code, key: k, windowsVirtualKeyCode: vk });
  };
  for (const a of (text || '').split(';').map(s => s.trim()).filter(Boolean).map(s => s.match(/^([\d.]+)\s+(\w+)\s*(.*)$/))) {
    await sleep(Math.max(0, +a[1] - (Date.now() - t0) / 1000));
    const [p, q] = a[3].split(/\s+/).map(Number);
    if (a[2] === 'click') { x = p; y = q; await mouse('mouseMoved'); await sleep(0.1); await mouse('mousePressed', { button: 'left', clickCount: 1, buttons: 1 }); await sleep(0.1); await mouse('mouseReleased', { button: 'left', clickCount: 1 }); }
    else if (a[2] === 'moveby') for (let i = 0; i < 10; i++) { x += p / 10; y += q / 10; await mouse('mouseMoved'); await sleep(0.02); }
    else if (a[2] === 'key') await key(a[3], a[3].replace(/^(Key|Digit)/, '').toLowerCase().replace(/^(tab|enter|escape)$/, s => s[0].toUpperCase() + s.slice(1)).replace('backquote', '`'));
    else if (a[2] === 'type') { for (const c of a[3]) await key(/[a-z]/i.test(c) ? 'Key' + c.toUpperCase() : /\d/.test(c) ? 'Digit' + c : c === ' ' ? 'Space' : 'Period', c, c); await key('Enter', 'Enter', '\r'); }
    else if (a[2] === 'shot') fs.writeFileSync(path.join(film, `${a[3]}.jpg`), Buffer.from((await send('Page.captureScreenshot', { format: 'jpeg', quality: 80 })).data, 'base64'));
    else if (a[2] === 'eval') console.log(a[1], JSON.stringify((await send('Runtime.evaluate', { expression: a[3], returnByValue: true, awaitPromise: true }))?.result?.value));
    else throw new Error('unknown: ' + a[0]);
  }
  await sleep(Math.max(0, +secs - (Date.now() - t0) / 1000));
  console.log(`${frames} frames in ${film}`);
  ws.close();
})().catch(e => { console.log(e.message); process.exitCode = 1; });
