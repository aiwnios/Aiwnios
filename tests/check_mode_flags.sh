#!/bin/bash
# Verify curated architectural mode flags:
# - INTO (NOT_IN_64_BIT) is rejected in 64-bit mode.
# - OP16/OP32 flags drive 0x66 prefix adjustment under USE16.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

cat > "$RUN/into_reject.HC" <<'HC'
U0 Main() {
  I64 len=0;
  U8 *a=AsmBuf("asm {\nINTO\n};;",&len);
  "INTO_LEN=%d\n",len;
}
Main;
HC

cat > "$RUN/mode_prefix.HC" <<'HC'
U0 Main() {
  I64 len=0;
  U8 *a=AsmBuf("asm {\nCBW\n};;",&len);
  "CBW64=%d %02X\n",len,a[0];
  U8 *b=AsmBuf("asm {\nUSE16\nCBW\n};;",&len);
  "CBW16=%d %02X\n",len,b[0];
  U8 *c=AsmBuf("asm {\nUSE16\nCWDE\n};;",&len);
  "CWDE16=%d %02X\n",len,c[0];
}
Main;
HC

fail=0
into_out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c into_reject.HC 2>&1)
if printf '%s\n' "$into_out" | grep -aq 'Invalid usage of opcode'; then
  echo "PASS: INTO rejected in 64-bit mode"
else
  echo "FAIL: INTO should be rejected in 64-bit mode" >&2
  fail=1
fi

pref_out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c mode_prefix.HC 2>&1)
for pat in 'CBW64=2 66' 'CBW16=1 98' 'CWDE16=2 66'; do
  if printf '%s\n' "$pref_out" | grep -aq -- "$pat"; then echo "PASS: $pat"; else echo "FAIL: $pat" >&2; fail=1; fi
done
exit $fail
