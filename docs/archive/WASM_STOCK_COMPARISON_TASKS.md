# WASM_STOCK_COMPARISON_TASKS.md

Read-only comparative study (no builds, no edits to existing files).

Trees compared:

* **upstream** = `/home/user/devel/stock-aiwnios` (git remote `https://github.com/aiwnios/aiwnios`, HEAD
  `3cbe5e1 misc: fix clang comp, actually`) — *this is the upstream that actually ships a
  browser/WASM build.*
* **ours** = `/tmp/opencode/wasm-impl` (generated-wasm port of the AIWN tree, MIR → wasm).

Reading done first: wingo's "just-in-time code generation within webassembly" (2022-08-18),
`wasm-jit/interp.html`, `wasm-jit/interp.cc`.

---

## Executive summary (the one thing that matters)

**Upstream's WASM target is not generated wasm at all. It is the HolyC *bytecode interpreter*
compiled to wasm with emscripten.** There is no `TARGET_WASM` anywhere in upstream — the only
wasm-related switch in the whole tree is

`/home/user/devel/stock-aiwnios/CMakeLists.txt:6-10`
```cmake
option(USE_BYTECODE "Use bytecode" OFF)
if (DEFINED EMSCRIPTEN)
	set (USE_BYTECODE ON)
	set(BUILD_HCRT OFF)
endif()
```
and `c/CMakeLists.txt:82-87` defines `USE_BYTECODE=21`. Everything under WASM therefore runs under
`#define TARGET_BYTECODE` / `#define HOST_ABI 'ABC'` (`c/main.c:1970-1976`).

Consequently **the HolyC sources are byte-identical upstream and in our port** for the three files
the task asks about (`Src/Message.HC`, `Src/Job.HC`, `Src/MultiProc.HC`): upstream has **no**
WASM/bytecode-specific job-queue change to copy. The entire difference between "upstream works"
and "we spin" lives *below* `Src/`: upstream persists a **per-task** machine state
(`ABCState`) and we persist a **per-generated-function-module** continuation
(`__aiwn_resume_state`). That inversion is what makes "task A yields inside F, task B then calls F"
well-defined upstream and undefined for us.

---

## 1. How upstream actually runs HolyC under WASM

### 1.1 It is bytecode interpretation

Files:

* `c/aiwn_bytecode.h` (44 lines) — declares `OptPassFinalBC`, `AiwnRunBC`, `ABCStateNew`,
  `AiwnBCCall`, `AiwnBCContextGet/Set`, `AiwnBCTaskContextSetRIP`, …
* `c/w_bytecode.c` (2221 lines) — the whole VM + bytecode compiler.
* `c/CMakeLists.txt:31-34,82-87` — `w_bytecode.c` is added and `USE_BYTECODE=21` is defined only
  in that configuration.
* `c/main.c:1420-1440`, `1700-1712` — bytecode-only `PrsAddSymbol`s (`BCCompile`, `BCCtxNew`,
  `BCRun`, `BCDel`).
* `Src/AIWNIOS_CodeGen.HC:2105-2107` `#ifdef TARGET_BYTECODE … machine_code=BCCompile(...)`,
  `Src/AIWNIOS_CodeGen.HC:2305-2306` `U8 *COCBCCompile(...)`; `Src/PrsStmt.HC:180,196` call it.
* `Src/KernelA.HH:7274-7286` — HolyC-visible imports `BCCompile/BCCtxNew/BCRun/BCDel` and
  `#define PAUSE ;`.

There is **no** `bytecode/` directory and **no** opcode enum in `Src/KernelA.HH`. The opcode enum
(`ABC_NOP, ABC_INTERN, ABC_GOTO, … ABC_CNT`, ~70 opcodes) is C-side only:
`c/w_bytecode.c:10-70`.

### 1.2 The control-flow loop

`AiwnRunBC()` — `c/w_bytecode.c:228` — is a **flat `switch` over one bytecode word**, with the
live machine state re-derived from the `ABCState` struct on *every entry*:

