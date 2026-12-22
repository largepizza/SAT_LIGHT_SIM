// The app's read-only files (assets/, shaders/, data): every one exists in the in-memory file system from the start,
// with its real size and no contents; opening one fetches it, and the opening thread waits for that and nothing else.
addToLibrary({
  $webFiles: {
    base: 'files/',
    suspended: 0,      // main() is waiting: anything running now is an event handler (vkwgpu/platform.cpp)
    // index: {path: size}, or {path: [size, gzipped, parts, checksum]} in a packed site (web/tools/pack.py).
    // Called from the page's preRun.
    mount(root, index) {
      for (const [p, size] of Object.entries(index)) {
        const full = root + '/' + p, dir = full.slice(0, full.lastIndexOf('/'));
        FS.mkdirTree(dir);
        const n = FS.create(full, 0o666);
        const e = Array.isArray(size) ? size : [size, 0, 1, ''];
        n.usedBytes = e[0];
        n.webPack = e;
        n.webUrl = n.webSrc = webFiles.base + p.split('/').map(encodeURIComponent).join('/');
      }
    },
    // Forget what was fetched under a folder: the next open gets the server's current file (`shaders reload`).
    forget(dir) {
      for (const n of Object.values(FS.lookupPath(dir).node.contents))
        if (n.webSrc) n.webUrl = n.webSrc + '?t=' + Date.now(), n.webFetch = null, n.contents = null;
    },
    // a node whose contents are still on the server, or null
    pending(path) {
      try { const n = FS.lookupPath(path, { follow: true }).node; return n && n.webUrl ? n : null; } catch (e) { return null; }
    },
    // a file's bytes: [size, gzipped, parts, checksum] says how web/tools/pack.py stored it
    async get(url, [, gz, parts, sum]) {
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
      if (parts === 1 && !gz) return new Uint8Array(await rs[0].arrayBuffer());
      const whole = new Blob(await Promise.all(rs.map(r => r.blob())));
      return new Uint8Array(await (gz ? new Response(whole.stream().pipeThrough(new DecompressionStream('gzip'))) : whole).arrayBuffer());
    },
    fetch(n) {
      return n.webFetch || (n.webFetch = (async () => {
        const t = performance.now();
        const b = await webFiles.get(n.webUrl, n.webPack);
        n.contents = b;
        n.usedBytes = b.length;
        webFiles.loaded = (webFiles.loaded || 0) + b.length;
        webFiles.count = (webFiles.count || 0) + 1;
        webFiles.ms = (webFiles.ms || 0) + performance.now() - t;
        n.webUrl = null;
      })().catch(e => { console.error('[files] ' + e.message); n.webUrl = null; n.usedBytes = 0; }));
    },
  },
  $webFiles__deps: ['$FS'],
  $webFiles__postset: "Module['webFiles'] = webFiles;",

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
      const mine = !ENVIRONMENT_IS_PTHREAD && !PThread.currentProxiedOperationCallerThread;
      if (mine) webFiles.suspended++;
      return webFiles.fetch(n).then(() => { if (mine) webFiles.suspended--; return open(); });
    } catch (e) {
      if (e.name !== 'ErrnoError') throw e;
      return -e.errno;
    }
  },

  // Eight workers at most: the pool is made at startup, and a thread past it could not start while main() is busy.
  emscripten_num_logical_cores: () => Math.min(8, navigator.hardwareConcurrency || 4),
});
