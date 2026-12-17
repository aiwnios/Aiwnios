# Aiwnios Architecture

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime written in pure C11 (with minimal target assembly for context switches and TLS) powered by [AIR](../vendor/air/docs/ARCHITECTURE.md). The build bootstraps a target-specific `HCRT2.BIN` kernel image from `Src/`; at runtime, the resident HolyC compiler compiles every prompt command, script, and game on demand against that live image.

## End-to-End Compiler and Runtime Architecture

```text
  ┌────────────────────┐      ┌──────────────────────────────┐
  │ C Seed Parser      │      │ Self-Hosted HolyC Compiler   │
  │ (c/parser.c)       │      │ (Src/AIWNIOS_CodeGen.HC)     │
  └─────────┬──────────┘      └──────────────┬───────────────┘
            │                                │ direct_handoff.c
            └───────────────┬────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ Flat Chunked CIR Arena (c/cir.h)                         │
  │  • 256-node L2-resident slabs, stable CIRNode* pointers  │
  │  • Reverse execution order, tombstone deletion           │
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ Middle-End & 3-Tier JIT (c/backend/compile.inc, tier.inc)│
  │  • T0 (Baseline) -> T1 (SSA + Apter-64) -> T2 (E-Graph + │
  │    PGO + Bidirectional Scheduler) via wait-free CAS      │
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ AIR Code Generator (vendor/air)                          │
  │  x86-64 │ AArch64 │ RV64GC │ E2K │ s390x │ Wasm64 │ JVM  │
  └─────────────────────────┬────────────────────────────────┘
                            ▼
  ┌──────────────────────────────────────────────────────────┐
  │ Pure-C11 Host Runtime (c/ & c/platform/)                 │
  │  32B SWAR Hash │ io_uring │ NUMA+mimalloc+ASan Shadow    │
  │  BSD W^X B-Tree│ Haiku OS.h │ Win32 NtCreateTimer2       │
  └──────────────────────────────────────────────────────────┘
```

## Flat Chunked CIR (`c/cir.h`)

Both the bootstrap C seed (`c/parser.c`) and the self-hosted HolyC compiler (`Src/AIWNIOS_CodeGen.HC` through `c/direct_handoff.c`) emit the exact same typed intermediate representation: **CIR**.

- **Chunked contiguous arena**: Instead of scattering individually `malloc`'d `CRPN` nodes across the heap, CIR allocates 256-node contiguous slabs (~22.5 KiB each). Over 95% of HolyC functions fit inside chunk 0 with a single base+index lookup and zero pointer chasing.
- **Stable node pointers and Apter-style index links**: Chunks never reallocate or move, so `CIRNode*` stays valid across optimization passes while `idx`, `order_pos`, `op`, `next`, and `prev` pack into the hot leading 16-byte word. Deleted nodes become tombstones rather than triggering frees.
- **Typed HolyC semantics preserved**: Because the frontend resolves struct field offsets, pointer scaling (for example `p[i]` on `I64*` scaling by 8), and value-arg namespaces (`CIR_VALUE_ARG_BIAS`), backends never have to re-parse HolyC types.

## Three-Tier JIT and Runtime PGO (`c/backend/tier.inc`)

Interactive TempleOS sessions compile thousands of small expressions alongside long-running 60 FPS games. Spending heavy optimization time on a one-shot prompt line wastes latency; running a rasterizer unoptimized wastes frames. Aiwnios solves both with a three-tier JIT (`T0 -> T1 -> T2`):

```text
  Caller ──▶ Immutable RX Entry Stub (mov r11, &te->target; jmp [r11])
                     │
                     ├── T0 (Baseline): zero-overhead compile, decrements counter
                     │         │ (threshold hit -> atomic CAS on te->state)
                     │         ▼
                     ├── T1 (Warm): fast SSA + leaf inlining + Apter-64 list sched
                     │         │ (remains hot -> atomic CAS on te->state)
                     │         ▼
                     └── T2 (Peak): synthesized PGO block_counts + full CFG/SSA +
                                    multi-pass LICM + E-Graph saturation +
                                    bidirectional scheduler (zero counter overhead)
```

- **100% W^X immutable code pages**: After initial publication, executable pages are never patched. Only the RW heap dispatch pointer `te->target` is atomically swapped.
- **Wait-free multi-core promotion**: An atomic CAS on `te->state` guarantees exactly one core compiles each tier-up while concurrent cores continue executing the current tier without blocking. Once Tier 2 lands, the IR snapshot is freed and the function runs with zero profiling counter overhead forever after.

## Pure-C11 Runtime Engineering

