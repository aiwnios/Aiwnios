#!/usr/bin/env node
'use strict';
/* Headless Node.js test harness for the Aiwnios WebAssembly runtime.
 * Runs build-wasm/site/aiwnios.js + aiwnios.wasm + HCRT2.BIN directly in Node
 * (v26+ with memory64, multi-memory, threads, exnref, SIMD, tail-call, JSPI)
 * with a minimal Canvas/DOM shim and zero browser overhead.
 *
 * Usage:
 *   node wasm/node_harness.js [options]
 *     --site <dir>       Directory containing aiwnios.js/wasm/HCRT2.BIN (default: build-wasm/site)
 *     --cmd <holyc>      HolyC command to queue via AiwnWasmRunText once ready
 *     --wait <sec>       Seconds to run after command is queued (default: 5)
 *     --timeout <sec>    Hard wall-clock timeout in seconds (default: 30)
 *     --png <file>       Dump final 640x480 RGBA canvas framebuffer to PNG
 *     --text <file>      Decode final 80x60 TempleOS screen text (FontStd) to file
 *     --min-frames <n>  Fail unless the canvas receives at least n frames
 *     --rgb <file>       Dump final canvas as packed RGB8 (no image codec)
 *     --mount <h:v>      Mount host file <h> at virtual path <v> before boot
 *     --expect-file <v:s> Assert virtual file <v> contains substring <s> at end
 *     --threads <0|1>    Enable/disable pthreads (default: 1)
 *     --cores <1..128>   Override guest core count
 *     --finish-file <v>  Finish as soon as virtual file <v> is nonempty
 *     --quiet            Suppress non-error stdout from HolyC
 */

const fs = require('fs');
const os = require('os');
const path = require('path');
const vm = require('vm');
const zlib = require('zlib');

// --- CLI args ---
const args = process.argv.slice(2);
process.argv = process.argv.slice(0, 2); // don't let Emscripten pass harness flags to aiwnios main()
let siteDir = path.resolve(__dirname, '../build-wasm/site');
let cmd = null;
let keysList = [];
let keyDelaySec = 1.5;
let waitSec = 5.0;
let timeoutSec = 30.0;
let pngPath = null;
let textPath = null;
let minFrames = 0;
let rgbPath = null;
let mounts = [];
let expectFiles = [];
let threadsEnabled = true;
let coreOverride = null;
let finishFile = null;
let quiet = false;
let airJit = false;
let airJitStrict = process.env.AIWN_WASM_TEST_AIR_STRICT === "1";
let airJitProof = null;
let airJitProofAll = false;
const airJitOwned = new Set();

for (let i = 0; i < args.length; i++) {
  const a = args[i];
  if (a === '--site' && i + 1 < args.length) siteDir = path.resolve(args[++i]);
  else if (a === '--cmd' && i + 1 < args.length) cmd = args[++i];
  else if (a === '--keys' && i + 1 < args.length) keysList.push(args[++i]);
  else if (a === '--key-delay' && i + 1 < args.length) keyDelaySec = parseFloat(args[++i]);
  else if (a === '--wait' && i + 1 < args.length) waitSec = parseFloat(args[++i]);
  else if (a === '--timeout' && i + 1 < args.length) timeoutSec = parseFloat(args[++i]);
  else if (a === '--png' && i + 1 < args.length) pngPath = path.resolve(args[++i]);
  else if (a === '--text' && i + 1 < args.length) textPath = path.resolve(args[++i]);
  else if (a === '--min-frames' && i + 1 < args.length) minFrames = Number(args[++i]);
  else if (a === '--rgb' && i + 1 < args.length) rgbPath = path.resolve(args[++i]);
  else if (a === '--mount' && i + 1 < args.length) mounts.push(args[++i]);
  else if (a === '--expect-file' && i + 1 < args.length) expectFiles.push(args[++i]);
  else if (a === '--threads' && i + 1 < args.length) threadsEnabled = args[++i] !== '0';
  else if (a === '--cores' && i + 1 < args.length) coreOverride = Number(args[++i]);
  else if (a === '--finish-file' && i + 1 < args.length) finishFile = args[++i];
  else if (a === '--quiet') quiet = true;
  else if (a === '--air-jit') airJit = true;
  else if (a === '--air-jit-strict') airJitStrict = true;
  else if (a === '--expect-air-jit' && i + 1 < args.length) airJitProof = args[++i];
  else if (a === '--expect-all-air-jit' && i + 1 < args.length) {
    airJitProof = args[++i];
    airJitProofAll = true;
  }
  else {
    console.error('Unknown arg:', a);
    process.exit(2);
  }
}

