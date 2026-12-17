# Model Checking & Concurrency Verification

This directory documents the formal specifications, C11 concurrency harnesses, and deterministic explicit-state schedule explorer used to verify Aiwnios's multicore scheduler, POSIX futex sleep/wake protocol, shared heap accounting, and WebAssembly JSPI worker ownership.

## Quick Start

Run the full model-checking suite (out-of-tree under `/tmp`, leaving zero build artifacts in the repository):

```bash
./scripts/test-mc.sh
```

This runs:
1. `python3 specs/check_constants.py` — verifies that bit numbers in `specs/AiwnSchedWasm.tla` match `Src/KernelA.HH` and `Src/Sched.HC`, and that WASM task flags do not collide with kernel flags.
2. `tests/mc/sched_sim.c` (compiled with `clang -std=c11 -O1 -fsanitize=address,undefined`) — exhaustive explicit-state DFS + reverse-reachability (`AG EF goal`) explorer over three models and three negative controls.
3. `tests/mc/genmc_*.c` (compiled natively with `-fsanitize=address,undefined -pthread`, and optionally executed under `genmc` if installed).
4. Optional `tlc` / `TLA2TOOLS_JAR` verification of `specs/AiwnSchedWasm.tla` against `specs/AiwnSchedWasm.cfg`.

## Artifacts

| File | Purpose |
|---|---|
| `specs/AiwnSchedWasm.tla` | TLA+ specification of multicore `JobQue`/`CoreAPSethTask`, 3-state futex sleep/wake, `BreakLock`/`BreakUnlock`, and WASM JSPI per-worker ownership + `WAKE_KILL`. |
| `specs/AiwnSchedWasm.cfg` | TLC model configuration (`MaxJobs = 2`, 2 cores, 4 tasks) checking `SingleWorkerOwnership`, `NoParkedDeadTask`, `NoOrphanedBreakLock`, `NoLostFutexWakeup`, and `AllJobsProgress`. |
| `specs/check_constants.py` | Cross-checks bit constants in `AiwnSchedWasm.tla` against `Src/KernelA.HH` and `Src/Sched.HC`. |
| `tests/mc/sched_sim.c` | Zero-dependency C11 explicit-state schedule explorer with state deduplication, counterexample trace printing, `AG EF` progress verification, and negative-control bug checks. |
| `tests/mc/mc_shims.h` | Shared C11 / GenMC atomic bit-op and simulated futex shims. |
| `tests/mc/genmc_multic_posix.c` | GenMC / C11 harness for `c/platform/multic_posix.inc` (`MPSleepHP` / `MPAwake` 3-state futex protocol). |
| `tests/mc/genmc_mem_arenas.c` | GenMC / C11 harness for `c/mem.c` per-arena locking and atomic `hc->used_u8s` accounting. |
| `tests/mc/genmc_wasm_owners.c` | GenMC / C11 harness for `c/wasm_state.c` spinlock-protected `aiwn_task_owners` hash table and cross-core `coreWake`. |

## Verified Protocols & Fixed Bugs

1. **POSIX `MPSleepHP` / `MPAwake` lost wakeup (`c/platform/multic_posix.inc`)**:
   Replaced the racy two-flag (`no_sleep` + `wake_futex`) protocol with a single-word 3-state (`0 = idle`, `1 = waiting`, `2 = pending wake`) `__atomic_exchange_n(..., __ATOMIC_ACQ_REL)` state machine matching `c/platform/multic_e2k.inc`. Verified by `sched_sim` Model 1 and `genmc_multic_posix.c`.
2. **Shared heap `used_u8s` data race (`c/mem.c`)**:
   Changed non-atomic `hc->used_u8s += cnt` and `hc->used_u8s -= cnt` in `__AIWNIOS_MAlloc` / `__AIWNIOS_Free` to `__atomic_fetch_add` / `__atomic_fetch_sub` (`__ATOMIC_RELAXED`) so concurrent arenas on a shared `CHeapCtrl` never lose byte updates. Verified by `genmc_mem_arenas.c`.
3. **WASM `aiwn_task_owners` hash table race (`c/wasm_state.c`)**:
   Guarded `aiwn_owner_put` and `aiwn_owner_get2` with an acquire/release spinlock so workers never observe partially populated `(task, core)` slots or clobber concurrent linear probes. Verified by `genmc_wasm_owners.c`.
4. **Orphaned `BreakLock` (`Src/Job.HC:TaskWait`, `Src/Sched.HC:TaskQueInsChild`)**:
   Fixed `if (bl) BreakLock;` -> `if (bl) BreakUnlock;` so `TASKf_BREAK_LOCKED` is released and any `TASKf_PENDING_BREAK` is delivered on critical-section exit. Verified by `sched_sim` Model 2 and `AiwnSchedWasm.tla`.
5. **WASM JSPI worker ownership & `WAKE_KILL` (`Sched.HC`, `KTask.HC`, `wasm_state.c`)**:
   Verified `SingleWorkerOwnership`, `NoParkedDeadTask`, `NoOrphanedBreakLock`, and `AG EF` progress across cross-core `coreWake` handoffs and deferred `TaskEnd()` on dying tasks with `task_end_cb`. Verified by `sched_sim` Model 3 and `AiwnSchedWasm.tla`.
