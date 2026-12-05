# WASM-only Aiwnios — implementation log

Worktree: `/tmp/opencode/wasm-impl` (Phase 1 started at HEAD `866ceb8`; see
section histories below for later verified commits).
Never touch `/home/user/AIWN`.  All browser runs use `DISPLAY=:99` (Xvfb) only.
Plan and evidence live in `WASM_ASSESSMENT.md` (including §7 corrections:
debugger/`Yield()` are required; W^X is not a WASM concern).

## Target design (per user architecture correction, §8 of the assessment)

The backend is **MIR**.  A new WASM generator inside vendored MIR
(`vendor/mir/mir-gen-wasm.c`, dispatched from `mir-gen.cc` on wasm32) emits a
fresh `WebAssembly.Module` from MIR IR reached through the existing
`c/backend.c` `CL_Compile` → `MIR_gen` path.  A small JS glue layer
(`wasm/wasm_glue.js`) instantiates that module with the main module's
`memory` and `__indirect_function_table`; the generated module's `start`
function grows the table and writes new table indices into a relocation area
in linear memory.  HolyC calls go through `call_indirect` using stable table
indices; the ABC bytecode interpreter is never used.  No x86 machine code,
no `mmap(PROT_EXEC)`, no W^X machinery, no separate `AIWN_BACKEND=WASM`.

## Phase 0 — build scaffold (DONE)

Files:

- `cmake/DetectArch.cmake`: wasm32 case (`__wasm__`, `__wasm32__`,
  `__EMSCRIPTEN__`) reported as `wasm32` instead of `unknown`.
- `c/CMakeLists.txt`: accepts `wasm32`, sets `AIWN_ARCH_WASM=1`,
  x86_64/arm64 to 0; the normal MIR backend is used; sets `.html` suffix
  on wasm32 only.
- `c/generated.h.in` / `c/aiwn_arch.h`: `AIWN_ARCH_WASM` branch with no
  pinned GPRs, no FS/GS segment offsets, `aiwn_regvar_valid()` rejects every
  physical register.  **The BSD/W^X switches are untouched**; W^X remains
  scoped to `AIWN_OS_BSD_WX` (OpenBSD/NetBSD) and is 0 on wasm32.
- `CMakeLists.txt`: after `project()` (the toolchain defines `EMSCRIPTEN`
  only there) Emscripten forces `AIWN_BACKEND=MIR`, `USE_BYTECODE=OFF`,
  `BUILD_HCRT=OFF`; Cranelift, native SDL2 package discovery and native-only
  libs are skipped; Emscripten link options use
  `-sUSE_SDL=2 -sWASM=1 -sALLOW_MEMORY_GROWTH=1
   -sMEMORY_GROWTH_GEOMETRIC_STEP=1 -lidbfs.js
   -Wl,--export-table -Wl,--growable-table`.
- `wasm/hello.c` + `aiwn_wasm_hello` target: Phase-0 smoke test that links
  under emcc with the exported growable table.
- `wasm/serve.py`: static server with optional COOP/COEP (`isolated` mode).
- `wasm/browser.sh`: headless Chromium driver pinned to `DISPLAY=:99`.

Commands / exact output (`wasm/evidence/phase0-hello-chromium.txt`):

```
$ export PATH=$PATH:/usr/lib/emscripten
$ emcmake cmake -S . -B build-wasm -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
-- AIWN target OS: NATIVE (W^X dual mapping: OFF)
-- AIWN backend: WASM
-- Configuring done (6.6s)
-- Generating done (0.0s)

$ emmake make -C build-wasm aiwn_wasm_hello -j8
[100%] Built target aiwn_wasm_hello
$ ls -lh aiwn_wasm_hello.*
aiwn_wasm_hello.html 20K, .js 68K, .wasm 1.3K

$ python3 wasm/serve.py 8110 . plain &
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --use-gl=swiftshader --user-data-dir=/tmp/opencode/chrome-wasm0c \
    --virtual-time-budget=10000 --enable-logging=stderr --log-level=0 \
    --dump-dom http://127.0.0.1:8110/aiwn_wasm_hello.html
INFO:CONSOLE:1] "hello-wasm: AIWN_BACKEND=WASM scaffold OK"
```

