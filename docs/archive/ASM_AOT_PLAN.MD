# Inline Assembly and Register Variables — Implementation Plan

**Status:** **[STALE]** historical plan, dated 2026-11-21. Most of it has
since been implemented (JIT inline asm, AOT symbol/frame/label relocations,
register variables on all GPRs, directive completeness) and its `x86_bytes.rs`
/ 10-byte `movabs` mechanism was deleted in favour of the vendored fork's
`asm_bytes` + `finalize_relocs()`. Read CRANELIFT.md / DEVLOG.md for the
current design; the file:line survey below is kept for historical context.

This document is the plan for restoring full TempleOS-style inline assembly,
including AOT, and for bringing `reg`/`noreg` register variables back. It is
based on a methodical read of the bundled TempleOS docs, the HolyC compiler
sources, the AOT module writer/loader, and the Cranelift bridge. Every claim
below has a file:line reference so the plan can be executed without redoing
the survey.

---

## 1. The target language: TempleOS assembly syntax

Authoritative sources in this tree: `Doc/Asm.DD`, `Doc/GuideLines.DD:107-133`,
`Doc/HolyC.DD:152-189`, `Doc/HelloWorld.DD:40-93`, `Doc/ScopingLinkage.DD:97-116`,
and the exhaustive self-test corpus `Src/AsmX64.HC:1537-2141` (`AsmTest()`).

### 1.1 Statement forms

* `asm { ... };` — a block of instructions (`Src/PrsStmt.HC:1040-1101`; parser
  `Src/AsmX64.HC:1295-1508`). The closing `}` must be followed by `;`.
* A bare opcode statement inside a function, e.g. `MOV RAX,123` or `PAUSE`
  (`Src/PrsStmt.HC:1339-1345`, `PrsAsmBlk(cc, CMPF_ONE_ASM_INS)`). This is how
  `PAUSE` reaches the backend today.
* `AsmBuf(text,&len)` (`Src/AsmX64.HC:1512-1528`) exposes the same parser to
  HolyC; `DisasmBuf` is its inverse (`CRANELIFT.md:472-474`).

### 1.2 Operands

* Size prefix: an internal type name (`I8/U8/I16/U16/I32/U32/I64/U64/F64`)
  before a memory/immediate operand (`Src/AsmX64.HC:110-115`; widths from
  `Src/CInit.HC:4-12`). `I64` and `U64` both mean 8 bytes — signedness is not
  encoded.
* Register: `AL..R15`, `XMM0..15`, `MM0..7`, `ST0..7`, `ES/CS/SS/DS/FS/GS`
  (`Src/UAsmX64.HC:1135-1257`).
  - Trap: `R8`/`R9` are registered as both R16 and R64; use `R8W`/`R9W` for the
    16-bit form (`UAsmX64.HC:1171-1172,1205-1206`).
* Memory: `disp[base+idx*scale]`, `[reg]`, `disp[reg]`, `[idx*scale]` (no base),
  `[disp]` (RIP-relative), with optional segment prefix `FS:[...]`
  (`AsmX64.HC:134-239`, `EncodeSib` `:586-715`).
  - Bug to fix: the encoder's segment-override path switches on `modes[a]->r`
    (which is `-1` for indirect operands) instead of `modes[a]->seg`
    (`AsmX64.HC:749-775`), so the documented `FS:DISP[RSI+RDI*8]` form is
    actually broken; `case 3` also emits the wrong DS prefix and `case 6`
    (labelled FS) emits GS.
* Immediate / symbol / label: parsed by `PrsAsmImm` (`AsmX64.HC:62-94`) with
  `CCF_ASM_EXPRESSIONS` set so `[` terminates the expression
  (`Src/AIWNIOS_PrsExp.HC:1442-1446`). Undefined names become `CAsmUndefHash`
  chains and are resolved by `AsmResolvePatches` (`:1160-1226`).

### 1.3 Labels, exports, data

