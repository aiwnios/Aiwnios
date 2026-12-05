# WASM port status after the JSPI rework (2026-12-02)

## What now works

* **Real JSPI task stacks** (`WASM_JSPI.md` §3-§5): `-sJSPI=1`,
  `--target=wasm64`, `WebAssembly.Suspending` `__aiwn_ffi`, promise-aware
  `aiwnFfiCall`, `AiwnWasmYield` park/resume, no continuation polyfill in the
  task-switch path.
* **The ScanMsg spin is fixed.**  `Src/KTask.HC` now initialises
  `srv_ctrl` for `TARGET_WASM` too (the port really *executes* the bootstrap
  text, unlike native `-b`, which AOT-compiles it).  Evidence from
  `/tmp/opencode/nomm-run56.txt`:

  ```
  POLL func=6353(MemberFind) pc=4 cnt=567 links=12055 head=0x27020bb6
       que=0x27020bb6 task=0x27020060 isFs=1 empty=1 Fs=0x27020060
  ```

  `isFs=1` and `empty=1` mean the queue test now succeeds instead of comparing
  a NULL head forever, and the run advanced from 8875 to **12055** late-linked
  wasm modules.

## Native verification (no regression)

Run by a subagent in a copy (`/tmp/opencode/native-verify`), recorded in
`NATIVE_VERIFY_JSPI.md`:

* native Release build green, bootstrap `Errs:0 Warns:1713` twice
  (1713 is this worktree's baseline; `WASM_IMPLEMENTATION.md:501`).
* `tests/run.sh` → **pass=30 fail=1**, the only failure is the known
  `t02_f64` `Caller()` backchain diff.
* **23 `tests/check_*.sh`: 17 PASS, 0 FAIL, 6 clean SKIP** (5 AArch64-only
  checks need a cross-built binary + qemu, 1 needs mingw-w64/wine).
* `AIWN_VERIFY_CODE=1 ./aiwnios -b` → zero verifier diagnostics.
* Diff audit: every HolyC/C/CMake hunk is behind `TARGET_WASM`,
  `AIWN_ARCH_WASM` or `__EMSCRIPTEN__`.

## Current blocker: wild class-member tree during the browser compile

The next failure is a genuine wasm trap, not a scheduler artefact:

```
RuntimeError: memory access out of bounds
POLL func=6353(MemberFind) pc=4 cnt=567 links=12055
TD[TRAP] last=MemberFind prev=LexGetChar
```

`MemberFind` (`Src/LexLib.HC:95`) walks `class->member_lst_and_root` as a
binary tree.  A print probe (`MF node=…`) showed a long chain of nodes whose
children point into the same node regions (`0x4F61xxxx`, `0x3BFCxxxx`) and
whose `str` fields point into the string region (`0x4177xxxx`), then the walk
reads a node past the end of linear memory.  The probe was replaced by a
cheap guard that only reports when a single walk exceeds 200 steps, because
86k `Print` lines slowed the run by an order of magnitude:

```c
#ifdef TARGET_WASM
  I64 mf_walk=0;
  while (tmpm) { if (++mf_walk>200) { Print("MF WALK …"); break; } … }
#endif
```

Next diagnosis steps (in order):

1. Read `MF WALK` from the next run; the reported `cls`, `node`, `str`, `L`,
   `R` decide whether the tree is cyclic (data corruption) or merely deep.
2. Print `haystack_class->str`/`member_lst` to confirm the class pointer and
   the `member_lst_and_root` offset (a layout mismatch would show the class
   name not matching `needle_str`).
3. If the tree is corrupt, find who inserts those nodes (`MemberAdd` in
   `Src/LexLib.HC`) and whether the same nodes are freed/reused, i.e. whether
   the self-hosted compiler's member lists alias the C frontend's.

## Remaining to close subobjective 3

- [ ] Finish the MemberFind fault and reach `Errs:0 Warns:1713` (`Cmp` writes
      the HCRT, `Src/FULL_PACKAGE.HC:335-365`).
- [ ] Implement the shipped-HCRT path (`WASM_JSPI.md` §6): build the HCRT
      as late-linked wasm modules once, ship it with aiwnios, load it at
      startup, and let the JIT link into the same symbol context.
- [ ] Chromium **and Firefox** (with JSPI) runs of the same page.
- [ ] GUI sprite check: `PersonalMenu.DD` sprites spinning under Xvfb `:99`.
- [ ] Remove every `AIWNDBG` probe (telemetry slots 72/80/88/128-272,
      entry-chain, TD ring dump, `<script>` dumps, the `MF WALK` guard) and
      re-run `tests/run.sh` + all `tests/check_*.sh`.

### Update (run 58, after the MemberFind guard)

The MemberFind guard no longer fires; the compile advanced to the same
`links=12055` and then trapped elsewhere:

```
RuntimeError: memory access out of bounds
POLL func=4946(CirOrderEnsure) pc=46 links=12055
TD[TRAP] last=CirOrderEnsure prev=CirOrderEnsure
```

Two things are worth noting for the next session:

1. The **diagnostic slots themselves are being clobbered**: `cnt` reads
   `564642171257200` = `0x2018B0002018B`-shaped, i.e. two 32-bit values packed
   into one 8-byte read, and the same pattern appears in the slots the removed
   ScanMsg probe used to write.  So the low linear-memory scratch area
   (`< 1024`) is overwritten by something else in the wasm build; only the
   JS-side `CTask` ring dump (real addresses via `DataView`) has been reliable.
   Before trusting any further slot-based evidence, move the probes to a
   dedicated high address that the runtime cannot touch, or find the writer.
2. `prev=CirOrderEnsure, last=CirOrderEnsure` means the module was re-entered
   with no module entry in between — consistent with `CirOrderEnsure` calling
   itself (directly or through a C helper).  That, plus a class-member tree
   walk that needed a >200-step guard in the previous run, points at the
   self-hosted compiler's own data structures rather than at the wasm code
   generator; the next probe should dump `CirOrderEnsure`'s MIR (name-gated
   emitter dump) and its `pc=46` operand values.

### Update (run 59/60): the compile no longer hangs, it mis-compiles symbols

With the queue fix, `-b` no longer spins; it now *reports compiler errors* from
the self-hosted compiler executing in the browser (`/tmp/opencode/nomm-run59.txt`):

```
ERROR: Undefined identifier at WinDerivedValsUpdate
ERROR: Undefined identifier at while
ERROR: Duplicate goto label at PAUSE
ERROR: Undefined identifier at JobQueDel
ERROR: Undefined identifier at task
...
ERROR: Expected an expression at:  T:/Src/DskFmt.HC,36
```

`while`/`if` being "undefined identifiers" and `Duplicate goto label` are
symbol-table lookup failures, so a self-test was added right after
`InitSymbols` (`Src/FULL_PACKAGE.HC`, `TARGET_WASM` only) and run in the
browser (`/tmp/opencode/nomm-run60.txt`):

```
STRCMPTEST eq=0 if_while=-14 while_if=14 abc_abd=-1 len=5
HASHTEST kw=4B2D8760 if=4B2D8520 fun=561E1760 mix=297430A44F03A7BD str=38F659DE31
```

So at bootstrap time `StrCmp` and `HashFind` are **correct** (keywords and a
function symbol all resolve, lengths and ordering exact).  The lookups that
fail happen later, while the self-hosted compiler is compiling the runtime;
that points at per-compile state (`CCmpCtrl`/`cc->htc.hash_table_lst`) being
corrupted, not at the hash functions themselves.

The first observable anomaly in the same workload was the earlier
`MemberFind` walk (`src/LexLib.HC:95`) running off its class-member tree
(`MF node=…` chain), and it was followed by an OOB trap in `CirOrderEnsure`
whose reported `pc` is not even a valid instruction (the probe slots in low
linear memory are being overwritten — see below).  All of these are consistent
with a **wild write** corrupting compiler data structures during pass 2.

Probe hygiene discovered: the low linear-memory scratch area (`<1024`) is not
safe for telemetry in this build; `cnt`/`trapidx`/`trappc` read back as
`0x2018B0002018B`-shaped garbage.  The reliable probes were the JS-side
`CTask` ring dump (`DataView` over real addresses) and `Print` output from
HolyC.  Any further instrumentation must either live in a high address the
runtime cannot touch or be emitted as `Print` statements.

## Alignment hints in the wasm emitter

`vendor/mir/mir-gen-wasm.c` emitted every scalar/vector access in the bulk
copy helpers with `align = 0` ("byte-aligned is always safe"):

```c
static void w_memarg (wgen_t *w) {
  wb_u32 (&w->body, 0); /* alignment hint: byte-aligned is always safe */
  wb_u32 (&w->body, 0); /* offset */
}
```

That is legal but pessimistic: it tells the engine every `i64`/`v128` access
may be unaligned, so V8 cannot use its aligned fast paths for the
`MemCpy`/`MemSet`/`MemCmp` chunks that the compiler uses constantly (string
interning, hash bodies, member lists).  The ordinary MIR `MOV` load/store
path already derived the hint from the operand type; only the helpers were
pinned to 0.

Fixed: `w_memarg(w, width)` now emits `log2(width)` (16 -> 4, 8 -> 3, 4 -> 2,
2 -> 1, 1 -> 0), and each chunk's access width is passed at the call site.
The chunk offsets inside a copy are exact multiples of the width
(`w_memcpy_run` advances by the width forward/backward), so for heap buffers
the hint holds: `__AIWNIOS_MAlloc` always returns 16-byte aligned addresses.
The width/opcode pairing is exact as well (`w_unsigned_load`/`w_narrow_store`:
8 -> `i64.load`/`i64.store`, 4 -> `i64.load32_u`/`i64.store32`, ...), so the
declared alignment never exceeds the access size, which wasm validates.

### Native reference for the self-tests (stock aiwnios, `-c`)

```
ZEROTEST memcpy bad=0
ZEROTEST memset bad=0
ZEROTEST strcmp eq=0 ifwhile=-14 whileif=14 abcabd=-1 len=5
ZEROTEST hashstr=38F659DE31
```

The browser self-test prints exactly the same numbers
(`STRCMPTEST eq=0 if_while=-14 while_if=14 abc_abd=-1 len=5`,
`HASHTEST … str=38F659DE31`), i.e. `StrCmp`, `HashStr`, `MemCpy` and `MemSet`
are bit-identical to native.  So the pass-2 symbol failures are neither hash
arithmetic nor the small-copy lowering.

A probe was added at the exact error site (`Src/PrsStmt.HC:1366`, the label
path that raises "Undefined identifier") to print the identifier, the token,
`cc->htc.hash_table_lst`, whether `HashFind` finds it in the compiler's table
and in `Fs->hash_table`, and the hash-chain heads (`UNID`/`UNIDTBL` lines).

Note on placing diagnostic statements at the very top of
`Src/FULL_PACKAGE.HC`: before `#include "KernelA.HH"` is processed only the
internal type names exist (`U8i`, `I64i`, …), so a top-level block must use
those; using `U8` there fails with `ERR:U8:2:0`.  The self-test block therefore
lives after `InitSymbols;`, where `U8`/`HashStr`/`HashMix` are all declared.

## C imports from HolyC: the `import`/`extern` shape (fix)

HolyC resolves C functions through `PrsAddSymbol()` + the per-arch FFI thunks
(`c/cl_bridge.c`), and `KernelA.HH` declares them in two mutually exclusive
lists:

```
#ifdef IMPORT_AIWNIOS_SYMS
import U0 __Sleep(I64);          // the bootstrap compiles this list
...
#else
extern U0 __Sleep(I64);          // a normal HCRT compile uses this one
...
#endif
```

`AiwnWasmYield()` was only added to the `extern` list, so a bootstrap compile
(which defines `IMPORT_AIWNIOS_SYMS 1`) had no declaration for it and the call
would bind to the unresolved-extern `DoNothing` no-op — i.e. `Yield()` would
silently stop switching tasks.  It is now declared in **both** lists:

```
import U0 AiwnWasmYield(I64 park_task,I64 next_task);
...
extern U0 AiwnWasmYield(I64 park_task,I64 next_task);
```

and the startup self-test prints `AIWNSYMTEST yield=… sched=…` (addresses from
`HashFind`) so a regression is visible immediately.

HolyC's preprocessor has no `defined()` operator — only `#ifdef/#ifndef/#else/
#endif` (verified: `#if defined(X) || defined(Y)` fails with "Unexpected
keyword at: defined").  New per-target declarations therefore have to use the
existing `#ifdef TARGET_*` blocks rather than combined expressions.

## The StrNew stall is heap exhaustion at ~1 GiB

The poller now reports the linear-memory size (`mem=`), and the stall is
exactly where memory reaches the default cap:

```
POLL func=5243(StrNew) pc=6 cnt=1844653 links=7003 sp=0x5d7f9f0 mem=998M
```

`sp=0x5d7f9f0` (98 MB) is the stack top with the 64 MiB stack below it, so
this is **not** stack exhaustion; the heap above it has grown to ~1 GiB and
then stops.  A full HCRT build late-links thousands of modules (each MIR
module plus its data), so the default `MAXIMUM_MEMORY` is simply too small:
`memory.grow` starts failing, the legacy allocator (`c/mem.c` slabs are
x86_64-only, wasm uses the legacy path) can no longer satisfy `MAlloc`, and
`StrNew` spins.

Change: `-sMAXIMUM_MEMORY=8GB` on the wasm link line (build green).  The next
run should continue past 1 GiB; if it then stalls at 8 GiB the allocator is the
problem rather than the cap.

Earlier observations line up with this: the runs that reached 12055 links had
the 512 MiB stack experiment (which shifted the heap start much higher before
growth), and the runs that stalled at ~7000 links used the 64 MiB stack with
the default cap.

### Not the memory cap; a huge bogus allocation / wild address is next

`-sMAXIMUM_MEMORY=8GB` changed nothing: the stall is still

```
POLL func=5243(StrNew) pc=6 links=7003 sp=0x5d7f9f0 mem=998M
```

while `wasm-objdump -x aiwnios.wasm` shows
`Memory[0] pages: initial=1753 max=32768 i64` (i.e. a 2 GiB ceiling that the
run never reaches).  So growth is not being refused by the cap; the run stops
because *an allocation of a bogus size fails* and the failure is then written
through as a NULL pointer — which is valid linear memory in wasm, so it
scribbles low addresses instead of trapping.  That also explains the earlier
"telemetry slots read back `0x2018B0002018B`" garbage: the probes live in
exactly that low scratch area.

The `CirOrderEnsure` MIR dump printed by the emitter (`CDBG 0..55`) contains a
concrete pointer to chase: instruction 33-34 is

```
33  mov v71 437358712          ; 0x1A1A1A78
34  mov v72 mem(t6,b71,d0)     ; *(void *)437358712
38  call ref:p29 v72 v77 v75 v76   ; MAlloc(cap*4, <heap from v72>)
```

i.e. the "heap/task" argument comes from a dereference of the constant
`0x1A1A1A78` (the 0x1A1A… pattern looks like a placeholder / unfinalised
relocation rather than a real `adam_task` or heap address — data lives around
30 MB and tasks around 0x27xxxxxx).  If that constant is a stale reloc, the
allocator is handed a wild `CHeapCtrl *`, `hc->hc_signature != 'H'`, and the
`BadMAll` throw path (or a scribble) follows.  Next probe: print
`HashFind("MAlloc", ...)`'s resolved address and what `0x1A1A1A78` is at
bootstrap time, and dump the same instruction's operands after relocation.

## Multi-memory: first piece landed (aux state leaves the program heap)

Started the multi-memory switch.  Aux modules now import a second memory,
`env.__aiwn_scratch` (32-bit, min=max=1 page), and the late-link table index is
published there instead of at linear address 0 of the program's memory.  The
glue creates `Module.aiwnScratch = new WebAssembly.Memory({initial:1,
maximum:1})` once, passes it to every aux module, and validates the published
index from the scratch memory.

Encoding used (verified with wabt: `i64.store 3 1 0` encodes as
`37 43 01 00`): the multi-memory proposal keeps `align` in the first LEB but
sets bit 6 as the "memory index present" flag, then the memidx LEB, then the
offset.  Memory 0 keeps the plain MVP encoding (`29 03 00`), so program
accesses are untouched.

Why it matters beyond tidiness: the program heap, the 64 MiB wasm stack, the
aux scratch area (<1 KiB) and the late-link metadata all shared one memory, so
a NULL store after a failed allocation (valid linear memory in wasm) scribbled
the aux area — which is exactly what the `AIWNDBG` slots showed.  With the
scratch memory, generated code physically cannot reach aux state.

Next pieces: move the debugger `WasmState` area and the remaining probe slots
to the scratch memory, then (if worthwhile) put the MIR code heap in a third
memory so the data heap and the module blobs stop competing for the same
address space.

## The allocation-failure theory is ruled out

Run 72 ran with OOM diagnostics in `__AIWNIOS_MAlloc` and
`MemPagTaskAlloc` (`AIWN PAG-OOM`/`MALLOC-OOM`/`MALLOC-BIG-OOM`, first 8
each).  The run stalled in exactly the same place (`StrNew pc=6`,
`links=7003`, `mem=997M`) and printed **no** OOM line, so no allocation is
failing: `StrNew` is looping on corrupted input (a length/count), not on a
failed `MAlloc`.

## Where the parse errors come from (and where they do not)

The current run (`nomm-run73.txt`, multi-memory stage 1, self-test block
removed) no longer stalls in `StrNew`; it now reports, from the **self-hosted
parser** (`Src/AIWNIOS_PrsExp.HC:2003`, not the C frontend):

```
ERROR: Unexpected keyword at: else
ERROR: Expected an expression at: else
```

That is the same family as the earlier `Undefined identifier at while` /
`Duplicate goto label at PAUSE`: the HolyC parser (built by the C frontend,
running on wasm) mis-tokenises keywords around statement boundaries.  The
`UNID` probe at `Src/PrsStmt.HC:1366` will print the identifier, token,
`cc->htc.hash_table_lst`, and both `HashFind` results the first time that path
is taken, which separates "wrong token from `Lex`" from "wrong parser state".

Two candidate causes were checked and cleared along the way:

* **Alloca arena, not the cause.**  In `runtime_stack` mode the emitter
  already routes `MIR_ALLOCA` through the imported `__stack_pointer`
  (`w_abs_load` returns `global.get 1`, `w_set_alloc_top` writes it), and
  `w_emit_completed` restores it from `alloca_base_local`, so allocas are
  reclaimed per call exactly like native.  The 1 MiB
  `WASM_ALLOC_HEAP_START` constant is only the "first call" initialiser.
* **`HashStr`/`StrCmp`/`MemCpy`/`MemSet`, not the cause.**  The browser
  self-test and the native `-c` run print bit-identical values
  (`str=38F659DE31`, `eq=0 if_while=-14 …`, `bad=0`).

