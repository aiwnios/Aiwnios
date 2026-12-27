# Aiwnios

Aiwnios is a self-hosting HolyC compiler and TempleOS runtime powered by **AIR** (Aiwnios Intermediate Representation). It bootstraps `HCRT2.BIN` directly from `Src/`, JIT-compiles HolyC on demand through a multi-tier optimizer (Tier 1 → Tier 2 → Tier 3 with atomic single-instruction stub patching on `x86_64`, `aarch64`, and `riscv64`), ships **DolNet v2** (a pure-HolyC web framework serving DolDoc HTML5 + alpha-transparent PNG sprites, HolyC struct reflection, WebSockets, SSE, Post-Quantum `X25519MLKEM768` TLS 1.3, and QUIC v1 / HTTP/3), and runs the TempleOS desktop, games, and DolDoc environment natively across five CPU architectures (`x86_64`, `aarch64`, `riscv64`, `e2k`, `s390x`), in WebAssembly (`wasm64`) with zero x86 emulation, or on the JVM (JDK 24+/25).

[Documentation Index](docs/INDEX.md) · [Build & Test Guide](docs/BUILD_AND_TEST.md) · [Architecture](docs/ARCHITECTURE.md) · [DolNet v2](DolNet/README.md) · [Wasm64 Architecture](docs/WASM_ARCHITECTURE.md) · [Model Checking](docs/MODEL_CHECKING.md) · [JVM Port](ports/jvm/README.md)

<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Desktop Screenshot" width="80%">
</div>

## Quick Start

Requires a C11 compiler (`gcc`, `clang`, or `lcc` on E2K), SDL2 development headers, `python3`, and `bazelisk` (Bazel `9.3.3` via [`.bazelversion`](.bazelversion); pass `--cmake` to use CMake instead, or run `nix develop` for a preconfigured shell):

```sh
git clone --recurse-submodules https://github.com/aiwnios/Aiwnios.git && cd Aiwnios
./scripts/build-native.sh --bootstrap
./build-native/aiwnios -t .
```

All builds stay out-of-tree (`bazel-bin/`, `build-native/`, `build-wasm/`), keeping the repository root clean.

## Supported Platforms

| Target | OS / Environment | Codegen | Highlights |
|---|---|---|---|
| `x86_64` | Linux, Windows 8+/10+/11, FreeBSD, OpenBSD, NetBSD, Haiku | AIR | Full LTO on both `aiwnios` and 100% of `HCRT2.BIN` (`clang` + `mold`/`lld` + `cmake/hcrt_bin.ld`), frame-relative LLVM GEP emission, Agner Fog x64 opcode/i-cache v2 scheduling, 100% `UAsmX64` disassembly parity (`264,290/264,290` via `tools/audit_uasm_parity.py`), Linux `io_uring` (`SINGLE_ISSUER`/`DEFER_TASKRUN`), Windows 11 `IoRing` + Win32 `NtCreateTimer2` & `NtCreateFile`, Sockets API v2 (`epoll`/`kqueue`), BSD twin-mapping W^X B-trees, Haiku `<OS.h>` areas |
| `aarch64` | Linux, macOS (Apple Silicon) | AIR | Reserved `x28` TLS on Linux/macOS, 100% Full-LTO `HCRT2.BIN` on Linux Clang, `MAP_JIT` W^X on macOS |
| `riscv64` | Linux (`RV64IMAFDC` / `LP64D`) | AIR | Native or `qemu-riscv64` |
| `e2k` | Elbrus Linux (v5+/8SV E8C2) | AIR | 6-wide VLIW packet scheduler with cluster-balancing, nested PLS0 hyperblock if-conversion, counted-loop unrolling/packed ops, `%lsr1` hardware loops, native CMake/lcc build verification ([E2K guide](docs/E2K_PORT.md), [pipeline notes](docs/E2K_PIPELINE_OPTIMIZATIONS.md)) |
| `s390x` | Linux on Z (`z10+`) | AIR | Big-endian ELF ABI, transparent `.u8[0]` sub-word windows ([s390x guide](docs/S390X_PORT.md)) |
| `wasm64` | Chromium 137+, Firefox 153+, Node.js 26 | AIR | Native `memory64` JIT+AOT, zero x86 emulation, JSPI, `exnref`, SIMD128 ([Wasm64 guide](docs/WASM_ARCHITECTURE.md)) |
| JVM | JDK 24+ / 25 (desktop JAR) | AIR | Standalone architecture-independent port under [`ports/jvm/`](ports/jvm/README.md) |

