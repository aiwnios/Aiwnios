# Narrow E2K frame SSA

Build the optional pass with `-DAIR_EXPERIMENTAL_E2K_SSA=ON`.
`AIWN_E2K_SSA=1` selects it for AOT compilation only. Unset is stock.
Set it when compiling an AOT module or running `-db` to build HCRT.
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
