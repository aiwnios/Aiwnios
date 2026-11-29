# Aiwnios Cranelift backend — devlog

Chronological log of the Cranelift backend work. Newest entries at the bottom.

**[STALE] Historical status (2026-11-22):** the code generator is a vendored Cranelift fork
(`cranelift_backend/vendor/`); inline asm, multi-register reg vars and
relocation finalization are fork features; `x86_bytes.rs` is deleted.  Bootstrap
`Errs:0 Warns:1714`, verify mode 0 errors, suite `pass=30 fail=1`, 15 check
scripts pass.  For the authoritative current design read CRANELIFT.md and
AGENTS.md; **[STALE]** marks entries below that describe superseded code
(now-deleted files/settings/techniques).

**Current tool locations** (older entries below refer to the former `/tmp`
locations, which were tmpfs and not durable): the behaviour suite is
`tests/run.sh` with sources in `tests/t/` and run dirs `tests/new/`, `tests/stk/`;
the headless GUI drivers are in `tests/gui/` (see `tests/README.md`). Large
scratch logs and the TempleOS ISO live under `/home/user/aiwn-work/`.

## 2026-11-06 — kickoff

- Confirmed baseline: CMake build in `/tmp/opencode/aiwn-build` works, and
  `./aiwnios -b` bootstraps `HCRT2.BIN` / `HCRT2.DBG.Z`.
- Verified Cranelift 0.136.5 in a scratch crate (`/tmp/opencode/cltest`):
  generated `fn(i64,i64)->i64` code, copied it into an executable `mmap`, and
  called it successfully (`sum=5`). API fixes needed: `finalize(frontend_config)`,
  `code_buffer()` returns `&[u8]`.
- Design settled: uniform `i64` bits for all HolyC values on a SysV/Cranelift
  register ABI; reuse the existing frame-IR layout with a prologue that copies
  incoming register args into `base - off` slots.
- Next: scaffold the Rust crate + C bridge, then lower IR incrementally.

## 2026-11-06 — bridge + Rust skeleton

- Added `c/cl_bridge.{c,h}`: a layout-hiding accessor layer over `CRPN`,
  `CCodeMisc`, `CHashFun`/`CHashGlblVar`, plus code-heap allocation and reloc
  finalization helpers.  The Rust backend never reads C structs directly.
- Added `cranelift_backend/` (Rust `staticlib`) with a first full lowering pass
  for the CRPN postfix IR: frame/base-pointer slots, IREG/FREG virtual slots,
  constants, globals/statics/relocs, loads/stores, arithmetic, comparisons,
  conversions, assignments and compound assignments, pre/post inc/dec, calls
  (uniform i64 SysV ABI), varargs arrays, labels/gotos, and switches.
- C imports are called through their raw C pointer (`orig_fun_ptr`); `STK_*`
  wrappers get a stack-built `int64_t[]`.  New `CLSF_CIMPORT` flags mark these.
- `OptPassFinal` is now a dispatcher: non-AOT goes to Cranelift, falling back to
  `OptPassFinalX86` if the backend declines.  `AIWN_BACKEND_X86=1` forces the
  old backend.
- Added `AIWN_DUMP_IR=1` (IR tree + physical sequence) and
  `AIWN_BOOT_OVERRIDE=<text>` (replace the bootstrap source) debugging knobs.
- CMake builds the Rust crate through a custom target and links it into
  `aiwnios`.

## 2026-11-06 — bootstrap succeeds on Cranelift

- `./aiwnios -b` now completes with **0 fallbacks** to the x86 backend.  All
  C-frontend JIT functions (i.e. the whole bootstrap/Src compiler) run as
  Cranelift code.
- Verified by hand: arithmetic, locals, globals, static locals, arrays,
  structs and struct arrays, virtual IREG/FREG slots, loops/do-while,
  break/goto labels, recursion, mutual recursion through reloc slots, direct
  and indirect calls, function-pointer parameters, switch, `start:` sub-switch
  blocks, F64 arithmetic, and `STK_*` C imports.
- Fixed along the way: callee operand index (`argn[length]`), function-pointer
  deref used as an lvalue, lvalue preservation through `IC_TYPECAST`/`IC_POS`,
  and the data-relocation base (Abs8 target must be `exec_base + data_off`).
- Next: compare the AOT `HCRT2.BIN` produced by the Src compiler running on
  Cranelift against the baseline x86-backend output.

## 2026-11-06 — AOT output validated byte-for-byte

- Compared the AOT output of the self-hosted compiler running on Cranelift with
  the baseline (old JIT backend) under `setarch -R` (ASLR off):
  - baseline two runs: identical (`6b44e3fd…`, deterministic);
  - Cranelift run: **identical** to the baseline `HCRT2.BIN`
    (`2658331` bytes, same md5), with 0 backend fallbacks.
  This confirms the Cranelift JIT is semantically equivalent for the full
  bootstrap workload.
- Implemented the remaining statics nodes used by the HolyC (Src) JIT path
  (`__IC_STATICS_SIZE`, `__IC_STATIC_REF`, `__IC_SET_STATIC_DATA`), plus
  `IC_BT`/`BTS`/`BTR`/`BTC`/`LBT*` and `` ` `` (`IC_POW`).
- Added a fresh-build check (new CMake build directory) to verify the Cargo
  custom target works from scratch.
- Known remaining limitation: runtime-compiled (JIT) code and old-ABI AOT code
  (`HCRT2.BIN`) still cannot call each other; see CRANELIFT.md.

## 2026-11-06 — moving AOT to Cranelift (in progress)

- Reworked the backend for AOT: `is_aot` mode, RIP-relative data symbols
  (`colocated`), `X86PCRel4` finalization, loader-patchable 8-byte reloc slots
  (no `CHashImport` registration in AOT), dead jump-table data for the HolyC
  module builder, `IC_SHORT_ADDR` refs for `FillInShortCalls`, and DbgInfo via
  Cranelift source locations.
- Replaced `GenFFIBinding` with a Cranelift-generated new-ABI thunk
  (`CL_MakeFFIThunk`) that builds an `int64_t[]` and calls `STK_*` wrappers, so
  JIT and AOT C imports both use the register ABI.
- **Important correction:** the earlier "byte-identical HCRT2.BIN" check was
  invalid: the Cranelift JIT bootstrap was not reaching the AOT stage, so the
  file was stale.  Instrumentation (`BOOT stmt`, `__HC_Compile`) showed the
  bootstrap dying in `CmpFillTables`.
- Found and fixed two Cranelift-JIT semantic bugs that broke the bootstrap:
  - C short-circuit `&&`/`||` was evaluated eagerly, so `p && *p` faulted.
    Implemented conditional RHS lowering with skip/merge blocks.
  - HolyC chained comparisons (`a <= b <= c`) were being lowered as C-style
    `(a<=b)<=c`.  Implemented the old backend's compound-comparison semantics.
  - Also fixed the frame base to reserve space below/above correctly for the
    C and HolyC frontend offset conventions.

## 2026-11-06 — AOT now emitted by Cranelift (still stabilizing runtime)

- AOT (`CCF_AOT_COMPILE`) now goes through `CL_Compile` too.  `./aiwnios -b`
  completes with **0 fallbacks** and writes a new Cranelift-built
  `HCRT2.BIN` (`Errs:0`, code ~2.8 MB).
- AOT-specific machinery implemented: RIP-relative data (`X86PCRel4`),
  loader-patchable reloc slots (`IET_IMM_I64`), `AAT_ADD_U64` jump-table data,
  `DbgInfo` via Cranelift srclocs, and both reloc-slot and short-ref call
  paths.
- `GenFFIBinding` is now a Cranelift-generated new-ABI thunk wrapped in a tiny
  hand-written alignment trampoline; `CL_FFI_Dispatch` builds the `STK_*` arg
  array.  `FFI_CALL_TOS_*` and `AIWNIOS_getcontext/setcontext` were converted
  to the register ABI.
- Added omitted-default-argument filling at AOT call sites (looked up from the
  compile-time hash table), because the Src frontend does not always
  materialize defaults for `F()` / bare calls.
- `IC_RAW_BYTES` is accepted only for x86 `pause` (`f3 90` / `90`), which
  removes all AOT fallbacks (these were all `PAUSE` spin hints).
- **[STALE]** Pragmatic phase-1 switches currently in Src: `OPTf_NO_REG_VAR` for AOT
  (avoids the old live-variable/renumbering path, which was corrupting an IR
  list under the Cranelift JIT) and `mp_cnt = 1` under `STAGE1`.
- Runtime status: the new `HCRT2.BIN` loads and executes AOT code, but
  `./aiwnios -c -d` still faults during compiler startup, currently inside
  `CallPooPoo` (a bogus indirect call through a task/struct pointer).  The JIT
  compiler itself works; remaining work is debugging the AOT module's
  reloc/data layout and task/struct initialization.

## 2026-11-06 — AOT runtime works end-to-end

Fixed, in order of discovery:

1. **FFI thunk trampoline kept the return address in r11.**  r11 is
   caller-saved; any C callee of consequence (e.g. `MAlloc`) clobbered it and
   the `jmp *r11` epilogue returned into garbage (`rip=0x246/0x7`).  The
   trampoline now anchors the return address on the stack:
   `push rbp; mov rbp,rsp; and rsp,-16; call body; mov rsp,rbp; pop rbp; ret`.
   `FFI_CALL_TOS_0` also lost its alignment dance (it permanently shifted rsp;
   now `xor edi,edi; jmp r11`).
2. **Helper imports were invisible to the AOT import writer.**  The Src-side
   AOT writer only converts `CMT_HASH_ENTRY` miscs (HolyC type 7) into
   `CAOTImportExport` entries; helpers created via C-side `AddRelocMisc`
   (`CMT_RELOC_U64`) were never registered, so their module slots stayed
   zero.  Fixed by emitting the helper calls from `Src/AIWNIOS_CodeGen.HC`
   with the stock linkage:
   `IC_RELOC(name, patch→CMT_HASH_ENTRY) + args + IC_CALL`.  For Fs/Gs this
   also restored the proper TLS model (offset operand from `__Fs`/`__Gs`,
   segment load in `CL_FsLoad`/`CL_GsLoad` instead of calling `GetHolyFs`).
3. **JIT `IC_RELOC` for defined symbols now resolves immediately**
   (`CL_SymValByName`, matching the loader's lookup incl.
   `HTT_EXPORT_SYS_SYM`, which is the only entry `PrsAddSymbolNaked`
   creates); only undefined forward refs keep the slot + `CHashImport`.
4. **Frame slot sized exactly** (was `frame_size + 1024`): pre-scan the IR
   for the minimum `IC_BASE_PTR` offset and size the slot
   `align16(frame_size + neg_span + 16)`.

Result: `./aiwnios -b` → `Errs:0 Warns:1711` (same warnings as stock), the
Cranelift AOT `HCRT2.BIN` boots, and the `T:/>` shell runs HolyC.  Boot-file
comparison suite in `/tmp/aiwn-tests` (stock vs new): `t01_arith`, `t03_ctrl`,
`t05_ptr` byte-identical modulo a stock 6-arg varargs quirk (stock prints
`eq=3` for `a==b`; we print the correct `0`) and one-frame backtrace
differences.

**Current bug**: reading an `F64` *global*'s value from JIT code faults
(garbage `data_addr` embedded as a constant).  Reproduces with
`AIWN_BACKEND_X86=1`, so it is in the Cranelift-built HCRT2's Src compiler /
C-side changes, not Cranelift codegen.  `&f`, I64 globals, F64 locals OK.

## 2026-11-08 — F64 root cause; backend consolidated

Committed `a7e4df4`, `a570676`, `41908b3`.

### The F64 bug (root cause found and fixed)

Every F64 literal was being corrupted: `F64 a=3.;` gave a value whose bit
pattern was the integer `3`, so `a` printed `0.000000`, `ansf` was garbage,
and `(I64)` casts of F64 *appeared* to convert by value instead of
reinterpreting bits (stock prints `4008000000000000` for `(I64)` of `3.`).

`Backend::to_f64()` is a `bitcast`.  Under the unified int64 ABI every
intermediate lives in a GPR, so an *integer* operand of a mixed op was
reinterpreted as a denormal double.  The C frontend inserts `IC_TO_F64` for
such operands so it never saw this; the HolyC frontend does not —
`Src/Lex.HC`'s `cc->cur_f64 = i*Pow10I64(-k)` lowers to a bare `IC_MUL(F64)`
with an I64 left operand.  So every F64 literal reached `__HC_ICAdd_F64` as
its own integer value.

Isolation path (worth repeating): `AIWN_BOOT_OVERRIDE` with a C-frontend-only
test printed `lit1:4607182418800017408` — correct `0x3FF0000000000000` — which
exonerated the C frontend and pinned it on the Src path.  (Override source
must be in stock's extern style, e.g. `extern U0 PrintI(U8*,I64);`, and it
aborts silently if it doesn't parse.)

Fix: `Backend::as_f64()` — `bitcast` for real F64 operands, `fcvt` otherwise —
applied to `IC_ADD/SUB/MUL/DIV`, `IC_POW`, `*_EQ`, `emit_cmp`,
`IC_MAX_F64/MIN_F64`, `IC_SQRT`, `IC_SQR*`, `IC_SIN/COS/TAN/ATAN`.

Suite went from **pass=1/fail=22 → pass=23/fail=24** at this point.

### Other work

- **Custom backend eradicated.**  `git rm c/x86_64_backend.c c/x86_64_asm.c`
  (8718 lines), dispatcher moved into `c/cl_bridge.c` as a one-line
  `OptPassFinal` → `CL_Compile`, `ffi_gen.c` reduced to
  `CL_MakeFFIThunk`/raw-pointer for both binding kinds, CMakeLists trimmed.
  Verified the Cranelift `bitcast i64→f64→i64` is a pure `vmovq` round-trip
  (built a scratch crate) so the F64 issue couldn't have been bitcast.
- **`IC_LBT*` FIXME rectified.**  New `Backend::emit_bitstring()`: non-locked
  forms do load/modify/store; the locked forms use cranelift `atomic_rmw`,
  which lowers to a real `lock or/and/xor` (confirmed via `Uf()`:
  `LOCK OR U64 0[rdi],U64 rsi`).  Bit index > 63 keeps x86 `BT r/m64,r64`
  semantics; cases 63/64/65 match stock byte-for-byte.
- **DBG.Z filled.**  The Rust backend ignored `__HC_Compile`'s `dbg_info`
  out-param entirely, so `HCRT2.DBG.Z` had *no* line addresses.  Now written
  from cranelift srclocs.  Validated by parsing the decompressed MAP
  (1625 functions, same min/max line ranges as stock) and by `Uf()`
  disassembling correctly off `body[0]`/`body[max+1-min]`.
  Parser gotcha: HolyC `HTT_FUN` is `0x40`, not the C side's `0x10`.
- **`OPTf_NO_REG_VAR` removed** (its removal had crashed with
  `BADNODE:0x100 type=-1`).  Root cause: the Src graph-coloring pass was
  corrupting IR, and it was dead weight anyway — `ireg_addr`/`freg_addr` map
  `IC_IREG`/`IC_FREG` to stack slots, so its virtual registers never reached a
  machine register.  Deleted `LiveVariableAnalysis` + `GraphColor` +
  `CVarRenumber`/`_RPNConnect`/`IsPtrVar` and the now-dead set/dump helpers.
  Bootstrap healthy, `HCRT2.BIN` ~14.5 KB smaller.
- Cleaned all instrumentation (`F64CONST`, `CL *` prints, `F64GLBL`
  `DbgPrint`, `__HC_NoteBadNode`/`__HC_NoteAOTName`, `BOOT endline`,
  `AIWN_THUNK_TEST`, `ZEROIMPORT`, `CL_LastAOTName`, `AIWN_CL_SRC`), plus the
  accidentally committed scratch file `f64t.HC` and the unneeded
  `#ifdef STAGE1 mp_cnt` (the `BOOTSTRAP` one is still required — removing it
  makes the bootstrap die before printing `Errs:`).

### Left as-is

`Caller()` reports one frame deeper than stock (`&Caller &Leaf &Mid` vs
`&Caller &Mid &Main`).  Stock's extra frame is an artefact of its
`GenFFIBinding` push-rbp trampoline, deliberately replaced by the slim shim.
Per user direction this is not the goal; it is the suite's one remaining
failure (`t02_f64.HC`).  Attempted a fix by making the thunk body frameless —
did not change the depth, so it was reverted (`preserve_frame_pointers` stays
at its default `true` for generated code).

## 2026-11-08 (cont.): GUI work — BlazeItFgt playable, TOOM in-level SIGSEGV root-caused, blaze hang regression

### GUI test harness (for future sessions)

There is no display in this environment, so everything below was done headless:

- `Xvfb :99 -screen 0 1280x1024x24` + `DISPLAY=:99 SDL_VIDEODRIVER=x11
  SDL_AUDIODRIVER=dummy`.
- Keys: `xdotool key --window $W <key>`, text: `xdotool type --window $W
  --delay 15 '#include "Community/blazeitfgt/zRun.HC";'` then `Return`
  (the include line is typed into the live commmand line, exactly like a user).
- Screenshots: `DISPLAY=:99 import -window root out.png`, then read the PNG
  back as an image.  A blank/black screen is ~295 bytes; a rendered one is
  3.9 KB-15 KB, so file size alone is a decent "did it draw?" signal.
- Stock comparison: `/home/user/devel/stock-aiwnios` has a `Community` symlink
  pointing back at this repo plus a copy of our `Registry.HC.Z` (stock shows
  the tutorial doc on a clean first boot otherwise).  Same Xvfb/xdotool drive
  then works against stock for an A/B.
