#!/usr/bin/env bash
# Verify native MIR bootstrap, arithmetic JIT and multicore behavior.
#
# Usage:
#   scripts/test-native.sh [--build-dir DIR] [--talons | --talons-self-test] [--workloads]
# --talons adds a dummy-driver game regression; --workloads adds Xvfb pixel checks.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR="$ROOT/build-native"
TALONS=0
TALONS_ARGS=()
WORKLOADS=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir) BUILD_DIR="${2:?--build-dir requires a directory}"; shift 2 ;;
    --talons) TALONS=1; shift ;;
    --talons-self-test) TALONS=1; TALONS_ARGS=(--self-test); shift ;;
    --workloads) WORKLOADS=1; shift ;;
    -h|--help)
      sed -n '2,6p' "$0" | sed 's/^# \{0,1\}//'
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
# UserStartUp and DocTermNew also look for Doc/Start.DD and Doc/EdPullDown.DD.
ln -s "$ROOT/Src" "$ROOT/God" "$ROOT/Doc" "$smoke/"
cat > "$smoke/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
run_gate() {
  local name=$1 seconds=$2 marker=$3 file=$4 out status=0
  out=$(timeout "$seconds" "$BUILD_DIR/aiwnios" -c -t "$smoke" "$file" 2>&1) || status=$?
  if ((status)) || ! grep -Eq "$marker" <<< "$out"; then
    printf '%s failed (exit %d):\n%s\n' "$name" "$status" "$out" >&2
    return 1
  fi
  grep -E "$marker" <<< "$out"
}
run_gate "Native JIT arithmetic" 10s '^SMOKE_OK:42[[:space:]]*$' smoke.HC

# Run the multithreading, atomics, spinlock, and deadlock-freedom regression test.
cp "$ROOT/tests/t/t_mp_threads.HC" "$smoke/t_mp_threads.HC"
cat > "$smoke/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
run_gate "Native multicore" 20s '^MP_THREADS_PASS([[:space:]]|$)' run_mp.HC
if ((TALONS)); then
  PYTHONDONTWRITEBYTECODE=1 python3 "$ROOT/tests/gui/talons_headless.py" \
    --boot "$BUILD_DIR" "${TALONS_ARGS[@]}" -- "$BUILD_DIR/aiwnios"
fi
if ((WORKLOADS)); then
  workload_out=$(mktemp -d "$BUILD_DIR/workloads.XXXXXX")
  echo "Workload results: $workload_out"
  python3 -B "$ROOT/tests/workload/run.py" --boot "$BUILD_DIR" \
    --out "$workload_out" -- "$BUILD_DIR/aiwnios"
fi
echo "NATIVE TESTS PASSED"
