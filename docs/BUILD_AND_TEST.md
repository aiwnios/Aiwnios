# Build, Test & Profiling Guide

All routine workflows are compartmentalized under `scripts/`. Every build is **out-of-tree** (`build-native/` or `build-wasm/`) so the repository root stays clean.

## Prerequisites

- **Native build**: C/C++ compiler (GCC or Clang), `cmake`, `SDL2` dev headers, `python3`.
- **WebAssembly build**: Emscripten 7.0.1 (`emcmake`/`emcc` on `PATH` — `scripts/build-wasm.sh` auto-sources `/etc/profile.d/emscripten.sh` on Arch Linux).
- **Headless WASM tests**: Node.js v24+ (tested on v26.14.0; no browser required).
- **Browser play**: Chromium/Chrome or Firefox supporting `memory64`, `multi_memory`, `threads`, `exnref`, `simd128`, `relaxed_simd`, `tail_call`, and `JSPI`.

---

## Scripts Reference

| Script | Purpose |
|---|---|
| `scripts/build-native.sh [--backend MIR\|CRANELIFT] [--bootstrap]` | Build native `build-native/aiwnios` (`--bootstrap` also emits & verifies `HCRT2.BIN` with `Errs:0`). |
| `scripts/test-native.sh [--backend MIR\|CRANELIFT] [--talons] [--workloads]` | Build native binary, run `-db` bootstrap, JIT smoke, multicore (`t_mp_threads.HC`), and optional headless Talons/workload suites. |
| `scripts/test-riscv64.sh [--backend MIR\|CRANELIFT] [--talons]` | Cross-build RV64GC and run `qemu-riscv64` 2× bootstrap, ABI/AOT/atomics/multicore, and optional Talons suite. |
| `scripts/bench-native.sh [REPEATS]` | Run `perf stat` (or wall-clock timing) on native MIR bootstrap (`-db`). |
| `scripts/build-wasm.sh [BUILD_DIR]` | Build native WASM-HCRT emitter, bootstrap `HCRT2.BIN.gz`, compile slim `aiwnios.wasm`, and pack `assets.pack.gz` into `build-wasm/site/`. |
| `scripts/test-wasm.sh [CASE ...]` | Run the headless Node.js regression suite (all 12 cases or named subsets). |
| `scripts/serve-wasm.sh [PORT] [SITE]` | Serve `build-wasm/site/` with COOP/COEP + `Document-Policy: js-profiling` headers. |
| `scripts/ci-local.sh` | Run local multi-target CI checks (Linux GNU/Clang, Win64, RV64, WASM, GUI/Browser). |
| `scripts/clean.sh` | Remove `build-wasm/`, `build-native/`, `tests/new/`, `tests/stk/`, and any stray root binaries. |

---

## WebAssembly Build Pipeline

`scripts/build-wasm.sh` (wrapping `wasm/build.sh`) performs four stages:

1. **Native HCRT emitter** (`build-wasm/hcrt/`): Builds native `aiwnios` with `-DAIWN_BACKEND=MIR -DAIWN_WASM_HCRT=ON`.
2. **Bootstrap HCRT** (temp staging dir): Runs `aiwnios -db` against `Src/` to emit a single-module WebAssembly `HCRT2.BIN` (~8,482 functions at `0x100000`), validates `Errs:0`, and checks bundle integrity via `wasm/extract_bundle.py --check-hcrt`.
3. **Slim Emscripten runtime** (`build-wasm/runtime/` -> `build-wasm/site/`): Compiles the C/C++ runtime with `-DAIWN_BACKEND=MIR` and `--profiling-funcs` (no `--embed-file` bloat).
4. **Asset packaging**: Compresses `HCRT2.BIN` → `HCRT2.BIN.gz` (gzip -6) and packs `Src/`, `Doc/`, `Community/`, `Demo/`, and `PersonalMenu.DD` via `wasm/pack_assets.py` → `assets.pack.gz`.

### Typical Output Sizes (`build-wasm/site/`)

