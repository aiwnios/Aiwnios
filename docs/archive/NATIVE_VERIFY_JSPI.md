# Native verification of the WASM/JSPI worktree

Date: 2026-12-02
Verified tree: **copy** of `/tmp/opencode/wasm-impl` at commit `d77e9a9`
("wasm: drop the ScanMsg probes and the 100M per-call pass cap"),
working copy `/tmp/opencode/native-verify`. The source worktree was **not**
modified (only this report was added to it).

Tree state at verification time: one uncommitted change, `Src/LexLib.HC`, a
`MemberFind` debug `Print` probe guarded by `#ifdef TARGET_WASM`. It is inert
in a native build (see "Why the WASM diff cannot reach native" below).

## Exact commands used

```sh
rm -rf /tmp/opencode/native-verify
cp -a /tmp/opencode/wasm-impl /tmp/opencode/native-verify
cd /tmp/opencode/native-verify
rm -rf build-wasm-nomm

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release          # -> configure rc=0, "AIWN backend: MIR"
cmake --build build -j16                                 # -> build rc=0 (default target, bootstraps)

# prescribed second bootstrap pass (AGENTS.md verification loop)
./aiwnios -b                                             # -> rc=0, 3.55 s

cp HCRT2.BIN HCRT2.DBG.Z tests/new/ && tests/run.sh      # -> pass=30 fail=1

for f in tests/check_*.sh; do echo "== $f"; bash "$f"; echo "rc=$?"; done

env AIWN_VERIFY_CODE=1 ./aiwnios -b                      # -> rc=0
```

Logs kept in `/tmp/opencode/native-verify/`: `build-configure.log`,
`build-full.log`, `boot2.log`, `tests-run.log`, `checks-summary.log`,
`check_*.sh.log`, `verifier-boot.log`.

## Build result

- Configure: `rc=0`, backend selected: `-- AIWN backend: MIR`.
- Build: `rc=0`, `[100%] Built target aiwnios`, `[100%] Built target HCRT2.BIN`,
  `[100%] Built target Registry.HC.Z`, `BUILD SUCCESSFULLY COMPLETED!!!!!`.
- The default target performed both bootstrap steps: `./aiwnios -b` then
  `./aiwnios -c FreshOnce.HC`.

### Bootstrap warning counts

| Pass | Command | Result |
|---|---|---|
| 1 (build) | `./aiwnios -b` | `Errs:0 Warns:1713 Code:4D54B8 Size:592574` |
| 2 (build) | `./aiwnios -c FreshOnce.HC` | no `Errs:` line (command-line mode); only the expected `ERROR: File not found: "T:/Headers.HH".` |
| extra | `./aiwnios -b` (AGENTS two-pass loop) | `Errs:0 Warns:1713 Code:4D54B8 Size:592574`, rc=0, 3.55 s |

Expected `ERROR: File not found: "T:/Headers.HH".` present in both `-b` passes.

**On 1713 vs the 1714 in AGENTS.md:** 1713 is the documented baseline for this
worktree line, and is *not* caused by the WASM changes. Multiple in-tree docs
record 1713 for worktrees and 1714 for the main-tree binary, with the reason
stated explicitly:

- `AARCH64_PORT_STATUS.md:16-18`: "The plan's `1714` baseline was from the
  main-tree binary; this worktree's warning count is 1713."
- `WASM_IMPLEMENTATION.md:501` records `Errs:0 Warns:1713 Code:4D54C8 Size:592584`
  for the post-JSPI native gate.
- Also `DEVLOG.md:1485,1497,1537`, `ASM_AOT_PLAN.MD:447`, `BSD_PORT_STATUS.md:83`.

The only delta vs the doc snapshot is `Code:4D54B8 Size:592574` vs
`4D54C8 Size:592584` (16 bytes of code layout); the snapshot was taken at an
earlier commit in the WASM chain, and it does not change errs/warns/tests.
HCRT2.BIN is regenerated (size 5,842,292 = 0x592574) and `tests/new/` refreshed.

## Behavior suite: `tests/run.sh`

Summary line (exact): **`=== pass=30 fail=1`**

One failure, the documented known one (`tests/new` vs stock A/B):

```
FAIL t02_f64.HC
    7c7
    < &Caller &LexExcept &PrsStmt &LexStmt2Bin ERROR: Undefined identifier at ";" T:/t02_f64.HC,16 U0 Main2() { F64 b=f*2.; "t02: global_mul=%9.6f\n",b; }
    ---
    > &Caller &PrintErr &LexExcept &PrsStmt ERROR: Undefined identifier at " T:/t02_f64.HC,16 U0 Main2() { F64 b=f*2.; "t02: global_mul=%9.6f\n",b; }
```

This is exactly the known `Caller()` backchain-depth difference from the slim
FFI shim (stock has an extra `&PrintErr` frame). No new/other failures.

## Single-feature checks (`tests/check_*.sh`)

This tree has **23** check scripts and **no** `*_riscv64.sh` or `check_cl_*`
scripts at all (those mentioned in AGENTS.md are not present here; the
arch-specific ones in this tree are AArch64, which skip on x86-64/MIR).
`pass=17 fail=0 skip=6`, every `rc=0`.

