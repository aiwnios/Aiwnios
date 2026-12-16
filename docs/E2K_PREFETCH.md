# Prefetch and speculation on E8C2

Prefer early `DISP` + `CT` for likely transfers when useful instructions
can fill the lead. Keep `IBRANCH` for short or rarely taken branches.
Do not insert standalone instruction prefetch, data prefetch or
speculative guest loads by default. Large read-only streams are a
candidate for an explicit data hint, not a reason to change every load.

These calibration results are from an E8C2 rev. 3 (ISET 5, nominal 1.5 GHz),
pinned to CPU 31, using MCST LCC 1.29.16. They are standalone measurements;
they do not quantify Aiwnios throughput, a particular cache's hit rate,
or behavior on another Elbrus revision. No emulator timing is used.
The out-of-tree probes were `ipr_probe`, `prefetch_probe --samples 5`,
and `spec_load_probe`, each run with `taskset -c 31`.

## Instruction fetch

One 4 KiB-aligned target, with an identical gap between preparation and
transfer in each variant. Two `%clkr` reads measure from the preparation
packet to the target instruction. There were 63 samples per cell. Medians
include the gap; “evicted” means priming the target, then executing
384 KiB of other code. It does not assert an L2 hit.

| Lead (cycles) | Warm: IBRANCH / PREF+IBRANCH / DISP+CT | Evicted: IBRANCH / PREF+IBRANCH / DISP+CT |
|---:|---:|---:|
| 4 | 11 / 11 / 7 | 23 / 31 / 30 |
| 12 | 19 / 19 / 13 | 31 / 34 / 23 |
| 24 | 31 / 31 / 25 | 43 / 32 / 25 |
| 80 | 87 / 87 / 81 | 99 / 87 / 81 |

`PREF` does not pay off on the warm target. On the evicted target it hurts
at 4 or 12 cycles and helps at 24 or 80, but early `DISP+CT` performs
better when a CTPR is available. The scheduler should judge lead in
**issue cycles**, not count IR operations, preserve CTPR liveness, and
avoid adding idle cycles merely to obtain a longer prefetch. A plausible
use for `PREF` is a profiled cold target with natural lead but no available
CTPR or an intervening native call. That case is not enabled here.

The guide documents [DISP][disp] and [PREF][pref] separately. On measured
E8C2, omission of SS on a prepare behaves like a three-line instruction
prefetch, not an explicit SS.ipd of zero. PREF's own one-bit depth is
separate. Its relocation uses 128-byte units; that is not the 256-byte
L1I line size. See the [independent hardware measurements][ct] and
[relocation description][elf].

## Data prefetch

The data probe read one word per 64-byte node. It compared no hint,
address computation alone, and four `ldb,sm` operations to `%empty` packed
in one bundle. It used bounded lookahead and held the checksum constant.
Below are medians from five rotated samples, in cycles per referenced
node. The 64 MiB inputs were preceded by a 96 MiB eviction stream.

| Input | No hint | Lookahead addresses only | Best hint (MAS, nodes ahead) |
|---|---:|---:|---:|
| 4 KiB linear | 1.531 | 3.000 | 2.578 (0x03, 4) |
| 4 KiB shuffled gather | 2.547 | 4.391 | 5.000 (0x23, 4) |
| 256 KiB linear | 4.748 | 5.245 | 4.380 (0x03, 16) |
| 256 KiB shuffled gather | 7.621 | 8.215 | 7.469 (0x23, 4) |
| 64 MiB linear | 43.421 | 43.858 | 6.127 (0x23, 64) |
| 64 MiB shuffled gather | 55.268 | 57.132 | 19.001 (0x23, 64) |

The large cases used 85.9% and 65.6% fewer cycles; both 4 KiB cases regressed.
The probe passed 35 guard outcomes. On 128 fresh pages each, fully
speculative MAS `0x03/0x23/0x43` incurred zero minor faults, whereas
semi-speculative `0x00/0x20` each incurred 128. Ordinary loads faulted on
the inaccessible controls as expected. This qualifies the exact hints
and mappings tested, not arbitrary memory or every CPU. A future explicit
hint should require an ordinary read-only region with proven live bounds,
be native-E2K target-gated, and be validated on the actual loop. Keep it
out of volatile, atomic, MMIO and unknown host memory. Do not select a
universal distance or minimum size from these three cohorts. See [MCST's
data prefetch guide][data] and [independent cache measurements][cache].

## Speculative load recovery

A load with a result is not a cache hint. A real E8C2 `ldd,sm MAS=3`
probe checked the diagnostic **operand** in a guarded `%dt_al1` packet;
the recovery block replayed the ordinary load under the original guard.
The untouched page returned the expected value with one replay and
one minor fault when needed, but no replay or fault when not needed.
Resident reads did not replay. Disabled NULL, protected and cross-page
reads did not fault. Required invalid reads produced SIGSEGV on replay.
Since v5's recovery branch also tests `%MLOCK`, the replay must retain
the original guard.

