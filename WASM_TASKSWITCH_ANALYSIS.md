# WASM task-switch / continuation analysis (analysis only — no source edits)

Scope: the aiwnios WASM port in `/tmp/opencode/wasm-impl`. Every claim below is
cited by `file:line`. Nothing here was modified; the only file written is this
report. Evidence is quoted from the live browser run log
`/tmp/opencode/nomm-run45.txt` (run 45, `-b` bootstrap headless Chromium).

---------------------------------------------------------------------------

## 0. TL;DR

* The saved *state record* itself is per task and therefore sound
  (`Fs->context_save_area`, `Src/KernelA.HH:3400`, 2048 bytes at
  `AIWN_WASM_TASK_CONTEXT_OFFSET` = 280, `c/aiwn_wasm.h:16`).
* The **routing** of "which continuation to resume" is a **single mutable i64
  per auxiliary module instance** (`__aiwn_resume_state`, imported at
  `vendor/mir/mir-gen-wasm.c:1696`, created at `wasm/runtime_glue.js:169`,
  registered at `wasm/runtime_glue.js:190`). It is written by exactly one
  generated instruction, `MIR_AIWN_LONGJMP`
  (`vendor/mir/mir-gen-wasm.c:1140` → `w_context_store`, 622-637). So **at most
  one outstanding suspension can ever be resumed per module instance**, and the
  module that owns the slot is whichever one executed the longjmp (in practice
  only the compiled `Yield` and the compiled `throw`).
* Nothing propagates the magic return value out of a call
  (`vendor/mir/mir-gen-wasm.c:1220-1237`, MIR_CALL arm has no check), so a
  `Yield()`/`throw()` **returns normally into the caller of the task that
  yielded** — only `Fs` changed. No frame chain is ever saved or rewound.
  Conclusion: **the current design cannot support more than one outstanding
  suspension per function, and cannot even support one suspension that is more
  than one frame deep.** What breaks first is that the caller frames keep
  running with another task's `Fs`, and every *later* entry into the `Yield`
  module inherits the previous task's continuation (see §1, step 4).
* The `ScanMsg` spin is **not** an undrainable non-MSG job: the probe data says
  the queue head pointer is **NULL (`head=0x0`)** and `Fs` reads as **`0x2`**.
  During a bootstrap every task's `srv_ctrl` is deliberately left zeroed
  (`Src/KTask.HC:131-133` `#ifndef BOOTSTRAP … JobCtrlInit`), so `head == 0` is
  *expected* here; native turns that NULL read into SIGSEGV→HolyC-throw, WASM
  silently reads a zero and loops forever. This is detailed in §4.

---------------------------------------------------------------------------

## 1. Q1 — Is the per-aux-function single `__aiwn_resume_state` slot sound with
##    two tasks suspended in the same function?

**No.** The slot is per *module instance*, while the suspension is per *task*.
Trace of the real code path:

1. Task A runs (say the Seth task in `CoreAPSethTask`, `Src/MultiProc.HC:8-40`)
   and calls `Yield` (`Src/Sched.HC:74`). HolyC `Yield` first does
   `TaskContextSave` = `AIWNIOS_SetJmp(Fs->context_save_area)`
   (`Src/Sched.HC:57`). `c/backend.c:3404-3407` turns that into
   `MIR_AIWN_SETJMP`, and the emitter (`vendor/mir/mir-gen-wasm.c:1118-1132`)
   does:

   ```
   w_get (w, insn->ops[1], 0);            /* state pointer = Fs->context_save_area */
   local.set eh_state_local
   w_save_state (w, k);                   /* MAGIC, pc=k, FUNC=global0(table idx),
                                             RESUME=0, RBP, FRAME_TOP, all locals */
   ```
   `w_save_state` (581-607) writes into **A's own** 2048-byte area → per-task, OK.

2. The scheduler picks task B, calls `SetFs(task)` (`Src/Sched.HC:145`) and then
   `TaskContextRestore` → `AIWNIOS_LongJmp(task->context_save_area)`
   (`Src/Sched.HC:58-72`). `c/backend.c:3409-3411` emits `MIR_AIWN_LONGJMP`
   (`vendor/mir/mir-gen-wasm.c:1133-1145`):

   ```
   w_state_store_const (w, WASM_STATE_RESUME, 1);   /* B->ctx[32] = 1 */
   w_context_store (w, w->eh_state_local);          /* global2 = &B->ctx  (!!!) */
   i64.const MIR_WASM_LONGJMP_RESULT; return;
   ```
   `w_context_store` (622-637) writes **global 2 of this instance**
   (`__aiwn_resume_state`, `vendor/mir/mir-gen-wasm.c:1696`; globals are
   numbered in import order: 0 = `__aiwn_table_index`, 1 = `__stack_pointer`,
   2 = `__aiwn_resume_state`, see 1684-1699).