if (!Number.isSafeInteger(minFrames) || minFrames < 0) {
  console.error('--min-frames must be a nonnegative integer');
  process.exit(2);
}

if (coreOverride !== null && (!Number.isSafeInteger(coreOverride) ||
    coreOverride < 1 || coreOverride > 128 || (!threadsEnabled && coreOverride !== 1))) {
  console.error('--cores must be an integer from 1 to 128; --threads 0 allows only 1');
  process.exit(2);
}
if (finishFile && !cmd) {
  console.error('--finish-file requires --cmd');
  process.exit(2);
}
const advertisedCores = coreOverride ??
  Math.max(1, Math.min(128, os.availableParallelism?.() ?? (os.cpus().length || 2)));

const t0 = performance.now();
const ts = () => ((performance.now() - t0) / 1000).toFixed(2).padStart(6) + 's';

// --- Minimal PNG encoder (RGBA, stdlib zlib only) ---
function writePng(filePath, width, height, rgba) {
  const crcTable = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    crcTable[n] = c >>> 0;
  }
  function crc32(buf) {
    let c = 0xffffffff;
    for (let i = 0; i < buf.length; i++) c = crcTable[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
  }
  function chunk(type, data) {
    const len = Buffer.alloc(4);
    len.writeUInt32BE(data.length, 0);
    const t = Buffer.from(type, 'ascii');
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32(Buffer.concat([t, data])), 0);
    return Buffer.concat([len, t, data, crc]);
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 6; // RGBA
  const raw = Buffer.alloc(height * (1 + width * 4));
  for (let y = 0; y < height; y++) {
    raw[y * (1 + width * 4)] = 0; // filter None
    Buffer.from(rgba.buffer, rgba.byteOffset + y * width * 4, width * 4)
      .copy(raw, y * (1 + width * 4) + 1);
  }
  const idat = zlib.deflateSync(raw, { level: 1 });
  const sig = Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]);
  fs.writeFileSync(filePath, Buffer.concat([
    sig, chunk('IHDR', ihdr), chunk('IDAT', idat), chunk('IEND', Buffer.alloc(0))
  ]));
}

// --- Minimal DOM / Canvas shim ---
const listeners = new Map();
function makeEventTarget(extra = {}) {
  const map = new Map();
  return Object.assign(extra, {
    addEventListener(type, fn) {
      if (!map.has(type)) map.set(type, []);
      map.get(type).push(fn);
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push({ target: extra, fn });
    },
    removeEventListener(type, fn) {
      const list = map.get(type);
      if (list) {
        const idx = list.indexOf(fn);
        if (idx >= 0) list.splice(idx, 1);
      }
    },
    dispatchEvent(ev) {
      const list = map.get(ev.type) || [];
      for (const fn of list) fn(ev);
      return true;
    },
  });
}

let canvasW = 640, canvasH = 480;
let fb = new Uint8ClampedArray(canvasW * canvasH * 4);
let putImageDataCount = 0;

