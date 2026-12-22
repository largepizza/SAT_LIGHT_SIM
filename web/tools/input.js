// Mouse and keyboard for a web app started with `node web/tools/run.js --free --out <dir>` (or --live).
//   node web/tools/input.js <dir> "move 400 300; down; move 600 300; up; click 100 80; wheel -120; key Tab; hold KeyW 2; wait 1; shot a"
// Real browser events through DevTools; `eval <expression>` alone prints a value of the page;
// `size W H [scale]` changes the window (scale: a high-DPI screen); `reload` loads the page again (same browser profile); `shot <name>` writes <dir>/<name>.png of the page.
const fs = require('fs'), path = require('path');
const [dir, text] = process.argv.slice(2);
const KEYS = { Tab: 9, Enter: 13, Escape: 27, Space: 32, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39, ArrowDown: 40, F1: 112, F11: 122 };
(async () => {
  const { port } = JSON.parse(fs.readFileSync(path.join(dir, 'live.json'), 'utf8'));
  const tabs = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
  const ws = new WebSocket(tabs.find(t => t.type === 'page').webSocketDebuggerUrl), waits = new Map();
  let n = 0, x = 0, y = 0, held = 'none';
  await new Promise(r => ws.onopen = r);
  ws.onmessage = m => { const d = JSON.parse(m.data), w = waits.get(d.id); if (w) waits.delete(d.id), w(d); };
  const send = (method, params) => new Promise((ok, no) => {
    const id = ++n; waits.set(id, d => d.error ? no(new Error(`${method}: ${d.error.message}`)) : ok(d.result));
    ws.send(JSON.stringify({ id, method, params }));
  });
  const sleep = s => new Promise(r => setTimeout(r, s * 1000));
  const mouse = (type, more) => send('Input.dispatchMouseEvent', { type, x, y, button: 'none', buttons: held === 'left' ? 1 : held === 'right' ? 2 : 0, ...more });
  const key = (type, k) => send('Input.dispatchKeyEvent', { type, code: k, key: k.startsWith('Key') ? k.slice(3).toLowerCase() : k === 'Space' ? ' ' : k,
    windowsVirtualKeyCode: KEYS[k] || (k.startsWith('Key') ? k.charCodeAt(3) : k.startsWith('Digit') ? k.charCodeAt(5) : 0) });
  for (const c of text.startsWith('eval ') ? [text] : text.split(';').map(s => s.trim()).filter(Boolean)) {
    const [w, a, b] = c.split(/\s+/);
    if (w === 'move') { const x0 = x, y0 = y; for (let i = 1; i <= 8; i++) { x = x0 + (a - x0) * i / 8; y = y0 + (b - y0) * i / 8; await mouse('mouseMoved'); await sleep(0.02); } }
    else if (w === 'down') { held = a || 'left'; await mouse('mousePressed', { button: held, clickCount: 1 }); }
    else if (w === 'up') { const was = held; held = 'none'; await mouse('mouseReleased', { button: was, clickCount: 1 }); }
    else if (w === 'click') { x = +a; y = +b; await mouse('mouseMoved'); await sleep(0.05); held = 'left'; await mouse('mousePressed', { button: 'left', clickCount: 1 }); await sleep(+process.env.CLICK_S || 0.1); held = 'none'; await mouse('mouseReleased', { button: 'left', clickCount: 1 }); }
    else if (w === 'wheel') await mouse('mouseWheel', { deltaX: 0, deltaY: +a });
    else if (w === 'key') { await key('rawKeyDown', a); await sleep(+process.env.CLICK_S || 0.1); await key('keyUp', a); }
    else if (w === 'hold') { await key('rawKeyDown', a); await sleep(+b); await key('keyUp', a); }
    else if (w === 'wait') await sleep(+a);
    else if (w === 'size') await send('Emulation.setDeviceMetricsOverride', { width: +a, height: +b, deviceScaleFactor: +c.split(/\s+/)[3] || 1, mobile: false });
    else if (w === 'reload') await send('Page.reload', {});
    else if (w === 'eval') console.log(JSON.stringify((await send('Runtime.evaluate', { expression: c.slice(5), returnByValue: true, awaitPromise: true })).result.value));
    else if (w === 'shot') { const r = await send('Page.captureScreenshot', { format: 'png' }); fs.writeFileSync(path.join(dir, a + '.png'), Buffer.from(r.data, 'base64')); }
    else throw new Error('unknown: ' + c);
  }
  ws.close();
})().catch(e => { console.log(e.message); process.exitCode = 1; });
