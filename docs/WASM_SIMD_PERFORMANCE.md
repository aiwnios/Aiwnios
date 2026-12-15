# WASM SIMD and memory fast paths

> Historical MIR results. See [Wasm architecture](WASM_ARCHITECTURE.md)
> for the current AIR pipeline. These numbers do not characterize AIR.


These are changes to the MIR **WASM** emitter and WASM SDL presentation.
They do not change Cranelift, the native renderer, game sources, or demos.

- Fixed-size MIR copies through 128 bytes load all source chunks before
  storing in reverse. That makes overlapping copies safe without a runtime
  direction branch or two copies of the generated body. The emitter uses
  16-byte SIMD loads and stores, plus exact-width scalar tails.
- Fixed-size equality comparisons reduce vector XOR/OR on the operand stack
  and handle the scalar tail separately, avoiding scratch-local traffic.
  They keep the existing equality/non-equality result contract.
- The Wasm renderer converts 16 indexed pixels at a time when all 16 banks
  of the SDL palette repeat. It masks the indexes to 0–15 before relaxed
  swizzle, so there is no undefined/out-of-range lane behavior. An
  arbitrary palette falls back to the original 256-entry scalar lookup.

## Measurements

Linux/Ryzen 7 7745HX. The starting point is the previous JIT optimization,
not the old pre-jump-table runtime. The MIR benchmark uses Chrome for
Testing 158.0.8127.107, the same HCRT and assets, and four alternating
baseline/optimized pairs. The separate renderer-kernel test uses Node
26.14.0, seven alternating pairs, and full 640×480 frames. Neither is an
end-to-end game FPS benchmark.

| Workload | Before | After |
|---|---:|---:|
| 10 million pairs of overlapping 127-byte copies | 153.25 ms | 113.00 ms |
| 15 million 127-byte equality comparisons | 114.00 ms | 108.00 ms |
| 15 million 127-byte fills | 70.00 ms | 70.25 ms |
| Whole MIR memory benchmark, including first iterations | 1,973 ms | 1,787 ms |
| Indexed → RGBA expansion per full frame | 0.1215 ms | 0.0234 ms |

Copy time dropped 26%; the palette kernel was about 5.2× faster, saving
about 0.10 ms per frame in isolation. Inspecting the actual generated JIT
modules showed the sample copy body and its module metadata shrank from
2,859 to 2,311 bytes and the comparison module from 2,657 to 2,505 bytes.
An experimental fill-constant hoist made the fill loop slower; it was
discarded, leaving fill essentially unchanged.

## Reproduce

Serve two local WASM builds with the same HCRT and assets for the JIT A/B:

```sh
python3 -B tests/workload/bench_jit_simd.py \
    --url http://127.0.0.1:8114/baseline/wasm/run.html \
    --url http://127.0.0.1:8114/optimized/wasm/run.html \
    --out build-wasm/simd-memory.jsonl --repeat 4
```

The first session for each build checks every length from 0 to 128,
overlap in both directions, padding, and comparisons with a mismatch at
each covered byte and just past the covered region. The runner also saves
the generated modules for disassembly.

```sh
mkdir -p build-wasm
emcc -I. -O3 -msimd128 -mrelaxed-simd --no-entry -sSTANDALONE_WASM \
  tests/workload/wasm_palette_bench.c -o build-wasm/palette-bench.wasm
node tests/workload/wasm_palette_bench.mjs build-wasm/palette-bench.wasm
```

The palette test checks RGBA bytes, padded rows, scalar tails, and
rejection of a non-repeating palette without modifying the output. Raw
benchmark artifacts from this run are under `build-wasm/simd-audit/`.

The rebuilt HCRT passed the 12-case Node suite (including the stock games
and 16-core checks), the JIT dispatch and utility workloads, and two
pixel-exact Chromium WebGL scenes, including a palette change.
