# AArch64-linux port plan (x28-reserved AAPCS64, MIR + Cranelift)

Status: **PLAN — committed before any implementation code change**.
Baseline: worktree `b734f33b89094644a0436687189a735c94f44e80`, native
`x86_64` build of that commit is the correctness oracle for our own changes;
`/home/user/devel/stock-aiwnios` is the behavioural oracle for TempleOS
semantics (it is x86_64-only, so its aarch64 *source* is the ABI reference).

## 0. Evidence gathered (why this plan is shaped this way)

### Build / arch detection

* `CMakeLists.txt:16-18` refuses an in-root build; `CMakeLists.txt:141-153`
  hard-fails with `message(FATAL_ERROR "kys")` for every arch other than
  `x86_64`. `cmake/DetectArch.cmake:9-10` already reports aarch64 as `arm64`.
* `asm/CMakeLists.txt:28-35` already has a complete arm64 source list:
  `miscAARCH64.s`, `swapctxAARCH64.s`, `miscTOSaarch64.s`,
  `ffi_call_tos_aarch64.s` (when not bytecode).
* Stock's arm64 rules are in
  `/home/user/devel/stock-aiwnios/CMakeLists.txt:67-70` and
  `stock/c/CMakeLists.txt:44-49,88-91`: it adds `arm64_asm.c` +
  `arm_backend.c` and passes **`-ffixed-x28`**. Our tree deleted the old
  backends (`AGENTS.md`: "no x86 fallback"; stock's `arm_backend.c` is not in
  our tree), so that flag must be applied to *our* MIR and Cranelift builds.
* `c/CMakeLists.txt:32-35` only compiles `cl_bridge.c` for x86_64. That is a
  latent bug for arm64: both code generators consume the `CL_*` contract, so
  `cl_bridge.c` must be on *all* architectures. `c/CMakeLists.txt:66-77`
  currently adds x86-only flags (`-mno-shstk -fno-plt -mno-red-zone`) and has
  no arm64 branch.
* `c/CMakeLists.txt:161-183` builds the Rust staticlib with `cargo`, and
  already has an `AIWN_RUST_TARGET` escape hatch (used by the mingw
  toolchain file) — reuse it for `aarch64-unknown-linux-gnu`.
* Toolchain availability (measured in this session): `qemu-aarch64` is
  installed; `pacman -Si aarch64-linux-gnu-gcc` resolves in `extra`. Cross
  GCC/binutils/glibc were installed into the host toolchain during planning.
  No aarch64 SDL2 package exists in the repos, so SDL2 must be cross-built
  from source (or a headless SDL2 stub used for compile-time-only stages).

### TLS / x28

* `c/multic.c:135-141` already defines `static _Thread_local void *__fsgs[2]`
  with `ThreadFs = __fsgs[0]`, `ThreadGs = __fsgs[1]` for `__aarch64__`;
  `c/multic.c:157-163` returns offsets `0`/`8` to HolyC, and
  `c/multic.c:222-225` installs the array address in `x28` with
  `asm("mov\tx28,%0" : : "r"(__fsgs))`.
* Every context-switch asm file deliberately **does not** save x28:
  `asm/swapctxAARCH64.s:28,57`, `asm/exceptAARCH64.s:21,50`. This is correct
  only if x28 never changes for the lifetime of a thread and no compiler /
  JIT-generated code allocates it. `-ffixed-x28` gives the former for all C
  and C++ objects; JIT/backend reservation gives the latter.
* Host CPU count and `Fs->num` are distinct concepts. `c/multic.c` uses
  `core_num` / `cores[c]` for host threads; HolyC `Gs->num` is a *logical*
  core index (`Src/FULL_PACKAGE.HC:209-232`). Neither is derived from x28;
  x28 points at `__fsgs`, never at a core id. Keep it that way.
* AAPCS64 reserves **x18** as the platform register on Darwin; Linux AAPCS64
  does not reserve x18. We reserve **x28** for Aiwnios TLS on both, so the
  Apple case needs no TLS change but does need `CallConv::AppleAarch64`
  and CLANG `__APPLE__` handling. Target for this port is aarch64-*linux*;
  Darwin stays deferred (`MIR.md:139`).

### Calling convention / ABI decisions

