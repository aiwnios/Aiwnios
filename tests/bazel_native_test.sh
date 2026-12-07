#!/usr/bin/env bash
set -euo pipefail

MODE="${1:?usage: bazel_native_test.sh <smoke|mp_threads|bounds_check|sf_arg_warn> <aiwnios> <HCRT2.BIN> <HCRT2.DBG.Z> [extra]}"
BIN="$PWD/${2:?missing aiwnios binary}"
HCRT_BIN="$PWD/${3:?missing HCRT2.BIN}"
HCRT_DBG="$PWD/${4:?missing HCRT2.DBG.Z}"
EXTRA="${5:-}"

STAGE="${TEST_TMPDIR:-$(mktemp -d)}/run_${MODE}"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$HCRT_BIN" "$STAGE/HCRT2.BIN"
cp "$HCRT_DBG" "$STAGE/HCRT2.DBG.Z"
ln -s "$PWD/Src" "$STAGE/Src"
ln -s "$PWD/God" "$STAGE/God"
ln -s "$PWD/Doc" "$STAGE/Doc"

case "$MODE" in
  smoke)
    cat > "$STAGE/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" smoke.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out"
    ;;
  mp_threads)
    cp "$PWD/$EXTRA" "$STAGE/t_mp_threads.HC"
    cat > "$STAGE/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" run_mp.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out"
    ;;
  bounds_check)
    cp "$PWD/$EXTRA" "$STAGE/t_bounds_check.HC"
    out=$("$BIN" -a -c -t "$STAGE" t_bounds_check.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$out"
    grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$out"
    ;;
  sf_arg_warn)
    exec bash "$PWD/$EXTRA" "$BIN" "$STAGE"
    ;;
  *)
    echo "Unknown test mode: $MODE" >&2
    exit 1
    ;;
esac