---

## Native Targets: Build & Run

### Linux `x86_64`

Requires `gcc` or `clang`, `libsdl2-dev`, `libnuma-dev` (for `IsValidPtr()` NUMA fast path on Linux `x86_64`), `python3`, and `bazelisk` (or `cmake` + `ninja`):

```sh
# Bazel (default) + HCRT2.BIN bootstrap -> build-native/aiwnios
./scripts/build-native.sh --bootstrap

# Clang + full LTO + mold release build (also full-LTOs 100% of HCRT2.BIN via AIR LLVM IR + ld.lld)
bazel build --config=clang --config=release //:aiwnios //:hcrt

# Explicitly toggle HCRT2.BIN LLVM LTO with build-native.sh (auto-enabled when CC=clang)
CC=clang ./scripts/build-native.sh --bootstrap --hcrt-lto
./scripts/build-native.sh --bootstrap --no-hcrt-lto

# 3-phase Profile-Guided Optimization (instrument -> train -> rebuild HCRT2.BIN)
./scripts/build-native.sh --pgo

# CMake out-of-tree alternative
./scripts/build-native.sh --cmake --bootstrap

# Run GUI desktop or headless CLI
./build-native/aiwnios -t .
./build-native/aiwnios -dFc -t . tests/t/t_mp_threads.HC
```

### Linux `aarch64`

Uses `ARMv8-A` baseline with `-ffixed-x28` across every C target and link step so `x28` remains dedicated to HolyC `__fsgs[2]` TLS:

```sh
# Bazel (default) + bootstrap
./scripts/build-native.sh --bootstrap

# Or CMake out-of-tree
./scripts/build-native.sh --cmake --bootstrap

# Run
./build-native/aiwnios -t .
```

### Linux `riscv64` (`RV64IMAFDC` / `LP64D`)

Links with `-fno-omit-frame-pointer` so `Caller()` and `CallerRep` walk the frame-pointer chain cleanly:

```sh
# Bazel (default) + bootstrap
./scripts/build-native.sh --bootstrap

# Or CMake out-of-tree
./scripts/build-native.sh --cmake --bootstrap

# Run
./build-native/aiwnios -t .
```

### Linux Elbrus `e2k`

Native Elbrus builds use CMake with MCST `lcc` (`-march=elbrus-v5 -mtune=elbrus-8c2 -funroll-scale=2.0`, `-fwhole` in Release; Bazel and Clang are not supported on `e2k`). `build-native.sh` automatically selects CMake and `lcc` on Elbrus hosts; LTO (`-fwhole`) takes several minutes at final link, so pass `-DAIWN_LTO=OFF` for fast local iteration. `AIR_EXPERIMENTAL_E2K_SSA`/`UNROLL`/`PACKED` default `ON` with `AIWN_E2K_DEFAULT_AOT_SSA=1`, `AOT_UNROLL=4`, `JIT_UNROLL=1` (stock `PACKED=0`, `aligned-aot-trial` profile `PACKED=32/BANKS=4`). Requires SDL2 built with `SDL_X11_SHARED=OFF` (see [docs/E2K_PORT.md](docs/E2K_PORT.md)):

```sh
# Preflight host capability check
bash scripts/probe-e2k.sh

# Build & bootstrap HCRT2.BIN
AIWN_CMAKE_ARGS="-DSDL2_DIR=/path/to/SDL2/lib/cmake/SDL2" \
  ./scripts/build-native.sh --cmake --bootstrap --build-dir build-e2k

# Run
./build-e2k/aiwnios -t .
```

### Linux on Z (`s390x`)

Big-endian 64-bit `s390x` builds with CMake using GCC or Clang (`-march=z10` or newer) and SDL2 development headers (see [docs/S390X_PORT.md](docs/S390X_PORT.md)):