| Check | Result | rc | Evidence (first/last status line) |
|---|---|---|---|
| `check_aot_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_asm.sh` | PASS | 0 | `PASS: AsmBuf/DisasmBuf` |
| `check_asm_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_asm_aot.sh` | PASS | 0 | `PASS: AOT_ASM_LABEL_OK`, ... `AOT_ASM_LOAD_DONE` |
| `check_asm_aot_deref.sh` | PASS | 0 | `PASS: AOT_GLOBAL_VALUE_OK`, `AOT_DEREF_DONE` |
| `check_asm_aot_sym.sh` | PASS | 0 | `PASS: AOT_ASM_SYMIMPORT_OK=77`, `AOT_ASM_SYM_LOAD_DONE` |
| `check_asm_directives.sh` | PASS | 0 | `PASS: CBW16=1 98`, `CWDE64=1 98`, ... |
| `check_asm_reloc.sh` | PASS | 0 | `PASS: patch-free asm`, `symbol import call`, `local label branch` |
| `check_bitops_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_debug_info.sh` | PASS | 0 | `PASS: backtrace symbols resolved` |
| `check_disasm_speed.sh` | PASS | 0 | `PASS: Z80Run disassembly 287 ms, complete and clean` |
| `check_import.sh` | PASS | 0 | `PASS: IMPORT HELLO_IMPORT`, `IMPORT_DONE` |
| `check_inline_cranelift.sh` | PASS | 0 | `PASS: bootstrap stayed at the healthy baseline`; internal `SKIP: indirect-call counter (MIR backend)` |
| `check_mode_flags.sh` | PASS | 0 | `PASS: INTO rejected in 64-bit mode` |
| `check_raw_bytes.sh` | PASS | 0 | `raw PAUSE sites in HCRT2.BIN: 21` (script exits 0 when n>0) |
| `check_regvar_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_regvar_all.sh` | PASS | 0 | `PASS: INIT i=5 j=6 k=7` ... `ADDRJ=52` |
| `check_regvar_physical.sh` | PASS | 0 | `PASS: physical reg-var assignment + asm write`, `indexed pinned-reg CLIF emitted`, `reg R11 parameter loaded from argument` |
| `check_regvar_r10r11.sh` | PASS | 0 | `PASS: assign=22,22 asm=77,88 param=123,15` |
| `check_rel32.sh` | PASS | 0 | `PASS: 7 named direct calls` |
| `check_varargs_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_windows.sh` | SKIP | 0 | `SKIP: mingw-w64 and wine are required` |
| `check_x64_ops.sh` | PASS | 0 | `PASS: 11 assembler round-trips`, `Uf sweep: VEX mnemonics present` |

## Verifier path

```
$ env AIWN_VERIFY_CODE=1 ./aiwnios -b
...
Errs:0 Warns:1713 Code:4D54B8 Size:592574
rc=0
```

- No verifier diagnostic of any kind: `grep -ci 'verif'` over the log returns
  **0**; no `MIR backend:` error text appears.
- Verifier-on bootstrap therefore matches the normal bootstrap exactly
  (`Errs:0 Warns:1713`, same code/size), so the emitted MIR passes the optional
  verifier with zero errors.

## Why the WASM diff cannot affect the native gates (checked)

`git diff HEAD~3..HEAD` over the implementation files (336 lines):

- `Src/Sched.HC`, `Src/KTask.HC`, `Src/AIWNIOS_CodeGen.HC`, `Src/LexLib.HC`
  changes are all inside `#ifdef TARGET_WASM` / `#ifndef TARGET_WASM` /
  `#else`-under-`#else BOOTSTRAP` and never compile natively.
- `Src/KernelA.HH` adds one unguarded `extern U0 AiwnWasmYield(I64,I64);`
  declaration only — no code, no calls natively.
- `c/wasm_state.c` and the `c/backend.c` data-blob/AOT-wasm hunks are inside
  `#ifdef __EMSCRIPTEN__` / `#if AIWN_ARCH_WASM`; `c/main.c` changes likewise.
- `CMakeLists.txt` WASM hunks are under the Emscripten / `AIWN_WASM` branches,
  so the native configure still reports `AIWN backend: MIR` and does not add
  `--target=wasm64`, `-sJSPI`, etc.

Nothing in the WASM/JSPI work executes on the native path.

## Overall verdict

**No native regression.** The current WASM worktree passes every native gate at
its documented baseline:

| Gate | Expected | Actual |
|---|---|---|
| Native build (MIR, Release) | success | success, rc=0 |
| Bootstrap ×2 | `Errs:0 Warns:1713` (worktree baseline) | `Errs:0 Warns:1713` both passes |
| `tests/run.sh` | `pass=30 fail=1` (known `t02_f64` backchain) | `pass=30 fail=1`, only `t02_f64` |
| `tests/check_*.sh` | all PASS or clean SKIP | 17 PASS, 0 FAIL, 6 SKIP, all rc=0 |
| `AIWN_VERIFY_CODE=1 -b` | no verifier errors | 0 verifier diagnostics, `Errs:0` |

The only divergence from the letter of AGENTS.md is the warning count
(1713 vs its 1714), and that is the documented main-tree-vs-worktree
difference, confirmed by `AARCH64_PORT_STATUS.md`, not a WASM regression.
