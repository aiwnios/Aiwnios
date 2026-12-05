# OpenBSD / NetBSD amd64 port status (worktree `/tmp/opencode/bsdports`, HEAD `f1ce645`)

Goal: make **OpenBSD/amd64** and **NetBSD/amd64** first-class targets of the
C/C++ runtime and build system.  Both platforms enforce W^X, so the runtime's
dual RX/RW code mapping is the central contract; Cranelift cannot honour it and
is explicitly rejected at configure time.  MIR is the only backend there.

No changes were made to `/home/user/AIWN`.  All commits stay in this worktree.

## 1. What changed

### 1.1 One OS/arch switch

* `cmake/toolchains/openbsd-amd64.cmake`, `cmake/toolchains/netbsd-amd64.cmake`
  (new): clang `--target=x86_64-unknown-{openbsd,netbsd}`, optional
  `AIWN_BSD_SYSROOT`, `CMAKE_SYSTEM_NAME` set to the BSD, no bootstrap on the
  cross host, LTO off by default.  Both leave `AIWN_BACKEND` alone so an
  explicit CRANELIFT request is still an error.
* `CMakeLists.txt`: `AIWN_OS` cache switch (`NATIVE|OPENBSD|NETBSD`), derived
  from `CMAKE_SYSTEM_NAME` unless overridden; writes `AIWN_OS_OPENBSD` /
  `AIWN_OS_NETBSD` into `c/generated.h`.  `libnuma` is now linked only on
  Linux/x86_64 and `libdl` is not linked on OpenBSD (dlopen is in libc there).
* `c/aiwn_arch.h`: named capabilities `AIWN_OS_BSD_WX`,
  `AIWN_OS_HAS_PORT_IO`, `AIWN_CAP_TLS_FS_SEGMENT`, `AIWN_CAP_DUAL_CODE_MAP`
  (compiler-predefined `__OpenBSD__`/`__NetBSD__` are accepted as a fallback).
* W^X-related checks in `c/aiwn_mem.h`, `c/mem.c`, `c/loader.c`, `c/main.c`,
  `c/multic.c`, `c/dbg.c`, `vendor/mir/mir-gen-x86_64.c` now use those switches
  instead of open-coded `__OpenBSD__ + __NetBSD__ > 0`.
  System-header selection still uses the compiler's predefined macros (that is
  what those headers key off) — e.g. `<tib.h>`, `<sys/tls.h>`, `<machine/reg.h>`,
  `<sys/futex.h>`, `amd64_set_gsbase`.

### 1.2 W^X audit — every write/exec transition

| Site | Before | Now |
|---|---|---|
| `c/cl_bridge.c` `CL_FinalizeRelocEx` | JIT import `.address` was the EXEC pointer, so `SysSymImportsResolve` wrote into an RX page | `.address = MemGetWritePtr(e)`; `m->addr` / IET entries keep the EXEC spelling |
| `c/parser.c` `SysSymImportsResolve` | wrote through `imp->address` and invalidated I-cache on that address | write through `MemGetWritePtr`, invalidate `MemGetExecPtr` |
| `c/backend.c` `asm_resolve_reloc` | `CL_AotAsmRelocAdd` got the RW site while HolyC computes `site - machine_code` (EXEC) | publishes `MemGetExecPtr(site)`; zeroing remains on the RW alias; I-cache invalidate uses EXEC alias via `aiwn_flush_code()` |
| `c/backend.c` BLOB_REF patches | patched RW alias, no explicit I-cache maintenance | `aiwn_flush_code()` on both x86 disp32 and AArch64 ADR+ADD paths |
| `c/backend.c` MIR code sink / reserve | already used `CL_CodeWritePtr` + `MemGetExecPtr` — kept; see alignment fix below | unchanged, now genuinely 16-byte aligned on BSD |
| `c/loader.c` | the RISC-V branch patched RX words directly; I-cache invalidate named the patch pointer | all patches via `MemGetWritePtr`, invalidate via `MemGetExecPtr` |
| `Src/AIWNIOS_CodeGen.HC` | `misc->addr(U64*)[0] = Str2I64(...)` wrote directly into an EXEC address | `WriteProtectMemCpy(misc->addr, &tmpimm, 8)` |
| `c/mem.c`, `c/aiwn_mem.h` | BSD `CMemBlk` dual-map header made every allocation 8 mod 16 | added `int64_t _align_pad` so header+arena is 128 bytes: the MIR sink's alignment pad is 0 and `CL_Compile` can return the allocation base to `A_FREE` |
| `c/multic.c`, `c/dbg.c`, `c/main.c`, `asm/` | audited | syscalls (futex, `thrkill`, `_lwp_setprivate`, TIB, ucontext RIP/RBP), SysV FFI asm and `rbp` backchain are already faithful to stock; only OS switches and a bounds fix needed. Port I/O is disabled on both BSD targets as in stock. |