Tool versions: emcc 7.0.1-git (ac0578743420bcbe9a4f77d0b6599c25f8d43702),
Chromium 158.0.8127.88, wabt 1.0.42, Firefox 161.0, node v26.13.1.

Note: `-sSINGLE_FILE=1` is deliberately *not* used during development
(39 MB HTML would slow iteration); it is reserved for a release build.

## Phase 1 — WASM emitter core (in progress)

Design notes and implementation progress are appended below as phases land.

## Native gates

After every commit: native build in `build-native/`, two bootstraps,
`tests/run.sh` (baseline pass=30 fail=1), all `tests/check_*.sh` and the
verifier bootstrap.  Logs are captured in `wasm/evidence/`.

## Phase 1 — MIR WASM emitter core (DONE as standalone emitter; integration in progress)

`vendor/mir/mir-gen-wasm.c` is the new vendored-MIR WebAssembly generator:

- Byte buffer + ULEB/SLEB writers; module sections in WASM order
  (type 1, import 2, function 3, export 7, start 8, element 9, code 10).
- Type 0 = patch `() -> ()`; generated functions and indirect calls use a
  uniform `(i64 x16) -> i64` bit-pattern ABI (unused slots are zero-filled).
- Imports memory64 `env.memory` and `env.__indirect_function_table`; passive
  element segment; `start` patch function uses `table.grow` (`0xfc 0x0f`),
  `table.init` (`0xfc 0x0c`) and `i32.store` at an i64 memory address to
  publish the new (still-i32) table index.
- MIR IR lowering: pc-dispatch loop (one `if (pc == k)` per MIR instruction)
  with i64 locals for MIR pseudos; MOV (register and memory), integer/f64
  arithmetic, comparisons, JMP/BT/BF, CALL (`call_indirect`) and RET.
  A dedicated i64 local holds the return value so no MIR var collides with it.
- Verified with `wasm-validate --enable-all` and `WebAssembly.compile()`.

Harness (`wasm/test_mir_wasm.cc` + `wasm/test_mir_wasm_wrap.cc`) builds a MIR
function computing `7+5`, emits a module, and writes
`wasm/evidence/phase1-const.wasm` (215 bytes).  Late-link test
(`wasm/late_link.html`, served by `python3 wasm/serve.py 8111 wasm plain`):

```
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --user-data-dir=/tmp/opencode/chrome-wasm1e --virtual-time-budget=10000 \
    --dump-dom http://127.0.0.1:8111/late_link.html
INFO:CONSOLE] "generated module bytes: 215"
INFO:CONSOLE] "WebAssembly.validate: true"
INFO:CONSOLE] "table length before: 1"
INFO:CONSOLE] "table length after: 2"
INFO:CONSOLE] "patched table index: 1"
INFO:CONSOLE] "call_indirect result: 12"
INFO:CONSOLE] "RESULT: OK"
```

Wiring into `MIR_gen`: `vendor/mir/mir-gen.cc` includes the emitter on
wasm32 and exits before the native RA/target-translate pipeline; `MIR_wasm_pending()`
exposes the latest module for JS glue.  `vendor/mir/mir.cc` selects the native
machine-description hooks on wasm32 only to keep MIR core building — no
x86/aarch64 bytes are emitted.

### Integration blockers found (exact evidence in `wasm/evidence/`)

- Plain wasm32 breaks HolyC struct layout assertions (`c/hc_ir_mirror.h`):
  pointers are 32-bit.  Fixed by `-sMEMORY64=1` globally in `CMakeLists.txt`
  (the mandatory memory64 feature, see `WASM_FEATURES.md` §3.5).
- `llvm.clear_cache is not supported on wasm`: fixed centrally by
  `AIWN_CLEAR_CACHE` in `c/aiwn_arch.h`; native targets still execute the same
  builtin, while WASM leaves cache maintenance to the engine.