| Syntax | Meaning | Ref |
|---|---|---|
| `L:` | local (non-exported) label | `AsmX64.HC:1421-1449` |
| `L::` | exported global label (`HTF_EXPORT`) | `:1435-1437` |
| `@@L:` | function-local label, scoped between global labels | `:1442-1447` |
| `DU8/DU16/DU32/DU64 expr,...;` | raw data; strings have **no** implicit NUL; must end in `;` | `:1379-1420` |
| `IMPORT sym,...;` | documented but unimplemented (TODO at `:1369-1370`) | `Doc/Asm.DD:20` |
| `USE16/32/64`, `LIST/NOLIST`, `ALIGN n,fill`, `ORG n`, `BINFILE "f"`, `$$` | documented; mostly unimplemented (`BINFILE` branch dead because the keyword is not registered) | `Doc/Asm.DD:24-45`, `Src/CInit.HC:374-425` |

### 1.4 Symbol imports and the calling contract

Canonical examples:

```
; Doc/HelloWorld.DD:40-53
asm {
MSG: DU8 "Hello World\n",0;
_HELLO_WORLD::                     ; leading '_' = C-callable, '::' = exported
  PUSH RSI
  MOV RSI,MSG
  CALL PUT_STR
  POP RSI
  RET
}
Call(_HELLO_WORLD);
```

```
; Doc/HolyC.DD:175-189
asm {
HELLO_WORLD::
  PUSH RBP
  MOV RBP,RSP
  MOV RAX,'Hello '
  CALL &PUT_CHARS
  LEAVE
  RET
}
Call(HELLO_WORLD);
```

`CALL sym` / `CALL &sym` become unresolved immediates that
`AsmResolvePatches` resolves through `SysSymImportsResolve`
(`Src/AsmX64.HC:1215`, `Src/KLoadARM.HC:101-111`). `MOV RSI,MSG` is a RIP-relative
patch (`:1011-1026`). `Doc/HelloWorld.DD:70-93` shows `SF_ARG1..SF_ARG8`
(`Src/KernelA.HH:562-569`) stack arguments and `RET1 8` for callee-pops.

**Clobber contract** (`Doc/GuideLines.DD:117-133`, `Src/KernelA.HH:1777-1814`):
preserve `RBP, RSI, RDI, R10-R15` (register-variable pool); free to clobber
`RAX, RBX, RCX, RDX, R8, R9`. `PUSH_C_REGS`/`POP_C_REGS` implement the C subset.
Stock TempleOS passes **no arguments in registers** and returns in RAX; Aiwnios
now generates native ABI calls (SysV/Win64), so that contract must be
reconciled (see §3.3).

### 1.5 Register variables

`Doc/HolyC.DD:152-169`:

```hc
U0 Main() {
  //Only use REGG_LOCAL_VARS or REGG_LOCAL_NON_PTR_VARS for reg vars or else clobbered.
  I64 reg R15 i=5, noreg j=4;
  asm {
    MOV RAX,R15
    CALL &PUT_HEX_U64
    MOV RAX,U64 &j[RBP]
    ...
  }
}
```

* Parsing is fully implemented: `Src/PrsVar.HC:510-533` accepts `reg`, `noreg`,
  and an optional explicit register from `ST_U64_REGS`/`ST_F64_REGS`
  (`Src/CInit.HC:226-261`; `REG_ALLOC=33`, `REG_NONE=32`,
  `Src/KernelA.HH:1806-1808`).
* `REG_*` masks describe the pool: `REGG_LOCAL_VARS = 0xCCC0`
  (RSI,RDI,R10,R11,R14,R15), `REGG_LOCAL_NON_PTR_VARS = 0x3000` (R12,R13),
  `REGG_CLOBBERED = 0x013F`, `REGG_STK_TMP = 0x0200`
  (`Src/KernelA.HH:1810-1814`).
* A stack "shadow" slot is reserved for each reg var
  (`Doc/ScopingLinkage.DD:116`, `Src/AIWNIOS_CodeGen.HC:704-709`) so `&i[RBP]`
  still works; address-taking forces `noreg` (`Src/AIWNIOS_PrsExp.HC:1518-1529`).
* Real examples: `Src/GrBitMap.HC:73-81,699`, `Src/GrPrimatives.HC:1032-1039`,
  `Src/DocRecalc.HC:264`.

---

## 2. **[STALE]** Why it was broken at the time (root causes, with evidence)

### 2.1 AOT inline asm is hard-stopped