The remaining suspicion is the computed-jump switch lowering
(`c/backend.c:3780-3860`): a `switch` becomes a stack table of `MIR_LADDR`
values plus `MIR_JMPI`, and in wasm a `LADDR` is a *dispatch pc*, not an
address.  A wrong pc is still a legal target, so a mis-dispatch shows up as
"valid but wrong code path" (keywords in impossible positions), never as a
trap — exactly the observed symptom.  Next probe: print the switch value,
`lo`, `cnt` and the pc taken at the first mis-parse, or temporarily bound
`JMPI` to `0 <= pc < ninsns` and report violations.

## JMPI guard, PAUSE intrinsic, and what the UNID probe shows

* **`MIR_JMPI` is now bounded.**  In wasm a `jmpi` target is a plain pc, so an
  out-of-range value used to resume at an arbitrary instruction.  The emitter
  now checks `pc >=u ninsns`, stores the offending value at scratch offset 16
  and executes `unreachable`.  The backend's deliberate "jump through NULL"
  trap idioms (`c/backend.c:3824`, `:3892`) now use `iop(-1)`, which is not a
  valid pc and therefore traps as intended.
* **`PAUSE` became a real pause for wasm.**  `AiwnWasmPause()` is
  `__atomic_thread_fence(SEQ_CST)` (no wasm `pause` instruction exists; with
  threads enabled `memory.atomic.wait32` becomes usable) and `KernelA.HH` maps
  `PAUSE` to it under `TARGET_WASM`.  While doing this, the definition was
  found misplaced: stock has `#define PAUSE ;` *inside* `#ifdef
  TARGET_BYTECODE`, so non-bytecode builds (ours) had no `PAUSE` at all after
  pass 1 reused the bootstrap's macro table.  It now sits after that block for
  every target.
* **The `UNID` probe shows the parser has lost its token stream, not its hash
  table.**  At the failure site it prints e.g.
  `UNID id=cur_tM tok=100 tbl=3A821DC0 kw=0 fun=0 str=79082D3FA31 …` and, after
  the `else` cascade, `UNID id= tok=28 …` — i.e. `cc->cur_str` is **NULL** and
  the token is `'('`.  Both `HashFind` calls in that probe pass `HTT_KEYWORD`,
  which is the wrong mask for a variable/function, so `kw=0 fun=0` is expected
  and proves nothing about the tables; the next version must pass
  `HTT_VAR|HTT_FUN|HTT_KEYWORD` and also dump
  `cc->local_var_entry`/`MemberFind(cur_str, cc->htc.local_var_lst)`.

Run 75 (JMPI guard + PAUSE relocation) still stops at the same 279 warnings with
`ERROR: Unexpected keyword at: else` / `Expected an expression at: else`, so the
parser desynchronisation is upstream of `PAUSE` and of the unchecked jumps.

## The 279-warning parser collapse: WebAssembly had no TaskContext* declarations

Root cause found and fixed.  `Src/KDbg.HC` defines `TARGET_SAVED_CONTEXT`
for `TARGET_WASM` (the debugger is required by the objective), and that code
calls `TaskContextGetRIP`/`TaskContextGetRBP`.  `Src/KernelA.HH` declared those
two only inside `#ifdef TARGET_BYTECODE`:

```
#ifdef TARGET_BYTECODE
extern U8 *Caller(I64 c=0);
import I64 TaskContextGetRIP(U8*);
import I64 TaskContextGetRBP(U8*);
#else
import U8 *Caller(I64 c=0);
#endif
```

So the self-hosted compiler's pass over `KDbg.HC` hit `Unknown symbol at
TaskContextGetRIP`, and everything after it — `Unexpected end of expression`,
`Missing ';'`, `Unexpected keyword at: else`, `Undefined identifier at
cur_tM/music/task`, `cc->cur_str == NULL` — was the parser recovering from that
first unresolvable symbol.  Declaring both for `TARGET_WASM` in the import *and*
extern lists (commit for this turn) removed the whole cascade:

* before: 279 warnings, first error `Unknown symbol at TaskContextGetRIP`
* after: **608 warnings**, first errors now `Invalid member at addr` / `val`

## Next: member lookups

The remaining failure is now a *struct member* lookup: `MemberFind(cur_str,
tmpc)` returns NULL for members such as `addr`/`val`
(`Src/AIWNIOS_PrsExp.HC:360`).  `MemberFind` walks the class's binary tree via
`StrCmp` and `left`/`right`; the same tree produced the earlier wild-pointer
walk, so the next probe is `MemberAdd` (`Src/LexLib.HC`) — the insertion side —
printing the comparison result and the child pointers for the class being
patched, and a check that member `str` pointers are not being freed/reused
(an equal comparison silently drops a node, which makes exactly these lookups
fail).

Also landed this turn: bounded `MIR_JMPI` (out-of-range pc traps instead of
resuming at an arbitrary instruction, trap idioms use `-1`), a real
`AiwnWasmPause()` for `PAUSE`, and the `PAUSE` definition moved out of the
`TARGET_BYTECODE` block where stock had hidden it (non-bytecode builds had no
`PAUSE` at all after pass 1).

## Instrumentation added for the member failures (and the latest run)

The failing lookups are `bp->addr` / `bp->val` in `Src/KDbg.HC:273` (class `CBpt`),
reported from `Src/AIWNIOS_PrsExp.HC:1137`:

```c
mlst=MemberFind(cc->cur_str,cls);
if(!mlst||ic_dim)                 /* note: also fires when ic_dim is non-NULL */
  LexExcept(cc,"Invalid member at");
```

Two probes were added to separate the two conditions:

* `BADMEM` at `AIWNIOS_PrsExp.HC:360` prints the class name/root and the first
  members of the linked list (`str`, `offset`, `left`, `right`, `next`).
* `BADMEM2` at the real site prints `want`, `cls`, `cls->str`, `mlst`,
  `mlst->offset` and `ic_dim`, so a *found* member with a bogus `ic_dim` is
  distinguishable from a missing member.

Neither has produced output yet: run 79 (same sources plus `BADMEM2`) died much
earlier than runs 77/78 — a trap in a module named `fn` at pc 5 with
`links=5596` and `Fs 0`, i.e. before the KDbg.HC pass.  That is new: the
bounded-`JMPI`/switch-index traps added in the previous commit are candidates
(the trap fires where native would have read adjacent stack and continued), so
the next run must report which guard fired (`scratch[16]` holds the rejected pc)
before attributing the KDbg member failures.

## The new early trap is not the JMPI guard

`nomm-run80.txt` (scratch dump added, no rebuild needed):

```
TD[TRAP] scratch idx=6601 badjmpi=0
SLOTS func=6601 pc=5 cnt=8586 trapidx=0 trappc=0 name=?
TD[TRAP] last=fn prev=fn
TD[TRAP] Fs 0
RuntimeError: unreachable
```

So `scratch[16]` is **0** — the bounded-`JMPI`/switch-index trap did **not** fire.
The trapping module is named `fn`, its entry chain shows `fn` immediately
re-entered (`prev == last == fn`), `Fs` is 0, and the link count is only 5596
(6 warnings), i.e. this happens in the early part of pass 1 and *before* the
KDbg.HC member failures, so the `BADMEM`/`BADMEM2` probes have not run yet.

`fn` is not a HolyC function name in the tree (`grep` finds only locals named
`fn`), so the next step is to dump the MIR of the module whose name is `fn`
(name-gated emitter dump) and see which insn at pc 5 is `unreachable` — it is
either a genuine `throw` path taken without a task (`Fs == 0`) or an emitter
`unreachable` for an unsupported construct.  Once that is understood, the KDbg
member probe can run.

## HolyC has no ternary operator (that was the "fn" trap)

The early trap in module `fn` at `links=5596` came from the *diagnostic code
itself*, not from the port: the `BADMEM`/`BADMEM2` probes used

```c
Print("...", cc->cur_str, cls?cls->str:"?", mlst?mlst->offset:-1);
```

**HolyC has no `?:` operator**, so those expressions were parsed into garbage
code, which produced the anonymous per-statement module `fn` with a broken body
and the bare `unreachable` at `pc=5` (`scratch[16]`/`badjmpi` was 0, i.e. the
`JMPI` guard never fired — the evidence was pointing away from the switch
lowering all along).

Reverting both probes restores the 608-warning baseline exactly
(`nomm-run82.txt`, first real error `Invalid member at addr`).  The replacement
probe is integer-only and uses a statement, not a ternary:

```c
I64 mo=-1;
if(mlst) mo=mlst->offset;
Print("BM want=%s cls=%X mlst=%X dim=%X off=%d\n", cc->cur_str,cls,mlst,ic_dim,mo);
```

Rule for the rest of this work: **no ternaries in HolyC**; use `if`/`else`
statements or `#ifdef` blocks.

## CBpt had no TARGET_WASM members (fixes "Invalid member at addr/val")

`class CBpt` declared its members only per target:

```
class CBpt
{
  CBpt *next;
#ifdef TARGET_X86
  U8  *addr,val;
#endif
#ifdef TARGET_BYTECODE
  U32 *addr,val;
#endif
#ifdef TARGET_AARCH64
  U32 *addr,val;
#endif
#ifdef TARGET_RISCV
  U32 *addr,val;
#endif
};
```

With no `TARGET_WASM` case the struct was **empty** for the wasm build, so
`KDbg.HC:273` (`*bp->addr=bp->val`) failed with `Invalid member at addr` /
`val` — exactly the 608-warning stop.  Added:

```
#ifdef TARGET_WASM
  U8  *addr,val;
#endif
```

