// Deluge WASM Web Worker with true synchronous on-demand SD card reads
// via SharedArrayBuffer + Atomics.wait().
//
// Protocol on SharedArrayBuffer:
//   Int32Array ctrl (bytes 0..63):
//     ctrl[0] = state (0=IDLE, 1=REQUEST, 2=OK, 3=NOT_FOUND, 4=ERROR, 5=CHUNK_MORE)
//     ctrl[1] = total file size in bytes (set by main thread)
//     ctrl[2] = UTF-8 path byte length (set by worker)
//     ctrl[3] = requested read offset (set by worker)
//     ctrl[4] = chunk byte length copied into dataView (set by main thread)
//   Uint8Array dataView (bytes 64..end)

const CTRL_BYTES = 64;
const STATE_IDLE = 0;
const STATE_REQUEST = 1;
const STATE_OK = 2;
const STATE_NOT_FOUND = 3;
const STATE_ERROR = 4;
const STATE_CHUNK_MORE = 5;

const SD_MOUNT = "/sd";
const LED_IDS = [12, 21, 13, 22, 23, 14, 15, 24, 25, 16, 17, 26]; // subset checked dynamically via init

let Module = null;
let ctrl = null;
let dataView = null;
let encoder = new TextEncoder();
let missCache = new Set();
let ledIds = [];
let hasAudio = false;
let audioPtr = 0;
let peakPtr = 0;
let latestPeakL = 0;
let latestPeakR = 0;
let lastTick = performance.now();
let tickTimer = null;

// Bound C exports
let step, renderPads, padAction, btnAction, selectEnc, enc, modEnc;
let noteOn, noteOff, renderAudio, getPeak;
let getPadsPtr, getSegBytesPtr, getSegTextPtr, getGoldPtr, getLedState;
let getMenuDepth, getTimer;
let getPadUpdates, getSegUpdates, getGoldUpdates, getLedUpdates;

// Dirty-diff tracking so we only postMessage changed state
let firstFrame = true;
let lastPadUpd = -1;
let lastSegUpd = -1;
let lastGoldUpd = -1;
let lastLedUpd = -1;
let lastDepth = -1;
let lastTimerMs = -1;
let lastText = "";

function normalizeFatPath(raw) {
  let p = String(raw || "").trim();
  if (p.length >= 2 && p[0] >= "0" && p[0] <= "9" && p[1] === ":") {
    p = p.slice(2);
  }
  p = p.replace(/\\/g, "/").replace(/^\/+/, "");
  if (p.startsWith("sd/")) p = p.slice(3);
  return p;
}

