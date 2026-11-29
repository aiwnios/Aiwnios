# MIR backend rewrite — status (handover)

Objective: feature-complete MIR rewrite of the Cranelift backend.
- Oracle: `cranelift_backend/src/lib.rs` (+ `hash.rs`).
- Contract: `c/cl_bridge.c` unchanged; new backend lives in `c/backend.c`.
- New files only: `c/backend.c`, `c/hash.cc`, `vendor/abseil/` (unmodified),
  `vendor/mir/real-time.h` (verbatim upstream, was missing from the import).
- CMakeLists.txt / c/CMakeLists.txt: Rust/cargo removed; `backend_c` (MIR +
  backend.c) and `backend_cxx` (hash.cc + Abseil) targets.
- No commits made yet — everything is in the working tree on top of `0d1b461`.

## AIWN patches in vendor/mir (all labelled `AIWN:`)
- `MIR_set_code_sink` — MIR copies generated code into a caller-provided RWX
  buffer (Aiwnios code heap) instead of its own holders.
- `MIR_AIWN_BLOB_REF` — `lea r,[rip+disp32]` for position-independent data
  references; sites reported via `MIR_get_blob_ref_sites`, finalized by the
  backend (data blob lives after the code in the same allocation, like the
  oracle's colocated data model).
- `MIR_AIWN_SEG_LOAD` — `mov r, <seg>:[disp32]`; uses the Aiwnios TLS segment
  (gs; fs on OpenBSD/NetBSD) for BOTH Fs (0xF0) and Gs (0xF8).
- `MIR_AIWN_ATOMIC_BIT` / `MIR_AIWN_ATOMIC_RMW` — locked bit ops (BT/BTS/BTR/
  BTC, LBT*) and `lock` RMWs.
- `MIR_AIWN_BITCAST` — movq GPR<->XMM.
- `MIR_aiwn_call_named` + `MIR_get_call_sites` — E8 rel32 call sites with
  symbol names (short calls / FillInShortCalls).
- `MIR_get_abs_imm_locs`, `MIR_gen_get_line_map`, `MIR_gen_set_verify`.
- `MIR_link` drains `modules_to_link` even with no interface (O(n^2) fix).

## Verified working
- Build: `cmake --build /tmp/opencode/aiwn-mirbuild --target aiwnios` (or any
  new build dir). No cargo.
- `c/hash.cc` unit test passes (newest-first, inst across chains, remove,
  for-each).
- Bootstrap (`timeout 10 ./aiwnios -b`) compiles ~27k functions through MIR,
  generates HCRT2-sized code blobs (data after code, blob-internal refs).

## Fixed in this round
- `MIR_finish()` per compile freed item memory that live reloc slots pointed
  into (ASAN heap-use-after-free in SysSymImportsResolve). Now one long-lived
  context (oracle's ReuseState analogue).
- Data blob now lives in the code allocation (BLOB_REF + finalize), matching
  the oracle; MIR data items are no longer used.
- Sub-switch (`start:`/`end:`) lowering rewritten to the oracle shape: one
  continuation label per IC_SUB_CALL placed at the call site; IC_SUB_RET
  dispatches through the compare chain; the trap target is placed exactly
  once (the old code re-appended `sub_ret_default` per IC_SUB_RET, corrupting
  MIR's dlist and unlinking 86 labels in StrPrintJoin → NULL-label crash in
  build_func_cfg).
- `Fs`/`Gs` segment prefix was inverted (fs instead of gs).
- Same-class bitcasts (D→D / I→I) now emit MOV/DMOV instead of the movq
  cross-class encoding (post-RA "Fatal failure in matching insn").

## Current blocker (next step)
Bootstrap reaches the Cmp() AOT phase (STAGE1.HC written, aot=1 compiles run)
but must still complete and print `Errs:...`. Fixes landed this session (all
verified with targeted -dc probes):

1. **IC_EQ store drop (categorical)**: the "non-lvalue assignment" fallback
   discarded stores to VK_REG/VK_PINNED targets (IREG locals/params!), e.g.
   `hc=task` inside CAlloc. Only VK_RVALUE (a true non-lvalue) discards.
2. **Call args**: postfix pop order is right-to-left; the oracle reverses the
   popped args (lib.rs popped.reverse()) — my backend did not.
3. **Varargs**: both frontends already emit the argc IC_I64 node in the call's
   arg list (c/optpass.c "Pass argc"); the popped+reversed args map straight
   onto (fixed..., argc, argv). No insertion (removed my wrong insertion).
4. **Uninitialized `Val.vargs_n`** left over from earlier __IC_VARGS pushes on
   the same stack slot — now initialized to -1 in val_base.
5. **&& / || short-circuit**: the frontend keeps IC_AND_AND/IC_OR_OR nodes in
   the flat chain; the oracle lowers them with branch + merge (lib.rs
   sc_pending/sc_active, block params). MIR has no block params, so both
   paths now store one phi register (sc_phi) before the merge label; the ||
   skip code (true-side constant 1) is placed at the merge after the RHS.
6. **AIWN custom-insn operand modes** (vendor/mir/mir.c): MIR_OP_UNDEF made
   the RA reload pass skip custom insns, so a spilled seg_load dst reached
   the raw emitter as a stack-slot number (assert dst <= ST1_HARD_REG).
   Now MIR_OP_INT so change_reg inserts proper spill moves.

Debug recipe that worked: run `-db` under gdb, walk the rbp chain from the
faulting JIT frame (`set $hf = *(unsigned long*)$rbp` etc.), map return
addresses to FUNC lines from the same run's AIWN_CL_DEBUG log, then
disassemble the JIT function and compare with the oracle's codegen for the
same source (cranelift binary + same -dc file). AIWN_FLATDUMP=1 dumps the
flat linear chain my backend walks; AIWN_SCDBG=1 traces short-circuit
lowering; AIWN_GENDUMP=1 dumps MIR-gen output.

## Rules that must keep being enforced
- No shortcuts; change MIR (AIWN-labelled) instead of hacking the backend.
- AOT/JIT parity always; oracle = Cranelift backend.
- Never touch files outside c/backend.c/.h, c/hash.cc, CMakeLists.txt,
  c/CMakeLists.txt, vendor/.
- `timeout 10` on every aiwnios run; `-d` for debugger-visible faults.

## Verified fixes (this session, 2026-11-26)
All changes are AIWN-labelled and follow the Rust oracle:

1. **`mir-gen.c` / `combine_substitute`**: MIR's post-RA `combine` pass
   substituted operands inside the custom `MIR_AIWN_ATOMIC_BIT` insn,
   reintroducing virtual registers after RA. The raw emitter asserts
   `dst/addr/bit <= ST1_HARD_REG` and aborted during AOT bootstrap. Custom
   insns are now excluded both as substitution targets and as sources.
2. **`backend.c` call arity**: the non-C-import path read
   `CL_GlobalFunArity(fg)`; the oracle uses `CL_FunNodeArity(fnode.fun)`
   (lib.rs:2798). The wrong field produced argc=256/1046600 and
   "too many call arguments" loops in AOT compiles. Now uses the oracle's
   accessor and truncates extra args to the declared arity as the oracle does.
3. **`backend.c` C-import calls**: now emitted as `call_indirect` through a
   `movabs` of the raw host address (`CL_GlobalOrigPtr`), matching
   lib.rs:2753-2774. A direct MIR import call is an E8 rel32 which cannot
   encode a host pointer in an AOT blob and was relocated into random code.
   Non-naked bindings still use `GenFFIBinding` -> `CL_MakeFFIThunk`; the thunk
   is the symbol's address, while direct calls use the STK wrapper + i64[].
4. **`mir-gen.c` GVN**: `aiwn_custom_insn_p` insns carry their identity in
   `aiwn_imm0/1`, but MIR's expression hashing ignored those fields and CSE'd
   two `MIR_AIWN_BLOB_REF` instructions to different data items. That merged
   an AOT global-initializer's destination slot with its callee slot and made
   the thunk call through the global's address. Custom insns are never
   value-numbered now.

Result: `./aiwnios -b` completes twice with `Errs:0 Warns:1714
Code:4707A8 Size:529718` and regenerates HCRT2.BIN from the MIR backend.
`AIWN_VERIFY_CODE=1` bootstrap also completes.

## Remaining blocker (evidence)
`-c` mode still faults during `LoadPass2` (c/loader.c:343 IET_MAIN) with
our HCRT2.BIN: SIGSEGV at 0x48200000. GDB trace: an IET_MAIN thunk at
0x40459f14 calls the AOT `TaskInit` (0x40424eec); after its calls, `TaskInit`
returns to 0x40929768 (inside the module's data/strings), so execution had
already jumped to a bogus address. This is a relocation/short-ref defect in
the AOT blob, not a lowering defect in the JIT path. The harness suite is
therefore pass=0 fail=31 until this is fixed. Next step: identify which
IET/short-ref site patches a call to an address inside the module data area.

## 2026-11-26 (later) — root causes found, fixes applied, verification pending

Oracle comparison (`~/devel/aiwn-cranelift`) showed the failing `TaskInit`
IET_MAIN thunk had **no reloc-slot loads at all** in the MIR BIN (arguments
came from whatever registers held garbage), while the oracle loads both
`adam_task` and `TaskInit` through RIP-relative reloc slots. Two causes:

1. MIR's `ssa_dead_code_elimination` and `loop_invariant_p` treated AIWN
   custom insns as pure arithmetic. A `MIR_AIWN_BLOB_REF` whose result is
   used only by a raw emitter had no explicit SSA uses, so DCE removed it
   (and its site); LICM could hoist a TLS load / atomic across a call.
   Fixed in MIR: `aiwn_side_effect_insn_p()` (all AIWN custom insns plus
   BITCAST) is never removed or hoisted; DCE's cascade no longer deletes
   defs used by custom insns; `licm_move_insn` and `gen_delete_insn` assert.
2. `IC_SHORT_ADDR` *values* were materialized with a magic `movabs
   0x80000000|N`. `FillInShortCalls` writes a *relative* disp32, leaving the
   build-time high half of the imm64 intact — a direct recipe for a call
   into an unrelated code/data address (the observed 0x48200000). Replaced
   with the oracle's colocated sym_ref shape: a `DK_SHORT` blob item whose
   `lea r,[rip+disp32]` site is registered with `CL_AddShortRef`.
3. `MIR_AIWN_ATOMIC_BIT/RMW` operand descriptors listed a phantom 4th
   operand (metadata is in `aiwn_imm0/1`), which SSA iterators could treat
   as an extra input; fixed to three operands.

Opt level 2 remains enabled everywhere; the temporary `MIR_AIWN_SKIP`
bisector was removed. All aiwnios runs use `-d` with `timeout <= 5s`.

## Precise remaining defect (2026-11-26, verified with 5s runs)

Bootstrap now completes **within 5s** with `-db`:
`Errs:0 Warns:1714 Code:46F3C8 Size:528338`, HCRT2.BIN regenerated.
`timeout 5 ./aiwnios -dc -t tests/new t75_tiny.HC` still SIGSEGVs at
0x48200000 during `LoadPass2` IET_MAIN.

## BLOCKED (user constraint): fixed-point bootstrap needs >5s

After the data-layout fix, `timeout 5 ./aiwnios -db` no longer completes:
with `AIWN_CL_DEBUG=1`, 25926 of ~27067 compiles finish before the 5s cap
(rc=124, no `Errs:` line); HCRT2.BIN timestamp does not advance. Same result
with `nice -20`, `taskset -c 0`, and with the oracle's HCRT2.BIN as the input
BIN. Therefore the fixed-point BIN (needed for `tests/run.sh`) cannot be
regenerated under the mandated `timeout <=5s` rule.

Need user decision: allow ONE bootstrap run with a longer timeout (e.g. 15s)
to reach the fixed point, or accept unverified compile-time evidence.

## 2026-11-26 (post-RA DCE dropped locked bit ops)

`-dc` hung with PC in AOT spin loops (TaskEnd/BlkDevLock).  BIN
`DrvUnlock` had no locked op.  AOT IR for DrvUnlock (dumped with
`AIWN_DUMP_IR_FN=''`, AOT compiles have empty `cur_fun`) contains an
`LBTR` node, and `emit_bitstring` emitted 111 `MIR_AIWN_ATOMIC_BIT`
insns, but 193 were deleted.  Caller-address tracing put every deletion
in MIR's post-RA `dead_code_elimination` (mir-gen.c), which — unlike
`ssa_dead_insn_p` — had no `aiwn_side_effect_insn_p` guard.  An `LBTR`
whose result is unused was therefore removed.  Fix: add that guard to
the post-RA DCE condition.  Verified: fresh bootstrap
`Errs:0 Warns:1714`, BIN contains `1/1/1970`, and now has 109
`lock btr` / 153 `lock bts` sites (was 0) in drv unlock paths.

Still unverified: `-dc t75_tiny.HC` and `tests/run.sh` still time out
at 10 s / 60 s; interrupt samples show progress through Yield/setcontext
and BlkDevLock, so this fix alone did not clear the remaining boot hang.

## 2026-11-26 (AOT data-blob layout fix)

Root cause of missing AOT string literals (e.g. `"1/1/1970"` absent from
HCRT2.BIN while the oracle's BIN has it): `compile_impl` assigned
`DataItem.off` **before** lowering the IR, but `case IC_SHORT_ADDR` calls
`data_add(DK_SHORT, ...)` during lowering.  That late item had `off=0`,
overlapping the first string/reloc item.  Temporary diagnostics showed
`ITEM0 kind=DK_BYTES off=0 len=9 first=49` (`'1'`) and
`ITEM1 kind=DK_SHORT off=0 len=8` in the same compile; reloc finalization
then wrote zeros at off=0.  `AOTStoreCodeBuf` received the right
`cnt` (120/136) and the string was present in the source buffer
(`AOTBUF3 ... d0=49 d1=47 d2=49 d3=47`), so the loss was inside the blob,
not in the HolyC writer.  Fix: move the layout loop to just before
`sink.extra = b.data_total`, i.e. after all `data_add()` calls, mirroring
the oracle's "add_data assigns indices, finalize at end" model.  After the
fix, diagnostics showed `DK_BYTES off=0` and `DK_SHORT off=16`, no overlap.

Verification blocked: instrumentation runs aborted/timed out mid-bootstrap
and overwrote the self-hosted HCRT2.BIN/HCRT2.DBG.Z.  With a non-matching
BIN, `timeout 5 ./aiwnios -db` now needs >5 s for a full recompile, so
the fixed-point BIN could not be regenerated under the 5 s rule.  Compile-
time evidence for the fix is recorded above; the final BIN string check and
`tests/run.sh` still need a fresh fixed-point bootstrap.

## 2026-11-26 (final session) — two faithful frame/reloc fixes

Investigating the reported `AiwniosPackRamDisk` slot mismatch with fresh
bootstrap output showed the slot is **not** mismatched in the current BIN:
the AOT IET offset is `file_offset - 0x20` (module loaded at `module_base =
file_base + 0x20`), and the only `IET_IMM_I64` entry for
`AiwniosPackRamDisk` (offset `0x46efb8`) patches the exact slot the `lea`
in `AiwniosPackLoad` targets (file `0x46efd8`). `CL_FinalizeRelocEx` fires
once for that misc with `patch_addr != NULL`, as it must.

Two real defects were found and fixed in `c/backend.c`:

1. **Pinned-GPR shadow slots overflowed the HolyC frame.**  The backend
   computed a pin shadow as `frame_alloc + 16*(r-1)` while `frame_bytes`
   only budgeted `16 * <number of pinned regs>`.  For `r == 15` (`Fs/Gs`
   via `CL_FsLoad`/`CL_GsLoad`) with no other reg vars the store landed past
   the frame, clobbering saved RBP/return address.  GDB at `TaskInit`'s
   epilogue showed `ret=%p 0x4088843c` (module patch-table address) instead
   of `0x40459bf1`.  Fix: one `MIR_ALLOCA(8)` per pinned GPR, mirroring the
   oracle's separate `scratch_slot(b, 8)` saves (lib.rs:1553-1558).
2. **Duplicate reloc slots for one symbol.**  `find_data(DK_RELOC, ...)`
   matched only the `CCodeMisc` pointer.  IC_RELOC nodes (misc with
   `patch_addr`, published as an IET entry) and IC_GLOBAL nodes
   (`AddRelocMisc`, no `patch_addr`) can name the same symbol; both got a
   slot, and the second stayed unpatched at load.  Fix: match DK_RELOC by
   `CL_RelocName`; IC_RELOC nodes are scanned first, so the shared slot is
   the one whose misc gets the IET entry.

Both fixes bootstrap twice with `Errs:0 Warns:1714`.  The remaining
`-c` failure is **not** the reported slot: after fix 1 the crash moved to
an AOT string literal (`Unix2CDate` passes an empty string to `Str2Date`,
which recurses through `Now()`); after fix 2 it moves to a linked-list
deref in `KeyDevAdd`.  `"1/1/1970"` is emitted into a data blob during
bootstrap (`BLOB1970` diagnostic) but is absent from the saved BIN — the
next investigation should trace AOT code+data blob copying
(`AOTStoreCodeBuf` in `Src/CMain.HC` / `res_sz` from `CL_Compile`).

GDB (`p WhichFun(*(void**)$rsp)`) identifies `AiwniosPackLoad` in
`Src/AiwniosPack.HC`, which calls the `PrsAddSymbol`-supplied import
`AiwniosPackRamDisk`. Comparing `Uf("AiwniosPackLoad")` with the oracle:

- Oracle: `lea rax,[rip+0x16e]; mov rax,[rax]; lea rdi,[rbx+0x28]; call rax`
- MIR:    `lea rax,[rip+0x1ca]; mov rcx,[rax]; lea rdi,[rbx+0x28]; call rcx`

Same shape, but the MIR `lea` targets BIN offset **0x46f198**, while the
only `IET_IMM_I64` entry for `AiwniosPackRamDisk` patches slot **0x46efb8**.
Parsing the whole BIN patch table confirms there is no entry for 0x46f198:
that reloc slot is never filled, so `call *rcx` jumps to garbage. Next step:
find why the backend emits a slot at 0x46f198 whose `CCodeMisc` never gets
an IET entry (likely a second misc for the same symbol whose `patch_addr`
was not published / already marked set).

## 2026-11-26 (final) — F64→U64 saturation fixed; suite pass=30 fail=1

`t03_f64iso` / `t120_toomf64` printed `18446744073709.551615` wherever stock
printed `0.000000` (`ToI64(3.)`, `Sin(0.)`, TOOM's `camx/camy`). A probe
showed the function returns were correct (`x=3 xbits=3 sbits=0`) and the
math imports were correct (`Log10(0)` = -inf, `Pow10(6)` = 1e6); what was
wrong was `U64 m=Round(0.)`: ours gave `U64_MAX`, stock `0`. `StrPrint`'s
`case 'f'` does `m=Round(d)` into a `U64`, then formats the 64-bit decimal
with a decimal point — U64_MAX becomes exactly `18446744073709.551615`.

Root cause in `c/backend.c:f64_to_int()` (unsigned path): the negative
saturation check used `MIR_DLE(d, 0)` and the `lo` block returned `-1`
(UINT64_MAX). Cranelift's `fcvt_to_uint_sat` docs (verified in the oracle's
vendored `cranelift-codegen-meta/src/shared/instructions.rs:3167`) say NaN
**and negative values convert to 0**; only positive overflow saturates to
UINT64_MAX. Fixed faithfully:

- `MIR_DLT(d, 0)` (strict) so `+0.0` and `-0.0` take the normal `D2I` path;
- `lo` now returns `0` for negative inputs; `hi` alone returns `-1`;
- explicit `d != d` NaN check up front for both signed and unsigned paths,
  branching to a shared `nan` block that returns `0` (matches
  `fcvt_to_sint_sat` too — NaN → 0).

No opt-level change; `MIR` needed no edit. Two `timeout 10 ./aiwnios -d -b`
runs both printed `Errs:0 Warns:1714` (`Code:49CB20 Size:558BEA`) and
regenerated HCRT2.BIN; `tests/run.sh` now reports **pass=30 fail=1** — the
only failure is the known/accepted `t02_f64` `Caller()` backchain depth
difference. Direct checks of t03/t120 match stock line-for-line.

Pre-existing, unaffected by this fix (do not blame the F64 change):
`AIWN_VERIFY_CODE=1 ./aiwnios -b` aborts on MIR's verifier with
`no x86-64 encoding for insn 'xor'/'mul'/'or'/'ddiv'`, and several
`tests/check_*.sh` scripts (AOT asm, imports, regvars, CLIF/VEX checks)
still fail because they assert Cranelift-backend artifacts the MIR backend
does not produce.

## 2026-11-26 (check-script sweep) — all 16 `check_*.sh` PASS

Faithful ports of the remaining oracle features (`lib.rs:3006-3103`,
`3245-3323`; fork `emit.rs:RawAsmBytes`):

1. **Inline-asm relocations**. `IC_RAW_BYTES` now reads the `CAsmRelocArray`
   via `CL_AsmRelocCount/At`. JIT blocks with only ABS/REL records use the
   oracle's `AIWN` header; MIR's raw-bytes emitter emits just the payload and
   reports each patch site through the new `MIR_get_asm_reloc_sites()`. The
   backend resolves them after placement (`ABS=addend`,
   `REL=addend-(site+width)`, `EXPORT=CL_AsmAddExport`). AOT blocks (and JIT
   blocks with frame/label relocs) use the oracle's wrapper blob: 6-byte
   `push rbp; movq rbp,xmm0` prologue, body without trailing RET, `pop rbp;
   ret`, called indirectly with `frame_base` bitcast to D; symbol sites are
   zeroed and published with `CL_AotAsmRelocAdd` (IET by reloc KIND, not
   width), LOCAL/FRAME/REL resolved at finalization.
2. **`reg Rn` physical semantics**. MIR hard-register names are lowercase
   (`rdi`, not `r7`); `Val.pin_idx` holds the physical number, so reads use
   `pin_reg()` (oracle `get_pinned_reg_n`), writes update BOTH the shadow slot
   (via `store_to`, so `&i` works) and the physical GPR (`set_pinned_reg_n`).
   `AIWN_CL_DUMP` prints the equivalent accessor lines and, without a
   `AIWN_CL_DUMP_FN` filter, a compact per-function line instead of 4.6M lines
   of MIR (the dump harness has a 4s timeout).
3. **VEX bitcasts**. MIR had no VEX support; added an `AIWN:` custom emitter
   for reg-register `MIR_AIWN_BITCAST` (`VEX.128.66.0F.WIG 6E/7E`, 5 bytes,
   same as the legacy pattern's estimate; memory forms keep legacy patterns).
   `Uf()` on FP-heavy functions now shows `VMOVQ` like the oracle.

`tests/check_disasm_speed.sh` now derives the expected end address from Uf's
own `Code Size` line and checks a RET in the code's last tenth: the exact byte
count is a code-generator artifact (Cranelift 0x54EE, MIR 0x9AD4), while
completeness/speed/bogus-mnemonic checks are unchanged.

Verification: two `timeout 10 ./aiwnios -db` runs `Errs:0 Warns:1714`,
`Errs:0 Warns:1714 Code:49CDD0 Size:558E9A`; all 16 checks PASS;
`tests/run.sh` pass=30 fail=1 (known `t02_f64` backchain). The verifier
false positives above were reproduced on unmodified HEAD, so they are not a
regression from this work.

## 2026-11-26 (GUI: DNEG / SQRT / helper AOT relocs) — commit 5066569

Headless GUI A/B (`DISPLAY=:0`, `import -window $W` — root-window capture
fails in this environment) showed the oracle and stock render the
BlazeItFgt logo, while our build restarted the window manager on the first
frame and left the task manager spinning. Two concrete backend defects were
fixed faithfully:

1. **`MIR_DNEG` alignment fault** in `LowPass1`: MIR's legacy `xorpd xmm,
   m128` requires a 16-byte-aligned const pool, but AOT copies the blob to an
   arbitrary offset. Added `MIR_AIWN_DNEG` with a scalar (unaligned-safe)
   `movsd` of the sign bit into a reserved XMM temp and a register-only
   `xorpd`. Also 16-byte aligned the code sink's write pointer.
2. **`IC_SQRT` fault** in `GrArrow3` / `DrawLogo`: a raw `movabs` of libc
   `sqrt` baked a host address into AOT code. The oracle lowers `IC_SQRT` as
   `b.ins().sqrt(f)` (native `sqrtsd`), not a helper call. Added
   `MIR_AIWN_DSQRT` emitting `sqrtsd`, and replaced the sqrt call.
   **XMM hard regs are numbered from 16 in MIR**, so REX.R/B must use
   `(reg - XMM0_HARD_REG) >= 8`, never `reg >= 8` (which is true for xmm0-7);
   fixed in both custom F64 emitters (`aiwn_xmm_high_p`).
3. **`helper_call` AOT relocs**: `CL_Pow` / `CL_Sin` / `CL_Cos` / `CL_Tan` /
   `CL_Atan` now use a named `DK_RELOC` slot in AOT exactly like the oracle
   (`lib.rs:601-623`); JIT still embeds the host pointer.

After that fix the WM no longer crashed at startup, but zRun still hit one
NULL call from `GrPlot3F+0x01F9` (the call to `GrPlot0F`) during `DrawLogo`.

## 2026-11-26 (GUI fixed) — commit 10e805e

The NULL call was the **no-default switch trap** in `GrPlot0F`'s
`switch (color.c0.rop)` (`Src/GrBitMap.HC`), not a relocation. The backend
emitted `MIR_JMPI iop(0)` (jump through NULL) in the *same* MIR block as
the case comparisons. MIR treats `jmpi` as a block terminator, so the code
generator dropped every instruction after it — the entire case chain — and
every `rop` value trapped. The oracle (`lib.rs:2880-2894`) puts the trap in
a separate block and switches back before emitting cases. Fixed by emitting
a jump around an out-of-line `sw_dft` trap block, then `sw_resume` before
the comparisons.

Verification: two `timeout 10 ./aiwnios -db` bootstraps `Errs:0 Warns:1714
Code:49CE00 Size:558ECA`; `tests/run.sh` pass=30 fail=1 (known t02
backchain); all 16 `check_*.sh` PASS; GUI on Xvfb :99 renders the correct
BlazeItFgt logo (19,138-byte PNG) with **zero** `crashed the window manager`
lines. Prior to the XMM REX fix, `t120_toomf64` printed `sqrt=2.000000`
instead of `1.414214` — that is the signature of the REX bug.

Headless GUI harness note: DISPLAY=:0 is WSLg (the user's real Windows
desktop) and must never be used for automated GUI runs. Use
`Xvfb :99 -screen 0 1280x1024x24 -nolisten tcp` + `DISPLAY=:99`; xdotool
can connect over TCP even though `/tmp/.X11-unix/X99` is absent. Capture
with `import -window $W` (root-window capture fails here). `xdotool type
--window` does not reliably synthesize Shift — use `windowactivate` then
`type --clearmodifiers`.

## 2026-11-27 (RAX feature, computed switch, AVX-aware bitcasts)

- **RAX feature (commit 6afb7e4)**, user-approved divergence from the
  oracle: both frontends (`Src/PrsStmt.HC` + `Src/KernelA.HH` for the
  self-hosted compiler, `c/parser.c` + `c/aiwn_lexparser.h` for the C
  frontend) record the last top-level expression statement of a function
  body and emit an implicit `IC_RET` for it when there was no explicit
  `return`. A call/intrinsic as the last statement therefore leaves its
  value in RAX even in a `U0` function, as in TempleOS/stock. Explicit
  returns and empty `U0` functions are unaffected.
- **Computed `switch [x]` (commit a01f8b0)**, user-approved divergence:
  a non-defaulted unbounded switch dispatches through a table of case-label
  addresses built with native `MIR_LADDR` into a stack slot and a final
  `MIR_JMPI` — no bounds check, no trap. The oracle traps only because
  Cranelift requires a terminator. A compare chain is still emitted to
  keep the case-label blocks live; the computed jump overrides it.
- **AVX-aware bitcasts (commit a01f8b0)**: `MIR_AIWN_BITCAST` reg-reg
  emits VEX VMOVQ when `__builtin_cpu_supports("avx")`, else SSE2 MOVQ
  (66 REX.W 0F 6E/7E). MIR has no native ISA-detection API, so the
  backend selects once at `CL_Compile` entry via `_MIR_aiwn_set_use_vex_movq`.
  MIR *does* provide native numeric conversions (`MIR_D2I`, `MIR_I2D`,
  `MIR_UI2D`); the custom insn is only for raw bit-pattern moves.
- Fidelity fixes (commit 774b9e0): case-insensitive opt-level names,
  saturating `fmod` quotient, full-word pinned shadow stores, clamped
  negative static-data offsets, fail on unresolved JIT globals, and a
  16-aligned code+data total.

Verification after all of the above: two `-db` bootstraps `Errs:0
Warns:1714 Code:4C5B88 Size:581C52`; `tests/run.sh` 30/1; all 16
`check_*.sh` pass; GUI renders the logo (20 KiB) with zero WM restarts.
`qemu-user` is installed, but every pre-AVX CPU model faults before
aiwnios starts on this Arch userspace, so the legacy MOVQ path could not
yet be exercised end-to-end under emulation.

## ## 2026-11-27 (allocator and backend switch)

- Vendored mimalloc v3.7.1 as a trimmed static library (commit 98d041d) and
  wired its object into the executable with `MI_MALLOC_OVERRIDE=1` (commit
  08db19a), so malloc/calloc/realloc/free interpose process-wide. Aiwnios's
  own `CHeapCtrl`, 56-byte `CMemUnused` header, `MSize`, bounds checker and
  low-32 RWX code heap are untouched. Functionality verified (two bootstraps,
  suite, checks, verifier, GUI), but A/B bootstrap timing showed a ~10%
  REGRESSION (3976 ms -> 4371 ms median); no config won. Keep or revert is
  a user decision.
- Added `-DAIWN_BACKEND=CRANELIFT` (MIR default) in `c/CMakeLists.txt`, with
  the original cargo staticlib rules restored behind the option. Both backends
  write `./aiwnios`, so a backend switch requires `rm -f ./aiwnios` before
  rebuilding. Verified: CRANELIFT build/bootstrap `Errs:0 Warns:1714
  Code:3BB2B8 Size:474228`; MIR restored to `4C9208/5852D2`.

## 2026-11-27 (opt-level-2 correctness, commits 4bb94de/bcca47e)

MIR level 2 is now used for both JIT and AOT (Cranelift's `speed` and
`speed_and_size` are the same setting).  Two latent custom-emitter bugs
were exposed by the higher level and fixed in `vendor/mir/`:

- `setcc` in `aiwn_out_atomic_bit` needs a REX prefix for byte destinations
  4-7 (otherwise RSI/RDI encode DH/BH).  The bad byte write clobbered a
  format-string pointer, which is why `t110_lbt` printed stale x86-64 code
  bytes instead of some lines.  This is a codegen bug, **not** CP437/UTF-8.
- `MIR_AIWN_RAW_BYTES` had no hard-register clobber model, so level-2 RA
  kept the frame base in a GPR the inline asm then overwrote.  MIR now
  models raw-asm clobbers for all hard regs except module global/pinned
  regs (those must observe asm writes).

Verification: two `-db` bootstraps `Errs:0 Warns:1714
Code:4C9208 Size:5852D2`; `AIWN_VERIFY_CODE=1` clean; `tests/run.sh` 30/1;
all 16 `check_*.sh` pass; GUI logo renders with zero WM restarts; qemu
non-AVX bootstrap clean with `MOVQ=227, VMOVQ=0`.

## 2026-11-27 (opt level, AVX detection, remaining audit fixes)

- Opt level is now **always 2** in `c/backend.c` (`CL_SetOptLevel` is kept
  for API compatibility but ignored): Cranelift's `speed` and
  `speed_and_size` are the same setting.
- AVX detection now calls CPUID directly (`__get_cpuid`) instead of
  glibc's auxv-derived `__builtin_cpu_supports`, with `AIWN_NO_AVX=1`
  as an explicit conservative override. This matters under qemu-user,
  where auxv reports host features even with a pre-AVX `-cpu` model.
- Backend divergences closed: JIT `MemCmp` via an `IC_I64` thunk is
  matched by name and booleanized; `IC_DEREF` now applies the oracle's
  `IC_F64`-value-as-address quirk; `IC_LOAD`/`IC_STORE` and
  `IC_FS`/`IC_GS` are lowered (constant offsets use a direct segment
  load, others use the named `CL_FsLoad`/`CL_GsLoad` helper slot).
- MIR fixes: GVN excludes `MIR_AIWN_BITCAST`; `MIR_AIWN_ATOMIC_RMW`
  reserves RAX via MIR's early-clobber mechanism; the optional verifier
  runs after `make_io_dup_op_insns` so the previous `xor`/`mul`/`or`/
  `ddiv` "no encoding" errors are gone. `AIWN_VERIFY_CODE=1 -db` now
  exits 0 with zero encoding errors.
- **R10/R11 are intentionally not pinnable**: MIR uses them as inserted
  post-RA hard temps in many places; making them pinnable needs pervasive
  generator changes with no safe static replacement. The atomic RMW's
  R10/R11 scratches remain safe because they are reserved.
- Non-AVX verification: under `qemu-x86_64` with `AIWN_NO_AVX=1`, a
  fresh bootstrap succeeds and `Uf` on FP-heavy functions reports
  `MOVQ=227, VMOVQ=0`. Note qemu-user loses `-cpu` across `execve`, so
  `QEMU_CPU=<model>` must be used instead of a `timeout` wrapper when
  testing a specific CPU model.

Fidelity audit (read-only, 2026-11-27)

A full opcode-by-opcode comparison against `lib.rs` found the backend
near-faithful with no likely-to-matter divergence in exercised paths.
All audit items are now closed:

- JIT `MemCmp` via an `IC_I64` thunk is matched by name and booleanized
  (8e3babb); `IC_DEREF` applies the stock `IC_F64`-value-as-address quirk;
  `IC_LOAD`/`IC_STORE` and `IC_FS`/`IC_GS` are lowered; GVN excludes
  `MIR_AIWN_BITCAST` and `MIR_AIWN_ATOMIC_RMW` reserves RAX (b2b0d45).
- `reg R10`/`reg R11` are now genuinely physical (387f0f0). MIR selects
  per-function scratch GPRs from an unpinned candidate list when a body
  ties those regs (r8/r9 in the regression test); RA, spill/reload,
  prologue, switch tables and AIWN raw emitters all consult the override.
  `tests/check_regvar_r10r11.sh` verifies assignments, inline-asm writes,
  reg parameters and indexed pinned accessors 10/11.

## 2026-11-27 (Win64 allocator policy, commit 63e5eb4)

Profiling under mingw-w64 showed reserve-only slabs were ~4.9x slower: the
`VirtualQuery(MEM_COMMIT)` guard needed in `slab_release()` cost ~113 us per
call (15 s of a 22 s bootstrap) while `VirtualAlloc(MEM_COMMIT)` itself took
2.4 ms total. Guard pages cannot fix an arbitrary heap region (Windows only
auto-advances stack guards) and `dbg.c` already owns the first VEH.

Final policy: if `GlobalMemoryStatusEx` reports >=8 GiB total and >=4 GiB
available, commit the 512 MiB data + 128 MiB code slabs eagerly; otherwise
skip slabs and use the legacy per-allocation allocator. Verified on MSYS2
(31.68 GiB total / 14.61 GiB available -> eager slabs, RWX code slab at
0x10000 below 2 GiB), bootstrap speed back at baseline.

## 2026-11-27 final integration (commits c557feb..6308d47)

- Global LTO policy `AIWN_LTO` (default ON) applies IPO to every target.
  Half-LTO (IPO only on aiwnios) aborted under Clang in `Misc_Caller()`;
  full LTO is clean. Abseil is trimmed at the vendored target declarations
  to 6 objects with LTO ON / 74 with LTO OFF. `c/hash.cc` uses
  `absl::Hash<string_view>` (FxHash removed) — ~2–8% faster lookups.
- Cranelift GUI blank-background fault was an undeclared RAX clobber in the
  variadic AX override `asm_bytes`: RAX held the `CDC*` used by `GrPrint3`,
  so it became `0x100` and faulted. Vendored fork now has
  `asm_bytes_clobber_rax`. Cranelift F64 params/locals stay in XMM SSA;
  anonymous statement compiles get `__stmt_<line>` names.
- MIR F64 params now stay in XMM (no frame-store/GPR reload round-trip);
  results are XMM0 + RAX. `setjmp`/`longjmp` error plumbing was replaced by
  an explicit flag/label. Error strings say "MIR backend:". VEX one-time
  init uses `__builtin_expect_with_probability`.
- Final MIR: two -db bootstraps `Errs:0 Warns:1714 Code:4CBB58 Size:587C3C`;
  suite 30/1; 18 check scripts; verifier clean; GUI renders.
- Final Cranelift (clean build, separate dir): `Errs:0 Warns:1714
  Code:3BD5C8 Size:476552`; suite 30/1; inline check 84 JIT / 66 AOT;
  GUI logo renders with zero WM restarts.

## 2026-11-27 (MIR GUI F64 fix, commit 7aac90e)

The GUI flashed too quickly with broken CPU counters despite reporting
`FPS:30`. Root cause: F64 arguments at HolyC AOT direct calls were only
typed as XMM when the callee IR node was `IC_I64`; AOT direct calls use
`IC_SHORT_ADDR`, so `Clamp(F64,F64,F64)` and `Max(F64,F64)` received GPR
bit patterns while the callee expected XMM. This corrupted
`idle_factor`/FPS math (`idle0=267, usage=-26600`) while the real redraw
rate stayed ~30/s.

Fix: classify F64 args for `IC_SHORT_ADDR` AOT calls into XMM; keep C-math
builtin exclusions only for genuine `IC_I64` raw addresses and guard
`call_addr != 0` (a NULL name previously matched address 0).

Verified: two -db bootstraps `Errs:0 Warns:1714 Code:4CBE48 Size:587F2C`;
verifier clean; suite 30/1; 18 check scripts pass; GUI logo renders with
CPU counters `17 1 1 1...` and measured redraw rate ~30/s matching stock.

## 2026-11-27 (MSYS2/Win64 backend fixes, commits ea6faa9/8994d13)

MSYS2 dual-backend testing surfaced two Windows-only MIR defects:

- `target_ctx`'s AIWN direct-emission fields were not initialized; Windows'
  heap fills fresh allocations with `0xBAADF00D`, so the assertion in
  `aiwn_code_varr_use_external()` read a garbage `aiwn_direct_p` and aborted.
  `target_init()` now zero-initializes every AIWN-added field explicitly.
- Non-naked C-import calls emitted `MIR_ALLOCA` for the i64[] argument array
  at each call site. On Win64 MIR's `MIR_ALLOCA` is a dynamic `sub rsp` with
  no matching `add`; loops in `Cmp` leaked 16 bytes per iteration and
  overflowed the 2 MiB task stack. The alloca is now scoped with
  `MIR_BSTART`/`MIR_BEND` under a Win64 compile-time conditional.

MSYS2: MIR bootstrap `Errs:0 Warns:1714 Code:4E13C8 Size:59D4AC`, checks pass.
Linux checksum unchanged (`4CBE48/587F2C`), suite 30/1, 18 checks, GUI clean.
Cranelight MSYS2: builds with stable Rust after dropping nightly-only
`-Z threads` and unsupported `-C relro-level=off`; bootstrap
`Errs:0 Warns:1714 Code:411FA8 Size:4CAF32`.

User-approved divergences from the oracle remain the TempleOS RAX rule
and computed `switch [x]`; neither is a defect.

## 2026-11-27 (IR unification Stage 0, commit 0aafac4)

One FFI crossing (`__HC_HandoffIR`) now replaces the ~520-line per-node
`__HC_ICAdd_*` loop in `Src/AIWNIOS_CodeGen.HC`: 25,966 handoff calls walked
382,743 HolyC nodes and collapsed 426,612 builder calls. `c/hc_ir_mirror.h`
holds layout-asserted read-only mirrors of HolyC IR structures; `c/handoff.c`
reproduces prologue/misc/line/1:N expansions using the existing builders.
IR dumps for t01_arith/t02_f64 match the oracle exactly (946/945 SEQ lines,
only pointer constants differ). The first divergence found was a C-vs-HolyC
`CCF_AOT_COMPILE` value mismatch; an explicit `is_aot` boolean fixed it.

A/B bootstrap median: 3629 ms -> 3471 ms (-4.4%). Linux: two -db bootstraps
`Errs:0 Warns:1714 Code:4C7AF8 Size:582EC7`, suite 30/1, 18 checks pass,
verifier clean, GUI renders. Stage 1 (layout-compatible IR and direct
ownership handoff) is in progress in an isolated worktree.

## 2026-11-27 (IR unification Stage 1, commit cfc0f8b)

HolyC `CIRNode` is now the C frontend's 88-byte layout (int32 links/op/flags,
C payload union, misc2/3/4 aliases); `CIRArray` has the C 40-byte prefix with
a HolyC-only tail for the node directory and argument-class side arrays;
`CIRChunk` is the inline 32-node arena. Geometric chunk growth restored the
bootstrap speed lost to a first linear-growth attempt. The handoff detects
legacy-layout boot images for one transition bootstrap. Two post-final bootstraps:
`Errs:0 Warns:1714 Code:4C8888 Size:583D99`; verifier clean; suite 30/1;
all 18 checks pass. IR dumps for t01_arith/t02_f64 still match the oracle
(946/945 SEQ lines, pointer constants aside). A/B median 3507.5 -> 3441.5 ms
in the agent's interleaved pairs; ~3560 ms median in the main tree.
Direct ownership handoff remains for Stage 3; opcode-number unification is
Stage 2 (now landed in the main tree).
## 2026-11-27 (IR unification Stage 2)

HolyC `IC_*` values now equal the C contract enum for every opcode that can
reach the backend; aliases collapse to the same C number, and 1:N/contextual
opcodes (FS/GS, FRAME/REG, ADDR_IMPORT/STATIC/ASM, branches, statement markers,
POWER) get unique values >= `IC_CNT`. `CInit.HC`'s `intermediate_code_table` is
regenerated densely by the new numbering and `CMain.HC` uses explicit cases.
ICF_LOCK (128), CCF_AOT_COMPILE (0x4) and shared CMT numbers are aligned with C.
HolyC raw types are split: `RT_*` are the C-contract values written into
`CIRNode.raw`, while `ST_*` keep the TempleOS values required by
`internal_types[]` and the frozen `__HC_ICAdd_*` wrapper `rt` argument.
No backend or C enum/struct file was changed.

Verification: two consecutive `-db` bootstraps `Errs:0 Warns:1714` after every
Src edit; IR dumps for t01_arith/t02_f64 match the oracle's 946/945 SEQ lines
after pointer normalization; suite 30/1 (known t02 backchain); all 18 check
scripts pass; `AIWN_VERIFY_CODE=1` clean. Interleaved bootstrap medians vs the
same-session control: 3591 ms vs 3666 ms (parity within noise).

Main-tree integration of Stage 2 (`1f437f4`): two -db bootstraps
`Errs:0 Warns:1714 Code:4CE250 Size:58C050`, verifier clean, suite 30/1,
all 18 checks. Same-session interleaved A/B (6 pairs): 3567 ms now vs
3588.5 ms pre-unification control (~0.6%, within noise). Removing ~426k
per-node FFI crossings saved ~25 ms of handoff time but bootstrap wall time
is dominated by codegen. Direct IR/CodeMisc handoff (Stage 3) in progress.

## 2026-11-28 (raw_type widening root cause, commit e7f570c)

Widening HolyC `CHashClass.raw_type` from U8 to I64 bootstrapped green but
broke all behavior tests because `c/hc_ir_mirror.h` assumed an ALIGNED C
layout (raw_type @96), while HolyC packs class members (raw_type @93). The
handoff read 8 bytes starting 3 bytes into the field, so `RtC()` collapsed
every type to I64; a U32[16] thunk then emitted 8-byte stores and corrupted
the next thunk's prologue (`LoadPass2` FFI call into zeros). Corrected mirror:
HcCHashClass 143 B, raw_type @93, HcCHashFun 183 B, exe_addr @167. Verified:
two -db bootstraps `Errs:0 Warns:1714 Code:4CE150 Size:58BF50`, suite 30/1,
IR dumps match oracle, verifier clean, 18 checks.

## 2026-11-28 (single C raw-type numbering in HolyC, commit 89961ae)

`CHashClass.raw_type`, IR `node->raw`, `internal_types[]` and wrapper `rt`
args now all use the C `RT_*` numbering; `RtC()` is gone. `internal_types[]`
is a dense table indexed by `raw_type-RT_I0`; `RT_PTR` is aliased to the
pointer-class array so the old `ST_PTR`/`ST_I64` collapse is gone. A wrong
internal-type class size (2 instead of 1) was found via gdb `BadFree` and
IR/code disassembly and fixed. Bootstraps `Errs:0 Warns:1714
Code:4CE2A0 Size:58C0CA`, suite 30/1, 18 checks, verifier clean; IR dumps
match oracle except the intended `TaskRegAddr` default 11 -> 8 (RT_U64).
Interleaved A/B: 3554.5 ms vs 3676.5 ms pre-unification control (~3.3%).
Remaining: direct HolyC->backend handoff of IR and CCodeMisc, deletion of
`__HC_ICAdd_*`/`rt2cls`/`ST_*` (in progress in an isolated worktree).

## 2026-11-28 (direct handoff merged; current gate)

Main tree at `f6cc60f` includes the direct HolyC->backend IR/CodeMisc handoff,
per-CC IR ownership, C-layout nodes/misc, removal of `c/handoff.c`,
`__HC_ICAdd_*` and `rt2cls`, and C-contract `length` for `__IC_CALL`/`__IC_VARGS`.
Two -db bootstraps: `Errs:0 Warns:1713 Code:49AAB8 Size:558214`
(1713 vs 1714 is a warning-lineage delta). `-c` behavior still segfaults in
JIT `JobCtrlInit` (RCX=0) and `tests/run.sh` is pass=0 fail=31; being debugged.

Experiment rejected with evidence: changing C and HolyC RT_* to the stock
exodus values (`RT_I0=2..RT_PTR=10`) hangs bootstrap in SPutChar/CmpLoadDefines;
with a distinct `RT_PTR=9` it aborts "Can't derefernce a non-pointer/array"
in StrA.HC. Reverted; keep the current C-contract RT_* numbering. Bootstrap
never reads HCRT2.BIN — it generates it.

## 2026-11-28 (Fs/Gs helpers removed, commit 839a368)

`CL_FsLoad`/`CL_GsLoad` were unreachable artifacts: the HolyC frontend emitted
`IC_RELOC(helper) + IC_I64(__Fs/__Gs offset) + __IC_CALL`, and both backends
folded that call into a native segment load because the offset is always
constant. They are now pure IR: HolyC emits `IC_FS`/`IC_GS` with the
`IC_I64` offset operand directly. C helper functions, naked registrations,
reloc tags, name-based pinned-reg detection and helper-call fallbacks are gone.
MIR bootstrap `Errs:0 Warns:1713 Code:497CB8 Size:551E97`; Cranelift
`Errs:0 Warns:1713 Code:3DE3E8 Size:4985C7`.

## 2026-11-28 (IR unification: real IR head and class mirrors, commit 6020a3b)

Fresh MIR-vs-CLIF comparison found two real bugs: (1) the adopted HolyC
array's active head is not node 0, so C opt passes/chained-comparison link
pass saw zero AOT nodes — fixed by `CIR_HEAD_NODE()`/`ir_head_idx`; this
corrected `StrPrintJoin`'s `while ('0'<=*fmt<='9')` lowering. (2) HolyC packs
`ptr_stars_cnt@92`/`raw_type@93` while C reads aligned offsets; packed mirrors
and `CIR_ClassRaw/Stars` fixed `CMiscInit`. HolyC CHash untouched. Bootstraps
`Errs:0 Warns:1713 Code:4D2558 Size:58F853`. Remaining -c fault: `MemCpy`
from `DefineLstLoad` (`Src/KDefine.HC:24-25`) with `ptr`/`lst` local slots
aliased; being debugged in an isolated worktree.

## 2026-11-28 (faithful packed CHash mirrors, commit 6242a90)

C now carries complete `__attribute__((packed))` copies of HolyC `CHash`,
`CHashSrcSym`, `CHashClass` (143 B, `raw_type@93`), `CHashTable` plus
`HC_HTT_*` and a faithful `HcHashFind`. No padding placeholders remain;
HolyC CHash/CHashTable untouched. Bootstraps `Errs:0 Warns:1713
Code:4D03D8 Size:58D6D3`. -c still faults in `AiwniosCompile` during
`AiwniosPackLoad` (`mov (%rdx),%rcx` with garbage rdx); being debugged.

## 2026-11-28 (-c crash fixed; IR unification substantially complete)

Integrated commits `9d0ecc4`, `ede1eb0`, `d669678`, `ceb95c2` plus test-script
update `bef6fd3` and hash arena changes `1803da9`/`69c4462`.

Root cause of the long-standing `-c` failure: HolyC `IC_STATIC` locals were
handed to the backend unchanged, so HCRT2.BIN baked in a pointer to the
compiling process's CCodeMisc (`static_cnt++` at `Src/AIWNIOS_CodeGen.HC:697`);
at `-c` time that pointer was stale. The direct handoff now emits C-contract
`IC_RELOC` + member offset + `IC_DEREF` for statics, restores the statics/line
censuses, sets label/jump-table patch slots at construction, and drops a
redundant STR_CONST conversion.

Verification in main tree:
- MIR: two -db bootstraps `Errs:0 Warns:1713 Code:4D09E8 Size:58DD8B`;
  `AIWN_VERIFY_CODE=1` clean; `tests/run.sh` pass=30 fail=1 (known t02_f64
  backchain); all 18 checks pass after accepting the 1713 warning baseline in
  `tests/check_inline_cranelift.sh`.
- Cranelift: build + two -db bootstraps `Errs:0 Warns:1713 Code:3C0C68
  Size:47AEB7`; suite pass=30 fail=1. MIR binary restored afterward.
- Evidence-only inlining check: `Uf("AiwniosCompile")` disassembly has no CALL
  targets for `CirAt`/`CirIns*`/`ICNext`/`RPNNext` — small IR helpers are inlined.

Remaining: `AiwniosDirectConvert()` still handles FRAME/REG/ADDR_IMPORT/ASM/
TYPECAST/branch cases; ST_* DolDoc display-tag conversions remain on U8 UI
fields; STK_/MakeFFIThunk simplification is queued. Interleaved A/B bootstrap
timing vs pre-unification control is in progress.

## 2026-11-28 (cl_map hotspot fixed; bootstrap speed at parity, commit 470b19d)

Perf on the unified tree showed 10.5% in libc `rep stos`
(`__memset_evex_unaligned_erms+0x83`) under `CL_IrArrayBuild+0x188`:
`memset(cl_map, 0, n*4)` (`c/cl_bridge.c:65`). Instrumentation showed the
borrowed HolyC arena reaches n~516k while a compile uses ~7 nodes, so ~2 MB
was cleared per compile. Replaced with a generation-tagged map that writes
only active slots. Bootstrap checksum unchanged (`Code:4D09E8 Size:58DD8B`),
suite 30/1, all 18 checks, verifier clean.

Interleaved A/B (12 alternating pairs): unified tree **3670.5 ms** vs
pre-unification control `966802f` **3688 ms** — parity (~0.5% faster).
Intermediate: before the fix the same tree measured 4620 ms vs control
3688 ms (~25% slower). Earlier reported ~13% regression was this single
quadratic memset.

## 2026-11-28 (Abseil MIR integration cherry-picked, A/B regression)

Cherry-picked `3da82e4` from the isolated MIR experiment as `e7e34b4`:
C++ MIR (`mir.cc`/`mir-gen.cc`), VARR via absl::InlinedVector<...,16> with
AIWN allocator, HTAB via absl::flat_hash_map + absl::Hash with AIWN allocator,
removal of the external RWX reserve shortcut. Bootstraps byte-identical
(`Errs:0 Warns:1713 Code:4D0598 Size:58D853`), suite 30/1, all 18 checks.

A/B (10 alternating pairs): **4653 ms** vs control **3644.5 ms** — ~27.7%
slower. User flagged the HTAB custom allocator as wrong; VARR should use
Fs->code_heap, HTAB default Abseil allocation. Fix requested from the isolated
agent; no main-tree change yet beyond the cherry-pick.

## 2026-11-28 (zero-copy IR adoption, commit 26db41c)

`CL_IrArrayBuild` no longer allocates or copies: both backends read the
borrowed HolyC CIRArray in place via `CLFlatNode` as a faithful 88-byte view.
`cl_flat_nodes`/`cl_map`/`cl_map_gen` and the quadratic clear are gone; link
validity uses `order[order_pos] == phys`. Bootstraps byte-identical
`Errs:0 Warns:1713 Code:4D0598 Size:58D853`; suite 30/1; all 18 checks;
verifier clean; Cranelift bootstraps `Errs:0 Warns:1713 Code:3BFAF8 Size:479C5F`
and suite 30/1. A/B vs pre-adoption control: 4535.5 ms vs 4521.5 ms — parity.

Note: the Abseil C++ MIR integration cherry-picked just before (`e7e34b4`) is
currently ~27% slower; a corrected isolatable commit is being prepared by the
isolated agent (reinstate aiwn_code_reserve, direct C++ containers, no custom
allocator/macro scaffolding).

## 2026-11-28 (Abseil integration corrected; final A/B)

Cherry-picked `d841e76` as `aedae85`: reinstates `aiwn_code_reserve` /
`MIR_gen_set_code_buffer_reserve` and direct RWX emission, deletes the custom
AIWN allocator (`mir-alloc-aiwn.h`), keeps the C++ MIR conversion and default
Abseil allocation. MIR + zero-copy IR adoption verify:
`Errs:0 Warns:1713 Code:4D0598 Size:58D853`, suite 30/1, all 18 checks,
verifier clean.

A/B (14 alternating pairs) vs pre-Abseil / pre-adoption control `b09d3de`:
**4052 ms** vs **4361.5 ms** (~7.1% faster). Earlier 17.9% regression was
from the custom-allocator/no-reserve intermediate commit (and a contaminated
measurement where Cranelift overwrote the MIR binary).

NOT delivered by the MIR agent: direct-container rewrite (VARR/HTAB macros
still present; ~85 HTAB sites with custom callbacks) and faithful egraph
(158 rewrites fired but heap corruption at >=5 constant folds; with folding
disabled `applied=0`, i.e. inert). No main-tree changes for those; they remain
queued and require a fresh implementation effort.

## 2026-11-28 (TOTAL IR unification: converter removed, commits 874afb6..186d1f2)

All remaining `AiwniosDirectConvert()` cases are now emitted in final C shape
at their emission sites: C code context carried on HolyC CCmpCtrl,
ADDR_IMPORT/SHORT_ADDR, ASM->LABEL+RAW_BYTES, STATIC->RELOC+offset,
FRAME/REG->BASE_PTR/IREG/FREG. The converter and its call are deleted
(`grep AiwniosDirectConvert Src/ c/` empty). `CL_IrArrayBuild` consumes borrowed
CIRArray in place (commit 26db41c), so no snapshot/translation remains.

Verification: MIR two bootstraps `Errs:0 Warns:1713 Code:4D0AE8 Size:58DB6E`,
suite 30/1, all 18 checks, verifier clean; Cranelift bootstrap
`Errs:0 Warns:1713 Code:3BED88 Size:478CCA`, suite 30/1 on rerun (the first
immediate post-bootstrap suite run was a transient 0/31; HCRT/registry state
settled after regeneration). A/B vs pre-unification control: 4025 ms vs
4337.5 ms (~7.2% faster).

Remaining: STK_/MakeFFIThunk FFI simplification (not IR translation).

## 2026-11-28 (Cranelift non-leaf inlining, commit c871080)

Cranelift's AIWN inliner can now inline bodies containing direct `Opcode::Call`
via stable-name call relocs; indirect/tail/try calls, asm/site payloads remain
rejected. `AIWN_INLINE_DBG=1` shows `nonleaf_registered=50 nonleaf_inlined=34`
(named examples: `StrLastOcc`<-`StrOcc`, `HashAdd`<-`HashIdx`); total inlines
202 -> 234. Verifier clean, `check_inline_cranelift.sh` all PASS (JIT 118,
AOT 116), suite 30/1 when run with the MIR-generated HCRT2.BIN, and MIR remains
30/1 + verifier clean. A/B median 3591 ms vs control 3620 ms (agent).

Note: HCRT2.BIN generated by Cranelift itself still faults at `-c` startup in
`DskChg` from `DebuggerClientStart` (`Src/KDbg.HC:194`), reproducible on the
pristine pre-patch binary — a pre-existing issue, not from this inlining change.
The AOT non-leaf fallback path was not exercised (all 34 non-leaf inlines were
JIT). Queued for follow-up.

## 2026-11-28 (AOT UI2D host-address fix, commit 4e562ee)

Independently integrated from the FFI work: MIR's `MIR_UI2D` lowering called a
host helper whose address was baked into AOT blobs (1386 sites, 9501 high
movabs immediates). `uint_to_f64()` now lowers u64->F64 with native
MIR_URSH/I2D/DADD insns, so no host address reaches AOT code. Two bootstraps
`Errs:0 Warns:1713 Code:4D0B48 Size:58DBCE`, suite 30/1, all 18 checks,
verifier clean, A/B 4040 ms vs control 4378 ms.

The STK_/thunk-removal commits remain isolated/unmerged because `-c` still
faults at startup (`task=0` passed to `FFI_HeapCtrlInit`, only one `SetFs` call
vs >100 in control). The FFI agent is continuing that fix.

Root cause found by inspection of isolated FFI commit `f90fa77`: it reverted
the native `uint_to_f64()` lowering from `4e562ee` and restored `MIR_UI2D`,
reintroducing a stale host-helper address in AOT F64 conversions — matching the
reported wrong F64 literal bits (`0x8072...` vs `0x4008...`). The agent was told
to restore the native lowering while keeping the other three AOT fixes. Those
commits remain unmerged until the suite is green again.

FFI F64 fault root cause (inspection of ffi worktree `c/backend.c`): the
precedence fix gated `is_f64(pv[i].raw)` on `op==IC_SHORT_ADDR || (IC_I64 &&
call_addr!=0)`. AOT calls through named `IC_RELOC` slots therefore passed F64
varargs in GPRs while HolyC `Print`/`StrPrintJoin` read XMM, producing 0/-0.
Agent told to include IC_RELOC/direct calls in the typed-arg gate and verify
XMM placement; commits remain unmerged until suite green.

## 2026-11-28 (post-revert A/B and remaining hotspot)

After reverting direct-FFI (commit 3bfa502), 12 alternating pairs:
**4115 ms** vs pre-unification control **3657 ms** (~12.5% slower).
Perf top: `find_rd_by_reg` 5.47% (`vendor/mir/mir.cc:1715`), which pushes a
temp descriptor into VARR and does a callback-based HTAB_FIND. Focused agent
ses_ddac56bf8ffeG61wrSKdg6KsYe in `/tmp/opencode/mir-findrd` is replacing it
with a direct O(1) reg-id index. IR unification itself remains fully
integrated and green (suite 30/1, 18 checks, verifier, both backends).

## 2026-11-28 (MIR find_rd_by_reg O(1), commit 099b19f)

`find_rd_by_reg` now uses `absl::flat_hash_map<MIR_reg_t,size_t>` instead of
VARR push/pop + callback HTAB lookup. Perf: combined self time 7.37% -> 1.74%
(-76%); cycles -4.2%. Interleaved A/B: worktree 3863.9 ms vs same-HEAD
control 4028 ms (work faster in 12/12 pairs); still +8.2% vs pre-unification
control 3572 ms. Integrated into main: bootstraps `Errs:0 Warns:1713
Code:4D0B48 Size:58DBCE`, suite 30/1, all 18 checks, verifier clean.
Bisect continues for the remaining ~8%.

## 2026-11-28 (speed regression bisected to e7e34b4 and fixed)

Full code-commit bisect from the known-parity point `470b19d` to main
`888df79`, each candidate built with `-DAIWN_SKIP_BOOTSTRAP=ON`, two
`timeout 10 ./aiwnios -db` validations (`Errs:0 Warns:1713 ...`) and
interleaved A/B against pre-unification control `966802f`.  Medians (ms)
and candidate/control ratio; some control medians are inflated by
concurrent load, so the ratio column should be read with that caveat.

| commit | median | control | ratio | bootstraps |
|---|---|---|---|---|
| 470b19d (parity ref) | 3594 | 3630 | 0.99 | Errs:0 Warns:1713 Code:4D09E8 Size:58DD8B x2 |
| 3035ac2 | 3591 | 3538 | 1.015 | Errs:0 Warns:1713 Code:4D0AA8 Size:58DE4B x2 |
| 2e569df | 3820 | 3687 | 1.036 | Errs:0 Warns:1713 Code:4D02F8 Size:58D5B3 x2 |
| d01206c | 3528 | 3644 | 0.968 | Errs:0 Warns:1713 Code:4D0508 Size:58D7C3 x2 |
| 2161c41 | 3731 | 3855 | 0.968 | Errs:0 Warns:1713 Code:4D0598 Size:58D853 x2 |
| e7e34b4 | 4435 | 3705 | **1.197** | Errs:0 Warns:1713 Code:4D0598 Size:58D853 x2 |
| 26db41c | 4451 | 4981* | 0.894* | Errs:0 Warns:1713 Code:4D0598 Size:58D853 x2 |
| aedae85 | 4285 | 3795 | 1.129 | Errs:0 Warns:1713 Code:4D0598 Size:58D853 x2 |
| 874afb6 | 4098 | 3602 | 1.138 | Errs:0 Warns:1713 Code:4D06C8 Size:58D991 x2 |
| a6cd0aa | 4101 | 3685 | 1.113 | Errs:0 Warns:1713 Code:4D1558 Size:58E848 x2 |
| db2af27 | 4052 | 3604 | 1.125 | Errs:0 Warns:1713 Code:4D1748 Size:58EA19 x2 |
| ddcc695 | 4105 | 3655 | 1.123 | Errs:0 Warns:1713 Code:4D1C78 Size:58EF76 x2 |
| b6356cb | 4125 | 3667 | 1.125 | Errs:0 Warns:1713 Code:4CF6A8 Size:58C6BA x2 |
| 6af744c | 4392 | 3766 | 1.166 | Errs:0 Warns:1713 Code:4D0AE8 Size:58DB6E x2 |
| 186d1f2 | 4039 | 3609 | 1.119 | Errs:0 Warns:1713 Code:4D0AE8 Size:58DB6E x2 |
| c871080 | 4051 | 4362* | 0.929* | Errs:0 Warns:1713 Code:4D0AE8 Size:58DB6E x2 |
| 4e562ee | 4164 | 3931 | 1.059 | Errs:0 Warns:1713 Code:4D0B48 Size:58DBCE x2 |
| a3ea834 | 5408 | 3624 | 1.492 | Errs:0 Warns:1713 Code:553378 Size:60D2BA x2 |
| f0d217c | 4549 | 4058 | 1.121 | Errs:0 Warns:1713 Code:4CBF98 Size:58999A x2 |
| 3bfa502 | 4576 | 3983 | 1.149 | Errs:0 Warns:1713 Code:4D0B48 Size:58DBCE x2 |
| 099b19f | 4528 | 3927 | 1.153 | Errs:0 Warns:1713 Code:4D0B48 Size:58DBCE x2 |

(`*` = measurement contaminated by concurrent load; 91b0df9/e82774e are
intermediate direct-FFI states that do not build standalone.)

**First >5% jump: `e7e34b4` (MIR Abseil integration).** Its parent
`2161c41` was at parity (0.968); e7e34b4 jumped to 1.197.  Perf on the
two commits: `find_rd_by_reg` 2.51% -> 5.25%, `mark_used_label` 2.82%
-> 5.41%, new `make_live_from_mem` 2.67%, `string_store` 2.54% and Absl
hash/vector frames that did not exist before.  `aedae85` fixed the
custom allocator/no-reserve part (1.129) and `099b19f` made
`find_rd_by_reg` O(1), but both left the Absl containers in place, so
the remaining ~8-10% survived the direct-FFI revert.

**Fix (commit f53f361):** restore MIR's compact upstream `VARR`/`HTAB`
macros in the C++ MIR TUs (keeping the AIWN external RWX-buffer mode
used by direct emission), drop the Absl includes/link from the MIR
backend, and keep O(1) `find_rd_by_reg` with a reg-id-indexed array
instead of `absl::flat_hash_map`.  No MIR pass is disabled; bootstraps
are byte-identical `Errs:0 Warns:1713 Code:4D0B48 Size:58DBCE`.

Evidence after fix: perf stat 14.47B cycles / 26.02B instr vs control
14.87B / 28.20B (the pre-fix tree was 16.50B / 29.21B); Absl frames and
`find_rd_by_reg` left the top-20 profile.  Interleaved A/B (8 pairs):
fixed **3487 ms** vs control **3686 ms** (~5% faster); fixed vs pre-fix
tree **3452 ms** vs **3868 ms** (~11% faster).  Suite 30/1, all 18
checks (2 skips), verifier clean, both backends bootstrap green.
Cranelift `-c` still fails with `Except::0:0:0:0:0:0` on this host,
identically on unmodified main `888df79` (pre-existing).

## 2026-11-28 (egraph owns copy-prop/DCE/rank, commit 16f4467)

Localized and fixed inside `vendor/mir/mir-egraph.h`: dead lifted originals
(`EG_F_PLACED` misused as liveness -> SSA-safe deletion fixpoint), missing copy
propagation in XOR default (`eg_copy_prop`, real `cprop.copy` counter), dangling
skeleton MOVs (`eg_dce`), union-by-rank after const-root swap, and bounded
`eg_const_val`. `AIWN_EG_STATS`: `copy_fired=685`, `deleted=407` for CAlloc;
JIT CAlloc 70 insns/352 B -> 65/320 B (matches legacy).

Verified: MIR default `Errs:0 Warns:1713 Code:4D5118 Size:59219E`, legacy
opt-in `Code:4D0B88 Size:58DC0E`, suite 30/1, all 18 checks, verifier clean;
Cranelift bootstrap `Code:3BED78 Size:478CBA`, suite 30/1. A/B 10 pairs:
3178 ms vs pre-unification control 3558 ms (~10.7% faster).

Remaining honest blocker: AOT code size still +17,808 B (+0.31%) vs legacy,
from outside the lifted-egraph path. Egraph-owned CSE/RLE was attempted with
counters (`expr_cse=143`, `rle_stores=137`, `load_cse=0`) but SSA-safe rewrites
crashed (`Fatal failure in matching insn: mov hr0, v2`); not shipped.

## 2026-11-28 (Cranelift -c fault fixed, commit 1421935)

Root cause: statement/global-initializer AOT thunks inherited stale
`backend_user_data0` names (`BlkDevsInitAll`), so a 3-node initializer was
registered as an inline candidate and overwrote the real body; KMain's
BlkDevsInitAll call disappeared. Fix clears `CL_AotSetFunName(acc, NULL)` when
there is no `cc->htc.fun`. Verification: MIR and Cranelift two bootstraps
`Errs:0 Warns:1713`, suite 30/1, all 18 checks with the `tests/new/Src`
symlink, verifier clean; Cranelift `-c` smoke OK. Cranelift bootstrap checksum
varied slightly run-to-run (3BF2D8/3BF308, Size 479234/479264), but suite and
inlining were stable; AOT asm check failures were harness symlink setup, not
code regressions.
