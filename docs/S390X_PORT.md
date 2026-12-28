# Linux-on-Z (`s390x`) Port Architecture & Notes

This document describes the 64-bit big-endian Linux-on-Z (`s390x`, `z10` baseline with runtime `z196`/`z13`/`z14`/`z15`/`z16` feature probing) port of AIR (`vendor/air`) and Aiwnios.

## 1. z/Architecture ELF ABI & Register Assignment

`vendor/air/include/air/s390x_layout.h` and `asm/swapctxS390X.s` implement the standard 64-bit Linux s390x ELF ABI:

| Role | Registers / Layout | Notes |
|---|---|---|
| Integer args | `r2..r6` (5 regs), then `[sp + 160..]` | `r6` is **both** arg 4 and callee-saved; saved by `stmg r6,r15,48(sp)` in prologue. |
| FP args | `f0, f2, f4, f6`, then stack slots | `f1, f3, f5, f7` are caller-saved. |
| Return values | `r2` (int / ptr), `f0` (f64 / f32) | C-import FFI thunks dual-publish `r2` into `f0` via `ldgr`. |
| Callee-saved | `r6..r13`, `f8..f15` | `AIWNIOS_getcontext`/`setcontext` preserve `r14, r15, r11, r6..r10, r12..r13, f8..f15`. |
| Frame & SP | `r15` (SP), `r11` (FP), `r14` (LR) | Mandatory 160-byte outgoing register save area `[0..160)` at `sp`; `[sp+0] = caller_sp` backchain; saved `r14` at `112(caller_sp)`. |
| AIR SSA pools | `r7..r10` (GPR), `f1, f3` (FPR) | Disjoint from ABI args (`r2..r6`), scratch (`r0, r1, r12, r13`; `f5, f7`), and frame regs. |
| Scratch / pair | `r1` (addr tmp), `r12:r13` (even/odd pair) | Used directly by `mlgr`, `dsgr`, `dlgr`, and short-lived SSA lowering. |
| Frameless leaf scratch | `r4, r5` | Leaves `r6..r13` untouched when `s390x_can_omit_frame` applies. |
| TLS (`Fs` / `Gs`) | Access registers `a0:a1` | `ear %r0,%a0; sllg %rX,%r0,32; ear %rX,%a1` + `_Thread_local` offset (`c/multic.c`). |

## 2. Relative Addressing & Relocations

- **Code & data refs**: 6-byte `larl`, `brcl`, and `brasl` encode a 32-bit signed halfword PC-relative displacement at byte offset `+2` (`diff_bytes >> 1`), covering `+/- 4 GiB`.
- **Even-alignment requirement of `larl`**: z/Architecture `larl` always zeroes bit 0 of the target address. `AIR_DATA_ADDR` rounds odd byte addends down to an even `AIR_RELOC_S390X_REL` addend and emits `lay` for the odd 1-byte fixup.
- **64-bit constants**: Full 64-bit immediates materialize via `iihf` + `iilf`, while 32-bit signed/unsigned ranges compact to `lghi`, `lgfi`, or `llilf`.
- **Subword atomics**: 1-byte and 2-byte `AIR_ATOMIC_RMW` and `AIR_ATOMIC_CAS` align down to a 4-byte word and compute the big-endian lane shift `((4 - width) - (addr & 3)) * 8` around `csy`. `AIR_BITOP` addresses byte-indexed bitstrings directly (`bit >> 3`, `1 << (bit & 7)`), matching C `Bt`/`LBts` in `c/aiwn_asm.h`.

## 2.5 Runtime ISA Probing & Modern z/Architecture Codegen (`z196`–`z16`)

Both the host binary and AOT baseline remain `z10`-safe so binaries boot on any 64-bit Linux-on-Z system, while `vendor/air/src/cpu.c` probes host facilities at runtime (`getauxval(AT_HWCAP)` + userspace `stfle`) and `c/backend/block_lower.inc` feeds `air_isa_features(AIWN_MARCH, air_cpu_features(), ...)` into JIT/AOT compilation:

