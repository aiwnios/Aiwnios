#!/usr/bin/env bash
# Read-only host/ABI preflight, except for compiler output in a temporary directory.
# Run on the MCST host: bash scripts/probe-e2k.sh [empty-output-directory]
# Using a directory retains the LCC assembly and object for byte-level comparison.
set -euo pipefail

compiler=${CC:-lcc}
if (( $# > 1 )); then echo "Usage: $0 [empty-output-directory]" >&2; exit 64; fi
if (( $# == 1 )); then
    out=$1
    mkdir -p -- "$out"
    if [[ -n $(find "$out" -mindepth 1 -maxdepth 1 -print -quit) ]]; then
        echo "Output directory must be empty: $out" >&2; exit 64
    fi
else
    out=$(mktemp -d)
    trap 'rm -rf -- "$out"' EXIT
fi
printf '=== machine ===\n'
uname -srm
sed -n '1,22p' /proc/cpuinfo
for level in LEVEL1_DCACHE_LINESIZE LEVEL1_ICACHE_LINESIZE LEVEL2_CACHE_LINESIZE; do
    printf '%s: ' "$level"
    getconf "$level" 2>/dev/null || true
done
printf '=== LCC and tools ===\n'
"$compiler" --version | sed -n '1,8p'
"$compiler" -dumpmachine || true
status=0
for tool in as objdump objcopy ar cmake make ninja git Xvfb xvfb-run pkg-config timeout; do
    command -v "$tool" || printf 'missing: %s\n' "$tool"
done
if command -v pkg-config >/dev/null; then
    pkg-config --modversion sdl2 2>/dev/null || printf 'SDL2 development metadata unavailable\n'
fi
printf 'io_uring_disabled: '
cat /proc/sys/kernel/io_uring_disabled 2>/dev/null || printf 'unavailable\n'

cat >"$out/abi.c" <<'CEND'
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#if defined(PROBE_URING)
#include <linux/io_uring.h>
#endif

#if !defined(__e2k__) && !defined(__e2k) && !defined(PROBE_NON_E2K)
#error "Expected an e2k compiler. Set AIWN_PROBE_ALLOW_NON_E2K=1 only for script smoke."
#endif

__attribute__((noinline))
uint64_t probe_pack(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    return (a + b) * (c - d) + (a ^ c);
}

__attribute__((noinline))
uint64_t probe_abi(uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                   uint64_t e, uint64_t f, uint64_t g, uint64_t h,
                   uint64_t i, uint64_t j) {
    return 3*a + 5*b + 7*c + 11*d + 13*e + 17*f + 19*g + 23*h + 29*i + 31*j;
}

static int probe_jit_mapping(void) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    void *m = mmap(NULL, page, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return -1;
    ((volatile unsigned char *)m)[0] = 0;
    int result = mprotect(m, page, PROT_READ | PROT_EXEC);
    int saved = errno;
    if (result == 0) __builtin___clear_cache(m, (char *)m + 1);
    munmap(m, page);
    errno = saved;
    return result;
}

int main(void) {
    const uint16_t endian = 1;
    unsigned little = *(const unsigned char *)&endian;
    printf("ptr=%zu endian=%s page=%ld\n", sizeof(void *),
           little ? "little" : "big", sysconf(_SC_PAGESIZE));
    if (sizeof(void *) != 8 || !little) return 1;
    volatile uint64_t n = 1;
    if (probe_abi(n,2,3,4,5,6,7,8,9,10) != 1133 ||
        probe_pack(n,2,9,4) != 23) return 2;

    if (probe_jit_mapping() != 0) {
        printf("W^X mprotect/builtin clear-cache unavailable: %s\n", strerror(errno));
        return 3;
    }
    puts("baseline ten-argument C ABI and RW-to-RX/clear-cache: OK (no generated code executed)");
#if defined(PROBE_URING) && defined(SYS_io_uring_setup)
    struct io_uring_params p = {0};
    int fd = (int)syscall(SYS_io_uring_setup, 8, &p);
    if (fd < 0) {
        printf("io_uring_setup unavailable: %s\n", strerror(errno));
        return 4;
    }
    printf("io_uring_setup syscall=%ld SQ=%u CQ=%u features=%#x\n",
           (long)SYS_io_uring_setup, p.sq_entries, p.cq_entries, p.features);
    close(fd);
#else
    puts("io_uring UAPI missing at build time");
    return 5;
#endif
    return 0;
}
CEND
flags=(-std=gnu11 -O2)
if [[ ${AIWN_PROBE_ALLOW_NON_E2K:-0} == 1 ]]; then flags+=(-DPROBE_NON_E2K); fi
if printf '#include <linux/io_uring.h>\n' | "$compiler" -E -x c - >/dev/null 2>&1; then
    flags+=(-DPROBE_URING)
fi
"$compiler" "${flags[@]}" -S "$out/abi.c" -o "$out/abi.s"
"$compiler" "${flags[@]}" -c "$out/abi.c" -o "$out/abi.o"
"$compiler" "$out/abi.o" -o "$out/abi"
command -v readelf >/dev/null && readelf -h "$out/abi.o" | grep -E 'Class:|Data:|Machine:' || true
"$out/abi" || status=$?
if (( $# == 1 )); then printf 'Compiler artifacts: %s\n' "$out"; fi
exit "$status"