function make2DContext(canvas) {
  return {
    canvas,
    fillStyle: '#000',
    strokeStyle: '#000',
    globalAlpha: 1,
    globalCompositeOperation: 'source-over',
    imageSmoothingEnabled: false,
    save() {},
    restore() {},
    scale() {},
    translate() {},
    transform() {},
    setTransform() {},
    clearRect() { fb.fill(0); },
    fillRect() {},
    beginPath() {},
    closePath() {},
    moveTo() {},
    lineTo() {},
    stroke() {},
    fill() {},
    drawImage() {},
    createImageData(w, h) {
      return { width: w, height: h, data: new Uint8ClampedArray(w * h * 4) };
    },
    getImageData(x, y, w, h) {
      return { width: w, height: h, data: new Uint8ClampedArray(fb) };
    },
    putImageData(img, dx = 0, dy = 0) {
      putImageDataCount++;
      if (img.width === canvasW && img.height === canvasH && dx === 0 && dy === 0) {
        fb.set(img.data);
      } else {
        const w = Math.min(img.width, canvasW - dx);
        const h = Math.min(img.height, canvasH - dy);
        for (let y = 0; y < h; y++) {
          const srcOff = y * img.width * 4;
          const dstOff = ((dy + y) * canvasW + dx) * 4;
          fb.set(img.data.subarray(srcOff, srcOff + w * 4), dstOff);
        }
      }
    },
  };
}

const canvas = makeEventTarget({
  id: 'canvas',
  tagName: 'CANVAS',
  get width() { return canvasW; },
  set width(v) {
    canvasW = v | 0;
    if (canvasW > 0 && canvasH > 0) fb = new Uint8ClampedArray(canvasW * canvasH * 4);
  },
  get height() { return canvasH; },
  set height(v) {
    canvasH = v | 0;
    if (canvasW > 0 && canvasH > 0) fb = new Uint8ClampedArray(canvasW * canvasH * 4);
  },
  clientWidth: 640,
  clientHeight: 480,
  offsetWidth: 640,
  offsetHeight: 480,
  style: {},
  getBoundingClientRect() {
    return { left: 0, top: 0, width: canvasW, height: canvasH, right: canvasW, bottom: canvasH };
  },
  getContext(kind) {
    if (kind === '2d') return make2DContext(canvas);
    return null; // the WebGPU glue falls back to 2D when navigator.gpu is absent
  },
  focus() {},
});

const doc = makeEventTarget({
  title: 'Aiwnios',
  hidden: false,
  visibilityState: 'visible',
  activeElement: canvas,
  body: makeEventTarget({ appendChild() {}, removeChild() {} }),
  documentElement: makeEventTarget({ clientWidth: 1280, clientHeight: 1024, style: {} }),
  createElement(tag) {
    if (String(tag).toLowerCase() === 'canvas') {
      let w = 640, h = 480;
      return {
        tagName: 'CANVAS',
        get width() { return w; }, set width(v) { w = v | 0; },
        get height() { return h; }, set height(v) { h = v | 0; },
        style: {},
        getContext(kind) { return kind === '2d' ? make2DContext(this) : null; },
      };
    }
    return makeEventTarget({ tagName: String(tag).toUpperCase(), style: {} });
  },
  getElementById(id) { return id === 'canvas' ? canvas : null; },
  querySelector(sel) { return sel === '#canvas' || sel === 'canvas' ? canvas : null; },
  querySelectorAll() { return []; },
  hasFocus() { return true; },
});

const win = makeEventTarget({
  document: doc,
  screen: { width: 1280, height: 1024, availWidth: 1280, availHeight: 1024 },
  innerWidth: 1280,
  innerHeight: 1024,
  devicePixelRatio: 1,
  location: { href: 'http://localhost/', search: threadsEnabled ? '' : '?threads=0' },
  navigator: {
    userAgent: 'NodeHarness',
    hardwareConcurrency: advertisedCores,
    getGamepads: () => [],
    userActivation: { isActive: true, hasBeenActive: true },
  },
  requestAnimationFrame(cb) { return setTimeout(() => cb(performance.now()), 16); },
  cancelAnimationFrame(id) { clearTimeout(id); },
  getComputedStyle() { return { getPropertyValue: () => '' }; },
  matchMedia() { return { matches: false, addListener() {}, removeListener() {} }; },
});

