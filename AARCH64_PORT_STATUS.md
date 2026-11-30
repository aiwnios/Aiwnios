# AArch64 port — verified status

Worktree commits (do not pull into main):

* `570035a4` — plan (`AARCH64_PORT_PLAN.md`).
* `d068753a` — CMake/arch plumbing, x28 reservation, AAPCS64 FFI thunk,
  AArch64 BL relocs, no libnuma on aarch64.
* `957067ab` — MIR aarch64 custom-insn/TLS/regvar/code-sink work and
  Cranelift arch-module scaffolding.

## Build evidence

* Native x86_64: `cmake -S . -B /tmp/opencode/build-native -DAIWN_SKIP_BOOTSTRAP=ON
  -DAIWN_LTO=OFF && cmake --build ... --target aiwnios` → ELF x86-64;
  `timeout 20 ./aiwnios -db` completes with `Errs:0 Warns:1713` (log
  `/tmp/opencode/boot-x86.log`).  The plan's `1714` baseline was from the
  main-tree binary; this worktree's warning count is 1713.
  A second `timeout 30 ./aiwnios -db` also ends `Errs:0 Warns:1713`
  (`/tmp/opencode/boot-x86-second.log`).
  `timeout 240 tests/run.sh` on the final native binary reports
  `pass=30 fail=1` (`/tmp/opencode/tests-native-final.log`), matching the
  documented baseline (the known `Caller()` backchain difference).
* Cross aarch64 MIR: `cmake -S . -B /tmp/opencode/build-a64
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-linux-gnu.cmake
  -DCMAKE_PREFIX_PATH=/tmp/opencode/aarch64-deps/prefix -DAIWN_SKIP_BOOTSTRAP=ON
  -DAIWN_LTO=OFF` → ELF 64-bit LSB ARM aarch64.  `-ffixed-x28` appears in
  `/tmp/opencode/build-a64/c/CMakeFiles/aiwnios.dir/flags.make`.
* No stub libnuma exists: `c/mem.c:1454-1466` excludes `<numa.h>/<numaif.h>`
  and `get_mempolicy()` unless `defined(__linux__) && AIWN_ARCH_X86_64`;
  `CMakeLists.txt:173-179` links `numa` only for ELF non-aarch64.  The
  temporary stub files were deleted; aarch64 uses the native `msync()`
  fallback at `c/mem.c:1463-1468`.
* SDL2 2.32.10 was cross-built from source into
  `/tmp/opencode/aarch64-deps/prefix` with video/audio backends disabled
  (dummy only), because no aarch64 SDL2 package exists.  GUI under Xvfb
  is therefore **not verified** on aarch64.

## TLS / Fs / Gs (user-directed reference)

Stock reference: `/home/user/devel/stock-aiwnios/c/arm_backend.c:4472-4505`
computes `x1 = x28 + off` and `ldr dst,[x1,#0]`; `off` selects `__fsgs[0]`
(Fs/CTask*) or `__fsgs[1]` (Gs/CCPU*).  Our implementations:

* `c/multic.c:135-141,222-225` — `__fsgs[2]`, offsets 0/8, `mov x28,%0`.
* `vendor/mir/mir-gen-aarch64.c:aiwn_out_seg_load` — `ldr dst,[x28,#off]`
  (same addressing as stock; off is the slot byte offset), with register-offset
  form for large offsets using MIR's fixed R9 scratch.
* `vendor/mir/mir-aarch64.h:target_fixed_hard_reg_p` — R28 is never allocated.
* `cranelift_backend/src/lib.rs:fsgs_load` — AArch64 branch emits the same
  `[x28,#off]` load via the fork's `asm_bytes` and reads it as SSA.
* `cmake/toolchains/aarch64-linux-gnu.cmake` + root CMake — `-ffixed-x28`
  globally; x18 (Darwin platform register) is never used.

## MIR aarch64 bootstrap — how far it gets

`timeout 180 env AIWN_A64_FAULT=1 qemu-aarch64 -L /usr/aarch64-linux-gnu
./aiwnios -db` now progresses through:

1. x86 byte fast path (`c/backend.c` NOP) → fixed with AArch64 `mov w0,#0; ret`.
2. MIR custom insns `aiwn-blob-ref`, `aiwn-bitcast`, `memcpy-small` →
   implemented in `vendor/mir/mir-gen-aarch64.c` (ADRP+ADD with absolute-base
   page fixup in `c/backend.c`, `fmov` patterns, overlap-aware copy).
3. A code-heap page being `munmap`ed while import slots were still live →
   `c/mem.c:MemPagTaskFree/HeapCtrlDel` keep aarch64 code pages mapped.
4. AAPCS64 FFI thunk arity mismatch → `c/cl_bridge.c:CL_MakeFFIThunk` now
   takes the call-site `int64_t[]` in x0 like the x86 thunk.
5. C frontend bootstrap and self-hosted parsing (`Src/StrPrint.HC`,
   `Src/CMain.HC`) now run; warnings are emitted normally.

Remaining blocker (evidence, not hidden):

* Log `/tmp/opencode/boot-dbg5.log:12694-12696`: the `__stmt` that calls
  `MStrPrint` compiles; generated code then faults in `__strlen_generic`.
* gdb (`/tmp/opencode/qemu-gdb25.log`) shows the global `body`
  (`Src/CMain.HC:332`) is read as NULL via `ldr x1,[x0]` at the call site;
  the assignment function at `0x...f060` (`in_asm2.log:216702-216729`) does
  `str x0,[x19]` after calling the MStrPrint thunk, so the returned pointer is
  NULL on aarch64.  Root cause is still under investigation; no test metric
  is claimed for the cross bootstrap.

## Cranelift aarch64

* `cranelift_backend/src/arch.rs` selects AAPCS64 (`CallConv::SystemV` on
  Linux AArch64, as Cranelift maps AAPCS64 there), x28 TLS, x21 single pin.
* Fork additions: indexed pinned-reg lowering (`lower.isle`,
  `lower/isle.rs`, `inst/emit.rs`), raw `asm_bytes` machine instruction
  (`inst.isle`, `inst/mod.rs`, `inst/emit.rs`).
* `cranelift_backend/.cargo/config.toml` had to get a target-specific
  rustflags block: `[build]`'s `-C target-cpu=native` describes the x86_64
  host and SIGSEGVs rustc when compiling for aarch64.
* Cross cargo build is green (with `CARGO_INCREMENTAL=0`,
  `CARGO_PROFILE_RELEASE_LTO=off`, `CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1`)
  and CMake links an ARM aarch64 `aiwnios` from `-DAIWN_BACKEND=CRANELIFT`
  (`/tmp/opencode/build-a64-cl-build4.log`).  The x86 NOP/AOT-asm fast paths
  in `lib.rs` were made arch-aware.  `timeout 120 ... ./aiwnios -db` under
  qemu reaches the same self-hosted stage and the same NULL `MStrPrint`
  result as MIR (`boot-a64-cl2.log`); no verifier errors were observed before
  that point.  Do not claim Cranelift aarch64 parity until two bootstraps
  and the verifier pass.

## Verification gates still outstanding

* Two cross bootstraps for MIR (blocked at MStrPrint NULL as above).
* Two cross bootstraps for Cranelift (build not yet green).
* Cross `tests/run.sh` 30/1 and `tests/check_*.sh` (cannot run until a valid
  aarch64 `HCRT2.BIN` exists).
* Headless GUI (SDL2 cross-built with dummy driver only).

## 2026-11-29: self-hosted blockers fixed, cross bootstraps green (command-line still blocked)

Worktree `/tmp/opencode/a64-strdebug`, HEAD `43c6adb`.  Direct TLS redesign
stays reverted (`9757bdb`) per user decision; ARMv8-A baseline and x28
audit from `c2eede3` are intact.

### Fixes that made both cross bootstraps pass

* `4a9b388` (in ancestor worktree) fixed three x86-only assumptions: LTO
  dropping `-ffixed-x28`, `IC_GLOBAL` direct calls restricted to pointers
  `<0x80000000`, and a missing `__aarch64__` in `OptPassRegAlloc`'s offset
  shift.  Cherry-picked to main as `b117410`.
