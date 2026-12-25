# Aiwnios Architecture: From TempleOS Prompts to Native Silicon

> *"Nature uses only the longest threads to weave her patterns, so each small piece of her fabric reveals the organization of the entire tapestry."* — Richard Feynman (and any systems engineer who has stared at a register allocator spilling inside a 60 FPS rasterizer loop)

If you crack open a TempleOS `HCRT2.BIN` image or type `SquarePlus(7);` at the Aiwnios prompt, a small miracle of modern compiler plumbing happens in a few dozen microseconds—without LLVM, without Rust, without a single line of C++, and without emulating x86 instructions.

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime written in strict GNU C11 (with minimal target assembly for stack-frame switches and thread-local storage), powered by [**AIR**](../vendor/air/docs/ARCHITECTURE.md) (*Aiwnios Intermediate Representation*). During build time, a C seed compiles `Src/` into a target-specific `HCRT2.BIN` kernel image (with an optional AIR→LLVM IR Full-LTO build route for native ELF targets). At runtime, the resident self-hosted HolyC compiler compiles every prompt expression, `#include`, DolDoc script, and game on demand against that live image—targeting five native ISAs (`x86-64`, `AArch64`, `RV64GC`, `Elbrus E2K`, `IBM Z s390x`), WebAssembly (`wasm64`), and the JVM.

---

## 1. The Beamline: End-to-End Compiler and Runtime

Every compiler is fundamentally a particle accelerator for syntax: you inject raw ASCII text at one end, smash away high-level illusions in stages, and steer tight machine-code packets into executable memory at the other. Here is the Aiwnios beamline:

```text
  ┌────────────────────┐      ┌──────────────────────────────┐
  │ C Seed Parser      │      │ Self-Hosted HolyC Compiler   │
  │ (c/parser.c)       │      │ (Src/AIWNIOS_CodeGen.HC)     │
  └─────────┬──────────┘      └──────────────┬───────────────┘
            │                                │ c/direct_handoff.c (zero copy)
            └───────────────┬────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ Apter-Tree CIR Arena (c/cir.h, c/cir.c)                  │
  │  • 256-node (~22.5 KiB) L2-resident slabs, stable CIRNode*│
  │  • Reverse execution order, tombstone deletion           │
  │  • Preserves HolyC types, scaling & CIR_VALUE_ARG_BIAS   │
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ Middle-End & 3-Tier AIR JIT (c/backend/block_lower.inc,  │
  │                              c/backend/tier.inc)         │
  │  • T0 (Baseline) -> T1 (lean flags + SLP + FAST list,    │
  │    live PGO counters) -> T2 (PGO/unroll passes + LICM;   │
  │    EGRAPH sched on non-x86, FAST on x86-64)              │
  │  • Optional T3 (AIWN_TIER3=1): remat + graph regalloc    │
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ AIR Code Generators (vendor/air)                         │
  │  x86-64 │ AArch64 │ RV64GC │ E2K VLIW │ s390x │ Wasm64 │ JVM
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ GNU C11 Host Runtime (c/ & c/platform/)                  │
  │  32B SWAR Hash │ Powersort+Fluxsort │ io_uring │ NT VFS  │
  │  NtCreateTimer2 │ NUMA+ASan Shadow │ BSD W^X B-Trees     │
  └──────────────────────────────────────────────────────────┘
```

Notice the symmetry at the top: whether the input is parsed by the bootstrap C seed (`c/parser.c`) or by HolyC's own self-hosted compiler (`Src/AIWNIOS_CodeGen.HC` via `__HC_DirectHandoff` in `c/direct_handoff.c`), both frontends speak the exact same memory-layout-verified intermediate representation (**CIR**, enforced by `_Static_assert`s in `c/hc_ir_mirror.h` and `c/aiwn_backend.h`). No per-node FFI calls, no serialization round-trip.

---

## 2. Apter-Tree CIR: Keep the Nodes in L2, Not Scattered Across the Galaxy (`c/cir.h`)

A textbook compiler loves allocating every AST or IR node with individual `malloc()` calls, spraying 88-byte structs across four gigabytes of virtual memory like cosmic rays. That is a wonderful way to spend 40% of your compile time stalled on DRAM latency.

