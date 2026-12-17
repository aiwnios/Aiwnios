#!/bin/bash
# Behavior-comparison harness: stock aiwnios vs the working tree.
#   usage: tests/run.sh [--jvm] [test.HC ...]     (no args = all in t/)
#
# --jvm (or JVM=1) additionally runs each case through the JVM prompt and
# compares it with the working-tree native output, like any other backend.
# It needs //:aiwnios_jvm_jar built and a JDK 24+.
#
# The suite is self-contained under the repo's tests/ directory:
#   t/    HolyC sources (tracked)
#   new/  working-tree run dir: COPIES of t/*.HC plus HCRT2.BIN/.DBG.Z
#   stk/  stock run dir: same, using the stock HCRT2 binaries
# Run `tests/setup.sh` once to create new/ and stk/ after a rebuild.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
STOCKDIR=${STOCKDIR:-/home/user/devel/stock-aiwnios}
cd "$HERE" || exit 1
NEWBIN=$ROOT/aiwnios
STKBIN=$STOCKDIR/aiwnios
mkdir -p new stk
for f in t/*.HC; do
  aiwn_copy_file "$HERE/$f" "new/$(basename "$f")"
  aiwn_copy_file "$HERE/$f" "stk/$(basename "$f")"
done
[ -f "$ROOT/HCRT2.BIN" ] && aiwn_copy_file "$ROOT/HCRT2.BIN" new/HCRT2.BIN
[ -f "$ROOT/HCRT2.DBG.Z" ] && aiwn_copy_file "$ROOT/HCRT2.DBG.Z" new/HCRT2.DBG.Z
[ -f "$STOCKDIR/HCRT2.BIN" ] && aiwn_copy_file "$STOCKDIR/HCRT2.BIN" stk/HCRT2.BIN
[ -f "$STOCKDIR/HCRT2.DBG.Z" ] && aiwn_copy_file "$STOCKDIR/HCRT2.DBG.Z" stk/HCRT2.DBG.Z
JVM=${JVM:-0}
tests=()
for arg in "$@"; do
  case "$arg" in
    --jvm) JVM=1 ;;
    *) tests+=("$arg") ;;
  esac
done
[ ${#tests[@]} -eq 0 ] && tests=(t/*.HC)
JVMWORK=
if [ "$JVM" = 1 ]; then
  JVMWORK=$(mktemp -d)
  trap 'rm -rf -- "$JVMWORK"' EXIT
  python3 "$HERE/../ports/jvm/tests/jvm_prompt.py" prepare --work "$JVMWORK" || exit 1
fi
filter='WARNING: Fun|ERROR: File not found|Fun header args'
pass=0; fail=0; skip=0
for t in "${tests[@]}"; do
  t=$(basename "$t")
  a=$(timeout 4 $NEWBIN -c -t "$HERE/new" "$t" 2>&1 | grep -Ev "$filter")
  if [ "$JVM" = 1 ]; then
    j=$(python3 "$HERE/../ports/jvm/tests/jvm_prompt.py" run --work "$JVMWORK" --drive "$HERE/new" "t/$t")
    case "$j" in
      "SKIP "*) echo "$j"; skip=$((skip+1)); continue ;;
    esac
    want=$(printf '%s\n' "$a" | python3 "$HERE/../ports/jvm/tests/jvm_prompt.py" normalize --native)
    if [ "$j" == "$want" ]; then
      echo "PASS $t"; pass=$((pass+1))
    else
      echo "FAIL $t"; fail=$((fail+1))
      diff <(printf '%s\n' "$want") <(printf '%s\n' "$j") | sed 's/^/    /' | head -40
    fi
  else
    b=$(timeout 4 $STKBIN -c -t "$HERE/stk" "$t" 2>&1 | grep -Ev "$filter")
    if [ "$a" == "$b" ]; then
      echo "PASS $t"; pass=$((pass+1))
    else
      echo "FAIL $t"; fail=$((fail+1))
      diff <(echo "$b") <(echo "$a") | sed 's/^/    /' | head -40
    fi
  fi
done
echo "=== pass=$pass fail=$fail skip=$skip"