- emcc's Clang rejects implicit `void*`→typed-pointer conversions that the
  native GCC build accepts with `-fpermissive`.  Clang has no equivalent flag
  (probe evidence in the implementation history).  On WASM the same MIR
  sources are now compiled as C (`AIWN_MIR_C_ONLY`), selecting their original
  compact HTAB spellings and the full level-2 legacy mid-end.  Native C++ MIR
  and its egraph are unchanged.  The WASM emission point moved after the
  level-2 mid-end instead of bypassing optimization.

None of these affect the proven standalone emitter, which uses the real MIR
IR data structures and runs in Chromium 158 under Xvfb :99.

## Memory64 addressing and >4-GiB late-link regression (DONE)

The generated module now uses memory64 limits flag `0x04` and i64 addresses
for every MIR memory operand.  Base, scaled index and displacement no longer
pass through `i32.wrap_i64`; MIR `MOV` now handles both memory loads and memory
stores (including i32 extension/truncation).  This is the same vendored-MIR
backend selected by `mir-gen.cc`, not another backend switch.

The harness was extended with a MIR function that writes
`0x1122334455667788` to linear-memory address `0x1_0000_0010`, reloads it, and
returns it through the late-linked function table.  A sentinel at `0x10`
proves that a truncating implementation cannot pass.

```
$ /tmp/opencode/test_mir_wasm wasm/memory64.wasm memory64
wrote wasm/memory64.wasm: 283 bytes
$ wasm-validate --enable-all wasm/memory64.wasm   # rc=0
$ wasm-objdump -x wasm/memory64.wasm
Import[2]:
 - memory[0] pages: initial=1 i64 <- env.memory
 - table[0] type=funcref initial=1 <- env.__indirect_function_table

$ python3 wasm/serve.py 8112 wasm plain
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --user-data-dir=/tmp/opencode/chrome-wasm-memory64c \
    --virtual-time-budget=15000 --enable-logging=stderr --log-level=0 \
    --dump-dom http://127.0.0.1:8112/memory64.html
generated module bytes: 283
WebAssembly.validate: true
memory bytes: 4295032832
table length before: 1
table length after: 2
patched table index: 1
high-address result: 0x1122334455667788
high-address memory: 0x1122334455667788
low-alias sentinel: 0x55aa55aa55aa55aa
RESULT: OK

$ DISPLAY=:99 firefox --headless --no-remote \
    --profile /tmp/opencode/firefox-wasm-memory64 --window-size 1280,1024 \
    --screenshot=/tmp/opencode/wasm-memory64-firefox.png \
    http://127.0.0.1:8112/memory64.html
*** You are running in headless mode.
```

Firefox's captured image is `wasm/evidence/memory64-firefox.png`; it shows the
same values and `RESULT: OK`.  Chromium's complete console/DOM output is
`wasm/evidence/memory64-chromium.txt`.  Native Linux gates after this change:
two bootstraps `Errs:0 Warns:1713`, verifier clean, suite `pass=30 fail=1`
(the known `t02_f64` backchain difference), and 17 native checks PASS with the
other platform checks SKIP (`wasm/evidence/native-gates-memory64.log`).

## Exception handling / exnref debugger payload (emitter DONE)

`MIR_AIWN_THROW(state,code)` is a vendored-MIR operation for the WASM target.
The generated module has tag section 13, tag type `(i64,i64)->void`, and every
generated function is wrapped in `try_table` with a `catch_ref` clause.  The
catch target's multivalue block type is `()->(i64,i64,exnref)`.  The handler
stores state/code at offsets 8/16, retains exnref in a typed local, and adds
`ref.is_null(exnref)` to its return so the browser test checks the reference
as well as the two payload words.  This is an emitter/debugger-unwind
substrate; the HolyC `throw`/`SysTry` and `AiwniosDbgCB` call sites are not yet
connected to it.

```
$ /tmp/opencode/test_mir_wasm wasm/eh.wasm eh
wrote wasm/eh.wasm: 340 bytes
$ wasm-validate --enable-all wasm/eh.wasm   # rc=0
$ wasm-objdump -x wasm/eh.wasm
Type[5]:
 - type[3] (i64, i64) -> nil
 - type[4] () -> (i64, i64, exnref)
Tag[1]:
 - tag[0] sig=3

$ DISPLAY=:99 chromium ... --dump-dom http://127.0.0.1:8112/eh.html
caught state+code+nonnull-exnref result: 0x123b
debugger WasmState pointer: 0x1234
HolyC exception code: 7
RESULT: OK
$ DISPLAY=:99 firefox --headless ... --screenshot=/tmp/opencode/wasm-eh-firefox.png \
    http://127.0.0.1:8112/eh.html
*** You are running in headless mode.
```

