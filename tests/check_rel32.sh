#!/bin/bash
# Verify AOT calls emit direct E8 rel32 so the disassembler resolves symbols.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"
T=$RUN/rel32check.HC
cat > "$T" <<'HC'
Uf("Uf");
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c rel32check.HC 2>&1)
echo "$out" | grep -a -E 'CALL I32 &[A-Za-z_]' | head -5 || true
named=$(echo "$out" | grep -ac 'CALL I32 &[A-Za-z_]' || true)
if [ "$named" -lt 5 ]; then
  echo "FAIL: only $named named direct calls (expected >= 5)" >&2
  exit 1
fi
echo "PASS: $named named direct calls"
