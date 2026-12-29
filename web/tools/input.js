// Mouse and keyboard for a web app started with `node web/tools/run.js --free --out <dir>` (or --live).
//   node web/tools/input.js <dir> "move 400 300; down; move 600 300; up; click 100 80; wheel -120; key Tab; hold KeyW 2; wait 1; shot a"
// Real browser events through DevTools; `eval <expression>` alone prints a value of the page;
// `size W H [scale]` changes the window (scale: a high-DPI screen); `reload` loads the page again (same browser profile); `shot <name>` writes <dir>/<name>.png of the page.
// Fingers (a run started with --phone; CSS pixels; seconds): `tap x y`, `press x y [0.8]` (held still), `drag x0 y0 x1 y1 [0.4]`
// (`flick`: the same, let go while moving), `pinch cx cy d0 d1 [0.4]` (two fingers d0, then d1 apart), `twist cx cy d degrees [0.5]`
// (+ clockwise), `pan2 x0 y0 x1 y1 [0.4]` (two fingers side by side), `finger down|move|up id [x y]` (each by itself, for holding
// one while another moves); `rotate 0|90|180|270` turns the screen (90: the top to the left), `tilt alpha beta gamma` the phone
// (the angles of a deviceorientation event: 0 90 0 stands upright and looks north, 0 0 0 lies on the table).
const fs = require('fs'), path = require('path');
const [dir, text] = process.argv.slice(2);
const KEYS = { Tab: 9, Enter: 13, Escape: 27, Space: 32, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39, ArrowDown: 40, F1: 112, F11: 122 };
(async () => {
  const { port, phone } = JSON.parse(fs.readFileSync(path.join(dir, 'live.json'), 'utf8'));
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
  // Real touches: every change is sent with all fingers that are down, as a touch screen does, about 60 times a second.
  const down = new Map();
  const point = ([id, p]) => ({ id, x: p[0], y: p[1], radiusX: 8, radiusY: 8, force: 0.5 });
  const touch = type => send('Input.dispatchTouchEvent', { type, touchPoints: [...down].map(point) });
  const lift = async (...ids) => { for (const id of ids) { const p = down.get(id); if (!p) throw new Error(`finger ${id} is not down (one call of this tool holds its fingers to its end)`); down.delete(id); await send('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: down.size ? [point([id, p])] : [] }); } };   // (named: that one lifts and the others stay; the protocol's text says otherwise, Chrome 159 does this)
  const path_ = async (s, at, rest) => {                       // at(0..1) -> each finger's place; rest: hold still before letting go
    const n = Math.max(2, Math.round(s * 60)), t0 = Date.now();
    at(0).forEach((p, i) => down.set(i, p)); await touch('touchStart');
    for (let i = 1; i <= n; i++) { await sleep(Math.max(0, i * s / n - (Date.now() - t0) / 1000)); at(i / n).forEach((p, k) => down.set(k, p)); await touch('touchMove'); }
    if (rest) await sleep(0.15), await touch('touchMove');
    await lift(...down.keys());
  };
  const mix = (a, b, t) => a + (b - a) * t;
  const tell = async (what, o) => {
    if (!phone) throw new Error(`${what}: the run was not started with --phone`);
    const r = await fetch(`http://127.0.0.1:${phone}/${what}`, { method: 'POST', body: JSON.stringify(o) });
    if (!r.ok) throw new Error(`${what}: ${await r.text()}`);
  };
  for (const c of text.startsWith('eval ') ? [text] : text.split(';').map(s => s.trim()).filter(Boolean)) {
    const [w, a, b] = c.split(/\s+/), v = c.split(/\s+/).slice(1).map(Number);
    if (w === 'move') { const x0 = x, y0 = y; for (let i = 1; i <= 8; i++) { x = x0 + (a - x0) * i / 8; y = y0 + (b - y0) * i / 8; await mouse('mouseMoved'); await sleep(0.02); } }
    else if (w === 'down') { held = a || 'left'; await mouse('mousePressed', { button: held, clickCount: 1 }); }
    else if (w === 'up') { const was = held; held = 'none'; await mouse('mouseReleased', { button: was, clickCount: 1 }); }
    else if (w === 'click') { x = +a; y = +b; await mouse('mouseMoved'); await sleep(0.05); held = 'left'; await mouse('mousePressed', { button: 'left', clickCount: 1 }); await sleep(+process.env.CLICK_S || 0.1); held = 'none'; await mouse('mouseReleased', { button: 'left', clickCount: 1 }); }
    else if (w === 'wheel') await mouse('mouseWheel', { deltaX: 0, deltaY: +a });
    else if (w === 'key') { await key('rawKeyDown', a); await sleep(+process.env.CLICK_S || 0.1); await key('keyUp', a); }
    else if (w === 'hold') { await key('rawKeyDown', a); await sleep(+b); await key('keyUp', a); }
    else if (w === 'tap') await path_(0.06, () => [[v[0], v[1]]]);
    else if (w === 'press') await path_(v[2] || 0.8, () => [[v[0], v[1]]]);
    else if (w === 'drag' || w === 'flick') await path_(v[4] || (w === 'flick' ? 0.15 : 0.4), t => [[mix(v[0], v[2], t), mix(v[1], v[3], t)]], w === 'drag');
    else if (w === 'pan2') await path_(v[4] || 0.4, t => [-30, 30].map(o => [mix(v[0], v[2], t) + o, mix(v[1], v[3], t)]), true);
    else if (w === 'pinch') await path_(v[4] || 0.4, t => [-0.5, 0.5].map(o => [v[0] + o * mix(v[2], v[3], t), v[1]]), true);
    else if (w === 'twist') await path_(v[4] || 0.5, t => [-0.5, 0.5].map(o => { const g = v[3] * t * Math.PI / 180; return [v[0] + o * v[2] * Math.cos(g), v[1] + o * v[2] * Math.sin(g)]; }), true);
    else if (w === 'finger') {
      if (a === 'up') await lift(+b);
      else { down.set(+b, [v[2], v[3]]); await touch(a === 'down' ? 'touchStart' : 'touchMove'); }
    }
    else if (w === 'rotate') await tell('turn', { angle: v[0] });
    else if (w === 'tilt') await tell('tilt', { alpha: v[0], beta: v[1], gamma: v[2] });
    else if (w === 'wait') await sleep(+a);
    else if (w === 'size') await send('Emulation.setDeviceMetricsOverride', { width: +a, height: +b, deviceScaleFactor: +c.split(/\s+/)[3] || 1, mobile: false });
    else if (w === 'reload') await send('Page.reload', {});
    else if (w === 'eval') console.log(JSON.stringify((await send('Runtime.evaluate', { expression: c.slice(5), returnByValue: true, awaitPromise: true })).result.value));
    else if (w === 'shot') { const r = await send('Page.captureScreenshot', { format: 'png' }); fs.writeFileSync(path.join(dir, a + '.png'), Buffer.from(r.data, 'base64')); }
    else throw new Error('unknown: ' + c);
  }
  ws.close();
})().catch(e => { console.log(e.message); process.exitCode = 1; });
