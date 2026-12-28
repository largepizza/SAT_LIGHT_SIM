// The app's read-only files (assets/, shaders/, data): every one exists in the in-memory file system from the start,
// with its real size and no contents; opening one fetches it, and the opening thread waits for that and nothing else.
addToLibrary({
  $webFiles: {
    base: 'files/',
    // index: {path: size}, or {path: [size, deflated, parts, checksum]} in a packed site (web/tools/pack.py).
    // over: folders of the index whose files take the place of the app's own of the same name (the phone's smaller maps:
    // web/MOBILE.md); a folder that is not asked for is not there. Called from the page's preRun.
    mount(root, index, over = []) {
      const folder = p => /^phone[.\w]*\//.exec(p)?.[0], use = new Map(), own = p => webFiles.base + p.split('/').map(encodeURIComponent).join('/');
      for (const p of Object.keys(index)) if (!folder(p)) use.set(p, p);
      for (const o of over) for (const p of Object.keys(index)) if (folder(p) === o) use.set(p.slice(o.length), p);
      for (const [p, from] of use) {
        const size = index[from];
        const full = root + '/' + p, dir = full.slice(0, full.lastIndexOf('/'));
        FS.mkdirTree(dir);
        const n = FS.create(full, 0o666);
        const e = Array.isArray(size) ? size : [size, 0, 1, ''];
        n.usedBytes = e[0];
        n.webPack = e;
        n.webUrl = n.webSrc = own(from);
        n.webOpen = 0;
        n.stream_ops = { ...n.stream_ops, open: webFiles.opened, close: webFiles.closed };
      }
    },
    // Read and closed, a file's bytes go: the app has what it wants of them (textures, mostly: 500 MB), and the browser's
    // own cache has the file for the next time. Not one the app writes to.
    opened(s) { s.node.webOpen++; s.node.webSeen = true; if (s.flags & 3) s.node.webSrc = null; },
    closed(s) {
      const n = s.node;
      if (--n.webOpen || !n.webSrc || n.usedBytes < (Module.phone ? 2e5 : 1e6)) return;
      clearTimeout(n.webTimer);
      n.webTimer = setTimeout(() => { if (!n.webOpen && n.webSrc && !n.webUrl) webFiles.drop(n); }, Module.phone ? 1000 : 60000);
    },
    drop(n) { webFiles.free(n.contents); n.contents = null, n.webFetch = null, n.webUrl = n.webSrc; webFiles.here.delete(n); },
    // An array's memory goes now. Left to the garbage collector, 84 MB of read files and their pieces stayed for minutes.
    free(a) { try { a?.buffer.transfer?.(0); } catch (e) {} },
    // What the files take in JavaScript's memory now (bytes), and those of them the app has not opened yet.
    here: new Set(),
    held(unopened) { let b = 0; for (const n of webFiles.here) if (n.contents && !(unopened && n.webSeen)) b += n.contents.length; return b; },
    // The files the app will open while it starts, fetched side by side in that order (web/tools/first_files.py). One
    // connection of a plain server's six is left for what the app waits for. A phone has not the memory for all of them at
    // once: it stays a few files ahead of the app (the budget), and gives up on one the app did not want after all.
    ahead(root, list) {
      const nodes = list.map(p => webFiles.pending(root + '/' + p)).filter(Boolean)[Symbol.iterator](), budget = Module.phone ? 32e6 : Infinity;
      const room = async size => {
        for (let t = performance.now(); webFiles.held(true) + size > budget && webFiles.held(true); await new Promise(r => setTimeout(r, 50)))
          if (performance.now() - t > 15000) { for (const n of webFiles.here) if (!n.webSeen && !n.webOpen) { webFiles.drop(n); break; } t = performance.now(); }
      };
      // (a phone: two more for the small files alone, 400 of them, 7 MB. Behind the large ones the app waited for each: 4 s.)
      if (Module.phone) for (let i = 0, small = list.map(p => webFiles.pending(root + '/' + p)).filter(n => n && n.usedBytes < 2e5)[Symbol.iterator](); i < 2; i++) (async () => {
        for (const n of small) if (n.webUrl && !n.webFetch) await webFiles.fetch(n);
      })();
      for (let i = 0; i < (Module.phone ? 3 : 5); i++) (async () => {
        for (const n of nodes) if (n.webUrl) { if (n.usedBytes > 1e6) await room(n.usedBytes); if (n.webUrl && !(Module.phone && n.webSeen)) await webFiles.fetch(n); }   // (seen: read and dropped again while this waited)
      })();
    },
    // Forget what was fetched under a folder: the next open gets the server's current file (`shaders reload`).
    forget(dir) {
      for (const n of Object.values(FS.lookupPath(dir).node.contents))
        if (n.webSrc) webFiles.drop(n), n.webUrl = n.webSrc + '?t=' + Date.now();
    },
    // a node whose contents are still on the server, or null
    pending(path) {
      try { const n = FS.lookupPath(path, { follow: true }).node; return n && n.webUrl ? n : null; } catch (e) { return null; }
    },
    // A connection that breaks costs a wait, twice as long each time; the last try waits until the page is looked at (a phone cuts one in the
    // background off) and has a connection. After it the file is given up (false), but never while the app starts, nor one it asked for then:
    // a visit went on without the Earth's map, black to its end, because its connection had broken for a minute.
    late: new Set(),     // (what the loading screen speaks of: Module.webLate, boot.js)
    async again(n, tries) {
      if (tries > 3 && Module.vkwStarted && !n.webMust) return false;
      const nap = ms => new Promise(r => setTimeout(r, ms));
      if (tries > 1) webFiles.late.add(n), webFiles.tellLate();
      await nap(250 << Math.min(tries, 4));
      if (tries > 2) {
        while (document.hidden) await nap(200);
        for (let t = 0; !navigator.onLine && t < 10000; t += 200) await nap(200);     // (a phone on a cable is "offline", and reaches its server)
      }
      return true;
    },
    onTime(n) { if (webFiles.late.delete(n)) webFiles.tellLate(); },
    tellLate() { let must = 0; for (const n of webFiles.late) must += !!n.webMust; Module.webLate?.(webFiles.late.size, must); },
    // One stored part, piece by piece, however often its connection breaks: the next one starts over and leaves out what has come.
    part(n, u, cache) {
      let body = null, stop, got = 0, skip = 0, tries = 0, still = 0, waits = false, first;
      // A dead connection may never say so: 20 s without a byte end it (90 s without an answer: it may be waiting its turn).
      const watch = setInterval(() => { if (!waits || document.hidden) still = 0; else if (++still > (body ? 20 : 90)) still = 0, stop.abort(new Error('nothing came any more')); }, 1000);
      const open = async () => {
        stop = new AbortController();
        const r = await fetch(u, { signal: stop.signal, cache });
        if (r.ok) return skip = got, r.body.getReader();
        throw Object.assign(new Error(`${u}: HTTP ${r.status}`), { final: r.status < 500 && r.status !== 408 && r.status !== 429 });
      };
      const it = {
        end() { clearInterval(watch); waits = false; stop?.abort(); },
        async read() {     // -> a piece, or null at the end
          for (;;) try {
            waits = true;
            body ||= await (first || open());
            first = null;
            const { done, value } = await body.read();
            waits = false, still = 0;
            if (done) return null;
            const cut = Math.min(skip, value.length);
            skip -= cut;
            if (cut === value.length) { webFiles.free(value); continue; }
            got += value.length - cut, tries = 0;
            webFiles.onTime(n);
            return cut ? value.subarray(cut) : value;
          } catch (e) {
            waits = false, still = 0, body = first = null;
            if (e.final || !await webFiles.again(n, ++tries)) throw Object.assign(e, { final: true });
          }
        },
      };
      (first = open()).catch(() => {});     // (side by side with the other parts; read() has the error)
      return it;
    },
    // a file's bytes. webPack: [size, deflated, parts, checksum], how web/tools/pack.py stored it
    async get(n) {
      for (let i = 1; ; i++) try { return await webFiles.whole(n, i > 1 ? 'reload' : 'default'); } catch (e) {
        if (e.final || i > 3) throw e;
        console.warn(`[files] ${n.name} came damaged (${e.message}): once more`);
        await new Promise(r => setTimeout(r, 500 << i));
      }
    },
    async whole(n, cache) {
      const url = n.webUrl, [size, small, parts, sum] = n.webPack, v = sum ? '?v=' + sum : '';
      const all = Array.from({ length: parts }, (_, i) => webFiles.part(n, (parts > 1 ? `${url}.${i}` : url) + v, cache));
      // Straight into an array of the file's size: collected first, a file would be in memory twice.
      let out = new Uint8Array(size), at = 0;
      const put = value => {
        if (at + value.length > out.length) { const more = new Uint8Array(at + value.length); more.set(out.subarray(0, at)); out = more; }   // (changed on a test server)
        out.set(value, at), at += value.length;
        webFiles.free(value);
      };
      try {
        if (small) {
          const { readable, writable } = new DecompressionStream('deflate-raw');
          // (not pipeTo: it leaves every piece to the garbage collector)
          const w = writable.getWriter(), r = readable.getReader();
          const fill = (async () => {
            try {
              for (const p of all) for (let value; (value = await p.read());) {
                await w.write(value);
                webFiles.free(value);
              }
              await w.close();
            } catch (e) { w.abort(e).catch(() => {}); throw e; }
          })();
          const take = (async () => { for (let a; !(a = await r.read()).done;) put(a.value); })();
          fill.catch(() => {}), take.catch(() => {});
          await fill, await take;
        } else for (const p of all) for (let value; (value = await p.read());) put(value);
      } finally { for (const p of all) p.end(); }
      if (sum && at !== size) throw new Error(`${at} bytes of ${size}`);
      return at === out.length ? out : out.slice(0, at);
    },
    // -> true, or false for one that did not come (again() above; or the server has not got it): its open fails (EIO, so the app says what it
    // misses), and a later open asks again.
    fetch(n) {
      if (performance.now() < n.webAgain) return Promise.resolve(false);
      return n.webFetch || (n.webFetch = (async () => {
        const t = performance.now();
        const b = await webFiles.get(n);
        n.contents = b;
        n.usedBytes = b.length;
        webFiles.here.add(n);
        webFiles.loaded = (webFiles.loaded || 0) + b.length;
        webFiles.count = (webFiles.count || 0) + 1;
        webFiles.ms = (webFiles.ms || 0) + performance.now() - t;
        n.webUrl = null;
        return true;
      })().catch(e => { console.error(`[files] ${n.name} is missing: ${e.message}`); n.webFetch = null; n.webAgain = performance.now() + 10000; return false; }).finally(() => webFiles.onTime(n)));
    },
  },
  $webFiles__deps: ['$FS', '$UTF8ToString', '$PThread'],
  // (text, workers: the page's memory account, boot.js)
  $webFiles__postset: "Module['webFiles'] = webFiles; webFiles.text = UTF8ToString; webFiles.workers = () => [Object.keys(PThread.pthreads).length, PThread.unusedWorkers.length];",

  __syscall_openat__deps: ['$FS', '$SYSCALLS', '$webFiles'],
  __syscall_openat__sig: 'iipip',
  __syscall_openat__proxy: 'sync',
  __syscall_openat__async: 'auto',
  __syscall_openat: (dirfd, path, flags, varargs) => {
    try {
      path = SYSCALLS.calculateAt(dirfd, SYSCALLS.getStr(path));
      const mode = varargs ? {{{ makeGetValue('varargs', 0, 'i32') }}} : 0;
      const open = () => {
        try { return FS.open(path, flags, mode).fd; } catch (e) { if (e.name !== 'ErrnoError') throw e; return -e.errno; }
      };
      const n = webFiles.pending(path);
      if (!n) return open();
      if (!Module.vkwStarted || /\/shaders\//.test(path)) n.webMust = true;     // (without a shader it asked for the app can only stop)
      return webFiles.fetch(n).then(ok => ok ? open() : -{{{ cDefs.EIO }}});
    } catch (e) {
      if (e.name !== 'ErrnoError') throw e;
      return -e.errno;
    }
  },
});
