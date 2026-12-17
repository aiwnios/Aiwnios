#!/usr/bin/env bash
set -euo pipefail

# Locate a JDK 24+ automatically so callers never have to pass --jdk manually.
find_jdk() {
  if [[ -n "${AIWN_JDK:-}" && -x "${AIWN_JDK}/bin/javac" ]]; then
    echo "${AIWN_JDK}"
    return 0
  fi
  local candidates=()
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
  for cand in "${candidates[@]}"; do
    if [[ -x "$cand/bin/javac" && -x "$cand/bin/java" ]]; then
      local ver
      ver="$("$cand/bin/javac" -version 2>&1 | sed -n 's/.* \([0-9][0-9]*\).*/\1/p' | head -n1)"
      if [[ -n "$ver" && "$ver" -ge 24 ]]; then
        echo "$cand"
        return 0
      fi
    fi
  done
  echo "error: JDK 24+ not found (set AIWN_JDK or JAVA_HOME)" >&2
  return 1
}

JDK="$(find_jdk)"
CMD="${1:?usage: bazel_jvm.sh <build-jar|audit|run|test> ...}"
shift

case "$CMD" in
  build-jar)
    NATIVE="$(readlink -f "$1")"
    SCRIPT="$(readlink -f "$2")"
    OUT_JAR="$PWD/$3"
    REPO_ROOT="$(dirname "$(dirname "$(dirname "$(dirname "$SCRIPT")")")")"
    cd "$REPO_ROOT"
    exec python3 "$SCRIPT" --native "$NATIVE" --jdk "$JDK" --output "$OUT_JAR"
    ;;
  audit)
    JAR="$(readlink -f "$1")"
    SCRIPT="$(readlink -f "$2")"
    shift 2
    exec python3 "$SCRIPT" "$JAR" --jdk "$JDK" "$@"
    ;;
  run)
    JAR="$(readlink -f "$1")"
    shift
    exec "$JDK/bin/java" --illegal-native-access=deny -Xverify:all -jar "$JAR" "$@"
    ;;
  test)
    TEST_SCRIPT="$(readlink -f "$1")"
    MODE="$2"
    shift 2
    REPO_ROOT="$(dirname "$(dirname "$(dirname "$(dirname "$TEST_SCRIPT")")")")"
    case "$MODE" in
      metadata)
        cd "$REPO_ROOT"
        exec python3 "$TEST_SCRIPT"
        ;;
      native)
        NATIVE="$(readlink -f "$1")"
        cd "$REPO_ROOT"
        exec python3 "$TEST_SCRIPT" --native "$NATIVE" --jdk "$JDK"
        ;;
      jar)
        NATIVE="$(readlink -f "$1")"
        JAR="$(readlink -f "$2")"
        cd "$REPO_ROOT"
        exec python3 "$TEST_SCRIPT" "$JAR" --native "$NATIVE" --jdk "$JDK"
        ;;
      jar-boot)
        NATIVE="$(readlink -f "$1")"
        JAR="$(readlink -f "$2")"
        HCRT_BIN="$(readlink -f "$3")"
        HCRT_DBG="$(readlink -f "$4")"
        shift 4
        BOOT_DIR="$(mktemp -d)"
        trap 'rm -rf -- "$BOOT_DIR"' EXIT
        ln -s "$HCRT_BIN" "$BOOT_DIR/HCRT2.BIN"
        ln -s "$HCRT_DBG" "$BOOT_DIR/HCRT2.DBG.Z"
        for d in Src Doc God Demo Community ports; do
          [[ -e "$REPO_ROOT/$d" ]] && ln -s "$REPO_ROOT/$d" "$BOOT_DIR/$d"
        done
        cd "$REPO_ROOT"
        exec python3 "$TEST_SCRIPT" "$@" "$JAR" --native "$NATIVE" --boot "$BOOT_DIR" --jdk "$JDK"
        ;;
      *)
        echo "error: unknown test mode '$MODE'" >&2
        exit 2
        ;;
    esac
    ;;
  *)
    echo "error: unknown command '$CMD'" >&2
    exit 2
    ;;
esac
