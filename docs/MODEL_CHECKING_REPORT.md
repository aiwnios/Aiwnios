# Deep Formal Model Checking Report (AIR, `c/`, `Src/`)

This report summarizes the formal TLA+ model checking (real TLC2 via Java) and exhaustive C11 state-space verification (`clang -O1 -Wall -Wextra -Werror -fsanitize=address,undefined`) across all three layers of Aiwnios and AIR.

## Tooling & Reproduction

- **Model Checker**: TLC2 Version `2026.12.16.022133` (`/tmp/mc-tools/tla2tools.jar`, staged strictly outside the repository).
- **C11 Verifiers**: `clang` with `-O1 -Wall -Wextra -Werror -fsanitize=address,undefined` (binaries staged in `/tmp/mc-tools/`).
- **Single-Command Runner**: `./scripts/verify-models.sh`

---

## 1. Summary of Verification Runs

### 1.1 TLA+ Model Checking (`specs/*.tla` + `specs/*.cfg`)

| Spec | Config | Outcome | States Generated | Distinct States | Max Depth |
|---|---|---|---|---|---|
| `specs/AirInvariants.tla` | `specs/AirInvariants.cfg` (`NB = 4`) | **PASS (0 errors)** | `94,482` | `49,426` | `6` |
| `specs/AiwnMemCir.tla` | `specs/AiwnMemCir.cfg` (`SLAB_PAGS=8, MAX_ORDER=3, MAX_IDS=3, MAX_CIR=4`) | **PASS (0 errors)** | `296,026` | `94,575` | `17` |
| `specs/AiwnSrcFull.tla` | `specs/AiwnSrcFull.cfg` (`MAX_JOBS=1, MAX_OWNER_SLOTS=5`, `-workers 1`) | **COUNTEREXAMPLE (`rc=12`)** | `113` | `59` | `3` |

### 1.2 Per-Property TLC Audit of `specs/AiwnSrcFull.tla` (Unmodified `Src/` + `wasm/`, `-workers 1`)

Because TLC stops at the first violated invariant in `AiwnSrcFull.cfg`, each property in `specs/AiwnSrcFull.tla` was also checked individually under TLC:

| Property | Outcome | States Generated | Distinct States | Max Depth | Witness Summary |
|---|---|---|---|---|---|
| `Inv_RefreshSemaConsistent` | **VIOLATED** | `113` | `59` | `3` | `GrUpdateScrn` returning `FALSE` leaks `SEMA_REFRESH_IN_PROGRESS = 1` |
| `Inv_NoLeakedJobLock` | **VIOLATED** | `992` | `363` | `5` | `CoreAPSethTask` `BreakUnlock` throws `'Break'` while holding `JOBCf_LOCKED` |
| `Inv_ScrnUpdatedValid` | **VIOLATED** | `650,466` | `129,719` | `15` | Cross-core race: Core 1 `TaskEnd` invalidates `Task1` while Core 0 `WinMgr` holds `sys_task_being_scrn_updated = Task1` |
| `Inv_NoZombieParkedStack` | **VIOLATED** | `811` | `312` | `5` | Inline `TaskEnd` on WASM (`Sched.HC:238-239`) invalidates `Task0` while still parked in `aiwnParked[0]` |
| `Liveness_RefreshCompletes` | **VIOLATED** | `84,462` | `20,025` | `10` | Stuttering deadlock when `draw_it` calls `Refresh()` inside `WinMgrRenderFrame` |

### 1.3 Exhaustive C11 State-Space Verifiers (`tests/mc/*.c`)

- **`tests/mc/mc_air_exhaustive.c`** (ASan + UBSan):
  - `structured_loops()` + `branch_depth()` + constructive WASM label-stack equivalence:
    - `N=1`: `2` total (`2` accepted)
    - `N=2`: `20` total (`20` accepted, `8` switch, `8` nested)
    - `N=3`: `567` total (`419` accepted, `295` switch, `294` nested, `148` rejected)
    - `N=4`: `30,184` total (`12,770` accepted, `11,090` switch, `10,938` nested, `17,414` rejected)
    - `N=5`: `2,560,000` total (`514,754` accepted, `487,394` switch, `478,423` nested, `2,045,246` rejected)
    - **Total**: `2,590,773` CFGs checked across `N=1..5`; all `527,965` accepted CFGs passed zero crossing intervals, zero side entries, exact `active - target_level`, and exact WASM `block`/`loop` label stack simulation. Targeted 3-way `AIR_SWITCH` + forwarding-block mismatch rejection also verified.
  - `wasm_match_mem_offset()`: `16,832,530` boundary `(base, imm)` pairs checked across `[0..2048]`, `[2^32-2048..2^32+2048]`, and `[UINT64_MAX-2048..UINT64_MAX]`; all `5,768,704` valid non-frame cases (`eff_wrap >= 1024`) were wrap-free (`eff_unbounded == eff_wrap`). Confirmed counterexamples at `imm = 1025, base = UINT64_MAX` (`eff_wrap = 1024` valid vs `eff_unbounded = 2^64 + 1024` OOB) and `imm = 0x100000, base = (uint64_t)-8` (`eff_wrap = 0xFFFF8`).
  - `AIR_BOUNDS_CHECK`: `6,400` exhaustive `(off in 0..15, width in {1,2,4,8}, s0 in {0..8, 0xFD}, s1 in {0..8, 0xFD})` states verified (`4,736` OOBs caught, `64` valid cross-granule straddles accepted by `AiwnBoundsFail`, `0` missed OOBs, `0` false positives).