globalThis.window = win;
globalThis.self = globalThis;
globalThis.document = doc;
globalThis.screen = win.screen;
globalThis.location = win.location;
if (typeof globalThis.navigator === 'undefined') {
  globalThis.navigator = win.navigator;
} else {
  try {
    Object.defineProperty(globalThis.navigator, 'userActivation', {
      value: { isActive: true, hasBeenActive: true }, configurable: true
    });
  } catch (_) {}
  if (!globalThis.navigator.getGamepads) {
    try {
      Object.defineProperty(globalThis.navigator, 'getGamepads', {
        value: () => [], configurable: true
      });
    } catch (_) {}
  }
}
// Emscripten uses the global navigator, not window.navigator under Node.
Object.defineProperty(globalThis.navigator, 'hardwareConcurrency', {
  value: advertisedCores, configurable: true,
});
globalThis.requestAnimationFrame = win.requestAnimationFrame;
globalThis.cancelAnimationFrame = win.cancelAnimationFrame;
globalThis.HTMLCanvasElement = function() {};
globalThis.Element = function() {};
globalThis.HTMLElement = function() {};

// --- Track fatal errors ---
const fatalErrors = [];
const FATAL_RE = /RuntimeError|RangeError|CompileError|SuspendError|AIWN main loop:|AIWN FATAL|AIWN task stack failed|BADFREE|Uncaught/;

function checkFatal(line) {
  if (FATAL_RE.test(line)) fatalErrors.push(line);
}

const origConsoleError = console.error.bind(console);
console.error = (...a) => {
  const s = a.map(x => (x && x.stack) ? x.stack : String(x)).join(' ');
  checkFatal(s);
  origConsoleError(`[${ts()}] ERR:`, s);
};

process.on('uncaughtException', (err) => {
  origConsoleError(`[${ts()}] UNCAUGHT:`, err && err.stack ? err.stack : err);
  process.exit(1);
});
process.on('unhandledRejection', (err) => {
  origConsoleError(`[${ts()}] UNHANDLED:`, err && err.stack ? err.stack : err);
  process.exit(1);
});

// --- Load HCRT2.BIN(.gz/.zst), HCRT2.DBG.Z, and optional assets.pack(.gz/.zst) ---
function readMaybeCompressed(basePath) {
  if (fs.existsSync(basePath + '.gz')) {
    return zlib.gunzipSync(fs.readFileSync(basePath + '.gz'));
  }
  if (fs.existsSync(basePath + '.zst')) {
    if (typeof zlib.zstdDecompressSync !== 'function')
      throw new Error('This Node.js lacks zlib zstd support; use Node.js v24+');
    return zlib.zstdDecompressSync(fs.readFileSync(basePath + '.zst'));
  }
  return fs.readFileSync(basePath);
}

function unpackAssets(FS, raw) {
  if (raw.byteLength < 8 || raw.readUInt32LE(0) !== 0x4b415041)
    throw new Error('Invalid assets.pack archive');
  const count = raw.readUInt32LE(4);
  const dirs = new Set(['/']);
  let at = 8;
  for (let i = 0; i < count; i++) {
    const plen = raw.readUInt16LE(at); at += 2;
    const vpath = raw.toString('utf8', at, at + plen); at += plen;
    const dlen = raw.readUInt32LE(at); at += 4;
    const data = raw.subarray(at, at + dlen); at += dlen;
    const slash = vpath.lastIndexOf('/');
    if (slash > 0) {
      let cur = '';
      for (const seg of vpath.slice(1, slash).split('/')) {
        cur += '/' + seg;
        if (!dirs.has(cur)) {
          try { FS.mkdir(cur); } catch (_) {}
          dirs.add(cur);
        }
      }
    }
    FS.writeFile(vpath, data);
  }
}