3. The magic return value is **never checked by callers**. The MIR_CALL arm
   ends at `vendor/mir/mir-gen-wasm.c:1229-1236`:

   ```
   if (nres) w_set (w, insn->ops[2].u.var, 0);
   else      wb_putc (b, W_DROP);
   ```
   (`MIR_WASM_LONGJMP_RESULT` / `MIR_WASM_YIELD_RESULT` appear nowhere else in
   the whole file except their two `return` sites at 1063 and 1142.) So `Yield`
   simply returns to *A's* caller, which keeps executing **with `Fs` now pointing
   at B**. This is already fatal: e.g. `CoreAPSethTask` keeps mutating
   `Fs->task_flags` / `Fs->srv_ctrl` of the wrong task.

4. Because the global is **never cleared** (no `w_context_store` other than the
   LONGJMP site), the *next* entry into the same `Yield` module — regardless of
   which task called it — runs `w_emit_resume` (642-697) with
   `&B->ctx`:

   ```
   global.get 2 ; local.set eh_state_local
   if (eh_state_local != 0)
     if (*state == MAGIC) {
        pc = state[PC];
        if (pc != 0) { alloca_base = state[RBP]; alloc_top = state[FRAME_TOP];
                       restore every local; resume_local = state[RESUME]; }
        else { alloca_base = state[RBP]; alloc_top = alloca_base; }   /* fresh task */
     }
   ```
   i.e. **task A's brand-new `Yield()` call is hijacked into B's continuation**:
   A's invocation adopts B's pc/locals. This is the "mix" outcome, and it is the
   *first* thing that breaks — it happens on the second `Yield` of the program.
   (It is only prevented from repeating forever by `w_emit_completed`
   (699-720), which clears `state[0] = 0` on normal return — and that clear is
   applied to **whatever task's state the global points at**, so a completed
   invocation of A destroys B's saved magic. B becomes unresumable.)

5. Conversely, for every module that never executed a LONGJMP (i.e. every
   generated function except `Yield`/`throw`), the global stays 0 forever, so
   even though each task's own save record contains `FUNC`
   (`w_state_store_func`, 571-579) nothing restores it: re-entering that module
   starts it at **pc = 0 with the incoming i64 arguments** — the "restart from
   the top" outcome. And note there is no host path that even tries: only
   `FFI_CALL_TOS_0_FEW_INSTS` reads the map
   (`c/wasm_state.c:188-196` → `AiwnWasmSavedState`, `c/wasm_state.c:29-32`),
   and it is called from exactly one place in the tree, `c/loader.c:569`
   (AOT `IET_MAIN` entries only). Nothing ever re-dispatches a JIT'd HolyC
   continuation.

Extra observations that make the single-slot design even weaker:

* `MIR_AIWN_YIELD` (1057-1066) calls `w_save_state` but **does not** call
  `w_context_store`, so even if it were emitted it would not route anything.
  In fact nothing emits it: `grep -n MIR_AIWN_YIELD` finds it only in `mir.h`
  and here; `c/backend.c` emits only SETJMP/LONGJMP/CONTEXT_SET_RIP
  (`c/backend.c:3401-3421`).
* `MIR_AIWN_CONTEXT_SET_RIP` (1146-1158) writes MAGIC/pc=0/FUNC into the target
  task's area but again plants no global, so a `TaskContextSetRIP(task,…,&Break)`
  (`Src/Sched.HC:36,119`, `Src/KExcept.HC:87`) is unreachable too.
* `throw()` (`Src/KExcept.HC:52-65`) copies the live except pad into a **16 KB
  stack local** and longjmps to that address:
  `I64 except_pad[2048]; … AIWNIOS_LongJmp(&except_pad);`
  So the global then points at an alloca block whose lifetime ends with that
  invocation; the next entry into the `throw` module restores garbage from that
  (already recycled) bump-alloc region.

---------------------------------------------------------------------------

## 2. Q2 — How does a task switch unwind/rewind the wasm stack? Is any frame
##    chain saved?

**Nothing saves or rewinds a chain.** The only artifacts are:

* one per-task 2048-byte save record written by `w_save_state` (581-607) for the
  **single module that executed SETJMP/LONGJMP**,
* and one per-module-instance pointer telling that one module to restore it.

Everything above the SETJMP frame in the task's call chain is simply lost: those
wasm frames keep executing (they never see the magic), so they are not "saved",
and when the chain eventually returns, each frame pops normally — nothing is
restored for it. On re-entry each such module starts at pc=0 with fresh args
(see §1 step 5).

There is also **no per-task wasm stack**: all modules share the one bump-pointer
alloca region at linear-memory slot 64 (`WASM_ALLOC_TOP_SLOT`,
`vendor/mir/mir-gen-wasm.c:209`; prologue 1377-1390, `MIR_ALLOCA` 1067-1106).
A task's saved `RBP`/`FRAME_TOP` restore *its own* alloca window, but since a
second task's frames are interleaved on the same bump region, restoring one
task's top clobbers the other's live frames.

Compare native/other backends:

* `c/main.c:1579-1580` binds `AIWNIOS_SetJmp` → `AIWNIOS_getcontext` and
  `AIWNIOS_LongJmp` → `AIWNIOS_setcontext`; `asm/swapctxX86.s` saves RIP, RSP,
  RBP, R11-R15, XMM6-15 and *restores `rsp` from the context* then `jmp rcx`.
  Every task has a **private stack** (`task->stk = MAlloc(stk_size,task)`,
  `Src/KTask.HC:150`), so all frames below the yield survive automatically and
  the longjmp genuinely never returns.
* `CTask` fields: `context_save_area[2048/8]` at `Src/KernelA.HH:3400` (offset
  280 = `AIWN_WASM_TASK_CONTEXT_OFFSET`, `c/aiwn_wasm.h:14-16`), plus the
  debugger views `TaskContextGetRIP/GetRBP` (`Src/KDbg.HC:104,135`,
  `Src/ADbg.HC:3-20`) which the wasm side reimplements with a *host* helper
  (`AiwnWasmTaskContextGetRIP/GetRBP`, `c/wasm_state.c:78-84`) reading the same
  per-task words.

So precisely, the wasm design is missing:
(i) propagation of the yield/longjmp out of every generated frame,
(ii) a per-frame save record with a parent link (a continuation chain),
(iii) per-task private frame storage (one shared bump stack is not enough),
(iv) task-indexed routing of the resume pointer instead of a module-instance
global.

---------------------------------------------------------------------------

## 3. Q3 — Every read/write of `Module.aiwnContextStates[...].value`

Enumerated across the whole tree (excluding the built `aiwnios.js`, which is a
copy of the glue):

| site | kind | what it does |
|---|---|---|
| `wasm/runtime_glue.js:105` | create | `Module.aiwnContextStates = new Map();` |
| `wasm/runtime_glue.js:169` | create value | `new WebAssembly.Global({value:'i64',mutable:true}, 0n)` — initial **0** |
| `wasm/runtime_glue.js:179` | bind | imports it into the aux instance as `env.__aiwn_resume_state` |
| `wasm/runtime_glue.js:190` | map write | `Module.aiwnContextStates.set(actual, resumeState)` (one entry per late-linked table index) |
| `c/wasm_state.c:29-32` (`AiwnWasmSavedState`) | **only read** | `Module.aiwnContextStates.get(Number(fptr)).value` |
| `aiwnios.js:10885` | same read (generated copy of the EM_JS body) | — |

That is the complete set (`grep -rn aiwnContextStates` over `*.c *.h *.js *.html *.py *.sh`).

Consequences:

* **No JS/host code ever assigns `.value`.** The i64 is written *only* by
  generated code — precisely `global.set 2` from `w_context_store`
  (`vendor/mir/mir-gen-wasm.c:622-637`), whose single caller is
  `MIR_AIWN_LONGJMP` (1140). Nothing sets it back to 0, and no host API exists
  to set it.
* The map is keyed by **late-link table index**, i.e. one slot per aux module
  (`Module.aiwnContextStates.set(actual, …)`, `wasm/runtime_glue.js:190`), so
  the only cross-task resume path (`FFI_CALL_TOS_0_FEW_INSTS`,
  `c/wasm_state.c:188-196`) can only ever pick up the continuation that the
  *module itself* last published — it cannot choose by task.
* The host-side per-task words (`AiwnWasmTaskContextSetRIP`,
  `AiwnWasmMakeContext`, `AiwnWasmDebuggerSetGreg`, `c/wasm_state.c:61-99`) only
  touch the **CTask's** 2048-byte area; none of them touch the module global.

---------------------------------------------------------------------------

## 4. Q4 — Ranked root causes of the `ScanMsg` spin

Observed evidence (run 45):

```
POLL func=5736 pc=40 cnt=117275753 links=8873 head=0x0 code=0 que=0x26f40bb6
     task=0x26f40060 isFs=0 empty=0 isMsg=0 Fs=0x2 nxt=0x2695 ctl=0x0 flg=0 msc=0
SLOTS func=5736 pc=40 cnt=117275753 pass=100000001 trapidx=6970 trappc=40 name=ScanMsg
```
Slot map for that poller is in the emitter itself
(`vendor/mir/mir-gen-wasm.c:1421-1464`): 152→`task`, 144→`&task->srv_ctrl.next_waiting`,
128→head `*(task+2902)`, 136→`head->job_code`, 160→`task==Fs`, 184→`Fs`,
176→`job_code==JOBT_MSG`, 208..232→`head->{next,ctrl,flags,msg_code}`.

**Rank 1 — (c) something else: an uninitialized job queue plus a corrupted `Fs`,
both caused by (b).**
* `head=0x0` means there is **no job object at all** — hypothesis (a) is
  contradicted by the data (a real non-MSG job would give a non-zero head and a
  plausible `job_code`). Also note `nxt=0x2695` is a read *through* the NULL head
  (memory[0]), i.e. everything from `head` down is garbage-in/garbage-out.
* `head == 0` is exactly what you expect **during a bootstrap**: `TaskInit` only
  initialises the job queues when `BOOTSTRAP` is *not* defined —
  `Src/KTask.HC:131-133`:
  ```
  #ifndef BOOTSTRAP
    JobCtrlInit(&task->srv_ctrl);
  #endif
  ```
  and the bootstrap text itself defines `#define BOOTSTRAP 1`
  (`c/main.c:1771`). Even `adam_task` is just `CTask *aiwnios_boot_task=__CAlloc(sizeof CTask);`
  (`Src/FULL_PACKAGE.HC:120`, set as `adam_task` at 168, `TaskInit(adam_task,0)`
  at 170). So *every* task's `srv_ctrl.next_waiting == 0` in this run.
* Therefore a NULL head is normal; what differs is that the native build traps
  when `ScanMsg` dereferences it (`tmpc->job_code` at `Src/Message.HC:51`,
  `mov v88 mem(t6,b77,d24)` in the `SDBG` dump) and converts the SIGSEGV into a
  HolyC throw → the fault unwinds out of `CoreAPSethTask` and the bootstrap
  continues/exits cleanly. WASM has no host signals, so the same code just keeps
  reading zeros and spins: the `ScanMsg` loop head pc=40 with `tmpc != tmpc1`
  (0 ≠ 0x26f40bb6) and `job_code(0) != JOBT_MSG(1)` never terminates
  (`Src/Message.HC:44-64`).
* `Fs=0x2` and `isFs=0` are the *second* half of the same story: `Fs` is an
  imported 0-arity function (`import CTask *Fs();`, `Src/KernelA.HH:4079`;
  `PrsAddSymbol("Fs", STK_GetHolyFs, 0)`, `c/main.c:1532`) returning
  `ThreadFs` (`c/multic.c:168-184`). A value of 2 means `SetFs()` was last
  called with garbage — i.e. the task ring/`Fs` bookkeeping was executed by the
  *wrong* task's frames (§1 step 3), or by a task resumed at the wrong pc.

**Rank 2 — (b) lost/corrupted continuations** — this is why nothing ever
progresses: with no magic propagation and one global slot, the `CmdLine` task
spawned at `Src/FULL_PACKAGE.HC:452` never actually runs, so nothing reaches
`Exit0`/`ExitAiwnios` (`Src/FULL_PACKAGE.HC:428-430`, `c/main.c:1847-1856`) and
the `-b` run can only spin inside the Seth task's loop
(`Src/MultiProc.HC:8-40`). It is also the direct cause of the `Fs=0x2`
corruption above.

**Rank 3 — (a) a genuinely undrainable non-MSG job created only on wasm** —
not supported by the probe values (`head=0x0`). Keep it only as: *if* a real
non-MSG job were ever at the head, `ScanMsg`'s loop cannot advance because it
never advances `tmpc` and only `JOBT_MSG` is ever removed
(`Src/Message.HC:44-64`), and `JobRunOne`'s `default: res=JOB_DONE`
(`Src/Job.HC:319-320`) leaves the job in `next_waiting` with no `master_task`
move. Note `JobsHndlr` is skipped entirely while `task != Fs`
(`Src/Message.HC:45-46`), which the trace shows is the case (`isFs=0`); that is
why even the normal drain path never got a chance.

Cheapest decisive experiments (in order):

1. **30-second, zero-risk:** in the hang poller add `task_signature` and the
   first 48 words of the CTask at `h[19]` (`task`), plus `ThreadFs` and whether
   `task` equals `Gs->seth_task` / `adam_task`. If `magic != 'TskS'` the task
   pointer itself is corrupt; if `magic` is fine and `srv_ctrl.next_waiting==0`,
   it is the BOOTSTRAP uninitialized-queue case. Also print `Fs` a second time
   from C (`GetHolyFs()` via an EM_JS probe) to confirm the 0x2 is real and not
   a probe-operand mix-up.
2. **Isolate the NULL deref:** make the generated low-address loads trap. Add a
   `w->runtime_stack`-gated null check (or simply run with an explicit
   `if (base == 0) unreachable` for `MIR_OP_MEM` loads) and see whether the run
   now behaves like native (bootstrap completes/aborts) instead of spinning.
   Same result cheaper: load `T:/`-local test file that calls `ScanMsg()`
   directly, run it natively and in the browser — native should fault, wasm
   should spin. That single A/B settles (a) vs (c).
3. **Prove (b) without any port work:** in the browser poller, call
   `Module.aiwnModuleNames` for every non-zero entry in `aiwnContextStates` and
   log which (module, state pointer) pairs hold a non-zero `.value`. If exactly
   one module ever has a non-zero `.value` and it is `Yield` (or `throw`), §1/§3
   is confirmed empirically. Additionally log whether the `CmdLine`/`UserCmdLine`
   task's `srv_ctrl` ever gets a job / its `swap_cnter` ever increases: if
   `swap_cnter` stays 0 for every task, no task switch ever happened.
4. **Native comparison:** the tree already has native evidence
   (`wasm/evidence/native-final-bootstraps.log`, ends `Errs:0 Warns:1713 …
   rc=0`). Run the same `-b` natively under `AIWN_DUMP_IR_FN='*'` filtered for
   `Yield`/`TaskContextRestore` or add `-d`/SIGSEGV counting to see whether the
   native run also faults inside `ScanMsg` (expected) — that tells you the
   "expected" end-of-bootstrap behaviour the port must reproduce.

---------------------------------------------------------------------------

## 5. Q5 — Minimal correct design for per-task continuations

Faithful TempleOS semantics = each `CTask` owns a private stack, and a switch
restores the whole machine state (`asm/swapctxX86.s`). On WebAssembly there is
no way to switch the machine stack of the *current* wasm instance, so one of the
two below is required. Both keep MIR opt level 2 and special-case no symbols.

**5.0 Fixes that are needed regardless (small, local):**

1. **Propagate the magic through every frame.** In the MIR_CALL/INLINE/INLAY arm
   (`vendor/mir/mir-gen-wasm.c:1220-1237`), after `w_set(...)` emit
   `if (res == LONGJMP_MAGIC || res == YIELD_MAGIC) return res;`. Without this a
   longjmp "returns" and everything above it keeps running. This also fixes
   `throw()` (which today continues executing after the throw) and makes
   `try/catch` meaningful again.
2. **Route by task, not by module instance.** Keep `__aiwn_resume_state` only as
   scratch; the authoritative "pending continuation" must be selected per task.
   Minimal version: add one word to the per-task area (e.g. `CUR` next to
   `AIWN_WASM_STATE_RESUME`) and have `w_emit_resume` load the pointer from the
   *current task's* area (generated code can already get `Fs` via the `Fs()`
   import), so that after `SetFs(B)` (`Src/Sched.HC:145`) the module restores
   B's record even though the module instance is shared.
