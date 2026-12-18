# Aiwnios

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime powered by **AIR** (Aiwnios Intermediate Representation). It bootstraps `HCRT2.BIN` directly from `Src/`, JIT-compiles HolyC on demand, and runs the TempleOS desktop, games, and DolDoc environment natively across six CPU architectures, in WebAssembly (`wasm64`) with zero x86 emulation, or on the JVM.

[Documentation Index](docs/INDEX.md) · [Build & Test Guide](docs/BUILD_AND_TEST.md) · [Architecture](docs/ARCHITECTURE.md) · [Wasm64 Architecture](docs/WASM_ARCHITECTURE.md) · [Model Checking](docs/MODEL_CHECKING.md) · [JVM Port](ports/jvm/README.md)

<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Desktop Screenshot" width="80%">
</div>

## Quick Start

Requires a C/C++17 toolchain, SDL2 development headers, `python3`, and `bazelisk` (Bazel `9.3.3` via [`.bazelversion`](.bazelversion); pass `--cmake` to use CMake instead, or run `nix develop` for a preconfigured shell):

```sh
git clone --recurse-submodules https://github.com/aiwnios/Aiwnios.git && cd Aiwnios
./scripts/build-native.sh --bootstrap
./build-native/aiwnios -t .
```

All builds stay out-of-tree (`bazel-bin/`, `build-native/`, `build-wasm/`), keeping the repository root clean.

## Supported Platforms

| Target | OS / Environment | Compiler | Highlights |
|---|---|---|---|
| `x86_64` | Linux, Windows 8+/10+, FreeBSD, OpenBSD, NetBSD, Haiku | AIR | Full LTO (`clang` + `mold`/`lld`), Linux `io_uring`, Win32 `NtCreateTimer2` (no `winmm`), BSD W^X dual-mapping, Haiku `<OS.h>` areas |
| `aarch64` | Linux, macOS (Apple Silicon) | AIR | Reserved `x28` TLS on Linux, `MAP_JIT` W^X on macOS |
| `riscv64` | Linux (`RV64GC` / `LP64D`) | AIR | Native or `qemu-riscv64` |
| `e2k` | Elbrus Linux | AIR | VLIW packet scheduler, register windows, `%lsr1` hardware loops ([E2K guide](docs/E2K_PORT.md)) |
| `s390x` | Linux on Z | AIR | Big-endian ELF ABI, transparent `.u8[0]` sub-word windows ([s390x guide](docs/S390X_PORT.md)) |
| `wasm64` | Chromium 137+, Firefox 153+, Node.js 26 | AIR | Native `memory64` JIT+AOT, zero x86 emulation, JSPI, `exnref`, SIMD128 ([Wasm64 guide](docs/WASM_ARCHITECTURE.md)) |
| JVM | JDK 24+ (desktop JAR) | AIR | Standalone architecture-independent port under [`ports/jvm/`](ports/jvm/README.md) |

## Building Native Targets

### Linux (`x86_64`, `aarch64`, `riscv64`)

Bazel is the default build system on Linux (pass `--cmake` for out-of-tree CMake):

```sh
# Bazel (default) + HCRT2.BIN bootstrap
./scripts/build-native.sh --bootstrap

# CMake out-of-tree alternative
./scripts/build-native.sh --cmake --bootstrap

# Clang + full LTO + mold release profile
bazel build --config=clang --config=release //:aiwnios //:hcrt
```

### Elbrus E2K (`e2k` Linux)

Native Elbrus builds use CMake with `lcc` (Bazel is not supported on `e2k`). `build-native.sh` automatically selects CMake and `CC=lcc` on Elbrus hosts. See [docs/E2K_PORT.md](docs/E2K_PORT.md) for preflight checks and pipeline flags.

```sh
./scripts/build-native.sh --cmake --bootstrap
```

### Linux on Z (`s390x`)

