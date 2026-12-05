# AGENTS.md

Working notes for AI agents in this repo (Aiwnios: HolyC compiler/runtime + JIT).

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j$(nproc)
```

- The build dir **may not be the repo root** — CMake hard-errors with "MAY NOT
  BUILD FROM ROOT". Use `build/` (gitignored).
- The `aiwnios` binary is written to the **repo root** (`./aiwnios`), not into
  `build/` (root-level `RUNTIME_OUTPUT_DIRECTORY`).
- The default target also **bootstraps**: it runs `aiwnios -b` and then
  `aiwnios -c FreshOnce.HC`, which rewrite the in-tree `HCRT2.BIN`,
  `HCRT2.DBG.Z`, `Registry.HC.Z`, and generate `Src/STAGE1.HC` and the `T:/`
  drive contents. To build only the binary use
  `cmake --build build --target aiwnios`. A full build takes minutes on 2 cores.
- `cranelift_backend/` (Rust `staticlib`) is built by a CMake custom command
  that runs `cargo build --release` there and links
  `target/release/libcranelift_backend.a`. It needs a Cargo registry cache for
  the other cranelift 0.137.3 crates (drop `--offline` if you have network).
- `vendor/` (argtable3, isocline) is vendored — don't edit.
- **Cranelift is vendored as a fork** in
  `cranelift_backend/vendor/cranelift-codegen` and `cranelift-codegen-meta`.
  The `[patch.crates-io]` lives in `cranelift_backend/Cargo.toml`, **not**
  `.cargo/config.toml` — the latter is not reliably picked up when cargo is
  invoked via `--manifest-path`. Never bump the package versions (0.137.3);
  only the local paths are new. See CRANELIFT.md "The vendored Cranelift fork".
- Bootstrap output is noisy; the healthy baseline is `Errs:0 Warns:1714`
  (~1.86 s median; **[STALE]** older docs quote ~3 s — that was before the
  allocator/Cranelift-reuse/constant-folding work). `ERROR: File not found:
  "T:/Headers.HH"` is expected (stock prints it too).
- To diff against upstream: `git clone https://github.com/aiwnios/aiwnios`,
  build it in its own build dir, then compare the `./aiwnios -b` logs.

## Running

- `./aiwnios -b` — rebuild `HCRT2.BIN` (bootstraps `Src/FULL_PACKAGE.HC`).
- `./aiwnios -c FILE.HC` — command-line mode. `FILE` is resolved on the `T:`
  drive, i.e. **relative to the process's cwd**; absolute host paths fail with
  `File not found: "T:/..."`. Put scratch `.HC` files in the repo root (or use
  a relative path) when testing.
- `./aiwnios` GUI; `--tui` text mode; `-d` lets an external debugger handle
  faults; `-a` turns on bounds checking.