const imagePath = path.join(siteDir, 'HCRT2.BIN');
const debugPath = path.join(siteDir, 'HCRT2.DBG.Z');
const assetsPath = path.join(siteDir, 'assets.pack');
const image = readMaybeCompressed(imagePath);
const debug = fs.readFileSync(debugPath);
const assetsRaw = (fs.existsSync(assetsPath + '.gz') || fs.existsSync(assetsPath + '.zst') || fs.existsSync(assetsPath))
  ? readMaybeCompressed(assetsPath) : null;
if (image.byteLength < 32 || image.readUInt32LE(4) !== 0x4d534157) {
  console.error('Not a WASM HCRT2.BIN:', imagePath);
  process.exit(2);
}

// --- Exact 8x8 TempleOS FontStd screen-to-text decoder ---
function loadFontStdMap() {
  const map = new Map();
  const mapNoRow7 = new Map();
  let src = null;
  try {
    if (globalThis.Module && Module.FS)
      src = Buffer.from(Module.FS.readFile('/Src/FontStd.HC')).toString('utf8');
  } catch (_) {}
  if (!src) {
    const hostFont = path.resolve(__dirname, '../Src/FontStd.HC');
    if (fs.existsSync(hostFont)) src = fs.readFileSync(hostFont, 'utf8');
  }
  if (!src) return { map, mapNoRow7 };
  const hexes = src.match(/0x[0-9a-fA-F]{16}/g) || [];
  const maskNoRow7 = 0x00ffffffffffffffn;
  for (let ch = 32; ch < Math.min(127, hexes.length); ch++) {
    const bits = BigInt(hexes[ch]);
    const glyph = String.fromCharCode(ch);
    if (bits !== 0n && !map.has(bits)) map.set(bits, glyph);
    const trimmed = bits & maskNoRow7;
    if (trimmed !== 0n && !mapNoRow7.has(trimmed)) mapNoRow7.set(trimmed, glyph);
  }
  return { map, mapNoRow7 };
}

function decodeScreenText() {
  const { map, mapNoRow7 } = loadFontStdMap();
  if (!map.size || canvasW < 8 || canvasH < 8) return '';
  const cols = Math.floor(canvasW / 8);
  const rows = Math.floor(canvasH / 8);
  const fullMask = 0xffffffffffffffffn;
  const maskNoRow7 = 0x00ffffffffffffffn;
  const lines = [];
  for (let r = 0; r < rows; r++) {
    let line = '';
    for (let c = 0; c < cols; c++) {
      let c0 = -1, c1 = -1, multi = false;
      let m1 = 0n;
      for (let y = 0; y < 8 && !multi; y++) {
        const py = r * 8 + y;
        let rowBits = 0;
        for (let x = 0; x < 8; x++) {
          const idx = (py * canvasW + c * 8 + x) * 4;
          const rgb = (fb[idx] << 16) | (fb[idx + 1] << 8) | fb[idx + 2];
          if (c0 === -1) c0 = rgb;
          else if (rgb !== c0) {
            if (c1 === -1) c1 = rgb;
            else if (rgb !== c1) { multi = true; break; }
            rowBits |= (1 << x);
          }
        }
        if (rowBits) m1 |= BigInt(rowBits) << BigInt(y * 8);
      }
      if (multi || c1 === -1) {
        line += ' ';
        continue;
      }
      const m0 = (~m1) & fullMask;
      let ch = map.get(m1) || map.get(m0);
      if (!ch) {
        // Underlined DolDoc links set row 7 solid; retry ignoring row 7.
        if ((m1 >> 56n) === 0xffn) ch = mapNoRow7.get(m1 & maskNoRow7);
        else if ((m0 >> 56n) === 0xffn) ch = mapNoRow7.get(m0 & maskNoRow7);
      }
      line += ch || ' ';
    }
    lines.push(line.replace(/\s+$/, ''));
  }
  while (lines.length && !lines[lines.length - 1]) lines.pop();
  return lines.join('\n') + (lines.length ? '\n' : '');
}

