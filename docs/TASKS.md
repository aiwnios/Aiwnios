# Aiwnios Engineering Tasks & Roadmap

## Tinkwanios compatibility

- [x] Add `firstsize`, `ClassCpy`, `ZeroClass` and packed bitfield members to the self-hosted HolyC compiler/runtime. Run the [compiler fixtures](../tests/compat/tinkwanios/README.md) in native CI.
- [ ] Port missing desktop assets and APIs before running the full interactive `OSTestSuite.HC`.

## RV64 floating-point JIT ABI

On Aiwnios `221e17f` with AIR `e16f96a`, the GNU RV64/QEMU ABI
fixture returned `1.00` from `WeightF` instead of `287.25`. The caller
already used the floating-point ABI; the borrowed HolyC JIT body had no
C `cur_fun`, and the handoff only supplied a declared return type for AOT.
Retaining the JIT signature selects the floating-point return register
without changing the ABI of top-level expression thunks. The fixture
checks zero, nine, and seventeen F64 arguments (including GPR fallback
and a stack argument). It uses the boot image's resolved symbols rather
than re-including `KernelA.HH` and shadowing `ExitAiwnios`.

## JVM verification snapshot

15 December 2026, Linux x86-64, Aiwnios `9642121`, pinned AIR
`962e4e18`, Bazel 9.3.3 on JDK 21, desktop on JDK 27.0.1.1.
[Build and run the checks](BUILD_AND_TEST.md#verify-each-layer).

| Check | Result | Scope |
| --- | --- | --- |
| Desktop JAR and `--self-test` | 3,943/3,943 startup records | The supported prefix completes before x64 opcode metadata. The JVM does not rebuild the image. |
| Export audit | 416/416 public; 1,696/1,745 total | Of 49 unbound entries, 45 lack an emitted method, 3 need a binding and 1 needs a callback ABI. Registration does not exercise each function. |
| Serial JVM GUI harness | 4/4 with one guest CPU | Collision, Talons and Varoom return to the shell. The shell reports 137 (devices), 139 (VFS), 143 (sound/task lifecycle) and 51 (expression). |
| Extended stock Varoom | Clean exit with one and two guest CPUs | Each run warmed up for 4 s and played for 12 s, returned to the shell with 51, then exited with code 0. No modifications to the game. |
| Selected native tests | 4/4 | `asm_sf_arg_warn_test`, `native_bounds_check_test`, `native_mp_threads_test` and `native_smoke_test`. |

The sound case also passed with two guest CPUs. Other GUI attempts hit
launch or first-frame timeouts. The successful serial run and extended
Varoom runs do not establish repeatability for the full multicore suite
or completion of every game.

- [x] **Mixed live/AOT frames** (`dec697a`): projected
  [`FileRead`](JVM_PORT.md#pass-a-live-local-to-projected-fileread)
  can write the size to a live local. On `9ca2ee7` this case stopped
  after 137 instead of reaching 139.
- [x] **Managed task lifecycle** (`9642121`): calls from projected
  `Noise` and `Sweep` go through the [desktop scheduler](JVM_PORT.md#run-and-retire-a-task).
  The sound fixture checks completion, cancel and nested teardown.
- [ ] **Full JVM suite:** on `9ca2ee7`, 3/8 Bazel targets passed
  (one cached). The HolyC suite matched 30/31 cases; `Scheduler.HC` failed.
  The other failing targets were `desktop_links_test`, `hcrt_exports_test`,
  `symbol_callbacks_test` and `job_queue_test`. This is a historical
  baseline, not a result for `9642121`.
- [ ] **Long-term JVM `AIWNIOS_SetJmp` / `AIWNIOS_LongJmp` support:**
  structured HolyC `try`/`catch` already works via JVM exception regions,
  but raw `AIWNIOS_SetJmp`/`AIWNIOS_LongJmp` (non-local jumps / coroutine
  context capture across arbitrary JVM frames) needs a long-term design
  (e.g. continuation/exception-unwinding or state-machine lowering).

A later [unified CI run](https://github.com/aiwnios/Aiwnios/actions/runs/49558900706)
at `cac8ce6` with AIR `f0690c0` passed the JVM desktop job (four Xvfb
workloads) and the Wasm64 job (including zRun, the F64 array regression
and browser tests). This is not a result for the full JVM Bazel suite
or the remaining native platform lanes.

The milestones below record earlier checkpoints. Their counts, limitations
and retired backend names reflect those builds.

## Completed Milestones

### December 2026 Overhaul (Pure C11, AIR Backends, Ports, PGO, TCO & Verification)
- [x] **Pure C11 runtime & Cranelift/Abseil/Rust removal:** Dropped `cranelift_backend/`, `vendor/abseil/`, Rust toolchain, and `c/hash.cc` (`-305,176` lines), replacing the hash table with pure-C11 two-level slab `c/hash.c`. Consolidated `c/` headers/sources (`c/runtime.c`, `c/aiwn_ui.h`, `c/aiwn_arch.h` compiler-predefined macros replacing `c/generated.h.in`, `-17` files / `-990` net lines), burned down 8 `-Wno-*` flags, bounded FS paths, enabled Linux `io_uring`, and reached `clang-tidy: 0 issues (23 files)`.
- [x] **3-tier AIR JIT, e-graph/Apter-64 scheduler, PGO, universal TCO & SoTA sorting:** Added multi-arch T0->T1->T2 JIT tiering (`vendor/air/include/air/tier.h`, `c/backend/tier.inc`), e-graph equality saturation + Apter-64 pre-RA scheduling (`vendor/air`), end-to-end 3-phase basic-block PGO (`AIWN_PGO=1 ./scripts/build-native.sh`: `1,404/1,404` AOT functions matched, `6.15B` cumulative block executions, `-26.5%` self-hosted `Cmp` time, `-27.4%` Xvfb 6-workload GUI time, `0` pixel diff), universal AIR tail-call optimization (`block_tco.h` self-recursion -> loop across all targets + native sibling tail jumps across x64 SysV/Win64, ARM64, RV64, s390x, `CallStkGrow`, `Demo/StkGrow.HC`, `//tests:native_tco_test`), and custom deterministic stable hybrid Powersort + Driftsort + E2K-prioritized branchless Fluxsort/Quadsort (`c/aiwn_sort.h`, `vendor/air/include/air/sort.h`, `Src/QSort.HC`).
- [x] **Audit & Verification Hardening (Waves 1–4 / Audit Wave C):** Decoupled AIR's own TLA+ (`AirTierPgo.tla`), Z3 SMT + exhaustive sorting proofs (`verify_sort.c`, `verify_sort_z3.py`), and concurrent ASan+UBSan+TSan Tier/PGO harness (`mc_air_tier_pgo.c`) into `vendor/air/`; extended `specs/check_constants.py` across all 4 Aiwnios TLA+ specs + `tests/mc/mc_holyc_real.c` (fixing stale `TASKf_*`/`JOB*`/`SEMA_*` indices); added `t1 != t2` `AIR_SWITCH` enumeration in `mc_air_real.c`, `s390x` big-endian bitop consistency (`mc_s390x_bitops.c`), TSan coverage in `scripts/verify-models.sh`, and SHA-256 verification on pinned `tla2tools.jar` (`v1.8.0`).
- [x] **`HCRT2.DBG.Z` debug-info overhaul & automated verifier:** Fixed 6 root-cause bugs (`CAlloc` zero-init clearing uninitialized line-offset garbage in 1,157 native / 998 WASM functions, `MemCpy` offset math, `DbgInfoRead` 596 KB boot leak, `WasmDbgInfoFix` `FL:file,line` formatting, `CallerRep` live `GetRBP`, s390x big-endian `Compress.HC`) and wired `tests/check_dbg_info.py` (`//tests:native_dbg_info_test` + WASM static validation) across Bazel, native/RV64/Win64/Haiku scripts, and CI.
- [x] **Haiku R1/beta6 x86-64 port & cached KVM VM CI:** Added native Haiku OS support (W^X dual `clone_area`, `%fs:0` TLS slots 30/31 via `AIWN_CAP_TLS_FS_SEGMENT`, `dbg_haiku.inc`, `multic_haiku.inc`, `mem_haiku.inc`) and wired cached QEMU+KVM Haiku VM testing into `scripts/ci-local.sh haiku` and `.github/workflows/ci.yml` (`vmactions/haiku-vm@v1`). Verified full bootstrap, `MP_THREADS_PASS (mp_cnt=4)`, 6 Tinkwanios fixtures, `-a` bounds check, `check_dbg_info.py` static + live, and Talons headless on Haiku R1/beta6 KVM.
- [x] **IBM Z (`s390x`) port & E2K debugger/bounds:** Added big-endian ELF s390x AIR backend + inline asm/pins + `swapctxS390X.s` + `AsmS390X.HC`/`UAsmS390X.HC` (verified live under `qemu-s390x`), removed dead `UAsmWasm.HC`, and added E2K signal-based debugger hooks and bounds-check backtraces.
- [x] **Real Windows 11 hardware fixes, BSD W^X B-trees & per-core affinity:** Fixed Win64 missing 4 KiB stack-guard probe (`__chkstk` in `vendor/air/include/air/x64_layout.h`, fixing `CrossCoreTryCatch` 0/10 -> 10/10 on real Windows 11), fixed `NtCreateTimer2` flag `EX_TIMER_HIGH_RESOLUTION = 0x4` (replacing `0x20000000` which failed with `0xc00000f2`, verified sub-ms QPC `__SleepHP(100 us)` med 524 us), dropped `winmm`, upgraded OpenBSD/NetBSD W^X lookup to seqlock L1 MRU + dual order-8 B-trees, and added `aiwn_pin_thread_affinity(int core)` across Linux (`sched_getaffinity`-aware), FreeBSD, NetBSD, and Windows.
- [x] **Formal model checking, JVM port consolidation & WASM declutter:** Added 5 real TLA+ TLC2 specs + deterministic schedule explorer + C11 ASan/UBSan/LSan harnesses + real-code AIR/C/HolyC verifiers (`2.62M` CFGs, `33.66M` mem64 pairs, `scripts/ci-local.sh mc` + `model-check` CI job), moved standalone JVM files under `ports/jvm/` with headless Xvfb `jvm_games.sh` CI wiring, decluttered 90 obsolete files from `wasm/`, and overhauled `README.MD` and architecture docs.
- [x] **Native CPU affinity snapshot, F64 C-import FFI/AOT fixes, Xvfb isolation & Varoom stability:** Snapshotted process-wide allowed CPU IDs before `SpawnCore` (`c/main.c`, `c/multic.c`, `c/platform/multic_*.inc`) fixing GUI `mp_cnt == 1` and affinity inheritance; replaced `c/backend/block_lower.inc`'s hardcoded math allowlist with O(1) tracked `CL_IsFFIThunk` / `CL_FunNodeFlags` dispatch fixing F64 C-imports (`ASin`, `ACos`, `ATan`, `Exp`, `Ln`, `Log2`, `Log10`, `Round`, `Floor`, `Ceil`) and Varoom 3D road/horizon rendering; preserved `_intern` fallback `HTT_EXPORT_SYS_SYM` exports (`c/loader.c`, `Src/KLoadARM.HC`) so AOT `extern` calls never jump to opcodes; forced GUI tests & PGO training under `xvfb-run` unless `AIWN_HEADED=1`; and added `tests/t/t_math_f64.HC` (`//tests:native_math_f64_test`) plus 16-frame Varoom road/flicker/GUI `mp_cnt` checks (`tests/workload/run.py`).

### JVM backend
- [x] **Reduce checked guest borrows:** Matrix, raster and keyboard guards validate extents without constructing views; retained ranges use one bounded borrow. NUL scans check the live lease per batch and use FFM bulk copies. Verify with `shared_heap.py`, `test_guest_strings.py`, and `test_hcrt_exports.py` in `tests/backend/jvm`.
- [x] **Link direct JVM global reads:** The live compiler binds unambiguous relocated scalar loads to checked readers, never their values. Pointer loads keep the dynamic lookup. Verify bytecode, repeated reads, ownership and invalidation with `tests/backend/jvm/test_hcrt_exports.py` (default suite).
- [x] **Executable JAR GUI workloads:** `scripts/ci-local.sh gui-jvm` runs the desktop via the common workload runner, testing real X11 input, animation, Escape and a responsive guest prompt.
- [x] **Build-time HCRT JVM image sink:** Capture typed functions and symbol edges from the original `Cmp` build and emit supported closures through AIR. The default JVM image build consumes the result without extracting source snippets. Native-only output stays unchanged; verify with `tests/backend/jvm/test_hcrt_image.py`.
- [x] **Reserve environment primitives:** Classify the complete HCRT inventory, exclude tracked host/hardware entries from source emission, and link only supported, ABI-checked host services. Keep portable wrappers in original HolyC.
- [x] **Checked JVM heap imports:** Link original AOT destructors and size walkers to `Free`/`MSize` using exact live application allocations. Verify scope, slot reuse and native parity with `test_hcrt_exports.py --automatic` and `test_symbol_roundtrip.py`.
- [x] **Unified DataHeap & kernel/host memory domains (GuestArena removed):** Removed `GuestArena` and synthetic `0x3a...` `DataHeap.Linear` offsets; projected `BoundedLinks` modules (`DocNew`, `DocDel`, `ChkDollarBufSize`, `DocRst`) now run directly on checked `DataHeap` with transactional rollback. Added `DataHeap.Domain` (`principal`, `sharedApplication`, `Grant`, `enterJob`) isolating application allocations from foreign domains, kernel/boot storage, and raw `NativeMemory` host paths. Verified via `test_desktop_links.py`, `test_job_queue.py`, `test_hcrt_exports.py --automatic`, `test_symbol_roundtrip.py`, and `test_symbol_callbacks.py`.
- [x] **Stand-alone DolDoc reset on JVM:** Compile stock `DocRst` and the file-highlight dependency chain from HolyC. Reset an existing current-task document with a real `CAlloc`-backed linked text entry and verify cleanup, cursor, selection, layout and filename highlighting against native. The normal recalc path after reset supports an empty ring; arbitrary rich editing remains open.
- [x] **Unified checked-DataHeap HcrtKernel image, `Net*` sockets, hardware/CPU primitives, `Uf()` disassembler, `WinMgr`, Bazel JVM targets & multi-arch HolyC suite (1,703/1,745 bound; 416/416 public; 0 unbound AIR methods):** Added [jvm_kernel_image.inc](../c/backend/jvm_kernel_image.inc) (`air_jvm_lower_heap_frame`, `PAUSE`/`NOP` lowering), [GuestNet.java](../runtime/jvm/aiwnios/runtime/GuestNet.java) (all 20 `Net*` TCP/UDP/DNS/Poll primitives on `java.net`/`java.nio.channels`), [JvmDisassembler.java](../runtime/jvm/aiwnios/runtime/JvmDisassembler.java) (JDK 24 `ClassFile` API backing `Uf()`), hardware/CPU-context bindings + `WinMgr` headless/desktop support in [PromptHost.java](../runtime/jvm/boot/prompt/PromptHost.java) and [HcrtGraphics.java](../runtime/jvm/boot/HcrtGraphics.java), local-variable `F64`↔`I64` bitcast lowering in [CirLoopLowering.java](../runtime/jvm/boot/loop/CirLoopLowering.java), Bazel JVM targets (`//:aiwnios_jvm_jar`, `//:aiwnios_jvm_audit`, `//:aiwnios_jvm_run`, `//tests/backend/jvm:all_tests`), and the ported multi-architecture HolyC differential suite [test_holyc_suite.py](../tests/backend/jvm/test_holyc_suite.py) (30/30 `tests/t/*.HC` matched native + DNS/UDP/TCP/`Uf()`/`WinMgr`). `audit-jvm-exports.py` reports **1,703/1,745 bound** (**416/416 public (100%)**, **0 `hardware-or-cpu-context`**, **0 `variadic-abi`**, **0 `class-only-needs-binding`**, **625/625 AIR methods bound**); all **8/8** Bazel JVM test suites pass.
- [x] **Widen automatic JVM linking:** Support pointer-return lifetimes, guest globals, callbacks and varargs in compiled HCRT closures, with native differential checks. Grow actual promptly callable coverage, not just class counts.
- [x] **Stock HolyC CPU0 job queue on JVM:** `JobQue`, `JobResScan`, and `JobResGet` use generated guest methods; Adam executes the original `JobRunOne` from `ScanMsg`. The focused `tests/backend/jvm/test_job_queue.py` oracle checks native parity, FIFO, auto-free, stale handles, callback ABI, and failure recovery. Supports `I64(U8*)`, CPU0, and no auxiliary argument. Secondary CPUs and other callback shapes remain open.
- [ ] **Self-host the JVM image:** Rebuild the startup image from sources with the JVM-resident compiler, using the same semantic checks. The current initial compiler pass uses native Aiwnios offline only.
- [x] **Live JVM directory changes and terminal branches:** Check `Cd`, `DirCur`, `__DIR__` in nested includes, and prune unreachable CIR before JVM emission. Native/JVM control-flow and directory regression probes run through the prompt export suite. Stock launchers can reach their next unsupported symbols; `#exe`, other missing HCRT symbols and full game completion remain open.
- [x] **Bounded pages for guest allocations:** Live guest allocations can share backing pages; exported host views keep independent lifetimes or validate their original allocation at use. Verify concurrent ownership, stale views, storage and sprite oracles, and Talons native replay before changing lifetime policy.
- [x] [Open a standalone formatted DolDoc on the JVM](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_STARTUP_PROBE.md#open-a-formatted-doldoc-in-the-live-jvm-window): original guest parsing, layout and RGB rendering checked against native; exact-file read-only mapping with inert links. Rich media and full graphical editing remain open.
- [x] [Java video and input platform host](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_VIDEO_HOST.md): the generated guest presenter matches the shared Wasm/SDL surface pixel-for-pixel, and the original keyboard and mouse callbacks run through its managed event queue. Full guest desktop startup remains separate.
- [x] Run the [ordered HCRT font and compiler-table initializers](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_STARTUP_PROBE.md#font-and-compiler-tables-on-the-live-boot-task) on Adam’s live task, with native second-task parity. The [first compiler calls](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_STARTUP_PROBE.md#execute-the-first-compiler-initialization-calls) now populate 15 definitions and four operator maps on Adam; The original CMiscInit now builds the live type/keyword hash table and startup reaches 3,936 records. The original keyboard hook and next mutex now run through record 3,938; the Wasm SDL mouse rules and original callback are verified through record 3,943.
- [x] **Bounded JVM data-heap host prototype**: Preserve the ordinary 64-bit CMemUnused layout, MSize rounding and CAlloc zero-fill for explicitly registered heap handles. Compare self-hosted HolyC JVM output against the native allocator using [the focused oracle](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_DATA_HEAP.md). The [registered guest-task route](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_DATA_HEAP.md) also matches native allocator results for valid CTask arguments. Full HCRT boot and native CTask objects remain separate.
- [x] **JVM task heap descriptors**: Match native x86-64 Linux `HeapCtrlInit(NULL, task, 0/1)` in generated JVM calls with [a native layout oracle](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_DATA_HEAP.md#empty-task-heap-controls). The code descriptor is non-executable; complete TaskInit and code allocation remain open.
- [x] **Managed JVM StrNew**: Copy only bounded live guest strings, match native HolyC byte results, and allocate on the registered destination task heap. See [StrNew verification](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_DATA_HEAP.md#managed-strnew).
- [x] [JVM HCRT startup probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_STARTUP_PROBE.md): verify 614 ordered x64 HCRT startup statements on the JVM, including the boot-task allocation, static-data relocations, shared table state, and SetGs/SetFs bindings. TaskInit and full boot remain open.
- [x] **Second HolyC task on JVM**: schedule one real child after ordered HCRT TaskInit using unchanged HolyC queue methods and scoped Java-host dispatch; compare against native Spawn/Yield. Native context switching and full boot remain open.
- [x] [TaskInit dependency census and queue differential](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_TASKINIT.md): validate its four original HolyC queue prerequisites on JVM and identify the first unbound heap import without stubbing TaskInit.
- [x] **HCRT TaskInit dispatch linkage**: capture the real record 615 thunk; verify its direct JVM import and live relocation loads in the [linkage-only oracle](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HCRT_JVM_STARTUP_PROBE.md#linkage-only-check-of-record-615). This test does not run the TaskInit body.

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
- [x] **V8-targeted AIR WASM codegen, `wasm-opt` HCRT pipeline & `CirOrderEnsure` fix** — Unblocked `AIR_SWITCH` inside `structured_loops()` (`vendor/air/src/wasm.c`), added direct AOT `call`, sound `memarg.offset` folding (`AIR_FRAME_ADDR` / `< 1024`) + dead `AIR_ADD` elision, fused compare+branch, and enabled `TYPED_LOCALS`, `VALUE_ARGS`, and `air_global_ssa` on WASM (`c/cl_bridge/ir.inc`, `c/backend/block_lower.inc`); salvaged intra-function Binaryen `wasm-opt` passes in `wasm/extract_bundle.py`, `wasm/build.sh`, and `wasm/opt_bundle.sh`; and fixed `CirOrderEnsure`/`CirOrderRebuild` capacity preservation (`Src/CompilerA.HH`, fixing `zrun` and native `BlazeItFgt.HC` compile). Results: WASM bundle **15.1 MB → 4.44 MB (-70.6%)**, `HCRT2.BIN.gz` **4.03 MB → 789 KiB (5.0x)**, `$GrHLine`/`$GrVLine` **80+ → 0** extra `i64` locals, `BenchRaster(100)` **0.039s**, `BenchHV(25)` **0.025s**; verified **16/16** Node WASM tests, **5/5** Chromium 159 workload tests, **12/12** AIR WASM/switch/loop tests, and **10/10** Bazel native tests.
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
- [x] **Parser/CIR locality, L1d C hash table, direct symbol import, NUMA+mimalloc allocator & E2K prologue/epilogue coalescing** — Apterized CIR around 256-node L2-friendly slabs with O(N) `CIR_RebuildOrder()`, flat `cir_arity_lut`, `Lex.HC`/`PrsStmt.HC`/`PrsVar.HC` lookup tables & inline bit-tests; replaced `absl::flat_hash_map` in `c/hash.cc` with 32 B cache-line slots, SWAR string hashing, `define_bloom[32]`, and lazy `CLexer.cur_kw` + `PrsPrimCache`; eliminated FFI callbacks in `ImportSymbolsToHolyCDirect` and duplicate `__PrsBindCSymbol` thunks; added per-NUMA-node `SYS_mbind` slabs, 16-entry `mem_size_class` LUT, and single-thread bypass in `c/mem.c`; gated `air_valid` under `AIWN_VERIFY_CODE`; and added E2K Packet-0 prologue fusion + `AIR_RET` `ldd LINK`/`movtd %ctpr3` hoisting + scheduler scratch reuse (`vendor/air/src/e2k*.c`). Verified on E8C2 (`5,842 ms` `-fwhole` LTO bootstrap vs `7,500 ms` baseline = **-22.1%**, `20 ms` warm startup, **27/27** AIR tests, **1,643-fn** `test_aot_text.sh`, `ssa_oracle.HC`, kernels) and native x86_64 (**10/10** Bazel AIR tests). See [E2K Pipeline Optimizations](E2K_PIPELINE_OPTIMIZATIONS.md).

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

- [x] **AIR sole-backend cutover (MIR & Cranelift retired):**
  - **Standalone AIR**: The portable IR, analysis, allocation, and encoders live in the pinned `vendor/air` submodule across `x86_64` (SysV & Win64), `aarch64`, `riscv64`, `e2k`, `s390x`, `wasm64`, and JVM. HolyC lowering, symbol binding, runtime hooks, and executable memory stay in Aiwnios (`c/backend/`).
  - **Implemented (x86-64)**: Full CIR -> typed block IR (`vendor/air/include/air/block_ir.h`, `c/backend/block_lower.inc`), separated x86-64 ABI/regalloc/layout/fixups (`vendor/air/include/air/x64_layout.h`), and pure x86-64 byte encoder (`vendor/air/include/air/emitters/x86_64.h`, MIT provenance in `vendor/air/include/air/emitters/LICENSE.mir`). Added `AIWN_BLOCK_STRICT=1` fail-on-fallback mode and independent 105-check suite (`tests/backend/test_block_backend.HC`).
  - **Verified on Linux x86-64 (zero fallbacks under `AIWN_BLOCK_STRICT=1`)**: Full `-db` bootstrap (`0.700s` vs `3.040s` MIR@`1ae4421`, **4.34x faster**; `Code:4D28B8 Size:58C9A5`, **6.2% smaller code**), `tests/backend/block_slice.HC`, `tests/backend/test_block_backend.HC` (`pass=105 fail=0`), `t_mp_threads.HC` (`mp_cnt=16`), `-a` `t_bounds_check.HC`, `Talons` headless (`roll`/`pitch`/`banked`), `utilities` (`0.113s` vs `0.166s`), steady-state loops (`FibIter` 1.28x faster, `DotLoop` 1.23x faster), Frama-C WP (`./scripts/prove-backend.sh`: **283/283** obligations proved across 15 pure functions including constant folding & algebraic identities, 0 timeouts), and libFuzzer ASan/UBSan/LSan (`tests/fuzz/fuzz_block_backend.c`, >500k runs across SysV + Win64, 0 findings).
  - **Linux AArch64 and RV64** share the typed IR and use target register allocation, procedure-call conventions, frame records, and position-relative fixups. `AIWN_BLOCK_STRICT=1` verified bootstrap, mixed register and stack arguments, narrow atomics, bounds checks, 16-core execution, and all six unchanged workloads under QEMU. The RV64 runner also checks AOT aggregate initializer relocations with nonzero symbol addends.
  - **Linux AArch64 and RV64 runtime** use direct instruction operands, frame-relative accesses, floating-point register allocation, and register-resident scalar locals in eligible leaf loops. Matched GCC 14.2 Release builds with LTO disabled and QEMU 7.2.22 reduced the median RV64 integer kernel from 28.385 to 3.984 ms and F64 from 56.948 to 35.938 ms. AArch64 integer fell from 16.550 to 5.118 ms and F64 from 56.106 to 41.092 ms. Each median uses five alternating processes with five warm checksum-verified samples per process.
  - Talons frame intervals improved on both targets in three alternating QEMU trials. Raster pixel checks and utilities passed, with higher end-to-end wall times on both targets. Swapping executables and boot images localized the utilities slowdown (and QEMU AArch64 `compile_init_ms` variance) to QEMU SMC TB invalidations when contiguous AOT code and writable globals in `HCRT2.BIN` share a 4 KB page.
  - **4 KiB AOT code/data page separation**: Added `AOTSwitchSection` (`Src/AsmLib.HC`, `Src/KernelA.HH`, `Src/PrsStmt.HC`, `Src/PrsVar.HC`, `Src/CMain.HC`) and 4 KiB `bfh->data` alignment in `c/loader.c` so AOT executable code and writable globals/statics never share a 4 KiB page. Eliminated QEMU SMC TB-invalidation storms (AArch64 `translated_TBs`: **400,557 → 41,524 (-9.6×)**; AArch64 Talons `compile_init_ms`: **220 → 110–116 ms**; RV64 Talons `compile_init_ms`: **648–663 → 137–140 ms**).
  - **Shared AIR & target optimizations (on top of `b9e1d40`)**: Added bounded empty-block forwarding and pure single-var jump threading (`vendor/air/include/air/block_ir.h`, zero block renumbering/code duplication, preserving `AIR_LADDR`/`AIR_JMPI`), incoming register argument-home elimination on AArch64/RV64 (`vendor/air/include/air/risc64_layout.h`), AArch64 `ADD`/`SUB`/`CMP` immediate, 64-bit bitmask `AND`/`ORR`/`EOR` immediate, single-use `MSUB`, branchless `CSEL`/`FCSEL`, single-use `AIR_ICMP`+`AIR_JNZ` compare-and-branch fusion on AArch64 and RV64 (`vendor/air/include/air/emitters/risc64.h`, `vendor/air/include/air/risc64_layout.h`), and RV64 `LUI+ADDI` 32-bit immediate materialization. Reduced AArch64 Talons `draw_p50` to **28.41–28.72 ms** (vs `33.87–35.52 ms` `b9e1d40`, `35.83–35.93 ms` MIR) and `frame_p50` to **39.35–39.89 ms** (vs `62.36–65.85 ms` `b9e1d40`, `67.48–67.68 ms` MIR), reduced RV64 Talons `draw_p50` to **35.44–36.21 ms** and `first_frame_s` to **5.06–5.14 s**, and verified Win64 MinGW under Wine (`-db` bootstrap `Errs:0`, `test_block_backend.HC` `pass=105 fail=0`, `test_shared_optimizer.HC` `failures=0`).
  - **RV64 call-heavy AIR**: Reuses the shared non-escaping scalar frame-slot analysis for eligible loops with calls. The RV64 ABI keeps those slots in callee-saved registers. Small signed constant remainders use native `REM`, and equality tests retain AIR’s divisibility rewrite. The strict RISC regression suite covers integer and floating slots across calls, an escaping frame address mutated by a callee, and signed remainder edge cases.
  - **Bootstrap-only AIR optimization profile**: `bazel build --config=air-bootstrap //:hcrt` enables strict AIR and the CFG/loop analysis, LICM, global slot SSA and bounded same-module inlining during the native bootstrap. The usual JIT pipeline and later application AOT compiles skip these passes. Runtime smoke tests verify the boundary with the environment knobs set.
  - **Shared AIR CFG facts**: Compute immediate dominators in one reverse-postorder sweep over forward edges, then check that every omitted edge returns to a dominator. Compute natural-loop membership and identify unique entry predecessors. The analysis is limited to 64 blocks and declines irreducible or unsupported control flow. RISC frame promotion keeps its lexical heuristic on the JIT path and if bootstrap CFG facts are unavailable.
  - **Experimental LICM** (`AIWN_BLOCK_LICM=1` with AIR): Hoist at most one nontrapping integer expression per eligible function. Reuse an existing loop entry, including a conditional entry when all operations can be speculated. The result crosses blocks through a virtual slot. Frame loads require a proven disjoint, initialized slot with no loop writes or escaping frame address. Level 1 excludes calls and division. Both levels exclude arbitrary loads, floating-point, and pinned or raw-assembly functions. Level 2 (`AIWN_BLOCK_LICM=2`) attempts up to four hoists, tracks narrow frame loads and overlapping stores by byte range, and admits virtual-slot expressions in loops with calls. Level 3 is AOT-only during the `-b` bootstrap build: it may hoist initialized private frame loads across audited read-only host imports with verified runtime bindings. Unresolved, indirect, or other calls still block frame loads. Verify with `bazel test --config=air-bootstrap //tests:air_cfg_test //tests:native_air_bootstrap_test //tests:native_air_licm_test`. Off by default.
  - **Experimental global AIR SSA** (`AIWN_BLOCK_SSA=1`): Assign function-wide definitions to virtual slots and proven disjoint, call-free scalar frame slots. Place pruned phis at joins and loop headers, propagate equal constants across edges, and remove dead virtual stores. Unresolved phis use the existing slot representation at emission. There is no global register allocation. The pass is bounded to 64 blocks and 512 AIR values, and skips indirect entries and unsupported control flow.
  - **Experimental native AOT inlining** (`AIWN_BLOCK_AOT_INLINE=1` with AIR): Inline one bounded integer leaf per caller, only a direct short call to an already-emitted definition in the same root module. Verify the exact symbol object and code offset again before finishing the module. Imports, indirect and forward calls are left alone. If a target is redefined after being inlined, reject the module rather than emit stale code; rebuild with the flag off in that case. No JIT address caching. Set `AIWN_BLOCK_AOT_INLINE=2` to try multiple tiny calls before SSA and LICM. It visits only original call sites, up to 16 splices and 48 additional AIR values per caller, then does one bounded late integer-strength-reduction revisit after SSA/LICM. Both modes are bootstrap-only and off by default.
  - **Completed cutover**: Native AArch64, RV64, E2K, s390x, and Wasm64 emitters were unified under `vendor/air`, and both MIR and Cranelift were retired from the repository.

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

## Future SoTA Roadmap

Longer-term architectural upgrades identified for future phases (tracked here rather than rushed):

1. **Unified SSA Register Allocator (`regalloc2`-style)**: Replace separate `x64_layout.h`, `risc64_layout.h`, and `s390x_layout.h` allocators with one shared linear-scan + SSA live-range splitting `AirRegAlloc` (covering GPR + FPR `AirVar`s, loop-weighted spill costs from `block_counts`, call-clobber splitting, and `s390x` `AirVar` promotion).
2. **TPDE-style Single-Sweep Tier-0 Backend**: Adopt a 2-pass SSA single-sweep ISel+RA+Encode path for AIR `tier.c` Tier-0 to minimize interactive prompt and boot JIT compile latency while reserving E-Graph + scheduling for Tier-2.
3. **Function-Wide Acyclic E-Graph (`aegraph`)**: Replace `sched.c`'s per-window E-Graph scratch with a function-wide Cranelift-style acyclic e-graph mid-end unifying GVN, algebraic simplification, and LICM in one pass.
4. **WASM 3.0 `return_call` / `return_call_indirect` & Relaxed SIMD**: Emit native Wasm 3.0 tail-call instructions for general mutual tail calls in `vendor/air/src/wasm.c` and relaxed SIMD (`f64x2.relaxed_madd`, `i8x16.relaxed_swizzle`) for `Gr*` rasterizers and games.
5. **Target ISA Extension Dispatch**: Feature-detect via `getauxval(AT_HWCAP)` / `riscv_hwprobe`: RV64 `Zba`/`Zbb`/`Zbs` (`sh1add`..`sh3add`, `clz`/`ctz`/`ror`, `bset`/`bclr`/`bext`), ARM64 `FEAT_MOPS` (`CPY*`/`SET*`) + `FEAT_CSSC`, `s390x` z15/z16 VXE vectorization, and Linux x86_64 PKU (`WRPKRU`) userspace W^X switching.
6. **Stateless Weak-Memory Model Checking (GenMC RC11) & Differential IR Fuzzing**: Wire `genmc` RC11/IMM verification into CI for `tier.c`, `pgo.c`, `mem_bsd_wx.inc`, and `multic_posix.inc`, plus differential IR fuzzing (native vs interpreter/WASM oracle) across `sched.c` and all 7 AIR backends.
7. **Async-Signal-Safe Profiler (`Src/Profiler.HC`)**: Capture raw PC/FP samples into a lock-free ring buffer inside the C `SIGPROF` handler and symbolize/aggregate in HolyC strictly outside async-signal context.

---

## Verification Checklist (Before Committing Changes)

1. `./scripts/build-wasm.sh && ./scripts/test-wasm.sh` — All 12 Node.js cases (including `mp_threads`) pass with `fatals=0`.
2. `./scripts/test-native.sh` — Native AIR bootstrap prints `Errs:0`, JIT smoke test prints `SMOKE_OK:42`, and `t_mp_threads.HC` prints `MP_THREADS_PASS`.
3. `./scripts/verify-models.sh --real-only` — Constant cross-checks, real-code ASan+UBSan+TSan harnesses, and AIR Tier/PGO/Sort proofs pass.
4. `git status` — No stray binaries (`aiwnios`, `*.wasm`, `HCRT2.BIN`, `*.log`, `*.png`).

- [x] Run the original TaskInit prefix through both heaps, queues, and the task hash table on the JVM.
- [x] Run the unchanged TaskInit method under a Java test host and compare three native directory scenarios.
- [x] Run actual HCRT record 615 on the JVM against the same boot task and counters created by earlier records.

- [x] Differentially tokenize live plain HolyC source with the original lexer on a JVM; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HOLYC_JVM_LEXER.md).

- [x] Differentially run original HolyC CIR arena and constant folder on JVM; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HOLYC_JVM_CIR_FOLD.md).

- [x] Differentially parse and fold fresh plain HolyC expressions in a JVM-only runtime; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HOLYC_JVM_EXPRESSIONS.md).

- [x] Compile and late-link fresh multi-function HolyC word modules with locals and loops entirely in a running JVM in the bounded probe; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HOLYC_JVM_LIVE_COMPILER.md).

- [x] Publish typed live JVM program symbols, resolve deferred imports, and retire handles; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/JVM_PROGRAM_LINKER.md).

- JVM virtual boot disk: the AIR-emitted host I/O oracle exercises real guest drive records and mounted directories through `BlkDevsInitAll`, `DskChg`, `HomeSet` and `Cd`. Full `KMain` and shell verification remain separate.



* Live JVM compiler: indexed `I64 *` / `U8 *` reads and writes to a caller's
  scoped guest data heap are covered by native differential tests; local array
  declarations remain open. Source-declared classes/unions with scalar fields
  now use the original HolyC member parser and pass a native oracle including
  unaligned fields, record-array indexing and union overlap. By-value
  aggregates and array members remain open.
- [x] Run the original JVM HolyC terminal session with compiler-error recovery after KMain; see [historical probe](https://github.com/aiwnios/Aiwnios/blob/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs/HOLYC_JVM_PROMPT.md).
* Live JVM compiler: explicitly bound word-ABI extern functions can call
  separately compiled HolyC modules or embedder methods. Verified independent
  bindings of identical source, signature mismatch, unload and rebinding;
  native symbol lookup/data imports are not bound.
* Live JVM compiler: actual typed I64/F64 parameters, results, locals, branches,
  direct calls and explicit imports, with 17 bit-exact native AIR comparisons
  including NaN and signed zero.
* Live JVM compiler: typed F64 loads/stores through checked guest heap and
  frame memory. Verified 11 bit-for-bit native AIR comparisons via typed
  pointer aliases and separate JVM direct local/field array indexing.
  Direct native F64 array indexing in the reference compiler remains a
  separate parity issue.


* Live JVM compiler: signed/unsigned narrow integers and Bool use the verified
  HolyC word carrier plus explicit width/signedness at storage boundaries.
  49 native differential results cover overflow, casts and unsigned arithmetic.