- Env knobs (see also `CRANELIFT.md`): `AIWN_DUMP_IR=1`
  (`AIWN_DUMP_IR_FN=<fn|*>` to filter, very noisy), `AIWN_CL_DUMP=1` (dumps
  the full CLIF of each function — use this to inspect reg-var code shape),
  `AIWN_CL_DEBUG=1` (per-function `FUNC` lines, relocation details),
  `AIWN_VERIFY_CODE=1` (forces Cranelift's verifier on),
  `AIWN_BOOT_OVERRIDE='<HolyC source>'` (replaces the bootstrap text).

## Architecture

- Two frontends feed one IR:
  - C frontend: `c/lex.c`, `c/parser.c` (postfix RPN), `c/optpass.c` (opt passes).
  - Self-hosted HolyC compiler: `Src/AIWNIOS_PrsExp.HC` (parser) +
    `Src/AIWNIOS_CodeGen.HC` (`AiwniosCompile`) — emits C-side IR and builds
    `HCRT2.BIN` from `Src/FULL_PACKAGE.HC`.
- **Cranelift is the only code generator.** `Compile()` in `c/optpass.c` ends in
  `OptPassFinal()` → `CL_Compile()` (Rust, `cranelift_backend/src/lib.rs`).
  There is no x86 fallback; the old emitter (`c/x86_64_backend.c`) and its
  assembler (`c/x86_64_asm.c`) were deleted in commit `a7e4df4`.
  The code generator is a **vendored fork**: inline asm, multiple pinned GPRs,
  and relocation finalization live in the fork, not in `lib.rs`.  There is
  **no byte-patching module** (`x86_bytes.rs` was deleted).
- `c/cl_bridge.{c,h}` is a layout-hiding C API over `CRPN`, `CCodeMisc`,
  `CHashFun`, `CHashGlblVar`, plus code-heap allocation and reloc
  finalization. The Rust code must **never read a C struct directly** — only
  through that API. Preserve this boundary.
- Read `CRANELIFT.md`, `DEVLOG.md` and `DEVMAN.MD` first — they track live
  findings (TLS model, FFI thunk, frame model, mixed I64/F64 arithmetic,
  known bugs) that aren't obvious from the code.

## Behaviour comparison

`tests/run.sh` runs each `tests/t/*.HC` boot file against stock
aiwnios (`/home/user/devel/stock-aiwnios`) and diffs the output. Stock's
`HCRT2.BIN`/`HCRT2.DBG.Z` live in `tests/stk/`, ours in `tests/new/`, test sources
in `tests/t/` (symlinked into both). Baseline after the Cranelift fork work: **pass=30 fail=1** —
the single failure is a `Caller()` backchain depth difference caused by the
new slim FFI shim (see CRANELIFT.md "ABI differences vs stock"). `tests/new/`
must be refreshed after each re-bootstrap (`cp HCRT2.BIN HCRT2.DBG.Z tests/new/`);
`tests/run.sh` also refreshes the symlinks and binaries itself.

There are also 15 `tests/check_*.sh` scripts (single-feature regressions:
inline asm, relocations, imports, AOT, mode flags, debug info, register
variables, etc.).  All must pass after a backend or fork change.  The newest,
`check_regvar_physical.sh`, checks that `reg Rn` locals/parameters live in the
physical GPR and that inline-asm writes are visible through them.

To bisect a JIT/AOT miscompile, dump a function's IR before it reaches
Cranelift: `AIWN_DUMP_IR=1 AIWN_DUMP_IR_FN='<fn|*>' ./aiwnios -c x.HC` prints
`FN[]:SEQ: <opcodes>` plus a `ParserDumpIR` tree per compiled function. The
`SEQ` opcode list is in **reverse** execution order, and the numbers are the
`IC_*` constants in `cranelift_backend/src/lib.rs` (not the HolyC names in
`Src/KernelA.HH` — see the HolyC-vs-C trap below).

## GUI comparison (headless)

No display is available, so drive the SDL GUI under Xvfb:

- `Xvfb :99 -screen 0 1280x1024x24`; run with
  `DISPLAY=:99 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy`.
- Type into the GUI command line with
  `xdotool type --window $W '#include "Community/blazeitfgt/zRun.HC";'` +
  `xdotool key --window $W Return`; find `$W` with
  `xdotool search --name AIWNIOS`.
- Screenshot with `DISPLAY=:99 import -window root out.png` and read the PNG
  back. A blank screen is ~295 bytes, rendered ones 3.9 KB+, so file size is a
  quick "did it draw" signal.
- Stock A/B: `/home/user/devel/stock-aiwnios` has a `Community` symlink into
  this repo and a copy of our `Registry.HC.Z` (otherwise stock shows the
  first-boot tutorial doc).
- `-d` lets gdb own faults; yama blocks `gdb -p`, so launch gdb with `--args
  ./aiwnios -d` and `kill -INT` the gdb pid to interrupt.
- Harness scripts live in `tests/gui/` (`gui_harness.sh`, `talons_freeze.sh`,
  `talons_keys.sh`; see `tests/README.md`). `talons_keys.sh` takes a key
  interval in ms (use 50-100 for humanlike input) and reports a two-frame
  freeze check plus a Ctrl+Alt+X responsiveness probe. `aiwnios` forks a
  worker — measure the process tree's CPU, not one pid.

## HolyC vs C identifier trap

- The IR opcode numbers differ per world: `c/aiwn_lexparser.h` (C side) vs
  `Src/KernelA.HH` (HolyC side, e.g. `#define IC_DEREF 0x24`). Only the
  `KernelA.HH` names exist inside `Src/*.HC`; using a C-only enum name from
  HolyC source (e.g. `IC_ARRAY_ACC`) is a hard `Unknown symbol '…'` error that
  aborts the whole bootstrap (and looks like the build "dying early").

## Conventions

- C style: 2-space indent, `.clang-format` at the root. HolyC files keep their
  own tab style — don't reformat them wholesale.
- Formerly-required workarounds that are now **gone** (see `CRANELIFT.md` for
  the reasoning — don't reintroduce them):
  - `OPTf_NO_REG_VAR` for AOT in `AiwniosCompile`: the Src live-variable /
    graph-coloring pass it disabled is deleted outright, because Cranelift's
    SSA allocator does the real work.  The exception is an explicit `reg Rn`
    declaration, which is a real physical-register request encoded as
    `-2000-n` (R15 = `-1001`) and honoured by the fork's pinned-GPR ops.
  - `#define mp_cnt 1` under `STAGE1`: only `BOOTSTRAP` needs it (it has been
    there since the beginning and is required).
  - `x86_bytes.rs` / movabs-magic byte patching for Fs/Gs, raw bytes and direct
    calls: all deleted.  Inline asm is the fork's `asm_bytes` CLIF instruction;
    Fs/Gs is `asm_bytes` + `get_pinned_reg`; relocations are applied by
    `Context::finalize_relocs()` inside Cranelift.  Never reintroduce a
    post-link code-byte patch in the backend.
- `Src/STAGE1.HC` is generated by the bootstrap (gitignored); the
  `#ifdef STAGE1` block in `FULL_PACKAGE.HC` embeds `KernelA.HH` so stage1 and
  stock stay in sync.
- Git-ignored, regenerated by the build: `aiwnios`, `HCRT2.BIN`, `HCRT2.DBG.Z`,
  `Registry.HC.Z`, `cranelift_backend/target`, `Src/STAGE1.HC`.
- `reg R15` is **not** reserved by default: `enable_pinned_reg = (pin_mask
  != 0)`, and with no reg vars the fork puts R15 in the normal callee-saved
  (non-preferred) pool.  Only explicit `reg Rn` locals and Fs/Gs accesses set
  a pin bit.

- After changing `Src/*.HC`, the standard verification loop is
  `./aiwnios -b` twice (the first rebuild embeds the new compiler into
  `HCRT2.BIN`; check `Errs:0 Warns:1714` both times), refresh
  `tests/new/HCRT2.BIN`, then `./aiwnios -c <test.HC>` (test file in the repo
  root).  Also run `env AIWN_VERIFY_CODE=1 ./aiwnios -b` and check for zero
  verifier errors.

The Cranelift verifier is **off** by default. `--verify-code` / `-V` turns it
on per run, and `AIWN_VERIFY_CODE=1` forces it on from the environment (use
that in harnesses so a hand-typed command line is still verified).
`AIWN_CL_DEBUG=1` prints `verify=0|1` on each `FUNC` line.

The C symbol table (`c/aiwn_hash.h`'s `CHashTable`) is an opaque Rust handle
backed by `cranelift_backend/src/hash.rs`.  C's table is a completely separate
entity from HolyC's (`Src/KHashA.HC`); only the C side may be redesigned.
`CHash` has no `next` field — the old parser test `!bungis->base.next` became
the local `add` flag in `PrsClass`.  There is no `c/hash.c`; all operations
live in Rust: `HashAdd`, `HashFind`, `HashSingleTableFind`, `HashRemove`,
`HashTableForEach`, `HashTableChain`, `HashTableNew`.  When C resolves an
import it calls `HashRemove` instead of setting `type = HTT_INVALID`, because
the map caches each entry's HTT_ bits so a lookup never dereferences the
`CHash` (no pointer chasing).

Lookups outnumber inserts ~740:1 on a bootstrap (4.5M vs 6113), so the read
path is a single hashbrown (FxHash) probe into a 16-byte inline value holding
a `CHash*` plus its cached type; a heap `Vec` appears only when a name has
more than one entry.  Keys are owned `Box<[u8]>` looked up by borrowed
`&[u8]`: pointing at C's scattered `A_STRDUP` buffers instead measured slower.
`HashTableForEach` walks map buckets (per-name newest-first order is what
callers need, not global order).  `cargo test --release --lib -- --nocapture`
runs the in-crate lookup microbenchmark; keep the crate `staticlib`-only —
adding `rlib` changes which LTO artifact CMake links and slows the whole
binary by ~5%.

The Cranelift backend reuses its `Context`, `FunctionBuilderContext`,
`ControlPlane` and target ISA across compiles through the per-thread
`ReuseState` in `cranelift_backend/src/lib.rs`.  Do **not** reintroduce
`Context::new()` inside `compile_impl` — rebuilding those per function cost
10% of total build time.  `ctx.clear()` and `FunctionBuilder::finalize()`
reset state while preserving the scratch allocations.

The fork's scratch machinery: `cranelift-codegen`'s `Context` pools
`Box<MachBufferInner>` boxes per thread (`recycle_code_buffer()`), and the
backend reuses `Context`/`FunctionBuilderContext`/`ControlPlane`/ISAs via
`ReuseState`.  Do not reintroduce per-function allocation of these.

Reg-var pitfalls found the hard way (see CRANELIFT.md):

- `has_pinned` must detect Fs/Gs lowered as `CL_FsLoad`/`CL_GsLoad` `IC_RELOC`
  imports, otherwise `get_pinned_reg` appears in a function whose ISA lacks
  pinned registers (verifier error).  Guard the scan to `IC_RELOC` nodes:
  `CL_RelocName` on an arbitrary `misc` pointer crashes startup.
- `reg Rn` parameters are emitted by `Src/AIWNIOS_CodeGen.HC` with the raw
  physical register id; they must be re-encoded to `-2000-n` / `-1001` like
  locals, or they stay stack locals and the argument is never loaded into the
  physical register.  Raw positive ids in `IC_IREG` are direct hardware
  register references (RAX, …) — pinning them stalls the bootstrap with
  `incdec non-lvalue`.
- Patch-free inline-asm blobs must be emitted with `asm_bytes` even in functions
  with reg vars; routing them through the call-to-blob path faults.

Constant-folding pitfalls (see DEVLOG.md "X64Opcodes.HC parse bottleneck"):

- The CIR structural chain is **newest-first** via `->next`; execution order is
  `head->prev, r->prev` (`CirOrderRebuild()`).  `LexConstFold()` in
  `Src/AIWNIOS_PrsExp.HC` must walk `->prev` or it sees `IC_RET` first and
  never folds anything.
- `lex_fold_hit` is defined in `Src/CompilerB.HH` (early in the include chain),
  not in `AIWNIOS_PrsExp.HC`.  Referencing a global defined later from an
  earlier-compiled file silently corrupts the bootstrap.  Likewise, the C
  frontend rejects calls to functions not declared before their use — keep
  the forward declaration of `LexExpression2BinEx` there.
- `LexExpression2BinEx()` must leave `res=NULL` on the fold path: AOT callers
  `Free(machine_code)` unconditionally.
- `PrsVarInit()` folds constant array elements only when
  `!(old_flags&CCF_AOT_COMPILE)`; AOT needs the assignment-thunk path.
- HolyC casts are postfix (`ptr(I64)`), not C-style prefix (`(I64)ptr`).  The C
  frontend also cannot parse local declarations inside a `switch` case.

## MIR backend port (2026-11-26, in progress)

- The Rust/Cranelift backend is being replaced by `c/backend.c` (C) plus
  `c/hash.cc` (Abseil hash), both native in the aiwnios binary; see `MIR.md`
  and `MIR_BACKEND_STATUS.md`. The oracle is `~/devel/aiwn-cranelift`.
- All MIR changes are vendored under `vendor/mir/` with `AIWN:` comments. Do not
  work around a missing MIR feature in `c/backend.c`.
- Oracle facts that must not be "simplified": non-naked C imports are called
  through `CL_GlobalOrigPtr` with an `int64_t[]` argument array via an indirect
  register call; `GenFFIBinding` (the thunk) is the symbol address, not the
  direct-call target. Intra-HolyC calls are E8 rel32, patched by short refs.
- Bootstrap with MIR completes twice (`Errs:0 Warns:1714`); `tests/run.sh` is
  `pass=30 fail=1` (known `t02_f64` `Caller()` backchain), all 16
  `tests/check_*.sh` pass, and the headless GUI renders the correct
  BlazeItFgt logo with zero WM restarts (see `MIR_BACKEND_STATUS.md`).
- MIR treats `jmpi` as a block terminator: never append instructions after
  a `jmpi` in the same block (a no-default switch trap silently deleted the
  whole case chain and crashed the GUI). Put the trap out of line.
- For automated GUI runs use `Xvfb :99` only — `DISPLAY=:0` is WSLg and pops
  windows onto the user's real desktop. Screenshot with `import -window $W`.
- TempleOS `switch [x]` with no default is a computed jump through a table
  of case-label addresses (no bounds check, no trap); the oracle's trap is
  only a Cranelift-terminator workaround. Our table uses native `MIR_LADDR`
  into a stack slot plus `MIR_JMPI`.
- A call/intrinsic as the last statement of a function body leaves its value
  in RAX, even for `U0` — both frontends emit an implicit `IC_RET` for it.
- GPR<->XMM bitcasts use VEX VMOVQ on AVX hosts and SSE2 MOVQ otherwise;
  MIR has no ISA-detection API, so the backend calls CPUID directly and
  honors `AIWN_NO_AVX=1` for the conservative path. glibc's auxv-derived
  CPU model is not reliable under qemu-user.
- MIR optimization level is always 2 — Cranelift's `speed` and
  `speed_and_size` are the same setting. `AIWN_VERIFY_CODE=1` now passes
  (the optional verifier runs after `make_io_dup_op_insns`).
- `-DAIWN_BACKEND=CRANELIFT` selects the original Rust backend; MIR is the
  default. Both write `./aiwnios` (root-level output dir), so after switching
  build dirs you MUST `rm -f ./aiwnios` before rebuilding or CMake may leave
  the other backend's binary in place.
- Raw `setcc` byte destinations 4-7 require a REX prefix (else DH/BH, not
  SIL/DIL); MIR models raw-asm hard-register clobbers so level-2 RA keeps
  live values out of GPRs an inline-asm blob overwrites.
- Inlining is AIWN-specific (Cranelift has no heuristics). Callees are
  matched by stable symbol name via `emit_call`'s `aiwn_name`; raw addresses
  must NEVER be used as callee identity (recycled addresses corrupted the
  self-hosted compiler). `AIWN_INLINE_DBG=1` reports the inlines.
- Explicit `reg R10`/`reg R11` are physical GPRs. MIR picks unpinned scratch
  temps per function (`AIWN_TEMP_DBG=1`); do not hard-code R10/R11 as temps in
  emitters or RA. On Win64, slabs are eager on >=8 GiB total / >=4 GiB free
  hosts, otherwise the legacy allocator is used (lazy slabs were 4.9x slower).
- ABI: F64 args live in XMM only and callees read them there; results are in
  BOTH XMM0 and RAX. Variadic AL = vector-arg count, AH = HolyC argc (<=256).
  Win64 paths are compile-time `#ifdef`, not runtime branches. This is an
  intentional TempleOS break but SysV-compatible. `FFI_CALL_TOS_*` call sites
  are still present (to be migrated by a later agent). Never spill F64
  params/locals to frame slots unless inline asm/address-of requires it.
- Build uses global LTO (`AIWN_LTO`, default ON); half-LTO aborts under Clang.
  Abseil is trimmed to the flat_map/hash dependency closure (6 objects).
  `c/hash.cc` uses `absl::Hash<string_view>`. No `setjmp`/`longjmp` in the
  MIR backend; errors use an explicit flag/label and "MIR backend:" text.
- Small constant memcpy/memset/memcmp (<=128 bytes) use AIWN vector insns:
  YMM (never ZMM), SSE2 MOVDQU, then 8/4/2/1-byte GPR tails.
- AOT direct calls (`IC_SHORT_ADDR`, E8 rel32) also carry F64 args in XMM;
  only `IC_I64` raw-address calls may be GPR-bit-pattern FFI calls. A
  mismatch corrupts WinMgr timing math (fast flashing, bad CPU counters).
- `MIR_AIWN_SKIP` bisect knob was removed (STALE mention only); opt level 2 is
  mandatory — never disable optimization to make a test pass.
- All non-GUI aiwnios runs use `-d` and `timeout <= 10s` (`-db`, `-dc`); tests
  use `timeout 4`. The GUI is excluded from the short-timeout rule.
- MIR numbers XMM hard registers from `XMM0_HARD_REG` (16), so a custom
  emitter's REX.R/B bit must be `(reg - XMM0_HARD_REG) >= 8`; using
  `reg >= 8` encodes xmm0-7 as xmm8-15. Signature: `Sqrt(2)` printed `2`.
- `IC_SQRT` must be native `sqrtsd` (oracle's `b.ins().sqrt`), never a raw
  `movabs` of libc `sqrt` into AOT code. `MIR_AIWN_DNEG` uses a scalar const
  load + register xorpd because MIR's legacy `xorpd m128` needs an aligned
  const pool that an AOT blob cannot guarantee.

## WASM target (in progress)

- Emscripten still selects `AIWN_BACKEND=MIR`; `AIWN_WASM` is a target marker,
  never another backend enum. The WebAssembly emitter is vendored as
  `vendor/mir/mir-gen-wasm.c` and is dispatched by `mir-gen.cc` on wasm32.
- `-sMEMORY64=1` is mandatory for the 64-bit HolyC ABI. Generated modules use
  i64 linear-memory addresses. Full Emscripten modules also import table64,
  so table operations and `call_indirect` use i64 indices; standalone probes
  retain i32 tables. Do not re-add pointer truncation or a 4-GiB shortcut.
- Browser tests run under Xvfb `:99` only. `WASM_IMPLEMENTATION.md` records
  exact commands/evidence; `WASM_FEATURES.md` is the feature/support matrix.
  Debugger/`Yield()` support is required. W^X is not a WASM design goal.
- `MIR_AIWN_THROW(state,code)` uses `try_table`/`catch_ref` with an exnref and
  debugger snapshot payload. The three `MIR_AIWN_MEM*_SMALL` operations use
  v128 chunks and exact scalar tails; memcpy must retain overlap-safe order.
- `MIR_AIWN_YIELD(state)` saves/restores dispatch pc and all MIR locals through
  the memory[32] `WasmState` slot. Shared-memory emission is selected with
  `MIR_WASM_EMIT_SHARED_MEMORY`; the Worker/SAB two-task scheduler is proven.
- Emscripten Clang has no `-fpermissive`: wasm compiles the same MIR sources
  as C (`AIWN_MIR_C_ONLY`) with native HTABs and the full level-2 legacy
  mid-end; native C++ MIR/egraph is unchanged. Emission happens after that
  mid-end. `AIWN_CLEAR_CACHE` is a no-op only on wasm, not on native targets.
- `MIR_AIWN_SETJMP`/`LONGJMP` provide return-twice continuations; the 33-word
  C debugger snapshot is byte-compatible with `WasmState`, and CTask's saved
  context starts at byte 280. Full-runtime allocas import and restore
  Emscripten's `__stack_pointer`; never use low linear memory as a frame heap.
- Generated calls use a uniform `(i64 x16) -> i64` ABI; host C imports with
  immediate table indices use `Module.aiwnFfiCall`. The full runtime links and
  `-b` reaches `StrPrint.HC`/`Job.HC`, but currently traps in MIR level-2's
  `destroy_loop_tree`. Standalone SetJmp/LongJmp, memory64, EH, SIMD and Yield
  tests pass in both browsers. Statement debug polls, deep parent-frame
  unwinding and a real `CBpt` session remain open; no ABC or debugger stubs.
