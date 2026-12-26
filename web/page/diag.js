// What a phone needs known before the program starts (window.Sat), and the notes that outlive a dead tab (window.Diag).
// A page that uses too much memory is killed at once: no error, no message, only the browser's grey face. So each step of
// the start is written down as it begins, in localStorage (the browser's own process keeps it), and the next visit shows how
// far the last one got, with a button that copies it. Nothing is sent anywhere. ?diag=1 shows it always. web/MOBILE.md.
(() => {
  const q = new URLSearchParams(location.search), on = k => q.has(k) ? q.get(k) !== '0' : null;
  const media = m => matchMedia(m).matches;
  // A finger is the main way in (a laptop with a touch screen has a mouse), and no mouse beside it: but some phones have a
  // pen, which counts as one, so a phone-sized screen is enough.
  const phone = on('phone') ?? (media('(pointer: coarse)') && (navigator.userAgentData?.mobile || !media('(any-pointer: fine)') || Math.min(screen.width, screen.height) <= 600));
  const Sat = window.Sat = { phone: !!phone, safe: false };

  const KEY = 'sat.trail', NOW = 'sat.now', KEEP = 220;
  const get = k => { try { return JSON.parse(localStorage.getItem(k)); } catch { return null; } };
  const put = (k, v) => { try { localStorage.setItem(k, JSON.stringify(v)); } catch { /* no storage */ } };
  const last = get(KEY), lastNow = get(NOW);
  const t0 = performance.now(), mb = b => Math.round((b || 0) / 1048576);
  const memory = () => {
    const M = window.Module || {}, m = { page: mb(performance.memory?.usedJSHeapSize) };
    if (M.satProgram) m.program = M.satProgram;      // (what it has taken of its memory, which is larger)
    if (M.webFiles) m.files = mb(M.webFiles.held());
    if (M.satGraphics) m.graphics = M.satGraphics;
    return m;
  };
  const trail = { at: new Date().toISOString(), url: location.search, state: 'starting', phone: Sat.phone, device: {}, steps: [] };
  const now = { t: 0, what: '', building: [], memory: {} };
  const pipes = new Set();
  let written = false;
  const write = () => { if (written) put(KEY, trail); };
  const note = what => {
    now.t = Math.round(performance.now() - t0), now.building = [...pipes], now.memory = memory();
    if (what) now.what = what;
    if (written) put(NOW, now);
  };
  const Diag = window.Diag = {
    last, step(what) {
      if (/^launches: (pad|deployment|entry) /.test(what)) return;     // (one line per pad: they say nothing here)
      const m = memory();
      trail.steps.push([Math.round(performance.now() - t0), what, m.program || 0, m.files || 0, m.graphics || 0, m.page]);
      if (trail.steps.length > KEEP) trail.steps.splice(120, 1);
      write(), note(what);
    },
    // A shader compile begins (1) or is back (0): the last ones begun are the first suspects.
    pipe(name, begins) { begins ? (pipes.add(name), now.lastBuilt = name) : pipes.delete(name); note(); },
    device(o) { Object.assign(trail.device, o); write(); },
    // 'stopped' (the device lost, the program aborted) is the visit's last word: leaving the page afterwards changes nothing.
    state(s) { if (trail.state === 'stopped') return; trail.state = s; write(), note(); },
    now: () => now.what, trail: () => text(trail, now),
  };

  // Which of the last visit's ends calls for the panel. Another tab may have the app open: that one holds a lock.
  const ended = async () => {
    if (!last) return '';
    const alive = navigator.locks && !(await new Promise(r => navigator.locks.request('sat.running', { ifAvailable: true }, l => { r(!!l); return l ? new Promise(() => {}) : null; }).catch(() => r(true))));
    if (alive || last.state === 'left' || last.state === 'hidden' || last.state === 'closed') return '';
    return last.state;
  };
  const secs = ms => (ms / 1000).toFixed(1) + ' s';
  function text(t, n) {
    const d = t.device, l = [`Sat Light Sim: ${t.state} (${t.at}${t.url})`, `last step: ${n?.what || '-'} at ${secs(n?.t || 0)}`,
      `shaders being built then: ${n?.building?.join(', ') || 'none'}${n?.lastBuilt ? `; begun last: ${n.lastBuilt}` : ''}`,
      `memory then (MB): ${Object.entries(n?.memory || {}).map(([k, v]) => `${k} ${v}`).join(', ')}`, `phone mode: ${t.phone}${t.safe ? ', safe start' : ''}`];
    for (const [k, v] of Object.entries(d)) l.push(`${k}: ${typeof v === 'object' ? JSON.stringify(v) : v}`);
    l.push('steps (seconds, step, MB: program / files / graphics / page):');
    for (const [ms, what, a, b, c, e] of t.steps) l.push(`${(ms / 1000).toFixed(1).padStart(6)}  ${what}  ${a}/${b}/${c}/${e}`);
    if (t.after) l.push('', 'the visit before this one, which it goes on from: ' + t.after);
    return l.join('\n');
  }
  // The panel, before anything is loaded: resolves when the visitor has chosen.
  Diag.ask = async () => {
    const how = await ended(), always = on('diag');
    Sat.badEnd = !!how;
    if (always === false || (!how && !always) || !last) return;
    const box = document.getElementById('diag'), body = text(last, lastNow);
    const said = how === 'running' ? `The last visit stopped while it was running, ${secs(lastNow?.t || 0)} after it began.`
      : how ? `The last visit did not get through. It stopped at: ${lastNow?.what || last.steps.at(-1)?.[1] || 'the very start'}`
        : 'Notes of the last visit.';
    box.querySelector('p').textContent = said;
    box.querySelector('pre').textContent = body;
    box.hidden = false;
    await new Promise(done => {
      box.onclick = async e => {
        const b = e.target.closest('button');
        if (!b) return;
        if (b.name === 'copy') {
          // (a frame of another site may not use the clipboard's own interface: there the old way, which copies what is
          // selected and must come first, within the click)
          box.querySelector('details').open = true;
          getSelection().selectAllChildren(box.querySelector('pre'));
          const done = document.execCommand('copy') || await navigator.clipboard.writeText(body).then(() => true, () => false);
          b.textContent = done ? 'Copied' : 'Selected: copy it from there';
          return;
        }
        Sat.safe = b.name === 'safe';
        box.hidden = true, done();
      };
    });
  };
  // From here on this visit writes its own.
  // This visit goes on where the last one lost the graphics (boot.js, startOver): nobody is asked, but its notes stay, below this one's.
  Diag.follows = why => { if (last) trail.after = `${why || ''}\n${text({ ...last, after: '' }, lastNow)}`.slice(0, 30000); };
  Diag.begin = () => {
    written = true;
    trail.safe = Sat.safe, trail.phone = Sat.phone;
    trail.device.browser = navigator.userAgent;
    trail.device.screen = `${screen.width}x${screen.height} at ${devicePixelRatio}, window ${innerWidth}x${innerHeight}`;
    trail.device.cores = navigator.hardwareConcurrency, trail.device.memory = (navigator.deviceMemory || '?') + ' GB';
    navigator.userAgentData?.getHighEntropyValues?.(['model', 'platform', 'platformVersion', 'fullVersionList', 'bitness', 'architecture']).then(v => Diag.device({
      model: `${v.model || ''} ${v.platform || ''} ${v.platformVersion || ''} ${v.architecture || ''} ${v.bitness || ''}`, version: (v.fullVersionList || []).map(b => `${b.brand} ${b.version}`).filter(b => !/Not/.test(b)).join(', ') })).catch(() => {});
    Diag.step('page');
    // A phone's browser drops a page nobody looks at: that is no crash of ours.
    let shown = trail.state;
    addEventListener('visibilitychange', () => {
      if (document.hidden) shown = trail.state === 'hidden' ? shown : trail.state, Diag.state('hidden');
      else if (trail.state === 'hidden') Diag.state(shown);
    });
    addEventListener('pagehide', () => Diag.state('left'));
    addEventListener('pageshow', e => { if (e.persisted) Diag.state(shown); });
    setInterval(() => note(), 3000);
  };
  if (on('phone') !== null) console.log(`phone mode ${Sat.phone ? 'on' : 'off'} by the address`);
})();
