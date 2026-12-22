// Modern Web File System Access API + OPFS bridge for Deluge WASM.
// Mirrors an async FileSystemDirectoryHandle into Emscripten MEMFS at /sd so
// synchronous C++ FatFS::* calls (via ff_posix.cpp) work with zero COOP/COEP headers.
//
// Important for real multi-GB Deluge SD cards:
// - Eagerly importing every WAV file into JS/MEMFS blows out RAM ("Array buffer allocation failed")
//   and freezes the main thread.
// - This bridge skips hidden/system entries, enforces a configurable per-file size cap
//   (default: 256 KB so XML presets, kits, songs, and small metadata load fast),
//   checks total byte budget, and yields to the event loop regularly so the UI stays responsive.
(function (global) {
  const SD_MOUNT = "/sd";
  const DEFAULT_MAX_FILE_BYTES = 256 * 1024; // 256 KB (all XML presets/songs fit easily)
  const DEFAULT_MAX_TOTAL_BYTES = 64 * 1024 * 1024; // 64 MB safety ceiling
  const YIELD_EVERY_ENTRIES = 16;

  let activeHandle = null;
  let activeSource = "none";
  let cancelRequested = false;
  const handleIndex = new Map();
  const SKIP_BINARY_EXTS = /\.(wav|aif|aiff|mp3|flac|ogg|bin|img|zip|tar|gz)$/i;
  const SKIP_HEAVY_DIRS = new Set(["SAMPLES", "BACKUPS", "ARCHIVE", "TMP", "TEMP"]);

  const IGNORED_NAMES = new Set([
    ".DS_Store",
    ".Trashes",
    ".Spotlight-V100",
    ".fseventsd",
    "System Volume Information",
    "$RECYCLE.BIN",
  ]);

  function shouldIgnoreName(name) {
    return IGNORED_NAMES.has(name) || name.startsWith("._");
  }

  function yieldToUI() {
    return new Promise((resolve) => setTimeout(resolve, 0));
  }

  function ensureMemfsDir(FS, path) {
    const parts = path.split("/").filter(Boolean);
    let cur = "";
    for (const p of parts) {
      cur += "/" + p;
      try {
        FS.stat(cur);
      } catch {
        FS.mkdir(cur);
      }
    }
  }

  function clearMemfsDir(FS, dirPath) {
    let entries = [];
    try {
      entries = FS.readdir(dirPath);
    } catch {
      return;
    }
    for (const name of entries) {
      if (name === "." || name === "..") continue;
      const full = dirPath === "/" ? "/" + name : dirPath + "/" + name;
      const st = FS.stat(full);
      if (FS.isDir(st.mode)) {
        clearMemfsDir(FS, full);
        FS.rmdir(full);
      } else {
        FS.unlink(full);
      }
    }
  }

  async function importHandleRecursive(FS, dirHandle, targetPath, stats, opts) {
    ensureMemfsDir(FS, targetPath);
    for await (const [name, entry] of dirHandle.entries()) {
      if (cancelRequested) return;
      if (shouldIgnoreName(name)) {
        stats.skipped++;
        continue;
      }

      stats.seen++;
      if (stats.seen % YIELD_EVERY_ENTRIES === 0) {
        if (opts.onProgress) opts.onProgress(stats);
        await yieldToUI();
      }

      const childPath = targetPath + "/" + name;
      if (entry.kind === "directory") {
        // Optional fast-skip for huge SAMPLES folder in metadata-only mode
        if (opts.skipSamples && SKIP_HEAVY_DIRS.has(name.toUpperCase()) && targetPath === SD_MOUNT) {
          ensureMemfsDir(FS, childPath);
          stats.dirs++;
          stats.skippedDirs++;
          continue;
        }
        stats.dirs++;
        await importHandleRecursive(FS, entry, childPath, stats, opts);
      } else if (entry.kind === "file") {
        handleIndex.set(childPath, entry);
        if (opts.skipSamples && SKIP_BINARY_EXTS.test(name)) {
          stats.skipped++;
          continue;
        }
        try {
          const file = await entry.getFile();
          const size = file.size || 0;
          if (size > opts.maxFileBytes || stats.bytes + size > opts.maxTotalBytes) {
            stats.skipped++;
            stats.skippedBytes += size;
            continue;
          }
          const data = new Uint8Array(await file.arrayBuffer());
          FS.writeFile(childPath, data);
          stats.files++;
          stats.bytes += data.byteLength;
        } catch (err) {
          stats.errors++;
          stats.skipped++;
          if (opts.onWarning) opts.onWarning(`${childPath}: ${err.message}`);
        }
      }
    }
  }

  async function exportMemfsRecursive(FS, srcPath, dirHandle, stats, opts) {
    const entries = FS.readdir(srcPath);
    for (const name of entries) {
      if (name === "." || name === "..") continue;
      if (++stats.seen % YIELD_EVERY_ENTRIES === 0) {
        if (opts.onProgress) opts.onProgress(stats);
        await yieldToUI();
      }
      const full = srcPath + "/" + name;
      const st = FS.stat(full);
      if (FS.isDir(st.mode)) {
        const subHandle = await dirHandle.getDirectoryHandle(name, { create: true });
        stats.dirs++;
        await exportMemfsRecursive(FS, full, subHandle, stats, opts);
      } else {
        const data = FS.readFile(full);
        const fh = await dirHandle.getFileHandle(name, { create: true });
        const writable = await fh.createWritable();
        await writable.write(data);
        await writable.close();
        stats.files++;
        stats.bytes += data.byteLength;
      }
    }
  }

  function callMountSd(Module) {
    const ptr = Module.stringToNewUTF8(SD_MOUNT);
    try {
      return Module._deluge_mount_sd(ptr);
    } finally {
      Module._free(ptr);
    }
  }

  async function mountDirectoryHandle(Module, handle, sourceLabel, userOpts = {}) {
    const FS = Module.FS;
    cancelRequested = false;
    const opts = {
      maxFileBytes: userOpts.maxFileBytes ?? DEFAULT_MAX_FILE_BYTES,
      maxTotalBytes: userOpts.maxTotalBytes ?? DEFAULT_MAX_TOTAL_BYTES,
      skipSamples: userOpts.skipSamples ?? true,
      onProgress: userOpts.onProgress || null,
      onWarning: userOpts.onWarning || null,
    };

    ensureMemfsDir(FS, SD_MOUNT);
    clearMemfsDir(FS, SD_MOUNT);
    const stats = {
      seen: 0,
      files: 0,
      dirs: 0,
      bytes: 0,
      skipped: 0,
      skippedDirs: 0,
      skippedBytes: 0,
      errors: 0,
    };
    await importHandleRecursive(FS, handle, SD_MOUNT, stats, opts);
    const rc = callMountSd(Module);
    if (rc !== 0) {
      throw new Error(`deluge_mount_sd("${SD_MOUNT}") failed with FRESULT=${rc}`);
    }
    activeHandle = handle;
    activeSource = sourceLabel;
    return {
      ...stats,
      source: sourceLabel,
      name: handle.name || sourceLabel,
      cancelled: cancelRequested,
    };
  }

  global.DelugeSD = {
    mountPoint: SD_MOUNT,
    hasDirectoryPicker: () => typeof global.showDirectoryPicker === "function",
    hasOPFS: () => !!(navigator.storage && typeof navigator.storage.getDirectory === "function"),
    isMounted: () => activeHandle !== null,
    getSource: () => activeSource,
    cancel: () => { cancelRequested = true; },

    // Pick a real local Deluge SD card folder via Web File System Access API
    async mountLocalFolder(Module, opts = {}) {
      if (!this.hasDirectoryPicker()) {
        throw new Error("showDirectoryPicker() not supported in this browser; try Use OPFS SD.");
      }
      const handle = await global.showDirectoryPicker({ mode: "readwrite" });
      return mountDirectoryHandle(Module, handle, "local", opts);
    },

    // Mount persistent browser-local storage via Origin Private File System (OPFS)
    async mountOPFS(Module, opts = {}) {
      if (!this.hasOPFS()) {
        throw new Error("Origin Private File System (OPFS) not supported in this browser.");
      }
      const root = await navigator.storage.getDirectory();
      const sdHandle = await root.getDirectoryHandle("deluge_sd", { create: true });
      return mountDirectoryHandle(Module, sdHandle, "opfs", opts);
    },

    // Write files/folders in MEMFS /sd back to the mounted FileSystemDirectoryHandle
    async syncToDisk(Module, opts = {}) {
      if (!activeHandle) {
        throw new Error("No SD folder is currently mounted.");
      }
      const stats = { seen: 0, files: 0, dirs: 0, bytes: 0 };
      await exportMemfsRecursive(Module.FS, SD_MOUNT, activeHandle, stats, opts);
      return { ...stats, source: activeSource, name: activeHandle.name || activeSource };
    },

    getIndexedCount: () => handleIndex.size,

    async hydrateFile(Module, path) {
      const full = path.startsWith(SD_MOUNT) ? path : SD_MOUNT + "/" + path.replace(/^\/+/, "");
      const handle = handleIndex.get(full);
      if (!handle) return false;
      const file = await handle.getFile();
      const data = new Uint8Array(await file.arrayBuffer());
      const parent = full.slice(0, full.lastIndexOf("/"));
      ensureMemfsDir(Module.FS, parent);
      Module.FS.writeFile(full, data);
      return true;
    },
  };
})(window);