| File | Size | Notes |
|---|---|---|
| `aiwnios.wasm` | **~1.7 MB** | Slim C/C++ runtime + MIR JIT (down from 69 MB before asset externalization) |
| `aiwnios.js` | **~300 KB** | Emscripten loader + `wasm/runtime_glue.js` |
| `HCRT2.BIN.gz` | **~3.8 MB** | Gzipped single-bundle WASM kernel (15.1 MB uncompressed) |
| `HCRT2.DBG.Z` | **~126 KB** | Compressed debug symbols (`CallerRep`, `Uf`, `Man`) |
| `assets.pack.gz` | **~21 MB** | Gzipped runtime filesystem (59.4 MB raw; largest items are `Community/TOOM` and `Src/ACDefs.DATA`) |

---

## Headless Node.js WASM Test Harness

Instead of launching headless Chromium/Playwright for routine tests, `wasm/node_harness.js` executes `build-wasm/site/aiwnios.js` + `aiwnios.wasm` + `HCRT2.BIN.gz` + `assets.pack.gz` directly in Node.js with:

- A minimal DOM/Canvas/SDL2 shim capturing the 640×480 RGBA framebuffer
- Synthetic keyboard injection (`--keys Control+Alt+c`, `Control+m`, `Space`, etc.)
- Command queueing via `AiwnWasmRunText` (`--cmd '...'`)
- Zero-dependency PNG framebuffer export (`--png out.png`)
- Strict fatal/abort/exception exit codes

### Running the Suite

```sh
# All 12 acceptance cases (~60 seconds total):
./scripts/test-wasm.sh

# Single case or subset:
./scripts/test-wasm.sh boot varoom ctrl_m

# Custom ad-hoc command via node_harness.js:
node wasm/node_harness.js --site build-wasm/site \
  --cmd 'Print("Hello %d\n", 6*7);' --wait 2 --png /tmp/hello.png
```

### Included Cases

`boot`, `ed_personal`, `man_uf`, `uf_uf`, `callerrep`, `ctrl_alt_c`, `ctrl_alt_x`, `ctrl_m`, `talons`, `varoom`, `zrun`, `mp_threads` (cross-core `JobQue`, atomic `lock` RMW contention, `LBts`/`LBtr` spinlock mutual exclusion & deadlock-freedom, concurrent `Spawn`/`Yield`/`Sleep` tasks, and cross-core `try`/`catch`).

---

## Native Regression & Comparison Tests

- **Quick native check**: `./scripts/test-native.sh`
- **Stock comparison suite**: `tests/run.sh` compares working-tree `aiwnios` output against a stock build across `tests/t/*.HC`.
- **Targeted checks**: `tests/check_*.sh` verify assembler directives, relocations, debug info, register variables, and platform-specific codegen.

---

## Profiling

