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
    // a file's bytes: [size, deflated, parts, checksum] says how web/tools/pack.py stored it
    async get(url, [size, small, parts, sum]) {
      const one = async u => {
        for (let i = 0; ; i++) {
          const r = await fetch(u).catch(e => i < 3 ? null : Promise.reject(e));
          if (r && r.ok) return r;
          if (r && (r.status < 500 || i >= 3)) throw new Error(`${u}: HTTP ${r.status}`);
          await new Promise(t => setTimeout(t, 500 << i));
        }
      };
      const v = sum ? '?v=' + sum : '';
      const rs = await Promise.all(Array.from({ length: parts }, (_, i) => one((parts > 1 ? `${url}.${i}` : url) + v)));
      // Straight into an array of the file's size: collected first, a file would be in memory twice.
      let out = new Uint8Array(size), at = 0;
      const take = async body => {
        for (const r = body.getReader();;) {
          const { done, value } = await r.read();
          if (done) return;
          if (at + value.length > out.length) { const more = new Uint8Array(at + value.length); more.set(out.subarray(0, at)); out = more; }   // (changed on a test server)
          out.set(value, at), at += value.length;
          webFiles.free(value);
        }
      };
      if (small) {
        const { readable, writable } = new DecompressionStream('deflate-raw');
        // (not pipeTo: it leaves every piece to the garbage collector)
        const w = writable.getWriter(), fill = (async () => {
          for (const res of rs) for (const r = res.body.getReader();;) {
            const { done, value } = await r.read();
            if (done) break;
            await w.write(value);
            webFiles.free(value);
          }
          await w.close();
        })();
        await Promise.all([fill, take(readable)]);
      } else for (const r of rs) await take(r.body);
      return at === out.length ? out : out.slice(0, at);
    },
    // -> true, or false for one that did not come: its open fails (EIO, so the app says what it misses), and a later open asks again.
    fetch(n) {
      if (performance.now() < n.webAgain) return Promise.resolve(false);
      return n.webFetch || (n.webFetch = (async () => {
        const t = performance.now();
        const b = await webFiles.get(n.webUrl, n.webPack);
        n.contents = b;
        n.usedBytes = b.length;
        webFiles.here.add(n);
        webFiles.loaded = (webFiles.loaded || 0) + b.length;
        webFiles.count = (webFiles.count || 0) + 1;
        webFiles.ms = (webFiles.ms || 0) + performance.now() - t;
        n.webUrl = null;
        return true;
      })().catch(e => { console.error(`[files] ${n.name} is missing: ${e.message}`); n.webFetch = null; n.webAgain = performance.now() + 10000; return false; }));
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
      return webFiles.fetch(n).then(ok => ok ? open() : -{{{ cDefs.EIO }}});
    } catch (e) {
      if (e.name !== 'ErrnoError') throw e;
      return -e.errno;
    }
  },
});
