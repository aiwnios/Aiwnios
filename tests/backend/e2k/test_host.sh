#!/bin/sh
# Usage: CC=lcc [AIWN_TEST_RUNNER=/path/to/qemu-wrapper] ./test_host.sh <cmake-build>
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
build=$(cd "${1:?pass an e2k CMake build directory}" && pwd)
test -f "$build/c/generated.h"
air=$root/vendor/air
work=$(mktemp -d "${TMPDIR:-/tmp}/aiwn-e2k-host.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
: "${CC:=lcc}"
run() {
  if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
    "$AIWN_TEST_RUNNER" "$1"
  else
    "$1"
  fi
}
"$CC" -std=gnu11 -O2 -pthread -I"$build/c" -I"$root/c" \
  "$root/tests/backend/e2k/test_host.c" -o test_host
run ./test_host
"$CC" -std=gnu11 -O2 -pthread -ffunction-sections -fdata-sections \
  -Wl,--gc-sections -Werror=implicit-function-declaration \
  -Wno-incompatible-pointer-types -Wno-int-conversion -Wno-pointer-sign \
  -I"$build/c" -I"$root/c" -I"$root" -I"$air/include" \
  "$root/tests/backend/e2k/test_threads.c" \
  "$root/c/e2k_runtime.c" "$root/c/ffi_gen.c" "$root/c/multic.c" "$root/c/cl_bridge.c" \
  "$root/c/cque.c" "$root/c/mem.c" "$air/src/e2k_gateway.S" \
  "$air/src/e2k_bridge.c" "$air/src/e2k_encode.c" "$air/src/e2k_thunk.c" \
  -o test_threads
run ./test_threads
"$CC" -std=gnu11 -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
  -Werror=implicit-function-declaration -Wno-incompatible-pointer-types \
  -I"$build/c" -I"$root/c" -I"$root" -I"$air/include" \
  "$root/tests/backend/e2k/test_slots.c" -o test_slots
run ./test_slots
