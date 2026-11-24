#!/bin/bash
# Verify IC_RAW_BYTES inline-asm reservations were emitted into HCRT2.BIN.
# Every raw byte string in the bootstrap is an x86 PAUSE (F3 90) or NOP (90).
# The vendored fork's `asm_bytes` CLIF instruction emits these bytes directly;
# the old 10-byte movabs reservation + post-link patch is gone, so counting the
# PAUSE opcode itself is the correct check.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
BIN=${1:-"$HERE/../HCRT2.BIN"}
python3 - "$BIN" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
pause = bytes([0xf3, 0x90])
n = d.count(pause)
print(f"raw PAUSE sites in {sys.argv[1]}: {n}")
sys.exit(0 if n > 0 else 1)
PY
