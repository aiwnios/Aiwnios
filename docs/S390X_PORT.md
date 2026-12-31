# Linux-on-Z (`s390x`) Port Architecture & Notes

This document describes the 64-bit big-endian Linux-on-Z (`s390x`, `z10` baseline with runtime `z196`/`z13`/`z14`/`z15`/`z16`/`z17` feature probing and IBM z15–z17 hardware accelerator integration) port of AIR (`vendor/air`) and Aiwnios.

## 1. z/Architecture ELF ABI & Register Assignment

`vendor/air/include/air/s390x_layout.h` and `asm/swapctxS390X.s` implement the standard 64-bit Linux s390x ELF ABI:

| Role | Registers / Layout | Notes |
|---|---|---|
| Integer args | `r2..r6` (5 regs), then `[sp + 160..]` | `r6` is **both** arg 4 and callee-saved; saved by `stmg r6,r15,48(sp)` in prologue. |
| FP args | `f0, f2, f4, f6`, then stack slots | `f1, f3, f5, f7` are caller-saved. |
| Return values | `r2` (int / ptr), `f0` (f64 / f32) | C-import FFI thunks dual-publish `r2` into `f0` via `ldgr`. |
| Callee-saved | `r6..r13`, `f8..f15` | `AIWNIOS_getcontext`/`setcontext` preserve `r14, r15, r11, r6..r10, r12..r13, f8..f15`. |
| Frame & SP | `r15` (SP), `r11` (FP), `r14` (LR) | Mandatory 160-byte outgoing register save area `[0..160)` at `sp`; `[sp+0] = caller_sp` backchain; saved `r14` at `112(caller_sp)`. |
| AIR SSA pools | 9 GPRs (`r7..r10` cross-call + `r6,r4,r5,r3,r2` pre-barrier), 6 FPRs (`f1,f3` call-local + `f2,f4,f6,f0` pre-barrier) | Zero save/restore overhead; shrinks `Mat4x4MulXYZ` frame `608B -> 288B` with zero inner spills. |
| Scratch / pair | `r1` (addr tmp), `r12:r13` (even/odd pair) | Used directly by `mlgr`, `dsgr`, `dlgr`, and short-lived SSA lowering. |
| Frameless leaf scratch | `r4, r5` | Leaves `r6..r13` untouched when `s390x_can_omit_frame` applies. |
| TLS (`Fs` / `Gs`) | Access registers `a2:a3` (`Fs`), `a4:a5` (`Gs`) | `SetHolyFs`/`SetHolyGs` mirror into user ARs `a2:a3`/`a4:a5`; `AIR_SEG_LOAD(imm=0)` reads `ear`+`sllg 32`+`ear` with **zero memory loads** (standard `a0:a1` + offset retained for `imm!=0`). |

## 2. Relative Addressing & Relocations

- **Code & data refs**: 6-byte `larl`, `brcl`, and `brasl` encode a 32-bit signed halfword PC-relative displacement at byte offset `+2` (`diff_bytes >> 1`), covering `+/- 4 GiB`.
- **Even-alignment requirement of `larl`**: z/Architecture `larl` always zeroes bit 0 of the target address. `AIR_DATA_ADDR` rounds odd byte addends down to an even `AIR_RELOC_S390X_REL` addend and emits `lay` for the odd 1-byte fixup.
- **64-bit constants**: Full 64-bit immediates materialize via `iihf` + `iilf`, while 32-bit signed/unsigned ranges compact to `lghi`, `lgfi`, or `llilf`.
- **Subword atomics**: 1-byte and 2-byte `AIR_ATOMIC_RMW` and `AIR_ATOMIC_CAS` align down to a 4-byte word and compute the big-endian lane shift `((4 - width) - (addr & 3)) * 8` around `csy`. `AIR_BITOP` addresses byte-indexed bitstrings directly (`bit >> 3`, `1 << (bit & 7)`), matching C `Bt`/`LBts` in `c/aiwn_asm.h`.

## 2.5 Runtime ISA Probing & Modern z/Architecture Codegen (`z196`–`z17`)

Both the host binary and AOT baseline remain `z10`-safe when cross-compiling, while native s390x CMake builds pass `-march=native` (`arch15` on IBM z17) and `vendor/air/src/cpu.c` probes host facilities at runtime (`getauxval(AT_HWCAP)` + userspace `stfle`), feeding `air_isa_features(AIWN_MARCH, air_cpu_features(), ...)` into JIT/AOT compilation:

| Generation / Flag | Probe Mechanism | AIR Feature Bit | Instructions / Passes Unlocked |
|---|---|---|---|
| `z10` (baseline) | Always | `0` | Classic 2-op ALU, `SRST` (`AIR_STRLEN`/`AIR_MEMCHR`), `MVC`/`XC`/`CLC`, scalar loops |
| `z196` / `zEC12` | `HWCAP_S390_STFLE` (`1<<2`) + `stfle` bit 45 | `AIR_FEATURE_S390_Z196` | Distinct-operand 3-op ALU (`AGRK`, `SGRK`, `NGRK`, `OGRK`, `XGRK`) and branchless `LOCGR` (`AIR_SELECT` & fused `ICMP+SELECT`) |
| `z13` (`LOC2`) | `stfle` bit 53 | `AIR_FEATURE_S390_LOC2` | Branchless `LOCGHI` for boolean materialization (`setcc`) |
| `z13` (`VX`) | `HWCAP_S390_VX` (`1<<11`) | `AIR_FEATURE_S390_VX` | 128-bit Vector Facility (`v16..v19` scratch regs; `VL`, `VST`, `VLREP`, `VN`/`VO`/`VX`/`VA`/`VS`/`VML`/`VMN`/`VMX`, `VFA`/`VFS`/`VFM`/`VFD`/`VFMA` f64), page-safe 16B SIMD `AIR_STRLEN` (`VLBB`+`LCBB`+`VFENEZB`+`VLGVB`), + **VPlan counted-loop autovectorization** via `air/simd.h` |
| `z14` (`VXE`) | `HWCAP_S390_VXE` (`1<<13`, gated on `VX`) | `AIR_FEATURE_S390_VXE` | Single-precision (`f32`) 128-bit vector arithmetic & `VFMASB` |
| `z15` / `z16` (`VXE2`) | `HWCAP_S390_VXRS_EXT2` (`1<<15`, gated on `VX`) | `AIR_FEATURE_S390_VXE2` | Vector Enhancements Facility 2 (`VSTRS` hardware SIMD substring search, `-march=z15` / `-march=z16`) |
| `z17` (`VEF3` / `arch15`) | `stfle` bit 198 (gated on `VX`) | `AIR_FEATURE_S390_VEF3` | Vector Enhancements Facility 3: 2×64-bit integer vector multiply (`VMLG`), 3-input arbitrary boolean LUT (`VEVAL` `0xE788`), `-march=z17` / `-march=arch15` |

Named `AIWN_MARCH` / `-march=` presets accepted by `air_isa_features()`: `native`, `z10`, `z196`, `zEC12`, `z13`, `z14`, `z15`, `z16`, `z17`, `arch15`.

## 2.6 Transparent Compiler-Lowered Hardware Acceleration (`c/backend/bridge.inc`, `block_lower.inc`, `c/platform/hw_accel.inc`, `c/cque.c`)

Standard pure-HolyC functions (`DolNet/Crypto.HC`, `DolNet/MlKem.HC`, `Src/CQue.HC`, `Src/QSort.HC`, `Src/GrDC.HC`, `Src/GrMath.HC`, `Src/KMisc.HC`) stay 100% arch-agnostic with **zero `HwCaps()` checks in HolyC**; the compiler lowering layer transparently dispatches them at JIT time to **x86-64** (runtime CPUID-gated SHA-NI + AES-NI/PCLMULQDQ) or **IBM z15–z17** silicon accelerators (zero-malloc `_Thread_local` buffers, weak `libzdnn`, portable fallbacks):