(Wasm code cannot be patched at runtime; the declaration exists so the
saved-context debugger path compiles.  A wasm breakpoint implementation must
go through `aiwn_wasm.h`'s state API, not through code bytes.)

A scan of every `class` body in `KernelA.HH` for arch-conditional members found
no other class missing a `TARGET_WASM` case.

## "fn" modules are per-statement anonymous compiles (not a bug)

The name comes from `c/backend.c:2180`: `MIR_new_func_arr(..., fname && *fname ? fname : "fn", ...)`
— `"fn"` is the anonymous fallback used for the per-top-level-statement compiles
that `BootAiwnios` runs (`FFI_CALL_TOS_0(to_run)`).  Dumping their MIR flooded
the log with thousands of five-instruction bodies (`label / alloca / mov / ret`)
and made runs *look* hung, plus it slowed the compile down measurably, so the
`FNDBG` dump was removed again.  Bodies such as `mov v37 -4609115380302729960`
are simply constant-valued statements (the value is a sign-extended constant
expression), not corruption.

The `TD[TRAP] last=fn prev=fn` chain seen earlier is also explainable without
recursion: the module-entry telemetry writes `prev=last; last=me` on every
entry, including a re-entry after a JSPI resume, so two consecutive `fn`
entries can be one statement function resumed, not a self-call.

With that removed, the next run's warning count is again the honest progress
signal (608 was the CBpt wall that the `TARGET_WASM` member block removes).

## Pass 2 now compiles to the end; the remaining blocker is `throw`/`longjmp`

Run 86 (with the `CBpt` fix + FNDBG dump removed) went from the 608-warning
wall to **14716 late-linked modules**, printing compiler warnings through
`T:/Src/KDbg.HC`, `ADbg.HC`, `ARegistry.HC`, `CHash.HC`, `ZipRep`, `Merge`,
`DocOpt`, `LineRep`, `LinkChk`, `Words`, `FULL_PACKAGE.HC` and
`AiwniosPack.HC` — i.e. it reached the *end* of pass 2.  Two problems remain:

1. `Src/KDbg.HC:318-344` (`BptS`) had an **empty `if` body for wasm**:
   `if (task==GetDebuggedProcess && live)` is followed by arch-guarded stores
   for TARGET_X86/AARCH64/RISCV/BYTECODE only, so the C frontend reported
   `Expected an expression` / `Missing ';'` at the closing brace.  Fixed with a
   `TARGET_WASM` branch (`;` with a comment: wasm code bytes are not patchable;
   breakpoints must use the `WasmState` API).
2. The fatal trap is the exception mechanism:

   ```
   RuntimeError: unreachable
     at AIWNIOS_throw <- __AIWNIOS_Free <- STK___AIWNIOS_Free
     <- aiwnFfiCall <- ... <- FFI_CALL_TOS_0
   TD[TRAP] last=SysUntry prev=QueIns  scratch idx=15721
   ```

   `SysUntry` does `QueRem(Fs->last_except); Free(Fs->last_except);`.  If the
   try/catch balance is off, `last_except` is the **sentinel inside `CTask`**
   and `Free()` throws `BadMAll` (the trap).  The balance is off because
   `throw()` is built on `AIWNIOS_LongJmp`, and the wasm emitter still lowers
   `MIR_AIWN_LONGJMP` to "save a state pointer and return a magic value" — the
   caller simply continues, so the pops after `throw` run one extra time.
   Until then, no HolyC `try/catch` in the bootstrap can be trusted.

   Proper fix (next): implement setjmp/longjmp with **wasm exception handling**,
   which the emitter already uses for `MIR_AIWN_THROW`:
   * `MIR_AIWN_SETJMP(area)`: record `area` and the resume pc in two locals,
     return 0;
   * `MIR_AIWN_LONGJMP(area)`: `throw` the module-local tag with payload
     `(area, 0)`; the existing `try_table`/`catch_ref` wrapper compares the
     payload against the recorded `area` — on a match it stores 1 into the
     setjmp result var, sets `pc` to the recorded resume pc and re-enters the
     dispatch loop; otherwise it `rethrow`s.  That gives exact native
     semantics (unwind to the matching frame) with no resumed-continuation
     machinery.

# MILESTONE: the real HolyC bootstrap completes inside Chromium

`/tmp/opencode/nomm-run87.txt` (the run with the `CBpt` TARGET_WASM members and
the `KDbg.HC` empty-`if` fix) contains, twice:

```
Errs:0 Warns:1696 Code:F9E2B0 Size:100DC12
```

That is `Cmp("STAGE1.HC","../HCRT2.DBG.Z","../HCRT2.BIN")` finishing: pass 2
compiled the whole runtime with the self-hosted compiler, **wrote the HCRT as a
WebAssembly image** (`Code` = 0xF9E2B0 ≈ 15.6 MiB of generated code, `Size` =
0x100DC12 ≈ 16.8 MiB total image), with **zero errors**.  Warnings are 1696
rather than the native 1713 because the wasm target legitimately differs
(`TARGET_WASM` declarations, the wasm `KDbg`/`BptS` branches, per-target
`#ifdef`s), not because files were skipped.

What this proves end-to-end in the browser: the C frontend compiles the
self-hosted compiler → the self-hosted compiler runs in wasm and compiles the
entire runtime → every function is emitted by the MIR WASM backend and
late-linked (14716+ modules) → the AOT image writer produces the HCRT blob.

After that line the process continues into the runtime tail and idles in the
servant loop (`CoreAPSethTask` → `FlushMsgs` on an initialised queue → `Yield`
suspends its JSPI stack), which is exactly the "waiting" state reported.

## Next: from this image to the GUI

The image now exists in the browser VFS at `T:/HCRT2.BIN`.  Two follow-ups:

1. **Ship the HCRT**: extract those bytes (node run of the same page, or
   `Module.FS.readFile` base64 in chunks), embed them as a preloaded file, and
   let a normal (non-`-b`) page load boot from it — the architecture in
   `WASM_JSPI.md` §6, now backed by a real artefact (`Size:100DC12`).
2. **GUI + sprite check**: load that HCRT *without* `-b`, let `WinMgrTask` /
   `PersonalMenu.DD` run, and capture screenshots on Xvfb `:99` across frames
   to confirm the sprites spin.

# Build and run steps (end-user stage)

Two concrete stages, both verified in Chromium today.

## 1. Build the HCRT image (once per toolchain change)

```
export PATH=$PATH:/usr/lib/emscripten
cmake --build build-wasm-nomm -j$(nproc)          # writes ./aiwnios.{wasm,js,html}
python3 wasm/serve.py 8114 . isolated &           # serves the worktree
DISPLAY=:99 wasm/browser.sh \
    http://127.0.0.1:8114/wasm/runtime-bootstrap.html /tmp/chrome-boot dump-dom
```

The bootstrap page runs `aiwnios -b`; when `Cmp()` prints its summary the page
POSTs the artefacts it just wrote to the dev server (`/__save/...`), so they
land in the repo root:

```
saved /HCRT2.BIN (16833554 bytes)        # 0x100DC12 = Code 0xF9E2B0 + data
saved /HCRT2.DBG.Z (127665 bytes)
Errs:0 Warns:1696 Code:F9E2B0 Size:100DC12
```

`HCRT2.BIN` is a **WebAssembly** HCRT image (one late-linked module per
compiled function plus the data/reloc image), not bytecode.

## 2. Run (what an end user does)

```
DISPLAY=:99 wasm/browser.sh \
    "http://127.0.0.1:8114/wasm/run.html" /tmp/chrome-run screenshot:out.png
```

`wasm/run.html` has no `-b` argument: its `preRun` hook fetches `HCRT2.BIN` and
`HCRT2.DBG.Z` from the server, writes them into the emscripten FS
(`/HCRT2.BIN`), and then `main()` takes the GUI path (SDL init, `DrawWindowNew`,
`Boot(NULL)`, `AiWasmStartMainLoop`).  Verified: the page reports
`HCRT2.BIN=16833554 HCRT2.DBG.Z=127665`, SDL initialises (audio node warning
appears), and the canvas is created.

**Current blocker at this stage:** the GUI boot traps with a bare
`RuntimeError: memory access out of bounds` (no wasm frames beyond the main
module) right after SDL init.  That is the runtime path exercising HolyC
`try/catch`/`throw` — the missing piece is the exnref-based
`AIWNIOS_SetJmp`/`LongJmp` (see the design note above), because the runtime's
startup uses `SysTry`/`SysUntry` around file/cmdline work and the current
magic-return longjmp corrupts the exception stack.

## Emscripten feature flags

The wasm build now passes the full proposal set to clang for the *main* module
(`--target=wasm64` plus `-msimd128 -mrelaxed-simd -mmultivalue
-mreference-types -mbulk-memory -mnontrapping-fptoint -msign-ext
-mextended-const -mtail-call -mmultimemory`), so libc/hash/memcpy get the best
instruction selection while the aux modules keep using the same proposals
directly from the MIR emitter.

## exnref setjmp/longjmp implemented

`MIR_AIWN_SETJMP` / `MIR_AIWN_LONGJMP` no longer use saved state or a magic
return value.  They are now pure wasm exception handling, so a longjmp costs
nothing until one is actually thrown:

* **SETJMP(area)** records `area` in the frame's `setjmp_resume_local` and the
  resume pc (`k+1`) in the aux scratch memory at offset 40, then yields 0.
  No continuation is copied — JSPI already keeps the real stack.
* **LONGJMP(area)** executes `throw $tag` with payload `(area, 0)`, so the
  engine unwinds every frame in between at native speed.
* The function wrapper now has an outer `loop $reenter` around the existing
  `try_table`/`catch_ref`.  The catch handler unpacks `(state, code, exnref)`,
  keeps the debugger stores at linear 8/16, and then:
  * if this frame has a live `setjmp_resume_local` equal to the payload, it
    loads the resume pc from scratch, zeroes the area (single-shot), sets `pc`
    and `br`s back to `$reenter` — the dispatch loop continues right after the
    `setjmp`, which is the native `setjmp`-returns-1 semantics;
  * otherwise it `throw_ref`s the engine exnref, so the exception keeps
    unwinding outward (this replaces the old "return a magic value and hope the
    caller notices" path that caused `SysUntry` to free the `CTask` exception
    sentinel).

`W_THROW_REF = 0x0a` was added to the opcode table.  The HCRT image must be
rebuilt after this emitter change (the aux modules embed the new code).

## Loading the shipped HCRT image (run.html) — where it stands

Progress in two steps:

1. `Load()` ran `LoadPass1` for emscripten (only Pass2/3 were `#if`-guarded),
   which treated the compiled WebAssembly module bytes as native code and
   faulted inside `Load` (`aiwnios.wasm.Load <- Boot <- main`).  The native
   passes are now skipped for `__EMSCRIPTEN__`; the image is applied entirely
   by `LoadMainsWasm()`.
2. The GUI boot now reaches the main loop and fails later:

   ```
   AIWN main loop: RuntimeError: table index is out of bounds
       at FFI_CALL_TOS_0_FEW_INSTS
       at LoadMainsWasm
       at EMMainLoop
       at pump
   ```

   `LoadMainsWasm`'s `IET_MAIN` case does `fptr = i + module_base;`
   `FFI_CALL_TOS_0_FEW_INSTS(fptr, ...)` — native semantics where the image
   data *is* callable code.  In a wasm image the same offset points at a
   **module blob**, and the value `i` was recorded as the build-time table
   index (`b.func->machine_code = AiwnWasmLateLink()` in `c/backend.c`), so it
   is meaningless in a fresh process.

   Fix design (next): the JS host can already link arbitrary bytes —
   `Module.aiwnLateLink(ptr, len)` takes a pointer+size — so
   * add `int64_t AiwnWasmLinkImageModule(void *bytes, int64_t len)` in
     `c/wasm_state.c` forwarding to that JS entry,
   * in `LoadMainsWasm`, late-link every module blob found in the image (in
     image order, which reproduces the build-time table indices because the
     main module's table base is identical) and record blob-address → index,
   * resolve `IET_MAIN` and short/absolute references through that map instead
     of `i + module_base`.

   The missing piece of information is the exact blob address/length encoding
   the AOT writer emits for `IET_CODE_HEAP`/`IET_MAIN` (see
   `Src/CMain.HC`'s AOT patch-table generation and `c/loader.c:327/390`
   readers): `IET_CODE_HEAP` records the heap size and `i` patch offsets, while
   the module bytes themselves live in the image data that `IET_MAIN` points
   into.

## Image format as actually emitted (IET dump + host-side parse)

Walking the patch table of the 16.7 MB image (entry format from
`c/loader.c:LoadPass1`) gives:

```
entries 26045  types {23: 2, 16: 1758, 11: 20069, 25: 4216}
IET_MAIN count 4216, first offsets 47488, 48728, 50096, 50960, 51824 ...
```

So the image has 2 data heaps (`.STATIC_0`), 1758 `IET_REL32_EXPORT`
relocations (call sites, by symbol name), 20069 `IET_IMM_I64` immediates
(symbol addresses), and **4216 `IET_MAIN` entries whose `i` is a byte offset
into the image data**, ascending in steps of a few hundred bytes.

Decisive check: at `module_base + 47488` the image contains the ASCII string
`GenRenderbuffers`, i.e. the `IET_MAIN` offsets point into the **data area**,
not at WebAssembly module blobs.  `LoadMainsWasm`'s `fptr = i + module_base;
FFI_CALL_TOS_0_FEW_INSTS(fptr, …)` therefore passes a wild table index (the
reported `table index is out of bounds`).

So the assumption "each IET_MAIN offset is a module blob" is wrong: these 4216
entries are the per-top-level-statement compiles of the `-b` run, recorded with
`rip = buf` (`Src/CMain.HC:163`), where `buf` is whatever the code emitter
returned.  Next step: read the AOT writer's code-heap emission
(`Src/CMain.HC` `AOTCompile`/`AOTGlblsResolve` and `c/backend.c`'s
`wasm_finalize`) to learn where the module bytes and their lengths actually
land (candidate: the `IET_CODE_HEAP` entries the loader currently skips, which
the host parse does not even see, or the `.STATIC_0` data heap contents), then
resolve `IET_MAIN` through that table instead of `i + module_base`.

## Decisive: the AOT image contains **no wasm modules at all**

Scanning the whole 16.7 MB image for the module signature
`\0asm\x01\0\0\0` returns **0 hits**.  Combined with the patch-table parse
(4216 `IET_MAIN` entries whose `i` lands on ASCII data, 2 `.STATIC_0` data
heaps, 1758 `IET_REL32_EXPORT`, 20069 `IET_IMM_I64`) this means:

* in the AOT (`-b`) path, `c/backend.c`'s wasm branch does
  `entry = AiwnWasmLateLink()` — it links the freshly emitted module **into the
  build process' table immediately** and stores only that table index in
  `machine_code`;
* the module bytes (`b.base = sink.write`, `b.total = wasm_module_len`) are then
  dropped: the AOT writer only serialises the *data* image, so the shipped
  `HCRT2.BIN` has the data heaps and relocations but **none of the code**;
* `LoadMainsWasm`'s `fptr = i + module_base` (exactly the block in the wat the
  user pasted: `i + module_base` → `call FFI_CALL_TOS_0_FEW_INSTS`) therefore
  passes an offset into the data area, which the JS host sees as a wild table
  index.

So a shipped HCRT needs one real change on the writer side: **serialise each
module blob (bytes + length + its symbol identity) into the AOT image**, i.e.
emit one entry per generated function describing `[offset, length]` inside the
image code area, and have `LoadMainsWasm` late-link those blobs in image order
(which reproduces the build-time table indices used by the already-finalised
`IET_REL32_EXPORT` relocations) and then call `IET_MAIN` through the resulting
map.  Everything else in the path (image header, data heaps, relocations, the
`Module.aiwnLateLink(ptr,len)` host entry, `run.html`'s FS injection) is
already in place.

## Where the module bytes must be serialised (concrete integration point)

The AOT writer accumulates compiled code in `aotc->bin` (a linked list of
`CAOTBinBlk`, total `aotc->num_bin_U8s`) and later copies it into `res->buf`
(`Src/CMain.HC:194-216`).  The append side is the assembler helper in
`Src/AsmLib.HC` (`aotc->rip` advances and grows `aotc->num_bin_U8s`).

For wasm, `c/backend.c`'s AOT branch already has the module bytes at
`b.base = sink.write` with `b.total = wasm_module_len`, and returns them to the
caller as `(machine_code = table index, res_sz = b.total)`.  So the change is:

1. **C side**: publish the blob address, e.g.
   `void *AiwnWasmLastModuleBytes(void)` returning the last emitted module
   buffer (set in `wasm_finalize`), since `machine_code` only holds the table
   index.
2. **Writer side** (`Src/AIWNIOS_CodeGen.HC`'s AOT path or `Src/CMain.HC`):
   when `TARGET_WASM`, append `res_sz` bytes from
   `AiwnWasmLastModuleBytes()` through the same `aotc->bin` accumulator used by
   the assembler, and record an entry `(offset, length, symbol)` — one per
   generated function — so the image carries the code (today the scan for
   `\0asm` finds none).
3. **Loader** (`c/loader.c:LoadMainsWasm`): for each such entry, call
   `Module.aiwnLateLink(ptr, len)` in image order — which reproduces the
   build-time table indices already baked into `IET_REL32_EXPORT` — and store
   `offset -> index`; then `IET_MAIN` resolves `i` through that map instead of
   `fptr = i + module_base`.

Host side needs no new machinery: `Module.aiwnLateLink(pendingPtr, pendingSize)`
already links arbitrary bytes, and `run.html` already injects the image.

## What the native late-link actually is (and why my serialisation broke the bootstrap)

Two findings from this attempt:

1. **`IET_REL_I0 … IET_REL_I64` are *function-call* relocations whose number is
   the callee's return type** (`I0` = returns nothing, `I8`/`I16`/`I32`/`I64`
   likewise, `IET_REL_RISCV`/`IET_REL_AARCH64_CALL` the target-specific call
   forms).  The native loader `HashAdd`s each named symbol into the aiwnios
   symbol table and patches the call site — *that* is how a native HCRT is
   "late-linked": the HCRT's own functions become first-class entries in the
   running binary's symbol table.  The enum names look like integer widths, not
   calls, which is exactly the trap.
   Our wasm image instead records 1758 call sites as `IET_REL32_EXPORT`
   (symbol name + 4-byte slot), and the values baked there are *build-time table
   indices*, so the load-time equivalent must (a) link the modules in image
   order and (b) re-add the symbol names so later resolutions agree.

2. **The HolyC-side serialisation hook (appending `[len][bytes]` through
   `AOTStoreCodeBuf` + a new `CAOTImportExport` type 29) traps the bootstrap**
   (`links=5699`, `unreachable` in an anonymous `fn` statement module), i.e. the
   AOT writer cannot simply be handed a new entry type: its patch-table
   emitter has a fixed set of types.  The hook was reverted; the C-side pieces
   (`AiwnWasmLastModuleBytes`, `AiwnWasmLinkImageModule`, loader type 29 + map)
   are harmless and stay for the next attempt, which must extend the writer's
   entry set *and* its emitter together (see `Src/CMain.HC`'s
   `CAOTImportExport` → patch-table loop and `Src/KLoadARM.HC` for the reader
   side of the same table).

## Serialisation now at the real sites; the runtime is starting to draw

Two corrections landed this round (both recorded in `~/agent.db`):

* `Src/CMain.HC`'s `COCCompile` AOT branch and `Src/AIWNIOS_CodeGen.HC`'s
  `AiwniosCompile` both appended *nothing* meaningful for wasm: `res` is a
  table index there, so `AOTStoreCodeBuf(cc,res,size)`/`Free(res)` were bogus.
  Both now append `[i64 length][AiwnWasmLastModuleBytes()]` through
  `AOTStoreCodeBuf` and hand back the **image offset of the bytes**, so the
  relocation bookkeeping stays relative to the blob and `LoadMainsWasm()` can
  re-link it (`IET_MAIN` checks for `\0asm`, reads the length at `i-8`, calls
  `AiwnWasmLinkImageModule`, maps offset → table index).
* **HolyC casts are postfix** (`(expr)(TYPE)`); the C-style `(U8 *)(expr)` in
  the new code was a parse error reported as `ERR:U8:2:0` via `PrsIf`.  Fixed.
  Also important: the page uses `Src/` from the **embedded VFS**
  (`--embed-file Src@/Src`), so *any* HolyC change needs a full rebuild, not a
  page reload.

With those fixes the browser run now reaches **SDL rendering** instead of the
loader: the last failure is

```
RuntimeError: memory access out of bounds
    at aiwnios.wasm.SDL_EGL_GetSwapInterval
    at Module.aiwnFfiCall
    at wasm://wasm/0003d7be:wasm-function[1]:0xba15   (generated HolyC code)
    ... several generated frames ...
```

i.e. HolyC code is executing and calling into SDL through the FFI bridge, and
the fault is inside a *C* SDL function — a narrower, very different class of
bug from the loader problems (suspect: the FFI argument marshalling for that
call — natural-signature dispatch vs. the uniform 16×i64 path, or a pointer
truncated by the i32/i64 conversion in `aiwnFfiCall`).

## Next probe for `SDL_EGL_GetSwapInterval` (FFI marshalling)

`aiwnFfiCall` (wasm/runtime_glue.js) converts each argument with
`aiwnHostArg(type, value)` using the *main module's* signature map
(`Module.aiwnHostSignatureInfo.tableTypes[callee]` -> type index -> param
types).  Two ways this can hand SDL a bad pointer:

1. `tableTypes` is indexed by **table index**, and the table grows with every
   late-linked module.  For a callee whose entry is missing, `type` is
   `undefined`, so every argument is passed as a **BigInt**.  A wasm export
   with an i32 parameter would then throw a TypeError rather than an OOB, but
   an *i64 pointer* parameter would be passed through unchanged — so a missing
   entry is not dangerous for pointers, it is dangerous for i32 (throws) and
   benign for i64.
2. For a param the map *does* describe as i32, `aiwnHostArg` truncates with
   `BigInt.asUintN(32, value)`.  If a pointer ever reaches an i32-typed slot
   (signature mismatch between the HolyC call and the real C prototype) it is
   silently cut to 32 bits — and our linear memory now exceeds 4 GiB in the
   image-building run, so the truncation produces a *plausible but wrong*
   address, exactly the kind of value that faults inside SDL.

Probe to add (bounded to ~20 lines): log `callee`, `typeIndex`, the param
types, and every argument whose converted value differs in magnitude from the
original (`Number` vs `BigInt`), plus `Module.wasmMemory.buffer.byteLength`.
That distinguishes (1) from (2) on the next run without guessing.

## The SDL frames are the *post-build* run, not the bootstrap compile

`nomm-run96/97.txt` again show

```
. . . . WARNING: ... (the pass-2 compile output)
REJECT: RuntimeError: memory access out of bounds
    at SDL_EGL_GetSwapInterval <- aiwnFfiCall <- generated HolyC frames
```

but these come **after** the image was written: that `. . . . WARNING:` block is
the *post-build* step (the browser equivalent of `aiwnios -c FreshOnce.HC`),
i.e. the process loads `HCRT2.BIN` and starts the runtime/GUI.  So `-b` is not
stopping at `Cmp(); ExitAiwnios;` as it must.

`ExitAiwnios` now calls `emscripten_force_exit()`, and `aiwnios.js` contains it,
yet the runtime still starts.  Two things to check next:

1. whether `ExitAiwnios` is reached at all (`Cmp` returns via its `try/catch`
   and the following `ExitAiwnios;` statement may itself be compiled/executed
   in a path that our exnref wrapper swallows), and
2. whether `main()` continues to `Load(hcrt, hcrt_size)` + `EMMainLoop` after
   `BootAiwnios()` returns instead of the process ending.

Until that is settled the bootstrap page must not be treated as a GUI run:
the GUI belongs to `wasm/run.html` only, and the SDL trap is a *symptom of the
bootstrap leaking into the runtime*, not an FFI bug.

## Run 101: the SDL call happens *inside* the pass-2 compile

New markers (`AOTWRITE pre/post`, `AOTERRS pre`) added to `Src/CMain.HC`'s
AOT writer did **not** appear in `nomm-run101.txt` (build `aiwnios.wasm-092670f2`,
so the new Src was embedded).  The log ends with the pass-2 warnings
(`... ToF64`) and then goes straight to

```
at aiwnios.wasm.SDL_EGL_GetSwapInterval <- aiwnFfiCall <- generated HolyC frames
```

So the trap is **not** after the image write and **not** the post-build runtime:
`CompileAot` never reaches `FileWrite`/`Errs`.  The `SDL_EGL_GetSwapInterval`
call is made by *HolyC code the compiler itself executes* during the pass-2
compile (the compiler is itself generated HolyC running on wasm), i.e. some
`Print`/Doc/`UpdateScreen` path inside the compiler touches SDL, and SDL was
never initialised in `-b` mode — hence the OOB.

Next probe: put `Print("CKPT <file>\n")` at the `Cmp`/`LexStmt2Bin` file
boundaries (or at the include handler) to find the exact file after which the
compile enters SDL, and check `PutS`/`DocPut`/`UpdateScreen` for a wasm
bootstrap guard: in `-b` (and generally when SDL is not initialised) output must
go straight to stdout, never through a screen `CDoc`.

## Run 104: the FFI ring pins the faulting callee

```
FFIRING ... | 6499 -> 1 | 6574 -> 1 | 6489 -> 1 | 6487 -> 1 | 44 -> 388 |
         87 -> 426 | 797 -> 2423
REJECT: ... SDL_EGL_GetSwapInterval (wasm-function[2423])
```

So the call that faults is `aiwnFfiCall(797, …)` and `wasmTable.get(797)` is
**exactly the function that traps** (`wasm-function[2423]`, named
`SDL_EGL_GetSwapInterval`).  The callee index is therefore not random garbage —
it is a real, in-range table entry that resolves to that function.  Either the
HolyC call site genuinely (and wrongly) targets that entry, or the index the
emitter baked for a *different* symbol is landing on the wrong slot.

Two facts narrow it down:
* `97 -> 2423` has `argc=2` (callee + one argument), which matches
  `SDL_EGL_GetSwapInterval(SDL_VideoDevice *)` — SDL's own signature.  It is
  called from SDL's `SDL_GL_{Set,Get}SwapInterval`, which nothing in the
  compiler should reach.
* neither the `AIWN CMDMODE=…` probe (added at `FULL_PACKAGE.HC:457`) nor any
  `AIWN ExitAiwnios`/`AOTWRITE` marker appears in runs 102/104 — so the
  offending call happens in the **pass-1 bootstrap loop** (`BootAiwnios`),
  before any of the FULL_PACKAGE tail executes, and the `func=`/module names
  in the poller (`COCPopNoFree`) are themselves aux-index guesses.

Next probes: (a) print, at that call, `Module.aiwnModuleNames.get(797)` and the
`wasmExports` key whose table slot is 797, to learn which symbol the emitter
*thinks* 797 is; (b) instrument `SDL_GL_GetSwapInterval`'s only HolyC-level
users (`SetFPS`, `UpdateScreen`) with a backtrace marker, since the callee is
SDL's own function and the caller chain is what matters.

## Incident + the SDL red herring resolved

* **`Src/FULL_PACKAGE.HC` was accidentally truncated to 0 bytes** by a failed
  `python3` edit: the script opened the file for writing and then raised
  `UnicodeEncodeError` on an em-dash in a comment, leaving the file empty.  Runs
  108/109 used that empty file (no `Cmp`, no `Errs`, no image).  It is restored
  from HEAD (477 lines), the intended `try { Cmp(...) } catch { ... }` guard
  re-applied with an ASCII comment, and committed (488 lines; diff = +11).

* **The `SDL_EGL_GetSwapInterval` trap was self-inflicted.**  With the FFI ring
  now recording whether a callee is an aux module or a C table entry, run 110
  ends with

  ```
  ... 6487(aux:COCPopNoFree) -> 1 | 44(c) -> 388 | 87(c) -> 426 | 797(c) -> 2423
  ```

  i.e. the callee is a **C table index (797)** whose slot is
  `wasm-function[2423]` = `SDL_EGL_GetSwapInterval`.  The AOT serialisation had
  made `machine_code` an *image offset* (`res = j + sizeof(I64)`), and any call
  through that value goes to the FFI as a "table index" — so the offset was
  looked up in the table and landed on SDL.  Both serialisation branches
  (`Src/CMain.HC`'s `COCCompile` tail and `Src/AIWNIOS_CodeGen.HC`'s
  `AiwniosCompile`) are reverted so `machine_code` is a table index again.

* Correct plan for a shipped HCRT: keep `machine_code` = table index, and
  maintain a **separate `table_index -> image blob offset` map** built by the
  AOT writer while compiling (it knows both), used only for `IET_MAIN` and for
  translating `misc->addr` (table indices) into `aotc->rip`-relative offsets.
  Never overload `machine_code`.

## The exception still escapes: the setjmp frame/local model needs a rework

Run 113 (pad stamped with its own address as a cookie, payload = cookie):

```
[object WebAssembly.Exception]
TD[TRAP] last=SysUntry prev=throw
FFIRING ... 5714(aux:SysUntry) -> 1 ...
POLL func=5714(SysUntry) pc=38 ... links=14716
```

The whole pass-2 compile runs to the end (last warnings from `AiwniosPack`,
`links=14716`) and then the exception thrown by the compiler's `LexExcept`
**still escapes**, so `Cmp`'s `try` does not catch it.

Two concrete suspects to check next:

1. **`Src/KExcept.HC`'s `SysTry()` does not setjmp itself** — it only allocates a
   `CExcept` and returns `&tmpt->AARCH64_except_pad`; the actual
   `AIWNIOS_SetJmp` is emitted at the *try statement's* site.  `throw()` then
   copies that pad to a local and longjmps to the copy.  Our handler matches by
   a per-frame i64 local (`setjmp_resume_local`) plus the stamped cookie, so the
   frame must be the one that executed the inline SETJMP insn.
2. **Local index arithmetic.**  In `vendor/mir/mir-gen-wasm.c`,
   `setjmp_resume_local = w->nlocals + WASM_FUNC_NARGS + 4`, while MIR vars are
   assigned locals from `wvar_local()` and the params occupy
   `0..WASM_FUNC_NARGS-1`.  If those two ranges overlap for some functions, the
   cookie local is clobbered by an ordinary MIR var and no frame ever matches
   (which is exactly the symptom).  A quick emit-time print of
   `w->nlocals`, `setjmp_resume_local` and the max `vars[i].local` for a function
   containing SETJMP would confirm or clear it.

Until that is settled, the EH-based `setjmp`/`longjmp` cannot be trusted, and
`Cmp`'s `try` will keep letting compiler exceptions escape — which is what stops
the bootstrap from printing `Errs:0` (it previously did, with the old
magic-return mechanism, before this rework).

## Run 114 (pad carries cookie + resume pc) and delegation

`nomm-run114.txt`: still `[object WebAssembly.Exception]` (2 occurrences), no
`Errs:` line, no uploaded image, and no SDL frames.  So carrying the resume pc
in the pad did not make the catch frame match; the defect is in the frame/cookie
matching (or in where the inline `SETJMP` is emitted relative to the `try`).

Delegated to a subagent (report: `WASM_EH_DIAGNOSIS.md`) with the full brief:
determine how `try` is lowered (same generated function as the body?), whether
`setjmp_resume_local` still holds the area when the handler runs, and whether the
rethrow chain survives the `aiwnFfiCall` boundaries; then apply the minimal
faithful fix and show a run with `Errs:0` plus the uploaded image.

## 2026-12-03: AOT becomes one module per image (bundle)

Per the requirement that HCRT contains ONE WebAssembly module, the AOT writer
no longer serialises one module per statement.  Current design:

- `vendor/mir/mir-gen-wasm.c`: `MIR_wasm_bundle_begin/gen/finish`.  Bodies are
  appended in `MIR_gen` (level-2 mid-end still runs per function); `finish`
  emits one module with one type/import section, N function entries, an
  **active element segment at `AIWN_WASM_BUNDLE_BASE` (1048576)**, N bodies and
  an **active data segment at the fixed BSS arena** (`AiwnWasmDataBase()`).
  Function values are therefore stable constants `BASE + ordinal`; function
  code and its data need no per-process arena copy.
- `vendor/mir/mir-gen.cc`: bundles only `func_item->u.func->aiwn_aot`;
  JIT compiles during an AOT pass still emit and late-link standalone modules.
- `c/backend.c`: `CL_AotBundleBegin/Finish`, `CL_AotFuncAdd` (name → entry),
  `CL_AotSlot*` (named relocation slots recorded at finalize).  AOT MIR
  functions get a distinct linkage name (`aiwn$aot$<name>`) so a JIT import in
  the same MIR context can never bind to an AOT item.
- `Src/CMain.HC`: `CmpBuf` begins the bundle; `Cmp` emits `IET_WASM_BUNDLE`
  (payload: base, nfuncs, data length, module bytes) plus one `IET_WASM_FUNC`
  per named function.
- `Src/AIWNIOS_CodeGen.HC`: emits `IET_WASM_SYM` (absolute slot address, name)
  for every named relocation slot; no per-function module records.
- `c/loader.c`: instantiate the bundle (host grows table/memory first), then
  register functions (`IET_WASM_FUNC`) and slots (`IET_WASM_SYM`) by name with
  `HashAdd`/`HashFind`, then run `IET_MAIN` entries at `BASE+ordinal`.
  `aiwn_wasm_map_*` is gone.

### Build-time correctness fixes found on the way

The running compiler shares `CHashFun.exe_addr`, `fun_ptr` and MIR items with
the AOT compile.  AOT images are not callable during the build, so:

- `exe_addr` is left untouched for AOT function bodies and set to
  `&UndefinedExtern` for unheadered AOT functions (was `aotc->rip`).
- AOT MIR items are named `aiwn$aot$...` (JIT imports must not resolve to them).
- `Src/KTask.HC` never executes the value returned by an AOT `LexStmt2Bin`
  (it is a bundle index, not code).
- JIT compiles that happen *inside* an AOT pass (initializers, `#exe`) are not
  bundled (`aiwn_aot` check) and never emit `BASE+ordinal` references.

### CRITICAL build-system gotcha (stale embedded sources)

`--embed-file Src@/Src`, `Doc`, `PersonalMenu.DD` and `--pre-js
wasm/runtime_glue.js` are read at **link** time.  CMake did not relink when
only `Src/*.HC` changed, so the browser silently ran stale embedded sources
(identical failures across "rebuilds").  `CMakeLists.txt` now adds those files
via `file(GLOB_RECURSE ... CONFIGURE_DEPENDS)` to the target's `LINK_DEPENDS`.
Use `wasm/build.sh`; confirm embedding with `grep -ac '<new text>' aiwnios.wasm`.

### Fail-fast harnesses

- `wasm/build.sh` — build + relink, prints sizes or the first error.
- `wasm/run_bootstrap.sh LOG PROFILE` — runs the `-b` page under Chrome's
  virtual-time budget with `timeout 120`, prints `wall_rc`, image size, the
  `Errs:` line and the first fatal.  Runs finish in tens of seconds.
- `wasm/verify_run.sh LOG` — compact `run.html` verdict.

Status at this point: the bundled bootstrap still dies during the AOT compile
with `RangeError: WebAssembly.Table.get(): invalid address 1048576` — an aux
module calls `env.__aiwn_ffi` with the bundle base as the callee.  Root-causing
in progress (ImportSymbolsToHolyC/ImportSymbolsCB is the prime suspect).

## RUN: allocator crash is a CTask ABI/layout mismatch (2026-12-03)

After the STK-wrapper FFI fix (`CALLOC cnt=3126 t=0`, `MALLOC cnt=3126
t=Fs->heap`), the first `IET_MAIN` still traps in `__AIWNIOS_MAlloc` at the
heap-signature load.  The RUN-only probe printed the offending call:

```
MALLOC cnt=32 t=0x1000009500 Fs=0xab90000 heap=0xab98100 pages=7022
```

`0x1000009500` = a valid heap-ish low half `0xab99500` with the high 32 bits
`1`.  That is a hybrid of adjacent fields, and it comes from the two CTask
layouts:

- HolyC `class CTask` (Src/KernelA.HH:3392): `CTask *addr; U32
  task_signature,win_inhibit; I64 wake_jiffy; U32 task_flags,display_flags;
  CHeapCtrl *code_heap,*data_heap;` -> `code_heap` at 32, `data_heap` at 40.
- C mirror `struct CTask` (c/aiwn_mem.h:8): `void *pad; int64_t
  task_signature; CQue *except; ...; char ctx[2048]; jmp_buf throw_pad;
  CHeapCtrl *heap,*code_heap;` -> `heap` at ~2304 (native) / 2288 (wasm),
  and **no `data_heap` field at all**.

Additionally `sizeof(jmp_buf)` is 184 under Emscripten but 200 natively, so the
C tail shifts by 16 bytes relative to any native assumption.

Consequences: the HolyC `MAlloc()` wrapper (`Fs->data_heap`, and
`task->data_heap`) reads whatever the C layout has at the HolyC offset, and C
`MAlloc()` uses its own `heap` slot — the two sides do not agree.  The
bootstrap survives because its calls take the C path; the image's HolyC code
takes the class path.

Fix direction: make the C `CTask` mirror use the **HolyC class offsets** for
the shared fields (`task_signature`, `hash_table`, `code_heap`, `data_heap`,
`except`, `catch_except`, ...), with fixed-size byte arrays for
`context_save_area`/`throw_pad` instead of the host `jmp_buf` (whose size is
ABI-dependent), and initialise `data_heap`/`code_heap` in C when a task/heap
is created.  Verify with the RUN probe that `MAlloc` receives exactly
`Fs->data_heap` or `Fs->heap`, then delete the probe.

## RUN blockers after the FFI ABI fix (2026-12-03, precise)

With the STK-wrapper FFI in place the image's first statements run with real
arguments (`CALLOC cnt=3126 t=0`; `MALLOC cnt=3126 t=Fs->heap`).  Two concrete
bugs remain, both visible in the probes:

1. **Image function-name table is empty.**  `CL_AotFuncAdd` is called for every
   AOT body (`AOTADD CirAt 100000`, `CirAddChunk 100001`, ...), but at image
   write time `CL_AotFuncCount()` returns 1 (`AOTFUNCS 01`), so the writer
   emits almost no `IET_WASM_FUNC` entries.  Without them the loader cannot
   register image functions by name (`wasm_export_add`), and image-to-image
   calls/function values that go through named slots cannot resolve.  Next:
   find what resets `aiwn_funcs_n` (only `CL_AotBundleBegin` resets it, and it
   is called once from `CmpBuf`) or why the count read is wrong; then verify
   the image contains one `IET_WASM_FUNC` per named body.
2. **CTask class vs C mirror layout.**  The first `MAlloc` from image code once
   received `t=0x1000001400` (low half a heap pointer, high half `1`) — an
   adjacent-field hybrid.  `c/aiwn_mem.h`'s `struct CTask` has a different
   layout from `Src/KernelA.HH`'s `class CTask` (class: `code_heap@32`,
   `data_heap@40`; C mirror: `heap` at ~2304 and no `data_heap`), and
   `sizeof(jmp_buf)` is 184 under Emscripten vs 200 native.  A first bridge
   publishes `code_heap`/`data_heap` at the class offsets and allocates the
   boot task large enough (16 KiB), but the hybrid still appears, so more
   shared fields (or the `Fs` value itself) need the class offsets.

Both are load-time ABI issues, not backend codegen issues.  The allocator and
FFI themselves are now sound.

### Update: image is structurally correct; stale task pointer remains

Corrected image parse (payload follows the name):
`bundle base=1048576 n=5843 datalen=406912 modlen=14810415`, and **1600
`IET_WASM_FUNC` entries** (CirAt@0x100000, CirAddChunk@0x100001, ...).  The
earlier "base 268435456 / 0 functions" was a parser bug (it read the bundle
payload before the name).  The writer now uses `CL_AotBundleBase()` so the
image base and the module's element offset cannot drift.

The remaining RUN failure is a stale task pointer reaching `MAlloc`:
`MALLOC cnt=32 t=0x1000001400` (low half a heap, high half `1`).  The image was
compiled in a different process whose task objects lived above 4 GiB; image
globals such as `adam_task`/`sys_focus_task` (defined in Src/KGlbls.HC and set
by `Src/FULL_PACKAGE.HC:169 adam_task=aiwnios_boot_task;`) carry that build-time
value until the corresponding initializer runs.  A loader attempt to set them
by name before the first `IET_MAIN` found no hash entry yet.  Next: either
record each image global's storage address (e.g. an `IET_WASM_GLOBAL` entry
emitted by the compiler) so the loader can write `Fs`, or ensure the
`adam_task=...` initializer is the first `IET_MAIN` executed.

