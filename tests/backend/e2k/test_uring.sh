#!/bin/sh
# Linux host test, no liburing dependency. Run with --require to forbid a
# skipped ring test. --trace compares native POSIX and ring syscall counts;
# --bench compares wall time without the per-syscall overhead of strace.
# --counts instruments only ring activity in the measured loop, without strace.
# Cross runner: CC=lcc AIWN_TEST_ARCH=e2k AIWN_TEST_RUNNER=qemu-e2k ./test_uring.sh
# AIWN_TEST_SOCKETS=1 adds local-only TCP, UDP and socketpair probes.
# AIWN_TEST_BINARY and AIWN_TEST_BOOT (directory containing HCRT2.BIN)
# additionally run the HolyC probes on a private drive. Guest mode requires
# a live ring, except explicit AIWN_TEST_ALLOW_ENOSYS=1 with a runner and
# no command-line option. --require and every measurement remain strict.
set -eu
sockets=${AIWN_TEST_SOCKETS:-0}
case ${1:-} in
  --counts) CFLAGS="${CFLAGS:-} -DAIWN_IO_URING_METRICS" ;;
  --require|--trace|--bench|"") ;;
  *) echo "Usage: $0 [--require|--trace|--bench|--counts]" >&2; exit 2 ;;
esac
binary=${AIWN_TEST_BINARY:-}
boot=${AIWN_TEST_BOOT:-}
if [ -n "$binary$boot" ]; then
  if [ ! -x "$binary" ] || [ -z "$boot" ] || [ ! -s "$boot/HCRT2.BIN" ]; then
    echo "Set AIWN_TEST_BINARY to an executable and AIWN_TEST_BOOT to its matching boot directory" >&2
    exit 2
  fi
  binary=$(realpath "$binary")
  boot=$(realpath "$boot")
  case ${AIWN_TEST_RUNNER:-} in
    /*) ;;
    */*) AIWN_TEST_RUNNER=$(realpath "$AIWN_TEST_RUNNER") ;;
  esac
fi
cd "$(dirname "$0")/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc=${CC:-cc}
x=0 a=0 r=0 e=0
run() {
  if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
    "$AIWN_TEST_RUNNER" "$@"
  else
    "$@"
  fi
}
case ${AIWN_TEST_ARCH:-$(uname -m)} in
  x86_64) x=1 ;;
  aarch64) a=1 ;;
  riscv64) r=1 ;;
  e2k*) e=1 ;;
  *) echo "Unsupported test host" >&2; exit 77 ;;
esac
sed -e "s/@AIWN_ARCH_X86_64@/$x/g" -e "s/@AIWN_ARCH_AARCH64@/$a/g" \
    -e "s/@AIWN_ARCH_RISCV64@/$r/g" -e "s/@AIWN_ARCH_E2K@/$e/g" \
    -e 's/@AIWN_ARCH_WASM@/0/g; s/@AIWN_OS_OPENBSD@/0/g; s/@AIWN_OS_NETBSD@/0/g' \
    -e 's|@CMAKE_INSTALL_PREFIX@|/usr|g' c/generated.h.in >"$tmp/generated.h"
for mode in 0 1; do
  "$cc" -std=gnu11 -O2 -D_GNU_SOURCE -DAIWN_USE_IO_URING=$mode \
    -pthread -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -I"$tmp" -Ic -DAIWN_USE_RING_SOCKETS="$sockets" ${CFLAGS:-} \
    tests/backend/e2k/test_uring.c -o "$tmp/io-$mode"