1. `JITFixupAiwniosAOTBlob` throws `"AOT assembler not implemented yet for
   relocs"` on **any** `asm_patches` entry under `CCF_AOT_COMPILE`
   (`Src/AsmX64.HC:1241-1245`). Even with zero patches it returns before the
   temporary-label cleanup at `:1288-1293`.
2. `PrsAsmBlk`'s AOT guard (`:1475-1499`) is both over- and under-restrictive:
   it admits global relative branches (`is_rel`) that (1) then rejects, and
   uses `to_fill->next != to_fill` (queue non-empty) at `:1494` instead of
   `tmp_to_fill != to_fill`, so **every** label definition is rejected.
3. `Src/AIWNIOS_CodeGen.HC:1425` marks the fixup call `//TODO AOT(?)` and runs it
   only if `final_start_addr` is set. **Nothing ever sets `final_start_addr`**:
   the label's `CCodeMisc.patch_addr` is written only by `CL_FinalizeRelocEx` /
   `CL_FinalizeJmpTab` (`c/cl_bridge.c:352-372,595-600`), which the Rust backend
   calls only for data relocs and jump tables
   (`cranelift_backend/src/lib.rs:3007-3031`); `IC_LABEL` is just a Cranelift
   block (`lib.rs:1596-1612`). The whole fixup pass is dead.
4. The IR boundary drops all metadata: `IC_ASM` at
   `Src/AIWNIOS_CodeGen.HC:967-969` emits only `data`/`len`;
   `__HC_ICAdd_RawBytes` (`c/parser.c:5039-5049`) stores only bytes and length.
5. `IC_RAW_BYTES` in Rust (`lib.rs:2770-2795`,
   `cranelift_backend/src/x86_bytes.rs:190-208`) is capped at **10 bytes**,
   NOP-padded, and explicitly rejects relocations. `CRANELIFT.md:321-322,481-485`
   documents this. The only inline asm that survives is `PAUSE`/`NOP`.
6. No AOT patch-table producer exists for asm. The writer
   (`Src/CMain.HC:260-383`) emits IET entries only from `CCodeMisc` relocs;
   `Src/AsmResolve.HC:51` still has `//AsmResolve(...) TODO restore ???`.
7. History confirms it never worked: commit `a4e0860` ("Add PAUSE support")
   relaxed a blanket ban to "very basic stuff"; `9b3a7cb` added the current
   preliminary guards. Cross-arch `PrsAsmBlk` AOT checks are absent
   (`AsmARM64.HC:1306-1308`), so behaviour is inconsistent.

### 2.2 JIT inline asm with symbols is also dead

Even in JIT, step 3 above means the post-compile fixup never runs, so any
patches left in the blob are applied to a stale copy. Patch-free asm works only
because it needs no fixup.

### 2.3 Register variables were deliberately disabled

* **C frontend:** `OptPassRegAlloc` (`c/optpass.c:1274-1293`) assigns sequential
  *abstract* IREG/FREG ids; the old hardware-register computation was replaced
  in commit `eff7bc5`. `CL_FunMemberSlot` (`c/cl_bridge.c:137-149`) reports
  them as slot kinds 1/2.
* **HolyC frontend:** `Src/AIWNIOS_CodeGen.HC:607-617` forcibly sets every
  member's `reg = REG_NONE` with a comment explaining that Cranelift maps
  IREG/FREG to stack slots anyway. `IC_REG` is defined but never produced.
* **Rust:** `ireg_lvalue`/`freg_lvalue` (`lib.rs:624-656`) map ids to either SSA
  `Variable`s or stack slots; the allocator is free to spill and to reuse
  registers. No physical-register constraint exists. `AIWN_IREG_SSA` is only a
  stale comment (`:421,639`), not an env knob.
* The previous HolyC graph-colouring attempt pre-coloured `reg` vars
  (`Src/AIWNIOS_CodeGen.HC` before `41908b3`) and miscompiled HCRT2
  (`BADNODE:0x100 type=-1`); it was removed. `CRANELIFT.md:213-224,450-465` and
  `DEVLOG.md:216-222` record this.

