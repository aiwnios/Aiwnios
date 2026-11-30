#!/bin/bash
# Debug info must be available in -c sessions: an exception backtrace should
# resolve to real symbol names, not bare "&" / "." entries.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$HERE/harness_common.sh"
RUN=$HERE/new
mkdir -p "$RUN"
aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"
T=$RUN/dbgbacktrace.HC
cat > "$T" <<'HC'
U0 Main() {
  try { throw('X'); } catch { PutExcept; }
}
Main;
HC
out=$(cd "$RUN" && timeout 4 "$ROOT/aiwnios" -c dbgbacktrace.HC 2>&1)
printf '%s\n' "$out" | grep -a 'Except:' || true
bare=$(printf '%s\n' "$out" | grep -a 'Except:' | grep -a -o -E '&[[:space:]:]|\.&' | wc -l)
if [ "$bare" -ne 0 ]; then
  echo "FAIL: $bare empty ampersand entries in backtrace" >&2
  exit 1
fi
echo "PASS: backtrace symbols resolved"
