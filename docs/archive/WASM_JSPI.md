# Real JSPI: per-task WebAssembly stacks for aiwnios (no polyfill)

User directive (2026-12-02): JSPI must **not** be polyfilled.  The installed
Emscripten already **is** a git build (`emcc 7.0.1-git (ac0578743420…)`, at
`/usr/lib/emscripten`) and ships JSPI, so nothing has to be rebuilt from git —
`-sJSPI=1` is available today (see `tools/settings.py`: `if key == 'JSPI':
settings.ASYNCIFY = 2`, `tools/cmdline.py:787`).  All features listed in
`WASM_FEATURES.md` are the minimum target set; this document covers the one
that removes the biggest architectural compromise in the port.

## 1. Why this changes the design

Every generated HolyC function is its own auxiliary wasm module, late-linked
into the main module's indirect function table.  Because two wasm instances
cannot share a stack, the port so far emulated suspension itself:

* each aux module imported a per-instance mutable i64 global
  `__aiwn_resume_state`;
* `MIR_AIWN_YIELD` / `MIR_AIWN_SETJMP` saved the dispatch pc and every local
  into linear memory and returned a magic value, unwinding one frame;
* the host (`FFI_CALL_TOS_0_FEW_INSTS`) re-entered the *innermost* frame with
  that saved state.

That is a polyfill, and it is unsound: the slot is per **function**, not per
**task**, so two HolyC tasks suspended in the same function clobber each other,
and a task's *outer* frames are destroyed by the unwind and never rebuilt.
This is exactly what the full bootstrap hit (`ScanMsg` spinning at its loop
head with garbage locals: `Fs=0x2`, queue head `0x0`).

JSPI removes the need for it: a wasm stack that suspends through a
`WebAssembly.Suspending` import keeps **every activation below it alive**,
across instances.  Each HolyC `CTask` then owns a real, independent wasm stack
— the same semantics TempleOS gets from per-task native stacks.

## 2. Evidence (both probes use memory64 and run under Chromium)

### 2.1 Suspension through a JS import boundary