Notes on the AArch64-independent paths: the loader's RISC-V patcher,
`LoadPass3`, import slots and AOT asm relocation sites are now all
RW-write / EXEC-invalidate.  The AArch64 FFI thunk already emitted through
`CL_CodeWritePtr`; its cache flush now names the EXEC alias.

The alignment fix is a real bug found by the OpenBSD host-emulation run (see
§3): before it, the bootstrap died with `BadFree` in `__AIWNIOS_Free` because
`CL_Compile` returned `allocation_base + 8`.

### 1.3 Cranelift restriction

`CMakeLists.txt:178` (root) and `c/CMakeLists.txt` both call `message(FATAL_ERROR
...)` when `AIWN_OS_BSD_WX && AIWN_BACKEND=CRANELIFT`.  The root check runs
before `add_subdirectory(c)`, so no cargo rule, staticlib or link artifact is
created.  Documented in both toolchain files.

## 2. Verification — exact commands and output

Host: Linux x86_64, GCC 16.2.1 / Clang 23.1.5, CMake, qemu-user available.
**No BSD cross toolchain, BSD sysroot or BSD kernel is installed**, so a real
cross build/link and any BSD runtime execution were not possible.  Load average
during the final native gates was ~47 (other agents building in parallel), so
the bootstrap timeout was raised from the usual 10 s to 30 s; wall time is
reported, not hidden.

### 2.1 Native MIR stays green (final state)

```
$ cd /tmp/opencode/bsdports
$ cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
-- AIWN LTO: GCC plugin (GNU)
-- AIWN target OS: NATIVE (W^X dual mapping: OFF)
-- AIWN backend: MIR
-- Configuring done (1.1s)
$ cmake --build build -j$(nproc)
[100%] Built target aiwnios
Errs:0 Warns:1713 Code:4D5718 Size:592830
[100%] Built target HCRT2.BIN
[100%] Built target Registry.HC.Z

$ timeout 30 ./aiwnios -d -b     # twice
Errs:0 Warns:1713 Code:4D5718 Size:592830
Errs:0 Warns:1713 Code:4D5718 Size:592830

$ timeout 300 bash tests/run.sh | tail -1
=== pass=30 fail=1

$ env AIWN_VERIFY_CODE=1 timeout 30 ./aiwnios -d -b
Errs:0 Warns:1713 Code:4D5718 Size:592830
# 0 "MIR backend:" verification errors
```

`pass=30 fail=1` is the known/accepted `t02_f64` `Caller()` backchain
difference, unchanged from the documented baseline.

`tests/check_*.sh` (all 23 scripts) exit 0: 15 report PASS,
6 skip with the correct reason (5 AArch64-only, 1 mingw-only;
`check_inline_cranelift.sh` passes its other checks and skips only its
indirect-call counter on MIR), and `check_raw_bytes.sh` prints its count and
exits 0.  Representative lines:

```
check_asm.sh                     PASS: AsmBuf/DisasmBuf
check_asm_aot.sh                 PASS: AOT_ASM_LOAD_DONE
check_asm_aot_deref.sh           PASS: AOT_DEREF_DONE
check_asm_aot_sym.sh             PASS: AOT_ASM_SYM_LOAD_DONE
check_debug_info.sh              PASS: backtrace symbols resolved
check_inline_cranelift.sh        PASS: JIT inlines=76 / AOT inlines=63; SKIP: indirect-call counter (MIR backend)
check_regvar_physical.sh         PASS: reg R11 parameter loaded from argument
check_rel32.sh                   PASS: 7 named direct calls
check_x64_ops.sh                 === pass=17 fail=0
check_aot_aarch64.sh             SKIP: AArch64-only check
...
```

### 2.2 Cranelift is rejected on both BSD targets

