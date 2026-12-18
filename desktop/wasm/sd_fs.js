// Modern Web File System Access API + OPFS bridge for Deluge WASM.
// Mirrors an async FileSystemDirectoryHandle into Emscripten MEMFS at /sd so
// synchronous C++ FatFS::* calls (via ff_posix.cpp) work with zero COOP/COEP headers,
// and writes modified files/directories back to the real folder on sync.
(function (global) {
  const SD_MOUNT = "/sd";
  let activeHandle = null;
  let activeSource = "none";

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

  async function importHandleRecursive(FS, dirHandle, targetPath, stats) {
    ensureMemfsDir(FS, targetPath);
    for await (const [name, entry] of dirHandle.entries()) {
      const childPath = targetPath + "/" + name;
      if (entry.kind === "directory") {
        stats.dirs++;
        await importHandleRecursive(FS, entry, childPath, stats);
      } else if (entry.kind === "file") {
        const file = await entry.getFile();
        const data = new Uint8Array(await file.arrayBuffer());
        FS.writeFile(childPath, data);
        stats.files++;
        stats.bytes += data.byteLength;
      }
    }
  }

  async function exportMemfsRecursive(FS, srcPath, dirHandle, stats) {
    const entries = FS.readdir(srcPath);
    for (const name of entries) {
      if (name === "." || name === "..") continue;
      const full = srcPath + "/" + name;
      const st = FS.stat(full);
      if (FS.isDir(st.mode)) {
        const subHandle = await dirHandle.getDirectoryHandle(name, { create: true });
        stats.dirs++;
        await exportMemfsRecursive(FS, full, subHandle, stats);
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

  async function mountDirectoryHandle(Module, handle, sourceLabel) {
    const FS = Module.FS;
    ensureMemfsDir(FS, SD_MOUNT);
    clearMemfsDir(FS, SD_MOUNT);
    const stats = { files: 0, dirs: 0, bytes: 0 };
    await importHandleRecursive(FS, handle, SD_MOUNT, stats);
    const rc = callMountSd(Module);
    if (rc !== 0) {
      throw new Error(`deluge_mount_sd("${SD_MOUNT}") failed with FRESULT=${rc}`);
    }
    activeHandle = handle;
    activeSource = sourceLabel;
    return { ...stats, source: sourceLabel, name: handle.name || sourceLabel };
  }

  global.DelugeSD = {
    mountPoint: SD_MOUNT,
    hasDirectoryPicker: () => typeof global.showDirectoryPicker === "function",
    hasOPFS: () => !!(navigator.storage && typeof navigator.storage.getDirectory === "function"),
    isMounted: () => activeHandle !== null,
    getSource: () => activeSource,

    // Pick a real local Deluge SD card folder via Web File System Access API
    async mountLocalFolder(Module) {
      if (!this.hasDirectoryPicker()) {
        throw new Error("showDirectoryPicker() not supported in this browser; try Use OPFS SD.");
      }
      const handle = await global.showDirectoryPicker({ mode: "readwrite" });
      return mountDirectoryHandle(Module, handle, "local");
    },

    // Mount persistent browser-local storage via Origin Private File System (OPFS)
    async mountOPFS(Module) {
      if (!this.hasOPFS()) {
        throw new Error("Origin Private File System (OPFS) not supported in this browser.");
      }
      const root = await navigator.storage.getDirectory();
      const sdHandle = await root.getDirectoryHandle("deluge_sd", { create: true });
      return mountDirectoryHandle(Module, sdHandle, "opfs");
    },

    // Write all files/folders in MEMFS /sd back to the mounted FileSystemDirectoryHandle
    async syncToDisk(Module) {
      if (!activeHandle) {
        throw new Error("No SD folder is currently mounted.");
      }
      const stats = { files: 0, dirs: 0, bytes: 0 };
      await exportMemfsRecursive(Module.FS, SD_MOUNT, activeHandle, stats);
      return { ...stats, source: activeSource, name: activeHandle.name || activeSource };
    },
  };
})(window);
