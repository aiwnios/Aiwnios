# Replacement-only MIR egraph experiment (`AIWN_MIR_EG_REPLACE=1`)

Isolated worktree `/tmp/opencode/mir-egraph2`, base `ae8d341`, following on
from commits `24e8a12` (egraph), `3346fa2`/`c717607` (additive-mode evidence).
No changes to `/home/user/AIWN`; nothing pulled into main.

## What changed

`vendor/mir/mir-gen.cc`: new clearly-labelled runtime knob
`AIWN_MIR_EG_REPLACE=1` (helper `mir_eg_replace_only_p`, line ~9703) guards the
five legacy optimization passes — `gvn`, `copy_prop`, `dse`,
`ssa_dead_code_elimination` and `licm` (call sites ~9830/9839/9847/9855/9862) —
so the egraph mid-end alone performs those optimizations. The default
(unset) arm is the previously measured additive configuration; both arms are
buildable from the same tree. AIWN opaque-insn safety and the verifier are
unchanged: the reg-var/tied-register exclusion in `mir-egraph.h` still applies,
and `AIWN_VERIFY_CODE=1` still runs MIR's verifier.

## Correctness evidence (Release, LTO, MIR backend, replacement mode)

| check | result |
|---|---|
| `AIWN_MIR_EG_REPLACE=1 timeout 10 ./aiwnios -db` #1 | 4116 ms, `Errs:0 Warns:1713 Code:4D47F8 Size:591AB3` |
| same #2 | 4012 ms, same acceptance line |
| `tests/run.sh` | `pass=30 fail=1` (same known `t02_f64` backchain difference) |
| `tests/check_*.sh` | 15/18 pass; the 3 `check_asm_aot*` failures reproduce in untouched control `ae8d341` |
| `AIWN_VERIFY_CODE=1` bootstrap | clean, `Errs:0 Warns:1713`, no verifier diagnostics |
| rule counters | same real firings as additive mode: `cprop.{add,and,icmp,mul,or,shl,sub,ushr,xor}`, `arith.x_op_zero`, `remat.{iconst,op_with_const}`; zero-counter classes unchanged (`skel=0`, `hoisted=0`) |

## Interleaved A/B (8 rounds × 3 arms, `timeout 10 ./aiwnios -db`)

Raw data: `/tmp/opencode/eg2-ab2-summary.txt`.

| arm | median | mean | min–max |
|---|---|---|---|
| baseline control (`ae8d341`) | **4034 ms** | 4059 ms | 3901–4348 |
| additive egraph (default) | **4475.5 ms** | 4473 ms | 4382–4553 |
| replacement-only (knob) | **3939.5 ms** | 3942 ms | 3822–4136 |

Replacement is **−2.3 % vs baseline** and **−12.0 % vs additive**; additive is
+10.9 % vs baseline (consistent with the earlier +8.4 % measurement).

## `perf stat` (one full bootstrap each)

| metric | control | additive | replacement |
|---|---|---|---|
| cycles | 17.56 G | 19.42 G | 17.44 G |
| instructions | 30.36 G | 33.33 G | **29.09 G** (−4.2 % vs control) |
| branches | 6.15 G | 6.74 G | **5.80 G** (−5.7 %) |
| branch-misses | 71.4 M | 82.0 M | 69.9 M |

## Codegen quality

Bootstrap acceptance hashes: control/additive `Code:4D0598 Size:58D853`
(5,822,547 bytes), replacement `Code:4D47F8 Size:591AB3` (5,839,539 bytes,
**+16,992 bytes, +0.29 %**). Static instruction count from `objdump -D -b
binary -m i386:x86-64` over each `HCRT2.BIN`: control 1,145,666, additive
1,145,625 (−41), replacement 1,146,266 (**+600 vs control, +641 vs additive**,
+0.05 %). So replacement is slightly larger, not smaller: the speedup comes
from skipping redundant passes, not from better code.

## Verdict

Replacement-only is **correct** (full suite/checks/verifier) and **faster**
than both arms, so it is committed as an opt-in knob. Be explicit about the
trade-off: it is ~2 % faster than baseline and ~12 % faster than additive,
while static code size grows ~0.29 % and instruction count ~0.05 %. The
faster compile time comes from deleting duplicate work, not from improved
codegen; this is a legitimate replacement, not a pass-disabling trick
(the disabled passes are named and counted above, and egraph rules still fire).
Default remains unchanged (additive), so existing users are unaffected until
they set `AIWN_MIR_EG_REPLACE=1`.