function summarizeFramebuffer() {
  const colors = new Map();
  let nonWhite = 0;
  for (let i = 0; i < fb.length; i += 4) {
    const r = fb[i], g = fb[i + 1], b = fb[i + 2];
    const key = (r << 16) | (g << 8) | b;
    colors.set(key, (colors.get(key) || 0) + 1);
    if (r !== 255 || g !== 255 || b !== 255) nonWhite++;
  }
  return {
    width: canvasW,
    height: canvasH,
    frames: putImageDataCount,
    uniqueColors: colors.size,
    nonWhitePixels: nonWhite,
    totalPixels: canvasW * canvasH,
  };
}

let finished = false;
function finish(reason) {
  if (finished) return;
  finished = true;
  if (airJitProof) {
    try {
      const entries = Buffer.from(Module.FS.readFile(airJitProof)).toString().trim().split(/\s+/);
      const air = airJitProofAll ? entries : entries.slice(0, -1);
      const mir = airJitProofAll ? null : entries.at(-1);
      if (!air.length || new Set(entries).size !== entries.length ||
          entries.some(x => !/^[1-9]\d*$/.test(x)) ||
          air.some(x => !airJitOwned.has(x)) || (mir && airJitOwned.has(mir)))
        throw new Error('unexpected backend for one or more table entries: ' + entries);
      console.log(`[${ts()}] VERIFIED AIR table entries ${air.join(', ')}${mir ? '; MIR ' + mir : ''}`);
    } catch (e) {
      fatalErrors.push(`AIR ownership check failed: ${e.message}`);
    }
  }
  for (const spec of expectFiles) {
    const sep = spec.indexOf(':');
    const vpath = sep >= 0 ? spec.slice(0, sep) : spec;
    const needle = sep >= 0 ? spec.slice(sep + 1) : '';
    try {
      const text = Buffer.from(Module.FS.readFile(vpath)).toString('utf8');
      if (!text.includes(needle)) {
        fatalErrors.push(`EXPECT-FILE ${vpath} missing ${JSON.stringify(needle)} (got: ${JSON.stringify(text.trim())})`);
      } else {
        console.log(`[${ts()}] VERIFIED ${vpath}: ${text.trim()}`);
      }
    } catch (e) {
      fatalErrors.push(`EXPECT-FILE ${vpath} unreadable: ${e.message || e}`);
    }
  }
  const stats = summarizeFramebuffer();
  if (reason === 'timeout')
    fatalErrors.push('Hard timeout expired');
  if (stats.frames < minFrames)
    fatalErrors.push(`Expected at least ${minFrames} rendered frames; got ${stats.frames}`);
  if (airJitStrict && !airJitOwned.size)
    fatalErrors.push('strict AIR JIT emitted no functions');
  if (fatalErrors.length)
    console.error(`[${ts()}] FATALS:\n  ` + fatalErrors.join('\n  '));
  console.log(`[${ts()}] DONE (${reason}) frames=${stats.frames} colors=${stats.uniqueColors} nonWhite=${stats.nonWhitePixels}/${stats.totalPixels} fatals=${fatalErrors.length}`);
  if (pngPath) {
    writePng(pngPath, canvasW, canvasH, fb);
    console.log(`[${ts()}] PNG written: ${pngPath}`);
  }
  if (textPath) {
    const screenText = decodeScreenText();
    fs.writeFileSync(textPath, screenText, 'utf8');
    console.log(`[${ts()}] TEXT written: ${textPath}`);
    const errLines = screenText.split('\n').filter(l => /ERROR:|Except:/.test(l));
    if (errLines.length) {
      console.log(`[${ts()}] SCREEN ERRORS:\n  ` + errLines.join('\n  '));
    }
  }
  if (rgbPath) {
    const rgb = Buffer.alloc(canvasW * canvasH * 3);
    for (let src = 0, dst = 0; src < fb.length; src += 4, dst += 3) {
      rgb[dst] = fb[src];
      rgb[dst + 1] = fb[src + 1];
      rgb[dst + 2] = fb[src + 2];
    }
    fs.writeFileSync(rgbPath, rgb);
  }
  process.exit(fatalErrors.length ? 1 : 0);
}

