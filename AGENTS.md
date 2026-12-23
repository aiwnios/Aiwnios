# Agent & Contributor Guide

Read **[docs/INDEX.md](docs/INDEX.md)** first for the repository map, build/test scripts, architecture, and roadmap.

## Key Commands

| Task | Command |
|---|---|
| Build WebAssembly (slim ~1.45 MB runtime + zstd assets) | `./scripts/build-wasm.sh` |
| Run 17-case headless Node.js WASM test suite (no browser) | `./scripts/test-wasm.sh` |
| Run single WASM test case | `./scripts/test-wasm.sh varoom` |
| Build & verify native AIR (`-db` bootstrap + JIT smoke) | `./scripts/test-native.sh` |
| Benchmark native AIR bootstrap (`perf stat`) | `./scripts/bench-native.sh` |
| Serve WASM locally (COOP/COEP + `js-profiling`) | `./scripts/serve-wasm.sh` |
| Clean build & test artifacts | `./scripts/clean.sh` |

## Engineering Rules

1. **Keep the root clean**: Always build out-of-tree (`build-native/`, `build-wasm/`) using `scripts/`. Never commit binaries (`aiwnios`, `*.wasm`, `HCRT2.BIN*`, `*.pack.gz`, `*.pack.zst`, `*.log`).
2. **Test WASM headlessly first**: Use `./scripts/test-wasm.sh` (Node.js v24+, `wasm/node_harness.js`) rather than launching browsers for routine verification.
3. **No shortcuts or precompiled game hacks**: All games and demos (`Talons`, `Varoom`, `zRun`, `TOOM`, etc.) live as runtime assets in `assets.pack.zst` and compile on demand via JIT.
4. **Update `docs/TASKS.md`** when completing milestones or discovering new tasks.
5. **Preserve debugability**: Keep `--profiling-funcs` in `CMakeLists.txt` so `CallerRep` and `ProfRep` retain function names.
6. **Signed commits**: Always commit with `git commit --signoff -S`.