| Generation / Flag | Probe Mechanism | AIR Feature Bit | Instructions / Passes Unlocked |
|---|---|---|---|
| `z10` (baseline) | Always | `0` | Classic 2-op ALU, branch-based select/setcc, scalar loops |
| `z196` / `zEC12` | `HWCAP_S390_STFLE` (`1<<2`) + `stfle` bit 45 | `AIR_FEATURE_S390_Z196` | Distinct-operand 3-op ALU (`AGRK`, `SGRK`, `NGRK`, `OGRK`, `XGRK`) and branchless `LOCGR` (`AIR_SELECT` & fused `ICMP+SELECT`) |
| `z13` (`LOC2`) | `stfle` bit 53 | `AIR_FEATURE_S390_LOC2` | Branchless `LOCGHI` for boolean materialization (`setcc`) |
| `z13` (`VX`) | `HWCAP_S390_VX` (`1<<11`) | `AIR_FEATURE_S390_VX` | 128-bit Vector Facility (`v16..v19` scratch regs; `VL`, `VST`, `VLREP`, `VN`, `VNC`, `VO`, `VX`, `VA`, `VS`, `VML`, `VMN`, `VMX`, `VMNL`, `VMXL`, `VESL`, `VESRL`, `VESRA`, `VFA`/`VFS`/`VFM`/`VFD`/`VFMA` f64) + **VPlan counted-loop autovectorization** via `air/simd.h` |
| `z14` (`VXE`) | `HWCAP_S390_VXE` (`1<<13`, gated on `VX`) | `AIR_FEATURE_S390_VXE` | Single-precision (`f32`) 128-bit vector arithmetic & `VFMASB` |
| `z15` / `z16` (`VXE2`) | `HWCAP_S390_VXRS_EXT2` (`1<<15`, gated on `VX`) | `AIR_FEATURE_S390_VXE2` | Vector Enhancements Facility 2 (`-march=z15` / `-march=z16`) |

Named `AIWN_MARCH` / `-march=` presets accepted by `air_isa_features()`: `native`, `z10`, `z196`, `zEC12`, `z13`, `z14`, `z15`, `z16`.

## 3. Transparent Little-Endian Sub-Word Windows

HolyC code frequently indexes integer scalars through the built-in sub-word union types in `Src/KernelA.HH` (`I16`/`U16`/`I32`/`U32`/`I64`/`U64`) such as `x.u8[0]`, `x.i16[1]`, or `p->u32[0]`, and narrows lvalues via casts such as `x(U8)` or `x(U32) = v`.

To keep HolyC source compatible on big-endian without altering `CHashTable`, `CMemUnused`, or `CHeapCtrl` data layouts:

1. **Union array windows (`.u8[k]`, `.i16[k]`, `.u32[k]`)**:
   - In `c/parser.c` (`#if AIWN_BIG_ENDIAN`) and `Src/AIWNIOS_PrsExp.HC` (`#ifdef TARGET_BIG_ENDIAN`), member indexing on `U16`/`I16`/`U32`/`I32`/`U64`/`I64` (width `W` in `{2,4,8}`, element width `E` in `{1,2,4}`, count `N = W / E`) rewrites element index `k` into `(N - 1) - k`.
   - Constant indices rewrite `k` at parse time (`IC_I64` / `IC_IMM_I64`); dynamic indices emit `(-k) + (N - 1)` before `IC_ARRAY_ACC` / `IC_ADD`+`IC_DEREF`.
   - Recursive chaining (e.g. `x.u32[0].u16[1].u8[0]`) composes naturally because each outer `IC_ARRAY_ACC` / `PrsMembers` resolves the sub-union class of width `E` before applying the next reversal.
2. **In-place integer lvalue narrowing (`x(U8)`, `x(U16)`, `x(U32)`)**:
   - `c/backend/block_lower.inc` shifts integer `AVK_LVALUE` `IC_TYPECAST` addresses by `+(W - E)` under `AIWN_BIG_ENDIAN` (preserving F64 bitcasts in place).
   - `Src/AIWNIOS_PrsExp.HC` preserves narrowing `IC_HOLYC_TYPECAST` nodes over `IC_DEREF` lvalues under `TARGET_BIG_ENDIAN` so the backend shift applies uniformly.
