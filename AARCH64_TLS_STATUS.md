# Direct TLS ABI — verified status (work in progress)

## ISA baseline

* ARMv8-A is the minimum target.  `cmake/toolchains/aarch64-linux-gnu.cmake`
  passes `-march=armv8-a` to C, C++ and ASM; MIR aarch64 uses only baseline
  `ldr/str`, Advanced SIMD `ld1` (ARMv8-A) and LL/SC atomics, never LSE
  (`ldadd`/`swp`) or later crypto/CRC extensions.  Rust's `-C target-cpu=native`
  is overridden for cross builds in `cranelift_backend/.cargo/config.toml`.

## Implemented model

* Linux amd64: GS base is a heap-allocated per-thread 5120-byte TLS state
  block. `+0` holds `CTask.addr` (current task pointer), `+4096` holds
  `CCPU.addr`. `Fs()`/`Gs()` are zero-arg calls lowered to one direct segment
  load (`mov rax,%gs:[0]` / `mov rax,%gs:[4096]`). `Fs->member` /
  `Gs->member` fold the member offset into the segment displacement:
  `mov rax,%gs:[0 + member]` / `mov rax,%gs:[4096 + member]`; stores use
  `mov %gs:[disp],src`. No pointer is loaded before a member access, no
  `rdfsbase`/`rdgsbase`, no `aiwn_tls_addr` helper, no struct copying.
* AArch64: x28 carries the same heap-allocated 5120-byte block; MIR emits
  `ldr/str [x28,#disp]` with the folded displacement; Cranelift emits the
  same via the fork's `asm_bytes`.
* Win64: `wrfsbase`/`rdfsbase` and CPUID.FSGSBASE are used **only** in
  `__bootstrap_tls` to decide whether our own FS base can be installed;
  member reads never recompute a base. Otherwise the legacy indirect slots
  remain (compile-time fallback).
* TempleOS semantics followed from `~/devel/templeos/Kernel/Sched.HC:149,153,
  188,200,213,270` (`SET_FS_BASE` on each task switch) and
  `KUtils.HC:432,444`.

Files: `c/aiwn_arch.h`, `c/multic.c`, `c/backend.c`, `Src/FULL_PACKAGE.HC`,
`vendor/mir/{mir.h,mir.cc,mir-gen-x86_64.c,mir-gen-aarch64.c}`,
`cranelift_backend/src/{arch.rs,lib.rs}`.

## Verified evidence

* Native x86 MIR: two `./aiwnios -db` bootstraps both end
  `Errs:0 Warns:1713` (`/tmp/opencode/tls-mir-boot1.log`,
  `tls-mir-boot2.log`). `AIWN_VERIFY_CODE=1 ./aiwnios -db` ends
  `Errs:0 Warns:1713`, zero verifier failures (`tls-mir-verify.log`).
* Native x86 Cranelift: bootstrap ends `Errs:0 Warns:1713`
  (`tls-native-cl-boot3.log`).
* Disassembly of generated native code (`AIWN_GENDUMP=1 ./aiwnios -db`,
  `/tmp/opencode/tls-gendump-boot.log`) contains direct segment operands:
  `mov %gs:0x0,%rax` (standalone Fs), `mov %gs:0x1000,%rcx` (standalone Gs),
  `mov %gs:0xbae,%rax` / `mov %rax,%gs:0xbae` (folded member load/store),
  `mov %gs:0x1088,%rax` (folded Gs member). No helper call or base-register
  recomputation precedes these accesses.
* AArch64 MIR cross-build links: `file ./aiwnios` → ELF 64-bit ARM aarch64
  (`/tmp/opencode/tls-a64-build.log`).

## Root cause of the native `-c` rip collision (found, fixed)

* The three bogus `IET_IMM_I64` entries at `KMain`'s entry came from **AOT
  compiles that failed inside the MIR backend**. `MIR backend: TLS member
  offset must be a constant` and `MIR backend: incdec non-lvalue` made
  `CL_Compile` return NULL while the HolyC AOT writer still emitted
  relocations with `machine_code=0` and `misc->addr=0`, i.e. `rip =
  aotc->rip` — KMain's function entry. At load those slots overwrite the
  prologue and `IET_MAIN` calls data. Evidence:
  `/tmp/opencode/tls-nullcompile.log` (`AOT_COMPILE_NULL fun=(stmt)` plus the
  two backend errors), and the HCRT dump showing `IET_REL32_EXPORT KMain`
  and `IET_IMM_I64 sys_semas/text/text` at one rip.
* Fixed in `c/backend.c`: IC_ADD folds only a constant member offset and
  otherwise falls through to ordinary pointer arithmetic; IC_PRE/POST_INC/
  DEC now load/store the folded TLS displacement directly. The two backend
  errors are gone (`grep -c "MIR backend:"` on the new bootstrap log = 0)
  and `-c` no longer faults at KMain's entry.

## AArch64 fault evidence