- **Native MIR bootstrap**: `./scripts/bench-native.sh 5` (~3.07s task-clock / 12.15B cycles / 22.28B instructions on x86_64 GCC LTO after `get_def` dense table, `_MIR_insn_out_mask`, `_MIR_new_temp_func_reg`, and `eg_scratch` reuse).
- **WASM in browser**: Start `./scripts/serve-wasm.sh`, open `http://127.0.0.1:8114/wasm/run.html`, and run `Prof(0); ... ProfRep;` (uses Chrome's `Document-Policy: js-profiling` JS Self-Profiling API).
- **Repeatable browser CPU profiles**: With Python Playwright, Pillow and Chromium installed, run the following against the local server. It writes one DevTools `.cpuprofile` per phase (boot, Talons JIT, map/first terrain, and steady play), plus wall-time and hotspot summaries. Load the raw files in DevTools for call stacks. Repeat `--url` for two local builds and use `--timing-only` for an A/B run without sampling overhead. The profiler measures the page's main thread, not worker CPU or GPU time.

  ```sh
  python3 -B tests/workload/profile_wasm.py \
    --url http://127.0.0.1:8114/wasm/run.html \
    --out build-wasm/profiles --repeat 3
  ```

---

## AIR submodule

Aiwnios builds against the headers from `vendor/air`. Published checkouts
require `git submodule update --init --recursive` before using Bazel or CMake.
For a local AIR repository, use the local checkout as the submodule URL:

```sh
git submodule init vendor/air
git config submodule.air.url /absolute/path/to/air
git -c protocol.file.allow=always submodule update vendor/air
```

The recorded `../air.git` URL is for the sibling remote once AIR is published.
Publish the pinned AIR commit before publishing the parent change. AIR's
standalone C library and tests can be built from its repository; Aiwnios
includes the same backend headers directly for the in-place compile path.

## Bazel Build & Caching (Coexists with CMake)

The repository supports **Bazel 9 (Bzlmod)** alongside CMake, with pinned toolchains and persistent incremental caching configured in `.bazelrc` and `MODULE.bazel`:

- **Pinned toolchains**:
  - Bazel `9.3.3` (`.bazelversion`)
  - Rust `nightly/2026-11-06` edition 2024 (`rules_rust` + `crate_universe` resolving `cranelift_backend/Cargo.lock` directly without Cargo)
  - Emscripten `7.0.1` (`emsdk` with prebuilt WASM64 + `sdl2-mt` + `libmimalloc-mt` sysroot cache)
- **Incremental compilation & caching**:
  - Persistent local caches in `~/.cache/bazel-aiwnios-repo` and `~/.cache/bazel-aiwnios-disk` (compressed) survive `bazel clean` and branch switches.
  - Pipelined Rust compilation (`--@rules_rust//rust/settings:pipelined_compilation=True`) and fine-grained `cc_library` targets under `c/`, `asm/`, and `vendor/`.
  - Default mode matches CMake's `-O3` / `opt-level=3` without LTO for sub-second incremental relinks; use `--config=release` for Clang full LTO + LLD (`--config=gcc-lto` for GCC LTO) or `--config=dev` for unoptimized `fastbuild`.
  - Put host-specific overrides (e.g. `startup --server_javabase=/usr/lib/jvm/java-21-openjdk` if your system defaults to JDK 27) in `.bazelrc.local` (gitignored).

The opt-in `air-bootstrap` profile runs the native `//:hcrt` action with strict
AIR, bounded CFG/loop analysis, slot SSA, LICM, and same-module AOT inlining.
The initial compiler built by `-b` uses LICM level 2; the HCRT AOT pass can
also use level 3. The settings apply only to that build action. The prepared
HCRT retains its optimized machine code, but runtime JIT and later `Cmp()`
calls do not run the added passes, even if the corresponding environment
variables are present. The existing fast AIR passes remain available when AIR
is selected for runtime. Plain MIR, Cranelift and Wasm build profiles are
unchanged.

### Common Bazel Commands

```sh
# Native MIR build + HCRT bootstrap
bazel build //:aiwnios //:hcrt

# Native optimized AIR bootstrap image; no extra optimization passes in runtime JIT
bazel build --config=air-bootstrap //:aiwnios //:hcrt
bazel test --config=air-bootstrap //tests:native_air_bootstrap_test

# Native Cranelift build (Bazel-native Rust) + HCRT bootstrap
bazel build --config=cranelift //:aiwnios //:hcrt

# Clang + full LTO + LLD release build (matches CMake AIWN_LTO=ON)
bazel build --config=clang --config=release //:aiwnios

# Pinned Emscripten 7.0.1 WASM64 site:
#   --config=wasm-dev     (no LTO, fast incremental development links)
#   --config=wasm-release (full LTO, alias --config=wasm, used by CI/CD & GitHub Pages)
bazel build --config=wasm-dev //:wasm_site
bazel build --config=wasm-release //:wasm_site

# Cross-compilation from Linux x86_64 host (C/C++/asm + pinned Rust cross-targets):
#   Pass SDL2 sysroot include/lib paths via --copt=-I... --linkopt=-L... as needed.
bazel build --config=win64 //:aiwnios
bazel build --config=win64 --config=cranelift //:aiwnios
bazel build --config=riscv64 //:aiwnios
bazel build --config=arm64 //:aiwnios

# Native + Rust unit tests (MIR or Cranelift)
bazel test //...
bazel test --config=cranelift //...

# Headless Node.js WASM64 boot test (or run full suite with AIWN_WASM_SITE=bazel-bin/wasm_site ./scripts/test-wasm.sh)
bazel test --config=wasm //tests:wasm_boot_test

# LibFuzzer + ASan/UBSan suite covering c/ (10 targets, incl. 4-thread MT fuzzers)
./scripts/fuzz-c.sh 10                         # 10s per target across all 10 fuzzers
./scripts/fuzz-c.sh 60 fuzz_mem_mt fuzz_fs_vfs # targeted multithreaded fuzzing
./scripts/fuzz-c.sh --tsan 30 fuzz_mem_mt      # ThreadSanitizer build (--config=fuzz-tsan)
bazel build --config=fuzz //tests/fuzz:fuzz_lzw
```
