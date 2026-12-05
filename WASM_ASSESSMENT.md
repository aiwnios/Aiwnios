# WASM-only, non-bytecode Aiwnios: feasibility assessment

Worktree: `/tmp/opencode/wasm-study` @ `b39e2a7`. No files in `/home/user/AIWN` were
modified. All experiments live in `research/` of this worktree; the two small
patches needed to make *stock* build were applied only to the throwaway copy
`research/stock-src/` and are called out below. Dates: 2026-11-30.

## 0. Executive summary

**Verdict: yes, a non-bytecode, WASM-only Aiwnios is viable — as a new WASM
code generator plus a small JS host glue layer, not as a port of the current
MIR/Cranelift x86-64 backend.** The essential mechanism (emit a *new WebAssembly
module* containing compiled functions, hand it to JS, instantiate it with the
main module's `memory` and `__indirect_function_table`, and let a generated
`start`/patch function grow the table and patch linear-memory slots) is proven
by the required reading and reproduced here in headless Chromium: an 80 KB
`interplib.wasm` late-linked a 978-byte generated module, table length went
38 → 39, and the JIT path ran the same Scheme benchmark ~1.7× faster than the
interpreter (§3.2). There is no W^X problem because no host machine code is
ever emitted; `mmap(PROT_EXEC)` under Emscripten returns an ordinary linear
memory address and calling it as a function pointer traps (§3.4).

**What is feasible:** compiler/runtime frontend in WASM, generated HolyC code
as WebAssembly functions, all calls through a function table, IDBFS + MEMFS,
SDL2 canvas GUI, cooperative scheduling, an Emscripten main loop, and a JS or
Worker-mediated "offline JIT" cycle. **What is not feasible in the browser
sandbox, at any effort level:** raw x86 inline asm/raw-byte emission, physical
`reg Rn` pins, port I/O, real POSIX signals/`ptrace` debugging, preemptive
cross-stack `setjmp`/task switching, W^X code heaps, and `mmap`-based AOT blobs.
Those must be emulated, lowered, or rejected at compile time.

Stock's own WASM support is a *bytecode interpreter inside WASM* and is
currently stale (it does not build or boot without two research-only shims at
stock HEAD, §3.1/§3.5). A non-bytecode implementation should **not** extend
that path; it should replace its HCRT2.BIN/ABC staging with WASM module staging
and keep only the Emscripten host conventions (IDBFS, SDL2, main loop).

## 1. Required reading (all three read in full)