`wasm/jspi_chain_{a,b}.wat` + `wasm/jspi_chain.html`: module **A** calls module
**B** through a JS import (`new WebAssembly.Suspending(...)`, which itself calls
B's `WebAssembly.promising(...)` export); B suspends.

```
$ python3 wasm/serve.py 8114 . isolated
$ DISPLAY=:99 wasm/browser.sh http://127.0.0.1:8114/wasm/jspi_chain.html \
      /tmp/opencode/chrome-jspi1 dump-dom
WebAssembly.Suspending: true
WebAssembly.promising: true
pending suspensions: 2 (expect 2)
A entered=2 resumed=0 B entered=2 (expect 2/0/2)
resume order: first tag=7 value=100, second tag=7 value=200
chain1 result=4434 expect=4434
chain2 result=4544 expect=4544
A entered=2 resumed=2 B entered=2 (expect 2/2/2)
mem[0]=4321 (expect 4321)
RESULT: OK
```

Two stacks were pending simultaneously; each resumed independently; A's
pre-call local (`x*10`) and its linear-memory marker survived *its own*
suspension, so the activations were preserved, not restarted.

### 2.2 Suspension through the shared indirect function table (no JS frame)

`wasm/jspi_table_{head,tail}.wat` + `wasm/jspi_table.html`: the head reaches
the tail with a plain `call_indirect` on a table shared by both instances —
the exact shape aiwnios uses when its start function grows
`__indirect_function_table`.

```
$ DISPLAY=:99 wasm/browser.sh http://127.0.0.1:8114/wasm/jspi_table.html \
      /tmp/opencode/chrome-jspi2 dump-dom
pending suspensions: 2 (expect 2)
head entered=2 resumed=0 tail entered=2 (expect 2/0/2)
resume first with 100, second with 200
chain1 result=4434 expect=4434
chain2 result=4544 expect=4544
head entered=2 resumed=2 tail entered=2 (expect 2/2/2)
mem[0]=4321 (expect 4321)
RESULT: OK
```

Both probes also confirm the minimum feature baseline: memory64 modules
instantiate and suspend in Chromium.

## 3. Target architecture

1. **No per-module continuation slot.** Delete `__aiwn_resume_state`,
   `w_emit_resume`'s pc/local restore, the `WASM_YIELD_MAGIC` save protocol and
   `Module.aiwnContextStates` bookkeeping for *scheduling*.  (The debugger may
   still read a task's snapshot; snapshots become debugger-only.)
2. **`Yield()` suspends the real stack.** `MIR_AIWN_YIELD` becomes a call to a
   dedicated suspending import (`env.__aiwn_yield`) instead of a magic return.
   Nothing above it needs to know: the whole stack below the yield point is
   frozen and resumed by resolving the parked promise.
3. **Task switch = resume another stack.** The scheduler keeps
   `{ task -> parked resolver }`.  `TaskContextRestore(task)` asks the host to
   resume that task's stack; the current stack suspends in the same call.
   Tasks that have not started yet are started with the *promising*-wrapped
   entry — a brand new independent stack — from `Spawn()`.
4. **`setjmp`/`longjmp` inside one task stay as they are**: every generated
   frame already propagates the `LONGJMP` result upward, which is correct and
   free now that the frames above the target are real activations.  Only the
   *cross-task* case (currently a bogus "longjmp into another task's area")
   becomes "suspend; resume that task's stack".
5. Exports that may suspend are wrapped in `WebAssembly.promising`; every
   JS-visible call-out import of an aux module is wrapped in
   `WebAssembly.Suspending`.  The main module's own call-out import must be
   wrapped too (`-sJSPI_IMPORTS`), so C frames that call generated code can
   suspend with it.

## 4. Implementation checklist

- [ ] `CMakeLists.txt`: add `SHELL:-sJSPI=1` (and `-sJSPI_IMPORTS` /
      `-sJSPI_EXPORTS` for the entry points) to the `aiwnios` wasm link line.
- [ ] `wasm/runtime_glue.js`: wrap aux imports in `WebAssembly.Suspending`,
      aux exports in `WebAssembly.promising`, add the task->resolver map and
      `aiwnSpawnStack` / `aiwnResumeTask` entry points.
- [ ] `vendor/mir/mir-gen-wasm.c`: emit `MIR_AIWN_YIELD` as a call to the yield
      import; drop the resume-slot machinery from `w_emit_resume`,
      `MIR_AIWN_SETJMP`, `MIR_AIWN_LONGJMP`, `MIR_AIWN_CONTEXT_SET_RIP`.
- [ ] `c/wasm_state.c`: `AiwnWasmYield` (async JS), `AiwnWasmStartStack`,
      `AiwnWasmResumeTask`; keep `AiwnWasmSnapshot` etc. for the debugger.
- [ ] `Src/Sched.HC`: wasm definitions of `TaskContextSave` /
      `TaskContextRestore` and `Spawn` that use the new host calls.
- [ ] Re-run the full bootstrap in Chromium and Firefox; expect `Errs:0
      Warns:1714`, then the GUI sprite check on Xvfb `:99`.
- [ ] Remove all AIWNDBG instrumentation before integrating (telemetry slots
      72-232, the 100M pass cap, the `ScanMsg` MIR dump).

## 5. Status: JSPI wiring landed, remaining blocker isolated

Implemented in this worktree (build is green with `-sJSPI=1`, `--target=wasm64`):

* `CMakeLists.txt`: `--target=wasm64` (replaces `-sMEMORY64=1`) and
  `-sJSPI=1` / `-sJSPI_EXPORTS=EMMainLoop` on the `aiwnios` wasm link line.
  `main` is promise-capable by Emscripten's default JSPI export list
  (`tools/link.py:65`), which is what lets a Yield suspend through
  `BootAiwnios`' `FFI_CALL_TOS_0` frame.
* `c/wasm_state.c`: `AiwnWasmYield(self, next)` — an `EM_ASYNC_JS` that parks
  the calling task's stack (`Module.aiwnParked`), starts the next task's stack
  on first switch (`Module.aiwnStartTask`) or resumes it (`Module.aiwnWake`),
  then awaits its own park.  `AiwnWasmMakeContext` records the task's entry
  point instead of fabricating a resumable context.  `AiwnWasmStartMainLoop`
  drives `EMMainLoop` from JS (a plain `dynCall` main loop cannot suspend).
* `wasm/runtime_glue.js`: `__aiwn_ffi` is now a `WebAssembly.Suspending`
  import; `aiwnFfiCall` calls its target through a cached
  `WebAssembly.promising` wrapper and returns the promise when the callee
  suspended, so a suspension that starts in a C frame crosses the JS boundary
  and freezes every generated activation above it.
* `Src/Sched.HC` / `Src/KernelA.HH`: under `TARGET_WASM`, `TaskContextSave`
  is 0 (no setjmp in the switch path) and `TaskContextRestore(task)` calls
  `AiwnWasmYield(Fs,task)`.  Task policy (which task to run next, sleeping,
  Ctrl-Alt handling) stays in HolyC exactly as before.

The bootstrap now observes *consistent* scheduler state instead of corrupted
continuations: a JS-side dump of the `CTask` ring taken during the hang prints
`Adam Task CPU00` with `srv_ctrl.next_waiting = 0`, i.e. `task == Fs` is true
and `ScanMsg` calls `JobsHndlr` every iteration (the wasm entry chain shows
`JobsHndlr -> JobRunOne`), but the waiting queue is a NULL head.  `ScanMsg`
compares that head against `&srv_ctrl.next_waiting` (never equal) and, because
`job_code != JOBT_MSG`, loops forever without yielding.

Root cause of the NULL head: `Src/KTask.HC:131-133` compiles the queue init out
under `BOOTSTRAP` (`#ifndef BOOTSTRAP JobCtrlInit(&task->srv_ctrl); #endif`),
so every task created by `aiwnios -b` has `next_waiting == 0`.  Native
`-b` never observes it because the CmdLine task's `Exit` ends the process
before the Seth loop inspects the queue; in the wasm port the Seth loop is
entered first.  Next step: confirm on native which of `TaskInit`/`Spawn`/
`CoreAPSethTask` is expected to initialise `srv_ctrl` under `BOOTSTRAP` and
make the wasm path match (no port-only special case in `ScanMsg`).

## 6. Architecture directive: HCRT ships as a late-linked WASM module

Stock aiwnios bootstraps with the **bytecode** compiler and ships the HCRT *in
bytecode*; the running compiler then emits bytecode too.  The equivalent for the
non-bytecode WASM port is therefore not "compile the HCRT in the browser on
every load" but:

1. **The HCRT is built ahead of time and shipped with aiwnios** as late-linked
   WASM modules (one module per generated function, exactly the shape
   `wasm/runtime_glue.js:aiwnLateLink` already consumes) plus the data image
   the AOT path already produces (`IET_MAIN`, `IET_REL_*`, `IET_CODE_HEAP`,
   the `wasm_data` blob in `c/backend.c`).
2. **The JIT compiler inside that HCRT links what it compiles into the same WASM
   symbol context**: `CL_Compile` → `MIR_wasm_emit_module_ex` →
   `AiwnWasmLateLink()` grows the shared table and publishes the table index as
   the function address.  A JIT-compiled HolyC function is therefore addressable
   by the very same `call_indirect` path as the shipped HCRT functions; there is
   no separate "browser-only" or interpreter path.
3. Because the shipped HCRT is compiled **without** `BOOTSTRAP`, its tasks have
   initialised servant queues (`JobCtrlInit`), so the Seth loop idles and
   `Yield()`s instead of walking a NULL `srv_ctrl.next_waiting`.  The
   `Src/KTask.HC` guard is left intact for a runtime that only AOT-compiles the
   bootstrap (native `-b`), and the WASM port additionally initialises it
   because it really executes the tail (`CoreAPSethTask`).

Bootstrap is single-core throughout: `c/main.c` defines `mp_cnt` as 1 for the
C-side frontend that compiles the JIT compiler and the HCRT, and the shipped
HCRT keeps `mp_cnt == 1`; cooperative task switches are therefore only ever
between tasks on that one core, which is exactly what the JSPI per-task stacks
in §3 implement.

Consequence for the browser runs: a `-b` load is the *build* step (it exercises
the whole C-frontend → MIR → late-link path in the browser), while the
supported runtime path is "load the shipped HCRT modules, then JIT".  Both use
the same late-link mechanism, so there is only one code path to keep correct.