Inspired by Arthur Whitney / Stevan Apter's cache-conscious array designs, **CIR** replaces pointer-chased `CRPN` trees with **256-node contiguous slabs** (`CIR_CHUNK_SZ = 256`, `CIR_CHUNK_BITS = 8`, ~22 KiB per chunk):

- **95%+ of functions live inside `chunk[0]` alone:** `cir_node(a, i)` predicts `a->nchunk == 1` and resolves `&a->chunk[0]->node[i]` in one base+index add—zero shift/mask indirection and zero pointer chasing.
- **Chunks never reallocate or move:** Appending new optimization nodes allocates fresh chunks into `CIRChunk **chunk`, so `CIRNode*` pointers held across passes remain valid forever. Deleted nodes simply become tombstones.
- **Hot 20-byte leading navigation header:** `idx`, `order_pos`, `op`, `next`, and `prev` sit right at offset `0` of `CIRNode`, packing traversal state into one cache line while warm links (`fwd`, `arg1`, `arg2`, `callee`) and payload unions sit cleanly behind them.
- **HolyC semantics preserved:** Because the frontend resolves struct member offsets, pointer scaling (`p[i]` on `I64*` scales by 8), big-endian `s390x` union windows, and value-argument declaration IDs (`CIR_VALUE_ARG_BIAS = 129`, `CIR_VALUE_ARG_LIMIT = 64`), AIR backends never have to re-parse HolyC's type system.

---

## 3. Three-Tier AIR JIT, E-Graph Saturation, Apter-64 & PGO

Interactive TempleOS sessions pose a classic split-personality workload. At the prompt, you compile thousands of tiny one-line expressions that run once and vanish; spending 5 milliseconds optimizing a line that executes in 20 nanoseconds is pure theater. Meanwhile, inside *Talons*, *Varoom*, or a software 3D rasterizer, a handful of hot loops run millions of iterations at 60 FPS; running unoptimized baseline code there burns frame budget.

Aiwnios resolves this tension with AIR's multi-architecture **three-tier JIT (+ optional Tier 3)** (`vendor/air/include/air/tier.h`, wired through `c/backend/tier.inc` across `x86-64` SysV/Win64, `AArch64`, `RV64GC`, and `s390x`; E2K uses `c/backend/e2k_publish.inc` with its own AOT/JIT policy):

```text
  Caller ──▶ Immutable RX Entry Stub (tail-jumps via te->target)
                     │
                     ├── T0 (Baseline): fast direct emit, decrements call counter
                     │         │ (t0 = 4 for loop fns, 16 otherwise -> CAS on te->state)
                     │         ▼
                     ├── T1 (Warm): lean x64 flags (CMOV_COST | SHARED_EPILOGUE |
                     │         │    CALL_AFFINITY | STRICT_ALIAS | VECTOR_AA |
                     │         │    REMAT | VAR_HOME_REUSE), zero-alloc stack-bitset
                     │         │    SSA (<=32 slots), capped SLP (4 packs / 64-op win),
                     │         │    FAST schedule (E2K pre-RA OFF), live PGO counters
                     │         │ (t1 = t0/2 = 8 for loop fns, t0*8 otherwise -> CAS)
                     │         ▼
                     ├── T2 (Peak): measured/synthesized PGO block_counts[] +
                     │         │    1-slab wide SSA (<=128 slots) + LICM + full SLP
                     │         │    (16 packs + FMA) + counted-loop VPlan +
                     │         │    CFG_THREAD | VECTOR_SSA | ICACHE_LAYOUT |
                     │         │    GLOBAL_REGALLOC + FAST schedule (zero counters)
                     │         │ (opt-in AIWN_TIER3=1)
                     │         ▼
                     └── T3 (Turbo): EGRAPH saturation + 32-pack SLP + opt-in
                                     graph-coloring regalloc & CFG jump threading
```

Three invariants keep this fast and crash-proof under 16-core contention:

1. **100% W^X immutable code pages:** Executable memory is never patched in place after publication, except the x86-64 Tier-0 entry stub whose 8-byte direct `jmp rel32` is atomically patched with a freshly compiled Tier-2 body; all other promotions compile a fresh buffer and atomically swap the single RW heap dispatch pointer `te->target`.
2. **Wait-free multi-core promotion:** An atomic CAS on `te->state` (`T0 -> COMPILING_T1 -> T1 -> COMPILING_T2 -> T2`) guarantees that exactly one core compiles each tier-up while every other core keeps executing the current tier without blocking. Once Tier 2 lands, the cloned IR snapshot is freed and the function runs forever with zero profiling counter overhead.
3. **Clean task teardown:** Every `AirTierEntry` is tracked against its owning `CHeapCtrl` (`c/backend/tier.inc`) so `HeapCtrlDel` waits cleanly for any in-flight promotion and reclaims all snapshots and PGO arrays without mutating `CHeapCtrl`'s HolyC ABI.

### Inside the Pre-RA Collider: E-Graph + Apter-64 + Wide-Op AA (`vendor/air/src/sched.c`)

Conventional instruction schedulers suffer from a frustrating conservation law: they can only *permute* the operations you handed them. If HolyC computed `(((a + b) + c) + d)`, a list scheduler stares at a 3-cycle serial chain and shrugs.

Cross-arch non-LTO profiling showed that `AIR_SCHED_MODE_FAST` beats `AIR_SCHED_MODE_EGRAPH` on both compile latency and runtime across T1 and T2 on OoO/RISC targets, while E2K skips pre-RA scheduling entirely in favor of its post-RA VLIW scheduler (`e2k_sched.c`). `AIR_SCHED_MODE_EGRAPH` is reserved for explicit Tier 3 (`AIWN_TIER3=1`), optimized AOT, or `AIWN_AIR_SCHED=3`, and runs **bounded e-graph equality saturation** over each scheduling region before placing a single instruction:
- **Hashconsed GVN/CSE** with constant-right commutative canonicalization (`a + b` and `b + a` collapse into the same equivalence class).
- **Algebraic identities & power-of-2 strength reduction** (`x * 8 -> x << 3`, cutting `lat_mul` down to `lat_alu`).
- **Distributive factoring** (`a*c + b*c -> (a + b)*c`) and **associative tree-height balancing** (`(((a+b)+c)+d) -> (a+b) + (c+d)`), cutting critical-path latency and exposing instruction-level parallelism.
- **Snapshot-coordinate `last_use` & regalloc/Ershov-aware extraction:** eliminates mid-loop liveness rescans (`ae_compute_ershov`, `ae_window_peak_pressure`) and extracts the lowest-latency, spill-safe equivalent DAG in place without growing `AirFunction.v[]`.

Next comes **Apter-64 columnar bitmask scheduling**: for any region with `N <= 64` instructions (the overwhelming majority of basic blocks), dependency edges live on the stack in three `uint64_t[64]` bitmask arrays (`preds`, `succs`, `operands`). Adding an edge is a single bitwise OR; checking whether an instruction is ready is a single bitmask test. No heap-allocated CSR edge lists, no pointer chasing—benchmarking shows Apter-64 runs **1.08× to 1.79× faster** than CSR lists (and `64 < N <= 256` falls back seamlessly to CSR).

Both scheduling lanes consume AIR's **wide-op byte-range & restrict-root alias analysis** (`AIR_X64_OPT_VECTOR_AA`, enabled by default in Aiwnios AOT + T1/T2/T3; override with `AIWN_AIR_VECTOR_AA=0`), classifying exact footprints of `AIR_V128_*`, `AIR_V256_*`, and `AIR_MEM(SET|CPY|CMP)_SMALL` across RLE, private-frame DSE, LICM, and Apter-64/CSR `MEM_RMW` edges without collapsing disjoint vector chunks into a barrier. An opt-in declared-scalar HolyC TBAA mode (`AIWN_AIR_TBAA=1`, default OFF to preserve HolyC bit-punning) tags only non-cast declared scalar globals and clean dereferences, and automatically disables itself on lvalue/pointer `IC_TYPECAST`, functions with explicit `reg`/`noreg` specifiers (`CLSF_EXPLICIT_REG` / `Cf_EXPLICIT_REG` mirrored via `c/hc_ir_mirror.h`), or inline `asm {}` blocks without a memory-transparent Assemblair contract (`memory == 0`).