function dispatchKeyCombo(spec) {
  const parts = spec.split('+');
  const keyRaw = parts[parts.length - 1];
  const mods = new Set(parts.slice(0, -1).map(s => s.toLowerCase()));
  const ctrlKey = mods.has('control') || mods.has('ctrl');
  const altKey = mods.has('alt');
  const shiftKey = mods.has('shift');
  const metaKey = mods.has('meta');

  const keyInfo = (k) => {
    if (k.length === 1) {
      const up = k.toUpperCase();
      const code = /[A-Z]/.test(up) ? 'Key' + up : (/[0-9]/.test(up) ? 'Digit' + up : '');
      return { key: k, code, keyCode: up.charCodeAt(0) };
    }
    const special = {
      Escape: { key: 'Escape', code: 'Escape', keyCode: 27 },
      Enter: { key: 'Enter', code: 'Enter', keyCode: 13 },
      Space: { key: ' ', code: 'Space', keyCode: 32 },
      ArrowUp: { key: 'ArrowUp', code: 'ArrowUp', keyCode: 38 },
      ArrowDown: { key: 'ArrowDown', code: 'ArrowDown', keyCode: 40 },
      ArrowLeft: { key: 'ArrowLeft', code: 'ArrowLeft', keyCode: 37 },
      ArrowRight: { key: 'ArrowRight', code: 'ArrowRight', keyCode: 39 },
      Control: { key: 'Control', code: 'ControlLeft', keyCode: 17 },
      Alt: { key: 'Alt', code: 'AltLeft', keyCode: 18 },
      Shift: { key: 'Shift', code: 'ShiftLeft', keyCode: 16 },
    };
    return special[k] || { key: k, code: k, keyCode: 0 };
  };

  const fire = (type, info, extra) => {
    const ev = Object.assign({
      type,
      key: info.key,
      code: info.code,
      keyCode: info.keyCode,
      which: info.keyCode,
      charCode: type === 'keypress' ? info.key.charCodeAt(0) : 0,
      location: 0,
      repeat: false,
      ctrlKey, altKey, shiftKey, metaKey,
      preventDefault() {},
      stopPropagation() {},
      stopImmediatePropagation() {},
    }, extra);
    for (const entry of (listeners.get(type) || [])) {
      try { entry.fn(ev); } catch (e) { console.error('key listener error:', e); }
    }
  };

  if (ctrlKey) fire('keydown', keyInfo('Control'), { ctrlKey: true });
  if (altKey) fire('keydown', keyInfo('Alt'), { altKey: true });
  if (shiftKey) fire('keydown', keyInfo('Shift'), { shiftKey: true });
  const main = keyInfo(keyRaw);
  fire('keydown', main);
  setTimeout(() => {
    fire('keyup', main);
    if (shiftKey) fire('keyup', keyInfo('Shift'), { shiftKey: false });
    if (altKey) fire('keyup', keyInfo('Alt'), { altKey: false });
    if (ctrlKey) fire('keyup', keyInfo('Control'), { ctrlKey: false });
  }, 60);
}

function scheduleKeysAndFinish() {
  if (keysList.length) {
    setTimeout(() => {
      keysList.forEach((k, idx) => {
        setTimeout(() => {
          console.log(`[${ts()}] Sending key: ${k}`);
          dispatchKeyCombo(k);
        }, idx * 400);
      });
      setTimeout(() => finish('wait-complete'), keysList.length * 400 + waitSec * 1000);
    }, keyDelaySec * 1000);
  } else if (!cmd && minFrames) {
    // Emscripten becoming ready does not mean the HolyC desktop has started.
    // Wait for actual presentation, with the hard timeout still in force.
    const waitForFrames = () => {
      if (putImageDataCount >= minFrames) finish('wait-complete');
      else setTimeout(waitForFrames, 50);
    };
    setTimeout(waitForFrames, waitSec * 1000);
  } else {
    setTimeout(() => finish('wait-complete'), waitSec * 1000);
  }
}

