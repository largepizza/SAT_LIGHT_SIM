// Put into the page by `run.js --probe` (serve.js, before every other script): records what reaches the speakers, on the
// browser's audio thread, and holds the page's thread as a slow phone does. Read by tools/sound_gaps.py.
//   ?block=phone   a stretch of work after every turn of the page: 75 - 137 ms, 6 s of 200 - 280 ms in every 20, one of 700 every 10 s
//   ?block=<ms>    that much every time;  ?block=0  none
//   ?busy=<n>      n workers that never rest: every core taken, as on a phone
(() => {
  const q = new URLSearchParams(location.search), kind = q.get('block') || '0', t0 = performance.now();
  if (kind !== '0') {
    let last = 0, n = 0, sum = 0, most = 0;
    const turn = () => {
      const t = performance.now(), s = (t - t0) / 1000;
      let ms = +kind || (s % 20 > 14 ? 200 + 80 * Math.random() : 75 + 62 * Math.random());
      if (!+kind && s - last > 10) last = s, ms = 700;
      while (performance.now() - t < ms);
      n++, sum += ms, most = Math.max(most, ms);
      setTimeout(turn, 4);
    };
    // (from the app's first frames on: the start would take minutes)
    const wait = setInterval(() => { if (window.Module?.vkwStarted) clearInterval(wait), turn(); }, 200);
    setInterval(() => { console.log(`probe: ${n} blocks, ${Math.round(sum / Math.max(n, 1))} ms on average, ${Math.round(most)} at most`); n = sum = most = 0; }, 10000);
  }
  if (+q.get('busy')) {
    const spin = URL.createObjectURL(new Blob(['onmessage = () => { for (let x = 1; ;) x = Math.sin(x) + 1; }'], { type: 'text/javascript' }));
    const wait = setInterval(() => { if (!window.Module?.vkwStarted) return; clearInterval(wait); for (let i = 0; i < +q.get('busy'); i++) new Worker(spin).postMessage(0); console.log(`probe: ${q.get('busy')} busy workers`); }, 200);
  }
  const code = `registerProcessor('probe', class extends AudioWorkletProcessor {
    constructor() { super(); this.b = new Float32Array(48000), this.n = 0; }
    process([i], [o]) {
      const l = i[0], r = i[1] || l;
      for (let k = 0; k < 128; k++) this.b[this.n++] = l ? (l[k] + r[k]) / 2 : 0;
      if (this.n + 128 > this.b.length) this.port.postMessage(this.b.slice(0, this.n)), this.n = 0;
      return true;
    } });`;
  const url = URL.createObjectURL(new Blob([code], { type: 'text/javascript' })), connect = AudioNode.prototype.connect;
  let busy = 0, calls = 0;
  AudioNode.prototype.connect = function (to, ...a) {
    if (to instanceof AudioDestinationNode && !this.probed) {
      this.probed = true;
      this.context.audioWorklet.addModule(url).then(() => {
        const p = new AudioWorkletNode(this.context, 'probe', { channelCount: 2, channelCountMode: 'explicit' });
        p.port.onmessage = e => fetch(`__out/sound/${Date.now()}_${this.context.sampleRate}.f32`, { method: 'POST', body: e.data }).catch(() => {});
        connect.call(this, p), connect.call(p, to);
        console.log('probe: recording at ' + this.context.sampleRate + ' Hz');
      });
    }
    return connect.call(this, to, ...a);
  };
  // miniaudio's own device: the time its callback takes of the page's thread
  const d = Object.getOwnPropertyDescriptor(ScriptProcessorNode.prototype, 'onaudioprocess');
  Object.defineProperty(ScriptProcessorNode.prototype, 'onaudioprocess', { ...d, set(f) {
    console.log('probe: a ScriptProcessorNode of ' + this.bufferSize + ' frames');
    d.set.call(this, e => { const t = performance.now(); f(e); busy += performance.now() - t, calls++; });
    setInterval(() => { console.log(`probe: the page's thread mixed ${calls} blocks in ${busy.toFixed(1)} ms, ${(busy / (calls * e_ms(this))).toFixed(1)} ms a second of sound`); busy = calls = 0; }, 10000);
  } });
  const e_ms = n => n.bufferSize / n.context.sampleRate;
})();