Both tiers rank ready instructions with a bidirectional (`Top` + `Bot` frontier) cascade modeled after LLVM's `GenericScheduler::tryCandidate` (with GCC-style pressure-only pre-RA mode on OoO targets under `AIR_SCHED_MODE_FAST`):

```text
  RegExcess ──▶ RegCritical ──▶ LatencyStall ──▶ RegMax ──▶
  IssueResource ──▶ CriticalPath (Height / Depth / Slack) ──▶ OriginalOrder
```

The x64 scheduling model uses the Agner Fog Zen 4 opcode cost table (`AirSchedOpCost` latency/throughput/uops/unit in `vendor/air/src/sched.c`, documented in `vendor/air/docs/air-sched-model.md`), and x86-64 visits blocks with the 64-byte-line i-cache cost model v2 (`vendor/air/include/air/x64_icache_layout.h`: Pettis-Hansen chain layout, hot-loop alignment, 256-byte BTB pair placement, fallthrough accounting; `AIR_X64_OPT_ICACHE_LAYOUT`).

First prevent register spills (spilling to memory is the thermal runaway of a JIT), then hide pipeline stalls, then respect execution-unit width (`alu_units`, `fp_units`, `mem_units`), then drain the critical path, and finally break ties deterministically. Functions containing inline assembly or pinned physical registers trigger an `air_can_schedule(f)` interlock and bypass reordering completely.

### Portable 3-Phase Profile-Guided Optimization (`AIWN_PGO`)

Because a full `-db` bootstrap finishes in fractions of a second, a 1 kHz timer sampler (`SIGPROF`) is blind—it barely catches 300 ticks across the entire run. Instead, Aiwnios instruments the IR directly (`c/aiwn_pgo.h`, `c/pgo.c`, `vendor/air/include/air/pgo.h`):

1. **Phase 1 (`AIWN_PGO_INSTRUMENT=1`):** Splices an 8-value AIR counter increment into each basic block of eligible AOT functions (`~1,457` functions, `~27,151` basic blocks), targeting a 2 MiB BSS `__aiwn_pgo_counters` array via `IET_IMM_I64` relocations, and appends a temporary `AIRPGO02` block-map trailer to the instrumented `HCRT2.BIN`.
2. **Phase 2 (`AIWN_PGO_GEN=<path>`):** Trains math/raster, document and symbol-table workloads, then runs the self-hosted compiler and loader on a small HolyC module. The headless run must call the loaded function and return the expected checksum before training continues, since a failed compile can still leave a profile. Optional Xvfb GUI/game workloads (`Talons` + `tests/workload/run.py`, enabled via `AIWN_PGO_GUI=1`) add coverage. Training merges exact `uint64_t` block counts into a deterministic `AIPGO001` v2 profile on exit (`AiwnPgoFlushProfile`).
3. **Phase 3 (`AIWN_PGO_USE=<path>`):** Matches `(name, air_pgo_fn_fingerprint(f, name, build_id))` and feeds exact `AirFunction.block_counts[]` and Q16 `branch_prob[]` into AIR's AOT inliner, scheduler, frame-slot promoter, and register allocator—emitting a clean production `HCRT2.BIN` with **zero instrumentation and zero trailer bytes**.

Measured result (Dec 23 GUI training, `AIWN_PGO_GUI=1`): **`1,315/1,736` AOT functions matched (`480` hot, `835` cold, `3.68B` cumulative block executions)** after switching to `air_pgo_fn_fingerprint()`; earlier structural `air_pgo_cfg_hash` runs matched `0/1,736`.

### Universal Tail-Call Optimization (`block_tco.h`)

Recursion is elegant until it overflows a 64 KiB task stack. AIR handles TCO at two levels: universal IR self-tail-recursion rewrites tail calls into parameter reassignments + entry backedges (turning recursion into a flat register loop across native, Wasm64, and JVM alike), while native emitters emit sibling tail jumps (`x86-64` SysV/Win64, `AArch64`, `RV64`, `s390x`) and E2K restores the register window to branch via `ct %ctpr1`.

---

## 4. Elbrus E2K VLIW: Custom ABI & Hardware Stack Isolation

