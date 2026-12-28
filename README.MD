# Welcome to Aiwnios

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime powered by [AIR](https://github.com/aiwnios/AIR). It runs the TempleOS desktop, DolDoc environment, and games natively across modern 64-bit architectures and in WebAssembly without x86 emulation.

## Support Table

| Architecture | OS |
|---|---|
| `x86_64` | Linux, Windows 8+/10+/11, FreeBSD, OpenBSD, NetBSD, Haiku |
| `aarch64` | Linux, macOS (Apple Silicon) |
| `riscv64` | Linux |
| `e2k` | Elbrus Linux (v5+ / E8C2) |
| `s390x` | Linux on Z |
| `wasm64` | Chromium 137+, Firefox 153+, Node.js 26 |

## Screenshot

<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Desktop Screenshot" width="80%">
</div>

## Building Aiwnios

You will need a C23 compiler (`gcc`, `clang`, or `lcc` on Elbrus), SDL2 development libraries and headers, `python3`, and `bazelisk` (or `cmake` + `ninja`).

### Linux, macOS, and BSD

```sh
git clone --recurse-submodules https://github.com/aiwnios/Aiwnios.git && cd Aiwnios

# Build aiwnios and bootstrap HCRT2.BIN (pass --cmake to use CMake instead of Bazel)
./scripts/build-native.sh --bootstrap

# Launch the desktop
./build-native/aiwnios -t .
```

All builds stay out-of-tree (`build-native/`, `build-wasm/`, `bazel-bin/`). On Nix, run `nix develop` for a preconfigured shell.

### Windows 10/11 (MSYS2)

1. Install [MSYS2](https://www.msys2.org/) and open **MSYS2 MINGW64** (or **UCRT64**).
2. `pacman -Sy git mingw-w64-x86_64-{gcc,SDL2,cmake,ninja}`
3. Clone the repository with `--recurse-submodules`, then build:

```sh
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64 -j
./build-win64/aiwnios.exe -t .
```

### WebAssembly (`wasm64`)

```sh
# Build aiwnios.wasm, HCRT2.BIN.zst, and assets.pack.zst
./scripts/build-wasm.sh

# Serve locally at http://127.0.0.1:8114/wasm/run.html
./scripts/serve-wasm.sh

# Run the headless Node.js regression suite (no browser required)
./scripts/test-wasm.sh
```

For Elbrus (`e2k`), Linux on Z (`s390x`), Haiku, LTO/PGO, cross-compilation, and CLI flags, see [Platform Notes](docs/PLATFORMS.md) and the [Build & Test Guide](docs/BUILD_AND_TEST.md).

## TUI Mode

<div align="center">
    <img src="img/tui.png" alt="Aiwnios Terminal TUI Screenshot" width="80%">
</div>

Pass `--tui` to run a DolDoc environment directly in your terminal (`./build-native/aiwnios --tui -t .`). Run `ExitAiwnios;` to quit.

## Documentation

- [Documentation Index](docs/INDEX.md) — full repository documentation map
- [Platform Notes & CLI Reference](docs/PLATFORMS.md) — per-OS build notes, cross-compilation, and CLI flags
- [Build, Test & Profiling Guide](docs/BUILD_AND_TEST.md) — Bazel, CMake, LTO/PGO, Wasm64, and test scripts
- [Architecture](docs/ARCHITECTURE.md) — compiler pipeline, AIR JIT/AOT tiers, and runtime overview
- [Developer Manual](DEVMAN.md) — CIR layout, calling conventions, and extending the compiler
- [DolNet v2](DolNet/README.md) — pure-HolyC HTTP/1.1, WebSockets, TLS 1.3, QUIC/HTTP3, and DB
- [Model Checking & Formal Verification](docs/MODEL_CHECKING.md) — TLA+, Z3, and ASan/UBSan/TSan verifiers

## Credits

- [AIR (Aiwnios Intermediate Representation)](https://github.com/aiwnios/AIR)
- [Andy Wingo: Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly)
- [mimalloc](https://github.com/microsoft/mimalloc)
- [argtable3](https://github.com/argtable/argtable3)
- [isocline](https://github.com/daanx/isocline)
- [CMake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