function ensureMemfsDir(FS, path) {
  const parts = path.split("/").filter(Boolean);
  let cur = "";
  for (const part of parts) {
    cur += "/" + part;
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

// Called synchronously from ff_posix.cpp EM_JS hook on file miss.
globalThis.__delugeSyncFetchFile = function (rawPath) {
  if (!ctrl || !dataView || !Module) return false;
  const rel = normalizeFatPath(rawPath);
  if (!rel || rel === ".") return false;
  const key = rel.toUpperCase();
  if (missCache.has(key)) return false;

  const pathBytes = encoder.encode(rel);
  if (pathBytes.length === 0 || pathBytes.length > dataView.byteLength) {
    return false;
  }

  let offset = 0;
  let totalSize = -1;
  let fd = null;
  const fullPath = SD_MOUNT + "/" + rel;

  while (true) {
    dataView.set(pathBytes, 0);
    Atomics.store(ctrl, 2, pathBytes.length);
    Atomics.store(ctrl, 3, offset);
    Atomics.store(ctrl, 4, 0);
    Atomics.store(ctrl, 0, STATE_REQUEST);
    Atomics.notify(ctrl, 0);
    postMessage({ type: "sync-io" });

    // Block worker thread synchronously until main thread completes async FileSystemFileHandle read.
    Atomics.wait(ctrl, 0, STATE_REQUEST);
    const state = Atomics.load(ctrl, 0);

    if (state === STATE_NOT_FOUND) {
      if (fd !== null) {
        try { Module.FS.close(fd); } catch {}
        try { Module.FS.unlink(fullPath); } catch {}
      }
      missCache.add(key);
      return false;
    }
    if (state === STATE_ERROR || (state !== STATE_OK && state !== STATE_CHUNK_MORE)) {
      if (fd !== null) {
        try { Module.FS.close(fd); } catch {}
        try { Module.FS.unlink(fullPath); } catch {}
      }
      console.warn(`[sync-io] failed reading '${rel}' (state=${state})`);
      return false;
    }

    if (totalSize < 0) {
      totalSize = Atomics.load(ctrl, 1);
      const parent = fullPath.slice(0, fullPath.lastIndexOf("/"));
      ensureMemfsDir(Module.FS, parent);
      fd = Module.FS.open(fullPath, "w+");
    }

    const chunkLen = Atomics.load(ctrl, 4);
    if (chunkLen > 0) {
      // Write chunk straight to MEMFS from a slice (FS.write requires non-shared or view).
      const copy = new Uint8Array(chunkLen);
      copy.set(dataView.subarray(0, chunkLen));
      Module.FS.write(fd, copy, 0, chunkLen, offset);
      offset += chunkLen;
    }

    if (state === STATE_OK || offset >= totalSize) {
      if (fd !== null) Module.FS.close(fd);
      Atomics.store(ctrl, 0, STATE_IDLE);
      console.info(`[sync-io] hydrated '${rel}' (${totalSize} B)`);
      return true;
    }
  }
};

function sendUiSnapshot() {
  const msg = { type: "ui" };
  let changed = false;

  const padUpd = getPadUpdates();
  if (firstFrame || padUpd !== lastPadUpd) {
    lastPadUpd = padUpd;
    const p = getPadsPtr();
    msg.pads = Module.HEAPU8.slice(p, p + 18 * 8 * 3);
    changed = true;
  }

  const segUpd = getSegUpdates();
  if (firstFrame || segUpd !== lastSegUpd) {
    lastSegUpd = segUpd;
    const p = getSegBytesPtr();
    msg.seg = Module.HEAPU8.slice(p, p + 4);
    const text = Module.UTF8ToString(getSegTextPtr());
    if (firstFrame || text !== lastText) {
      lastText = text;
      msg.segText = text;
    }
    changed = true;
  }

  const goldUpd = getGoldUpdates();
  if (firstFrame || goldUpd !== lastGoldUpd) {
    lastGoldUpd = goldUpd;
    const p = getGoldPtr();
    msg.gold = Module.HEAPU8.slice(p, p + 8);
    changed = true;
  }

  const ledUpd = getLedUpdates();
  if (firstFrame || ledUpd !== lastLedUpd) {
    lastLedUpd = ledUpd;
    const leds = new Uint8Array(ledIds.length);
    for (let i = 0; i < ledIds.length; i++) {
      leds[i] = getLedState(ledIds[i]) ? 1 : 0;
    }
    msg.leds = leds;
    changed = true;
  }

  const depth = getMenuDepth();
  if (firstFrame || depth !== lastDepth) {
    lastDepth = depth;
    msg.depth = depth;
    changed = true;
  }

  const timerMs = Math.round(getTimer() / 44.1);
  if (firstFrame || timerMs !== lastTimerMs) {
    lastTimerMs = timerMs;
    msg.timerMs = timerMs;
    changed = true;
  }

  if (hasAudio) {
    msg.peakL = latestPeakL;
    msg.peakR = latestPeakR;
    changed = true;
  }

  firstFrame = false;
  if (changed) {
    const transfer = [];
    if (msg.pads) transfer.push(msg.pads.buffer);
    if (msg.seg) transfer.push(msg.seg.buffer);
    if (msg.gold) transfer.push(msg.gold.buffer);
    if (msg.leds) transfer.push(msg.leds.buffer);
    postMessage(msg, transfer);
  }
}

function tick() {
  const now = performance.now();
  const dt = now - lastTick;
  lastTick = now;
  step(hasAudio ? 0 : Math.min(2048, Math.round(dt * 44.1)));
  renderPads();
  sendUiSnapshot();
}

function renderAudioChunk(bufSize) {
  if (!audioPtr) audioPtr = Module._malloc(Math.max(bufSize, 2048) * 2 * 4);
  if (!peakPtr) peakPtr = Module._malloc(8);
  renderAudio(audioPtr, bufSize);
  const f32 = Module.HEAPF32.subarray(audioPtr >> 2, (audioPtr >> 2) + bufSize * 2);
  const l = new Float32Array(bufSize);
  const r = new Float32Array(bufSize);
  for (let i = 0; i < bufSize; i++) {
    l[i] = f32[i * 2];
    r[i] = f32[i * 2 + 1];
  }
  getPeak(peakPtr, peakPtr + 4);
  latestPeakL = Module.HEAPF32[peakPtr >> 2];
  latestPeakR = Module.HEAPF32[(peakPtr >> 2) + 1];
  return { l, r };
}

function collectMemfsFiles(FS, dirPath, out) {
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
      collectMemfsFiles(FS, full, out);
    } else {
      const rel = full.startsWith(SD_MOUNT + "/") ? full.slice(SD_MOUNT.length + 1) : full;
      out.push({ path: rel, data: FS.readFile(full) });
    }
  }
}

