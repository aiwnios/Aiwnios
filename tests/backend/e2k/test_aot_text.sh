#!/bin/sh
# Usage: CC=cc ./test_aot_text.sh HCRT2.BIN (native e2k or cross-host).
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
image=$(cd "$(dirname "${1:?pass HCRT2.BIN}")" && pwd)/$(basename "$1")
air=$root/vendor/air/src
work=$(mktemp -d "${TMPDIR:-/tmp}/aiwn-e2k-aot.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
"${CC:-cc}" -std=c11 -O2 -I"$air" "$root/tests/backend/e2k/test_aot_text.c" \
  "$air/e2k_encode.c" -o test_aot_text
if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
  "$AIWN_TEST_RUNNER" ./test_aot_text "$image"
else
  ./test_aot_text "$image"
fi