3. **Bit-packed graphics & pixel structs**:
   - `Src/KernelA.HH` reverses field order inside `CColorROPU16`, `CColorROPU32`, `CBGR24`, and `CBGR48` under `TARGET_BIG_ENDIAN`.
   - `Src/GrInitB.HC` replaces `Bt(&i, j)` on `I64` with `i & (1 << j)` under `TARGET_BIG_ENDIAN`.
   - `c/windows.c` uses host-endian `SDL_PIXELFORMAT_RGBA32` and big-endian `R<<24 | G<<16 | B<<8 | A` palette packing plus shift-based `GrPaletteColorSet` extraction under `AIWN_BIG_ENDIAN`.

## 4. Remaining Big-Endian Runtime Gates (Future Work)

Before full interactive self-hosting on an `s390x` hardware/VM sysroot, the following subsystem boundaries remain gated or require endianness-aware serialization:

- **RedSea / ISO9660 / FAT disk structures**: On-disk headers (`CMBRPrt`, `CFAT32Boot`, `CRedSeaBoot`, `CDirEntry`) are little-endian on media and need `EndianU16`/`EndianU32`/`EndianI64` swaps if mounting x86 disk images.
- **Audio & Sound (`c/sound.c` / `Src/Snd*`)**: SDL audio formats and `.SND`/waveform samples assume little-endian `S16`/`F32` PCM (`AUDIO_S16LSB` -> `AUDIO_S16SYS`).
- **Networking (`c/socket.c`)**: Socket address/port fields use `htons`/`htonl`, while HolyC packet buffers using raw integer casts should use explicit network-order helpers.
- **AOT binary portability (`c/loader.c`, `Src/CMain.HC`)**: `s390x` modules stamp `abi = "S390"` (`0x53333930`); `c/loader.c` rejects foreign `"S390"`/`"E2K"` images across endianness/ABI boundaries.

## 5. Cross-Build & `qemu-s390x` Verification Workflow

When `clang` (`--target=s390x-linux-gnu`), `ld.lld`, and `qemu-s390x` are installed on an x86-64 host (without requiring an s390x glibc sysroot for AIR tests):

```bash
# 1. Build AIR out-of-tree and execute live JIT-emitted s390x code under qemu-s390x:
cmake -S vendor/air -B /tmp/build-air-s390x -G Ninja
cmake --build /tmp/build-air-s390x
ctest --test-dir /tmp/build-air-s390x -V -R "air_s390x|air_api|air_text_api|air_full_text|air_switch|air_narrow"

# 2. Verify s390x runtime assembly & encoding:
clang --target=s390x-linux-gnu -march=z10 -x assembler-with-cpp -c asm/swapctxS390X.s -o /tmp/swapctxS390X.o
llvm-objdump -d /tmp/swapctxS390X.o

# 3. Verify runtime ISA probing + z196/z13/z14 VX/VXE + VPlan autovectorization across QEMU CPU models:
#    (using s390x-linux-gnu-gcc or Bootlin s390x-z13-glibc-bleeding-edge-toolchain)
qemu-s390x -cpu max,vx=off /path/to/test_air_isa_ext                # z196 + LOC2 only
qemu-s390x -cpu max,vxeh=off,vxeh2=off /path/to/test_air_isa_ext    # z13: + VX + VPlan autovec
qemu-s390x -cpu max /path/to/test_air_isa_ext                       # z15/z16: + VXE + VXE2
```

CI builds and tests the Aiwnios runtime once in an s390x container (and runs `tests/check_s390x.sh --gating-only` on the host); AIR's own multi-arch ISA matrix (`vendor/air/.github/workflows/air-isa-ext.yml`) independently verifies `test_air_isa_ext` across all three `qemu-s390x` CPU tiers.