### Slot zeroing did not clear it

Zeroing every registered slot at load (so an unresolved global starts at NULL)
did not change the failure: `MAlloc cnt=32 t=0x1000001400`.  So the hybrid is
not a reloc slot; it is a **build-process pointer baked into image data**
(a global/static written during the build, most likely a task pointer such as
`adam_task`, or a structure holding one).  Next: identify the symbol by
searching the image arena for the value and/or emit an `IET_WASM_GLOBAL(name,
storage)` entry per image global so the loader can rewrite task pointers to
`Fs` before the first `IET_MAIN`; alternatively scan serialized task pointers
and rebase/zero them at load.

### RUN progress: stale task pointer guarded

The image-baked task pointer `0x1000001400` (bits >= 32 set) came from image
globals/allocations reused from the build process.  Two guards now keep it from
trapping:

- HolyC `MAlloc`/`CAlloc` treat a task pointer with bits above 32 as NULL
  (wasm64 memory here is far below 4 GiB) — `AIWN bad heap ptr …` warning is
  bounded.
- `__AIWNIOS_MAlloc` does the same for a heap argument before dereferencing.

RUN now gets past `HashTableNew(0x1000, adam_task)` and traps later in bundle
function 3681 (0x408a9f) inside image code; the next step is to identify that
function from the image's `IET_WASM_FUNC` map and fix the access.  The root
source of the stale task pointer (most likely the load-time `adam_task`
initializer order) still needs a real fix rather than the guard.

### RUN reaches image initializers, then V8 OOM (2026-12-03)

Global-object exports are now registered from `IET_REL32_EXPORT` for entries
that are not already functions (stable image address `module_base + rip`), which
resolved `cmp`/`internal_types_table` and moved past the `CMiscInit` OOB.  With
the per-allocation probes removed, RUN now executes many `IET_MAIN`
initializers, but Chromium dies with:

```
V8 process OOM (StackMemory::StackSegment)
Scavenge ... 350.4 -> 324.7 MB ... allocation failure
```

i.e. either unbounded wasm stack growth (a frame not restored across a
suspension) or an initializer loop; the loader never reaches the
`AIWN shipped HCRT: base=… funcs=… main=…` summary.  Next: print progress every
N completed `IET_MAIN` (and the module index) to find the statement where it
stalls, and check the JSPI/setjmp epilogue restores `__stack_pointer`.

### RUN pipeline fixes and the current blocker (2026-12-03, later)

The remaining RUN failures were all in the host boundary, not in generated code:

1. **Image slots are data, not only pointers.** `IET_WASM_SYM` entries are
   emitted for every relocated data item.  String literals appear with their
   text as the slot name (`"1/1/1970"`), and globals appear under their own
   name.  `wasm_slot_register` used to clear every unresolvable slot, which
   zeroed the first 8 bytes of every string literal.  The loader now clears
   only anonymous slots and slots whose symbol resolves immediately; an
   unresolved *named* slot is left untouched and registered as an import so a
   later definition fills it.  This removed the `Str2Date("1/1/1970")`
   infinite recursion (empty string -> `Now()` -> `Unix2CDate()` ->
   `Str2Date("1/1/1970")`).

2. **The FFI import must not always suspend.** `WebAssembly.promising`
   always returns a promise, and handing one back to a `Suspending` import
   switches the whole wasm stack (one stack segment per call; millions during
   load -> `V8 process OOM (StackMemory::StackSegment::StackSegment)`).  The
   bundle now has a plain `__aiwn_ffi` for ordinary host calls, a
   `__aiwn_hang` diagnostics import, and a dedicated Suspending
   `__aiwn_yield(self,next)` for the task switch.  The JS side parks the
   stack directly for `__aiwn_yield`, so no JS adapter frame sits inside the
   suspended stack.

3. **Intra-image calls are wasm calls.**  A host-FFI call whose runtime callee
   is `>= CL_AotBundleBase()` is now a direct `call_indirect` with the
   uniform 16xi64 ABI; only C imports still take the JS adapter.  This both
   removes most JS round trips and keeps the call chain insertable for JSPI.
   An indirect callee equal to `AiwnWasmYieldWrapperIndex()` is routed to the
   Suspending yield import (`__aiwn_yield_index` global), since HolyC reaches
   it through an `extern` function pointer.

4. **`__AIWNIOS_MAlloc`/`MAlloc`** reject task/heap pointers with bits above
  32 (build-process values) and fall back to `Fs->heap`.

With these fixes RUN executes the AOT image and reaches the main loop; JSPI
suspension now works (a `Yield` parks and resumes without `SuspendError`).
The current blocker is `DocInit;` (main #4131, `idx=1053840`, the statement
thunk calling `DocInit`, ordinal 5263): its `while (cc->token==TK_IDENT)`
loop never terminates in AOT, while the same source completes under the JIT
bootstrap.  A temporary `AIWN_SKIP_MAIN`/hard-coded skip is being used to A/B
whether skipping that one statement lets the GUI come up; the real fix is the
AOT miscompile/misbehaviour in `DocInit`/`Lex`/`PrsDocFlags`.

A per-block probe (`__aiwn_hang(func, block)`, every 1M bundle label hits)
shows the loop is dominated by `HashFind`/`HashStr`/`HashMix` plus two
`DocInit` blocks, i.e. DocInit keeps lexing doc-command tokens.

### AOT relocation addends: the DocInit "infinite loop" root cause (2026-12-03)

`DocInit;` never returned in RUN because every AOT array-element initializer
thunk wrote to **offset 0** of its global: after 16 elements the array was
whatever the last element contained (usually 0), so `Lex`'s
`Bt(cc->char_bmp_alpha_numeric, ch)` was always false, identifiers lexed as
one character ("T"), and DocInit's `while (cc->token==TK_IDENT)` spun forever
calling `HashFind` on a garbage one-letter string.

Root cause chain:

- `PrsVarInit` (Src/PrsVar.HC) emits each AOT element as an `IC_ADDR_IMPORT`
  whose CCodeMisc carries the element byte offset in the HolyC-only tail
  field `->offset` (`cm->offset = dst - *_base`).
