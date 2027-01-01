// Chrome played as a phone (run.js --phone [WxH@density]): its screen, its fingers, its attitude sensor and its name.
// What Chrome is told holds only while one DevTools connection stays open, so run.js keeps this one and serves it to
// input.js on a port of its own (live.json: "phone"): POST /turn {angle}, POST /tilt {alpha, beta, gamma}.
// It is not a phone: the graphics card, the memory limits, the touch hardware and the sensors' noise are the PC's.
const http = require('http');
exports.parse = s => {
  const m = /^(\d+)x(\d+)(?:@([\d.]+))?$/.exec(s || '360x780@2.75');       // CSS pixels @ device pixels per CSS pixel
  if (!m) throw new Error(`--phone ${s}: WxH@density in CSS pixels, for example 360x780@2.75`);
  return { w: +m[1], h: +m[2], density: +m[3] || 1 };
};
const UA = v => `Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/${v}.0.0.0 Mobile Safari/537.36`;
exports.connect = async port => {
  let tab;
  for (let i = 0; i < 100 && !tab; i++) {
    try { tab = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(t => t.type === 'page'); } catch (e) {}
    if (!tab) await new Promise(r => setTimeout(r, 100));
  }
  if (!tab) throw new Error('Chrome opened no page');
  const ws = new WebSocket(tab.webSocketDebuggerUrl), waits = new Map();
  let n = 0;
  await new Promise((r, x) => { ws.onopen = r; ws.onerror = () => x(new Error('no DevTools connection')); });
  const on = new Map();                                                      // events the caller wants: name -> function(params)
  ws.onmessage = m => { const d = JSON.parse(m.data), w = waits.get(d.id); if (w) waits.delete(d.id), w(d); else on.get(d.method)?.(d.params); };
  const send = (method, params = {}, sessionId) => new Promise((ok, no) => {
    const id = ++n; waits.set(id, d => d.error ? no(new Error(`${method}: ${d.error.message}`)) : ok(d.result));
    ws.send(JSON.stringify({ id, method, params, sessionId }));
  });
  return { send, on, close: () => ws.close() };
};
// Sets the phone up in the browser's first (blank) page, then opens `url` in it.
exports.start = async (port, spec, url) => {
  const { send, on, close } = await exports.connect(port);
  // Turned to `angle` (as screen.orientation.angle: 90 = the top of the phone to the left). w x h is the size at 0.
  const turn = async angle => {
    angle = ((angle % 360) + 360) % 360;
    const side = angle % 180 !== 0, w = side ? spec.h : spec.w, h = side ? spec.w : spec.h;
    // (a phone's 0 is upright; a w x h that lies on its side is taken as a tablet that is at home that way)
    const tall = h >= w, type = (tall ? 'portrait' : 'landscape') + (angle >= 180 ? 'Secondary' : 'Primary');
    await send('Emulation.setDeviceMetricsOverride', { width: w, height: h, deviceScaleFactor: spec.density, mobile: true, screenWidth: w, screenHeight: h,
      screenOrientation: { type, angle } });
  };
  // The attitude sensor (the angles of a deviceorientation event, degrees). Both kinds of event, as Chrome on Android sends:
  // made by hand, because the DevTools override reaches only the kind without a compass.
  let tilt = null;
  const tiltTo = async a => {
    tilt = a;
    const ini = JSON.stringify({ alpha: +a.alpha || 0, beta: +a.beta || 0, gamma: +a.gamma || 0 });
    await send('Runtime.evaluate', { expression: `(() => { const v = ${ini};
      dispatchEvent(new DeviceOrientationEvent('deviceorientationabsolute', { ...v, absolute: true }));
      dispatchEvent(new DeviceOrientationEvent('deviceorientation', { ...v, absolute: false })); })()` });
  };
  setInterval(() => { if (tilt) tiltTo(tilt).catch(() => {}); }, 50).unref();      // (a sensor goes on sending)
  const { product } = await send('Browser.getVersion'), v = (/\/(\d+)/.exec(product) || [0, '150'])[1];
  const pose = async sid => {
    await send('Emulation.setUserAgentOverride', { userAgent: UA(v), platform: 'Linux armv81', userAgentMetadata: {
      brands: [{ brand: 'Google Chrome', version: v }, { brand: 'Chromium', version: v }], platform: 'Android', platformVersion: '14.0.0',
      architecture: '', model: 'SM-S901U', mobile: true } }, sid);
    await send('Emulation.setTouchEmulationEnabled', { enabled: true, maxTouchPoints: 5 }, sid);
  };
  await pose();
  // A frame of another site (ITCH=1, as on itch.io) is a target of its own that inherits none of this: it is held at its start and told too.
  on.set('Target.attachedToTarget', async ({ sessionId, targetInfo }) => {
    if (targetInfo.type === 'iframe') await pose(sessionId).catch(e => console.log('phone: the frame was not told:', e.message));
    send('Runtime.runIfWaitingForDebugger', {}, sessionId).catch(() => {});
  });
  await send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true });
  await send('Emulation.setEmitTouchEventsForMouse', { enabled: false }).catch(() => {});
  await turn(0);
  await send('Page.navigate', { url });
  const server = http.createServer((q, r) => {
    const parts = [];
    q.on('data', c => parts.push(c));
    q.on('end', async () => {
      try {
        const o = JSON.parse(Buffer.concat(parts).toString() || '{}');
        if (q.url === '/turn') await turn(+o.angle || 0);
        else if (q.url === '/tilt') await tiltTo(o);
        else throw new Error('unknown: ' + q.url);
        r.end('ok');
      } catch (e) { r.statusCode = 400; r.end(e.message); }
    });
  });
  await new Promise(r => server.listen(0, '127.0.0.1', r));
  server.unref();
  return { control: server.address().port, close };
};
