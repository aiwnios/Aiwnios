#!/usr/bin/env bash
# Shared Bazel helpers for scripts/*.sh.
# Resolves bazelisk/bazel, honors .bazelversion, and selects JDK 21 when the
# host default JDK is incompatible with Bazel 9 (e.g. OpenJDK 25+ on Arch).

aiwn_find_bazel() {
  if command -v bazelisk >/dev/null 2>&1; then
    echo "bazelisk"
    return 0
  fi
  if command -v bazel >/dev/null 2>&1; then
    echo "bazel"
    return 0
  fi
  echo "Error: neither 'bazelisk' nor 'bazel' found on PATH (install bazelisk or pass --cmake)." >&2
  return 1
}

aiwn_setup_bazel_java() {
  # If JAVA_HOME is already set and exists, respect it.
  if [[ -n "${JAVA_HOME:-}" && -x "$JAVA_HOME/bin/java" ]]; then
    return 0
  fi
  # Bazel 9 passes -Xverify:none which fails on JDK 25+. Prefer JDK 21 if present.
  local ver=""
  if command -v java >/dev/null 2>&1; then
    ver=$(java -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p' | head -n 1 || true)
  fi
  if [[ -n "$ver" && "$ver" -ge 25 ]]; then
    local cand
    for cand in /usr/lib/jvm/java-21-openjdk /usr/lib/jvm/jdk-21* /usr/lib/jvm/java-21-*; do
      if [[ -x "$cand/bin/java" ]]; then
        export JAVA_HOME="$cand"
        return 0
      fi
    done
  fi
}

aiwn_bazel() {
  local bzl
  bzl=$(aiwn_find_bazel)
  aiwn_setup_bazel_java
  "$bzl" "$@"
}

aiwn_norm_build_system() {
  local bs
  bs=$(printf '%s' "${1:-bazel}" | tr '[:upper:]' '[:lower:]')
  if [[ "$bs" != "bazel" && "$bs" != "cmake" ]]; then
    echo "Invalid build system: $1 (expected bazel or cmake)" >&2
    return 1
  fi
  printf '%s' "$bs"
}
