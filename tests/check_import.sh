#!/bin/bash
# Verify the TempleOS asm IMPORT directive: single, comma-separated, and
# unused symbols must all parse, emit no bytes, and leave the program running.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"

# AIWN: Win64 passes arg 0 in RCX; SysV/TempleOS in RDI.  Select at compile
# time in the generated HolyC source (#ifdef), not with a runtime branch.
ABI_DEFINE=
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) ABI_DEFINE='#define WIN64_ABI 1' ;;
esac
{
  echo "$ABI_DEFINE"
  cat <<'HC'
U8 *msg="HELLO_IMPORT\n";
U0 Main() {
  asm {
    IMPORT PutS, NeverUsed;
#ifdef WIN64_ABI
    MOV RCX,msg
#else
    MOV RDI,msg
#endif
    CALL &PutS
    // RET omitted: a RET in inline asm returns from the enclosing function
  };
  "IMPORT_DONE\n";
}
Main;
HC
} > "$RUN/importcheck.HC"

out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c importcheck.HC 2>&1)
fail=0
for pat in HELLO_IMPORT IMPORT_DONE; do
  if printf '%s\n' "$out" | grep -aq -- "$pat"; then
    echo "PASS: IMPORT $pat"
  else
    echo "FAIL: IMPORT $pat" >&2
    fail=1
  fi
done
if printf '%s\n' "$out" | grep -aq 'LexExcept\|Expected\|Exception\|panic'; then
  echo "FAIL: IMPORT produced a parse/runtime error" >&2
  fail=1
fi
exit $fail