Firefox's `wasm/evidence/eh-firefox.png` shows the same `RESULT: OK`.
The legacy `try/catch` feature probe was replaced by a real
`try_table/catch_ref/exnref` probe and the whole feature matrix was rerun in
both browsers (`features-chromium.txt`, `features-firefox.png`).

## v128 small-memory builtins (DONE)

The MIR operations `MIR_AIWN_MEMCPY_SMALL`, `MEMSET_SMALL` and `MEMCMP_SMALL`
now emit v128 chunks plus 8/4/2/1-byte tails.  `memcpy` compares unsigned
64-bit addresses and chooses backward or forward copying for memmove safety;
`memcmp` accumulates vector XORs with `v128.or` and reduces with
`v128.any_true`.  No out-of-range chunk is emitted.  The test size 127 covers
seven 16-byte vectors and every scalar tail width.  A signed-LEB bug exposed
by the `0xa5` memset pattern was also fixed (negative i64 constants now use
arithmetic shifts and the correct `-1` termination condition).

```
$ /tmp/opencode/test_mir_wasm wasm/simd.wasm simd
wrote wasm/simd.wasm: 2679 bytes
$ wasm-validate --enable-all wasm/simd.wasm   # rc=0
$ DISPLAY=:99 chromium ... --dump-dom http://127.0.0.1:8112/simd.html
127-byte memcpy (7x v128 + 8/4/2/1 tails): true
127-byte backward-overlap memcpy: true
127-byte forward-overlap memcpy: true
127-byte v128 memset + tails: true
equal memcmp result: 0
different memcmp result: 1
RESULT: OK
```

Firefox 161 shows the same result in `wasm/evidence/simd-firefox.png`.
Native gates for the combined EH/SIMD change are green in
`wasm/evidence/native-gates-eh-simd.log`: two bootstraps `Errs:0 Warns:1713`,
verifier clean, suite `30/1`, 17 native checks PASS, other targets SKIP.

## Saved contexts + Worker/SAB `Yield()` cycling (DONE)

`MIR_AIWN_YIELD(state)` saves `AIWNYLD1`, the next dispatch pc, and every MIR
pseudo local into linear memory, then returns `MIR_WASM_YIELD_RESULT`
(`0x5949454c44`).  On entry, memory slot 32 selects a state; a matching magic
restores pc/locals, while normal completion clears the magic.  The shared
emitter variant uses memory64 shared limits `0x07` (min=max=1 in the probe).
This is a real generated-code `SetJmp`/`LongJmp` analogue, not a JS-only task
simulation.

`wasm/yield_worker.js` instantiates the MIR module in a Worker with shared
memory64, alternates two contexts, and counts calls with Atomics in a
SharedArrayBuffer.  Each task increments a MIR local, yields three times, then
returns 4.  A resumed local/pc is therefore required to pass.

```
$ /tmp/opencode/test_mir_wasm wasm/yield.wasm yield
wrote wasm/yield.wasm: 738 bytes
$ wasm-validate --enable-all wasm/yield.wasm   # rc=0
$ wasm-objdump -x wasm/yield.wasm
 - memory[0] pages: initial=1 max=1 shared i64 <- env.memory

$ python3 wasm/serve.py 8113 wasm isolated
$ DISPLAY=:99 chromium ... --virtual-time-budget=15000 --dump-dom \
    http://127.0.0.1:8113/yield.html
crossOriginIsolated: true
shared memory64 bytes: 65536
generated module bytes: 738
WebAssembly.validate: true
Yield sequence: 0:5949454c44 1:5949454c44 0:5949454c44 1:5949454c44 0:5949454c44 1:5949454c44 0:4 1:4
task invocation counts: 4,4
completed-state magic cleared: true
RESULT: OK

$ XDG_CACHE_HOME=/tmp/opencode/selenium-cache DISPLAY=:99 \
    /tmp/opencode/wasm-browser-venv/bin/python wasm/firefox_driver.py \
    http://127.0.0.1:8113/yield.html wasm/evidence/yield-firefox.png
# same sequence/counts, RESULT: OK
```

