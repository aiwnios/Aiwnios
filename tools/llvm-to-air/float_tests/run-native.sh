#!/bin/sh
set -eu
cd -- "$(dirname -- "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf -- "$tmp"' EXIT HUP INT TERM
for runtime in gcc clang; do
    "$runtime" -std=c17 -O2 -Wall -Wextra -Werror -frounding-math -ffp-contract=off \
        -c c2air_float_runtime.c -o "$tmp/rt.o"
    for reference in gcc clang; do
        "$reference" -std=c17 -O2 -Wall -Wextra -Werror -frounding-math -ffp-contract=off \
            float_tests/native.c "$tmp/rt.o" -lm -o "$tmp/test"
        printf 'runtime=%s reference=%s ' "$runtime" "$reference"
        "$tmp/test"
    done
done