```
$ cmake -S . -B build-obsd-cl -DAIWN_OS=OPENBSD -DAIWN_BACKEND=CRANELIFT
-- AIWN target OS: OPENBSD (W^X dual mapping: ON)
CMake Error at CMakeLists.txt:178 (message):
  AIWN_BACKEND=CRANELIFT is not supported on OPENBSD: OpenBSD/NetBSD enforce
  W^X and the runtime's dual RX/RW mapping is available only to the MIR
  backend.  Reconfigure with -DAIWN_BACKEND=MIR (the default on these
  targets).
configure-exit=1

$ cmake -S . -B build-nbsd-cl -DAIWN_OS=NETBSD -DAIWN_BACKEND=CRANELIFT
-- AIWN target OS: NETBSD (W^X dual mapping: ON)
CMake Error at CMakeLists.txt:178 (message):
  AIWN_BACKEND=CRANELIFT is not supported on NETBSD: ...
configure-exit=1

# same check through an actual BSD toolchain file:
$ cmake -S . -B /tmp/bsd-nbsd-cfg-cl \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/netbsd-amd64.cmake \
    -DAIWN_BACKEND=CRANELIFT -DSDL2_DIR=/usr/lib64/cmake/SDL2 -DAIWN_LTO=OFF
CMake Error at CMakeLists.txt:178 (message): ...
configure-exit=1
```

### 2.3 Toolchain files configure successfully

```
$ cmake -S . -B /tmp/bsd-obsd-cfg \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/openbsd-amd64.cmake \
    -DSDL2_DIR=/usr/lib64/cmake/SDL2 -DAIWN_LTO=OFF
-- The C compiler identification is Clang 23.1.5
-- AIWN target OS: OPENBSD (W^X dual mapping: ON)
-- AIWN backend: MIR
-- Configuring done (1.7s)
$ cmake -S . -B /tmp/bsd-nbsd-cfg \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/netbsd-amd64.cmake ...
-- AIWN target OS: NETBSD (W^X dual mapping: ON)
-- AIWN backend: MIR
-- Configuring done (3.1s)
```

These are configure-only results: without a BSD sysroot/SDL2 the link is not
meaningful.  The toolchain files need `AIWN_BSD_SYSROOT` (and a BSD SDL2
`SDL2_DIR`) for a real cross build.

### 2.4 Every C/C++ translation unit compiled under BSD definitions

`tests/bsd_emu.sh` (new) compiles, with `-fsyntax-only`, all 24 `c/*.c` files,
`c/hash.cc`, vendored `mir.cc`, `mir-gen.cc` and mimalloc's `static.c` for each
OS — 28 units per OS — with `-D__OpenBSD__=1` / `-D__NetBSD__=1`, the generated
`AIWN_OS_*` switches, and tiny shim headers under `tests/bsd_emu/` for the BSD
libc pieces the host lacks (`tib.h`, `sys/tls.h`, `sys/futex.h`,
`machine/reg.h`, `mquery`, `shm_mkstemp`, `PROT_MPROTECT`, `MAP_TRYFIXED`,
`MAP_REMAPDUP`).

```
$ bash tests/bsd_emu.sh
=== OPENBSD compile-emulation ===
=== NETBSD compile-emulation ===
=== compile-emulation pass=56 fail=0
```

This checks the source shape of every compiled unit; it does **not** prove BSD
runtime behaviour.

### 2.5 Host-emulation caveat (historical)

Runtime host emulation with Linux + `-DAIWN_OS=OPENBSD` + shim syscall stubs
*builds* and was used to find the `CMemBlk` alignment bug.  It is not a BSD
runtime result: the bootstrap defines `__OpenBSD__` for HolyC, which emits
`fs`-prefixed TLS loads while the Linux host's TLS lives in `gs`.
`MAP_REMAPDUP`/`MAP_TRYFIXED` likewise have no Linux equivalent, so NetBSD was
never host-emulated.  Real full-system results replaced this caveat in §4.

## 3. Conclusion (source-level state)

The two BSD/amd64 targets have one OS switch in CMake/generated.h and one set
of named capabilities in `c/aiwn_arch.h`, W^X-safe write/exec transitions at
the audited code-patch sites, an explicit configure-time Cranelift ban, and
usable cross-configuration files.  Source-level coverage is 56/56 compile
checks and the native x86 baseline remains green (2 bootstraps
`Errs:0 Warns:1713`, suite 30/1, 23 checks exit 0, verifier clean).  These
results predate the full-system work in §4 and are **not** a substitute for it.

## 4. Real full-system QEMU/KVM evidence (2026-11-29/30)

### 4.1 Host and guests

```
$ sudo pacman -S qemu-system-x86 qemu-img aria2 tigervnc noto-fonts sshpass
$ qemu-system-x86_64 --version | head -1
QEMU emulator version 11.1.3
$ ls -l /dev/kvm
crw-rw---- 1 root kmem 10, 232 /dev/kvm
```