`c/w_bytecode.c:228-248`
```c
int64_t AiwnRunBC(ABCState *state) {
  cur_bcstate = state;
  ...
  uint32_t *bc = (void *)state->ip;
  ...
  int64_t i64, ai, bi, old_fp, old_addr, ret, fp = state->fp;
  ...
  ABCFrame *abcf = state->fun_frame, *new;
  ...
  switch (*bc++ & 0xffff) {
```

The machine state itself is tiny and lives in the heap:

`c/aiwn_bytecode.h:13-19`
```c
typedef struct ABCFrame { union { double fstk[32]; int64_t istk[32]; uint64_t ustk[32]; };
                          struct ABCFrame *next; int64_t sp; } ABCFrame;
typedef struct ABCState { ABCFrame *fun_frame; int64_t ip, fp, frame_sz,_sp; } ABCState;
```

**Every control-flow-changing opcode ends with `goto fin;` (i.e. `return`) rather than continuing
inside the switch.** Examples: `ABC_INTERN` :355-367, `ABC_SUB_RET` :401-405, `ABC_SUB_CALL`
:406-414, `ABC_CALL` :415-437, `ABC_RET` :438-459. `fin:` is `c/w_bytecode.c:817-819`:
```c
fin:;
  return retval;
```
So the interpreter is a **trampoline**: the C caller re-drives it, and the caller re-reads the
state (`AiwnRunBC` reloads everything from `state` each time). There is no deep C/wasm recursion
for a HolyC call chain, and no C stack to switch. Two extra exits implement cooperative
preemption, `c/w_bytecode.c:801-813`:
```c
  if (--cnt <= 0) { cnt = 2048; ... if (SDL_GetTicks64() - t > 100) goto soft_fin; }
  if (bc_awake) { soft_fin: state->ip = bc; return 0; }
  if (state->ip) goto again;
```
`bc_awake` is set by `BCAwake()` (`:86`) = "yield now"; `bc_interupt` bits are "pending interrupt"
and "interrupts enabled" (comment at `:82-84`).

The pump is `FFI_CALL_TOS_0_FEW_INSTS` (`c/w_bytecode.c:1838-1879`): one `ABCState` at a time, run
in ≤100 ms slices, return "still active". The browser entry point is emscripten's main loop:
`c/main.c:2255-2257` `emscripten_set_main_loop(EMMainLoop, 0, 1);` → `EMMainLoop` (`:2050-2058`) →
for a `.BIN` it calls `LoadMainsWasm` (`c/loader.c:451-495`), which runs the next `IET_MAIN`
top-level statement and *re-tries the same statement* if it did not finish:
```c
    case IET_MAIN:
      fptr = (i + module_base);
      if (FFI_CALL_TOS_0_FEW_INSTS(fptr, 1 << 21 /* Savage*/))
        return osrc;
```
Note `FFI_CALL_TOS_0_FEW_INSTS` keeps **one** static `state` (`c/w_bytecode.c:1841`): top-level
`IET_MAIN` statements are serialized; only the bytecode task machinery below allows several live
continuations.

---

## 2. Upstream's cooperative task switching under WASM

### 2.1 `setjmp`/`longjmp` become save/restore of a *per-task* `ABCState`

`c/main.c:1708-1709`:
```c
    PrsAddSymbolNaked("AIWNIOS_SetJmp", AiwnBCContextGet, 1);
    PrsAddSymbolNaked("AIWNIOS_LongJmp", AiwnBCContextSet, 1);
```
vs. the native build `c/main.c:1710-1711` (`AIWNIOS_getcontext` / `AIWNIOS_setcontext`).