* Current unified ABI is SysV/Win64-specific:
  `c/backend.c:30-41` (`AIWN_MAX_INT_REG_ARGS` 6 or 4,
  `AIWN_MAX_FP_REG_ARGS` 8 or 4), `cranelift_backend/src/lib.rs:548-560`
  (`MAX_XMM_ARGS` + `check_target_abi` asserting `SystemV` or
  `WindowsFastcall`), `lib.rs:989-1011` (`emit_ax_override` writes
  AL=vector count, AH=HolyC argc), `lib.rs:3549-3577` (varargs call path).
* AAPCS64 requires x0-x7 for integer, v0-v7 for FP/HFA, returns x0/v0,
  16-byte SP alignment at public interfaces, and a GP+FP register save area
  for variadic calls. MIR's aarch64 generator already models plain AAPCS64
  (`vendor/mir/mir-aarch64.h:69-99` HFA rules, upstream
  `mir-gen-aarch64.c:235-520` call lowering). Our layered ABI decisions must
  be parameterized, not copied: F64 stays in FP registers only; results are
  published in v0 **and** x0 where TempleOS dual publication is required;
  AL/AH is *not* an AAPCS64 concept and must be replaced with an AAPCS64
  variadic call sequence (or restricted to HolyC-to-HolyC private calls).
* `asm/ffi_call_tos_aarch64.s`, `asm/miscTOSaarch64.s` and
  `c/cl_bridge.c:604-819` are x86/AArch64-mixed: the `.s` files use AAPCS64
  register names but the C hand-emitted FFI thunk emits **x86-64 opcodes**
  (`0x55`, `0xe8`, `0xc3`, SysV rdi/rsi/rdx stores). The thunk must be
  rewritten for AAPCS64 (stp/ldp frame, str x0-x7 into `int64_t[]`, `blr`
  to `CL_FFI_Dispatch(fptr,nargs,args)` in x0/x1/x2, x29 backchain for
  `Caller()`). `CL_AddShortRef` (`c/cl_bridge.c:586-588`) patches an
  `int32_t` word; on aarch64 that word is a BL/B imm26 instruction, not an
  x86 disp32, so its patcher needs an arch switch.
* AOT patching: `c/loader.c:17-49` (IET_* types), `c/loader.c:525-546`,
  `Src/CMain.HC:19,345-387`. `IC_SHORT_ADDR` is documented in
  `c/aiwn_lexparser.h:332` as "Like a IC_RELOC, but the jump is an AARCH64
  short jump"; the writer currently emits x86 E8 rel32
  (`c/cl_bridge.c:704,807`). HolyC's AOT writer already branches on
  `TARGET_AARCH64` (`Src/CMain.HC:242-245,407-412`), so code-object ABI
  tagging and short-branch emission need matching C-side switches.

### Register variables / inline asm

* `c/backend.c:27-28` encodes `reg R15` as `-1001` and `reg Rn` as
  `-2000-n`; `c/backend.c:714-720` hard-codes MIR's x86 hard-register names
  (`rax`..`r15`); `c/backend.c:2142-2170` creates one MIR global func reg and
  one shadow stack slot per physical GPR. On aarch64 the names must be
  `r0`..`r30`/`v0`..`v31` (`vendor/mir/mir-aarch64.h:12-31`), x28 must be
  excluded (and x29/x30/sp/zr too), and physical F regs use `v<n>`.
* `vendor/mir/mir-x86_64.h:40-74` has AIWN's relocatable temp selection and
  `aiwn_tieable_temp_p`; `vendor/mir/mir-aarch64.h:36-52` is the stub version
  (`TEMP_INT_HARD_REG1=R9`, `2=R10`, `aiwn_tieable_temp_p` returns FALSE).
  Explicit `reg R9`/`R10` and pin relocations need the aarch64 equivalent.
* Inline asm / custom insns exist **only** in the x86_64 generator:
  `MIR_AIWN_BITCAST/SEG_LOAD/RAW_BYTES/BLOB_REF/DNEG/DSQRT/SET_XMM0/
  ATOMIC_BIT/ATOMIC_RMW/MEM{CPY,SET,CMP}_SMALL` patterns and emitters live in
  `vendor/mir/mir-gen-x86_64.c:1696-1710,3329-3345,3447-3600+`.
  `vendor/mir/mir-gen-aarch64.c` has none of them. `c/backend.c` emits those
  insns unconditionally, so an aarch64 build would fail at MIR generation —
  each needs an AArch64 encoding (or a AAPCS64-conforming call-to-helper
  fallback where a raw encoding is not appropriate).
