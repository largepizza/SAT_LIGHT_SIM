// The app's read-only files (assets/, shaders/, data): every one exists in the in-memory file system from the start,
// with its real size and no contents; opening one fetches it, and the opening thread waits for that and nothing else.
addToLibrary({
  $webFiles: {
    base: 'files/',
    suspended: 0,      // main() is waiting: anything running now is an event handler (vkwgpu/platform.cpp)
    // index: {path: size}. Called from the page's preRun.
    mount(root, index) {
      for (const [p, size] of Object.entries(index)) {
        const full = root + '/' + p, dir = full.slice(0, full.lastIndexOf('/'));
        FS.mkdirTree(dir);
        const n = FS.create(full, 0o666);
        n.usedBytes = size;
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
    fetch(n) {
      return n.webFetch || (n.webFetch = (async () => {
        const t = performance.now();
        const r = await fetch(n.webUrl);
        if (!r.ok) throw new Error(`${n.webUrl}: HTTP ${r.status}`);
        const b = new Uint8Array(await r.arrayBuffer());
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
