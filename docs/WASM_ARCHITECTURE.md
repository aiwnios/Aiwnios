# So how does this thing even run on WASM?

Aiwnios on the web is not a RISC-V emulator, not any kind of virtual machine really, and not a bytecode interpreter (well, it had one, but it was slow. really slow). It compiles HolyC directly to native 64-bit WebAssembly instructions: ahead of time for the kernel, HCRT2.BIN, and just in time inside the browser, for every REPL statement, `#exe` block, and TempleOS game (`Talons`, `Varoom`, `blazeitfgt`, `TOOM`, and friends).

Pretty much everyone seems to display doubt that actual, non-emulated JIT compilation inside WebAssembly's Harvard architecture is possible. So did I, until I came across this blogpost from Andy Wingo: [Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly). Taking that small PoC to a full multicore, preemptible (depending on how you look at it, I guess), exception handling, self-hosted TempleOS runtime in a browser tab meant pushing almost every single modern WebAssembly proposal in existence (at the time of writing, the stack switching proposal is barely implemented even in the newest browsers. Read further to see how it was done) to its absolute limit at the same time.

Requires Chromium 137+ or Firefox 153+ (or Node.js v24+ for the headless test suite), served with these headers (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`) so `SharedArrayBuffer` is unlocked (I don't know why it needs a header).

---

## 1. What's used (all of them)

WebAssembly 1.0 was designed for single-threaded, 32-bit, non-suspending, non-JIT AOT modules. TempleOS is a 64-bit, multicore, cooperatively multitasked OS with context swapping (of course), HolyC has `try`/`catch`/`throw`, raw 64-bit pointer arithmetic, and a JIT that compiles new code every time you do pretty much anything. Somehow bridging those two requires pulling in virtually the entire modern WASM spec (and this makes it impossible to run on Chrome released before 05/27/25 (v137), and for Firefox, 07/21/26 (v153)).

| Extension | Why |
|---|---|
| `memory64` | 64-bit linear memory addresses (`i64` pointers everywhere). HolyC's flat 64-bit address space maps 1:1 onto linear memory without pointer truncation or 4 GiB ceilings (e8 CALL rel32 anyone?). |
| `table64` | 64-bit `funcref` table indices. Function pointers in HolyC structs, vtables, and hash tables are native `i64` values pointing straight into `__indirect_function_table`. |
| `JSPI` (`WebAssembly.Suspending` / `WebAssembly.promising`) | Real per-task WebAssembly call stacks. Lets HolyC `Yield()` and `SwapContext` suspend an entire C+HolyC stack in place and resume another task, with zero Asyncify (qua Emscripten) code bloat (try debugging this btw). |
| `exnref` (`try_table` / `catch_ref` / `throw` / `throw_ref`) | Native zero-overhead exception unwinding across AOT and JIT modules for HolyC `try`/`catch`/`throw` and `setjmp`/`longjmp`, sharing one `WebAssembly.Tag`. |
| `threads` + `atomics` (`SharedArrayBuffer`) | 'Real' pthreads on Web Workers (`worker_threads` in Node) for TempleOS `MP` cores, sharing linear memory with `Atomics.wait`/`notify` (futexesque (actually they're lowered to actual futexes on Linux)) and lock-free `i64.atomic.rmw.*` ops. Oh, did you know V8 randomly decided SAB's need .slice() in a release? Yeah. |
| `multi-memory` | A dedicated 1-page private 32-bit scratch memory (`__aiwn_scratch`) isolated from the 64-bit program heap so wild HolyC pointer writes cannot corrupt JIT linking metadata. |
| `tail-call` (`return_call_indirect`) | Proper tail calls and dispatch without blowing the Wasm call stack. |
| `simd128` | Vectorized `MemCpy`/`MemSet`/`MemCmp` intrinsics and fast indexed-palette 640x480 framebuffer conversion. |
| `bulk-memory`, `sign-ext`, `nontrapping-fptoint` | Fast `memory.copy`/`memory.fill`, sign-extension instructions, and saturating float-to-int conversions matching native behavior. |

---

## 2. Two-Stage Build and Slim Runtime Packaging

The WASM build (`./scripts/build-wasm.sh` -> `wasm/build.sh`) deliberately avoids embedding a giant filesystem or precompiled games into the main Wasm binary. Both MIR (`vendor/mir/mir-gen-wasm.c`) and Cranelift (`cranelift_backend/src/wasm_export.rs`) target the exact same runtime contract:

```
  Stage 1 (Native Host Compiler, -DAIWN_WASM_HCRT=ON)
  ┌─────────────────────────────────────────────────────────────────────┐
  │   Src/*.HC  ──►  Stage-0 C Parser + Flat IR  ──►  MIR / Cranelift   │
  │                                                      │              │
  │                   One consolidated wasm64 module ◄───┘              │
  │                   (~8,482 kernel fns, base 0x100000)                │
  │                                  │                                  │
  │                                  ▼                                  │
  │                      HCRT2.BIN.gz (~3.8 MB)                         │
  └─────────────────────────────────────────────────────────────────────┘

  Stage 2 (Emscripten 7.0.1 (nightly), memory64 + pthreads + JSPI + exnref + SIMD)
  ┌─────────────────────────────────────────────────────────────────────┐
  │  c/*.c + vendor/mir (or cranelift_backend)  ──►  aiwnios.wasm       │
  │                                                  (~1.7 MB slim!)    │
  └─────────────────────────────────────────────────────────────────────┘

  Stage 3 (Runtime Asset Packer, wasm/pack_assets.py)
  ┌─────────────────────────────────────────────────────────────────────┐
  │  Demo/ + Doc/ + Community/ + Src/  ──►  assets.pack.gz (~21 MB)     │
  │  (APAK binary archive; games compile on demand via in-browser JIT)  │
  └─────────────────────────────────────────────────────────────────────┘
```

At boot, `aiwnios.wasm`, `HCRT2.BIN.gz`, and `assets.pack.gz` are fetched and decompressed in parallel (`DecompressionStream('gzip')` in browsers, `zlib.gunzipSync` in Node) and mounted into `Module.FS` during `preRun`, while `/persist` mounts `IDBFS` for persistent user files.

Because Chromium refuses to synchronously compile or instantiate any WebAssembly module larger than 8 MB on the main thread (every single decision in Chromium can be summed up as "let's pretend things are running smoothly"), `HCRT2.BIN` is instantiated asynchronously via `await WebAssembly.instantiate(bytes, imports)` inside `Module.aiwnLinkBundleAsync()` (`wasm/runtime_glue.js`). That C-to-JS call (`EM_ASYNC_JS`) runs inside the JSPI-exported `EMMainLoop`, so the browser compiles all ~8,482 kernel functions off the main thread while the boot task's Wasm stack stays cleanly suspended.

---

## 3. Runtime JIT Inside a Harvard Architecture

WebAssembly forbids executing data from linear memory. You cannot `mmap` an executable page (let alone RWX), emit machine bytes, and jump to them. You can dereference any function pointer on the WASM builds with `D(&Uf);` and they're going to print garbage, because the function pointers are indices, not data pointers. So, Aiwnios turns the browser's own WebAssembly compiler (V8 Liftoff/TurboFan or SpiderMonkey Baseline/Ion) into its backend:

```
  HolyC Source (Talons.HC / REPL / #exe)
       │
       ▼
  Self-hosted HolyC Compiler (Src/AIWNIOS_CodeGen.HC)
       │  __HC_DirectHandoff(&meta)  (single FFI crossing, zero-copy IR)
       ▼
  MIR (mir-gen-wasm.c) or Cranelift (wasm_export.rs)
       │  Emits a complete, valid .wasm binary module into linear memory
       ▼
  Module.aiwnLateLink(ptr, len, wantIndex)  [wasm/runtime_glue.js]
       │  1. Copies bytes out of SharedArrayBuffer via HEAPU8.slice()
       │  2. Grows shared table64 (__indirect_function_table) if needed
       │  3. new WebAssembly.Module(bytes)  -> browser JIT compiles to native!
       │  4. new WebAssembly.Instance(mod, imports)
       │       Active element segment installs the new function at `tableIndex`
       │       Start function writes actual index into private __aiwn_scratch
       │  5. Publishes [base][len][nfuncs][bytes] to shared `aiwn_jit_reg`
       ▼
  Returns table64 index (i64 >= 0x100000) as a plain HolyC function pointer!
```

Every generated HolyC function (both in the AOT bundle and in aux JIT modules) uses a uniform `16 x i64 -> i64` WebAssembly signature. That single trick solves three annoyances at once with the drawback of being exceptionally ugly:

1. Any `call_indirect` through a HolyC function pointer succeeds with one shared Wasm type index, regardless of whether the caller passed 2 arguments or 10 (matching HolyC's relaxed varargs and default-argument semantics).
2. Unresolved extern slots stay `null` in `table64` (trapping loudly if accidentally invoked directly, or treated as `DoNothing` in the FFI fallback path).
3. The AOT bundle's active element segment places all ~8,482 kernel functions contiguously starting at `AIWN_WASM_BUNDLE_BASE = 0x100000` (1,048,576), so kernel function pointers are compile-time constants that never collide with Emscripten's own low table indices.

### Late linking `WebAssembly.Table` with JS Workers

In WebAssembly with threads, `WebAssembly.Memory` (backed by a `SharedArrayBuffer`) is shared across all pthread workers, but `WebAssembly.Table` is NOT. Each Web Worker owns its own JS realm and its own `wasmTable` instance. When Core 0 (the main thread) JIT-compiles a new HolyC game function at table index `0x102345`, Core 1's `wasmTable` still has `null` at slot `0x102345`. Worse, Core 1 cannot even instantiate `HCRT2.BIN` verbatim without care, because `HCRT2.BIN`'s active data segment would clobber the already-patched symbol slots in shared linear memory!

Here's how it was solved:

```
  Main Thread (Core 0)                         Worker Thread (Core 1..N)
  ┌───────────────────────────┐                ┌───────────────────────────┐
  │ aiwnLateLink()            │                │ Indirect call to 0x102345 │
  │  ├─► Instantiates module  │                │  ├─► linked_jit bitmap    │
  │  │   into Core 0 wasmTable│                │  │   miss?                │
  │  └─► Appends record to    │                │  ▼                        │
  │      shared aiwn_jit_reg  │  Shared Memory │ aiwnLinkJitAt(0x102345)   │
  │      [base][len][n][wasm] │ ═════════════► │  ├─► Scans aiwn_jit_reg   │
  └───────────────────────────┘  (64 MiB SAB)  │  ├─► rec.bytes.slice()    │
                                               │  │   (non-SAB copy!)      │
                                               │  ├─► Grows worker table64 │
                                               │  └─► new Instance() puts  │
                                               │      fn at 0x102345!      │
                                               └───────────────────────────┘
```

- **Shared linear-memory JIT registry (`aiwn_jit_reg`)**: Because a JS-side `Map` or `SharedArrayBuffer` created per realm would be empty in workers, `aiwn_jit_reg` lives inside the shared 64-bit Wasm linear memory (64 MiB append-only arena in `c/wasm_state.c`). Core 0 writes `[base][len][nfuncs][bytes]` and atomically advances the head offset (`Atomics.store`). Any worker hitting a JIT index above `aiwnBundleEnd` that is not yet in its per-thread `linked_jit[256]` (16,384-slot) bitmap calls `aiwnLinkJitAt(idx)`, copies the bytes out of the SAB with `.slice()` (mandatory on Chromium 158+, which throws `TypeError` if you hand a SAB-backed `Uint8Array` directly to `new WebAssembly.Module`), instantiates the module into its own `wasmTable` at the exact same `base`, and caches the bit so subsequent calls go straight through `call_indirect` with zero JS involvement.
- **Passive data rewriting for worker AOT instantiation (`aiwnPassiveData`)**: When a pthread worker instantiates the AOT bundle `HCRT2.BIN`, `aiwnPassiveData()` rewrites section 11 (the Data section) in-flight from active segments into passive segments. The bytes remain valid in the module, the active element segment still populates the worker's `wasmTable` at `0x100000`, and the main thread's already-resolved global symbol slots in linear memory are never zeroed.

WebAssembly, intended to be immutable (and mostly is within itself), is forced to be tightly coupled with JavaScript, and this allows for some serious fun.

---

## 4. Statement Batching and Module Coalescing

There is a nasty surprise waiting for anyone who builds a HolyC JIT emitting `WebAssembly.Module`: in TempleOS, top-level code is not parsed into a single `main()` function. Every single top-level statement in a `#include`d file or REPL buffer goes through `LexStmt2Bin()` (`Src/CMain.HC`), which compiles that one statement into its own tiny anonymous function, executes it immediately, and moves on to the next statement.

On native x86_64/AArch64/RISC-V, compiling and calling a 3-instruction assignment statement takes μsecs, if not less, and a few bytes of code-slab memory. On WebAssembly, naively instantiating one `WebAssembly.Module` + `WebAssembly.Instance` + `table64` slot + `aiwn_jit_reg` entry per top-level statement snowballs quickly, and I mean it. For example, `Community/blazeitfgt/Obj/LL.HC`, which is a 3D mesh generated from a script (if I remember correctly. I didn't make that game, [CrunkLord420](https://gitgud.io/CrunkLord420/blazeitfgt) did), contain 5,622 consecutive top-level assignment statements! Emitting 5,622 separate Wasm modules takes over 20 minutes and gigabytes of browser RSS (Resident Set Size, not the feed), and every one of those throwaway modules stays pinned in `table64` and `aiwn_jit_reg` forever.

Aiwnios avoids this with two workarounds:

1. **AOT kernel bundling**: At bootstrap time (`CL_AotBundleBegin` / `MIR_wasm_bundle_begin` / `EmitMode::Bundle`), all ~8,482 kernel functions are coalesced into one single `.wasm` module (`HCRT2.BIN`) instead of 8,482 separate instantiations (the first iteration before this made HCRT2.BIN nearly entirely filled with module headers and not actual code).
2. **Runtime statement batching (`AiwnBatchSimple` in `Src/CMain.HC`)**: During JIT execution (if you're going to read the source (I know you won't): it's checked with `!CCF_AOT_COMPILE && !aot_depth`), `LexStmt2Bin()` does not tear down the IR and emits a Wasm module after every simple statement. Instead, it keeps appending consecutive plain statements into one shared IR segment and returns `INVALID_PTR` ("nothing to run yet") until a flush boundary is hit:

```
  5,622 top-level assignments (e.g. Community/blazeitfgt/Obj/LL.HC)
  ┌─────────────────────────────────────────────────────────────────────┐
  │  stmt 1:  x[0] = 12;   ──► AiwnBatchSimple() == TRUE  (cnt = 1)     │
  │  stmt 2:  x[1] = 34;   ──► AiwnBatchSimple() == TRUE  (cnt = 2)     │
  │  ...                                                                │
  │  stmt 512: x[511] = 9; ──► cnt == 512  ──► FLUSH!                   │
  │                                            1 IR -> 1 MIR/CLIF fn    │
  │                                            -> 1 WebAssembly.Module  │
  │                                            -> execute all 512 once! │
  └─────────────────────────────────────────────────────────────────────┘
  Result: 5,622 statements -> ~11 Wasm modules instead of 5,622!
```

`AiwnBatchSimple(cc)` walks every IR node appended since `aiwn_batch_marker` and returns `TRUE` only when every node is a plain load, store, arithmetic, bitwise, comparison, cast, increment/decrement, or assignment opcode (no calls, no jumps, no returns, and no inline asm (well, the WASM target doesn't really implement this)). The accumulated batch flushes into one Wasm module and executes immediately on any of five boundaries:

- **512-statement cap**: Bounds per-module compile size and memory while slashing module count by ~500x.
- **Any non-simple statement**: A statement with a call, branch, return, or inline asm flushes together with the pending batch so [effectful](https://en.wikipedia.org/wiki/Side_effect_%28computer_science%29) calls like `Cd()` or `FileWrite()` still execute in strict source order before later statements are parsed (oh btw, V8 reorders instructions sometimes because it likes to pretend it's LLVM or something. Beware of this when writing parallel/concurrent code).
- **Definition statements (`prs_ret != 0`)**: Before a function, class, or global definition takes effect, any pending batch is force-flushed so earlier initializers have already run.
- **EOF or parse error**: EOF flushes the trailing batch; a parse error (in Aiwnios, `cc->error_cnt != err0`) resets and discards it.
- **Nested `#exe` compiles**: `LexStmt2Bin()` saves and restores the tuple `(aiwn_batch_cnt, aiwn_batch_marker, aiwn_batch_head)` across `PrsStmt()` so a nested `CCmpCtrl` compile never clobbers the outer batch. And if a runtime `throw` fires mid-batch, `exnref` unwinds out of the batched module and aborts the rest of the batch, preserving exact statement-by-statement semantics! Awesome. Now try implementing this.

---

## 5. JSPI Cooperative Task Stacks and Per-Task Frame Isolation

On native x86_64/AArch64/RISC-V, TempleOS switches tasks by saving callee-saved registers and swapping the stack pointer (`RSP`/`SP`). WebAssembly has no accessible hardware stack pointer: its call stack is opaque and managed by the engine.

JSPI (`WebAssembly.Suspending` and `WebAssembly.promising`) gives us real, independent WebAssembly stacks per `CTask`:

```
  HolyC Task A (running)                     HolyC Task B (parked)
  ┌─────────────────────────┐                ┌─────────────────────────┐
  │ Wasm Stack A (JSPI)     │                │ Wasm Stack B (JSPI)     │
  │  └─► Yield()            │                │  └─► Yield()            │
  │       └─► __aiwn_yield  │                │       └─► suspended!    │
  └───────────┬─────────────┘                └───────────▲─────────────┘
              │ (Suspending import)                      │
              ▼                                          │ rec.resolve(0n)
  ┌──────────────────────────────────────────────────────┴─────────────┐
  │  Module.aiwnWasmYield(self, next)  [wasm/runtime_glue.js]          │
  │   1. Creates Promise -> pushes {resolve, me, owner, core, seq}     │
  │      onto LIFO Module.aiwnParked.get(me)                           │
  │   2. If next == self: throttle via setTimeout (1ms main / 25ms MP) │
  │   3. If next belongs to another core: Atomics.add(coreWake[c], 1n) │
  │   4. Otherwise: aiwnWake(next) pops LIFO record, queues microtask  │
  │      to restore aiwnSegOwner, resolves parked Promise (or calls    │
  │      aiwnStartTask(next) via WebAssembly.promising on first run)   │
  └────────────────────────────────────────────────────────────────────┘
```

Three subtle invariants had to be solved to make JSPI rock-solid across nested calls, task deaths, and multicore:

1. **Never back generated frames with Emscripten's `__stack_pointer`**: All JSPI task stacks on a thread share Emscripten's single mutable global `__stack_pointer`. If Task A allocates a local struct or an armed `setjmp` buffer on `__stack_pointer` and yields to Task B, Task B immediately overwrites Task A's live frame! Both `mir-gen-wasm.c` and `wasm_export.rs` therefore never use `__stack_pointer` for generated frames: instead they call `__aiwn_frame_cell` (`AiwnWasmFrameCell()`), which returns a per-`CTask` frame-top pointer inside that task's own HolyC heap/stack allocation.
2. **LIFO parked stacks + `aiwnSegOwner` dual identity**: A single HolyC task can have multiple JSPI segments suspended at once (its top-level entry segment plus a nested FFI/JIT segment entered on its behalf). `Module.aiwnParked` stores a LIFO array per task so the innermost segment always resumes first, and tracks both the HolyC `self` pointer and the JS `aiwnSegOwner` snapshot so `Yield()` mutating `Fs` (for example after killing a task) never loses a continuation.
3. **`TaskEnd` runs on the dying task's own stack**: A dying task finishes its cleanup on its own JSPI stack before yielding away so the stack unwinds cleanly without stranding parked Promises. And because calling `WebAssembly.promising` on every ordinary C import would allocate a new JSPI stack segment per host call (millions during boot, exhausting V8 stack memory), only the dedicated `__aiwn_yield`, `__aiwn_ffi_suspend`, and `__aiwn_jit_call` imports are suspending; ordinary C imports run synchronously.

If WASM's stack switching proposal (which gives us call/cc in WASM) had landed in stable browser versions, I wouldn't have gone through this mess. But it's better than the other options.

---

## 6. Exception Handling with `exnref` (`try_table`, `catch_ref`, `throw`)

HolyC uses `try { ... } catch { ... }` and `throw('Except')` everywhere (parser errors, `BadFree`, `DivZero`, `Ctrl+Alt+C` breaks, and `setjmp`/`longjmp`). Emscripten's legacy JS-invoke exception handling wraps every call in a JS try/catch trampoline, which would make the entire rationale for WASM-native JIT, performance, meaningless, and break throws across dynamically linked modules.

Instead, Aiwnios uses the modern WebAssembly Exception Handling proposal (`exnref` + `try_table`):

```
  One shared WebAssembly.Tag({ parameters: ['i64', 'i64'] })
  imported as env.__aiwn_exn_tag by HCRT2.BIN AND every aux JIT module

  Function with try / setjmp:
  ┌──────────────────────────────────────────────────────────┐
  │  block $caught (result i64 i64 exnref)                   │
  │    try_table (catch_ref $__aiwn_exn_tag $caught)         │
  │      ... body calls AOT or JIT functions ...             │
  │      ... deep callee executes: throw $__aiwn_exn_tag ... │
  │    end                                                   │
  │    br $normal                                            │
  │  end                                                     │
  │  ;; Unpacked (target_frame_id, holyC_except_code, exn):  │
  │  ;; Is target_frame_id == my frame?                      │
  │  ;;   YES -> jump to catch handler / setjmp resume pc    │
  │  ;;   NO  -> throw_ref $exn  (keep unwinding)            │
  └──────────────────────────────────────────────────────────┘
```

Because WebAssembly tags are compared by object identity, `Module.aiwnExnTag` is created once per thread and imported into `HCRT2.BIN` and every single aux JIT module. A `throw` inside a JIT'ed game function unwinds directly through V8/SpiderMonkey's native exception tables into a `try_table` inside `HCRT2.BIN` (or vice versa) with zero JavaScript frames in the way. If the caught `(frame_id, code)` payload belongs to an outer `try` block, the handler re-throws the original `exnref` via `throw_ref` without losing the exception state.

---

## 7. Hot-Loop Break Polling Without Tanking Branch Prediction

In a browser tab, an infinite loop in user HolyC code (`while (1);`) locks up the main thread permanently: DOM `keydown` events cannot fire, `Ctrl+Alt+C` can never be delivered, and the tab dies.

A classic naive fix is inserting a countdown counter into every loop backedge (decrementing a local or memory word and checking every `2^25` iterations so the branch is almost never taken). Even better, Aiwnios evolved that into a zero-counter, timer-driven shared-memory epoch poll in `c/backend/wasm.inc` (`wasm_watch_jit_loops`):

```
  Background Clock Pthread (aiwn_clock_thread)      Browser DOM keydown listener
  ┌──────────────────────────────────────────┐      ┌────────────────────────────┐
  │ Checks (now_us - aiwn_wasm_last_yield_us)│      │ Intercepts Ctrl+Alt+C / X  │
  │ If main thread ran >= 50 ms without      │      │ Atomics.or(ctrlAlt, bit)   │
  │ yielding:                                │      │ Atomics.store(poll_flag, 1)│
  │   aiwn_wasm_poll_flag = 1                │      └─────────────┬──────────────┘
  └────────────────────┬─────────────────────┘                    │
                       └──────────────────┬───────────────────────┘
                                          ▼
  Every backward branch (MIR_JMPI / loop backedge) in JITted HolyC:
  ┌──────────────────────────────────────────────────────────────────────┐
  │  tmp = *(uint8_t *)aiwn_wasm_poll_flag   ;; 1 byte load (L1 cached!) │
  │  if (tmp == 0) goto $done                ;; 99.9999% predicted taken │
  │  if (AiwnWasmBreakCheck())               ;; yields 1 DOM turn (JSPI) │
  │      Yield();                            ;; delivers Ctrl+Alt+C/X    │
  │  $done:                                                              │
  └──────────────────────────────────────────────────────────────────────┘
```

Why this is so fast:
- Zero loop-counter register pressure and zero arithmetic on the hot path.
- `aiwn_wasm_poll_flag` stays `0` in L1 cache whenever code yields normally (`Sleep`, `Yield`, or frame boundaries call `AiwnWasmTouchYield()`), so the hardware branch predictor predicts `tmp == 0` with ~100% accuracy.
- The instant a tight compute loop runs for 50 ms without yielding, or the user hits `Ctrl+Alt+C`/`Ctrl+Alt+X`, the byte flips to `1`, `AiwnWasmBreakCheck` yields one `setTimeout(resolve, 0)` turn via JSPI so the browser pumps DOM input, restores `Fs`, and either continues computing or throws the break exception.

---

## 8. Host Signature Recovery and Fast FFI (`aiwnWasmReader` + `aiwn_cimport_fast`)

HolyC's JIT ABI passes everything as `i64` bit patterns (`16 x i64 -> i64`), including `F64` values bitcast to `i64`. Emscripten's compiled C runtime functions, however, have real typed WebAssembly signatures (`i32`, `i64`, `f32`, `f64`), and the JS/Wasm boundary strictly requires `Number` for `i32`/`f32`/`f64` and `BigInt` for `i64`.

Rather than hand-maintaining a brittle table of hundreds of C function signatures:

1. **Binary self-inspection at startup (`aiwnWasmReader` in `wasm/runtime_glue.js`)**: Before instantiating `aiwnios.wasm`, `Module.instantiateWasm` parses `aiwnios.wasm`'s own Type (1), Import (2), Function (3), and Element (9) sections, recovering the exact `(params, results)` signature for every single C function in Emscripten's function table automatically.
2. **Pure-Wasm fast path (`c/wasm_state.c`)**: Calls to any generated HolyC pointer (`>= 0x100000`) never touch JS at all; they invoke `table64` directly via `call_indirect` (with the worker `linked_jit` bitmap guard on Core 1..N).
3. **O(1) C-import dispatch (`aiwn_cimport_fast[4096]`)**: C runtime imports are indexed directly in a flat 4096-byte tag table without hash probing or double `argv` copies. Hot naked math and dispatch imports (`CL_Sin`, `CL_Cos`, `CL_Tan`, `CL_Atan`, `CL_Pow`, `GetRBP`, `Call`, `CallArgs`) dispatch directly inside C without crossing into JS at all.
4. **Non-naked `STK_*` wrappers**: Other C imports use the `STK_*` array ABI (the Wasm equivalent of native `GenFFIBinding`), packing `arity` arguments into a tiny stack slice and invoking the typed wrapper with one pointer.

---

## 9. Debugging, Profiling, and Headless Node.js Verification

Even inside a browser sandbox, TempleOS's self-inspection tools still work:

- **`CallerRep` stack traces**: Emscripten is built with `--profiling-funcs`, and both `mir-gen-wasm.c` and `wasm_export.rs` emit a Wasm `name` custom section for every module. `Module.aiwnCallStack()` parses V8/SpiderMonkey `Error.stack` frames (`wasm-function[N]:0x...`) back into real HolyC symbol names.
- **`ProfRep;` sampling profiler**: Hooks into Chromium's JS Self-Profiling API (`new Profiler(...)`) (Firefox [doesn't](https://bugzil.la/1867361), because they suck) when `Prof;` is run, suspending the HolyC task via JSPI while `Profiler.stop()` collects and symbolizes the trace.
- **`Uf()` live disassembly**: Reads the raw `.wasm` bytes of any JITted function back out of `aiwn_jit_reg` and disassembles its WebAssembly bytecode right inside the TempleOS terminal.
- **Headless Node.js v24+ CI (`wasm/node_harness.js`)**: Runs the entire 12-case test suite (boot, JIT, exceptions, multicore `MP`, deadlock freedom, `Varoom`, `Talons`, `zRun`, `TOOM`, `jit-dispatch`, and pixel-exact `workloads`) with zero browser overhead, supplemented by real Playwright Chromium and Firefox CI runs.

---

## 10. Further Reading

- [ARCHITECTURE.md](ARCHITECTURE.md) for the shared frontends, unified flat IR, and native MIR/Cranelift backends.
- [WASM_PERFORMANCE.md](WASM_PERFORMANCE.md), [WASM_JIT_PERFORMANCE.md](WASM_JIT_PERFORMANCE.md), and [WASM_SIMD_PERFORMANCE.md](WASM_SIMD_PERFORMANCE.md) for measured boot, JIT, and SIMD numbers.
- [BUILD_AND_TEST.md](BUILD_AND_TEST.md) for `./scripts/build-wasm.sh`, `./scripts/test-wasm.sh`, and `./scripts/serve-wasm.sh`.
- Andy Wingo, [Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly) (2022).
