#!/usr/bin/env bash
# Run the JVM desktop through the shared GUI workload harness.
# Usage: scripts/test-jvm.sh [shell|collision|talons|varoom ...]
# AIWN_JVM_JAR uses an existing JAR; otherwise build the desktop JAR with Bazel.
# AIWN_TEST_OUT selects the parent directory for a fresh run's artifacts.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ ${1:-} == -h || ${1:-} == --help ]]; then
  sed -n '2,5p' "$0" | sed 's/^# //'
  exit 0
fi
CASES=()
for name; do
  case "$name" in
    shell|collision|talons|varoom) CASES+=(--case "$name");;
    *) printf 'Unknown JVM workload: %s\n' "$name" >&2; exit 2;;
  esac
done
JAR=${AIWN_JVM_JAR:-}
if [[ -z "$JAR" ]]; then
  # shellcheck source=scripts/_bazel_common.sh
  source "$ROOT/scripts/_bazel_common.sh"
  (cd "$ROOT" && aiwn_bazel build //:aiwnios_jvm_jar)
  JAR="$ROOT/bazel-bin/runtime/jvm/AiwniosGraphics.jar"
fi
if [[ ! -f "$JAR" ]]; then
  printf 'Missing JVM JAR: %s\n' "$JAR" >&2
  exit 1
fi
OUT_BASE=${AIWN_TEST_OUT:-${TMPDIR:-/tmp}}
mkdir -p "$OUT_BASE"
OUT=$(mktemp -d "$OUT_BASE/gui-workloads-JVM.XXXXXX")
printf 'JVM GUI results: %s\n' "$OUT"
exec python3 -B "$ROOT/tests/workload/run.py" --jar "$JAR" --out "$OUT" "${CASES[@]}"
