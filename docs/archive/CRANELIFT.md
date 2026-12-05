# Cranelift backend — working notes

Notes for the Rust/Cranelift code generator.  It is the **only** backend: the
old x86 emitter (`c/x86_64_backend.c`) and its assembler (`c/x86_64_asm.c`)
were deleted in commit `a7e4df4`, and `AIWN_BACKEND_X86` is gone with them.

## Status (2026-11-22)

- `./aiwnios -b` completes with `Errs:0 Warns:1714` (~1.86 s median; **[STALE]**
  the old "~3 s" figure predates the allocator/frontend work) and writes a
  working `HCRT2.BIN` / `HCRT2.DBG.Z`.  Verify mode (`AIWN_VERIFY_CODE=1`) also reports
  `Errs:0 Warns:1714` with **0 verifier errors**.
- Behaviour suite (`tests/run.sh`, stock vs new): **pass=30 fail=1**.  The one
  failure is the intentional `Caller()` backchain depth difference — see
  "ABI differences vs stock" below.
- All 15 `tests/check_*.sh` scripts pass, including the new
  `check_regvar_physical.sh` (physical reg-var assignment, asm writes, and
  `reg Rn` parameters).
- **Cranelift is now a vendored fork** (`cranelift_backend/vendor/`), applied via
  `[patch.crates-io]` in `cranelift_backend/Cargo.toml`.  Package *versions* are
  unchanged (0.137.3).  See "The vendored Cranelift fork" below.
- The former "F64 globals fault" bug is **fixed**: it was the same root cause
  as the general F64 corruption (see "Mixed I64/F64 arithmetic").
- All the phase-1 workarounds are gone: `OPTf_NO_REG_VAR` and the
  `#ifdef STAGE1 mp_cnt` override were removed upstream in `41908b3`.

## The vendored Cranelift fork (2026-11-22)

`cranelift_backend/vendor/cranelift-codegen` and `cranelift-codegen-meta`
(0.137.3) are a local fork, patched in **Cargo.toml** (not `.cargo/config.toml`
— the latter is not reliably read when cargo is invoked with
`--manifest-path`).  Cargo.toml's dependency *versions* are untouched; only the
`[patch.crates-io]` paths are new.  The fork adds:

- `asm_bytes(Constant)` CLIF instruction + `MInst::RawAsmBytes`.  Raw machine
  bytes live in the IR constant pool and are emitted by `MachBuffer::put_data()`.
  This is the proper inline-asm mechanism: no movabs magic, no 10-byte cap, no
  post-link byte patch.  Used by `IC_RAW_BYTES` patch-free blobs and by the
  Fs/Gs segment load (`mov r15, gs:[off]` then `get_pinned_reg`).
- `unwind_info=false` and both Spectre-mitigation settings are disabled for
  **all** compiles (no unwind consumer, and all code lives in a trusted
  in-process code heap).  Only the C-frontend bootstrap stage
  (`has_cur_fun != 0`, the `c/` stage-0 compiler) additionally uses
  `regalloc_algorithm=single_pass`: code quality does not matter for the
  throwaway bootstrap compiler, while HCRT codegen keeps the backtracking
  allocator.  The ISA cache is keyed by `(pin_mask, bootstrap_c)`.
- Multi-register pinned GPRs: settings `pinned_gpr_lo/pinned_gpr_hi` encode a
  16-bit mask; `create_reg_env_systemv` excludes those GPRs from both
  allocatable pools and caches one `MachineEnv` per mask.  New CLIF ops
  `get_pinned_reg_n`, `set_pinned_reg_n`, `mov_pinned_reg` (with a
  `MovPRegToPReg` MInst for direct phys-to-phys moves).  `reg Rn` locals live in
  the physical GPR for the whole function; a shadow slot exists only for
  `&i`/debug.  All pinned GPRs are saved/restored at function boundaries
  (HolyC treats reg vars as callee-saved, even R11/RDI/RSI).
- `Context::finalize_relocs(base, resolve)` + `ResolvedReloc`: Cranelift applies
  all external relocations itself via `MachBufferFinalized::data_mut()`,
  including the direct-call `E8 rel32` displacement and libcall `Abs8`
  immediates.  The backend resolves names and delegates short symbols
  (`CL_AddShortRef`); there is no manual code byte patching anywhere.
- Per-thread `Box<MachBufferInner>` pooling: `MachBuffer::new()` pops and
  `clear()`s a recycled box, and the backend calls
  `Context::recycle_code_buffer()` after copying code into the code heap
  (measured 1234/1234 reuse in a small test).

`x86_bytes.rs` (the old movabs-magic patcher) was deleted; no references remain.

### Register variables: HolyC encoding gotcha

`src/AIWNIOS_PrsExp.HC` encodes `reg Rn` **locals** as `-2000-n` (R15 as
`-1001`).  `Src/AIWNIOS_CodeGen.HC` used to emit `reg Rn` **parameters** with
the raw physical register number (`11` for R11), which the backend mistook for
a direct hardware-register reference and left as a plain stack local.  Both
paths now use the same encoding.  Raw positive ids in `IC_IREG` nodes are
direct hardware-register references (RAX, …) and must **not** be pinned —
pinning them stalled the bootstrap with ~96 `incdec non-lvalue` errors.

## Architecture

```
c/parser.c / Src/*.HC
        │  postfix CRPN IR
        ▼
c/optpass.c  Compile()
        │  (FixFunArgs, ExpandPtrs, ConstFold, RegAlloc, …)
        ▼
c/cl_bridge.c : OptPassFinal()      ← dispatcher (no fallback)
        └── always → CL_Compile()   (Rust, cranelift_backend/)
```

`c/cl_bridge.{c,h}` is a layout-hiding C API over `CRPN`, `CCodeMisc`,
`CHashFun`, `CHashGlblVar`, plus code-heap allocation and reloc finalization.
Rust never reads a C struct directly.