Firefox 161's verified screenshot is `wasm/evidence/yield-firefox.png`.
Selenium 4.54.0 is isolated in `/tmp/opencode/wasm-browser-venv`; the driver
script waits for asynchronous Workers instead of capturing an early screenshot.
Native gates are green (`native-gates-yield.log`): two `Errs:0 Warns:1713`
bootstraps, verifier clean, suite `30/1`, 17 native checks PASS.
`Src/Sched.HC` integration and full C runtime linking remain open.

## Feature survey

`WASM_FEATURES.md` documents all 18 proposals required by the brief, with
the exact section/type encodings, emcc flags, a browser version matrix and
an Aiwnios utility assessment (including GC rejection, EH/exnref + JSPI for
`Yield()`/debugger, and SIMD lowering targets in `c/backend.c` / vendored MIR).
Feature probes ran in Chromium 158 and Firefox 161 on `DISPLAY=:99`; results
are in `wasm/evidence/features-chromium.txt` and
`wasm/evidence/features-firefox.png`.

## Earlier full-runtime integration blocker (superseded)

At this checkpoint a fresh Emscripten build compiled and archived **all of
`backend_c`** (the HolyC lowering, MIR core, MIR level-2 mid-end and WASM
generator) plus `backend_cxx`, then stopped in the C runtime's stale bytecode
debugger branch:

```
$ export PATH=$PATH:/usr/lib/emscripten
$ emcmake cmake -S . -B build-wasm-next -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
$ emmake make -C build-wasm-next aiwnios -j8
[ 84%] Linking CXX static library libbackend_c.a
[ 86%] Built target backend_c
...
c/dbg.c:22:25: error: call to undeclared function 'AiwnBCDbgCurContext'
c/dbg.c:22:55: error: use of undeclared identifier 'ABCFrame'
```

Full log: `wasm/evidence/wasm-build-c-only.log`.  This must not be "fixed" by
linking the ABC interpreter or by a no-op debugger.  The next implementation
step is the C/HolyC `WasmState` contract: generated `AIWNIOS_SetJmp/LongJmp`
lowering (including return-twice semantics), a task-aware 33-word debugger
register snapshot, `TaskContextGetRIP/GetRBP`, and `TARGET_WASM` branches in
`Src/KDbg.HC`/`Src/Sched.HC`.  The MIR saved-state and EH payload primitives
above are proven, but that C/HolyC integration does not exist yet.  After it,
link will reach the remaining raw-address FFI/AOT paths (`LoadMainsWasm`,
`FFI_CALL_TOS_*` and table-index relocation), which are also not claimed done.

Native Linux gates after the C-only/MIR/cache changes are green in
`wasm/evidence/native-gates-wasm-runtime.log`: two bootstraps
`Errs:0 Warns:1713`, verifier clean, suite `30/1`, 17 native checks PASS.

## Return-twice contexts and task-aware debugger snapshots (standalone DONE)

The non-bytecode C/HolyC context contract is implemented without ABC:

- `c/backend.c` recognizes `AIWNIOS_SetJmp`, `AIWNIOS_LongJmp` and
  `TaskContextSetRIP` and emits the vendored-MIR operations
  `MIR_AIWN_SETJMP`, `MIR_AIWN_LONGJMP` and `MIR_AIWN_CONTEXT_SET_RIP`.
  SetJmp re-executes its result assignment on continuation (0 initially, 1
  after LongJmp). LongJmp selects the saved function/pc in memory slot 32 and
  returns `MIR_WASM_LONGJMP_RESULT` to the Worker/host rather than attempting
  to mutate a wasm stack across frames.