onmessage = async (e) => {
  const m = e.data;
  if (!m || !m.type) return;

  if (m.type === "init") {
    try {
      ctrl = new Int32Array(m.sab, 0, CTRL_BYTES >> 2);
      dataView = new Uint8Array(m.sab, CTRL_BYTES);
      ledIds = Array.isArray(m.ledIds) ? m.ledIds : LED_IDS;

      importScripts("deluge_wasm.js");
      Module = await DelugeWasm();
      Module._deluge_init();

      step = Module.cwrap("deluge_step", null, ["number"]);
      renderPads = Module.cwrap("deluge_render_pads", null, []);
      padAction = Module.cwrap("deluge_pad_action", null, ["number", "number", "number"]);
      btnAction = Module.cwrap("deluge_button_action", null, ["number", "number"]);
      selectEnc = Module.cwrap("deluge_select_encoder", null, ["number"]);
      enc = Module.cwrap("deluge_encoder", null, ["number", "number"]);
      modEnc = Module.cwrap("deluge_mod_encoder", null, ["number", "number"]);
      noteOn = Module.cwrap("deluge_note_on", null, ["number", "number"]);
      noteOff = Module.cwrap("deluge_note_off", null, ["number"]);
      renderAudio = Module.cwrap("deluge_render_audio", null, ["number", "number"]);
      getPeak = Module.cwrap("deluge_get_audio_peak", null, ["number", "number"]);
      getPadsPtr = Module.cwrap("deluge_get_pads_rgb", "number", []);
      getSegBytesPtr = Module.cwrap("deluge_get_seven_seg_bytes", "number", []);
      getSegTextPtr = Module.cwrap("deluge_get_seven_seg_text", "number", []);
      getGoldPtr = Module.cwrap("deluge_get_gold_knobs", "number", []);
      getLedState = Module.cwrap("deluge_get_led_state", "number", ["number"]);
      getMenuDepth = Module.cwrap("deluge_get_menu_depth", "number", []);
      getTimer = Module.cwrap("deluge_get_audio_sample_timer", "number", []);
      getPadUpdates = Module.cwrap("deluge_get_pad_updates", "number", []);
      getSegUpdates = Module.cwrap("deluge_get_seven_seg_updates", "number", []);
      getGoldUpdates = Module.cwrap("deluge_get_gold_knob_updates", "number", []);
      getLedUpdates = Module.cwrap("deluge_get_led_updates", "number", []);

      lastTick = performance.now();
      tick();
      tickTimer = setInterval(tick, 33);
      postMessage({ type: "ready" });
    } catch (err) {
      postMessage({ type: "error", message: err && err.message ? err.message : String(err) });
    }
    return;
  }

  if (!Module) return;

  switch (m.type) {
    case "pad": padAction(m.x, m.y, m.on); break;
    case "btn": btnAction(m.id, m.on); break;
    case "selectEnc": selectEnc(m.delta); break;
    case "enc": enc(m.which, m.delta); break;
    case "modEnc": modEnc(m.which, m.delta); break;
    case "noteOn": noteOn(m.note, m.vel); break;
    case "noteOff": noteOff(m.note); break;
    case "audio-start": {
      hasAudio = true;
      const chunks = [];
      const transfer = [];
      const count = m.prime || 3;
      const bufSize = m.frames || 512;
      for (let i = 0; i < count; i++) {
        const pkt = renderAudioChunk(bufSize);
        chunks.push(pkt);
        transfer.push(pkt.l.buffer, pkt.r.buffer);
      }
      postMessage({ type: "audio-primed", chunks }, transfer);
      break;
    }
    case "audio-pull": {
      const pkt = renderAudioChunk(m.frames || 512);
      postMessage({ type: "audio-chunk", l: pkt.l, r: pkt.r }, [pkt.l.buffer, pkt.r.buffer]);
      break;
    }
    case "sd-reset": {
      missCache.clear();
      ensureMemfsDir(Module.FS, SD_MOUNT);
      clearMemfsDir(Module.FS, SD_MOUNT);
      for (const d of (m.dirs || [])) {
        ensureMemfsDir(Module.FS, d);
      }
      break;
    }
    case "sd-batch": {
      for (const f of (m.files || [])) {
        const full = f.path.startsWith(SD_MOUNT) ? f.path : SD_MOUNT + "/" + f.path.replace(/^\/+/, "");
        const parent = full.slice(0, full.lastIndexOf("/"));
        ensureMemfsDir(Module.FS, parent);
        Module.FS.writeFile(full, new Uint8Array(f.buf));
      }
      break;
    }
    case "sd-mount-finish": {
      const ptr = Module.stringToNewUTF8(SD_MOUNT);
      let rc = -1;
      try {
        rc = Module._deluge_mount_sd(ptr);
      } finally {
        Module._free(ptr);
      }
      missCache.clear();
      postMessage({ type: "sd-mount-done", rc, reqId: m.reqId });
      break;
    }
    case "sd-export": {
      const files = [];
      collectMemfsFiles(Module.FS, SD_MOUNT, files);
      const transfer = files.map((f) => f.data.buffer);
      postMessage({ type: "sd-export-data", files, reqId: m.reqId }, transfer);
      break;
    }
  }
};
