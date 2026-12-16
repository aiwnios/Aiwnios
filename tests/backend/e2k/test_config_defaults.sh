#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cc=${CC:-cc}
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT HUP INT TERM
cat > "$dir/check.c" <<'C'
#include "e2kconfig.h"
_Static_assert(AIWN_E2K_DEFAULT_PACKED == EXPECT_PACKED, "packed factor");
_Static_assert(AIWN_E2K_DEFAULT_PACKED_BANKS == EXPECT_BANKS, "packed banks");
_Static_assert(AIWN_E2K_DEFAULT_JIT_UNROLL == 0, "JIT policy never inherited");
_Static_assert(AIWN_E2K_DEFAULT_AOT_UNROLL == 0, "dumb unroll independent");
_Static_assert(AIWN_E2K_DEFAULT_AOT_SSA == 0, "SSA independent");
_Static_assert(AIWN_E2K_DEFAULT_NUMA == 0, "NUMA independent");
C
"$cc" -I"$root/c" -DEXPECT_PACKED=0 -DEXPECT_BANKS=0 -fsyntax-only "$dir/check.c"
"$cc" -I"$root/c" -DAIWN_E2K_CONFIG_PROFILE=AIWN_E2K_CFG_ALIGNED_AOT_TRIAL \
  -DEXPECT_PACKED=32 -DEXPECT_BANKS=4 -fsyntax-only "$dir/check.c"
"$cc" -I"$root/c" -DAIWN_E2K_CONFIG_PROFILE=AIWN_E2K_CFG_ALIGNED_AOT_TRIAL \
  -DAIWN_E2K_DEFAULT_PACKED=0 -DAIWN_E2K_DEFAULT_PACKED_BANKS=2 \
  -DEXPECT_PACKED=0 -DEXPECT_BANKS=2 -fsyntax-only "$dir/check.c"
if "$cc" -I"$root/c" -DAIWN_E2K_DEFAULT_PACKED_BANKS=3 \
    -DEXPECT_PACKED=0 -DEXPECT_BANKS=3 -fsyntax-only "$dir/check.c" 2>"$dir/error"; then
  echo "invalid packed bank count was accepted" >&2
  exit 1
fi
grep -q 'packed bank count' "$dir/error"
echo 'PASS: stock E2K defaults, aligned source trial, compile overrides and invalid bank rejection'