Big-endian 64-bit `s390x` builds with CMake using GCC or Clang (`-march=z10` or newer) and SDL2 development headers. See [docs/S390X_PORT.md](docs/S390X_PORT.md) for ABI and endianness notes.

```sh
cmake -S . -B build-s390x -DCMAKE_BUILD_TYPE=Release
cmake --build build-s390x -j"$(nproc)"
```

### FreeBSD, OpenBSD, and NetBSD

BSD hosts use CMake (`build-native.sh` selects CMake automatically). OpenBSD and NetBSD enforce strict W^X via dual RX/RW mappings backed by a lock-free seqlock L1 cache and dual flat-pool B-trees (`c/platform/mem_bsd_wx.inc`).

```sh
./scripts/build-native.sh --cmake --bootstrap
```

### macOS (Apple Silicon `aarch64`)

Install Xcode Command Line Tools and SDL2 (e.g. `brew install sdl2 cmake ninja`), then build with Bazel or CMake. Code pages use native `MAP_JIT` W^X switching.

```sh
./scripts/build-native.sh --bootstrap
# Or via CMake:
./scripts/build-native.sh --cmake --bootstrap
```

### Windows 8+/10+ (`x86_64`)

Aiwnios targets Windows 8+/10+ via MinGW-w64 (MSYS2 UCRT64/MINGW64) or Clang+LLD. Sub-millisecond timing and profiling use `NtCreateTimer2` (`TIMER_HIGH_RESOLUTION`) directly from `ntdll.dll`, with no `winmm` dependency.

```sh
# Inside MSYS2 MinGW64 / UCRT64 shell (with mingw-w64-x86_64-SDL2, cmake, ninja):
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64 -j
```

### Haiku OS (`x86_64`)

Haiku uses CMake + Ninja and native `<OS.h>` areas (`create_area`/`clone_area`) for strict W^X low-2 GiB code mappings, plus an optional `low2g_driver` kernel module (`/dev/misc/aiwn_low2g`) for heavy ASLR environments. See [docs/HAIKU_PORT.md](docs/HAIKU_PORT.md).

```sh
pkgman install cmd:cmake cmd:ninja cmd:gcc libsdl2_devel
cmake -S . -B build-haiku -G Ninja -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
cmake --build build-haiku -j"$(nproc)"
```

## Cross-Compilation Targets

From a Linux `x86_64` host, Bazel and `scripts/ci-local.sh` support cross-building and emulated verification:

### Windows x86-64 (MinGW-w64 + Wine)

```sh
bazel build --config=win64 //:aiwnios
./scripts/ci-local.sh win64
```

### Linux AArch64 (`aarch64` + `qemu-aarch64`)

```sh
bazel build --config=arm64 //:aiwnios
./scripts/ci-local.sh arm64
```

### Linux RISC-V 64 (`riscv64` + `qemu-riscv64`)

```sh
bazel build --config=riscv64 //:aiwnios
./scripts/test-riscv64.sh
./scripts/ci-local.sh riscv64
```

### Linux on Z (`s390x` + `qemu-s390x`)

```sh
# Run AIR s390x JIT tests + swapctxS390X.s verification under qemu-s390x:
./scripts/ci-local.sh s390x

# Or build and test vendor/air directly for s390x:
cmake -S vendor/air -B /tmp/build-air-s390x -G Ninja
cmake --build /tmp/build-air-s390x
ctest --test-dir /tmp/build-air-s390x -V -R "air_s390x|air_api|air_text_api|air_full_text|air_switch|air_narrow"
```

### FreeBSD, OpenBSD, and NetBSD (QEMU+KVM VMs)

```sh
# Local QEMU+KVM VM verification for OpenBSD 7.8 and NetBSD 10.1:
./scripts/ci-local.sh openbsd netbsd
```

For FreeBSD, build natively on a FreeBSD host or VM with `./scripts/build-native.sh --cmake --bootstrap`. See [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md) for sysroot flags and full cross-build details.

## WebAssembly (Native Wasm64)

