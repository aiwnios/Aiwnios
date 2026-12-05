# Cranelift native code generation

Dense HolyC switches (8 to 4,096 slots) use a Cranelift jump table instead of
a comparison per case. The signed input is normalized and checked at full
64-bit width before the table index is narrowed to 32 bits. Holes retain the
default destination. Smaller and oversized tables keep the existing compare
path. The compiler also caches target ISAs separately by optimization setting,
so switching between JIT and AOT work no longer flushes the cache.

## Linux x86-64 release builds

| Build | Warm runtime, 4M dispatches | JIT compilation, 400 functions | Bootstrap | Native function span |
| --- | ---: | ---: | ---: | ---: |
| Cranelift before | 43.49 ms | 28.00 ms | 2.45 s | 1,883 B |
| Cranelift after | 36.19 ms | 27.55 ms | 2.39 s | 1,524 B |
| MIR native | 89.95 ms | 27.49 ms | 2.07 s | 2,115 B |

Runtime and compile measurements are medians across seven interleaved runs per
build; each run discards its first dispatch sample and checks a reference
checksum on each timed sample. Both Cranelift builds used the same boot image
for this benchmark. Bootstrap timings are the median of five fresh runs per
build. Code spans are reported by HolyC `Uf`; they include embedded table data
and are not whole-module sizes. The dispatch improvement is for this workload,
not a system-wide speedup.

```sh
python3 tests/workload/bench_native_codegen.py \
  --backend cr-before=build-cr-before --backend cr-after=build-cr-after \
  --backend mir=build-native-mir --repeat 7 --out build-native-bench
```

The benchmark tests negative and extreme inputs, holes, legal computed switch
cases, and values separated by 2^32 that would alias a valid 32-bit index.
A fresh Cranelift boot image also passed the raster pixel oracle, Collision,
editor/save, ElephantWalk, file/compression/DolDoc/Sort and multiprocess smoke
tests. The standalone AOT probe compiled with zero errors but did not complete
loading on any of the three builds; it is not counted as a pass. Measurements
here do not cover AArch64 or RV64.

## WASM output

MIR is the only HolyC-to-WASM backend integrated into the bootable Aiwnios browser build. Browser configuration
sets `AIWN_BACKEND=MIR` even if Cranelift is requested. An explicit native
`AIWN_WASM_HCRT=ON` build with Cranelift errors out rather than producing a
Cranelift browser kernel. The experiment below emits a standalone comparison artifact.

For the same switch fixture, the live MIR JIT in Chromium emitted an 8,400-byte
WASM module (7,913-byte function body). Its `br_table` dispatches the generic
resume/program-counter states, while the case selection still uses
comparisons. The optimized native Cranelift function instead indexes its table
directly by the HolyC case value. Module and native function sizes are not
directly comparable.

### Experimental Cranelift IR export

A native Cranelift build can now export a selected JIT function as a standalone
WASM module. It clones the function's Cranelift IR, removes the redundant
native F64 result register, runs Cranelift's optimizer, then emits WASM
directly. It does not go through MIR or affect the executable's native code.
The module exports `run` and does not import the Aiwnios runtime. Its private
WASM memory is only used for statically bounded frame accesses.

```sh
python3 tests/workload/check_cranelift_wasm_export.py build-cranelift \
  --out build-cranelift/wasm-export-audit/check
```

The build directory must contain the native Cranelift executable and its
native `HCRT2.BIN` and `HCRT2.DBG.Z`. The test uses Node to instantiate the
actual output and checks signed switch boundaries, holes and 32-bit index
aliases, plus loop and overflow vectors. It also checks that a guest-pointer
load is rejected rather than compiled against the wrong address space.

For stand-alone temporary experiments set `AIWN_CL_WASM_FUNCTION` to the
function identity reported by `AIWN_CL_DEBUG=1` and set
`AIWN_CL_WASM_OUTPUT` to a new absolute file path. The current self-hosted
frontend often reports a synthetic `__stmt_<line>` identity, so use a separate
file for each test. The normal native compile still runs even if the WASM
export is rejected; check the explicit export status.

For the dense switch, the Cranelift-IR standalone export is 1,724 bytes;
the full MIR browser JIT module was 8,400 bytes. The two
formats are **not interchangeable**: MIR also satisfies Aiwnios's shared
memory and function table ABI, while the experiment runs only in isolation.
The standalone export passed 70 switch vectors and 7 loop vectors in Node, and
a signed-switch smoke test in Chromium.

### Runtime-module export

