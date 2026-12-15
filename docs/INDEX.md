# Aiwnios Documentation Index

Central hub for human developers and AI coding agents working on Aiwnios.

## Quickstart

```sh
# Build & verify WebAssembly (slim 1.7 MB wasm + gzipped assets)
./scripts/build-wasm.sh
./scripts/test-wasm.sh            # 12-case headless Node.js suite (no browser!)
./scripts/serve-wasm.sh           # Open http://127.0.0.1:8114/wasm/run.html

# Build & verify native MIR runtime
./scripts/test-native.sh          # Builds build-native/aiwnios + -db bootstrap + smoke test
./scripts/bench-native.sh         # perf stat on native MIR bootstrap
```

## Core Guides

- **[BUILD_AND_TEST.md](BUILD_AND_TEST.md)** — All build scripts (`scripts/`), headless Node.js WASM test harness, native test suites, serving, and profiling.
- **[CRANELIFT_PERFORMANCE.md](CRANELIFT_PERFORMANCE.md)** · Native codegen comparison and WASM backend limits.
- **[WASM_SIMD_PERFORMANCE.md](WASM_SIMD_PERFORMANCE.md)** — Measured MIR memory intrinsics and indexed-frame conversion.
- **[WASM_JIT_PERFORMANCE.md](WASM_JIT_PERFORMANCE.md)** — Runtime JIT optimization and checksum-checked execution benchmarks.
- **[WASM_PERFORMANCE.md](WASM_PERFORMANCE.md)** — Browser boot, JIT, map creation and rendering hotspot measurements.
- **[ARCHITECTURE.md](ARCHITECTURE.md)** : Compiler pipeline (HolyC -> MIR/Cranelift -> native/WASM), MIR backend layout, and platform runtime isolation.
- **[WASM_ARCHITECTURE.md](WASM_ARCHITECTURE.md)** : Deep dive into NATIVE wasm64 (runtime JIT inside WebAssembly, worker `table64` late-linking, JSPI task stacks, `exnref` exceptions, timer-driven break polling, and fast FFI).
- **[JVM_PORT.md](JVM_PORT.md)** — JVM AOT and JIT architecture, compatibility status, build and private publishing.
- **[HOLYC_JVM.md](HOLYC_JVM.md)** — Export HolyC functions, modules and native-interop fixtures to JVM classes.
- **[HCRT_JVM_STARTUP_PROBE.md](HCRT_JVM_STARTUP_PROBE.md)** — Reproduce the verified startup prefix; not full HCRT boot.
- **[JVM_VIDEO_HOST.md](JVM_VIDEO_HOST.md)** — JVM PAL8 framebuffer, Swing frontend, and managed keyboard/mouse callbacks.
- **[JVM_DATA_HEAP.md](JVM_DATA_HEAP.md)** — Bounded JVM data allocator and native differential oracle.
- **[TASKS.md](TASKS.md)** — Structured engineering roadmap, completed milestones, active work, and backlog with verification criteria.

## Repository Layout

| Path | Purpose |
|---|---|
| `c/` | C/C++ runtime, HolyC parser, flat CIR (`c/cir.h`), MIR backend (`c/backend.c`, `c/backend/`), Cranelift bridge (`c/cl_bridge.c`), WASM state/FFI (`c/wasm_state.c`), platform backends (`c/platform/`) |
| `cranelift_backend/` | Optional Rust/Cranelift codegen backend (native x86_64/AArch64/RV64) |
| `vendor/mir/` | Vendored strict C++17 MIR compiler + Abseil aegraph mid-end + x86_64/AArch64/RV64/WASM64 backends |
| `vendor/abseil/` | Trimmed Abseil C++ subset (`flat_hash_map`/`set`, `InlinedVector`, `Hash`, `string_view`, `algorithm`) |
| `Src/` | HolyC kernel & standard library sources (bootstrapped into `HCRT2.BIN`) |
| `Demo/`, `Doc/`, `Community/` | Runtime assets, documentation, demos, and games (packed into `assets.pack.gz` for WASM) |
| `wasm/` | WebAssembly runtime glue (`runtime_glue.js`), browser entry (`run.html`), Node harness (`node_harness.js`), asset packer (`pack_assets.py`), server (`serve.py`) |
| `scripts/` | Developer entrypoints for building, testing, serving, benchmarking, and cleaning |
| `tests/` | Native/GUI/browser HolyC regression, Talons, workload, and stock-comparison test suites |
| `docs/` | Maintained documentation (`INDEX.md`, `BUILD_AND_TEST.md`, `ARCHITECTURE.md`, `TASKS.md`, performance notes) |