- `AiwnAddrImportFinish` turns that node into `HC_C_RELOC` (C `IC_RELOC`),
  keeping the misc.
- The C backend lowered `IC_RELOC` by loading the relocation slot **without
  the addend**.  Native applies it at the relocation site (IET_REL_* carries
  an offset word); the wasm slot path dropped it entirely.

Fix: `CL_RelocAddend()` (c/cl_bridge.c) reads the HolyC tail field -- **at
byte 156**, because HolyC packs class fields to their own size only, so the
tail I64s are 4-mod-8 aligned (live-verified: the element addends come out
0,4,8,...,60) -- and `c/backend.c` adds it to the loaded slot value in both
the AOT and the JIT-resolved `IC_RELOC` paths.

Verified: the bootstrap logs correct addends, `Errs:0 Warns:1696` stays green,
the runtime bitmaps now accumulate their elements properly, and **RUN gets
past DocInit** (zero HANG probes in DocInit; mains continue past #4000).

Next blocker (new): `LexDocRead -> FileRead -> Cd -> DirContextNew ->
VirtCd -> VirtFileFind -> SysUntry -> __AIWNIOS_Free` traps with
`RuntimeError: unreachable` (BadFree) after a `YIELD self==next` where the
task has **no recorded entry** (`entry=false`): `AiwnWasmMakeContext` keys
`aiwnTaskEntry` by `state - AIWN_WASM_TASK_CONTEXT_OFFSET` (280, c-side
guess); the image's CTask layout may put `context_save_area` elsewhere, so
real task switches cannot start their entries.  Check
`AIWN_WASM_TASK_CONTEXT_OFFSET` against the image's class CTask before
chasing the BadFree.

### RUN reaches the final startup statement; new lead: Fs / CTask ABI (2026-12-03)

After the addend fix, RUN executes **all 4214 listed mains plus main #4215**
(`ExePrint2("#include \"~:/Src/WallPaper.HC\";WallPaperInit;;")`, the
WallPaper compile): DocInit completes, the runtime bitmaps are populated,
`LexDocRead -> FileRead -> Cd -> DirContextNew -> VirtCd -> VirtFileFind`
runs -- and then traps with `BadFree` inside `SysUntry`:

```
BADFREE ptr=0xb714ae8 ... Fs=0xabb0f80
RuntimeError: unreachable  (AIWNIOS_throw <- __AIWNIOS_Free)
```

The decisive detail: at the trap **`Fs` is the C-side boot task**
(`Fs = calloc(1, 16384)` in c/main.c:1798, a *C* `struct CTask` whose layout
ends around 2.1 KB), while the freed pointer (0xb714ae8) is the *image's*
task + 0xa88.  Image code reading `Fs->last_except` at the HolyC CTask
offset on the C task reads unrelated memory, so `SysUntry` frees garbage.
The SetFs probe caps at 32 prints, so the switch back to the C task is not
visible in the log; the next session should chase who runs image code with
`Fs` pointing at the C task (prime suspect: a task entry started from JS
(`Module.aiwnStartTask` calls the entry without a SetFs), or the EH/longjmp
resume path restoring an old frame without restoring Fs).

Also verified this round:
- `AIWN_WASM_TASK_CONTEXT_OFFSET` is **280** (11 I64s in the derived-geometry
  block of class CTask).  With 272 the MakeContext keys came out as
  task+8; with 280 `aiwnTaskEntry` keys match the spawned tasks
  (`entry=true`, keys 0x22669060/0x2266a060).  The earlier "272" was my
  miscount.
- Two-pass LoadMainsWasm + addends + STK wrappers together let the load
  run to the very last statements.

Remaining after this: the Fs/CTask ABI question above, then GUI rendering,
Ed/zRun/Man acceptance, Uf integration, threads, instrumentation strip,
pull into ~/AIWN, and part 2.

### Fs probe clarified; the trap is an unbalanced SysUntry (2026-12-03, final)

The earlier "Fs = C task" reading was a red herring: `BADFREE` prints the
C-side allocator's `Fs` (`_Thread_local struct CTask *Fs`, never switched),
while the image reads `GetHolyFs()/ThreadFs` (SETFS logs show 32x
`SetFs(0xb714060)`, all image-task).  Decoding the freed pointer:

- freed ptr `0xb714ae8` == image task `0xb714060` + **2696 (0xa88)**, the
  offset of `next_except` in class CTask (context_save_area at 280, so
  stk@2688, next_except@2696, last_except@2704).
- `Fs->last_except` holding `&Fs->next_except` is the **empty-queue
  sentinel**: `SysUntry` ran with an empty exception queue and freed the
  queue head.

So the real bug class is **unbalanced SysTry/SysUntry across a HolyC
`throw`**: `PrsTryBlk` (Src/PrsStmt.HC:986) emits `AIWNIOS_SetJmp(SysTry())`
/ body / `lb_untry: SysUntry()` / `lb_catch: EndCatch()` -- there is **no
SysUntry on the catch path**.  When a `throw` inside a try body is caught by
an outer handler, the inner SysTry record is never popped; every later
SysUntry pops one record too few, and once the leaked records shift the
queue empty, an Untry frees the sentinel and `__AIWNIOS_Free` throws
BadFree.  The WallPaper compile (`main #4215`, `ExePrint2`) is the first
place that throws during a nested try (a missing file), which is why the
load dies exactly there.

Next experiment to confirm: hook SysTry/SysUntry call counts (a bounded
counter in Src/KExcept.HC, or count `throw`s during main #4215), then give
the catch path its `SysUntry` (match stock TempleOS's PrsTryBlk shape, where
`catch` runs with the record popped) and re-run.  Then the GUI tail
statements (`WinMax`, `ExePrint2(WallPaper)`, `ACInit`, `OnceExe`,
`CoreAPSethTask`) should complete and `LoadMainsWasm` can reach its
"shipped HCRT" summary.

### XLOG trace: the BadFree is a try block spanning a task switch (2026-12-03)

Bounded SysTry/SysUntry/throw counters (XLOG 2/1/3 via a temporary
`AiwnWasmLog` C import) show the crash sequence exactly:

```
MAIN n=4214 idx=1054416
XLOG 2 0                      <- SysTry (record pushed on task X)
YIELD self=0x22669060 ...      <- task switch (spawned task yields to itself)
YIELD self=0xb714060 ...       <- back to the boot task
XLOG 1 0                      <- SysUntry ... on task Y's queue
BADFREE ptr=0xb714ae8          <- (== &Fs->next_except of the image task)
XLOG 3 'BadFree'              <- the C allocator's throw, then panic
RuntimeError: unreachable
```

The SysTry/SysUntry **counts** balance, but the record was pushed on one
task's exception queue and popped from another's: a `try` block in the
WallPaper compile spans a JSPI task switch, and after the switch the
untry runs with `Fs` pointing at a task whose queue is empty, so
`SysUntry` frees the queue sentinel and the C allocator throws BadFree.

This is the JSPI-scheduler-vs-EH interaction (the exnref/AIWNIOS_setjmp
design point): a task parked mid-`try` must, on resume, continue its own
try/untry pair on its own queue.  The next step is in the resume path:
when `aiwnWake` resolves a parked stack, the resumed frame must find
`Fs` == the resumed task (my `AiwnWasmSetFsTask` fix does set it, but the
trace shows the untry still ran on the other task), so the resume is
entering the wrong frame / wrong pc -- inspect how the AOT wrapper's
resume state and the JSPI suspension interact when the parked point is
inside a try block (the `__aiwn_yield` return path vs the EH setjmp
re-entry), and consider parking the EH state in the task context so a
mid-try resume restores both Fs and the correct continuation.

### XLOG+Fs trace: the boot task runs an Untry with no matching Try (2026-12-03, final)

Extending XLOG with `GetHolyFs()` nailed the owner of every event.  Per-task
depth accounting over the whole stream:

```
40 UNTRY Fs=0xb714060   depth boot -> 0     (balanced)
41 TRY   Fs=0x2266a060   depth B    -> 1    (spawned task B, mid-try, then yields)
42 UNTRY Fs=0xb714060   depth boot -> -1    <-- BOOT TASK UNTRY WITH NO TRY
   BADFREE ptr=0xb714ae8 (the &Fs->next_except sentinel)
43 THROW  Fs=0xb714060   (the C allocator's BadFree throw; queue empty -> panic)
```

So spawned tasks now run with the CORRECT Fs (the `AiwnWasmSetFsTask` fix
works; B pushes on B's queue), and the crash is specifically: **the boot
task's execution reached a `SysUntry` without executing its block's
`SysTry`** -- a control-flow entry at the untry, i.e. a wrong-pc resume of
the boot task's frame after the JSPI task switches.

Prime suspect: the AOT wrapper reads its per-frame state pointer from the
**module-global mutable `__aiwn_resume_state`** (import index 2;
`w_emit_func` prologue: `local24 = global.get 2`), which is shared by every
task stack in the bundle instance.  Any throw/longjmp sets it; the next
EH-resumed frame on ANY stack consumes it.  Fix direction: make the resume
state per-task -- the C `AIWNIOS_SetJmp/LongJmp` pair already stores state
in the task's context (state_for_task/Fs); the wrapper should take its
state pointer from the task context instead of the module global, so one
task's throw can never re-enter another task's frame (and never skip a
SysTry).

### Resume-pc moved into the exception payload; VFF probe confirms frame re-entry (2026-12-03)

- `MIR_AIWN_LONGJMP` now throws `(cookie, resume_pc)` -- the pc travels
  WITH the exception instead of the shared scratch slot 40 (one slot for
  every JSPI task stack).  The catch handler reads `eh_code_local`.
  Bootstrap stays green (`Errs:0 Warns:1696`); the crash persisted, so
  scratch[40] was not the trigger -- the change stays as correctness
  hygiene.

- A `XLOG 5` probe at `VirtFileFind`'s entry (Src/FileSysVirt.HC) proves
  the wrong-pc resume at source level (run-vf.log, last events):

```
51 UNTRY Fs=0xb714060   boot depth -> 0   (a VirtFileFind try/untry finished)
52 VFF   Fs=0x2266a060  task B enters VirtFileFind
53 TRY   Fs=0x2266a060  B's try (B parks mid-try)
54 UNTRY Fs=0xb714060   boot depth -> -1  <-- NO VFF entry, NO TRY in between
55 THROW Fs=0xb714060   (the C BadFree)
```

  The boot task executes `SysUntry` with **no function entry and no
  SysTry** since its own last untry: its wasm stack resumed at the untry
  state directly -- the JSPI resume of a stack parked inside a function
  wrapped in `try_table catch_ref` (every generated function is) lands in
  the EH re-entry path, not at the `__aiwn_yield` suspension point.  Next
  experiment: log `__aiwn_yield` entry/exit pairs (a "YIN/YOUT" counter at
  AiwnWasmYield with the resumed pc from scratch if available), and check
  V8's requirement that a suspending call not cross a `try_table` -- the
  likely fix is to move the yield/park import call OUT of the try_table
  region (e.g. call the parking import through a small non-wrapped helper
  function, or park from C so the generated body has no suspending call
  inside try_table).

### ROOT CAUSE: one shared __stack_pointer across all JSPI task stacks (2026-12-03)

Three native-equivalent Fs fixes (wake-does-not-set-Fs, resume re-asserts Fs
in TaskContextRestore, LONGJMP pc in the payload) did not stop the trap --
because the corruption is in frame *storage*, not identity:

- Every generated function's prologue/`MIR_ALLOCA` allocates its frame
  scratch (and every `try` pad, `except_pad` copy, etc.) from
  `global 1` -- Emscripten's mutable `__stack_pointer`, imported by the
  bundle from the main module.  That is ONE mutable global shared by every
  WebAssembly stack in the process (bundle instance + all JSPI task
  stacks + the main stack).
- Two tasks alive at once (boot task mid-`main #4215`, spawned task B mid
  try) therefore allocate overlapping frame storage from the same pointer.
  `MIR_AIWN_SETJMP` stamps its pad with the pad's own address; when task B
  longjmps, the cookie (B's pad address) matches the *boot task's*
  `setjmp_resume_local` because the boot frame's pad was allocated at the
  same shared-pointer address.  The boot frame's `try_table` handler claims
  B's exception and re-enters at B's pc -- the untry-without-entry the VFF
  probe caught (events 51->54 / 4195->4200 in the logs).
- Every symptom is this one defect: wrong-pc re-entry across tasks,
  SysTry/SysUntry queue imbalance, BadFree of the queue sentinel.

Fix (next): stop allocating generated-frame scratch from the shared
`__stack_pointer`.  The AOT wrapper already has a per-task context
(state_for_task); give each task its own bump pointer (e.g. store the task's
frame top in the task context, as `w_save_state`'s WASM_STATE_FRAME_TOP
already models) and make `w_set_alloc_top`/`MIR_ALLOCA`/the prologue use the
per-task top instead of `global 1`.  Prologue bootstrap: keep the global
only for the very first entry before a task context exists.

### Per-task frame cells landed; EH re-entry ruled out by probe (2026-12-03)

- Bundle generated functions now allocate frame scratch from a **per-task
  frame-top cell** (`AiwnWasmFrameCell`, the last qword of the task's
  context area, disjoint 1 MiB regions per task) instead of the shared
  Emscripten `__stack_pointer` (aux/JIT modules keep the old path).
  Bootstrap green (`Errs:0 Warns:1696`); the trap persisted, so pad
  collisions were not the trigger either -- the change stays as hardening
  (the shared-pointer overlap was real).

- Decisive negative evidence: an `__aiwn_hang(6, pc)` probe in the
  `$reenter` EH handler shows **zero EH claims in the entire RUN** -- the
  wrong-pc untry is NOT a wasm-EH re-entry.  Combined with the full-stream
  per-task accounting, the end state is: task B **leaks one SysTry**
  (event 53's try, never untried) and the boot task shows **one extra
  SysUntry** -- i.e. exactly one untry executed under the wrong task
  identity, popping the other task's queue.

- Note: `KW_RETURN` inside a try emits `try_cnt` SysUntry calls
  (Src/PrsStmt.HC:1247-1276) -- a return-from-try pops its own records;
  combined with a task switch inside the try, the pop runs with whatever
  Fs is current at that moment.  Next probe: log the queue state at every
  SysTry/SysUntry (queue-empty flag) by computing
  `Fs->last_except==&Fs->next_except` into a LOCAL first (passing the
  comparison directly as a call argument is an AOT compile error --
  separate bug), plus log `try_cnt`-returns vs entries; that will catch
  the identity-swapped pop red-handed.

### Sentinel pop caught red-handed (2026-12-03)

SysUntry now logs the queue tail pointer it is about to pop, and SysTry
tags pushes (XLOG via AiwnWasmLog, with Fs in the line).  The RUN tail:

```
49 TRY   Fs=boot   (VFF's own try; nested inside DirContextNew's 47)
50 UNTRY Fs=boot tail=0x226afee0  (real record)
51 UNTRY Fs=boot tail=0x226aaee0  (real record; outer try)
52 VFF   Fs=B       (task B enters VirtFileFind)
53 TRY   Fs=B       (B mid-try, parks)
54 UNTRY Fs=BOOT tail=0xb714ae8   <-- == boot's EMPTY-QUEUE SENTINEL
                                        (0xb714060 + 2696)
55 THROW Fs=boot ch='BadFree'
```

Event 54 is the smoking gun: a SysUntry executed with Fs = the BOOT task
while the boot queue was EMPTY (its records 47/49 were already popped at
50/51), popping `&Fs->next_except` (the sentinel) while task B's pushed
record (event 53) is still on B's queue.  The wasm-EH `$reenter` probe
never fired, so this is NOT an EH re-entry: a normal dispatch reached an
extra SysUntry call -- either an inline KW_RETURN-from-try pop
(PrsStmt.HC:1236, pops `try_cnt` records) whose try_cnt was too high, or
a block-exit untry reached after the same try had already popped via a
return.  Native tolerates neither, so the emission order/count differs
somewhere in the AOT state machine.  Next discriminator: tag the inline
return-pops (emit a marker call before the KW_RETURN untry loop, or give
SysUntry a caller check) to see whether 54 is a return-pop; the fix then
is either try_cnt scoping or the return/untry state ordering.

### Return-pops ruled out; the SetFs pair trace (2026-12-03, latest)

The KW_RETURN inline pops are now tagged at emission (PrsStmt.HC:1247-1258,
IC_ADDR_IMPORT + IC_IMM_I64 try_cnt + IC_CALL_INDIRECT arity 3 -- note
IC_IMM_I64, not IC_I64: the wrong opcode made the bootstrap die in
PrsExpression).  **Zero return-pops fired in the whole RUN** -- every
extra untry is a block-exit pop, not a return pop.

With the SetFs probe cap raised, the crash tail shows park/resume pairs
(each `AiwnWasmYield` parks with SetHolyFs(next) and the resumed
TaskContextRestore does SetFs(self) -- so pairs of identical SETFS lines
are normal):

```
SETFS A, SETFS A           (A park+resume)
SETFS B, SETFS B           (B park+resume)
XLOG 5 Fs=B / XLOG 2 Fs=B  (B's own VFF + try, correct identity)
SETFS A, SETFS A           (A park+resume)
SETFS boot, SETFS boot     (boot park+resume)
XLOG 1 Fs=boot tail=0xb714ae8   <-- block-exit untry, boot queue EMPTY
```

So identities are correct at every switch; nevertheless the boot's
continuation reaches a block-exit SysUntry with no pending record.  The
boot's file chain had already untried everything (depth 0), so this is a
state-machine re-entry into the untry state of an activation whose try
states ran in an earlier dispatch pass -- and the only remaining
mechanism (EH $reenter: disproven, zero hits; return-pops: disproven,
zero tags) is the **MIR_AIWN_YIELD magic-resume**: w_save_state stores
pc=k+1 in the task context, the function RETURNS the yield magic, and the
C caller (FFI_CALL_TOS_0_FEW_INSTS / EMInputLoopRun) re-invokes later,
resuming at the saved pc.  If a resume lands past the untry (or the saved
pc is stale after the record was popped), the untry re-executes.
Next: log MIR_AIWN_YIELD saves/resumes (func, saved pc) and audit the
re-invocation path in AiwnWasmCall/FFI_CALL_TOS_* for stale state.

### The missing outer-try push; Caller(1)=0 (2026-12-03, latest)

Two probe results:

1. `Caller(1)` inside the bundle returns **0** (the wasm Caller machinery
   does not track bundle frames) -- the caller-identification probe is a
   dead end; remove it later with the rest of the instrumentation.

2. The repeating file-chain pattern makes the real anomaly visible.
   Iterations 1-2 of the boot's chain (two `Cd`s) each log
   `outer TRY, VFF entry, inner TRY, inner UNTRY, outer UNTRY` (events
   42-46 and 47-51, all boot, balanced).  The third iteration logs
   `VFF entry (Fs=B), inner TRY (Fs=B)` -- **with NO outer TRY on any
   queue** -- and then the inner `UNTRY` runs with Fs=BOOT and pops the
   boot sentinel.  So whichever stack ran iteration 3, it entered the
   outer try BODY without executing the outer try-ENTRY states
   (SysTry/SetJmp), then fell out through the untry.

   Starting a dispatch mid-body -- past the try-entry states but at/before
   the block-exit untry -- is exactly what the **MIR_AIWN_YIELD
   magic-resume** does: `w_save_state` stores pc=k+1 in the task context,
   the function RETURNS the yield magic, and the C caller re-invokes it
   later, resuming at the saved pc.  A resume whose saved pc is past the
   try-entry (or a saved pc recorded by a DIFFERENT frame of the same
   task -- the task context is shared per task!) reproduces every
   observation: the body runs, the untry pops without a push, and the
   identity is whoever re-invoked.

Next: instrument `MIR_AIWN_YIELD` saves (function, saved pc) and the C
re-invocation sites (`FFI_CALL_TOS_0_FEW_INSTS` in c/wasm_state.c /
EMInputLoopRun), and check whether the shared-per-task state area lets
one frame resume another frame's saved pc -- the fix is to key the saved
state by frame (or re-run the try-entry on resume).

### MIR_AIWN_YIELD attribution retracted; B's continuation vanishes mid-try (2026-12-03, latest)

Correction to the previous entry: `c/backend.c` never emits
`MIR_AIWN_YIELD` (only SETJMP/LONGJMP/CONTEXT_SET_RIP at backend.c:3553-
3565) -- the "magic-resume" path is dead code in RUN; that attribution
was wrong.

New park/resume tags (XLOG 7 = TaskContextRestore park site with the
task arg, XLOG 8 pair = resume before/after the SetFs re-assert; note
HolyC postfix casts -- `(I64)task` is a parse error) show the re-assert
working at every resume.  The crash tail, fully tagged:

```
XLOG 5 Fs=B / XLOG 2 Fs=B        (B's stack: VFF entry + try, correct)
XLOG 7 A / XLOG 8 A x2           (A parks, A resumes)
XLOG 7 boot / XLOG 8 boot x2     (boot parks, boot resumes)
XLOG 1 Fs=boot                   (boot's continuation untries -> sentinel -> BADFREE)
```

**B's continuation vanishes between its TRY and its untry**: after
pushing its try record, B's stack never logs a park (no XLOG 7 Fs=B)
and never logs its untry -- it simply disappears from the event stream
while A and the boot park/resume, and the boot's resumed continuation
then executes the extra untry.  A JSPI stack that neither parks nor
completes is a lost continuation at a suspension boundary -- the prime
suspect is the JS wake bookkeeping (`aiwnWake`/`aiwnStartTask`/
`aiwnParked`) dropping or double-resolving B's parked promise, so B's
stack is never resumed while its caller frame's state stays live.
Next: log every JS park/wake pair (task key, parked-map size, resolver
identity) and the wake source at the crash; the fix is in the JS glue's
park/wake bookkeeping (a lost or mis-keyed wake), not in the emitter.

### JS park/wake bookkeeping CLEARED; B suspends at an unlogged boundary (2026-12-03, latest)

Full JS-side park/wake logging (PARK me/nx/parked-size at every
`__aiwn_yield`, WAKE key/found/parked/started at every `aiwnWake`) shows:

- **Every wake finds its resolver** (found=true, parked size consistent)
  -- no dropped or mis-keyed wake ever occurs.  The JS-glue bookkeeping
  suspect is CLEARED.
- The decisive interleaving: `PARK B / WAKE B` then B's continuation
  runs `XLOG 5 (VFF entry) / XLOG 2 (TRY)` -- and then **A's park
  logs** (A's stack running/suspending) **without any PARK for B in
  between**, and B's untry never logs.  B's continuation therefore
  suspends at a boundary that is NOT the `__aiwn_yield` import and does
  not log a park -- and the boot's later resumed continuation executes
  the extra untry.

Next probe: the aux-module (JIT) C-import path is the remaining
candidate for an unlogged suspension boundary in B's chain (aux modules
import `__aiwn_ffi` as `WebAssembly.Suspending(aiwnFfiCall)`; a promise
returned from the typed path suspends the caller).  Log the FFI callee
index for every call while Fs==B (bounded) to find the exact boundary,
or give the aux path the same park-tag discipline.

### B suspends at a promise-returning typed import (2026-12-03, final)

The uncapped SUSPPATH logging exposed the mechanism class (the flood
itself is pre-existing behavior -- the old THENABLE probes were capped at
8 and hid it): the typed FFI path regularly returns promises (bootstrap
flood: callees 100, 103, 6466 -- emscripten async imports and
late-linked functions).  Through a `WebAssembly.Suspending` import such
a return SUSPENDS the calling stack silently -- no PARK entry, invisible
to the scheduler.

The fully-tagged RUN tail:

```
XLOG 7 Fs=B / PARK B / WAKE B / XLOG 8 B x2   (B parks, resumes, correct)
XLOG 5 Fs=B / XLOG 2 Fs=B                     (B: VFF entry + TRY)
PARK me=A / PARK me=boot                       (B suspended silently in
                                               between -- no B park!)
XLOG 1 Fs=boot                                 (boot's continuation untries
                                                -> sentinel -> BADFREE)
```

B's VFF try body calls a promise-returning import through a Suspending
boundary: the stack suspends with no aiwnParked entry, so the scheduler
can never wake it -- **B is lost forever, mid-try**, exactly as
observed.  The fix: audit which import in that body returns a promise
(candidates: EM_ASYNC_JS functions reached through the typed FFI path),
and either await it through the park discipline or make the typed path
never hand a raw promise to a Suspending import (resolve it first, or
route the callee through the plain non-suspending import).

### Typed-promise theory disproven too (2026-12-03)

Bounded callee logging of BOTH typed-path promise returns (THEN1/THEN2,
cap 400) shows **zero events during RUN** -- no typed import ever returns
a promise in RUN mode, so the "silent suspension at a promise-returning
typed import" attribution is disproven as well.  (The bootstrap flood
from the previous entry is bootstrap-only: aux modules' Suspending
`__aiwn_ffi` plus emscripten async imports; RUN never hits it.)

The raw tail between B's TRY and the crash is now airtight:

```
XLOG 2 Fs=B          (B's TRY)
XLOG 7 A / PARK A / WAKE A / XLOG 8 A x2     (A parks/resumes)
XLOG 7 boot / PARK boot / WAKE boot / XLOG 8 boot x2
XLOG 1 Fs=boot        (untry -> sentinel -> BADFREE)
```

No THEN1/THEN2, no B park, no return-pop tag, no EH claim, no unhandled
rejection ("task stack failed" never logs).  The event loop turned
between B's TRY and A's park without any logged suspension boundary --
so B's continuation either returned silently (but every return-from-try
is tagged and zero fired) or is stuck INSIDE a C call that never
returns.  The remaining candidate: a C import called from B's VFF try
body that blocks forever (the classic non-suspending-import + await
deadlock: C code reaching an EM_ASYNC_JS await through the bundle's
plain `__aiwn_ffi`).  Audit the C functions reachable from
VirtFileFind's try body (`DrvChk`, `VFsSetDrv`, `VFsSetPwd`,
`VFsExists` chain) for anything that can reach
`AiwnWasmParkAndWake`/`AiwnWasmLinkBundleJs`/`emscripten_sleep`-class
awaits, and make the bundle's `__aiwn_ffi` route those callees through
the dedicated suspending path (or make them non-awaiting in RUN).

### Aux per-task frames attempted and reverted (2026-12-03, latest)

The remaining candidate for the lost continuation was that RUN-mode JIT
(aux) modules still allocate frames from the shared Emscripten
`__stack_pointer` while other tasks' frames are live (the pad-collision
class the bundle fix addressed).  Extending `per_task_frames` to aux was
implemented (type 6 `()->i64`, `__aiwn_frame_cell` import at index 2,
import count 9->10, JS lateLink env entry) but the bootstrap then died:

1. first an invalid-module (the `$reenter` EH-claim probe called import
   index 1, which is `__aiwn_ffi_suspend` (18-arg) in aux, not
   `__aiwn_hang` -- the probe was bundle-hardcoded; the probe is now
   REMOVED outright, it being disproven instrumentation);
2. then `RuntimeError: memory access out of bounds` in the first aux
   module during `FULL_PACKAGE.HC ln=12` -- the cell path needs auditing
   for the aux prologue before it can be enabled.

`AiwnWasmFrameCell` was meanwhile hardened: the per-task 1 MiB frame
arena is now allocated from the AIWNIOS heap (a raw address above the
heap faulted during the bootstrap, whose linear memory is smaller).

Current state: **bundle functions use per-task frame cells; aux modules
keep the shared `__stack_pointer`** (documented residual risk for RUN-mode
JIT frames -- the next session should audit the aux prologue OOB and
re-enable aux per-task frames, which is the standing best candidate for
the lost-continuation crash).

### Bundle-body regression found and fixed; state restored (2026-12-03)

A partial earlier edit had silently deleted `w_emit_func (&w)` from
`MIR_wasm_bundle_gen`: every bundle body was recorded as 0 bytes
(the module was 426KB with 5843 empty bodies, `WebAssembly.instantiate`
failing with "reached end while decoding local decls").  The bootstrap
cannot catch this (it never instantiates the bundle), so it surfaced
only at RUN.  Restored -- the bundle is again 16.9MB and validates
clean, bootstrap green (`Errs:0 Warns:1696`), and RUN is back to the
known state: mains 1-4215, the extra block-exit SysUntry popping the
boot sentinel (BADFREE) during main #4215.

Lesson recorded: never trust a multi-assert python edit that failed
partway; verify the emitted module validates after any emitter change
(the harness should validate the bundle at bootstrap time -- noted as a
to-do so a broken bundle can never pass a green bootstrap again).

### GUI renders! Root causes fixed (2026-12-03)

Two independent bugs blocked RUN; both are now fixed and verified with a
rebuilt image (bootstrap `Errs:0 Warns:1696`, RUN window screenshot 47 KB
showing the TempleOS window with its blue title bar and green border):

1. **Lost continuation / BADFREE at main #4215.**  `Yield()` did
   `SetFs(next)` *before* `TaskContextRestore`.  The JSPI park therefore
   registered the suspended stack under the NEXT task's key and immediately
   woke that same key: the yielding stack's continuation (including a try
   block's `SysUntry`) became unreachable.  On WASM the pre-switch `SetFs`
   is now skipped; the resumed stack re-asserts `Fs(self)` inside
   `TaskContextRestore`.  VFF step tags 10-15 were decisive: boot task showed
   `XLOG 15 → XLOG 1` (untry), task B showed `XLOG 15 → nothing`.
2. **Task entry start.**  `aiwnStartTask` called the bundle entry (uniform
   16xi64 ABI) with a single `0n` argument; V8 throws "Cannot convert
   undefined to a BigInt" for omitted i64 args.  It now passes all 16 slots.
3. **Nested JSPI suspension.**  A bundle FFI call reaches C, which calls back
   into bundle code, which either Yields or enters Emscripten's async SDL
   canvas update.  A plain `__aiwn_ffi` import leaves a JS frame in the
   chain, so V8 throws `SuspendError: trying to suspend JS frames`.  The
   bundle's `__aiwn_ffi` is now a `WebAssembly.Suspending` import whose JS
   adapter returns a promising wrapper's promise; all bundle FFI hops can
   suspend, and the GUI renders.  The aux module path is unchanged.

Remaining: performance (all bundle FFI hops now allocate a JSPI stack; the
4216 mains take ~14 s and the GUI loop runs ~43 Hz).  The temporary XLOG /
MALLOC / HANG instrumentation still needs to be stripped, and the acceptance
checks (spinning sprites, zRun, Uf) still need to be run.

### exnref / tail-call Yield conversion (2026-12-03, in progress)

Chrome trace `/tmp/Trace-20261203T205922.json.gz` showed 114 `RunMicrotasks`
totaling 9.7 s (mean 85 ms) — JSPI promise/microtask resumption is the
performance bottleneck, not the generated wasm.  To remove JS from every task
switch:

- `MIR_AIWN_YIELD` (emitted by `c/backend.c` for `AiwnWasmYield` in AOT only)
  now saves pc/all locals into the current task's WasmState, calls the
  wasm-imported `AiwnWasmTaskSwitch`, writes the returned next-state pointer
  into the bundle's `__aiwn_resume_state` global with `global.set`, then
  **`return_call_indirect`s** the next task's saved function index.  Constant
  wasm stack, no promise, no microtask, no exnref round trip.
- `w_state_store_func` now stores `w->self_index` (base+ordinal) for bundle
  functions instead of the shared base global — otherwise resumed tasks
  jumped to function 0.
- Aux/JIT modules keep their private resume global and legacy return-magic
  yield; the new lowering is gated on `b.is_aot` (bootstrap compiles
  `Yield()` into aux modules too, and the MIR opcode broke them).
- The resume global is created at bundle instantiation and published with
  the boot task's state pointer right after `WebAssembly.instantiate` (one
  JS write at startup, never per switch).

