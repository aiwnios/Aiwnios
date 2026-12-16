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

---

## Deliverable 1: Anti-Dependency-Aware Round-Robin Allocation (`AIWN_E2K_DEFAULT_ALLOC_RR`)

* **Switch**: `AIWN_E2K_DEFAULT_ALLOC_RR` in `c/e2kconfig.h` (default `1`), env `AIWN_E2K_ALLOC_RR`, AIR flag `AIR_E2K_OPT_ALLOC_RR`.
* **Rationale**: The legacy allocator in `vendor/air/src/e2k_alloc.c` greedily picked the lowest free GPR (`r16`, `r17`, …) on every definition. On E2K's 6-wide in-order VLIW pipeline, immediate register reuse injects artificial WAW/WAR anti-dependencies that serialize independent instruction chains. Additionally, `GPR_LIMIT` capped allocation at 100 GPRs, leaving `%b[36..127]` (92 hardware registers) unused.
* **Implementation**:
  * `air_e2k_allocate_ex()` tracks the death point of each register's previous owner and selects the least-recently-freed register in round-robin order.
  * Within a small anti-dependency cushion (`+24` GPRs in leaves, `+16` in non-leaves — free in our single-window jump ABI while active windows fit the 224-GPR file, per `relcc2/spec/abi/registers.md`), fresh lanes are preferred over lanes that died fewer than 6 IR ops ago.
  * Widens the allocation ceiling from 100 to 192 GPRs (`%r0..%r63` + `%b[0..127]`, `rbs=32`).
* **E8C2 Verification**: 12/12 AIR E2K tests pass (including `round_robin()` and 400 randomized multiblock functions), `ssa_oracle.HC` digest `6EFB5E488CC9F285`, 1,642-function HCRT text/label audit passes, −585 HCRT packets, +1,793 wide (3..6-slot) packets.