- `WasmState` stores magic, dispatch pc, late-link table function, frame base,
  return-twice value, frame top and MIR locals. `c/wasm_state.c` copies the
  first 33 words verbatim for `DebuggerClientStart`, and
  `DebuggerClientSetGreg` restores the first 24 words. Consequently the same
  buffer works with `TaskContextGetRIP/GetRBP` and `Src/KDbg.HC`; there is no
  fake x86 register snapshot. `CTask.context_save_area` is at byte 280 (24
  eight-byte fields plus the 11-word window/scroll group), not byte 272.
- `Src/KDbg.HC` uses these accessors under `TARGET_WASM`, including `G()`.
  `Src/Sched.HC` no longer writes native breakpoint instruction bytes through
  a wasm table index. `Src/FULL_PACKAGE.HC` propagates `TARGET_WASM`.
- Full Emscripten modules import the main module's **table64** (Emscripten's
  memory64 table has i64 indices), its mutable i64 `__stack_pointer`, and an
  immutable global containing their own table index. Dynamic allocas use the
  real downward-growing Emscripten stack and restore it at normal completion;
  saved contexts restore the selected task stack. Standalone probe modules
  retain their tiny private bump stack so they need no Emscripten imports.
- Late linking now completes inside `CL_Compile`, so returned function pointers
  are stable table indices rather than placeholder 1. `wasm/runtime_glue.js`
  records those indices; `Free(machine_code)` cannot accidentally treat one as
  a linear-memory allocation. MIR source buffers remain owned by the pending
  module slot and are replaced by the next compile.

The regression performs SetJmp -> Yield -> LongJmp -> resumed SetJmp and checks
pc/function/resume/frame fields and the debugger RIP/RBP positions. Commands:

```
$ cmake --build build-native --target backend_c -j8
$ g++ -std=c++20 -O2 -Ivendor/mir wasm/test_mir_wasm.cc \
    wasm/test_mir_wasm_wrap.cc build-native/c/libbackend_c.a \
    build-native/c/libbackend_cxx.a -ldl -lpthread \
    -o /tmp/opencode/test_mir_wasm
$ /tmp/opencode/test_mir_wasm wasm/setjmp.wasm setjmp
wrote wasm/setjmp.wasm: 1116 bytes
$ wasm-validate --enable-all wasm/setjmp.wasm   # rc=0
$ python3 wasm/serve.py 8113 wasm isolated
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --use-gl=swiftshader --user-data-dir=/tmp/opencode/chrome-wasm-setjmp-final \
    --virtual-time-budget=15000 --enable-logging=stderr --log-level=0 \
    --dump-dom http://127.0.0.1:8113/setjmp.html
crossOriginIsolated: true
generated module bytes: 1116
worker call 0: result=0x5949454c44 saved-pc=0x5
worker call 1: result=0x4c4f4e474a4d50 saved-pc=0x5
worker call 2: result=0xa saved-pc=0x5
WebAssembly.validate: true
SetJmp/Yield/LongJmp results: 5949454c44 -> 4c4f4e474a4d50 -> a
invocation count: 3
completed-state magic cleared: true
33-word debug layout (RIP,RBP): 1,100000 valid=true
RESULT: OK

$ XDG_CACHE_HOME=/tmp/opencode/selenium-cache DISPLAY=:99 \
    /tmp/opencode/wasm-browser-venv/bin/python wasm/firefox_driver.py \
    http://127.0.0.1:8113/setjmp.html wasm/evidence/setjmp-final-firefox.png
# identical values and RESULT: OK
```

Evidence: `setjmp-final-chromium.txt`, `setjmp-final-firefox.txt` and the
Firefox screenshot. The common-emitter rerun also passed late-link, >4-GiB
memory64, EH/exnref, SIMD and two-task Yield tests in Chromium
(`{late-link,memory64,eh,simd,yield}-final-chromium.txt`).

**Scope boundary:** this proves the generated-code context and register ABI,
not a completed HolyC `CBpt` debugging session. Statement debug polls and a
cross-function parent-continuation chain for deep `Caller()`/`TaskCaller()`
unwinding still have to be connected after the runtime bootstrap blocker below.
No breakpoint or unwinding success is claimed.

## Full runtime links; real bootstrap reaches MIR cleanup blocker