If x86-64 is an out-of-order engine that quietly untangles messy instruction streams in silicon, **MCST Elbrus E2K** is an exposed-pipeline **6-wide VLIW** machine where the compiler *is* the instruction scheduler—and the hardware fiercely guards its own stacks.

On E2K, the hardware separates the C user data stack (`%usd`) from the privileged hardware procedure/register-window stack (`%psp` / `%pcsp`). Trying to play x86-style `RSP` pointer tricks on `%usd` or triggering context-switching syscalls provokes kernel traps (`el_binary`, protected-stack traps). Aiwnios's E2K custom ABI (`c/e2k_runtime.c`, `vendor/air/src/e2k*.c`, `vendor/air/src/e2k_gateway.S`) solves this cleanly:

- **Guarded software guest stacks:** Guest HolyC tasks execute on dedicated guarded memory mappings (`GuestStack` in `c/e2k_runtime.c`), completely decoupled from C's `%usd`. C callbacks never reuse a suspended guest stack; a per-thread nesting cache pairs each native entry depth with its own guest stack.
- **Gateway trampoline (`e2k_gateway.S` / `e2k_bridge.c`):** Crossing between native C (`lcc` ABI) and JIT/AOT HolyC routes through explicit E2K gateway trampolines with zero `makecontext`/`swapcontext` syscalls (verified under native `strace -f -n` on E8C2 hardware).
- **6-wide VLIW packet bundling (`e2k_sched.c`, `REGION=512`):** Packs up to six ALU/FP/memory operations plus control-transfer preparations (`DISP+CT`) per wide instruction, backed by `,sm` speculative loads across branches, predicated if-conversion (`PLS0 landp`), `%lsr1` zero-overhead counted hardware loops, `Packet-0` prologue fusion, `SS.ipd` instruction-prefetch control, rotating register-window allocation, and the `%g18..%g31` callee-saved spill tier.
- **Cross-host verification:** Non-E2K hosts verify AIR E2K codegen and live E2K ELF execution via a pinned `OpenE2K/qemu-e2k` build (`./scripts/test-qemu-e2k.sh`).

---

## 5. Standalone Powersort + Fluxsort (`c/aiwn_sort.h` & `air/sort.h`)

Calling `libc qsort` inside a compiler or runtime has three fatal flaws: indirect function-pointer calls kill inlining, `qsort` is unstable (breaking deterministic tie-breaking across optimization runs), and its branch-heavy pivot comparisons stall wide in-order pipelines.

Aiwnios removes **every** `qsort` call site in `c/` and `vendor/air/` (plus `Src/QSort.HC` in HolyC) with a zero-dependency, deterministic, stable hybrid sort (`AIWN_DEFINE_SORT` in `c/aiwn_sort.h` and `vendor/air/include/air/sort.h`):

1. **`N <= 5`:** Branchless stable odd-even sorting networks (`AIWN_SORT_CSWAP` using adjacent-only comparators—zero branches, preserving exact stability).
2. **`6..24`:** Adaptive insertion sort (`O(n)` on nearly-sorted inputs) and branchless 4-way Quadsort merge inside partitions.
3. **Adaptive natural runs (Driftsort + Powersort):** A single linear pass detects ascending and strictly-descending (in-place reversed) runs—sorted, reverse-sorted, and 1-element-appended arrays finish in `O(n)` with zero allocations. Adjacent runs merge using **Munro & Wild's optimal Powersort `node_power()` policy** (`__builtin_clzll`, bounded stack `<= 64` entries).
4. **Branchless Fluxsort partitioning:** Unsorted runs use median-of-3 / Tukey ninther pivots with zero data-dependent branches (`*pl = v; pl += le; *pr = v; pr += !le;`)—which eliminates branch mispredictions on x86/ARM/RV64 *and* packs cleanly into 6-wide Elbrus E2K VLIW bundles—with an `O(n log n)` bottom-up mergesort fallback, stack scratch (`256` elements / `~16 KiB` cap), and `O(1)`-space stable symmerge rotation on OOM.