- Scripts (then under `/tmp/opencode/`, now `tests/gui/` where still used):
  `timelog.sh <dir> <tag>` (drive blaze, screenshot every 2 s, stop when >8 KB),
  `play2.sh`, `toomplay3.sh <dir> <tag>` (drive TOOM's New Game),
  `gui_harness.sh`, `talons_keys.sh`, `gdbhang2.sh`, `count.sh`, `timeit2.sh`.
- `aiwnios` forks a worker (`51545` parent / `51550` child in one session) —
  measure the whole process tree's CPU, not just one pid.

### BlazeItFgt (`Community/blazeitfgt/zRun.HC`) — fixed and playable

Two Cranelift *verifier* failures were blocking the compile, both found with
`AIWN_DUMP_IR=1` + `AIWN_CL_DUMP=1`:

1. `IC_BOUNDED_SWITCH`/`IC_UNBOUNDED_SWITCH` with `dft.is_null()` (a switch
   with no `default:`) left the builder parked inside the trap/default block,
   so the following case chain was emitted into a dead block.  Emit into the
   fall-through block when there is no default.
2. A duplicate `IC_LABEL` for one `CCodeMisc` (HolyC allows several `default:`
   in one switch; they share one misc label) re-entered an already-filled
   block → verifier error.  Stock's backend just overwrites
   `misc->addr = bin + code_off`, i.e. "last occurrence wins" for the address;
   earlier occurrences are pure markers.  The backend now only *places* the
   block at the last occurrence (gated behind `AIWN_LABELDEDUP=1` for
   bisection — bootstrap of the Src path shows **0** duplicate labels, so the
   gate's necessity is currently unproven either way).

Verified in the GUI: title screen, SPACE starts, WASD moves the ship, 1/2
switch weapons, firing animates, Game Over screen reachable.  Screenshots:
`/tmp/opencode/play-title.png`, `play-started.png`, `play-play1/2/3.png`.

BlazeItFgt compiles 13645 JIT compiles / 1069 distinct functions (most 32
bytes) and burns ~147 s CPU before its first screen — that is *normal* for
this game and matches the committed backend's shape; the regression below is
not a compile-count problem.

### TOOM (`Community/TOOM/MainDrawer.HC`) — root-caused to the F64 constant raw type

Symptom: title/menu render fine, but New Game → in-level SIGSEGV in
`IsBlockedByWallReverse` (`FillPoly` ← `DrawTexturedFlat` ← `DrawDoomWorld` ←
`PlayLevel` ← `MainMenu`) while stock renders the level.  The fault is on
`wall_commands[x>>1]`: our `lea 0xa28(%rax,%rdx,1)` (`(cam +
wall_commands + 0x400*i)`) was byte-identical to stock's, so the *index* was
garbage, i.e. upstream F64 math was wrong.

A stock-vs-new diff of a reduced test pinned it (`t120_toomf64.HC`,
`t121_mixadd.HC`, `t122_atx.HC`, `t123_postinceq.HC`):

```
m2=13933011347177472000.000000   (stock: 960.000000)
```

Root cause: `IC_F64` *constant* nodes whose `AssignRawTypeToNode` raw type
stayed `RT_I64i` (an integer expression folded in an F64 context, e.g.
`GR_WIDTH/2` in `GR_WIDTH/2+cam_fov/(cam_fov/2)*(GR_WIDTH/2)`).  The backend
pushed the double's bit pattern as an I64, so `as_f64()` `fcvt`'d
`0x408e000000000000` (960.0) into 1.39e19.  Stock's backend forces the type
from the node kind (`ic_f64: tmp.mode = MD_F64; tmp.raw_type = RT_F64`), so it
never trusts `rpn->res.raw_type` for a constant.

Fix in `cranelift_backend/src/lib.rs` (IC_I64/IC_CHR/IC_F64 arms): exactly
that — a constant's raw type comes from its *node kind*, `IC_F64` → `RT_F64`
always, and an `IC_I64`/`IC_CHR` whose raw type was left `RT_F64` gets demoted
to `RT_I64I`.  With it, `t120`-`t123` pass and the suite is **pass=28
fail=1** (the remaining failure is the intentional `Caller()` depth
difference, `t02_f64.HC`).  The F64 half is gated behind `AIWN_NO_F64RAW=1`
while the hang below is bisected.

### Open regression: blaze GUI hangs after the F64 fix

After the F64 fix + re-bootstrap (`Errs:0 Warns:1711 Code:2BB1C8`), blaze's GUI
drive never gets past the typed include line: the screenshot stays a frozen
~6544-byte frame from t=119 s to t=130 s, where stock shows its title screen
at t=2 s.  `-c Community/blazeitfgt/zRun.HC` still compiles cleanly (0
cranelift errors, same 13645/1069 counts, <5 s in the committed backend), so
the hang is in the *game loop*, not the compile.

gdb capture (`./aiwnios -d`, `kill -INT`): thread 1 idles in `InputLoop`
(`c/windows.c:662`), threads 5-9 idle, thread 3 spins in JIT code at
`0x40245f04`.  `WhichFun()` (`c/misc.c`) maps it to `GrFillTri0`, but that
tool is only "nearest preceding `fun_ptr`" over the hash table — on a busy
run it mis-attributes (it also reported `AiwniosPackLoad` for a stack slot and
`__Gs` for a frame pointer), so treat those names as hints only.  `GrFillTri0`
is an HCRT2 (AOT) function, which is suspicious but unconfirmed; the frame at
`0x40245f04` is `mov rax,0x50[r13]; add rax,0x70[r13]`, one of three
`50[r13]`-counter loops in that function (verified correct at its third site:
`LEA rcx,1[rax]` + `JG`).

Bisect gates are now in `cranelift_backend/src/lib.rs` and the binary builds:
`AIWN_LABELDEDUP=1` (enable the IC_LABEL dedup), `AIWN_NO_F64RAW=1` (disable
the F64 constant raw-type fix).  Next step is to exercise each combination
with `/tmp/opencode/timelog.sh /home/user/AIWN <tag>` and see which one gets
the title screen back.

Still to clean up before committing: the gates above, the `AIWN_CL_DBG` /
`AIWN_CL_DBG2` (`MIX`) / `AIWN_LBLDBG` / `AIWN_CL_DEBUG` instrumentation, and
the scratch file `uf1.HC` in the repo root.

## 2026-11-08 (2) — blast GUI regression root-caused: two backend bugs, fixed

The "blaze hangs in the GUI" open regression from the previous entry turned out
to be two independent Cranelift lowering bugs, plus the compile-blocker from
before:

1. **Duplicate `IC_LABEL` for one `CCodeMisc`** (the compile failure that made
   `#include "Community/blazeitfgt/zRun.HC"` abort with
   `Verifier(VerifierErrors([VerifierError { location: inst1195, context: Some("jump block6"), message: "a terminator instruction was encountered before the end of block4" }]))`).
   `PrsSwitch` (`c/parser.c:4256`) only *warns* on a repeated `default:` and
   then emits a second `IC_LABEL` sharing `lb_dft`; blaze's
   `PlayfieldInput.HC` has two.  Stock's `ic_label` is
   `rpn->code_misc->addr = bin + code_off` — an unconditional overwrite, so the
   **last** occurrence is the address every jump resolves to.  The backend now
   pre-scans `label_last` and only *places* a label block at its last
   occurrence; earlier ones are fall-through markers.  (Also fixed on the way:
   an `IC_BOUNDED_SWITCH` with no `default:` no longer parks the builder inside
   its own trap block, and the F64-constant raw-type fix lost its
   `AIWN_NO_F64RAW` gate.)

2. **Compound assignment with an F64 operand stored the double's bits.**
   `binop_bits()` — the `*_EQ` path — always ended in `from_f64()`
   (`bitcast i64<-f64`), so `I64 m[16]; m[i] *= s;` wrote `0x4200000000000000`
   instead of `8589934592` (stock: `2.5*2^32 = 8589934592`).  New
   `Backend::box_float(v, dest_raw)` converts (`fcvt_to_sint/uint_sat`) when the
   destination is an integer and bitcasts only when it really is an F64.
   `Src/GrMath.HC`'s `Mat4x4Scale` (`m[i]*=s`) and `Mat4x4MulMat4x4Equ` are
   the only producers of `dc->r`, so every HCRT2 4x4 matrix held raw doubles:
   the BlazeItFgt title screen turned `lines[i].y = -25` into
   `y = -1032847360` and `Line()` (`Src/GrMath.HC`) then walked a
   1.4-billion-pixel "line" — which is the "hang" that looked like a game-loop
   spin in gdb.

Diagnosis worth repeating: `AIWN_CL_DEBUG=1` logs
`FUNC 'name' at 0xADDR size N aot=0 nodes=N lines=A..B` per JIT compile, and
runtime JIT compiles all have an empty name (they go through the **Src**
compiler's `__HC_Compile`), so the `lines=` span plus `WhichFun()` in gdb is
what identifies the looping function.  Objdump of a `dump binary memory` of
the AOT region (`Line()`, `GrLine3F()`, `DrawLines()`, `GrPlot3F()`) proved the
lowering correct and pointed at the *inputs*; an instrumented copy of the game
(`blazep/`, copies of `Draw.HC`/`TitleDraw.HC` with prints in `GrLine3F`,
`DrawLines`, `DrawLogo`) then showed `GL 0 -1032847360 0 …` — garbage straight
out of `dc->transform` — and a 12-line test (`m0*=2.0`, `m[i]=m[i]*2.0`,
`m[i]=7.5`) isolated it to exactly the compound-assign bitcast.

Verification after both fixes (rebootstrap `Errs:0 Warns:1711 Code:2BB5F8`):

- behaviour suite `tests/run.sh`: **pass=28 fail=1**
  (the intentional `Caller()` depth difference).
- A/B of the new tests against stock (`/tmp/opencode/abtest.sh`): `mixeq.HC`
  (the `*=` repro), `glrepro.HC`, `matform.HC`, `aotmath.HC`, `dfttest.HC`,
  `ninetest.HC` — 0 diff lines; `linetest.HC` only the known `PrintWarn` frame.
- GUI (Xvfb + xdotool, `blazedrv.sh`): BlazeItFgt **title screen at t=5 s**
  (stock t=6 s; 14774-byte screenshot vs stock's 14713); SPACE starts, WASD
  move, 1/2 switch weapons, firing animates (`blazeplay.sh`,
  `bp-p-started.png` / `bp-p-moved.png`).  The residual 9446-px (0.74 %)
  difference vs stock is confined to the twinkling wireframe logo lines, which
  move with `title_t` — animation phase, not a rendering difference.
- **Demo/Games**: all 31 files in both builds, 0 compile errors
  (`demogames.sh`); total pixel difference 220 736 / 38 727 680 (**0.57 %`,
  `dgcmp3.sh`, header clock cropped).  Every game with a large difference is
  one whose content is `Rand`/`RandU16` generated (CharDemo 100 865 px, Talons,
  BomberGolf, BlackDiamond, BattleLines …) — `vdiff-CharDemo.png` /
  `vdiff-Talons.png` show the differences confined to the generated terrain
  with the window chrome identical; the deterministic demos (Rocket, Maze,
  Digits, TicTacToe, CircleTrace …) match stock apart from the header clock.
  TOOM's in-level SIGSEGV was the same matrix-corruption class and is covered.

All scratch instrumentation and gates were removed (`AIWN_CL_DBG`,
`AIWN_CL_DBG2`, `AIWN_LBLDBG`, `AIWN_LBLCTX`, `AIWN_LABELDEDUP`,
`AIWN_NO_F64RAW`); what remains in the tree is documented in CRANELIFT.md
"Debug knobs".  Scratch game copy `blazep/` and `zpatched.HC` were deleted.

## 2026-11-08 (3) — thread the caller's CHeapCtrl through CL_Compile / CL_CodeAlloc

`CL_Compile` already took a `CHeapCtrl *heap` argument and every caller
(`c/optpass.c`'s `OptPassFinal`, the bytecode path, `__HC_Compile`) already
passed one — the backend just ignored it: `compile_impl` dropped it on the floor
(`_heap: *mut CHeap`) and `CL_CodeAlloc(int64_t sz)` unconditionally allocated
from `Fs->code_heap`.  The Src compiler's
`machine_code=__HC_Compile(acc,&idx,aiwnios_dbg_info,Fs->code_heap)`
(`Src/AIWNIOS_CodeGen.HC`) therefore had no effect on the code blob, and
every runtime JIT compile went to the global `Fs->code_heap` rather than the
task's own.

Changes:

- `CL_CodeAlloc(CHeapCtrl *heap, int64_t sz)` — `return A_CALLOC(sz, heap ?
  heap : Fs->code_heap)`.  NULL keeps the boot/AOT path (which never had a
  heap) working unchanged.
- `compile_impl(..., heap)` now passes `heap` to `CL_CodeAlloc`, and
  `CL_Compile`'s parameter is no longer named `_heap`.
- `CL_MakeFFIThunk(heap, fptr, arity)` / `make_ffi_thunk_impl(heap, ...)` take
  the heap too, so C-import thunks land in the caller's heap as well;
  `GenFFIBinding`/`GenFFIBindingNaked` gained a leading `CHeapCtrl *heap`.
- The C frontend's three `Compile(ccmp, NULL, NULL, NULL)` sites
  (`c/parser.c`: `PrsI64`, `PrsF64`, `PrsDecl`'s local-function compile) and
  `BootAiwnios` (`c/main.c`) now pass `ccmp->final_hc`, which `CmpCtrlNew`
  initialises to `Fs->code_heap`.
- `__PrsBindCSymbol` stays on `Fs->code_heap` (passes `NULL`): it is only
  reached from `PrsAddSymbol{,Naked}` at boot, before any `CCmpCtrl` exists.
- `c/aiwn_lexparser.h` needed `typedef struct CHeapCtrl CHeapCtrl;` — the
  header only ever used the `struct CHeapCtrl *` form, so the bare typedef was
  an unknown type at the `GenFFIBinding` declarations.

Verified: `./aiwnios -b` → `Errs:0 Warns:1711 Code:2BB5F8`, 0 `CL compile
failed` lines; behaviour suite `pass=28 fail=1` (unchanged); BlazeItFgt title
screen still at t=5 s in the GUI drive (`blazedrv.sh /home/user/AIWN heap1 120`);
`-c` smoke test of default args and `m[0] *= 2.5` (→ 10737418240) matches stock.

## 2026-11-09 (4) — TempleCraft: stop rejecting assignments to non-lvalues

`./aiwnios -c Community/TempleCraft/TempleCraft.HC` died with

```
cranelift backend: assignment to non-lvalue in  (node type 36, raw 7,
                      line 1201, addr_of_prev=true)
```

`node type 36` is `IC_AND_AND`, `line 1201` is
`if(j==hy-1&& i =hx && human.pos.x % 1 < 0.5)`.  Because `=` is
right-associative and `&&` binds tighter than `=`, that is
`(j==hy-1 && i) = hx` — an assignment whose *target* is an `&&` rvalue.
Our `IC_EQ … IC_MOD_EQ` arm demanded `lhs.addr` and aborted the whole compile.

Stock does not care.  `ic_eq` (`/home/user/devel/stock-aiwnios/c/
x86_64_backend.c:4740`) ends in `__OptPassFinal(next)` followed by
`ICMov(&next->res, &next2->res)` — for a register destination that is a move
nobody reads, so the "store" is discarded — and `__SexyAssignOp`'s `default:`
(`:2632`) does the same after computing `lhs op rhs`.  The expression's value
is the computed result either way.

So the backend now: if `lhs.addr.is_none()` but the value exists, skip the
store and push the result (RHS for `IC_EQ`, `lhs op rhs` for the compound
ops).  The error stays for "no address *and* no value", which really is a
broken IR.

**Diagnosis recipe worth keeping:** a 12-line repro
(`/tmp/opencode/aa4.HC`) reduced it to one statement, and
`AIWN_DUMP_IR=1 AIWN_DUMP_IR_FN='*'` printed the failing function's IR:

```
FN[]:SEQ: 5[L…] 9 18 18 22 57(…) 36 22 57(…) 39 19 57(1) 22 57(…) 22 57(…) 22 69(-16) 75 69(-16) 76
= I64i
  = I64i
    DEREF I64i / I64:139631083242336        <- inner assign target is the &&
    && I64i                                 <- IC_AND_AND
      DEREF I64i / I64:…242208
      == I64i
        - I64i { I64:1 , DEREF I64i / I64:…239776 }
        DEREF I64i / I64:…242208
  DEREF I64i / FRAME(-16)                   <- *pr
```

`SEQ` is printed in **reverse** execution order (the IR list is built
head-first), so read it right-to-left.  Opcode numbers come from the `IC_*`
constants in `cranelift_backend/src/lib.rs` (18=`IC_EQ`, 22=`IC_DEREF`,
36=`IC_AND_AND`, 39=`IC_EQ_EQ`, 57=`IC_I64`, 69=`IC_BASE_PTR`,
76=`__IC_SET_FRAME_SIZE`) — *not* from `Src/KernelA.HH`.

Verified: repro prints `calling / j=1 r=3 / done` (the `&&`-target assignment
is a no-op, `r` gets the RHS); `./aiwnios -b` → `Errs:0 Warns:1711
Code:2BB5F8 Size:2FFC6A` with 0 `CL compile failed` and the *same* `Code:`
size as before the change (no HCRT2 source uses the construct); behaviour
suite `pass=28 fail=1` (the intentional `Caller()` depth difference);
`Community/TempleCraft/TempleCraft.HC` compiles and runs in `-c` mode.

## 2026-11-09 (5) — bootstrap now runs under `-db` (fault handler)

`aiwnios -b` died *silently* while reworking the C symbol table: the build
stopped after the `ERROR: File not found: "T:/Headers.HH"` line with no `Errs:`
summary and no indication of why.  Running it by hand as `./aiwnios -db` showed
`Aborted (core dumped)`, and gdb pinned the fault at
`Misc_Caller+33: mov 0x8(%rax),%rax` (`asm/miscX86.s` — the frame-chain walk
behind HolyC's `Caller(n)`), reached from AOT code at `0x40048439`.

`CMakeLists.txt` now builds the bootstrap target as `aiwnios -db` so a crash
shows up as `Aborted (core dumped)` in the build log instead of a silent
early exit.  Gated by the new `AIWN_BOOT_DEBUG` option (default ON);
`-DAIWN_BOOT_DEBUG=OFF` restores the plain `-b`.

## 2026-11-09 (6) — `--verify-code` turns the Cranelift verifier on (off by default)

`compile_impl` and `make_ffi_thunk_impl` both build a Cranelift ISA, and
neither touched `enable_verifier` — it was on by default, which is real time
spent on code that already works.  It is now explicitly
`.set("enable_verifier", "false")` unless asked for.

- New `arg_lit` `-V` / `--verify-code` in `c/main.c`, applied at startup via
  the new `CL_SetVerifyCode(int)` (`c/cl_bridge.h`), which flips an
  `AtomicU8` in Rust that both ISA builders read.
- `AIWN_VERIFY_CODE=1` in the environment forces it on regardless of the
  command line, so a hand-typed invocation still gets verified -- that is what
  the dev harnesses should use.
- `AIWN_CL_DEBUG=1`'s `FUNC …` line now ends with `verify=0|1`, which is how
  the setting is observed.

Measured on a full `./aiwnios -db`: default **3367 ms**, verifier forced on
**3820 ms** (~13%), both `Errs:0 Warns:1711 Code:2BB5F8` and **0 verifier
errors** -- so the whole AOT module verifies clean when asked.

## 2026-11-09 (7) — the C symbol table is now a hashbrown index over a flat arena

`c/hash.c`'s `CHashTable` was a fixed `CHash **body` bucket array of
`next`-linked, separately malloc'd `CHash` nodes: every `HashFind` walked a
bucket chain of `strcmp()`s over pointer-chased nodes.  It is replaced by
`cranelift_backend/src/hash.rs`, and the C struct is now an opaque handle.

Instrumenting the old table first, over a full `./aiwnios -b`:

    find_calls=4525447  hits=3507099  misses=1018348  adds=6113
    max_inst_requested=2   inst_with_multimask=1
    max_entries_sharing_a_name=11   max_chain_per_name_bit=8
    multimask_order_conflicts=0    tables=1    HashRemDel_calls=0

Lookups outnumber inserts 740:1, so the read path is what got rebuilt:

- `hashbrown::HashMap<Box<[u8]>, Slot>` — one SwissTable probe replaces the
  bucket walk.  Owned keys, so nothing can dangle behind a freed entry.
- `Slot` is `[u32; 11]`: 44 bytes, one cache line, **inline in the bucket**.
  `head[i]` is the arena index+1 of the newest entry carrying HTT bit `i`
  (0 = none).  11 is exactly the number of HTT_ bits the C `type` field can
  hold, so the array is indexed straight off `trailing_zeros(type)` with no
  lookup table, and an `inst == 1` lookup needs no chain walk at all.
- `Arena` is the Apter-tree half: one flat, append-only `Vec<Ent>` per task,
  with chains as **u32 indices into it** rather than pointers.  A chain walk
  streams contiguous 16-byte records, and because the Vec is append-only the
  index *is* the insertion order — "newest first" is a plain integer compare.
  Arenas are per-task (the user's preferred split) so a task's entries are
  reclaimed together, while table nodes are `Box`ed so `HashTableChain` stays
  an O(1) store and `parent` links never move.

Two decisions worth recording:

- The HolyC and C hash tables are **different worlds** — C's `Fs` is an
  extern `CTask *` thread-local while HolyC's is `gs:0x80`, and HolyC has its
  own `HashFind`/`HashAdd`/`HashTableNew` (`Src/KHashA.HC`, `Src/KHashB.HC`)
  with its own HTt_ numbering.  Nothing in this change is visible to HolyC,
  which is what let the C struct become opaque at all.
- `HashAdd` pushes one `Ent` per set HTT bit (so *any* single-bit mask query
  finds the entry in one hop) and therefore owns several records per CHash;
  `owner` packs a 1-bit "primary" flag marking the record for the entry's
  lowest bit, which is the one `HashTableForEach` reports.  The old bucket
  table held each CHash exactly once and `ImportSymbolsToHolyC` depends on
  that — visiting twice silently bound the wrong `exe_addr`.

Verification (differential checksum against the old implementation over every
`HashFind`/`HashSingleTableFind`/`HashAdd` call): **all 1186 checkpoints
matched** through call 4,857,856, i.e. the new table returns byte-identical
answers.  Bootstrap `Errs:0 Warns:1711 Code:2BB5F8`, behaviour suite
`pass=28 fail=1` (the one pre-existing `Caller()` backchain-depth difference
in `t02_f64.HC`).

Interleaved A/B, 6 rounds each, *both* sides with mimalloc, so the only
variable is the table:

    NEW table  3181 ms avg (min 3077, max 3398)   6/6 clean
    OLD table  3260 ms avg (min 3212, max 3336)   6/6 clean
    => new table is 2.4% faster

### The crash that took most of the debugging

The first working version aborted in `Misc_Caller+33` — the rbp-chain walk
behind HolyC's `Caller(n)`.  `find` was *not* wrong (a provably-correct
linear-scan bisect crashed identically).  Dumping the chain from the fault
handler showed it dying one hop past a return address that resolved to
`HashTableForEach`: **the new Rust frame had no frame pointer.**

C is built with `-fno-omit-frame-pointer` (`c/CMakeLists.txt`) precisely so
`Caller()` works, and `compile_impl` was already setting
`preserve_frame_pointers`.  The two gaps were `make_ffi_thunk_impl` and the
Rust crate itself — `STK_*` wrappers in `c/main.c` are *tail calls*
(`jmp Misc_Caller`) that never touch rbp, so the FFI thunk is the only frame
that can carry the chain across the C/HolyC boundary.  Fixed by
`-C force-frame-pointers=yes` in `cranelift_backend/.cargo/config.toml` and
`preserve_frame_pointers` on the thunk.

A second, self-inflicted bug worth naming: the `HashTableForEach` callback
runs `ImportSymbolsCB` (`Src/FULL_PACKAGE.HC:271`), which *overwrites*
`exe_addr`/`data_addr` on every visit, and iterating the arena oldest-first
instead of the old bucket order (newest-first) reverses which of a name's
`HTT_FUN`/`HTT_EXPORT_SYS_SYM` entries wins.  `for_each` now iterates
newest-first to match.

## 2026-11-19 — rewrite the C hash table around the swisstable itself

The previous `hash.rs` emulated c/hash.c's `CHash **body[]` bucket array down
to the last detail: a per-task arena of u32-index-linked records, a 44-byte
`head[11]` slot per name, a k-way merge for multi-bit masks, a packed
"primary" bit so `HashTableForEach` would not report an entry twice, a magic
number and a global arena registry.  All of that existed only to preserve a C
interface that nothing outside the C frontend can see.  Since C's `CHashTable`
and HolyC's (`Src/KHashA.HC`, `gs:0x80`) are completely separate entities, the
C interface was free to change; it did.

New shape, in `cranelift_backend/src/hash.rs` (now 369 lines instead of 648):

- One `hashbrown::HashMap<Box<[u8]>, Entries, FxBuildHasher>` per table.  No
  arena, no per-type heads, no chains, no k-way merge.
- `Entries` is a 16-byte tagged value: a single entry (pointer + cached HTT_
  bits) inline, promoted to a `Box<Vec>` only when a second entry with the
  same name appears (11 entries was the measured maximum).  A hit never
  dereferences the `CHash` — the type test uses the cached bits.
- The only post-insert mutations of HTT_ bits in C are the two resolve loops
  that set an import to `HTT_INVALID`.  They now call the new `HashRemove`
  instead, so the cache cannot go stale.  All other mutations are HTF_ flag
  changes, which masks never query.
- C shrank too: `CHash` lost `next` (the `!bungis->base.next` test in
  `PrsClass` was replaced by its existing local `add` flag), `HashTableNew`
  lost its unused size/task arguments, and the unused `HashStr`, `HashRemDel`,
  `HashTableDel` and `HashDel` were removed along with `c/hash.c`.

Measurement.  Bootstrap wall time is a bad instrument — hash lookups are only
~3% of it — so `cargo test --release --lib -- --nocapture` now runs a direct
5M-lookup microbenchmark in the crate:

    original (arena + head[11]):  11.82 ns/op   (12.12 11.50 11.30 12.76 11.40)
    this version:                 11.02 ns/op   (10.86 10.96 11.15 11.13 10.99)
                                  => ~6.8% faster, 5 interleaved pairs

The earlier "simple Vec" step measured ~11.3 ns/op; the win over that comes
from the inline type cache (no CHash dereference) and FxHash.  Absolute numbers
swing with machine load, which is why only interleaved pairs are quoted.

Interleaved bootstrap A/B, 6 rounds each: 3146 ms vs 3151 ms (parity, 0.2%
faster).  Verification: `Errs:0 Warns:1711 Code:2BB5F8`, `-db` clean, suite
`pass=28 fail=1` (the unchanged `Caller()` backchain-depth difference), HolyC
smoke `alpha/beta/sum=100/done`.

Two traps worth recording, both found the hard way:
- Borrowing the C `A_STRDUP` buffers as zero-copy keys was *slower* than
  copying each name into a `Box<[u8]>`: the buffers are scattered, so hashing
  and equality chase pointers.  Inline owned keys win despite 6113 copies.
- Adding `"rlib"` to `crate-type` so an integration test could import the
  crate made the full binary ~5% slower (CMake links a different LTO
  artifact).  The benchmark therefore lives in `#[cfg(test)]` inside
  `hash.rs`, and the crate stays `staticlib`-only.

## 2026-11-19 (next objective, scratchpad) — make the frontends as fast as the backend

Objective: Aiwnios is a *twofold* compiler.  The C/ bootstrap compiler handles
only the subset of HolyC needed to hot-compile the "real" compiler in `Src/`,
which then compiles the bootstrap HCRT.  That structure is fine.  What is not
fine is that **both frontends are slow** and dominate build time, while the
Cranelift backend is fast.  The compiler internals (including CRPN, which is
not a stock TempleOS construct at all) may be rewritten freely; the **HolyC
application interface must not change** — in particular the HolyC-side CHash
etc. in `Src/KernelA.HH` are a different world from `c/aiwn_hash.h` and must
keep their layout and semantics.

Sub-goals, to be ticked off as evidence accumulates:
- [ ] measure where the bulk of bootstrap time actually goes (frontend vs
      backend vs I/O) with a repeatable harness;
- [ ] cross-reference stock TempleOS (`/tmp/opencode/templeos`, shallow clone)
      to pin down the exact application-visible ABI that must be preserved;
- [ ] decide whether to replace CRPN and/or merge the two frontends;
- [ ] rel32 `call_indirect` -> real relative calls (code heap is [0,2GiB));
- [ ] Fs/Gs accesses in HolyC -> direct `%fs:offset` / `%gs:offset`;
- [ ] make `ireg_addr`/`freg_addr` meaningful again / leave regalloc to Cranelift;
- [ ] keep the project x86-only but pluggable (drop WASM bytecode leftovers).

Research is being done in parallel with subagents; their findings will be
folded into this scratchpad.  Nothing here is a decision yet.

### First profile (gdb stack sampling, 30 samples)

A crude but repeatable sampler lives at `/tmp/opencode/sample.sh` (starts
`./aiwnios -b` under gdb with SIGSTOP passed through, interrupts at staggered
times, aggregates frames).  313 frames from 30 runs:

    cranelift_backend 17   CL_Compile 16   cranelift_codegen 15
    Compile 15   OptPassFinal 14
    PrsDecl 12   PrsArray 9   _PrsStmt 7   PrsI64 7   PrsStmt 4
    __AIWNIOS_MAlloc 4   __AIWNIOS_CAlloc 4   MemPagTaskAlloc 4

The parser family is ~13% of samples and the backend ~15%; `Compile`+
`OptPassFinal` another ~9%.  Sampling misses the (large) load/link time, so
this is a lower bound on compiler time.  The parser hot spots are all in the
C bootstrap frontend's `Prs*` family, which confirms that repeated parsing /
IR construction is the first place to look.  `HashFind` itself is ~1% here,
consistent with the previous objective's microbenchmark (hash is not the
bottleneck in wall-clock terms).

### Timing split (repeatable, no code changes)

    full  ./aiwnios -b                       ~3070 ms
    tiny  ./aiwnios -c tiny.HC                ~144 ms
    AIWN_BOOT_OVERRIDE='extern U0 ExitI64i(i); "x\n";' -b   ~140 ms

So roughly **2930 ms of the 3 s bootstrap is actual compilation** of
`Src/FULL_PACKAGE.HC` and the `Src/*.HC` files it pulls in; process startup,
runtime init and code load are only ~140 ms.  This is the number a frontend
rewrite has to attack.  Reusable A/B/scripting lives in `/tmp/opencode/`.

### Workload size

Transitive `#include` closure of `Src/FULL_PACKAGE.HC`: **176 files, 75 906
lines** compiled in ~2.9 s (~26 k lines/s).  `AIWN_CL_DEBUG=1` logs 27 609
`FUNC` compiles, of which 26 847 have an empty name (generated thunks/AOT
stubs) and 736 are named functions, most compiled **twice** (once by the C
bootstrap frontend, once by the HolyC compiler).  That duplication is the
obvious first target for a rewrite: the two frontends parse essentially the
same source twice to emit the same IR.

### Real CPU profile (`perf`, after installing `perf` via pacman and setting
`kernel.perf_event_paranoid=0`)

`perf record -F 199 -g -- ./aiwnios -b` (657 samples) gives a much sharper
picture than gdb sampling.  Cumulative (children) costs:

    46.3%  CL_Compile
    38.9%    cranelift_backend::compile_impl
    26.3%      X64Backend::compile_function
    22.3%  __AIWNIOS_MAlloc        (much of it kernel page faults: 23.1%)
    78%    JIT code executing (no symbols: this is the HolyC compiler itself)

Flat self-cost leaders:

     5.0%  regalloc2 Env::init
     3.0%  clear_page_erms (kernel)
     2.2%  do_anonymous_page (kernel)
     1.8%  cranelift opts InstDataEtorIter
     1.4%  cranelift egraph elaborate
     1.3%  __AIWNIOS_MAlloc
     1.1%  hashbrown map lookup (our new table)
     0.8%  HashFind
     0.6%  STK_StrCmp

**This contradicts the premise that only the frontends are slow for build
time.**  Cranelift *compiling* the 27 609 functions is ~46% of bootstrap CPU;
the frontends' own self-cost is small, though the JIT code (the HolyC
compiler) that Cranelift generated accounts for most of the remaining time.
Frontend work should therefore aim to **reduce the amount of compilation**
(duplicate parses, redundant functions, needless recompiles), not just make
each parse faster.  This is scratchpad evidence, not yet a decision.

### Subagent research consolidated (2026-11-19)

Four parallel research agents mapped the two frontends, the stock TempleOS ABI
and the backend call/TLS paths.  Key findings, with file:line evidence in the
agents' reports:

**Application ABI that must be frozen** (stock `Kernel/KernelA.HH`, Aiwnios
`Src/KernelA.HH`): `CHash`, `CHashTable`, `CHashGeneric`, `CHashClass`,
`CHashFun`, `CHashGlblVar`, `CHashDefineStr`, `CMemberLst`, `CMemberLstMeta`
field names/order/types; all `HTT_*`/`HTF_*` bit values (`HTT_FUN=0x40`);
`Fs->hash_table`; `CDbgInfo.body[]` (Aiwnios stride is 8, stock 4); and the
`CmpCtrlNew`/`Lex`/`HashFind`/`ExePrint`/`Cmp` signatures.  Apps that directly
walk these: `Demo/DolDoc/UnusedDefine.HC`, `Apps/Budget/*`, `Demo/ClassMeta.HC`,
`Apps/Psalmody/JukePuppet.HC`.  **No app touches the IR node** — `CRPN`,
`CIntermediateCode`, `CCodeMisc`, `CCmpCtrl`'s C twin are compiler-internal and
safe to rewrite wholesale.  Aiwnios already diverges from stock in
`CDbgInfo.body`, `CHashSrcSym.import_nameim`, `CTask.context_save_area[256]`,
`CPrsStk` extras and `#define Bool U64` — those divergences are now part of the
local ABI.

**Frontend hot spots.**  **[STALE]** line numbers below predate the parser
refactors that folded `ICFwd`'s cases, removed `IsFunArg`/`OptPassRegAlloc`'s
no-op switches and deduped the HolyC `#if` skips — the *findings* still hold but
the cited offsets no longer match.  C frontend: one full `Compile`/JIT per top-level
statement (`c/main.c:1564-65`) and per `#if` (`c/lex.c:645-662`); dead RPN
navigation caches (`ICFwd`, `tree1/tree2`: `c/parser.c:212-217,508-517,5147`),
fixpoint const-fold (`optpass.c:1050-51`), quadratic regalloc scan
(`optpass.c:1103-08`), linear `code_misc` scans, `PrsTry` leaking two miscs per
statement (`parser.c:4430-33`).  HolyC frontend: every AOT global initializer
compiled at least twice (`PrsVar.HC:45,55-77`), one machine fragment per AOT
statement (`CMain.HC:156`), `HashStr` DJB2 recomputed 4x per identifier through
the table chain (`KHashA.HC:2-8,10-29`), `AiwniosCompile` O(N) rescans and an
O(instructions x locals) nested loop (`AIWNIOS_CodeGen.HC:804-812`), and
`DbgInfoWrite` walking the whole table twice (`:1663-68`).

**Backend calls/TLS.**  Every generated call goes through `call_indirect`
(`lib.rs:686-690`); only the FFI thunk trampoline emits a real `E8 rel32`
(`:2614-2627`).  C callees and helpers live at `0x55...` (out of rel32 range
from the low-2GiB code heap); only code-heap targets qualify.  `call` with an
`ExtFuncData { colocated: true }` FuncRef is the public route to a direct `E8`,
but its `Reloc::X86CallPCRel4` is currently rejected by the reloc loop
(`:2233-2251`).  No `MachSink`/`lower_instance` exists in Cranelift 0.136.5.
Fs/Gs: `FS_OFF=0xF0`, `GS_OFF=0xF8` (`c/multic.c:131-134`) — note CRANELIFT's
"gs:0x80" note was wrong; 0x80 is a Windows TIB field.  `CL_FsLoad/CL_GsLoad`
are naked 2-instruction asm helpers (`:403-417`).  `ireg_addr`/`freg_addr`
(`:482-503`) still map to stack slots and would need an lvalue protocol change
to become SSA variables — better left to Cranelift's allocator.

### Fix: reuse Cranelift scratch objects (10.1% faster)

User observation: `compile_impl` called `Context::new()`,
`FunctionBuilderContext::new()`, `ControlPlane::default()` and rebuilt the ISA
and settings **for every one of 27 609 functions**.  Cranelift documents these
as reusable.  Added a per-thread `ReuseState` holding all four, a `reuse_state()`
accessor with a busy-flag guard against reentry, `ctx.clear()` per function and
an ISA cache keyed by the `--verify-code` bit.  `cranelift-control` added as a
direct dependency for `ControlPlane`.

Interleaved A/B, 6 rounds: **2950 ms vs 3281 ms = 10.1% faster**.  perf's
`CL_Compile` share fell 46.3% -> 41.6%.  Bootstrap `Errs:0 Warns:1711
Code:2BB5F8`, `-b`/`-db`, suite `pass=28 fail=1`, `AIWN_VERIFY_CODE=1` clean.

### Direct rel32 calls for code-heap targets (subobjective)

Research established that all calls went through `call_indirect` (`FF /2`)
and that only code-heap addresses (mapped with `MAP_32BIT`, hence < 2 GiB) are
within rel32 range — host C functions/helpers at `0x55...` are not.

Implemented in `lib.rs`:
- `Val` carries `known_addr`, set where the JIT emits `iconst(f)` for an
  `IC_GLOBAL` function (`!be.is_aot`);
- `Backend::call_known()` creates an `ExtFuncData { colocated: true }` FuncRef
  and emits `b.ins().call(fref, ...)`, recording name -> absolute address;
  it falls back to `call_indirect` for addresses >= 2 GiB;
- the reloc loop handles `Reloc::X86CallPCRel4` with `disp = S + A - P`
  (Cranelift's addend is -4), so no Cranelift fork or machine sink is needed.

Verification, with `AIWN_CL_DEBUG=1`: **4597 direct call sites, opcode histogram
100% `0xe8`**, displacements pointing into the low code heap, e.g.
`off=17 opcode=0xe8 disp=-789 target=0x402b89e0 at=0x402b8cf1` (end of the 5-byte
instruction + disp == target).  Bootstrap `Errs:0 Warns:1711 Code:2BB5F8`,
suite `pass=28 fail=1`, HolyC smoke OK.  Interleaved A/B: 2998 ms vs 3021 ms
(0.8% faster) — the win is architectural, not dramatic wall-clock, because
most bootstrap calls were already predicted well.

### Next iteration: inline Fs/Gs (no trampoline calls)

Current state uses per-function code-heap trampolines (`mov rax, gs:[off]; ret`)
called via `E8`.  Correct (717 sites emitted, suite passes) but wasteful: it
adds a call and ~12 KB of trampoline bytes to the AOT blob.  User direction:
**inline** the access instead and hoist all byte emission into one clearly
marked subsection of lib.rs next to the existing PAUSE (`IC_RAW_BYTES`)
accommodation.  Cranelift docs are being checked for an official inline-byte
mechanism; the fallback design is a "movabs placeholder":

  let v = b.ins().iconst(I64, unique_64bit_magic);   // 48 B8 <magic>, 10 bytes
  ... use v as the SSA result ...
  after compile: find 48 B8 <magic> in the emitted blob and overwrite those
  10 bytes with 65 48 8B 04 25 <off32>  (`mov rax, gs:[off]`).

The magic is unique per compile, the instruction encoding is forced by a
64-bit immediate, and the value is used so Cranelift cannot DCE it.  Patch
*all* matches (iconst may be rematerialised).  Direct E8 calls already are
inline; only their relocation patching needs to move into the same subsection.

### **[STALE]** Inlined Fs/Gs via a register-aware movabs placeholder

Cranelift 0.136.5 has no inline-asm (`InlineAsm`/`InstBuilder::asm` do not
exist) and no CLIF primitive reserving arbitrary bytes.  Direct calls are
already real `E8 rel32`.  For Fs/Gs the solution is in `x86_bytes.rs`:

- `fsgs_load()` reserves a `movabs <reg>, <unique magic>` (10 bytes) and keeps
  its SSA value as the result of the HolyC Fs/Gs access.  A magic with nonzero
  high 32 bits forces the `48/49 B8+r imm64` encoding.
- After linking, `patch_fsgs()` finds every such movabs (accepting any
  allocator-chosen register, REX.B/REX.W) and overwrites the 10 bytes with
  `mov <same reg>, gs:[off]` (9 bytes) + a trailing nop.  717 sites patched;
  verified bytes e.g. `65 48 8b 0c 25 f0 00 00 00 90` (`mov rcx, gs:[0xF0]`).
- **Gotcha:** a plain `iconst` magic is folded by ISLE lowering into the
  following member-offset `iadd` (`magic + 24`), so the placeholder vanishes
  and the magic is used as a pointer (gdb showed `rax=0x4141414100000070`,
  SIGSEGV).  A plain store/load round-trip is defeated by store-to-load
  forwarding.  The fix is a non-foldable `atomic_rmw(Or, slot, 0)` returning
  the old value; the member offset then stays a separate runtime `iadd`.
  Cost: ~1% slower than the trampoline version, but truly inline.

**[STALE]** All byte emission/patching now lives in `cranelift_backend/src/x86_bytes.rs`
(next to the PAUSE accommodation in lib.rs) — that module was deleted; see the
vendored fork's `asm_bytes` and `Context::finalize_relocs()` instead: `patch_call_rel32` verifies the
opcode is `0xE8` before writing, and `patch_fsgs` errors if a placeholder was
not emitted.  Bootstrap `Errs:0 Warns:1711 Code:2C14E8` (`-b`, `-db`, verifier
on), suite `pass=28 fail=1`, HolyC smoke OK.

### HolyC-side hash lookup: hash once per identifier

`Src/KHashA.HC` `HashFind` recursed through the chain
(`hash_table_lst -> local -> glbl -> Fs->hash_table`) and recomputed DJB2
`HashStr(needle)` at each level.  Now the hash is computed once and the chain
is walked iteratively with `table->next`, preserving newest-first order and
the `inst` counter across tables.  `HashSingleTableFind` is unchanged.

**Compiler gotcha found the hard way:** replacing the original function's
`goto pass; return ret;` with early `return` statements inside the loop made
the C bootstrap frontend generate bad code (`ERROR: Undefined identifier at
TARGET_X86` and an abort).  Keeping the original `ret`/`goto pass` shape fixed
it.  The C frontend's backend does not reliably handle early returns from
inside loops -- worth remembering for any HolyC compiler rewrite.

Interleaved A/B 6 rounds: 3050 vs 3049 ms -- no wall-clock gain (this hash is
not a bootstrap bottleneck).  Bootstrap `Errs:0 Warns:1711 Code:2C14D8`,
suite `pass=28 fail=1`.  Kept because it removes redundant work and proves
HolyC-side compiler changes are testable through the two-stage bootstrap.

### Cumulative progress this objective (scratchpad)

Committed so far, each individually verified with interleaved A/B and suite:

| commit | change | bootstrap delta |
|---|---|---|
| `645cb9d` | reuse Cranelift Context/FBContext/ControlPlane/ISA | **-10.1%** |
| `f78eab5` | inline E8 rel32 calls for code-heap targets | -0.8% |
| `f9b76d9` | inline Fs/Gs via movabs placeholder | +1.1% (correctness/architecture) |
| `aff4354` | PrsTry lazy labels + cached env flags (Rust) | -0.8% |
| `a5497a1` | HolyC HashFind hashes once | ~0% |
| `abcc7a8` | cached C-side getenv | -0.8% |
| `4168e93` | OptPassRegAlloc O(1) member lookup | -0.8% |
| `bf4c33f` | skip JIT for IR-empty bootstrap statements | -1.5% |
| `596f9dc` | 257-page allocator lunk + OOM lock-bit fix | **-15.2%** |
| `cb1c371` | two pre-reserved slabs (code MAP_32BIT RWX / data RW) | **-18.0%** |
| `d1d9c21` | mimalloc as Rust global allocator | ~0% |

Net: roughly **35-40% faster bootstrap** than at the start of the objective
(3270 ms -> ~2090 ms, ~36%), with all HolyC application-visible ABI untouched (see
the frozen-ABI list above).  The allocator work eliminated page faults from
the perf profile entirely (`clear_page_erms`/`do_anonymous_page` no longer
appear above 0.5%).  The two-slab design reserves one 128 MiB MAP_32BIT RWX
region and one 512 MiB RW region lazily, carves power-of-two page runs with
buddy coalescing, and keeps the old mmap/calloc path as a fallback for other
platforms and oversized requests.  Next candidates: the dead
`ICFwd`/`ICArgN` caches (risky -- passes mutate IR in place), the HolyC
`AiwniosCompile` O(n x locals) offset loop, and reducing duplicate compiles.

### Negative results (documented so they are not retried blindly)

- **ICFwd generation cache**: adding `ic_fwd_gen` + caching in `ICFwd`
  (invalidated by a counter bumped in `QueIns`/`QueRem`) passed bootstrap and
  suite but was **1.2% slower** in 8 interleaved pairs.  The gen check and
  cache writes cost more than the walk; in-place `type`/`length` mutations
  also do not bump the counter, so the design was not fully sound.  Reverted.
- **CRPN free list** (`ICNew`/`ICFreeTo` with a per-code-context LIFO list):
  even without zeroing recycled nodes, Cranelift panicked in
  `alias_analysis.rs` -- `ICFree`'d nodes are still referenced by other IR
  fields (`tree1`, `code_misc*`, `res`), so recycling them is unsafe.  A
  correct fix would require auditing every dangling reference; reverted.
- **HolyC O(n x m) frame-offset map**: replacing the member scan with a
  direct `offset/8` map was neutral-to-slower and changed generated code size
  (`Code:2CB3D8`); `MemSetU64`'s third argument is an element count, not
  bytes, which caused a buffer overflow until replaced with an explicit loop.
  Reverted.
- **Data-heap `mmap` instead of `calloc`**: 21.9% **slower**; glibc's calloc
  handles the 1 MB regions better than a raw anonymous mmap here.  Reverted.

- **FFI thunk dedup cache**: caching CL_MakeFFIThunk by (fptr, arity) was
  neutral (-0.5% i.e. slightly slower).  Although 27k FUNC lines include
  many repeats, thunk compiles are too small to matter; reverted.

### Flat-IR design research (three subagents) + Stage 1

Three design agents delivered detailed plans (in conversation; key points
below).  Critical enabling facts:

- HolyC-side `CRPN` and C-side `CRPN` are **separate types**; no `__HC_*`
  bridge function takes a HolyC `CRPN*`, so they can be changed independently.
- Rust treats C `CRPN` as opaque (`*mut CRpn`) and only reads fields through
  `CL_*` accessors in `c/cl_bridge.c` — so the C IR layout can change without
  touching Rust.
- Stock TempleOS's `OptPass012` builds operand links via O(1) stack pops in
  ONE linear pass (`Compiler/OptPass012.HC:41-65,1267-1279`) and has **no
  `ICFwd` equivalent at all**.  Aiwnios's `ICFwd` arity-subtree walk is a
  self-inflicted O(n^2); the correct fix is persistent operand links (the
  HolyC side already has `t.arg1_tree`/`arg2_tree`; the C side's `tree1`/
  `tree2` caches are dead).
- Declared-dead C-side fields (res/tmp_res, changes_*, stuff_in_reg,
  ic_fwd, tree1/tree2) can be dropped.

**Stage 1 implemented and committed (`b6acf68`)**: HolyC-side CRPN bump arena
with stable pointers; 0.6% faster, suite clean.  Stages 2-3 (integer links,
iterative `ICFwd`, slim node) are deferred — estimated 0-2% each at
medium-high risk (200+ mechanical edit sites); only worthwhile if a larger
restructuring is attempted.

**Failed fast path**: emitting `xor eax,eax; ret` directly for IC_NOP-only
compiles (~5000 of 27k) crashed Cranelift in `remove_constant_phis`
("entry block unknown").  The NOP-only node still carries frame/reloc
semantics the backend relies on; reverted.

- **RET I64(const) fast-path extension**: attempting to bypass Cranelift for
  `[RET, I64(const), (SET_FRAME_SIZE)]` shapes produced broken code and the
  bootstrap was OOM-killed (the node's frame/reloc semantics are not trivial
  despite the tiny IR).  Only the single-IC_NOP fast path is safe; kept.

### JIT-symbolized profile (built /tmp/perf-<pid>.map from FUNC log)

Top HolyC-side self costs during bootstrap:
- `AOTStoreCodeU8` 6.42%, `FillInShortCalls` 3.96%, `HashFunSegFind` 3.31%,
  `LexGetChar` 2.45%, `AOTStoreCodeU64` 1.51%, `HashSingleTableFind` 1.32%.
- C frontend `ICFwd` is only **0.51%** self (ICArgN 0.25%) -- a full flat-IR
  rewrite aimed at it cannot yield more than ~1%.  The O(n^2) reputation is
  real in theory but not in this workload.

`AOTStoreCodeU8` walked the `CAOTBinBlk` linked list from the head for every
byte stored.  Cached the current block in `CAOTCtrl.last_bin` (Linux only
added trailing fields; CAOTCtrl is compiler-internal).  Interleaved A/B:
1807 vs 1812 ms (0.2% -- small because patch writes move rip backwards and
invalidate the cache often).  Kept as the structurally correct O(1) fix.

### Redirect: Cranelift-aligned IR instead of arena reuse

User direction: the small per-statement compiles come from `PrsI64()` and
similar helpers that call `Compile()` in BOTH frontends.  Chasing `ICFwd`
self-time (0.5%) misses the point: the right redesign is a flat IR that maps
1:1 to what Cranelift consumes, so the backend does a direct linear scan with
no `CL_Fwd`/arity reconstruction.  Arena/bump allocation of CRPN was tried
and is 11% slower (the long-lived bootstrap CCmpCtrl accumulates millions of
nodes) and was reverted.

Two research agents are now mapping (a) the exact per-node schema Cranelift
needs and a flat `IR_New/IR_Set/flatten` design, and (b) refactors of the hot
HolyC AOT-writer/lexer functions identified by the JIT-symbolized profile.

### Cranelift-aligned C IR design (research agent)

Exhaustive audit of every `CL_*` accessor used by Rust: the backend needs
only ~8 scalar fields per node plus a `CCodeMisc*`; ~20 declared accessors
are dead.  A minimal `IRNode` would be ~52 B vs ~240 B for CRPN.  The only
tree operations Rust does are three `CL_Fwd`/`CL_Arg` calls, all collapsible
into integer reads if C computes forward/operand links in ONE O(n) stack
pass at flatten time (stock TempleOS's `OptPass012` trick).

Recommended stages 1-2 only (derived flat array, then direct Rust reads):
expected -0.5% to -2%, with ~1M FFI accessor calls removed per bootstrap.
Stage 3 (200-site pass rewrite) is high-risk with the historical failures
(arena/free-list/gen-cache) and should only follow if Stage 2 shows a real
win.  Node schema, link algorithm, migration gates, and Rust pointer-identity
constraints are in the subagent report in conversation.

### HolyC hot-path refactor results (from JIT-symbolized profile)

- **B1 (dead FunSegCache timeout)**: `tS+8.0` -> `tS-8.0` in FunSeg.HC:
  2.2% faster, committed (`1bc5cf6`).
- **A1 (cache relocation target / drop per-function FillInShortCalls)**:
  neutral-to-slower (-0.6%), reverted.
- **A2 (bulk AOTStoreCodeBuf with MemCpy)**: neutral even with inlined
  MemCpy intrinsics (-0.1%), kept as the structurally correct writer
  (`6d960f0`).
- **A3 (cached block for AOTStore*At patch helpers)**: neutral/slower
  (-0.6%), reverted.
- **Cranelift memory intrinsics**: MemCpy/MemSet/MemCmp now lower to
  emit_small_memory_copy/memset/memory_compare (auto-fallback to libc for
  large sizes), with LibCall relocs patched via CL_LibCallAddr() (C bridge,
  no dlsym).  0.9% faster, committed (`d1d1e6c`), verifier clean.

The profile's biggest remaining costs are Cranelift compiling 22k functions
(~15-20%) and the HolyC compiler's AOT writer/lexer; micro-refactors of
individual hot functions have mostly been neutral.  A full flat-IR rewrite
is estimated at 0.5-2% by the research agents, not the multi-X% the premise
suggested.

### CRPN ELIMINATION — explicit imperative

The user has made the directive unambiguous: **CRPN will be replaced entirely**.
No flattener/adapter pass (that was tried at `6f626da` and immediately reverted
at `f384101`).  No preserving the Rust bridge or the C/HolyC traversal
interfaces for their own sake.  CIRNode must BECOME the IR — the C parser and
HolyC parser build it directly, the C opt passes and Rust backend consume it
directly, and the pointer-based circular queue is gone.  Only user-visible
HolyC semantics (Src/KernelA.HH CHash*/CTask etc.) are frozen.

Four mapping agents are cataloguing the exact rewrite surface in:
c/parser.c + c/lex.c, c/optpass.c, Src/*.HC, and cl_bridge + Rust backend.
The rewrite will be staged with `./aiwnios -b` Errs:0 Warns:1711 and suite
pass=28 fail=1 after each compilable step.

### Execution: three parallel CRPN-elimination agents

Launched three agents on DISJOINT file sets:
1. c/aiwn_lexparser.h + c/parser.c + c/lex.c + c/optpass.c -> CIR (c/cir.{h,c}
   already written: flat node array with integer prev/next/fwd/arg1/arg2/
   callee links).
2. Src/*.HC -> HolyC flat IR (CRPN:CQue replaced with index-based node;
   RPNDel/QueIns/ICNext/RPNArgN converted; HolyC syntax limits respected).
3. c/cl_bridge.{c,h} + cranelift_backend/src/lib.rs -> CLFlatNode array
   handed to Rust directly; per-node CL_* FFI calls removed; CCodeMisc*
   keys stay pointer-stable.

Each stage gated on `./aiwnios -b` Errs:0 Warns:1711, suite pass=28 fail=1,
and AIWN_VERIFY_CODE=1.  Baseline IR dump captured (1231 FN entries,
`s=45 fib=21`).

### HolyC CRPN field census (mapping agent findings)

Only 11 of 24 CRPN fields are genuine: type, ic_line, ic_flags, ic_class,
ic_dim, CICTreeLinks t, length, imm_i64, imm_f64, glbl_var, ic_data.
Vestigial and to be dropped: ic_fun, inc_amt, cls, misc, the 4 CBitSet*
fields, user_data/user_data2, visited/changed (the register allocator that
used them was deleted).  Src/OptPass.HC is NOT INCLUDED anywhere — its 59 CRPN
refs and 50 RPNDel calls are dead source.  RPNArgN, CompSetFlags, CompileNode,
FuncCall have no callers.  Node allocation already uses a bump arena
(RpnAlloc, PrsExp:34-67), not CAlloc.

Hazards for the rewrite: 12 RPNDel folds inside RPNAdd with AOT offset
fixups; `new` is unassigned in some AiwniosCompile switch arms (stale-node
behaviour at CodeGen:1328); COCPush/Pop MemCpy snapshots must become
{first,last,count} index triples; COCAppend prepends in reverse order.
C bridge needs NO change: 82 __HC_ICAdd_* builders return opaque U8* handles
consumed in only 4 places.

### Integration state (CRPN elimination, in progress)

Bridge+Rust agent finished: CLFlatNode/CLIrArray with one FFI call
CL_IrArrayBuild; zero per-node CL_* accessor calls remain in Rust; 20+ dead
CL_* removed.  Stage 1 verified on the pre-CIR tree (Errs:0 Warns:1711,
suite 28/1).  C and HolyC agents still editing (parser.c mtime active).
Current combined tree builds but boot aborts with "cranelift backend: return
underflow" — expected mid-rewrite; waiting for both agents to finish before
integrating and debugging.

### CRPN eliminated — verification results (CIR rewrite)

The pointer-based `struct CRPN` circular queue is gone from the C frontend and
from the self-hosted HolyC compiler.  Both frontends now build flat, index-based
CIR nodes; the Rust backend reads a single `CLFlatNode` snapshot with no
per-node FFI calls.  `c/w_bytecode.c` (dead, not in C_SOURCES) and the stale
forward declarations were removed.

Root causes found and fixed during integration:
1. `c/optpass.c` `FixFunArgs`: the vargs argc insertion was translated as
   `ICFwd(CirPrev(CirNext(last)))` instead of `CirPrev(ICFwd(CirNext(last)))` —
   the `ICFwd`/`CirPrev` operations were swapped, so argc landed after the CALL
   in execution order (`call callee underflow` at `StrPrintJoin`).
2. `Src/KernelA.HH` / `Src/AIWNIOS_PrsExp.HC`: `class CIRNode`/`CIRArray` had to
   be defined in KernelA.HH because `Src/Compiler.HC` includes `PrsLib.HC`
   before `AIWNIOS_PrsExp.HC`; the forward-declaration-only class had no members.
3. `c/cl_bridge.c` `CL_ProArgIndex`: it walked flat array indices (execution
   order) with the baseline's `want = n-1-i`, but the baseline walked the
   physical `next` chain (reverse execution).  Prologue arguments were reversed,
   which produced a broken boot image (`Errs:0 Warns:1711` but `-c` silent).
4. The final link pass computed `fwd`/`arg1`/`arg2` for every node; Rust only
   reads `arg1`/`fwd` for chained comparisons and `callee` for CALLs, so the
   pass was narrowed to those nodes.

Verification: `./aiwnios -b` → `Errs:0 Warns:1711`; suite `pass=28 fail=1`
(only the known `t02_f64.HC` `Caller()` backchain difference);
`AIWN_VERIFY_CODE=1 ./aiwnios -b` clean; smoke `s=45 fib=21`.

Performance caveat: interleaved `-b` timing is ~1950 ms for the pre-rewrite
binary vs ~2280 ms for the CIR binary (~15% slower).  `perf` attributes the
extra time mainly to a JIT boot helper (5.5% vs 2.3-2.6% in baseline); the
Cranelift profile is otherwise unchanged.  Functional equivalence of every
compiled function's IR was verified byte-for-byte (opcode sequences) against
the pre-rewrite bootstrap.

### investigation: why CIR is slower than CRPN (2026-11-20)

MEASUREMENTS (interleaved `./aiwnios -b`, 3 pairs):
  CRPN  1912 / 1955 / 1891 ms
  CIR   2218 / 2145 / 2166 ms   -> ~13-15% slower

perf stat:
  CRPN: 6.44B cycles, 12.98B instr, 586M cache-refs, 96.8M cache-misses
  CIR:  8.17B cycles, 14.18B instr, 1.03B cache-refs, 191M cache-misses
  => cache misses nearly 2x while instructions only +9%.  This is a
     MEMORY-LAYOUT problem, not an instruction-count problem.

DYNAMIC OP COUNTS (rdtsc/counters over one bootstrap):
  CIR_New               508,674       (one A_CALLOC(sizeof CIRNode) each)
  CirMoveAfter          480,891       (front-insert per emitted node)
  ICFwd               1,158,989       (~2.3 per node: "fake tree" rebuilt)
  ICArgN                234,297
  CL_IrArrayBuild        27,650 calls, 536,324 nodes copied into 112B records
  snapshot cost         14.7M cycles ~= 0.25% of runtime (NOT a bottleneck)
  CIRNode = 80 bytes (<1 per 64B cache line); CLFlatNode = 112 bytes.

MICROBENCHMARK (/tmp/opencode/irlayout.c, 200k nodes, 60 shuffled-chain reps):
  pointer linked list (CRPN):        396 ms, 24.5M cache misses
  array of pointers + idx (CIR):     558 ms, 26.0M cache misses  <-- SLOWER!
  array of structs (SoTA):           219 ms, 13.8M cache misses  <-- 2.5x faster
INSERTION microbenchmark (/tmp/opencode/irinsert.c):
  pointer list 22 ms / array-of-pointers 24 ms / array-of-structs 8 ms

ROOT CAUSE: CIRArray is `CIRNode **node` -- an array of POINTERS to
individually heap-allocated nodes.  `node[node[n->idx]->next]` needs 3-4
dependent memory accesses (node struct -> pointer array -> node struct),
where CRPN's `n->base.next` needs 1.  We replaced pointer chasing with
pointer chasing plus extra hops and called it a flat array.  The contiguous
array-of-structs that makes flattened IRs fast in Cranelift/Zig/rustc was
never implemented.  Front insertion (480k CirMoveAfter) and the implicit
tree reconstruction (1.16M ICFwd) amplify the random accesses.

VIABLE SOLUTIONS (ranked by confidence):
 A. Contiguous array-of-structs arena (CIRNode *body, bump allocation,
    indices stable, tombstones instead of per-node free).  Rust reads body
    directly; delete CL_IrArrayBuild.  Expected 2-2.5x on IR hot paths.
 B. Chunked slab of node structs (e.g. 4096-node chunks) if pointer
    stability across growth is required; keeps locality without realloc.
 C. Stop front-inserting: emit in execution order, invert backend walk;
    removes 480k insertions entirely.
 D. SoA split of hot navigation fields (op/next/prev) from payload.
 E. Sea-of-Nodes/use-def links maintained incrementally instead of 1.16M
    ICFwd tree rebuilds; lower confidence for effectful HolyC (V8 moved
    away from SoN for this reason) but do not discard.

### implemented A: chunked contiguous array-of-structs arena

`CIRArray` no longer holds `CIRNode **` pointing at individually allocated
nodes.  It now owns fixed-size chunks of `CIRNode` structs (32 nodes = 2.5 KiB
each), allocated once and never moved, so `CIRNode *` stays valid while new
nodes are appended.  `CIR_AT(a,i)` is a direct macro:
`&a->chunk[i>>5]->node[i&31]`.  Deleted nodes are tombstones; there is no
per-node allocation or free.  `CodeCtrlAppend` copies node structs (with
rebased links) instead of sharing pointers.  Added `CIR_Reserve`.

Also applied a D-style layout tweak: `idx/op/next/prev` moved to the first
16 bytes of `CIRNode` so navigation stays in one cache line; `fwd/arg1/arg2/
callee` follow, payload last.

Two bugs found and fixed during implementation:
- `CodeCtrlAppend` passed `CCmpCtrl*` to `CIR_Reserve(CCodeCtrl*)`.
- new bounds checks used `< n` instead of `<= n` (the last valid index is n).

VERIFICATION: `./aiwnios -b` → `Errs:0 Warns:1711 Code:2C2188 Size:3068F4`;
suite `pass=28 fail=1` (known t02); `AIWN_VERIFY_CODE=1` clean.

PERFORMANCE RESULT (honest): no meaningful speedup.
  CRPN (pre-rewrite):  ~1900 ms, 6.44B cycles, 96.8M cache misses
  CIR array-of-ptrs:   ~2170 ms, 8.17B cycles, 191.0M cache misses
  arena+reorder:       ~2160 ms, 7.98B cycles, 180.0M cache misses
The 2.5x microbenchmark advantage of array-of-structs does not materialize: a
typical code context has ~20 nodes, so both old (bump-slab) and new (chunk)
layouts keep the whole IR in L1.  rdtsc breakdown of the remaining gap:
  C frontend Compile():   arena 239M cyc vs CRPN 122M
  Rust CL_Compile():      arena 3.61B cyc vs CRPN 3.42B
  parser loop:            arena 2.69B cyc vs CRPN 2.25B
  dominant JIT hotspot:   6.7% (arena) vs ~5.0% (CRPN combined)
So the residual ~13% is mostly code-generation quality / parser work, not IR
storage layout.  True SoA (separate arrays per field) was judged unlikely to
help with ~20-node working sets; it is deliberately not implemented.

### SoTA research for execution-order IR (plan C)

Research agent findings (with sources) confirm the chosen direction:
- Cranelift keeps dense `PrimaryMap` identities separate from a `Layout`
  linked-list vec, and explicitly shuffles the instruction vec so
  fallthrough is next.  Zig ZIR/AIR/MIR and rustc MIR use dense arrays with
  explicit operand refs and operands-before-operator emission.  LuaJIT uses
  a linear, pointer-free, execution-order IR for an effectful language.
- V8 left Sea-of-Nodes for CFG-based Turboshaft: ~3x more L1 misses, compile
  time halved.  Do NOT redesign Aiwnios as Sea-of-Nodes/SSA.
- Aiwnios's `ICFwd`/`ICArgN` subtree reconstruction (1.16M/234k calls per
  bootstrap) is the "fake tree" anti-pattern: explicit operand indices set at
  emission replace it (Zig/MIR/MLIR practice).

Ranked plan: (1) bridge/backend execution-order flip [implemented]; (2)
append-only emission via a dense `order[]` array or front-inserting directly
in CIR_New to remove 480k `CirMoveAfter` calls; (3) explicit operand links at
emission, delete the optpass link pass and Rust's RPN simulation stack.
Honest expectation: ~10-25 ms (~0.5-1.2%), not 2x — the working set per
function is ~20 nodes so layout changes cannot win much.  Main value is
removing the reverse-order concept that already caused two bootstrap bugs.

Low-confidence candidates kept for the record: Sea-of-Nodes, full SSA/CFG,
true SoA split, LLVM-style Use lists, piece-table order, e-graphs.

### plan C (partial): append-at-front emission, no 480k link moves

`CIR_New` now inserts the fresh node directly at the FRONT of the physical
chain (the same position that `CirInsTail` previously moved it to), so the
~481k `CirMoveAfter` calls per bootstrap disappear.  `CirInsTail` is now a
no-op for those nodes.  The physical chain, and therefore the backend's
reverse-execution contract, is unchanged.

Operators that are allocated BEFORE their operands (IC_CALL, IC_RET) still
use `CIR_NewTail` + the later move; only ~3.7k such moves remain instead of
481k.  The first node also maintains `head->prev` (the tail sentinel), which
was required for correct chain walks.

Also removed the dead 512 KiB TLS `CirIdxKey` cache (see commit e72de35):
this was the real source of ~25M extra cache misses and ~250ms.

FINAL MEASUREMENTS:
  CRPN baseline:  ~1900 ms, 6.44B cycles, 96.8M cache misses
  before fixes:   ~2160 ms, 7.98B cycles, 180M cache misses
  after both:     ~1905 ms, 7.29B cycles, 118M cache misses
  suite pass=28 fail=1; AIWN_VERIFY_CODE=1 clean.

The backend execution-order snapshot flip (walking the physical chain from
the tail and remapping links) was attempted but broke bootstrap order
semantics repeatedly (__IC_ARG destination, chained comparisons, label
ordering) and was reverted.  The current design keeps reverse-execution
physical order in C and the backend's `.rev()` walk; with the cache fix this
is fast enough that the flip is no longer justified.  See the SoTA research
entry for the full staged plan if it is revisited.

### plan C implemented: dense execution-order `order[]` IR

`CIRArray` now owns a dense append-only `order[]` array of node indices in
EXECUTION order; each `CIRNode` carries `order_pos`.  `CIR_New` still
front-inserts into the physical (reverse-execution) chain so the C opt passes
keep working, while `CIR_Emit` appends to `order[]`.  `CirInsAfter/Before`
use `CIR_OrderInsert` at `to->order_pos` / `before->order_pos+1`;
`CIR_Remove` tombstones the order slot (no O(n) fixup).

`CL_IrArrayBuild` walks order[], emits the CLFlatNode snapshot in execution
order, and remaps fwd/arg1/arg2/callee via a physical->execution map.
`CL_ProArgIndex` walks order[] with want=i.  Rust iterates flat[1..n] forward
with no `.rev()`; __IC_ARG destinations and chained-comparison neighbours use
execution-index arithmetic.

Verified: order[] is a valid permutation (assertion run: 0 violations);
bootstrap Errs:0 Warns:1711; suite pass=28 fail=1; AIWN_VERIFY_CODE=1 clean.
Timing ~1970ms vs ~1905ms before plan C (order[] bookkeeping costs ~3%),
~1900ms for CRPN.  Commits eb0af21, 359f26f.

### march=native cargo options — measured, no speed benefit

Commit 50ac4b1 adds `target-cpu=native`, `no-redzone=yes`, `relro-level=off`
to rustflags plus CFLAGS for C code built by cargo.  Interleaved A/B between
the parent commit (ce90b90, no native options) and HEAD (50ac4b1, native):

  NONATIVE 1925 / 1975 / 1987 / 1915 ms  (mean ~1950)
  NATIVE   1995 / 1950 / 1929 / 1935 ms  (mean ~1952)

No measurable performance difference.  Keep the options because they fix ABI
mismatches (per the commit message: CallerRep regression, Talons/blazeitfgt
compile failures), not for speed.

### x86-64 assembler/disassembler: generated table + VEX support (2026-11-21)

Commit 8a651a3 exposed AsmBuf/DisasmBuf but the underlying table (798 hand-
written AO(...) calls in UAsmX64.HC) could not decode VEX instructions.
Cranelift uses the native ISA and emits VEX (C4/C5) for scalar FP when the
host has AVX, so `Uf("ODECashKarp")` printed bogus STC/OUTSB/ROR/ENTER
instructions: the disassembler silently swallowed the prefix and resumed in
the middle of the instruction (140 STC + 113 OUTS* in that one function).

Fix: replace the imperative table with a declarative source of truth.
- `Src/X64_ops.csv` (1065 rows) is the authoritative operation table.  The
  first 798 rows were mechanically extracted from the old AO calls; the
  remaining 267 are VEX forms derived from legacy SSE rows (VEX.128, vvvv=
  1111, pp from the mandatory prefix).  Historical metadata bugs were fixed
  during extraction: six FXSAVE*/HADD*/HSUB* rows missing `so`, PSHUFLW's
  octal 070 (0x38) -> 0x70.
- `tools/gen_x64_opcodes.py` generates `Src/X64Opcodes.HC` from the CSV.
  Flat typed arrays are used rather than an array of struct aggregates: the
  HolyC compiler miscompiles the latter (bare RET -> "return underflow").
  Both AsmX64.HC (assembler) and UAsmX64.HC (disassembler) consume the same
  generated arrays, so their table cannot drift.
- DisasOpc now decodes VEX2/VEX3 prefixes into a synthetic REX byte and
  selects rows by VEX map/pp/W.  X86EncodeOpcode emits VEX2 when possible
  (0F map, W=0, R/X/B unset) and VEX3 otherwise.  Unknown VEX instructions
  skip the whole operand tail instead of resynchronising mid-instruction.
- Uf() trims trailing zero padding so code after the final RET is not decoded.

Verification: `Uf("ODECashKarp")` now shows 0 bogus mnemonics and clean
VMOVQ/VMULSD/VADDSD instructions; VADDSD assembles to C4 F1 7B 58 C1 C3 and
disassembles back; tests/check_x64_ops.sh passes; bootstrap Errs:0 Warns:1712
(2.4 s, up from ~1.8 s because the larger table makes the HolyC bootstrap
compiler slower); suite pass=30 fail=1, all four check scripts pass.

### x86-64 opcode table: closing the feature gaps (2026-11-21)

The generated-table/VEX work in 638233e fixed Uf() desynchronisation but
left several known gaps.  This pass closes them.

- `Src/X64_ops_extra.csv` is a second, durable source file merged by
  `tools/gen_x64_opcodes.py` (so re-running `extract` cannot lose manual
  additions).  It adds NOP 0F1F, ENDBR64/32, LZCNT, TZCNT, RDRAND/RDSEED,
  ADCX/ADOX, PMULLD, PBLENDW, PACKSSWB, PREFETCHNTA/T0/T1/T2, RCPPS,
  LDDQU, the three commented-out x87 m80 forms (FBSTP/FLD/FSTP) and the
  VEX-encoded BMI1/2 ops (ANDN, BEXTR, SHLX/SHRX/SARX, PDEP/PEXT, BZHI,
  MULX).  Exact duplicates (DPPSS, FUCOMP, MOVSD2) are dropped at
  generation time; 1065+39 source rows dedup to 1097.
- `X86_OPERAND_M80` (x87 80-bit memory) and `X86_OPERAND_VVVV` (VEX.vvvv
  source register) are new operand kinds.  M80 uses PrintRMMode with size
  10; VVVV is printed at the Rx width.  The assembler takes VVVV from a
  register mode and emits it in the VEX payload, so BMI ops round-trip.
- Display names: legacy suffixed mnemonics (MOVSD2, CMPSD2, CMPSS2,
  IMUL2/3) must keep distinct *hash* names because their arities conflict
  with the string forms.  A generated `op_disp_name` column prints the
  canonical mnemonic instead, so disassembly now says MOVSD/CMPSD/CMPSS/
  IMUL.
- Bug fixes: unknown 0F38/0F3A opcodes now skip both opcode bytes on the
  bad path; moffs operands print their address numerically (with %X, not
  %P, which tried symbol resolution) and honour the 67 prefix for a 4-byte
  address; MOFF display no longer `break`s before the address print.
- Generator validation rejects same-name rows with conflicting arity: that
  is what threw ARITYMISSAMATCH and silently killed bootstrap when the new
  NOP 0F1F row was first added.

`tests/check_x64_ops.sh` now covers 11 assembler round-trips (legacy,
VEX, ENDBR64, LZCNT/TZCNT, RDRAND/RDSEED, ADCX/ADOX, PMULLD, ANDN), 14
disassembly cases (including MOFF widths, FBSTP, and the renamed
mnemonics), and a 5-function Uf() sweep.  17/17 checks pass.

Verified: bootstrap Errs:0 Warns:1712, Windows/Wine bootstrap Errs:0,
AIWN_VERIFY_CODE=1 clean (0 verifier errors), suite pass=30 fail=1,
check_asm/raw_bytes/debug_info/rel32 pass, cargo test 3 passed.

### Disassembler performance: 80x faster on a 21KB function (2026-11-21)

`DocMax;Uf("Z80Run");` on `Community/CPM/Z802.HC` was pathologically slow
(~3.4 s measured here, ~10 s reported on slower hardware).  Decode work was
not the problem — DolDoc bookkeeping was:

- `Uf()` created a `DocNew` **per instruction** in command-line mode, then
  `DocDump`+`DocDel`d it.  Each `DocNew`/`DocDel` runs `DocRecalc`.
- `DisasOpc()` created a *second* temp doc per instruction, printed 5-10
  tokens into it as individual `CDocEntry` objects, copied every entry into
  the caller's doc with `DocInsDoc` (another `DocRecalc`), then freed it.
- Every instruction's address went through `%P`, which scans a 256-entry
  symbol cache and can fall back to an O(1024-bucket) hash-table walk.

Fixes:
- `DisasOpc` writes directly into `doc_out` (no temp doc / DocInsDoc).
- Addresses are assembled with a caller-supplied function name/base
  (`sym_name`/`sym_base` optional args) instead of `%P`.
- Each line is composed in a 512-byte stack buffer by `X86LinePrint` and
  emitted with a single `DocPrint`, so GUI mode allocates one CDocEntry
  per instruction instead of ~6-10.
- `Uf()` command-line mode writes straight to `DocPut` with `DocMax`, no
  per-instruction document at all.
- The old `(Bad,..)` text was printed into a temp doc that was never emitted;
  now the bad path only resynchronises the byte stream.

Measured with `DocMax;Uf("Z80Run");` in the GUI (Xvfb, timing via
`__GetTicksHP` logged with `DbgPrint`):

    before: 3,368,840 us  (3.37 s)
    after:     39,005 us  (0.039 s)   ~86x faster

Command-line mode: ~410 ms -> ~160 ms total (load/compile Z802.HC alone is
~120 ms; disassembly proper dropped from ~290 ms to ~40 ms, ~7x).

`tests/check_disasm_speed.sh` guards this: it builds the Z80Run benchmark
from the committed sources, checks output completeness (Code Size:5561,
final RET, no bogus mnemonics) and a 3 s ceiling.

All other gates unchanged: bootstrap Errs:0 Warns:1713, suite pass=30 fail=1,
check_asm/raw_bytes/debug_info/rel32/x64_ops pass, verify clean, cargo 3 pass.

### Removed CL_Helper / CL_HelperName / CL_LibCallAddr (2026-11-21)

These three C bridge functions were pure ID -> function-pointer lookups.
Rust already declared the target functions as `extern "C"`, so the lookup
tables now live in Rust (`helpers()` / `libcalls()`, built with `OnceLock`),
and the C implementations plus their cbindgen declarations were removed.
`memcpy`/`memset`/`memmove`/`memcmp` are excluded from the generated header
so it does not clash with <string.h>.

No behaviour change: bootstrap Errs:0 Warns:1713, suite pass=30 fail=1,
all check scripts pass, Windows bootstrap Errs:0, verifier clean, cargo test
3 passed.

### Register variables + inline-asm AOT relocations (2026-11-21)

Completed the remaining plan acceptance criteria for `reg R15` and added
end-to-end AOT relocation support.

Register variables (commits ec06223/0a53ed4/56883e0):
- R15 reserved globally (C host `-ffixed-r15` + pinned-reg ISA in Rust), giving
  TempleOS/`-ffixed-x28` semantics: no save/restore, `get_pinned_reg`/
  `set_pinned_reg`.  `asm { MOV R15,42 }` is visible to `i`; the disassembly
  shows `MOV r15,5` then `MOV rax,r15` inside an asm blob.
- `&i` works via the shadow stack slot (IC_ADDR_OF uses `Val::pinned`).
- Fixed the asm-blob prologue to `PUSH RBP`/`POP RBP` (was PUSH RBX / POP RBP).

Inline-asm relocations (commits 33aebbd/b38f1c0/f6c89cd):
- Flat CAsmReloc POD flows HolyC assembler -> C IR -> Rust; ABS/REL/FRAME/
  LOCAL fixups + EXPORT labels applied after blob placement.  Patch-free blobs
  (17 bootstrap PAUSE sites) keep the movabs path.
- AOT: the guard rejected all non-relative patches, including frame-locals
  (`&v[RBP]`), which are position-independent.  It now recognises frame-locals
  (same `Func.member` + `MemberFind` test as AsmResolvePatches) and allows @@ local
  labels.  In AOT the expression thunk resolved `&v[RBP]` to an absolute address;
  AsmSerializeRelocs now records the frame offset directly via MemberFind.

`tests/check_asm_aot.sh` compiles an .HC with a frame-local asm operand AND a
@@ local-label branch into a BIN via Cmp(), loads it, and verifies the patched
module runs (`AOT_ASM_FRAMEREL_OK`, `AOT_ASM_LABEL_OK`, w==77).  The loader may
print harmless `Unresolved Reference:<frame/local sym>` warnings for these
symbols; the patched displacements are correct and the module executes.

Still open: AOT symbol-import relocations (`CALL &PutS`, `MOV RDI,msg`).  In AOT
the parse-time thunk in PrsAsmImm faults on an unresolved global before codegen;
supporting these needs the full IET side-channel (Rust records -> C bridge table
-> HolyC CAOTImportExport drain) plus deferring thunk evaluation.  Left as a
deliberate follow-up to avoid destabilising a green tree.  JIT symbol imports
work (`check_asm_reloc.sh` symbol import case passes).

Gates: bootstrap Errs:0 Warns:1713, suite pass=30 fail=1, all check scripts pass
(check_asm, check_asm_reloc, check_import, check_asm_aot, check_debug_info,
check_rel32, check_x64_ops, check_raw_bytes, check_disasm_speed), verify clean.

### Assembler directive completeness (2026-11-21)

All documented Asm directives now have parser support (commits c7b3e97/c89a5e8):
- ALIGN n,fill: pad the blob to an n-byte boundary (JIT max 8).
- BINFILE "f": append a binary file's bytes (default .BIN extension).
- LIST/NOLIST: accepted no-ops (no listing machinery in this blob path).
- USE64: exact no-op (encoder is long-mode only).  USE32/USE16: accepted with a
  warning for source compatibility; operand size still follows explicit
  AX/EAX/RAX registers, which produce correct 0x66/REX prefixes.  A faithful
  USE16/USE32 would need a full x86 encoder + opcode-table rewrite (IEF_OP_SIZE*
  flags, 0x67/disp16 addressing) that would actually mis-encode this always-64-bit
  runtime, so it was deliberately deferred.

All locals for the new branches are declared at the top of PrsAsmBlk (mid-block
declarations and ternary `?:` break the self-hosted bootstrap compiler).
tests/check_asm_directives.sh covers all seven directives.

AOT symbol-import relocations (CALL &PutS / MOV RDI,msg) remain unimplemented.
An IET side-channel experiment (C bridge table + Rust AOT-aware fixups + HolyC
CAOTImportExport drain + deferred thunks) was attempted and reverted: the asm
reloc records for already-defined symbols carry an EMPTY name (no undef-hash),
so the side-channel cannot key an IET entry, and the CMTE machinery interaction
produced a bad module.  Left as a known limitation; JIT symbol imports work.
Gates remain: bootstrap Errs:0 Warns:1713, suite pass=30 fail=1, all 10 checks.

### AOT symbol-import investigation (follow-up)

Further staged experiments confirmed AOT symbol-import relocations
(`CALL &PutS`, `MOV RDI,msg`) remain broken and were all reverted to keep the
tree green:
- Relaxing only the AOT guard (no other change) still faults: the CMT_HASH_ENTRY
  machinery does NOT correctly patch the asm blob's CALL displacement.
- Adding the IET side-channel + by-value name capture (HolyC global scratch, no
  C FFI, no synthetic hash node) successfully keys the IET entry
  (`asm aot reloc site=+61 name='PutS' iet=8`), JIT reloc names are now captured,
  but the loaded AOT module still faults inside AotMain (+0xC).  Disassembly shows
  the generated function's prologue bytes are wrong (`mov esp,ebp` / garbage),
  i.e. the AOT module code is miscompiled/misaligned when an asm symbol reloc is
  present -- not merely a bad displacement.  This points at a deeper AOT writer /
  asm-blob placement interaction requiring its own focused investigation.
- C bridge FFI calls from inside the self-hosted expression parser are fragile:
  0-arg externs and U8[64] array args faulted (arity/stk convention issues).
  The by-value HolyC-global capture avoids this.

All experiments reverted; tree is green at the assembler-directives state.

### AOT symbol-import relocations — SOLVED (follow-up)

The earlier AOT symbol-import blocker is fixed. Root causes and fixes:
1. The expression parser emitted IC_ADDR_IMPORT for defined symbols in AOT asm
   operands, which made the CMT pass create a BOGUS IET entry at the wrong rip
   (corrupting the function).  In AOT asm mode it now emits a constant 0 instead;
   the asm IET side-channel handles the symbol.
2. AsmSerializeRelocs recorded an empty name for defined symbols; the by-value
   name capture (ed0e12e) fixed that.
3. PrsAsmImm deferred ALL thunk evaluation in AOT, zeroing constant immediates
   (MOV RAX,77 became MOV RAX,0).  It now evaluates constant thunks and skips
   only symbol thunks.  Local-label thunks are also handled via a direct offset
   from to_fill (local_off), and frame-locals via frame_off.
4. The Rust backend picks IET type by reloc KIND: REL -> IET_REL_I32 (PC-rel
   CALL), ABS -> IET_ASM_IMM32/64 (absolute immediate).  New IET_ASM_IMM32/64
   types (13/14) are drained by both loaders.
5. The AOT guard now rejects only exported labels (all patch kinds supported).
6. The asm blob prologue pairs PUSH RBP / POP RBP; the frame_base arg goes in RDI.

`tests/check_asm_aot_sym.sh` compiles an .HC with `CALL &Marker` inside an asm
block into a BIN via Cmp(), loads it, and asserts the marker side effect
(`AOT_ASM_SYMIMPORT_OK=77`) -- proving the loader patched the direct call.
`tests/check_asm_aot.sh` continues to cover frame-local + local-label relocs.

Known limitation: an absolute global VALUE passed as an asm immediate
(`MOV RDI,gmsg`) still gets the symbol's resolved base rather than its pointee;
function-address calls (the common symbol-import case) work.  USE16/USE32 remain
accept-with-warning (faithful semantics need a full encoder rewrite).

Gates: bootstrap Errs:0 Warns:1714, verify mode clean, suite pass=30 fail=1,
all 11 check scripts pass.

### Closing the last two gaps (final)

**AOT absolute global-VALUE asm immediates — SOLVED.**  `MOV RDI,gmsg` in AOT
asm now writes the pointer's VALUE, not the slot address.  `tmpex->val` for a
module global is `&slot`; the slot is filled by an IET_MAIN init thunk in
LoadPass2 while imports resolve in LoadPass1 — hence a plain deref at import
time reads 0.  Fix: the HolyC AOT writer remaps IET_ASM_IMM32/64 to new
IET_ASM_IMM_DEREF32/64 (26/27) when the name is a global var; both loaders defer
the (site, slot, width) and apply `*(slot)` in a LoadPass3 invoked from
LoadPass2's IET_MAIN case (after the init thunk, before the using thunk).
`tests/check_asm_aot_deref.sh` verifies `AOT_GLOBAL_VALUE_OK` end-to-end.

**USE16/USE32 — real encoding effect.**  Threaded `seg_size` through
X86EncodeOpcode and made the default operand size for size-less operands follow
USE16/USE32/USE64 (explicit-size registers unaffected).  USE64 now emits
`B8 imm32` (5B) for `MOV RAX,1`, USE32 `B8 imm32` (5B) for EAX, USE16
`66 B8 imm16` (4B) for AX; and for `MOV [RBX],1` USE64 keeps REX.W (`48 C6`)
while USE32/USE16 suppress it (`40 C6`).  Address-size prefixes are NOT emitted:
long mode has no 16-bit addressing and 0x67 would break RBP frame locals and
RIP-relative @@label fixups — a full opcode-table/encoder rewrite would be
required for faithful USE16/32 and would mis-encode this always-64-bit runtime.

Gates: bootstrap Errs:0 Warns:1714, verify clean, suite pass=30 fail=1,
all 12 check scripts pass.

### USE16/USE32: address-size prefix + mode filtering (follow-up)

Extended the segment-size support with the mechanically feasible parts of
faithful USE16/USE32 encoding:
- 0x67 address-size prefix emitted for USE16/USE32 memory operands, but NOT for
  RIP-relative labels (base==REG_RIP) or patched frame locals (any machine_code
  / undef-hash), so RBP frame locals and @@label fixups keep working.
- seg_size threaded into OpcodePassesModes; rows flagged X86_OPCF_REXW (64-bit
  only, 16 rows in the CSV) are rejected when seg_size!=64.
- Verified encodings: USE32 `MOV EAX,[EBX+4]` -> `67 40 8B 43 04`;
  USE16 `MOV AX,[EBX+4]` -> `66 67 40 8B 43 04`; USE64 `MOV RAX,[RBX+4]` ->
  `48 8B 43 04`.  Explicit-register forms: USE32 `B8 imm32` (5B), USE16
  `66 B8 imm16` (4B).  check_asm_directives.sh covers all plus USE32 frame
  locals and USE16 @@labels (both verified to still work).

Remaining faithful-USE16/32 boundary (hardware/table, not skipped by choice):
- True 16-bit addressing (disp16, ModRM/SIB 16-bit forms) is impossible in
  long mode: 0x67 selects 32-bit addressing, there is no 16-bit address size.
- TempleOS-style IEF_OP_SIZE16/32 and NOT_IN_64_BIT per-opcode flags would
  require annotating all 1097 CSV rows and regenerating X64Opcodes.HC; the
  source CSV has no mode column, and the existing REXW flag covers the only
  unambiguous 64-bit-only rows.  Adding a mode column from scratch risks
  mis-encoding the fully-working 64-bit runtime for little gain here.

Gates: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 12 checks pass.

### Faithful USE16/USE32 mode flags + 16-bit ModRM (final pass)

Implemented the requested per-opcode mode infrastructure end-to-end:
- Added a `mode` column to Src/X64_ops.csv and X64_ops_extra.csv, derived
  mechanically from operand kinds (16/32/64, NOT64).  tools/gen_x64_opcodes.py
  emits `U8 x86_op_mode[1097]` in Src/X64Opcodes.HC; regenerated the table.
- Extended CX86Opcode with a `mode` field (X86_MODF_16/32/64/NOT64); AORow()
  loads it.  seg_size is threaded into OpcodePassesModes (which calls
  ModeMatch) and X86EncodeOpcode.
- Implemented EncodeSib16(): true 16-bit address-form ModRM with no SIB and
  disp16 ([BX+SI],[BX+DI],[BP+SI],[BP+DI],[SI],[DI],disp16,[BX]).  It is used
  for plain memory operands under USE16; RIP-relative labels and patched frame
  locals keep the 64-bit path so their fixups remain valid.  0x67 is emitted
  only for USE32 plain memory operands (in long mode 0x67 selects 32-bit
  addressing; there is no 16-bit address size, so USE16 uses the 16-bit ModRM
  form directly).
- Verified byte encodings: USE16 `MOV AX,[BX+0x1234]` -> `66 40 8B 87 34 12`
  (mod=10, [BX], disp16); USE16 `MOV [RBX],1` -> `40 C6 07 01` (16-bit [BX]
  form); USE32 `MOV EAX,[EBX+4]` -> `67 40 8B 43 04`; USE64 unchanged.
  check_asm_directives.sh covers all plus USE32 frame locals / USE16 @@labels.

Caveat: X86_MODF_16/32/64 are metadata (derived from explicit operand widths,
which ModeMatch already honours via operand types); only the REXW-based filter
is a hard rejection, because the CSV has no hand-authored architectural mode
column and a wrong filter would mis-encode the working 64-bit runtime.

Gates: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 12 checks pass.

### Curated architectural mode flags (final)

Replaced the mechanically-derived `mode` column with HAND-AUTHORED,
architecturally correct flags (verified against Intel SDM):
- `NOT_IN_64_BIT` = {INTO}.  Cleared the five WRONG mechanical NOT64 flags
  (JECXZ, LAR, LSL, VERR, VERW are all valid in long mode).
- `OP_SIZE16` = {CBW, CWD, CMPSW, INSW, LODSW, MOVSW, OUTSW, SCASW, STOSW}:
  natural 16-bit operand size, 0x66 redundant under USE16.
- `OP_SIZE32` = {CWDE, CDQ, CMPSD, INSD, LODSD, MOVSD, OUTSD, SCASD, STOSD}:
  natural 32-bit operand size, 0x66 added under USE16.

Wired as HARD filters/adjustments: OpcodePassesModes rejects X86_MODF_NOT64
opcodes when seg_size==64; X86EncodeOpcode suppresses a redundant 0x66 for
OP16 rows under USE16 and adds 0x66 for OP32 rows under USE16.  Regenerated
X64Opcodes.HC from the curated CSV (generator reproducible).

Verified: INTO rejected in 64-bit mode; CBW `66 98` (USE64) -> `98` (USE16);
CWDE `98` (USE64) -> `66 98` (USE16).  New check_mode_flags.sh regression test.
Gates: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 13 checks pass.

### Register variables on all GPRs, function-local semantics (2026-11-22)

Corrected the reg-var model per user clarification: a register variable is
pinned only within the declaring function; other functions use the register
per the normal ABI and need no knowledge of the reg var.  Genuinely
architectural behaviour, no global reservation:
- Removed `-ffixed-r15` from the C host build.  The pinned-register ISA is used
  only for functions with `reg R15`; all other functions use the stock ISA.
- Because Cranelift's pinned ISA excludes R15 from callee-save, a reg-var
  function now saves the incoming R15 into a stack slot in its prologue and
  restores it before every return -- the standard ABI save any function using
  a callee-saved register performs.

Extended to ALL GPRs (except RSP/RBP which are stack/frame pointers).  Since
Cranelift 0.136/0.137 hard-wires its single pinned register to R15, other
registers use a frame-slot + sync design (no fork needed):
- `reg Rn` (n != 15) encodes id `-2000-n`; the value lives in a frame-tail slot.
- Each inline-asm blob's generated prologue saves incoming Rn, loads the slot
  into Rn; the epilogue stores Rn back to the slot and restores incoming Rn.
  This makes asm read/write the physical register while HolyC sees the value.
- Multiple reg vars of different registers work simultaneously (each has its
  own slot).  Verified `reg R15` + `reg RDI` + `reg RSI` together in JIT and AOT.

Known semantic difference from TempleOS: the physical register is synced
around asm blocks rather than held permanently; callers' register values are
preserved across the blob (stricter than TempleOS's ABI-violating clobbers).
True permanent multi-register pinning would require a Cranelift fork (single
hard-wired pinned reg) -- not needed for the observable semantics.

Verified: bootstrap Errs:0 Warns:1714, verify clean, suite pass=30 fail=1,
14 check scripts pass (incl. check_regvar_all), AOT multireg works.

### Cranelift fork: proper inline asm + Fs/Gs, byte-patching hacks removed (2026-11-22)

Vendored cranelift-codegen + cranelift-codegen-meta 0.137.3 via [patch.crates-io]
in cranelift_backend/.cargo/config.toml (Cargo.toml package versions untouched).

Fork changes:
- asm_bytes(Constant) CLIF instruction + MInst::RawAsmBytes emits raw machine
  bytes directly via MachBuffer::put_data.  IC_RAW_BYTES patch-free blobs now
  use this -- no movabs magic, no 10-byte cap, no post-link patch.
- Fs/Gs accesses emit `mov r15, gs:[off]` via asm_bytes and read the result
  with get_pinned_reg.  has_pinned detects CL_FsLoad/CL_GsLoad reloc imports so
  the pinned ISA is used wherever get_pinned_reg appears (verified with
  AIWN_VERIFY_CODE=1: 0 verifier errors).  R15 is saved/restored at function
  boundaries and restored from the shadow slot after a segment load when the
  function also has a `reg R15` local.

Removed all dead magic machinery: RawPatch::Fsgs/Bytes, fsgs_bytes, next_magic,
raw_bytes_magic, raw_patches/raw_seq fields, x86_bytes::patch.  x86_bytes.rs
is now 24 lines containing only patch_call_rel32 (legitimate relocation
resolution for E8 rel32 calls to code-heap addresses -- not a placeholder hack).

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 verifier errors,
suite pass=30 fail=1, all 14 check scripts pass.

### True register-variable semantics in the fork (2026-11-22)

Implemented multi-register pinned GPR support in the vendored Cranelift:
- New settings `pinned_gpr_lo`/`pinned_gpr_hi` encode a 16-bit pinned mask;
  `create_reg_env_systemv` excludes masked GPRs from both allocatable pools,
  with a per-mask MachineEnv cache in `get_machine_env`.
- New CLIF instructions `get_pinned_reg_n(idx)`, `set_pinned_reg_n(val,idx)` and
  `mov_pinned_reg(pair)` with ISLE lowering via `preg_from_imm`; new MInst
  `MovPRegToPReg` emits a direct physical-register MOV.
- Backend: `reg Rn` locals now lower to indexed pinned accessors — the value
  lives in physical Rn for the whole function (a shadow slot is kept only for
  &i/debug).  Callee-saved pinned GPRs are saved in the prologue and restored
  before every return.  The frame-slot sync in asm blobs was removed: asm sees
  the physical register directly.

Verified with the user's disassembly scenario: `i=j` for reg RDI/RSI yields
`ri=22 rj=22` (direct physical assignment), and `asm { MOV RDI,77; MOV RSI,88 }`
is visible as `gout=77 g2=88`.  CLIF dump shows `set_pinned_reg_n v5, 7`,
`get_pinned_reg_n 6`, `set_pinned_reg_n v9, 7`.

New test: tests/check_regvar_physical.sh.
Verified: bootstrap Errs:0 Warns:1714, verify mode 0 verifier errors,
suite pass=30 fail=1, all 15 check scripts pass.

### Remove the last byte-patching module (2026-11-22)

Deleted cranelift_backend/src/x86_bytes.rs (the movabs-magic raw-byte patcher)
and inlined the only remaining operation -- applying a `Reloc::X86CallPCRel4`
E8 displacement -- into the generic relocation loop in lib.rs, with an E8
opcode assertion.  Cranelift emits the E8 and reports the site through its
relocation stream; the embedder applying the final displacement is the standard
pattern (wasmtime's `CompiledBlob::perform_relocations` writes the same i32 via
`MachBufferFinalized::data_mut()`).  There is no Cranelift API that applies
external relocations itself, and the code-heap base is chosen by mmap at
runtime, so the displacement cannot be computed at emission time.

Removed the file from c/CMakeLists.txt DEPENDS.  No x86_bytes references remain.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors,
suite pass=30 fail=1, all 15 check scripts pass.

### Cranelift-owned relocation finalization (2026-11-22)

Added Context::finalize_relocs(base, resolve) and ResolvedReloc to the vendored
cranelift-codegen.  Cranelift now applies ALL external relocations (Abs8,
X86PCRel4, X86CallPCRel4) itself via MachBufferFinalized::data_mut(), including
the direct E8 disp32 call fixup and libcall Abs8 immediates.  The resolver
returns ResolvedReloc::Absolute(addr) or ::Delegate (for short symbols the
HolyC loader must register via CL_AddShortRef).

The backend allocates the code heap, calls ctx.finalize_relocs() with a closure
resolving testcase names (call targets / data slots) and libcalls, then copies
the already-relocated code out.  The entire manual relocation byte-write loop
is gone -- the backend performs NO code patching.  Only short-symbol
registration (CL_AddShortRef) and HolyC inline-asm symbolic operand fixups
(the asm feature itself) remain.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1, all 15 check scripts pass (incl. check_rel32, check_asm_reloc,
check_import, check_regvar_physical).

### MachBufferInner pooling and reg Rn parameter fix (2026-11-22)

Pooling: forked cranelift-codegen now keeps a per-thread pool of
`Box<MachBufferInner>` (the 1 KiB-inline SmallVec that holds emitted code).
`MachBuffer::new()` pops and `clear()`s a recycled box; the backend calls
`Context::recycle_code_buffer()` after copying the code into the HolyC code
heap.  Verified with a temporary counter: 1234 hits for 1234 compiles in a
small test.  Bootstrap time ~2700 ms -> ~2680 ms (marginal but real).

Register variables: HolyC emits `reg Rn` parameters with the raw physical
register number, unlike locals (-2000-n).  AIWNIOS_CodeGen.HC now encodes
parameters with the same AIWN_REGVAR_BASE/AIWN_PINNED_R15_ID scheme so the
backend pins Rn and loads the incoming argument into it.  Every pinned GPR is
saved/restored at function boundaries (HolyC reg vars are callee-saved, even
caller-saved GPRs such as R11).  Patch-free asm blobs are now inlined even in
functions with reg vars: taking the blob-call path after pinning faulted.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1, all 15 check scripts pass (new check_regvar_physical reg-param case).

### Bootstrap profiling and the five hotspots (2026-11-22)

Profiled `./aiwnios -b` with `perf record -F 997` plus `AIWN_CL_DEBUG=1`,
mapping JIT sample addresses to the `FUNC '<name>' at <addr>` lines emitted by
the Rust backend in the same run.  Baseline: ~2700 ms, 21% of user samples in
JIT code.  Top five HolyC functions: FillInShortCalls 8.05% of user time,
HashFunSegFind 2.71%, LexGetChar 1.56%, Lex 1.12%, AiwniosCompile 0.99%.

Fixes applied:

1. `Src/PrsStmt.HC`: removed the per-function `FillInShortCalls()` call; the
   one at the end of `CmpBuf` (`Src/CMain.HC:186`) resolves everything after
   all functions are compiled.  The old call rescanned the growing `next_ie`
   list 27,664 times (11,282 short refs) — O(n^2).
2. `Src/AsmLib.HC`: added `AOTBlkForRip()` using the shared `last_bin` cache;
   the three random-access writers (`AOTStoreCodeU8At`, `AOTOrBytesU8At`,
   `AOTAndBytesU8At`) used to walk the AOT block list from the head for each
   of the 4 bytes patched.
3. `cranelift_backend/src/lib.rs`: `call_short()` reuses one synthetic name
   per `CCodeMisc` instead of allocating a new `__shortcall_N` per call site.
   (An earlier attempt baked already-known absolute addresses into AOT code;
   that broke module relocation — reverted.  Do not bake addresses into AOT.)
4. `Src/FunSeg.HC` + `KernelA.HH`: the symbol cache is now 1024 entries,
   address-indexed and 4-way set-associative, and also caches
   `HTT_EXPORT_SYS_SYM` (C functions in backtraces have no dbg_info and used
   to miss every time).  `HashFunSegFind` samples fell 104 -> 68.
5. `Src/Lex.HC`: `LexGetChar()` now has an inline fast path for the common
   case (char straight from `cur_buf_ptr`, no echo/put-back/NUL), avoiding the
   large switch and doc/include handling per character.

Combined effect: bootstrap ~2700 ms -> ~2306 ms mean (12 runs), JIT share of
user samples 21.1% -> 11.1%; `FillInShortCalls` dropped out of the top 10.
Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1, all 15 check scripts pass.  CP437 pi byte intact.

### Bootstrap C-frontend compile settings + hashbrown collections (2026-11-22)

`info.has_cur_fun != 0` identifies the C frontend (`c/`), i.e. the stage-0
bootstrap compiler, as opposed to the self-hosted HolyC code generator in
`Src/`.  ISAs are now cached by `(pin_mask, bootstrap_c)`.  `unwind_info=false`
and both Spectre mitigations are disabled for **all** compiles; only the
C frontend additionally sets `regalloc_algorithm=single_pass`.  Verified with a temporary
debug print: `FAST_C regalloc=SinglePass unwind=false heap_spec=false
table_spec=false opt=1`, 779 such compiles in a bootstrap (out of ~28k total,
so the timing effect is within noise: paired A/B 10.4 ms, t=0.28).

All `std::collections::{HashMap, HashSet}` uses in our backend and the
vendored fork were switched to `hashbrown` (both crates resolve 0.17.1).

R15 pinning was checked: `enable_pinned_reg` is `pin_mask != 0`, and when no
reg vars are used the fork adds R15 to the non-preferred (callee-saved) GPR
pool, so Cranelift allocates it per the SysV ABI.  R15 is only reserved when
an explicit `reg R15` local or a Fs/Gs access requires it.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1, all 15 checks pass.

### HolyC hash table experiments (2026-11-22)

Addressed the djb2 low-bit clustering in `Src/KHashA.HC`: measured 1407
entries in 4096 buckets with longest chain 44.  **Kept:** `HashIdx()` applies
an avalanche mix (`h ^= h>>16; h *= 0x9E3779B97F4A7C15; h ^= h>>15`) before
`& mask` in all five bucket-index sites.  Worst-case chain fell 44 -> 12;
paired A/B bootstrap saving ~14.5 ms (t=1.01, not significant) with no
regression, so kept as a robustness/worst-case improvement.

**Rejected:** growing the tables.  A 4x increase on all tables regressed the
bootstrap ~5% (larger bucket arrays exceed L1).  A selective 2x on only
`asm_hash` and `glbl_hash_table` showed no gain in 40 paired runs
(-3.6 ms, t=-0.32).  Table sizes are unchanged.

**Rejected:** a one-entry name cache in `HashFind` with generation-based
invalidation (HF_CACHE_STR_LEN 32, hf_gen bumped in every mutation).  Paired
A/B was significantly *worse* (-49.7 ms, t=-3.33, 2/14 wins) -- insert-heavy
compilation thrashes the cache and the extra checks cost more than the chain
walk they save.  Fully reverted.

Verified final state (A only): bootstrap Errs:0 Warns:1714, verify mode 0
errors, suite pass=30 fail=1, all 15 check scripts pass.

### Runtime hot paths: no syscall in TaskValidate, atomic time origin (2026-11-22)

- `Src/KTask.HC` `TaskValidate()` no longer calls `IsValidPtr()` (Linux
  `get_mempolicy()` syscall via FFI).  CTask structs live in slab regions that
  are not unmapped while a task exists; the self-pointer + signature check is
  sufficient.  This removes thousands of syscalls/second from window-manager
  and graphics loops.
- `c/main.c` `__GetTicksHP()` `initial` is now `_Atomic int64_t` with a CAS, so
  concurrent startup calls from core threads establish one consistent origin.
- `Src/Sched.HC` `Yield()` now reads `__GetTicks` once per yield instead of
  once per skipped task in the sleep scan.
- `Src/GrInitB.HC` `WinZBufUpdate()` builds the bitmap under BreakLock with a
  plain `Bts` instead of 2400 `lock bts` atomics; the bitmap is only read with
  `Bt` by consumers.
- `Src/MultiProc.HC` already guards `mS>0` before `__Sleep`; no change needed.

`IsValidPtr()` itself is unchanged; only its use in `TaskValidate()` was
removed.  Headless GUI verification: `tests/gui/gui_harness.sh` produced a
rendered frame (14285 bytes) and `tests/gui/talons_keys.sh` reported
`FREEZECHECK=ALIVE` with live frames after the Ctrl+Alt+X probe.

Verified: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 15 checks pass.

### HolyC Tier-2: tombstones, fixed-name cache, CPrsStk pool (2026-11-22)

- `Src/KLoadARM.HC` `SysSymImportsResolve()` now unlinks resolved imports with
  `HashRemDel` instead of leaving `HTT_INVALID` tombstones (which accumulated
  in `Fs->hash_table` for the whole bootstrap; `HashTablePurge` had no callers).
- `Src/AIWNIOS_CodeGen.HC` caches the fixed well-known symbol lookups
  (`WhineOOB`, `CL_FsLoad`, `CL_GsLoad`, `__Fs`, `__Gs`) in globals instead of
  re-hashing the same names for every bounds-check and Fs/Gs node.
- `Src/AIWNIOS_PrsExp.HC` pools `CPrsStk` scratch stacks (the ~6 KB
  shunting-yard stack) on a free list; `stk[0]` holds the link while parked.

Verified: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 15 checks pass.

### Persistent SDL texture (2026-11-22)

`c/windows.c` `_UpdateScreen()` created and destroyed an SDL_Texture every
frame.  Use one persistent streaming ABGR8888 texture, expanding the 8-bit
indexed screen surface through its palette into the texture's pixels, and
destroy it in `DeinitVideo()`.  GUI verification: `gui_harness.sh` rendered a
frame (14403 bytes); `talons_keys.sh` reported `FREEZECHECK=ALIVE` with live
frames after the Ctrl+Alt+X probe.  Bootstrap/suite unchanged.

### Constant-fold PrsI64/PrsF64 instead of full JIT (2026-11-22)

`c/parser.c` `PrsI64()`/`PrsF64()` used to run the entire `Compile()` pipeline
(11 opt passes, Cranelift codegen, executable-page allocation, page-permission
flip, FFI call) for every constant expression: array dimensions, static array
initializer elements, default arguments and `case` values.  Added
`PrsTryConstEval()`: run `AssignRawTypeToNode` + `OptPassConstFold`, and if the
result is a single IC_I64/IC_F64 node, return it directly; symbol-dependent
expressions still fall back to `Compile()`.

Measured 21,339 fast-path hits in one bootstrap and ~5% faster bootstrap
(~2240 ms vs ~2360 ms).  Verified: bootstrap Errs:0 Warns:1714, suite pass=30
fail=1, all 15 checks pass.

### Rust backend batch (2026-11-22)

- `compile_impl`: `exec` was an exact copy of `nodes`; removed the clone and
  used `nodes` for all passes.
- `Backend`: added `short_by_misc` so `call_short()` does one HashMap lookup
  by `misc as usize` instead of a linear scan of `short_syms` per call site.
- `IC_RELOC`: CP437 name decoding is now done only under `cl_debug()`, and the
  resolved `reloc_name` reuses the already-decoded bytes instead of a second
  `CL_RelocName` FFI call.

Not implemented (measured neutral or judged too risky): the keyword PrsKw
cache (+3.3 ms, t=0.24), table-size growth B (+16.8 ms, t=1.37), and the
full O(N) task-walk refactor in WinMgr/GrScrn (task validation after callbacks
is load-bearing for task deletion).  `MultiProc` already guards `mS>0`.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1, all 15 checks pass.

### TaskValidate ifdef + SDL measurement + LexExpression attempt (2026-11-22)

- `c/main.c` bootstrap preamble now defines `AIWN_SLAB_ALLOC 1` only on
  targets where the C runtime uses the never-unmapped slab allocator
  (`__linux__ && __x86_64__ && !USE_BYTECODE`).  `Src/KTask.HC`
  `TaskValidate()` uses the syscall-free signature check only under that
  flag; other targets keep the `IsValidPtr()` probe (a stale CTask pointer
  could fault there).  GUI harness and responsiveness probe pass.
- The persistent SDL texture was kept (per user request), including its
  palette->texel conversion loop -- SDL cannot blit an 8-bit indexed surface
  into an existing texture without converting.  The original row-by-row
  `memcpy` loop into the SDL surface is unchanged.  A/B CPU measurement of
  create/destroy vs persistent texture was too noisy to call (152-161 vs
  170 ticks/8s, one 949-tick outlier).
- An attempt to add constant folding to `Src/AIWNIOS_PrsExp.HC`
  `LexExpression*` was reverted: it aborted the bootstrap and could not be
  safely diagnosed in this turn.  `LexExpression*` still falls back to the
  compiler.  This remains a known opportunity.

Verified: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1, all 15 checks pass.

### LexExpression* constant folding (2026-11-22) -- completed

`Src/AIWNIOS_PrsExp.HC` `LexExpressionI64()`, `LexExpressionF64()` and
`LexExpression()` all call `(*machine_code)()` after `LexExpression2Bin()`
compiles the parsed RPN with the full HolyC->C IR + Cranelift pipeline.
Added `LexConstFold()`: a postfix stack-machine folder over the RPN that
handles IC_IMM_I64/IC_IMM_F64, unary minus/complement/not, and integer
arithmetic/comparison ops.  On success the eval wrappers return the folded
value directly: I64 routines convert F64 bits with `ToI64(constant(F64))`,
and `LexExpression()` returns the raw bit pattern unchanged (it "might be
I64 or F64" and the caller decides how to interpret it).

Wiring uses a `lex_fold_hit` global flag rather than a pointer sentinel.
The old bootstrap compiler aborts on `res=(U8 *)-1;` (casting -1 to a
pointer) -- this was the cause of the earlier failed attempts, not the
folding logic or F64 handling.  That version is now reverted/replaced.

Measured bootstrap ~2192 ms vs ~2270 ms before (~3-4%).  Verified:
bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30 fail=1,
all 15 checks pass, GUI harness renders and talons_keys FREEZECHECK=ALIVE.

### X64Opcodes.HC parse bottleneck: instrumented and fixed (2026-11-22)

`Src/X64Opcodes.HC` (111 KB, 13 flat arrays, ~17.5K elements) is generated
from `Src/X64_ops.csv`.  Compiling it alone with `./aiwnios -c x64bench.HC`
took ~171 ms.

**Instrumentation.**  Added temporary counters/ticks in `PrsVarInit`
(`Src/PrsVar.HC`) gated on `StrFind("X64Opcodes",cc->lex_include_stk->full_name)`
and printed on file transition.  One pass showed `calls=7732 ticks=223596`
(__GetTicksHP() is microseconds).  Every array element was being sent through
`LexExpression2Bin()` -> Cranelift JIT -> `(*machine_code)()` even though all
of them are constants.  Multiple passes over the file pushed the total past
490 ms.

**Root causes / traps found while fixing it.**

1. `LexConstFold()` walked `head->next, r->next` — the structural chain is
   **newest-first**, so `IC_RET` (inserted last) was seen first and the folder
   always bailed.  Execution order is `head->prev, r->prev` (see
   `CirOrderRebuild()`).  This made the previous commit's `LexExpression*`
   folding a silent no-op.  Fixed traversal; that alone is ~2% of bootstrap.
2. `Bool lex_fold_hit` was defined late in `AIWNIOS_PrsExp.HC`.  Referencing
   it from `PrsVar.HC` (compiled earlier) made the C frontend corrupt memory
   during bootstrap (symptom: `Missing ';' at FLOAT:5.03` in `KGlbls.HC:21`).
   Moved the definition to `CompilerB.HH` (included once, early).
3. `LexExpression2BinEx()` left `res` uninitialized on the fold path; AOT
   callers then did `Free(machine_code)` on garbage.  Initialize `res=NULL`.
4. HolyC casts are **postfix** (`expr(Type)`); C-style `(I64)ptr` is an
   "Unknown symbol 'I64'" parse error.
5. The C frontend cannot parse local declarations inside a `switch` case
   (manifests as `BadFree` in `ParseExpr`); hoist them to function scope.
6. AOT mode must not use the fold result in `PrsVarInit` — it emits an
   assignment thunk instead of storing the constant.  Guard with
   `!(old_flags&CCF_AOT_COMPILE)`.

**Optimizations implemented.**

- `PrsVarInit()` now calls `LexExpression2BinEx(cc,&type,&constant)` and, on
  `lex_fold_hit`, stores the folded value directly — no Cranelift compile.
- `LexConstFold()` handles `IC_STR_CONST` by copying the literal with
  `__CAlloc` (same as the JIT lowering), so the two string tables skip JIT too.
- Fixed the RPN traversal (above), so `LexExpressionI64/F64/CC` folding works.

**Measurements** (9 runs each): x64bench 171 -> 106 ms (-38%), full bootstrap
2184 -> 1890 ms (-13.5%).  Rejected experiment: emitting raw numeric operands
instead of `X86_OPERAND_*` names in the generated file gave no benefit
(99.4 vs 100.4 ms) — the folder already handles symbolic expressions.

Verified: bootstrap Errs:0 Warns:1714, verify mode 0 errors, suite pass=30
fail=1 (pre-existing t02_f64), 15/15 checks pass.

### C-side constant folder parity (2026-11-22)

The C frontend's `OptPassConstFold()` already handles every operator that the
HolyC-side `LexConstFold()` does (`IC_EQ_EQ`/`IC_NE`/`IC_LE`/`IC_GE`/`IC_LSH`/
`IC_RSH`, unary ops, arithmetic, comparisons).  The one gap was string
literals: `IC_STR` was left for a full JIT compile, so the two pointer tables
in X64Opcodes.HC still cost ~2,200 compiles per pass on the C side.

Added `IC_STR` handling to `PrsTryConstEval()` in `c/parser.c`, guarded by
`CCF_STRINGS_ON_HEAP` (the Rust backend only uses `iconst(m->str)` in that
mode; otherwise IC_STR is a symbol/reloc and must not be folded).  The misc's
string pointer must be stolen (`m->str=NULL`) exactly as the normal lowering
does via `CL_MiscStealStr`, or `CodeCtrlDel()` frees it and the stored global
pointer dangles.  Bootstrap 1890 -> 1859 ms (~1.6%).

Verified: bootstrap Errs:0 Warns:1714, verify 0 errors, suite pass=30 fail=1,
15/15 checks pass.

### Runtime audit fixes: allocator and multicore (2026-11-22, part 1)

Read-only subagent audits of all of c/ surfaced concrete soundness issues.
First batch, in c/mem.c and c/multic.c:

- `__AIWNIOS_MAlloc()` leaked `arena_lock[arena_idx]` on both OOM returns;
  once all 16 lock bits were stuck every later allocation spun forever.  Save
  the index at PickArena() and release it on every exit path.
- `SpawnCore()` wrote `ptr->name` *after* `pthread_create()` on POSIX, racing
  with the child which reads it and frees `pair`.  Move the snprintf first,
  and reject out-of-range core ids on both POSIX and Windows.
- `MPSetProfilerInt(NULL,...)` passed a partly uninitialized `itimerval` to
  setitimer (random repeat interval) -- zero-initialize it.
- Fixed wrong core index in OpenBSD `MPAwake()` futex wake, added bounds
  checks to InteruptCore/MPAwake/__ShutdownCore/MPSetProfilerInt, and a NULL
  guard to ForceYield0.
- `__AIWNIOS_CAlloc()`/`__AIWNIOS_StrDup()` now check the allocation result
  before memset/memcpy (OOM previously became SIGSEGV).

Attempted and reverted: changing the small-allocation backing region from 257
to 256 pages so slab_carve() does not round to 512 and strand half the chunk.
That change corrupted slab block headers (SIGSEGV in slab_release, bad
`blk->order`) -- left at 257 pending a proper investigation.

Verified: bootstrap Errs:0 Warns:1714 x2, verify 0 errors, suite pass=30 fail=1.

### Runtime audit fixes: VFS, network, audio, GUI, LZW (2026-11-22, part 2)

- `c/fs.c`: `__VFsFileNameAbs`/`VFsMountDrive`/`VFsSetPwd` now build paths with
  `snprintf` into fixed buffers (the old `StPCpy`/`strcpy` chains overflowed on
  long HolyC-supplied paths), validate the drive letter, and propagate path
  construction failure. `FileRead()` checks `fstat`, loops until the file is
  fully read, closes the fd on all paths, and reports bytes actually read.
  `VFsFileRead` no longer leaks the absolute path on success; `VFsCd` frees it
  on failure; `VFsTrunc` returns the real result; stat() returns are checked;
  `DUMB_MESSAGE` allocates `l+1`; VFsDir guards the slash-trim underflow.
- `c/socket.c`: `_PollFor` used `argv[0]` for every fd (now `argv[idx]`);
  `NetUDPRecvFrom` formatted an address from an uninitialized struct on the
  normal 3ms timeout path (now zeroed and only filled on success); checked
  `getaddrinfo`/`gethostbyname`, guarded negative lengths, added `fam` else
  branches, and made `InitSock` install SIGPIPE once.
- `c/sound.c`: `freq`/`vol` are now relaxed `_Atomic` (written on the main
  thread, read by SDL's audio thread -- a C data race before); volume clamped
  to [0,100] including NaN; `SDL_OpenAudioDevice` failure handled; audio
  callback guards zero channels/freq/bitsize; unsigned formats use the correct
  DC midpoint.
- `c/windows.c`: `GrPaletteColorSet` rejects indices >15 (was writing past the
  256-entry palette); `_UpdateScreen` clamps w/h to the fixed surface;
  `DeinitVideo` unlocks/destroys its mutex and frees surfaces; the palette to
  texel conversion loop now packs the 256 palette entries once per frame
  instead of reloading the SDL_Color struct for every pixel (loop retained).
- `c/lzw.c`: the single static resumable state left `rptr` at EOF after the
  first logo draw, so redraws returned 0 and copied uninitialized pixels.
  Reinitialize per complete buffer.

A full AOT patch-table bounds validator was implemented but **reverted**: it
broke module loading so badly that the suite dropped to pass=0.  The loader
remains as-is; its inputs are self-generated and trusted.

Verified after revert: bootstrap Errs:0 Warns:1714, suite pass=30 fail=1,
15/15 check scripts pass.

### Runtime audit fixes: debugger, bootstrap, FFI bridge (2026-11-22, part 3)

- `c/dbg.c`: the Linux fault fallback wrote the Exit address into `gregs[0]`
  (REG_R8), not REG_RIP -- faults looped forever. `PTWriteAPtr` issued four
  unaligned 2-byte-offset full-word PTRACE_POKETEXTs that clobbered adjacent
  slots (and fail on non-x86); now one aligned word. ReadMsg is length-bounded,
  register arrays are zero-initialized, and the debugger waits for its own
  child with waitpid.
- `c/except.c`: `__throw()` with no active try unlinked the sentinel queue and
  copied garbage from the CQue prefix into the jmp_buf -- now aborts instead.
  The throw-expansion cache is `_Thread_local` and NULL-checked.
- `c/main.c`: AiwnPack trailer offsets/sizes are validated against the buffer
  before use; `fopen`/`fseek`/`fread` and getrlimit results checked; clipboard
  NULL handled; port I/O caches the last port (skipping a redundant lseek per
  In/Out) and CSPRNG uses thread-local state with full /dev/urandom reads.
- `c/cl_bridge.c`: the AOT asm-reloc drain walked the list from the head on
  every element (O(N^2) with ~11.8k relocs).  A cursor makes sequential drains
  O(N); count is maintained instead of recomputed.

The earlier AOT patch-table validator remains reverted (see part 2).

Verified: bootstrap Errs:0 Warns:1714 x2, verify 0 errors, suite pass=30 fail=1,
15/15 checks pass, GUI rendered + FREEZECHECK=ALIVE, windows cross-check skipped
(no mingw SDL2 config).  Bootstrap ~1858ms median.

### GUI close deadlock and JIT direct calls (2026-11-22, part 4)

**GUI shutdown hang.**  On window close the main thread's `InputLoop()` returns
and stops draining SDL events, but the spawned worker core can still be inside
`UpdateScreen()` -> `SDL_PushEvent()` with `screen_mutex` held.  Once the event
queue fills, the worker blocks; `AiwniosBye()` -> `DeinitVideo()` then blocked
trying to lock that same mutex.  Fixes in `c/windows.c`:
- `video_shutting_down` atomic flag; `UpdateScreen()` returns immediately once
  set, and `DrawWindowNew()`'s `screen_ready` spin is bounded by it.
- `DeinitVideo()` sets the flag first and no longer takes/destroys
  `screen_mutex` (leaving a mutex allocated at process teardown is harmless).
- `InputLoop()` sets `quit=1` on SDL_QUIT so the worker can observe shutdown.

**JIT direct calls.**  `U0 f(){"test\n";}` compiled to `call_indirect` with a
constant callee: the FFI thunk address arrives as an `IC_I64` immediate, but
only `IC_GLOBAL` set `Val.known_addr`, so `call_known()` (E8 rel32) was never
used in JIT code even though AOT used REL32.  `cranelift_backend/src/lib.rs`
now marks low (<2 GiB) `IC_I64` values as `known_addr` (small integers are
never valid code addresses), so JIT emits the same direct `call fn0()` as AOT.
The FFI thunk itself is still required for ABI marshalling.

`tests/check_disasm_speed.sh` hard-coded the old Z80Run code size (0x5561) and
final RET offset; direct calls shrink it to 0x54EE / 0x54ED.  Updated the guard
to the new (stable) values.

Verified: bootstrap Errs:0 Warns:1714 x2, verify 0 errors, suite pass=30 fail=1,
15/15 checks pass (including check_disasm_speed), GUI rendered + FREEZECHECK=
ALIVE, three window-close runs exit promptly.

### Hard exit on close + asm blob frame base in XMM0 (2026-11-22, part 5)

**GUI close still hung intermittently** even after the `video_shutting_down`
flag: the SDL surfaces were gone but returning through `main`/`atexit` could
still block on a worker core or SDL thread unwinding.  `AiwniosBye()` now
terminates outright after SDL cleanup: `while(1) TerminateProcess(...)`
on NT and `fflush(NULL); _Exit(quit_code);` elsewhere (a plain `fflush(NULL)`
before `_Exit` keeps redirected bootstrap output intact).

**Inline asm vs HolyC calls.**  `U0 f(){U8 reg RDI *s="."; XOR RSI,RSI;
CALL &Dir;}` printed "No matching entries" while `U0 g(){Dir;}` worked.
The asm blob with a relocation is emitted as a separate data item called with
`PUSH RBP; MOV RBP,RDI` and the frame base in RDI (SysV arg 0).  Since `s` is
a pinned physical RDI, that call clobbered the value the asm body needs.
The blob call now takes the frame base as an **F64 argument (XMM0)** and its
prologue uses `MOVD RBP,XMM0` (`66 48 0F 7E C5`), leaving RDI/RCX untouched.
The asm example now lists the directory exactly like the HolyC call.  The
`CALL &symbol` relocation still resolves to the direct function address; the
FFI thunk remains only for the HolyC call ABI (addressed in part 4).

A trial change to hand HolyC `orig_fun_ptr` instead of `fun_ptr` in
`ImportSymbolsCB` was reverted — the XMM0 fix alone is sufficient and changing
`exe_addr` globally would break indirect calls through function pointers.

Verified: bootstrap Errs:0 Warns:1714 x2, verify 0 errors, suite pass=30 fail=1,
15/15 checks pass, GUI rendered + FREEZECHECK=ALIVE, 3/3 window closes exit
promptly, asm `CALL &Dir` prints the directory listing.

### Direct inline-asm CALLs and CMake vendored deps (2026-11-22, part 6)

Consulting the pre-Cranelift backend (`git show a7e4df4^:c/x86_64_backend.c`)
confirmed `IC_RAW_BYTES` was memcpy'd straight into the function body; a `CALL
&symbol` became a plain `E8 rel32` and the asm author was responsible for the
calling-convention prerequisites.  The Cranelift path had wrapped relocated
asm blobs in a data item plus a wrapper call (PUSH RBP/MOVD RBP,XMM0/CALL/
POP RBP/RET), so `CALL &foo` cost an extra call and a `reg RDI` was clobbered.

**Changes:**
- `cranelift_backend/src/lib.rs`: in JIT mode, raw asm bytes with ABS/REL
  relocations are emitted inline via `asm_bytes`, preceded by an `AIWN` header
  encoding each relocation (offset, width, kind, addend, synthetic name).
  Names are registered in `call_targets`, and `Context::finalize_relocs()` now
  patches the `E8` disp32 against its final code position.  The data-item +
  wrapper path is retained for AOT and blob-relative FRAME/LOCAL/EXPORT relocs.
  No frame prologue is needed: Cranelift keeps RBP as the frame pointer, so
  `&local[RBP]` in inline asm addresses the same slot as before.
- Vendored fork `emit.rs`: the `RawAsmBytes` emitter parses the AIWN header,
  emits the payload, and calls `add_reloc_at_offset`.  `X86CallPCRel4` uses
  addend **-4** (Cranelift's own call emission convention) -- with addend 0 the
  CALL landed 4 bytes into the target (`&foo+0x0004`), skipping foo's prologue.
- `c/CMakeLists.txt`: the Cranelift staticlib custom command now
  `file(GLOB_RECURSE CONFIGURE_DEPENDS)`s the vendored `cranelift-codegen` and
  `cranelift-codegen-meta` sources.  Previously editing the fork did not
  trigger a rebuild and the C binary silently linked the stale `.a` -- this is
  why several earlier fork-only fixes appeared ineffective.
- Tests with `RET` inside `asm{}` (check_asm_reloc c/d, check_import) now omit
  it: with bytes inline, a `RET` returns from the enclosing function (stock
  TempleOS behavior, as check_asm_reloc(a) already documents), so the trailing
  print correctly no longer executes.

Verified: `asm{CALL &foo;}` now emits a single direct `CALL &foo` (code size
0x21 vs 0x45), a normal `"test\n";` call resolves to `&Print+0x0000`, both
`FOO` and `C_DONE` print.  Bootstrap Errs:0 Warns:1714 x2, verify 0 errors,
suite pass=30 fail=1, 15/15 checks pass, GUI rendered + FREEZECHECK=ALIVE.

### Frame alignment resolved: 0 mod 16, thunk `and rsp,-16` removed (2026-11-24)

Four full-read agents (c/, Src/, cranelift_backend/src/, asm/) established the
alignment model.  CRANELIFT.md "Known limitations" #7 claimed generated frames
were 8 mod 16 and worth normalising — that claim was **stale**.  A scan of all
23,150 prologues in `HCRT2.BIN` found every `sub rsp,N` has `N % 16 == 0` (both
imm8 and imm32 forms); with `push rbp` (8) and a normal `call` entry (rsp%16==8),
generated call sites are already `rsp % 16 == 0`, i.e. the desired state.

The one misaligned path was fresh-task entry: `AIWNIOS_makecontext` seeded rsp at
`(stk+size) & -16` (0 mod 16) and `AIWNIOS_setcontext` enters via `jmp` (no pushed
return address), so task-originated call chains reached C imports 8 bytes off and
made the thunk's `and rsp,-16` load-bearing.  Fixed centrally in
`asm/swapctxX86.s` and `asm/swapctxWIN.s`: `AIWNIOS_makecontext` now does
`lea rdx,[rdx-8]` / `lea r8,[r8-8]`, so **both** callers (`Src/KTask.HC` and
`c/bungis.c`) get callee entry rsp 8 mod 16 like a real `call`, and `Src/KTask.HC`
goes back to passing the plain `(stk+size) & -16`.

**Trap worth recording:** the first attempt put the `- 8` in `Src/KTask.HC` as
`((stk+size)-8) & -16`.  Since the stack top is already 16-aligned, subtracting
8 and re-masking rounds back down to `top-16` — parity stayed 0, no test changed,
and removing the thunk alignment then made *every* `-c` test fault with a
~4600-line stack trace from `__HC_CmpCtrlNew` (bootstrap was unaffected because
it uses the C frontend).  Mask first, then subtract 8 — or, as finally done,
move the whole rule into `makecontext` where it applies to every caller.

With that fixed, removed `and rsp,-16` from both thunk branches in
`c/cl_bridge.c` (SysV and Win64).  The SysV `call body` displacement changed
from `CL_FFI_BODY_OFF - 13` to `- 9` (bytes-before-disp 9 -> 5); `BODY_OFF`
stays 32 so all AOT import slots and the two `push rbp` frames are unchanged —
the latter are still required for `Caller()`/`__CallerBP()` backtraces.  The
hand-written FFI shims (`asm/ffi_call_tos*.s`) needed no edits: they were already
written for correct 8-mod-16 entry; only the two `swapctx*` files changed (in
`makecontext`, not `setcontext` — changing `setcontext` would break every
getcontext/setcontext yield by shifting the restored stack by 8).

Also refreshed the stale `tests/check_raw_bytes.sh`: it looked for the deleted
10-byte movabs PAUSE placeholder; the fork's `asm_bytes` emits `f3 90` directly
(19 present), so the check now counts the PAUSE opcode.

Verification: `timeout 10 ./aiwnios -db` Errs:0 Warns:1714 Code:3BBC28,
verify mode clean, suite pass=30 fail=1 (known `Caller()` depth difference),
15/15 check scripts pass, GUI rendered (14260-byte frame) and
`talons_keys.sh` FREEZECHECK=ALIVE.  Win64 was not re-tested here (no mingw
SDL2 config), but the parity invariant is now caller-side on both ABIs.

## 2026-11-26 — MIR port: bootstrap completes, AOT load still faults

The MIR backend (`c/backend.c` + `c/hash.cc`, vendor/mir) now completes the
bootstrap twice with `Errs:0 Warns:1714` and regenerates HCRT2.BIN. Fixes, all
AIWN-labelled and checked against the Cranelift oracle:

- `combine_substitute`: custom MIR insns (raw bytes, segment loads, atomics,
  blob refs) need hard registers at raw-emission time; post-RA `combine` was
  substituting virtual registers into them and the x64 emitter asserted.
  Custom insns are now excluded as substitution sources and targets.
- `CL_FunNodeArity(fnode.fun)` replaces `CL_GlobalFunArity(fg)` in the direct
  call path (`lib.rs:2798`); the wrong field produced argc=256/1046600 AOT
  "too many call arguments" loops. Extra args are truncated to declared arity.
- C-import calls are `call_indirect` through a `movabs` of the raw host address
  (`lib.rs:2753-2774`). A direct E8 cannot encode a host pointer in the AOT
  blob and was relocated into a random low code-heap function.
- MIR GVN no longer value-numbers custom insns: their identity is in
  `aiwn_imm0/1`, which expression hashing ignored, so two `MIR_AIWN_BLOB_REF`
  to different data items were CSE'd into one load.

`./aiwnios -c -t tests/new t75_tiny.HC` still SIGSEGVs during `LoadPass2`
(IET_MAIN) with our BIN (pass=0 fail=31). Empirical bisection: AOT opt level 1
works; at level 2, skipping `{build_ssa2,gvn,copy_prop,ssa_dce,loop_licm,
conventional_ssa}` works, and re-enabling *either* `ssa_dce` *or* `licm`
reproduces the fault. (STALE: that bisect used a temporary `MIR_AIWN_SKIP`
knob which has since been removed; optimizing must never be disabled.)

Later 2026-11-26 (root causes, fix applied, verification pending):
- MIR `ssa_dead_code_elimination` and `loop_invariant_p` treated AIWN custom
  insns as pure. A `MIR_AIWN_BLOB_REF` feeding only a raw emitter had no
  explicit SSA uses and was deleted along with its relocation site; LICM could
  hoist TLS loads/atomics across calls. Added `aiwn_side_effect_insn_p()` in
  mir-gen.c: custom insns + BITCAST are never deleted or hoisted, DCE's cascade
  preserves their defs, and delete/move sites assert. Also corrected the
  ATOMIC_BIT/RMW operand descriptors (phantom 4th operand removed).
- `IC_SHORT_ADDR` values no longer use a magic `movabs 0x80000000|N`:
  `FillInShortCalls` writes a *relative* disp32, which left a build-time high
  half and produced the observed call to 0x48200000. They now use the
  oracle's colocated sym_ref shape (`DK_SHORT` blob item + `lea r,[rip+disp32]`
  site registered with `CL_AddShortRef`).
- All aiwnios runs now use `-d` with `timeout <= 5s`; full regeneration and
  `tests/run.sh` are deferred to the harness. No runaway logs were created.

## 2026-11-27 (MIR port state — see MIR_BACKEND_STATUS.md for full detail)

- MIR backend is the default, fully bootstrapped: two `-db` runs
  `Errs:0 Warns:1714 Code:4C9208 Size:5852D2`; `tests/run.sh` pass=30 fail=1;
  all 16 `check_*.sh` pass; GUI renders on Xvfb :99. Non-GUI runs use
  `-d` with `timeout <= 10s` (the old `<=5s` rule is STALE).
- Cranelift oracle divergences deliberately approved by the user: TempleOS
  RAX rule (last expression of a function body, even in U0, leaves value in
  RAX) and non-defaulted `switch [x]` (unconditional computed jump through a
  table of case labels, no bounds check/trap). Everything else follows the
  oracle; a full audit found no likely-to-matter divergence in exercised paths.
- Opt level is always 2. The verifier false positives were a checkpoint bug,
  not missing patterns. Level 2 exposed and fixed a `setcc` REX encoding bug
  in the atomic-bit emitter (output looked like CP437 garbage but was stale
  x86-64 code bytes) and missing hard-register clobber modeling for raw asm.
- No UTF-8 library is needed: the garbage-byte investigation found no text
  conversion on the print path, pure-ASCII source, and byte-exact matches
  between the "garbage" and emitted machine code.
- AVX-aware bitcasts: VEX VMOVQ on AVX hosts, SSE2 MOVQ otherwise; CPUID is
  queried directly (glibc's auxv-based detection is wrong under qemu-user),
  with `AIWN_NO_AVX=1` override. qemu-x86_64 with that override bootstraps
  cleanly and shows `MOVQ=227, VMOVQ=0` — non-AVX path verified.
- Inlining: neither this build nor the Cranelift oracle inlines calls; `Uf()`
  symbolizes CALL targets via `%P`/FunSeg. Vendored Cranelift `inline.rs`
  provides inlining-as-a-library with NO heuristics and the normal pipeline
  never invokes it. Do not invent a heuristic without user direction.
- Allocator: evaluating vendored mimalloc as a system-malloc override while
  keeping Aiwnios's CHeapCtrl ABI, 56-byte CMemUnused header, MSize, bounds
  checker, and low-32 RWX code heap. Prior measurement of mimalloc as a Rust
  global allocator was ~0%; slabs already fixed the backing-churn bottleneck.
- Backburner DONE: MIR now emits directly into a slab-backed RWX buffer
  (`MIR_gen_set_code_buffer_reserve`, commit 56be7bf) — no temporary buffer
  or memcpy. Win64 slabs are reserved with `MEM_RESERVE|PAGE_NOACCESS` and
  committed per chunk at carve time (0952451/42e2b68), verified under MSYS2
  with real mingw-w64; PAGE_GUARD/chkstk was investigated and rejected
  (guard auto-advance is stack-only and `dbg.c` owns the first VEH).
  Large POSIX chunks now use anonymous mmap instead of calloc.
- Cosmopolitan investigation: the ~14x page-fault blow-up was Aiwnios's own
  slab path being compiled out because cosmocc undefines `__linux__`; after
  fixing that guard and GS/TLS ownership, Cosmo+mimalloc is ~13% slower than
  glibc+mimalloc. Cosmo's `madvise` rejects `MADV_HUGEPAGE` (no THP).
- Allocator override (vendored mimalloc v3.7.1, commits 98d041d + 08db19a)
  is functionally clean but ~10% slower at bootstrap (3976 -> 4371 ms
  median). Investigation ongoing: WSL's mmap semantics may be the cause
  (Windows routing/indirection changing arena reserve/commit cost). The user
  leans toward keeping the override because system libc malloc is untrusted.
- Experiment (isolated clone `~/devel/aiwn-cosmo`): link Aiwnios against
  Cosmopolitan **libc only** (not APE/its runtime) and A/B bootstrap timings.
  Motivation: Cosmopolitan focuses heavily on libc performance; replacing
  glibc entirely might beat both the default and the mimalloc-override builds.
  RESULT: not viable. `cosmopolitan.a` builds standalone, but a normal ELF
  needs Cosmo's APE CRT/linker script; without it `__libc_start_main` is
  undefined. With APE, 288 undefined symbols remain (SDL2 DSO, libstdc++,
  glibc-internal symbols, libnuma). No Cosmo-linked binary to time; report
  in `~/devel/aiwn-cosmo/COSMO_LINK_REPORT.md`.
- Inlining: name-keyed AIWN passes now active on BOTH backends. Address-based
  matching was rejected (recycled code addresses corrupted the self-hosted
  compiler by inlining `HashAdd` into `ImportSymbolsCB`).
- Final global LTO (`AIWN_LTO`, default ON) applies IPO to all targets;
  half-LTO aborted under Clang in `Misc_Caller()`. Abseil is trimmed at the
  vendored declarations to 6 objects (LTO ON) / 74 (LTO OFF); `c/hash.cc`
  uses `absl::Hash<string_view>` (~2-8% faster lookups than FxHash).
- Cranelift GUI blank background was an undeclared RAX clobber in the variadic
  AX `asm_bytes` override: RAX held GrPrint3's CDC*, overwritten with 0x100.
  Vendored fork now has `asm_bytes_clobber_rax`. F64 params/locals stay in XMM.
- MIR GUI fast flashing / broken CPU counters: AOT direct calls (`IC_SHORT_ADDR`)
  passed F64 args in GPRs while callees expected XMM, corrupting Clamp/Max and
  WinMgr timing math. Fixed; CPU counters and ~30/s redraw rate match stock.
- MSYS2/mingw-w64: global LTO, Cranelift builds and bootstraps with stable rust
  after dropping nightly-only `-Z threads`/unsupported `-C relro-level=off`.
  MIR needed explicit zero-init of AIWN direct-emission fields in target_ctx
  (Windows heap fills fresh allocations with 0xBAADF00D) and `MIR_BSTART/BEND`
  scoping of C-import arg-array allocas (Win64 shadow space was balanced but
  the arg alloca leaked per loop iteration, overflowing the task stack). Both
  fixed; Windows MIR bootstrap reaches Errs:0 Warns:1714.

## 2026-11-28 (Stage 3 direct handoff, second attempt — unfinished)

Worktree `/tmp/opencode/ir-stage3fix` (branch `stage3-direct-ir`) now has a
WIP implementation of the direct handoff on top of `b2774b6`:

- `Src/KernelA.HH`: `CIRNode.misc2/3/4` are now `ic_class`/`ic_fun`/`ic_dim`
  (C-contract class/fun/dim pointers for every opcode); `CCodeMisc` is the
  C layout; `CIRArray` carries `c_borrowed` so C borrows the array and HolyC
  keeps `cc->ir` live until `CirFreeAll`.
- `Src/CompilerA.HH`: `CirChunkAlloc` follows C's `n = highest index`
  convention (fixed an off-by-one that crashed `CL_GetFuncInfo` at a chunk
  boundary, c/cl_bridge.c:133), and the `__HC_CurIR` global is GONE:
  `CirArg1Cls/2Cls` and the setters take `cc` explicitly.
- `Src/AIWNIOS_PrsExp.HC`, `Src/AIWNIOS_CodeGen.HC`, `Src/CMain.HC`,
  `Src/PrsStmt.HC`, `Src/PrsVar.HC`: every node-array read is now
  `cc->ir->node[...]`; `AssignRawTypeToNode`, `ICNext`, `RPNNext`, `RPNArgN`,
  `DumpRPN`, `RPNDel`, `CirInsAfter/Before`, `CirRem` all take `cc`.
- `Src/AIWNIOS_CodeGen.HC:AiwniosDirectConvert()` rewrites the few
  HolyC-only opcodes in place (FRAME→BASE_PTR, REG→IREG/FREG,
  ADDR_IMPORT→RELOC/I64/SHORT_ADDR, FS/GS→RELOC+I64+__IC_CALL,
  BR_ZERO/NOT_ZERO, __PP/__MM, ASM→LABEL+RAW_BYTES, switch misc lo/hi and
  patch addresses) — no C IR builder calls and no per-node FFI.
- `AiwniosPrologue()` emits C prologue opcodes in reverse insertion order so
  execution order is SET_FRAME_SIZE, dest/ARG pairs (fixed the WIP's
  `prologue arg dest out of range`, c/backend.c:2299).
- `c/cl_bridge.c`: `CountProArgs` and `CL_GetFuncInfo` iterate `a->order[]`
  instead of all arena slots (HolyC shares one arena across nested compiles).
  This is the one C behaviour adjustment; no C struct/enum/backend change.

Remaining blocker: bootstrap still aborts. With the ir-widen HCRT2.BIN
driver we reached `MIR backend: raw asm: null/empty blob`; with the
ir-base driver the same source produces empty `FN[]:SEQ:` dumps and a JIT
crash in `QueDel`. The available prebuilt HCRT2.BIN files each encode a
different compiler layout/raw-type contract than `b2774b6`, so the first
bootstrap cannot be driven reliably from any of them; a matching
`b2774b6` boot binary is needed. No wrapper/handoff code was reintroduced.

## Evidence-only check: `CirAt`/IR helpers are inlined (2026-11-28)

Task-list item 4 asked for an evidence-only check that the small IR helpers
(`CirAt`, `CirInsBefore/After`, `ICNext`) are inlined into their callers, with
no code change based on the result.  Evidence from the current MIR/HCRT
binary, using the HolyC disassembler in `-c` mode:

```
$ printf 'Uf("AiwniosCompile");\n' > irc-inline.HC
$ ./aiwnios -c irc-inline.HC | grep 'CALL I32 &'
# 15 CAlloc, 5 StrNew, 3 QueIns, 3 MemCpy, ... but ZERO CirAt / CirIns* /
# ICNext / RPNNext calls (4079 disassembly lines, Code Size:4430)
```

`AiwniosCompile` is the main consumer of those helpers (the frame-offset
remap, the F64 retype walk, `AiwniosDirectConvert`, and bounds-check
insertion).  The absence of any `CALL I32 &CirAt`/`&CirIns*`/`&ICNext`
target in its disassembly means MIR inlined them (the helpers are tiny and
level-2 optimization is mandatory).  No source change was made from this
check.