Keep general speculative loads off until the compiler can prove
compensation, alias ordering, original trap behavior and non-observability
of speculative work. Do not assume that `,sm` preserves FP exception flags
or that QEMU models diagnostic tags and recovery identically. Start with
proven nontrapping integer operations and ordinary guarded execution.
Neither technique relaxes E8C2's store/load separation erratum, which
requires an intervening emitted packet, not extra HS.nop cycles.
See [MCST's speculative-mode guide][spec], the [validated recovery
encoding][recovery], and the [linkage experiment notes](E2K_LINKAGE_EXPERIMENTS.md).

## Native game hotspots

Measured on E8C2 v5 at 640×480 in software Xvfb, target 60, seed 12345,
with a two-second warm-up and an eight-second sample. Hardware
`cycles:u` samples were mapped to exact guest text ranges, including
HCRT and JIT code. 7,317 of 7,554 Varoom and 39,905 of 41,254 Talons
samples fell into guest code. The percentages below use all process
samples as the denominator; sampled instruction pointers can skid and
do not by themselves identify load latency.

* Varoom: `GrHLine` (43.75%) and `GrVLine` (11.16%) dominate.
  Both update depth and pixels. Treating either as a read-only stream
  would be unsound. A traversal hint in `MPUpdateWin` targets a much
  smaller exclusive share.
* Talons: `MPDrawIt` accounts for 38.42%. The bounded panel-pointer
  load and its address/null-check neighborhood account for 3.75% of
  process samples. Coordinate checks account for 12.66%; the affine
  loop tail with stack spill traffic accounts for 8.77%. The mutable
  panel update-tag check is separate from the read-only pointer grid.

The Talons source-only test replaced two signed bounds checks on the
fixed 1024×1024 grid by a high-bit mask test. Sprite data and the
runtime binary were unchanged. In a reversed-order pair (A/B, B/A),
stock yielded 31.999/32.624 and the mask 32.249/32.374 SDL presents/s.
All four runs rendered a changing scene; terrain draws/s averaged
18.250 versus 18.266. This did not justify taking the change, and is
not a measurement of a data-prefetch hint.

A separate Talons scratch build issued advisory loads for a checked grid
slot four iterations ahead, once per four iterations. The address-only
policy retained the same packet layout. Each enabled run had exactly one
emitted advice site; stock had none. All eight real E8C2 runs passed scene
motion checks. Results in the order A/B/C/D, then D/C/B/A:

| Policy | Terrain draws/s, run 1 / 2 | Mean SDL presents/s |
| --- | ---: | ---: |
| Stock | 18.106 / 18.125 | 32.187 |
| Address only, same layout | 17.928 / 17.964 | 32.499 |
| Speculative MAS 0x03 | 17.924 / 18.486 | 32.499 |
| Speculative MAS 0x23 | 18.086 / 18.500 | 32.187 |

MAS 0x23 recovered some overhead relative to the address-only control,
but its paired deltas versus stock were −0.11% and +2.07% in terrain
draws, with no change in mean SDL presents. Do not enable this policy
by default on that evidence.

A second pass looked sixteen iterations ahead and halved advice frequency
to once per eight iterations. MAS 0x23 showed +1.92% and +0.89% terrain
draws versus stock, but −1.23% and +3.03% versus the layout-matched control.
Mean SDL presents/s went from 32.499 to 32.124. This did not isolate a
repeatable benefit from the hint and was not integrated.

For Varoom, a separate source-only change reused the signed high word
of the depth accumulator in `GrHLine` and `GrVLine`. Fresh paired HCRT
images passed 140 depth comparison/update cases and 3,072 exact color
and depth entries each. The four physical motion runs gave stock
12.001/11.847 and candidate 11.750/12.000 guest frames/s. The deltas
changed sign on order reversal, so the source rewrite was not integrated.
The emitted HCRT bodies did contain the new signed shift, but the result
was spilled immediately. Both stack frames grew by 32 bytes and each
function gained three stack loads and two stack stores with unchanged
text size. Keep the high word in an allocated register before retesting
this idea.

[disp]: https://dev.mcst.ru/book/chapter10.html#disp
[pref]: https://dev.mcst.ru/book/chapter10.html#pref
[data]: https://dev.mcst.ru/book/chapter6.html#reference-prefetch
[spec]: https://dev.mcst.ru/book/chapter6.html#spec-mode
[ct]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/control-transfer.md#L323-L417
[elf]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/abi/elf.md#L379-L407
[cache]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/timing.md#L1012-L1058
[recovery]: https://github.com/OpenE2K/relcc2/blob/8ec8ee6f12cb84266f004e9d0e18d66c21c86991/spec/isa/speculation.md#L250-L361
