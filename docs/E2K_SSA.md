# Narrow E2K frame SSA

The AIR build option `AIR_EXPERIMENTAL_E2K_SSA` `ON` by default (and
`AIWN_E2K_DEFAULT_AOT_SSA=1`), so native E2K builds enable it for AOT
compilation by default; `AIWN_E2K_SSA=0` disables it.
Select it when compiling an AOT module or running `-db` to build HCRT.
Setting it while loading an existing image does not rewrite it.
`AIWN_E2K_STATS=1` reports admitted functions; disable stats for timing.

The pass promotes only definitely initialized aligned words in the
non-escaping frame of a bounded leaf. It preserves external memory,
source labels, relocations and the native custom jump ABI. It changes no
task context or syscall paths, and does not include large-CFG home
pruning. See the [proof and native pilot](../vendor/air/docs/E2K_FRAME_SSA.md).

Use matching executables, source trees, HCRT and DBG for each arm.
Build clean images with both settings and check cold whole-HCRT compile
time/RSS separately from the hot function results.

```sh
# From an independent boot directory with the matching Src, God and Doc:
AIWN_E2K_SSA=1 AIWN_E2K_STATS=1 /path/to/aiwnios -db
CC=lcc /path/to/Aiwnios/tests/backend/e2k/test_aot_text.sh HCRT2.BIN
/path/to/aiwnios -dFc /path/to/Aiwnios/tests/backend/e2k/ssa_oracle.HC
```

The oracle runs 8,192 BCD, 8,192 clamp, and 8,192 abs comparisons,
with expected digest `6EFB5E488CC9F285`. Prior E8C2 pilot in the AIR
doc establishes a small leaf-loop improvement, not a GUI speedup.


## Exact-primary AOT check

The separate frame-only commits build directly from Aiwnios 83a7d7f
and AIR 45e72c9d. With the capability compiled out, the emitter's LCC
text matches that baseline byte-for-byte (SHA-256 1e91a84ce1818bd8…).
One capability-on ELF regenerated both images on the v5 correctness
runner. Disabled HCRT/DBG were byte-identical to stock
(HCRT c865fbd6d708db89…); the enabled HCRT hash was bae6b3ed46fa934a…
and the two files happened to carry the same total byte length.
Both bootstraps reported zero errors and the independent decoder
validated all 1,642 functions and 166 source labels.

The pass selected 24 AOT compilation instances. Bcd2Bin emitted 328 →
224 bytes, 22 → 16 packets and a 64-byte → zero frame. Both independent
fresh-image reloads matched all 24,576 oracle checks. Those are emulator
correctness results. The exact standalone build also passed physical
E8C2 validation; native app timing and regression gates are separate.
