# Selective register preservation for the Elbrus jump ABI

The custom ABI still uses jumps, a software call stack, and a RWX JIT
heap. The experiment did not add native CALL/RETURN, context syscalls,
or RX mappings. The native LCC ABI and its RX mappings are a separate
experiment.

## What was tested

A private JIT launcher published immutable call graphs bottom-up. For
each direct edge, the experiment derived a transitive physical
register-clobber set for the selected callee and its callees. It used
the caller's exact allocated live set to count which saves remained
necessary, then chose among four modes:

1. Stock caller saves.
2. Selective saves and software register reassignment.
3. The same layout using an E2K `SETBN` mapping.
4. Selective saves with fixed register numbering, to separate the
   benefit of proving preservation from the benefit of moving registers.

The comparison did not rely on the hardware procedure-stack window.
Where the graph could not prove an immutable callee, or there was an
opaque call, external FFI or an unbounded recursive cycle, the ABI
retained its stock saves. Detaching and restoring a task continued
through the standard context path; a protected leaf could only remove
saves on a neighboring, independently proved edge.

## Native results

Matched LCC 1.29.16 builds, E8C2 v5, CPU 31. Two sweeps used 11 paired
hardware CLKR measurements per shape with alternating mode order. The
table gives unweighted geometric changes versus stock. Negative is
faster; these are synthetic call-chain costs, not application FPS.

| Cases | Software reassignment | SETBN | Fixed numbering |
| --- | ---: | ---: | ---: |
| Low pressure, shallow | 0.00% | +0.01% | +0.01% |
| Medium pressure, shallow | -9.13% | -9.13% | -6.42% |
| High pressure, shallow | -9.79% | -9.79% | -9.31% |
| Medium pressure, deep | -1.91% | -1.96% | -0.96% |
| High pressure, deep | -0.78% | -1.03% | -0.85% |
| Opaque FFI fallback | +0.30% | 0.00% | +0.28% |

With 64 live values and one level, stock takes 224 ticks per chain,
fixed numbering 181, and either moved layout 179. Much of the gain is
from eliminating provably unnecessary saves, not from rotation itself.
With 16 live values and depth four, the two moved layouts improve by
about 8%, versus about 2% for fixed numbering. In the calibration case
where the leaf uses 24 clobber lanes, that same 16-by-four shape improves
by about 6.4% with either moved layout and is flat with fixed numbering.

Calibrating 114 additional shapes varied the leaf's clobbers (1, 9 and
25 physical lanes) and depth (one and four). One through four live
values were flat throughout. Six live values gave repeatable gains
across those calibrations. At 25 clobbers, depth one and 32 live,
stock/fixed/sliding took 145/141/129 ticks. A conservative starting
gate for a *proved* private edge is depth at most four, at least six
physical live values, at least five eliminated save pairs, and no
added spills. Move the layout only if it saves at least four more
pairs than fixed numbering. These are candidate thresholds for an
application test, not yet enabled heuristics.

The 120-live, depth-32 case regressed even though none of the candidate
modes selected a rotation. Treat it as a reason to exclude very
high-pressure deep shapes, not evidence that the SETBN instruction
caused the regression. Removing explicit save/reload pairs does not
guarantee fewer hardware stalls.

The standalone parity run passed 408 checks; both timing sweeps
also passed 5,100 checks each. Calibration passed 912 untimed checks and 11,400 including
timed observations. The recursion/opaque control stayed byte-identical
to stock and passed 1,470 checked timed/control invocations. In the
detached-task fixture, 100 cross-root pairs per mode passed: a shifted
leaf removed one caller save and all modes measured the same suspend
and resume phase p50/p95/p99 (778 and 1,030 ticks respectively, 2,048
samples per phase and order). This does not measure application-level
Yield latency.

## Candidate coverage in HCRT

Instrumenting the allocator during a fresh HCRT compile counted 18,012
static call sites. Of these, 551 had a nonempty GPR-save set and just
six had at least six live GPRs. Five of those six were AOT sites whose
targets were not literals at compile time. The only JIT literal site
at that threshold had seven live GPRs and was not proven immutable.
These are static compiler counts from the v5 emulator, not execution
frequencies or timing. They explain why the microbenchmark gain does
not justify adding publisher complexity or claiming a desktop win.

## Integration boundary

Leave production unchanged. The application publisher still accepts
relocations and symbol rebinding; a symbol name, an address, or a call
that happens to resolve directly does not prove that the target is
immutable. If the loader can certify a group of final, non-rebindable
bodies, compile that group bottom-up and attach its clobber proof to
the exact entry addresses and lifetime. Keep public and unproved
entries on the existing ABI. Do not retain a proof over recompilation
or code reclamation.

Start with software register reassignment, shallow acyclic groups,
and a measurable number of eliminated live saves. It matches SETBN in
the measured wins and does not add a based-register mapping change on
those edges. Retain the canonical path for low pressure, deep or
unknown recursion, FFI, and scheduler entry/exit. Revalidate native
exceptions, callbacks, AOT/JIT publication, Yield and GUI on an
application build before enabling the change.