### 32-Byte SWAR Symbol Table (`c/hash.c`)

The C-side `CHashTable` is tuned around 32-byte cache-line geometry:

- Every open-addressed `Slot` is exactly 32 bytes (holding the full 64-bit hash, key pointer, newest `CHash*` entry, 16-bit `key_len`, 16-bit cached `HTT_` bitmask, and 32-bit overflow-node index).
- Single-pass SWAR 8-byte word hashing computes both the 64-bit hash and string length simultaneously with zero `strlen()` calls and zero PLT overhead on short identifiers (guarded to stay within the current 4 KiB page and bytewise under ASan).
- A per-table `type_mask` skips empty or non-matching parent tables in one cycle.
- Collision chains use a two-level fixed-size slab pool (16 inline nodes plus 1 KiB chunks of 64 nodes) so nodes never relocate.

### Default Linux `io_uring` (`c/fs.c`, `c/platform/fs_uring.inc`)

On Linux 5.6+, filesystem I/O defaults to `io_uring` using raw kernel UAPI syscalls (`<linux/io_uring.h>`) with zero `liburing` build dependency and zero `SQPOLL` privilege requirement, including architecture-specific syscall numbers for MCST Elbrus Linux.

### NUMA + `mimalloc` Heap and Shadow-Memory Bounds Checking (`c/mem.c`)

- Native heaps combine `mimalloc` with NUMA-aware allocation policies (`c/platform/e2k_numa.inc` on multi-socket Elbrus systems).
- Passing `-a` enables an ASan-style 1-byte-per-8-byte shadow-memory bounds checker (`aiwn_bc_shadow`, 128 MiB shadow map). Every data-heap allocation paints valid granule counts plus redzone/freed poison bytes (`BC_POISON_REDZONE`, `BC_POISON_FREED`), catching heap-buffer-overflow and heap-use-after-free faults in JIT-compiled HolyC with exact function/symbol diagnostics (`AIWN_BC_ABORT=1`).

### Strict W^X Dual-Mapping on OpenBSD and NetBSD (`c/platform/mem_bsd_wx.inc`)

On OpenBSD and NetBSD, `PROT_WRITE` and `PROT_EXEC` are never simultaneously active on any page. Code heaps obtain twin RX and RW virtual aliases over the same physical backing pages, indexed by a two-level lookup structure:

- **L1 cache**: An 8-entry seqlock-guarded MRU hot-range cache (256 bytes = 4 cache lines) with a thread-local slot hint. Steady-state lookups require zero locks and zero shared writes, eliminating cross-core cache-line bouncing.
- **L2 index**: Dual flat node-pool B-trees (order `T = 8`, fanout 16, keyed by RX and RW bases) backed by a flat pair-record pool with intrusive free-lists. Capacities are pre-reserved before mutation so OOM leaves both trees and L1 untouched, and inserts, erases, and lookups are strictly `O(log N)` with zero per-insert heap allocations.

### Haiku OS `<OS.h>` Areas and `low2g_driver` (`docs/HAIKU_PORT.md`)

Haiku lacks `MAP_32BIT`, so `c/platform/mem_haiku.inc` enumerates team areas via `get_next_area_info`, sorts them to locate contiguous gaps below 2 GiB, and creates strict W^X twin aliases via `create_area`/`clone_area`. Under heavy ASLR fragmentation, it lazily opens the optional `low2g_driver` kernel module (`/dev/misc/aiwn_low2g`). Multicore sleep/wake (`c/platform/multic_haiku.inc`) pairs `<OS.h>` semaphores with a 3-state atomic counter (`IDLE`/`SLEEPING`/`WOKEN`) for 1-to-1 token conservation.

### Win32 `NtCreateTimer2` (`c/platform/multic_win32.inc`)

Windows 8+/10+ builds resolve `NtCreateTimer2` (`TIMER_HIGH_RESOLUTION`) directly from `ntdll.dll` for sub-millisecond sleep and profiling without linking `winmm`.

### Big-Endian `s390x` Transparent Sub-Word Windows (`docs/S390X_PORT.md`)

HolyC code frequently indexes integer scalars through built-in union windows (`x.u8[0]`, `x.i16[1]`, `p->u32[0]`) and narrows lvalues via casts (`x(U8)`). Rather than rewriting TempleOS data structures for big-endian IBM Z, `c/parser.c` and `Src/AIWNIOS_PrsExp.HC` transparently rewrite union index `k` to `(N - 1) - k` (statically for constants, dynamically for runtime indices) and `c/backend/block_lower.inc` shifts narrowing integer lvalue casts by `+(W - E)`.

## Formal Verification and Real-Code Model Checking

