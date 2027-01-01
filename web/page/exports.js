// Files the app makes for the visitor (screenshots, photos, tables) lie in its own file system: they are handed over as
// downloads once they are complete, a folder as one .zip, and then removed, since they take memory.
const EXPORT_DIRS = ['/app/screenshots', '/user/screenshots', '/user/exports', '/user/videos', '/user/report_exports'];
function handOverExports(FS) {
  const crcTable = Uint32Array.from({ length: 256 }, (_, n) => { for (let k = 0; k < 8; k++) n = n & 1 ? 0xEDB88320 ^ (n >>> 1) : n >>> 1; return n >>> 0; });
  const crc32 = b => { let c = ~0; for (let i = 0; i < b.length; i++) c = crcTable[(c ^ b[i]) & 255] ^ (c >>> 8); return ~c >>> 0; };
  // Stored, not compressed: images do not shrink, and a table is small.
  const zip = files => {
    const parts = [], dir = [], enc = new TextEncoder();
    let at = 0, dirSize = 0;
    for (const { name, data } of files) {
      const n = enc.encode(name), crc = crc32(data);
      const head = (sig, central) => {
        const v = new DataView(new ArrayBuffer(central ? 46 : 30)), o = central ? 2 : 0;
        v.setUint32(0, sig, true);
        if (central) v.setUint16(4, 20, true);
        v.setUint16(4 + o, 20, true); v.setUint16(6 + o, 0x800, true); v.setUint16(12 + o, 33, true);   // UTF-8 names, 1980-01-01
        v.setUint32(14 + o, crc, true); v.setUint32(18 + o, data.length, true); v.setUint32(22 + o, data.length, true);
        v.setUint16(26 + o, n.length, true);
        if (central) v.setUint32(42, at, true);
        return new Uint8Array(v.buffer);
      };
      dir.push(head(0x02014b50, true), n);
      dirSize += 46 + n.length;
      parts.push(head(0x04034b50, false), n, data);
      at += 30 + n.length + data.length;
    }
    const end = new DataView(new ArrayBuffer(22));
    end.setUint32(0, 0x06054b50, true); end.setUint16(8, files.length, true); end.setUint16(10, files.length, true);
    end.setUint32(12, dirSize, true); end.setUint32(16, at, true);
    return new Blob([...parts, ...dir, new Uint8Array(end.buffer)], { type: 'application/zip' });
  };
  const list = (path, base = '') => FS.readdir(path).filter(n => n !== '.' && n !== '..').flatMap(n => {
    const p = `${path}/${n}`, st = FS.stat(p);
    return FS.isDir(st.mode) ? list(p, `${base}${n}/`) : [{ path: p, name: base + n, size: st.size, time: +st.mtime }];
  });
  const remove = p => { if (FS.isDir(FS.stat(p).mode)) { FS.readdir(p).filter(n => n !== '.' && n !== '..').forEach(n => remove(`${p}/${n}`)); FS.rmdir(p); } else FS.unlink(p); };
  const give = (name, blob) => {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob); a.download = name;
    document.body.append(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 60000);
  };
  const seen = new Map();       // entry -> what it was like, and since when
  setInterval(() => {
    for (const d of EXPORT_DIRS) {
      if (!FS.analyzePath(d).exists) continue;
      for (const n of FS.readdir(d)) {
        if (n === '.' || n === '..') continue;
        const p = `${d}/${n}`;
        try {
          const folder = FS.isDir(FS.stat(p).mode), files = folder ? list(p, n + '/') : list(d).filter(f => f.path === p);
          const now = files.map(f => `${f.name} ${f.size} ${f.time}`).join('\n'), was = seen.get(p);
          if (!files.length || files.some(f => !f.size) || !was || was.state !== now) { seen.set(p, { state: now, since: Date.now() }); continue; }
          if (Date.now() - was.since < (folder ? 6000 : 1500)) continue;     // still being written, perhaps
          const read = files.map(f => ({ name: f.name, data: FS.readFile(f.path) }));
          give(folder ? n + '.zip' : n, folder ? zip(read) : new Blob([read[0].data]));
          remove(p);
          seen.delete(p);
          console.log(`handed over: ${n}${folder ? '.zip' : ''}`);
        } catch (e) { console.warn(`could not hand over ${p}: ${e.message || e}`); seen.delete(p); }
      }
    }
  }, 1000);
}