The complete non-bytecode Emscripten runtime now compiles and links. The build
also exports `__stack_pointer`, embeds `Src`, `Doc` and `PersonalMenu.DD`, and
uses `wasm/runtime_glue.js` for table64 late linking:

```
$ export PATH="$PATH:/usr/lib/emscripten"
$ emcmake cmake -S . -B build-wasm-next -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
$ emmake make -C build-wasm-next aiwnios -j8
[ 87%] Linking CXX executable /tmp/opencode/wasm-impl/aiwnios.html
em++: warning: MEMORY64 is deprecated (prefer the standard -m64 or --target=wasm64 flags).
em++: warning: running limited binaryen optimizations because DWARF info requested ...
[100%] Built target aiwnios
```

The wasm64 qsort callback types in `c/optpass.c`/`c/mem.c` were corrected.
The MIR emitter now covers scalar extensions/conversions/comparisons, compare
branches, `LADDR`/`JMPI`, linear-memory `BLOB_REF` data, and the uniform 16-arg
call ABI. Host C imports (including immediate table indices with their own C
signatures) go through `Module.aiwnFfiCall`; generated references retain direct
`call_indirect`. This moved the real bootstrap through thousands of late links
and into `StrPrint.HC`/`Job.HC`, rather than stopping at the earlier qsort,
unsupported-opcode, or generated-call signature failures.

The current concrete blocker is a memory-access trap in MIR level-2 cleanup:

```
$ python3 wasm/serve.py 8114 . isolated
$ DISPLAY=:99 chromium --headless=new --no-sandbox --disable-dev-shm-usage \
    --use-gl=swiftshader --user-data-dir=/tmp/opencode/chrome-wasm-runtime-final3 \
    --window-size=1280,1024 --virtual-time-budget=20000 \
    --enable-logging=stderr --log-level=0 \
    --dump-dom http://127.0.0.1:8114/wasm/runtime-bootstrap.html
ERR: WARN StrPrint.HC:141:0
ERR: WARN StrPrint.HC:142:0
ERR: WARN:Job.HC:96:0
REJECT: RuntimeError: memory access out of bounds
    at aiwnios.wasm.destroy_loop_tree (...:wasm-function[1317]:0xa2711)
    at aiwnios.wasm.generate_func_code (...:wasm-function[1271]:0x9521a)
    at aiwnios.wasm.MIR_gen (...:wasm-function[1270]:0x89e61)
    at aiwnios.wasm.compile_impl (...:wasm-function[998]:0x4f4ad)
    at aiwnios.wasm.CL_Compile (...:wasm-function[996]:0x45a6b)
    at aiwnios.wasm.OptPassFinal (...:wasm-function[719]:0x1f562)
    at aiwnios.wasm.Compile (...:wasm-function[557]:0x115d8)
    at aiwnios.wasm.BootAiwnios (...:wasm-function[357]:0x8a37)
RESULT: FAIL
```

Firefox 161 reaches the same `destroy_loop_tree` failure
(`runtime-final-firefox.txt` and `.png`). Complete logs:
`runtime-final-chromium.txt`, `wasm-build-final.log`. Thus full runtime **link
is done**, but a HolyC bootstrap/GUI run is not yet successful. The next work
is to determine whether earlier generated execution corrupted MIR's loop tree
or whether the level-2 cleanup itself has a wasm64 layout bug, then continue
with parent-frame unwinding and the debug-poll/`CBpt` test. No ABC path or
no-op debugger was substituted.

## Native gates for this checkpoint

Commands and complete output are in `native-final-{build,bootstraps,suite,checks,verifier}.log`:

```
$ cmake --build build-native --target aiwnios -j8
[100%] Built target aiwnios
$ timeout 10 ./aiwnios -db                 # twice
Errs:0 Warns:1713 Code:4D54C8 Size:592584  # both runs, rc=0
$ tests/run.sh
=== pass=30 fail=1                         # known t02_f64 Caller() backchain
$ for t in tests/check_*.sh; do "$t" || exit; done
# rc=0; native checks PASS, non-native checks SKIP
$ env AIWN_VERIFY_CODE=1 timeout 10 ./aiwnios -db
Errs:0 Warns:1713 Code:4D54C8 Size:592584
rc=0
```
