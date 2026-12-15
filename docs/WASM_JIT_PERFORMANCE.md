# WASM JIT execution

> Historical MIR results. See [Wasm architecture](WASM_ARCHITECTURE.md)
> for the current AIR pipeline. These numbers do not characterize AIR.


These changes are in the runtime and emitter. No demos, games, or stock
HolyC source files were changed.

- **Dispatch:** Control-flow-heavy runtime JIT bodies use a bounded
  `br_table` over the existing MIR instruction PCs. Straight-line code
  falls through and only actual transfers redispatch. Small and unusually
  large functions, computed jumps, and AOT bundles retain the prior path.
  Task continuation and exception PCs keep the same representation.
- **Emission and linking:** Copy whole byte ranges when making sections;
  free the section/body/register-map storage after emitting the module;
  drop the unused sparse local-map entry in runtime JIT; reuse the JSPI
  wrappers within each worker. The table index and resume global still
  belong to each individual instance. This also fixes emitter scratch
  accumulating over successive JIT compilations.

## Measurements

Five complete alternating A/B pairs on Chrome for Testing 158.0.8127.107,
Linux/Ryzen 7 7745HX, with four reported guest cores. Same HCRT and assets.
Medians of the five fresh sessions:

| Work | Baseline | Optimized |
|---|---:|---:|
| Whole 12-iteration workload, including warm-up | 5,514 ms | 3,433 ms |
| Warm execution: 16 million calls to a generated leaf | 710 ms | 332 ms |
| Warm execution: 1 million calls to an eight-step branch-heavy routine | 203 ms | 203 ms |
| Compile/load 400 functions | 263 ms | 249 ms |
| Browser navigation to guest command readiness | 3,123 ms | 3,504 ms |

All 120 timed iterations matched the independently computed checksums.
The whole workload took 38% less wall time and the hot call loop took 53%
less. The branch-heavy callee case did not show a win. Compile latency was
variable and the boot median was slower in this sample (overlapping ranges;
one optimized boot took 4,745 ms). This is an execution win for these
workloads, not evidence of faster cold boot. The prior [profile](WASM_PERFORMANCE.md)
also found that Talons spends much of its steady CPU time in drawing
primitives in the AOT image, which this JIT change does not recompile.

### Unmodified Talons

Two additional alternating pairs used the stock Talons file from the same
asset pack, a fixed seed, and no edits to the game or inserted markers.
Measured from the launch command to the first browser screenshot showing
the world colors (a presentation proxy, not a pure JIT timer):

| Pair | Baseline | Optimized |
|---|---:|---:|
| 1 | 8.07 s | 4.82 s |
| 2 | 7.41 s | 5.08 s |

The game responded to Escape and returned in all four runs. The following
3.5-second draw counts varied with the live scene; they do not establish a
steady FPS win. Raw observations are in `build-wasm/jit-audit/unchanged-talon.log`.

All 12 Node acceptance cases and the new `jit-dispatch` case passed. The
two pixel oracles, the file/document workload, and 12 more independent
cold boots also passed. Raw timings are under `build-wasm/jit-audit/`.

## Reproduce

Serve both builds with the same HCRT and assets. This runner measures
command readiness, compiling 400 generated HolyC functions, and running
two checksum-checked workloads. Each fresh context runs six iterations per
workload. The first is excluded from the warm medians, but is included in
whole-workload wall time. Each pair alternates which build runs first.

```sh
python3 -B tests/workload/bench_jit.py \
  --url http://127.0.0.1:8114/baseline/wasm/run.html \
  --url http://127.0.0.1:8114/final/wasm/run.html \
  --out build-wasm/jit-timings.jsonl --repeat 5
AIWN_WASM_SITE=build-wasm/site ./scripts/test-wasm.sh jit-dispatch workloads
```

The `jit-dispatch` case exercises conditionals, a loop, yields, an exception
thrown by another generated function, and the computed-switch fallback.
The binary size of the runtime in this comparison went from 1,707,380 to
1,759,392 bytes (+3.0%, before compression).
