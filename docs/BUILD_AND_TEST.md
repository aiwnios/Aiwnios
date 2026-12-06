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

1. **Native HCRT emitter** (`build-wasm/hcrt/`): Builds native `aiwnios` with `-DAIWN_BACKEND=${AIWN_HCRT_BACKEND:-MIR} -DAIWN_WASM_HCRT=ON`. MIR is the default for fast dev rebuilds; set `AIWN_HCRT_BACKEND=CRANELIFT` (or `AIWN_BACKEND=CRANELIFT`) for smaller, faster Cranelift WASM output.
2. **Bootstrap HCRT** (temp staging dir): Runs `aiwnios -db` against `Src/` to emit a single-module WebAssembly `HCRT2.BIN` (~8,482 functions at `0x100000`), validates `Errs:0`, and checks bundle integrity via `wasm/extract_bundle.py --check-hcrt`.
3. **Slim Emscripten runtime** (`build-wasm/runtime/` → `build-wasm/site/`): Compiles the C/C++ runtime with `-DAIWN_BACKEND=${AIWN_WASM_BACKEND:-MIR}` and `--profiling-funcs` (no `--embed-file` bloat). Setting `AIWN_WASM_BACKEND=CRANELIFT` compiles `cranelift_backend` for `wasm64-unknown-unknown` (`-Z build-std=std,panic_abort`) so the in-browser JIT also uses Cranelift.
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
