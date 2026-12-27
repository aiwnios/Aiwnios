# Model Checking & Formal Verification

Aiwnios verifies its multicore scheduler, POSIX/WASM sleep-wake protocols, shared heap and CIR arenas, BSD W^X twin-alias B-trees, real-macro big-endian `s390x` bitop consistency, AIR compiler invariants, 3-tier JIT/PGO concurrency, and custom sorting algorithms out-of-tree under `/tmp`, leaving zero build artifacts in the repository.

## Quick Start

```bash
# Full suite: constants check, all 4 Aiwnios TLA+ TLC2 specs, exhaustive C11
# state-space verifiers, real-code ASan+UBSan & TSan suites, and AIR's own
# decoupled verification suite (AirTierPgo.tla + real-header sort harness +
# Tier/PGO MC)
./scripts/verify-models.sh

# Fast inner loop (constants check + real-code ASan+UBSan & TSan harnesses, skipping TLC2)
./scripts/verify-models.sh --real-only

# Include Frama-C WP proofs (when Frama-C + Z3 are installed)
./scripts/verify-models.sh --frama-c

# Run AIR's standalone decoupled verification suite directly
./vendor/air/scripts/verify-models.sh
```

Both `scripts/verify-models.sh` and `vendor/air/scripts/verify-models.sh` verify the pinned `tla2tools.jar` (`v1.8.0`) SHA-256 checksum (`b6cd3c359d6b9f5ee8af6699fb8e0e87606cbbff644954fbe79fd8f4b68da6f7`) on both cached and downloaded copies.

Keep the default `parallel` collector for TLC. `AIWN_TLA_GC=zgc` (also honored by the Win32 and BSD/POSIX helper scripts) is available for experiments, but on the i9 it was **slower** for `AiwnSchedWasm` (196.6 s, 11.3 GB RSS) than `parallel` (134.8 s, 2.8 GB RSS). `serial` and `g1` are also accepted.

GitHub CI runs the fast real-code/model-checking gate (`verify-models.sh --real-only`) on ordinary pushes that touch `tests/mc/` or the verification scripts. Full TLA+ TLC is expensive (dominated by `AiwnSchedWasm` and `AiwnSrcFull`) and runs on `workflow_dispatch suite=mc` or on pushes that change `tests/specs/*.tla`, `tests/specs/*.cfg`, or `vendor/air/specs/`. Run the full suite locally on a many-core host for pre-push verification.

## What `scripts/verify-models.sh` Runs

0. **`python3 tests/specs/check_constants.py`**:
   Cross-checks bit-index, layout, and shadow-poison constants across `Src/KernelA.HH`, `Src/Sched.HC`, `c/cir.h`, `c/aiwn_mem.h`, `c/mem.c`, ALL 4 TLA+ specs (`AiwnSchedWasm.tla`, `AiwnSrcFull.tla`, `AiwnMemCir.tla`, `AirInvariants.tla`), and `tests/mc/mc_holyc_real.c` (plus checks for `TASKf_*` bit collisions), failing loudly on any drift.
1. **TLA+ Model Checking (TLC2)**:
   Runs TLC2 on all 4 `.tla`/`.cfg` pairs in `tests/specs/`:
   - `tests/specs/AiwnSchedWasm.tla` — Multicore `JobQue`/`CoreAPSethTask`, 3-state futex sleep/wake, `BreakLock`/`BreakUnlock`, and WASM JSPI worker ownership + `WAKE_KILL`.
   - `tests/specs/AiwnSrcFull.tla` — Full `Src/WinMgr.HC`, `Src/GrScrn.HC`, `Src/Job.HC`, `Src/MultiProc.HC`, `Src/KTask.HC`, `Src/Sched.HC` interaction invariants (`Inv_NoLeakedJobLock`, `Inv_RefreshSemaConsistent`, `Inv_ScrnUpdatedValid`, `Inv_NoZombieParkedStack`, and liveness properties).
   - `tests/specs/AiwnMemCir.tla` — Buddy slab coalescing, 32-byte SWAR `CHashTable` linear-probe/rehash/tombstones, and `CIRArray` chunk/order invariants.
   - `tests/specs/AirInvariants.tla` — AIR `structured_loops()` CFG/WASM-stack soundness and `wasm_match_mem_offset` + `-a` shadow bounds soundness.
2. **Exhaustive C11 State-Space Verifiers (ASan + UBSan)**:
   - `tests/mc/mc_air_exhaustive.c` — Exhaustive CFG/WASM-stack & 64-bit memory-offset state explorer.
   - `tests/mc/mc_c_invariants.c` — Standalone and real-linked (`c/cir.c` + `c/hash.c`) state-space invariant checker.