**Fundamental conflict:** SSA allocation may assign any register, reassign it at
any block boundary, spill it, and use any register as scratch. A TempleOS
`reg R15 x` demands the opposite: one fixed physical register, live across the
whole function, never spilled, and nameable from inline asm. Cranelift 0.137
has only a single opt-in pinned register (`enable_pinned_reg`, hard-wired to
R15 on x64 — `settings.rs:506`, `isa/x64/inst/regs.rs:73-79`), which is not
enabled here and is not a general mechanism. Moreover the TempleOS reg-var pool
(RSI,RDI,R10,R11,R14,R15) collides with SysV argument registers (RDI,RSI) and
volatile registers (R10,R11), and with Win64 callee-saved registers (RSI,RDI).

---

## 3. Design decisions

These are the choices this plan commits to; they should be confirmed before
coding because they shape every phase.

1. **Keep Cranelift as the sole code generator.** Raw asm is an escape hatch,
   not a second backend. This preserves the FFI thunk, TLS model, ABI work and
   the whole bootstrap.
2. **Reuse the existing IET relocation machinery instead of inventing a new
   object format.** A symbol reference from asm should end up as a named
   `CCodeMisc` with a `CodeMiscAddRef` at the exact byte offset
   (`c/parser.c:5185`, `c/cl_bridge.c:374-376`). REL32 forms then flow through
   `IET_REL_I32` + `FillInShortCalls` (`Src/CMain.HC:555-599`); ABS64 forms
   through `IET_IMM_I64`. This is the same path a normal `CALL SomeSymbol` uses.
3. **Make relocation metadata a first-class part of the IR**, not a
   post-compile side channel. Replace/augment `IC_RAW_BYTES` with a blob IR node
   that carries `(offset, width, kind, symbol, addend)` records. This is what
   lets both JIT and AOT consume one representation.
4. **Register variables get a two-tier representation:**
   * a *shadow frame slot* always exists (preserving `&i[RBP]`, debug info and
     address-taking semantics), and
   * a *physical pin* is represented explicitly and honoured by a small,
     well-defined register pool with a save/restore protocol.
   Never rely on Cranelift's allocator to accidentally keep a value in the
   named register.
5. **Define one truthful ABI for reg vars** rather than trying to keep the
   stock TempleOS clobber list while generating SysV/Win64 calls. Prefer a
   reserved pool that is callee-saved under the host ABI (e.g. RBX, R12-R15 on
   SysV) and reserve it from Cranelift's allocatable set; document that
   `reg RSI` is not portable and map it to the nearest safe physical register
   with a diagnostic.
6. **Do not re-enable the old HolyC graph colourer.** It miscompiled HCRT2. The
   pinning mechanism must be implemented in the Rust backend where the real
   allocation happens.

---

## 4. Phased implementation

### Phase 0 — Characterization harness (no behaviour change)

Goal: a repeatable failing test before touching semantics.

* Extend `tests/check_asm.sh` / add `tests/check_asm_aot.sh` with HolyC sources
  that exercise, in both JIT (`-c`) and AOT (bootstrap-generated HCRT2):
  1. `asm { MOV RAX,0x1234; RET };` (already works),
  2. a local label + `JC @@l` branch,
  3. `CALL &PutS` / `CALL _EXPORTED` symbol import,
  4. `MOV RAX,U64 [SYMBOL]` RIP-relative data reference,
  5. `DU8` data with an exported label,
  6. `I64 reg <reg> x` read and written from asm.
* Use `AsmBuf`/`DisasmBuf` for byte-level checks, and `Uf("<test>")` for
  decoded-output checks (`tests/check_x64_ops.sh` is the model).
* Remove the AOT guards temporarily **only in these tests** (via a dedicated
  `#define AIWN_ASM_AOT_EXPERIMENTAL` build) to observe the current failure
  modes, then restore. Record each failure with its file:line from §2.

Acceptance: a script that fails today on cases 2-6 and passes at the end;
case 1 remains green throughout.

### Phase 1 — Make the JIT path fully functional

