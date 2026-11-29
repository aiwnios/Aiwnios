# Total IR unification — incremental status

## Landed commits (verified)

- `919ad00` Move post-inc/dec opcodes to emission sites
  - `RPNAdd` rewrites `IC__PP`/`IC__MM` to C's `IC_POST_INC`/`IC_POST_DEC`
    after all table-driven handling; `intermediate_code_table` entries 32/33
    carry the matching `IS_1_ARG` arity; `CMain.HC` implicit-return switch
    accepts the new opcodes; converter cases deleted.
- `119e80a` Emit BR_ZERO/BR_NOT_ZERO in final C shape at statement sites
  - `PrsStmt.HC` emits `IC_NOT` + `IC_GOTO_IF` (or just `IC_GOTO_IF`);
    converter cases deleted.
- `35e0d05` Normalize IC_HOLYC_TYPECAST payload at emission site
  - opcode already equals C's `IC_ITYPECAST` (68); payload fold/clear moved
    into `RPNAdd`; converter case deleted.
- `a47a307` Emit IC_FS/IC_GS offset operand at the `_intern` call site
  - `use_intern` in `AIWNIOS_PrsExp.HC` inserts the `IC_I64(__Fs/__Gs)`
    operand.  Crucially the FS/GS node's `ic_class` is **not** replaced:
    `PrsMembers` in `Src/AIWNIOS_PrsExp.HC` uses it to resolve `Fs->task_flags`
    (the attempt that replaced it failed at `Src/KMisc.HC:60` with
    `Invalid member at task_flags`).  Converter case deleted.

Every commit: two `timeout 10 ./aiwnios -db` runs with `Errs:0 Warns:1713`,
`tests/run.sh` = `pass=30 fail=1` (known `t02_f64` backchain), and all 18
`tests/check_*.sh` scripts matching the green reference
`/tmp/opencode/ir-ref` (the three AOT asm checks fail identically on the
reference in this environment).

# Total IR unification — converter removed

## Landed commits (verified)

- `843264c` Carry the C code context on HolyC's CCmpCtrl (created in
  `Src/Lex.HC:CmpCtrlNew`, freed in `CmpCtrlDel`; `AiwniosCompile` borrows it).
- `31e9df0` Emit `IC_ADDR_IMPORT` in its final C shape at the emission site
  (`Src/AIWNIOS_PrsExp.HC:AiwnAddrImportFinish`); retarget
  `AiwniosMakeShortJmps` to emit `IC_SHORT_ADDR` with the C-contract
  `CMT_SHORT_ADDR` label and the original misc's `->addr` patch slot.
- `6f4f8cb` Emit `IC_ASM` as `IC_LABEL` + `IC_RAW_BYTES` at the emission site.
  The blob is carried on the label's HolyC-only misc4 and registered by a
  compile-time census, so only blobs in the compiled IR are fixed up/freed.
- `0f70cc9` Emit `IC_STATIC` as `IC_RELOC` + offset `IC_ADD` + `IC_DEREF` at
  the emission site; statics offsets are assigned in `Src/PrsVar.HC` when the
  local is declared, and `&static` cancels the DEREF in `RPNAdd`.
- `b54402f` Emit `IC_FRAME`/`IC_REG` as `IC_BASE_PTR`/`IC_IREG`/`IC_FREG` at
  the emission site and delete `AiwniosDirectConvert()` and its call.  The
  final raw type (including the address-of/pointer-slot fixup) is computed in
  the existing raw-type walk using the execution successor.
- `bc2be2a` Finish the `IC_ADDR_IMPORT` emission at the `Pow` call site (the
  one emitter that builds the node with `RpnAlloc` instead of `RPNAddNew`).

`AiwniosDirectConvert()` no longer exists; no translation pass or wrapper is
left.  All loop skips added by this refactor use explicit `goto <label>`
(`Src/AIWNIOS_CodeGen.HC:next_short` around line 224 and `next_raw` around
line 703); no `continue` was introduced.

## Evidence

Every HolyC edit was followed by a rebuild plus two
`timeout 10 ./aiwnios -db` runs: `Errs:0 Warns:1713` throughout.  Final MIR
state: `tests/run.sh` `pass=30 fail=1` (the known `t02_f64` backchain), all 18
`tests/check_*.sh` scripts matching `/tmp/opencode/ir-ref` — `check_asm_aot`,
`check_asm_aot_sym` fail identically on the reference in this environment.
`env AIWN_VERIFY_CODE=1 ./aiwnios -db`: `Errs:0 Warns:1713`, no verifier errors.

Cranelift (`-DAIWN_BACKEND=CRANELIFT`, fresh build, 4277 `cranelift` strings):
bootstrap `Errs:0 Warns:1713`.  Its `Registry.HC.Z` step fails with
`Except::0:0:0:0:0:0` on this host, but the same failure reproduces on the
pre-converter cherry-pick baseline `6b013f9`, so it is not a regression from
the emission-site work.

Interleaved `-b` timing vs `/tmp/opencode/aiwn-irunify-control` (5 pairs):
control 3690/3478/3488/3572/3501 ms, this tree 3379/3401/3398/3432/3429 ms.

## Backend matrix / timing for the landed commits

- MIR (default): fresh rebuild after `rm -f ./aiwnios`, two `-db` bootstraps
  `Errs:0 Warns:1713`, `tests/run.sh` `pass=30 fail=1`, all 18 checks match
  the reference baseline.
- Cranelift (`-DAIWN_BACKEND=CRANELIFT`, fresh rebuild after `rm -f ./aiwnios`,
  `strings aiwnios | grep -ci cranelift` = 4274): two `-db` bootstraps
  `Errs:0 Warns:1713`, `tests/run.sh` `pass=30 fail=1`.
- `env AIWN_VERIFY_CODE=1 ./aiwnios -db`: `Errs:0 Warns:1713`, no verifier
  errors.
- Interleaved `-b` timing vs `/tmp/opencode/aiwn-irunify-control` (5 pairs):
  control 3700/3708/3653/4632/3993 ms, this tree 3684/3642/3801/4692/4447 ms
  — no regression outside run-to-run noise (the `static_cnt`-named statics
  make code size vary slightly between runs).

## Parts 2 and 3 (not attempted)

- `CL_IrArrayBuild()` (`c/cl_bridge.c:43`) still copies every `CIRNode` into a
  72-byte `CLFlatNode`.  `CIRNode` (`c/cir.h:25`) is 88 bytes with a different
  field order, so a true zero-copy view needs a coordinated layout redesign
  (execution-order adjacency or an index view), not a local edit.
- `STK_*`/`MakeFFIThunk` gated on parts 1 and 2 being green.