Verified so far: bootstrap `Errs:0 Warns:1696`, bundle validates.  GUI has not
yet returned after the conversion — debugging in progress.

### EH/tail-call Yield attempt — deferred (2026-12-03)

A pure-wasm `MIR_AIWN_YIELD` (save pc/locals, wasm-imported task switch,
`global.set` resume pointer, `return_call_indirect`) was implemented and is
still in the emitter, but AOT lowering of `AiwnWasmYield` was reverted: the
first switch targeted a state armed only by `MIR_AIWN_SETJMP` (cookie, func=0),
and native longjmp semantics do not provide a function index for the tail
call.  JSPI task switching is restored as the working baseline; exnref EH
still implements SetJmp/LongJmp/throw.  GUI renders again with the
native-emitted image.  Revisit with a dedicated continuation layout that
keeps task-switch state separate from exception setjmp pads.

### Think-only scheduling analysis (2026-12-04) — root cause of EH faults

An agent with no access to this tree was given only the native setjmp/longjmp model and the shipped WASM feature list. Its conclusion: pure exnref re-dispatch is structurally insufficient unless **all** task state is reified into data before the throw — wasm EH unwind destroys wasm locals and the operand stack, and `throw_ref` does not resume at the original catch site. Our failure signature (wrong pointers, faults in varying functions, intermittent table-index OOB) matches partial reification: `w_save_cont()` only stores `w->vars` entries with `assigned` set, so argument slots, temps and scratch locals are garbage after re-entry.

Highest-confidence, fastest portable design: **data-reified continuation records in aligned linear memory + `return_call_indirect` dispatcher** — High confidence, ~1–3× native, faster than JSPI, Chrome+Firefox, and supports debugger IP rewriting by editing a saved PC. Invariant to enforce in the emitter: no wasm local holds task state across a yield.

### WASM threads + shared-memory IRQ clock (2026-12-04)

Replaced the earlier per-read JS clock (and the short-lived `volatile`
shared-word experiment) with the real thing:

- `CMakeLists.txt`: `-sUSE_PTHREADS=1 -sPTHREAD_POOL_SIZE=2 -sSHARED_MEMORY=1`,
  plus `-matomics -mbulk-memory -pthread` so every object can link into a
  shared-memory module.
- A dedicated detached pthread (`c/main.c:aiwn_clock_thread`) samples
  `CLOCK_REALTIME` and publishes elapsed microseconds into a global
  `_Atomic int64_t aiwn_wasm_clock_us` in shared memory. `__GetTicksHP()`
  reads it with `memory_order_relaxed` — a plain wasm `i64.atomic.load` on
  the hot path, no JS crossing. Only the worker pays for the JS clock import,
  off the main thread's wasm stack.
- The AOT bundle and every aux/JIT module now import `env.memory` as shared
  with an 8 GiB maximum (`MIR_WASM_EMIT_SHARED_MEMORY`, max 131072 pages),
  matching the host module. Without this the browser rejected the bundle with
  `LinkError: mismatch in shared state of memory`.
- Custom `Module.instantiateWasm` now passes the compiled `WebAssembly.Module`
  to Emscripten's callback: workers instantiate synchronously from it and it
  is posted with `CMD_LOAD`. Dropping it caused
  `WebAssembly.Instance(): Argument 0 must be a WebAssembly.Module`.
- Workers are detected by `WorkerGlobalScope`, not Emscripten's `em-pthread`
  sentinel. The UI thread names itself `aiwn-main` and the clock worker
  `aiwn-clock` via `EM_ASM`; `Module.aiwnThreadName()` exposes it.
- `mp_cnt()` remains 1 for now: HolyC cores still run on the main JSPI task;
  `SpawnCore()` has not yet been migrated to pthreads.

Verified: bootstrap `Errs:0 Warns:1696`; `wasm-validate --enable-all` clean on
the extracted bundle; GUI renders with no pthread/LinkError/RuntimeError;
`__GetTicksHP()` advanced `2948999 -> 3149999` across a 200 ms HolyC spin, and
a single read showed `TICKVAL=2957999` rather than a stuck zero.

### GUI follow-up (2026-12-04, late)

- `MinI64/MaxI64` are now `_intern IC_*` intrinsics under `TARGET_WASM`
  (`Src/KernelA.HH`), with the plain `extern` declarations guarded by
  `#ifndef TARGET_WASM`.  Boot is back to `Errs:0 Warns:1696`; the bundle
  validates with `wasm-validate --enable-all`; the GUI renders full DolDoc
  text (`win-verify.png`), and `Ed("PersonalMenu.DD");` renders the complete
  menu with sprites (`win-pmenu.png`).
- `Community/` and `Demo/` are now embedded in the Emscripten filesystem
  (`CMakeLists.txt`), so `#include "Community/blazeitfgt/zRun.HC";` resolves
  instead of reporting `File not found`.  The source then fails to compile in
  the runtime JIT with `Missing header for Print() and PutChars()`, the same
  error seen when clicking a `Dir;` entry.
- Diagnosis of that remaining error: `&Print;` resolves in RUN mode to
  `0x1001DC` (= bundle base `0x100000` + ordinal 476), so the image symbol is
  valid.  `PrsPutStr()` cannot find `Print`/`PutChars` in the nested JIT
  compile context's hash chain.  Tried without success: widening the lookup
  mask to `HTT_FUN|HTT_EXPORT_SYS_SYM` and `-1`; promoting exported symbols to
  function symbols in `PrsPutStr`; re-running `ImportSymbolsToHolyC` from C
  and from HolyC; replacing the injected `"%s",ptr;Free(ptr);` statement with
  an explicit call.  A loader-side hook at the end of pass 0 called the
  callback but broke GUI initialization, so it was reverted.  This needs a
  deeper look at how nested JIT compile contexts chain their symbol tables.
