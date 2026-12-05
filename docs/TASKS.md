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
- [x] **Repo hygiene & developer ergonomics** — Compartmentalized `scripts/`, organized `docs/` + `docs/archive/`, cleaned binary artifacts, updated `.gitignore`, initialized clean git repo.

### Native Ports & Games
- [x] **Talons render and cleanup stalls** — Make the foreground task the only owner of the changing scene and raster, bound the terrain scan near steep angles, and keep map construction parallel on disjoint rows. Use the [Talons stress driver](../tests/README.md#gui-suites-headless-xvfb) to verify frame progress, accepted arrows, and Escape; report startup failures separately.
- [x] **Display-free Talons regression** — Test real JIT gameplay on the SDL dummy driver. Verify keys, signed attitude, live frames, terrain raster, restart, and exit. `scripts/test-native.sh --talons-self-test` also verifies failure detection with staged faults.
- [x] **Apple Silicon build backport** — Restore the arm64 build, Mach-O linking, Darwin-specific context handling and MAP_JIT write protection. Verified cross-linking against SDK 14.5 with and without LTO.
- [ ] **Native Apple Silicon runtime gate** — Run the documented bootstrap and mutable-global JIT smoke on physical macOS, then exercise the GUI. A cross-link does not verify thread wakeups or JIT execution.
- [x] **Integrate Linux RV64 into this branch** — Merge the MIR and Cranelift changes from the project archive into the active tree without introducing another backend. Use `scripts/test-riscv64.sh --backend MIR --talons` and the same command with `--backend CRANELIFT` to verify the two executables separately.
- [x] **Presented-pixel and stock application workload gates**: Test exact 640×480 RGB output before and after a palette change, a real DolDoc edit/save/repaint, Collision animation, an embedded transformed sprite in ElephantWalk, and file/compression/DolDoc/Sort utilities. See [workload commands](../tests/README.md#stock-workloads-and-presented-pixels).
- [x] **RV64 MIR corrupted inline fills**: Small constant `MemSet` used a 32-bit LUI/ADDI recipe for 64-bit patterns. Emit signed 12-bit digits and guard the result with both byte-level tests and the presented-pixel oracle.
- [x] **Shared guest lifecycle**: Talons and the new workloads use one drive-staging and process-management core, including stock startup/menu documents.

---

## Backlog / Next Opportunities

- [x] **Native Cranelift dispatch**: Benchmark dense switch jump tables against the original backend and native MIR. See [measurements](CRANELIFT_PERFORMANCE.md).
- [x] **Standalone Cranelift WASM emission**: Export and execute optimized HolyC CLIF functions without MIR. Verify switch and loop semantics, and reject unsupported guest pointers.
- [x] **Load Cranelift WASM into Aiwnios**: Link selected functions via the existing memory64/table64 ABI. Verify shared memory, host FFI, suspending calls and worker replay in Chromium.
- [x] **Cranelift browser backend**: Implemented symbolic data/function relocations, single-module AOT bundling (`AIWN_HCRT_BACKEND=CRANELIFT`, 6.8 MB raw / 2.1 MB gzipped vs MIR's 14.8 MB / 3.9 MB, 1.25×–10.8× faster AOT kernel workloads), full context/exception ABI (`try_table`/`catch_ref`, per-task downward-growing frame cells, `AIWNIOS_SetJmp`/`AIWNIOS_LongJmp`, `TaskContextSetRIP`), and `wasm64-unknown-unknown` Emscripten JIT (`AIWN_WASM_BACKEND=CRANELIFT`). MIR remains the default in `scripts/build-wasm.sh` for fast dev rebuilds; see [Cranelift WASM performance](CRANELIFT_PERFORMANCE.md#full-kernel--in-browser-wasm-backend).

- [ ] **Optional slim asset pack (`assets-lite.pack.gz`)**
  - `Community/TOOM` (27 MB raw) and `Src/ACDefs.DATA` (26 MB raw) account for ~90% of `assets.pack.gz`.
  - Support lazy-fetching large optional assets (`TOOM`, `ACDefs.DATA`) on first access or offering a `--lite` pack flag for instant web boot (<5 MB total).
- [ ] **WASM binary further shrinking (`wasm-opt -Oz` / `-Os`)**
  - Benchmark `wasm-opt -Os` on `aiwnios.wasm` and the bundled `HCRT2.BIN` WASM module while preserving `CallerRep`/`Prof` function names.
- [ ] **Native CI / unit test expansion**
  - Add standalone native regression runner in `scripts/test-native.sh` that runs `tests/check_*.sh` without requiring an external stock `aiwnios` tree.

---

## Verification Checklist (Before Committing Changes)

1. `./scripts/build-wasm.sh && ./scripts/test-wasm.sh` — All 12 Node.js cases (including `mp_threads`) pass with `fatals=0`.
2. `./scripts/test-native.sh` — Native MIR bootstrap prints `Errs:0`, JIT smoke test prints `SMOKE_OK:42`, and `t_mp_threads.HC` prints `MP_THREADS_PASS`.
3. `git status` — No stray binaries (`aiwnios`, `*.wasm`, `HCRT2.BIN`, `*.log`, `*.png`).