The real `air/sort.h` is exercised by exhaustive `N=1..8` permutation / `N=1..16` 0-1 principle verifiers plus node-power, adversarial and OOM checks (`vendor/air/tests/mc/verify_sort.c`, both node-power branches); `c/aiwn_sort.h` and `Src/QSort.HC` have equivalent real-code harnesses (`tests/mc/mc_aiwn_sort_real.c`, `tests/mc/mc_qsort_real.c`).

---

## 6. GNU C11 Host Runtime Engineering

### 32-Byte SWAR Symbol Table (`c/hash.c`)

The C-side `CHashTable` is engineered around L1 data cache geometry:
- Every open-addressed `Slot` is **32 bytes**—holding the full 64-bit hash, key pointer, newest `CHash*` entry, 16-bit `key_len`, 16-bit cached `HTT_` bitmask, and 32-bit overflow-node index.
- Single-pass **SWAR 8-byte word hashing** computes `(hash, len)` simultaneously with zero `strlen()` calls and zero PLT overhead on short identifiers (guarded to never cross a 4 KiB page boundary, with a bytewise path under ASan).
- A per-table `type_mask` skips empty or non-matching parent hash tables in a single cycle; collision chains live in a two-level fixed slab pool (`16` inline nodes + `64`-node `1 KiB` chunks) so nodes never relocate.

### Linux `io_uring`, Native NT VFS, and `NtCreateTimer2`

- **Linux 5.6+ (`c/platform/fs_uring.inc`):** Uses raw `<linux/io_uring.h>` UAPI syscalls (`io_uring_setup` / `io_uring_enter`) with zero `liburing` dependency and zero `SQPOLL` privileges, including E2K-specific syscall numbers. `AiwnIoDirectEx(..., bool trunc)` controls `O_TRUNC` explicitly: `AiwnHostWriteFile()` passes `trunc=true` while `VFsFileWrite()` passes `trunc=false` to preserve TempleOS non-truncating write semantics.
- **Windows (`c/fs.c`, `c/platform/multic_win32.inc`):** Calls `NtCreateFile`, `NtReadFile`, `NtQueryInformationFile`, and `NtQueryDirectoryFile` directly from `ntdll.dll` (bypassing Win32 path/enum thunks), and uses `NtCreateTimer2` with `EX_TIMER_HIGH_RESOLUTION` (`0x4`) + `NoWakeTolerance = 0` (`100 ns` relative due-time resolution) for sub-millisecond waits without linking `winmm` or perturbing the system-wide timer tick.

### NUMA + `mimalloc` + 128 MiB Shadow Bounds Checking (`c/mem.c`)

- Native heaps pair `mimalloc` with NUMA-aware allocation policies (`c/platform/e2k_numa.inc` on multi-socket Elbrus machines).
- Passing `-a` activates an ASan-style **1-byte-per-8-byte shadow map** (`aiwn_bc_shadow`, 128 MiB), painting valid granule byte counts (`1..8`), redzones (`BC_POISON_REDZONE`), and freed poison (`BC_POISON_FREED = 0xFD`) so JIT-compiled HolyC heap-buffer-overflows and use-after-free bugs trap with exact symbol and offset diagnostics (`AIWN_BC_ABORT=1`).

### Strict W^X Twin-Alias Slabs on OpenBSD, NetBSD & Haiku

- **OpenBSD & NetBSD (`c/platform/mem_bsd_wx.inc`):** `PROT_WRITE` and `PROT_EXEC` never coexist on any virtual page. Code heaps receive twin RX and RW virtual aliases over the same physical pages, looked up through an 8-entry (256-byte) seqlock-guarded MRU L1 cache (with thread-local slot hint for zero shared writes on hits) backed by dual order-8 (fanout-16) flat-pool B-trees with pre-reserved capacity (`O(log N)`, zero per-insert heap allocations).
- **Haiku OS (`c/platform/mem_haiku.inc`, [docs/HAIKU_PORT.md](HAIKU_PORT.md)):** Maps strict W^X twin areas below `2 GiB` via `<OS.h>` `create_area`/`clone_area` (with lazy fallback to `/dev/misc/aiwn_low2g` from `ports/haiku/low2g_driver/`), `%fs` TLS slots 30/31, and 3-state semaphore sleep/wake (`c/platform/multic_haiku.inc`).

