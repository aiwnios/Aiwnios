// Run with the standalone .wasm built from wasm_palette_bench.c.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import {performance} from 'node:perf_hooks';

const {instance} = await WebAssembly.instantiate(fs.readFileSync(process.argv[2]));
const {memory, input, output, palette, scalar, simd} = instance.exports;
const src = new Uint8Array(memory.buffer, input(), 660 * 480);
const dst = new Uint8Array(memory.buffer, output(), 2608 * 480);
const lut = new Uint32Array(memory.buffer, palette(), 256);
for (let i = 0; i < src.length; i++) src[i] = (i * 131 + (i >> 5)) & 255;
for (let i = 0; i < lut.length; i++) lut[i] = Math.imul(i & 15, 0x9e3779b1) >>> 0;

for (const [width, height] of [[1, 1], [15, 3], [16, 5], [17, 7], [633, 53], [640, 480]]) {
  const shape = [660, 2608, width, height];
  dst.fill(0x99);
  scalar(...shape);
  const expected = new Uint8Array(dst);
  dst.fill(0x99);
  assert.equal(simd(...shape), 1);
  assert.deepEqual(dst, expected, `RGBA/padding mismatch at ${width}×${height}`);
}
lut[173] ^= 0x1;
dst.fill(0x99);
assert.equal(simd(660, 2608, 640, 480), 0);
assert(dst.every(x => x === 0x99), 'non-repeating palette touched output');
lut[173] ^= 0x1;

const shape = [640, 2560, 640, 480];
const trials = {scalar: [], simd: []};
for (const fn of [scalar, simd]) for (let i = 0; i < 80; i++) fn(...shape);
for (let trial = 0; trial < 7; trial++) {
  for (const [name, fn] of (trial % 2 ? [['simd', simd], ['scalar', scalar]] :
                                       [['scalar', scalar], ['simd', simd]])) {
    const start = performance.now();
    for (let i = 0; i < 600; i++) fn(...shape);
    trials[name].push((performance.now() - start) / 600);
  }
}
const median = xs => xs.slice().sort((a, b) => a - b)[xs.length >> 1];
console.log(JSON.stringify({pixels: 640 * 480, per_frame_ms: trials,
  scalar_median_ms: median(trials.scalar), simd_median_ms: median(trials.simd),
  verified: 'exact RGBA, padded pitch, scalar tails, non-repeating palette fallback'}, null, 2));
