# Build, Test & Profiling Guide

Run these commands from the repository root with the [pinned AIR
submodule](#air-submodule) initialized. For a first run see the
[README](../README.MD).

## Prerequisites

- **Native build**: C/C++ compiler (GCC or Clang), `cmake`, `SDL2` dev headers, `python3`.
- **Windows build**: Uses `NtCreateTimer2` (`TIMER_HIGH_RESOLUTION` on Windows 8+/10+) for sub-millisecond timing and profiling and no longer links `winmm`.
- **WebAssembly build**: Emscripten 7.0.1 (`emcmake`/`emcc` on `PATH` — `scripts/build-wasm.sh` auto-sources `/etc/profile.d/emscripten.sh` on Arch Linux).
- **Headless WASM tests**: Node.js 26 (the CI runtime; no browser required).
- **Browser play**: Chromium/Chrome or Firefox supporting `memory64`, `multi_memory`, `threads`, `exnref`, `simd128`, `relaxed_simd`, `tail_call`, and `JSPI`.

---

## Scripts Reference

| Script | Purpose |
|---|---|
| `scripts/build-native.sh [--bootstrap] [--hcrt-lto|--no-hcrt-lto] [--pgo] [--build-dir DIR]` | Build native `build-native/aiwnios` using AIR (`--bootstrap` emits `HCRT2.BIN` with `Errs:0`; `--hcrt-lto` runs 100% Full-LTO `HCRT2.BIN` via AIR LLVM IR + `mold`/`lld` + `cmake/hcrt_bin.ld`, auto-enabled when `CC=clang`, falling back to direct `clang -O3 -march=native` when `mold` is absent; `--pgo` runs the 3-phase PGO pipeline). |
| `scripts/test-native.sh [--hcrt-lto|--no-hcrt-lto] [--pgo] [--talons] [--workloads]` | Build native binary, run `-db` bootstrap, JIT smoke, multicore (`t_mp_threads.HC`), and optional headless Talons/workload suites. |
| `scripts/test-riscv64.sh [--talons] [--workloads]` | Cross-build RV64GC and run `qemu-riscv64` 2× bootstrap, ABI/AOT/atomics/multicore, and optional Talons/workload suites. |
| `scripts/bench-native.sh [REPEATS]` | Run `perf stat` (or wall-clock timing) on native AIR bootstrap (`-db`). |
| `scripts/build-wasm.sh [BUILD_DIR]` | Build native WASM-HCRT emitter, bootstrap `HCRT2.BIN.zst`, compile slim `aiwnios.wasm`, and pack `assets.pack.zst` into `build-wasm/site/`. |
| `scripts/test-jvm.sh [shell collision talons varoom tinkwanios]` | Build or reuse the desktop JAR and run prompt or GUI workloads. |
| `scripts/test-wasm.sh [CASE ...]` | Run the headless Node.js regression suite (default acceptance suite or named subsets). |
| `scripts/serve-wasm.sh [PORT] [SITE]` | Serve `build-wasm/site/` with COOP/COEP + `Document-Policy: js-profiling` headers. |
| `scripts/ci-local.sh` | Run local multi-target CI checks (Linux GNU/Clang, Win64, RV64, WASM, GUI/Browser). |
| `scripts/clean.sh` | Remove `build-wasm/`, `build-native/`, `tests/new/`, `tests/stk/`, and any stray root binaries. |

---

## JVM desktop

On Linux x86-64, use a C/C++ toolchain, SDL2 and NUMA development
headers, Python 3, Bazel 9.3.3 and a JDK 24+ with `java`, `javac` and
`javap` on `PATH`. Use the same JDK to run the image as to build it.
See [how it boots](../ports/jvm/README.md) for what the native compiler contributes.

```sh
bazel build //:aiwnios_jvm_jar
jar=bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar
java -Xverify:all --illegal-native-access=deny -jar "$jar" --self-test
java -jar "$jar"
```

Bazel's own server can run on a different JDK. If it rejects
`-Xverify:none`, use JDK 21 for the server and keep a newer JDK on
`PATH` for the desktop. [The build wrapper](../ports/jvm/tools/bazel_jvm.sh)
looks for JDK 24+ in standard locations. For example, with JDK 21 and a second JDK 24+ installed:

```sh
JAVA_HOME=/usr/lib/jvm/java-21-openjdk bazel build //:aiwnios_jvm_jar
# For a nonstandard image JDK, pass its directory to build actions:
# bazel build --action_env=AIWN_JDK=/path/to/jdk27 //:aiwnios_jvm_jar
```

The JAR accepts the same core CLI flags as native `aiwnios`:
`-t <dir>` selects drive `T:` (default: current working directory),
`-c` starts the command-line HolyC prompt, `-h` / `--help` prints usage,
a positional `.DD` file opens it in the DolDoc viewer, and parity flags
(`-d`, `-F`, `-6`, `-s`, `-g`, `-V`) are accepted without error.
The registry normally lives under `$XDG_STATE_HOME/aiwnios-jvm/`
(default: `~/.local/state/aiwnios-jvm/`). To disable persistence,
pass `-Dhcrt.registryFile=` before `-jar`.

By default, `AiwniosGraphics.jar` does not pack `Src/`, `Doc/`, `God/`,
`Demo/`, `Apps/`, or `Community/` (matching native `aiwnios`). To build a
single portable JAR that bundles all `T:` runtime assets (and auto-mounts
them when launched outside a checkout without `-t`), pass `--config=jvm-bundled`:

```sh
bazel build --config=jvm-bundled //:aiwnios_jvm_jar
# Or equivalently: bazel build --//bazel:jvm_bundle_assets=true //:aiwnios_jvm_jar
```

The produced JAR targets JDK 24+ bytecode and runs on any architecture or
endianness (including little-endian x86-64/ARM64/RISC-V and big-endian s390x).

### CMake seed and manual packaging

Set `AIWN_JDK` to the directory containing `bin/javac`. Use a fresh
output path. The Python step compiles the image, so skip the ordinary
CMake bootstrap.

```sh
cmake -S . -B build-jvm-native -DCMAKE_BUILD_TYPE=Release \
  -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_BOOT_DEBUG=ON -DAIWN_JVM_HCRT_PROBE=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$PWD/build-jvm-native"
cmake --build build-jvm-native --target aiwnios -j4
mkdir -p build-jvm
python3 ports/jvm/tools/build-jvm-image.py --native "$PWD/build-jvm-native/aiwnios" \
  --jdk "$AIWN_JDK" --output "$PWD/build-jvm/AiwniosGraphics.jar"
```

### Verify each layer

Run these checks independently. Set `jar` to the image you want to test
and `AIWN_JDK` to the JDK directory. Bazel builds its own test artifacts.

```sh
out=$(mktemp -d)
python3 ports/jvm/tools/audit-jvm-exports.py "$jar" --jdk "$AIWN_JDK" \
  --require SqrI64 --output "$out/exports.tsv"
bazel test //ports/jvm/tests:all_tests --test_output=errors
AIWN_JVM_JAR="$(realpath "$jar")" ./scripts/test-jvm.sh
```

The audit counts available symbols. [PromptOracle](../ports/jvm/README.md#check-the-result-without-a-window)
checks a call. Bazel covers bootstrap, linkage and native comparisons.
[The GUI script](../scripts/test-jvm.sh) exercises input, rendered frames
and returning to the prompt. It needs Xvfb, xauth, ImageMagick, X11/XTest
development files and fonts. Append `collision`, `talons`, `varoom` or
`shell` to select cases. See the [verification snapshot](TASKS.md#jvm-verification-snapshot)
for tested configurations and remaining failures.

To run just the mixed-frame VFS and task lifecycle checks, select
`shell`. The two-CPU variant requests two guest lanes; it does not pin
JVM threads to physical cores.

```sh
jar=$(realpath bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar)
JAVA_TOOL_OPTIONS=-Daiwnios.mpCnt=1 AIWN_JVM_JAR="$jar" ./scripts/test-jvm.sh shell
JAVA_TOOL_OPTIONS=-Daiwnios.mpCnt=2 AIWN_JVM_JAR="$jar" ./scripts/test-jvm.sh shell
```

The [sound fixture](../tests/workload/JvmSound.HC) must return 143 after
the VFS fixture returns 139. A separate native smoke run checks the
native assembly, bounds and scheduler paths:

```sh
bazel test //tests:asm_sf_arg_warn_test //tests:native_bounds_check_test \
  //tests:native_mp_threads_test //tests:native_smoke_test
```

[The main CI workflow](../.github/workflows/ci.yml) calls the
[reusable JVM job](../.github/workflows/jvm.yml). It checks the AIR
checkout and the launcher, builds the desktop JAR from source, then runs
the [Tinkwanios prompt fixtures](../tests/compat/tinkwanios/README.md)
and the shell, Collision, Talons and Varoom in Xvfb. It uploads logs and
screenshots, not the JAR. Use `suite=jvm` for a focused run in that
workflow or `suite=all` for the whole matrix. The full JVM Bazel suite
above is a separate, deeper check; the CI desktop job does not run it.

## WebAssembly Build Pipeline

`scripts/build-wasm.sh` (wrapping `wasm/build.sh`) performs four stages:

1. **Native HCRT emitter** (`build-wasm/hcrt/`): Builds native `aiwnios` with `-DAIWN_BACKEND=AIR -DAIWN_WASM_HCRT=ON`.
2. **Bootstrap HCRT** (temp staging dir): Runs `aiwnios -db` against `Src/` to emit a single-module WebAssembly `HCRT2.BIN` (guest table base `0x100000`), validates `Errs:0`, and checks bundle integrity via `wasm/extract_bundle.py --check-hcrt`.
3. **Slim Emscripten runtime** (`build-wasm/runtime/` -> `build-wasm/site/`): Compiles the C/C++ runtime with `-DAIWN_BACKEND=AIR` and `--profiling-funcs` (no `--embed-file` bloat).
4. **Asset packaging**: Compresses `HCRT2.BIN` → `HCRT2.BIN.zst` (zstd -19) and packs `Src/`, `Doc/`, `Community/`, `Demo/`, and `PersonalMenu.DD` via `wasm/pack_assets.py` → `assets.pack.zst` (zstd -19).

The WASM build requires the `zstd` CLI on `PATH`. When serving the site, `.zst` files must be sent with `Content-Encoding: zstd` (the browser has no `DecompressionStream('zstd')`, but Chromium 123+ and Firefox 126+ decode that HTTP coding natively); `wasm/serve.py` adds the header when the client advertises zstd, and `wasm/run.html` fails loudly if the payload arrives undecoded.

## Headless Node.js WASM Test Harness

Instead of launching headless Chromium/Playwright for routine tests, `wasm/node_harness.js` executes `build-wasm/site/aiwnios.js` + `aiwnios.wasm` + `HCRT2.BIN.zst` + `assets.pack.zst` directly in Node.js with:

- A minimal DOM/Canvas/SDL2 shim capturing the 640×480 RGBA framebuffer
- Synthetic keyboard injection (`--keys Control+Alt+c`, `Control+m`, `Space`, etc.)
- Command queueing via `AiwnWasmRunText` (`--cmd '...'`)
- Zero-dependency PNG framebuffer export (`--png out.png`)
- Strict fatal/abort/exception exit codes

### Running the Suite

```sh
# Default acceptance suite:
./scripts/test-wasm.sh

# Single case or subset:
./scripts/test-wasm.sh boot varoom ctrl_m

# Custom ad-hoc command via node_harness.js:
node wasm/node_harness.js --site build-wasm/site \
  --cmd 'Print("Hello %d\n", 6*7);' --wait 2 --png /tmp/hello.png
```

### Included Cases

17 default cases: `boot`, `ed_personal`, `man_uf`, `uf_uf`, `callerrep`, `isfile-debug`, `depth-lines`, `ctrl_alt_c`, `ctrl_alt_x`, `ctrl_m`, `talons`, `varoom`, `zrun`, `mp_threads` (cross-core `JobQue`, atomic `lock` RMW contention, `LBts`/`LBtr` spinlock mutual exclusion & deadlock-freedom, concurrent `Spawn`/`Yield`/`Sleep` tasks, and cross-core `try`/`catch`), `aiwnios_help`, `xcaliber`, `after_egypt`.

---

## Native Regression & Comparison Tests

- **Quick native check**: `./scripts/test-native.sh`
- **Tinkwanios compiler cases**: `bazel test //tests:tinkwanios_tests`. See the [fixtures and expected outputs](../tests/compat/tinkwanios/README.md).
- **Stock comparison suite**: `tests/run.sh` compares working-tree `aiwnios` output against a stock build across `tests/t/*.HC`.
- **Targeted checks**: `tests/check_*.sh` verify assembler directives, relocations, debug info, register variables, and platform-specific codegen.

---

## Profiling

- **Prepared Ahead-of-Time Full-LTO (`scripts/build-native.sh --bootstrap --hcrt-lto`)**: `c/backend/hcrt_llvm_lto.inc` captures AIR directly as LLVM IR (`vendor/air/src/llvm_emit.c`), using `"frame-pointer"="all" noredzone` (`!opts->no_red_zone`), frame-relative GEP emission with frozen loads (`from_frame=1`), and `IET_IMM_I64` tail-call forwarders for `memmove`/`memcpy`/`memset` → host `MemCpy`/`MemSet`. `AIWN_HCRT_LLVM_EARLY_CAPTURE=1` captures post-lowering IR before AIR-side cleanups, and `AIWN_HCRT_LLVM_LEAN=1` skips AIR SCCP/SLP/RPO passes LLVM repeats. `mold` builds run `clang -flto=full + mold -Wl,-r`; non-`mold` builds compile the single module with `clang -O3 -march=native` (respecting QEMU CPUID feature masks).
- **WASM in browser**: Start `./scripts/serve-wasm.sh`, open `http://127.0.0.1:8114/wasm/run.html`, and run `Prof(0); ... ProfRep;` (uses Chrome's `Document-Policy: js-profiling` JS Self-Profiling API).
- **Repeatable browser CPU profiles**: With Python Playwright, Pillow and Chromium installed, run the following against the local server. It writes one DevTools `.cpuprofile` per phase (boot, Talons JIT, map/first terrain, and steady play), plus wall-time and hotspot summaries. Load the raw files in DevTools for call stacks. Repeat `--url` for two local builds and use `--timing-only` for an A/B run without sampling overhead. The profiler measures the page's main thread, not worker CPU or GPU time.

  ```sh
  python3 -B tests/workload/profile_wasm.py \
    --url http://127.0.0.1:8114/wasm/run.html \
    --out build-wasm/profiles --repeat 3
  ```

---

## AIR submodule

Aiwnios uses the single AIR checkout at `vendor/air` for both CMake and
Bazel. Initialize it before either build:

```sh
git submodule update --init --recursive
```

If this checkout previously used a different AIR URL, run
`git submodule sync --recursive` first. The submodule URL points to
[aiwnios/AIR](https://github.com/aiwnios/AIR). The branch hint in
[.gitmodules](../.gitmodules) is `main`, but a normal checkout follows
the exact commit stored in Aiwnios:

```sh
git rev-parse HEAD:vendor/air
git -C vendor/air rev-parse HEAD
```

The hashes should match. For example, Aiwnios `9ca2ee7` records AIR
`962e4e18`. Standalone AIR `c90714c` is a different snapshot: it lacks
the `jvm_guest_runtime_src` target required by
[the image build](../ports/jvm/runtime/BUILD.bazel). Use the pin rather than
substituting a sibling checkout.

## Bazel Build & Caching (Coexists with CMake)

The repository supports **Bazel 9 (Bzlmod)** alongside CMake, with pinned toolchains and persistent incremental caching configured in `.bazelrc` and `MODULE.bazel`:

- **Pinned toolchains**:
  - Bazel `9.3.3` (`.bazelversion`)
  - Emscripten `7.0.1` (`emsdk` with prebuilt WASM64 + `sdl2-mt` + `libmimalloc-mt` sysroot cache)
- **Incremental compilation & caching**:
  - Persistent local caches in `~/.cache/bazel-aiwnios-repo` and `~/.cache/bazel-aiwnios-disk` (compressed) survive `bazel clean` and branch switches.
  - Fine-grained `cc_library` targets under `c/`, `asm/`, and `vendor/`.
  - Default mode matches CMake's `-O3` / `opt-level=3` without LTO for sub-second incremental relinks; use `--config=release` for Clang full LTO + LLD (`--config=gcc-lto` for GCC LTO) or `--config=dev` for unoptimized `fastbuild`.
  - Put host-specific overrides (e.g. `startup --server_javabase=/usr/lib/jvm/java-21-openjdk` if your system defaults to JDK 27) in `.bazelrc.local` (gitignored).

The opt-in `air-bootstrap` profile runs the native `//:hcrt` action with strict
AIR, bounded CFG/loop analysis, slot SSA, LICM, and same-module AOT inlining.
The initial compiler built by `-b` uses LICM level 2; the HCRT AOT pass can
also use level 3. The settings apply only to that build action. The prepared
HCRT retains its optimized machine code, but runtime JIT and later `Cmp()`
calls do not run the added passes, even if the corresponding environment
variables are present. The ordinary AIR passes still run at runtime. Other build
profiles are unchanged.

### Common Bazel Commands

```sh
# Native AIR build + HCRT bootstrap
bazel build //:aiwnios //:hcrt

# Native optimized AIR bootstrap image; no extra optimization passes in runtime JIT
bazel build --config=air-bootstrap //:aiwnios //:hcrt
bazel test --config=air-bootstrap //tests:native_air_bootstrap_test

# Clang + full LTO + mold release build (matches CMake AIWN_LTO=ON)
bazel build --config=clang --config=release //:aiwnios

# Pinned Emscripten 7.0.1 WASM64 site:
#   --config=wasm-dev     (no LTO, fast incremental development links)
#   --config=wasm-release (full LTO, alias --config=wasm, used by CI/CD & GitHub Pages)
bazel build --config=wasm-dev //:wasm_site
bazel build --config=wasm-release //:wasm_site

# Cross-compilation from Linux x86_64 host:
#   Pass SDL2 sysroot include/lib paths via --copt=-I... --linkopt=-L... as needed.
bazel build --config=win64 //:aiwnios
bazel build --config=riscv64 //:aiwnios
bazel build --config=arm64 //:aiwnios

# Native + AIR unit tests
bazel test //...

# Headless Node.js WASM64 boot test (or run full suite with AIWN_WASM_SITE=bazel-bin/wasm_site ./scripts/test-wasm.sh)
bazel test --config=wasm //tests:wasm_boot_test

# LibFuzzer + ASan/UBSan suite covering c/ (11 targets, incl. 4-thread MT fuzzers)
./scripts/fuzz-c.sh 10                         # 10s per target across all 11 fuzzers
./scripts/fuzz-c.sh 60 fuzz_mem_mt fuzz_fs_vfs # targeted multithreaded fuzzing
./scripts/fuzz-c.sh --tsan 30 fuzz_mem_mt      # ThreadSanitizer build (--config=fuzz-tsan)
bazel build --config=fuzz //tests/fuzz:fuzz_lzw
```
