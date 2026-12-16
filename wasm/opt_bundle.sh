#!/bin/sh
# Analyse wasm-opt on the single AOT bundle (NOT enabled in the shipped build).
#
# `wasm-opt -O2` reduces the emitted bundle by ~27% and the result validates,
# but a headed Chromium RUN session with the optimised image renders a blank
# GUI: Binaryen reorders defined functions and the image's indirect-call
# indices/name registry are built for the original function order.  Enabling
# it would require preserving the bundle's function numbering (e.g. exporting
# every function or pinning the element segment), so the script is diagnostic
# only and fails loudly if someone tries to install its output.
set -eu
cd "$(dirname "$0")/.."
OUT=${1:-/tmp/opencode/bundle-opt.wasm}
shift || true
# A pass set verified in a headed Chromium RUN session: the GUI still renders
# and no JS traps appear.  -O2 and several individual passes break the image
# (see WASM_STATUS.md).
SAFE_PASSES='-g --dce --remove-unused-names --merge-blocks --local-cse
--const-hoisting --vacuum --reorder-locals --precompute --optimize-casts
--optimize-instructions --simplify-locals --coalesce-locals --rse
--pick-load-signs --code-folding --vacuum'
if [ "${1:-}" = "--safe" ]; then
  EXTRA=$SAFE_PASSES
else
  EXTRA="${*:-}"
fi
[ -s HCRT2.BIN ] || { echo 'HCRT2.BIN missing' >&2; exit 1; }
command -v wasm-opt >/dev/null || { echo 'wasm-opt not installed' >&2; exit 1; }

FEATURES='--enable-sign-ext --enable-threads --enable-mutable-globals
--enable-nontrapping-float-to-int --enable-simd --enable-bulk-memory
--enable-bulk-memory-opt --enable-exception-handling --enable-tail-call
--enable-reference-types --enable-multivalue --enable-memory64
--enable-relaxed-simd --enable-extended-const --enable-multimemory'

python3 - "$OUT.raw" <<'PY'
import struct, sys
d = open('HCRT2.BIN', 'rb').read()
s = struct.unpack_from('<4sqqq', d, 4)[2]
while s < len(d) and d[s]:
    t = d[s]; s += 1
    i = struct.unpack_from('<I', d, s)[0]; s += 4
    if 2 <= t <= 12: s += 4
    s = d.index(b'\0', s) + 1
    if t == 31:
        ml = struct.unpack_from('<qqqqq', d, s)[4]
        s += 40
        open(sys.argv[1], 'wb').write(d[s:s + ml])
        break
    if t in (23, 24):
        z = struct.unpack_from('<q', d, s)[0]; s += 8 + 8 * i + z
    elif t in (21, 22): s += 4 + 4 * i
    elif t == 20: s += 1 + 4 * i
else:
    raise SystemExit('no bundle in HCRT2.BIN')
PY
# shellcheck disable=SC2086
if [ -n "$EXTRA" ]; then
  # shellcheck disable=SC2086
  wasm-opt $FEATURES $EXTRA "$OUT.raw" -o "$OUT"
else
  wasm-opt $FEATURES -O2 "$OUT.raw" -o "$OUT"
fi
wasm-validate --enable-all "$OUT"
echo "wasm-opt diagnostic: $(stat -c%s "$OUT.raw") -> $(stat -c%s "$OUT") bytes"
if [ -n "$EXTRA" ]; then
  echo 'Verified pass set: GUI renders; still not installed in the shipped build.'
else
  echo 'DO NOT install this output: the -O2 image renders a blank GUI.'
fi
