# Elbrus-8SV packed loop controls

The AIR build options `AIR_EXPERIMENTAL_E2K_UNROLL` and
`AIR_EXPERIMENTAL_E2K_PACKED` default `ON`; stock defaults enable
`AIWN_E2K_DEFAULT_AOT_SSA=1`, `AIWN_E2K_DEFAULT_AOT_UNROLL=4`, and
`AIWN_E2K_DEFAULT_JIT_UNROLL=1`. Runtime bulk-packing selectors remain
opt-in (`AIWN_E2K_DEFAULT_PACKED=0`, `AIWN_E2K_DEFAULT_PACKED_BANKS=0` in
stock; the aligned trial profile sets 32/4).
AIWN_E2K_PACKED=hard2/4/8/16/32 selects independent 128-bit bulk groups
for proven aligned AOT array spans. AIWN_E2K_UNROLL=hard2/4/8/16/32
retains separate ordinary AOT loop unrolling. AIWN_E2K_JIT_UNROLL=1 is
a bounded exactly-two pure loop policy, not the AOT selector and not
a JIT vectorization policy. AIWN_E2K_PACKED_BANKS=1/2/4 separately
chooses the scratch-bank trial; proved bursts default to two. Set
`AIWN_E2K_PACKED=0` or `AIWN_E2K_SSA=0` to disable stock defaults.

On physical 8SV/E8C2, the isolated 32-way/four-bank aligned calibration
went from 41,187 to 9,757 ticks at 2,048 vectors vs its equal-factor
ordered control (−76.31%). There are sixteen two-ALC packets, not one
256-bit SIMD operation. Short and residue cases favor smaller factors;
raw maxima regressed in some cells and physical compile cost differs
across factors. The exact candidate proof, restrictions, native controls
and reproduction are in [AIR's QP cluster report](../vendor/air/docs/e2k-qp-clusters.md).
No full-game FPS, compile-time or p100 improvement is inferred.


Run the source-path smoke with the matching v5 packed-build HCRT:

~~~sh
python3 tests/backend/e2k/check_qp_source.py ./aiwnios --hcrt ./HCRT2.BIN
~~~

It compiles and loads the same ordinary HolyC source with stock and
hard4: aligned private arrays, an addressable induction word, the
thin-CIR Boolean wrapper of the loop test, and a 65th scalar element.
It requires the full result in both arms plus a nonvacuous four-op
burst, dual QP issue and four-load/two-store packets in the latter.

## Combined policy defaults

The clean integration follows NUMA placement and narrow AOT frame SSA.
It does not depend on a LICM, PGO, register-window, jump-edge or alternate
guest ABI branch. Stock defaults live in c/e2kconfig.h: `AOT_SSA=1`,
`AOT_UNROLL=4`, `JIT_UNROLL=1`, while `PACKED=0`/`PACKED_BANKS=0` keep
packed/hard-bulk selectors off. Select `-DAIWN_E2K_CONFIG_PROFILE=aligned-aot-trial`
to make hard32/four-bank AOT packing the configured default; this is the
long aligned experiment, not a recommendation for short loops. NUMA,
SSA, ordinary unroll, small JIT unroll, and tracing retain their own
defaults and environment selectors.

The AIWN_E2K_DEFAULT_* header values are compile definitions that can be
overridden individually. The corresponding process environment values
take precedence; in particular AIWN_E2K_PACKED=0 turns off packing even
in the aligned trial build. Ordinary AOT unroll choices remain 2/4
(original bounded group), exact2/exact4 (known-trip), and hard2/4/8/16/32.
No hard choice supplies an interactive JIT default. Run
tests/backend/e2k/test_config_defaults.sh to verify the profile constants.

A successful real-source differential compiled and loaded the 65-element
fixture with sum 344 in both arms. Positive hard4/four banks: 4 QP ops,
2 two-ALC packets, 8 quad loads and 4 quad stores, four-load/two-store
peaks and zero spills. The routine grew from 664 to 952 bytes, 51 to
66 packets, with WD20 to WD38; do not infer product runtime from the
standalone calibration.

## Matched integration verification

The clean stack starts at Aiwnios 049c786 / AIR 240bb839 (NUMA and the
narrow frame SSA only). Native E8C2 parity, with the final integrated
emitter: 54 SSA, 818 packed, 447 unroll and 360 QP scheduling images,
41,678 guest/oracle comparisons in total. The five affected LCC AIR
.text sections are byte-identical with unroll/packing compiled out,
both when SSA is compiled in and when it is compiled out.

Stock and all-selected HCRT both bootstrap and pass the independent
1,642-function, 166-label audit. The 24,576 BCD/clamp/abs comparisons
per image agree at digest 6EFB5E488CC9F285. The combined image actually
selects 24 SSA instances and only Bcd2Bin and RedSeaISO9660 for hard32;
no full HCRT QP or JIT-exact2 selection was witnessed. Test compilation
of one aligned HolyC array fixture exercises the previously missed
private frame induction word and the thin-CIR Boolean wrapper.

Matched LCC v5 builds of approved base and integrated source, used with
the **same pre-integration HolyC source** and every selector off, produce
identical HCRT and debug SHA-256 prefixes c865fbd6/d45cc32c. The same
integrated binary with the new source produces 8a398b38/d167eac1. The
only tracked Src change is the three added/adjusted QP operand formatting
lines in UAsmE2K.HC. Use the same pre-integration HCRT for a stock ELF
A/B when isolating behavior from source and image layout.

The separately named aligned-aot-trial profile generated 32 QP ops,
16 dual packets and zero spills from the real-source fixture with the
selector unset. AIWN_E2K_PACKED=0 on the identical ELF returned the
ordinary 664-byte function. Both paths returned the exact result; this
does not qualify application throughput or justify enabling that profile
by default.
