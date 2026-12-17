# Aiwnios

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime powered by **AIR** (Aiwnios Intermediate Representation). It bootstraps `HCRT2.BIN` from `Src/`, JIT-compiles HolyC on demand, and runs the TempleOS desktop, games, and DolDoc environment natively, in WebAssembly (`wasm64`), or optionally on the JVM.

[Documentation Index](docs/INDEX.md) · [Build & Test Guide](docs/BUILD_AND_TEST.md) · [Compiler Architecture](docs/ARCHITECTURE.md) · [JVM Port](ports/jvm/README.md)

<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Desktop Screenshot" width="80%">
</div>

## Quick Start

Requires a C/C++17 toolchain, SDL2 development headers, `python3`, and `bazelisk` (Bazel `9.3.3` via [`.bazelversion`](.bazelversion); pass `--cmake` to use CMake instead, or run `nix develop` for a preconfigured shell):

```sh
git clone --recurse-submodules https://github.com/sneedcat/Aiwnios.git && cd Aiwnios
./scripts/build-native.sh --bootstrap
./build-native/aiwnios -t .
```

All builds are out-of-tree (`bazel-bin/`, `build-native/`, `build-wasm/`), keeping the repository root clean. See [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md) for OS prerequisites, cross-builds, CMake options, and full CLI documentation.

## Platform & Architecture

| Target | OS / Environment | Compiler | Notes |
|---|---|---|---|
| `x86_64` | Linux, Windows 8+/10+ (MinGW-w64), FreeBSD, OpenBSD, NetBSD | AIR | Full LTO (`clang` + `mold`/`lld`); `NtCreateTimer2` high-res timers on Win32; W^X dual-mapping on OpenBSD/NetBSD |
| `aarch64` | Linux, macOS (Apple Silicon) | AIR | Reserved `x28` TLS on Linux; `MAP_JIT` W^X on macOS |
| `riscv64` | Linux (`RV64GC` / `LP64D`) | AIR | Native or `qemu-riscv64` |
| `e2k` | Elbrus Linux | AIR | VLIW/register-window port ([E2K guide](docs/E2K_PORT.md)) |
| `s390x` | Linux on Z | AIR | Big-endian ELF and ABI support |
| `wasm64` | Browser & Node.js 26 | AIR | Native `memory64`, JSPI, `exnref`, and SIMD JIT ([Wasm architecture](docs/WASM_ARCHITECTURE.md)) |
| JVM | JDK 24+ (desktop JAR) | AIR | Optional standalone port under [`ports/jvm/`](ports/jvm/README.md) |

## Common Workflows

```sh
# Bootstrap HCRT2.BIN cleanly (surfaces faults directly instead of trapping internally)
./build-native/aiwnios -db

# Headless HolyC execution & shadow-memory bounds check (-a)
./build-native/aiwnios -dFc -t . mytest.HC
AIWN_BC_ABORT=1 ./build-native/aiwnios -a -dFc -t . mytest.HC

# WebAssembly (wasm64): build slim runtime + serve locally with COOP/COEP
./scripts/build-wasm.sh
./scripts/serve-wasm.sh

# Optional JVM port (JDK 24+): build standalone desktop JAR & run export audit
bazel build //:aiwnios_jvm_jar
bazel build --config=jvm-bundled //:aiwnios_jvm_jar   # packs T: runtime assets
bazel run //:aiwnios_jvm_audit
```

Key CLI flags: `-t <dir>` sets the `T:` boot drive, `-c` runs headless, `--tui` opens the terminal DolDoc UI, `-a` enables shadow-memory bounds checking, and `-dF` disables the internal debugger and fails fast on signals. For CMake fallback (`--cmake`), cross-compilation, and direct `bazel` profiles (`--config=release`, `--config=dev`), see [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md).

## Testing

```sh
./scripts/test-native.sh             # Native AIR bootstrap, JIT smoke, multicore, -a bounds check
./scripts/test-native.sh --talons    # + headless Talons gameplay regression
./scripts/test-native.sh --workloads # + exact 640x480 pixel & stock app workloads
./scripts/bench-native.sh 3          # perf stat on native AIR -db bootstrap
./scripts/test-wasm.sh               # 12-case headless Node.js WASM64 suite
./scripts/test-jvm.sh                # Optional JVM prompt & GUI workloads
./scripts/ci-local.sh x64 arm64      # Local multi-target CI runner
```

See [docs/INDEX.md](docs/INDEX.md) for the full documentation map and [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md) for all build/test recipes.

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