### Big-Endian `s390x` Transparent Sub-Word Windows ([docs/S390X_PORT.md](S390X_PORT.md))

TempleOS code routinely slices integers through built-in union windows (`x.u8[0]`, `x.i16[1]`) and narrows lvalues via casts (`x(U8)`). Rather than rewriting TempleOS data structures for big-endian IBM Z, `c/parser.c` and `Src/AIWNIOS_PrsExp.HC` transparently rewrite union index `k` to `(N - 1) - k`, `c/backend/block_lower.inc` shifts narrowing integer lvalue casts by `+(W - E)`, and `c/aiwn_asm.h` uses a C11 `_Generic` byte-lane flip for `LBts`/`Bt` parity with `air_emit_bitop()`.

---

## 7. Formal Model Checking (TLC2 + Real-Code C11)

Aiwnios treats concurrency, memory safety, and compiler soundness like high-energy interlocks—checked mathematically and against the actual C sources via `./scripts/verify-models.sh` (see [docs/MODEL_CHECKING.md](MODEL_CHECKING.md) and [docs/MODEL_CHECKING_REPORT.md](MODEL_CHECKING_REPORT.md)):

- **`specs/check_constants.py`:** Cross-checks bit indices, layouts, and `BC_POISON_FREED` across `Src/KernelA.HH`, `Src/Sched.HC`, `c/cir.h`, `c/mem.c`, all 4 Aiwnios `.tla` specs, and `tests/mc/mc_holyc_real.c` so specs and code can never silently drift apart.
- **TLA+ TLC2 (`tla2tools.jar v1.8.0`, SHA-256 verified):** Exhaustively model-checks `AiwnSchedWasm.tla`, `AiwnSrcFull.tla`, `AiwnMemCir.tla`, `AirInvariants.tla`, and `vendor/air/specs/AirTierPgo.tla`.
- **Real-Code Verifiers (`tests/mc/` & `vendor/air/tests/mc/`) under ASan+UBSan AND TSan:** Directly `#include`/link production `vendor/air/src/wasm.c` (`2.62M` CFGs + `33.66M` `memarg.offset` pairs), `c/{cir,hash,cque,mem,wasm_state}.c`, `c/platform/{multic_posix,mem_bsd_wx}.inc`, `Src/*.HC` (translated on the fly by `hc_to_c.py`), `vendor/air/src/{tier,pgo,...}.c`, plus exhaustive real-header permutation/0-1 checks for `air/sort.h`, `c/aiwn_sort.h` and `Src/QSort.HC`.

---

## 8. What Each Target Loads & Where to Make Changes

| Target | Prepared Ahead of Time (`HCRT2.BIN`) | On a New Live Definition |
|---|---|---|
| **Native** | C seed compiles `STAGE1.HC` + `Src/` into target-specific machine code (`HCRT2.BIN` + `HCRT2.DBG.Z`). | AIR emits machine code into W^X-safe code heaps; 3-tier JIT promotes hot functions. |
| **WebAssembly (`wasm64`)** | Native emitter produces single-module Wasm64 `HCRT2.BIN`, tightened by safe Binaryen passes. | AIR emits Wasm64 bytes; `aiwnLateLink` instantiates them into worker-local tables ([Wasm64 guide](WASM_ARCHITECTURE.md)). |
| **JVM (`ports/jvm/`)** | Native build emits JVM classes packaged into `AiwniosGraphics.jar` with the Java host. | Resident compiler lowers CIR to Java AIR records and links new classes in memory ([JVM guide](../ports/jvm/README.md)). |

- **Wrong expression semantics on every target:** inspect `c/parser.c`, `c/optpass.c`, and `Src/AIWNIOS_CodeGen.HC`. See [DEVMAN.md](../DEVMAN.md) for CIR layout and direct handoff rules.
- **Target-specific codegen bug or optimization:** inspect `c/backend/block_lower.inc` and [AIR](../vendor/air/docs/ARCHITECTURE.md).
- **Platform I/O, threading, W^X memory, or graphics:** inspect `c/platform/`, [Wasm64 Architecture](WASM_ARCHITECTURE.md), or `ports/jvm/runtime/aiwnios/runtime/`.