done
run "$tmp/io-0" baseline
AIWN_IO_URING=off run "$tmp/io-1" fallback
# A marker alone can survive startup errors. Require a clean run *and*
# the same I/O backend as the standalone probe, never a silent fallback.
guest_probe() {
  status=0
  run "$binary" -dFc "$1.HC" >"$1.log" 2>&1 || status=$?
  if [ "$status" -ne 0 ] || ! grep -Fxq "$2" "$1.log" ||
     ! grep -Fq "$expected" "$1.log" || grep -Fq "$unexpected" "$1.log" ||
     grep -Eq 'ERROR:|ERR:|Unresolved Reference:|AIR backend:|URING_.*_FAIL' "$1.log"; then
    echo "$1: guest failed (exit $status, expected $2 and $expected)" >&2
    cat "$1.log" >&2
    exit 1
  fi
  printf '%s (%s)\n' "$2" "$backend"
}
guest_suite() (
  # Neither HCRT nor fixture output should land on the user's actual T:.
  mkdir "$tmp/guest"
  cp "$boot/HCRT2.BIN" "$tmp/guest/"
  cp -R Src Doc God "$tmp/guest/"
  cp tests/backend/e2k/uring_*.HC "$tmp/guest/"
  cd "$tmp/guest"
  unset AIWN_BOOT_OVERRIDE AIWN_DUMP_IR AIWN_DUMP_IR_FN
  export LC_ALL=C SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
  export AIWN_BLOCK_STRICT=1 AIWN_IO_URING=trace
  guest_probe uring_vfs URING_VFS_PASS
  guest_probe uring_stale URING_STALE_PASS
  guest_probe uring_throw URING_THROW_PASS
)
rc=0
if [ -n "$binary" ]; then
  LC_ALL=C AIWN_IO_URING=trace run "$tmp/io-1" ring >"$tmp/probe.log" 2>&1 || rc=$?
  cat "$tmp/probe.log"
  backend=ring
  expected="Aiwnios: io_uring ready ("
  unexpected="Aiwnios: io_uring unavailable"
  enosys="Aiwnios: io_uring unavailable (Function not implemented); using POSIX I/O"
  if [ "$rc" -eq 77 ] && [ "$#" -eq 0 ] && [ -n "${AIWN_TEST_RUNNER:-}" ] &&
     [ "${AIWN_TEST_ALLOW_ENOSYS:-0}" = 1 ] && grep -Fxq "$enosys" "$tmp/probe.log"; then
    backend=ENOSYS-fallback
    unexpected=$expected
    expected=$enosys
  elif [ "$rc" -ne 0 ]; then
    exit "$rc"
  fi
  guest_suite
else
  AIWN_IO_URING=trace run "$tmp/io-1" ring || rc=$?
  if [ "$rc" -eq 77 ] && [ "$#" -eq 0 ]; then exit 0; fi
  if [ "$rc" -ne 0 ]; then exit "$rc"; fi
fi
if [ "${1:-}" = --trace ]; then
  if [ -n "${AIWN_TEST_RUNNER:-}" ]; then
    echo "Use a native binary for syscall counts" >&2
    exit 2
  fi
  calls=io_uring_setup,io_uring_register,io_uring_enter,openat,access,newfstatat,statx,fstat,read,write,close,getdents64,mkdir,mkdirat,unlink,unlinkat,rmdir,%network
  for mode in baseline ring; do
    if [ "$mode" = ring ]; then opt=1; else opt=0; fi
    strace -c -e "trace=$calls" "$tmp/io-$opt" "$mode" 1000
    strace -c -e "trace=$calls" "$tmp/io-$opt" "$mode" 1000 lookup
    strace -c -e "trace=$calls" "$tmp/io-$opt" "$mode" 128 scan
    if [ "$sockets" = 1 ]; then strace -c -e "trace=$calls" "$tmp/io-$opt" "$mode" 1000 stream; fi
  done
elif [ "${1:-}" = --counts ]; then
  run "$tmp/io-1" ring 1000
  run "$tmp/io-1" ring 1000 lookup
  run "$tmp/io-1" ring 128 scan
  if [ "$sockets" = 1 ]; then run "$tmp/io-1" ring 1000 stream; fi
elif [ "${1:-}" = --bench ]; then
  for mode in baseline fallback ring; do
    case $mode in
      baseline) opt=0; export AIWN_IO_URING=off ;;
      fallback) opt=1; export AIWN_IO_URING=off ;;
      ring) opt=1; export AIWN_IO_URING=on ;;
    esac
    run "$tmp/io-$opt" "$mode" 10000
    run "$tmp/io-$opt" "$mode" 10000 lookup
    run "$tmp/io-$opt" "$mode" 1000 scan
    if [ "$sockets" = 1 ]; then run "$tmp/io-$opt" "$mode" 10000 stream; fi
  done
fi
