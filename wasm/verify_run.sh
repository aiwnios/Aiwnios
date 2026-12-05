#!/bin/sh
# One-shot verification: boot the shipped HCRT in Chromium and print a compact
# verdict (no log pasting).  Fails FAST: the browser is killed as soon as a
# fatal JS/wasm error appears in the log instead of waiting out the timeout.
# Usage: wasm/verify_run.sh [logfile]
set -u
LOG=${1:-/tmp/opencode/verify.log}
PROF=/tmp/opencode/chrome-verify
cd "$(dirname "$0")/.." || exit 1
rm -rf "$PROF"
: > "$LOG"
DISPLAY=:99 timeout 120 wasm/browser.sh "http://127.0.0.1:8114/wasm/run.html" "$PROF" dump-dom > "$LOG" 2>&1 &
BPID=$!
FATAL='RuntimeError|RangeError|CompileError|SuspendError|AIWN main loop:|WebAssembly.Exception|AIWN FATAL|aiwnJitCall: no function'
deadline=$(( $(date +%s) + 90 ))
while :; do
  if grep -aqE "$FATAL" "$LOG"; then
    echo "verdict: FAIL (early: $(grep -aom1 -E "$FATAL" "$LOG"))"
    kill $BPID 2>/dev/null
    exit 1
  fi
  kill -0 $BPID 2>/dev/null || break
  [ "$(date +%s)" -gt "$deadline" ] && break
  sleep 2
done
wait $BPID 2>/dev/null
grep -a -o 'HCRT2.BIN=[0-9]*' "$LOG" | head -1
echo "modules_linked: $(grep -a -c 'IETMOD table=' "$LOG")"
echo "ietmain_missing: $(grep -a -c 'IET_MAIN without module' "$LOG")"
if grep -aqE "$FATAL" "$LOG"; then
  echo "verdict: FAIL ($(grep -aom1 -E "$FATAL" "$LOG"))"
  exit 1
fi
if ! grep -aq 'HCRT2.BIN=[0-9]' "$LOG"; then
  echo "verdict: FAIL (HCRT never loaded)"
  exit 1
fi
echo "verdict: OK (no trap)"