```sh
cmake -S . -B build-s390x -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-s390x -j"$(nproc)"
./build-s390x/aiwnios -db
./build-s390x/aiwnios -t .
```

### Windows `x86_64` (MinGW-w64 / Clang+LLD)

Aiwnios targets Windows 8+/10+/11 via MSYS2 (`MINGW64` / `UCRT64`) with GCC or `clang` + `lld` (MSVC is unsupported; `clang-cl` or MinGW-w64 is required). Static linking increases stack reservation to `16 MiB` (`-Wl,--stack,16777216`).

> **Win10+/Win11 `NtCreateTimer2` high-resolution timing note:** `c/platform/multic_win32.inc` resolves `NtCreateTimer2`, `NtSetTimer2`, and `NtCancelTimer2` dynamically from `ntdll.dll` using `EX_TIMER_HIGH_RESOLUTION` (`0x4`, Windows 10 1803+ / Windows 11) and `NoWakeTolerance = 0` with `100 ns` (0.1 µs) relative due-time resolution (falling back gracefully to default `NtCreateTimer2` or `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)` on older systems). Aiwnios does **not** link `winmm` and never mutates the system-wide Windows timer tick via `timeBeginPeriod` / `NtSetTimerResolution`.

```sh
# Inside MSYS2 MINGW64 or UCRT64 (with mingw-w64-x86_64-SDL2, cmake, ninja):
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64 -j
./build-win64/aiwnios.exe -t .
```

### macOS Apple Silicon (`aarch64`)

Install Xcode Command Line Tools and Homebrew SDL2 (`brew install sdl2 cmake ninja`), then build with Bazel or CMake. JIT/AOT code pages use native `MAP_JIT` W^X switching (`pthread_jit_write_protect_np`) and `-ffixed-x28`:

```sh
# Bazel (default) + bootstrap
./scripts/build-native.sh --bootstrap

# Or CMake out-of-tree
./scripts/build-native.sh --cmake --bootstrap

# Run
./build-native/aiwnios -t .
```

### FreeBSD, OpenBSD, and NetBSD (`x86_64`)

BSD hosts use CMake (`build-native.sh` selects CMake automatically). FreeBSD requires Clang (`-DCMAKE_C_COMPILER=cc`). OpenBSD and NetBSD enforce strict W^X (`PROT_WRITE` and `PROT_EXEC` never coexist on any page) via twin RX/RW virtual aliases backed by a seqlock-guarded L1 MRU cache and dual order-8 flat-pool B-trees (`c/platform/mem_bsd_wx.inc`):

```sh
# FreeBSD: pkg install cmake sdl2 python3 bash
# OpenBSD: pkg_add cmake sdl2 bash python3
# NetBSD:  pkgin install clang lld cmake SDL2 bash python312
./scripts/build-native.sh --cmake --bootstrap
./build-native/aiwnios -t .
```

### Haiku OS (`x86_64`)

Haiku uses CMake + Ninja (`-DAIWN_LTO=OFF`) with native `<OS.h>` twin `create_area`/`clone_area` mappings below `2 GiB`, `%fs` TLS slots 30/31, and an optional `low2g_driver` kernel module (`/dev/misc/aiwn_low2g`) for heavy ASLR environments (see [docs/HAIKU_PORT.md](docs/HAIKU_PORT.md)):

```sh
pkgman install cmd:cmake cmd:ninja cmd:gcc libsdl2_devel
cmake -S . -B build-haiku -G Ninja -DCMAKE_BUILD_TYPE=Release -DAIWN_LTO=OFF
cmake --build build-haiku -j"$(nproc)"
./build-haiku/aiwnios -t .
```

---

## Cross-Compilation Targets (from Linux `x86_64`)

Cross-compile and verify across architectures with Bazel or `scripts/ci-local.sh`:

### Windows `x86_64` (MinGW-w64 + Wine)

```sh
# Bazel cross-build (pass mingw SDL2 include/lib paths via --copt/--linkopt)
bazel build --config=win64 //:aiwnios

# Full cross-build + Wine bootstrap/smoke/multicore/bounds/dbg check
./scripts/ci-local.sh win64
```

### Linux `aarch64` (`qemu-aarch64`)

