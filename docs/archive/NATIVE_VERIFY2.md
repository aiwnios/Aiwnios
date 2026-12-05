# Native verification #2 of the WASM worktree (post-CBpt / PAUSE / mem.c changes)

Date: 2026-12-03
Verified tree: **copy** of `/tmp/opencode/wasm-impl` at commit `a2aba3e`
("wasm: drop the FNDBG dump again ..."), working copy
`/tmp/opencode/native-verify2`. The source worktree was **not** modified (only
this report was added to it). No wasm/emscripten build was run.

Baselines used: AGENTS.md (`pass=30 fail=1`, `Warns:1713` for this worktree
line) and `WASM_IMPLEMENTATION.md` / `NATIVE_VERIFY_JSPI.md` (native gates at
`d77e9a9`).

## Exact commands used

```sh
rm -rf /tmp/opencode/native-verify2
cp -a /tmp/opencode/wasm-impl /tmp/opencode/native-verify2
cd /tmp/opencode/native-verify2
rm -rf build-wasm-nomm build

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release          # rc=0, "-- AIWN backend: MIR"
cmake --build build -j$(nproc)                          # rc=0, default target (bootstraps)

cp HCRT2.BIN HCRT2.DBG.Z tests/new/ 2>/dev/null; tests/run.sh

for f in tests/check_*.sh; do echo "== $f"; bash "$f"; echo "rc=$?"; done > checks.log 2>&1

env AIWN_VERIFY_CODE=1 ./aiwnios -b 2>&1 | tail -5
```

`nproc` = 16. Logs kept in `/tmp/opencode/nv2-{configure,build,tests,checks,verifier}.log`.

## Build result

- Configure: `rc=0`, `-- AIWN backend: MIR`, build dir `build/`.
- Build: `rc=0`; `[100%] Built target aiwnios`, `HCRT2.BIN`, `Registry.HC.Z`,
  `BUILD SUCCESSFULLY COMPLETED!!!!!`.
- Default target bootstrapped as documented (`./aiwnios -b`, then
  `./aiwnios -c FreshOnce.HC`); `aiwnios` written to the repo root.
- Expected `ERROR: File not found: "T:/Headers.HH".` present in both `-b` runs.

### Bootstrap warning counts

| Pass | Command | Result |
|---|---|---|
| 1 (build) | `./aiwnios -b` during `cmake --build` | `Errs:0 Warns:1713 Code:4D5428 Size:5924E4` |
| 2 (build) | `./aiwnios -c FreshOnce.HC` | no `Errs:` line (CLI mode); `ERROR: File not found: "T:/Headers.HH".` only |
| extra | `env AIWN_VERIFY_CODE=1 ./aiwnios -b` | **rc=0**, `Errs:0 Warns:1713 Code:4D5428 Size:5924E4` |

`1713` is the documented worktree baseline (AGENTS.md's 1714 is the main-tree
number; see `AARCH64_PORT_STATUS.md` and `WASM_IMPLEMENTATION.md`). No new
warnings, no errors, same code/size as the normal bootstrap.

## Behaviour suite: `tests/run.sh`

Summary line (exact): **`=== pass=30 fail=1`**

Single failure is the documented known one — `t02_f64.HC` `Caller()` backchain
depth (`&PrintErr` present in new, absent in stock):

```
FAIL t02_f64.HC
    7c7
    < &Caller &LexExcept &PrsStmt &LexStmt2Bin ERROR: Undefined identifier at ";" T:/t02_f64.HC,16 ...
    ---
    > &Caller &PrintErr &LexExcept &PrsStmt ERROR: Undefined identifier at " T:/t02_f64.HC,16 ...
```

No new failures.

## Single-feature checks (`tests/check_*.sh`)

23 scripts in this tree; no `*_riscv64.sh` or `check_cl_*` scripts exist here.
Totals: **16 PASS, 1 FAIL, 6 SKIP** (every SKIP rc=0).

