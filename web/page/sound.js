// The browser's audio thread: plays the ring that the mixing thread fills (web/vkwgpu/sound.cpp, which has the layout of ctl).
// Nothing here waits for the page. A ring that runs dry fades out over one block, and plays on once `resume` frames are there:
// starting at the first block that comes would chop the sound for as long as the mixing is behind.
registerProcessor('sat-sound', class extends AudioWorkletProcessor {
  constructor({ processorOptions: o }) {
    super();
    this.ctl = new Int32Array(o.memory, o.ctl, 16);
    this.ring = new Float32Array(o.memory, o.ring, o.frames * 2);
    this.mask = o.frames - 1;
    this.on = false;            // playing (false: waiting for the ring to fill)
    this.begun = false;         // the wait before the very first sound is no gap
    this.last = [0, 0];
  }
  process(_, [[left, right]]) {
    const c = this.ctl, n = left.length, r = Atomics.load(c, 1), here = (Atomics.load(c, 0) - r) | 0;
    Atomics.add(c, 6, 1);
    if (here < Atomics.load(c, 4)) Atomics.store(c, 4, here);
    if (this.on ? here >= n : here >= Math.max(n, Atomics.load(c, 5))) {
      const start = !this.on;
      for (let i = 0; i < n; i++) {
        const k = ((r + i) & this.mask) * 2, g = start ? i / n : 1;
        left[i] = this.ring[k] * g, right[i] = this.ring[k + 1] * g;
      }
      Atomics.store(c, 1, (r + n) | 0);
      this.on = this.begun = true;
      this.last[0] = left[n - 1], this.last[1] = right[n - 1];
      return true;
    }
    if (this.on) {
      for (let i = 0; i < n; i++) { const g = 1 - (i + 1) / n; left[i] = this.last[0] * g, right[i] = this.last[1] * g; }
      Atomics.add(c, 2, 1);
      this.on = false;
    }
    if (this.begun) Atomics.add(c, 3, n);
    return true;
  }
});
