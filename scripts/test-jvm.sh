#!/usr/bin/env bash
# Run the JVM desktop through the shared GUI workload harness.
# Usage: scripts/test-jvm.sh [shell|collision|talons|varoom|tinkwanios ...]
# AIWN_JVM_JAR uses an existing JAR; otherwise build the desktop JAR with Bazel.
# AIWN_TEST_OUT selects the parent directory for a fresh run's artifacts.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ ${1:-} == -h || ${1:-} == --help ]]; then
  sed -n '2,5p' "$0" | sed 's/^# //'
  exit 0
fi
CASES=()
PROMPT=false
if (( $# == 0 )); then PROMPT=true; fi
for name; do
  case "$name" in
    tinkwanios) PROMPT=true;;
    shell|collision|talons|varoom) CASES+=(--case "$name");;
    *) printf 'Unknown JVM workload: %s\n' "$name" >&2; exit 2;;
  esac
done
JAR=${AIWN_JVM_JAR:-}
if [[ -z "$JAR" ]]; then
  # shellcheck source=scripts/_bazel_common.sh
  source "$ROOT/scripts/_bazel_common.sh"
  (cd "$ROOT" && aiwn_bazel build //:aiwnios_jvm_jar)
  JAR="$ROOT/bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar"
fi
if [[ ! -f "$JAR" ]]; then
  printf 'Missing JVM JAR: %s\n' "$JAR" >&2
  exit 1
fi
OUT_BASE=${AIWN_TEST_OUT:-${TMPDIR:-/tmp}}
mkdir -p "$OUT_BASE"
OUT=$(mktemp -d "$OUT_BASE/gui-workloads-JVM.XXXXXX")
if [[ "$PROMPT" == true ]]; then
  if [[ "$JAR" != /* ]]; then JAR="$PWD/$JAR"; fi
  python3 "$ROOT/ports/jvm/tests/jvm_prompt.py" prepare --jar "$JAR" --work "$OUT/prompt"
  cp "$ROOT"/tests/compat/tinkwanios/{FirstSize,Bitfield,CompilerFix,RmParens,RmParTest,RmParTestCases,RmParExpected}.HC \
    "$OUT/prompt/"
  run_prompt() {
    local fixture=$1
    shift
    python3 "$ROOT/ports/jvm/tests/jvm_prompt.py" run "$@" --work "$OUT/prompt" --drive "$OUT/prompt" \
      "$ROOT/tests/compat/$fixture.HC" | tee "$OUT/$fixture.log"
    printf '\n'
  }
  run_prompt TinkPrompt
  log="$OUT/TinkPrompt.log"
  if grep -Eq 'Compiler:|BF FAIL ' "$log"; then exit 1; fi
  grep -Fq '48 byte sized "Student" object.' "$log"
  grep -Fq '40 byte sized "School" object.' "$log"
  grep -Fxq 'b is "Grace Hopper", age 85.' "$log"
  grep -Fxq 'After ZeroClass(&b): "", age 0.' "$log"
  for i in 0 1 2; do
    grep -Fxq "backup[$i] is \"Grace Hopper\", age $i." "$log"
  done
  [[ $(grep -c 'BF PASS ' "$log") == 65 ]]
  grep -Fxq 'BF RESULT pass 65 fail 0' "$log"
  grep -Fxq 'Test passed!' "$log"
  grep -Fxq 'TINKWANIOS_PROMPT_PASS' "$log"
  # Both the upstream ClassRep and a new prompt must print the same layout.
  # The second render crosses the retirement of the original compiler heap.
  [[ $(grep -Fxc 'Class:"BfPacked"' "$log") == 2 ]]
  [[ $(grep -Ec 'lo +:0x3 \[bit 0, width 4\]$' "$log") == 2 ]]
  [[ $(grep -Ec 'hi +:0xA \[bit 4, width 4\]$' "$log") == 2 ]]
  [[ $(grep -Ec 'thirteen +:0x1ABC \[bit 3, width 13\]$' "$log") == 2 ]]

  run_prompt FrameAlias
  [[ $(grep -c '^Compiler:' "$OUT/FrameAlias.log") == 3 ]]
  [[ $(grep -Fxc 'Compiler: A local address cannot escape its frame' "$OUT/FrameAlias.log") == 3 ]]
  grep -Fxq 'FRAME_ALIAS_PASS' "$OUT/FrameAlias.log"
  run_prompt FileRewrite --writable
  if grep -Fq 'Compiler:' "$OUT/FileRewrite.log"; then exit 1; fi
  grep -Fxq 'FILE_REWRITE_PASS' "$OUT/FileRewrite.log"
  run_prompt TinkRmPar --writable
  if grep -Fq 'Compiler:' "$OUT/TinkRmPar.log"; then exit 1; fi
  grep -Fxq 'RmParTest: PASS -- 2255 bytes match RmParExpected.HC' "$OUT/TinkRmPar.log"
  cmp "$OUT/prompt/RmParExpected.HC" "$OUT/prompt/Tmp/RmParTestCases.HC"
  if (( $# && ! ${#CASES[@]} )); then exit 0; fi
fi
printf 'JVM GUI results: %s\n' "$OUT"
exec python3 -B "$ROOT/tests/workload/run.py" --jar "$JAR" --out "$OUT" "${CASES[@]}"