| Accelerator / Facility | Opcode / Subfunction | Transparent HolyC Target / API | Measured Live on IBM z17 (`9175`, 5.508 GHz) |
|---|---|---|---|
| **Telum II NNPA** (`stfle` 165) | `NNPA` (`0xB93B`) via weak `libzdnn` + `s390x_nnpa()` in AIR | `NNPAQuery`, `NNPAMatMulF32`, `NNPAMatMulF64`, `NNPAAddF32`, `NNPAReluF32`, `NNPAGeluF32`, `NNPASoftmaxF32` | `NNPAMatMulF32(512x512)`: **`1.51 TFLOPS`** (`0.18 ms`); `NNPAMatMulF64(256x256)`: **`340.5 GFLOPS`** (`828.7x` vs CPU, `VLEDB`/`VLDEB` vector `f64<->f32`) |
| **CPACF PRNO-TRNG** (`stfle` 57) | `PRNO` (`0xB93C`, fn 114) | `CSPRNG()` (`aiwn_csprng_fill_os`) | Hardware true-random entropy, zero syscalls |
| **CPACF KLMD SHA-2 & SHA-3/SHAKE** | `KLMD` (`0xB93F`, fn 2/3/33/35/36/37) + x86-64 SHA-NI | `Sha256`, `Sha512`, `Sha3_256`, `Sha3_512`, `Shake256` (`DolNet/Crypto.HC` & `DolNet/MlKem.HC`) | **`4.21 GB/s`** SHA-256; SHA3-256/512 & SHAKE256 bit-exact for ML-KEM-768 |
| **CPACF KMAC HMAC-SHA-2** (`MSA11`) | `KMAC` (`0xB91E`, fn 113/114/115) | `HmacSha256` (`DolNet/Crypto.HC`), `HwHmacSha2` | Single-instruction RFC 4231 HMAC-SHA-256/384/512 |
| **CPACF KMA AES-GCM** (`MSA8`) | `KMA` (`0xB929`, fn 18/20) + x86-64 AES-NI/PCLMULQDQ | `Aes128GcmEncrypt`, `Aes128GcmDecrypt` (`DolNet/Crypto.HC` TLS 1.3 & QUIC) | **`13.48 GB/s`** AES-128/256-GCM (NIST vectors bit-exact) |
| **CPACF PCC X25519 & KDSA Ed25519** (`MSA9`) | `PCC` (`0xB92C`, fn 80) + `KDSA` (`0xB93A`, fn 32/40) | `X25519`, `Ed25519Sign` (`DolNet/Crypto.HC`), `HwEd25519Verify` | Single-instruction RFC 7748 X25519 & RFC 8032 Ed25519 sign/verify |
| **Integrated Deflate (`DFLTCC`)** (`stfle` 151) | `DFLTCC` (`0xB939`, fn 2/4) | `HwDeflate`, `HwInflate` (RFC 1951 streams, zlib-compatible) | **`16.43 GB/s`** deflate, **`17.38 GB/s`** inflate |
| **Integrated Sort (`SORTL`)** (`stfle` 150) | `SORTL-SFLR` (`0xB938`, fn 1, `NIS=128`, `MM=0` + `MM=1`) | `QSortI64` (`&CmpI64*`/`&CmpU64*`/`&ProfCompare`), `HwSortU64`/`I64`/`Pairs` | **`44.8M elem/s`** (`2.23 ms` for 100k `I64` via `QSortI64`), **`39.0M elem/s`** on 1M `U64` (`4.9x` glibc `qsort`) |
| **Lock-Free Queues (`PLO`)** | `PLO` (`0xEE`, fn 13 `CSSG` & fn 17 `CSDSG`) | `QueIns`, `QueRem` (directly in `c/cque.c` + compiler-lowered from `Src/CQue.HC`), `HwPloCasDoubleStore` | Hardware atomic multi-pointer circular queue updates (8B-aligned fast path, unaligned fallback) |
| **Tournament Tree (`UPT`) & Bitstrings** | `UPT` (`0x0102`), `POPCNT`, `VSTRS` (`0xE78B`), `VEVAL` (`0xE788`) | `QSortI64` (`UPT` 16-way merge on z10–z14), `BCnt`, `HwBitCount`, `StrMatch`, `HwEval3`, `Mat4x4MulXYZ`, `Mat4x4MulMat4x4Equ` | Hardware `UPT` 16-way tournament merge, 1-insn `BCnt`, `VSTRS`-backed `StrMatch`/`StrFind`, native FMA/SIMD 4×4 transforms |
| **Move Page (`MVPG`), `LPDG`, `STCKF`, `BPP`, `PFD`, `NIAI`, `LMG`/`VLM`** | `MVPG`, `LPDG`, `STCKF`, `BPP`, `PFD`/`PFDRL`, `NIAI`, `LMG`/`STMG`, `LPQ`/`STPQ`, `VLM`/`VSTM` | `HwMovePage`, `HwLoadPairDisjoint`, `HwTodClock`, AIR `s390x_layout.h` (`AIR_PREFETCH` -> `PFD`, VX `AIR_MEMCPY_SMALL` -> `VLM`/`VSTM`, coalesced `LMG`/`STMG`) | **`12.01 GB/s`** 4KB page move; atomic disjoint read; 244 ps TOD clock; BTB branch preload; branchless multi-vector copies & coalesced 2–4 reg loads/stores |
| **Linux `rseq` & `BEAR` Diagnostics** | glibc `<sys/rseq.h>` + `NT_S390_LAST_BREAK` (`0x306`) | `RseqArea`, `RseqCpuId`, `RseqNodeId`, `RseqMmCid`, `c/platform/dbg_unix.inc` | Zero-syscall CPU/NUMA/`mm_cid` across Linux arches; `BEAR` & `a2:a5` crash dumps |

Note: IBM deprecated Transactional Execution (`TBEGIN`/`TEND`) on z16/z17 silicon (always aborts with CC=1), so Aiwnios does not use hardware transactional lock elision on s390x.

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
3. **Bit-packed graphics, pixel structs & cross-endian `.Z` archives**:
   - `Src/KernelA.HH` reverses field order inside `CColorROPU16`, `CColorROPU32`, `CBGR24`, and `CBGR48` under `TARGET_BIG_ENDIAN`, and provides `LeU16`/`LeU32`/`LeI64` helpers.
   - `Src/Compress.HC` and all `CArcCompress` readers (`DskFile.HC`, `GrDC.HC`, `FULL_PACKAGE.HC`, `LineRep.HC`, `ADskB.HC`, `Diff.HC`) serialize `compressed_size`/`expanded_size` as little-endian on disk so x86-64 `.Z` archives decompress natively on big-endian s390x.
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