1. **Carry relocations through the IR.**
   * In `Src/AsmX64.HC`, expose `CAsmPatch`/`CToFill` to the compiler via new
     bridge accessors (e.g. `CL_AsmPatchCount/At`, `CL_AsmLabelCount/At`), or
     have `PrsAsmBlk` serialize the patch list into a flat POD array alongside
     `blob->data`. Keep `CAiwniosAOTBlob` as the owner until the IR node is
     built.
   * Add an IR node (or extend `IC_RAW_BYTES` in `c/aiwn_lexparser.h` +
     `c/parser.c:5039-5049`) with fields: `bytes`, `len`,
     `n_reloc`, and a reloc array of `{ u32 off, u8 width, u8 kind, u32 sym_idx, i64 addend }`.
     Symbol references are interned into `CCodeMisc` nodes with names so the
     existing AOT writer can find them.
2. **Lift the 10-byte limit.** In `cranelift_backend/src/lib.rs:2770-2795` and
   `x86_bytes.rs:190-208`, replace the single `movabs` placeholder with the
   general blob path: copy the raw bytes into the code buffer via a `DataItem`
   (`lib.rs:409-413`) or a dedicated `raw_blobs` list, and apply every fixup in
   the existing post-link loop (`:2862-3005`). Alignment must be at least 1
   and the blob must be inside the executable region so `CL_CodeWritePtr`
   addresses are valid.
3. **Make `final_start_addr` real.** Have the Rust backend call a new bridge
   `CL_SetAsmBlobStart(misc, addr)` for the label emitted at
   `Src/AIWNIOS_CodeGen.HC:968`, so `JITFixupAiwniosAOTBlob` actually runs at
   `:1425-1437`; alternatively remove that post-pass entirely once step 1
   makes the fixups part of the IR (preferred — one source of truth).
4. **Fix the parser bugs found in research:** segment override uses `seg`
   (`Src/AsmX64.HC:749-775`), DS prefix `0x3e` vs CS `0x2e`, and the FS/GS
   case swap; `R8`/`R9` duplicate registration (`UAsmX64.HC:1171-1206`).
5. **AOT guard cleanup:** remove the throw at `AsmX64.HC:1241-1245` and replace
   the `fin:` guard (`:1475-1499`) with validation against the new reloc array.

Acceptance: tests 1-5 from Phase 0 pass in JIT; `Uf` shows the expected
symbols; no regressions in `tests/run.sh` or `check_x64_ops.sh`.

### Phase 2 — AOT relocation support

1. **Bridge from asm relocs to IET entries.** For each reloc record of kind
   REL32/REL8/ABS64/HIJ:
   * obtain/create a `CCodeMisc` with the symbol name (reuse
     `CL_RelocMiscForName(cc, name)`, already used by `helper_call`
     at `lib.rs:469`),
   * call `CL_AddShortRef(m, exec_addr + off)` for REL32
     (`c/cl_bridge.c:374-376`), which registers a `CodeMiscAddRef` at that exact
     byte and produces `IET_REL_I32` via `Src/CMain.HC:260-383`,
   * for ABS64 emit an `IET_IMM_I64` entry at the same offset (the existing
     producer at `Src/AIWNIOS_CodeGen.HC:1354-1373` shows the shape),
   * for local labels compute the displacement at AOT-write time (`@@` refs
     are within one blob, so they need no IET entry at all — resolve them in
     `PrsAsmBlk` before emitting the blob).
2. **Exported asm labels.** `L::` must create an `HTF_EXPORT` entry with a
   value that is an offset into the AOT module. `Src/AsmResolve.HC:92-105`
   already emits `IET_REL32_EXPORT`/`IET_IMM32_EXPORT`; re-enable that path
   (the `TODO restore ???` at `:51`) and feed it the blob-relative offsets.
3. **AOT data (`DU*`).** Emit as `IET_DATA_HEAP` / `IET_ZEROED_DATA_HEAP`
   entries (`Src/CMain.HC:308-331`, loader `c/loader.c:279-294`) rather than
   inline code bytes when it contains symbol references.
4. **Cross-target parity.** Apply the same guard removal to `AsmARM64.HC` and
   `AsmRISCV.HC`; only x86 gets full tests first.

Acceptance: Phase 0 tests 2-5 pass from a **bootstrapped** HCRT2.BIN, i.e.
`./aiwnios -b` followed by `Uf("<test>")` and stock-style behaviour comparison;
`Errs:0`, suite unchanged.

### Phase 3 — Register variables

This is the hardest part; do it last and incrementally.