Aiwnios verifies its trickiest concurrency and compiler invariants formally via `./scripts/verify-models.sh` (see [docs/MODEL_CHECKING.md](MODEL_CHECKING.md) and [docs/MODEL_CHECKING_REPORT.md](MODEL_CHECKING_REPORT.md)):

- **TLA+ specifications (`specs/*.tla`)**: Exhaustively model-checked with TLC2 (`17M+` total states explored across multicore `JobQue`/futex sleep-wake, JSPI worker ownership, buddy-slab/CIR invariants, and AIR invariants), catching real lock leaks, cross-core screen-update races, and zombie JSPI stacks.
- **Real-code C11 state-space verifiers (`tests/mc/`)**: Directly `#include` and verify the actual production sources (`vendor/air/src/wasm.c`, `c/cir.c`, `c/hash.c`, `c/mem.c`, `c/platform/multic_posix.inc`, `c/platform/mem_bsd_wx.inc`, and `c/wasm_state.c`) under `clang -Wall -Wextra -Werror -fsanitize=address,undefined`.

## What Each Target Loads

| Target | Prepared Ahead of Time (`HCRT2.BIN`) | On a New Live Definition |
|---|---|---|
| Native | Seed compiles `STAGE1.HC` + `Src/` into target-specific machine code (`HCRT2.BIN` + `HCRT2.DBG.Z`). | AIR emits machine code into W^X-safe code heaps; 3-tier JIT promotes hot functions. |
| WebAssembly (`wasm64`) | Native emitter produces single-module Wasm64 `HCRT2.BIN`, optimized by safe Binaryen passes. | AIR emits Wasm64 bytes; `aiwnLateLink` instantiates them into worker-local tables ([Wasm64 guide](WASM_ARCHITECTURE.md)). |
| JVM (`ports/jvm/`) | Native build emits JVM classes packaged into `AiwniosGraphics.jar` with the Java host. | Resident compiler lowers CIR to Java AIR records and links new classes in memory ([JVM guide](../ports/jvm/README.md)). |

## Where to Make a Change

- **Wrong expression semantics on every target**: inspect `c/parser.c`, `c/optpass.c`, and `Src/AIWNIOS_CodeGen.HC`. See [DEVMAN.md](../DEVMAN.md) for CIR layout and direct handoff rules.
- **Target-specific codegen bug or optimization**: inspect `c/backend/block_lower.inc` and [AIR](../vendor/air/docs/ARCHITECTURE.md).
- **Platform I/O, threading, W^X memory, or graphics**: inspect `c/platform/`, [Wasm64 Architecture](WASM_ARCHITECTURE.md), or `ports/jvm/runtime/aiwnios/runtime/`.

## Profile-Guided Optimization (`AIWN_PGO`)

Aiwnios implements a portable three-phase Profile-Guided Optimization pipeline (`c/aiwn_pgo.h`, `c/pgo.c`, `c/backend/block_lower.inc`, `c/backend/e2k_publish.inc`) that feeds exact runtime basic-block counts and Q16 branch probabilities directly into AIR's AOT inliner, instruction scheduler, and register allocator.

Because bootstrap (`-db`) and CLI runs complete in fractions of a second, a 1 kHz timer sampler misses most active blocks. Instead, `AIWN_PGO_INSTRUMENT=1` splices an 8-value AIR IR counter increment into each basic block of eligible AOT functions (targeting a 2 MiB BSS `__aiwn_pgo_counters` array via `IET_IMM_I64` relocations) and appends a self-identifying `AIRPGO01` block-map trailer only to the temporary instrumented `HCRT2.BIN`. Production `AIWN_PGO_USE` images have zero instrumentation and zero trailer bytes.

Run `AIWN_PGO=1 ./scripts/build-native.sh` (or `--pgo`):
1. **Phase 1 (`AIWN_PGO_INSTRUMENT=1`)**: Instruments eligible AOT functions (~1,404 functions, ~28,071 basic blocks) and appends `AIRPGO01`.
2. **Phase 2 (`AIWN_PGO_GEN=<path>`)**: Trains across compiler, math/raster kernels, and headless Xvfb (`xvfb-run -n 99 -a`) GUI/game workloads (`Talons` + `tests/workload/run.py`), merging exact `uint64_t` counts losslessly into a deterministic `AIPGO001` profile on exit (`AiwnPgoFlushProfile`).
3. **Phase 3 (`AIWN_PGO_USE=<path>`)**: Matches functions by `(name, nb, cfg_hash)` and populates `AirFunction.block_counts` and `AirFunction.branch_prob` (Q16) before AOT inlining, scheduling, and register allocation.
