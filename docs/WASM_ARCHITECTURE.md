# How Aiwnios runs in WebAssembly

Aiwnios compiles HolyC to Wasm64. It does not emulate an x86 machine:
the build emits a kernel module, and the HolyC compiler running inside
that module compiles new definitions. The host provides display, input,
storage, workers and dynamic module linking.

## Build and run

The default [Bazel build](BUILD_AND_TEST.md#webassembly-build-pipeline)
pins Emscripten 7.0.1. The native seed emits `HCRT2.BIN` as one Wasm
module. The build separately compiles the C/SDL host to `aiwnios.wasm`,
compresses the kernel bundle and packages the guest files. AIR emits both
the AOT kernel and the live HolyC modules. The retired MIR backend is not
part of this pipeline.

```sh
./scripts/build-wasm.sh
./scripts/serve-wasm.sh
./scripts/test-wasm.sh zrun jit-dispatch
```

Open `http://127.0.0.1:8114/wasm/run.html`. Use a browser that passes
[the runtime feature checks](../wasm/run.html); the server supplies the
cross-origin isolation headers needed for shared memory. Headless CI
uses Node.js 26. The [main CI workflow](../.github/workflows/ci.yml)
tests boot, headless workloads, JIT dispatch, and Chromium and Firefox.
`suite=all` includes Wasm and JVM as jobs in the same workflow. The
workflow does not deploy Pages from the feature branch.

## From CIR to a callable table index

```mermaid
flowchart LR
    S["HolyC source"] --> C["Resident compiler: typed CIR"]
    C --> L["Aiwnios lowering to AIR"]
    L --> W["AIR Wasm module bytes"]
    W --> J["JS glue instantiates module"]
    J --> T["Wasm table entry"]
    T --> R["Guest indirect call"]
```

The [direct handoff](../c/direct_handoff.c) passes typed CIR to the
[backend](../c/backend/block_lower.inc). AIR's Wasm emitter lives in
[`src/wasm.c`](../vendor/air/src/wasm.c).
[`aiwnLateLink`](../wasm/runtime_glue.js) copies the module bytes out of
shared memory, instantiates them with the current worker's imports, and
installs the exports in that worker's table. A generated function pointer
is a table index, not a byte address or a JVM-style handle.

Generated guest calls use a uniform 16-word argument ABI with an
`i64` result. Floating arguments can travel as IEEE bit patterns across
that boundary; arithmetic uses their actual types. The
[AOT bundle](../c/aiwn_wasm_bundle.c) uses table indices beginning at
`0x100000`, above the host functions. Low host entries keep their
Emscripten signatures. The JS loader reads those signatures from the
host module, and [the C bridge](../c/wasm_state.c) has a fast dispatch path
for common imports.

[Top-level compilation](../Src/CMain.HC) can batch successive simple
statements to avoid creating a module for each one. The frontend flushes
the batch at control boundaries or its size limit. Functions and
declarations still affect the session according to their normal HolyC
semantics.

## Shared memory, worker-local tables

Workers share guest linear memory, but each worker has its own function
table. Installing a JIT function on one worker does not make it callable
on another. The [shared JIT registry](../c/wasm_state.c) records each
published table range and its module bytes. On a worker's first call to
an unlinked JIT entry, `aiwnLinkJitAt` instantiates the recorded module
at the same table index. Later calls use the local table entry.

Worker startup installs the AOT entries without reinitializing data that
the main thread already initialized in shared memory. Each worker enters
the guest with its own task/CPU context; it cannot safely borrow Adam's
active frame cursor.

## Yielding uses JSPI, not Asyncify

[`AiwnWasmParkAndWake`](../c/wasm_state.c) returns a scheduler promise
through a `WebAssembly.Suspending` import. The task's entry was invoked
through `WebAssembly.promising`, so resolving the promise resumes
the live Wasm stack. [The scheduler](../Src/Sched.HC) parks a task and
selects a runnable successor. The [JS glue](../wasm/runtime_glue.js)
tracks parked segments by task and worker; nested segments resume
innermost first. Normal host calls need not suspend.

The Wasm call stack and the guest's linear-memory frame allocation
are different things. Addressable locals live in linear memory, and
`__aiwn_frame_cell` returns the frame-top cell for the current
guest task. Emscripten's `__stack_pointer` is not a suitable backing
allocator for suspended generated frames. A leaf need not move the
frame top; a call or yield that can allocate against the same cell
temporarily reserves its caller's frame, then restores the top.

## Exceptions use native Wasm tags

AOT and JIT modules on a worker import the same `__aiwn_exn_tag`
instance. AIR uses Wasm `try_table`, `catch_ref` and `throw_ref` for
guest control transfer. For a function with a HolyC `SetJmp` site,
the emitter records an activation cookie and a catch continuation in
the jump pad. A `LongJmp` throws those two values; the matching
activation dispatches to the saved continuation. An intervening handler
which does not own it rethrows the original exception. The HolyC
exception value lives in guest task state, separately from this
routing payload.

Only functions with a try site get that function-wide handler and
continuation dispatcher. A separate cleanup region around nested calls
or yields in a framed function restores the linear-memory frame top on
normal return or Wasm exception unwind. Engine traps are not equivalent
to these guest exceptions. Native Wasm exceptions do not suspend or resume
tasks, and JSPI does not replace exceptional frame cleanup.

## V8-targeted codegen and Binaryen optimization

By inspection of V8's `src/wasm/` compilers (`baseline/liftoff-compiler.cc` and `turboshaft-graph-interface.cc`), WebAssembly code generation avoids pathological tier-up stalls and deoptimizing patterns:

- **Liftoff init speed**: `SpillLocalsInitially` spills all non-parameter locals on entry once `num_locals - num_params > 5` on x64, and `kMaxTrackedLoopLocals = 29` caps loop register pinning (`wasm-module.h`). Keeping local counts small and sorted lets hot loops stay in registers without penalizing Ignition/Liftoff startup.
- **No outer `br_table` loop flattening**: Liftoff lowers `br_table` (`GenerateBrTable`) as a binary search tree of branches, while Turboshaft's `AnalyzeLoopAssignment` creates loop-carried `PendingLoopPhi`s for every local assigned inside a loop and suppresses inner-loop LICM and memory64 bounds-check hoisting across a flattened dispatcher. Supporting `AIR_SWITCH` directly inside `structured_loops()` (`vendor/air/src/wasm.c`) keeps functions such as `GrHLine` and `GrVLine` as clean nested WASM `loop`s.
- **Memory64 bounds checks and `memarg.offset` folding**: On `memory64`, non-constant loads emit explicit bounds checks (`cmpq`/`jae` against `kMaxMemory64Size - end_offset`) and stores emit dynamic `MemSize` checks. `AIR_LOAD`/`AIR_STORE` fold constant field offsets directly into `memarg.offset` (yielding `[mem_start + index + disp32]` and shared bounds checks in Turboshaft) and elide single-use `AIR_ADD` values (guarded against `AIR_STORE(a=i, b=i)` self-stores). To prevent signed 64-bit wraparound vs unbounded WASM `index + offset` traps, folding is restricted to `AIR_FRAME_ADDR` bases (`<= INT32_MAX`) or small displacements `< 1024` (inside Emscripten's `[0, 1024)` NULL guard page).
- **Direct AOT calls, fused branches, and IR promotion**: Intra-bundle AOT `AIR_CALL`s emit direct `call (5 + (addr - guest_base))` instead of `table.get`/`ref.is_null`/`call_indirect` so Turboshaft can inline across HCRT calls. Single-use `AIR_ICMP`/`AIR_FCMP`/`AIR_ZERO` feeding `AIR_JNZ` fuse into raw `i32` comparisons (`wasm_match_cmp_branch`). In the frontend/middle-end (`c/cl_bridge/ir.inc`, `c/backend/block_lower.inc`), `TYPED_LOCALS`, `VALUE_ARGS`, and `air_global_ssa` promote non-escaping locals/args into WASM locals instead of linear-memory frame slots.
- **Safe intra-function `wasm-opt` pass pipeline**: `wasm/extract_bundle.py --optimize-hcrt`, wired into `wasm/build.sh` and `wasm/opt_bundle.sh` (matching `BUILD.bazel`), runs verified intra-function Binaryen passes (`--licm`, `--precompute-propagate`, `--coalesce-locals-learning`, `--reorder-locals`, etc.) on the HCRT bundle while preserving exact function indices, element table order, passive data segments, and `--profiling-funcs` names.

Measured impact on the Bazel WASM dev build:
- **WASM bundle**: `15.1 MB` -> `5.93 MB` (raw AIR) -> **`4.44 MB`** (`4,442,106` bytes, **-70.6% total**; Binaryen `-25.0%`), **`8,501`** functions.
- **`HCRT2.BIN` / `HCRT2.BIN.gz`**: `16.2 MB` -> **`5.52 MB`** uncompressed; `4.03 MB` -> **`789 KiB`** gzipped (**5.0x smaller**).
- **`$GrHLine` / `$GrVLine` codegen**: `80+` `i64` locals + outer `br_table` dispatcher -> **`0` extra `i64` locals** (16 params + 1 `exnref`), **`0.039s`** `BenchRaster(100)` (`GrRect`+`GrHLine`+`GrVLine`), **`0.025s`** `BenchHV(25)` (12,750 `GrHLine`/`GrVLine` calls, checksum `3150`).

## Diagnostics

- A timer-driven flag in shared memory allows selected compiled
  backedges to poll for break requests. When needed, the slow path
  yields to the browser and delivers the guest break on resumption.
- `CallerRep` and `Uf()` use the loader's symbol and module information
  for diagnostics. Browser profiling availability depends on the
  engine; normal workload tests do not require a profiler.
- Use [named headless cases](../scripts/test-wasm.sh) for focused checks,
  `workloads` for exact renderer/I/O fixtures, and `boot-stress` for
  fresh-instance startup. See [Builds and tests](BUILD_AND_TEST.md) for
  the browser and local CI commands.

[Wasm performance](WASM_PERFORMANCE.md), [JIT measurements](WASM_JIT_PERFORMANCE.md)
and [SIMD measurements](WASM_SIMD_PERFORMANCE.md) are historical records.
Their MIR results are not measurements of current AIR.
