#!/bin/sh
# Usage: sh tests/specs/aiwn-bsd-posix-ownership-check.sh /absolute/tla2tools.jar /log-dir
set -eu
[ "$#" -eq 2 ]
jar=$(realpath "$1")
mkdir -p "$2"
out=$(realpath "$2")
cd "$(dirname "$0")"
for mode in AiwnBsdWxOwnership AiwnPosixQuiescence; do
  for clients in 2 3; do
    run="$mode-$clients"
    cfg="$out/$run.cfg"
    if [ "$clients" -eq 3 ]; then
      sed 's/Clients = {1, 2}/Clients = {1, 2, 3}/' "$mode.cfg" >"$cfg"
    else
      cp "$mode.cfg" "$cfg"
    fi
    if ! java "${TLA_GC_FLAG:--XX:+UseParallelGC}" -Xmx1g -cp "$jar" tlc2.TLC -workers 1 \
           -seed 1218 -fp 1 -config "$cfg" -metadir "$out/$run-states" \
           AiwnBsdPosixOwnership >"$out/$run.log" 2>&1 ||
       ! grep -Fq 'Model checking completed. No error has been found.' "$out/$run.log"; then
      printf '%s: TLC did not pass; see %s\n' "$run" "$out/$run.log" >&2
      exit 1
    fi
    printf '%s: ' "$run"
    grep 'distinct states found, 0 states left on queue' "$out/$run.log" | tail -n 1
  done
done
