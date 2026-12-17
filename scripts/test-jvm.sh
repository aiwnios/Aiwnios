#!/usr/bin/env bash
# Run the JVM desktop through the shared GUI workload harness and Xvfb game oracles.
# Usage: scripts/test-jvm.sh [shell|collision|talons|varoom|games|tinkwanios ...]
# AIWN_JVM_JAR uses an existing JAR; otherwise build the desktop JAR with Bazel.
# AIWN_TEST_OUT selects the parent directory for a fresh run's artifacts.
# Skips gracefully locally when JDK 24+ is absent (strictly enforced in CI or AIWN_REQUIRE_JDK=1).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [[ ${1:-} == -h || ${1:-} == --help ]]; then
  sed -n '2,6p' "$0" | sed 's/^# //'
  exit 0
fi

find_jdk_24() {
  local candidates=()
  [[ -n "${AIWN_JDK:-}" ]] && candidates+=("${AIWN_JDK}")
  [[ -n "${JAVA_HOME:-}" ]] && candidates+=("${JAVA_HOME}")
  candidates+=(
    /usr/lib/jvm/java-27-openjdk
    /usr/lib/jvm/java-26-openjdk
    /usr/lib/jvm/java-25-openjdk
    /usr/lib/jvm/java-24-openjdk
    /usr/lib/jvm/default
  )
  if command -v javac >/dev/null 2>&1; then
    local jbin
    jbin="$(readlink -f "$(command -v javac)")"
    candidates+=("$(dirname "$(dirname "$jbin")")")
  fi
  local cand ver
  for cand in "${candidates[@]}"; do
    if [[ -x "$cand/bin/javac" && -x "$cand/bin/java" ]]; then
      ver="$("$cand/bin/javac" -version 2>&1 | sed -n 's/.* \([0-9][0-9]*\).*/\1/p' | head -n1)"
      if [[ -n "$ver" && "$ver" -ge 24 ]]; then
        printf '%s\n' "$cand"
        return 0
      fi
    fi
  done
  return 1
}

if ! JDK="$(find_jdk_24)"; then
  if [[ "${CI:-}" == "true" || "${GITHUB_ACTIONS:-}" == "true" || "${AIWN_REQUIRE_JDK:-0}" == "1" ]]; then
    printf 'error: JDK 24+ is required for JVM tests (set AIWN_JDK or JAVA_HOME)\n' >&2
    exit 1
  fi
  printf '[SKIP] JDK 24+ not found (set AIWN_JDK or JAVA_HOME); skipping JVM tests.\n'
  exit 0
fi
export AIWN_JDK="$JDK"

CASES=()
PROMPT=false
GAMES=false
RUN_WORKLOADS=false
if (( $# == 0 )); then
  PROMPT=true
  GAMES=true
  RUN_WORKLOADS=true
fi
for name; do
  case "$name" in
    tinkwanios) PROMPT=true;;
    games) GAMES=true;;
    shell|collision|talons|varoom)
      CASES+=(--case "$name")
      RUN_WORKLOADS=true
      ;;
    *) printf 'Unknown JVM workload: %s\n' "$name" >&2; exit 2;;
  esac
done

JAR=${AIWN_JVM_JAR:-}
if [[ -z "$JAR" ]]; then
  # shellcheck source=scripts/_bazel_common.sh
  source "$ROOT/scripts/_bazel_common.sh"
  (cd "$ROOT" && aiwn_bazel build --action_env=AIWN_JDK //:aiwnios_jvm_jar)
  JAR="$ROOT/bazel-bin/ports/jvm/runtime/AiwniosGraphics.jar"
fi
if [[ ! -f "$JAR" ]]; then
  printf 'Missing JVM JAR: %s\n' "$JAR" >&2
  exit 1
fi
if [[ "$JAR" != /* ]]; then JAR="$PWD/$JAR"; fi

OUT_BASE=${AIWN_TEST_OUT:-${TMPDIR:-/tmp}}
mkdir -p "$OUT_BASE"
OUT=$(mktemp -d "$OUT_BASE/gui-workloads-JVM.XXXXXX")

if [[ "$PROMPT" == true ]]; then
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
fi

if [[ "$RUN_WORKLOADS" == true ]]; then
  printf 'JVM GUI results: %s\n' "$OUT"
  python3 -B "$ROOT/tests/workload/run.py" --jar "$JAR" --out "$OUT" "${CASES[@]}"
fi

if [[ "$GAMES" == true ]]; then
  printf 'JVM GUI games oracle screenshots: %s/jvm-games\n' "$OUT"
  JVM_GUI_SHOTS="$OUT/jvm-games" "$ROOT/ports/jvm/tests/jvm_games.sh" "$JAR" "$JDK" "$ROOT" talons varoom
fi
