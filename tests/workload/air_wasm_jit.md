# HolyC AIR code generation on Wasm64

Set `Module.aiwnAirJit = true` before runtime initialization, or use
`--air-jit` with the Node harness. AIR supports loops with cooperative
polling, integer atomics, literal strings, function-local statics, packed
HolyC varargs, frame-address arguments, guest and host ABI dispatch, and
HolyC exception continuations. Calls reserve the caller's frame until
the callee returns or unwinds. The runtime can link a compiled target
on demand when it is absent from a worker's table.

AIR remains opt-in. `--air-jit-strict` rejects unsupported functions
instead of using MIR. Native inline assembly is not a Wasm operation.

For HCRT, `AIWN_AIR_WASM_AOT=1` on the native Wasm image producer selects
AIR bodies for both named functions and top-level statements. The bundle
container and runtime linker are shared with the existing build.
`AIWN_AIR_WASM_AOT_STRICT=1` rejects unsupported functions rather than
using MIR. `AIWN_AIR_WASM_AOT_TRACE=1` prints ownership, indices and
fallback reasons.

Build and test on Node with the Emscripten toolchain on PATH:

```sh
AIWN_AIR_WASM_AOT_STRICT=1 wasm/build.sh build-wasm
bash tests/workload/run_air_wasm_jit.sh build-wasm/site /tmp/air-wasm-jit
python3 tests/workload/run_wasm.py --site build-wasm/site \
    --out /tmp/air-wasm-workloads --air-jit-strict
```

The first harness runs the ABI fixture with AIR off and with strict AIR
JIT on against the same AOT image, checks the results, and verifies actual
AIR ownership of every listed table entry. The second runs the utility
and raster workloads and compares both rendered palettes pixel for pixel.

## Local verification

Strict HCRT AOT emitted all 8,484 entries through AIR. Node v26.14.0
passed strict JIT boot, the 13-entry ABI fixture, the exception/dispatch
fixture, utilities, both raster checks (zero differing pixels), and a
Talons smoke with repeated arrow inputs. These are not browser or
game-performance measurements.

Three sequential, alternating-order builds used the same Release native
emitter and fresh output directories. With tracing off, median `-db` wall
time was 5.06 s for MIR and 2.94 s for AIR. Raw Wasm bundle size was
14,623,959 bytes for MIR and 7,377,243 bytes for AIR, excluding assets and
the Emscripten runtime.

## Full acceptance matrix

To require AIR for both stages in the Bazel boot test:

```sh
bazel test --config=wasm --action_env=AIWN_AIR_WASM_AOT_STRICT=1 \
    --test_env=PATH --test_env=AIWN_WASM_TEST_AIR_STRICT=1 //tests:wasm_boot_test
AIWN_WASM_SITE="$PWD/bazel-bin/wasm_site" AIWN_WASM_TEST_AIR_STRICT=1 \
    scripts/test-wasm.sh
AIWN_WASM_SITE="$PWD/bazel-bin/wasm_site" AIWN_WASM_TEST_AIR_STRICT=1 \
    scripts/test-wasm.sh jit-dispatch workloads boot-stress
```

Serve that site with `scripts/serve-wasm.sh` and add
`--air-jit-strict --require-webgl` to the browser runner. The optional
`--case air-jit` also verifies the 13 ABI fixture addresses against
the compiler's emitted-ownership events. For real clipboard coverage,
use the X11 helper and isolated Xvfb setup in `tests/README.md`.
An engine that fails the page's feature checks has not run any Aiwnios
code; do not count it as a pass or as an AIR miscompile.

The December 10 acceptance run also passed the strict Bazel boot test
with AIR `871ce02`. Node passed the multicore test at 16 guest cores,
12 cold boots, the three exact workloads, and all acceptance cases
across the initial run and retries. Chromium 148 rendered both raster
oracles through WebGL with zero differing pixels and verified ownership
of all 13 ABI fixture functions. Its standalone disk UI case verified
gzip/raw round trips and rejection of truncation with browser-seeded
fixtures; the full guest-command disk and native clipboard cases
remain unverified. The instrumented Talons restart stalled at
`panel-workers` on both strict AIR and all-MIR Chromium controls after
the left/right roll checks passed.
