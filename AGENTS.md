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
