// Video export: the app's NV12 frames through the browser's own H.264 encoder (WebCodecs) into an .mp4 written here
// (../vkwgpu/video.cpp). The encoder's results arrive between the page's events, so everything runs on the main thread;
// the app's recorder thread waits for `state` (0 opening, 1 ready, 2 finished, -1 failed).
addToLibrary({
  $webVideo: {
    list: [],
    // The file: samples in one-second runs of picture and sound, the index first so that it plays while it loads.
    mp4(v) {
      const cat = parts => { const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0)); let at = 0; for (const p of parts) out.set(p, at), at += p.length; return out; };
      const n = (size, ...xs) => { const out = new Uint8Array(size * xs.length); xs.forEach((x, i) => { for (let k = 0; k < size; k++) out[i * size + k] = Math.floor(x / 2 ** (8 * (size - 1 - k))) & 255; }); return out; };
      const u8 = (...x) => n(1, ...x), u16 = (...x) => n(2, ...x), u32 = (...x) => n(4, ...x);
      const str = s => Uint8Array.from(s, c => c.charCodeAt(0)), zero = k => new Uint8Array(k);
      const box = (type, ...parts) => { const b = cat(parts); return cat([u32(b.length + 8), str(type), b]); };
      const full = (type, version, flags, ...parts) => box(type, u32(version * 2 ** 24 + flags), ...parts);
      const matrix = u32(0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000);
      const runs = xs => { const out = []; for (const x of xs) { const l = out[out.length - 1]; if (l && l[1] === x) l[0]++; else out.push([1, x]); } return out; };
      const table = rows => cat([u32(rows.length), u32(...rows.flat())]);
      const tracks = [];
      const vScale = Math.round(v.fps * 1000);
      tracks.push({
        scale: vScale, samples: v.video.map(s => ({ data: s.data, key: s.key, dur: 1000 })),
        shift: v.video.map((s, i) => (Math.round(s.time * v.fps / 1e6) - i) * 1000),
        head: tkhd => tkhd(0, v.w, v.h), handler: 'vide', media: full('vmhd', 0, 1, zero(8)),
        entry: box('avc1', zero(6), u16(1), zero(16), u16(v.w, v.h), u32(0x480000, 0x480000, 0), u16(1), zero(32), u16(24, 0xFFFF),
          box('avcC', v.videoInfo), box('colr', str('nclx'), u16(1, 1, 1), u8(0))),
      });
      if (v.audio.length) {
        const opus = v.audioCodec === 'opus', rate = opus ? 48000 : v.rate, info = v.audioInfo || new Uint8Array(0);
        const desc = (tag, ...parts) => { const b = cat(parts); return cat([u8(tag, 0x80, 0x80, 0x80, b.length), b]); };
        tracks.push({
          scale: rate, samples: v.audio.map(s => ({ data: s.data, dur: opus ? Math.round(s.dur * rate / 1e6) : 1024 })),
          head: tkhd => tkhd(0x100, 0, 0), handler: 'soun', media: full('smhd', 0, 0, zero(4)),
          entry: box(opus ? 'Opus' : 'mp4a', zero(6), u16(1), zero(8), u16(2, 16, 0, 0), u32(rate * 65536),
            opus ? box('dOps', u8(0, 2, info[11] || 0, info[10] || 0), u32(rate), u16(0), u8(0))
                 : full('esds', 0, 0, desc(3, u16(1), u8(0), desc(4, u8(0x40, 0x15, 0, 0, 0), u32(v.audioKbps * 1000, v.audioKbps * 1000), desc(5, info)), desc(6, u8(2))))),
        });
      }
      for (const t of tracks) {
        t.len = t.samples.reduce((s, x) => s + x.dur, 0);
        t.chunks = [];          // {first sample, how many, bytes, second}
        let time = 0;
        t.samples.forEach((s, i) => {
          const sec = Math.floor(time / t.scale); time += s.dur;
          let c = t.chunks[t.chunks.length - 1];
          if (!c || c.sec !== sec) t.chunks.push(c = { sec, first: i, count: 0, bytes: 0 });
          c.count++; c.bytes += s.data.length;
        });
      }
      const order = tracks.flatMap((t, k) => t.chunks.map(c => ({ t, c, k }))).sort((a, b) => a.c.sec - b.c.sec || a.k - b.k);
      const ms = Math.round(Math.max(...tracks.map(t => t.len / t.scale)) * 1000);
      const ftyp = box('ftyp', str('isom'), u32(0x200), str('isomiso2avc1mp41'));
      const moov = start => {
        let at = start;
        for (const o of order) o.c.at = at, at += o.c.bytes;
        if (at > 0xFFFFFFFF) throw new Error('the video is past 4 GB');
        return box('moov', full('mvhd', 0, 0, u32(0, 0, 1000, ms, 0x10000), u16(0x100), zero(10), matrix, zero(24), u32(tracks.length + 1)),
          ...tracks.map((t, k) => box('trak',
            t.head((volume, w, h) => full('tkhd', 0, 7, u32(0, 0, k + 1, 0, Math.round(t.len / t.scale * 1000)), zero(12), u16(volume, 0), matrix, u32(w * 65536, h * 65536))),
            box('mdia', full('mdhd', 0, 0, u32(0, 0, t.scale, t.len), u16(0x55C4, 0)), full('hdlr', 0, 0, u32(0), str(t.handler), zero(12), str('Sat Light Sim\0')),
              box('minf', t.media, box('dinf', full('dref', 0, 0, u32(1), full('url ', 0, 1))),
                box('stbl', full('stsd', 0, 0, u32(1), t.entry), full('stts', 0, 0, table(runs(t.samples.map(s => s.dur)))),
                  ...(t.shift && t.shift.some(x => x) ? [full('ctts', 1, 0, table(runs(t.shift).map(([c, x]) => [c, x < 0 ? x + 2 ** 32 : x])))] : []),
                  ...(t.shift ? [full('stss', 0, 0, table(t.samples.flatMap((s, i) => s.key ? [[i + 1]] : [])))] : []),
                  full('stsc', 0, 0, table(t.chunks.map((c, i) => [i + 1, c.count, 1]).filter((r, i, a) => !i || r[1] !== a[i - 1][1]))),
                  full('stsz', 0, 0, u32(0, t.samples.length), u32(...t.samples.map(s => s.data.length))),
                  full('stco', 0, 0, table(t.chunks.map(c => [c.at])))))))));
      };
      const start = ftyp.length + moov(0).length + 8, index = moov(start), bytes = order.reduce((s, o) => s + o.c.bytes, 0);
      return cat([ftyp, index, u32(bytes + 8), str('mdat'), ...order.flatMap(o => o.t.samples.slice(o.c.first, o.c.first + o.c.count).map(s => s.data))]);
    },
  },

  web_video_open__deps: ['$webVideo'],
  web_video_open__sig: 'iiidiiip',
  web_video_open__proxy: 'sync',
  web_video_open: (w, h, fps, kbps, rate, audioKbps, state) => {
    const v = { w, h, fps, rate, audioKbps, video: [], audio: [], heard: 0, err: '' }, id = webVideo.list.push(v) - 1;
    v.set = s => Atomics.store(HEAP32, state >> 2, s);
    v.fail = e => { v.err ||= String(e && e.message || e); v.set(-1); };
    const bytes = c => { const d = new Uint8Array(c.byteLength); c.copyTo(d); return d; };
    const plain = b => new Uint8Array(ArrayBuffer.isView(b) ? b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength) : b.slice(0));
    (async () => {
      if (!globalThis.VideoEncoder) throw new Error('this browser has no video encoder');
      let cfg;
      for (const codec of ['avc1.640034', 'avc1.640033', 'avc1.64002a', 'avc1.4d0033', 'avc1.42e033', 'avc1.42e02a']) {
        const c = { codec, width: w, height: h, bitrate: kbps * 1000, framerate: fps, latencyMode: 'quality', avc: { format: 'avc' } };
        if ((await VideoEncoder.isConfigSupported(c)).supported) { cfg = c; break; }
      }
      if (!cfg) throw new Error(`this browser has no H.264 encoder for ${w} x ${h}`);
      v.enc = new VideoEncoder({ error: v.fail, output: (c, m) => {
        if (m && m.decoderConfig && m.decoderConfig.description) v.videoInfo ||= plain(m.decoderConfig.description);
        v.video.push({ data: bytes(c), key: c.type === 'key', time: c.timestamp });
      } });
      v.enc.configure(cfg);
      if (rate && globalThis.AudioEncoder)
        for (const codec of ['mp4a.40.2', 'opus']) {        // (Chrome has AAC only where the system does)
          const c = { codec, sampleRate: rate, numberOfChannels: 2, bitrate: audioKbps * 1000 };
          if (!(await AudioEncoder.isConfigSupported(c)).supported) continue;
          v.audioCodec = codec;
          v.sound = new AudioEncoder({ error: v.fail, output: (a, m) => {
            if (m && m.decoderConfig && m.decoderConfig.description) v.audioInfo ||= plain(m.decoderConfig.description);
            v.audio.push({ data: bytes(a), dur: a.duration });
          } });
          v.sound.configure(c);
          break;
        }
      v.set(1);
    })().catch(v.fail);
    return id;
  },

  // How many frames wait in the encoder, or -1.
  web_video_write__deps: ['$webVideo'],
  web_video_write__sig: 'iippi',
  web_video_write__proxy: 'sync',
  web_video_write: (id, y, uv, index) => {
    const v = webVideo.list[id], n = v.w * v.h;
    if (v.err) return -1;
    try {
      v.frame ||= new Uint8Array(n * 3 / 2);
      v.frame.set(HEAPU8.subarray(y, y + n));
      v.frame.set(HEAPU8.subarray(uv, uv + n / 2), n);
      const f = new VideoFrame(v.frame, { format: 'NV12', codedWidth: v.w, codedHeight: v.h, timestamp: Math.round(index * 1e6 / v.fps),
        duration: Math.round(1e6 / v.fps), colorSpace: { primaries: 'bt709', transfer: 'bt709', matrix: 'bt709', fullRange: false } });
      v.enc.encode(f, { keyFrame: index % Math.max(1, Math.round(v.fps * 2)) === 0 });
      f.close();
    } catch (e) { v.fail(e); return -1; }
    return v.enc.encodeQueueSize;
  },

  web_video_sound__deps: ['$webVideo'],
  web_video_sound__sig: 'iipi',
  web_video_sound__proxy: 'sync',
  web_video_sound: (id, lr, frames) => {
    const v = webVideo.list[id];
    if (v.err) return -1;
    if (!v.sound) return 0;
    try {
      const data = new Float32Array(frames * 2);
      data.set(HEAPF32.subarray(lr >> 2, (lr >> 2) + frames * 2));
      const a = new AudioData({ format: 'f32', sampleRate: v.rate, numberOfFrames: frames, numberOfChannels: 2, timestamp: Math.round(v.heard * 1e6 / v.rate), data });
      v.heard += frames;
      v.sound.encode(a);
      a.close();
    } catch (e) { v.fail(e); return -1; }
    return 0;
  },

  web_video_close__deps: ['$webVideo', '$FS', '$UTF8ToString'],
  web_video_close__sig: 'vip',
  web_video_close__proxy: 'sync',
  web_video_close: (id, path) => {
    const v = webVideo.list[id], to = UTF8ToString(path);
    (async () => {
      if (v.err) throw new Error(v.err);
      await v.enc.flush();
      if (v.sound) await v.sound.flush();
      v.enc.close(); if (v.sound) v.sound.close();
      if (!v.video.length) throw new Error('no frames');
      FS.writeFile(to, webVideo.mp4(v), { canOwn: true });
      v.set(2);
    })().catch(v.fail).finally(() => { v.video = v.audio = []; v.frame = null; });
  },

  web_video_error__deps: ['$webVideo', '$stringToUTF8'],
  web_video_error__sig: 'vipi',
  web_video_error__proxy: 'sync',
  web_video_error: (id, out, cap) => stringToUTF8(webVideo.list[id].err || 'the video encoder stopped', out, cap),
});