- **`tests/mc/mc_c_invariants.c`** (ASan + UBSan + LSan):
  - Buddy slab state-space DFS (`SLAB_PAGS=16, MAX_ORDER=4`): `13,241` states verified (byte conservation, block disjointness, power-of-2 alignment, `pags` tag consistency); alignment-gap unmerged-buddy fragmentation witness confirmed.
  - `CHashTable` DFS: `33,817` states verified against a pure newest-first mathematical oracle across colliding keys, tombstones, rehash growth, node-freelist recycling, Bloom filter, `epoch`, and `child -> parent` chains.
  - `CIRArray` DFS: `3,538` states verified (`CIR_New` front-insert, `CIR_NewTail` tail-insert, `CIR_Remove` tombstone/unlink, `CirOrderEnsure`, `CIR_RebuildOrder`, `CIR_BorrowAdd`, chunk/array pool conservation).
  - Linked runtime check (`-DMC_LINK_REAL_CIR` linked directly against `c/cir.c`): passed with zero ASan/UBSan/LSan errors.

---

## 2. Real Bugs & Counterexamples Found

### 2.1 `Src/MultiProc.HC:9-22` (`CoreAPSethTask`) — `JOBCf_LOCKED` Leak on `BreakUnlock`
- **Root Cause**: `CoreAPSethTask` acquires `BreakLock` (line 9), acquires `JOBCf_LOCKED` (line 17), exits the queue loop with `JOBCf_LOCKED` still held, and calls `BreakUnlock` (lines 19-20) **before** releasing `JOBCf_LOCKED` (line 22). If `TASKf_PENDING_BREAK` is set, `BreakUnlock` (`Src/Sched.HC:40-42`) invokes `Break()` -> `throw('Break')`, unwinding past line 22 and permanently leaking `JOBCf_LOCKED = 1`.
- **TLC Counterexample (`Inv_NoLeakedJobLock`, depth 5)**:
  `Init` -> `S1BreakLock` -> `S1LockJob` (`jobcLocked["Seth1"] = TRUE`) -> `SendBreak("Seth1")` (`pendingBreak["Seth1"] = TRUE`) -> `S1BreakUnlock` (`pc["Seth1"] = "S1_THREW_BREAK"`, `jobcHolder["Seth1"] = "NONE"`, `jobcLocked["Seth1"] = TRUE`).
- **Fix**: Release `LBtr(&ctrl->flags, JOBCf_LOCKED)` **before** calling `BreakUnlock` (or release it inside an exception-safe guard; note `TASKf_AWAITING_MSG` must still be set under `JOBCf_LOCKED` before unlocking).

### 2.2 `Src/WinMgr.HC:233-235` + `Src/GrScrn.HC:417` — `SEMA_REFRESH_IN_PROGRESS` Leak & Self-Deadlock
- **Root Cause (Leak)**: `WinMgrRenderFrame` sets `SEMA_REFRESH_IN_PROGRESS = 1` (`Src/WinMgr.HC:233`) and only clears it if `GrUpdateScrn` returns `TRUE` (lines 234-235). However, `GrUpdateScrn` (`Src/GrScrn.HC:417`) returns `FALSE` if `ScreenUpdateInProgress` is true, leaving `SEMA_REFRESH_IN_PROGRESS == 1` indefinitely so any `Refresh()` caller spins forever.
- **Root Cause (Deadlock)**: Inside `GrUpdateTaskWin(task)`, `WinMgr` holds `SEMA_REFRESH_IN_PROGRESS == 1` while invoking `task->draw_it`. If `draw_it` calls `Refresh()`, `WinMgr` itself spins in `while (Bt(&sys_semas[SEMA_REFRESH_IN_PROGRESS], 0)) Yield;` (`Liveness_RefreshCompletes` reaches `State 11: Stuttering`).
- **TLC Counterexample (`Inv_RefreshSemaConsistent`, depth 3)**:
  `Init (scrnBusy=TRUE)` -> `WmStartRefresh (semaRefresh=1)` -> `WmScrnCheckBusy (pc["WinMgr"]="WM_IDLE", semaRefresh=1)`.
- **Fix**: Always release `SEMA_REFRESH_IN_PROGRESS` unconditionally after `GrUpdateScrn`, and prevent/guard `Refresh()` when `Fs == sys_winmgr_task`.