1. **Frontend representation.** Stop forcing `REG_NONE` in
   `Src/AIWNIOS_CodeGen.HC:607-617`. When a member has a named register from
   `ST_U64_REGS`/`ST_F64_REGS`, emit `IC_IREG`/`IC_FREG` with a *physical id*
   from `KernelA.HH:1785-1814`, while still reserving the shadow frame slot
   (`:704-709`). Keep `noreg` and address-taken variables as frame slots
   (`Src/AIWNIOS_PrsExp.HC:1518-1529`). Do this behind a build flag
   (`AIWN_REG_VARS=1`) initially; bootstrap with it off until stable.
2. **Define the pinned pool.** Choose a small set of host-ABI callee-saved
   registers (SysV: RBX, R12, R13, R14, R15; Win64: RBX, RBP, RSI, RDI,
   R12-R15) and reserve them from Cranelift's allocatable set. This requires a
   new flag in `cranelift_backend/src/lib.rs:1178-1196` plus a custom
   `MachineEnv`/register-environment change (or Cranelift's `enable_pinned_reg`
   for a single R15 value as a first milestone). Use the existing REGG_* masks
   only as documentation; do not trust them as enforcement.
3. **Backend pinning.** In `ireg_lvalue`/`freg_lvalue` (`lib.rs:624-656`), route
   pinned ids to a new `Val` variant that carries a physical register number
   and a shadow slot. Reads/writes must:
   * keep the value in the pinned register at every program point,
   * spill to the shadow slot only around calls that may clobber it, then
     restore (explicit save/restore at call sites — including `helper_call`
     and the FFI thunk),
   * suppress Cranelift's spilling for these values (reserve the registers).
4. **Inline asm interface.** Extend the asm grammar so a pinned var can be
   named as an operand whose encoding is the physical register. Two options,
   in order of safety:
   * (a) keep the documented `&i[RBP]` shadow-slot access and *also* allow the
     bare register name `R15` to refer to the pinned value; implement by
     mapping the name to the pin record during `PrsX86AddrMode`
     (`AsmX64.HC:116-132`). This avoids asm participating in SSA dataflow.
   * (b) add operand placeholders to `IC_RAW_BYTES` tied to SSA variables
     (future work) — much harder, because Cranelift's `movabs` patch trick
     only targets whichever register it happened to allocate.
5. **Debug info.** Restore `mlst->reg` for `FunRep()`/`UpdateRegVarImg`
   (`Src/ADbg.HC:231-277`) from the pin table so the debugger shows the real
   register name, and keep `&i[RBP]` working via the shadow slot.

Acceptance: `I64 reg R15 i=5; asm { MOV RAX,R15 };` prints 5 in JIT **and**
AOT; `&i[RBP]` still prints 5; `reg i` where `i` is address-taken is diagnosed
as `noreg`; full bootstrap with the flag on is `Errs:0` and the suite stays
`pass=30 fail=1`.

### Phase 4 — Syntax completeness

* Implement `IMPORT sym,...;` (`AsmX64.HC:1369-1370`) as an explicit import
  declaration that creates `CHashImport` entries early, so AOT knows the symbol
  before emitting code.
* Implement `USE16/USE32/USE64` and `ALIGN n,fill` (currently only documented);
  keep `ORG`/`$$` semantics aligned with position-independent AOT modules.
* `BINFILE "f"` is dead (`Src/CInit.HC:374-425`); either register the keyword
  and implement it via `IET_DATA_HEAP`, or remove it from `Doc/Asm.DD`.
* Fix the `X86_OPERAND_IMM8` duplicate `#define` (`UAsmX64.HC:17,30`) and the
  remaining renamed-mnemonic display artifacts (already partly addressed by
  the generated `op_disp_name` column).

### Phase 5 — Documentation and regression gate

* Update `CRANELIFT.md` §"Known limitations" (`:481-485`) and
  `Doc/Asm.DD` to state what is now supported in AOT, including the reg-var
  pool and the clobber rules under SysV/Win64.
* Record the design in `DEVLOG.md` with before/after disassembly and bootstrap
  results.
* Keep `tests/check_asm_aot.sh` and `tests/check_x64_ops.sh` in the standard
  gate list (alongside `check_raw_bytes`, `check_debug_info`, `check_rel32`).

---

