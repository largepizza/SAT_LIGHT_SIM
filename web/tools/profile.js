// Where a running test page's threads spend their time: Chrome's sampling profiler on the page and every worker.
// A wait counts for the function that waits.
//   node web/tools/profile.js <DevTools port> [seconds=5] [functions=40]
const [port, seconds = 5, top = 40] = process.argv.slice(2).map(Number);
(async () => {
  const pages = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
  const page = pages.find(p => p.type === 'page' && p.url.startsWith('http'));
  const ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((r, x) => { ws.onopen = r; ws.onerror = x; });
  let id = 0; const wait = new Map(), sessions = [undefined];
  ws.onmessage = m => {
    const d = JSON.parse(m.data);
    if (d.method === 'Target.attachedToTarget') sessions.push(d.params.sessionId);
    else if (wait.has(d.id)) wait.get(d.id)(d.result || {}), wait.delete(d.id);
  };
  const send = (method, params = {}, sessionId) => new Promise(r => { wait.set(++id, r); ws.send(JSON.stringify({ id, method, params, sessionId })); });
  await send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: true });
  await new Promise(r => setTimeout(r, 500));
  const all = (f, ms) => Promise.all(sessions.map(s => Promise.race([f(s), new Promise(r => setTimeout(r, ms))])));
  await all(async s => { await send('Profiler.enable', {}, s); await send('Profiler.setSamplingInterval', { interval: 1000 }, s); await send('Profiler.start', {}, s); }, 3000);
  await new Promise(r => setTimeout(r, seconds * 1000));
  const profiles = await all(s => send('Profiler.stop', {}, s), 20000);
  const self = [new Map(), new Map()], total = [0, 0];
  const inside = new Map();                               // the page's thread: time in a function and what it calls
  const waits = /futex|__wait|mutex|cond_|condition_variable|pthread|timedwait|unique_lock|lock_guard|await|sleep/;
  let busyThreads = 0;
  profiles.forEach((p, i) => {
    if (!p || !p.profile) return;
    const kind = i ? 1 : 0, names = new Map(p.profile.nodes.map(n => [n.id, n.callFrame.functionName || '(anonymous)']));
    const parent = new Map(p.profile.nodes.flatMap(n => (n.children || []).map(c => [c, n.id])));
    const who = s => { let n = s; while (n !== undefined && waits.test(names.get(n))) n = parent.get(n); return `waiting: ${names.get(n)}`; };
    let busy = 0;
    p.profile.samples.forEach((s, k) => {
      const own = names.get(s), ms = p.profile.timeDeltas[k] / 1000, name = waits.test(own) ? who(s) : own;
      if (name === '(idle)' || name === '(program)') return;
      self[kind].set(name, (self[kind].get(name) || 0) + ms); total[kind] += ms;
      if (!name.startsWith('waiting: ')) busy += ms;
      if (!i) for (let n = s, seen = new Set(); n !== undefined; n = parent.get(n)) {
        const f = names.get(n);
        if (!seen.has(f)) seen.add(f), inside.set(f, (inside.get(f) || 0) + ms);
      }
    });
    busyThreads += i && busy > seconds * 100;
  });
  for (const [k, what] of [[0, 'page'], [1, `${sessions.length - 1} workers, ${busyThreads} busy over 10 %`]]) {
    console.log(`${what}: ${(total[k] / 1000).toFixed(1)} s in ${seconds} s`);
    [...self[k]].sort((a, b) => b[1] - a[1]).slice(0, top).forEach(([n, ms]) => console.log(`  ${(ms / total[k] * 100).toFixed(1).padStart(5)} %  ${n.slice(0, 150)}`));
  }
  console.log('page, with what each calls (ms):');
  [...inside].sort((a, b) => b[1] - a[1]).slice(0, top * 2).forEach(([n, ms]) => console.log(`  ${ms.toFixed(0).padStart(6)}  ${n.slice(0, 150)}`));
  ws.close();
})().catch(e => { console.error(String(e)); process.exit(1); });