**Generated constants and C header.** `cranelift_backend/build.rs` parses
`c/aiwn_lexparser.h` and `c/aiwn_hash.h` and writes `$OUT_DIR/ir_constants.rs`,
which `lib.rs` includes.  The IC_* / `__IC_*` opcodes (an anonymous C enum),
the ICF_* flags, CMT_* misc kinds, RT_* raw types, CLSF_* flags and HTT_BITS
(the OR of the C `HTT_*` defines) therefore have a single source of truth in
the C headers; the build fails loudly if a required name disappears.  The
same build.rs runs cbindgen over the Rust FFI surface to regenerate the
committed `c/cl_bridge_generated.h`.  `CL_NODE_NONE` is now a `pub const` in
Rust (cbindgen emits the C `#define`), and the C-only helpers previously
hand-declared in `c/cl_bridge.h` (`__HC_NoteBadNode`, `CL_MakeFFIThunk`,
`CL_FFI_Dispatch`, `CL_Addr_FFIDispatch`, the Fs/Gs and math helpers) are
declared in Rust's `extern "C"` block purely so cbindgen generates their
prototypes.  `c/cl_bridge.h` is now only forward typedefs, the generated
include, and the four `_Static_assert`s cbindgen cannot express.

**Opt levels.** Cranelift 0.137 exposes `none`, `speed` and `speed_and_size`
(no `best`/`size`).  In this version these are really *two* behaviours: the
only consumer of `opt_level` is `Context::optimize()`, which skips the egraph
pass entirely for `none` and runs the same egraph with the same fixed cost
model for both `speed` and `speed_and_size`.  No other flag is a preset of the
level, and no x64 lowering/ISLE rule reads it, so `speed` and
`speed_and_size` produce byte-identical code.  Unreachable-code elimination,
constant-phi removal and CFG/domtree construction run at every level.

The bootstrap compiler defaults to `speed_and_size`, runtime JIT to `speed`.
Override with `--boot-opt-level=<level>` / `--jit-opt-level=<level>`, or from
HolyC with `CL_SetOptLevel(which, level)` and `CL_GetOptLevel(which)`
(declared in `KernelA.HH`; `which` 0=AOT, 1=JIT, level 0=none, 1=speed,
2=speed_and_size).  The ISA cache is rebuilt when either level changes.

**Which level for Aiwnios (measured 2026-11-20):**

| Runlevel | `none` | `speed` / `speed_and_size` | Verdict |
|---|---|---|---|
| AOT bootstrap compile | 1648 ms | 1801 / 1814 ms | `none` is ~8% faster to compile, but… |
| AOT-generated compiler runtime (fixed JIT workload) | 107 ms | 82 / 81 ms | …its output is ~30% slower, and 40% larger (`Code:3289C0` vs `2A6FD0`).  HCRT2.BIN is reused by every later session, so **keep `speed_and_size`**. |
| JIT compile of 300 functions | 75 ms | 85 / 82 ms | `none` ~9-12% lower latency; useful for GUI responsiveness |
| JIT hot-loop / pointer-heavy runtime | 59-67 ms | 62-69 ms | no measurable disadvantage from `none` |

The egraph's relevant passes for HolyC are constant folding, alias-analysis
redundant-load elimination and loop analysis; its fixed per-function setup is
mostly wasted on the 1-5 node functions that dominate the 27k bootstrap
compiles.  Keep the current defaults (`speed_and_size` for AOT, `speed` for
JIT): the JIT default is the conservative choice for complex game code, and
`--jit-opt-level=none` is the measured latency lever if responsiveness needs
it.  The ABI-critical settings (`preserve_frame_pointers=true`, `is_pic=false`,
no probestack) are independent of the level, as are the raw-byte Fs/Gs patches
and the direct `E8` call relocations.  Other unexposed Cranelift knobs worth
trying before changing `opt_level` are `regalloc_algorithm=single_pass` and
`unwind_info=false`.

Release builds use `panic = "abort"`; normal compile failures return NULL from
`CL_Compile`, panics abort the process (there is no `catch_unwind` recovery).
`rust-toolchain.toml` pins the nightly and CMake hard-fails when cargo is
missing, since Cranelift is the only backend.

The Rust crate must be rebuilt *and* relinked on `lib.rs` changes — CMake only
re-runs `cargo` when `Cargo.toml`/`lib.rs` are newer than the `.a`:

```sh
cd cranelift_backend && cargo build --release --offline
cmake --build <builddir> -j2 --target aiwnios
./aiwnios -b        # rebootstrap HCRT2.BIN before -c testing
```


## Mixed I64/F64 arithmetic (the big one, fixed in `a7e4df4`)

**Symptom:** every F64 literal was corrupted — `F64 a=3.;` produced a value
whose bit pattern was the integer `3`, so `a` printed as `0.000000`, `ansf`
was garbage, and `(I64)` casts of F64 appeared to "convert by value" instead of
reinterpreting bits.

**Root cause:** the unified int64 ABI keeps every intermediate in a GPR, so
`Backend::to_f64()` (a `bitcast`) *reinterpreted* the bits of an integer
operand as a denormal double whenever one side of a mixed op was not F64.
The **C frontend** inserts `IC_TO_F64` for such operands, so it never hit this.
The **HolyC frontend does not**: `Src/Lex.HC` computes
`cc->cur_f64 = i*Pow10I64(-k)` and the Src translation emits a bare
`IC_MUL(F64)` with an I64 left operand.  Every F64 literal in the compiler
therefore reached `__HC_ICAdd_F64` (`c/parser.c`) as its own integer.

**How it was isolated:** `AIWN_BOOT_OVERRIDE` with a C-frontend test printed
`lit1:4607182418800017408` (correct `0x3FF0000000000000`), proving the C
frontend + backend were fine and pinning the bug on the Src path.

**Fix:** `Backend::as_f64(bits, raw)` — `bitcast` when the operand really is
F64, `fcvt_from_sint/uint` otherwise.  Used everywhere an integer operand may
reach a float op: `IC_ADD/SUB/MUL/DIV`, `IC_POW`, the `*_EQ` compound assigns,
`emit_cmp`, `IC_MAX_F64`/`IC_MIN_F64`, `IC_SQRT`, `IC_SQR*`, `IC_SIN/COS/TAN/ATAN`.

**The other direction (F64 result → I64 destination) was still broken until
2026-11-08 (b).**  `binop_bits()` — the compound-assign path — always ended in
`from_f64()` (a `bitcast`), so `I64 m[16]; m[i] *= s;` stored the double's raw
bits into the integer element instead of truncating the product: stock prints
`2.5*2^32 → 8589934592`, we printed `4755801206503243776` (the bits
`0x4200000000000000`).  Every HCRT2 4x4 matrix goes through `Mat4x4Scale`
(`Src/GrMath.HC:159`, `m[i]*=s`) and `Mat4x4MulMat4x4Equ`, so `dc->r` held raw
doubles; the BlazeItFgt title screen then transformed `lines[i].y = -25` into
`y = -1032847360`, and `Line()` (`Src/GrMath.HC`) walked a 1.4-billion-pixel
line — an apparent hang in the game loop.  Fix: `Backend::box_float(v, dest_raw)`
— `bitcast` only when the destination really is an F64, `fcvt_to_sint/uint_sat`
otherwise.  (`IC_EQ`, the plain assignment, already converted both ways; only
the `*_EQ` path was wrong.)

