# Compiler locality on Elbrus E8C2

E8C2 Linux cache geometry reports 256-byte L1 instruction lines, 32-byte
L1 data lines, and 64-byte L2 lines. Data alignment must use the data
geometry; the instruction line size is relevant to generated code layout
and instruction prefetch instead.

## AIR's small dominator tree

AIR's Apter-style CFG helper has a 64-entry column of 64-bit path masks
(512 bytes). The immediate dominators are separately stored as 8-bit
indices, not pointer-linked nodes. The CFG analyzer reuses its DFS
scratch storage for the path-mask column and finds common dominators by
intersecting masks. No pointer-chasing redesign was needed for this test.

Four native LCC 1.29.16 objects in a single driver differed only in the
local DFS/tree scratch union's alignment: stock natural (8), 32, 64 or
256 bytes. All four exactly matched the CFG result for 256 generated
graphs. On E8C2 CPU 31, eight samples of 65,536 CFG analyses per shape
and layout alternated order after warm-up. These medians are ns per
analysis, not full application compile time:

| Blocks | Stock | 32 B | 64 B | 256 B |
| ---: | ---: | ---: | ---: | ---: |
| 7 | 713.42 | 716.37 | 716.44 | 716.44 |
| 16 | 1496.49 | 1498.49 | 1498.60 | 1498.43 |
| 32 | 2951.44 | 2950.40 | 2949.83 | 2950.07 |
| 64 | 6153.67 | 6148.25 | 6146.83 | 6146.73 |

Over-alignment slightly regressed small graphs and saved at most about
0.12% at 64 blocks. Keep natural alignment. This does not rule out
larger gains from changing which CFGs need analysis, reducing work per
edge, or sharing facts between passes.

## Compile-time gate for codegen experiments

Measure fresh HCRT bootstrap wall time and peak memory, and separately
the per-function JIT parse/lower/publish latency distribution. Keep the
mandatory AIR allocator and baseline optimizer in both builds. A
phase-instrumented run can explain a change, but must not be mixed into
the uninstrumented timing. Measure generated-code execution separately.
An unroll or scheduling policy that wins at runtime but measurably slows
compilation is not an overall default win for this port.

The [MCST guide's loop chapter](https://www.mcst.ru/doc/elbrus_prog/html/chapter6.html)
treats software pipelining and rotating based registers as distinct
from simple unrolling. Measure unroll factors and register rotation
independently before combining them.