```sh
bazel build --config=arm64 //:aiwnios
./scripts/ci-local.sh arm64
```

### Linux `riscv64` (`qemu-riscv64`)

```sh
bazel build --config=riscv64 //:aiwnios
./scripts/test-riscv64.sh
./scripts/ci-local.sh riscv64
```

### Linux on Z `s390x` (`qemu-s390x` + Container)

```sh
# AIR s390x JIT tests + swapctxS390X.s + Linux/s390x container bootstrap & suites
./scripts/ci-local.sh s390x

# Or build and test vendor/air directly for s390x under qemu-s390x
cmake -S vendor/air -B /tmp/build-air-s390x -G Ninja
cmake --build /tmp/build-air-s390x
ctest --test-dir /tmp/build-air-s390x -V -R "air_s390x|air_api|air_text_api|air_full_text|air_switch|air_narrow"
```

### Elbrus `e2k` (`qemu-e2k`)

```sh
# Builds pinned OpenE2K/qemu-e2k + AIR E2K suite and runs E2K ELF tests
./scripts/test-qemu-e2k.sh
./scripts/ci-local.sh e2k
```

### OpenBSD, NetBSD, and Haiku (QEMU+KVM VMs)

```sh
./scripts/ci-local.sh openbsd netbsd haiku
```

See [docs/BUILD_AND_TEST.md](docs/BUILD_AND_TEST.md) and `cmake/toolchains/` for cross sysroot flags (`openbsd-amd64.cmake`, `netbsd-amd64.cmake`, `aarch64-linux-gnu.cmake`, `riscv64-linux-gnu.cmake`, `mingw-w64-x86_64.cmake`).

---

## WebAssembly (`wasm64` via Bazel & Node.js)

Aiwnios compiles HolyC directly to native `wasm64` (`memory64`, both the AOT `HCRT2.BIN` kernel and live runtime JIT modules) with **zero x86 emulation**. It uses JSPI (`WebAssembly.Suspending`/`promising`) for cooperative task switching, native Wasm `exnref` (`try_table`/`catch_ref`) for exceptions, Binaryen `wasm-opt` for safe intra-function AOT tightening, and `SharedArrayBuffer` shared memory with worker-local `WebAssembly.Table` dispatch. Requires Chromium 137+ or Firefox 153+ (or Node.js 24+/26 for headless testing). See [docs/WASM_ARCHITECTURE.md](docs/WASM_ARCHITECTURE.md).

```sh
# Build slim aiwnios.wasm, Binaryen-optimized HCRT2.BIN.zst, and assets.pack.zst via Bazel
./scripts/build-wasm.sh            # --config=wasm-release (full LTO); pass --dev for --config=wasm-dev
# Equivalent direct Bazel command:
# bazel build --config=wasm-release //:wasm_site

# Serve locally with COOP/COEP + Document-Policy: js-profiling headers
./scripts/serve-wasm.sh            # open http://127.0.0.1:8114/wasm/run.html

# Run 17-case headless Node.js Wasm64 regression suite (no browser required)
./scripts/test-wasm.sh
./scripts/test-wasm.sh varoom talons zrun   # focused subset
```

---

## JVM Desktop (`ports/jvm/`, JDK 24+/25)

A standalone, architecture- and endianness-independent JVM port lives under [`ports/jvm/`](ports/jvm/README.md). Native AIR lowers typed CIR into `.class` files via AIR's JVM emitter; live prompt definitions compile on demand in memory using the JDK 24+ Class-File API with zero `javac` subprocesses.

> **JDK note:** The desktop JAR targets **JDK 24+ / 25**. Bazel 9 itself runs on JDK 21 (due to `-Xverify:none`); `scripts/` auto-selects JDK 21 for Bazel when `java` on `PATH` is JDK 25+, or pass `JAVA_HOME=/usr/lib/jvm/java-21-openjdk` directly while keeping JDK 24+/25 on `PATH` (or `--action_env=AIWN_JDK=/path/to/jdk25`).

