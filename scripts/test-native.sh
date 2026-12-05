#!/usr/bin/env bash
# Verify native MIR build + clean bootstrap (`Errs:0`) + HolyC CLI smoke test.
#
# Usage:
#   scripts/test-native.sh [--build-dir DIR]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="$ROOT/build-native"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,5p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

"$ROOT/scripts/build-native.sh" --bootstrap --build-dir "$BUILD_DIR"

# Run a quick JIT arithmetic smoke test in a temp directory using the freshly built HCRT2.BIN.
smoke=$(mktemp -d)
trap 'rm -rf -- "$smoke"' EXIT
cp "$BUILD_DIR/HCRT2.BIN" "$BUILD_DIR/HCRT2.DBG.Z" "$smoke/"
cat > "$smoke/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
out=$(timeout 10s "$BUILD_DIR/aiwnios" -c -t "$smoke" "smoke.HC" 2>&1)
echo "$out" | grep -q 'SMOKE_OK:42' || {
  echo "Native smoke test failed:" >&2
  echo "$out" >&2
  exit 1
}

# Run the multithreading, atomics, spinlock, and deadlock-freedom regression test.
cp "$ROOT/tests/t/t_mp_threads.HC" "$smoke/t_mp_threads.HC"
cat > "$smoke/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
mp_out=$(timeout 20s "$BUILD_DIR/aiwnios" -c -t "$smoke" "run_mp.HC" 2>&1)
echo "$mp_out" | grep -q 'MP_THREADS_PASS' || {
  echo "Native multithreading test failed:" >&2
  echo "$mp_out" >&2
  exit 1
}
echo "$mp_out" | grep 'MP_THREADS_PASS'
echo "NATIVE TESTS PASSED (bootstrap Errs:0 + JIT smoke OK + MP threads OK)"
