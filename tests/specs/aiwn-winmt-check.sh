#!/bin/sh
# Usage: sh tests/specs/aiwn-winmt-check.sh /absolute/path/to/tla2tools.jar /new/log-dir
set -eu
[ "$#" -eq 2 ]
jar=$(realpath "$1")
mkdir -p "$2"
out=$(realpath "$2")
cd "$(dirname "$0")"
run() {
    cfg=$1
    expected=$2
    invariant=$3
    rc=0
    java "${TLA_GC_FLAG:--XX:+UseParallelGC}" -Xmx1g -cp "$jar" tlc2.TLC -workers 1 -seed 1218 -fp 1 \
        -metadir "$out/$cfg.states" -config "$cfg.cfg" AiwnWinMt >"$out/$cfg.log" 2>&1 ||
        rc=$?
    if [ "$rc" -ne "$expected" ] || ! grep -Fq "$invariant" "$out/$cfg.log"; then
        printf '%s: unexpected TLC status %s; see %s\n' "$cfg" "$rc" "$out/$cfg.log" >&2
        return 1
    fi
    printf '%s: %s\n' "$cfg" "$invariant"
    grep 'distinct states found' "$out/$cfg.log" | tail -n 1
}
run AiwnWinMt 0 'Model checking completed. No error has been found.'
run AiwnWinMtInit 12 'Invariant NoConcurrentInit is violated.'
run AiwnWinMtContext 12 'Invariant ContextAvailable is violated.'
run AiwnWinMtShutdown 12 'Invariant CoreDrained is violated.'
