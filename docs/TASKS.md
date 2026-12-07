# Aiwnios Engineering Tasks & Roadmap

Structured task tracker replacing the legacy flat `task.md`. Every item lists concrete acceptance criteria and verification commands.

## Completed Milestones

### WebAssembly Core & Correctness
- [x] **Browser-safe WebGL presentation**: Use Emscripten's fixed-length JS views of shared WASM memory for WebGL uploads. The heap can still grow, and Emscripten refreshes its views after growth. SDL keeps its normal renderer selection; native builds are unchanged.
- [x] **Browser clipboard and disk I/O**: Deliver browser paste to HolyC only once the DOM clipboard event has supplied the text. Provide explicit toolbar paste and copy actions, and validate APAK imports before writing files. Run the [browser I/O cases](../tests/README.md#real-browser-wasm-smoke-tests) for a native clipboard round trip and gzip/raw disk round trips.
- [x] **WASM worker startup frame ownership**: Give each worker a private HolyC task before it executes any generated code. It previously borrowed Adam's live frame cursor during startup, causing intermittent out-of-bounds traps even without loading a game. Run `scripts/test-wasm.sh boot-stress` to exercise fresh boots and require rendered frames.
- [x] **WASM `try`/`catch` after atomic bitops (`LBtr`/`LBts`)** — Fixed `MIR_AIWN_ATOMIC_BIT` scratch register clobbering `setjmp_result_local` in `vendor/mir/mir-gen-wasm.c`. Unblocked `Varoom`, `Ctrl+M` (`DocMenu`), and `JobQue` on all cores.
- [x] **AOT slot table corruption** — Restricted `CL_AotSlotAdd` (`c/backend.c`) to `DK_RELOC`/`DK_SHORT` only; fixed AutoComplete title bar and shrank `HCRT2.BIN` by ~70 KB.
- [x] **Stale WASM workarounds removed** — Removed duplicate `\n` in `AiwnWasmQueueCommand` (`Src/FULL_PACKAGE.HC`) and `#ifndef TARGET_WASM` guard in `Community/blazeitfgt/BlazeItFgt.HC`.
- [x] **Headless Node.js WASM test harness** — Added `wasm/node_harness.js` (`--mount`, `--expect-file`, `--png`) + `scripts/test-wasm.sh` covering 12 acceptance tests (including `mp_threads`) with zero browser overhead.
- [x] **WASM multithreading & JIT correctness** — Added `tests/t/t_mp_threads.HC` (runs on both native & WASM), which uncovered and fixed three real WASM bugs: implemented `MIR_AIWN_ATOMIC_RMW` (`i64.atomic.rmw.*`) in `vendor/mir/mir-gen-wasm.c`, fixed JIT `try`/`catch` (`AIWNIOS_SetJmp`/`LongJmp`/`TaskContextSetRIP`) in `Src/AIWNIOS_PrsExp.HC`, and enabled per-task frame cells (`w.per_task_frames = w.runtime_stack`) for JIT modules in `vendor/mir/mir-gen-wasm.c`.
- [x] **WASM idle_factor, Chromium/Brave 158+ SAB, worker JIT linking & Emscripten proxy-draining PAUSE** — Fixed `idle_factor` accounting (`Src/WinMgr.HC`, `Src/MultiProc.HC`, `Src/Sched.HC`), raised cross-core wake limit to 128 (`wasm/runtime_glue.js`), copied `SharedArrayBuffer` slices before `new WebAssembly.Module(...)` for Chromium/Brave 158+ compatibility, added on-demand worker JIT linking (`AiwnWasmLinkWorkerJit` + per-thread cache in `c/wasm_state.c`), maintained 1000 Hz `cnts.jiffies` from `aiwn_clock_thread` (`c/main.c`), and drained Emscripten's main-thread proxy queue in `AiwnWasmPause()` (`c/aiwn_asm.h`, `c/wasm_state.c`) to prevent AB-BA deadlocks with worker syscalls.
- [x] **Cleaner native and WASM builds** — Fixed C23/comment/narrowing/return-type/enum/pointer-arith warnings in `c/tui.c`, `c/backend.c`, and `vendor/mir/`.

### WebAssembly Performance & Size
- [x] **SIMD memory and palette fast paths**: Avoid the overlap-direction branch for fixed-size WASM copies, reduce vector comparisons without scratch locals, and expand repeated RGBA palettes sixteen pixels at a time. See [measurements and edge-case checks](WASM_SIMD_PERFORMANCE.md).
- [x] **Faster runtime JIT dispatch**: Use bounded WASM jump tables for branch-heavy JIT bodies, preserve continuation PCs, and reclaim emitter scratch. See [the JIT timings](WASM_JIT_PERFORMANCE.md).
- [x] **MIR backend compartmentalized**: Keep one translation unit for fast private helpers; separate the compile lifecycle, IR lowering, code generation, ABI support and WASM-specific paths under `c/backend/`.
- [x] **Browser WASM hotspot baseline**: Separate cold boot, JIT, Talons map init and rasterization. Keep the comparison and next optimization candidates in [WASM performance](WASM_PERFORMANCE.md).

- [x] **Timer-driven epoch break polling** — Replaced loop-backedge spin-counter latch with 50 ms clock-thread + Ctrl+Alt+C/X shared atomic byte poll (`c/main.c`, `c/backend.c`, `wasm/runtime_glue.js`).
- [x] **Fast WASM FFI trampoline** — Direct WASM-to-WASM dispatch, 4 KB direct-indexed C-import table (`aiwn_cimport_fast`), zero-copy args, and direct C dispatch for math/call naked imports (`c/wasm_state.c`).
- [x] **Slim WASM + gzipped assets** — Replaced `-g` with `--profiling-funcs`, removed `--embed-file`, and switched to `HCRT2.BIN.gz` + `assets.pack.gz`. `aiwnios.wasm`: **69 MB → 1.7 MB**; total site payload: **85 MB → 26.8 MB**.
- [x] **Silence missing optional assets** — Added the root `God/` vocabulary directory to `assets.pack.gz` (`wasm/pack_assets.py`) and exposed `Src`/`God` on the native test T: drive, so `GodInit("/God/Vocab.DD*")` and `#include "Headers.HH"` resolve instead of printing non-fatal `File not found` diagnostics.

### Codebase Refactoring & Native Performance
- [x] **Correctness fixes** — Fixed x86_64 atomic RMW encoding (`mir-gen-x86_64.c`), `IC_SIGN_I64(0)` & frame param addressing (`c/backend.c`), hash removal (`c/hash.cc`), `DelDir` UB (`c/fs.c`), slab OOB (`c/mem.c`), LTO signature mismatch (`c/tui.c`), socket/parser safety (`c/socket.c`, `c/parser.c`).
- [x] **Native `setjmp`/`longjmp` context missing RBX** — `asm/swapctxX86.s` and `asm/swapctxWIN.s` saved R11 but not callee-saved RBX. Cranelift keeps live values in RBX across `AIWNIOS_SetJmp`, so after a worker-task `throw` the resumed frame saw a clobbered RBX (corrupt return value, then a hang in `JobResGet`). RBX now uses the free context slot 8; `t_mp_threads.HC` prints `MP_THREADS_PASS` on both native MIR and Cranelift.
- [x] **MIR compiler speedup** — Generation-stamped `used_label_p` (`vendor/mir/mir.cc`) and `memset`/50%-load hash reset (`vendor/mir/mir-gen.cc`): native bootstrap **2.61s → 2.26s (-13.4%)**.
- [x] **Platform backend separation** — Split `c/multic.c` and `c/dbg.c` platform code into `c/platform/*.inc`.
- [x] **Strict C++17 MIR & legacy pass removal** — Stripped MIR's legacy GVN, copy-propagation, DSE, SSA-DCE, and LICM passes (`vendor/mir/mir-gen.cc`) so the Abseil aegraph mid-end is unconditional; removed `-fpermissive` and `AIWN_MIR_C_ONLY` from `c/CMakeLists.txt` and added explicit C++17 casts across `vendor/mir/`. Verified full-LTO Clang+mold and GCC builds for both MIR and Cranelift.
- [x] **Multi-platform dual-backend CI & platform `#ifdef` audit** — Updated `.github/workflows/ci.yml` to run actual bootstrap/JIT/multicore/WASM tests for both `MIR` and `CRANELIFT` across `x86_64-linux` (GNU & Clang), `x86_64-mingw-w64` (Wine), `x86_64-freebsd`, `aarch64-linux`, `aarch64-darwin`, `riscv64-linux` (`qemu-riscv64`), and `wasm64-unknown-unknown` (pinned Emscripten 7.0.1 + Node.js 26). Restricted `AIWN_BACKEND=CRANELIFT` rejection in `CMakeLists.txt` strictly to OpenBSD/NetBSD W^X; fixed `WriteProtectMemCpy` UB & FreeBSD `GetAvailRegion32` (`c/mem.c`), FreeBSD headers & dead x86-in-aarch64 code (`c/dbg.c`, `c/multic.c`), `OptPassFinal` `SetWriteNP` + `AIWN_CLEAR_CACHE` (`c/cl_bridge/runtime.inc`), and Cranelift macOS/Win64 `CallConv` + `mimalloc` guards (`cranelift_backend/`). Rewrote `DEVMAN.md` and updated `README.MD`.
- [x] **Repo hygiene, vendored Abseil trim & docs cleanup** — Compartmentalized `scripts/`, removed obsolete `docs/archive/`, trimmed `vendor/abseil/` from 16 MB → 3.9 MB (removed `time`/`cctz`, `random`, `log`, `debugging`, `synchronization`, `flags`, `status`, `crc`, `profiling`, `cleanup`, `cord`, tests/benchmarks, and stubbed no-op `hashtablez_sampler.h`), cleaned binary artifacts, and updated `.gitignore`.
- [x] **MIR codegen hotspot optimization** — Memoized single-predecessor `get_def` with a generation-stamped dense `[bb * stride + reg]` fast path, added `_MIR_insn_out_mask` / `_MIR_insn_op_out_p` fast-path operand iterators, added `_MIR_new_temp_func_reg` to bypass `get_ctx_str`/`name2rdn_tab` for internal SSA temps, reused `eg_scratch` buffers across `mir_aiwn_egraph` invocations, and switched `assign` to `std::sort`. Reduced native `-db` bootstrap by **-23.5% instructions** (29.13B → 22.28B), **-23.0% cycles** (15.79B → 12.15B), and **-39.3% branch misses**.
- [x] **Native `-a` bounds checker reinstated (MIR + Cranelift)** — Replaced the flaky `< 2 GiB` bitmap in `c/mem.c` with a 1 GiB relocatable virtual arena + 128 MiB ASan-style 1-byte-per-8-byte shadow map (`0` = redzone, `1..7` = exact tail bytes, `8` = valid granule, `0xFD` = freed/UAF), moved shadow updates inside `arena_lock` to fix multicore races, and added inline fast-path instrumentation (`AiwnBoundsFail` cold path) to both MIR (`c/backend/values.inc`) and Cranelift (`cranelift_backend/src/lib.rs`). Verified byte-exact tail OOB, cross-granule OOB, UAF, and 16-core `t_mp_threads.HC` via `tests/t/t_bounds_check.HC` on both backends.

### Native Ports & Games
- [x] **Talons render and cleanup stalls** — Make the foreground task the only owner of the changing scene and raster, bound the terrain scan near steep angles, and keep map construction parallel on disjoint rows. Use the [Talons stress driver](../tests/README.md#gui-suites-headless-xvfb) to verify frame progress, accepted arrows, and Escape; report startup failures separately.
- [x] **Display-free Talons regression** — Test real JIT gameplay on the SDL dummy driver. Verify keys, signed attitude, live frames, terrain raster, restart, and exit. `scripts/test-native.sh --talons-self-test` also verifies failure detection with staged faults.
- [x] **Apple Silicon build backport** — Restore the arm64 build, Mach-O linking, Darwin-specific context handling and MAP_JIT write protection. Verified cross-linking against SDK 14.5 with and without LTO.
- [x] **Native Apple Silicon runtime gate** — Verified natively on `macos-15` CI for both MIR and Cranelift (bootstrap `-db`, JIT smoke, multicore `t_mp_threads.HC`, and headless `--talons`), after fixing non-x86_64 MIR varargs ABI, AArch64 `aiwn_out_memcpy_small`/`memcmp_small` encodings, and Cranelift's 48-bit `IC_I64` `known_addr` gate.
- [x] **Integrate Linux RV64 into this branch** — Merge the MIR and Cranelift changes from the project archive into the active tree without introducing another backend. Use `scripts/test-riscv64.sh --backend MIR --talons` and the same command with `--backend CRANELIFT` to verify the two executables separately.
- [x] **Presented-pixel and stock application workload gates**: Test exact 640×480 RGB output before and after a palette change, a real DolDoc edit/save/repaint, Collision animation, an embedded transformed sprite in ElephantWalk, and file/compression/DolDoc/Sort utilities. See [workload commands](../tests/README.md#stock-workloads-and-presented-pixels).
- [x] **RV64 MIR corrupted inline fills**: Small constant `MemSet` used a 32-bit LUI/ADDI recipe for 64-bit patterns. Emit signed 12-bit digits and guard the result with both byte-level tests and the presented-pixel oracle.
- [x] **Shared guest lifecycle**: Talons and the new workloads use one drive-staging and process-management core, including stock startup/menu documents.
- [x] **MIR F64 bitcast spill reload & sprite rotation**: Split `MIR_AIWN_BITCAST` into typed `MIR_AIWN_I2D_BITS` and `MIR_AIWN_D2I_BITS` so spilled F64/I64 bitcasts reload with matching register classes across all MIR targets.
- [x] **Multicore Talons & forward movement**: Restored multicore `CoreAPTalonsTask` / `MPDrawIt` / `MPCtrl` / `AnimateTask` in `Demo/Games/Talons.HC` while preserving safety guards, fixing the forward-movement regression where a non-`extern` forward-declared `AnimateStep` was never called in JIT mode. Extended `tests/gui/talons_headless.py` to assert `x/y/z` forward movement and support `--video x11`.
- [x] **Win64 GCC LTO & Apple Silicon W^X hardening**: Fixed Win64 MinGW GCC LTO `_Unwind_SjLj_Resume` undefined reference (`CMakeLists.txt`), and initialized `is_write_protected = -1` in `c/platform/mem_posix.inc` so every Apple Silicon thread synchronizes hardware APRR state on its first `SetWriteNP()`.
- [x] **GUI (Xvfb) & Browser (Chromium 137+, Firefox 153+) CI**: Added `tests/workload/varoom.HC`, `varoom` cases in `tests/workload/run.py` and `tests/workload/run_browser.py`, Xvfb GUI tests (`--talons --workloads`) and Playwright browser CI (Chromium + Firefox) in `.github/workflows/ci.yml` and `scripts/ci-local.sh`.

---

## Backlog / Next Opportunities

- [x] **Native Cranelift dispatch**: Benchmark dense switch jump tables against the original backend and native MIR. See [measurements](CRANELIFT_PERFORMANCE.md).
- [x] **Standalone Cranelift WASM emission**: Export and execute optimized HolyC CLIF functions without MIR. Verify switch and loop semantics, and reject unsupported guest pointers.
- [x] **Load Cranelift WASM into Aiwnios**: Link selected functions via the existing memory64/table64 ABI. Verify shared memory, host FFI, suspending calls and worker replay in Chromium.
- [x] **Cranelift browser backend**: Implemented symbolic data/function relocations, single-module AOT bundling (`AIWN_HCRT_BACKEND=CRANELIFT`, 6.8 MB raw / 2.1 MB gzipped vs MIR's 14.8 MB / 3.9 MB, 1.25×–10.8× faster AOT kernel workloads), full context/exception ABI (`try_table`/`catch_ref`, per-task downward-growing frame cells, `AIWNIOS_SetJmp`/`AIWNIOS_LongJmp`, `TaskContextSetRIP`), and `wasm64-unknown-unknown` Emscripten JIT (`AIWN_WASM_BACKEND=CRANELIFT`). MIR remains the default in `scripts/build-wasm.sh` for fast dev rebuilds; see [Cranelift WASM performance](CRANELIFT_PERFORMANCE.md#full-kernel--in-browser-wasm-backend).

- [x] **Platform `#ifdef` isolation (`c/mem.c`, `c/dbg.c`, `cranelift_backend/src/arch.rs`)**
  - Split `c/mem.c` into `c/platform/mem_{wasm,bsd_wx,win32,posix}.inc` and `c/dbg.c` into `c/platform/dbg_{posix,win32,wasm}.inc`.
  - Hoisted `NOP_STUB_BYTES`, `ASM_WRAPPER_PROLOGUE`/`EPILOGUE`, `asm_body_len_without_ret`, `configure_pinned_gprs`, and `is_saveable_pin_reg` from `cranelift_backend/src/lib.rs` into `cranelift_backend/src/arch.rs`.
- [x] **Decouple `c/cl_bridge_generated.h` from `cranelift_backend/build.rs`**
  - Gated `cbindgen` regeneration behind `AIWN_UPDATE_CL_BRIDGE=1` so normal `cargo build` / `cargo test` runs never mutate the C source tree.
- [x] **Strip dead `USE_BYTECODE` / `TARGET_BYTECODE` `#ifdef`s**
  - Removed `c/aiwn_bytecode.h`, `USE_BYTECODE` CMake option/guards (`CMakeLists.txt`, `c/`), and `TARGET_BYTECODE` guards across `Src/`.
- [ ] **Optional slim asset pack (`assets-lite.pack.gz`)**
  - `Community/TOOM` (27 MB raw) and `Src/ACDefs.DATA` (26 MB raw) account for ~90% of `assets.pack.gz`.
  - Support lazy-fetching large optional assets (`TOOM`, `ACDefs.DATA`) on first access or offering a `--lite` pack flag for instant web boot (<5 MB total).
- [ ] **WASM binary further shrinking (`wasm-opt -Oz` / `-Os`)**
  - Benchmark `wasm-opt -Os` on `aiwnios.wasm` and the bundled `HCRT2.BIN` WASM module while preserving `CallerRep`/`Prof` function names.
- [ ] **Native CI / unit test expansion**
  - Add standalone native regression runner in `scripts/test-native.sh` that runs `tests/check_*.sh` without requiring an external stock `aiwnios` tree.
- [ ] **WASM 16-core `CoreAPTalonsTask` browser stall**
  - Single-core WASM (`--threads 0`) and native 16-core Xvfb both pass Talons, while 16-core browser WASM stalls inside `CoreAPTalonsTask` / `MPDrawIt` synchronization.
- [ ] **Firefox 159+ IDBFS `disk` reload timeout**
  - `tests/workload/run_browser.py --cases disk` passes on Chromium 158, while Firefox 159 times out at 60s during the 16-worker IDBFS page reload.

---

## Verification Checklist (Before Committing Changes)

1. `./scripts/build-wasm.sh && ./scripts/test-wasm.sh` — All 12 Node.js cases (including `mp_threads`) pass with `fatals=0`.
2. `./scripts/test-native.sh` — Native MIR bootstrap prints `Errs:0`, JIT smoke test prints `SMOKE_OK:42`, and `t_mp_threads.HC` prints `MP_THREADS_PASS`.
3. `git status` — No stray binaries (`aiwnios`, `*.wasm`, `HCRT2.BIN`, `*.log`, `*.png`).
