#!/bin/sh
# Fail-fast bootstrap harness.  Chrome's virtual-time budget bounds the page;
# the bootstrap itself is pure wasm compute, so wall time is tens of seconds.
# Prints a compact verdict and the first fatal diagnostic.  No polling/sleeps.
set -u
cd "$(dirname "$0")/.." || exit 1
LOG=${1:-/tmp/opencode/bootstrap.log}
PROF=${2:-/tmp/opencode/chrome-boot}
rm -f HCRT2.BIN HCRT2.DBG.Z
rm -rf "$PROF"
DISPLAY=:99 timeout 300 wasm/browser.sh \
  http://127.0.0.1:8114/wasm/runtime-bootstrap.html "$PROF" dump-dom \
  > "$LOG" 2>&1
rc=$?
ERRS=$(grep -aoE 'Errs:[0-9]+ Warns:[0-9]+[^"<]*' "$LOG" | head -1)
SZ=$(stat -c%s HCRT2.BIN 2>/dev/null || echo none)
echo "wall_rc=$rc image=$SZ"
[ -n "$ERRS" ] && echo "$ERRS"
if [ -n "$ERRS" ] && [ "$SZ" != none ]; then
  echo "verdict: BOOTSTRAP OK"
  exit 0
fi
echo "verdict: BOOTSTRAP FAIL"
grep -am1 -A8 -E 'RuntimeError|RangeError|TypeError|AIWN FATAL|MIR-wasm:|AOT bundle|Uncaught' "$LOG" || true
exit 1
