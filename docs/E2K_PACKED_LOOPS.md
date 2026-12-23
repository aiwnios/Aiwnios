# E8C2 hard unroll and packed arithmetic

The AIR build options `AIR_EXPERIMENTAL_E2K_UNROLL` and
`AIR_EXPERIMENTAL_E2K_PACKED` default `ON`, and stock defaults are
`AIWN_E2K_DEFAULT_AOT_SSA=1`, `AIWN_E2K_DEFAULT_AOT_UNROLL=4`,
`AIWN_E2K_DEFAULT_JIT_UNROLL=1`. Runtime packing and hard factors remain
opt-in (`AIWN_E2K_DEFAULT_PACKED=0`, `AIWN_E2K_DEFAULT_PACKED_BANKS=0` in
the stock profile; the aligned trial profile sets 32/4). The
interpreter/compiler remains on the native custom jump ABI; no x86 assist
or context syscalls. Set `AIWN_E2K_UNROLL=0`/`AIWN_E2K_SSA=0` to disable.
In the experimental build, AIWN_E2K_UNROLL accepts hard2,
hard4, hard8, hard16 or hard32 as explicit AOT-only selections.
AIWN_E2K_PACKED=1 independently requests safe AOT arithmetic vectorization
for proved private array spans. Neither setting gives JIT an aggressive
default or guesses external aliasing. Use AIWN_E2K_STATS=1 for a separate
untimed trace.

The physical E8C2 NFX0 matrix passed 338 images and 7,970 guest oracles.
At the longest tested aligned input, hard2 went from 44,367 to 41,211
ticks (−7.11%) versus equally unrolled scalar SWAR, or −23.08% versus
factor0. Inputs up to 256 vectors were slower than equally unrolled SWAR;
higher factors and wider scratch banks did not consistently help. Hard2
packed compiled faster than hard2 SWAR, but slower than scalar factor0.
An independent fault probe disqualified NFX1 even in a call-free window.
Packed scratch is therefore confined to its owning NFX0 window.

Only two of 1,668 real typed AOT bodies matched hard unroll,
Bcd2Bin and RedSeaISO9660, neither a dominant raster hotspot. The full
LCC v5/QEMU bootstrap completed with zero errors for stock, packed-only
and packed+hard32. Packed-only selected no HCRT functions and produced
identical HCRT and debug images (SHA-256 prefixes 8a398b38/d167eac1).
Packed+hard32 selected those two functions, emitted no QP, and produced
4402727c/8241499a. The physical standalone suite separately proves a
nonvacuous ordinary AIR scalar-loop-to-packed lowering, including
fallbacks for overlap, escaping frames, JIT and requested block maps.
This is not a GUI or p100 improvement.

LCC -O3 with the experiments compiled out produced byte-identical AIR
.text versus 068e1fc9 for the emitter, encoder, scheduler, compiler
entry and text parser. This does not imply a whole-image match across
revisions: Uf's printed QP operand formatting is a separate change.
See the [AIR controls, native results and reproduction](../vendor/air/docs/e2k-packed-loops.md).

GrHLine and GrVLine are not simple modular-add loops. They read and write
drawing/depth buffers reached through the caller's CDC, conditionally
update collision counts, and can call the pixel-coverage and random
routines during iteration. These are genuine dependency and observability
constraints. A targeted follow-up would need a separately proved
ordinary raster span with a scalar fallback for these modes, plus held-out
GUI measurements; turning up a hard unroll factor cannot supply that proof.

For the opt-in v5 build, add --packed-oracle to
tests/backend/e2k/check_uf.py to check HolyC's textual decoder against a
read-only dual-issue MCST gas QP arithmetic packet. The oracle checks all
three %qpr operands on both arithmetic channels; it does not execute
the SDK packet.
