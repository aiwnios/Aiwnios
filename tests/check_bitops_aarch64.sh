#!/bin/bash
# AArch64 Bt/Bts/Btc/Btr/LBts/LBtc/LBtr semantics under qemu-user.
#
# The intrinsics follow asm/miscAARCH64.s: byte = bit>>3, mask = 1<<(bit&7),
# the OLD bit is returned, and the L variants use ldaxrb/stlxrb LL/SC loops.
# We check the canonical t110_lbt.HC output verbatim, an independent byte
# boundary case (bits 0/7/255), and the low-level load/store-exclusive bytes
# in qemu's in_asm trace.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
. "$HERE/a64_common.sh"
a64_skip_if_not_cross
a64_stage

fail=0
check() {
  if [ "$2" = 0 ]; then echo "PASS: $1"
  else echo "FAIL: $1" >&2; fail=1; fi
}

# (1) Canonical t110_lbt.HC expected output (golden text, not a live diff).
aiwn_copy_file "$HERE/t/t110_lbt.HC" "$RUN/t110_lbt.HC"
out=$(a64_run t110_lbt.HC | a64_clean | grep -a '^t110:')
cat > "$RUN/t110_expected.txt" <<'EOF'
t110: Lset=0,0,0,0,0
t110: Lclr=1,1,1
t110: Lcmp=1,0
t110: Lhex=0000000000000000,0000000000000003
t110: Uset=0,0,0,0,0
t110: Uclr=1,1,1
t110: Ucmp=1,0
t110: Uhex=0000000000000000,0000000000000003
t110: test U1=0,U2=0,U63=0,U64=1,U65=1
t110: Lcmp2=0,0
t110: Lfinal=0000000000000002,0000000000000001
EOF
if diff -u "$RUN/t110_expected.txt" <(printf '%s\n' "$out") > "$RUN/t110_diff.txt"; then
  check 't110_lbt.HC expected output' 0
else
  check 't110_lbt.HC expected output' 1
  head -30 "$RUN/t110_diff.txt" >&2
fi

# (2) Byte-index semantics: bits 0,7 -> byte 0; bit 255 -> byte 31, bit 7.
cat > "$RUN/a64_bitbytes.HC" <<'HC'
U64 a[4];
U0 Main() {
  MemSet(a,0,32);
  "B64_idx=%d,%d,%d\n",Bts(a,0),Bts(a,7),Bts(a,255);
  "B64_bits=%016x,%016x,%016x,%016x\n",a[0],a[1],a[2],a[3];
  "B64_tog=%d,%d\n",LBtc(a,7),LBtr(a,0);
  "B64_final=%016x,%016x\n",a[0],a[3];
}
Main;
HC
out=$(a64_run a64_bitbytes.HC | a64_clean)
for pat in \
  'B64_idx=0,0,0' \
  'B64_bits=0000000000000081,0000000000000000,0000000000000000,8000000000000000' \
  'B64_tog=1,1' \
  'B64_final=0000000000000000,8000000000000000'; do
  if printf '%s\n' "$out" | grep -aq -- "$pat"; then check "$pat" 0
  else check "$pat" 1; printf '%s\n' "$out" | grep -a 'B64_' >&2; fi
done

# (3) LL/SC evidence from qemu's in_asm decoder (the MIR custom insn must
#     emit ldaxrb/stlxrb, not plain ldrb/strb, for the L variants).
trace=$(cd "$RUN" && timeout 4 env \
  LD_LIBRARY_PATH="${A64_QEMU_LIB_PATH:-/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu}" \
  qemu-aarch64 -d in_asm \
  -L "${A64_QEMU_SYSROOT:-/usr/aarch64-linux-gnu}" "$ROOT/aiwnios" -dc t110_lbt.HC 2>&1 \
  | grep -a -m 2 -E 'ldaxrb|stlxrb')
case "$trace" in
  *ldaxrb*) check 'qemu in_asm shows ldaxrb' 0 ;;
  *) check 'qemu in_asm shows ldaxrb' 1 ;;
esac
case "$trace" in
  *stlxrb*) check 'qemu in_asm shows stlxrb' 0 ;;
  *) check 'qemu in_asm shows stlxrb' 1 ;;
esac
exit $fail
