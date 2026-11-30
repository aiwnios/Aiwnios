# AArch64 port + TLS redesign — final status

## User decision: direct TLS ABI REVERTED

The direct member-offset TLS ABI repeatedly blocked the native `-c` suite
and the qemu bootstrap. Per the user's explicit decision it was reverted in
commit `9757bdb`. The port now uses the handoff commit's working
`__fsgs`/GS pointer-slot indirection in C, HolyC, MIR and Cranelift.

**The direct TLS ABI is NOT landed. Do not claim it.**

## Green gates (native x86, direct TLS reverted)

Both backends, from commit `9757bdb`:

* MIR: two `./aiwnios -db` bootstraps `Errs:0 Warns:1713`
  (`tls-rev-boot1.log`, `tls-rev-boot2.log`); `tests/run.sh` `pass=30 fail=1`
  (`tls-rev-tests.log`); `AIWN_VERIFY_CODE=1` bootstrap clean
  (`tls-rev-verify.log`); all 18 `tests/check_*.sh` pass.
* Cranelift: two bootstraps `Errs:0 Warns:1713`
  (`tls-rev-cl-boot1.log`, `tls-rev-cl-boot2.log`); suite `pass=30 fail=1`
  (`tls-rev-cl-tests.log`); verifier clean (`tls-rev-cl-verify.log`);
  all 18 checks pass.
* Disassembly of generated code still shows the reverted slot loads:
  `mov %gs:0xf0,%rax` (handoff model), verified in `tls-gendump-boot.log`.

## Kept port work

* `cmake/toolchains/aarch64-linux-gnu.cmake`: `-march=armv8-a` for C/C++/ASM
  (ARMv8-A is the minimum; no LSE/later ISA assumed).
* `AARCH64_TLS_STATUS.md`: AArch64 assembly audit of
  `swapctxAARCH64.s`, `exceptAARCH64.s`, `ffi_call_tos_aarch64.s`,
  `miscAARCH64.s`, `miscTOSaarch64.s` with file:line evidence — no x28/x18
  collision, AAPCS64 frames/register use consistent.

## AArch64 blocker (unchanged from handoff, exact evidence)

Cross MIR build links (`tls-a64-final-build.log`, ELF aarch64, `-march=armv8-a`).
Bounded qemu bootstrap still faults. Evidence:

* `AIWN_A64_FAULT sig=11 pc=... word=4c407020 addr=(nil) x28=<valid heap>`
  (`tls-a64-final-boot.log`). `4c407020` disassembles (aarch64-objdump) to
  `ld1 {v0.16b}, [x1]`, the SIMD probe loop of glibc `strlen`.
* gdb (`qemu-aarch64 -g`, `break strlen if $x0==0`, `x/16i $pc-32`):
  `#0 __strlen_generic`, `x0=0`, and the caller is generated code that builds
  an argv array, calls an FFI thunk, then loads the global `body` slot (NULL)
  and calls `StrLen(body)` — `tls-a64-gdb7.log`, `tls-a64-gdb8.log`.
* IR dump (`AIWN_DUMP_IR_FN='*'`, `tls-a64-irdump2.log`) shows the offending
  `__stmt`: `body = MStrPrint("#define ... HOST_ABI '%c' ...", 'SysV')`
  with `VARGS:1` / `CHR:SysV`, followed by `StrLen(body)`.
* The AAPCS64 varargs convention was audited: `fmt` must stay in x0; argc is
  an explicit HolyC argument (not an x0 marker, no `%al`/`%ah` hack).
  An experimental x0-swap was tried and **reverted** after the fault persisted.

No aarch64 bootstrap, suite, check, verifier or GUI result is claimed.
