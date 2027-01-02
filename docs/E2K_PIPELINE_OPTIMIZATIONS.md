# E8C2 (ISA v5) Pipeline Utilization & Register-Centric ABI Optimizations

This document tracks the incremental E2K backend optimizations targeting **Elbrus-8C2 (E8C2 rev 3, ISA v5, 1.5 GHz, LCC 1.29.16)** while preserving the jump-only, non-syscall-contextswap guest ABI and strict MCST hardware errata compliance (#123567 store-load packet separation, #146897 target page-bank alignment).

Every deliverable is:
1. Gated behind an explicit compile-time default switch in [`c/e2kconfig.h`](../c/e2kconfig.h) (`AIWN_E2K_DEFAULT_*`) and runtime environment override (`AIWN_E2K_*` = `0`/`off` or `1`/`on`).
2. Enabled by default **only** after passing native E8C2 parity gates (12/12 AIR E2K tests, 24,576-case `ssa_oracle`, 1,642-function HCRT `test_aot_text` audit) and demonstrating neutral-or-positive hardware results.

## Hardware Baseline (E8C2 CPU 31, LCC 1.29.16)

Measured on full HCRT2.BIN bootstrap (`AIWN_E2K_STATS=1`, 14,878 compiled functions):

| Deliverable | Packets | ALU Slots | Slot Util (`slots / 6*pkts`) | 0-slot / 1-slot / 3..6-slot | Spills (L/S) | Total Mem (L/S) | Code Bytes |
|---|---:|---:|---:|---|---:|---:|---:|
| Baseline (`e18942a` / AIR `00e117da`) | 430,910 | 460,761 | 17.82% | 123,075 / 215,832 / 37,223 | 3,832 / 3,146 | 118,733 / 58,834 | 6,355,688 |
| + D1: `ALLOC_RR` (RR GPR + 192 pool) | 430,325 | 461,696 | 17.88% | 122,757 / 217,408 / 39,016 | 3,832 / 3,146 | 118,733 / 58,834 | 6,372,024 |
| + D2: `GREG_SPILL` (`%g18..%g31` + hot `AirVar`s) | 426,771 | 466,241 | 18.21% | 121,077 / 214,650 / 41,005 | 3,832 / 3,146 | 120,552 / 60,521 | 6,366,248 |
| + D3: `V5_PIPES` (6-wide FP, `fmin`/`fmax`, `,sm`) | 426,771 | 466,241 | 18.21% | 121,077 / 214,652 / 41,005 | 3,832 / 3,146 | 120,552 / 60,521 | 6,366,248 |
| + D4: `SCHED_LEVEL=2` (3-pass VLIW + `REGION=512`) | 426,686 | 466,241 | 18.21% | 121,047 / 214,542 / 41,078 | 3,832 / 3,146 | 120,552 / 60,521 | 6,365,864 |
| + D5: `IFCONV` (predicated diamonds + `,sm` + pred RR) | 425,396 | 466,241 | 18.27% | 120,185 / 213,805 / 41,164 | 3,832 / 3,146 | 120,552 / 60,521 | 6,355,520 |
| + D6: `IPD_POLICY` + copy coalescing (prior defaults) | 424,106 | 465,306 | 18.29% | 119,637 / 213,215 / 41,131 | 3,832 / 3,146 | 120,552 / 60,521 | 6,368,232 |
| + D7-D11: `ADDR_FOLD`, `FP_OPT`, `TYPED_LOCALS`/`VALUE_ARGS` (+`F64`, per-var escape), Wide RR, `%g26..%g31` callee-saved bank, JIT TCO, E2K inlining | **364,396** | **431,854** | **19.75%** | **106,927 / 171,108 / 46,382** (`4,741` 6-slot!) | 3,880 / 3,090 | **110,214 / 52,156** | **5,744,880** |
| + D12 (Dec 23, AIR `f4b2c1d`): nested PLS0 hyperblock `IFCONV`, default `AOT_SSA=1`/`AOT_UNROLL=4`/`JIT_UNROLL=1` (AIR `SSA`/`UNROLL`/`PACKED` compiled ON; stock `PACKED=0`), cluster-balanced sibling-operand `e2k_sched.c`, hoisted `aiwn_env_snapshot()` (6,065 AOT units) | **260,904** | **318,911** | **20.4%** (`1.222` ALCs/pkt) | **82,182 / 114,368 / 38,297** (`4,730` 6-slot) | **2,584 / 2,194** | — | **4,141,160** |

> **Hardware notes (E8C2 rev 3, `iset=5`, `lperf`)**:
> - `AIR_E2K_OPT_IFCONV` (nested PLS0 hyperblock if-conversion) is both **2.7% faster to compile** (`5.244s` vs `5.389s` `-db` bootstrap) and **4.2% smaller** (`-226 KB`), while 3-pass `SCHED_LEVEL=2` accounts for `+11.4%` compile time (`+0.60s`) and is therefore gated to AOT/Tier-2+ (Tier-1 JIT uses single-pass `SCHED_L1`).
> - `Mat4x4MulXYZ` (`Code Size: 0x240`, 29 packets, 7 `nop` lines): cluster-balanced sibling-operand scheduling splits Y/Z FP chains across both clusters (`faddd,0`+`faddd,3`, `fmuld,0`+`fmuld,3`), shrinking `0x248 → 0x240`. Verified via `lcc -O3` that `e2k-8c2` (`iset=5`) has no scalar `fmad` (`fma()` calls `libm $fma`; scalar FMA is `iset >= 6`), so serial 4-stage `((m0*x+m1*y)+m2*z)+m3` chains remain latency-bound (`lperf`: `749M TICKS`, `376M EXEC`, `0.503 EXEC/TICKS`).
> - Note on `lcc -fwhole` (E2K LTO): final link takes several minutes on E8C2; `CMakeLists.txt` warns and recommends `-DAIWN_LTO=OFF` for fast local iteration.

---

## Deliverable 1: Anti-Dependency-Aware Round-Robin Allocation (`AIWN_E2K_DEFAULT_ALLOC_RR`)

* **Switch**: `AIWN_E2K_DEFAULT_ALLOC_RR` in `c/e2kconfig.h` (default `1`), env `AIWN_E2K_ALLOC_RR`, AIR flag `AIR_E2K_OPT_ALLOC_RR`.
* **Rationale**: The legacy allocator in `vendor/air/src/e2k_alloc.c` greedily picked the lowest free GPR (`r16`, `r17`, …) on every definition. On E2K's 6-wide in-order VLIW pipeline, immediate register reuse injects artificial WAW/WAR anti-dependencies that serialize independent instruction chains. Additionally, `GPR_LIMIT` capped allocation at 100 GPRs, leaving `%b[36..127]` (92 hardware registers) unused.
* **Implementation**:
  * `air_e2k_allocate_ex()` tracks the death point of each register's previous owner and selects the least-recently-freed register in round-robin order.
  * Explicitly coalesces dying `AIR_COPY` / `AIR_BITCAST_F2I` / `AIR_BITCAST_I2F` source operands back into their source GPR so `move()` elides the copy instead of emitting a redundant `addd 0, src, dst` (fixing +935 redundant copy slots and a +103 ms regression caught during native E8C2 runtime profiling).
  * Within a small anti-dependency cushion (`+24` GPRs in leaves, `+16` in non-leaves — free in our single-window jump ABI while active windows fit the 224-GPR file, per `relcc2/spec/abi/registers.md`), fresh lanes are preferred over lanes that died fewer than 6 IR ops ago.
  * Widens the allocation ceiling from 100 to 192 GPRs (`%r0..%r63` + `%b[0..127]`, `rbs=32`).
* **E8C2 Verification**: 12/12 AIR E2K tests pass (including `round_robin()` and 400 randomized multiblock functions), `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT text/label audit passes, −585 HCRT packets, +1,793 wide (3..6-slot) packets.

---

## Deliverable 2: Local-Global Scratch/Spill Bank & Hot `AirVar` Promotion (`AIWN_E2K_DEFAULT_GREG_SPILL`)

* **Switch**: `AIWN_E2K_DEFAULT_GREG_SPILL` in `c/e2kconfig.h` (default `1`), env `AIWN_E2K_GREG_SPILL`, AIR flag `AIR_E2K_OPT_GREG_SPILL`.
* **Rationale**:
  * On MCST Linux 6.1 (`relcc2/spec/abi/registers.md`), the kernel saves and restores `%g16..%g31` around user signal handlers (`sig_save_local_gregs`), and guest code never invokes syscalls directly. Previously `%g18..%g31` (14 64-bit registers) sat completely unused while all scratch temporaries collided on `r13..r15`.
  * Previously `e2k.c` spilled every `AirVar` in any non-leaf function to stack memory and emitted a register copy on every `AIR_VGET`.
* **Implementation**:
  * **Rotating global scratch ring (`%g18..%g25`)**: `pick_tmp()` rotates intra-region scratch across 8 signal-safe global registers so consecutive reloads/immediates/address calculations do not false-serialize on `r13..r15`.
  * **Zero-DRAM call-free SSA spill bank (`%g26..%g31`)**: Up to 6 spill slots whose live intervals never cross a call are kept in `%g26..%g31` instead of stack memory, costing zero `setwd` pairs and zero L1D/DRAM traffic.
  * **Loop-aware non-leaf `AirVar` promotion**: Identifies backward-edge loops, weights `AirVar` accesses 6× inside loops, and promotes up to 16 hot `AirVar`s (`weight > 2 * call_sites`) to GPRs (zero-initialized in prologue, saved/reloaded around `guest_call()`).
  * **Zero-copy `AIR_VGET` aliasing**: Aliases stable `AIR_VGET` values directly to their `var_reg` without emitting a redundant `addd 0, var, dst`.
* **E8C2 Verification**: 12/12 AIR E2K tests pass; native E8C2 signal-interruption stress test (`200,000` guest calls under 500 µs `SIGALRM`, `51` interrupts handled) passed with `0` corruptions; `ssa_oracle.HC` digest `6EFB5E488CC9F285`; 1,642-function HCRT text/label audit passes. HCRT packets dropped by **−3,554** (`430,325 → 426,771`), code shrank by **−5,776 B**, slot utilization rose `17.88% → 18.21%`, and full 6-slot packets increased **+31.6%** (`1,859 → 2,447`).

---

## Deliverable 3: E8C2 (ISA v5) 6-Wide FP Pipelines & Speculative Primitives (`AIWN_E2K_DEFAULT_V5_PIPES`)

* **Switch**: `AIWN_E2K_DEFAULT_V5_PIPES` in `c/e2kconfig.h` (default `1` on `__iset__ >= 5`), env `AIWN_E2K_V5_PIPES`, AIR flag `AIR_E2K_OPT_V5_PIPES`.
* **Rationale**: Previously `e2k.c` defaulted to `iset = 3`, capping scalar FP (`fadd*`/`fsub*`/`fmul*`) to 4 channels (`0x1b`). Per MCST's v5 manual and `relcc2/spec/isa/timing.md`, E8C2 (v5) supports **6 FP ops/cycle** (`0x3f`) via explicit `0x02c0` ALES2/5 syllables on ALC2/5, 2-cycle `fmin*`/`fmax*`, and ALS bit 31 speculative mode (`,sm`).
* **Implementation**:
  * Generalized `ales_02c0` in `e2k_encode.c`/`e2k_decode.inc` and added `air_e2k_channels_iset(op, iset)` returning `0x3f` for `FADDS..FMULD` on `iset >= 4`.
  * Added `AIR_E2K_FMINS/FMIND/FMAXS/FMAXD` (2-cycle latency in `e2k_sched.c`), `air_e2k_speculative(b, ch)` (`,sm`), and `AirE2kInsn.ipd` support for explicit `SS.ipd`.
  * Byte-verified every new encoding against `as -mcpu=elbrus-8c2 -mptr64` in `test_e2k_encode.c` (39 MCST `gas` golden bundles) and 6-wide FP single-cycle packing in `test_e2k_sched.c`.
* **E8C2 Verification**: 12/12 AIR E2K tests pass, `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT audit passes with zero regressions.

---

## Deliverable 4: Multi-Pass Resource-Aware VLIW Scheduler (`AIWN_E2K_DEFAULT_SCHED_LEVEL`)

* **Switch**: `AIWN_E2K_DEFAULT_SCHED_LEVEL` in `c/e2kconfig.h` (default `2`), env `AIWN_E2K_SCHED_LEVEL` (`0`/`1`/`2`), AIR flags `AIR_E2K_OPT_SCHED_L1` / `AIR_E2K_OPT_SCHED_L2`.
* **Rationale**: The baseline single-pass scheduler used `LOOKAHEAD=32`, `REGION=192`, and ignored producer cluster affinity, load/store cross-channel pairing (`ALC2 store <-> ALC3 load`, `ALC5 store <-> ALC0 load`), and v5 `ldqp` L2 latency (11 cycles).
* **Implementation**:
  * `air_e2k_schedule_ex()` builds the dependency DAG once and runs 3 passes (`SCHED_L2`, `n >= 6`): (0) critical-path height, (1) latency/memory-first with 2× cluster affinity, (2) zero-literal/compact-first, selecting the strictly lowest `(cycles, packets, bytes)` schedule.
  * Widens `LOOKAHEAD` to `64` and `REGION` to `512`, prefers `ALC0`/`ALC3` for loads so `ALC2`/`ALC5` stay open for stores, and models `ldqp` at 11 cycles on `iset=5`.
* **E8C2 Verification**: 12/12 AIR E2K tests pass (including 512 differential cases and multi-pass monotonicity test), `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT audit passes (`283,912 → 283,812` named HCRT packets, −384 B, +0.67s bootstrap compile time).

---

## Deliverable 5: Predicated If-Conversion, Safe `,sm` Speculation & Predicate Rotation (`AIWN_E2K_DEFAULT_IFCONV`)

* **Switch**: `AIWN_E2K_DEFAULT_IFCONV` in `c/e2kconfig.h` (default `1`), env `AIWN_E2K_IFCONV`, AIR flag `AIR_E2K_OPT_IFCONV`.
* **Rationale**: Short `if (c) { body }` and `if (c) { A } else { B }` diamonds previously emitted `ibranch` (+6-cycle taken penalty on E8C2) and broke VLIW scheduling regions into tiny 2–3 instruction blocks; meanwhile all comparisons hardcoded `%pred0`, serializing independent compares.
* **Implementation**:
  * **Rotating predicate allocation**: `pick_pred()` rotates comparison results across `%pred6..%pred21` (disjoint from `%pred0..%pred5` and `%pred31` reseed) so up to 4 independent compares co-issue in one packet.
  * **Single-arm & 2-arm diamond if-conversion**: Folds pure/memory-bounded single-entry arms (≤10 live ops, no calls/divisions/atomics/escaping labels) into the predecessor's VLIW scheduling region.
  * **Safe speculative execution (`,sm`)**: Inside an if-converted arm, pure integer ALU writing block-local temporaries runs unpredicated with `,sm` (overlapping with the branch compare and saving `CDS` predicate slots), while stores, loads, FP ops, and `AirVar` writes remain strictly hardware-predicated (`? %predN` / `? ~%predN`).
* **E8C2 Verification**: 12/12 AIR E2K tests pass, `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT audit passes: **−552 branches** (`21,841 → 21,289` local targets), **−1,290 packets**, **−10,336 code bytes**, **−2,496 padding bytes**, slot utilization **18.27%**.

---

## Deliverable 6: Cycle-Lead Branch Prep & Smart `SS.ipd` Prefetch Control (`AIWN_E2K_DEFAULT_IPD_POLICY`)

* **Switch**: `AIWN_E2K_DEFAULT_IPD_POLICY` in `c/e2kconfig.h` (default `1`), env `AIWN_E2K_IPD_POLICY`, AIR flag `AIR_E2K_OPT_IPD_POLICY`.
* **Rationale**: Per `docs/E2K_PREFETCH.md` and `relcc2/spec/isa/control-transfer.md`, omitting `SS.ipd` on E8C2 behaves like `ipd=3` (fetching 3×256 B = 768 B from L1I/L2), polluting L1I on cold/unlikely branches and short loops. Meanwhile, choosing `DISP+CT` purely on `e->n >= 5` emits 5-cycle prepares on 1-cycle wide VLIW regions, inserting idle `nop` stalls, and flushing on single-predecessor `AIR_NEXT` fallthroughs injects avoidable end-of-region #123567 padding packets.
* **Implementation**:
  * `estimate_region_cycles()` gates `DISP+CT` on ≥5 estimated issue cycles rather than raw IR op count, falling back to `IBRANCH` (zero speculative I-fetch, zero prepare wait) on short regions.
  * Sets `ipd=0` on cold bounds-check failure prepares (`AIR_BOUNDS_CHECK`) and `ipd=1` (1×256 B line) on conditional `DISP` branches and short `self_loop` preludes.
  * Avoids flushing/splitting VLIW scheduling regions across single-predecessor `AIR_NEXT` fallthrough blocks (`in_deg[k + 1] == 0`).
* **E8C2 Verification**: 12/12 AIR E2K tests pass, `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT audit passes (`283,020 → 282,671` named HCRT packets; **−548** total packets, **−531** 0-slot packets, **−5,656** padding bytes, **18.29%** slot utilization).

---

## Summary of `c/e2kconfig.h` Switches

All six optimizations are enabled by default in `c/e2kconfig.h` and can be toggled individually at compile time (`-DAIWN_E2K_DEFAULT_*=0`) or runtime (`AIWN_E2K_*=0`):

| Compile-time Switch (`c/e2kconfig.h`) | Runtime Override | Default | AIR Flag |
|---|---|---:|---|
| `AIWN_E2K_DEFAULT_ALLOC_RR` | `AIWN_E2K_ALLOC_RR` | `1` | `AIR_E2K_OPT_ALLOC_RR` |
| `AIWN_E2K_DEFAULT_GREG_SPILL` | `AIWN_E2K_GREG_SPILL` | `1` | `AIR_E2K_OPT_GREG_SPILL` |
| `AIWN_E2K_DEFAULT_V5_PIPES` | `AIWN_E2K_V5_PIPES` | `1` (on `__iset__ >= 5`) | `AIR_E2K_OPT_V5_PIPES` |
| `AIWN_E2K_DEFAULT_SCHED_LEVEL` | `AIWN_E2K_SCHED_LEVEL` | `2` | `AIR_E2K_OPT_SCHED_L1\|L2` |
| `AIWN_E2K_DEFAULT_IFCONV` | `AIWN_E2K_IFCONV` | `1` | `AIR_E2K_OPT_IFCONV` |
| `AIWN_E2K_DEFAULT_IPD_POLICY` | `AIWN_E2K_IPD_POLICY` | `1` | `AIR_E2K_OPT_IPD_POLICY` |
| `AIWN_E2K_DEFAULT_ADDR_FOLD` | `AIWN_E2K_ADDR_FOLD` | `1` | `AIR_E2K_OPT_ADDR_FOLD` |
| `AIWN_E2K_DEFAULT_FP_OPT` | `AIWN_E2K_FP_OPT` | `1` | `AIR_E2K_OPT_FP_OPT` |
| `AIWN_E2K_DEFAULT_CALLEE_SAVED` | `AIWN_E2K_CALLEE_SAVED` | `1` | `AIR_E2K_OPT_CALLEE_SAVED` |
| `AIWN_E2K_DEFAULT_TCO` | `AIWN_E2K_TCO` | `1` | `AIR_E2K_OPT_TCO` |
| `AIWN_E2K_DEFAULT_PLS_PRED` | `AIWN_E2K_PLS_PRED` | `1` | `AIR_E2K_OPT_PLS_PRED` |
| `AIWN_E2K_DEFAULT_HW_LOOP` | `AIWN_E2K_HW_LOOP` | `1` (on `__iset__ >= 5`) | `AIR_E2K_OPT_HW_LOOP` |
| `AIWN_E2K_DEFAULT_NUMA_MEM` | `AIWN_E2K_NUMA_MEM` | `1` | `MPOL_PREFERRED` local-node binding |
| `AIWN_E2K_DEFAULT_TYPED_LOCALS` | `AIWN_CIR_TYPED_LOCALS` | `1` | CIR typed locals (+`F64`, per-var escape) |
| `AIWN_E2K_DEFAULT_VALUE_ARGS` | `AIWN_CIR_VALUE_ARGS` | `1` | CIR value args (+`F64`) |
| `AIWN_E2K_DEFAULT_AOT_INLINE` | `AIWN_BLOCK_AOT_INLINE` | `2` | Multi-site AOT leaf inlining (`48` sites / `320` growth) |
| `AIWN_E2K_DEFAULT_JIT_INLINE` | `AIWN_BLOCK_JIT_INLINE` | `1` | JIT HCRT leaf inlining (`32` sites / `512` leaves) |
| `AIWN_E2K_DEFAULT_DAM` | `AIWN_E2K_DAM` | `1` (on `__iset__ >= 5`) | `AIR_E2K_OPT_DAM` (hardware DAM alias speculation) |
| `AIWN_E2K_DEFAULT_AAU` | `AIWN_E2K_AAU` | `1` (on `__iset__ >= 5`) | `AIR_E2K_OPT_AAU` (autonomous AAU/APB array streaming) |
| `AIWN_E2K_DEFAULT_EML` | `AIWN_E2K_EML` | `1` | MCST `libeml_*` BLAS/vector/tensor coprocessor dispatch |

---

## Wave 5: E2K-v5 Hardware Exploitation & Host Build (`D12–D16`)

* **MCST LCC Enforcement & Whole-Program EIR LTO (`CMakeLists.txt`, `c/CMakeLists.txt`)**:
  * Disallowed Clang on `e2k` (requires MCST `lcc`/`l++`).
  * Enabled MCST LCC `-fwhole` LTO by default (`AIWN_LTO=ON`) in non-Debug builds (`backend_c` and `backend_cxx` built as `OBJECT` libraries so all of `c/` and `vendor/air/` optimize together in `ecf_opt64`; `-g3` omitted under `-fwhole`). Shaves bootstrap wall time (`7319 -> 7213 ms`) and shrinks host `.text` by `112 KB`.
  * Enabled `AIR_EXPERIMENTAL_E2K_UNROLL=ON` by default on E2K so 4x INT+FP counted-loop unrolling (`AIWN_E2K_UNROLL=4`) is always compiled in.
* **`PLS0` (`landp`) Zero-ALU Predicate Fusion (`AIWN_E2K_DEFAULT_PLS_PRED`, `AIR_E2K_OPT_PLS_PRED`)**:
  * Added `PLS0` (`air_e2k_landp`) encoding/decoding (`AIR_E2K_D_PLS`), a dedicated 0-ALU `PLS_CHANNEL` in `e2k_sched.c`, `Uf()` disassembly in `Src/UAsmE2K.HC`, and `AIR_AND`/`AIR_OR` (De Morgan) compare-fusion in `e2k.c`.
  * Collapses compound checks like `0 <= z <= *db` in `GrHLine` from 6 serialized packets (2 compares + 2 `merged` + `andd` + `cmpedb 0`) to 2 compares + 1 zero-ALU `landp`, dropping `BENCH_RASTER` from `4.314s -> 4.134s` and eliminating 245 ALU slots across named HCRT functions.
* **E2K-v5 `%lsr`/`%lsr1` Hardware Counted Loops (`AIWN_E2K_DEFAULT_HW_LOOP`, `AIR_E2K_OPT_HW_LOOP`) & 4x INT+FP Unrolling (`e2k_unroll.h`)**:
  * Added `rwd %lsr`/`%lsr1` (`AIR_E2K_RWD`) and `ct %ctpr2 ? %NOT_LOOP_END; alc alcf=0, alct=1` (`air_e2k_ct_loop`, `AIR_E2K_CT_LOOP`) with MCST `gas` golden bundle tests in `test_e2k_encode.c`.
  * Matches both 1-block self-loops and HolyC's canonical 2-block `for` loops (`test` + `body -> JMP test`), eliminating per-iteration compare, `ibranch`, and `disp` from the loop kernel.
  * Extended `e2k_unroll.h` to allow floating-point ops and FP `AIR_LOAD`/`AIR_STORE` (`aux & 32`) and enabled `AIWN_E2K_UNROLL=4` for JIT.
  * E8C2 CPU 31 counted-loop results: `HW_SUM` `0.802s -> 0.535s` (`%lsr1`, **1.50x**) `-> 0.201s` (`+ UNROLL=4`, **4.00x**); `HW_ARR` `0.548s -> 0.329s` (**1.67x**) `-> 0.165s` (**3.32x**); `HW_DOT` (FP64) `1.099s -> 0.879s` (**1.25x**) `-> 0.414s` (**2.66x**).
* **Control-Speculative Loads (`ldd,sm`), 256B L1I Loop Alignment & Trampoline Threading**:
  * Inside `ifconv_emit_arm`, scalar loads writing block-local SSA temps now execute unpredicated with `,sm` (hoisting in parallel with the branch compare; diagnostic tags on untaken faults are ignored by predicated consumers without trapping, verified on E8C2 and matching MCST LCC). Drops `BENCH_RASTER` further to `4.100s` (**1.49x** vs pre-D7 baseline) and cuts 384 named HCRT packets.
  * Aligns loop headers landing in the last 64 B of a 256 B E8C2 L1I line, threads empty `AIR_JMP`/`AIR_NEXT` trampolines, keeps backward loop edges on `DISP+CT` (`ipd=1`), and raises loop `AirVar` promotion weight (`12x`, budget `32`).
* **NUMA-Aware Memory Policy & `IsValidPtr` (`AIWN_E2K_DEFAULT_NUMA_MEM`)**:
  * `e2k_numa_enter()` binds pinned worker threads to local DRAM via raw `syscall(SYS_set_mempolicy, MPOL_PREFERRED=1, ...)` (zero `libnuma` dep).
  * `IsValidPtr()` on E2K Linux uses `slab_contains()` fast path followed by raw `syscall(SYS_get_mempolicy, MPOL_F_ADDR=2)` instead of `msync()`.
* **E8C2 Final Verification Gates**: 11/11 AIR E2K unit tests, `test_config_defaults.sh`, `test_numa.c` (32 cores), `ssa_oracle.HC` (`6EFB5E488CC9F285`), 1,642-fn `test_aot_text.sh` (`237,891` named pkts vs `279,413` stock, `-14.9%`, `HCRT2.BIN` `-329 KB`), and paired CPU 31 kernels (`BENCH_MAT4X4` `0.131s`, `BENCH_RASTER` `4.100s`, `BENCH_DIAMOND` `0.351s`, `BENCH_CALLS` `0.257s`) all PASS.

---

## Wave 6–7: `lperf`-Driven Fixed-Point Push (`D17–D21`)

Hardware PMU profiling (`lperf --count TICKS,EXEC,BUB_B_NOP,IB_NO_COMMAND,BUB_E2_MEM,BUB_E2_OPND`) on `run_kernels.HC` showed `34.5% BUB_B_NOP` (2.69B stall cycles) and `13.2% IB_NO_COMMAND` (1.03B branch bubbles) vs only `1.3% BUB_E2_MEM`. Disassembling `Mat4x4MulXYZ`, `BenchDiamondLoop`, `GrHLine`, `ArrSum`, and `DotFP` led to five targeted fixes:

* **Cross-Block Anti-Dep RR Allocator (`e2k_alloc.c`)**: Kept `high` and `cursor` persistent across blocks under `AIR_E2K_OPT_ALLOC_RR` (`cushion=64/40`, `dead_dist=128/48`) so both arms of an if-converted diamond and merged fallthrough blocks receive disjoint physical GPRs instead of serializing on shared temps.
* **`[base + idx]` Register+Register Address Folding (`e2k.c`)**: Extended `e2k_fold_addr()` to fold 64-bit `AIR_ADD(base, idx)` directly into `ldd`/`std [base + idx]`, eliminating `addd` + 1 cycle on every array access.
* **Predicate Inversion & `cmpandedb` Fusion (`e2k.c`)**:
  * Fused `AIR_ZERO(pred)` and `AIR_ICMP(pred, 0, EQ/NE)` directly into `invert_cond(pred)` / `pred` with zero instructions (eliminating double-negation `merged` + `cmpedb 0` chains after `landp`).
  * Fused single-use 64-bit `(a & b) == 0` / `!= 0` into E2K `cmpandedb` (`AIR_E2K_CMPANDEDB`).
  * Widened `AIR_VSET` coalescing across intervening dead/non-conflicting ops.
* **Hyperblock `%lsr1` Counted Loops (`e2k.c`)**: Extended `match_hw_loop_2blk()` to lower multi-block single-entry/single-exit if-convertible counted `for` loops (including HolyC's rotated constant-bound loops like `BenchDiamondLoop`) into single-region E2K-v5 `%lsr`/`%lsr1` hardware loops.
* **Unconditional `DISP + CT` Dominance (`e2k.c`)**: For 100%-taken `AIR_JMP`, `DISP + CT` (`max(R, 5)` cycles, `ipd=1` on short blocks) strictly beats `ibranch` (`R + 6` cycles) for all `R >= 1`. Slashed `lperf` `IB_NO_COMMAND` by **-58%** (`1.07B -> 448M` ticks).
* **Evaluated & Declined**:
  * `fmul_addd`: verified on E8C2 (`timing-e8c2.yaml` + MCST LCC) to be an 8-cycle 2-pipe combined op rather than a 4-cycle FMA (LCC emits `fmuld` 4c + `faddd` 4c).
  * Speculative guard-compare hoisting across `AIR_JNZ`: tested and reverted (neutral `3.682s` runtime, `+186` static ALU slots).
* **Final Fixed-Point E8C2 Results (CPU 31, LCC `-fwhole`)**:
  * `BENCH_MAT4X4`: **`0.1257s`** (**4.01x** vs pre-D7 baseline `0.504s`)
  * `BENCH_RASTER`: **`3.682s`** (**1.66x** vs `6.115s`, `lperf` `TICKS` `7.81B -> 6.88B`, `IB_NO_COMMAND` `-58%`)
  * `BENCH_DIAMOND`: **`0.1604s`** (**6.25x** vs `1.003s`; `16.0 c/it` vs `12c` irreducible FP critical path = 75% of theoretical silicon limit)
  * `BENCH_CALLS`: **`0.2573s`** (**2.48x** vs `0.639s`)
  * Counted loops (`%lsr1` + 4x INT+FP unroll): `HW_SUM` **`4.00x`**, `HW_ARR` **`3.62x`**, `HW_DOT` (FP64) **`2.85x`**
  * Named HCRT (1,642 fns): `289,275` ALU slots (down from `307,168` stock), all gates PASS.

## Deliverables 7–11: VLIW Memory/FP Folding, Wide RR, Per-Variable Typed Locals, `%g26..%g31` Callee-Saved Bank, JIT TCO & Host Flags

* **D7 (`AIWN_E2K_DEFAULT_ADDR_FOLD`)**: Folds `[base +/- imm]` address expressions directly into E2K `ldd`/`std` displacements (`src2`), eliminating separate `addd` instructions and critical-path hops, and tags non-escaping 8-byte aligned frame slots with disjoint scheduler `.memory` buckets so independent stack accesses co-issue without false `#123567` serialization.
* **D8 (`AIWN_E2K_DEFAULT_FP_OPT`)**: Exact IEEE-754 compile-time folding for `AIR_I2F`/`AIR_U2F` immediates (e.g. `GR_SCALE = 0x100000000`), bit-exact normal power-of-2 `AIR_FDIV -> AIR_FMUL` strength reduction (replacing 14-cycle 1-pipe `fdivd` with 4-cycle 6-pipe `fmuld`), integer power-of-2 `MUL`/`UDIV`/`UMOD` shift/mask lowering, RHS-immediate integer comparisons (`SGE`/`SGT`/`UGE`/`UGT` inversion to avoid `src1` literal materialization + 2-cycle stall), and rotating predicates/temps in `floating()` (`AIR_F2I`/`AIR_F2U`/`AIR_U2F`).
* **D9 (`TYPED_LOCALS` + `VALUE_ARGS` + Wide RR + VSET Coalescing + Prologue Merge)**: Extends CIR typed locals and value args to `RT_F64` and enables them by default on E2K; refines `finish_typed_locals()` to disqualify only the specific local taken by `IC_ADDR_OF`/`IC_TYPECAST` instead of aborting the whole function (unlocking register promotion for `GrHLine`/`GrVLine` inner-loop variables); widens RR allocator cushion (`48` leaves / `32` non-leaves) and anti-dependency distance (`64`/`32`) so 12-load chains like `Mat4x4MulXYZ` pack into 4-load and 6-wide VLIW packets; coalesces single-use ALU/FP/load ops directly into destination `AirVar` GPRs; generalizes compare-to-branch predicate fusion; and merges `prologue()` into block 0.
* **D10 (`AIWN_E2K_DEFAULT_CALLEE_SAVED` + `AIWN_E2K_DEFAULT_TCO`)**: Establishes `%g26..%g31` (6 `WD.size`-independent, Linux 6.1 signal-safe local globals) as a callee-saved guest register bank preserved across guest calls, native C thunks (`e2k_gateway.S`), and jump-only `setjmp`/`longjmp`/`task_save` (`AirE2kContext`), saving up to 6 hottest non-leaf `AirVar`s once in prologue/epilogue with zero per-call save/reload traffic (zero overhead in leaves). Adds jump-only JIT tail-call optimization (`AIR_E2K_OPT_TCO`) verified to 1,000,000 recursion depth in O(1) stack.
* **D11 (E2K Inlining & Host Compiler Flags)**: Widens AIR leaf inliner limits on `__e2k__` (`24` values, `64` source values, `8` args, `2048` caller values, `VSET`/`VGET` `VALUE_ARGS` template extraction) and sets `-march=elbrus-v5 -mtune=elbrus-8c2 -funroll-scale=2.0` for LCC in `CMakeLists.txt`.

## Paired Native E8C2 Runtime Verification (All-Off Stock vs All-On Defaults)

Measured on E8C2 rev 3, pinned to CPU 31 (`taskset -c 31`), alternating `stock -> opt -> opt -> stock` with matched HCRT images (all checksums bit-for-bit identical):

| Kernel | All-Off Stock (mean) | New Defaults (mean) | Speedup | Checksum |
|---|---:|---:|---:|---:|
| `BENCH_MAT4X4` (2M `Mat4x4MulXYZ`) | `0.5041 s` | **`0.1579 s`** | **3.19x (-68.7%)** | `-1086309778` |
| `BENCH_RASTER` (200x `GrHLine`+`GrVLine` 640x480) | `6.1148 s` | **`4.5768 s`** | **1.34x (-25.2%)** | `14420` |
| `BENCH_DIAMOND` (15M branchy INT+FP loop) | `1.0029 s` | **`0.3512 s`** | **2.86x (-65.0%)** | `5590367486719143120` |
| `BENCH_CALLS` (5M `CallMid` -> 2x `CallLeaf`) | `0.6385 s` | **`0.2641 s`** | **2.42x (-58.6%)** | `5418865582298589705` |
| `TailSum(1000000, 0)` (JIT TCO) | stack overflow | **`0.0221 s`** | O(1) stack (22 ns/call) | `500000500000` |

* **Correctness gates**: 8/8 standalone AIR E2K tests (`air_e2k_alloc`, `encode`, `sched`, `backend`, `bridge`, `thunk`, `arith`, `task`), `test_config_defaults.sh`, `ssa_oracle.HC` (`6EFB5E488CC9F285`), and 1,642-function `test_aot_text.sh` (`237,126` named packets, `287,846` occupied slots, `21,271` local targets, `166` source labels). Full 14,878-function HCRT dropped from `430,910` to `364,396` packets (`-15.4%`), full 6-wide VLIW packets rose `2.55x` (`1,859 -> 4,741`), and total code shrank by `610 KB` (`6,355,688 -> 5,744,880 B`).

---

## Wave 8 (Waves A–H): Parser/CIR Locality, C Hash Table, Direct Symbol Import, NUMA/mimalloc Heap & E2K Prologue/Epilogue Coalescing

`lperf --prof TICKS` of `-db` bootstrap on E8C2 CPU 31 revealed ~70% of bootstrap time in frontend lexing/parsing, `c/hash.cc`, `CIR`, allocator lock/queue churn, and E2K encoder/scheduler overhead. Iterative optimization across Waves A–H reduced `-db` bootstrap from **`7,500 ms` -> `5,842 ms`** (`-fwhole` LTO, **`-22.1%` / 1.28x faster**; `5,879 ms` non-LTO) and HCRT warm startup (`-f exit.HC`) to **`20 ms`** (`153 ms` cold vs `389 ms` prior):

* **Contiguous Apter-Tree CIR & L2-Tuned Chunk Slabs (`c/cir.h`, `c/cir.c`, `Src/CompilerA.HH`, `cranelift_backend/src/lib.rs`)**:
  * Tuned `CIR_CHUNK_BITS = 8` (256 nodes = 22.5 KiB — keeping 4+ nested `CodeCtrlPush`es inside E8C2's 512 KiB L2 cache while preserving a contiguous `a->nchunk == 1` fast path), synced across C, HolyC, and Rust.
  * Added per-thread `CIRChunk` + `CIRArray` recycling pools with 88 B per-node zeroing, eliminated O(N^2) `CIR_OrderInsert`/`CodeCtrlAppend` shifts with O(N) `CIR_RebuildOrder()`, added flat 256-entry `cir_arity_lut`, single-walk chained comparison lowering in `c/optpass.c`, and disabled legacy Full CIR on E2K (`#if AIWN_BLOCK_E2K return 1;`).
  * Eliminated `CirOrderInsert`/`CirOrderRemove` churn and C-gateway `Bt()` calls in `Src/Lex.HC`, `Src/AIWNIOS_PrsExp.HC`, `Src/AIWNIOS_CodeGen.HC`, `Src/PrsStmt.HC`, and `Src/PrsVar.HC` (`Lex.HC` uses a 256-byte `lex_ct[256]` lookup table + inline bit tests while leaving `char_bmp_*` and `{L,}Bt{s,c,r}` intact; `Lex` Stage-2 ticks dropped `3,970 -> 2,324`, `STK_LBtr` `925 -> 0`, `STK_Bt` `-75%`).
* **Custom L1d-Aligned C Hash Table, Lazy Keyword Cache & Direct `HcCHashTable` Import (`c/hash.cc`, `c/lex.c`, `c/parser.c`, `c/hc_ir_mirror.h`, `c/loader.c`)**:
  * Replaced `absl::flat_hash_map` with 32-byte L1d-cache-line `Slot` open addressing, single-pass 8-byte SWAR `hash_cstr` + `eq_inline`, per-table `type_mask`, and a 2048-bit `define_bloom[32]` filter for `HTT_DEFINE_STR` (`HashFind` `-45%`, `memcmp` `-85%`, `.plt` `-51%`).
  * Added `CLexer.cur_kw`/`cur_kw_valid` lazy per-token keyword caching (`Lex` ticks `34 -> 17`), merged `HTT_GLBL_VAR | HTT_FUN` lookups, cached `PrsPrimCache` primitive classes (`I64i`/`U64i`/`F64`/`U8i`), and deduplicated FFI thunks across `CHashFun` and `CHashExport` in `__PrsBindCSymbol` (`HCRT2.BIN` `-4 KiB`).
  * Eliminated FFI callbacks during startup symbol export via direct C-side `HcCHashTable` insertion (`ImportSymbolsToHolyCDirect` in `c/hc_ir_mirror.h`, fixing signed arithmetic shift parity in `HcHashMix`).
* **NUMA-Aware + mimalloc-Inspired Allocator & Gated `air_valid` (`c/mem.c`, `c/backend/block_lower.inc`, `vendor/air/`)**:
  * Strictly preserving `CMemUnused`/`CHeapCtrl`/`HeapWho()` compatibility: added `slab_data_node[16]` with Linux `SYS_getcpu` + `SYS_mbind(MPOL_PREFERRED)` so remote NUMA sockets allocate/recycle local DRAM cleanly, NUMA-partitioned `mem_arena_hint`, 64-bit `ACQUIRE`/`RELEASE` arena bit-locks, single-thread lock bypass before `SpawnCore()`, inline queue ops, a 16-entry `mem_size_class[(cnt - 1) >> 6]` direct LUT, and `AIWN_VERIFY_CODE` gating for `air_valid()` (`air_valid` `1.96% -> 0%`, `QueRem` `0%`, `__AIWNIOS_MAlloc` `-50%`).
* **E2K Encoder Fast-Accept, Scheduler Scratch Reuse, Packet-0 Prologue Fusion & Epilogue Hoisting (`vendor/air/src/e2k_encode.c`, `e2k_sched.c`, `e2k.c`)**:
  * Added fast upper-bound `accept()` before full `layout()`/`pack_literals()` (`pack_literals` `-54%`), `_Thread_local SchedScratch` + early-exit critical-path heuristic + lazy `schedule_bytes()` (`air_e2k_schedule_ex` `8.5% -> 5.54%`), Packet-0 `subd SP`/`subd FP`/`std FP`/`std LINK` prologue fusion + label-safe `keep_pro_open`, and hoisting `ldd LINK` + `movtd %ctpr3` to the top of non-call `AIR_RET` blocks so return prep overlaps the 9-cycle `movtd -> ct` shadow and callee-save restores.
* **E8C2 Final Verification Gates (CPU 31, LCC 1.29.16 `-fwhole` LTO)**:
  * **27/27 AIR tests PASS** (`ctest` 100%) and **10/10 native Bazel AIR tests PASS** (including `AIWN_VERIFY_CODE=1` checks).
  * **1,643-fn `test_aot_text.sh` PASS**: `236,528` packets, `289,374` ALU slots, `21,335` local targets, `167` source labels in 93 functions (`HCRT2.BIN = 5,975,731 B`).
  * **`ssa_oracle.HC` PASS**: `digest=6EFB5E488CC9F285`.
  * **Kernels**: `BENCH_MAT4X4` **`0.12579s`** (`-1086309778`), `BENCH_RASTER` **`3.68225s`** (`14420`), `BENCH_DIAMOND` **`0.16041s`** (`5590367486719143120`), `BENCH_CALLS` **`0.27071s`** (`5418865582298589705`).

---

## Wave 9: Hardware `AAU`/`APB`, `DAM` Alias Speculation, MCST `libeml_*`, `relcc2` YAML Timings & Dual-Polarity Predicated `AIR_SELECT` + Wired Leaf Inlining

* **On-Chip Autonomous Array Access Unit (`AAU` / `APB`, `AIR_E2K_OPT_AAU`, `AIWN_E2K_DEFAULT_AAU`)**:
  * Lowers up to 2 read-only affine streams in counted `%lsr1` loops (`e2k.c`, `e2k_encode.{h,c}`, `e2k_decode.{h,inc}`, `e2k_sched.{h,c}`, `Src/UAsmE2K.HC`) into 16-byte `.Lapb` `fapb` descriptors (`asz=5` 2 KiB per APB half `APS0`/`APS1`), `aaurws`/`aaurwd` 64-bit v5 stream setup, `%lsr`/`%lsr1` written strictly before `bap` (preserving signal/trap APB recomputation), 22-cycle prefill lead, 0-ALC `AAS` `mova{b,h,w,d}` half-syllable unpacking (5-cycle consumer latency), and post-loop `{ disp %ctpr2, 0; aaurws,2 %zero, %aabf0 }` teardown.
  * Live E8C2 CPU 31 `BENCH_AAU_DRAM_128MB` (2 × 64 MiB DRAM dot product): **`206.41 ms (0.65 GB/s) → 67.98 ms (1.97 GB/s)` = `3.04× speedup`**, bit-exact.
* **On-Chip `DAM` (Dynamic Access Disambiguation Memory, `AIR_E2K_OPT_DAM`, `AIWN_E2K_DEFAULT_DAM`)**:
  * Hoists loads across preceding may-alias stores within VLIW regions into a speculative lock load (`ld*,sm mas=0x4` in `ALC0/3`) and an in-place store-separated check load (`ld* mas=0x3` in `ALC2/5`, avoiding 12-bit 4 KiB false `DAM_BELL_STORE_CONFLICT`, 1c/2c intact latency), plus epilogue `mmurw,2 %zero, %dam_inv` (`std,2 0,0,%zero, mas=0x1f`).
  * Hoists **`4,567` loads** across may-alias stores in `HCRT2.BIN`; live E8C2 CPU 31 `BENCH_DAM` (20M iters): **`254.01 → 240.62 ms` (`1.06×`)**, bit-exact on exact & 4-byte partial overlap.
* **Preinstalled MCST `libeml_*` Tensor / BLAS Acceleration (`c/platform/e2k_eml.inc`, `AIWN_E2K_EML=1`)**:
  * Lazy `dlopen` dispatch to `libeml_algebra.so` (`< 64³` single-threaded GEMM) and 32-core NUMA-tuned `libeml_algebra_mt.so` (`>= 64³` GEMM), `libeml_vector_mt.so`, and `libeml_tensor_mt.so` while keeping `3×3` `GrBatch` on the 1-pass inline AAU+QPF path (**`116.3 µs/frame` = `8,598 FPS`** for 16K verts):
  * Live 32-core E8C2 results: `NNPAMatMulF32` (`1024²`) **`2,934.80 → 9.93 ms` (`216.3 GFLOPS`, `295.5×`)**; native IEEE-754 FP64 `NNPAMatMulF64` (`1024²` `cblas_dgemm`) **`2,941.69 → 9.23 ms` (`232.8 GFLOPS` = 81% of 8SV peak, `318.7×`, `err=0.00e0`)**; `NNPASoftmaxF32` (`1024²`) **`65.69 → 1.26 ms` (`52.1×`)**; `NNPAGeluF32` (1M) **`78.62 → 2.80 ms` (`28.1×`)**.
* **`OpenE2K/relcc2` YAML Timing & ALC5 Divider Tables (`vendor/air/tools/gen_e2k_timings.py` → `src/e2k_timings.inc`)**:
  * Script-generated 118-opcode × `[v3, v5, v6]` exact own/cross-cluster latencies (to int, FP/packed, store-data, predicate/PLS/CT) and 8-cycle shift-register ALC5 divider gap conflict masks from `OpenE2K/relcc2` YAML tables.
* **Dual-Polarity `AIR_JNZ` Predication, Diagnostic-Safe `merged,sm`, & Wired AOT/JIT Leaf Inlining**:
  * Admitted `AIR_ARG`, `AIR_SELECT` (`merged,sm`/`merges,sm` into non-coalesced SSA temps under `active_guard`), `AIR_FSQRT`, and `AIR_U2F(u32)` into `ifconv_arm_ok()` (36 ops, `HYPER_MAX_BLOCKS=14`, `HYPER_MAX_LANDP=10`); added dual-polarity explicit 2-target `AIR_JNZ` matching across diamonds, nested hyperblocks, and `%lsr1` loops; widened rotating-predicate forwarding across intervening `AIR_SELECT`s (`16` entries, `48` ops). Live E8C2 CPU 31 `BENCH_PRED_CLAMP_20M`: **`388.56 → 239.69 ms` (`1.62×`)**.
  * Wired `air_aot_inline_tiny_calls`, `air_jit_inline_leaves`, and `AiwnAotInlineRemember` (`36` values, `12` blocks, `4` branches, `512` leaves, `1024B` code cap) into `air_try_e2k()` (`c/backend/targets.inc`) with validated `AIRJTLF1` trailer support in `c/loader.c`, `test_aot_text.c`, and `check_frontend.py`.
* **Live E8C2 Verification**: 12/12 native AIR E2K CTests, full native `test-native.sh` (32-core `MP_THREADS_PASS`, 39/39 `DOLNET_E2E`, `FUZZ_DOLNET_NET_PASS`, Tinkwanios, `check_frontend.py`, `check_uf.py`, `check_bounds.py`, `test_uring.sh --require`), `ssa_oracle.HC` (`6EFB5E488CC9F285`), and **1,744-fn `test_aot_text.sh` PASS** (`246,675` named packets vs `260,904` in D12 despite `+102` functions, `320,329` occupied slots = **`21.64%` VLIW slot utilization**).

---

## Wave 10: `relcc2` Timing/Hazard Fixes, 32B/iter QPF SIMD `AIR_BLIT_KEY8`, O(1) PIC Switch Trampolines, `ctcond` Type-9 & `PLS0..PLS2`, `GETFD`/`GETFZD`, Cross-Arch Global SSA/LICM + Timing-Table RegAlloc/ISched & 32-Core `BATCH-E2K`

* **Wave 10A (`relcc2` Hardware Timing, Hazard & Policy Fixes)**:
  * AAU signed 32-bit IV `sxt 2`, `e->private_frame` guard for frame stores, and constant trip threshold `>= 64`.
  * DAM `LOCK -> CHECK` `1c` + `CHECK -> use` `2c` (finding **I11** safe) and dropped redundant `+5c` `AIR_RET` `mmurw %dam_inv`.
  * `gen_e2k_timings.py` / `e2k_timings.inc`: widened `div_mask` to `uint16_t` (`FSQRTS` full E8C2 `0x0f1f` gap mask), fixed `QP*` cross-cluster `4c`, FP64->`QP*` `6c`, `FSTOFD`/`FDTOFS` `4/6c`, `PLS->PLS` `1c`, `UDIV`/`SDIV` `13c/15c`, and `QPSGN2MSKB` `4c`.
  * `e2k_sched.c`: capped `LDQP <= 1/bundle` on `v5`, modeled 32B-line same-bundle store+load and fixed-address 64B store-bank conflicts (exempting moving `CT_LOOP` streams per `timing.md:816`), refined WB `forbid`, and relaxed v3/v4 `#123567` constraints on `iset >= 5`.
  * Enabled `AIR_PREFETCH` (`ldb,sm %empty`), `AIR_WORD_BUILTIN` (`POPCNT`/`CTZ`/`BSR`/`ROR`), 2c `FMIND`/`FMAXD`, widened `AIR_E2K_LINK_BYPASS` to `192` GPRs under `ALLOC_RR`, and enabled `AIWN_GR_HAVE_V4I32` 16-pixel SIMD depth rasterizer on `__e2k__ && __iset__ >= 5`.
* **Wave 10B (Unused E8C2 v5 Hardware Features)**:
  * **32B/iter QPF SIMD `AIR_BLIT_KEY8`**: Encoded/decoded/scheduled `QPPACKDL`, `QPSWITCHD`, `QPAND`, `QPANDN`, `QPOR`, `QPXOR`, `QPCMPEQB`, `QPSGN2MSKB`; lowered `AIR_BLIT_KEY8` to 2×128-bit L1D `ldd`+`qppackdl`+`qpcmpeqb`+`qpand`/`qpandn`/`qpor`+`qpswitchd` `%lsr1` loop + branch-free predicated `%lsr1` byte tail + forward-overlap guard; unblocked `IC_BLIT_KEY8` on E2K.
  * **O(1) PIC `AIR_SWITCH` Trampoline Tables + 4-way Parallel `CMPEDB`**: Dense switches (`count >= 5`, `span < 128`, density `>= 50%`) emit `subd` + range guard + `rrd %ip` + `shld 4` + `addd` + `movtd %ctpr1` + `ct %ctpr1` into 16-byte unconditional `ibranch` trampoline slots (MCSTBug-146897-safe and `test_aot_text`-clean); small 2–4 arm switches evaluate all `CMPEDB`s in 1 parallel bundle.
  * **`ctcond` Type-9 (`%MLOCK || [~]%cmpN`, `AIR_E2K_OPT_T9_BRANCH`)**: 0-cycle not-taken guards for `AIR_BOUNDS_CHECK`, `blit_key8`, and `AIR_SWITCH` range/split checks; auto-enabled on real Elbrus silicon via one-time cached `/proc/cpuinfo` probe in `aiwn_env_snapshot()` while staying off under community `qemu-e2k` (which hits a TCG bug at `translate.c:6032`). Disassembled in `Src/UAsmE2K.HC`.
  * **Full 3-Syllable `PLS0..PLS2` 2-Level Predicate Trees & `GETFD`/`GETFZD`**: Added `air_e2k_landp3`/`air_e2k_landp4` (1-cycle 3/4-way boolean trees, 0 ALCs) and 1-cycle `GETFD`/`GETFZD` (`0x74`/`0x75`) bitfield extract & shifted-mask fusion.
* **Wave 10C (Cross-Arch Middle-End, Timing-Table RegAlloc/ISched & 32-Core `BATCH-E2K`)**:
  * Wired `air_global_ssa_policy` + 2-round `air_licm` into `e2k.c:generate()` (plus `AIR_TRAP` trailing self-`ibranch`), enabled `enable_unroll`, `bootstrap_licm`, JIT `AIR_E2K_SSA_FRAME`, cross-arch middle-end opt flags, and `AIR_EXPERIMENTAL_E2K_PACKED=1` (`AIWN_E2K_DEFAULT_PACKED=32`/`BANKS=4` on `v5+`).
  * Updated `e2k_alloc.c` to query `air_e2k_timings` for producer latency + CFG loop depth (weighting spill benefit and scaling anti-dep `dead_dist`) and `e2k_sched.c` Pass 1 to use exact `air_e2k_timings` latency, `div_mask` boost, and cycle-delta cluster preference.
  * Extended `CL_AotNativeBatch*` (+ `CL_AotNativeBatchPad`) to `AIWN_BLOCK_E2K` with 32-core parallel worker pool, `air_function_clone()` (eliminating in-place double-mutation), and worker-parallel `air_e2k_decode()` exact target extraction.
* **Live 32-Core E8C2 Verification (CPU 31, LCC 1.29.16)**:
  * **`HOLYC_GRBLOT_500x640x480`**: `2.0317 s` (`246.1 FPS`) → **`0.1450 s` (`3,447.8 FPS`, `14.01×` faster**, `1.06 GB/s` 1-core).
  * **`BENCH_DIAMOND` (15M)**: `0.4963 s` → **`0.0902 s` (`5.50×` faster)**.
  * **`HCRT2.BIN` (`test_aot_text.sh` 100% PASS)**: `1,746` named functions, **`239,393` packets** (`-7,282` vs Wave 9's `246,675`), `316,448` occupied slots (**`22.03%` VLIW slot utilization**), `23,788` local targets, `152` source labels; serial code shrank `-54 KB` (`55E4D8 -> 551208`).
  * **`BATCH32` `-db` bootstrap**: `6,832 ms` (serial) → **`6,262 ms`** (32-core parallel); all live HolyC suites PASS (`MATH_F64_PASS`, `TCO_PASS`, `MP_THREADS_PASS` 32c, `E2K_SSA_HCRT_PASS` digest `6EFB5E488CC9F285`), 5/5 E2K CTests, and 48 live `qemu-e2k -cpu elbrus-v5` executions.