### 2.3 `Src/GrScrn.HC:78-86` + `Src/KTask.HC:417-507` — Cross-Core `sys_task_being_scrn_updated` vs `TaskEnd` Race
- **Root Cause**: Core 0's `GrUpdateTasks` iterates `cpu_structs[i].seth_task` across remote cores without synchronization, setting global `sys_task_being_scrn_updated = task`. Core 1's `TaskEnd(task)` checks `if (task == sys_task_being_scrn_updated)` (`Src/KTask.HC:417`) *before* acquiring `TASKf_TASK_LOCK`/`JOBCf_LOCKED` and invalidating `task_signature = 0`.
- **TLC Counterexample (`Inv_ScrnUpdatedValid`, depth 15)**:
  Core 1 `S1Yield` sees `scrnUpdatedTask /= "Task1"` and enters `S1_KILL_T1_LOCK1` -> Core 0 `WmScrnBeginTasks` sees `taskValid["Task1"] == TRUE` and sets `scrnUpdatedTask = "Task1"` -> Core 1 `S1KillT1Lock2` -> `S1KillT1Finish` sets `taskValid["Task1"] = FALSE` while Core 0 is still inside `WM_IN_DRAW` with `scrnUpdatedTask = "Task1"`.
- **Fix**: Acquire `TASKf_TASK_LOCK` around `GrUpdateTaskWin`/`GrUpdateTaskODEs` (or check `task == sys_task_being_scrn_updated` under lock after setting `TASKf_KILL_TASK`).

### 2.4 `Src/Sched.HC:238-239` + `wasm/runtime_glue.js:329-340` — Zombie Parked JSPI Stack on Inline `TaskEnd`
- **Root Cause**: On WASM, when `Yield()` encounters a killed task with `task_end_cb == NULL`, it calls `TaskEnd()` inline (`Src/Sched.HC:238-239`), unlinking and invalidating `task` while `Module.aiwnParked` still retains `task`'s suspended JSPI promise/stack record.
- **TLC Counterexample (`Inv_NoZombieParkedStack`, depth 5)**:
  `WmYieldToTask0` -> `T0YieldToWinMgr` (parks `"Task0"` in `aiwnParked[0]`) -> `MarkKill("Task0")` -> `T0InlineTaskEndOnParked` (`taskValid["Task0"] = FALSE` while `"Task0" \in aiwnParked[0]`).
- **Fix**: Either clear/reject parked JSPI entries for `task` on `TaskEnd` or deliver `TASKf_WASM_WAKE_KILL` uniformly so every previously started task unwinds on its own stack.

### 2.5 `Src/Job.HC:106-116, 151-161` (`TaskText`, `TaskMsg`) — Missing `JOBCf_LOCKED` Unlock on `!TaskValidate`
- **Root Cause**: Unlike `TaskExe` (`Src/Job.HC:55-60`), both `TaskText` (`Src/Job.HC:108-111`) and `TaskMsg` (`Src/Job.HC:153-155`) acquire `JOBCf_LOCKED` on line 106/151 and return early on `!TaskValidate(...)` **without** calling `LBtr(..., JOBCf_LOCKED)`. Any concurrent waiter spinning on `JOBCf_LOCKED` deadlocks.

### 2.6 `c/hash.cc:52-54` (`hash_cstr`) — ASan `global-buffer-overflow` on Short Strings
- **Root Cause**: When linking the real `c/hash.cc` directly with `clang++ -fsanitize=address`, `hash_cstr` performs an unconditional 8-byte `std::memcpy(&w, p, 8)` whenever `((uintptr_t)p & 4095u) <= 4088u`. On any string shorter than 8 bytes (e.g. `"sym"`), ASan immediately aborts with `READ of size 8` (`global-buffer-overflow`) 3 bytes past the string literal.
- **Fix**: Guard the 8-byte SWAR load with an explicit length/object bound or read bytewise for short/unaligned tails under sanitizers.

### 2.7 `c/mem.c:591-596` (`slab_carve`) — Unmerged Alignment-Gap Buddy Fragmentation
- **Root Cause**: When `slab_carve` aligns `cur_off` up to `aligned_off`, it parks `[cur_off, cur_off + 2^gj)` directly onto `s->free[gj]` via `QueIns` without checking whether its XOR buddy below `cur_off` is already free.
- **Witness (TLC `Inv_BuddyNoUnmerged` & `mc_c_invariants.c`)**: `carve(1)` -> `release(0)` -> `carve(2)` parks `[1, 2)` onto `free[0]` alongside already-free `[0, 1)`, leaving two unmerged order-0 buddies that block order-1/order-2 coalescing.

### 2.8 `c/wasm_state.c:27-46` (`aiwn_task_owners[4096]`) — Table Saturation Without Reclamation
- **Root Cause**: `aiwn_task_owners` is a fixed 4096-slot open-addressed table with `aiwn_owner_put` and `aiwn_owner_get2` and no deletion/tombstone path on `TaskDel`. Once 4096 tasks have been created over the lifetime of a session, new Core 1+ tasks fail insertion and fall back to Core `0` (`aiwn_owner_get` returns `0`), misrouting worker tasks onto the main thread's JSPI map.