**Debugging trap:** `AIWN_F64DBG=1` prints `bits=…` *before* `A_CALLOC`, so
`node=(nil)` in the first line of each pair is expected — don't chase it.

## Constants: the raw type comes from the node *kind* (TOOM fix)

**Symptom (only on the Src/HolyC path):** an integer expression folded inside a
float context produced garbage.  TOOM's
`GR_WIDTH/2+cam_fov/(cam_fov/2)*(GR_WIDTH/2)` printed
`13933011347177472000.000000` instead of `960.000000`
(`0x408e000000000000` = 960.0 reinterpreted, then `fcvt_from_sint`'d).
Reduced tests: `t120_toomf64.HC`, `t121_mixadd.HC`, `t122_atx.HC`.

**Root cause:** `AssignRawTypeToNode` left an `IC_F64` *constant* node tagged
`RT_I64i` (and conversely an `IC_I64` that was folded in an F64 context tagged
`RT_F64`).  The backend trusted `CL_RawType(node)` for constants, so
`IC_F64` pushed the double's bit pattern as an integer; any later `as_f64()`
then *converted* that huge integer instead of using the double.

**Fix:** mirror stock's `ic_i64`/`ic_f64` cases in `c/x86_64_backend.c`
(`tmp.mode = MD_F64; tmp.raw_type = RT_F64;` — they never consult
`rpn->res.raw_type` for a constant):

- `IC_F64` → always `RT_F64`.
- `IC_I64`/`IC_CHR` whose raw type is `RT_F64` → demote to `RT_I64I`.

Temporarily gated behind `AIWN_NO_F64RAW=1` while bisecting the post-fix blaze
GUI hang (see DEVLOG.md "Open regression").

**General lesson:** in this IR a node's *kind* is authoritative for its own
type; `res.raw_type` is a hint produced by a pass that can be left stale after
folding.  Only trust the raw type for `IC_IREG`/`IC_FREG`/`IC_LOCAL`/… where the
type genuinely comes from the declaration.

## Bit-string ops: `IC_BT`/`BTS`/`BTR`/`BTC` and locked `IC_LBT*`

`Backend::emit_bitstring()` (fixed in `a570676`) implements x86
`BT r/m64, r64` semantics: the touched qword is `addr + (bit>>6)*8` and the bit
is `1 << (bit & 63)`, so bit indices > 63 work (verified 63/64/65).

- Non-locked: plain load / modify / store, report the pre-image bit.
- **Locked (`IC_LBTS/LBTC/LBTR`)**: cranelift `atomic_rmw`, which lowers to a
  genuine `lock or/and/xor` (or a `cmpxchg` loop for the general case).  It
  returns the previous value, which is exactly what BT reports.
- `IC_LBT` (test only) is `or` with zero — a real atomic read.
- Cranelift's `MemFlags` have **no** lock/atomic bit; `atomic_rmw` is the only
  way to get a `lock` prefix.  This is what the old `FIXME` asked for.
- x86 has no `BT` for a *register* bit index without a memory operand, and
  `atomic_rmw` requires one — which matches, since all four ops take `*addr`.
- Verify with `Uf("Tgt")`: the disassembly should show `LOCK OR/AND/XOR U64 …`.

## DBG.Z source locations

`__HC_Compile`'s `dbg_info` out-param is filled from cranelift's source
locations (`b.set_srcloc(SourceLoc::new(ic_line))` → `get_srclocs_sorted()`),
writing the absolute code address of the first instruction of each source line
into `dbg_info[line - min_line]`.  Previously the Rust backend ignored the
parameter entirely, so `AiwniosCompile`'s `body[]` stayed zero and
`HCRT2.DBG.Z` carried **no line addresses at all** (broken for `Man()`, `Uf()`
and the debugger).

- The writer (`__DbgInfoWrite`) stores addresses relative to `body[0]`;
  `DbgInfoRead` rebases them onto `exe_addr`, so slots must be absolute here.
- Slot count mirrors `AiwniosCompile`'s allocation: `(max_line-min_line+2)`.
- To inspect: run aiwnios and `FileRead` the `.Z` (auto-decompresses) then
  `FileWrite` it to a non-`.Z` name; the format is per-function
  `I64 type; name\0 file\0 help_idx\0; U32 min,max; U32 offs[max-min+2]`.
  `HTT_FUN` is **0x40** on the HolyC side (0x10 on the C side) — a parser that
  uses the C numbering aborts on the first record.
- Validation: `Uf()` disassembles the function off `body[0]`/`body[max+1-min]`
  and reports the same variable layout as stock; `Man` has filled slots.

## Register allocation is *not* the backend's job

The Src live-variable analysis and graph coloring (`LiveVariableAnalysis`,
`GraphColor`, `CVarRenumber`, `_RPNConnect`, …) were **deleted** in `41908b3`
along with the `OPTf_NO_REG_VAR` workaround that existed only to skip them.

Reason: `Backend::ireg_addr()`/`freg_addr()` map `IC_IREG`/`IC_FREG` to **stack
slots** keyed by id, so the virtual register numbers the pass computed never
reached a machine register.  Cranelift's SSA allocator does the real work.
`AiwniosCompile` now unconditionally sets `mlst->reg = REG_NONE` (which is what
`TARGET_BYTECODE` always did).  Symptom of the old bug: `BADNODE:0x100
type=-1` during bootstrap.  Generated code shrank by ~14.5 KB.

**Exception (2026-11-22):** an explicit `reg Rn` declaration is a real physical
register request, not a virtual-reg id — it is encoded as `-2000-n` (R15 as
`-1001`) and honoured via the fork's pinned-GPR instructions.  Ordinary locals
still use Cranelift SSA allocation (or the frame).  See the fork section.


## ABI

- Every HolyC value is a 64-bit bit pattern (`i64`), including `F64`.
- Generated functions use the **platform-native** calling convention with
  `i64` parameters and an `i64` return: SystemV on Linux/BSD, the Microsoft
  x64 ABI (RCX/RDX/R8/R9, 32-byte shadow space, no red zone) on Windows.  The
  backend takes it from `isa.default_call_conv()` and stores it in
  `Backend::call_conv`, so generated functions, helper calls, C imports and
  libcalls all agree with the C compiler.  This replaces the old "push every
  argument on the stack, `ret 8*argc`" convention.
- `F64` is bit-cast (`bitcast`) when entering/leaving float instructions.
- C imports (`PrsAddSymbol`):
  - naked: called through the raw C pointer (`orig_fun_ptr`) with its declared
    SysV signature (F64 args/returns in XMM, others in GPRs).
  - `STK_*` wrappers: a `int64_t[]` is materialized on the Cranelift stack and
    the wrapper is called with that pointer.
  New `CLSF_CIMPORT` / `CLSF_CIMPORT_NAKED` flags in `aiwn_hash.h` mark these.
- Calls to not-yet-compiled HolyC functions go through an 8-byte reloc slot in
  the code blob; `SysSymImportsResolve()` patches it, exactly like the old
  backend.
- All function addresses are emitted as `iconst`; only data (strings, reloc
  slots, statics) uses `GlobalValueData::Symbol` (Abs8) relocations, fixed up
  after the blob is placed.
- Cranelift keeps a real frame pointer: `preserve_frame_pointers = true`, so
  every HolyC function emits `push rbp; mov rbp,rsp … pop rbp; ret` and
  `Caller()` / `__CallerBP()` can walk the rbp chain.  (The setting name in
  0.137.3 is `preserve_frame_pointers`, **not** `enable_frame_pointers` — **[STALE]**
  older notes say 0.136.5; the vendored fork is pinned at 0.137.3)
  a wrong name is a hard error, "No existing setting named …".)