`c/w_bytecode.c:1786-1807`:
```c
// to_stk as its a "naked" function
uint64_t AiwnBCContextGet(ABCState **to_stk) {
  ABCState *to = to_stk[0];
  ABCState *state = cur_bcstate;
  int64_t old_fp = *(int64_t *)state->fp;
  int64_t old_ip = ((int64_t *)state->fp)[1];
  ABCFrame *fr = (ABCFrame *)(old_fp + 16);
  to->_sp = (int64_t)state->fp + 16 + sizeof(ABCFrame);
  to->fp = old_fp;  to->ip = old_ip;  to->fun_frame = fr;
  return 0;
}
uint64_t AiwnBCContextSet(ABCState **to_stk) {
  ABCState *to = to_stk[0];
  ABCState *state = cur_bcstate;
  ...
  memmove(state, to, sizeof(ABCState));
  return 1;
}
```
That is the whole context switch: **a 32-byte `memmove` into the single `cur_bcstate`.** It works
because (a) the interpreter's live state is entirely that struct, (b) `AiwnRunBC` re-derives all
locals from it on each entry, and (c) the interpreter has already returned to the pump by the time
the switch happens (`ABC_INTERN`'s handler does `goto fin`).

`Spawn` side: `Src/KTask.HC:189`
```
  MakeContext(task->context_save_area,&CallPooPoo,(task->stk+MSize(task->stk))&-16);
```
bound to `AiwnBCMakeContext` (`c/main.c:1584`) = `c/w_bytecode.c:1808-1814`, which allocates a
fresh `ABCState` on its **own heap stack** (note `stk_ptr -= sizeof(ABCFrame)` and the `ABCFrame`
chain in `ABCStateNew`, `:1688-1710`). The per-task buffer is
`Src/KernelA.HH:3268`:
```
  I64	context_save_area[2048/8];
```

`Yield` in `Src/Sched.HC:57,72-142` is unmodified from native:
```
#define TaskContextSave AIWNIOS_SetJmp(Fs->context_save_area)
```
→ `AIWNIOS_SetJmp` copies the current machine state into **Fs's own** 2048-byte buffer and returns
0; task scan; then `TaskContextRestore` (`Src/Sched.HC:58-70`) does `AIWNIOS_LongJmp(task->
context_save_area)`, i.e. `memmove(cur_bcstate, task's state)`.

`TaskContextSetRIP` is again purely per-task — `c/w_bytecode.c:1965-1969`:
```c
int64_t AiwnBCTaskContextSetRIP(int64_t *stk) { ABCState *st = (ABCState *)stk[0]; st->ip = stk[1]; return 0; }
```
(used by `Src/Sched.HC:36,114` and `Src/KExcept.HC:87` to redirect a suspended task to `Break`).

### 2.2 The decisive answer to "A yields inside F; B then calls F"

Upstream: **nothing special happens.** The code object F is *re-entered at its entry address*
(`ABC_CALL` allocates a new `ABCFrame` on B's own heap stack and sets `state->ip` to F's bytecode
— `c/w_bytecode.c:415-437`). A's suspended frames are in A's `ABCState`/`ABCFrame` chain and are
untouched. Resumption is selected by *task*, never by *function*: there is exactly one `cur_bcstate`
at any moment and it is whichever task is running.

Note there is no "return twice" inside a wasm function upstream, because **there is no generated
wasm function**. The unit of suspension is the bytecode instruction; the unit of identity is the
task.

### 2.3 Our port's model (for contrast)

* Each generated function is one late-linked aux wasm module instance
  (`wasm/runtime_glue.js:169-191`), and each instance is handed **one** mutable imported global:
  `wasm/runtime_glue.js:175` `const resumeState = new WebAssembly.Global({value:'i64', mutable:true}, 0n);`
  → `Module.aiwnContextStates.set(actual, resumeState)` (`:190`).
* Emitter side: `vendor/mir/mir-gen-wasm.c:609-621` `w_context_load/w_context_store`; in the shared
  memory probe mode it is literally **one fixed slot for the whole program**,
  `vendor/mir/mir-gen-wasm.c:202` `#define WASM_CONTEXT_SLOT 32`. The comment at `:636-640`
  claims per-instance globals make it safe:
  *"one module's saved continuation can never redirect an unrelated generated function"* —
  which is true but **not sufficient**: it still allows *another task* entering the *same* module
  to adopt task A's continuation.
* Entry: `vendor/mir/mir-gen-wasm.c:642-700` `w_emit_resume()` — adopted purely on
  `magic == WASM_YIELD_MAGIC`, with **no notion of which task owns it**. The `pc==0` special case
  (`:661-664`) exists only to distinguish `TaskContextSetRIP/Break` from a continuation.
* `MIR_AIWN_YIELD` (`:1057-1067`) and `MIR_AIWN_SETJMP` (`:1118-1131`) *do* write the continuation
  into the per-task buffer (`w_save_state` → `eh_state_local`, operand 0 = `Fs->context_save_area`),
  and `c/wasm_state.c:52-54` already has `state_for_task()`; `AiwnWasmTaskContextSetRIP`
  (`c/wasm_state.c:79-85`) is correctly per-task. **The only task-agnostic piece is the module's
  resume slot**, selected once by `MIR_AIWN_LONGJMP` (`:1133-1146`, `w_context_store`) and then
  left standing until some future entry consumes it.
* `c/wasm_state.c:189-195` `FFI_CALL_TOS_0_FEW_INSTS` even *reads* that slot to decide which
  function to re-enter — i.e. the module global outlives the call by design.

So: task A yields in F ⇒ module(M_F) slot = A's state; task B then calls F ⇒ `w_emit_resume`
sees valid magic ⇒ **B resumes A's continuation inside F, running it with `Fs == B`**. A later gets
either B's frame or nothing. That is exactly the "corrupted continuation" the task suspects.

---

## 3. Job/message-queue pathology: identical sources, no WASM-specific change

Diff results (upstream vs ours):

| file | result |
|---|---|
| `Src/Message.HC` | **IDENTICAL** |
| `Src/Job.HC` | **IDENTICAL** |
| `Src/MultiProc.HC` | **IDENTICAL** |
| `Src/Sched.HC` | differs — but only by *our* `#ifndef TARGET_WASM` additions |
| `Src/FULL_PACKAGE.HC` | differs only in the `TARGET_WASM` define block + `HCRT2.DBG.Z` load |
| `Src/KernelA.HH`, `Src/KTask.HC`, `Src/CMain.HC`, … | differ (36 files) — ordinary commit drift between the two upstream snapshots, plus our allocator/codegen edits, not WASM scheduling |

`Src/Sched.HC` (ours vs upstream) — three hunks, all ours:
```diff
@@ TaskContextRestore
+#ifndef TARGET_WASM
   if(!Bt(&task->task_flags,TASKf_DISABLE_BPTS)) { ... *bp->addr=0xd4200000; }
+#endif
@@ Yield
-  Gs->last_yield=cnts.jiffies=__GetTicks;
+  I64 now=__GetTicks; // one clock read per yield, not one per skipped task
+  Gs->last_yield=cnts.jiffies=now;
+#ifndef TARGET_WASM
   ...bpt...
+#endif
@@ scan loop
-  if(task->wake_jiffy>__GetTicks) {
+  if(task->wake_jiffy>now) {
```
So upstream has **no** `TARGET_WASM` ifdef in `Src/Sched.HC`, `Src/Job.HC` or `Src/Message.HC`.
The only `TARGET_BYTECODE` uses in upstream `Src/` are `FULL_PACKAGE.HC:299-300,335-336,453-456`,
`KMath.HC:83`, `KDbg.HC:{2,57,96,123,181,226,333,443}`, `AIWNIOS_CodeGen.HC:{225,537,1419,1433,1502,1584,2105,2305}`,
`PrsStmt.HC:{180,196}`, `KernelA.HH:{3076,3954,4004,6863,6867,7274-7286}` — none of them in the
scheduler or job code.

### 3.1 `ScanMsg` and `JobRunOne` really are the same (and really can spin)

`Src/Message.HC:33-75` (both trees) — the loop:
```
I64 ScanMsg(I64 *_arg1=NULL,I64 *_arg2=NULL,I64 mask=~1,CTask *task=NULL)
{ ...
  tmpc1=&task->srv_ctrl.next_waiting;
  while (TRUE) {
    if (task==Fs)
      JobsHndlr(0);
    tmpc=tmpc1->next;
    if (tmpc==tmpc1) break;
    else { if (tmpc->job_code==JOBT_MSG) { QueRem(tmpc); ... JobDel(tmpc); ... goto sm_done; } }
  }
```
If the head job is not `JOBT_MSG` and `JobsHndlr` does not remove it, this loops forever — **this
pathology is inherited, not invented by us**. Two ways it is reached:

1. **`JobRunOne`'s `default:`** — `Src/Job.HC:319-320`:
   ```
   default:
     res=JOB_DONE;
   ```
   and `JobsHndlr` (`Src/Job.HC:355-379`) maps `JOB_DONE` to `goto jh_done` — returning without
   removing anything. With `JOBT_TEXT_INPUT == 0` (`Src/KernelA.HH:3111`) that means **a job whose
   `job_code` is 0/garbage pins `ScanMsg` forever.**
2. **The lock spin inside `JobsHndlr`** — `Src/Job.HC:361-366`:
   ```
   while (LBts(&task->srv_ctrl.flags,JOBCf_LOCKED))
     PAUSE
   ```
   with `PAUSE` a **no-op** (`Src/KernelA.HH:7286` `#define PAUSE ;`). If any task is suspended
   while holding `JOBCf_LOCKED`, every later `JobsHndlr` spins forever and the head job indeed
   "never drains".

`JobRunOne` releases the lock right after `QueRem` for its three real cases
(`Src/Job.HC:284-318`), keeps it across `default:`, and re-acquires it at the end with `Yield`
rather than `PAUSE` (`Src/Job.HC:342-350`).

### 3.2 Upstream *does* have the equivalent workaround — and it is already in our tree

`Src/MultiProc.HC:1-20` (identical in both trees), `CoreAPSethTask`:
```
      TaskKillDying;
      //Dirty fix by nroot.
      //Messages will return a JOBT_DONE(0) from a JobRunOne
      //Seth task's dont need messages so i will flush them
      FlushMsgs;
      do PAUSE
      while (LBts(&ctrl->flags,JOBCf_LOCKED));
    } while (ctrl->next_waiting!=ctrl && JobRunOne(0,ctrl));
```
This is upstream's acknowledgement of exactly the `default:`/`JOB_DONE` hazard (a `JOBT_MSG` at the
head of the Seth task's queue hits `default:`) — but note the loop shape: the Seth task busy-waits
with `PAUSE` and only calls `JobRunOne` when the queue is non-empty; it does **not** call
`JobsHndlr`, so it never hits the `LBts…PAUSE` spin above. The drain for the *idle* task is
`FlushMsgs`. Nothing WASM-specific; nothing for us to copy.

### 3.3 Cmdline tail

`Src/FULL_PACKAGE.HC:441-445` (identical in both trees):
```
if(IsCmdLineMode) {
  fp_getstr2=&_CmdLineGetStr;
  Spawn(&CmdLine);
  CoreAPSethTask;
}
```
Also identical: `if(!IsCmdLineMode){...}` at `:447`, and the `CoreAPSethTask;` at the end. Only our
`TARGET_WASM` define block (`:302-303`, `:344-345`) and the unconditional `DbgInfoRead` are ours.

**Conclusion for Q3: there is no upstream difference to port.** Upstream's sources have the same
`ScanMsg`/`JobRunOne` spin hazard; upstream avoids triggering it because every task that starts a
job always finishes it (a well-defined per-task continuation). Our spin is therefore a *symptom* of
the continuation model in §2.3, most plausibly a task that vanished inside `JobRunOne` holding
`JOBCf_LOCKED` (mechanism 2) or a `CJob` whose `job_code` got clobbered (mechanism 1).

---

## 4. What wingo's materials say about non-linear control flow

### 4.1 Module structure: one module per *batch*, one wasm function per closure

Not one module per function, and **no big dispatch loop inside generated code**. `jitModule()`
(`interp.cc`, end of file) compiles all pending `Func`s into **one** aux module:
```cpp
WasmCompiler comp;
for (Func *f : jitCandidates) comp.compileFunction(f);
return new WasmModule{comp.finish()};
```
Each closure body becomes one wasm function of type `(Env*, Heap*) -> Value`; control flow inside
it is emitted with **structured wasm** (`emitBlock` / `emitBrIf` / `emitEnd`, see the `If` and
`Call` cases in `WasmCompiler::compile`). Our flat `(block $done (loop $dispatch …))` +
`local.get pc; i32.const k; i32.eq; if` relooper (`vendor/mir/mir-gen-wasm.c:1413-1420`) is a
different, more general design (needed because MIR/HolyC has irreducible `goto` and we may resume
at any instruction).

### 4.2 Linking: identical trick to ours

`interp.cc` `emitImportSection()`:
```cpp
// Two imports: the memory and the indirect call table.
emitName("env"); emitName("memory"); ... emitName("env"); emitName("__indirect_function_table");
```
and the start/patch function (`emitRelocations()`):
```cpp
emitRefNull(...); emitI32Const(count); emitTableGrow(0); emitLocalSet(base);
emitLocalGet(base); emitI32Const(0); emitI32Const(count); emitTableInit(0, 0);
for (...) { emitI32Const(relocs[i]); emitLocalGet(base); emitI32Const(i); emitI32Add(); emitI32Store(); }
```
plus `interp.html`: `-Wl,--growable-table -Wl,--export-table`, and JS
`new WebAssembly.Instance(mod, {env:{throw_error, memory, __indirect_function_table}})`.
So our late-link (patch function + `table.grow`/`table.init` + publish table index,
`vendor/mir/mir-gen-wasm.c:1723-1735`, `wasm/runtime_glue.js:169-191`) is faithful to wingo.

### 4.3 His "return twice" trick: he doesn't have one — he has an interpreter fallback

Scheme closures never suspend. The only non-linearity is **falling back to the interpreter** for
code he did not compile — `interp.cc`, `Call` case:
```cpp
      // If there is jit code, jump out.
      masm.emitBrIf(0);
      // No jit code?  Call eval.  FIXME: tail calls.
      ... masm.emitVMCall(&VMCall::Eval, masm.vmCallTypes.Eval);
      masm.emitBr(1); // Called eval, jump past jit call with result.
```
i.e. generated code *calls back into the tree-walking `eval`* and the two share only the heap; the
only VM↔JIT state is the `Env*`/`Heap*` arguments and a GC root stack (`PushRoot`/`GetRoot`/
`PopRoots` VM calls). Every generated function runs to completion. There is **no** per-function
resume slot, no `__aiwn_resume_state` analogue, and no continuation anywhere in wingo's design.
The blog post's framing — *"late linking appears to be async codegen"*, i.e. the code becomes
available at some *later time*, never partially executes — is the whole point.

So: **neither source offers a correct per-module continuation.** Upstream-aiwnios solved it by not
generating wasm under WASM (§1-2); wingo solved it by not yielding. Our per-module
`__aiwn_resume_state` is the invention in the gap, and it is the unsound part.

---

## 5. Recommendation

### 5.1 Is the per-module single resume slot unsound?

Yes, for exactly the reason suspected. Upstream's invariant (worth writing down):

> **A continuation belongs to a task, never to a function.** Entering function F must never consult
> state keyed by F; it must start fresh at F's entry address and only the *currently running task's*
> saved machine state may redirect it.

Our `w_emit_resume` (`:642`) violates this: it adopts whatever continuation the module's global
points at, regardless of task.

Smallest faithful change, mirroring upstream's `AiwnBCContextGet/Set` +
`AiwnRunBC`-reloads-from-state structure: **make the resume slot call-scoped and task-selected,
instead of module-persistent.**

Concretely, in the host (`c/wasm_state.c`), not the emitter. In `AiwnWasmCall`
(`:97-110`), `AiwnWasmCallArgs` (`:111-140`) and `FFI_CALL_TOS_0_FEW_INSTS` (`:189-195`), around
every invocation of a generated `fptr`:

```c
/* Mirror AiwnRunBC(): adopt a continuation only if the *current task* owns one
   for *this* function.  c/w_bytecode.c:1786 AiwnBCContextGet writes into the
   task's own buffer; nothing lives on the code object. */
static void aiwn_set_resume_slot (void *fptr, int64_t v) { /* JS: Module.aiwnContextStates.get(fptr).value = v */ }
...
if (AiwnWasmIsCodePtr(fptr)) {
  int64_t *st = state_for_task (Fs);
  int64_t  v  = (st[0] == AIWN_WASM_STATE_MAGIC
                 && st[AIWN_WASM_STATE_FUNC/8] == (int64_t)(uintptr_t) fptr
                 && st[AIWN_WASM_STATE_PC/8]  != 0) ? (int64_t)(uintptr_t) st : 0;
  aiwn_set_resume_slot (fptr, v);
}
... invoke ...
aiwn_set_resume_slot (fptr, 0);   /* never let it outlive the call */
```

Why this is enough:

* The continuation bytes themselves are **already** per-task — `MIR_AIWN_SETJMP`
  (`vendor/mir/mir-gen-wasm.c:1118-1131`) and `MIR_AIWN_YIELD` (`:1057-1067`) both save through
  operand 0, which HolyC supplies as `Fs->context_save_area`
  (`Src/KernelA.HH:3268` `I64 context_save_area[2048/8]`), the same 2048 bytes upstream's
  `AiwnBCMakeContext` memsets.
* `w_emit_resume`'s existing `magic` test then behaves exactly like `AiwnRunBC` re-reading
  `state->ip`: adopt iff there is a live continuation *for me, for this task*.
* Clearing on return removes cross-task leakage for the `pc == 0` (`TaskContextSetRIP`) case too.

Belt-and-braces (optional, more literally upstream): add a task-identity word to `WasmState`,
written by `w_save_state`/`MIR_AIWN_SETJMP` from `Fs`, and have `w_emit_resume` compare it against
the current task through a new imported i64 global maintained at every `SetFs`. Then even a stale
global is unadoptable. Do **not** instead add more per-module state.

Keep (already correct): `AiwnWasmTaskContextSetRIP` / `GetRIP` / `GetRBP`
(`c/wasm_state.c:71-85`) operating only on the target task's buffer — the direct analogue of
`AiwnBCTaskContextSetRIP` (`c/w_bytecode.c:1965-1977`).

### 5.2 Diagnostics to add before assuming the fix works

1. In `ScanMsg` (`Src/Message.HC:44`), or better in a debug build's `JobsHndlr`, print
   `tmpc->job_code` and `task->srv_ctrl.flags` after ~1e6 iterations. This distinguishes
   mechanism 1 (`job_code` not in {2,3,4} and not 1 → `JobRunOne`'s `default:`, `Src/Job.HC:319`)
   from mechanism 2 (stuck `JOBCf_LOCKED`, `Src/Job.HC:361-366`).
2. Assert on every `MIR_AIWN_LONGJMP`/`YIELD` that the saved state's task word equals `Fs`, and
   trap when a module entry adopts a state for a task != `Fs` — that is the corruption signature.
3. Check `__GetTicks` actually advances inside one browser slice: upstream re-reads it in the scan
   loop (`Src/Sched.HC:131`) while our port caches one `now` per `Yield` (`Src/Sched.HC:75`); with
   a frozen clock every task whose `wake_jiffy > now` is skipped forever and only
   `Gs->seth_task` (`Src/Sched.HC:124-125`) is ever restored — which would also explain "the
   CmdLine servant task is never resumed".

### 5.3 If we need a bigger hammer

Mirror upstream wholesale for the WASM target: instead of resuming generated wasm mid-function,
have `MIR_AIWN_YIELD` return to the pump (as it already does) and let the pump be the *only*
resumer, with a per-task 2048-byte state struct and **no** per-module slot at all — i.e. accept
that a generated function always restarts from PC 0 unless the current task owns a continuation,
which is precisely what §5.1 implements. Anything short of "continuation identity == task
identity" will keep reproducing the A-yields-in-F / B-calls-F corruption.