3. **Real-Code Model Checking (ASan + UBSan AND TSan `-fsanitize=thread`)**:
   - `tests/mc/mc_air_real.c` (ASan+UBSan) — Directly `#include`s `vendor/air/src/wasm.c`; exhaustively tests `structured_loops()` across all `N=1..5` CFGs (including all ordered `AIR_SWITCH` pairs `t1 != t2`, covering both `case < default` and backward `default < case` topologies) and `33.66M` `wasm_match_mem_offset` pairs.
   - `tests/mc/mc_c_real.c` + `mc_c_real_mem.c` + `mc_c_real_multic.c` + `mc_c_real_wasm_owner.c` (**ASan+UBSan AND TSan**) — Directly links/includes real `c/hash.c`, `c/cir.c`, `c/cque.c`, `c/mem.c`, `c/platform/multic_posix.inc`, and `c/wasm_state.c`, verifying against oracle models and concurrent thread stress.
   - `tests/mc/test_bsd_wx_tree.c` (**ASan+UBSan AND TSan**) — Directly `#include`s real `c/platform/mem_bsd_wx.inc` for both OpenBSD (`mquery` + `shm_mkstemp`) and NetBSD (`PROT_MPROTECT` + `MAP_REMAPDUP`), verifying seqlock L1 cache, order-8 B-trees, and 4-reader/2-mutator concurrency.
   - `tests/mc/mc_s390x_bitops.c` (**ASan+UBSan AND TSan**) — Instantiates the real `__s390x__` branch of `c/aiwn_asm.h` on any host (`AIWN_BE_BIT_FLIP` + `Bt/LBt/Btc/Btr/Bts/LBtc/LBtr/LBts`): asserts the `_Generic` mapping (`int16_t*`→8, `int32_t*`→24, `int64_t*`/`long long*`→56, every const/volatile qualifier, default→0), exhaustively checks `1/2/4/8`-byte big-endian bit locations against an independent byte-reversal oracle (never a local copy of the macro formula), cross-checks canonical integer semantics and cross-width views, and runs concurrent `arena_lock` mutual exclusion through the real macros.
   - `tests/mc/mc_holyc_real.c` (ASan+UBSan) — Uses `tests/mc/hc_to_c.py` to translate actual functions from `Src/MultiProc.HC`, `Src/WinMgr.HC`, `Src/Job.HC`, `Src/Sched.HC`, and `Src/CompilerA.HH` on the fly and exhaustively injects interleavings across `CoreAPSethTask`, `TaskMsg`/`TaskText`/`TaskWait`, `WinMgrRenderFrame`/`Refresh`, `TaskQueInsChild`, and `CirOrderEnsure`/`CirOrderRebuild`.
   - `tests/mc/mc_aiwn_sort_real.c` (ASan+UBSan, built both normally and with `-U__SIZEOF_INT128__`) — Directly `#include`s the real `c/aiwn_sort.h` and instantiates the real `AIWN_DEFINE_SORT`: 46,233 permutations `N<=8` with duplicate keys/stability/payload, 131,070 binary arrays `N<=16`, 720,720 exhaustive plus 300,000 random `aiwn_sort_node_power` intervals checked against both the portable step loop and an independent 128-bit bit-position reference, adversarial/direct-fallback/in-place/natural-run paths, injected allocation failures, and 64/128-byte records including the opt-in wide gather.
   - `scripts/verify-orphans.sh` (called from `verify-models.sh`, also `ci-local.sh orphan`) — `tests/mc/test_heap_ownership.c` against real `c/mem.c` under ASan+UBSan **and TSan**, and `tests/mc/win32_native_api.c` under MinGW + Wine when both are installed. AIR-side orphans (`verify_sched_operands.c`, portable `verify_sort.c`) moved to `vendor/air/scripts/verify-orphans.sh` and AIR CI.
4. **Decoupled AIR Formal Verification (`vendor/air/scripts/verify-models.sh`)**:
   - `vendor/air/specs/AirTierPgo.tla` (TLC2) — Wait-free CAS state machine (`T0 -> COMPILING_T1 -> T1 -> COMPILING_T2 -> T2`), OOM fallbacks, `pgo_counters` lifetime, and `AirPgoProfile` locking invariants.
   - `vendor/air/tests/mc/verify_sort.c` (ASan+UBSan) — Exhaustive real-header verification of `air/sort.h` (Powersort `node_power()`, `N <= 5` branchless sorting networks, `med3()`, branchless Fluxsort partition, forward/backward stable merge, all `N=1..8` permutations, `N=1..16` 0-1 principle, and OOM `inplace_merge`). The separate hand-written Z3 transcription is a design model, not a proof of the C; its AIR-side removal is tracked in the AIR repo.
   - `vendor/air/tests/mc/mc_air_tier_pgo.c` (**ASan+UBSan AND TSan**) — Links `vendor/air/src/{air,tier,pgo,sched,text,x64_sysv,x64_win64,risc,s390x,wasm}.c` directly, hammering multi-arch `air_tier_compile`, live multi-thread `T0->T1->T2` promotion with live PGO counters, concurrent `AirPgoProfile` `add_ex`/`load`/`merge_save`, and `air_tier_entry_free` teardown.
   - Optional `--frama-c`: runs Frama-C WP (`qed,z3`, `-wp-rte`) on `vendor/air/tests/proof.c`.

## Legacy Shims & Verified Protocols

- `tests/mc/sched_sim.c`, `tests/mc/mc_shims.h`, and `tests/mc/genmc_*.c` provide standalone C11/GenMC protocol harnesses for `multic_posix.inc`, `mem.c` arena accounting, `wasm_state.c` worker ownership, and `BreakLock`/`BreakUnlock` discipline (`scripts/test-mc.sh`).
- See [docs/MODEL_CHECKING_REPORT.md](MODEL_CHECKING_REPORT.md) for the historical bug catalog caught and resolved by these specs and harnesses.
