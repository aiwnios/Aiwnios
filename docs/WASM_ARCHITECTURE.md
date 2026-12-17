# WebAssembly Architecture (Native Wasm64 JIT + AOT)

Aiwnios runs TempleOS in the browser without emulating a single x86 instruction. There is no Bochs, no QEMU, no bytecode interpreter, and no precompiled game hack. The build compiles the HolyC kernel (`HCRT2.BIN`) directly into a native `wasm64` module ahead of time, and the resident HolyC compiler running inside that module JIT-compiles every command, DolDoc script, and game (`Talons`, `Varoom`, `zRun`, `TOOM`) on demand into fresh native WebAssembly modules.

The initial spark for runtime JIT compilation inside WebAssembly came from [Andy Wingo's 2022 essay on JIT code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly). Aiwnios pushes that idea all the way to a full multi-core, preemptible, self-hosting operating system environment running on Chromium 137+, Firefox 153+, and Node.js 26.

## End-to-End Pipeline

```text
  HolyC Source (Src/ or live prompt / games)
       │
       ▼
  ┌────────────────────────────────────────────┐
  │ Resident HolyC Compiler (Src/CMain.HC)     │
  │  • AiwnBatchSimple coalesces simple stmts  │
  │  • Emits typed CIR via direct_handoff.c    │
  └─────────────────────┬──────────────────────┘
                        ▼
  ┌────────────────────────────────────────────┐
  │ Middle-End Lowering (c/backend/block_lower)│
  │  • TYPED_LOCALS + VALUE_ARGS               │
  │  • air_global_ssa scalar promotion         │
  └─────────────────────┬──────────────────────┘
                        ▼
  ┌────────────────────────────────────────────┐
  │ AIR Wasm64 Emitter (vendor/air/src/wasm.c) │
  │  • Structured loops with native AIR_SWITCH │
  │  • Direct AOT call / fused cmp+branch      │
  │  • Sound memarg.offset folding (< 1024)    │
  │  • Native exnref try_table / catch_ref     │
  └──────────┬──────────────────────┬──────────┘
             │ AOT (HCRT2.BIN)      │ Live JIT
             ▼                      ▼
  ┌─────────────────────┐  ┌─────────────────────────────────┐
  │ Binaryen wasm-opt   │  │ aiwnLateLink (wasm/runtime_glue)│
  │ Intra-function pass │  │  • Copies bytes from SharedMem  │
  │ 15.1 MB -> 4.44 MB  │  │  • Instantiates in local worker │
  │ .gz: 4.03MB -> 789K │  │  • Publishes to JIT registry    │
  └──────────┬──────────┘  └────────────────┬────────────────┘
             └──────────────┬───────────────┘
                            ▼
         Worker-Local WebAssembly.Table (base 0x100000+)
         Direct AOT call | Indirect guest call_indirect
```

## Build, Serve, and Test

The default Bazel pipeline pins Emscripten 7.0.1 and builds three artifacts into `bazel-bin/wasm_site/`: the slim C/SDL Emscripten host (`aiwnios.wasm`), the AOT-compiled and Binaryen-optimized kernel (`HCRT2.BIN.gz`), and the compressed TempleOS drive (`assets.pack.gz`).

```sh
./scripts/build-wasm.sh            # release (full LTO); pass --dev for fast links
./scripts/serve-wasm.sh            # COOP/COEP + Document-Policy: js-profiling on :8114
./scripts/test-wasm.sh             # 12-case headless Node.js 26 regression suite
./scripts/test-wasm.sh zrun talons # focused subset
```

Open `http://127.0.0.1:8114/wasm/run.html` in Chromium 137+ or Firefox 153+. Cross-origin isolation headers (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`) enable `SharedArrayBuffer` for multi-core workers.

## Uniform Guest ABI and `AiwnBatchSimple`

Every compiled HolyC function pointer in Wasm64 is a table index, never a raw byte address. Low table indices belong to Emscripten host exports and retain their native signatures; the AOT kernel bundle (`c/aiwn_wasm_bundle.c`) occupies indices starting at `0x100000`, and live JIT modules allocate ranges above the bundle.

- Uniform 16-word guest signature: generated guest functions share a 16-argument `i64` signature returning `i64`. `F64` arguments travel as IEEE-754 bit patterns across the call boundary while arithmetic inside each function operates on native `f64` locals.
- Direct host bridge: the JS loader inspects host export signatures once at startup, and `c/wasm_state.c` provides a fast dispatch path for frequent host imports.
- `AiwnBatchSimple`: interactive TempleOS code and `#include` files often execute hundreds of top-level statements in sequence. Compiling one WebAssembly module per statement would drown the browser in module instantiation overhead. `Src/CMain.HC` batches consecutive simple top-level statements into a single synthetic unit, flushing automatically at control boundaries, declarations, or the batch size cap while preserving exact HolyC semantics.

## Shared Memory, Worker-Local Tables, and Lazy Cross-Core Linking

WebAssembly threads share a single `memory64` `SharedArrayBuffer`, so every guest heap allocation, `CTask`, `CHashTable`, and framebuffer pixel is immediately visible to every core. Function tables, however, are strictly local to each Web Worker: inserting a JIT-compiled function into Core 0's `WebAssembly.Table` does not make that slot callable on Core 1.

```text
  Core 0 (Main / WinMgr)                 Core 1 (Worker)
  ┌──────────────────────────┐           ┌──────────────────────────┐
  │ JIT compiles Foo()       │           │ Calls Foo() via table[K] │
  │  1. Instantiates locally │           │  1. table[K] is null     │
  │  2. Installs table[K]    │           │  2. Calls aiwnLinkJitAt  │
  │  3. Records (K, bytes)   │──┐        │  3. Instantiates module  │
  └──────────────────────────┘  │        │  4. Installs table[K]    │
                                ▼        │  5. Subsequent calls hit │
                   ┌──────────────────────────┐   local table[K]    │
                   │ Shared JIT Registry      │◀────────────────────┘
                   │ (c/wasm_state.c)         │
                   └──────────────────────────┘
```

- Worker startup installs the AOT kernel entries without re-running static data initializers that Core 0 already populated in shared memory.
- When Core 1 invokes a JIT function compiled on Core 0 for the first time, `aiwnLinkJitAt` fetches the recorded module bytes from the shared JIT registry in `c/wasm_state.c`, instantiates the module with Core 1's imports, and populates slot `K` in Core 1's local table. Every call after that executes at native indirect-call speed.
- Each worker runs with its own task and CPU context (`aiwn_task_owners` guarded by an acquire/release spinlock).

## Cooperative Multitasking via JSPI (Zero Asyncify)

Traditional WebAssembly ports fake coroutines with Binaryen Asyncify, which instruments every function in the binary, bloats code size by 2x to 3x, and slows down every call frame. Aiwnios rejects Asyncify completely and uses native **WebAssembly JavaScript Promise Integration (JSPI)**:

- Every guest task entry runs through `WebAssembly.promising`.
- `AiwnWasmParkAndWake` (`c/wasm_state.c`) is imported through `WebAssembly.Suspending` and returns a scheduler promise when a task yields, sleeps, or waits on I/O.
- Resolving that promise resumes the exact live Wasm stack with zero instrumentation overhead in normal code. Non-yielding host calls execute synchronously without touching JSPI.
- `wasm/runtime_glue.js` tracks parked task segments per worker and resumes nested segments innermost first.

Crucially, the WebAssembly call stack and the guest's addressable linear-memory frame are decoupled. Emscripten's `__stack_pointer` is unsafe for suspended multi-task frames, so addressable HolyC locals live in per-task linear memory tracked by `__aiwn_frame_cell`. Pure leaf functions do not touch the frame cursor; framed callers reserve space around calls or yields and restore the cursor on exit.

## Native Wasm `exnref` Exceptions

TempleOS relies heavily on `try`/`catch`, `throw`, and `SetJmp`/`LongJmp`. Rather than emulating stack unwinding with branch flags on every call return, AOT and JIT modules on a worker share a single native WebAssembly exception tag (`__aiwn_exn_tag`).

- AIR emits native `try_table`, `catch_ref`, and `throw_ref` instructions (`vendor/air/src/wasm.c`).
- Functions containing a `SetJmp` site allocate a lightweight activation cookie and jump-pad continuation. `LongJmp` throws `(cookie, continuation)` via `__aiwn_exn_tag`.
- Matching activations dispatch directly to the saved continuation; intervening handlers that do not own the cookie rethrow the original `exnref` untouched. The HolyC exception payload itself stays in guest task state.
- Functions without `try`/`SetJmp` pay zero handler overhead. Framed functions wrap nested calls and yields in a cleanup region that restores `__aiwn_frame_cell` on both normal return and exception unwind.

## V8 Liftoff and Turboshaft-Guided Code Generation

Every design choice in `vendor/air/src/wasm.c` was informed by reading V8's actual baseline and optimizing compilers (`baseline/liftoff-compiler.cc` and `turboshaft-graph-interface.cc`) so neither tier hits pathological stalls or deoptimizing patterns:

1. **Liftoff local discipline**: V8's `SpillLocalsInitially` spills all non-parameter locals on function entry once `num_locals - num_params > 5` on x64, and `kMaxTrackedLoopLocals = 29` caps loop register pinning (`wasm-module.h`). Keeping local counts minimal and sorted lets hot loops stay in registers right from Liftoff startup.
2. **Native `AIR_SWITCH` inside `structured_loops()`**: Flattening a function into an outer `loop` + `br_table` dispatcher forces Liftoff to emit binary-search branch trees (`GenerateBrTable`) and forces Turboshaft's `AnalyzeLoopAssignment` to create loop-carried `PendingLoopPhi`s for every assigned local, killing inner-loop LICM and memory64 bounds-check hoisting. Supporting `AIR_SWITCH` natively inside `structured_loops()` keeps hot rasterizers like `GrHLine` and `GrVLine` as clean nested Wasm `loop`s.
3. **Sound `memarg.offset` folding on `memory64`**: On `memory64`, non-constant loads emit explicit bounds checks (`cmpq`/`jae` against `kMaxMemory64Size - end_offset`) and stores emit dynamic `MemSize` checks. Folding constant field displacements directly into `memarg.offset` yields a single `[mem_start + index + disp32]` addressing mode and lets Turboshaft share bounds checks across struct fields, while eliding single-use `AIR_ADD` temporaries (guarded against `AIR_STORE(a=i, b=i)` self-stores). Because WebAssembly computes `index + offset` with unbounded unsigned arithmetic whereas 64-bit pointer arithmetic wraps modulo `2^64`, folding is strictly restricted to `AIR_FRAME_ADDR` bases (`<= INT32_MAX`) or small displacements `< 1024` (covered by Emscripten's `[0, 1024)` NULL guard page).
4. **Direct AOT `call`, fused compare-and-branch, and SSA promotion**: Intra-bundle AOT `AIR_CALL` sites emit direct `call (5 + (addr - guest_base))` instead of `table.get`/`ref.is_null`/`call_indirect`, allowing Turboshaft to inline directly across `HCRT2.BIN` calls. Single-use `AIR_ICMP`, `AIR_FCMP`, and `AIR_ZERO` feeding `AIR_JNZ` fuse into raw `i32` comparisons via `wasm_match_cmp_branch`. In the middle-end (`c/cl_bridge/ir.inc`, `c/backend/block_lower.inc`), `TYPED_LOCALS`, `VALUE_ARGS`, and `air_global_ssa` promote non-escaping locals and arguments out of linear memory into Wasm locals.

## Safe Intra-Function Binaryen `wasm-opt` Pipeline

`wasm/extract_bundle.py --optimize-hcrt` (wired into `BUILD.bazel`, `wasm/build.sh`, and `wasm/opt_bundle.sh`) runs a curated intra-function Binaryen `wasm-opt` pass pipeline (`--licm`, `--precompute-propagate`, `--coalesce-locals-learning`, `--reorder-locals`, and related local optimizations) over the AOT `HCRT2.BIN` bundle while strictly preserving exact function indices, element table layout, passive data segments, and `--profiling-funcs` symbol names.

Measured impact on the Bazel WASM dev build (`8,501` functions):

| Metric | Before | After Raw AIR | After Safe Binaryen | Total Reduction |
|---|---|---|---|---|
| Wasm bundle size | `15.1 MB` | `5.93 MB` | `4.44 MB` (`4,442,106` B) | `-70.6%` (`-25.0%` Binaryen) |
| `HCRT2.BIN` uncompressed | `16.2 MB` | - | `5.52 MB` | `-65.9%` |
| `HCRT2.BIN.gz` compressed | `4.03 MB` | - | `789 KiB` | `5.0x` smaller |
| `$GrHLine` / `$GrVLine` locals | `80+` `i64` + `br_table` | - | `0` extra `i64` (16 params + 1 `exnref`) | `0.039s` `BenchRaster(100)`, `0.025s` `BenchHV(25)` |

## Real-Code Model Checking of `wasm.c`

The Wasm64 emitter is not merely unit-tested; its actual C source (`vendor/air/src/wasm.c`) is directly `#include`d into exhaustive C11 state-space verifiers (`tests/mc/mc_air_real.c` and `tests/mc/mc_air_exhaustive.c`, run via `./scripts/verify-models.sh`) compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined`:

- **Structured CFG and `AIR_SWITCH` verification (`2.62M` CFGs)**: exhaustively enumerates CFG shapes across `N = 1..5` blocks (including empty forwarding blocks that exercise `air_switch_case_body()`), checking zero crossing loop intervals, zero side entries, exact `branch_depth()` nesting, and constructive Wasm `block`/`loop` label-stack equivalence.
- **Memory64 `memarg.offset` soundness (`33.66M` `(base, imm)` pairs)**: tests real `wasm_match_mem_offset()` across boundary 64-bit addresses (`[0..2048]`, `[2^32-2048..2^32+2048]`, `[UINT64_MAX-2048..UINT64_MAX]`) for both `base + imm` and `imm + base` operand orders, confirming zero wrap-around traps for all folded pairs and confirming exact counterexamples at `imm = 1025, base = UINT64_MAX`.
- **JSPI worker ownership and `WAKE_KILL` (`specs/AiwnSchedWasm.tla`)**: formally checked with TLC2 and `tests/mc/genmc_wasm_owners.c` to guarantee single-worker ownership and deadlock-free cross-core `coreWake` handoffs.

## Diagnostics and Historical Benchmarks

- A timer-driven flag in shared memory lets compiled backedges poll for user break requests (`Ctrl+Alt+C`), yielding cleanly to the browser and delivering the guest break on resumption.
- `CallerRep`, `Uf()`, and `ProfRep` use `HCRT2.DBG.Z` and `--profiling-funcs` metadata (with Chrome's `Document-Policy: js-profiling` JS Self-Profiling API when served via `./scripts/serve-wasm.sh`).
- See [docs/BUILD_AND_TEST.md](BUILD_AND_TEST.md) for browser profiling and CI commands. [Wasm performance](WASM_PERFORMANCE.md), [JIT measurements](WASM_JIT_PERFORMANCE.md), and [SIMD measurements](WASM_SIMD_PERFORMANCE.md) are preserved as historical records (their retired MIR numbers are not measurements of current AIR).
