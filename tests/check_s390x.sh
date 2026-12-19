#!/usr/bin/env bash
# Verify Linux-on-Z (s390x) AIR backend (including AIR_RAW_ASM & AIR_PIN_*),
# asm/swapctxS390X.s live under qemu-s390x, clang s390x cross-compilation of
# vendor/air/src/s390x.c, and HolyC Src/AsmS390X.HC + Src/UAsmS390X.HC +
# inline-asm/reg-var gating contracts. --gating-only skips the build/live checks
# that the s390x container already covers.
set -euo pipefail
GATING_ONLY=0
if [[ "${1:-}" == "--gating-only" ]]; then GATING_ONLY=1; shift; fi
if [[ $# -ne 0 ]]; then
  echo "usage: $0 [--gating-only]" >&2
  exit 2
fi

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
JOBS=${AIWN_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
BUILD_BASE=${AIWN_S390X_BUILD_DIR:-/tmp/aiwn-s390x-ci}
AIR_DIR=${AIWN_AIR_DIR:-$ROOT/vendor/air}
mkdir -p "$BUILD_BASE"

if (( ! GATING_ONLY )); then
QEMU=""
if [[ -x /usr/sbin/qemu-s390x ]]; then
  QEMU=/usr/sbin/qemu-s390x
elif command -v qemu-s390x >/dev/null 2>&1; then
  QEMU=$(command -v qemu-s390x)
else
  echo "FAIL: qemu-s390x not found" >&2
  exit 1
fi
command -v clang >/dev/null 2>&1 || { echo "FAIL: clang not found" >&2; exit 1; }
command -v ld.lld >/dev/null 2>&1 || { echo "FAIL: ld.lld not found" >&2; exit 1; }

echo "==> [s390x 1/4] Build & run vendor/air air_s390x live under $QEMU"
AIR_BDIR="$BUILD_BASE/air"
cmake -S "$AIR_DIR" -B "$AIR_BDIR" -DCMAKE_BUILD_TYPE=Release -DAIR_BUILD_TESTS=ON
cmake --build "$AIR_BDIR" --target test_s390x --parallel "$JOBS"
ctest --test-dir "$AIR_BDIR" --output-on-failure -V -R '^air_s390x$'

echo "==> [s390x 2/4] Assemble, link, and execute asm/swapctxS390X.s live under $QEMU"
TMPD=$(mktemp -d "$BUILD_BASE/swapctx.XXXXXX")
trap 'rm -rf "$TMPD"' EXIT

cat > "$TMPD/driver.s" <<'ASM'
  .text
  .globl _start
_start:
  aghi  %r15, -256

  # 1. Test FFI_CALL_TOS_2(add2, 19, 23) -> 42
  larl  %r2, add2
  lghi  %r3, 19
  lghi  %r4, 23
  brasl %r14, FFI_CALL_TOS_2
  cghi  %r2, 42
  je    .Lffi_ok
  lghi  %r2, 101
  lghi  %r1, 1
  svc   0

.Lffi_ok:
  # 2. Test Misc_BP returns %r11
  lghi  %r11, 1234
  brasl %r14, Misc_BP
  cghi  %r2, 1234
  je    .Lbp_ok
  lghi  %r2, 102
  lghi  %r1, 1
  svc   0

.Lbp_ok:
  # 3. Test AIWNIOS_getcontext / AIWNIOS_setcontext round-trip & callee-saved %r8
  lghi  %r8, 77
  lghi  %r5, 0
  larl  %r2, ctx_buf
  brasl %r14, AIWNIOS_getcontext
  cghi  %r2, 0
  jne   .Lctx_resumed
  # First return (0): clobber %r8, set caller-saved %r5=1, and jump back via setcontext
  lghi  %r8, 999
  lghi  %r5, 1
  larl  %r2, ctx_buf
  brasl %r14, AIWNIOS_setcontext

.Lctx_resumed:
  # Resumed return must be 1, callee-saved %r8 restored to 77, caller-saved %r5 == 1
  cghi  %r2, 1
  jne   .Lctx_fail
  cghi  %r8, 77
  jne   .Lctx_fail
  cghi  %r5, 1
  je    .Lctx_ok
.Lctx_fail:
  lghi  %r2, 103
  lghi  %r1, 1
  svc   0

.Lctx_ok:
  # 4. Test AIWNIOS_makecontext + AIWNIOS_setcontext onto a fresh stack
  larl  %r2, ctx_buf2
  larl  %r3, coro_entry
  larl  %r4, coro_stack_top
  brasl %r14, AIWNIOS_makecontext
  larl  %r2, ctx_buf2
  brasl %r14, AIWNIOS_setcontext

coro_entry:
  # Verify %r15 is 16-byte aligned and save area at 48(%r15) is writable
  stmg  %r6, %r15, 48(%r15)
  lghi  %r2, 42
  lghi  %r1, 1
  svc   0

  .p2align 2
add2:
  agr   %r2, %r3
  br    %r14

  .bss
  .p2align 4
ctx_buf:
  .space 256
ctx_buf2:
  .space 256
coro_stack:
  .space 4096
coro_stack_top:
ASM

clang --target=s390x-linux-gnu -march=z10 -c "$ROOT/asm/swapctxS390X.s" -o "$TMPD/swapctx.o"
clang --target=s390x-linux-gnu -march=z10 -c "$TMPD/driver.s" -o "$TMPD/driver.o"
ld.lld -static -o "$TMPD/swapctx_test" "$TMPD/driver.o" "$TMPD/swapctx.o"
rc=0
"$QEMU" "$TMPD/swapctx_test" || rc=$?
if [[ "$rc" -ne 42 ]]; then
  echo "FAIL: swapctxS390X live test returned $rc (expected 42)" >&2
  exit 1
fi
echo "PASS: swapctxS390X.s live execution returned 42"

echo "==> [s390x 3/4] Verify clang --target=s390x-linux-gnu compiles vendor/air/src/s390x.c"
S390X_CC_FLAGS=(--target=s390x-linux-gnu -march=z10 -O2 -Wall -Wextra)
if [[ -d /usr/s390x-linux-gnu/include ]]; then
  S390X_CC_FLAGS+=(-isystem /usr/s390x-linux-gnu/include)
else
  # Host x86_64 glibc headers expect <gnu/stubs-32.h> and x86 __float128;
  # provide a minimal shim when s390x sysroot headers are not installed.
  mkdir -p "$TMPD/sysinc/gnu" "$TMPD/sysinc/bits"
  : > "$TMPD/sysinc/gnu/stubs-32.h"
  cat > "$TMPD/sysinc/bits/floatn.h" <<'EOF'
#define __HAVE_FLOAT128 0
#define __HAVE_DISTINCT_FLOAT128 0
#define __HAVE_FLOAT64X 0
#define __HAVE_FLOAT64X_LONG_DOUBLE 0
#include <bits/floatn-common.h>
EOF
  S390X_CC_FLAGS+=(-isystem "$TMPD/sysinc")
fi
clang "${S390X_CC_FLAGS[@]}" \
  -I"$AIR_DIR/include" -I"$AIR_DIR/src" \
  -c "$AIR_DIR/src/s390x.c" -o "$TMPD/s390x.o"
file "$TMPD/s390x.o" | grep -q 'IBM S/390'
echo "PASS: vendor/air/src/s390x.c compiled cleanly for s390x-linux-gnu"

fi

echo "==> [s390x gating] Verify Src/AsmS390X.HC, Src/UAsmS390X.HC, dead UAsmWasm removal, and gating"
python3 - "$ROOT" <<'PY'
import os, re, sys

root = sys.argv[1]

def read(rel):
    with open(os.path.join(root, rel), "rb") as f:
        return f.read().decode("latin1")

# 1. Dead Src/UAsmWasm.HC must be gone and unreferenced in Src/
assert not os.path.exists(os.path.join(root, "Src/UAsmWasm.HC")), "Src/UAsmWasm.HC still exists"
full_pkg = read("Src/FULL_PACKAGE.HC")
assert "UAsmWasm.HC" not in full_pkg, "Src/FULL_PACKAGE.HC still references UAsmWasm.HC"
assert '#ifdef TARGET_S390X\n#include "AsmS390X.HC"\n#endif' in full_pkg, "AsmS390X.HC not wired in FULL_PACKAGE.HC"

# 2. Src/AsmS390X.HC & Src/UAsmS390X.HC must have NO C ternary '?:'
for rel in ("Src/AsmS390X.HC", "Src/UAsmS390X.HC"):
    txt = read(rel)
    # Strip // comments and string literals before checking for '?'
    no_cmt = re.sub(r"//.*", "", txt)
    no_str = re.sub(r'"(?:\\.|[^"\\])*"', '""', no_cmt)
    assert "?" not in no_str, f"Ternary '?' found in HolyC file {rel}"

# 3. Required s390x assembler mnemonics & directives
asm_txt = read("Src/AsmS390X.HC")
for tok in (
    "DU8", "DU16", "DU32", "DU64",
    '"BR"', '"BCR"', '"NOPR"', '"LR"', '"LGR"', '"LA"', '"LGHI"', '"LHI"',
    '"AGR"', '"SGR"', '"MGRK"', '"MSGR"', '"NGR"', '"OGR"', '"XGR"',
    '"SLLG"', '"SRLG"', '"SRAG"', '"LG"', '"STG"', '"L"', '"ST"',
    '"LARL"', '"BRASL"', '"BASR"', '"SVC"', '"LD"', '"STD"',
    '"ADBR"', '"SDBR"', '"MDBR"', '"DDBR"',
):
    assert tok in asm_txt, f"Missing {tok} in Src/AsmS390X.HC"

# 4. Disassembler wired in Src/ADbg.HC and decodes 2/4/6-byte lengths via top 2 bits
adbg = read("Src/ADbg.HC")
assert '#ifdef TARGET_S390X\n#include "UAsmS390X.HC"\n#endif' in adbg, "UAsmS390X.HC not wired in ADbg.HC"
uasm = read("Src/UAsmS390X.HC")
assert "U8 *DisasOpc(CDoc *doc,U8 *data" in uasm, "DisasOpc signature mismatch in UAsmS390X.HC"
assert "b0>>6" in uasm, "UAsmS390X.HC missing 2-bit length prefix decode"

# 5. Inline asm & reg/noreg gating: ONLY e2k, wasm, and JVM reject them
prs_stmt = read("Src/PrsStmt.HC")
assert "#ifdef TARGET_S390X\n#define PRS_ASM_BLK 1\n#endif" in prs_stmt, "PRS_ASM_BLK not enabled for TARGET_S390X"
assert "Inline assembly is unavailable on e2k" in prs_stmt
assert "Inline assembly is unavailable on wasm" in prs_stmt
prs_var = read("Src/PrsVar.HC")
assert "Explicit reg/noreg variables are unavailable on e2k" in prs_var
assert "Explicit physical register variables are unavailable on wasm" in prs_var
blk_lower = read("c/backend/block_lower.inc")
assert "explicit reg/noreg variables are unavailable on this target" in blk_lower

print("PASS: HolyC s390x asm/disasm, UAsmWasm removal, and gating contracts verified")
PY

echo "ALL s390x CHECKS PASSED"