### ABI differences vs stock (intentional)

The slim FFI shim replaced stock's `GenFFIBinding` x86 trampoline, which did
`push rbp; mov rbp,rsp` before calling the wrapper.  That extra frame is gone,
so `Caller()` reports **one frame deeper** than stock — `PrintErr`'s
`"%,p %,p %,p %,p"` shows `&Caller &Leaf &Mid` where stock shows
`&Caller &Mid &Main`, and `PrintWarn`/`PrintErr` no longer appear in the
chain.  This is cosmetic (all symbols named are valid) and is the sole
remaining failure in the comparison suite (`t02_f64.HC`).  It was left as-is:
preserving it would mean re-adding a dummy frame purely to match stock's
backtrace, which the user explicitly said was not the goal.

## Frame model

The existing IR frame semantics are preserved:

- `IC_BASE_PTR(off)` / frame member = `frame_base - off`.
- `IC_IREG(id)` / `IC_FREG(id)` are treated as virtual stack slots keyed by id
  (they are hardware registers only in the old backend).
- **Frame slot sizing is exact**: the backend pre-scans the IR for the
  minimum `IC_BASE_PTR` offset (including the HolyC prologue destinations).
  `OptPassMergeAddressOffsets` folds pointer arithmetic onto base-ptr nodes,
  which can address *above* the base (negative offsets); the slot is sized
  `align16(frame_size + neg_span + 16)` — no blanket slack.  The region
  `[frame_raw, frame_raw + frame_size)` holds the positive (C-frontend)
  offsets; the tail above `frame_base` holds negative ones.
- Incoming args:
  - C frontend (`cur_fun != NULL`): `argc` block params are stored into the
    member slots selected by `OptPassRegAlloc` (frame / IREG / FREG).
  - HolyC frontend (`__IC_ARG` / `IC_GET_VARGS_PTR`): prologue stores the
    `i`-th incoming param into the destination node preceding the argument
    marker.
- Variadic functions: the call node layout is `[__IC_VARGS, argc, fixed…,
  function]`; `__IC_VARGS` builds an extras array and passes its address as the
  final `argv` parameter.

## Lowering notes

- The IR is a postfix stack machine in *reverse physical order*.  A Rust
  `Vec<Val>` models the value stack; `Val` can carry an address (`addr`) for
  lvalues so assignments, `&`, `*` and compound operations work.
  Concretely: the backend walks the queue oldest→newest; a call pops its
  `length` arguments off the top of the value stack, then the callee — so in
  the Src emission the callee value must be queued *before* the argument
  values (see the `IC_FS` translation below).
- Labels become Cranelift blocks; `IC_GOTO_IF` branches to the label when its
  operand is true.
- `switch` / `switch[x]` lower to compare chains over the jump table.
- `start:` sub-switch blocks use a `sub_ret` variable: `IC_SUB_CALL` stores a
  continuation id and jumps to the start block; `IC_SUB_RET` dispatches back
  through a compare chain.
