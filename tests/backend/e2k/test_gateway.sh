#!/bin/sh
# Native: CC=lcc ./tests/backend/e2k/test_gateway.sh
# Cross:  CC=/path/to/lcc AIWN_TEST_RUNNER=/path/to/qemu-e2k-wrapper ./tests/backend/e2k/test_gateway.sh
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
air=$root/vendor/air
work=$(mktemp -d "${TMPDIR:-/tmp}/aiwn-e2k-gateway.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
: "${CC:=lcc}"
sed -e 's/@AIWN_ARCH_X86_64@/0/g; s/@AIWN_ARCH_AARCH64@/0/g' \
    -e 's/@AIWN_ARCH_RISCV64@/0/g; s/@AIWN_ARCH_E2K@/1/g' \
    -e 's/@AIWN_ARCH_WASM@/0/g; s/@AIWN_OS_OPENBSD@/0/g; s/@AIWN_OS_NETBSD@/0/g' \
    -e 's|@CMAKE_INSTALL_PREFIX@|/usr|g' "$root/c/generated.h.in" >generated.h
"$CC" -std=gnu11 -O2 -pthread -ffunction-sections -fdata-sections \
  -Wl,--gc-sections -Werror=implicit-function-declaration \
  -Wno-incompatible-pointer-types -Wno-int-conversion -Wno-pointer-sign \
  -I. -I"$root/c" -I"$root" -I"$air/include" \
  "$root/tests/backend/e2k/test_gateway.c" \
  "$root/c/e2k_runtime.c" "$root/c/ffi_gen.c" "$root/c/cl_bridge.c" \
  "$root/c/cque.c" "$root/c/mem.c" "$air/src/e2k_gateway.S" \
  "$air/src/e2k_bridge.c" "$air/src/e2k_encode.c" "$air/src/e2k_thunk.c" \
  -o test_gateway
if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
  "$AIWN_TEST_RUNNER" ./test_gateway
else
  ./test_gateway
fi