* qemu `in_asm` trace (`/tmp/opencode/tls-a64-inasm.log`):
  the faulting instruction is glibc `strlen`'s SIMD loop
  `and x1,x0,#-16; ld1 {v0.16b},[x1]` with `x0 == NULL`. The C fault handler
  (`AIWN_A64_FAULT`) confirms `x0=(nil) x1=(nil)` at PC. The source pointer
  reaching the HolyC string code is still NULL; this is not a TLS-register
  or x28 fault (x28 holds a valid heap block).

## AArch64 assembly audit (file:line)

* `asm/swapctxAARCH64.s:28` and `asm/exceptAARCH64.s:21` deliberately do not
  save x28. With TempleOS `SET_FS_BASE` semantics this is correct: the
  scheduler's `SetFs` (`Src/Sched.HC:68,99,128,141`) re-establishes x28 on
  every restore, so no context-switch save is needed.
* `asm/ffi_call_tos_aarch64.s:16-46` uses x29/x30 frames and x8 (AAPCS64
  indirect-result register), x0-x7 for arguments, and keeps SP 16-byte
  aligned; no x18/x28 clobber, AAPCS64-consistent.
* `asm/miscAARCH64.s:17-123` and `asm/miscTOSaarch64.s:9-61` use only x0-x13,
  x29 and d8-d15; no x18/x28 or v0-v7 clobber beyond AAPCS64 caller-saved
  v0-v7, and no assumption of pointer-indirection TLS (no segment slots in
  these files). No assembly changes were required for the direct TLS ABI.

## Still failing after the root-cause fix

* `-c` no longer faults at KMain's entry, but `tests/run.sh` remains
  `pass=0 fail=31`. A new, **distinct** fault appears in the spawned
  `Seth(Core1)` thread: a single unpatched AOT slot at module offset
  179473 encodes `mov 0x0,%rax` (`48 8b 04 25 00 00 00 00`) followed by
  `add 0x18(%rbx),%rax; mov %rax,%gs:0x1020`. A scan of the whole BIN finds
  exactly one such non-prefixed absolute load and no `IET_*` entry with that
  rip, so the slot is never patched. Baseline BIN has zero such loads.
  Instrumented `get_import` found no AOT import created with a NULL address;
  the emitting path is still unidentified. Evidence:
  `/tmp/opencode/tls-cpu-gdb2.log`, `/tmp/opencode/tls-nullimport.log`.
* aarch64 qemu still faults in glibc `strlen(NULL)` reached from generated
  code; `x0=(nil)` confirmed by the `AIWN_A64_FAULT` handler. This is not
  an x28/segment fault — x28 points at a valid heap block.

## Blockers (honest, not hidden)

1. Native `-c` mode regressed: `tests/run.sh` reports `pass=0 fail=31`
   (`/tmp/opencode/tls-mir-tests.log`). Every "new" output is empty because
   `./aiwnios -c ...` faults. gdb:
   `Program received signal SIGSEGV, 0x4079caf6`, frame
   `LoadPass2 (c/loader.c:372)` → `IET_MAIN` calls a data address; the bytes
   at the target are a repeated relocation table (`00 00 28 25 40 40 ...`),
   and `WhichFun($pc)` reports `KMain` only from stale debug metadata.
   Instrumented `IET_MAIN` trace shows the last entry (`i=3787328`, base
   `0x40400090`) jumps to `0x4119cad0`, a data address whose bytes are all
   zero (`x/8bx 0x41b9caf0` → eight zeroes in a later run). The previous
   entry is `i=3701760`; the ~85 KiB gap matches the `#exe
   {ExeEmbedFile("/Src/KernelA.HH")}` block at
   `Src/FULL_PACKAGE.HC:250`, so the final `IET_MAIN` is emitted after a
   large data write into the AOT buffer. Guarding `LexStmt2Bin` with
   `size > 0` and removing the trailing empty statement did not remove the
   bad entry, so the defect is in the AOT writer/data-buffer separation,
   not in TLS folding. With direct TLS
   disabled at compile time (legacy slots) the same binary/bIN pair runs
   `-c` successfully, so the regression is in the direct-TLS path, not in
   the harness. A second fault path is `SetGs` writing the CCPU pointer at
   `task+4096`; boot tasks must therefore be full 5120-byte allocations
   (`Src/FULL_PACKAGE.HC:125,206`) — this is in place but did not by itself
   resolve the `IET_MAIN` fault.
2. AArch64 qemu bootstrap still faults at the same stage as handoff:
   `AIWN_A64_FAULT sig=11 pc=0x... word=4c407020 addr=(nil) x28=0x...`
   (`/tmp/opencode/tls-a64-boot2.log`). `4c407020` disassembles with
   `aarch64-linux-gnu-objdump` to `ld1 {v0.16b}, [x1]` — a vector load from a
   NULL pointer in the small-copy helper, not from x28; the source pointer
   reaching that helper is still NULL. No aarch64 bootstrap success or suite
   result is claimed.

## What is NOT claimed

* No aarch64 two-bootstrap pass, no cross suite/check run, no GUI result.
* No native suite 30/1 with the new ABI — the `-c` fault above blocks it.
* No Cranelift aarch64 cross-build after the folding rewrite.