Set `AIWN_CL_WASM_RUNTIME=1` with the native compiler's WASM export
variables to generate an Aiwnios JIT module instead of a standalone module.
It uses the real shared memory64, table64 and 16-argument bit-pattern ABI. It
installs at the loader's assigned table slot and is replayable on a worker
from the shared JIT registry. Non-escaping, fixed-offset frame accesses
become per-invocation locals rather than sharing a spill buffer across
recursive calls or tasks. Indirect calls via a function-pointer parameter
dispatch to host FFI, bundled guest functions, or the worker-aware JSPI JIT
trampoline according to the supplied runtime table index. A native pointer
embedded in the generated IR is not a valid guest pointer.

```sh
scripts/serve-wasm.sh 18241 build-wasm/site
# In another terminal:
python3 tests/workload/check_cranelift_wasm_runtime.py build-cranelift \
  --chromium /path/to/chrome --url http://127.0.0.1:18241/wasm/run.html
```

This loads the exported modules through the existing late linker and then
calls them from HolyC, not from a standalone JS harness. Chromium verified an
I64 switch with holes and wide-index guards, I16 narrowing plus F64 arguments,
guest-memory read/write, C `StrLen` via host FFI, a suspending call back into
a MIR-compiled function, a Cranelift-to-Cranelift call, and a direct worker
`JobQue` call that replays the Cranelift module from shared memory.

### Full kernel & in-browser WASM backend

Cranelift now supports both:

1. **Full single-module AOT `HCRT2.BIN` emission** (`-DAIWN_BACKEND=CRANELIFT -DAIWN_WASM_HCRT=ON`, or `AIWN_HCRT_BACKEND=CRANELIFT ./scripts/build-wasm.sh`), emitting all 8,482 HolyC kernel functions, data segments, symbol/short relocations, per-task downward-growing frame cells, `try_table`/`catch_ref` exception handling (`AIWNIOS_SetJmp`/`AIWNIOS_LongJmp`), `TaskContextSetRIP`, and `AiwnWasmYield` into one WebAssembly module.
2. **In-browser `wasm64` JIT compilation** (`-DAIWN_BACKEND=CRANELIFT` under Emscripten, or `AIWN_BACKEND=CRANELIFT ./scripts/build-wasm.sh`), cross-compiling `cranelift_backend` to `wasm64-unknown-unknown` with `-Z build-std=std,panic_abort`, sharing Emscripten's `mimalloc` allocator, and emitting single-function late-linked JIT modules with loop-backedge epoch break polling (`Ctrl+Alt+C/X`).

MIR remains the default in `scripts/build-wasm.sh` because Rust/Cranelift compiles more slowly during iterative development, while Cranelift is selectable via `AIWN_BACKEND=CRANELIFT` (or individually via `AIWN_HCRT_BACKEND` / `AIWN_WASM_BACKEND`).

#### MIR vs Cranelift `HCRT2.BIN` (Node.js v26, medians of 3 runs, same `aiwnios.wasm` runtime)

| Metric | MIR `HCRT2.BIN` | Cranelift `HCRT2.BIN` | Delta |
| --- | ---: | ---: | ---: |
| Raw WASM bundle (8,482 functions) | 14,775,613 B (14.8 MB) | **6,834,466 B (6.8 MB)** | **2.16× smaller (-53.7%)** |
| Gzipped `HCRT2.BIN.gz` | 3,887,076 B (3.89 MB) | **2,096,589 B (2.10 MB)** | **1.85× smaller (-46.1%)** |
| Host bootstrap (`-db`) | 1,461 ms | **1,426 ms** | **1.02× faster** |
| Rasterizer (`GrRect`/`GrLine`/`GrCircle`, 60 frames) | 518.0 ms | **254.0 ms** | **2.04× faster** |
| Compression (`CompressBuf`/`ExpandBuf`, 256 KiB × 10) | 120.0 ms | **53.0 ms** | **2.26× faster** |
| QuickSort (`QSortI64`, 50k × 10) | 217.0 ms | **173.0 ms** | **1.25× faster** |
| DolDoc (`DocPrint`/`MStrPrint`, 5k lines) | 173.0 ms | **16.0 ms** | **10.81× faster** |
| Cold boot + benchmark wall time | 4.05 s | **3.30 s** | **1.23× faster** |

Both the Cranelift `HCRT2.BIN` (on MIR runtime) and the full 100% Cranelift site (`HCRT2.BIN` + `wasm64` Cranelift `aiwnios.wasm`, ~4.0 MB) pass all 12 Node.js acceptance cases (`boot`, `ed_personal`, `man_uf`, `uf_uf`, `callerrep`, `ctrl_alt_c`, `ctrl_alt_x`, `ctrl_m`, `talons`, `varoom`, `zrun`, `mp_threads` with 16 cores), exact 640×480 RGB pixel `workloads` (`different_pixels: 0`), `jit-dispatch`, and `boot-stress` (12/12 cold boots).
