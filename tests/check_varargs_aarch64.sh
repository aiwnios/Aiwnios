#!/bin/bash
# AAPCS64 variadic-call coverage under qemu-user.
#
# AAPCS64 passes the first real argument in x0 and has no x86 AL/AH
# vector-count/argc markers.  The HolyC-to-HolyC variadic path must therefore
# keep the format string in x0 and forward argc/argv to the callee.  This
# checks a mixed I64/F64/string vararg list (which would corrupt the format if
# an x86 register-count convention were used) and the zero-vararg case.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
. "$HERE/a64_common.sh"
a64_skip_if_not_cross
a64_stage

cat > "$RUN/a64_varargs.HC" <<'HC'
U0 vf(U8 *fmt,...) {
  U8 *s=StrPrintJoin(NULL,fmt,argc,argv);
  "A64_VARARG a=%d s=[%s]\n",argc,s;
}
U0 Main() {
  vf("mix %d %.1f %s",7,2.5,"ok");
  vf("test\n");
}
Main;
HC

out=$(a64_run a64_varargs.HC | a64_clean)
fail=0
check() {
  if printf '%s\n' "$out" | grep -aq -- "$1"; then echo "PASS: $2"
  else echo "FAIL: $2 (expected $1)" >&2; printf '%s\n' "$out" | grep -a 'A64_VARARG' >&2; fail=1; fi
}
out_mixed=$(printf '%s\n' "$out" | grep -a 'A64_VARARG a=3 s=')
if printf '%s\n' "$out_mixed" | grep -aq 'mix 7 2.5 ok'; then
  echo 'PASS: AAPCS64 mixed I64/F64/string varargs'
else
  echo 'FAIL: AAPCS64 mixed I64/F64/string varargs' >&2
  printf '%s\n' "$out_mixed" >&2
  fail=1
fi
# The second call's format string ends in a newline: match both lines.
if printf '%s\n' "$out" | grep -aq 'A64_VARARG a=0 s=\[test'; then
  echo 'PASS: AAPCS64 zero-vararg call (x0 = first real arg)'
else
  echo 'FAIL: AAPCS64 zero-vararg call' >&2
  printf '%s\n' "$out" | grep -a 'A64_VARARG' >&2
  fail=1
fi
exit $fail
