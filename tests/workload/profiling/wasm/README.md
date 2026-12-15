# Aiwnios Wasm profiling

This directory runs against the existing Aiwnios Node harness and a prebuilt native HCRT emitter. It does not rebuild C, upload data, or modify Aiwnios. Run each measurement in a fresh output directory; keep the two builds and their exact hashes beside the results.

## Native HCRT AOT

```sh
./profile_aot.py --repo ~/workspace/Aiwnios --emitter /path/to/wasm-hcrt/aiwnios \
  --backend air-strict --out runs/air-aot
./profile_aot.py --repo ~/workspace/Aiwnios --emitter /path/to/wasm-hcrt/aiwnios \
  --backend mir --out runs/mir-aot
```

This clocks the complete native `aiwnios -db` process in a fresh stage, outside source copy, validation and compression. The image validator must pass, and the log must contain `Errs:0`. Run a separate strict AIR diagnostic with `--trace` to validate ownership for **every** expected HCRT function and report any fallback/rejection. Don't mix trace-on timing with trace-off timing. To profile C compilation itself, use a separate harness.

## Guest JIT / Wasm runtime

For JIT attribution, run MIR and strict AIR on the **same site**. For AOT comparisons, hold the guest JIT backend fixed and use matched runtime JS/Wasm/assets with different HCRT images. Repeat in alternating order on the same host and pinned CPUs; never compare Node over QEMU to native Node. Timing runs should be sequential; CPU sampling and API diagnostics are separate runs.

```sh
R="$HOME/workspace/Aiwnios"
SITE=/path/to/site
./profile.py --repo "$R" --site "$SITE" --out runs/air-warm \
  --jit air-strict --mode baseline --check-jit-bench -- \
  --cmd '#include "/WasmProfilerBench.HC"; JitBench;' \
  --mount "$R/tests/workload/jit_bench.HC:/WasmProfilerBench.HC" \
  --expect-file '/JitBenchResult:3107389038' --expect-file '/JitBenchResult:179819131' \
  --quiet --timeout 20 --wait 6
```

Repeat with `--jit mir`, and separately with `--mode cpu-profile` (the `*.cpuprofile` files are one per isolate, examined with Chrome DevTools or `./cpu_summary.py runs/air-profile/*.cpuprofile`). Phase 0 of the fixture is the branch loop, phase 1 is the leaf loop; the first result of each phase is not a steady-state measurement and should be reported separately. Every line contains phase, sample, checksum and guest seconds. These checksum literals are specific to the current fixture at the time of writing.

```sh
./profile.py --repo "$R" --site "$SITE" --out runs/cold-api \
  --jit air-strict --mode api -- \
  --cmd '#include "/WasmProfilerCold.HC"; WasmProfileCold;' \
  --mount "$PWD/cold_probe.HC:/WasmProfilerCold.HC" \
  --mount "$R/tests/workload/jit_bench.HC:/WasmProfilerPayload.HC" \
  --expect-file '/WasmProfilerCold:BENCH_MARK cold_guest_load_seconds' \
  --finish-file /WasmProfilerCold --quiet --timeout 20
```

`--finish-file` needs the newer Node harness; use `--wait 3` on older harnesses. The cold probe compiles functions never called by the probe (the driver itself is already loaded). It measures guest file load, lex/parse, code emission, and engine linking together, **not guest emission alone**. In API mode, inspect `wasm-api.json` for timestamped `Module` and `Instance` constructors and their linked IDs. For HCRT in the real loader, `WebAssembly.instantiate(bytes,...)` is a *combined* time. These host API timings exclude guest code emission; overlap and V8 tier-up make it invalid to subtract aggregate API time from guest elapsed. The preload only sees the main isolate, leaves unknown caller sites as unknown, and does not measure work queued after an API returns. Imported code can run inside instantiation; that time remains in the call.

`run.json` records hashes, runtime capability probes, requested backend, guest markers, and observed AIR ownership/fallback/rejection. A site hash doesn't prove its backend; use `--aot-run` with the AOT run JSON to match the exact uncompressed image SHA-256; standalone `--aot-trace` is unverified provenance. Missing trace lines are not proof of MIR ownership. Use harness `--expect-all-air-jit` when a workload can record concrete table indices. Baseline means no extra profiler, not silent AIR diagnostics. Paired whole-process elapsed includes the harness wait timer; use fixture-level time for execution. Diagnostic timing and V8 profiles can perturb performance and cannot prove a benchmark win by themselves.