- `IC_AND_AND` / `IC_OR_OR` / `IC_XOR_XOR` boolify both operands (matching the
  old backend's value-context behaviour).
- `IC_TYPECAST`/`IC_POS` preserve lvalues; function-pointer `IC_DEREF` treats
  pointer storage as a no-op dereference but still allows assignment.
- **A cast is a bit reinterpretation for rvalues, but a mixed I64/F64
  *arithmetic* op converts** — see "Mixed I64/F64 arithmetic".  `(I64)` on an
  F64 yields the bit pattern (stock's `vmovq`); multiplying an I64 into an F64
  must `fcvt` the integer, not bitcast it.
- `IC_LOCK` is currently a no-op (as on x86).
- Bit-string ops (`IC_BT`/`BTS`/`BTR`/`BTC`/`LBT*`) and `` ` `` (`IC_POW`) are
  implemented (the old backend left `IC_POW` as a TODO); see
  "Bit-string ops" for the locked/atomic details.
- `__IC_STATICS_SIZE` / `__IC_STATIC_REF` / `__IC_SET_STATIC_DATA` (HolyC JIT
  path) are implemented with one zero-filled statics data item.
- **[STALE]** `IC_RAW_BYTES` (inline asm) is not representable in Cranelift;
  bootstrap sources do not contain real `asm{}` statements.  *Current: the
  vendored fork adds `asm_bytes(Constant)`/`MInst::RawAsmBytes`, so patch-free
  blobs (including PAUSE) are emitted directly in the CLIF — see "The vendored
  Cranelift fork" and `check_raw_bytes.sh`.
- **Srclocs**: `b.set_srcloc(SourceLoc::new(ic_line))` is set for every node
  with a nonzero `ic_line`; this is what fills `dbg_info` (see
  "DBG.Z source locations").

## HolyC TLS model (Fs/Gs)

Stock x86-64 semantics: `Fs->x` compiles to `mov reg, gs:[off]` followed by a
member load, where `off` is a **fixed** offset from the `%gs` base allocated
by `__bootstrap_tls()` (`FS_OFF=0xF0`, `GS_OFF=0xF8`; `GetHolyFsPtr()` returns
the offset, `GetHolyFs()` the value).  Historical notes (the C-helper path)
are kept below; **current implementation** uses the fork:

- `Backend::fsgs_load()` emits `mov r15, gs:[off]` via `asm_bytes` and reads
  the result with `get_pinned_reg`.  No movabs placeholder, no
  `sequence_point()` egraph fence, no `atomic_rmw`, no post-link patch.
- `has_pinned` must detect Fs/Gs lowered as `CL_FsLoad`/`CL_GsLoad` reloc
  imports (not just `IC_FS`/`IC_GS` nodes), otherwise `get_pinned_reg` is
  emitted in a function whose ISA does not enable pinned registers and the
  verifier reports `GetPinnedReg/SetPinnedReg cannot be used without
  enable_pinned_reg`.  Guard the scan to `IC_RELOC` nodes only — calling
  `CL_RelocName` on arbitrary `misc` pointers crashes at startup.
- If the same function has a `reg R15` local, the segment load clobbers R15;
  `fsgs_load()` restores it from the shared `-1001` shadow slot after the load.

Historical (superseded) lowering:

- `Src/AIWNIOS_CodeGen.HC` translates Src-IR `IC_FS`/`IC_GS` into
  `IC_RELOC("CL_FsLoad"/"CL_GsLoad") + IC_I64(offset) + IC_CALL(1)` — note
  the callee is queued *before* the offset argument (value-stack order).
  The offset operand comes from the `__Fs`/`__Gs` symbol value
  (`exe_addr` = the fixed TLS offset), exactly like stock.
- The CMT_HASH_ENTRY misc + `__HC_ICAdd_RelocUnique(&misc->addr, …)` linkage
  is load-bearing: the Src-side AOT writer only turns `CMT_HASH_ENTRY` miscs
  into `CAOTImportExport` entries, so helper imports created purely on the
  C-frontend side (`AddRelocMisc`, type `CMT_RELOC_U64`) are invisible to it
  and their slots never get patched.  This was the cause of the "slot
  contains 0/DoNothing" crashes.
- `CL_FsLoad`/`CL_GsLoad` (c/cl_bridge.c) are two-instruction asm helpers:
  `mov reg, gs:[rdi]; ret`.  They are registered with `PrsAddSymbolNaked`, so
  the loader patches AOT slots with the raw C address (naked → no thunk).
- JIT: `IC_RELOC` for an already-defined symbol is lowered to an immediate
  via `CL_SymValByName` (which mirrors the loader's lookup — naked imports
  only create an `HTT_EXPORT_SYS_SYM` entry, so that type mask must be
  included); only undefined symbols (forward refs) keep the slot +
  `CHashImport` mechanism.

## FFI thunk

`CL_MakeFFIThunk` prepends a 32-byte-trampoline (`BODY_OFF`) to the Cranelift
body:

```
push rbp; mov rbp,rsp; call body; mov rsp,rbp; pop rbp; ret
```

- Generated frames leave `rsp % 16 == 0` at every call site: the prologue is
  `push rbp` (8) plus a 16-aligned frame (all 23,150 `sub rsp,N` prologues in
  `HCRT2.BIN` have `N % 16 == 0`).  So callers arrive at the thunk with
  `rsp % 16 == 8` and `push rbp` leaves 0 — the old `and rsp,-16` was a no-op
  and is no longer emitted.  Fresh tasks seed `rsp % 16 == 8` in
  `asm/swapctx{,WIN}.s`'s `AIWNIOS_makecontext` (`lea rdx,[rdx-8]` / `lea
  r8,[r8-8]`): `setcontext` enters via `jmp`, so makecontext reserves the 8
  bytes a real `call` would have pushed, for both callers (`Src/KTask.HC` and
  `c/bungis.c`).  **Centralised there on purpose** — an earlier attempt put
  `- 8` in `Src/KTask.HC` instead; besides duplicating the rule at each call
  site, writing `((stk+size)-8) & -16` rounds back down and leaves parity at 0
  (it silently did nothing, and removing the thunk alignment then faulted every
  AOT call).  The caller's rsp is restored exactly on return.
- The return address is *never* held in a register across the call: r11 is
  caller-saved and C callees clobber it (this produced the "return into
  0x246/0x7" crashes).
- Thunks only support ≤6 register arguments (all `STK_*` imports qualify).
- `FFI_CALL_TOS_0` is a plain tail-jmp now (`xor edi,edi; jmp r11`); the old
  alignment dance corrupted the caller's stack.
- On Win64 the thunk is a separate hand-assembled branch: it marshals
  RCX/RDX/R8/R9 (and stack args 5/6) into the `int64_t[]`, calls the mingw-
  compiled `CL_FFI_Dispatch` with 32 bytes of home space, and starts with
  `push rbp; mov rbp,rsp; sub rsp,32` (no `and rsp,-16`).  Correct entry parity
  is now a caller invariant rather than something the thunk repairs: an
  earlier version that removed the realignment *without* fixing the task-entry
  path produced an access violation deep inside `GetFileAttributesW` during
  `LoadPass2`'s `IET_MAIN` call (Win32 APIs use aligned SSE stores like
  `movaps`).  The Win64 `FFI_CALL_TOS_*` shims in `asm/ffi_call_tos_WIN.s` and
  the context switch in `asm/swapctxWIN.s` take their pointer argument from RCX
  (not the stack) and reserve shadow space.  The two `push rbp` frames in the
  thunk remain load-bearing for `Caller()` — only the alignment bytes were
  removed.

## Windows / mingw-w64 cross build

The whole stack — C frontend, Rust staticlib, Win64 assembly — cross-builds
from Linux into a PE32+ `aiwnios.exe`.  See `README.MD` for the toolchain setup
and `cmake/toolchains/mingw-w64-x86_64.cmake` for the flags.  The key points:

- Cargo must be given `--target x86_64-pc-windows-gnu`; CMake derives both the
  artifact path (`target/<triple>/release/`) and the target linker/CC env vars
  from `AIWN_RUST_TARGET` set by the toolchain file.  Without it mingw is
  handed an ELF archive.
- Link libraries extra to the C side's needs: Rust's windows-gnu std pulls in
  `advapi32`, `userenv` and `synchronization` (`WaitOnAddress` /
  `WakeByAddress*`).  `numa`, `dl` and `pthread` are Linux-only here.
- The ELF-specific compile flags (`-fno-plt`, `-mno-shstk`,
  `-fcf-protection=none`) are skipped on Windows, and the
  `_IMMINTRIN_H_INCLUDED` hack that suppresses AVX types on Linux must not be
  defined for mingw SDL headers.
- The bootstrap runs the freshly built `.exe` through Wine when
  cross-compiling (both HCRT2.BIN and Registry.HC.Z); use
  `-DAIWN_SKIP_BOOTSTRAP=ON` to build just the binary.
- `tests/check_windows.sh` is the end-to-end gate: cross build, Wine bootstrap
  (`Errs:0`), and the behaviour suite vs stock (31/31, with the known t02
  `Caller()` backchain difference accepted).  It normalizes Wine's CRLF
  output before diffing.

## AIWN inlining (Cranelift inline library)

`cranelift_backend/src/inline.rs` implements Cranelift's `Inline` trait and is
invoked through `Context::inline()` after `FunctionBuilder::finalize()` and
before `ctx.compile()`.  Cranelift supplies only the mechanics, so the policy
is the AIWN port of the MIR heuristic (`vendor/mir/mir.c:
aiwn_inline_func_eligible` / `aiwn_mark_inline_calls`):

- Callee identity is the hex-encoded raw CP437 HolyC symbol, carried in the
  per-site CLIF name (`__icall_<seq>_<hex>` / `__ishort_<seq>_<hex>`).  The
  serial and the code address are relocation keys only — never an identity.
  JIT and AOT bodies are separate namespaces; duplicate/incompatible names
  become an inlining tombstone.
- A candidate is <= 50 instructions (CLIF after its own inlining pass),
  non-vararg, single i64 result, one frame slot, and has no raw asm, blob
  symbol, pinned GPR, indirect/tail call or call instruction.  Callers are
  capped at 200 instructions with MIR's 50%-growth bound; direct/self
  recursion is rejected.
- Non-leaf candidates are now allowed.  Cranelift copies a callee's
  `ExternalName::TestCase` verbatim, and AIWN's per-site name embeds the
  stable HolyC symbol (hex CP437 key).  A call copied out of an inlined body
  is therefore re-resolved in the *caller's* `finalize_relocs`: JIT names go
  through `CL_SymValByName` (so a recycled code address is never reused);
  AOT `__ishort_` names are delegated and get a fresh `CCodeMisc` from the
  caller's `CCmpCtrl` via `CL_RelocMiscForName` before `CL_AddShortRef`.
  Indirect/tail/try calls and anonymous address-keyed calls are still
  rejected.  A bootstrap with `AIWN_INLINE_DBG=1` reports ~34 non-leaf
  inlines (`nonleaf_registered=50 nonleaf_inlined=34`); nested calls are
  left as calls (`visit_callee=false`), since the candidate already went
  through its own inlining pass before registration.

A bootstrap with `AIWN_INLINE_DBG=1` reports ~87 JIT + 69 AOT inlines and
`rejected`/`indirect` counters for calls that stay calls.  The C bridge now
also binds `CL_AotSetFunName` so AOT statement compiles publish their stable
name; `CL_InlineStats(i64 *out)` exposes the counters.

## Debug knobs

- `AIWN_INLINE_DBG=1` — log candidate registration, each inlined call and a
  cumulative counter line (JIT and AOT inlines are marked `[aot]`).
- `AIWN_DUMP_IR=1` — dump IR trees + physical node sequence for each compile
  (very noisy — filter on `SEQ:` / `__HC_Compile`).  `AIWN_DUMP_IR_FN=<fn|*>`
  filters by function name.
- `AIWN_BOOT_OVERRIDE='<HolyC source>'` — replace the bootstrap source.  The
  first statement is compiled before the `PrsAddSymbol` import batch runs, so
  start with a dummy statement (e.g. `extern U0 ExitAiwnios(I64i i);`).
- `AIWN_CL_DUMP=1` — print Cranelift CLIF before compiling each function.
- `AIWN_CL_DEBUG=1` — reloc-slot details, per-compile traces.
- Bisect/development instrumentation still in the tree (all env-gated, all
  cheap): `AIWN_CL_DEBUG=1` logs `FUNC 'name' at 0xADDR size N aot=0 nodes=N
  lines=A..B` per compile — the `lines=` span plus `WhichFun()` in gdb is how
  the looping JIT function gets identified (runtime JIT compiles have an empty
  `cur_fun`).  `AIWN_CL_DUMP_FAIL=1` prints the CLIF of a failing compile.
  `AIWN_LBLDBG`/`AIWN_LBLCTX` were removed with the gates they served.
- **gdb against a live GUI run**: yama blocks `gdb -p`, so start it as
  `gdb -batch -nx -ex 'set debuginfod enabled off' -ex run … --args ./aiwnios -d`
  (`-d` = let gdb own the faults) and `kill -INT` the gdb pid to interrupt.
  `WhichFun($pc)` (`c/misc.c`) maps a JIT address to the nearest preceding
  `fun_ptr` in the hash table — useful, but it mis-attributes when many
  functions share a page, so treat the name as a hint.

## Build

`c/CMakeLists.txt` runs `cargo build --release --offline` in
`cranelift_backend/` and links `libcranelift_backend.a` into `aiwnios`.
Requires a Cargo registry cache containing Cranelift 0.137.3 (**[STALE]**
older notes say 0.136.x) and the vendored fork (remove `--offline` if network
access is available).

- A full default build also bootstraps (`aiwnios -b` then
  `aiwnios -c FreshOnce.HC`), rewriting `HCRT2.BIN`, `HCRT2.DBG.Z`,
  `Registry.HC.Z` and `Src/STAGE1.HC`.  Use `--target aiwnios` for binary-only.
- Cranelift settings that matter and their exact 0.137.3 names (**[STALE]**
  older notes say 0.136.5):
  `is_pic=false`, `opt_level=speed`, `preserve_frame_pointers=true`.
  A misspelled setting name is a **hard error** at compile time
  ("No existing setting named …"), not a warning.
- `/tmp` (including `/tmp/opencode`) is tmpfs with a small quota; big
  `AIWN_CL_DUMP` logs (multi-GB) fill it and silently truncate later writes.
  Put large logs under `/home/user/aiwn-work/` instead. The test suite lives
  in the repo at `tests/` (see `tests/README.md`) so it is not lost when tmpfs
  is cleared.

## Backend improvements (2026-11-20)

- **Direct calls**: AOT calls to known functions emit real `E8 rel32` via a
  C-side short reloc (the same `IET_REL_I32` + `FillInShortCalls` path the old
  backend used), so `Uf()` now shows `CALL I32 &HashFind+0x0000` instead of an
  anonymous register-indirect call.  11,822 short-call relocs and 4,580
  direct E8 calls are emitted per bootstrap; see `tests/check_rel32.sh`.
- **Fs/Gs loads** are now a first-class fork instruction (`asm_bytes` +
  `get_pinned_reg`); the old movabs placeholder / `sequence_point()` /
  `atomic_rmw` machinery was removed entirely (see TLS section).
- **IREG/FREG** ids are abstract names from the frontend; the backend declares
  them as Cranelift SSA Variables so Cranelift's regalloc owns register and
  spill decisions.  The C frontend no longer assigns hardware registers that
  it then discards.  Address-taken locals stay on the frame.
- **HolyC IR** nodes come from a per-compile chunk arena (`CIRChunk`, 64
  nodes/chunk) instead of a CAlloc/Free per node.  The `node[]` index directory
  and the application ABI are unchanged; chunks never move, so node pointers
  stay valid.
- **C bindings**: `c/cl_bridge_generated.h` is generated by cbindgen from the
  Rust FFI surface and committed; `c/cl_bridge.h` is a thin C-only wrapper.
  `build.rs` regenerates it; cbindgen is pinned to 0.29.4 as a build-dep.
- **Assembler/disassembler**: `AsmBuf(text, &len)` and `DisasmBuf(doc, bytes,
  len)` expose the existing table-driven x86-64 assembler/disassembler to
  HolyC (declared in `KernelA.HH`; `tests/check_asm.sh`).
- **Debug info**: one bounds-checked DBG.Z fill loop (bounded by
  `CL_DbgInfoSlots`); empty cache names fall back to hex addresses instead of
  printing a bare `&`.
- **Vendored fork** (2026-11-22): proper `asm_bytes` inline assembly, indexed
  pinned GPRs for true `reg Rn` variables, Cranelift-owned relocation
  finalization, and pooled `MachBufferInner` boxes.  See "The vendored
  Cranelift fork" above.  `x86_bytes.rs` was deleted — no byte-patching module
  remains.

## Known limitations / next steps

1. `IC_RAW_BYTES` patch-free blobs now use the fork's `asm_bytes` instruction,
   so there is no 10-byte cap and no post-link patch.  Blobs that need
   relocations (symbol imports, frame locals, labels) still go through the
   separate code-heap blob + relocation path (`tests/check_asm_reloc.sh`).
2. Float helpers `CL_Sin/Cos/Tan/Atan/Pow` still go through the C-side
   `AddRelocMisc` path for AOT (invisible to the Src import writer — see TLS
   section).  Currently unreachable from Src-compiled code (`IC_POWER`
   throws in the Src translation; Sin/Cos/etc. are plain imports), but this
   needs the same `CMT_HASH_ENTRY` treatment if that ever changes.
3. `Caller()` backchain depth differs from stock by one frame (intentional;
   see "ABI differences vs stock").
4. `IC_LOCK` is still a no-op on non-SMP paths.
5. Unify the two frontends (`c/` bootstrap and `Src/`) as a separate project.
6. `DbgInfoRead` now runs in `-c` sessions too (no longer gated on `STAGE1`),
   so `%P` backtraces, `Uf()` and `SrcLineNum()` resolve HCRT2 symbols; see
   `tests/check_debug_info.sh`.
7. ~~Generated frames are 8 mod 16 …~~ **Resolved (2026-11-23):** generated
   frames are already 0 mod 16 at call sites — every one of the 23,150
   `sub rsp,N` prologues in `HCRT2.BIN` has `N % 16 == 0`, and `push rbp`
   accounts for the other 8 bytes.  The only misaligned path was fresh-task
   entry (`Src/KTask.HC` + `AIWNIOS_setcontext`'s `jmp`), fixed by seeding
   `rsp % 16 == 8` there.  `CL_MakeFFIThunk` no longer emits `and rsp,-16`.

## Assignments to non-lvalues (TempleCraft, fixed 2026-11-09)

The `IC_EQ … IC_MOD_EQ` arm used to hard-error with `assignment to non-lvalue`
whenever the target had no address, which killed the compile of any program
containing the pattern.  It is *not* an exotic construct:

```HolyC
if (j==hy-1 && i =hx && human.pos.x % 1 < 0.5)   // TempleCraft.HC:1201
```

`=` is right-associative and `&&` binds tighter than `=`, so this parses as
`(j==hy-1 && i) = hx` — the target of the `=` is an `IC_AND_AND` rvalue.
`AIWN_DUMP_IR=1` on a 12-line repro shows exactly that tree:
`= (outer) { = (inner) { && , DEREF } , DEREF FRAME(-16) }`.

**Stock does not reject this.**  `ic_eq` (`x86_64_backend.c:4740`) falls
through to `__OptPassFinal(next)` + `ICMov(&next->res, &next2->res)`, i.e. the
"store" is a register-to-register move that no one reads, and
`__SexyAssignOp`'s `default:` (`:2632`) does the same after computing
`lhs op rhs`.  So the store is **discarded** and the expression's value is the
computed result.

`binop`'s assignment arm now mirrors that: if `lhs.addr.is_none()` but the
value exists, skip the store and push the computed result (RHS for `IC_EQ`,
`lhs op rhs` for the compound ops).  The error is kept for the case where
neither an address nor a value exists — that really is a broken IR.
Verified: the 12-line repro prints `j=1 r=3` (`j` untouched, `r` = RHS),
`Community/TempleCraft/TempleCraft.HC` compiles, and the bootstrap is
`Errs:0 Warns:1711 Code:2BB5F8` — the same `Code:` size as before, because no
HCRT2 source uses the construct.  **[STALE]** current baseline is
`Errs:0 Warns:1714 Code:3BBC28`.

**How to find this class of bug yourself:** `AIWN_DUMP_IR=1
AIWN_DUMP_IR_FN='*'` prints `FN[]:SEQ: <opcode numbers in reverse execution
order>` plus a `ParserDumpIR` tree (`=`, `&&`, `DEREF …`) for every function
compiled.  Grep the log backwards from the `cranelift backend:` error for the
nearest `FN[]:SEQ:` — that is the failing statement's IR.  The opcode numbers
are the `IC_*` constants in `cranelift_backend/src/lib.rs`, not the names
inside `Src/*.HC`.

## GUI status (2026-11-08, after the two fixes below)

- **BlazeItFgt** (`Community/blazeitfgt/zRun.HC`): title screen at t=5 s in the
  headless Xvfb drive (stock: t=6 s, 14713-byte screenshot vs our 14774); SPACE
  starts, WASD move, 1/2 switch weapons, firing animates.  The residual
  9446-pixel (0.74 %) difference against stock is confined to the twinkling
  wireframe logo lines, which move with `title_t` — i.e. animation phase.
- **Demo/Games**: all 31 files run in both builds with 0 compile errors; total
  pixel difference 220 736 / 38 727 680 (0.57 %), and every game with a large
  difference is one whose content is `Rand`/`RandU16` generated (CharDemo,
  Talons, BomberGolf, BlackDiamond, BattleLines, …) — a diff map shows the
  differing pixels confined to the generated terrain, with the window chrome
  and text identical.  Deterministic demos (Rocket, Maze, Digits, TicTacToe,
  CircleTrace, …) match stock apart from the header clock.
- TOOM (`Community/TOOM/MainDrawer.HC`) was root-caused to the same F64
  matrix-corruption class and is covered by the `box_float` fix.
- **TempleCraft** (`Community/TempleCraft/TempleCraft.HC`) used to abort its
  compile with `cranelift backend: assignment to non-lvalue … (node type 36 …)`
  at `TempleCraft.HC:1201`; it now compiles and runs (see "Assignments to
  non-lvalues").  Its 199 KB of trailing raw binary after `Main;` parses
  fine — the frontend stops at the end of the top-level statement.

## ABI differences vs stock

- **Every frame must carry rbp.** `Caller()`/`__CallerBP()` in `Src/KDbg.HC`
  walk the stack through the rbp chain (`rbp = *rbp; return rbp[1]`), and the
  `STK_*` wrappers in `c/main.c` are *tail calls* (`jmp <helper>` after
  loading the argument off the FFI stack) that never touch rbp.  So the FFI
  **[STALE]** thunk generated by `make_ffi_thunk_impl` is the only frame that
  can carry the chain across the C/HolyC boundary — the thunk is now hand-emitted
  in `c/cl_bridge.c` (the two rbp frames remain).  It sets
  `preserve_frame_pointers`, matching `compile_impl`.  The Rust crate itself
  is built with `-C force-frame-pointers=yes`
  (`cranelift_backend/.cargo/config.toml`) to match `-fno-omit-frame-pointer`
  on the C side; without it any Rust frame in the chain (e.g. the new
  `HashTableForEach`) segfaults `Caller(n)`.  A `Caller()` report can
  therefore be off by one depth relative to stock, since the thunk and the
  `STK_*` frame collapse into one — that is the one remaining suite failure
  (`t02_f64.HC`).

## Frontend-performance objective (scratchpad, 2026-11-19)

The next work item is frontend speed, not backend speed.  Notes to verify
before touching code:

- CRPN is an Aiwnios invention; stock TempleOS has no such construct.  It is
  therefore *not* part of the application ABI and can be replaced wholesale.
- The two compilers are: the C bootstrap frontend (`c/lex.c`, `c/parser.c`,
  `c/optpass.c`) and the self-hosted HolyC compiler (`Src/AIWNIOS_PrsExp.HC`,
  `Src/AIWNIOS_CodeGen.HC`).  Both emit the same CRPN IR and go through
  `Compile()` -> `OptPassFinal()` -> `CL_Compile()`.
- `call_indirect` is currently used where a rel32 direct call would work:
  the code heap is mapped in [0,2GiB), so every code address fits in a signed
  32-bit displacement from any other code address.  Cranelift's machine sink
  may allow emitting the raw call; otherwise a fixed-size NOP hole can be
  patched at link time.
- Fs/Gs in HolyC is *not* `c/`'s `Fs`/`Gs`.  HolyC's is `gs:0x80`; making it a
  direct segment-relative access should remove the `CL_FsLoad`/`CL_GsLoad`
  helper calls on the hot path.
- `ireg_addr`/`freg_addr` are ignored because Cranelift does SSA regalloc.
  Any rewrite should preserve that property rather than reintroduce the
  deleted HolyC graph-coloring pass.

## Call/TLS facts to preserve for the frontend rewrite

- Every call currently funnels through `call_addr()` (`lib.rs:686-690`) ->
  `call_indirect`.  The only real `E8 rel32` is the FFI thunk trampoline at
  `:2614-2627`.  C callees/helpers (`0x55...`) are **not** reachable with rel32
  from the low-2GiB code heap; only code-heap targets are.
- A direct call is available via `b.import_function(ExtFuncData {
  colocated: true, .. })` + `b.ins().call(fref, args)`; its relocation is
  `Reloc::X86CallPCRel4`.  The fork's `Context::finalize_relocs()` now applies
  it inside Cranelift (`MachBufferFinalized::data_mut()`), so the backend
  performs no code byte writes.
- HolyC TLS offsets are `FS_OFF=0xF0`, `GS_OFF=0xF8` (`c/multic.c:131-134`);
  the earlier "gs:0x80" claim in this document was wrong (0x80 is a Windows
  TIB field).  `CL_FsLoad`/`CL_GsLoad` are naked asm helpers in
  `c/cl_bridge.c`; segment-relative loads are now emitted directly by the
  fork (`asm_bytes` + `get_pinned_reg`) — no raw-byte patching.
- `ireg_addr`/`freg_addr` map virtual registers to stack slots; making them
  SSA variables requires changing the `Val` lvalue protocol (address-taking,
  `IC_STORE`, `IC_LOAD`).  Prefer leaving allocation to Cranelift.

### Direct calls implemented (JIT, code-heap targets)

JIT HolyC calls whose callee is a compile-time-known address below 2 GiB now
emit a real `E8 rel32` via `b.import_function(ExtFuncData { colocated: true })`
and `b.ins().call(fref, ...)`; `Backend::call_targets` maps the symbolic name to
the absolute address and the fork's `Context::finalize_relocs()` applies
`Reloc::X86CallPCRel4` with `S + A - P` (`A = -4`).  `AIWN_CL_DEBUG=1` logs each
site as `direct call off=… disp=… target=…`.  Host C callees (naked imports,
helpers, FFI dispatch) stay `call_indirect` — they are outside the range of
the low-2GiB code heap.  AOT code still uses reloc slots and the module loader.