| Check | Result | rc | Evidence (status line / notes) |
|---|---|---|---|
| `check_aot_aarch64.sh` | SKIP | 0 | `SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)` |
| `check_asm.sh` | PASS | 0 | `PASS: AsmBuf/DisasmBuf` |
| `check_asm_aarch64.sh` | SKIP | 0 | AArch64-only check |
| `check_asm_aot.sh` | PASS | 0 | `AOT_ASM_FRAMEREL_OK`, `AOT_ASM_LABEL_OK`, `AOT_ASM_LOAD_DONE` |
| `check_asm_aot_deref.sh` | PASS | 0 | `AOT_GLOBAL_VALUE_OK`, `AOT_DEREF_DONE` |
| `check_asm_aot_sym.sh` | PASS | 0 | `AOT_ASM_SYMIMPORT_OK=77`, `AOT_ASM_SYM_LOAD_DONE` |
| **`check_asm_directives.sh`** | **FAIL** | **1** | `FAIL: ALIGN_LEN=8 ...` and `FAIL: LIST_LEN=2 b0=F3`; other 14 sub-checks PASS |
| `check_asm_reloc.sh` | PASS | 0 | `patch-free asm`, `frame-local relocation`, `symbol import call`, `asm returns cleanly`, `local label branch` |
| `check_bitops_aarch64.sh` | SKIP | 0 | AArch64-only check |
| `check_debug_info.sh` | PASS | 0 | `PASS: backtrace symbols resolved` |
| `check_disasm_speed.sh` | PASS | 0 | `PASS: Z80Run disassembly 277 ms, complete and clean` |
| `check_import.sh` | PASS | 0 | `IMPORT HELLO_IMPORT`, `IMPORT_DONE` |
| `check_inline_cranelift.sh` | PASS | 0 | `PASS: bootstrap stayed at the healthy baseline`; `PASS: JIT inlines=76`, `AOT inlines=63`; internal `SKIP: indirect-call counter (MIR backend)` |
| `check_mode_flags.sh` | PASS | 0 | `INTO rejected in 64-bit mode`, `CBW64=2 66`, ... |
| `check_raw_bytes.sh` | PASS | 0 | **`raw PAUSE sites in HCRT2.BIN: 4`** (baseline at `d77e9a9` was **21**; script only asserts `>0`, so it still rc=0 — this is the same regression, see below) |
| `check_regvar_aarch64.sh` | SKIP | 0 | AArch64-only check |
| `check_regvar_all.sh` | PASS | 0 | `INIT i=5 j=6 k=7`, `AFTER i=41 j=42 k=43`, `SET i=51 j=52 k=53`, `ADDRJ=52` |
| `check_regvar_physical.sh` | PASS | 0 | `physical reg-var assignment + asm write`, `indexed pinned-reg CLIF emitted`, `reg R11 parameter loaded from argument` |
| `check_regvar_r10r11.sh` | PASS | 0 | `assign=22,22 asm=77,88 param=123,15`, pinned accessors, `AIWN temps aiwn: r8/r9` |
| `check_rel32.sh` | PASS | 0 | `PASS: 7 named direct calls` |
| `check_varargs_aarch64.sh` | SKIP | 0 | AArch64-only check |
| `check_windows.sh` | SKIP | 0 | `SKIP: mingw-w64 and wine are required` |
| `check_x64_ops.sh` | PASS | 0 | `PASS: 11 assembler round-trips`, `Uf sweep: no bogus mnemonics`, `VEX mnemonics present` |

### The one regression: `check_asm_directives.sh` (root-caused to the PAUSE macro move)

Actual output from the script's generated program:

```
ALIGN_LEN=0 b0=20 b1=20 b2=22 b7=36     (expected LEN=8 b0=F3 b1=90 b2=CC b7=CC)
LIST_LEN=0  b0=62                        (expected LEN=2 b0=F3)
```

Both failing blocks contain `PAUSE` inside a **runtime-assembled** asm string
(`AsmBuf("asm { ... }")`). The second block is *only* `LIST/PAUSE/NOLIST`, so
its length is 0 once `PAUSE` disappears; the first keeps `ALIGN 8,0xCC`, and
because `ALIGN` at `len==0` correctly pads to the already-aligned 0, the whole
blob is 0. So both are one symptom, not two bugs.