Both guests were run with `newgrp kmem -c 'qemu-system-x86_64 -enable-kvm
-m 2048 ... -vnc :1|:2 -monitor unix:/tmp/<vm>.mon,server=on,wait=off'`,
i.e. **full-system KVM**, not qemu-user.  The VNC framebuffers were driven
headlessly under `Xvfb :99` with TigerVNC + `xdotool`; `DISPLAY=:0` was never
used.

Images (official, downloaded over HTTP(S)):

* OpenBSD: `install77.iso`, 782153728 bytes, from
  `https://cdn.openbsd.org/pub/OpenBSD/7.7/amd64/install77.iso`.
  Installed to a 32 GiB qcow2 with `auto_install` driven by a response file
  served from the host at `http://10.0.2.2:8080/install.conf`.  Needed
  `Directory does not contain SHA256.sig. Continue without verification = yes`
  in that file.  Sets: base, bsd, comp, man.
* NetBSD: `NetBSD-10.2-amd64-install.img`, 2.5 GiB raw, from
  `https://ftp.netbsd.org/pub/NetBSD/NetBSD-10.2/images/NetBSD-10.2-amd64-install.img.gz`.
  Installed via `sysinst` (full installation) to a 32 GiB qcow2.  A standalone
  boot of that qcow2 could not find `/netbsd` in the bootloader even though
  the file exists in the installed root; testing therefore booted the install
  kernel with the installed root (`root on dk1`).

Confirmed guest kernels over SSH:

```
$ uname -a    # OpenBSD guest
OpenBSD obsd.my.domain 7.7 GENERIC#619 amd64

$ uname -a    # NetBSD guest
NetBSD  10.2 NetBSD 10.2 (GENERIC) #0: Tue Sep 15 17:50:23 UTC 2026  mkrepro@mkrepro.NetBSD.org:/usr/src/sys/arch/amd64/compile/GENERIC amd64
```

### 4.2 Native builds (in the guests, not cross-compiled)

OpenBSD 7.7: installed `cmake`, `sdl2`, the `xbase77.tgz` set, GCC 11
(`gcc-11.2.0p15`, `g++-11.2.0p16`) and LLVM/LLDB 19 for symbolised cores.
Base clang 16 cannot compile the vendored MIR sources (its `-fpermissive`
still rejects implicit `void *` conversions), so GCC 11 was used.

```
$ cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF \
    -DCMAKE_C_COMPILER=/usr/local/bin/egcc \
    -DCMAKE_CXX_COMPILER=/usr/local/bin/eg++ \
    -DSDL2_DIR=/usr/local/lib/cmake/SDL2
-- AIWN target OS: OPENBSD (W^X dual mapping: ON)
-- AIWN backend: MIR
-- Configuring done

$ cmake --build build -j6
[100%] Built target aiwnios
```

NetBSD 10.2: base GCC 10.5 from `comp.tar.xz`, plus pkgsrc binary packages
for `cmake`, `SDL2`, `libuv`, `rhash`, `zstd`, `curl`, `libnghttp2`, `libpsl`,
`libidn2`, `libunistring`, `brotli`, `openldap-client`, `ca-certificates`,
`libffi`, `libepoll-shim`, `libsamplerate`, `libxkbcommon`, `wayland`,
`wayland-protocols` and the `xbase` set.  Packages were extracted into
`/usr/pkg` (pkgin bootstrap was attempted first but filled the 2.3 GiB root
filesystem; it was removed).

```
$ cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF \
    -DCMAKE_C_COMPILER=cc -DCMAKE_CXX_COMPILER=c++ \
    -DSDL2_DIR=/usr/pkg/lib/cmake/SDL2
-- AIWN target OS: NETBSD (W^X dual mapping: ON)
-- AIWN backend: MIR
-- Configuring done

$ PATH=/usr/pkg/bin:$PATH cmake --build build -j6
[100%] Built target aiwnios
```

### 4.3 What actually ran (all green)

After the aliasing fix described in §4.4, both guests bootstrap cleanly, twice:

```
$ ./aiwnios -db          # OpenBSD 7.7 and NetBSD 10.2, each run twice
Errs:0 Warns:1638 Code:3BA2E0 Size:53DAC7

$ ./aiwnios -dFc FreshOnce.HC
... WARNING: Fun header args mismatch 'MinI64'
(exit status 0)

$ ls -l HCRT2.BIN HCRT2.DBG.Z Registry.HC.Z
-rw-r--r-- 1 builder builder 5495495 ... HCRT2.BIN
-rw-r--r-- 1 builder builder  228959 ... HCRT2.DBG.Z
-rw-r--r-- 1 builder builder      96 ... Registry.HC.Z
```

The verifier is clean in both guests:

```
$ AIWN_VERIFY_CODE=1 ./aiwnios -db
Errs:0 Warns:1638 Code:3BA2E0 Size:53DAC7
$ grep -ci 'MIR backend:' /tmp/<vm>-verify.log
0
```

Smoke/behavior tests: all 31 `tests/t/*.HC` files were run in each guest with
`./aiwnios -c -t tests/new <test>` after copying the guest's own bootstrapped
`HCRT2.BIN`/`HCRT2.DBG.Z` into `tests/new`.  With the suite's warning filter
(`WARNING: Fun|ERROR: File not found|Fun header args`), the combined output of
all 31 tests is **byte-identical** to the host reference produced by the same
native binary (e.g. `t01_arith.HC` prints
`t01: add=5 sub=6 mul=42 div=14 mod=2`, `t08_min.HC` prints
`v=4008000000000000`).  The self-contained `Undefined identifier` error in
`t02_f64.HC` is present in the host reference too.  `tests/run.sh` itself was
not run inside the guests because the stock reference binary
(`/home/user/devel/stock-aiwnios/aiwnios`) is not installed there; the host
binary was used as the oracle instead.  No BSD GUI test was performed — the
guests are headless; SDL2 is installed but no X server was installed inside
them.

### 4.4 Bugs found and fixed by the full-system runs

All fixed in this worktree (commits after `2ad4e1f`):

* `c/CMakeLists.txt`: gate Clang-only `-fno-ret-protector`; skip mimalloc's
  global malloc interposer on W^X BSDs (NetBSD's `pthread_atfork()` →
  `arc4random_buf()` recursion crashed mimalloc); don't link `libdl` on
  NetBSD; disable mimalloc's broken GCC 11 `__builtin_thread_pointer` on BSD.
* `CMakeLists.txt`: emit inherited DT_RPATH for SDL2's transitive X11 libs on
  OpenBSD, and add `/usr/pkg/lib` + `/usr/X11R7/lib` to the NetBSD link path.
* `c/aiwn_mem.h`, `c/mem.c`: new `AiwnMapCodePair()`/`AiwnUnmapCodePair()` —
  dual RW/RX aliases registered with the runtime pair table for code that is
  not an Aiwnios code-heap allocation.
* `vendor/mir/mir-code-alloc-default.c`, `vendor/mir/mir.cc`: MIR's default
  allocator used an RWX `mmap` that both BSDs reject; it now uses the dual
  mapping and writes through `MemGetWritePtr()`.  This fixed the bootstrap's
  original `MIR_load_module` NULL-thunk crash.
* `c/dbg.c`: define `_BSD_SOURCE` so `SIGWINCH` is visible under
  `_XOPEN_SOURCE`, and fill OpenBSD's signal register array from
  `struct sigcontext` instead of passing uninitialised stack data to the HolyC
  debugger callback.
* `c/multic.c`: NetBSD's `_lwp_setprivate()` needs `<lwp.h>`.

* **The aliasing bug (fixed).** MIR's generator stored the sink's **RW
  alias** in `func->call_addr` and redirected the function's thunk to it, so
  every JIT call landed on a non-executable address.  Instrumented guest
  builds showed the NetBSD fault target `0x7f7ff7e5d5c0` was exactly
  `MemGetWritePtr(0x705c0)` (the JIT body of `KbdInit`), called from `KMain`;
  OpenBSD showed the same shape (`0xffffffffab989080`).  Fix: a single
  central helper `aiwn_publish_code_ptr()` in the new `c/aiwn_code_ptr.h`
  (identity off BSD, `MemGetExecPtr()` on BSD) now publishes all code
  addresses: `call_addr`/`machine_code` in `mir-gen.cc`, AOT short-ref sites
  and absolute/imm64 relocations in every vendored `mir-gen-*.c`,
  `setup_rel32()`, FFI thunk callees, import slots in `c/loader.c` and
  `c/parser.c`, and AOT relocation publication in `c/backend.c` /
  `c/cl_bridge.c`.  In-place patching still uses the RW base, so no Linux
  behaviour changed.

### 4.5 Status

Both BSD/amd64 guests boot under KVM, report the expected kernels, build MIR
natively, link `aiwnios`, bootstrap twice with `Errs:0 Warns:1638`, produce
`HCRT2.BIN`/`HCRT2.DBG.Z`/`Registry.HC.Z`, pass the verifier, and reproduce the
host output for all 31 behavior tests.  A fresh native Linux
`cmake --build ... --target aiwnios -j8` after these changes also ends in
`[100%] Built target aiwnios`.  BSD execution is now verified end-to-end; the
only untested item is the graphical GUI (no display server inside the guests).