3. **Consume-once semantics.** Clear the routing when a continuation is taken,
   and stop `w_emit_completed` (699-720) from clearing another task's MAGIC.
4. **Bounds-check the save record.** `w_save_state` writes
   `48 + 8*nvars` bytes into a 2048-byte area (`Src/KernelA.HH:3400`,
   `AIWN_WASM_STATE_LOCALS = 48`); any function with >250 MIR locals silently
   overwrites `CTask.gs/fpu_mmx/swap_cnter/draw_it/…` immediately after the save
   area. Add a `wfail` there (cheap, and it would have caught a whole class of
   corruption).
5. **`throw()`:** longjmp to the persistent pad (`tmpt->AARCH64_except_pad`,
   `Src/KExcept.HC:51-65`) rather than to a 16 KB stack local.

**5.1 Recommended primary (if JSPI is available in the target browser):**
Use **WebAssembly JSPI** (`WebAssembly.promising` / `suspend`) for the aux entry
points: make the late-linked export a promising export and have `Yield` suspend.
JSPI suspends the *entire* wasm stack (all aux modules of the chain) as one
continuation object and resumes it later; several suspended stacks can be
outstanding at once, which is exactly "one private stack per task". Then:
nothing in §1/§2 is needed except the SetJmp/LongJmp glue becoming
"return-a-promise" — `AIWNIOS_setcontext` semantics fall out for free, and each
task keeps all its frames. Files touched: `wasm/runtime_glue.js` (`aiwnLateLink`
export wrapping, 159-192), `c/wasm_state.c` (`AiwnWasmCall` /
`FFI_CALL_TOS_0_FEW_INSTS`, 105-196), `vendor/mir/mir-gen-wasm.c` (export
flags). Fallback where JSPI is unavailable: WebAssembly stack-switching
(`cont.new`/`resume`, Chrome flag) — same shape.