setTimeout(() => finish('timeout'), timeoutSec * 1000).unref();

const lazyFiles = new Map([
  ['/Community/TOOM/freedoom1.wad', path.join(siteDir, 'lazy', 'freedoom1.wad')],
]);

globalThis.Module = {
  aiwnAirJit: airJit,
  aiwnAirJitStrict: airJitStrict,
  aiwnLazyFiles: lazyFiles,
  aiwnEnsureLazyFile: async (vpath) => {
    const hostBase = lazyFiles.get(vpath);
    if (!hostBase) return;
    const data = readMaybeCompressed(hostBase);
    globalThis.Module.FS.writeFile(vpath, data);
    lazyFiles.delete(vpath);
  },
  arguments: [],
  canvas,
  locateFile: (p) => path.join(siteDir, p),
  print: (...a) => {
    const s = a.join(' ');
    checkFatal(s);
    if (!quiet) console.log(`[${ts()}] OUT:`, s);
  },
  printErr: (...a) => {
    const s = a.join(' ');
    const owned = /^air-wasm-jit owned entry=(\d+) /m.exec(s);
    if (owned) airJitOwned.add(owned[1]);
    if (airJitStrict && /^air-wasm-jit (?:rejected|fallback) /m.test(s))
      fatalErrors.push(s);
    checkFatal(s);
    origConsoleError(`[${ts()}] STDERR:`, s);
  },
  preRun: [function() {
    if (assetsRaw) unpackAssets(Module.FS, assetsRaw);
    Module.FS.writeFile('/HCRT2.BIN', image, { canOwn: true });
    Module.FS.writeFile('/HCRT2.DBG.Z', debug, { canOwn: true });
    for (const spec of mounts) {
      const sep = spec.indexOf(':');
      if (sep < 0) continue;
      const hostPath = path.resolve(spec.slice(0, sep));
      const vpath = spec.slice(sep + 1);
      const slash = vpath.lastIndexOf('/');
      if (slash > 0) {
        let cur = '';
        for (const seg of vpath.slice(1, slash).split('/')) {
          cur += '/' + seg;
          try { Module.FS.mkdir(cur); } catch (_) {}
        }
      }
      Module.FS.writeFile(vpath, fs.readFileSync(hostPath));
    }
    console.log(`[${ts()}] Loaded HCRT2.BIN=${image.length} bytes`);
  }],
  onRuntimeInitialized: function() {
    console.log(`[${ts()}] Runtime initialized`);
    if (cmd) {
      let tries = 0;
      const timer = setInterval(() => {
        tries++;
        let ok = 0;
        try {
          ok = Module.ccall('AiwnWasmRunText', 'number', ['string'], [cmd]);
        } catch (e) {
          console.error('AiwnWasmRunText threw:', e);
        }
        if (ok) {
          clearInterval(timer);
          console.log(`[${ts()}] Queued cmd (${tries} tries): ${JSON.stringify(cmd)}`);
          if (!finishFile) scheduleKeysAndFinish();
          else {
            const watch = setInterval(() => {
              try {
                if (!Module.FS.stat(finishFile).size) return;
              } catch (_) { return; }
              clearInterval(watch);
              finish('finish-file');
            }, 10);
            watch.unref?.();
          }
        } else if (tries > 120) {
          clearInterval(timer);
          fatalErrors.push('AiwnWasmRunText never became ready');
          finish('cmd-timeout');
        }
      }, 200);
    } else {
      scheduleKeysAndFinish();
    }
  },
  onAbort: (msg) => {
    fatalErrors.push('ABORT: ' + msg);
    finish('abort');
  },
};

const aiwnJsPath = path.join(siteDir, 'aiwnios.js');
globalThis.require = require;
globalThis.__dirname = siteDir;
globalThis.__filename = aiwnJsPath;
vm.runInThisContext(fs.readFileSync(aiwnJsPath, 'utf8'), { filename: aiwnJsPath });
