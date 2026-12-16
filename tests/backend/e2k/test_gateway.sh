#!/bin/sh
# Native: CC=lcc ./tests/backend/e2k/test_gateway.sh
# Set AIWN_BINARY to an absolute path for the real stage-0 HolyC fixture.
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
  -DAIR_E2K_PROFILE="${AIR_E2K_PROFILE:-0}" \
  -DAIR_E2K_LINK_BYPASS="${AIR_E2K_LINK_BYPASS:-0}" \
  -Wl,--gc-sections -Werror=implicit-function-declaration \
  -Wno-incompatible-pointer-types -Wno-int-conversion -Wno-pointer-sign \
  -I. -I"$root/c" -I"$root" -I"$air/include" \
  "$root/tests/backend/e2k/test_gateway.c" \
  "$root/c/e2k_runtime.c" "$root/c/ffi_gen.c" "$root/c/cl_bridge.c" \
  "$root/c/cque.c" "$root/c/mem.c" "$air/src/e2k_gateway.S" \
  "$air/src/e2k_bridge.c" "$air/src/e2k_encode.c" "$air/src/e2k_thunk.c" \
  -o test_gateway
run() {
  if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
    "$AIWN_TEST_RUNNER" "$@"
  else
    "$@"
  fi
}
run ./test_gateway
if [ -n "${AIWN_BINARY:-}" ]; then
  export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy AIWN_BLOCK_STRICT=1
  AIWN_BOOT_OVERRIDE=$(cat "$root/tests/backend/e2k/gateway.HC")
  export AIWN_BOOT_OVERRIDE
  run "$AIWN_BINARY" -db > guest.out
  grep -F 'e2k-gateway: task resume, copied exception, 10 args and TLS passed' guest.out
fi
