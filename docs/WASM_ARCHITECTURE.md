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
