# Aiwnios Documentation Index

Central hub for human developers and AI coding agents working on Aiwnios.

## Quickstart

```sh
# Build & verify WebAssembly (slim 1.7 MB wasm + gzipped assets)
./scripts/build-wasm.sh
./scripts/test-wasm.sh            # 11-case headless Node.js suite (no browser!)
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
- **[ARCHITECTURE.md](ARCHITECTURE.md)** — Compiler pipeline (HolyC → MIR → native/WASM), WASM runtime & FFI design, timer-driven break polling, and asset packaging.
- **[TASKS.md](TASKS.md)** — Structured engineering roadmap, completed milestones, active work, and backlog with verification criteria.

## Repository Layout

| Path | Purpose |
|---|---|
| `c/` | C/C++ runtime, HolyC parser, MIR backend entry and phases (`c/backend.c`, `c/backend/`), WASM state/FFI (`c/wasm_state.c`), platform backends (`c/platform/`) |
| `vendor/mir/` | Vendored MIR compiler + custom x86_64/aarch64/WASM backends (`mir-gen-wasm.c`) |
| `Src/` | HolyC kernel & standard library sources (bootstrapped into `HCRT2.BIN`) |
| `Demo/`, `Doc/`, `Community/` | Runtime assets, documentation, demos, and games (packed into `assets.pack.gz` for WASM) |
| `wasm/` | WebAssembly runtime glue (`runtime_glue.js`), browser entry (`run.html`), Node harness (`node_harness.js`), asset packer (`pack_assets.py`), server (`serve.py`) |
| `scripts/` | Developer entrypoints for building, testing, serving, benchmarking, and cleaning |
| `tests/` | Native HolyC regression and stock-comparison test suite |
| `docs/` | Maintained documentation (`INDEX.md`, `BUILD_AND_TEST.md`, `ARCHITECTURE.md`, `TASKS.md`) and historical notes (`docs/archive/`) |

## Historical Notes

Older port logs, design investigations, and status journals (AArch64, BSD, Cranelift, early WASM bring-up, `DEVLOG.md`, `WASM_STATUS.md`) are preserved in `docs/archive/` to keep the repository root clean.