- `CallerRep;` currently prints nothing (`ans=0`), so the debugger call-stack
  feature is still unimplemented.

## Prof()/ProfRep() via the Chromium JS Self-Profiling API (2026-12-04)

Native `Prof()`/`ProfRep()` sample RIP from the jiffy timer interrupt.  WASM
has no timer interrupt, so both functions now take a `#ifdef TARGET_WASM`
branch that drives the browser's JS self-profiler.  The JS bridge is guarded
at every layer (`TARGET_WASM` in HolyC, `__EMSCRIPTEN__` in C), so native
builds compile and behave exactly as before.

### Files and mechanism

- `wasm/runtime_glue.js`: `Module.aiwnProfStart()` /
  `Module.aiwnProfStop()` call `Profiler.init({sampleInterval:10,
  maxBufferSize:100000})`, `await profiler.start()` and
  `await profiler.stop()`.  The trace's `nodes`/`samples` are aggregated by
  `callFrame.functionName` (fallbacks: `url`, `(anonymous)`), sorted
  descending, capped at 40 rows / ~4 KiB.  `Module.aiwnProfCopy()` writes a
  NUL-terminated UTF-8 string into linear memory with `TextEncoder`.
  Detection is a hard gate: no `Profiler.init` => an explicit error object;
  Firefox (`navigator.userAgent` contains `Firefox`) reports
  `JS self-profiling not available in Firefox`.  `console.profile()` is
  deliberately **not** used as a fallback: it exposes no readable samples,
  so pretending to profile would be worse than refusing.
- `c/wasm_state.c`: `EM_ASYNC_JS` wrappers `AiwnWasmProfStart(dst,cap)` and
  `AiwnWasmProfStop(dst,cap,min_hits)` await the JS promises and return the
  byte count written to the buffer; a negative return means the buffer holds
  an error message.  Emscripten's JSPI mode turns these imports into
  `WebAssembly.Suspending` calls, so the HolyC task's whole wasm stack
  suspends until the API settles.
- `c/aiwn_wasm.h`, `c/main.c`: declarations plus `STK_AiwnWasmProfStart` /
  `STK_AiwnWasmProfStop` registered under `__EMSCRIPTEN__` with
  `PrsAddSymbol` (arity 2/3, non-void return, so the FFI trampoline observes
  the right signature).
- `Src/KernelA.HH`: `import`/`extern` declarations for the two symbols under
  `TARGET_WASM` in both `IMPORT_AIWNIOS_SYMS` branches.
- `Src/Profiler.HC`: the wasm `Prof()` stores `cpu_num`/`depth` bookkeeping,
  calls `AiwnWasmProfStart` and prints a failure through `DbgPutS()`.  The
  wasm `ProfRep()` clears `pf_prof_active` **first**, so a second call says
  `Profiler Not Active`, then prints the report with an explicit
  `Print("%s",buf)` (never a bare-string statement, whose JIT path is broken
  on wasm).  `filter_cnt` is passed to JS as the minimum sample count;
  `leave_it` is reported as ignored because a JS profile cannot be left open
  after `stop()`.  The native branches are byte-for-byte unchanged.

### Verification

- `cmake --build build-wasm-hcrt -j$(nproc) --target aiwnios` then
  `./aiwnios -db` ends `Errs:0 Warns:1696` (no new warnings; the buffer locals
  and all parameters are used in the wasm branch).  The same result was
  reproduced in an isolated worktree containing only these six files, to
  separate them from concurrent edits to `Src/UAsmWasm.HC` /
  `Src/FULL_PACKAGE.HC` by another agent.
- `node --check wasm/runtime_glue.js` passes; a stubbed Node run of the two
  async JS methods produced the expected Chromium report (counts sorted
  descending), the Firefox-specific error string, and
  `Profiler Not Active` on a second stop.
- Browser integration (Compiled Prof/ProfRep inside the GUI) was intentionally
  left to the parent agent; no browser was launched here.

### Risks / limitations

- The `EM_ASYNC_JS` call suspends.  From the shipped HCRT bundle the chain is
  wasm -> `AiwnWasmFfiTrampoline` -> `STK_*` -> import (no JS frame), which is
  promising at `EMMainLoop`.  A JIT-compiled `Prof()` invoked through the JS
  `Module.aiwnFfiCall` bridge would insert a JS frame and could raise
  `SuspendError: trying to suspend JS frames`; this path was not exercised.
- Chromium may ship the API behind a flag / enterprise policy; in that case
  `Profiler.init()` is absent or throws and the error is printed verbatim
  rather than silently succeeding.
- Reports are truncated at ~4 KiB to fit the HolyC stack buffer; samples from
  functions whose `callFrame` has no name are shown as `(anonymous)`.

## Ctrl+Alt+C / Ctrl+Alt+X in RUN mode (2026-12-04)

### Native semantics being reproduced

`Src/KeyDev.HC` (`CtrlAltC`, `CtrlAltX`) only set bits in `SYS_CTRL_ALT_FLAGS`.
`Src/Sched.HC:Yield()` consumes them: X sets `TASKf_KILL_TASK` on
`sys_focus_task` and calls `TaskEnd()` on it; C sets the focused task's saved
context RIP to `&Break` (or `TASKf_PENDING_BREAK` if break-locked, or sends
`CH_SHIFT_ESC` if `TASKf_BREAK_TO_SHIFT_ESC`). The context switch at
`restore:` then resumes the focused task at `Break()`, whose `throw('Break')`
unwinds to its enclosing `try/catch`.

### Why the native mechanism cannot be copied

On WASM each `CTask` is a **JSPI stack**. `AiwnWasmTaskContextSetRIP()` only
rewrites the bookkeeping words in `WasmState`; it does not change the
continuation of a parked stack. `Caller(1)` returns 0 for bundle code
(§1730), and a JSPI stack cannot be captured from C. Calling `TaskEnd()` from
the *yielding* stack (the native X path) would free one task while another
stack is suspended inside it. Exnref EH cannot help here either: the reason
must be delivered to a specific *other* stack, and `throw_ref` unwinds only
the current one.

### Mechanism actually implemented: per-task wake reason

1. `c/main.c` (shared `__EMSCRIPTEN__ || AIWN_WASM_HCRT` guard) owns a
   256-slot open-addressed table of `_Atomic uint64_t` words keyed by task
   pointer. `AiwnWasmWakeRequest(task, bits)` ORs bits;
   `AiwnWasmTakeWake(task)` is an atomic exchange-to-0. Bits:
   `AIWN_WASM_WAKE_BREAK = 1`, `AIWN_WASM_WAKE_KILL = 2`
   (`c/aiwn_wasm.h`). `AiwnWasmMakeContext` clears the slot when a task
   pointer is recycled.
2. `Src/Sched.HC:Yield()` under `TARGET_WASM` consumes the C/X bits with
   `LBtr` exactly as native, checks the same focus/window/lock conditions,
   records the reason against `sys_focus_task`, and sets `task=sys_focus_task`
   before `goto restore`. `BreakUnlock()`'s non-Fs branch records the same
   reason instead of doing a no-op `TaskContextSetRIP`.
3. `wasm/runtime_glue.js:aiwnWake()` **peeks** (non-destructive export
   `AiwnWasmPeekWakeJs`) the target's word and resolves the parked promise
   with it (0 = ordinary resume). Peeking, not consuming, is essential: the
   AOT bundle's emitter routes `AiwnWasmYield` straight to
   `env.__aiwn_yield` (`vendor/mir/mir-gen-wasm.c:1455-1471`) with no C frame
   to re-publish the value. If the target has not started yet, the word stays
   for its first real scheduler poll. `aiwnStartTask` is deliberately left
   unchanged.
