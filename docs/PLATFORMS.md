# Platforms, Cross-Compilation & CLI Reference

Platform-specific notes, cross-compilation targets, and common CLI flags for Aiwnios. For general build scripts and Bazel/CMake options, see [BUILD_AND_TEST.md](BUILD_AND_TEST.md).

## Platform Architecture Highlights

| Target | OS / Environment | Highlights |
|---|---|---|
| `x86_64` | Linux, Windows 8+/10+/11, FreeBSD, OpenBSD, NetBSD, Haiku | Full LTO on both `aiwnios` and 100% of `HCRT2.BIN` (`clang` + `mold`/`lld` + `cmake/hcrt_bin.ld`), frame-relative LLVM GEP emission, Agner Fog x64 opcode/i-cache v2 scheduling, 100% `UAsmX64` disassembly parity (`264,290/264,290` via `tools/audit_uasm_parity.py`), Linux `io_uring` (`SINGLE_ISSUER`/`DEFER_TASKRUN`), Windows 11 `IoRing` + Win32 `NtCreateTimer2` & `NtCreateFile`, Sockets API v2 (`epoll`/`kqueue`), BSD twin-mapping W^X B-trees, Haiku `<OS.h>` areas |
| `aarch64` | Linux, macOS (Apple Silicon) | Reserved `x28` TLS (`-ffixed-x28`) on Linux/macOS, runtime ARMv8.1+ LSE atomic probing (`AT_HWCAP` / macOS `FEAT_LSE`), 100% Full-LTO `HCRT2.BIN` on Linux Clang (`-march=native`), `MAP_JIT` W^X (`pthread_jit_write_protect_np`) on macOS |
| `riscv64` | Linux (`RV64IMAFDC` / `LP64D`) | `-fno-omit-frame-pointer` for `Caller()`/`CallerRep`, runtime `Zba`/`Zbb`/`RVV 1.0` probing (`riscv_hwprobe` / `AT_HWCAP`) wired to VPlan autovectorization, native or `qemu-riscv64` |
| `e2k` | Elbrus Linux (v5+ / E8C2) | 6-wide VLIW packet scheduler with cluster-balancing, nested PLS0 hyperblock if-conversion, counted-loop unrolling/packed ops, `%lsr1` hardware loops, native CMake/`lcc` build verification ([E2K guide](E2K_PORT.md), [pipeline notes](E2K_PIPELINE_OPTIMIZATIONS.md)) |
| `s390x` | Linux on Z (`z10+`) | Big-endian ELF ABI, transparent `.u8[0]` sub-word windows, runtime `z196`/`z13`/`z14` (`STFLE` + `AT_HWCAP`) probing for 3-op distinct ops, branchless `LOCGR`/`LOCGHI`, and 128-bit `VX`/`VXE` VPlan autovectorization ([s390x guide](S390X_PORT.md)) |
| `wasm64` | Chromium 137+, Firefox 153+, Node.js 26 | Native `memory64` JIT+AOT, zero x86 emulation, JSPI, `exnref`, SIMD128 ([Wasm64 guide](WASM_ARCHITECTURE.md)) |

## Native Platform Build Notes

### Linux (`x86_64`, `aarch64`, `riscv64`)

Requires **GNU libc (`glibc`)**, a C23 compiler (`gcc` or `clang`), `libsdl2-dev`, `libnuma-dev` (for the NUMA `IsValidPtr()` fast path on `x86_64`), `python3`, and `bazelisk` (or `cmake` + `ninja`).

> **musl libc (Alpine, Void-musl, etc.) is NOT supported** (nor are `gcompat` runtime shims). Builds targeting musl are rejected at configure and compile time. On Alpine/musl hosts, install a standalone glibc toolchain/sysroot (e.g. a Bootlin `<arch>-glibc` toolchain) or build inside a glibc container/chroot, and pass `--glibc-toolchain <dir>` (or `AIWN_GLIBC_TOOLCHAIN=<dir>`):
> ```sh
> ./scripts/build-native.sh --cmake --glibc-toolchain /opt/glibc-toolchain --bootstrap
> ```

```sh
# Bazel (default) + HCRT2.BIN bootstrap -> build-native/aiwnios
./scripts/build-native.sh --bootstrap

# Clang + full LTO + mold release build (full-LTOs 100% of HCRT2.BIN via AIR LLVM IR)
bazel build --config=clang --config=release //:aiwnios //:hcrt

# Toggle HCRT2.BIN LLVM LTO explicitly (auto-enabled when CC=clang)
CC=clang ./scripts/build-native.sh --bootstrap --hcrt-lto
./scripts/build-native.sh --bootstrap --no-hcrt-lto

# 3-phase Profile-Guided Optimization
./scripts/build-native.sh --pgo

# CMake out-of-tree alternative
./scripts/build-native.sh --cmake --bootstrap
```

### Linux Elbrus (`e2k`)

Native Elbrus builds use CMake with MCST `lcc` (`-march=elbrus-v5 -mtune=elbrus-8c2`, `-fwhole` in Release; pass `-DAIWN_LTO=OFF` for fast local iteration). Requires SDL2 built with `SDL_X11_SHARED=OFF` (see [docs/E2K_PORT.md](E2K_PORT.md)):

```sh
bash scripts/probe-e2k.sh
AIWN_CMAKE_ARGS="-DSDL2_DIR=/path/to/SDL2/lib/cmake/SDL2" \
  ./scripts/build-native.sh --cmake --bootstrap --build-dir build-e2k
./build-e2k/aiwnios -t .
```

### Linux on Z (`s390x`)

Big-endian 64-bit `s390x` builds with CMake using GCC or Clang (`-march=z10` or newer; see [docs/S390X_PORT.md](S390X_PORT.md)):

