# WebAssembly Architecture: Native Wasm64 JIT + AOT Without Emulation

> *"If you want to know what happens inside a particle detector, you don't build a toy model of a toy detector—you put the real silicon in the beamline."*

Most "OS in the browser" demos are polite illusions: an x86 emulator running inside WebAssembly, chewing through virtualized page tables at a fraction of native speed. **Aiwnios refuses to emulate a single x86 instruction.** There is no Bochs, no QEMU, no bytecode interpreter, and no precompiled game hack.

Instead, the build compiles TempleOS's HolyC kernel (`HCRT2.BIN`) directly into a native **`wasm64`** module ahead of time, and the resident self-hosted HolyC compiler running inside your browser tab JIT-compiles every shell command, DolDoc script, and 60 FPS game (`Talons`, `Varoom`, `zRun`, `TOOM`) on demand into fresh native WebAssembly modules.

The original spark for runtime JIT inside WebAssembly came from [Andy Wingo's 2022 essay on JIT code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly). Aiwnios pushes that idea all the way to a multi-core, preemptible, self-hosting operating system running natively on **Chromium 137+**, **Firefox 153+**, and **Node.js 26**.

---

## 1. End-to-End Beamline

```text
  HolyC Source (Src/ or live prompt / games)
       │
       ▼
  ┌────────────────────────────────────────────────┐
  │ Resident HolyC Compiler (Src/CMain.HC)         │
  │  • AiwnBatchSimple coalesces <= 512 statements │
  │  • Emits typed CIR via c/direct_handoff.c      │
  └─────────────────────┬──────────────────────────┘
                        ▼
  ┌────────────────────────────────────────────────┐
  │ Middle-End Lowering (c/backend/block_lower.inc)│
  │  • TYPED_LOCALS + VALUE_ARGS                   │
  │  • air_global_ssa scalar promotion             │
  │  • Unconditional exception-frame guard         │
  └─────────────────────┬──────────────────────────┘
                        ▼
  ┌────────────────────────────────────────────────┐
  │ AIR Wasm64 Emitter (vendor/air/src/wasm.c)     │
  │  • Structured loops with native AIR_SWITCH     │
  │  • Direct AOT call / fused cmp+branch          │
  │  • Sound memarg.offset folding (< 1024)        │
  │  • Native exnref try_table / catch_ref         │
  └──────────┬────────────────────────┬────────────┘
             │ AOT (HCRT2.BIN)        │ Live JIT
             ▼                        ▼
  ┌─────────────────────┐    ┌─────────────────────────────────┐
  │ Binaryen wasm-opt   │    │ aiwnLateLink (wasm/runtime_glue)│
  │ Intra-function pass │    │  • Copies bytes from SharedMem  │
  │ 15.1 MB -> 4.44 MB  │    │  • Instantiates in local worker │
  │ .zst: 4.13MiB->610K │    │  • Publishes to JIT registry    │
  └──────────┬──────────┘    └────────────────┬────────────────┘
             └────────────────┬───────────────┘
                              ▼
         Worker-Local WebAssembly.Table (base 0x100000+)
         Direct AOT call  |  Indirect guest call_indirect
```

---

## 2. Build, Serve, and Test

The default Bazel pipeline pins **Emscripten 7.0.1** and builds three artifacts into `bazel-bin/wasm_site/`: the slim C/SDL Emscripten host (`aiwnios.wasm`), the AOT-compiled and Binaryen-tightened kernel (`HCRT2.BIN.zst`), and the compressed TempleOS drive (`assets.pack.zst`):

```sh
./scripts/build-wasm.sh            # --config=wasm-release (full LTO); pass --dev for fast links
./scripts/serve-wasm.sh            # COOP/COEP + Document-Policy: js-profiling on :8114
./scripts/test-wasm.sh             # 17-case headless Node.js regression suite (no browser)
./scripts/test-wasm.sh zrun talons # focused subset
```

Open `http://127.0.0.1:8114/wasm/run.html` in Chromium 137+ or Firefox 153+. Cross-origin isolation (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`) enables `SharedArrayBuffer` for multi-core workers, while `Document-Policy: js-profiling` feeds Chrome's JS Self-Profiling API (`ProfRep`).

The WASM payload is zstd-compressed (`HCRT2.BIN.zst`, `assets.pack.zst`). Browsers do not expose `DecompressionStream('zstd')` yet, but they do natively decode HTTP `Content-Encoding: zstd` (Chromium 123+, Firefox 126+), so `.zst` responses must carry that header; `wasm/serve.py` adds it for `.zst` files when the client advertises zstd. If the browser or a static host delivers the bytes undecoded, `wasm/run.html` fails loudly instead of booting from corrupt data. Disk import/export keeps gzip (`.pack.gz`) so existing disk images stay interchangeable with older builds; import also accepts raw APAK packs.

---

## 3. Why `wasm64` + `AiwnBatchSimple`?

### `memory64`: Keep the 64-Bit ABI Honest

HolyC assumes pointers and `I64` scalars are interchangeable 64-bit words, and `c/hc_ir_mirror.h` enforces identical struct field offsets between C and HolyC (`CIRNode`, `CTask`, `CHashTable`, `CDoc`). Forcing `wasm32`'s 32-bit pointers onto TempleOS would require rewriting decades of pointer-punned kernel code. Compiling with `--target=wasm64` (`-sMAXIMUM_MEMORY=8589934592`, `-sSTACK_SIZE=67108864`) keeps every pointer 64-bit wide and lets HolyC run directly over linear memory with zero pointer-truncation gymnastics.

### Defeating the Per-Module Instantiation Tax (`AiwnBatchSimple`)

On native x86-64, compiling and running a one-line HolyC statement takes ~25 µs. In a browser, instantiating a standalone `WebAssembly.Module` has a much heavier fixed cost (~100 µs+ of JS/Wasm validation and table plumbing). Interactive TempleOS `#include` files often execute hundreds of top-level assignments and expressions in a row—compiling one Wasm module per line would spend more time talking to V8's module loader than running code.

`Src/CMain.HC` solves this with **`AiwnBatchSimple`**:
- Consecutive plain load/store/arithmetic statements accumulate into a single CIR segment (capped at **512 statements**).
- Whenever a statement introduces a call, jump, return, inline asm, parse error, definition boundary, or EOF, the batch flushes cleanly (including the flushing call itself inside the batch so `Cd()` and friends execute in exact order and mid-batch `throw` aborts the remaining statements identically to unbatched execution).
- One compilation, one `WebAssembly.Module`, hundreds of statements executed at native Wasm speed.

---

## 4. Uniform Guest ABI, Shared Memory, and Worker-Local Tables

In WebAssembly, a function table slot is not an address in linear memory—it is an opaque index into a `WebAssembly.Table`. In Aiwnios Wasm64:
- Low indices belong to Emscripten host exports (`c/wasm_state.c`) and keep their native signatures.
- The AOT kernel bundle (`c/aiwn_wasm_bundle.c`) occupies table slots starting at **`0x100000`**.
- Live JIT modules claim fresh slots above the AOT bundle.

Every compiled HolyC guest function shares a **uniform 16-word signature** (`(i64 x 16) -> i64`). `F64` arguments travel across the boundary as IEEE-754 64-bit patterns inside `i64` registers/parameters, while arithmetic inside each function runs on native `f64` locals.

### The Shared-Memory / Private-Table Paradox

WebAssembly threads share a single `memory64` `SharedArrayBuffer`, so every `CTask`, `CHashTable`, and 640×480 framebuffer pixel is immediately visible across all cores. **`WebAssembly.Table`, however, is strictly private to each Web Worker.** Installing a newly JIT-compiled function into Core 0's table leaves slot `K` empty (`null`) on Core 1:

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

- Worker startup populates AOT kernel slots without re-running static data initializers that Core 0 already placed in shared memory.
- On Chromium/Brave 158+, raw `SharedArrayBuffer` views cannot be passed directly to `new WebAssembly.Module()`, so workers slice/copy module bytes out of shared memory before instantiation.
- When Core 1 calls a JIT slot `K` for the first time, `aiwnLinkJitAt` (`AiwnWasmLinkWorkerJit` in `c/wasm_state.c`) fetches the recorded bytes from the shared JIT registry, instantiates the module locally, and populates Core 1's `table[K]`. Every subsequent call executes at direct `call_indirect` speed.
- `AiwnWasmPause()` (`c/aiwn_asm.h`, `c/wasm_state.c`) drains Emscripten's main-thread proxy queue while spinning, preventing AB-BA deadlocks when worker threads block on main-thread syscalls.

---

## 5. Cooperative Multitasking via JSPI (Zero Asyncify)

Most WebAssembly ports simulate coroutines using Binaryen's **Asyncify**, which rewrites every function in the binary into a state machine, inflates code size by 2×–3×, and taxes every single call frame even when no task yields.

Aiwnios rejects Asyncify completely and runs directly on **WebAssembly JavaScript Promise Integration (JSPI)**:
- Every guest task entry executes through `WebAssembly.promising`.
- `AiwnWasmParkAndWake` (`c/wasm_state.c`) is imported via `WebAssembly.Suspending` and returns a Promise whenever a HolyC task calls `Yield()`, `Sleep()`, or waits on I/O.
- Resolving that Promise resumes the exact live Wasm call stack with **zero instrumentation overhead** in normal execution; non-yielding host calls stay purely synchronous.
- `wasm/runtime_glue.js` tracks parked stack segments per worker (`aiwn_task_owners` spinlock) and resumes nested segments innermost first.

Crucially, Emscripten's C `__stack_pointer` cannot safely survive suspended, multi-task interleavings. Aiwnios therefore decouples Wasm's call stack from addressable HolyC stack frames: addressable locals live in per-task linear memory tracked by `__aiwn_frame_cell`. Pure leaf functions touch nothing; framed callers reserve space on entry and restore `__aiwn_frame_cell` on both normal return and exception unwind.

---

## 6. Native `exnref` Exceptions (`try_table` / `catch_ref` / `throw_ref`)

TempleOS leans heavily on `try`/`catch`, `throw`, and `SetJmp`/`LongJmp`. Rather than checking synthetic error flags after every call, AOT and JIT modules on a worker share a single native WebAssembly exception tag (`__aiwn_exn_tag`):

- `vendor/air/src/wasm.c` emits native Wasm `try_table`, `catch_ref`, and `throw_ref` instructions.
- `SetJmp` sites allocate a lightweight activation cookie and continuation pad; `LongJmp` throws `(cookie, continuation)` onto `__aiwn_exn_tag`. Intervening handlers that do not own the cookie rethrow the original `exnref` untouched.
- Functions with no `try`/`SetJmp` pay **zero handler overhead**. And in `c/backend/block_lower.inc`, functions with exception-handling paths unconditionally reserve Wasm exception frames (`__aiwn_frame_cell` save/restore) even when no explicit `AIR_FRAME_ADDR` exists, ensuring `SetJmp`/`LongJmp` unwinding never corrupts the per-task frame cursor.

---

## 7. V8 Liftoff and Turboshaft-Guided Code Generation

Good Wasm codegen does not stop at passing the WebAssembly validator—you have to respect what V8's baseline compiler (**Liftoff**) and optimizing compiler (**Turboshaft**) actually emit to x86-64/ARM64 silicon. Every major optimization in `vendor/air/src/wasm.c` was derived directly from V8's compiler internals:

1. **Liftoff local discipline:** V8's `SpillLocalsInitially` spills every non-parameter local on function entry once `num_locals - num_params > 5` on x64, and `kMaxTrackedLoopLocals = 29` caps loop register pinning (`wasm-module.h`). Keeping Wasm local counts tight and typed lets hot loops stay in physical registers from the very first Liftoff execution.
2. **Native `AIR_SWITCH` inside `structured_loops()` (no `br_table` dispatcher):** Naive Wasm backends flatten complex CFGs into a single outer `loop` + `br_table` state machine. That forces Liftoff to emit binary-search branch trees (`GenerateBrTable`) and forces Turboshaft's `AnalyzeLoopAssignment` to materialize loop-carried `PendingLoopPhi`s for every assigned local—killing inner-loop LICM and `memory64` bounds-check hoisting. Supporting `AIR_SWITCH` natively inside `structured_loops()` preserves clean nested Wasm `loop`s in hot rasterizers like `$GrHLine` and `$GrVLine`.
3. **Sound `memarg.offset` folding on `memory64`:** On `memory64`, non-constant memory ops emit explicit bounds checks against `kMaxMemory64Size - end_offset`. Folding struct displacements into `memarg.offset` yields a single `[mem_start + index + disp32]` instruction and lets Turboshaft hoist/coalesce bounds checks across adjacent struct fields, while eliding single-use `AIR_ADD` temporaries (carefully guarded against `AIR_STORE(a=i, b=i)` self-stores).
   - *The `2^64` wrap subtlety:* WebAssembly computes `effective_addr = index + offset` using **unbounded unsigned arithmetic**, whereas 64-bit pointer arithmetic wraps modulo `2^64`. Folding `base + imm` into `memarg.offset` is therefore restricted strictly to `AIR_FRAME_ADDR` bases (`<= INT32_MAX`) or unsigned offsets **`imm < 1024`**, which lie inside Emscripten's `[0, 1024)` NULL guard page so wrapping addresses trap identically in both semantics.
4. **Direct AOT `call` & fused compare-and-branch:** Intra-bundle AOT `AIR_CALL` sites emit direct `call (5 + (addr - guest_base))` instead of `table.get`/`ref.is_null`/`call_indirect`, enabling Turboshaft cross-function inlining across `HCRT2.BIN`. Single-use `AIR_ICMP`, `AIR_FCMP`, and `AIR_ZERO` feeding `AIR_JNZ` fuse into raw `i32` conditions (`wasm_match_cmp_branch`), while `TYPED_LOCALS`, `VALUE_ARGS`, and `air_global_ssa` (`c/backend/ir.inc`, `c/backend/block_lower.inc`) lift scalars out of linear memory into Wasm locals.

---

## 8. Safe Intra-Function Binaryen `wasm-opt` Pipeline

Running whole-module `wasm-opt` blindly over an AOT kernel with custom table slots and `--profiling-funcs` debug names risks renumbering functions or breaking `table` indices. Instead, `wasm/extract_bundle.py --optimize-hcrt` (wired into `BUILD.bazel` and `wasm/build.sh`) runs a curated intra-function `wasm-opt` pass pipeline (`--licm`, `--precompute-propagate`, `--coalesce-locals-learning`, `--reorder-locals`, and sibling local passes) over the `HCRT2.BIN` bundle while preserving exact function indices, element table layout, passive data segments, and symbol names.

Measured impact on the Bazel WASM dev build (`8,501` functions):

| Metric | Before | After Raw AIR | After Safe Binaryen | Total Reduction |
|---|---|---|---|---|
| Wasm bundle size | `15.1 MB` | `5.93 MB` | `4.44 MB` (`4,442,106` B) | **-70.6%** (`-25.0%` Binaryen) |
| `HCRT2.BIN` uncompressed | `16.2 MB` | - | `5.52 MB` | **-65.9%** |
| `HCRT2.BIN.zst` compressed | `4.13 MiB` | - | `610 KiB` | **6.9× smaller** (-21.1% vs gzip -6) |
| `$GrHLine` / `$GrVLine` locals | `80+` `i64` + `br_table` | - | `0` extra `i64` (16 params + 1 `exnref`) | `0.039s` `BenchRaster(100)`, `0.025s` `BenchHV(25)` |

---

## 9. Real-Code Model Checking of `wasm.c`

When a compiler bug hides inside a Wasm structured control-flow pass or a `memory64` offset fold, unit tests rarely stumble onto the 1-in-a-million topology that triggers it. So Aiwnios puts the real `vendor/air/src/wasm.c` directly under an exhaustive state-space beam (`tests/mc/mc_air_real.c` and `tests/mc/mc_air_exhaustive.c` via `./scripts/verify-models.sh`, compiled with `-Wall -Wextra -Werror -fsanitize=address,undefined`):

- **`2.62 million` CFGs (`N = 1..5` blocks):** Exhaustively enumerates control-flow topologies—including all ordered `AIR_SWITCH` `(t1 != t2)` pairs covering forward (`case < default`) and backward (`default < case`) targets and empty forwarding blocks exercising `air_switch_case_body()`—verifying zero crossing loop intervals, zero side entries, exact `branch_depth()` nesting, and constructive Wasm `block`/`loop` label-stack equivalence.
- **`33.66 million` `(base, imm)` `memory64` pairs:** Exercises the real `wasm_match_mem_offset()` across boundary 64-bit addresses (`[0..2048]`, `[2^32-2048..2^32+2048]`, `[UINT64_MAX-2048..UINT64_MAX]`) in both `base + imm` and `imm + base` operand orders, confirming zero wrap-around bugs for all folded pairs and confirming the exact counterexample at `imm = 1025, base = UINT64_MAX`.
- **JSPI worker ownership (`tests/specs/AiwnSchedWasm.tla` + `tests/mc/mc_c_real_wasm_owner.c`):** Model-checked with TLC2, ASan+UBSan, and TSan to guarantee single-worker task ownership and deadlock-free `WAKE_KILL` / `coreWake` handoffs.

---

## 10. Diagnostics and Historical Benchmarks

- A 50 ms clock thread updates a shared atomic poll flag so loop backedges yield cleanly on user break (`Ctrl+Alt+C` / `Ctrl+Alt+X`) without stalling the browser event loop.
- `CallerRep`, `Uf()`, and `ProfRep` use `HCRT2.DBG.Z` and `--profiling-funcs` metadata (plus Chrome's `Document-Policy: js-profiling` when served via `./scripts/serve-wasm.sh`).
- See [docs/BUILD_AND_TEST.md](BUILD_AND_TEST.md) for browser profiling and CI commands. [Wasm performance](WASM_PERFORMANCE.md), [JIT measurements](WASM_JIT_PERFORMANCE.md), and [SIMD measurements](WASM_SIMD_PERFORMANCE.md) are preserved as historical records (their retired MIR numbers are not measurements of current AIR).
