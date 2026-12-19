# WASM profile after splitting the MIR backend

> Historical MIR results. See [Wasm architecture](WASM_ARCHITECTURE.md)
> for the current AIR pipeline. These numbers do not characterize AIR.


Measured on Linux (Ryzen 7 7745HX), Chrome for Testing 158.0.8127.107,
headless WebGL using SwiftShader, with four reported guest cores. The
before/after runs used the same previously built HCRT and assets, fresh
browser contexts, and alternating build order. The timed runs did not
enable the CPU sampler. This is a local CPU comparison, not a physical
GPU or mobile benchmark.

| Phase | Before median (range), n=5 | After median (range), n=5 |
|---|---:|---:|
| Cold navigation to guest ready and presenting | 3,123 ms (3,118–3,223) | 3,145 ms (3,105–3,175) |
| Talons include and JIT, excluding map initialization | 300 ms (294–307) | 299 ms (295–307) |
| Talons entry to first completed terrain draw | 7,032 ms (6,974–7,085) | 6,985 ms (6,942–7,187) |

The ranges overlap. The refactor does not show a clear runtime regression
or speedup in these runs. The runtime binary grew from 1,701,626 to
1,707,380 bytes (+0.34%). A freshly bootstrapped HCRT's 14,253,898-byte
WASM code section, function/table layout and name section were byte-for-byte
identical to the prior image. The full image was not byte-identical:
initialized data and outer metadata differed. Exact RGB and guest workload
checks also passed with the freshly generated image.

## Where to optimize

1. **Talons rasterizer (steady play).** In three 4-second page-main-thread
   CPU profiles, the exclusive time of `GrHLine`, `GrLineFat3`,
   `GrFillTri0`, `GrVLine`, `GrRect` and `GrBlot` totaled 69–90% of
   non-idle time. On the two claw-heavy traces, `GrHLine` alone was 46–47%
   and `GrLineFat3` another 32–34%, mostly below
   `Sprite3 → GrLine3 → GrLineFat3`. In the other trace, triangle filling
   was largest (29%). Start in `Src/GrBitMap.HC`: try a common-case
   opaque, non-dithered, constant-depth span loop that chooses the raster
   operation outside the pixel loop. Keep the existing path for clipping
   and other draw modes, and test exact pixels, equal-depth ties, clipping,
   and depth writes. Compare the same camera pose, since following a live
   flight is not deterministic even with a fixed map seed.
2. **Talons map build (time to play).** Timers inside the staged game
   measured medians of 2.45 s for `InitElevations`, 1.85 s for panel
   generation plus waiting, and 0.10 s for `CalcNormals`, across three
   profiled runs. `InitElevations` revisits overlapping rectangles in
   a 1,024×1,024 grid. A 2-D rectangle-difference buffer and one prefix-sum
   pass can reduce the writes while preserving RNG order and final clamping.
   Measure worker slices before optimizing panel construction; the page
   profile does not sample the workers.
   A staged prototype matched every byte of the 1,024×1,024 elevation grid
   for five seeds. The first generation fell from 2.45 s to 80 ms; the
   median across the five paired runs was 837 ms versus 31 ms, around
   27× for the elevation routine alone. The timings alternate which
   implementation runs first. This prototype was not applied to the
   shipped game and does not measure a 27× speedup for map or game startup.
3. **Cold boot and JIT.** In the cold samples, 69–70% of busy time was
   unattributed browser `(program)` time; it is not justified to call it
   lexer or MIR time. In the Talons include phase, `Lex` accounted for
   17–18% inclusive, while the named `w_emit_func` frame accounted for
   around 1% inclusive. LTO can inline functions and CDP leaves some
   generated code labeled `fn`. These profiles do not establish that the
   MIR backend is the main JIT cost. Start with lexer and document-reading
   costs if JIT latency becomes a priority, and instrument the renderer,
   WASM module and worker boundaries separately rather than relying on
   inclusive FFI samples.

## Verification and limits