* `MIR_aiwn_seg_load` (`c/backend.c:2463-2475`,
  `vendor/mir/mir.cc:2657`) must become `[x28, off]` on aarch64, not a
  `%gs:` prefix.
* `IC_RAW_BYTES` JIT path (`c/backend.c:3738-3759`) uses an x86-specific
  blob header; AOT prologue/epilogue bytes at `c/backend.c:3763-3766` are
  `push rbp; movq xmm0,rbp` / `pop rbp; ret`. Need AArch64 equivalents with
  x29 backchain.

### Cranelift

* `cranelift_backend/src/lib.rs:548-560` asserts the default callconv;
  `lib.rs:1858-1947` selects the ISA, pin mask and settings. The vendored
  fork has indexed pinned regs only on x64
  (`vendor/cranelift-codegen/src/isa/x64/lower.isle:4617-4650`);
  aarch64 has `enable_pinned_reg` but a fixed x21
  (`vendor/cranelift-codegen/src/isa/aarch64/inst/regs.rs:17,93-95`) and
  **no** `get_pinned_reg_n`/`set_pinned_reg_n`/`asm_bytes` lowering. These
  must be added to the fork's aarch64 ISLE + machine inst/emit layers.
* `lib.rs:1531-1557` emits x86 `mov r15,gs:[off]` bytes for Fs/Gs; on
  aarch64 this becomes a load from `[x28,#off]` (literal encodings bounded;
  large offsets via scratch + `ldr`), preserving the pinned shadow slot.
* `lib.rs:989-1011` `mov eax,imm32` AX override becomes an AAPCS64 varargs
  sequence; `MAX_XMM_ARGS` becomes a per-arch constant.
* `lib.rs:1571-1590` `E8 rel32` direct calls: aarch64 uses `BL imm26`
  (±128 MiB) with its own relocation kind; AOT short-ref patching must follow.
* `lib.rs:4041-4230` finalizes relocs; fork's `Context::finalize_relocs`
  must handle AArch64 reloc kinds (page/pageoff, call26, etc.).
* `Cargo.toml` keeps cranelift 0.137.3 and the local `[patch.crates-io]`;
  never bump versions. Cargo cross target `aarch64-unknown-linux-gnu` with
  `AIWN_RUST_TARGET` set by the toolchain file.

### HolyC side

* `Src/FULL_PACKAGE.HC:194-197` includes `UAsmARM64.HC`/`AsmARM64.HC` under
  `TARGET_AARCH64`; `Src/CMain.HC:242-245,407-412` already emits the ARM
  binary signature. `c/main.c:1760-1768` already defines `TARGET_AARCH64`
  and `HOST_ABI='SysV'` for the bootstrap. Most HolyC hooks exist.
* `Src/AIWNIOS_CodeGen.HC:75-82` maps var regs to x19..x27 / v8..v15 —
  **x28 is correctly excluded**; keep that mapping and make the C/Rust sides
  agree. `Src/AIWNIOS_CodeGen.HC:580,781`, `Src/KernelA.HH:1886,3211,4069,7010`,
  `Src/KDbg.HC`, `Src/ADbg.HC:3-4` are existing aarch64 hooks to preserve.

## 1. Design: one arch abstraction, not scattered ifdefs

Introduce a single arch source of truth with three thin views:

1. **CMake** — `cmake/toolchains/aarch64-linux-gnu.cmake` (system name Linux,
   processor `aarch64`, C/C++/ASM compilers `aarch64-linux-gnu-{gcc,g++}` with
   `-ffixed-x28` in `CMAKE_C_FLAGS`/`CMAKE_CXX_FLAGS`/ASM flags,
   `CMAKE_FIND_ROOT_PATH=/usr/aarch64-linux-gnu`, `CMAKE_TRY_COMPILE_TARGET_TYPE
   STATIC_LIBRARY`, `AIWN_RUST_TARGET=aarch64-unknown-linux-gnu`,
   `AIWN_SKIP_BOOTSTRAP=ON` for the first compile-only stage).
   Replace the `FATAL_ERROR("kys")` at `CMakeLists.txt:141-153` with a lookup
   over `ARCH`: both `x86_64` and `arm64` link `SDL2::SDL2` on ELF. Add
   `AIWN_ARCH` to `c/generated.h.in` (`AIWN_ARCH_X86_64=1` or
   `AIWN_ARCH_AARCH64=1`) so C code never has to re-detect via `__aarch64__`.