4. The resumed stack returns from its own `AiwnWasmYield` inside
   `TaskContextRestore` (`Src/Sched.HC`, WASM branch), re-asserts
   `Fs(self)`, consumes the word with `AiwnWasmTakeWake(self)` and:
   - KILL: runs `TaskEnd()` on itself and parks once more, handing the CPU
     to the task `TaskEnd()` returned (native's "kill focus then switch").
   - BREAK: calls `Break()` on itself → `throw('Break')` through the existing
     exnref `AIWNIOS_LongJmp` path, landing in that task's enclosing catch.
   Both bits set ⇒ KILL wins, matching native X precedence.

There is **no per-statement polling**: the only consumers are the scheduler's
`Yield()` and the resume edge of `TaskContextRestore`. `aiwn_wasm_map_*` is
not used. Native builds are byte-identical (all new code is behind
`TARGET_WASM`/`__EMSCRIPTEN__`/`AIWN_WASM_HCRT`).

### Files changed

`Src/Sched.HC`, `c/wasm_state.c`, `c/aiwn_wasm.h`, `c/main.c`,
`wasm/runtime_glue.js`, this document. `Src/KernelA.HH` was **not** touched:
the two new HolyC-visible names are declared locally in `Sched.HC` (with the
declarations before `BreakUnlock`, because the C frontend requires a
declaration before first use). `Src/KDbg.HC` was not touched: the breakpoint
paths already compile under `TARGET_WASM` and are unrelated to the wake
delivery.

### Verification

* `cmake --build build-wasm-hcrt -j$(nproc) --target aiwnios` — built cleanly
  (only the pre-existing `TermSetKbCb` LTO and `long double` ABI notes).
* `timeout 10 ./aiwnios -db` → `Errs:0 Warns:1696 Code:93808 Size:D160ED`.
  This exercises the new HolyC under `TARGET_WASM` in the native self-hosted
  compiler (first attempt failed with `ERR:Sched.HC:37:27 Expected a ':'`
  because `AiwnWasmWakeRequest` was declared after `BreakUnlock`; moving the
  declarations to the top of the file fixed it).
* `node --check wasm/runtime_glue.js` — clean.
* The first design passed the reason through the resolved promise only; it
  was corrected to *peek* the C table after tracing the AOT emitter's direct
  `__aiwn_yield` call (`mir-gen-wasm.c:1455-1471`), which has no C frame.

### What remains unproven

* **No browser test of this feature was run.** Per the delegation,
  `aiwnios.wasm` / `aiwnios.js` must not be rebuilt here, and the current
  `aiwnios.js` (05:12) and `HCRT2.BIN` (05:58) predate these edits; the glue
  is baked into `aiwnios.js` at link time. A headed Xvfb run would only
  exercise the old build and would prove nothing. Integration must rebuild
  the wasm binary, bootstrap the HCRT image, then actually send Ctrl+Alt+C/X
  to a focused task and observe a `Break` catch / task death.
* The KILL path parks the dying task's JSPI stack once more; its
  `aiwnParked` resolver is left unresolved (a bounded per-kill leak). Native
  abandons the context too; no attempt is made to GC the JS stack.
* `Src/KExcept.HC:78` has a second, duplicate `BreakUnlock()` definition
  that still calls `TaskContextSetRIP` for a non-Fs task. That file is outside
  this subagent's scope; if that definition wins the include order, the
  pending-break-after-unlock path remains a no-op on WASM (the direct
  Ctrl+Alt-C path in `Sched.HC` is unaffected).
* The wake table has 256 slots and uses pointer hashing without deletion;
  with more than 256 live tasks a collision could deliver a request to the
  wrong task. Current TempleOS GUI task counts are far below that.
* No verification that `TaskEnd()` from a resumed JSPI frame behaves exactly
  like native when it recursively `Yield()`s (children-kill / `task_end_cb`
  branches); the simple focus-task path was reasoned about, not executed.

## Uf() as a WASM s-expression disassembler (2026-12-04)

- `Src/UAsmWasm.HC` was added with the wasm port but left `#ifdef`'d out of
  `Src/FULL_PACKAGE.HC` (`//TODO: re-enable once UAsmWasm.HC compiles with
  the current HolyC frontend`).  Re-enabling it produced three real C-frontend
  errors, now fixed in that file:
  1. `offset` and `end` are lexer keywords (`TK_KW_OFFSET` / `TK_KW_END`),
     so `*offset=off;` parsed as a label and `U8 *end` as an `offset`/`end`
     statement.  Renamed those identifiers to `ofs` / `lim` (struct field
     `CWasmRd.lim` included).
  2. The AOT compile has no `F32` type (it is only a runtime
     `ST_RAW_TYPES` define), so both `F32 f;` and the postfix `bits(F32)`
     cast failed with `Unknown symbol 'F32'`.  `f32.const` is now decoded
     from IEEE-754 bits into an `F64` and printed with `%g` (including
     `inf` / `-inf` / `nan`).
  3. `WasmDefinedFnCount()` was added to bound the code-section ordinal used
     by `Uf()`.
- `Src/FULL_PACKAGE.HC` includes `UAsmWasm.HC` again under `TARGET_WASM`.
- `Src/ADbg.HC`: the `AiwnWasmBundleBytes(I64 *len)` import is live again.
  Under `TARGET_WASM` only, `Uf()` looks up the symbol's `HashVal()`, which
  for an image function is `WASM_BUNDLE_BASE + wasm-code ordinal`, reads the
  AOT module through `AiwnWasmBundleBytes`, and calls `WasmUf(module,len,
  ordinal,DocPut)` after `DocMax`.  The native `dbg_info`/`DisasOpc()` path
  is untouched (and unreachable in WASM builds, since those `body[]` values
  are build-time offsets).  Everything goes through explicit `DocPrint`/
  `WasmUf(...)` calls, not bare-string statements.  Non-image symbols print
  `; wasm: no bundle body for '...'`.
- Image functions are `CHashExport`, which `DbgInfoRead()` skips when it
  attaches `src_link`; `Man("Uf")` would therefore open nothing in the
  browser.  `WasmDbgInfoFix()` in `Src/ADbg.HC` re-walks `/HCRT2.DBG.Z`
  once from a `WasmDbgInfoFix;` initializer added just after the
  `#include "ADbg.HC"` in `Src/FULL_PACKAGE.HC`, copying `src_link`/`idx`
  onto exported symbols so `Man("Uf")` / `Ed("MN:Uf")` can find
  `FL:ADbg.HC,<line>`.  Native builds do not see any of this.
- Verification: `cmake --build build-wasm-hcrt -j$(nproc) --target aiwnios`
  then `timeout 20 ./aiwnios -db` ends `Errs:0 Warns:1696`, identical to the
  pre-change baseline (no warning delta); `AIWN_VERIFY_CODE=1` is also clean.
  `HCRT2.BIN` contains the distinctive `WasmUf`, `WasmDbgInfoFix` and
  `wasm: no bundle body` strings, confirming the file is in the emitted
  image.  The standalone C decoder (`c/wasm_disasm.c`) was run on the
  extracted bundle as a cross-check of the s-expression shape; browser RUN
  verification of `Uf("...")` and `Man("Uf")` is left to the parent agent.
- Risk: the extracted bundle contains five imported functions; `WasmUf()`
  recomputes that count from the import section.  If a future bundle uses a
  new import kind, the printed `(func N)` index could drift even though
  disassembly stays correct.  `WasmDbgInfoFix()` mirrors `DbgInfoRead()`'s
  record layout, so a format change there must be mirrored here.

### Runtime JIT string statements fixed (2026-12-04, final)

Root cause: at WASM RUN time the terminal/DolDoc JIT compile context's HolyC
hash chain contains **no** `Print`/`PutChars` symbol at all (live probe:
`HashFind("Print",cc->htc.hash_table_lst,0x1FFFD)`,
`HashFind("Print",Fs->hash_table,0x1FFFD)` and the same lookup on
`adam_task->hash_table` all returned 0 inside the failing compile).  Image
functions are C-side `HTT_EXPORT_SYS_SYM` entries, and the HolyC side only
materialises a `CHashFun` when KernelA.HH's `extern` declarations happen to be
recompiled in that task's chain.  Explicit `Print(...)` calls and `&Print`
work because the ordinary identifier path creates an unresolved export and a
by-name reloc, which the C backend resolves through `CL_SymValByName()`.

Fix (no loader or C hash changes):
- `Src/PrsStmt.HC:PrsPutStr()` prefers a real `HTT_FUN`, then an image export
  or global alias; when none exists under TARGET_WASM it adds an
  `HTT_EXPORT_SYS_SYM|HTF_UNRESOLVED` entry named Print/PutChars to the
  compile context, exactly as the generic identifier path does.
- `Src/AIWNIOS_PrsExp.HC:AiwnAddrImportFinish()` turns a *resolved* export into
  an immediate table index in JIT mode (AOT/unresolved exports keep the
  by-name reloc path).
- Removed the leftover `AIWNDBG` label/keyword probe block.

Verification: native emitter `Errs:0 Warns:1696`; browser bundle validates;
in a fresh Chromium profile a typed bare string statement prints its text with
no `Missing header for Print() and PutChars()`, and
`#include "Community/blazeitfgt/zRun.HC";` compiles with no error and no trap
(screenshot `/tmp/opencode/win-zrunfix.png`).  The game window itself does not
appear yet, so zRun playability remains unverified.

### CallerRep works on WASM (2026-12-04, final)

`Src/KDbg.HC:CallerRep()` now has a TARGET_WASM branch.  Generated wasm has no
rbp chain that C can walk, but V8's `Error().stack` captured at an imported
host call still lists every wasm frame as `wasm-function[N]`.  JS maps N back
through the registry populated by `AiwnWasmRegisterFuncName` and returns a
native-style backtrace.  `c/loader.c` had to register names with the actual
indirect-call index (`4 + ordinal`), not the image's `bundle_base+ordinal`, or
V8 reported `wasm-function[N]` instead of the symbol name.

Verified in a fresh Chromium RUN session: `CallerRep;` prints
`CallInit / CallerRep / ExeCmdLine / UserTaskCont / Idle`
(screenshot `/tmp/opencode/win-callerrep2.png`); native emitter stays
`Errs:0 Warns:1696` and the browser bundle validates.

### Uf/Man browser verification (2026-12-04, final)

`Uf("Uf")` now prints the WASM body as indented s-expressions
(`(local.set 82)`, `(i64.add … align=8 offset=0)`, …) in the GUI
(`/tmp/opencode/win-uf4.png`), and `Man("Uf")` opens an editor window at
`FL:ADbg.HC,476`, the line where Uf() is defined (`/tmp/opencode/win-man.png`).
The HolyC task's hash chain has no image symbols in RUN mode, so Uf() resolves
the name through the C table with `AiwnWasmUfText()`, which uses the standalone
`c/wasm_disasm.c` decoder on the single AOT bundle.  `wasm_disasm.c` was added
to the Emscripten target sources.

### JIT Uf and Prof follow-ups (2026-12-04)

- Uf() also handles JIT functions: `AiwnWasmUfIndex()` asks the JS host for the
  serialised bytes of the late-linked module (registered in
  `Module.aiwnModuleBytes` by `aiwnLateLink`) and disassembles its first defined
  function.  Verified `Uf("jf")` for a command-line-defined `U0 jf()`.
- Prof/ProfRep now use the standard `new Profiler({...})` API and print through
  HolyC `Print()` into the Doc command line (not the page/HTML text).  Chrome
  only exposes `Profiler` to documents served with
  `Document-Policy: js-profiling`, which `wasm/serve.py` now sends.  Verified:
  `Prof; Uf("Uf"); ProfRep;` reports `JS self-profile: 841 samples` in the GUI.
  Sample names are still `(anonymous)` because wasm call frames have no
  JS `functionName`; mapping via the wasm index registry is future work.

### Click-to-Cd fixed (2026-12-04)

`DocEntryRun()` previously invoked `In("%s",left_macro)`, which asks
`InputFilterTask` to evaluate the generated text `"%s",ptr;Free(ptr);`.
On WASM that text was re-parsed as a DolDoc command and failed with
`Undefined identifier at "%s"`, so dir-entry clicks did nothing.  Under
TARGET_WASM the macro is now executed directly with `ExePutS(left_macro)`
in the clicking task; native behaviour is untouched.  Verified in Chromium:
clicking `persist` in `Dir;` changes the prompt to `T:/persist` and shows
`Directory of T:/persist` (`/tmp/opencode/win-clickfix.png`).  A bare string
statement still works after the click; a subsequent zRun include from the
new cwd correctly reports that `Community/` is not there (relative path).

## Current acceptance status (2026-12-04, end of session)

Verified green: native emitter `Errs:0 Warns:1696`; single AOT bundle
validates with `wasm-validate --enable-all`; `node --check` on the glue; clean
git tree at `8bac979`.

Verified in Chromium RUN mode: GUI renders; `Ed("PersonalMenu.DD")` sprites;
string statements and `zRun.HC` includes compile; click-to-Cd works;
`CallerRep;` prints named wasm frames; `Uf("Uf")` prints s-expressions and
`Uf("jf")` disassembles a JIT function; `Man("Uf")` opens the editor at the
definition; `Prof;`/`ProfRep;` report samples in the Doc command line.

Still open:
- zRun/BlazeItFgt game window does not appear after the include compiles;
  Talons/Varoom playability unverified.
- Prof samples are labelled `(anonymous)` (no wasm-index name mapping yet).
- Ctrl+Alt+C/X code is present but not browser-verified.
- `mp_cnt()` is still 1; HolyC cores are not on pthreads.
- Multi-memory stage 2 (separate image-data memory) and wasm-opt not done.
- Remaining instrumentation not fully stripped; worktree not pulled into
  `~/AIWN`; Part 2 refactor not started.

### wasm-opt investigation (2026-12-04)

`wasm-opt -O2` with the proposal flags reduces the single AOT bundle from
12,583,508 to 9,223,325 bytes (27%) and `wasm-validate --enable-all` accepts
the result.  However, installing that bundle into HCRT2.BIN and running the
headed Chromium GUI produces a blank window with no JS exception (the console
reports a successful load).  Binaryen reorders defined functions; the image's
indirect-call indices and `aiwnBundleNames` registry are derived from the
original order, so initialisation calls the wrong functions.  wasm-opt is
therefore NOT part of the build.  `wasm/opt_bundle.sh` reproduces the
experiment and explicitly warns against installing its output.  Making it
usable would require pinning function numbering (exporting every bundle
function or preserving the element segment) before optimisation.

### Binaryen pass triage (2026-12-04)

Each pass was applied alone to the emitted bundle, installed into an isolated
HCRT2.BIN copy and run in a headed Chromium session (`/tmp/opencode/test_opt.sh`,
port 8125).  Screenshot size >~60 KB means the GUI rendered; ~251 bytes means
a blank page.

Safe individually **and in the combined set**
`--dce --remove-unused-names --merge-blocks --local-cse --const-hoisting
--vacuum --reorder-locals --precompute --optimize-casts`:
bundle 12,583,611 -> 11,813,976 bytes (-6.1%), GUI renders
(`/tmp/opencode/opt-safe-set.png`), no JS traps in the console.

Break the image (blank GUI, no exception): `--remove-unused-brs`,
`--coalesce-locals`, `--code-folding`, `--simplify-locals`, `--gsi`, `--licm`,
and `-O2` (12,583,508 -> 9,223,325 bytes).  `--dfo` aborts unless `--flatten`
runs first.  `-O0`/`--dce`/`--remove-unused-names`/`--merge-blocks`/
`--local-cse`/`--const-hoisting`/`--vacuum` are individually safe.  The
passes that break rendering are the ones that rewrite control flow or local
layout in ways the old-style indirect-call indexing/name registry cannot
tolerate.  `wasm/opt_bundle.sh --safe` reproduces the safe set; it is still a
diagnostic script, not part of the shipped build.

## HolyC cores on WebAssembly pthreads (2026-12-04)

The blocker `mp_cnt()==1` / "HolyC tasks are not on pthreads" is closed for
the browser GUI.  Core 0 (the UI/`CoreAPSethTask` task) stays on the main
JSPI stack; core 1's `SCRoutine` seth task runs on a real Emscripten pthread.
The detached IRQ-clock pthread is unchanged and is not a TempleOS core.

### Thread/task model

* `mp_cnt()` (c/multic.c, `__EMSCRIPTEN__` only) reports 2, matching
  `-sPTHREAD_POOL_SIZE=2`.  `?threads=0` restores the old value for
  crash bisection; the clock thread is not counted.
* `SpawnCore(fp,gs,core)` publishes `CCPU.ready` immediately (the image's
  `InitCPUs()` spins on that bit) and creates a detached pthread.  Core 0
  keeps the old inline path.  A `aiwn_wasm_core_spawned[]` word prevents a
  double spawn from `InitCPUs()` and the C fallback in `EMMainLoop()`.
* The pthread gets its own TLS `Fs`/`Gs`, its own C task/heap (`TaskInit`)
  and the main thread's HolyC boot task as `Fs`.  `SetHolyFs` is thread-local
  now (previously plain statics, which let the worker overwrite the UI Fs).
* Emscripten pthreads share linear memory but **not** the wasm table or the
  pre-js JS Maps.  `AiwnWasmCoreSetup` (EM_JS in c/wasm_state.c) re-instantiates
  the image's AOT bundle into the worker's own table at the same base, with a
  passive copy of its data segment (otherwise a second active segment would
  zero the main thread's resolved symbol slots), rebuilds the C-import map
  from a shared-memory dump and installs a per-worker parked-task map and
  wake pump.  `Module.aiwnWake` therefore always resumes a task on the worker
  that owns its JSPI stack.
* Task ownership is recorded in C when `MakeContext` runs (from `Gs->num`).
  `AiwnWasmYield` refuses a cross-core handoff and bumps the target core's
  shared wake word instead; JS reads the current yield's core from shared
  memory, never by calling back into wasm from a Suspending import.
* Worker idle yields park the JSPI stack for 25 ms (main-thread self-yields
  stay synchronous), so the seth loop does not starve the UI on two cores.
  `MPSleepHP` sleeps in workers and stays a no-op on the main thread.

### Verification

* Native emitter `./aiwnios -db`: `Errs:0 Warns:1696` (unchanged baseline);
  all touched C hunks are behind `__EMSCRIPTEN__`, all HolyC hunks behind
  `TARGET_WASM`.  `node --check wasm/runtime_glue.js` passes, and the wasm
  build/link (`wasm/build.sh`) succeeds.
* Headed Chromium under Xvfb `:99`, server `wasm/serve.py 8114 . isolated`,
  fresh profile, `http://127.0.0.1:8114/wasm/run.html`:
  `Print("MP=%d\n",mp_cnt());` printed `MP=2`;
  `__GetTicks` printed `T=98687` then `T=103388` four seconds apart;
  the GUI and its menus rendered.  Screenshot:
  `/tmp/opencode/wasm-threads-accept-final.png`.
  Browser console shows the worker bundle install, e.g.
  `AIWN core1: bundle base=1048576 funcs=8474 entry=1055896`
  (`/tmp/opencode/wasm-threads-accept.log`).  An instrumented build of the
  same path showed the pthread's seth task making ~1.9 M C-import calls and
  suspending through the worker's JS map, with no trap.

### Remaining limitations

* Only AOT image functions exist in the worker's table.  JIT modules linked
  later on the main thread are invisible there, so a job targeting core 1
  that runs a freshly JIT-compiled function is not supported yet.
* `CL_SymValByName` (the C++ Abseil symbol map) is not thread-safe: the
  worker deliberately avoids it at startup (the boot task pointer is passed
  through the pthread argument instead).  Concurrent C-hash access from both
  workers remains a hazard for future C imports that use it.
* Cross-core wake delivery uses a 2 ms shared-memory poll and a 25 ms idle
  tick rather than a direct cross-worker promise; job latency is therefore
  tens of milliseconds.  Only two cores are modelled; `mp_cnt()>2` needs a
  larger Emscripten pool and more worker bundle instances.
* Ctrl+Alt+C/X wake reasons and `TaskEnd()` on the worker stack are present
  but were not browser-verified in this run.

### Ctrl+Alt+C/X browser verification (2026-12-04)

Verified in a headed Chromium RUN session after the pthread work landed:
- `ctrl+alt+c` on the focused user task produces `Exception:Break:0:…` in the
  GUI (`/tmp/opencode/win-ctrl.png`).
- `ctrl+alt+x` kills the focused task; the GUI switches to the task/debug
  view (`/tmp/opencode/win-ctrlx2.png`) with no JS exception in the console.

Native bootstrap remains `Errs:0 Warns:1696`; the bundle validates.

## zRun/BlazeItFgt game window investigation (2026-12-04)

### Reproduction and instrumentation

Reproduced in a fresh Chromium RUN profile on `http://127.0.0.1:8114/wasm/run.html`
(Xvfb :99).  A crucial harness detail: several headed Chromium instances from
other agents share the same display, and `xdotool search --name AIWNIOS | head/tail`
frequently selects somebody else's window.  All conclusions below come from runs
where the window was resolved by the browser's own PID
(`xdotool search --pid $BROWSER_PID`, selecting the 1100x850 window) and the
URL bar was checked to be the intended server.

Temporary HolyC probes added to a *separate snapshot* of the tree (so other
agents' in-flight edits could not invalidate the run) showed:

* With `zRun.HC` printing before/after `Cd(__DIR__)` and around the include,
  `ZRUN:start` and `ZRUN:cd=/Community/blazeitfgt` appear, but neither
  `ZRUN:included` nor any `BlazeItFgt()` probe ever appeared.  In a small
  control (`#include "zEmpty"; Print("ZRUN:B\n");`) both `EMPTY:BODY` (a print
  inside the included file) and `ZRUN:B` appeared.  The difference is that the
  real game include ends in a **function definition**, not a statement.
* With a print before every nested include in `BlazeItFgt.HC`, every
  `INC:*-b`/`INC:*-a` pair printed (all 14 nested files were reached), yet the
  caller's statement after `#include "BlazeItFgt"` was still never compiled.
  The renderer was pegged at 60-100% CPU with ~2.4 GiB RSS for >20 minutes
  and eventually died; this is the JIT compilation of the huge line-art
  tables (`Obj/LL.HC` 77 KiB, `Obj/Scum.HC` 50 KiB, `Obj/BlazeIt.HC` 27 KiB),
  not a task/window spawn failure.  No swallowed exception or unresolved
  symbol appeared in the browser console.
* A second, independent blocker was found: `GrPaletteSet(gr_palette_std)`
  inside `BlazeItFgt()` turns the entire WASM framebuffer black because the
  browser image has no palette data for that symbol.  With that one call
  commented out in the snapshot, the GUI text remained readable while the
  game source was being compiled (`/tmp/opencode/zrun-iso6-crop.png`), proving
  that any window the game draws would otherwise be invisible.

### Root cause

1. `ExeCmdLine()` (`Src/KTask.HC`) stops when `cc->token` is EOF.  When the last
   token compiled from an `#include`d file is a definition, `LexStmt2Bin()`
   leaves the token at EOF while `cc->lex_include_stk` still has the caller's
   buffer on it.  The loop exits instead of popping the include, so every
   statement after the include is silently discarded — including the final
   `BlazeItFgt;` in `zRun.HC`.  Hence "include compiles cleanly but no game".
2. `GrPaletteSet(gr_palette_std)` then blanks the WebGL/2D framebuffer on
   WASM, so even a successfully drawn game window would be black.

### Edits

* `Src/KTask.HC:ExeCmdLine()` — under `TARGET_WASM` only, after
  `LexStmt2Bin()`, if the token is EOF and the include stack still has a
  parent, call `Lex(cc)` to pop the finished include and resume the caller's
  token stream.  Native is unchanged.
* `Community/blazeitfgt/BlazeItFgt.HC` — under `#ifndef TARGET_WASM`, skip
  `GrPaletteSet(gr_palette_std)` so the browser keeps the GUI palette.

### Verification

* Native emitter after both edits: `Errs:0 Warns:1696`
  (`Code:93808 Size:D16ABF`), `AIWN ExitAiwnios code=0 cl=0 bs=1`.
* `wasm/build.sh` relinked successfully (71,468,758-byte bundle, 504,390-byte
  glue) and `node --check aiwnios.js` is clean.
* Evidence of the palette fix (readable GUI during game JIT):
  `/tmp/opencode/zrun-iso6-crop.png`; evidence that all nested game files are
  included and compiled: `/tmp/opencode/zrun-iso3-esc-crop.png`.

### Remaining limitation

A headed end-to-end screenshot of the rendered BlazeItFgt logo was **not**
obtained.  JIT-compiling the game's line-art arrays from the command line on
WASM takes >20 minutes and ~2.4 GiB before the Chromium renderer dies, so the
`BlazeItFgt;` call (now correctly reached after the include-resume fix) cannot
finish in a practical acceptance window.  Precompiling the game into the HCRT
image was attempted but blocked by include-path resolution: during the
bootstrap AOT compile, nested game includes such as `Obj/TurretT` resolve
against `T:/Src/`, not the game directory.  Fixing that would require either
rewriting every Community include under `TARGET_WASM` to an absolute
`T:/Community/blazeitfgt/...` path, or a C-side include-path stack change
(owned by another agent).  Also, Xvfb :99 stopped answering X requests after
the long-running renderer died, so the final post-fix headed browser check
could not be completed in this session.

### Prof sample names (2026-12-04)

Chromium's current JS self-profiling trace uses `frames`, `stacks` (with
`frameId`/`parentId`) and `samples[].stackId`, not the older
`nodes[]`/`samples[].nodeId` shape.  `Module.aiwnProfStop()` now walks each
sample's stack and maps `wasm-function[N]` through the same name registry as
`CallerRep`; the older node format remains as a fallback.  Verified in the
GUI: `Prof; Uf("Uf"); ProfRep;` reports named frames
(`BreakLock`, `JobsHndlr`, `STK_GetHolyFs`, `SDL_SoftBlit`, …)
in `/tmp/opencode/win-profnames.png`.

## Acceptance status (2026-12-04, final tree 0b7d5ad)

Green: native emitter `Errs:0 Warns:1696`; single bundle validates;
`node --check` clean; clean git tree.  Headed Chromium RUN smoke test:
`MP=2`, GUI renders, `CallerRep;` prints frames
(`/tmp/opencode/win-finalsmoke.png`).

Now verified in the browser: string statements, zRun.HC include, dir-entry
clicks, CallerRep, Uf (image + JIT), Man("Uf"), Prof/ProfRep with named
samples, Ctrl+Alt+C (Break) / Ctrl+Alt+X (task kill), `mp_cnt()==2` on a real
pthread with the clock advancing, PersonalMenu.DD sprites (earlier run).

Remaining blocker: `BlazeItFgt;` is now actually reached (b8b642a resumes
JIT includes after an included definition), but compiling its line-art tables
from the browser command line takes >20 minutes and ~2.4 GiB before Chromium
dies, so no game window has been captured.  An attempt to precompile the game
into the AOT image required resolving nested includes relative to the including
file; that Lex.HC change aborted the native bootstrap and was reverted.  A
proper fix needs include-path-stack work in the C/HolyC lexer boundary plus
an AOT compile of the game sources, or a faster JIT.  This is the only
acceptance item still unmet besides the worktree pull/Part 2.

## Part 1 final verification (2026-12-05)

* **Headless Node.js test harness**: Added `wasm/node_harness.js` and
  `wasm/test_node.sh` (runs `build-wasm/site/aiwnios.js` + `aiwnios.wasm` +
  `HCRT2.BIN` directly in Node v26+ with a minimal DOM/Canvas/SDL2 shim,
  synthetic keyboard events, PNG framebuffer dumps, and zero browser overhead).
  Added Node compatibility guards in `wasm/runtime_glue.js` and
  `c/wasm_state.c:AiwnWasmThreadsEnabled`.
* **Fixed atomic bit-op / `SETJMP` local clobber** (`vendor/mir/mir-gen-wasm.c`):
  `MIR_AIWN_ATOMIC_BIT` reused `w->setjmp_result_local` as its bit-shift scratch
  instead of the unused `w->scratch_local[0]`, causing any `try` following
  `LBtr`/`LBts` (`JobRunOne`, `DocMenu`/Ctrl+M) to skip its `try` body and jump
  straight to `catch`.  Fixing this resolved `Varoom.HC` (<2s load, ~30 FPS),
  `Ctrl+M` (0 exceptions), and `JobQue` on all cores.
* **Fixed AOT string-literal slot overwrite** (`c/backend.c`):
  `CL_AotSlotAdd` was called for `DK_BYTES` and `DK_JMPTAB` items in addition to
  `DK_RELOC`/`DK_SHORT`, overwriting string literals whose text matched symbol
  names (`"AutoComplete"` -> `&AutoComplete`).  Restricting `CL_AotSlotAdd` to
  `DK_RELOC`/`DK_SHORT` fixed the AutoComplete title bar and shrank `HCRT2.BIN`
  by ~70 KB.
* **Fixed `AiwnWasmQueueCommand` double newline** (`Src/FULL_PACKAGE.HC`) and
  removed the stale `#ifndef TARGET_WASM` `GrPaletteSet(gr_palette_std)`
  workaround in `Community/blazeitfgt/BlazeItFgt.HC`.
* **Build size/optimization** (`CMakeLists.txt`): replaced `-g` with
  `--profiling-funcs` so `aiwnios.wasm` keeps the `name` section for `CallerRep`
  and `Prof` while enabling full Binaryen post-link optimizations (`aiwnios.js`
  515 KB -> 301 KB, `aiwnios.wasm` 69 MB -> 62 MB).
* **Full 11-case Node acceptance suite** (`wasm/test_node.sh`): all 11 cases
  (`boot`, `ed_personal`, `man_uf`, `uf_uf`, `callerrep`, `ctrl_alt_c`,
  `ctrl_alt_x`, `ctrl_m`, `talons`, `varoom`, `zrun`) pass with 0 fatals.
  Native MIR bootstrap also verified (`Errs:0 Warns:1712`).
