# AArch64 MStrPrint/NULL root cause and fixes

## User hypothesis: x28 clobber by glibc strlen — DISPROVEN

Evidence (all from this worktree, clean binary):

* `/usr/aarch64-linux-gnu/lib/libc.so.6` `__strlen_asimd` (objdump) uses only
  x0-x8 and v0-v2; no x19-x28 writes.
* gdb on the faulting `__strlen_generic` (`/tmp/a64x28d.log`): the function is
  44 instructions using only x0-x4, v0-v2 (`bti c; and x1,x0,#...; ld1 ...`).
* `x28` is bit-identical at the first `Compile()` call and at the crash:
  `EARLY x28=0x7819d1abc770`, `CRASH x28=0x7819d1abc770`.
* The FFI thunk (`c/cl_bridge.c:CL_MakeFFIThunk`) saves only x29/x30 (correct)
  and the AArch64 signal handler (`c/dbg.c`) saves x18-x30 including x28.

## User hypothesis: egraph mid-end collision — DISPROVEN

`timeout 240 env AIWN_EG_DISABLE=1 qemu-aarch64 -L /usr/aarch64-linux-gnu
./aiwnios -db` (`/tmp/a64egoff-boot.log`, `/tmp/a64egoff-gdb.log`) produces the
same abort at `strncmp()` with a truncated pointer (`x0=0x77a900000000`).

## Root cause #1: LTO link flags dropped -ffixed-x28

`add_compile_options(-ffixed-x28)` is not inherited by the LTO link step.
`main()`'s inlined `arg_parse()` contained `ubfiz x2,x28,#3,#32`, so the
TLS base installed by `__bootstrap_tls()` was overwritten by the argc value.
This caused nondeterministic `malloc` failures ("Out of memory!") and SIGSEGV
even in `--help` (5/5 runs before the fix, 0/10 after:
`/tmp/a64strboot3.log`, `/tmp/a64help*.log`).

Fix: `add_link_options(-ffixed-x28)` for arm64 in CMakeLists.txt.

## Root cause #2: x86 <2GiB call-target heuristic (the MStrPrint/NULL chain)

`c/backend.c` treated an `IC_GLOBAL` function pointer as a direct call target
only when `< 0x80000000`. AArch64 JIT code-heap addresses are high, so calls
to already-defined HolyC functions (including `MStrPrint` in the `body=`
statement of FULL_PACKAGE.HC) fell back to a DK_RELOC slot that is
initialised to `DoNothing` and never resolved (only one
`SysSymImportsResolve("MStrPrint")` call exists, at first definition).

Concrete evidence:

* gdb: `MStrUtil` slot held `DoNothing: mov x0,#0; ret`.
* C-side instrumentation: `__StrNew(body,NULL)` printed `str=(nil)` right after
  `body=MStrPrint(...)`, while no MAlloc failure was logged.
* `MStrPrint` itself was never entered (MSP_ENTRY marker count 0).

Fix: architecture-agnostic `aiwn_valid_call_target()` (reject NULL,
INVALID_PTR, DoNothing only) plus `int64_t known_addr`, applied to all three
`<0x80000000` sites in `c/backend.c`. After the fix, MStrPrint/NULL is gone:
the bootstrap reaches KMain and the self-hosted compiler phase.

## Root cause #3: frame-offset shift guarded to x86/RISC-V

`OptPassRegAlloc` shifted each local's frame offset by its slot size only on
x86_64/RISC-V, but MIR's frame model (`frame_base = frame_alloc + frame_size`,
`FRAME(off) = frame_base - off`) is the same on AArch64. Unshifted offsets
0/8/16 put `res` one past the frame and let a 12-byte inlined MemSet at
FRAME(16) overwrite the pointer at FRAME(8).

Evidence: gdb trace of Str2Date showed `str x21,[x19-8]` (ptr) followed by
`str w9,[x19-8]` (MemSet tail), then `strncmp` with `x0=0x...00000000`.
IR dump before: `FRAME(0)/FRAME(8)/FRAME(16)`; after:
`FRAME(8)/FRAME(16)/FRAME(28)`, matching native x86.

Fix: include `__aarch64__` in the offset-shift guard in `c/optpass.c`.

## Verification

* Native x86 MIR (same commits), `/tmp/natverify-*.log`:
  two bootstraps `Errs:0 Warns:1713`, `tests/run.sh` `pass=30 fail=1`,
  `AIWN_VERIFY_CODE=1` bootstrap clean.
* AArch64: `--help` 10/10 clean; bootstrap now reaches KMain/LoadOpcodes
  (`/tmp/a64boot4.log`, `/tmp/a64optpass-boot1.log`).

## Remaining blocker (under investigation)

After the three fixes the aarch64 bootstrap aborts in `KMain`/`LoadOpcodes`:
`Cd("T/Src")` is passed to `VirtCd` as component `"T"`, `FileRead` of
`/Src/AArch64_ops.csv` returns NULL, then `StrUtil(NULL,1)` dereferences NULL
at `0x...a12c` (`/tmp/a64lc3.log`, `/tmp/a64cd.log`). Four `File not found:
"T'"`/`"Tw"` messages precede it (native prints only the expected
`T:/Headers.HH`). This is a separate path-string corruption issue, not the
MStrPrint NULL chain.