2. **C/C++ header** — new `c/aiwn_arch.h`, generated.h-backed, exposing:
   `AIWN_ARCH_*`, `AIWN_PINNED_GPR` (15 vs 28), `AIWN_TLS_OFF_FS/GS`,
   `AIWN_INT_ARG_REGS`, `AIWN_FP_ARG_REGS`, `AIWN_VARARG_KIND`,
   `AIWN_HARD_REG_NAMES[]`, `AIWN_MAX_REG_VAR`, `AIWN_AOT_CALL_OPCODE`,
   `AIWN_ASM_PROLOGUE/EPILOGUE`, `AIWN_CODE_ALIGN`.
   Every file listed below includes it and stops open-coding arch branches.
3. **Rust** — `cranelift_backend/src/arch.rs` with
   `#[cfg(target_arch="aarch64")]` / `#[cfg(target_arch="x86_64")]` constants
   and `check_target_abi()`; no runtime arch branching.

Known files needing a switch (checked, not speculative):
`CMakeLists.txt`, `c/CMakeLists.txt`, `asm/CMakeLists.txt`,
`cmake/toolchains/aarch64-linux-gnu.cmake`, `c/generated.h.in`,
`c/aiwn_arch.h` (new), `c/aiwn_asm.h`, `c/backend.c`, `c/cl_bridge.c`,
`c/cl_bridge.h`, `c/loader.c`, `c/multic.c`, `c/main.c`, `c/mem.c`,
`c/dbg.c`, `c/windows.c`, `c/sound.c`, `c/aiwn_lexparser.h`,
`cranelift_backend/src/lib.rs`, `cranelift_backend/src/arch.rs` (new),
`vendor/cranelift-codegen/src/isa/aarch64/*`,
`vendor/cranelift-codegen/src/isa/aarch64/lower.isle`,
`vendor/mir/mir-aarch64.h`, `vendor/mir/mir-gen-aarch64.c`,
`vendor/mir/mir-aarch64.c`, `Src/AIWNIOS_CodeGen.HC` (verify only).

## 2. Implementation phases (one focused, verified commit each)

### P1 — CMake / cross build plumbing
* Add the aarch64 toolchain file; wire `generated.h` arch macros; accept
  `arm64` in the root and `c/` CMake; always compile `cl_bridge.c`; add the
  `-ffixed-x28` flag to **all** C/C++ targets on aarch64 (not just aiwnios).
* Add `tests/toolchain/README` with the exact cross/GCC/QEMU/SDL2 command
  lines and bounded timeouts.
* Gate: `cmake -S . -B /tmp/opencode/aarch64-port/build-a64 ...` configures
  successfully and `cmake --build ... --target aiwnios` links (bootstrap
  disabled). Cross `file` reports ELF 64-bit ARM aarch64.

### P2 — AAPCS64 ABI, TLS, x28 reservation
* `c/aiwn_arch.h` and the Rust `arch.rs` constants; FFI thunk in
  `c/cl_bridge.c` rewritten for AAPCS64; `CL_AddShortRef` arch switch;
  `-ffixed-x28` verified on every object (`readelf` symbol check);
  MIR/Cranelift regalloc exclusions for x28 (and x29/x30/sp/zr).
* Gate: a tiny cross-compiled C probe prints `x28 == &__fsgs`; qemu run of
  `-c` on a trivial `.HC` works with `QEMU_LD_PREFIX=/usr/aarch64-linux-gnu`.

### P3 — MIR aarch64 backend
* `c/backend.c`: arch-parameterized reg names, pinned setup, varargs, TLS,
  raw-bytes/AOT blobs, `MIR_aiwn_seg_load`.
* `vendor/mir/mir-aarch64.h`: AIWN temp relocation/tie hooks, x28/fixed reg
  exclusion.