* `f53de36`: aarch64 declared `_intern IC_SQR F64 Sqr(F64)` while
  `Src/KMath.HC` also compiled a real `Sqr` body.  The body overwrote
  `CHashFun.exe_addr`, so later call sites used the low 32 bits of a code
  address (0x14d98) as an IR opcode and `RunOptPasses` trapped in
  `MulComConstsF64`.  The aarch64 body is now omitted; the intrinsic is
  `x*x`.  Also fixed `Src/UAsmARM64.HC`'s 2-argument `DisasOpc` to match the
  4-argument prototype in `KernelA.HH` (ADbg.HC's 4-argument call made the
  self-hosted parser throw "Expected a ')'" during bootstrap).
* `8be4031`: HolyC's chained comparison `16<=type<=19` in
  `Src/CMain.HC` evaluated as `(16<=type)<=19`, so new IET types 28/29 were
  written as exports without their offset word and desynced the loader.
  Bounds are now explicit.

Evidence:
```
native x86: two bootstraps Errs:0 Warns:1713 (Code:4D59E8)
native x86: tests/run.sh pass=30 fail=1 (/tmp/f2tests.log)
qemu-aarch64: two bootstraps Errs:0 Warns:1706 Code:3A9CC8 Size:4CB226
             (/tmp/g1a641.log, /tmp/g1a642.log)
```

### Remaining blocker: command-line mode (`-c`/`-dc`) under qemu

`-c` still faults, now in an indirect call in loaded AOT code:
```
module_base=0x7f9bac314080
lr   = module_base+0x16cdc
    adrp x0, <page>
    add  x0, x0, #0x778        -> module_base+0x16f8
    ldr  x1, [x0]
    adrp x0, <page>
    add  x0, x0, #0x780        -> module_base+0x1700
    ldr  x0, [x0]
    blr  x1                    -> 0x7f9bac7e5d60 (zeros, SIGILL)
```
Slot `module_base+0x16f8` is a stale/wrong function pointer.  The earlier
fault was a different one: an unpatched ADRP+ADD data reference with an
unrelated load base:
```
mov 0x0,%rax equivalent; ldr x1,[x0]; add x0,x0,#0xb0
x1 = 0x910003e0d10143ff (code bytes), str x0,[x1] -> SIGSEGV
```

### Rejected approach (do NOT continue it)

I tried emitting `IET_AARCH64_ADRP_REL` (29) records from
`c/backend.c::finalize_code` and patching ADRP/ADD in `c/loader.c` /
`Src/KLoadARM.HC`.  That is still not a correct fix:

* AArch64 ADRP+ADD is PC-relative; baking the page delta at compile time
  only works while the blob stays at `b.exec`.  AOT modules are relocated.
* Emitting a load-time record helped only for records that LoadPass1/LoadPass2
  happened to see; most appear after `IET_MAIN` thunks, which fault first.
* I briefly added a dedicated pre-pass over the patch table.  **The user
  explicitly forbade this** ("No shortcuts are allowed. No pre-passes.").
  It was removed in `43c6adb`.

### Required next work (do not shortcut)

Fix the backend/code generation itself so AArch64 AOT code is genuinely
relocatable without loader pre-passes.  Edit vendored MIR
(`vendor/mir/mir-gen-aarch64.c`, `mir.cc`, `mir.h`) and/or `c/backend.c`,
`Src/AIWNIOS_CodeGen.HC`, `Src/CMain.HC`, `c/loader.c`,
`Src/KLoadARM.HC` as needed.  Study the stock x86/AArch64 AOT model in
`/home/user/devel/stock-aiwnios/c/` (there is no `~/devel/stock/aiwnios/c`;
use `stock-aiwnios`) before implementing.  Keep the ARMv8-A baseline,
`-ffixed-x28`, direct-call short refs, and the C/Rust layout boundary.

Verification gates: native 2 bootstraps + 30/1 suite + 18 checks +
verifier; cross 2 bootstraps; cross `-c` suite; AArch64 asm tests;
headless GUI under Xvfb :99 only; then refactor getenv hoisting and
configurable cfg/ifdef switches.