```sh
cmake -S . -B build-s390x -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-s390x -j"$(nproc)"
./build-s390x/aiwnios -db
./build-s390x/aiwnios -t .
```

### Windows `x86_64` (MinGW-w64 / Clang+LLD)

Targets Windows 8+/10+/11 via MSYS2 (`MINGW64` or `UCRT64`; MSVC is unsupported). Static linking sets a `16 MiB` stack reservation (`-Wl,--stack,16777216`).

> **Win10+/Win11 high-resolution timing note:** `c/platform/multic_win32.inc` resolves `NtCreateTimer2`, `NtSetTimer2`, and `NtCancelTimer2` dynamically from `ntdll.dll` with `EX_TIMER_HIGH_RESOLUTION` (`0x4`, Windows 10 1803+ / Windows 11) and `NoWakeTolerance = 0` (`100 ns` relative due-time resolution), falling back gracefully on older systems without linking `winmm` or calling `timeBeginPeriod`.

```sh
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64 -j
./build-win64/aiwnios.exe -t .
```

### macOS Apple Silicon (`aarch64`)

Install Xcode Command Line Tools and Homebrew SDL2 (`brew install sdl2 cmake ninja`), then run `./scripts/build-native.sh --bootstrap` (or `--cmake --bootstrap`).

### FreeBSD, OpenBSD, and NetBSD (`x86_64`)

BSD hosts use CMake (`build-native.sh` selects CMake automatically). FreeBSD requires Clang (`-DCMAKE_C_COMPILER=cc`). OpenBSD and NetBSD enforce strict W^X via twin RX/RW virtual aliases backed by a seqlock-guarded L1 MRU cache and dual order-8 flat-pool B-trees (`c/platform/mem_bsd_wx.inc`):

```sh
# FreeBSD: pkg install cmake sdl2 python3 bash
# OpenBSD: pkg_add cmake sdl2 bash python3
# NetBSD:  pkgin install clang lld cmake SDL2 bash python312
./scripts/build-native.sh --cmake --bootstrap
./build-native/aiwnios -t .
```

### Haiku OS (`x86_64`)

Haiku uses CMake + Ninja (`-DAIWN_LTO=OFF`) with native `<OS.h>` twin `create_area`/`clone_area` mappings below `2 GiB`, `%fs` TLS slots 30/31, and an optional `low2g_driver` kernel module (`/dev/misc/aiwn_low2g`; see [docs/HAIKU_PORT.md](HAIKU_PORT.md)):

```sh
pkgman install cmd:cmake cmd:ninja cmd:gcc libsdl2_devel
cmake -S . -B build-haiku -G Ninja -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
cmake --build build-haiku -j"$(nproc)"
./build-haiku/aiwnios -t .
```

## Cross-Compilation (from Linux `x86_64`)

```sh
# Windows x86_64 (MinGW-w64 + Wine)
bazel build --config=win64 //:aiwnios
./scripts/ci-local.sh win64

# Linux aarch64 (qemu-aarch64)
bazel build --config=arm64 //:aiwnios
./scripts/ci-local.sh arm64

# Linux riscv64 (qemu-riscv64)
bazel build --config=riscv64 //:aiwnios
./scripts/test-riscv64.sh
./scripts/ci-local.sh riscv64

# Linux on Z s390x (qemu-s390x + container)
./scripts/ci-local.sh s390x

# Elbrus e2k (qemu-e2k)
./scripts/test-qemu-e2k.sh
./scripts/ci-local.sh e2k

# OpenBSD, NetBSD, and Haiku (QEMU+KVM VMs)
./scripts/ci-local.sh openbsd netbsd haiku
```

See `cmake/toolchains/` for cross sysroot toolchains (`openbsd-amd64.cmake`, `netbsd-amd64.cmake`, `aarch64-linux-gnu.cmake`, `riscv64-linux-gnu.cmake`, `mingw-w64-x86_64.cmake`).

## CLI Flags & Common Workflows

```sh
# Bootstrap HCRT2.BIN cleanly (surfaces faults directly instead of trapping internally)
./build-native/aiwnios -db

# Headless HolyC execution & shadow-memory bounds check (-a)
./build-native/aiwnios -dFc -t . mytest.HC
AIWN_BC_ABORT=1 ./build-native/aiwnios -a -dFc -t . mytest.HC

# Mount additional host directories as drive letters (e.g. U:)
./build-native/aiwnios -t . -m U=/path/to/dir

# Verification & profiling
./scripts/test-native.sh             # Native AIR bootstrap, JIT smoke, multicore, -a bounds check
./scripts/test-native.sh --talons    # + headless Talons gameplay regression
./scripts/test-native.sh --workloads # + exact 640x480 pixel & stock app workloads
./scripts/bench-native.sh 3          # perf stat on native AIR -db bootstrap
./scripts/verify-models.sh           # TLA+ TLC2 + Z3 + ASan/UBSan & TSan real-code verifiers
./scripts/fuzz-c.sh 10               # LibFuzzer across c/
```

Key flags:
- `-t <dir>` sets the `T:` boot drive root directory (does **not** enable terminal UI — use `--tui` for that).
- `-m <L=path>` mounts an extra host directory at drive letter `L:` (and `-U <path>` mounts `U:`).
- `--tui` launches the interactive terminal DolDoc UI (`ExitAiwnios;` to quit).
- `-c` runs headless in command-line mode; positional script paths are resolved relative to `T:` (e.g. `-t . mytest.HC` maps to `T:/mytest.HC`).
- `-a` enables 1-byte-per-8-byte shadow-memory bounds checking (`AIWN_BC_ABORT=1` to abort on first fault).
- `-dF` disables the internal debugger (`-d`) and fails fast on fatal signals (`-F`).