* `vendor/mir/mir-gen-aarch64.c`: all AIWN custom insn patterns/emitters —
  bitcast (FMOV), DNEG (FNEG), DSQRT (FSQRT), SET_XMM0 (FMOV v0), SEG_LOAD
  (LDR [x28,#off]), BLOB_REF (ADRP+ADD), RAW_BYTES, ATOMIC_BIT/RMW
  (LDAXR/STLXR loops), small memcpy/memset/memcmp (LDP/STP + tails), and
  code-sink/reloc-site reporting parity with x86_64.
* Gate: `env AIWN_VERIFY_CODE=1 qemu-aarch64 ... ./aiwnios -b` twice, zero
  verifier errors, `Errs:0 Warns:1714` both times; `./aiwnios -c` smoke.

### P4 — Cranelift aarch64 backend
* `CallConv::AArch64SystemV` on Linux (`AppleAarch64` only under `__APPLE__`),
  fixed x21 pin + x28 TLS reservation, AAPCS64 varargs, BL rel32-style
  short calls, AArch64 Fs/Gs load, asm_bytes lowering.
* Fork additions: aarch64 ISLE rules for indexed pinned regs and raw asm
  bytes (+ RAX clobber analogue), machine-inst emission and verifier support,
  function alignment 16, relocation finalization for AArch64 relocs.
* Gate: same two bootstraps with `-DAIWN_BACKEND=CRANELIFT` and
  `AIWN_VERIFY_CODE=1`, zero verifier errors; compare JIT outputs with MIR.

### P5 — Verification, GUI, documentation
* Cross-run harness (`tests/run_cross.sh`): qemu-aarch64 with `-L` sysroot,
  bounded `timeout` (document slower qemu numbers; never unbounded), compare
  aarch64 output against native x86_64 output of the *same* worktree for the
  31 `tests/t/*.HC` files, with the known `Caller()` backchain difference
  isolated and reported, not hidden.
* All 18 `tests/check_*.sh` adapted/skipped only where the feature is
  inherently x86-only (e.g. `check_x64_ops.sh`) — each skip documented with
  file:line evidence and an equivalent aarch64 probe added instead.
* Headless GUI under `Xvfb :99` with `SDL_VIDEODRIVER=x11`, only if SDL2 can
  be cross-built with X11 support; otherwise state clearly that GUI is
  unverified and why. Never `DISPLAY=:0`.
* Update `MIR_BACKEND_STATUS.md` / `CRANELIFT.md` / `AGENTS.md` with the
  aarch64 results, exact commands, and any remaining divergences.

## 3. Correctness gates (no shortcuts)

| Gate | Native baseline | AArch64 target |
|---|---|---|
| Bootstrap MIR (twice) | `Errs:0 Warns:1714` | same, under qemu, bounded |
| Bootstrap CRANELIFT (twice) | same | same |
| `AIWN_VERIFY_CODE=1` | 0 verifier errors | 0 verifier errors |
| `tests/run.sh` | pass=30 fail=1 (known backchain) | same diff vs native aarch64 run |
| `tests/check_*.sh` (18) | all pass | all applicable pass; documented x86-only skips |
| GUI | Xvfb :99, logo renders | Xvfb :99 if SDL2 cross-build works |
| TLS | — | x28 == &__fsgs, no JIT/backend writes x28 |

## 4. Risk register / what would block a phase

* **No aarch64 SDL2** → use an SDL2 shim for compile-only stages and report
  GUI as blocked; do not fake a GUI result.
* **qemu-user slowness** → keep explicit `timeout` values, log sizes bounded
  via `head`/`tail`; report wall times honestly.
* **Cranelift aarch64 fork gaps** → pinned reg is x21 (fork must add indexed
  access), raw asm lowering absent; implement in the fork, not in `lib.rs`
  byte patches (AGENTS.md forbids post-link patching).
* **HolyC inline assembler bytes** are x86 encodings for many `AsmX64.HC`
  paths; under `TARGET_AARCH64` HolyC includes `AsmARM64.HC` instead, so
  generated raw bytes must be aarch64 from that point on; verify with
  `check_asm*.sh` equivalents.
* **AOT binary signature** `'ARM'` (`Src/CMain.HC:407-409`) and loader ABI
  checks must agree before any AOT test is trusted.

No implementation code is included in this commit.