Aiwnios compiles HolyC directly to native Wasm64 (both the AOT `HCRT2.BIN` kernel and live runtime JIT modules) with **zero x86 emulation**. It uses JSPI (`WebAssembly.Suspending`/`promising`) for cooperative task switching, native Wasm `exnref` tags for exceptions, and shared memory with worker-local function tables. Requires Chromium 137+ or Firefox 153+ (or Node.js 26 for headless testing). See [docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md).

```sh
# Build slim Wasm64 runtime, AOT HCRT2.BIN.gz, and compressed assets.pack.gz
./scripts/build-wasm.sh            # release (full LTO); pass --dev for fast iteration

# Serve locally with COOP/COEP + Document-Policy: js-profiling headers
./scripts/serve-wasm.sh            # open http://127.0.0.1:8114/wasm/run.html

# Run 12-case headless Node.js Wasm64 regression suite (no browser required)
./scripts/test-wasm.sh
```

## JVM Port (`ports/jvm/`, JDK 24+)

An optional standalone JVM port lives under [`ports/jvm/`](ports/jvm/README.md). It targets JDK 24+ bytecode and runs on any host architecture or endianness.

```sh
# Build desktop JAR (mounts T: from working directory or -t <dir>)
bazel build //:aiwnios_jvm_jar

# Build self-contained JAR bundling T: runtime assets
bazel build --config=jvm-bundled //:aiwnios_jvm_jar

# Run export audit and prompt/GUI test suite
bazel run //:aiwnios_jvm_audit
./scripts/test-jvm.sh
```

## Common Workflows & Testing

```sh
# Bootstrap HCRT2.BIN cleanly (surfaces faults directly instead of trapping internally)
./build-native/aiwnios -db

# Headless HolyC execution & shadow-memory bounds check (-a)
./build-native/aiwnios -dFc -t . mytest.HC
AIWN_BC_ABORT=1 ./build-native/aiwnios -a -dFc -t . mytest.HC

# Test suites & verification
./scripts/test-native.sh             # Native AIR bootstrap, JIT smoke, multicore, -a bounds check
./scripts/test-native.sh --talons    # + headless Talons gameplay regression
./scripts/test-native.sh --workloads # + exact 640x480 pixel & stock app workloads
./scripts/bench-native.sh 3          # perf stat on native AIR -db bootstrap
./scripts/verify-models.sh           # TLA+ (TLC2) + exhaustive real-code C11/AIR model checking
./scripts/ci-local.sh x64 arm64      # Local multi-target CI runner
```

Key CLI flags:
- `-t <dir>` sets the `T:` boot drive root directory (does **not** enable terminal UI — use `--tui` for that).
- `--tui` launches the interactive terminal DolDoc UI (`ExitAiwnios;` to quit).
- `-c` runs headless in command-line mode; positional script paths passed with `-c` are resolved relative to the mounted `T:` drive (for example, with `-t .`, `mytest.HC` maps to `T:/mytest.HC` inside the current directory).
- `-a` enables 1-byte-per-8-byte shadow-memory bounds checking (`AIWN_BC_ABORT=1` to abort on first fault).
- `-dF` disables the internal debugger (`-d`) and fails fast on fatal signals (`-F`).

## TUI Mode

<div align="center">
    <img src="img/tui.png" alt="Aiwnios Terminal TUI Screenshot" width="80%">
</div>

Launch the full terminal DolDoc environment with `./build-native/aiwnios --tui -t .` (`ExitAiwnios;` to quit).

## Credits

- [Andy Wingo: Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly) (the initial spark for runtime JIT compilation inside WebAssembly)
- [mimalloc](https://github.com/microsoft/mimalloc)
- [argtable3](https://github.com/argtable/argtable3)
- [isocline](https://github.com/daanx/isocline)
- [CMake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
- [sdl2-cmake-modules](https://github.com/aminosbh/sdl2-cmake-modules)
