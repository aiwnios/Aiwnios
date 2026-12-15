# Aiwnios

Aiwnios compiles and runs HolyC programs on native CPUs, WebAssembly
and the JVM. It builds the HolyC runtime (HCRT) from source, then
compiles new code as you enter commands or include files. For example,
opening `Collision.HC` in the JVM desktop compiles the game inside the
running JVM. No x86 emulator or Java rewrite of the game is involved.

[Compiler architecture](docs/ARCHITECTURE.md) · [JVM walkthrough](docs/JVM_PORT.md) · [Build and test](docs/BUILD_AND_TEST.md) · [All guides](docs/INDEX.md)

## HolyC to JVM

On Linux x86-64, install the [native build prerequisites](#native-linux-x86_64-aarch64-risc-v-64)
and a JDK 24 or newer. From the repository root:

```sh
git submodule update --init --recursive
bazel build //:aiwnios_jvm_jar
jar=bazel-bin/runtime/jvm/AiwniosGraphics.jar
java -Xverify:all --illegal-native-access=deny -jar "$jar" --self-test
java -jar "$jar"
```

The self-test checks ordered startup without opening a window. The last
command opens the desktop with `Start.DD` and an interactive HolyC shell.
Enter one line at a time:

```text
SqrI64(7)+2;
#include "T:/Demo/Games/Collision.HC";
```

The first answer is `51`. The second line reads the game from the current
directory, mounted read-only as `T:`. Press Escape to return. Run only
trusted guest code. The JAR runs in the same process as the guest.

If Bazel rejects `-Xverify:none`, use [separate JDKs for Bazel and the image](docs/BUILD_AND_TEST.md#jvm-desktop).
See [how the prompt compiles a call](docs/JVM_PORT.md), [verified scope](docs/TASKS.md#jvm-verification-snapshot)
or [export one function](docs/JVM_PORT.md#export-a-class-without-the-desktop) without the desktop.

<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Screenshot" width="80%">
</div>

## Platform Support

AIR is the default backend. Cranelift is an optional native backend.
Initialize the AIR submodule before any build, even if you skip the JVM
example above: `git submodule update --init --recursive`.

| Architecture | Target | Backends | Notes |
|---|---|---|---|
| x86_64 | Linux (GCC & Clang + mold/lld LTO) | AIR, Cranelift | Native host & full LTO |
| aarch64 | Linux (GCC & Clang) | AIR, Cranelift | Native arm64 (`-ffixed-x28` TLS) |
| riscv64 | Linux (RV64GC / LP64D, GCC & Clang) | AIR, Cranelift | Native or `qemu-riscv64` |
| x86_64 | Windows (MinGW-w64, GCC & Clang) | AIR, Cranelift | Native MSYS2 or Linux cross-build + Wine |
| aarch64 | macOS (Apple Silicon) | AIR, Cranelift | Native `arm64` (`MAP_JIT` W^X) |
| x86_64 | FreeBSD | AIR, Cranelift | Clang recommended |
| x86_64 | OpenBSD, NetBSD (W^X) | AIR only (Clang) | Mandatory W^X dual RX/RW mapping |
| JVM | Desktop JAR (Linux x86-64 build) | AIR | JDK 24+ for class generation and execution |
| wasm64 | WebAssembly (Browser & Node.js) | AIR only | Requires [Wasm feature support](wasm/run.html); Node.js 26 in CI; no CPU emulation |

---

## Building Locally

**Bazel** (pinned to `9.3.3` in [`.bazelversion`](.bazelversion)) is the **default**
build system across all `scripts/` helpers (`bazelisk` is recommended so the
pinned version is fetched automatically). **CMake** remains fully supported as a
fallback via `--cmake` or `AIWN_BUILD_SYSTEM=cmake`.

All builds are **out-of-tree** (`bazel-bin/`, `build-native/`,
`build-native-cranelift/`, `build-wasm/`) so the repository root stays clean.

> **Nix users**: run `nix develop` (or `nix-shell`) to enter a shell with
> `bazelisk` (honoring `.bazelversion`), JDK 21, `clang`, `mold`, `SDL2`,
> `numactl`, `nodejs_24`, `python3`, `cmake`, and `ninja` pre-configured.

### Native Linux (x86_64, AArch64, RISC-V 64)

Prerequisites:
- **Bazel (default)**: `bazelisk` (auto-fetches Bazel `9.3.3` from `.bazelversion`), C/C++17 toolchain (`clang` + `mold` recommended, or `gcc`), `libsdl2-dev` (or `sdl2`), `libnuma-dev`, `python3`
  - Rust (for `--backend CRANELIFT`) and Emscripten `7.0.1` (for WASM64) are fetched and pinned automatically by Bazel (`MODULE.bazel`).
- **CMake fallback (`--cmake`)**: `cmake`, C/C++17 toolchain, `libsdl2-dev`, `python3`, plus Rust (`rust-toolchain.toml`) for Cranelift or Emscripten `7.0.1` for WASM64.
- Note on Linux AArch64 and RISC-V 64: build natively with the exact same commands below; no special cross flags are needed on native arm64/rv64 hardware. On AArch64, `x28` is reserved for HolyC TLS (`-ffixed-x28` is set automatically). On RISC-V 64, RV64GC / LP64D is targeted.

Quick build + bootstrap (Bazel + AIR default):

```sh
# Build build-native/aiwnios and bootstrap build-native/HCRT2.BIN via Bazel (default)
./scripts/build-native.sh --bootstrap

# Run native test suite via Bazel (default)
./scripts/test-native.sh

# Launch the native desktop
./build-native/aiwnios -t .

# Use CMake instead of Bazel
./scripts/build-native.sh --cmake --bootstrap
./scripts/test-native.sh --cmake
```

Using Cranelift, Clang, or direct Bazel commands:

```sh
# Cranelift backend (builds into build-native-cranelift/)
./scripts/build-native.sh --backend CRANELIFT --bootstrap

# Clang + mold full LTO
CC=clang CXX=clang++ ./scripts/build-native.sh --bootstrap

# Direct Bazel equivalents
bazel build --config=release //:aiwnios //:hcrt
bazel test  --config=release //tests:native_smoke_test //tests:native_mp_threads_test //tests:native_bounds_check_test //tests:asm_sf_arg_warn_test

# CMake: disable LTO for faster debug/iteration builds
AIWN_CMAKE_ARGS="-DAIWN_LTO=OFF" ./scripts/build-native.sh --cmake --bootstrap
```

Manual CMake equivalent:

```sh
cmake -S . -B build-native -DCMAKE_BUILD_TYPE=Release \
  -DAIWN_BACKEND=AIR -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$PWD/build-native"
cmake --build build-native --target aiwnios --parallel
./build-native/aiwnios -db      # emits HCRT2.BIN + HCRT2.DBG.Z in current dir
./build-native/aiwnios          # launches GUI
```

### FreeBSD, OpenBSD, and NetBSD

- **FreeBSD** (AIR or Cranelift, Clang recommended):
  ```sh
  pkg install -y cmake sdl2 python3 bash
  CC=clang CXX=clang++ ./scripts/test-native.sh --backend AIR
  ```
- OpenBSD (W^X, Clang + AIR only; Cranelift is rejected at configure time):
  ```sh
  pkg_add -I cmake sdl2 bash python%3
  CC=clang CXX=clang++ bash ./scripts/test-native.sh --backend AIR
  ```
- NetBSD (W^X, Clang + AIR only):
  ```sh
  pkgin -y install clang lld cmake SDL2 bash python312
  PATH="/usr/pkg/bin:$PATH" CC=clang CXX=clang++ bash ./scripts/test-native.sh --backend AIR
  ```

### macOS (Apple Silicon)

Install Xcode Command Line Tools and Homebrew `cmake` + `sdl2`. Do not reuse a
Linux/AArch64 `HCRT2.BIN`: Apple Silicon enforces `MAP_JIT` W^X and keeps
mutable globals off JIT pages.

```sh
brew install cmake sdl2
AIWN_CMAKE_ARGS="-DCMAKE_OSX_ARCHITECTURES=arm64" \
  ./scripts/test-native.sh --backend AIR --talons
# Or --backend CRANELIFT
```

### Windows (MSYS2 MinGW64)

1. Install [MSYS2](https://www.msys2.org/) and open the **MSYS2 MINGW64** shell.
2. `pacman -Sy git mingw-w64-x86_64-{gcc,SDL2,cmake,ninja}`
3. Build out-of-tree:
   ```sh
   cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release \
     -DAIWN_BACKEND=AIR -DAIWN_SKIP_BOOTSTRAP=ON \
     -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$PWD/build-win"
   cmake --build build-win --target aiwnios
   ./build-win/aiwnios.exe -db
   ./build-win/aiwnios.exe
   ```

#### Cross-building Windows from Linux (MinGW-w64 + Wine)

Download the prebuilt `SDL2-devel-<ver>-mingw.tar.gz` from the SDL releases
page, extract it, and point `AIWN_MINGW_SDL2_DIR` at its CMake config:

```sh
cmake -S . -B build-win \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DAIWN_MINGW_SDL2_DIR=/path/to/SDL2-2.x.x/x86_64-w64-mingw32/lib/cmake/SDL2 \
  -DAIWN_BACKEND=AIR -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$PWD/build-win"
cmake --build build-win --target aiwnios --parallel
cp /path/to/SDL2-2.x.x/x86_64-w64-mingw32/bin/SDL2.dll build-win/
WINEPREFIX=$PWD/.wine WINEDEBUG=-all wine build-win/aiwnios.exe -db
```

### Cross-building RISC-V 64 from Linux (`qemu-riscv64`)

With a `riscv64-linux-gnu` toolchain, `qemu-riscv64`, and RV64 SDL2:

```sh
SDL2_DIR=/path/to/rv64/lib/cmake/SDL2 \
QEMU_LD_PREFIX=/path/to/rv64/sysroot \
  ./scripts/test-riscv64.sh --backend AIR --talons
```

For Cranelift, install `rustup target add riscv64gc-unknown-linux-gnu` and pass
`--backend CRANELIFT`.

### WebAssembly (wasm64)

AIR compiles HolyC to 64-bit WebAssembly (using `memory64`, `table64`,
JSPI, `exnref`, pthreads/atomics, `multi-memory`, `tail-call`, and `simd128`)
and JIT-compiles games and REPL code on demand inside the browser. Use a browser passing the [runtime feature checks](wasm/run.html),
and use Node.js 26 for headless CI parity
(Bazel fetches Emscripten `7.0.1` automatically; `--cmake` uses your system
Emscripten `7.0.1`):

```sh
# Bazel (default): emits bazel-bin/wasm_site/{aiwnios.wasm,HCRT2.BIN.gz,assets.pack.gz}
./scripts/build-wasm.sh             # full LTO release (--config=wasm-release)
./scripts/build-wasm.sh --dev       # fast non-LTO dev build (--config=wasm-dev)
./scripts/test-wasm.sh              # headless Node.js test suite (no browser needed)
./scripts/serve-wasm.sh             # serves http://127.0.0.1:8114/wasm/run.html with COOP/COEP

# CMake fallback: emits build-wasm/site/
./scripts/build-wasm.sh --cmake
./scripts/test-wasm.sh --cmake
./scripts/serve-wasm.sh --cmake
```

For a full deep dive into how the wasm64 JIT, JSPI task stacks, `exnref`
exceptions, statement batching, and multicore worker linking work, see
[docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md).

---

## CMake Build Options

| Option | Default | Description |
|---|---|---|
| `-DAIWN_BACKEND=AIR\|CRANELIFT` | `AIR` | Selects the code generator. `CRANELIFT` is native-only (rejected on OpenBSD/NetBSD W^X and WebAssembly). |
| `-DAIWN_LTO=ON\|OFF` | `ON` | Enables link-time optimization (GCC LTO plugin or Clang full LTO with `mold`/`lld`). Set `OFF` for faster incremental builds. |
| `-DAIWN_SKIP_BOOTSTRAP=ON\|OFF` | `OFF` | Skips running `aiwnios -b` as a post-build CMake target (recommended when building via `scripts/`). |
| `-DAIWN_RUNTIME_OUTPUT_DIRECTORY=DIR` | build root | Places the compiled `aiwnios` binary in `DIR` instead of polluting the repo root. |
| `-DAIWN_WASM_HCRT=ON\|OFF` | `OFF` | Builds a native host compiler that emits a single-module WASM64 `HCRT2.BIN` bundle. |
| `-DAIWN_NO_MIMALLOC=ON\|OFF` | `OFF` | Disables the global `mimalloc` interposer (automatically disabled on OpenBSD/NetBSD/WASM). |

---

## CLI Flags & Common Combinations

| Flag | Description |
|---|---|
| `-b`, `--bootstrap` | Compile `Src/` using the stage-0 C compiler and emit `HCRT2.BIN` + `HCRT2.DBG.Z` in the current directory. |
| `-c` | Headless command-line mode (no SDL window); executes any `.HC` files passed as positional arguments. |
| `--tui` | Full terminal DolDoc TUI mode (`ExitAiwnios;` to quit). |
| `-t <dir>` | Set the TempleOS `T:` boot drive root (defaults to current working directory). |
| `-d`, `--user-debugger` | Disable Aiwnios's internal signal handler so faults propagate to `gdb`/`lldb` or the OS. |
| `-F`, `--fast-fail` | Terminate immediately on fatal signals (SIGSEGV/SIGILL/SIGABRT) instead of trying to recover. |
| `-a`, `--address-sanitize` | Enable the native relocatable shadow-memory bounds checker (catches 1-byte tail heap overflows & use-after-free with stacktraces; set `AIWN_BC_ABORT=1` to abort on first error). Ignored on WASM. |
| `-g`, `--grab-focus` | Grab the keyboard (captures Logo/Super key inside Aiwnios). |
| `-6`, `--60fps` | Run the GUI refresh at 60 FPS. |
| `-s`, `--sound` | Enable sound in command-line mode. |
| `-V`, `--verify-code` | Run the Cranelift IR verifier on every compiled function (Cranelift backend only). |
| `--boot-opt-level <lvl>` | Cranelift bootstrap optimization level: `none`, `speed`, `speed_and_size` (default `speed_and_size`). |
| `--jit-opt-level <lvl>` | Cranelift runtime JIT optimization level: `none`, `speed`, `speed_and_size` (default `speed`). |
| `-f`, `--fork` / `-p <path>` | Daemonize and write PID file (POSIX). |

### Common Flag Combinations

```sh
# Bootstrap HCRT2.BIN cleanly (crashes surface directly instead of hanging in internal debugger)
./build-native/aiwnios -db

# Run a HolyC script headlessly against a staging dir and fail immediately on any signal
./build-native/aiwnios -dFc -t /path/to/stage mytest.HC

# Run a script with the native shadow-memory bounds checker enabled (abort on first OOB/UAF)
AIWN_BC_ABORT=1 ./build-native/aiwnios -a -dFc -t /path/to/stage mytest.HC

# Launch the terminal DolDoc TUI
./build-native/aiwnios --tui -t .

# Launch the GUI with 60 FPS and keyboard grab
./build-native/aiwnios -6 -g -t .
```

---

## Testing & Local CI

```sh
./scripts/test-native.sh                    # Native AIR bootstrap, JIT smoke, multicore, -a bounds check
./scripts/test-native.sh --talons           # + headless Talons gameplay regression
./scripts/test-native.sh --workloads        # + exact 640x480 pixel & stock app workloads
./scripts/bench-native.sh 3                 # perf stat on native AIR -db bootstrap
./scripts/test-wasm.sh                      # 12-case headless Node.js WASM suite
./scripts/ci-local.sh x64 arm64 riscv64 win64 openbsd netbsd
```

`scripts/ci-local.sh` runs any subset of local CI suites (`x64`, `arm64`,
`riscv64`, `win64`, `openbsd`, `netbsd`, `wasm`, `gui`, `browser`, `lint`),
logs each case under `/tmp/aiwn-local-ci/logs/`, and captures GDB/LLDB or QEMU
crash traces automatically on faults.

---

## TUI Mode

<div align="center">
    <img src="img/tui.png" alt="TUI Screenshot" width="80%">
</div>

Run with `--tui` for a DolDoc environment in the terminal. Use `ExitAiwnios;` to leave.

## Credits

- [Andy Wingo: Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly) (the initial spark for runtime JIT compilation inside WebAssembly)
- [MIR](https://github.com/vnmakarov/mir)
- [Cranelift](https://github.com/bytecodealliance/wasmtime/tree/main/cranelift)
- [Abseil](https://github.com/abseil/abseil-cpp)
- [mimalloc](https://github.com/microsoft/mimalloc)
- [argtable3](https://github.com/argtable/argtable3)
- [isocline](https://github.com/daanx/isocline)
- [Cmake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
- [sdl2-cmake-modules](https://github.com/aminosbh/sdl2-cmake-modules)