## 5. **[STALE]** Concrete data-structure / API inventory (as of 2026-11-21)

| Layer | Today | Needed |
|---|---|---|
| `Src/AsmX64.HC` | `CAsmPatch {imm,sz,rip,is_rel}`, `CToFill {h}`, `CAiwniosAOTBlob {asm_patches,to_fill,len,data,final_start_addr}` (`:7-14,56-61,1157-1159`) | flat reloc array with symbol index + kind + width; `final_start_addr` removed or set by a bridge |
| `c/parser.c` | `__HC_ICAdd_RawBytes(cc, ptr, sz)` (`:5039-5049`) | add reloc metadata parameters; intern symbol names into `CCodeMisc` |
| `c/aiwn_lexparser.h` | `IC_RAW_BYTES` opcode + node fields | new fields / new `IC_ASM_BLOB` node |
| `cranelift_backend/src/lib.rs` | `DataItem {bytes,align,misc}` (`:409-413`), raw-byte cap 10 (`:2770-2795`), reloc loop (`:2862-3005`) | arbitrary-length blob, fixup list applied in the post-link loop, pinned-register pool |
| `cranelift_backend/src/x86_bytes.rs` | `raw_bytes_magic` ≤10 bytes, `sequence_point()` trick (`:190-208`) | general patch table; keep the Fs/Gs `atomic_rmw` rule (AGENTS.md) |
| `c/cl_bridge.c` | `CL_AddShortRef`, `CL_FinalizeRelocEx`, `CL_RelocMiscForName` | add a bridge to register an asm reloc at an arbitrary byte offset |
| `Src/CMain.HC` | IET writer (`:260-383`), `FillInShortCalls` (`:555-599`) | emit IET entries from asm relocs and exported labels |
| `c/loader.c` | applies IET entries (`:207-294`) | no change if we reuse existing IET kinds |

---

## 6. Risks and open questions

1. **Pinned registers vs Cranelift.** Reserving registers from Cranelift's
   allocator may require a patched cranelift-codegen (a Cargo patch) or the
   single `enable_pinned_reg` compromise. Confirm which is acceptable before
   Phase 3 — it is the largest technical risk.
2. **ABI choice.** TempleOS's reg pool collides with SysV/Win64 argument and
   volatile registers. Decide whether to (a) reserve a safe callee-saved pool
   and diagnose other names, or (b) introduce a custom calling convention for
   functions with reg vars. Plan currently assumes (a).
3. **AOT blob placement.** Raw bytes emitted as data after the function may be
   outside direct `E8 rel32` range or may fall in a different section; the
   blob must live in the executable code region and its relocations must be
   patched before `WriteProtectMemCpy` (`Src/AIWNIOS_CodeGen.HC:1431-1433`).
4. **`$$`/ORG in AOT.** Position-independent modules cannot honour an absolute
   ORG. Decide whether to reject it for AOT or reinterpret it as an offset.
5. **Cross-target.** ARM64/RISC-V use completely different opcode tables
   (`Src/UAsmARM64.HC`, `Src/UAsmRiscV.HC`) and are described as gutted; keep
   them out of scope until x86 is green, but remove their AOT guards
   consistently to avoid silent divergence.
6. **Regression surface.** `HCRT2.BIN` contains PAUSE raw bytes
   (`tests/check_raw_bytes.sh`: 17 sites). Any change to `IC_RAW_BYTES` must
   keep those working and keep `Errs:0 Warns:1713`, suite `pass=30 fail=1`.

---

## 7. Order of work / go-no-go gates

```
Phase 0  -> harness exists and fails on cases 2-6        (no source changes)
Phase 1  -> JIT: cases 1-5 pass, suite unchanged
Phase 2  -> AOT: cases 1-5 pass after fresh bootstrap, IET entries inspected
Phase 3  -> reg vars: case 6 passes JIT + AOT, suite unchanged
Phase 4  -> syntax gaps closed, docs updated
Phase 5  -> final gate: Errs:0, suite 30/1, all check scripts, verifier clean
```

Each phase ends with `./aiwnios -b`, `AIWN_VERIFY_CODE=1 ./aiwnios -b`,
`tests/run.sh`, and the full `tests/check_*.sh` set. Do not start the next
phase until the previous one's gate is green.