```sh
# Build desktop JAR (mounts T: from working directory or -t <dir>)
bazel build //:aiwnios_jvm_jar

# Build self-contained JAR bundling T: runtime assets
bazel build --config=jvm-bundled //:aiwnios_jvm_jar

# Run desktop JAR (GUI or --self-test)
java -Xverify:all --illegal-native-access=deny -jar bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar --self-test
java -jar bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar -t .

# Run export audit, Bazel JVM suite, and Xvfb GUI suite
bazel run //:aiwnios_jvm_audit
bazel test //ports/jvm/tests:all_tests
./scripts/test-jvm.sh
```

---

## Model Checking & Formal Verification

Aiwnios verifies its concurrency, memory, sorting, and compiler invariants out-of-tree under `/tmp` using TLA+ (TLC2 pinned `v1.8.0` with SHA-256 verification), Z3 SMT proofs, and real-code C11 harnesses compiled directly against production sources under **both** ASan+UBSan and ThreadSanitizer (`-fsanitize=thread`). See [docs/MODEL_CHECKING.md](docs/MODEL_CHECKING.md) and [docs/MODEL_CHECKING_REPORT.md](docs/MODEL_CHECKING_REPORT.md).

```sh
# Full verification: constant cross-check, 4 Aiwnios TLA+ TLC2 specs, exhaustive
# C11 state-space verifiers, real-code ASan+UBSan & TSan suites, and AIR's
# decoupled suite (AirTierPgo.tla + Z3/exhaustive sort proofs + Tier/PGO MC)
./scripts/verify-models.sh

# Fast inner loop (constants + real-code ASan+UBSan & TSan suites, skipping TLC2)
./scripts/verify-models.sh --real-only

# Include Frama-C WP proofs (requires Frama-C + Z3)
./scripts/verify-models.sh --frama-c

# LibFuzzer + ASan/UBSan/TSan fuzzing across c/ (11 targets)
./scripts/fuzz-c.sh 10
```

---

## Common Workflows & CLI Flags

```sh
# Bootstrap HCRT2.BIN cleanly (surfaces faults directly instead of trapping internally)
./build-native/aiwnios -db

# Headless HolyC execution & shadow-memory bounds check (-a)
./build-native/aiwnios -dFc -t . mytest.HC
AIWN_BC_ABORT=1 ./build-native/aiwnios -a -dFc -t . mytest.HC

# Native verification & profiling
./scripts/test-native.sh             # Native AIR bootstrap, JIT smoke, multicore, -a bounds check
./scripts/test-native.sh --talons    # + headless Talons gameplay regression
./scripts/test-native.sh --workloads # + exact 640x480 pixel & stock app workloads
./scripts/bench-native.sh 3          # perf stat on native AIR -db bootstrap
./scripts/ci-local.sh x64 arm64      # Local multi-target CI runner
```

Key CLI flags:
- `-t <dir>` sets the `T:` boot drive root directory (does **not** enable terminal UI — use `--tui` for that).
- `--tui` launches the interactive terminal DolDoc UI (`ExitAiwnios;` to quit).
- `-c` runs headless in command-line mode; positional script paths passed with `-c` are resolved relative to the mounted `T:` drive (for example, with `-t .`, `mytest.HC` maps to `T:/mytest.HC`).
- `-a` enables 1-byte-per-8-byte shadow-memory bounds checking (`AIWN_BC_ABORT=1` to abort on first fault).
- `-dF` disables the internal debugger (`-d`) and fails fast on fatal signals (`-F`).

## TUI Mode

<div align="center">
    <img src="img/tui.png" alt="Aiwnios Terminal TUI Screenshot" width="80%">
</div>

Launch the full terminal DolDoc environment with `./build-native/aiwnios --tui -t .` (`ExitAiwnios;` to quit).

## Credits

- [AIR (Aiwnios Intermediate Representation)](https://github.com/aiwnios/AIR)
- [Andy Wingo: Just-in-time code generation within WebAssembly](https://wingolog.org/archives/2022/08/18/just-in-time-code-generation-within-webassembly) (the initial spark for runtime JIT compilation inside WebAssembly)
- [mimalloc](https://github.com/microsoft/mimalloc)
- [argtable3](https://github.com/argtable/argtable3)
- [isocline](https://github.com/daanx/isocline)
- [CMake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