Cause: `Src/KernelA.HH` now defines the preprocessor macro `PAUSE` for **every
non-WASM target**:

```c
#ifdef TARGET_WASM
#define PAUSE AiwnWasmPause;
#else
#define PAUSE ;
#endif
```

At `d77e9a9` the `#define PAUSE ;` was still inside `#ifdef TARGET_BYTECODE`,
so native builds had no `PAUSE` macro: a bare `PAUSE` token reached the
x86 assembler/inline-asm path and emitted `F3 90`. With the macro now installed
natively, the runtime lexer used by `AsmBuf()` expands the token to `;`, so
`PAUSE` silently vanishes from runtime assembly, and every source-level
`PAUSE` spin hint in `Src/*.HC` compiles to an empty statement.

Evidence:

* `check_raw_bytes.sh`: `HCRT2.BIN` has **4** `F3 90` sites, vs **21** at the
  `d77e9a9` native baseline recorded in `NATIVE_VERIFY_JSPI.md` (`check_raw_bytes.sh`).
* Direct A/B with the same `./aiwnios` binary and only `Src/KernelA.HH` changed,
  then `./aiwnios -b`:
  * HEAD: `AsmBuf("asm {\nPAUSE\nMOV RAX,1\n};;")` → `LEN=7 B0=48` (no `F3 90`).
  * Restored `d77e9a9` guard (`#ifdef TARGET_BYTECODE / #define PAUSE ; / #endif`):
    → `LEN=9 B0=F3 B1=90 B2=48` (`F3 90` emitted), `HCRT2.BIN` back to **21**
    `F3 90` sites, and `tests/check_asm_directives.sh` **all 16 checks PASS, rc=0**.

  The experiment used a throwaway copy `/tmp/opencode/native-verify2-exp`; it
  does not affect the verified tree.

Suggested fix (for the main agent): only define the no-op form for the targets
that need it, matching `d77e9a9`, e.g.

```c
#ifdef TARGET_WASM
#define PAUSE AiwnWasmPause;
#elif defined(TARGET_BYTECODE)
#define PAUSE ;
#endif
```

leaving the native build macro-free so `PAUSE` remains a real x86 instruction in
inline asm and `AsmBuf` text.

Impact: bootstrap, `tests/run.sh` and the verifier are unaffected (spin hints
become empty loops, which is semantically safe), but runtime `AsmBuf` assembly
of `PAUSE` and the documented `check_asm_directives.sh` gate are broken versus
the native baseline. This is a genuine native regression, not a flaky test.

## Verifier path

```
$ env AIWN_VERIFY_CODE=1 ./aiwnios -b
...
Errs:0 Warns:1713 Code:4D5428 Size:5924E4
rc=0
```

`grep -ci 'verif'` over the log = **0**; no `MIR backend:` error text. The
verified bootstrap matches the normal one exactly, so zero verifier errors.

## Overall verdict

**Regression: yes (one native gate).** Everything except one check is at
baseline; the failure is real, reproducible, and caused by the shared
`Src/KernelA.HH` change (PAUSE defined for non-WASM targets), not by test noise.

| Gate | Expected | Actual |
|---|---|---|
| Native build (MIR, Release) | success | success, rc=0 |
| Bootstrap (build + verifier pass) | `Errs:0 Warns:1713` | `Errs:0 Warns:1713` both |
| `tests/run.sh` | `pass=30 fail=1` (known `t02_f64` backchain) | `pass=30 fail=1`, only `t02_f64` |
| `tests/check_*.sh` | all PASS / clean SKIP | **16 PASS, 1 FAIL (`check_asm_directives.sh`, rc=1), 6 SKIP** |
| `AIWN_VERIFY_CODE=1 -b` | no verifier errors | 0 diagnostics, `Errs:0` |

Recommended action before integrating: restore the `#elif defined(TARGET_BYTECODE)`
guard on `#define PAUSE ;` and re-run `tests/check_asm_directives.sh` and
`check_raw_bytes.sh` (expect 21 `F3 90` sites again) plus a normal `-b`.