| ID | Source | Key point |
|----|--------|-----------|
| **W1** | [wingolog, "just-in-time code generation within webassembly"](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly) (local copy `research/refs/wingolog.html`, 382 lines) | WASM is a **Harvard architecture**: code is not addressable at run time, `call` has an immediate callee, so new code needs `call_indirect` into a *table*. Solution: generate an auxiliary WASM module that imports the main module's memory and indirect function table and contains a **patch function** that installs new table entries and performs relocations. "late linking appears to be async codegen". WASI can be polyfilled in JS; compile flags `-mexec-model=reactor -Wl,--growable-table -Wl,--export-table -DLIBRARY=1 -fno-exceptions`. (article lines 142–173) |
| **W2** | [wingo/wasm-jit `interp.html`](https://github.com/wingo/wasm-jit/blob/main/interp.html) (local `research/refs/interp.html`, 218 lines) | JS glue: WASI `fd_*` polyfill (lines 42–85), `WebAssembly.instantiateStreaming` with `{env, wasi_snapshot_preview1}` (91–95), `instance.exports._initialize()` (99), and the exact late-link action: `new WebAssembly.Module(bytes)`, `new WebAssembly.Instance(mod, {env:{throw_error, memory, __indirect_function_table}})` (137–145). |
| **W3** | [wingo/wasm-jit `interp.cc`](https://github.com/wingo/wasm-jit/blob/main/interp.cc) (local `research/refs/interp.cc`, 1706 lines) | Reference implementation of the emitter. `Func` has a `jitCode` slot initially `nullptr` (49–57); interpreter falls back when `jitCode` is NULL (647–690); **every runtime VM call is `call_indirect`** (`emitVMCall`, 1265–1267: *"Sad panda that it's indirect!"*); generated module imports exactly two things: `env.memory` and `env.__indirect_function_table` (1037–1051); its `start` function does `table.grow` + passive `table.init` then writes the new indices into main memory (1416–1447); `jitModule()` serializes all candidates (1661–1670). |
| **S1** | `/home/user/devel/stock-aiwnios/README.MD` lines **81–128**, "Web Assembly" section | Required build flow: `cmake -DUSE_BYTECODE=on ..` (87), stage `wasmStage` with `HCRT2.BIN`, `HCRT2.DBG.Z`, `PersonalMenu.DD`, `Src/`, `Doc/`, `Demo/`, `Apps/` (93–100), optionally `Zip(...)` those directories but **not** `HCRT2.BIN` (103–115), then `emcmake cmake -DUSE_BYTECODE=on ..` / `emmake make` / `emrun ./aiwnios.html` (124–127). This is the bytecode pipeline a WASM-only implementation must replace. |

## 2. What stock actually does (source-level study)

### 2.1 Build and staging

- `stock-aiwnios/CMakeLists.txt:6-11`: `USE_BYTECODE` is forced ON and `BUILD_HCRT`
  OFF whenever CMake is run under Emscripten.
- `stock-aiwnios/CMakeLists.txt:45-47`: the native `asm/` directory is skipped.
- `stock-aiwnios/CMakeLists.txt:84-95`: link options are exactly
  `-sUSE_SDL=2 -sWASM=1 -sALLOW_MEMORY_GROWTH=1
   -sMEMORY_GROWTH_GEOMETRIC_STEP=1 -sSINGLE_FILE=1 -lidbfs.js
   -Wl,--export-all --embed-file <src>/wasmStage@/`.
- `stock-aiwnios/c/CMakeLists.txt:31-35,82-87`: `wasm_misc.c` + `w_bytecode.c`
  are added, `USE_BYTECODE=21` is defined, and the executable suffix becomes
  `.html`. Note `-Wl,--export-all` exports functions only — stock never
  exports a growable table, because it never late-links code.
- The resulting single-file HTML is ~39 MB with a 37 MB `wasmStage` (§3.1);
  most of that is staged source/docs, not code.

### 2.2 How a HolyC program runs

`HCRT2.BIN` is an **ABC bytecode** module (signature `BYTC`, produced by
`Src/CMain.HC:396` under `TARGET_BYTECODE`). `c/w_bytecode.c` defines ~70
`ABC_*` opcodes (lines 8–76) and a `switch`-dispatch interpreter
(`AiwnRunBC`, line 228). Compile-time register allocation is disabled
(`c/aiwn_lexparser.h:523-535`, `Src/AIWNIOS_CodeGen.HC:225-233,537-541`),
arguments go on an interpreter frame stack, and Fs/Gs accesses become
`ABC_FS`/`ABC_GS` opcodes (`c/w_bytecode.c:2206-2208`).

Entry points:

- `c/loader.c:450-525` `LoadMainsWasm()` walks the patch table, finds
  `IET_MAIN` entries (type 25) and runs each with
  `FFI_CALL_TOS_0_FEW_INSTS(fptr, 1<<21)` — a time-sliced call.
- `c/w_bytecode.c:1813-1880`: `bc_awake`/`bc_interupt` bits and
  `FFI_CALL_TOS_0_FEW_INSTS` yield after ~100 ms or a fixed instruction budget;
  `BCInterupt()` sets bit 0 (line 1987). This is a **cooperative** interrupt
  model, not a signal.
- `c/main.c:2048-2056`: `EMMainLoop()` resumes `LoadMainsWasm()`, then
  `EMInputLoopRun(&quit)` polls SDL events; `emscripten_set_main_loop()` at
  line 2255 drives it.
- `c/main.c:804-820`: the only "bare metal" trick retained is inline WASM asm
  reading/writing `__stack_pointer` via `global.get`/`global.set`.

### 2.3 Feature substitutions already present in stock

| Feature | Native | Stock WASM |
|---|---|---|
| TLS | `%gs:0xF0/0xF8` (x86) / x28 (arm64) | `static void *ThreadFs, *ThreadGs` plain globals, `mp_cnt()==1`, empty `__bootstrap_tls()`, `SpawnCore()` calls inline (`c/multic.c:110-160,167-215`) |
| `__Fs`/`__Gs` symbols | raw segment offsets | **not defined at all** (`c/main.c:1523-1538`) |
| TUI input | raw mode / termios | all four callbacks are no-ops (`c/tui.c:4-12`) |
| `PAUSE` | `pause`/`yield` | empty (`c/aiwn_asm.h:70-74`) |
| `Sleep` | `MPSleepHP` | `BCAwake()` (`c/main.c:893-895`) |
| Screen update | SDL event to GUI thread | direct `_UpdateScreen()` + `BCAwake()` (`c/windows.c:133-160`, `c/main.c:1303-1304`) |
| Debugger | signals/GDB | `DebuggerClientSetGreg/Start` stubs (`c/dbg.c:1-15`) |
| FS persistence | host FS | `EM_ASM(FS.mkdir('/persist'); FS.mount(IDBFS,...); FS.syncfs(...))` (`c/main.c:1947-1950`, `c/fs.c:4-12`) |
| `setjmp`/tasks | machine context | `AiwnBCContextGet/Set` over `ABCState` (`c/main.c:1676-1698`, `c/w_bytecode.c:1730-1770`) |
| JIT | native code heap | none — interpreter only |

This is why stock's WASM port is described as "On the internet(slow)"
(`README.MD:14`). It is a working *architecture sketch*, not a code generator.

## 3. Experimental evidence (exact commands and outputs)

Environment (installed for this study under Arch Linux, all browser runs with
`DISPLAY=:99` / `Xvfb :99` only — never `:0`):

```
$ emcc --version | head -1
emcc (Emscripten gcc/clang-like replacement + linker emulating GNU ld) 7.0.1-git (ac0578743420bcbe9a4f77d0b6599c25f8d43702)
$ chromium --version ; firefox --version ; node --version ; wasm-objdump --version
Chromium 158.0.8127.88 Arch Linux
Mozilla Firefox 161.0
v26.13.1
1.0.42
```

### 3.1 Stock builds (with two research-only shims) and the current tree does not

Current worktree HEAD under emcmake fails immediately:

```
$ export PATH=$PATH:/usr/lib/emscripten
$ emcmake cmake -S . -B research/build-em -DCMAKE_BUILD_TYPE=Release
...
CMake Error at c/CMakeLists.txt:12 (message):
  Unsupported AIWN architecture: unknown
```
(`research/em-config.log`; `DetectArch.cmake` has no `wasm32` case, and
`c/CMakeLists.txt:12-15` only accepts x86_64/arm64.)

Stock at HEAD also needs two fixes in a throwaway copy: native bytecode build
fails with `undefined reference to 'SetWriteNP'` (stock defines it only inside
the non-bytecode branch of `c/mem.c:109-717`), and the emscripten build fails
with `c/main.c:2052:23: error: call to undeclared function 'LoadMainsWasm'`.
After adding those two one-liners **only in `research/stock-src/`**:

```
$ cmake -S . -B build-bc -DUSE_BYTECODE=on -DCMAKE_BUILD_TYPE=Release
$ cmake --build build-bc -j8        # rc=0; bootstrap logs "Errs:0", BYTC HCRT2.BIN
$ emcmake cmake -S . -B build-wasm -DUSE_BYTECODE=on -DCMAKE_BUILD_TYPE=Release
$ emmake make -C build-wasm -j8     # rc=0
$ ls -lh aiwnios.html
-rw-r--r-- 1 user user 39M ... aiwnios.html
```

Serving that HTML and running it in Chromium under Xvfb shows an **exception**,
not a GUI:

```
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --use-gl=swiftshader --user-data-dir=/tmp/opencode/chrome-stock \
    --window-size=1280,1024 --virtual-time-budget=30000 \
    --screenshot=stock-wasm-gui.png http://127.0.0.1:8103/aiwnios.html
```
`research/stock-wasm-gui.png` (42 KB) shows the emscripten banner
"Exception thrown, see JavaScript console" and the stdout lines
`Unresolved Reference: JITfixupAiwniosAOTBlob`,
`AiwniosAOTBlobDel`, `PrsAsmBlk`, `DisasOpc`. The same four unresolved names
appear in `research/stock-bc-build2.log`. Conclusion: the stock path is a
useful *design reference* but is not a healthy baseline at this HEAD.

### 3.2 The critical non-bytecode mechanism works (late-linked WASM code)

Harness: `research/probes/wasm-jit/jit.html` + the real
`https://wingolog.org/pub/interplib.wasm` (97,808 bytes, saved as
`research/probes/wasm-jit/interplib.wasm`), WASI polyfill and patch logic copied
from W2. Command:

```
$ python3 serve.py 8099 0 wasm-jit        # 127.0.0.1:8099
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --user-data-dir=/tmp/opencode/chrome-jit --virtual-time-budget=30000 \
    --dump-dom http://127.0.0.1:8099/jit.html
```

Output (`research/probes/wasm-jit-dom.txt`):

```
main module bytes: 97808
wasm stdout: result: 28657        (×5)
interpreter: 5 evals in 0.031 s
generated auxiliary module bytes: 978
table length before patch: 38
instantiation: sync new WebAssembly.Module() + Instance (patch function ran as start)
table length after patch: 39
wasm stdout: result: 28657        (×5)
late-linked jit: 5 evals in 0.018 s
RESULT: OK
```

This directly validates W1/W3: generated wasm code imports memory + table, its
`start` patch function grows the table, and callers reach it via `call_indirect`
with no executable-memory patching. The ~1.7× speedup is from the reference
Scheme demo, not a claim about Aiwnios performance.

Sync compilation is not a blocker at these sizes; an 80,028-byte module with
20,000 functions compiled synchronously on the browser main thread:

```
$ python3 bigwasm.py 20000 big.wasm && wasm-validate big.wasm
big.wasm 20000 functions 80028 bytes
$ DISPLAY=:99 chromium ... --dump-dom http://127.0.0.1:8102/bigwasm.html
module bytes: 80028
sync new WebAssembly.Module(): OK
async WebAssembly.compile(): OK
RESULT: OK
```

### 3.3 Threads/signals: only cooperative or worker-based, and only with COOP/COEP

`research/probes/caps.html`, served twice (plain 8102 vs
`Cross-Origin-Opener-Policy: same-origin` +
`Cross-Origin-Embedder-Policy: require-corp` on 8101):

```
$ DISPLAY=:99 chromium --headless=new --no-sandbox --dump-dom \
    http://127.0.0.1:8102/caps.html      # plain
"crossOriginIsolated": false,
"SharedArrayBuffer": "undefined",
"sabErr": "ReferenceError: SharedArrayBuffer is not defined",
"sharedWasmMemoryErr": "ReferenceError: SharedArrayBuffer is not defined",
"wasmExceptions": true

$ DISPLAY=:99 chromium --headless=new --no-sandbox --dump-dom \
    http://127.0.0.1:8101/caps.html      # isolated
"crossOriginIsolated": true,
"SharedArrayBuffer": "function",
"sab": 8,
"atomicsWaitMainErr": "TypeError: Atomics.wait cannot be called in this context",
"sharedWasmMemory": true,
"wasmExceptions": true,
"worker": "worker Atomics.wait=timed-out"
```

So: shared WASM memory / real threads require COOP/COEP; `Atomics.wait` is
illegal on the browser main thread but works in a Worker; WASM exception
handling (`WebAssembly.Exception`) is available. No POSIX signal can interrupt
a running wasm function — a poll flag plus compiler-inserted poll sites (or a
Worker boundary) is mandatory. This matches stock's `bc_interupt`/`bc_awake`
design and is therefore a proven pattern for Aiwnios.

### 3.4 W^X / executable-memory JIT is impossible

`research/probes/execmem.c` compiled with emcc and run under node:

```
$ emcc -O2 execmem.c -o execmem.js && node execmem.js
mmap(RWX)=0x20000 errno=0 (Success)
calling function pointer at 0x20000...
RuntimeError: table index is out of bounds
    at wasm://wasm/d0684e5e:wasm-function[3]:0x2d9
```

`PROT_EXEC` is ignored (the pointer is a normal linear-memory address), and an
indirect call through that "function pointer" traps because function pointers
are table indices. Any design that emits x86 bytes, uses `mprotect`/dual RW+RX
mappings, or stores a code address in a HolyC function pointer must be
redesigned around table indices.

## 4. Viability assessment by subsystem

| Subsystem | Non-bytecode WASM verdict | Required change |
|---|---|---|
| C frontend / IR | **Viable**, unchanged | Reuse `c/lex.c`, `c/parser.c`, `c/optpass.c`, CRPN IR. |
| Code generator | **Viable but new** | Add `c/wasm_backend.c` implementing `CL_Compile` (`c/cl_bridge.c:969`, `c/optpass.c:1493`) as a WASM module emitter with LEB128 sections, passive element segment and patch `start` function. MIR (`c/backend.c:4324`, `MIR_gen` at 4033) and Cranelift are host-x86 only; MIR has no wasm backend (`vendor/mir/README.md:240` only mentions *WASM→MIR*). |
| Function pointers / relocations | **Viable with new ABI** | `CHashFun.fun_ptr` and HCRT2 patch-table entries become stable **table indices**. `IET_*` relocations become "write table index into linear memory" operations performed by the patch function; drop `IET_REL32_EXPORT`/E8 rel32 and `CL_GlobalOrigPtr` raw addresses. |
| JIT / W^X | **Viable via late linking** (W1/W3, §3.2) | JS glue pulls pending modules; use `WebAssembly.compile` (async) or `new WebAssembly.Module` (proven OK to 80 KB). Emscripten must export `memory` and a growable `__indirect_function_table` (`-Wl,--export-table`, `-Wl,--growable-table`); never cache `memory.buffer` across growth. |
| TLS (`Fs`/`Gs`) | **Viable, different mechanism** | Replace segment offsets (`c/aiwn_arch.h:41,55`, `c/multic.c:128-165`) with a wasm global or `pthread_getspecific` pointer into linear memory; `GetHolyFsPtr()` returns the *offset* of the TLS slot. Generated code uses `global.get`/imported accessor, never `%fs:`. With pthreads, one state per worker under COOP/COEP; otherwise `mp_cnt()==1` as stock does. |
| Non-linear control flow / tasks | **Partially viable** | Do not mutate `__stack_pointer` across wasm frames. Use Emscripten SJLJ for C-side `setjmp`, WASM EH (`try_table`/`throw`, available per §3.3) or CPS/continuation lowering for HolyC `AIWNIOS_SetJmp/LongJmp`; model task switches as saved `ABCState`-like structs in linear memory with `call_indirect` trampolines. Web Workers can host independent tasks, not share a call stack. |
| Signals / interrupts | **Emulation only** | No `SIGSEGV`/`SIGINT`/`ptrace`. Compiler inserts `poll_interrupt` at loop backedges/calls; JS timer or Worker writes a shared flag. Wasm traps become JS exceptions, translated by an `EM_JS` wrapper. `-d`/GDB features are infeasible. |
| FS | **Viable** | Keep Emscripten POSIX shim + IDBFS (`c/main.c:1947-1950`, `c/fs.c:4-12`). Replace `wasmStage` staging (S1 lines 90-115) with an embedded WASM module bundle; keep MEMFS for `T:`. No symlinks/permissions/mmap semantics. |
| SDL/GUI | **Viable** | Keep stock pattern: `-sUSE_SDL=2`, direct `_DrawWindowNew`/`_UpdateScreen`, `emscripten_set_main_loop`, `EMInputLoopRun` (`c/windows.c:133-160,678-700`, `c/main.c:2255`). Drop window icon/message boxes/pointer lock inside workers. |
| Inline asm / raw bytes / `reg Rn` | **Infeasible as-is** | Detect `IC_RAW`, `IC_ASM`, `IC_IREG`, `IC_SHORT_ADDR`, port I/O and CPUID/AVX paths in the emitter and either lower to WASM ops or fail with a named diagnostic. `PAUSE` becomes no-op (stock already does). |
| Bootstrap / HCRT2.BIN | **Viable but a porting project** | Add `TARGET_WASM` to `Src/FULL_PACKAGE.HC:330-345`, `Src/CMain.HC:82,396`, `Src/AIWNIOS_CodeGen.HC`, `Src/KernelA.HH` (mirror the zero-register `TARGET_BYTECODE` branches but emit wasm). Boot file format becomes a WASM module bundle + data; `c/loader.c` patch table becomes table-index fixups. Two-boot verification as in `AGENTS.md`. |
| Build | **Viable** | Replace `DEFINED EMSCRIPTEN ⇒ USE_BYTECODE ON` with `AIWN_BACKEND=WASM`; add `wasm32` to `DetectArch.cmake`; guard `find_package(SDL2)` (currently unconditional in our tree); remove stale `aiwn_bytecode.h` includes from `c/multic.c`, `c/main.c`, `c/aiwn_asm.h`; drop Abseil/MIR/thunk dependencies from the wasm target. |

## 5. Concrete implementation plan (for the next agent)

The plan deliberately avoids bytecode entirely: no `USE_BYTECODE`, no ABC
interpreter, no `HCRT2.BIN` with a `BYTC` signature. JS is used **only** as host
glue, exactly as Emscripten already uses JS for FS/SDL/main loop.

### Phase 0 — scaffold the build (target: `emcmake` configures and links a hello-wasm)

1. `CMakeLists.txt:6-11`: under `EMSCRIPTEN`, set `AIWN_BACKEND WASM`, `USE_BYTECODE
   OFF`, `BUILD_HCRT OFF`. Keep `-sUSE_SDL=2 -sWASM=1 -sALLOW_MEMORY_GROWTH=1
   -lidbfs.js` from stock; add `-Wl,--export-table -Wl,--growable-table`
   and `-sEXPORTED_RUNTIME_METHODS=...` if needed by glue. Do **not** use
   `-sSINGLE_FILE=1` during development (39 MB HTML slows iteration); use it
   only for release.
2. `cmake/DetectArch.cmake`: add `#elif defined(__wasm__) || defined(__wasm32__)
   #error cmake_ARCH wasm32`. `c/CMakeLists.txt:7-15`: accept `wasm32`, set
   `AIWN_ARCH_WASM=1`, all `AIWN_CAP_*` to 0. `c/aiwn_arch.h`: add a wasm32
   branch with no pinned GPRs, no FS/GS offsets, no dual mapping.
3. Remove the stale `#if defined(__EMSCRIPTEN__)` blocks that include
   `aiwn_bytecode.h` (`c/multic.c:8-12`, `c/main.c:1429-1455`) and the
   `getstkptr/setstkptr` inline asm (`c/main.c:804-820`) unless needed for
   explicit continuation lowering. Keep IDBFS and main-loop blocks.
4. Build check: `emcmake cmake -S . -B build-wasm -DAIWN_BACKEND=WASM &&
   emmake make -C build-wasm -j8`; run the produced HTML under
   `DISPLAY=:99 chromium --headless=new ... --dump-dom`.

### Phase 1 — WASM emitter core (target: compile a tiny HolyC function to a valid module)

1. Create `c/wasm_backend.c` with `char *WASM_Compile(CCmpCtrl*, int64_t *res_sz,
   char **dbg_info, CHeapCtrl*)`; wire it from `c/cl_bridge.c:969` behind
   `AIWN_BACKEND=WASM` so `c/optpass.c:1493` reaches it unchanged.
2. Implement the W1/W3 module writer: LEB128, type section with two interned
   signatures — `JitFn: (i64...)->i64` and `PatchFn: ()->()` — import section
   (`env.memory`, `env.__indirect_function_table`), function section, a passive
   element segment, code section, and a `start` patch function performing
   `table.grow` → `table.init` → `i32.store` of each new index into a
   relocation area at the front of linear memory. Adapt `interp.cc:790-1120`
   and `1416-1450`, changing tagged-i32 values to native i64/f64.
3. Lower the IR subset in this order: constants, `IC_I64`/`IC_F64`, frame
   locals, `IC_DEREF`/`IC_ASSIGN` (i32 address + typed load/store), arithmetic,
   comparisons, `if`/`goto` labels (`block`/`loop`/`br_if`), `IC_CALL`,
   `IC_RET`. Use `wasm-validate` (wabt 1.0.42 is installed) plus
   `WebAssembly.validate` in the JS harness as the verifier; this replaces
   `AIWN_VERIFY_CODE=1`.
4. Address model: store HolyC pointers as i64 but truncate to i32 at each
   memory op with a bounds check; document a 4 GiB linear-memory ceiling
   (`-sMEMORY_64BIT` is deliberately out of scope for browser parity).

### Phase 2 — late-linking glue and calling convention (target: self-compiled function called from HolyC)

1. New `c/wasm_glue.js` (Emscripten `--js-library` or `EM_JS`): wasm exports
   `jitPendingPtr()`, `jitPendingSize()`, `jitPatchDone()`; JS polls after
   `Compile()` returns, copies bytes out of linear memory, calls
   `WebAssembly.compile` + `new WebAssembly.Instance(mod, {env:{memory,
   __indirect_function_table}})`, then calls `jitPatchDone()`. Follow W2 lines
   137-145 exactly, including re-reading `memory.buffer` after growth.
2. Optional Worker path: if `crossOriginIsolated` (§3.3), transfer bytes to a
   Worker and signal completion through a `SharedArrayBuffer` flag; otherwise
   stay on the main thread (80 KB sync compile is proven OK; use async for
   larger batches to avoid UI stalls).
3. Change `CHashFun.fun_ptr` and the HCRT2-style patch table to hold table
   indices; `IET_MAIN`/`IET_*` handling in `c/loader.c:272-390` becomes "store
   this index into the table-index slot". Remove `GenFFIBinding`/thunk raw
   addresses (`c/ffi_gen.c:7-23`, `c/backend.c:3472`) and import each host
   function by name from `env` instead.
4. Add a regression harness that checks: parse → compile → pending module →
   instantiate → patch → indirect call returns the expected value; table
   length grows by exactly the compiled function count; no JS exception.

### Phase 3 — runtime semantics (target: core HolyC programs + GUI run)

1. TLS: add `AiwnWasmGetFsPtr()/GetGsPtr()` imports returning *offsets* into
   linear memory of per-thread TLS slots; rewrite `c/multic.c:167-215` to use
   them. If `-sUSE_PTHREADS=1`, allocate one slot per pthread via
   `pthread_setspecific`; otherwise keep `mp_cnt()==1`.
2. Control flow: implement `AIWNIOS_SetJmp/LongJmp` and task contexts as saved
   structs in linear memory plus a `call_indirect` continuation trampoline;
   use WASM EH (`try_table`) for unwinding where available, falling back to
   Emscripten SJLJ for the C side. Ban raw `__stack_pointer` mutation across
   generated frames.
3. Interrupts: insert a poll of a shared flag at loop backedges and call sites;
   JS `setTimeout`/Worker message sets the flag. Replace `bc_interupt` semantics
   in `c/w_bytecode.c:1813-1880` with this (but in generated WASM, not ABC).
4. FS/SDL: keep stock's IDBFS mount, `wasmStage` embed-file (now a WASM module
   bundle + `Src`/`Doc`/`Demo`/`Apps` zipped per S1 lines 93-115),
   `DrawWindowNew/UpdateScreen` direct path and `EMInputLoopRun`. Stub port I/O.
5. Feature gate: emit `AIWN_WASM_UNSUPPORTED(<feature>)` for inline asm blobs,
   raw bytes, `reg Rn`, `IC_SHORT_ADDR` E8 rel32, CPUID/AVX-specific paths.
   Keep an inventory so the next agent knows what a program may use.

### Phase 4 — self-hosted WASM bootstrap (target: compiler builds itself in WASM)

1. Add `TARGET_WASM` defines alongside `TARGET_BYTECODE` in
   `Src/FULL_PACKAGE.HC:299-345`, `Src/CMain.HC:82,396`, and target branches in
   `Src/AIWNIOS_CodeGen.HC` / `Src/KernelA.HH` mirroring the zero-register path.
2. Cross-bootstrap first: native `aiwnios -b` with `-DTARGET_WASM` emits a
   WASM module bundle; load that in the WASM runtime and rebuild twice,
   checking identical module hashes and zero verifier errors, as in `AGENTS.md`.
3. Replace `README.MD:81-128` with the WASM-only instructions; remove
   `USE_BYTECODE` and the ABC staging step from docs and CI.

### Verification checklist for the implementing agent

- `wasm-validate` on every generated module; `WebAssembly.validate` in JS.
- Headless Chromium under `Xvfb :99` (never `:0`): `--dump-dom` for CLI mode,
  `--screenshot` for GUI mode; compare against stock native `tests/run.sh`
  output for the subset that uses no unsupported features.
- Two consecutive bootstraps with identical hashes; `AIWN_VERIFY_CODE=1`
  equivalent (wasm validation) enabled.
- Check `crossOriginIsolated` false and true paths (§3.3) if a Worker is used.

## 6. Effort and risk

| Phase | Engineer-weeks (1 experienced agent) | Main risk |
|---|---:|---|
| 0 build/scaffold | 1–2 | Emscripten 7 flag drift; stale Emscripten branches in current tree |
| 1 WASM emitter core | 4–8 | IR coverage; i64↔i32 address truncation; label/branch lowering |
| 2 late-link glue + ABI | 3–6 | table-index lifetime, memory growth detaching JS views, module invalidation |
| 3 runtime semantics | 4–8 | non-linear control flow without stack mutation; interrupt polling coverage |
| 4 self-hosted bootstrap | 6–12 | HolyC self-hosted compiler's target-specific branches; debug info parity |

**Total: ~18–36 engineer-weeks (≈4–8 engineer-months)** for a credible
non-bytecode WASM-only subset (compiler, CLI, core HolyC library, SDL canvas,
IDBFS). Near-parity with the native OS-like environment would be 9–18 months,
and the items listed as infeasible in §4 remain impossible inside the browser
sandbox without native host APIs. The highest-leverage insight from W1/W3 is
that no new browser capability is required: generated WebAssembly + a JS patch
step is sufficient, and §3.2 proves it works today in Chromium 158.

---

## 7. Corrections (2026-11-30, from the implementing agent's brief)

The verdict and the late-linking mechanism in §0/§5 stand.  Two corrections
change what must be implemented (and what must *not* be used as an excuse to
simplify the design).

### 7.1 Debugger and `Yield()` are required, not optional

§4's "signals/interrupts: emulation only" and "non-linear control flow:
partially viable" rows understated what stock's WASM port already proves.
Stock's *bytecode* WASM build keeps both working; a non-bytecode WASM
implementation must supply equivalent semantics, not drop them.

Evidence from the stock tree (`/home/user/devel/stock-aiwnios`):

- `Src/Sched.HC:57-70` implements task context save/restore as
  `#define TaskContextSave AIWNIOS_SetJmp(Fs->context_save_area)` and
  `TaskContextRestore()` → `SetFs(task); AIWNIOS_LongJmp(task->context_save_area)`.
  `Src/Sched.HC:72-142` is `Yield()`: it saves the current context, handles
  Ctrl-Alt-Tab/C/X and kill/suspend/wake-jiffy decisions, walks the round-robin
  task queue, then `SetFs` + `TaskContextRestore`.  Breakpoints are maintained
  by patching `*bp->addr` in `Yield()` and restoring it in `TaskContextRestore`.
  `Src/KTask.HC:18,35,46,68,303,374,403` and `Src/Job.HC:68,212,217,241,345,
  536,557,564` show Yield is pervasive in the kernel/task/Job paths — dropping
  it breaks those callers outright.
- `c/main.c:1707-1715`: in the WASM (bytecode) build `AIWNIOS_SetJmp` and
  `AIWNIOS_LongJmp` are bound to `AiwnBCContextGet`/`AiwnBCContextSet`, not
  stubbed out.  `c/w_bytecode.c:1786-1807`: those save/restore an `ABCState`
  (`ip`, `_sp`, `fp`, `fun_frame`, TLS) *in linear memory*.  That is a saved
  virtual-machine context, not a host stack swap — exactly the shape a WASM
  generated-code implementation can reproduce.
- `c/w_bytecode.c:1816-1880`: `DoPendingInterupt()` redirects the saved `ip`
  to `InteruptRt` with a synthetic frame, and `FFI_CALL_TOS_0_FEW_INSTS()`
  time-slices a task (~100 ms / fixed instruction budget) using `BCAwake()`.
  `c/main.c:2048-2056,2255` resumes that state from `emscripten_set_main_loop`.
- `Src/KDbg.HC:1-12` has a `#ifdef TARGET_BYTECODE` `Caller()` built on
  `GetRBP`; `TaskCaller()` uses `TaskContextGetRBP/RIP(task->context_save_area)`;
  `AiwniosDbgCB()` reads `oip`/`rbp` from the saved context, spawns the
  debugger task (`DebuggerSpawn`), and restores 24 general registers via
  `DebuggerClientSetGreg` before `DebuggerClientEnd`.  `c/dbg.c:1-25` is the
  WASM branch: `DebuggerClientStart(task, write_regs_to)` copies
  `AiwnBCDbgCurContext()` (`c/w_bytecode.c:1983-1985`, a snapshot of the
  current `ABCState`) into the debugger's register buffer.  So even stock's
  "no ptrace" WASM build offers register/stack inspection, breakpoints
  (`BptFind`/`CBpt` in `Src/KDbg.HC`), single-step and task-aware backtraces.
- `c/wasm_misc.c:1-70` provides `__atomic_*`-based `Bt/Btc/Btr/Bts/LBt/LBtc/
  LBtr/LBts` bit helpers — the lock-free flag substrate used for scheduling
  and debugger flags in WASM.

Implementation consequence for the non-bytecode path:

1. `AIWNIOS_SetJmp`/`AIWNIOS_LongJmp` must lower to a **saved WASM context
   struct in linear memory** per generated function (an `WasmState` analogue
   of `ABCState`: program point, locals/frame, function-table index and TLS
   slot), not a no-op.  `Yield()` thus becomes a save + round-robin decision +
   restore through a `call_indirect` continuation trampoline.  Web Workers
   host independent tasks under COOP/COEP (`SharedArrayBuffer` + `Atomics`),
   but a single task's stack is never mutated across wasm frames.
2. The HolyC debugger must keep `DFs`, `TaskCaller`, `Caller`, `CBpt`
   breakpoints and single-step.  Generated modules must expose a debug hook
   (a table-imported `wasm_debug_check` polled at IR statement/line
   boundaries); breakpoints are installed by re-instantiating a tiny wrapper
   module that changes the table entry for the target function to a
   debug-trampoline index, leaving the original table index recoverable —
   this is a *table-index patch*, not an mprotect/x86 INT3 patch.
   `DebuggerClientStart` copies the current `WasmState` into the debugger's
   register buffer, so `Src/KDbg.HC` works unchanged.
3. Interrupts remain cooperative (no POSIX signal can break a running wasm
   function): compiler-inserted polls at backedges/calls and a JS/Worker flag
   set through `Atomics` (or a main-thread timer when not isolated).  Debug
   single-step uses the same poll point.  Do not claim more than this.

### 7.2 W^X is out of scope for WASM — and must not drive design

W^X is a **native-target** constraint only: `aarch64-*-darwin`,
`amd64-*-netbsd`, `amd64-*-openbsd`.  It exists there because those kernels
forbid a dual RW/RX mapping of JIT code pages (see `c/aiwn_arch.h`'s
`AIWN_CAP_DUAL_CODE_MAP = AIWN_OS_BSD_WX` and `c/CMakeLists.txt`'s
`AIWN_BACKEND=CRANELIFT` guard).  Emscripten/WASM has no `mprotect`, no
`PROT_EXEC` and no RWX page contract; generated code lives in a
`WebAssembly.Module`, so there is no dual mapping to forbid.

Corrective instructions for the implementation:

- Do **not** add W^X checks, capability bits, "no executable memory" test
  scaffolding or complexity to the WASM path on account of W^X.  (The
  §3.4 `execmem.c` probe was a demonstration that *x86-byte JIT* is
  impossible in WASM, not a W^X requirement; a WASM emitter never needs it.)
- Do **not** change the BSD capability switches: `AIWN_CAP_TLS_FS_SEGMENT`,
  `AIWN_CAP_DUAL_CODE_MAP`, `AIWN_OS_BSD_WX`, `AIWN_OS_HAS_PORT_IO` and the
  `c/CMakeLists.txt` BSD/Cranelift guard stay exactly as they are.
- If `c/aiwn_arch.h` is touched to add the wasm32 branch, keep
  `AIWN_CAP_DUAL_CODE_MAP` scoped to the three W^X targets only (i.e. WASM
  gets 0).  Reject inline asm / raw bytes / physical `reg Rn` because WASM
  has no such instructions — **not** because of W^X.

### 7.3 Updated phase acceptance

- Phase 2 additionally requires: saved-context round-trip
  (`SetJmp→LongJmp` returns to the same generated program point) and a
  debugger register dump through `DebuggerClientStart`.
- Phase 3 additionally requires: `Yield()` cycling two HolyC tasks without
  corrupting either context, a `CBpt` breakpoint hit + resume, and an
  interrupt poll that reaches `InteruptRt` under a Worker timer.
- Native Linux gates remain unchanged: the BSD/W^X switches are not part of
  the WASM gate.

---

## 8. Architecture decision correction (2026-11-30, user directive)

The implementation must **use the MIR backend** for WASM.  Specifically, a
new WASM code generator is added *inside vendored MIR*
(`vendor/mir/mir-gen-wasm.c`, with `mir.h`/`mir.cc`/`mir-gen.cc` dispatch and
CMake wiring) and is driven by the existing `c/backend.c` `CL_Compile` path
via `MIR_gen`.  There is no separate `AIWN_BACKEND=WASM`, no hand-rolled
`c/wasm_backend.c`, and no use of Cranelift for WASM.

Revised phase plan:

- **Phase 0**: `emcmake` configures with `AIWN_BACKEND=MIR` on a wasm32
  arch/OS target; `AIWN_WASM` is a target marker only, never a backend enum.
- **Phase 1+**: implement the MIR WASM emitter, producing a valid
  `WebAssembly.Module` from MIR IR using the late-link table/import model of
  W1/W3/§3.2 (memory + `__indirect_function_table` imports, passive element
  segment, `start` patch function).  `MIR_gen()` on wasm32 returns a stable
  table index rather than a host code pointer.
- The §7.1 debugger/`Yield()` and §7.2 W^X corrections remain in force.
  Phase 2/3 must still provide saved-context round-trips, `CBpt`
  breakpoints, task cycling and interrupt polling.
- Native gates stay green with the unchanged default MIR backend.