**5.2 Portable fallback (no JSPI): explicit per-frame continuation chain.**
Extend each frame's record from "one frame" to a linked chain:

* `w_save_state` (581-607) additionally writes `PARENT` (pointer to the caller
  frame's record) and the pending-call site; the record is allocated **inside
  the task's own stack region** (`task->stk`, `Src/KTask.HC:150`) rather than a
  task-agnostic bump pointer, giving each task a private frame stack.
* With fix 5.0.1 every frame unwinds, pushing its record; the host trampoline
  collects the chain for `Fs` (set already by `SetFs`).
* Resume = the driver (today `FFI_CALL_TOS_0_FEW_INSTS`, `c/wasm_state.c:188`)
  walks the task's chain **outermost → innermost**, re-entering each module with
  its own record (arg: record pointer + injected child return value; easiest via
  one more reserved slot in the 16-i64 uniform ABI or a per-task scratch word),
  so each frame resumes *after* its pending call with the correct result — no
  re-execution, exact TempleOS semantics.
* Per-task selection still comes from the CTask (5.0.2), so two tasks suspended
  in the same module are independent — this is precisely what the current
  single-global design cannot express.

**5.3 Independent of continuations — the queue/NULL-deref issue (rank 1):**
Either (i) initialise the job queues even under `BOOTSTRAP`
(`Src/KTask.HC:131-133` / call `JobCtrlInit` from `c/main.c` on task creation),
or (ii) make the wasm emitter trap on obviously-invalid low addresses, matching
the native SIGSEGV→throw behaviour. Decide with experiment 2 in §4. Note (ii)
alone is what native relies on; a port that merely traps will then behave like
the native `-b` run (bootstrap ends because the fault unwinds out of the Seth
loop) but still needs §5.1/§5.2 to actually run tasks.

Files/functions that would change, summarised:
`vendor/mir/mir-gen-wasm.c` (`w_emit_resume` 642, `w_save_state` 581,
`w_emit_completed` 699, MIR_CALL arm 1220-1237, `MIR_AIWN_*` 1057-1158,
import block 1660-1700), `c/wasm_state.c` (`AiwnWasmSavedState` 29,
`AiwnWasmMakeContext` 93, `AiwnWasmTaskContextSetRIP` 86,
`FFI_CALL_TOS_0_FEW_INSTS` 188), `c/aiwn_wasm.h` (offsets),
`wasm/runtime_glue.js` (`aiwnLateLink` 159-192), optionally
`Src/KTask.HC:131-133` and `Src/KExcept.HC:51-65`.