The Linux native bootstrap, JIT arithmetic and 16-core suite passed. The
WASM Node acceptance suite passed, and the control workloads also passed
with the newly bootstrapped HCRT. Chromium verified both 307,200-pixel RGB
oracles and the full Talons roll/pitch/restart/Escape sequence with real
WebGL draw calls. The new backend object cross-compiled for AArch64 Linux,
RV64 Linux, Win64 and Apple Silicon; that is build-only coverage for those
targets, not a new cross-runtime test.

A separate startup probe timed the main-page asynchronous kernel bundle
instantiation at about 9 ms and saw 949 synchronous WASM module constructor
calls before ready. Those are API observations, not a breakdown of the
large `(program)` bucket; V8 can defer compilation and the CPU sampler
does not account for worker or GPU cost.

## Reproduce

See [build and test](BUILD_AND_TEST.md#profiling) for
`tests/workload/profile_wasm.py`. The script saves one raw DevTools
`.cpuprofile` per phase and a JSON summary for each trial. Its staged
Talons fixture preserves the binary sprites, compiles the actual game,
writes a one-time marker after a terrain draw and confirms presentation
continues before exiting with Escape. Main-thread samples do not measure
the GPU or worker CPU. Raw runs from this comparison are in
`build-wasm/backend-audit/profiles/` on the test machine.

## WASM solid offscreen depth spans

On Aiwnios `9a3c42a` with AIR `e16f96a`, Node 26.15 V8 compiled both
`GrHLine` and `GrVLine` with TurboFan. They still accounted for 456 ms and
589 ms of self time in a focused H/V CPU profile. The generic loops retain
coverage, dither, ROP and surface-state work for every span. The original
WASM specialization sent non-aliased offscreen replace-color spans to a
small depth-tested loop. It retained the signed Z check and both stores.
The follow-up below broadens its eligibility.

On the same machine and Node version, 8 base and 8 final optimized cold
processes in four alternating ABBA blocks measured the median of six warm
samples per process. Each sample accepted 12.28M H and 12.29M V pixels.
All draws produced the same full pixel/depth hash, `D07123882C0C3867`.

| Focused span workload | Base median | Optimized median | Change |
| --- | ---: | ---: | ---: |
| `GrHLine` | 59.00 ms | 33.50 ms | -43% |
| `GrVLine` | 76.00 ms | 37.25 ms | -51% |

Both improved in every ABBA block. These are offscreen span times, not
whole-game frame rates. Run the independent pixel/depth oracle with
`scripts/test-wasm.sh depth-lines`. To reproduce the timing against a
release site:

```sh
node wasm/node_harness.js --site /path/to/wasm_site --cores 1 \
  --mount "$PWD/tests/workload/depth_line_bench.HC:/DepthLineBench.HC" \
  --cmd '#include "/DepthLineBench.HC";' --finish-file /DepthLineMetrics \
  --expect-file /DepthLineMetrics:PASS --timeout 22
```

### Offscreen aliases and native x86-64

An offscreen `DCAlias` borrows the owner's color plane, depth plane and
pitch. That does not affect what a clipped span writes. The fixture clears
the borrowed depth pointer before destroying an alias: `DCDel` always
frees that pointer, even though it preserves an aliased color plane. Screen DCs
(including screen aliases), XOR, collision, and either form of dithering
still use their original paths; null depth still delegates to `GrRect`.
The reduced loop now serves WASM and native x86-64; no AArch64, RV64, E2K
or other backend was measured here.

The follow-up used public `1c3753de` with AIR `e16f96a`. On Linux x86-64
(Ryzen 7 7745HX), running the same release native AIR binary in CLI mode
with matched generic and specialized boot images gave these paired timings.
Affinity was CPUs 12 and 14; four ABBA blocks, eight fresh processes per
arm, median across each process's last six samples. Every timed call set
accepted 12,281,000 H pixels and 12,290,830 V pixels; all 112 samples
had color+depth hash `D07123882C0C3867`.

| Focused workload (milliseconds) | Generic | Specialized |
| --- | ---: | ---: |
| x86-64 H, ordinary offscreen | 55.046 | 32.107 |
| x86-64 V, ordinary offscreen | 63.185 | 33.458 |
| WASM H, genuine offscreen alias | 69.751 | 30.500 |
| WASM V, genuine offscreen alias | 89.000 | 32.250 |

The WASM alias rows use Node 26.15.0, one guest core and the same
four-block ABBA protocol (separate processes and identical hashes).
For the WASM alias benchmark, define `DEPTH_BENCH_ALIAS` before including
`DepthLineBench.HC` in the command above. Each run creates and tears down
a genuine alias; the measurement excludes allocation. Both arms use the
same script, endpoints and buffers.

A span win is not a game-frame win. On WASM, enabling aliases in four
previous ABBA blocks left the real Talons CPU draw at **31.500 → 31.500
ms**. Native x86-64 on CPU 10 gave **32.300 → 31.989 ms** over two ABBA
blocks with the complete specialization. The native difference is about
1%, not evidence of an FPS improvement. Each replay uses a single guest
core, 16 warmup frames and 12 measured calls to the real `Core0Talons`;
it fixes clocks, scheduling of panels and the input/state sequence. All
96 sampled native frame hashes matched the corresponding WASM frame
hashes, including depth. To generate the exact replay from stock Talons:

```sh
python3 tests/workload/make_talons_depth_replay.py /tmp/TalonsFrameBench.HC
node wasm/node_harness.js --site /path/to/wasm_site --cores 1 \
  --mount /tmp/TalonsFrameBench.HC:/TalonsFrameBench.HC \
  --cmd '#include "/TalonsFrameBench.HC";' --finish-file /TalonsFrameDone \
  --expect-file /TalonsFrameDone:TALONSFRAME --timeout 28
```

The `depth-lines` correctness gate compares whole padded color and depth
planes against an independent coordinate-based reference after each of
2,496 horizontal/vertical spans, through both an owner and a real alias.
It covers signed Z extremes, equality, dither probabilities 0 and 65535
(using repeatable RNG, not assuming 65535 always selects the second
pen), literal color bytes, lighting flags, collision counts and clipping.
Separate checks cover the lit material pen, suppressed draw with extents
and nearest-point updates, null depth and a clipped screen alias. A
strict-less-than mutation of the reference rejected the first equality
case (production accepted 12 pixels, mutant accepted none).

## Rejected experiments

### Typed function-reference table (`table.get` + `call_ref`) for intra-bundle indirect calls

Prototyped adding a compact 32-bit typed table (`(table nfuncs nfuncs (ref null 1))`)
populated by an active `flags=6` `(ref 1)` element segment and dispatching
intra-bundle variable indirect calls via `table.get 1` + `call_ref 1` instead of
`call_indirect` on `table 0`.

Measured on Node v26.14.0 (V8 TurboFan), 50M calls, median of 5 runs:

| Dispatch path | 50M calls | Notes |
|---|---:|---|
| `call_indirect` (`table64 anyfunc @ 0x100000`) | 16.45 ms | V8 flat native `WasmDispatchTable` |
| `call_indirect` (compact 32-bit `funcref @ 0`) | 16.35 ms | Same native dispatch path |
| `table.get` + `call_ref` (inside loop) | 44.06 ms | **2.7× slower** — `table.get` invokes V8's `WasmTableGetFuncRef` stub to materialize a GC `WasmFuncRef` wrapper |
| `call_ref` (ref hoisted into a local) | 12.30 ms | **1.34× faster**, only when `table.get` is avoided |

In full 4 s cold boots, the prototype also grew `HCRT2.BIN` by +137 KB raw and
increased process user CPU from 7,309 ms to 8,257 ms. Because HolyC stores
function pointers as raw `I64` integers in linear memory, indirect calls must
translate `I64 → function` on the fly, where `call_indirect` is already V8's
fast path. Reverted; do not re-introduce `table.get` + `call_ref` for
integer-indexed HolyC calls.
